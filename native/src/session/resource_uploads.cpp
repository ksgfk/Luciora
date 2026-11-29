#include <raynium/session/resource_uploads.h>
#include <raynium/tape/immediate_pipeline.h>
#include <raynium/session/frame_upload.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <numeric>
#include <utility>

#include <radray/logger.h>
#include <radray/types.h>

namespace raynium {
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
             "Raynium texture copy",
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
        .ReadTexture(source)
        .WriteTexture(destination);
}

radray::gpu::TextureFormat ToTextureFormat(rn_pixel_format format) noexcept {
    switch (format) {
        case RN_PIXEL_RGBA8: return radray::gpu::TextureFormat::RGBA8_UNORM;
        case RN_PIXEL_R8: return radray::gpu::TextureFormat::R8_UNORM;
        case RN_PIXEL_RGBA16F: return radray::gpu::TextureFormat::RGBA16_FLOAT;
        case RN_PIXEL_RGBA32F: return radray::gpu::TextureFormat::RGBA32_FLOAT;
        case RN_PIXEL_DEPTH32F: return radray::gpu::TextureFormat::D32_FLOAT;
        case RN_PIXEL_R8_SNORM: return radray::gpu::TextureFormat::R8_SNORM;
        case RN_PIXEL_RG8_UNORM: return radray::gpu::TextureFormat::RG8_UNORM;
        case RN_PIXEL_RG8_SNORM: return radray::gpu::TextureFormat::RG8_SNORM;
        case RN_PIXEL_RGBA8_SNORM: return radray::gpu::TextureFormat::RGBA8_SNORM;
        case RN_PIXEL_R16_UNORM: return radray::gpu::TextureFormat::R16_UNORM;
        case RN_PIXEL_R16_SNORM: return radray::gpu::TextureFormat::R16_SNORM;
        case RN_PIXEL_RG16_UNORM: return radray::gpu::TextureFormat::RG16_UNORM;
        case RN_PIXEL_RG16_SNORM: return radray::gpu::TextureFormat::RG16_SNORM;
        case RN_PIXEL_RGBA16_UNORM: return radray::gpu::TextureFormat::RGBA16_UNORM;
        case RN_PIXEL_RGBA16_SNORM: return radray::gpu::TextureFormat::RGBA16_SNORM;
        case RN_PIXEL_R8_UINT: return radray::gpu::TextureFormat::R8_UINT;
        case RN_PIXEL_R8_SINT: return radray::gpu::TextureFormat::R8_SINT;
        case RN_PIXEL_RG8_UINT: return radray::gpu::TextureFormat::RG8_UINT;
        case RN_PIXEL_RG8_SINT: return radray::gpu::TextureFormat::RG8_SINT;
        case RN_PIXEL_RGBA8_UINT: return radray::gpu::TextureFormat::RGBA8_UINT;
        case RN_PIXEL_RGBA8_SINT: return radray::gpu::TextureFormat::RGBA8_SINT;
        case RN_PIXEL_R16_UINT: return radray::gpu::TextureFormat::R16_UINT;
        case RN_PIXEL_R16_SINT: return radray::gpu::TextureFormat::R16_SINT;
        case RN_PIXEL_RG16_UINT: return radray::gpu::TextureFormat::RG16_UINT;
        case RN_PIXEL_RG16_SINT: return radray::gpu::TextureFormat::RG16_SINT;
        case RN_PIXEL_RGBA16_UINT: return radray::gpu::TextureFormat::RGBA16_UINT;
        case RN_PIXEL_RGBA16_SINT: return radray::gpu::TextureFormat::RGBA16_SINT;
        case RN_PIXEL_R32_UINT: return radray::gpu::TextureFormat::R32_UINT;
        case RN_PIXEL_R32_SINT: return radray::gpu::TextureFormat::R32_SINT;
        case RN_PIXEL_RG32_UINT: return radray::gpu::TextureFormat::RG32_UINT;
        case RN_PIXEL_RG32_SINT: return radray::gpu::TextureFormat::RG32_SINT;
        case RN_PIXEL_RGBA32_UINT: return radray::gpu::TextureFormat::RGBA32_UINT;
        case RN_PIXEL_RGBA32_SINT: return radray::gpu::TextureFormat::RGBA32_SINT;
        case RN_PIXEL_R16_FLOAT: return radray::gpu::TextureFormat::R16_FLOAT;
        case RN_PIXEL_RG16_FLOAT: return radray::gpu::TextureFormat::RG16_FLOAT;
        case RN_PIXEL_R32_FLOAT: return radray::gpu::TextureFormat::R32_FLOAT;
        case RN_PIXEL_RG32_FLOAT: return radray::gpu::TextureFormat::RG32_FLOAT;
        case RN_PIXEL_RGB10A2_UNORM: return radray::gpu::TextureFormat::RGB10A2_UNORM;
        case RN_PIXEL_RGB10A2_UINT: return radray::gpu::TextureFormat::RGB10A2_UINT;
        case RN_PIXEL_RG11B10_FLOAT: return radray::gpu::TextureFormat::RG11B10_FLOAT;
        case RN_PIXEL_D32_FLOAT_S8_UINT: return radray::gpu::TextureFormat::D32_FLOAT_S8_UINT;
        case RN_PIXEL_D24_UNORM_S8_UINT: return radray::gpu::TextureFormat::D24_UNORM_S8_UINT;
        case RN_PIXEL_D16_UNORM: return radray::gpu::TextureFormat::D16_UNORM;
        default: return radray::gpu::TextureFormat::UNKNOWN;
    }
}

radray::GpuTextureDescriptor DescribeSceneTexture(const rn_texture_desc& desc) {
    const auto format = ToTextureFormat(desc.format);
    auto dimension = desc.array_layers == 1 ? radray::gpu::TextureDimension::Dim2D : radray::gpu::TextureDimension::Dim2DArray;
    if (desc.flags & RN_TEXTURE_CUBE) dimension = desc.array_layers == 6 ? radray::gpu::TextureDimension::Cube : radray::gpu::TextureDimension::CubeArray;
    auto usage = radray::gpu::TextureUse::CopyDestination | radray::gpu::TextureUse::Resource;
    if (desc.flags & RN_TEXTURE_READBACK) usage |= radray::gpu::TextureUse::CopySource;
    if (desc.flags & RN_TEXTURE_ATTACHMENT) {
        if (radray::gpu::IsDepthStencilFormat(format))
            usage |= radray::gpu::TextureUse::DepthStencilRead | radray::gpu::TextureUse::DepthStencilWrite | radray::gpu::TextureUse::CopySource;
        else
            usage |= radray::gpu::TextureUse::RenderTarget | radray::gpu::TextureUse::CopySource;
    }
    return {.Dim = dimension, .Width = desc.width, .Height = desc.height, .ArrayLayers = desc.array_layers, .MipLevels = desc.mip_levels, .Format = format, .Usage = usage};
}

radray::gpu::TextureView* GetSamplingView(radray::RDGPrepareContext& ctx, const rn_texture& texture, radray::RDGTextureHandle handle,
                                          const rn_texture_sampling& sampling, bool arrayView) {
    if (texture.Texture) return GetSamplingView(ctx.GetSlot().GetDevice(), *texture.Texture, sampling, arrayView);
    if (sampling.base_mip || sampling.mip_count > 1) return nullptr;
    return ctx
        .ResolveView(handle, {.Dim = arrayView ? radray::gpu::TextureDimension::Dim2DArray : radray::gpu::TextureDimension::Dim2D,
                              .Format = texture.Desc.Format,
                              .Range = {0, 1, 0, 1,
                                        radray::gpu::IsDepthStencilFormat(texture.Desc.Format) ? radray::gpu::TextureAspect::Depth
                                                                                               : radray::gpu::TextureAspect::Color},
                              .Usage = radray::gpu::TextureViewUsage::Resource})
        .Get();
}

radray::gpu::TextureView* GetSamplingView(radray::gpu::Device& device, radray::GpuTexture& owner, const rn_texture_sampling& sampling,
                                          bool arrayView) {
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
    if (dimension == desc.Dim && !radray::gpu::IsDepthStencilFormat(desc.Format) && !sampling.base_mip && count == desc.MipLevels) {
        if (auto view = owner.GetDefaultView()) return view.Get();
    }
    return owner
        .GetOrCreateView(device,
                         {
                             .Dim = dimension,
                             .Format = desc.Format,
                             .Range = {0, desc.DepthOrArraySize, sampling.base_mip, count,
                                       radray::gpu::IsDepthStencilFormat(desc.Format) ? radray::gpu::TextureAspect::Depth
                                                                                      : radray::gpu::TextureAspect::Color},
                             .Usage = radray::gpu::TextureViewUsage::Resource,
                         })
        .Get();
}

radray::gpu::Sampler* GetTextureSampler(radray::gpu::Device& device, uint32_t bits, const rn_texture_sampling& sampling) {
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
      _cleared(&slot.GetScratchMemoryResource()), _local(&slot.GetScratchMemoryResource()),
      _textureWrites(&slot.GetScratchMemoryResource()), _stableSamples(&slot.GetScratchMemoryResource()) {}

void FrameTextureImports::RegisterTextureWrite(const radray::GpuTexture* texture) {
    if (texture) _textureWrites.insert(texture);
}

radray::RDGTextureHandle FrameTextureImports::ImportSample(const rn_texture& texture) {
    auto* owner = texture.Texture.Get();
    if (!owner || (texture.Flags & (RN_TEXTURE_ATTACHMENT | RN_TEXTURE_READBACK)) ||
        owner->GetSubmittedState() != radray::gpu::TextureState::ShaderRead || _textureWrites.contains(owner)) {
        return Import(&texture);
    }
    // These persistent images are already in the requested state on this queue. The tape and pending uploads account for every write.
    if (_stableSamples.insert(owner).second) {
        if (!_stableOwners) _stableOwners = _slot.Emplace<radray::vector<radray::IntrusivePtr<radray::GpuTexture>>>();
        _stableOwners->push_back(texture.Texture);
    }
    return {};
}

radray::RDGTextureHandle FrameTextureImports::Import(const rn_texture* texture, bool overwrite) {
    if (texture->Texture) return Import(texture->Texture, overwrite);
    auto [it, fresh] = _local.try_emplace(texture);
    if (fresh) {
        const auto& desc = texture->Desc;
        it->second = _graph.CreateTexture({.Dim = desc.Dim, .Width = desc.Width, .Height = desc.Height, .DepthOrArraySize = 1, .MipLevels = 1, .SampleCount = 1, .Format = desc.Format, .Usage = desc.Usage});
        if (!overwrite) {
            if (radray::gpu::IsDepthStencilFormat(desc.Format))
                _graph.AddClearDepthStencil(it->second, {0, 0}, true, bool(radray::gpu::GetTextureFormatAspects(desc.Format) & radray::gpu::TextureAspect::Stencil));
            else
                _graph.AddClearColor(it->second, {});
        }
    }
    return it->second;
}

radray::RDGBufferHandle FrameTextureImports::WorldViewBuffer() {
    if (!_viewBuffer.IsValid() && _view) _viewBuffer = FrameConstantBuffer(_graph, std::as_bytes(std::span{_view, 1}));
    return _viewBuffer;
}

uint64_t FrameTextureImports::PointBufferAlignment() const noexcept { return std::max(uint64_t{16}, _limits.StorageBufferOffsetAlignment); }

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
        _drawBaseValues = _slot.Emplace<radray::vector<uint64_t>>();
        _drawBaseValues->reserve(kPageEntries);
        _packedDrawBases = _graph.CreateDynamicBuffer(
            {.MaxSize = kStride * kPageEntries, .Usage = radray::gpu::BufferUse::CBuffer},
            radray::RDGUploadSource::Generated(
                kStride * kPageEntries, _drawBaseValues,
                +[](radray::vector<uint64_t>* const& values, radray::RDGUploadWriteContext& ctx) noexcept {
                    std::memset(ctx.Bytes.data(), 0, ctx.Bytes.size());
                    for (size_t i = 0; i < values->size(); ++i)
                        std::memcpy(ctx.Bytes.data() + i * kStride, &(*values)[i], sizeof(uint64_t));
                    return true;
                },
                +[](radray::vector<uint64_t>*& values, radray::RDGUploadPrepareContext&) noexcept { return uint64_t(values->size()) * kStride; }));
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
    if (texture->GetSubmittedState() != radray::gpu::TextureState::Undefined || !_cleared.insert(texture.Get()).second ||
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
bool ValidateTextureDesc(const radray::gpu::GpuDeviceCapabilities& caps, const rn_texture_desc& desc) {
    uint32_t levels = 1;
    for (uint32_t side = std::max(desc.width, desc.height); side > 1; side >>= 1) ++levels;
    if (desc.struct_size != sizeof(desc) || desc.reserved || ToTextureFormat(desc.format) == radray::gpu::TextureFormat::UNKNOWN ||
        !desc.width || !desc.height || !desc.array_layers || desc.array_layers > caps.Limits.MaxTextureArrayLayers || (desc.flags & ~15u) ||
        ((desc.flags & RN_TEXTURE_FRAME_LOCAL) && (!(desc.flags & RN_TEXTURE_ATTACHMENT) || desc.array_layers != 1 || desc.mip_levels != 1)) ||
        ((desc.flags & RN_TEXTURE_CUBE) && (desc.array_layers % 6 || desc.width != desc.height)) ||
        desc.width > caps.Limits.MaxTexture2DDimension ||
        desc.height > caps.Limits.MaxTexture2DDimension || !desc.mip_levels || desc.mip_levels > levels) {
        RADRAY_ERR_LOG("Invalid texture descriptor: size={}x{} mips={} format={}", desc.width, desc.height, desc.mip_levels, uint32_t(desc.format));
        return false;
    }
    return true;
}

bool PrepareTextureUpload(const rn_texture& handle, const rn_texture_upload_desc& desc, PendingTextureUpload& pending) {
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

PendingResourceOps::PendingResourceOps() = default;
PendingResourceOps::~PendingResourceOps() = default;
PendingResourceOps::PendingResourceOps(PendingResourceOps&&) noexcept = default;
PendingResourceOps& PendingResourceOps::operator=(PendingResourceOps&&) noexcept = default;

void PendingResourceOps::AddUploads(radray::RDGBuilder& graph, FrameTextureImports& imports, std::span<const ShadowWrite> shadows) {
    for (auto& upload : BufferUploads) {
        auto target = graph.ImportPersistentOwned(upload.Target);
        graph.UploadBuffer(target, 0, radray::RDGUploadSource::OwnedBytes(std::move(upload.Bytes)));
        graph.MarkOutput(target);
    }
    for (auto& write : shadows) {
        auto target = graph.ImportPersistentOwned(write.Target);
        graph.UploadBuffer(target, write.Offset, radray::RDGUploadSource::BorrowedBytes(write.Bytes));
        graph.MarkOutput(target);
    }
    for (auto& upload : TextureUploads) {
        imports.RegisterTextureWrite(upload.Target.Get());
        const auto& desc = upload.Target->GetDesc();
        const auto target = imports.Import(upload.Target, upload.Desc.width == desc.Width && upload.Desc.height == desc.Height);
        const radray::gpu::TextureRegion2D region{upload.Desc.mip_level, upload.Desc.array_layer, upload.Desc.x, upload.Desc.y, upload.Desc.width, upload.Desc.height};
        graph.UploadTexture(target, region, radray::RDGTextureUploadSource::OwnedBytes(std::move(upload.Bytes), upload.Desc.row_pitch));
        graph.MarkOutput(target);
    }
}

void PendingResourceOps::Clear() noexcept {
    TextureUploads.clear();
    BufferUploads.clear();
    RemovedModelMeshes.clear();
    MaterialChanges.clear();
}

void FrameTextureImports::SetWorldView(const rn_world_state* view) {
    _view = view;
    _viewBuffer = {};
}
}  // namespace raynium
