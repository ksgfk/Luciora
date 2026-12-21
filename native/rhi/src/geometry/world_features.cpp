#include <luciora/geometry/world_features.h>

#include <algorithm>
#include <cstring>

#include <radray/logger.h>
#include <luciora/graph/frame_upload.h>

namespace luciora {
ShaderResourceBindings::Binding ShaderResourceBindings::ReadBinding(const radray::byte* base, size_t index) noexcept {
    Binding b{};
    std::memcpy(&b, base + index * sizeof(Binding), sizeof(Binding));
    return b;
}

size_t ShaderResourceBindings::BindingCount() const noexcept {
    return Resources.size() + 1;
}

bool ShaderResourceBindings::Decode(
    std::pmr::memory_resource& memory,
    luciora_gpu_pipeline* pipelineId,
    const radray::Rect& scissorRect,
    uint32_t bindingCount,
    uint32_t pushBytes,
    std::span<const radray::byte> bindingSpan,
    std::span<const radray::byte> pushData,
    luciora_gpu_renderer* owner,
    const RasterPassTargets& targets,
    const radray::Rect& area, ImmediatePipeline* selected) {
    if (bindingCount > 256 || pushBytes % 4 || bindingSpan.size() != uint64_t(bindingCount) * sizeof(Binding) ||
        pushData.size() < pushBytes || scissorRect.X < area.X || scissorRect.Y < area.Y ||
        uint64_t(scissorRect.X) + scissorRect.Width > uint64_t(area.X) + area.Width ||
        uint64_t(scissorRect.Y) + scissorRect.Height > uint64_t(area.Y) + area.Height) {
        return false;
    }
    auto* handle = ResolveHandle(owner, pipelineId);
    Pipeline = handle ? (selected ? selected : handle->Impl.get()) : nullptr;
    if (Pipeline) Pipeline = Pipeline->SelectStage(targets);
    if (!Pipeline || !Pipeline->ResolveProgram() || Pipeline->Program->DrawBasesLayout || !Pipeline->Accepts(targets)) return false;
    Targets = &targets;
    Scissor = scissorRect;
    bindingSpan = Pipeline->Program->RouteWorldBindings(memory, bindingSpan);
    bindingCount = uint32_t(bindingSpan.size() / sizeof(Binding));
    BindingBytes = bindingSpan.data();
    Resources = FrameArray<Resource>(memory, bindingCount);
    for (uint32_t i = 0; i < bindingCount; ++i) {
        auto& r = Resources[i];
        const auto b = ReadBinding(BindingBytes, i);
        r.Kind = b.kind;
        if (b.kind == 7) {
            if (!targets.World || b.resource || (b.format >> 6u)) return false;
            continue;
        }
        if (b.kind == 6) {
            if (!targets.Stage || b.resource || b.format >= targets.Stage->Layout->GetDescription().Stages[targets.Stage->Index].Inputs.size()) return false;
            continue;
        }
        if (b.kind == 5) {
            auto* image = ResolveHandle(owner, reinterpret_cast<luciora_gpu_texture*>(b.resource));
            if (!image || !b.sampling.mip_count || b.sampling.base_mip >= image->Desc.MipLevels ||
                b.sampling.mip_count > image->Desc.MipLevels - b.sampling.base_mip) {
                return false;
            }
            r.Texture = image;
        } else if (b.kind == 3 || b.kind == 4) {
            const uint32_t reqUsage = b.kind == 3 ? LUCIORA_GPU_BUFFER_UNIFORM : LUCIORA_GPU_BUFFER_TEXEL;
            r.Buffer = ResolveHandle(owner, reinterpret_cast<luciora_gpu_buffer*>(b.resource));
            if (!r.Buffer || !(r.Buffer->Usage & reqUsage) || !BufferContainsRange(*r.Buffer, b.offset, b.size)) return false;
        } else {
            return false;
        }
    }
    Push = FramePushConstants(memory, pushData.first(pushBytes), Pipeline->Program->PushBytes);
    return true;
}

void ShaderResourceBindings::Import(radray::RDGBuilder& graph, FrameTextureImports& imports) {
    if (Targets->World) WorldView = Pipeline->Program->Globals.Import(imports, Targets->Width, Targets->Height);
    for (auto& r : Resources) {
        if (r.Kind == 6) continue;
        if (r.Kind == 7)
            r.ImageHandle = imports.WaterMask;
        else if (r.Kind == 5)
            r.ImageHandle = imports.ImportSample(*r.Texture);
        else
            r.BufferHandle = ImportBuffer(*r.Buffer, graph);
    }
}

template <class Builder>
void ShaderResourceBindings::Declare(Builder& pass) const {
    WorldView.Declare(pass);
    for (const auto& r : Resources) {
        if (r.Kind == 6) continue;
        if (r.Kind == 5 || r.Kind == 7) {
            if (r.ImageHandle.IsValid()) pass.ReadTexture(r.ImageHandle);
        } else {
            pass.ReadBuffer(r.BufferHandle, r.Kind == 3 ? radray::gpu::BufferSyncState::CBuffer() : radray::gpu::BufferSyncState::ShaderRead());
        }
    }
}
template void ShaderResourceBindings::Declare(radray::RDGRasterPassBuilder&) const;
template void ShaderResourceBindings::Declare(radray::RDGTiledStageBuilder&) const;

bool ShaderResourceBindings::Prepare(radray::RDGPrepareContext& ctx, radray::gpu::TextureFormat depth,
                                     radray::RDGBufferHandle terrainFrame, radray::RDGBufferHandle originalQuads, radray::RDGBufferHandle packedTerrain) {
    auto& slot = ctx.GetSlot();
    Pso = Pipeline->Resolve(depth, *Targets);
    if (!Pso) return false;
    const auto& program = *Pipeline->Program;
    FrameParameterBindings bindings(slot);
    if (program.ResidentFrame) {
        if (!terrainFrame.IsValid()) return false;
        const auto ref = *program.ResidentFrame;
        bindings.Group(ref.GroupSlot).push_back(FrameConstantBinding(ref.BindingId, ctx.ResolveBuffer(terrainFrame)));
    }
    if (program.PackedTerrain) {
        if (!packedTerrain.IsValid()) return false;
        const auto ref = *program.PackedTerrain;
        const auto slice = ctx.ResolveBuffer(packedTerrain);
        bindings.Group(ref.GroupSlot).push_back({ref.BindingId, 0, radray::gpu::ShaderTexelBufferBinding{slice.Buffer.Get(), {slice.Offset, slice.Size}, radray::gpu::TextureFormat::RGBA32_UINT}});
    }
    if (program.OriginalQuads) {
        if (!originalQuads.IsValid()) return false;
        const auto ref = *program.OriginalQuads;
        const auto slice = ctx.ResolveBuffer(originalQuads);
        bindings.Group(ref.GroupSlot).push_back({ref.BindingId, 0, radray::gpu::ShaderTexelBufferBinding{slice.Buffer.Get(), {slice.Offset, slice.Size}, radray::gpu::TextureFormat::R32_UINT}});
    }
    for (size_t i = 0; i < Resources.size(); ++i) {
        const auto& r = Resources[i];
        const auto b = ReadBinding(BindingBytes, i);
        if (r.Kind == 6) {
            if (!program.BindPixelLocal(bindings, ctx, b.slot, b.routing, b.format)) return false;
            continue;
        }
        if (r.Kind == 7) {
            if (!program.BindWaterMask(bindings, ctx, r.ImageHandle, b.slot, b.routing, b.format, b.sampling)) return false;
            continue;
        }
        if (r.Kind == 5) {
            if (!program.BindTexture(bindings, ctx, *r.Texture, r.ImageHandle, b.slot, b.routing, b.format, b.sampling)) return false;
            continue;
        }
        const uint32_t group = b.routing & 0xffffu;
        if (group >= program.Groups.size()) return false;
        if (r.Kind == 3) {
            if (program.RequiresBinding(group, b.slot)) {
                auto slice = ctx.ResolveBuffer(r.BufferHandle);
                slice.Offset += b.offset;
                slice.Size = b.size;
                bindings.Group(group).push_back(FrameConstantBinding(b.slot, slice));
            }
        } else if (program.RequiresBinding(group, b.slot)) {
            auto slice = ctx.ResolveBuffer(r.BufferHandle);
            slice.Offset += b.offset;
            slice.Size = b.size;
            bindings.Group(group).push_back({
                b.slot,
                0,
                radray::gpu::ShaderTexelBufferBinding{slice.Buffer.Get(), {slice.Offset, slice.Size}, ToTextureFormat(luciora_gpu_pixel_format(b.format))},
            });
        }
    }
    if (!program.Globals.Bind(bindings, ctx, WorldView)) return false;
    for (uint32_t i = 0; i < program.Groups.size(); ++i) {
        if (!program.Groups[i]) continue;
        auto& group = bindings.Group(i);
        EnsureOrderedBindings(group);
        Sets[i] = slot.AcquireParameterSet(program.Groups[i], {group.data(), group.size()}).Get();
        if (!Sets[i]) return false;
    }
    return true;
}

bool ShaderResourceBindings::Bind(radray::gpu::GraphicsCommandEncoder& enc, ImmediatePassStateCache& cache) const noexcept {
    return Bind(enc, cache, Scissor, Push);
}

bool ShaderResourceBindings::Bind(radray::gpu::GraphicsCommandEncoder& enc, ImmediatePassStateCache& cache, const radray::Rect& scissor, std::span<const radray::byte> push) const noexcept {
    cache.BindPipeline(enc, Pso);
    cache.SetScissor(enc, scissor);
    cache.SetStencil(enc, 0);
    for (uint32_t i = 0; i < Sets.size(); ++i) {
        if (Sets[i]) cache.BindParameterSet(enc, i, Sets[i]);
    }
    if (!push.empty() && !enc.SetPushConstants(Pipeline->Program->PushId, 0, push)) return false;
    return true;
}

bool InstancedGeometryFeature::UsesIndirect() const noexcept {
    return _usesIndirect;
}

size_t InstancedGeometryFeature::BindingCount() const noexcept {
    return _shader.BindingCount();
}

bool InstancedGeometryFeature::Decode(
    std::pmr::memory_resource& memory,
    const luciora_gpu_world_instance_batch& batch, luciora_gpu_renderer* owner, const RasterPassTargets& targets,
    const radray::Rect& area, ImmediatePipeline* selected) {
    const auto& scissor = batch.scissor;
    const auto& bindings = batch.bindings;
    const std::span bindingSpan{reinterpret_cast<const radray::byte*>(bindings.entries), size_t(bindings.count) * sizeof(luciora_gpu_world_binding)};
    const std::span pushSpan{reinterpret_cast<const radray::byte*>(bindings.push), size_t(bindings.push_bytes)};
    return _shader.Decode(memory, batch.pipeline, {scissor.x, scissor.y, scissor.width, scissor.height},
                          bindings.count, bindings.push_bytes, bindingSpan, pushSpan, owner, targets, area, selected);
}

bool InstancedGeometryFeature::DecodeRuns(
    std::pmr::memory_resource& memory,
    std::span<const radray::byte> runs,
    uint32_t instanceCount,
    uint32_t stride,
    uint64_t offset,
    uint64_t uploadSize,
    std::span<const radray::gpu::VertexBufferLayout> layouts,
    const StaticGeometryRegistry& geometry,
    const QuadIndexBinding& quadIndices,
    std::pmr::vector<radray::gpu::DrawIndexedIndirectArguments>& indirectArgs,
    bool canIndirect,
    uint32_t indirectLimit) {
    if (!quadIndices || !instanceCount || !stride || runs.empty() || runs.size() % sizeof(WireRun)) return false;
    if (std::none_of(layouts.begin(), layouts.end(), [&](const radray::gpu::VertexBufferLayout& layout) {
            return layout.Binding == 1 && layout.StepMode == radray::gpu::VertexStepMode::Instance && layout.ArrayStride == stride;
        })) {
        return false;
    }
    _instanceBytes = uint64_t(instanceCount) * stride;
    if (offset > uploadSize || _instanceBytes > uploadSize - offset) return false;
    _planMemory = &memory;
    _uploadOffset = offset;
    _quadFirstIndex = quadIndices.FirstIndex;
    _indirectLimit = std::max(1u, indirectLimit);
    _usesIndirect = false;
    auto batches = FrameArray<Batch>(memory, runs.size() / sizeof(WireRun));
    _batches = batches.first(0);
    for (size_t i = 0; i < runs.size(); i += sizeof(WireRun)) {
        WireRun r{};
        std::memcpy(&r, runs.data() + i, sizeof(WireRun));
        if (r.Reserved || !r.InstanceCount || uint64_t(r.FirstInstance) + r.InstanceCount > instanceCount) return false;
        const StaticMesh* mesh = geometry.Find(r.MeshId);
        if (!mesh || !mesh->Geometry || mesh->Geometry.GetFirstElement() > INT32_MAX ||
            mesh->IndexCount > quadIndices.IndexCount) {
            RADRAY_ERR_LOG("InstancedGeometryFeature invalid static mesh id={}", r.MeshId);
            return false;
        }
        auto* gpuVb = mesh->Geometry.GetGpuBuffer().Get();
        auto* vb = mesh->Geometry.GetBuffer();
        const uint64_t vbSize = vb->GetDesc().Size;
        const uint32_t firstVertex = uint32_t(mesh->Geometry.GetFirstElement());
        if (canIndirect && !_batches.empty() && _batches.back().VertexBuffer == vb) {
            auto& prev = _batches.back();
            if (!prev.Indirect) {
                if (indirectArgs.size() > UINT32_MAX - 2u) return false;
                const uint32_t argOffset = uint32_t(indirectArgs.size());
                indirectArgs.push_back({prev.IndexCountOrArgCount, prev.InstanceCount, _quadFirstIndex, int32_t(prev.FirstVertexOrArgOffset), prev.FirstInstance});
                indirectArgs.push_back({mesh->IndexCount, r.InstanceCount, _quadFirstIndex, int32_t(firstVertex), r.FirstInstance});
                prev.FirstVertexOrArgOffset = argOffset;
                prev.IndexCountOrArgCount = 2u;
                prev.FirstInstance = 0;
                prev.InstanceCount = 0;
                prev.Indirect = true;
                _usesIndirect = true;
            } else {
                if (indirectArgs.size() >= UINT32_MAX) return false;
                indirectArgs.push_back({mesh->IndexCount, r.InstanceCount, _quadFirstIndex, int32_t(firstVertex), r.FirstInstance});
                ++prev.IndexCountOrArgCount;
            }
        } else {
            batches[_batches.size()] = {gpuVb, vb, vbSize, firstVertex, mesh->IndexCount, r.FirstInstance, r.InstanceCount, false};
            _batches = batches.first(_batches.size() + 1);
        }
    }
    _quadIndexGpuBuffer = quadIndices.Buffer.Get();
    _indexView = quadIndices.GetIndexBufferView();
    return true;
}

size_t InstancedGeometryFeature::DrawCount() const noexcept {
    size_t total = 0;
    for (const auto& b : _batches) {
        if (b.Indirect) {
            total += (uint64_t(b.IndexCountOrArgCount) + _indirectLimit - 1u) / _indirectLimit;
        } else {
            ++total;
        }
    }
    return total;
}

void InstancedGeometryFeature::Import(
    radray::RDGBuilder& graph,
    FrameTextureImports& imports,
    radray::RDGBufferHandle instanceBuffer,
    radray::RDGBufferHandle indirectBuffer) {
    _shader.Import(graph, imports);
    _instanceBuffer = instanceBuffer;
    _indirectBuffer = indirectBuffer;
    if (_quadIndexGpuBuffer) {
        _quadIndexRead = graph.ImportPersistentOwned(radray::IntrusivePtr<radray::GpuBuffer>(_quadIndexGpuBuffer));
    }
    radray::InlineVector<radray::RDGBufferHandle, 16> vertexHandles;
    for (const auto& b : _batches) {
        if (!b.VertexGpuBuffer) continue;
        const auto handle = graph.ImportPersistentOwned(radray::IntrusivePtr<radray::GpuBuffer>(b.VertexGpuBuffer));
        if (!handle.IsValid()) continue;
        bool seen = false;
        for (auto existing : vertexHandles) {
            if (existing.Index == handle.Index) {
                seen = true;
                break;
            }
        }
        if (!seen) vertexHandles.push_back(handle);
    }
    _vertexReads = FrameArray<radray::RDGBufferHandle>(*_planMemory, vertexHandles.size());
    std::copy(vertexHandles.begin(), vertexHandles.end(), _vertexReads.begin());
}

template <class Builder>
void InstancedGeometryFeature::Declare(Builder& pass) const {
    _shader.Declare(pass);
    if (_quadIndexRead.IsValid()) pass.ReadBuffer(_quadIndexRead, radray::gpu::BufferSyncState::Index());
    for (auto handle : _vertexReads) pass.ReadBuffer(handle, radray::gpu::BufferSyncState::Vertex());
}
template void InstancedGeometryFeature::Declare(radray::RDGRasterPassBuilder&) const;
template void InstancedGeometryFeature::Declare(radray::RDGTiledStageBuilder&) const;

bool InstancedGeometryFeature::Prepare(radray::RDGPrepareContext& ctx, radray::gpu::TextureFormat depth) {
    if (!_shader.Prepare(ctx, depth)) return false;
    auto base = ctx.ResolveBuffer(_instanceBuffer);
    _instanceSlice = {base.Buffer, base.Offset + _uploadOffset, _instanceBytes};
    if (_usesIndirect) {
        _indirectSlice = ctx.ResolveBuffer(_indirectBuffer);
    }
    return true;
}

bool InstancedGeometryFeature::Record(radray::gpu::GraphicsCommandEncoder& enc, ImmediatePassStateCache& cache) const noexcept {
    return Record(enc, cache, _shader.Scissor, _shader.Push);
}

bool InstancedGeometryFeature::Record(radray::gpu::GraphicsCommandEncoder& enc, ImmediatePassStateCache& cache, const radray::Rect& scissor, std::span<const radray::byte> push) const noexcept {
    if (!_shader.Bind(enc, cache, scissor, push)) return false;
    cache.BindIndexBuffer(enc, _indexView);
    const radray::gpu::VertexBufferBinding instBinding{1, FrameVertexView(_instanceSlice)};
    enc.BindVertexBuffers({&instBinding, 1});
    radray::gpu::Buffer* lastVb = nullptr;
    for (const auto& b : _batches) {
        if (b.VertexBuffer != lastVb) {
            const radray::gpu::VertexBufferBinding localBinding{0, radray::gpu::VertexBufferView{b.VertexBuffer, 0, b.VertexBufferSize}};
            enc.BindVertexBuffers({&localBinding, 1});
            lastVb = b.VertexBuffer;
        }
        if (b.Indirect) {
            uint32_t done = 0;
            while (done < b.IndexCountOrArgCount) {
                const uint32_t chunk = std::min(b.IndexCountOrArgCount - done, _indirectLimit);
                const uint64_t byteOffset = _indirectSlice.Offset + (uint64_t(b.FirstVertexOrArgOffset) + done) * sizeof(radray::gpu::DrawIndexedIndirectArguments);

                enc.DrawIndexedIndirect(_indirectSlice.Buffer.Get(), byteOffset, chunk);
                done += chunk;
            }
        } else {
            enc.DrawIndexed(b.IndexCountOrArgCount, b.InstanceCount, _quadFirstIndex, int32_t(b.FirstVertexOrArgOffset), b.FirstInstance);
        }
    }
    return enc.IsValid();
}
}  // namespace luciora
