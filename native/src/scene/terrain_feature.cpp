#include <luciora/scene/terrain_feature.h>
#include <luciora/scene/world_color.h>

#include <algorithm>
#include <bit>
#include <cstring>

#include <radray/inline_vector.h>
#include <radray/profiler.h>
#include <luciora/scene/world_features.h>

namespace luciora {
bool SubmitTerrainDrawBatches(
    radray::gpu::GraphicsCommandEncoder& encoder,
    std::span<const TerrainDrawBatch> batches,
    std::span<const radray::gpu::DrawIndexedIndirectArguments> arguments,
    const TerrainSubmitParams& params) noexcept {
    radray::gpu::GraphicsPipelineState* boundPso = nullptr;
    radray::gpu::Buffer* boundVb = nullptr;
    radray::gpu::Buffer* boundIb = nullptr;
    uint32_t boundIbStride = 0;
    for (size_t batchIndex = 0; batchIndex < batches.size(); ++batchIndex) {
        const auto& batch = batches[batchIndex];
        if (!batch.ArgumentCount) continue;
        if (!batch.VertexBuffer || !batch.IndexBuffer ||
            uint64_t(batch.FirstArgument) + batch.ArgumentCount > arguments.size()) {
            return false;
        }
        auto* pso = batch.VertexStride == 24u ? params.CompactPipeline : params.RegularPipeline;
        if (!pso) return false;
        if (pso != boundPso) {
            encoder.BindGraphicsPipelineState(pso);
            if (!params.Push.empty() && !encoder.SetPushConstants(params.PushId, 0, {params.Push.data(), params.Push.size()})) return false;
            boundPso = pso;
            boundVb = nullptr;
            for (uint32_t group = 0; group < params.ParameterSets.size(); ++group) {
                if (params.ParameterSets[group]) {
                    encoder.BindShaderParameterSet(group, params.ParameterSets[group]);
                }
            }
            if (params.InstanceSlice.Buffer) {
                const radray::gpu::VertexBufferBinding instBinding{batch.VertexStride == 16 ? 0u : 1u, FrameVertexView(params.InstanceSlice)};
                encoder.BindVertexBuffers({&instBinding, 1});
            }
        }
        auto* vb = batch.VertexBuffer->GetBuffer();
        if (batch.VertexStride == 16) {
            if (!params.PackedSets.empty()) encoder.BindShaderParameterSet(0, params.PackedSets[batchIndex]);
        } else if (vb != boundVb) {
            const radray::gpu::VertexBufferBinding vbBinding{0, radray::gpu::VertexBufferView{vb, 0, batch.VertexBuffer->GetDesc().Size}};
            encoder.BindVertexBuffers({&vbBinding, 1});
            boundVb = vb;
        }
        auto* ib = batch.IndexBuffer->GetBuffer();
        if (ib != boundIb || batch.IndexStride != boundIbStride) {
            encoder.BindIndexBuffer(radray::gpu::IndexBufferView{ib, 0u, batch.IndexStride});
            boundIb = ib;
            boundIbStride = batch.IndexStride;
        }
        const bool canBatchIndirect = params.UseIndirect &&
                                      params.IndirectSlice.Buffer &&
                                      (!batch.HasNonZeroFirstInstance || params.SupportsIndirectFirstInstance) &&
                                      params.MaxDrawIndirectCount > 0;
        if (canBatchIndirect) {
            const uint64_t endByte = (uint64_t(batch.FirstArgument) + batch.ArgumentCount) * sizeof(radray::gpu::DrawIndexedIndirectArguments);
            if (endByte > params.IndirectSlice.Size) return false;
            uint32_t done = 0;
            while (done < batch.ArgumentCount) {
                const uint32_t chunk = std::min(batch.ArgumentCount - done, params.MaxDrawIndirectCount);
                const uint64_t byteOffset = params.IndirectSlice.Offset +
                                            (uint64_t(batch.FirstArgument) + done) * sizeof(radray::gpu::DrawIndexedIndirectArguments);
                encoder.DrawIndexedIndirect(params.IndirectSlice.Buffer.Get(), byteOffset, chunk);
                done += chunk;
            }
        } else {
            for (uint32_t i = 0; i < batch.ArgumentCount; ++i) {
                const auto& arg = arguments[batch.FirstArgument + i];
                encoder.DrawIndexed(arg.IndexCount, arg.InstanceCount, arg.FirstIndex, arg.VertexOffset, arg.FirstInstance);
            }
        }
    }
    return encoder.IsValid();
}

radray::RDGBufferHandle TerrainView::Constants(radray::RDGBuilder& graph, uint32_t width, uint32_t height, bool linearWorld) {
    if (width == AtlasWidth && height == AtlasHeight && linearWorld == LinearConstants) return ConstantsBuffer;
    AtlasWidth = width;
    AtlasHeight = height;
    LinearConstants = linearWorld;
    struct Source {
        const lc_terrain_view_desc* Parameters;
        uint32_t Width;
        uint32_t Height;
        bool Linear;
    };
    ConstantsBuffer = graph.CreateDynamicBuffer(
        {.MaxSize = 256, .Usage = radray::gpu::BufferUse::CBuffer},
        radray::RDGUploadSource::Generated(
            256,
            Source{&Frame.Parameters, width, height, linearWorld},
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
                    uint32_t Padding[8];
                } data{};
                static_assert(sizeof(ConstantsData) == 256 && offsetof(ConstantsData, Fade) == 208);
                const auto& p = *source.Parameters;
                std::copy_n(p.projection, 16, data.Projection);
                std::copy_n(p.view, 16, data.View);
                std::copy_n(p.camera_block, 3, data.Block);
                data.Block[3] = (p.flags & LC_FRAME_RGSS) != 0;
                std::copy_n(p.camera_fraction, 3, data.Fraction);
                std::copy_n(p.fog_color, 4, data.Fog);
                if (source.Linear) DecodeWorldRgb(data.Fog);
                std::copy_n(p.fog_distances, 4, data.Distances);
                data.Atlas[0] = float(source.Width);
                data.Atlas[1] = float(source.Height);
                data.Atlas[2] = 1.f / data.Atlas[0];
                data.Atlas[3] = 1.f / data.Atlas[1];
                data.Fade[0] = p.fade_now_ms;
                data.Fade[1] = p.fade_duration_ms;
                data.Fade[2] = std::bit_cast<uint32_t>(p.fade_duration_ms ? 1.f / float(p.fade_duration_ms) : 0.f);
                std::memcpy(ctx.Bytes.data(), &data, sizeof(data));
                return true;
            }));
    return ConstantsBuffer;
}

void TerrainView::Import(radray::RDGBuilder& graph) {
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
        const auto size = Frame.LogicalBytes[layer];
        if (!size) continue;
        LogicalInstances[layer] = graph.CreateDynamicBuffer(
            {.MaxSize = size, .Usage = radray::gpu::BufferUse::Vertex, .Residency = StreamResidency(size)},
            radray::RDGUploadSource::Generated(size, Frame.LogicalInstances[layer], +[](const std::span<const TerrainFrame::LogicalRecord>& records, radray::RDGUploadWriteContext& ctx) noexcept {
                    size_t next = 0;
                    for (const auto& item : records) {
                        const size_t at = size_t(item.Slot) * sizeof(item.Value);
                        if (at > next) std::memset(ctx.Bytes.data() + next, 0, at - next);
                        std::memcpy(ctx.Bytes.data() + at, &item.Value, sizeof(item.Value));
                        next = at + sizeof(item.Value);
                    }
                    if (next < ctx.Bytes.size()) std::memset(ctx.Bytes.data() + next, 0, ctx.Bytes.size() - next);
                    return true; }));
        auto quads = std::as_bytes(Frame.OriginalQuads[layer]);
        OriginalQuads[layer] = graph.CreateDynamicBuffer(
            {.MaxSize = quads.size(), .Usage = radray::gpu::BufferUse::Resource, .Alignment = std::max<uint64_t>(4, Capabilities->Limits.TexelBufferOffsetAlignment), .Residency = StreamResidency(quads.size())}, radray::RDGUploadSource::BorrowedBytes(quads));
    }
    if (UseIndirect) {
        for (uint32_t layer = 0; layer < 3; ++layer) {
            const auto& args = Draws->Layers[layer].IndexedArguments;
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

bool TerrainFeature::Decode(std::pmr::memory_resource& memory, const lc_world_terrain& terrain, uint32_t stage,
                            std::span<const lc_world_target> inputs, std::span<TerrainView> views,
                            lc_renderer* owner, const RasterPassTargets& targets, const radray::Rect& area, ImmediatePipeline* selected) {
    if (stage > OitAccumulate) return false;
    const auto& scissor = terrain.scissors[stage];
    if (terrain.view_index >= views.size() || scissor.x < area.X || scissor.y < area.Y ||
        uint64_t(scissor.x) + scissor.width > uint64_t(area.X) + area.Width ||
        uint64_t(scissor.y) + scissor.height > uint64_t(area.Y) + area.Height) return false;
    View = &views[terrain.view_index];
    Stage = stage;
    _colors = targets.Formats;
    LinearWorld = targets.LinearWorld;
    Scissor = {scissor.x, scissor.y, scissor.width, scissor.height};
    const lc_world_terrain_sampler* materials[]{&terrain.atlas, &terrain.light};
    for (uint32_t i = 0; i < 2; ++i) {
        const auto& material = *materials[i];
        const auto* image = ResolveHandle(owner, material.texture);
        if (!image || material.reserved || image->Desc.ArrayLayers != 1 || radray::gpu::IsDepthStencilFormat(image->Desc.Format) ||
            !material.sampling.mip_count || uint64_t(material.sampling.base_mip) + material.sampling.mip_count > image->Desc.MipLevels) return false;
        Materials[i] = {image, material.sampling, material.sampler_flags, {}};
    }
    const uint32_t required = Stage == OitTransmittance ? 1 : Stage == OitAccumulate ? 3
                                                                                     : 0;
    if (inputs.size() < required) return false;
    for (uint32_t i = 0; i < required; ++i) {
        auto* image = ResolveHandle(owner, inputs[i].texture);
        if (!image || inputs[i].mip >= image->Desc.MipLevels || inputs[i].layer || image->Desc.ArrayLayers != 1) return false;
        Sources[i] = image;
        Mips[i] = inputs[i].mip;
    }
    _planMemory = &memory;
    const auto& override = terrain.stages[Stage];
    if (override.pipeline) {
        const auto& bindings = override.bindings;
        const auto entries = std::as_bytes(std::span(bindings.entries, bindings.count));
        const uint32_t layer = std::min(Stage, uint32_t(Translucent));
        if (!(View->Frame.Parameters.flags & ((LC_FRAME_TERRAIN_COMPAT_SOLID | LC_FRAME_TERRAIN_LOGICAL_SOLID) << layer))) return false;
        Compat = FrameArray<ShaderResourceBindings>(memory, 1).data();
        if (!Compat->Decode(memory, override.pipeline, Scissor, bindings.count, bindings.push_bytes, entries,
                            std::as_bytes(std::span(bindings.push, bindings.push_bytes)), owner, targets, area, selected)) return false;
        if (!Compat->Pipeline->SupportsResidentTerrain()) return false;
        if (Compat->Pipeline->UsesTerrainDrawIds() && !(View->Frame.Parameters.flags & (LC_FRAME_TERRAIN_LOGICAL_SOLID << layer))) return false;
    }
    return true;
}

void TerrainFeature::Import(radray::RDGBuilder& graph, FrameTextureImports& imports) {
    const uint32_t layer = std::min(Stage, uint32_t(Translucent));
    InstanceInput = Compat && Compat->Pipeline->UsesTerrainDrawIds() ? View->LogicalInstances[layer] : View->Instances;
    if (Compat && Compat->Pipeline->Program->OriginalQuads) QuadInput = View->OriginalQuads[layer];
    const auto& layerData = View->Draws->Layers[layer];
    if (layerData.RecordCount) {
        radray::InlineVector<radray::RDGBufferHandle, 16> vertexHandles;
        radray::InlineVector<radray::RDGBufferHandle, 16> indexHandles;
        const auto appendUnique = [](auto& list, radray::RDGBufferHandle handle) {
            if (!handle.IsValid()) return;
            for (auto existing : list) {
                if (existing.Index == handle.Index) return;
            }
            list.push_back(handle);
        };
        PackedReads = FrameArray<radray::RDGBufferHandle>(*_planMemory, layerData.Batches.size());
        if (Compat && Compat->Pipeline->Program->PackedTerrain) PackedSets = FrameArray<radray::gpu::ShaderParameterSet*>(*_planMemory, PackedReads.size());
        for (size_t i = 0; i < layerData.Batches.size(); ++i) {
            const auto& batch = layerData.Batches[i];
            if (batch.VertexStride == 16) PackedReads[i] = graph.ImportPersistentOwned(batch.VertexBuffer);
            else if (batch.VertexBuffer) appendUnique(vertexHandles, graph.ImportPersistentOwned(batch.VertexBuffer));
            if (batch.IndexBuffer) appendUnique(indexHandles, graph.ImportPersistentOwned(batch.IndexBuffer));
        }
        VertexReads = FrameArray<radray::RDGBufferHandle>(*_planMemory, vertexHandles.size());
        std::copy(vertexHandles.begin(), vertexHandles.end(), VertexReads.begin());
        IndexReads = FrameArray<radray::RDGBufferHandle>(*_planMemory, indexHandles.size());
        std::copy(indexHandles.begin(), indexHandles.end(), IndexReads.begin());
        const auto& atlas = Materials[0];
        FrameConstants = View->Constants(
            graph,
            std::max(1u, atlas.Image->Desc.Width >> atlas.Sampling.base_mip),
            std::max(1u, atlas.Image->Desc.Height >> atlas.Sampling.base_mip), LinearWorld && !Compat);
    }
    if (Compat) {
        Compat->Import(graph, imports);
        return;
    }
    for (auto& m : Materials) m.Handle = imports.ImportSample(*m.Image);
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
    for (auto handle : VertexReads) pass.ReadBuffer(handle, radray::gpu::BufferState::Vertex);
    for (auto handle : PackedReads) if (handle.IsValid()) pass.ReadBuffer(handle, radray::gpu::BufferState::ShaderRead);
    for (auto handle : IndexReads) pass.ReadBuffer(handle, radray::gpu::BufferState::Index);
    if (Compat) {
        Compat->Declare(pass);
        return;
    }
    for (const auto& m : Materials) {
        if (m.Handle.IsValid()) pass.ReadTexture(m.Handle);
    }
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
    InstanceSlice.Size = logical ? View->Frame.LogicalBytes[layer] : View->Frame.Instances.size_bytes();
    if (View->UseIndirect) {
        const auto base = ctx.ResolveBuffer(View->IndirectByLayer[layer]);
        IndirectSlice = {base.Buffer, base.Offset, layerData.IndirectSize};
    }
    bool hasRegular = false;
    bool hasCompact = false;
    for (const auto& batch : layerData.Batches) {
        if (!batch.ArgumentCount) continue;
        if (batch.VertexStride == 24u)
            hasCompact = true;
        else
            hasRegular = true;
    }
    if (Compat) {
        if (Compat->Pipeline->Program->PackedTerrain) {
            for (size_t i = 0; i < PackedReads.size(); ++i) {
                if (!Compat->Prepare(ctx, depth, FrameConstants, QuadInput, PackedReads[i])) return false;
                PackedSets[i] = Compat->Sets[0];
            }
        } else if (!Compat->Prepare(ctx, depth, FrameConstants, QuadInput)) return false;
        RegularPipeline = hasRegular ? Compat->Pso : nullptr;
        CompactPipeline = hasCompact ? Compat->Pipeline->Resolve(depth, *Compat->Targets, true) : nullptr;
        if ((hasRegular && !RegularPipeline) || (hasCompact && !CompactPipeline)) return false;
        for (size_t i = 0; i < ParameterSets.size(); ++i) ParameterSets[i] = Compat->Sets[i];
        Active = true;
        return true;
    }
    const auto* mesh = LinearWorld ? View->Mesh->LinearWorld() : View->Mesh;
    if (!mesh) return false;
    RegularPipeline = hasRegular ? mesh->Pipeline(Stage, View->Draws->Wireframe, false, _colors, depth) : nullptr;
    CompactPipeline = hasCompact ? mesh->Pipeline(Stage, View->Draws->Wireframe, true, _colors, depth) : nullptr;
    if ((hasRegular && !RegularPipeline) || (hasCompact && !CompactPipeline)) return false;
    auto& device = slot.GetDevice();
    const auto groups = mesh->Groups(View->Draws->Wireframe && Stage <= Translucent ? Solid : Stage);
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
                    view = GetSamplingView(ctx, *m.Image, m.Handle, m.Sampling, false, LinearWorld);
                } else {
                    const uint32_t source = input == I::Coeff0 ? 1 : input == I::Coeff1 ? 2
                                                                                        : 0;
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
    RADRAY_PROFILE_SCOPE_N("Luciora.Terrain.Record");
    enc.SetScissor(Scissor);
    enc.SetStencilReference(0u);
    const uint32_t layer = std::min(Stage, uint32_t(Translucent));
    const auto& layerData = View->Draws->Layers[layer];
    const TerrainSubmitParams params{
        .RegularPipeline = RegularPipeline,
        .CompactPipeline = CompactPipeline,
        .ParameterSets = ParameterSets,
        .InstanceSlice = InstanceSlice,
        .IndirectSlice = IndirectSlice,
        .PackedSets = PackedSets,
        .Push = Compat ? Compat->Push : std::span<const radray::byte>{},
        .PushId = Compat ? Compat->Pipeline->Program->PushId : 0,
        .UseIndirect = View->UseIndirect,
        .SupportsIndirectFirstInstance = View->Capabilities && View->Capabilities->Features.IndirectFirstInstance,
        .MaxDrawIndirectCount = View->IndirectLimit,
    };
    return SubmitTerrainDrawBatches(enc, layerData.Batches, layerData.IndexedArguments, params);
}
}  // namespace luciora
