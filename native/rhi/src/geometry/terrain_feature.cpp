#include <luciora/geometry/terrain_feature.h>

#include <algorithm>
#include <bit>
#include <cstring>

#include <radray/inline_vector.h>
#include <radray/profiler.h>
#include <luciora/geometry/world_features.h>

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
            if (!params.PackedSets.empty()) encoder.BindShaderParameterSet(params.PackedGroup, params.PackedSets[batchIndex]);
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

radray::RDGBufferHandle TerrainView::Parameters(radray::RDGBuilder& graph, uint32_t width, uint32_t height) {
    if (width == AtlasWidth && height == AtlasHeight) return ConstantsBuffer;
    AtlasWidth = width;
    AtlasHeight = height;
    struct ParametersData {
        float Atlas[4];
        uint32_t Fade[4];
    };
    static_assert(sizeof(ParametersData) == 32);
    const auto& p = Frame.Parameters;
    const ParametersData value{{float(width), float(height), 1.f / float(width), 1.f / float(height)},
                               {p.fade_now_ms, p.fade_duration_ms, std::bit_cast<uint32_t>(p.fade_duration_ms ? 1.f / float(p.fade_duration_ms) : 0.f),
                                uint32_t((p.flags & LUCIORA_GPU_FRAME_RGSS) != 0)}};
    ConstantsBuffer = graph.CreateDynamicBuffer(
        {.MaxSize = 256, .Usage = radray::gpu::BufferUse::CBuffer},
        radray::RDGUploadSource::Generated(256, value, +[](const ParametersData& source, radray::RDGUploadWriteContext& ctx) noexcept {
            std::memcpy(ctx.Bytes.data(), &source, sizeof(source));
            std::fill(ctx.Bytes.begin() + sizeof(source), ctx.Bytes.end(), radray::byte{});
            return true; }));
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

bool TerrainFeature::Decode(std::pmr::memory_resource& memory, const luciora_gpu_world_terrain& terrain, uint32_t stage,
                            std::span<TerrainView> views,
                            luciora_gpu_renderer* owner, const RasterPassTargets& targets, const radray::Rect& area, ImmediatePipeline* selected) {
    if (stage > OitAccumulate) return false;
    const auto& scissor = terrain.scissors[stage];
    if (terrain.view_index >= views.size() || scissor.x < area.X || scissor.y < area.Y ||
        uint64_t(scissor.x) + scissor.width > uint64_t(area.X) + area.Width ||
        uint64_t(scissor.y) + scissor.height > uint64_t(area.Y) + area.Height) return false;
    View = &views[terrain.view_index];
    Stage = stage;
    _colors = targets.Formats;
    RenderWidth = targets.Width;
    RenderHeight = targets.Height;
    Scissor = {scissor.x, scissor.y, scissor.width, scissor.height};
    const luciora_gpu_world_terrain_sampler* materials[]{&terrain.atlas, &terrain.light};
    for (uint32_t i = 0; i < 2; ++i) {
        const auto& material = *materials[i];
        const auto* image = ResolveHandle(owner, material.texture);
        if (!image || material.reserved || image->Desc.ArrayLayers != 1 || radray::gpu::IsDepthStencilFormat(image->Desc.Format) ||
            !material.sampling.mip_count || uint64_t(material.sampling.base_mip) + material.sampling.mip_count > image->Desc.MipLevels) return false;
        Materials[i] = {image, material.sampling, material.sampler_flags, {}};
    }
    Tiled = targets.Stage;
    // The diagnostic replays the OIT layer's resident geometry and material bindings.
    // Its coverage shader has no pixel-local inputs and writes a single ordinary target.
    if (Stage >= OitBounds && !Tiled && !(Stage == OitBounds && targets.World && selected && selected->IsWaterCoverage())) return false;
    _planMemory = &memory;
    const auto& override = terrain.stages[Stage];
    if (override.pipeline) {
        const auto& bindings = override.bindings;
        const auto entries = std::as_bytes(std::span(bindings.entries, bindings.count));
        const uint32_t layer = std::min(Stage, uint32_t(Translucent));
        if (!(View->Frame.Parameters.flags & ((LUCIORA_GPU_FRAME_TERRAIN_COMPAT_SOLID | LUCIORA_GPU_FRAME_TERRAIN_LOGICAL_SOLID) << layer))) return false;
        Compat = FrameArray<ShaderResourceBindings>(memory, 1).data();
        if (!Compat->Decode(memory, override.pipeline, Scissor, bindings.count, bindings.push_bytes, entries,
                            std::as_bytes(std::span(bindings.push, bindings.push_bytes)), owner, targets, area, selected)) return false;
        if (!Compat->Pipeline->SupportsResidentTerrain()) return false;
        if (Compat->Pipeline->UsesTerrainDrawIds() && !(View->Frame.Parameters.flags & (LUCIORA_GPU_FRAME_TERRAIN_LOGICAL_SOLID << layer))) return false;
    }
    return true;
}

void TerrainFeature::Import(radray::RDGBuilder& graph, FrameTextureImports& imports) {
    const uint32_t layer = std::min(Stage, uint32_t(Translucent));
    if (!IndirectInput.IsValid()) IndirectInput = View->IndirectByLayer[layer];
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
            if (batch.VertexStride == 16)
                PackedReads[i] = graph.ImportPersistentOwned(batch.VertexBuffer);
            else if (batch.VertexBuffer)
                appendUnique(vertexHandles, graph.ImportPersistentOwned(batch.VertexBuffer));
            if (batch.IndexBuffer) appendUnique(indexHandles, graph.ImportPersistentOwned(batch.IndexBuffer));
        }
        VertexReads = FrameArray<radray::RDGBufferHandle>(*_planMemory, vertexHandles.size());
        std::copy(vertexHandles.begin(), vertexHandles.end(), VertexReads.begin());
        IndexReads = FrameArray<radray::RDGBufferHandle>(*_planMemory, indexHandles.size());
        std::copy(indexHandles.begin(), indexHandles.end(), IndexReads.begin());
        const auto& atlas = Materials[0];
        TerrainConstants = View->Parameters(
            graph,
            std::max(1u, atlas.Image->Desc.Width >> atlas.Sampling.base_mip),
            std::max(1u, atlas.Image->Desc.Height >> atlas.Sampling.base_mip));
        if (!Compat) {
            WorldView.PerView = imports.WorldViewBuffer(RenderWidth, RenderHeight);
            if (Stage <= Translucent || Stage == OitAccumulate) {
                WorldView.ShadowMap = imports.Scene.ShadowMap;
                WorldView.Transmission = imports.Scene.Transmission;
                WorldView.TransmissionMoment = imports.Scene.TransmissionMoment;
                WorldView.CloudExtinction = imports.Scene.CloudExtinction;
                WorldView.GgxEnergy = imports.GgxEnergy;
            }
        }
    }
    if (Compat) {
        Compat->Import(graph, imports);
        return;
    }
    for (auto& m : Materials) m.Handle = imports.ImportSample(*m.Image);
}

template <class Builder>
void TerrainFeature::Declare(Builder& pass) const {
    const uint32_t layer = std::min(Stage, uint32_t(Translucent));
    if (!View->Draws->Layers[layer].RecordCount) return;
    WorldView.Declare(pass);
    pass.ReadBuffer(TerrainConstants, radray::gpu::BufferSyncState::CBuffer()).ReadBuffer(InstanceInput, radray::gpu::BufferSyncState::Vertex());
    if (QuadInput.IsValid()) pass.ReadBuffer(QuadInput, radray::gpu::BufferSyncState::ShaderRead());
    if (View->UseIndirect) pass.ReadBuffer(IndirectInput, radray::gpu::BufferSyncState::Indirect());
    for (auto handle : VertexReads) pass.ReadBuffer(handle, radray::gpu::BufferSyncState::Vertex());
    for (auto handle : PackedReads)
        if (handle.IsValid()) pass.ReadBuffer(handle, radray::gpu::BufferSyncState::ShaderRead());
    for (auto handle : IndexReads) pass.ReadBuffer(handle, radray::gpu::BufferSyncState::Index());
    if (Compat) {
        Compat->Declare(pass);
        return;
    }
    for (const auto& m : Materials) {
        if (m.Handle.IsValid()) pass.ReadTexture(m.Handle);
    }
}
template void TerrainFeature::Declare(radray::RDGRasterPassBuilder&) const;
template void TerrainFeature::Declare(radray::RDGTiledStageBuilder&) const;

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
        const auto base = ctx.ResolveBuffer(IndirectInput);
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
                if (!Compat->Prepare(ctx, depth, TerrainConstants, QuadInput, PackedReads[i])) return false;
                PackedSets[i] = Compat->Sets[Compat->Pipeline->Program->PackedTerrain->GroupSlot];
            }
        } else if (!Compat->Prepare(ctx, depth, TerrainConstants, QuadInput))
            return false;
        RegularPipeline = hasRegular ? Compat->Pso : nullptr;
        CompactPipeline = hasCompact ? Compat->Pipeline->Resolve(depth, *Compat->Targets, true) : nullptr;
        if ((hasRegular && !RegularPipeline) || (hasCompact && !CompactPipeline)) return false;
        for (size_t i = 0; i < ParameterSets.size(); ++i) ParameterSets[i] = Compat->Sets[i];
        if (!PackedSets.empty()) ParameterSets[Compat->Pipeline->Program->PackedTerrain->GroupSlot] = nullptr;
        Active = true;
        return true;
    }
    const auto* mesh = View->Mesh;
    if (!mesh) return false;
    RegularPipeline = hasRegular ? mesh->Pipeline(Stage, View->Draws->Wireframe, false, _colors, depth, Tiled) : nullptr;
    CompactPipeline = hasCompact ? mesh->Pipeline(Stage, View->Draws->Wireframe, true, _colors, depth, Tiled) : nullptr;
    if ((hasRegular && !RegularPipeline) || (hasCompact && !CompactPipeline)) return false;
    auto& device = slot.GetDevice();
    const auto groups = mesh->Groups(View->Draws->Wireframe && Stage <= Translucent ? Solid : Stage, Tiled);
    for (uint32_t group = 0; group < groups.size(); ++group) {
        if (!groups[group].Layout) continue;
        radray::InlineVector<radray::TransientParameterBinding, 8> bindings;
        for (const auto& binding : groups[group].Bindings) {
            using I = TerrainInput;
            const auto input = binding.Input;
            if (input == I::PerView) {
                bindings.push_back(FrameConstantBinding(binding.Id, ctx.ResolveBuffer(WorldView.PerView)));
            } else if (input == I::Parameters) {
                bindings.push_back(FrameConstantBinding(binding.Id, ctx.ResolveBuffer(TerrainConstants)));
            } else if (input == I::LinearSampler) {
                auto* sampler = GetTextureSampler(device, 28u, {0, 1, 1000.f, 1});
                if (!sampler) return false;
                bindings.push_back({binding.Id, 0, sampler});
            } else if (input == I::AtlasSampler || input == I::LightSampler) {
                const auto& m = Materials[input == I::LightSampler ? 1 : 0];
                auto* sampler = GetTextureSampler(device, m.Flags, m.Sampling);
                if (!sampler) return false;
                bindings.push_back({binding.Id, 0, sampler});
            } else {
                radray::gpu::TextureView* view{};
                if (input == I::ShadowMap) {
                    view = WorldViewGlobals::TextureView2D(ctx, WorldView.ShadowMap);
                } else if (input == I::GgxEnergy) {
                    view = WorldViewGlobals::OpaqueView(ctx, WorldView.GgxEnergy);
                } else if (input == I::Transmission) {
                    view = WorldViewGlobals::OpaqueView(ctx, WorldView.Transmission);
                } else if (input == I::TransmissionMoment) {
                    view = WorldViewGlobals::OpaqueView(ctx, WorldView.TransmissionMoment);
                } else if (input == I::CloudExtinction) {
                    view = WorldViewGlobals::OpaqueView(ctx, WorldView.CloudExtinction);
                } else if (input == I::Atlas || input == I::Lightmap) {
                    const auto& m = Materials[input == I::Lightmap ? 1 : 0];
                    view = GetSamplingView(ctx, *m.Image, m.Handle, m.Sampling, false, binding.Srgb);
                } else {
                    if (!Tiled) return false;
                    const uint32_t slotIndex = input == I::Coeff0 ? 2 : input == I::Coeff1 ? 3
                                                                                           : 0;
                    view = ctx.ResolvePixelLocal(slotIndex).Get();
                }
                if (!view) return false;
                bindings.push_back({binding.Id, 0, view});
            }
        }
        EnsureOrderedBindings({bindings.data(), bindings.size()});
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
        .PackedGroup = PackedSets.empty() ? 0u : Compat->Pipeline->Program->PackedTerrain->GroupSlot,
        .Push = Compat ? Compat->Push : std::span<const radray::byte>{},
        .PushId = Compat ? Compat->Pipeline->Program->PushId : 0,
        .UseIndirect = View->UseIndirect,
        .SupportsIndirectFirstInstance = View->Capabilities && View->Capabilities->Features.IndirectFirstInstance,
        .MaxDrawIndirectCount = View->IndirectLimit,
    };
    return SubmitTerrainDrawBatches(enc, layerData.Batches, layerData.IndexedArguments, params);
}
}  // namespace luciora
