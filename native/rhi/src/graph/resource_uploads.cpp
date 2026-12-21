#include <luciora/graph/resource_uploads.h>
#include <luciora/graph/world_view_globals.h>
#include <luciora/graph/frame_upload.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <numeric>
#include <utility>

#include <radray/logger.h>
#include <radray/types.h>

namespace luciora {
void CopyRegion(
    radray::RDGBuilder& graph,
    radray::RDGTextureHandle source,
    const radray::gpu::TextureRegion2D& from,
    radray::RDGTextureHandle destination,
    const radray::gpu::TextureRegion2D& to) {
    struct Pass {
        radray::RDGTextureHandle Source;
        radray::RDGTextureHandle Destination;
        radray::gpu::TextureCopyDescriptor Copy;
    };
    graph.AddCopyPass(
             "Luciora texture copy",
             Pass{
                 source,
                 destination,
                 {
                     .DestinationMipLevel = to.MipLevel,
                     .DestinationArrayLayer = to.ArrayLayer,
                     .DestinationX = to.X,
                     .DestinationY = to.Y,
                     .SourceMipLevel = from.MipLevel,
                     .SourceArrayLayer = from.ArrayLayer,
                     .SourceX = from.X,
                     .SourceY = from.Y,
                     .Width = from.Width,
                     .Height = from.Height,
                 },
             },
             +[](const Pass& pass, radray::RDGCopyPassContext& context) noexcept {
                 context.GetCommandBuffer().CopyTextureToTexture(pass.Copy);
                 return context.GetCommandBuffer().IsValid();
             },
             +[](Pass& pass, radray::RDGPrepareContext& context) noexcept {
                 pass.Copy.Source = &context.Resolve(pass.Source);
                 pass.Copy.Destination = &context.Resolve(pass.Destination);
                 return true;
             })
        .ReadTexture(source, {from.ArrayLayer, 1, from.MipLevel, 1})
        .WriteTexture(destination, {to.ArrayLayer, 1, to.MipLevel, 1});
}

radray::gpu::TextureFormat ToTextureFormat(luciora_gpu_pixel_format format) noexcept {
    switch (format) {
        case LUCIORA_GPU_PIXEL_RGBA8: return radray::gpu::TextureFormat::RGBA8_UNORM;
        case LUCIORA_GPU_PIXEL_R8: return radray::gpu::TextureFormat::R8_UNORM;
        case LUCIORA_GPU_PIXEL_RGBA16F: return radray::gpu::TextureFormat::RGBA16_FLOAT;
        case LUCIORA_GPU_PIXEL_RGBA32F: return radray::gpu::TextureFormat::RGBA32_FLOAT;
        case LUCIORA_GPU_PIXEL_DEPTH32F: return radray::gpu::TextureFormat::D32_FLOAT;
        case LUCIORA_GPU_PIXEL_R8_SNORM: return radray::gpu::TextureFormat::R8_SNORM;
        case LUCIORA_GPU_PIXEL_RG8_UNORM: return radray::gpu::TextureFormat::RG8_UNORM;
        case LUCIORA_GPU_PIXEL_RG8_SNORM: return radray::gpu::TextureFormat::RG8_SNORM;
        case LUCIORA_GPU_PIXEL_RGBA8_SNORM: return radray::gpu::TextureFormat::RGBA8_SNORM;
        case LUCIORA_GPU_PIXEL_R16_UNORM: return radray::gpu::TextureFormat::R16_UNORM;
        case LUCIORA_GPU_PIXEL_R16_SNORM: return radray::gpu::TextureFormat::R16_SNORM;
        case LUCIORA_GPU_PIXEL_RG16_UNORM: return radray::gpu::TextureFormat::RG16_UNORM;
        case LUCIORA_GPU_PIXEL_RG16_SNORM: return radray::gpu::TextureFormat::RG16_SNORM;
        case LUCIORA_GPU_PIXEL_RGBA16_UNORM: return radray::gpu::TextureFormat::RGBA16_UNORM;
        case LUCIORA_GPU_PIXEL_RGBA16_SNORM: return radray::gpu::TextureFormat::RGBA16_SNORM;
        case LUCIORA_GPU_PIXEL_R8_UINT: return radray::gpu::TextureFormat::R8_UINT;
        case LUCIORA_GPU_PIXEL_R8_SINT: return radray::gpu::TextureFormat::R8_SINT;
        case LUCIORA_GPU_PIXEL_RG8_UINT: return radray::gpu::TextureFormat::RG8_UINT;
        case LUCIORA_GPU_PIXEL_RG8_SINT: return radray::gpu::TextureFormat::RG8_SINT;
        case LUCIORA_GPU_PIXEL_RGBA8_UINT: return radray::gpu::TextureFormat::RGBA8_UINT;
        case LUCIORA_GPU_PIXEL_RGBA8_SINT: return radray::gpu::TextureFormat::RGBA8_SINT;
        case LUCIORA_GPU_PIXEL_R16_UINT: return radray::gpu::TextureFormat::R16_UINT;
        case LUCIORA_GPU_PIXEL_R16_SINT: return radray::gpu::TextureFormat::R16_SINT;
        case LUCIORA_GPU_PIXEL_RG16_UINT: return radray::gpu::TextureFormat::RG16_UINT;
        case LUCIORA_GPU_PIXEL_RG16_SINT: return radray::gpu::TextureFormat::RG16_SINT;
        case LUCIORA_GPU_PIXEL_RGBA16_UINT: return radray::gpu::TextureFormat::RGBA16_UINT;
        case LUCIORA_GPU_PIXEL_RGBA16_SINT: return radray::gpu::TextureFormat::RGBA16_SINT;
        case LUCIORA_GPU_PIXEL_R32_UINT: return radray::gpu::TextureFormat::R32_UINT;
        case LUCIORA_GPU_PIXEL_R32_SINT: return radray::gpu::TextureFormat::R32_SINT;
        case LUCIORA_GPU_PIXEL_RG32_UINT: return radray::gpu::TextureFormat::RG32_UINT;
        case LUCIORA_GPU_PIXEL_RG32_SINT: return radray::gpu::TextureFormat::RG32_SINT;
        case LUCIORA_GPU_PIXEL_RGBA32_UINT: return radray::gpu::TextureFormat::RGBA32_UINT;
        case LUCIORA_GPU_PIXEL_RGBA32_SINT: return radray::gpu::TextureFormat::RGBA32_SINT;
        case LUCIORA_GPU_PIXEL_R16_FLOAT: return radray::gpu::TextureFormat::R16_FLOAT;
        case LUCIORA_GPU_PIXEL_RG16_FLOAT: return radray::gpu::TextureFormat::RG16_FLOAT;
        case LUCIORA_GPU_PIXEL_R32_FLOAT: return radray::gpu::TextureFormat::R32_FLOAT;
        case LUCIORA_GPU_PIXEL_RG32_FLOAT: return radray::gpu::TextureFormat::RG32_FLOAT;
        case LUCIORA_GPU_PIXEL_RGB10A2_UNORM: return radray::gpu::TextureFormat::RGB10A2_UNORM;
        case LUCIORA_GPU_PIXEL_RGB10A2_UINT: return radray::gpu::TextureFormat::RGB10A2_UINT;
        case LUCIORA_GPU_PIXEL_RG11B10_FLOAT: return radray::gpu::TextureFormat::RG11B10_FLOAT;
        case LUCIORA_GPU_PIXEL_D32_FLOAT_S8_UINT: return radray::gpu::TextureFormat::D32_FLOAT_S8_UINT;
        case LUCIORA_GPU_PIXEL_D24_UNORM_S8_UINT: return radray::gpu::TextureFormat::D24_UNORM_S8_UINT;
        case LUCIORA_GPU_PIXEL_D16_UNORM: return radray::gpu::TextureFormat::D16_UNORM;
        default: return radray::gpu::TextureFormat::UNKNOWN;
    }
}

radray::GpuTextureDescriptor DescribeSceneTexture(const luciora_gpu_texture_desc& desc) {
    const auto format = ToTextureFormat(desc.format);
    auto dimension = desc.array_layers == 1 ? radray::gpu::TextureDimension::Dim2D : radray::gpu::TextureDimension::Dim2DArray;
    if (desc.flags & LUCIORA_GPU_TEXTURE_CUBE) dimension = desc.array_layers == 6 ? radray::gpu::TextureDimension::Cube : radray::gpu::TextureDimension::CubeArray;
    auto usage = radray::gpu::TextureUse::CopyDestination | radray::gpu::TextureUse::Resource;
    if (desc.flags & LUCIORA_GPU_TEXTURE_READBACK) usage |= radray::gpu::TextureUse::CopySource;
    if (desc.flags & LUCIORA_GPU_TEXTURE_ATTACHMENT) {
        usage |= radray::gpu::TextureUse::PixelLocal;
        if (radray::gpu::IsDepthStencilFormat(format))
            usage |= radray::gpu::TextureUse::DepthStencilRead | radray::gpu::TextureUse::DepthStencilWrite | radray::gpu::TextureUse::CopySource;
        else
            usage |= radray::gpu::TextureUse::RenderTarget | radray::gpu::TextureUse::CopySource;
    }
    return {.Dim = dimension, .Width = desc.width, .Height = desc.height, .ArrayLayers = desc.array_layers, .MipLevels = desc.mip_levels, .Format = format, .Usage = usage};
}

radray::gpu::TextureFormat SamplingFormat(radray::gpu::TextureFormat format, bool srgb) noexcept {
    using radray::gpu::TextureFormat;
    if (srgb && format == TextureFormat::RGBA8_UNORM) return TextureFormat::RGBA8_UNORM_SRGB;
    if (srgb && format == TextureFormat::BGRA8_UNORM) return TextureFormat::BGRA8_UNORM_SRGB;
    return format;
}

radray::gpu::TextureView* GetSamplingView(radray::RDGPrepareContext& ctx, const luciora_gpu_texture& texture, radray::RDGTextureHandle handle,
                                          const luciora_gpu_texture_sampling& sampling, bool arrayView, bool srgb) {
    if (texture.Texture) return GetSamplingView(ctx.GetSlot().GetDevice(), *texture.Texture, sampling, arrayView, srgb);
    if (sampling.base_mip || sampling.mip_count > 1) return nullptr;
    return ctx
        .ResolveView(handle, {.Dim = arrayView ? radray::gpu::TextureDimension::Dim2DArray : radray::gpu::TextureDimension::Dim2D,
                              .Format = SamplingFormat(texture.Desc.Format, srgb),
                              .Range = {0, 1, 0, 1,
                                        radray::gpu::IsDepthStencilFormat(texture.Desc.Format) ? radray::gpu::TextureAspect::Depth
                                                                                               : radray::gpu::TextureAspect::Color},
                              .Usage = radray::gpu::TextureViewUsage::Resource})
        .Get();
}

radray::gpu::TextureView* GetSamplingView(radray::gpu::Device& device, radray::GpuTexture& owner, const luciora_gpu_texture_sampling& sampling,
                                          bool arrayView, bool srgb) {
    auto* texture = owner.GetTexture();
    const auto& desc = texture->GetDesc();
    if (sampling.base_mip >= desc.MipLevels || sampling.mip_count > desc.MipLevels - sampling.base_mip) {
        RADRAY_ERR_LOG("Sampling view mip range exceeds texture");
        return nullptr;
    }
    const uint32_t count = sampling.mip_count ? sampling.mip_count : desc.MipLevels - sampling.base_mip;
    auto dimension = desc.Dim;
    if (arrayView && dimension == radray::gpu::TextureDimension::Dim2D) dimension = radray::gpu::TextureDimension::Dim2DArray;
    if (arrayView && dimension == radray::gpu::TextureDimension::Cube) dimension = radray::gpu::TextureDimension::CubeArray;
    const auto format = SamplingFormat(desc.Format, srgb);
    if (format == desc.Format && dimension == desc.Dim && !radray::gpu::IsDepthStencilFormat(desc.Format) && !sampling.base_mip && count == desc.MipLevels) {
        if (auto view = owner.GetDefaultView()) return view.Get();
    }
    return owner
        .GetOrCreateView(device,
                         {
                             .Dim = dimension,
                             .Format = format,
                             .Range = {0, desc.DepthOrArraySize, sampling.base_mip, count,
                                       radray::gpu::IsDepthStencilFormat(desc.Format) ? radray::gpu::TextureAspect::Depth
                                                                                      : radray::gpu::TextureAspect::Color},
                             .Usage = radray::gpu::TextureViewUsage::Resource,
                         })
        .Get();
}

radray::gpu::Sampler* GetTextureSampler(radray::gpu::Device& device, uint32_t bits, const luciora_gpu_texture_sampling& sampling) {
    if ((bits & ~63u) || !std::isfinite(sampling.max_lod) || sampling.max_lod < 0 || !sampling.max_anisotropy ||
        sampling.max_anisotropy > device.GetCapabilities().Limits.MaxSamplerAnisotropy) {
        RADRAY_ERR_LOG("Invalid texture sampler LOD or anisotropy");
        return nullptr;
    }
    // Minecraft's Vulkan sampler keeps a quarter-level range even when mipmaps are disabled.
    const float lod = std::max(0.25f, (bits & 32) ? 0.f : sampling.max_lod);
    return device.GetOrCreateSampler({
                                         .AddressS = (bits & 1) ? radray::gpu::AddressMode::Repeat : radray::gpu::AddressMode::ClampToEdge,
                                         .AddressT = (bits & 2) ? radray::gpu::AddressMode::Repeat : radray::gpu::AddressMode::ClampToEdge,
                                         .AddressR = radray::gpu::AddressMode::ClampToEdge,
                                         .MinFilter = (bits & 4) ? radray::gpu::FilterMode::Linear : radray::gpu::FilterMode::Nearest,
                                         .MagFilter = (bits & 8) ? radray::gpu::FilterMode::Linear : radray::gpu::FilterMode::Nearest,
                                         .MipmapFilter = (bits & 16) ? radray::gpu::FilterMode::Linear : radray::gpu::FilterMode::Nearest,
                                         .LodMax = lod,
                                         .AnisotropyClamp = sampling.max_anisotropy,
                                     })
        .Get();
}

FrameTextureImports::FrameTextureImports(
    radray::RDGBuilder& graph, radray::FrameSlot& slot, const radray::gpu::DeviceLimits& limits)
    : _graph(graph), _slot(slot), _limits(limits), _drawBases(&slot.GetScratchMemoryResource()),
      _cleared(&slot.GetScratchMemoryResource()),
      _textureWrites(&slot.GetScratchMemoryResource()), _stableSamples(&slot.GetScratchMemoryResource()) {}

radray::FrameSlot& FrameTextureImports::Slot() const noexcept { return _slot; }

void FrameTextureImports::RegisterTextureWrite(const radray::GpuTexture* texture) {
    if (texture) _textureWrites.insert(texture);
}

radray::RDGTextureHandle FrameTextureImports::ImportSample(const luciora_gpu_texture& texture) {
    auto* owner = texture.Texture.Get();
    if (!owner || (texture.Flags & (LUCIORA_GPU_TEXTURE_ATTACHMENT | LUCIORA_GPU_TEXTURE_READBACK)) ||
        owner->GetSubmittedStates().UniformState() != radray::gpu::TextureSyncState::ShaderRead(radray::gpu::PipelineStage::VertexShader | radray::gpu::PipelineStage::PixelShader) || _textureWrites.contains(owner)) {
        return Import(&texture);
    }
    // These persistent images are already in the requested state on this queue. The tape and pending uploads account for every write.
    if (_stableSamples.insert(owner).second) {
        if (!_stableOwners) _stableOwners = _slot.Emplace<std::pmr::vector<radray::IntrusivePtr<radray::GpuTexture>>>(&_slot.GetMemoryResource());
        _stableOwners->push_back(texture.Texture);
    }
    return {};
}

radray::RDGTextureHandle FrameTextureImports::Import(const luciora_gpu_texture* texture, bool overwrite) {
    return Import(texture->Texture, overwrite);
}

radray::RDGBufferHandle FrameTextureImports::WorldViewBuffer(uint32_t width, uint32_t height, const luciora_gpu_world_state* fallback) {
    const auto* camera = _view ? _view : fallback;
    if (!_viewBuffer.IsValid() && camera) {
        auto* globals = _slot.Emplace<PerViewUniforms>(WorldViewGlobals::Build(*camera, width, height, _outputWidth, _outputHeight, _frameIndex, _previous, _temporal, &Lighting));
        globals->FogStrength = Scene.FogStrength;
        globals->ViewEffects = Scene.ViewEffects;
        globals->LightCount = Scene.LightCount;
        globals->ClusterWidth = Scene.ClusterWidth;
        globals->ClusterHeight = Scene.ClusterHeight;
        globals->PointEmitters = Scene.PointEmitters;
        globals->PreviousSeconds = Scene.PreviousSeconds;
        globals->PreviousStorm = Scene.PreviousStorm;
        globals->PreviousOffset = Scene.PreviousOffset;
        _viewBuffer = FrameConstantBuffer(_graph, std::as_bytes(std::span{globals, 1}));
    }
    return _viewBuffer;
}

uint64_t FrameTextureImports::PointBufferAlignment() const noexcept { return std::max(uint64_t{16}, _limits.TexelBufferOffsetAlignment); }

radray::RDGBufferHandle FrameTextureImports::EmptyPointIndices() {
    if (!_emptyPointIndices.IsValid()) {
        _emptyPointIndices =
            _graph.CreateDynamicBuffer({.MaxSize = 4, .Usage = radray::gpu::BufferUse::Resource, .Alignment = PointBufferAlignment(), .Residency = radray::DynamicBufferResidency::HostOnly},
                                       radray::RDGUploadSource::Generated(
                                           4, 0u, +[](const uint32_t&, radray::RDGUploadWriteContext& ctx) noexcept {
                                               std::fill(ctx.Bytes.begin(), ctx.Bytes.end(), radray::byte{});
                                               return true;
                                           }));
    }
    return _emptyPointIndices;
}

FrameTextureImports::DrawBaseBinding FrameTextureImports::DrawBaseBuffer(uint32_t first, uint32_t instance) {
    constexpr uint32_t kStride = 256;
    constexpr uint32_t kPageEntries = 256;
    const uint64_t key = (uint64_t(instance) << 32) | first;
    auto [it, fresh] = _drawBases.try_emplace(key);
    if (!fresh) return it->second;
    if (!_drawBaseValues || _drawBaseValues->size() == kPageEntries) {
        _drawBaseValues = _slot.Emplace<std::pmr::vector<uint64_t>>(&_slot.GetMemoryResource());
        _drawBaseValues->reserve(kPageEntries);
        _packedDrawBases = _graph.CreateDynamicBuffer(
            {.MaxSize = kStride * kPageEntries, .Usage = radray::gpu::BufferUse::CBuffer},
            radray::RDGUploadSource::Generated(
                kStride * kPageEntries, _drawBaseValues,
                +[](std::pmr::vector<uint64_t>* const& values, radray::RDGUploadWriteContext& ctx) noexcept {
                    for (size_t i = 0; i < values->size(); ++i)
                        std::memcpy(ctx.Bytes.data() + i * kStride, &(*values)[i], sizeof(uint64_t));
                    return true;
                },
                +[](std::pmr::vector<uint64_t>*& values, radray::RDGUploadPrepareContext&) noexcept { return uint64_t(values->size()) * kStride; }));
    }
    it->second = {_packedDrawBases, uint32_t(_drawBaseValues->size()) * kStride};
    _drawBaseValues->push_back(key);
    return it->second;
}

std::pmr::memory_resource* FrameTextureImports::Scratch() const noexcept {
    return _cleared.get_allocator().resource();
}

radray::RDGTextureHandle FrameTextureImports::Import(
    const radray::IntrusivePtr<radray::GpuTexture>& texture,
    bool overwritesWholeSubresource) {
    const auto handle = _graph.ImportPersistentOwned(texture);
    const auto& desc = texture->GetDesc();
    if (texture->GetSubmittedStates().UniformState() != radray::gpu::TextureSyncState::Undefined() || !_cleared.insert(texture.Get()).second ||
        (overwritesWholeSubresource && desc.ArrayLayers == 1 && desc.MipLevels == 1)) {
        return handle;
    }
    auto zero = +[](const int&, radray::RDGUploadWriteContext& ctx) noexcept {
        std::memset(ctx.Bytes.data(), 0, ctx.Bytes.size());
        return true;
    };
    const auto aspects = radray::gpu::GetTextureFormatAspects(desc.Format);
    for (uint32_t mip = 0; mip < desc.MipLevels; ++mip) {
        const uint32_t width = std::max(1u, desc.Width >> mip);
        const uint32_t height = std::max(1u, desc.Height >> mip);
        const uint64_t bytes = uint64_t(width) * radray::gpu::GetTextureFormatBytesPerPixel(desc.Format);
        for (uint32_t layer = 0; layer < desc.ArrayLayers; ++layer) {
            const radray::RDGAttachmentSlice slice{mip, layer, 1};
            if (desc.Usage & radray::gpu::TextureUse::RenderTarget) {
                _graph.AddClearColor(handle, {{0, 0, 0, 0}}, slice);
            } else if (desc.Usage & radray::gpu::TextureUse::DepthStencilWrite) {
                _graph.AddClearDepthStencil(handle, {0, 0}, slice, true, bool(aspects & radray::gpu::TextureAspect::Stencil));
            } else if (!radray::gpu::IsDepthStencilFormat(desc.Format)) {
                _graph.UploadTexture(handle, {mip, layer, 0, 0, width, height}, radray::RDGTextureUploadSource::Generated(bytes * height, 0, zero));
            } else {
                const uint64_t align = std::max(4u, _limits.TextureDataPitchAlignment);
                const uint64_t size = ((bytes + align - 1) / align) * align * height;
                auto src = _graph.CreateDynamicBuffer(
                    {.MaxSize = size, .Usage = radray::gpu::BufferUse::CopySource, .Alignment = std::max<uint64_t>(4, _limits.TextureDataPlacementAlignment)},
                    radray::RDGUploadSource::Generated(size, 0, zero));
                struct Fill {
                    radray::RDGTextureHandle Dst;
                    radray::RDGBufferHandle Src;
                    radray::gpu::SubresourceRange Range;
                    radray::gpu::Texture* Image{};
                };
                radray::gpu::SubresourceRange range{layer, 1, mip, 1, aspects};
                for (auto aspect : {radray::gpu::TextureAspect::Depth, radray::gpu::TextureAspect::Stencil}) {
                    if (aspects & aspect) {
                        range.Aspects = aspect;
                        _graph.AddCopyPass(
                                  "Initialize depth plane",
                                  Fill{handle, src, range},
                                  +[](const Fill& fill, radray::RDGCopyPassContext& ctx) noexcept {
                                      auto sliceBuf = ctx.ResolveBuffer(fill.Src);
                                      ctx.GetCommandBuffer().CopyBufferToTexture(fill.Image, fill.Range, sliceBuf.Buffer.Get(), sliceBuf.Offset);
                                      return ctx.GetCommandBuffer().IsValid();
                                  },
                                  +[](Fill& fill, radray::RDGPrepareContext& ctx) noexcept {
                                      fill.Image = &ctx.Resolve(fill.Dst);
                                      return true;
                                  })
                            .ReadBuffer(src)
                            .WriteTexture(handle);
                    }
                }
            }
        }
    }
    return handle;
}
bool ValidateTextureDesc(const radray::gpu::GpuDeviceCapabilities& caps, const luciora_gpu_texture_desc& desc) {
    uint32_t levels = 1;
    for (uint32_t side = std::max(desc.width, desc.height); side > 1; side >>= 1) ++levels;
    if (desc.struct_size != sizeof(desc) || desc.reserved || ToTextureFormat(desc.format) == radray::gpu::TextureFormat::UNKNOWN ||
        !desc.width || !desc.height || !desc.array_layers || desc.array_layers > caps.Limits.MaxTextureArrayLayers || (desc.flags & ~7u) ||
        ((desc.flags & LUCIORA_GPU_TEXTURE_CUBE) && (desc.array_layers % 6 || desc.width != desc.height)) ||
        desc.width > caps.Limits.MaxTexture2DDimension ||
        desc.height > caps.Limits.MaxTexture2DDimension || !desc.mip_levels || desc.mip_levels > levels) {
        RADRAY_ERR_LOG("Invalid texture descriptor: size={}x{} mips={} format={}", desc.width, desc.height, desc.mip_levels, uint32_t(desc.format));
        return false;
    }
    return true;
}

bool PrepareTextureUpload(const luciora_gpu_texture& handle, const luciora_gpu_texture_upload_desc& desc, PendingTextureUpload& pending) {
    const auto& texture = handle.Desc;
    if (!handle.Texture || desc.struct_size != sizeof(desc) || !desc.pixels || desc.array_layer >= texture.ArrayLayers || desc.mip_level >= texture.MipLevels || !desc.width || !desc.height) {
        RADRAY_ERR_LOG("Invalid upload descriptor or missing texture: mip={}", desc.mip_level);
        return false;
    }
    const uint32_t width = std::max(1u, texture.Width >> desc.mip_level);
    const uint32_t height = std::max(1u, texture.Height >> desc.mip_level);
    if (radray::gpu::IsDepthStencilFormat(texture.Format)) {
        RADRAY_ERR_LOG("CPU depth texture upload is unsupported");
        return false;
    }
    const uint64_t rowBytes = uint64_t(desc.width) * radray::gpu::GetTextureFormatBytesPerPixel(texture.Format);
    const uint64_t pitch = desc.row_pitch ? desc.row_pitch : rowBytes;
    if (uint64_t(desc.x) + desc.width > width || uint64_t(desc.y) + desc.height > height || pitch < rowBytes ||
        desc.byte_size < pitch * (desc.height - 1) + rowBytes) {
        RADRAY_ERR_LOG(
            "Texture upload region, row pitch or byte size is invalid: mip={} region={},{},{}x{} row_pitch={} byte_size={}",
            desc.mip_level, desc.x, desc.y, desc.width, desc.height, pitch, desc.byte_size);
        return false;
    }
    pending.Target = handle.Texture;
    pending.Desc = desc;
    pending.Desc.texture = nullptr;
    pending.Bytes.resize(size_t(rowBytes * desc.height));
    for (uint32_t row = 0; row < desc.height; ++row) {
        std::memcpy(pending.Bytes.data() + rowBytes * row, static_cast<const radray::byte*>(desc.pixels) + pitch * row, size_t(rowBytes));
    }
    pending.Desc.pixels = nullptr;
    pending.Desc.row_pitch = uint32_t(rowBytes);
    pending.Desc.byte_size = pending.Bytes.size();
    return true;
}

uint32_t FrameTextureImports::ViewFrame() const noexcept { return _frameIndex; }

void FrameTextureImports::SetWorldView(const luciora_gpu_world_state* view, uint32_t outputWidth, uint32_t outputHeight, uint32_t frameIndex, const float* previous, bool temporal, uint32_t shadowResolution) {
    _outputWidth = outputWidth;
    _outputHeight = outputHeight;
    _frameIndex = frameIndex;
    _previous = previous;
    _temporal = temporal;
    ShadowResolution = shadowResolution;
    Lighting = view ? UrpLighting::Evaluate(*view, shadowResolution) : UrpLighting{};
    _view = view;
    _viewBuffer = {};
}
}  // namespace luciora
