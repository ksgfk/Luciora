#include <raynium/terrain_feature.h>

#include <algorithm>
#include <bit>
#include <cstring>

#include <radray/inline_vector.h>
#include <radray/profiler.h>
#include <raynium/raster_records.h>
#include <raynium/world_features.h>

namespace raynium {
bool SubmitPreparedTerrainDirectDraws(
    radray::gpu::GraphicsCommandEncoder& encoder,
    std::span<const radray::VisibleMeshDrawCommand> reps,
    const radray::PreparedMeshPassIndirectDraws& draws,
    const radray::MeshPassSubmitArgs& bindings) noexcept {
    const radray::gpu::GpuDeviceCapabilities direct{};
    return radray::SubmitMeshPassIndirectDraws(encoder, reps, draws, {}, {}, direct, bindings);
}

TerrainView::TerrainView(std::pmr::memory_resource& memory)
    : Uploads(&memory) {}

radray::RDGBufferHandle TerrainView::Constants(radray::RDGBuilder& graph, uint32_t width, uint32_t height) {
    if (width == AtlasWidth && height == AtlasHeight) return ConstantsBuffer;
    AtlasWidth = width;
    AtlasHeight = height;
    struct Source {
        const rn_terrain_view_desc* Parameters;
        radray::gpu::GpuBackend Backend;
        uint32_t Width;
        uint32_t Height;
    };
    ConstantsBuffer = graph.CreateDynamicBuffer(
        {.MaxSize = 256, .Usage = radray::gpu::BufferUse::CBuffer},
        radray::RDGUploadSource::Generated(
            256,
            Source{&Frame.Parameters, Backend, width, height},
            +[](const Source& source, radray::RDGUploadWriteContext& ctx) noexcept {
                struct ConstantsData {
                    float Projection[16];
                    float View[16];
                    int32_t Block[4];
                    float Fraction[4];
                    float Fog[4];
                    float Distances[4];
                    float Atlas[4];
                    uint32_t Fade[4];
                } data{};
                static_assert(sizeof(ConstantsData) == 224 && offsetof(ConstantsData, Fade) == 208);
                const auto& p = *source.Parameters;
                std::copy_n(p.projection, 16, data.Projection);
                std::copy_n(p.view, 16, data.View);
                std::copy_n(p.camera_block, 3, data.Block);
                data.Block[3] = (p.flags & RN_FRAME_RGSS) != 0;
                std::copy_n(p.camera_fraction, 3, data.Fraction);
                data.Fraction[3] = source.Backend == radray::gpu::GpuBackend::Vulkan ? 1.f : -1.f;
                std::copy_n(p.fog_color, 4, data.Fog);
                std::copy_n(p.fog_distances, 4, data.Distances);
                data.Atlas[0] = float(source.Width);
                data.Atlas[1] = float(source.Height);
                data.Atlas[2] = 1.f / data.Atlas[0];
                data.Atlas[3] = 1.f / data.Atlas[1];
                data.Fade[0] = p.fade_now_ms;
                data.Fade[1] = p.fade_duration_ms;
                data.Fade[2] = std::bit_cast<uint32_t>(p.fade_duration_ms ? 1.f / float(p.fade_duration_ms) : 0.f);
                std::memset(ctx.Bytes.data(), 0, ctx.Bytes.size());
                std::memcpy(ctx.Bytes.data(), &data, sizeof(data));
                return true;
            }));
    return ConstantsBuffer;
}

void TerrainView::Import(radray::RDGBuilder& graph, radray::gpu::GpuBackend gpuBackend) {
    Backend = gpuBackend;
    for (auto& upload : Uploads) ImportGeometryUpload(upload, graph);
    Uploads.clear();
    if (!Draws || !Draws->HasAnyDraws) return;
    const auto import = [&](const radray::IntrusivePtr<radray::GpuBuffer>& buffer, bool upload,
                            std::span<const radray::byte> bytes, radray::gpu::BufferUses usage) {
        if (!buffer) {
            return graph.CreateDynamicBuffer(
                {.MaxSize = bytes.size(), .Usage = usage, .Residency = StreamResidency(bytes.size())},
                radray::RDGUploadSource::BorrowedBytes(bytes));
        }
        auto handle = graph.ImportPersistentOwned(buffer);
        if (upload) {
            graph.UploadBuffer(handle, 0, radray::RDGUploadSource::BorrowedBytes(bytes));
            graph.MarkOutput(handle);
        }
        return handle;
    };
    Instances = import(Frame.PersistentInstances, Frame.UploadInstances, std::as_bytes(Frame.Instances), radray::gpu::BufferUse::Vertex);
    for (uint32_t layer = 0; layer < 3; ++layer) {
        if (Frame.LogicalInstances[layer].empty()) continue;
        auto records = std::as_bytes(Frame.LogicalInstances[layer]);
        LogicalInstances[layer] = import({}, false, records, radray::gpu::BufferUse::Vertex);
        auto quads = std::as_bytes(Frame.OriginalQuads[layer]);
        OriginalQuads[layer] = graph.CreateDynamicBuffer(
            {.MaxSize = quads.size(), .Usage = radray::gpu::BufferUse::Resource, .Alignment = std::max<uint64_t>(4, Capabilities->Limits.TexelBufferOffsetAlignment),
             .Residency = StreamResidency(quads.size())}, radray::RDGUploadSource::BorrowedBytes(quads));
    }
    if (UseIndirect) {
        for (uint32_t layer = 0; layer < 3; ++layer) {
            const auto& args = Draws->Layers[layer].Prepared.IndexedArguments;
            if (!args.empty()) {
                IndirectByLayer[layer] = import(
                    Frame.PersistentIndirect[layer],
                    Frame.UploadIndirect[layer],
                    std::as_bytes(std::span(args)),
                    radray::gpu::BufferUse::Indirect);
            }
        }
    }
}

bool TerrainFeature::Decode(std::pmr::memory_resource& memory, std::span<const radray::byte> bytes, std::span<TerrainView> views,
                            rn_renderer* owner, const RasterPassTargets& targets, const radray::Rect& area, ImmediatePipeline* selected) {
    wire::Terrain w{};
    if (bytes.size() < sizeof(w)) return false;
    std::memcpy(&w, bytes.data(), sizeof(w));
    if (w.View >= views.size() || w.Stage > OitAccumulate || w.Scissor.X < area.X || w.Scissor.Y < area.Y ||
        uint64_t(w.Scissor.X) + w.Scissor.Width > uint64_t(area.X) + area.Width ||
        uint64_t(w.Scissor.Y) + w.Scissor.Height > uint64_t(area.Y) + area.Height) {
        return false;
    }
    View = &views[w.View];
    Stage = w.Stage;
    Scissor = w.Scissor;
    for (uint32_t i = 0; i < 2; ++i) {
        const auto& m = w.Materials[i];
        const auto* image = ResolveHandle(owner, m.Id);
        if (!image || image->Desc.ArrayLayers != 1 || radray::gpu::IsDepthStencilFormat(image->Desc.Format) ||
            !m.Sampling.mip_count || uint64_t(m.Sampling.base_mip) + m.Sampling.mip_count > image->Desc.MipLevels) {
            return false;
        }
        Materials[i] = {image, m.Sampling, m.Flags, {}};
    }
    const uint32_t required = Stage == OitTransmittance ? 1 : Stage == OitAccumulate ? 3
                                                                                     : 0;
    for (uint32_t i = 0; i < required; ++i) {
        auto* image = ResolveHandle(owner, w.Ids[i]);
        if (!image || w.Mips[i] >= image->Desc.MipLevels || image->Desc.ArrayLayers != 1) return false;
        Sources[i] = image;
        Mips[i] = w.Mips[i];
    }
    if (bytes.size() > sizeof(w)) {
        auto extra = bytes.subspan(sizeof(w));
        rn_pipeline* pipeline{};
        if (extra.size() < sizeof(pipeline)) return false;
        std::memcpy(&pipeline, extra.data(), sizeof(pipeline));
        extra = extra.subspan(sizeof(pipeline));
        const auto bindings = extra.size() / sizeof(ShaderResourceBindings::Binding);
        const uint32_t layer = std::min(Stage, uint32_t(Translucent));
        if (bindings > 256 || !(View->Frame.Parameters.flags & (RN_FRAME_TERRAIN_COMPAT_SOLID << layer))) return false;
        Compat = FrameArray<ShaderResourceBindings>(memory, 1).data();
        if (!Compat->Decode(memory, pipeline, Scissor, uint32_t(bindings), 0, extra, {}, owner, targets, area, selected)) return false;
        if (!Compat->Pipeline->SupportsResidentTerrain()) return false;
        if (Compat->Pipeline->UsesTerrainDrawIds() && !(View->Frame.Parameters.flags & (RN_FRAME_TERRAIN_LOGICAL_SOLID << layer))) return false;
    }
    return true;
}

void TerrainFeature::Import(radray::RDGBuilder& graph, FrameTextureImports& imports) {
    auto layer = std::min(Stage, uint32_t(Translucent));
    InstanceInput = Compat && Compat->Pipeline->UsesTerrainDrawIds() ? View->LogicalInstances[layer] : View->Instances;
    if (Compat && Compat->Pipeline->Program->OriginalQuads) QuadInput = View->OriginalQuads[layer];
    if (View->Draws->Layers[std::min(Stage, uint32_t(Translucent))].RecordCount) {
        const auto& atlas = Materials[0];
        FrameConstants = View->Constants(
            graph,
            std::max(1u, atlas.Image->Desc.Width >> atlas.Sampling.base_mip),
            std::max(1u, atlas.Image->Desc.Height >> atlas.Sampling.base_mip));
    }
    if (Compat) {
        Compat->Import(graph, imports);
        return;
    }
    for (auto& m : Materials) m.Handle = imports.Import(m.Image);
    for (uint32_t i = 0; i < 3; ++i) {
        if (Sources[i]) Reads[i] = imports.Import(Sources[i]);
    }
}

void TerrainFeature::Declare(radray::RDGRasterPassBuilder& pass) const {
    const uint32_t layer = std::min(Stage, uint32_t(Translucent));
    if (!View->Draws->Layers[layer].RecordCount) return;
    pass.ReadBuffer(FrameConstants, radray::gpu::BufferState::CBuffer).ReadBuffer(InstanceInput, radray::gpu::BufferState::Vertex);
    if (QuadInput.IsValid()) pass.ReadBuffer(QuadInput, radray::gpu::BufferState::ShaderRead);
    if (View->UseIndirect) pass.ReadBuffer(View->IndirectByLayer[layer], radray::gpu::BufferState::Indirect);
    if (Compat) {
        Compat->Declare(pass);
        return;
    }
    for (const auto& m : Materials) pass.ReadTexture(m.Handle);
    for (auto h : Reads) {
        if (h.IsValid()) pass.ReadTexture(h);
    }
}

bool TerrainFeature::Prepare(radray::RDGPrepareContext& ctx, radray::gpu::TextureFormat depth) {
    const uint32_t layer = std::min(Stage, uint32_t(Translucent));
    const auto& layerData = View->Draws->Layers[layer];
    if (!layerData.RecordCount) return true;
    const bool isOitStage = Stage >= OitBounds;
    if (layer == Translucent && isOitStage != View->Draws->Oit) return false;
    auto& slot = ctx.GetSlot();
    const bool logical = Compat && Compat->Pipeline->UsesTerrainDrawIds();
    InstanceSlice = ctx.ResolveBuffer(InstanceInput);
    InstanceSlice.Size = logical ? View->Frame.LogicalInstances[layer].size_bytes() : View->Frame.Instances.size_bytes();
    if (View->UseIndirect) {
        const auto base = ctx.ResolveBuffer(View->IndirectByLayer[layer]);
        IndirectSlice = {base.Buffer, base.Offset, layerData.IndirectSize};
    }
    Reps = Stage >= OitBounds ? View->Draws->OitIndirectReps[Stage - OitBounds] : layerData.IndirectReps;
    if (Compat) {
        if (!Compat->Prepare(ctx, depth, FrameConstants, QuadInput)) return false;
        auto& memory = slot.GetMemoryResource();
        auto commands = FrameArray<radray::MeshDrawCommand>(memory, Reps.size());
        auto reps = FrameArray<radray::VisibleMeshDrawCommand>(memory, Reps.size());
        for (size_t i = 0; i < Reps.size(); ++i) {
            commands[i] = *Reps[i].CachedCommand.Get();
            commands[i].Pipeline = Compat->Pso;
            reps[i] = Reps[i];
            reps[i].CachedCommand = &commands[i];
        }
        Reps = reps;
        for (size_t i = 0; i < ParameterSets.size(); ++i) ParameterSets[i] = Compat->Sets[i];
        Active = true;
        return true;
    }
    auto& device = slot.GetDevice();
    const auto groups = View->Mesh->Groups(View->Draws->Wireframe && Stage <= Translucent ? Solid : Stage);
    for (uint32_t group = 0; group < groups.size(); ++group) {
        if (!groups[group].Layout) continue;
        radray::InlineVector<radray::TransientParameterBinding, 8> bindings;
        for (const auto& binding : groups[group].Bindings) {
            using I = TerrainInput;
            const auto input = binding.Input;
            if (input == I::Frame) {
                bindings.push_back(FrameConstantBinding(binding.Id, ctx.ResolveBuffer(FrameConstants)));
            } else if (input == I::AtlasSampler || input == I::LightSampler) {
                const auto& m = Materials[input == I::LightSampler ? 1 : 0];
                auto* sampler = GetTextureSampler(device, m.Flags, m.Sampling);
                if (!sampler) return false;
                bindings.push_back({binding.Id, 0, sampler});
            } else {
                radray::gpu::TextureView* view{};
                if (input == I::Atlas || input == I::Lightmap) {
                    const auto& m = Materials[input == I::Lightmap ? 1 : 0];
                    view = GetSamplingView(ctx, *m.Image, m.Handle, m.Sampling);
                } else {
                    const uint32_t source = input == I::Coeff0 ? 1 : input == I::Coeff1 ? 2 : 0;
                    if (!Sources[source]) return false;
                    view = GetSamplingView(ctx, *Sources[source], Reads[source], {Mips[source], 1, 0, 1});
                }
                if (!view) return false;
                bindings.push_back({binding.Id, 0, view});
            }
        }
        ParameterSets[group] = slot.AcquireParameterSet(groups[group].Layout, {bindings.data(), bindings.size()}).Get();
        if (!ParameterSets[group]) return false;
    }
    Active = true;
    return true;
}

bool TerrainFeature::Record(radray::gpu::GraphicsCommandEncoder& enc) const {
    if (!Active) return true;
    RADRAY_PROFILE_SCOPE_N("Raynium.Terrain.Record");
    enc.SetScissor(Scissor);
    radray::InlineVector<radray::MeshShaderParameterBinding, 3> passSets;
    for (uint32_t group = 0; group < ParameterSets.size(); ++group)
        if (ParameterSets[group]) passSets.push_back({group, ParameterSets[group]});
    radray::MeshPassSubmitArgs submitArgs{};
    submitArgs.ParameterSets = {passSets.data(), passSets.size()};
    submitArgs.InstanceStream = radray::gpu::VertexBufferBinding{1, FrameVertexView(InstanceSlice)};
    const uint32_t layer = std::min(Stage, uint32_t(Translucent));
    const auto& layerData = View->Draws->Layers[layer];
    if (!View->UseIndirect) return SubmitPreparedTerrainDirectDraws(enc, Reps, layerData.Prepared, submitArgs);
    return radray::SubmitMeshPassIndirectDraws(enc, Reps, layerData.Prepared, IndirectSlice, {}, *View->Capabilities, submitArgs);
}
}  // namespace raynium
