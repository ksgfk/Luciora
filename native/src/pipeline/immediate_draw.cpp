#include "pipeline/immediate_draw.h"

#include <algorithm>
#include <bit>
#include <cstring>
#include <iterator>

#include "geometry/static_geometry_registry.h"
#include "graph/frame_upload.h"
#include "pipeline/raster_records.h"

namespace luciora {
ImmediateDraw::Binding ImmediateDraw::ReadBinding(const radray::byte* base, size_t index) noexcept {
    Binding b{};
    std::memcpy(&b, base + index * sizeof(Binding), sizeof(Binding));
    return b;
}

size_t ImmediateDraw::BindingCount() const noexcept {
    return _resources.size() + 1;
}

uint32_t ImmediateDraw::Kind() const noexcept { return _kind; }
uint32_t ImmediateDraw::DrawCount() const noexcept { return _count; }
uint32_t ImmediateDraw::InstanceCount() const noexcept { return _instances; }

bool ImmediateDraw::Decode(
    std::pmr::memory_resource& memory,
    std::span<const radray::byte> bytes,
    luciora_gpu_renderer* owner,
    const RasterPassTargets& targets,
    const radray::Rect& area,
    const StaticGeometryRegistry& geometry,
    uint64_t instanceBytes, uint32_t capabilities) {
    wire::Draw draw{};
    if (!wire::ReadRasterHeader(bytes, draw)) return false;
    const auto& scissor = draw.Scissor;
    if (scissor.X < area.X || scissor.Y < area.Y ||
        uint64_t(scissor.X) + scissor.Width > uint64_t(area.X) + area.Width ||
        uint64_t(scissor.Y) + scissor.Height > uint64_t(area.Y) + area.Height) return false;
    auto* pipeline = ResolveHandle(owner, draw.Pipeline);
    _pipeline = pipeline && pipeline->Impl ? pipeline->Impl->SelectStage(targets) : nullptr;
    if (!_pipeline || !_pipeline->ResolveProgram() || !_pipeline->Accepts(targets)) return false;
    _targets = &targets;
    _planMemory = &memory;
    _kind = draw.Kind;
    _count = draw.Count;
    _instances = draw.Instances;
    _first = draw.First;
    _firstInstance = draw.FirstInstance;
    _base = draw.Base;
    _scissor = scissor;
    if (_pipeline->State.Points && (_kind > 1 || _count > UINT32_MAX / 6)) return false;
    if (_kind == 4 && (_count < 3 || _count > UINT32_MAX / 3)) return false;
    const auto payload = bytes.subspan(sizeof(draw));
    _bindingBytes = payload.data();
    _resources = FrameArray<Resource>(memory, draw.Bindings);
    bool hasIndirect = false;
    bool hasIndex = false;
    bool hasInstances = false;
    for (size_t i = 0; i < _resources.size(); ++i) {
        auto& r = _resources[i];
        const auto b = ReadBinding(_bindingBytes, i);
        r.Kind = b.Kind;
        // The mesh and instance stream supply vertex slots 0 and 1. The draw still binds its own index buffer.
        if (b.Kind == 8) {
            if (_kind != 1 || _pipeline->State.Points || b.Slot || _meshPage || b.Resource > INT32_MAX || _base || _first) return false;
            const auto* mesh = geometry.Find(int32_t(b.Resource));
            if (!mesh || mesh->IndexCount != _count) return false;
            _particle = b.Resource == StaticGeometryRegistry::kParticleUnitQuadId;
            _meshPage = mesh->Geometry.GetGpuBuffer().Get();
            _meshOffset = mesh->Geometry.GetByteOffset();
            _meshBytes = mesh->Geometry.GetByteSize();
            if (!_meshPage) return false;
            r.Kind = 0;
            continue;
        }
        if (b.Kind == 9) {
            const auto stride = _particle ? sizeof(luciora_particle_instance_desc) : sizeof(luciora_rigid_instance_desc);
            if (!_meshPage || b.Slot != 1 || hasInstances || _firstInstance || !_instances || b.Offset > instanceBytes ||
                b.Size > instanceBytes - b.Offset || b.Size != uint64_t(_instances) * stride) return false;
            _batch = FrameArray<InstanceBatch>(memory, 1).data();
            *_batch = {_meshPage, _meshOffset, _meshBytes, b.Offset, b.Size, _count, _instances, uint32_t(stride), capabilities};
            hasInstances = true;
            r.Kind = 0;
            continue;
        }
        if (b.Kind == 6) {
            if (!targets.Stage || b.Resource || b.Format >= targets.Stage->Layout->GetDescription().Stages[targets.Stage->Index].Inputs.size()) return false;
            continue;
        }
        if (b.Kind == 5) {
            auto* image = ResolveHandle(owner, reinterpret_cast<luciora_gpu_texture*>(b.Resource));
            if (!image || !b.Sampling.mip_count || b.Sampling.base_mip >= image->Desc.MipLevels ||
                b.Sampling.mip_count > image->Desc.MipLevels - b.Sampling.base_mip) {
                return false;
            }
            r.Texture = image;
        } else {
            constexpr uint32_t kUsage[]{LUCIORA_GPU_BUFFER_VERTEX, LUCIORA_GPU_BUFFER_INDEX, LUCIORA_GPU_BUFFER_INDIRECT, LUCIORA_GPU_BUFFER_UNIFORM, LUCIORA_GPU_BUFFER_TEXEL};
            if (b.Kind >= std::size(kUsage)) return false;
            r.Buffer = ResolveHandle(owner, reinterpret_cast<luciora_gpu_buffer*>(b.Resource));
            if (!r.Buffer || !(r.Buffer->Usage & kUsage[b.Kind]) || !BufferContainsRange(*r.Buffer, b.Offset, b.Size)) {
                return false;
            }
            if (_pipeline->State.Points) {
                if (b.Kind == 0 && b.Slot >= 16) return false;
                if (b.Kind == 1 && (uint64_t(_first) * b.Format + b.Offset > UINT32_MAX || b.Offset % std::max(1u, uint32_t(b.Format))))
                    return false;
            }
            if (b.Kind == 1) hasIndex = true;
            if (b.Kind == 1 && ((b.Format != 2 && b.Format != 4) || b.Offset > UINT32_MAX ||
                                (_kind == 1 && (uint64_t(_first) + _count) > b.Size / b.Format))) {
                return false;
            }
            if (b.Kind == 2) {
                if ((_kind != 2 && _kind != 3) || _count > b.Size / (_kind == 2 ? 16 : 20)) return false;
                hasIndirect = true;
            }
        }
    }
    if (hasInstances != (_meshPage != nullptr)) return false;
    if (((_kind == 1 || _kind == 3) && !hasIndex) || ((_kind == 2 || _kind == 3) && !hasIndirect)) return false;
    _hasIndirect = hasIndirect;
    _push = FramePushConstants(memory, payload.subspan(draw.Bindings * sizeof(Binding), draw.Push), _pipeline->Program->PushBytes);
    return true;
}

// Indirect terrain batches alternate heaps in translucent sort order. Only the
// argument range and push constants may differ between equivalent bindings.
// A match refers to an earlier draw in this very pass, never another frame.
void ImmediateDraw::ReuseBindings(std::span<ImmediateDraw*, 64> table) noexcept {
    if ((_kind != 2 && _kind != 3) || _pipeline->State.Points || _pipeline->Program->DrawBasesLayout) return;
    auto key = reinterpret_cast<uintptr_t>(_pipeline);
    size_t argument = _resources.size();
    for (size_t i = 0; i < _resources.size(); ++i) {
        const auto& resource = _resources[i];
        if (resource.Kind == 2) {
            if (argument != _resources.size()) return;
            argument = i;
        }
        if (resource.Kind < 5) key = std::rotl(key, 9) ^ reinterpret_cast<uintptr_t>(resource.Buffer);
    }
    if (argument == _resources.size()) return;
    auto& original = table[(key * 0x9e3779b97f4a7c15ull) >> 58];
    const auto at = argument * sizeof(Binding) + offsetof(Binding, Offset);
    const auto end = argument * sizeof(Binding) + offsetof(Binding, Kind);
    const auto binding = ReadBinding(_bindingBytes, argument);
    _argumentOffset = binding.Offset;
    if (original && original->_pipeline == _pipeline && original->_kind == _kind &&
        _resources.size() == original->_resources.size() && !std::memcmp(_bindingBytes, original->_bindingBytes, at) &&
        !std::memcmp(_bindingBytes + end, original->_bindingBytes + end, _resources.size() * sizeof(Binding) - end)) {
        _preparedBy = original;
        _indirect.Size = binding.Size;
    } else {
        original = this;
    }
}

const InstanceBatch* ImmediateDraw::Instances() const noexcept { return _batch; }

radray::Rect ImmediateDraw::Scissor() const noexcept { return _scissor; }

const RasterPipelineState* ImmediateDraw::PipelineState() const noexcept {
    return _pipeline ? &_pipeline->State : nullptr;
}

bool ImmediateDraw::FindTextureRoute(uint32_t route, TextureRouteInfo& out) const noexcept {
    out = {};
    if (route == UINT32_MAX || !_bindingBytes) return false;
    for (size_t i = 0; i < _resources.size(); ++i) {
        const auto& r = _resources[i];
        if (r.Kind != 5 || !r.Texture) continue;
        const auto b = ReadBinding(_bindingBytes, i);
        const uint32_t candidate = (uint32_t(b.Routing) << 16u) | b.Slot;
        if (candidate == route) {
            out = {r.Texture, b.Sampling, b.Format};
            return true;
        }
    }
    return false;
}

bool ImmediateDraw::ReadsBufferRange(const luciora_gpu_buffer* buffer, uint64_t offset, uint64_t size) const noexcept {
    if (!buffer || !size || !_bindingBytes) return false;
    const uint64_t writeEnd = (size > UINT64_MAX - offset) ? UINT64_MAX : (offset + size);
    for (size_t i = 0; i < _resources.size(); ++i) {
        const auto& r = _resources[i];
        if (r.Kind >= 5u || r.Buffer != buffer) continue;
        const auto b = ReadBinding(_bindingBytes, i);
        if (!b.Size) continue;
        const uint64_t readEnd = (b.Size > UINT64_MAX - b.Offset) ? UINT64_MAX : (b.Offset + b.Size);
        if (b.Offset < writeEnd && offset < readEnd) return true;
    }
    return false;
}

bool ImmediateDraw::ReadsTexture(const luciora_gpu_texture* texture) const noexcept {
    if (!texture) return false;
    for (const auto& r : _resources) {
        if (r.Kind == 5u && r.Texture == texture) return true;
    }
    return false;
}

void ImmediateDraw::MeasureInstances(luciora_gpu_frame_metrics& metrics) const noexcept {
    if (_meshPage) {
        auto& quads = _particle ? metrics.particle_quads : metrics.rigid_quads;
        quads += uint64_t(_instances) * (_count / 6);
    }
}

void ImmediateDraw::Import(radray::RDGBuilder& graph, FrameTextureImports& imports, radray::RDGBufferHandle instances) {
    if (_preparedBy) return;
    for (auto& r : _resources) {
        if (r.Kind == 6) continue;
        if (r.Kind == 0 && !r.Buffer) {
            auto b = ReadBinding(_bindingBytes, size_t(&r - _resources.data()));
            r.BufferHandle = b.Kind == 8 ? graph.ImportPersistentOwned(radray::IntrusivePtr<radray::GpuBuffer>(_meshPage)) : instances;
        } else if (r.Kind == 5)
            r.ImageHandle = imports.ImportSample(*r.Texture);
        else
            r.BufferHandle = ImportBuffer(*r.Buffer, graph);
    }
    if (_pipeline->State.Points) {
        _storageAlignment = imports.PointBufferAlignment();
        if (_pipeline->Program->PointParams) {
            auto words = FrameArray<uint32_t>(*_planMemory, 24);
            words[0] = _kind == 0 ? _first : uint32_t(_base);
            words[1] = _firstInstance;
            words[2] = std::bit_cast<uint32_t>(1.0f / float(_targets->Width));
            words[3] = std::bit_cast<uint32_t>(1.0f / float(_targets->Height));
            words[6] = _count;
            for (size_t i = 0; i < _resources.size(); ++i) {
                const auto b = ReadBinding(_bindingBytes, i);
                const auto delta = uint32_t(b.Offset % _storageAlignment);
                if (b.Kind == 0) words[8 + b.Slot] = delta;
                if (b.Kind == 1) {
                    words[4] = delta + _first * b.Format;
                    words[5] = b.Format;
                }
            }
            _pointParams = FrameConstantBuffer(graph, std::as_bytes(words), radray::DynamicBufferResidency::HostOnly);
        }
        if (_kind == 0 && _pipeline->Program->PointIndices) _emptyPointIndices = imports.EmptyPointIndices();
    }
    if (_pipeline->Program->DrawBasesLayout) {
        const bool indirect = _kind == 2 || _kind == 3;
        if (indirect) {
            _drawBases = graph.CreateBuffer({
                .Size = uint64_t(_count) * 256,
                .Usage = radray::gpu::BufferUse::CopyDestination | radray::gpu::BufferUse::CBuffer,
            });
            size_t argIndex = 0;
            while (argIndex < _resources.size() && _resources[argIndex].Kind != 2) ++argIndex;
            const auto& args = _resources[argIndex];
            const auto argBinding = ReadBinding(_bindingBytes, argIndex);
            struct CopyBases {
                radray::RDGBufferHandle From;
                radray::RDGBufferHandle To;
                uint64_t Offset;
                uint32_t Count;
                uint32_t Stride;
            };
            graph.AddCopyPass(
                     "Draw argument bases",
                     CopyBases{args.BufferHandle, _drawBases, argBinding.Offset, _count, _kind == 2 ? 16u : 20u},
                     +[](const CopyBases& op, radray::RDGCopyPassContext& ctx) noexcept {
                         const auto src = ctx.ResolveBuffer(op.From);
                         const auto dst = ctx.ResolveBuffer(op.To);
                         for (uint32_t i = 0; i < op.Count; ++i) {
                             ctx.GetCommandBuffer().CopyBufferToBuffer(
                                 dst.Buffer.Get(),
                                 dst.Offset + uint64_t(i) * 256,
                                 src.Buffer.Get(),
                                 src.Offset + op.Offset + uint64_t(i + 1) * op.Stride - 8,
                                 8);
                         }
                         return true;
                     })
                .ReadBuffer(args.BufferHandle)
                .WriteBuffer(_drawBases);
        } else {
            const auto bases = imports.DrawBaseBuffer(_kind == 0 ? _first : uint32_t(_base), _firstInstance);
            _drawBases = bases.Buffer;
            _drawBaseOffset = bases.Offset;
        }
    }
    if (_kind == 4) {
        const uint64_t bytes = uint64_t(_count - 2) * 3 * sizeof(uint32_t);
        _fan = graph.CreateDynamicBuffer(
            {.MaxSize = bytes, .Usage = radray::gpu::BufferUse::Index, .Residency = ResolveDynamicBufferResidency()},
            radray::RDGUploadSource::Generated(
                bytes,
                _count,
                +[](const uint32_t& count, radray::RDGUploadWriteContext& ctx) noexcept {
                    auto* dest = reinterpret_cast<uint32_t*>(ctx.Bytes.data());
                    for (uint32_t i = 1; i + 1 < count; ++i) {
                        *dest++ = 0;
                        *dest++ = i;
                        *dest++ = i + 1;
                    }
                    return true;
                }));
    }
}

template <class Builder>
void ImmediateDraw::Declare(Builder& pass) const {
    if (_preparedBy) return;
    constexpr radray::gpu::BufferSyncState kStates[]{
        radray::gpu::BufferSyncState::Vertex(),
        radray::gpu::BufferSyncState::Index(),
        radray::gpu::BufferSyncState::Indirect(),
        radray::gpu::BufferSyncState::CBuffer(),
        radray::gpu::BufferSyncState::ShaderRead(),
    };
    for (const auto& r : _resources) {
        if (r.Kind == 6) continue;
        if (r.Kind == 5) {
            if (r.ImageHandle.IsValid()) pass.ReadTexture(r.ImageHandle);
        } else {
            pass.ReadBuffer(r.BufferHandle, _pipeline->State.Points && r.Kind < 2 ? radray::gpu::BufferSyncState::ShaderRead() : kStates[r.Kind]);
        }
    }
    if (_pointParams.IsValid()) pass.ReadBuffer(_pointParams, radray::gpu::BufferSyncState::CBuffer());
    if (_emptyPointIndices.IsValid()) pass.ReadBuffer(_emptyPointIndices, radray::gpu::BufferSyncState::ShaderRead());
    if (_drawBases.IsValid()) pass.ReadBuffer(_drawBases, radray::gpu::BufferSyncState::CBuffer());
    if (_fan.IsValid()) pass.ReadBuffer(_fan, radray::gpu::BufferSyncState::Index());
}
template void ImmediateDraw::Declare(radray::RDGRasterPassBuilder&) const;
template void ImmediateDraw::Declare(radray::RDGTiledStageBuilder&) const;

bool ImmediateDraw::Prepare(radray::RDGPrepareContext& ctx, radray::gpu::TextureFormat depth) {
    if (_preparedBy) {
        if (!_preparedBy->_pso || !_preparedBy->_indirect.Buffer) return false;
        _pso = _preparedBy->_pso;
        _vertices = _preparedBy->_vertices;
        _indices = _preparedBy->_indices;
        _sets = _preparedBy->_sets;
        _indirect.Buffer = _preparedBy->_indirect.Buffer;
        _indirect.Offset = _preparedBy->_indirect.Offset - _preparedBy->_argumentOffset + _argumentOffset;
        return true;
    }
    auto& slot = ctx.GetSlot();
    _pso = _pipeline->Resolve(depth, *_targets);
    if (!_pso) return false;
    const auto& program = *_pipeline->Program;
    FrameParameterBindings bindings(slot);
    size_t vertexCount = 0;
    for (const auto& r : _resources) vertexCount += r.Kind == 0;
    if (_pipeline->State.Points) vertexCount = 0;
    if (_pointParams.IsValid()) bindings.Group(3).push_back(FrameConstantBinding(*program.PointParams, ctx.ResolveBuffer(_pointParams)));
    auto bindWords = [&](uint32_t id, const auto& slice) {
        bindings.Group(3).push_back({id, 0, radray::gpu::ShaderTexelBufferBinding{slice.Buffer.Get(), {slice.Offset, slice.Size}, radray::gpu::TextureFormat::R32_UINT}});
    };
    if (_emptyPointIndices.IsValid()) bindWords(*program.PointIndices, ctx.ResolveBuffer(_emptyPointIndices));
    _vertices = FrameArray<radray::gpu::VertexBufferBinding>(*_planMemory, vertexCount);
    size_t vertex = 0;
    for (size_t i = 0; i < _resources.size(); ++i) {
        const auto& r = _resources[i];
        const auto b = ReadBinding(_bindingBytes, i);
        if (r.Kind == 6) {
            if (!program.BindPixelLocal(bindings, ctx, b.Slot, b.Routing, b.Format)) return false;
            continue;
        }
        if (r.Kind == 5) {
            if (!program.BindTexture(bindings, ctx, *r.Texture, r.ImageHandle, b.Slot, b.Routing, b.Format, b.Sampling, _pipeline->Library().Caps().MaxSamplerAnisotropy)) return false;
            continue;
        }
        const uint32_t group = b.Routing & 0xffffu;
        if (group >= program.Groups.size()) return false;
        if (r.Kind == 3) {
            if (program.RequiresBinding(group, b.Slot)) {
                auto slice = ctx.ResolveBuffer(r.BufferHandle);
                slice.Offset += b.Offset;
                slice.Size = b.Size;
                bindings.Group(group).push_back(FrameConstantBinding(b.Slot, slice));
            }
            continue;
        }
        if (r.Kind == 4) {
            if (program.RequiresBinding(group, b.Slot)) {
                auto slice = ctx.ResolveBuffer(r.BufferHandle);
                slice.Offset += b.Offset;
                slice.Size = b.Size;
                bindings.Group(group).push_back({
                    b.Slot,
                    0,
                    radray::gpu::ShaderTexelBufferBinding{slice.Buffer.Get(), {slice.Offset, slice.Size}, ToTextureFormat(luciora_gpu_pixel_format(b.Format))},
                });
            }
            continue;
        }
        auto slice = ctx.ResolveBuffer(r.BufferHandle);
        slice.Offset += b.Kind == 8 ? _meshOffset : b.Offset;
        slice.Size = b.Kind == 8 ? _meshBytes : b.Size;
        if (_pipeline->State.Points && r.Kind < 2) {
            const auto binding = r.Kind == 1 ? program.PointIndices : program.PointVertices[b.Slot];
            if (binding) {
                const auto delta = b.Offset % _storageAlignment;
                slice.Offset -= delta;
                slice.Size = (slice.Size + delta + 3u) & ~uint64_t{3};
                bindWords(*binding, slice);
            }
            continue;
        }
        switch (r.Kind) {
            case 0: _vertices[vertex++] = {b.Slot, FrameVertexView(slice)}; break;
            case 1:
                if (slice.Offset > UINT32_MAX) return false;
                _indices = {slice.Buffer.Get(), uint32_t(slice.Offset), b.Format};
                break;
            case 2: _indirect = slice; break;
        }
    }
    if (_drawBases.IsValid()) {
        auto slice = ctx.ResolveBuffer(_drawBases);
        slice.Offset += _drawBaseOffset;
        const uint32_t count = (_kind == 2 || _kind == 3) ? _count : 1;
        slice.Size = 256;
        _drawBaseSets = FrameArray<radray::gpu::ShaderParameterSet*>(*_planMemory, count);
        for (uint32_t i = 0; i < count; ++i, slice.Offset += 256) {
            auto binding = FrameConstantBinding(program.DrawBasesSlot, slice);
            auto set = slot.AcquireParameterSet(program.DrawBasesLayout, {&binding, 1});
            if (!set) return false;
            _drawBaseSets[i] = set.Get();
        }
    }
    if (_fan.IsValid()) _indices = FrameIndexView(ctx.ResolveBuffer(_fan));
    if ((!_pipeline->State.Points && (_kind == 1 || _kind == 3 || _kind == 4) && !_indices.Target) ||
        ((_kind == 2 || _kind == 3) && !_indirect.Buffer)) {
        return false;
    }
    for (uint32_t i = 0; i < program.Groups.size(); ++i) {
        if (program.Groups[i]) {
            auto& group = bindings.Group(i);
            EnsureOrderedBindings(group);
            _sets[i] = slot.AcquireParameterSet(program.Groups[i], {group.data(), group.size()}).Get();
            if (!_sets[i]) return false;
        }
    }
    return true;
}

bool ImmediateDraw::Record(radray::gpu::GraphicsCommandEncoder& enc, ImmediatePassStateCache& cache) const noexcept {
    cache.BindPipeline(enc, _pso);
    cache.SetScissor(enc, _scissor);
    cache.SetStencil(enc, 0);
    for (uint32_t i = 0; i < _sets.size(); ++i) {
        if (_sets[i]) cache.BindParameterSet(enc, i, _sets[i]);
    }
    if (!_push.empty() && !enc.SetPushConstants(_pipeline->Program->PushId, 0, _push)) return false;
    if (!_vertices.empty()) enc.BindVertexBuffers({_vertices.data(), _vertices.size()});
    if (_indices.Target) cache.BindIndexBuffer(enc, _indices);
    if (!_drawBaseSets.empty()) {
        if (_kind == 2 || _kind == 3) {
            for (uint32_t i = 0; i < _count; ++i) {
                enc.BindShaderParameterSet(_pipeline->Program->DrawBasesGroup, _drawBaseSets[i]);
                if (_kind == 2)
                    enc.DrawIndirect(_indirect.Buffer.Get(), _indirect.Offset + uint64_t(i) * 16, 1);
                else
                    enc.DrawIndexedIndirect(_indirect.Buffer.Get(), _indirect.Offset + uint64_t(i) * 20, 1);
            }
            return enc.IsValid();
        }
        enc.BindShaderParameterSet(_pipeline->Program->DrawBasesGroup, _drawBaseSets.front());
    }
    if (_pipeline->State.Points) {
        enc.Draw(6 * _count, _instances, 0, 0);
        return enc.IsValid();
    }
    switch (_kind) {
        case 0: enc.Draw(_count, _instances, _first, _firstInstance); break;
        case 1: enc.DrawIndexed(_count, _instances, _first, _base, _firstInstance); break;
        case 2: enc.DrawIndirect(_indirect.Buffer.Get(), _indirect.Offset, _count); break;
        case 3: enc.DrawIndexedIndirect(_indirect.Buffer.Get(), _indirect.Offset, _count); break;
        case 4: enc.DrawIndexed(3 * (_count - 2), _instances, 0, _base, _firstInstance); break;
    }
    return enc.IsValid();
}
}  // namespace luciora
