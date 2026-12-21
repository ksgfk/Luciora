#include <radray/logger.h>
#include <luciora/pipeline/immediate_draw.h>

#include <algorithm>
#include <bit>
#include <cstring>

#include <luciora/pipeline/raster_records.h>
#include <luciora/geometry/static_geometry_registry.h>

namespace luciora {
ImmediateDraw::Binding ImmediateDraw::ReadBinding(const radray::byte* base, size_t index) noexcept {
    Binding b{};
    std::memcpy(&b, base + index * sizeof(Binding), sizeof(Binding));
    return b;
}

size_t ImmediateDraw::BindingCount() const noexcept {
    return _resources.size() + 1;
}

bool ImmediateDraw::Decode(
    std::pmr::memory_resource& memory,
    std::span<const radray::byte> bytes,
    luciora_gpu_renderer* owner,
    const RasterPassTargets& targets,
    const radray::Rect& area, ImmediatePipeline* selected) {
    wire::Draw h{};
    if (!wire::ReadRasterHeader(bytes, h)) return false;
    const auto payload = bytes.subspan(sizeof(h));
    const size_t bindingsBytes = size_t(h.Bindings) * sizeof(Binding);
    return Decode(memory, luciora_gpu_world_dynamic_draw{
                              h.Pipeline,
                              {reinterpret_cast<const Binding*>(payload.data()), reinterpret_cast<const uint8_t*>(payload.data() + bindingsBytes), h.Bindings, h.Push},
                              {h.Scissor.X, h.Scissor.Y, h.Scissor.Width, h.Scissor.Height},
                              h.Kind,
                              h.Count,
                              h.Instances,
                              h.First,
                              h.FirstInstance,
                              h.Base,
                          },
                  owner, targets, area, selected);
}

bool ImmediateDraw::Decode(
    std::pmr::memory_resource& memory,
    const luciora_gpu_world_dynamic_draw& draw,
    luciora_gpu_renderer* owner,
    const RasterPassTargets& targets,
    const radray::Rect& area, ImmediatePipeline* selected) {
    const auto& scissor = draw.scissor;
    if (scissor.x < area.X || scissor.y < area.Y ||
        uint64_t(scissor.x) + scissor.width > uint64_t(area.X) + area.Width ||
        uint64_t(scissor.y) + scissor.height > uint64_t(area.Y) + area.Height) return false;
    auto* pipeline = ResolveHandle(owner, draw.pipeline);
    _pipeline = pipeline ? (selected ? selected : pipeline->Impl.get()) : nullptr;
    if (_pipeline) _pipeline = _pipeline->SelectStage(targets);
    if (!_pipeline || !_pipeline->ResolveProgram() || !_pipeline->Accepts(targets)) return false;
    _targets = &targets;
    _planMemory = &memory;
    _kind = draw.kind;
    _count = draw.count;
    _instances = draw.instances;
    _first = draw.first;
    _firstInstance = draw.first_instance;
    _base = draw.base_vertex;
    _scissor = {scissor.x, scissor.y, scissor.width, scissor.height};
    if (_pipeline->State.Points && (_kind > 1 || _count > UINT32_MAX / 6)) return false;
    if (_kind == 4 && (_count < 3 || _count > UINT32_MAX / 3)) return false;
    const auto routed = _pipeline->Program->RouteWorldBindings(memory, std::as_bytes(std::span{draw.bindings.entries, draw.bindings.count}));
    _bindingBytes = routed.data();
    _resources = FrameArray<Resource>(memory, routed.size() / sizeof(Binding));
    bool hasIndirect = false;
    bool hasIndex = false;
    for (size_t i = 0; i < _resources.size(); ++i) {
        auto& r = _resources[i];
        const auto b = ReadBinding(_bindingBytes, i);
        r.Kind = b.kind;
        if (b.kind == 8 || b.kind == 9) {
            if (_kind != 1 || _pipeline->State.Points || b.slot != b.kind - 8) return false;
            r.Kind = 0;
            _instanced = true;
            continue;
        }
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
        } else {
            constexpr uint32_t kUsage[]{LUCIORA_GPU_BUFFER_VERTEX, LUCIORA_GPU_BUFFER_INDEX, LUCIORA_GPU_BUFFER_INDIRECT, LUCIORA_GPU_BUFFER_UNIFORM, LUCIORA_GPU_BUFFER_TEXEL};
            r.Buffer = ResolveHandle(owner, reinterpret_cast<luciora_gpu_buffer*>(b.resource));
            if (b.kind >= 5 || !r.Buffer || !(r.Buffer->Usage & kUsage[b.kind]) || !BufferContainsRange(*r.Buffer, b.offset, b.size)) {
                return false;
            }
            if (_pipeline->State.Points) {
                if (b.kind == 0 && b.slot >= 16) return false;
                if (b.kind == 1 && (uint64_t(_first) * b.format + b.offset > UINT32_MAX || b.offset % std::max(1u, uint32_t(b.format))))
                    return false;
            }
            if (b.kind == 1) hasIndex = true;
            if (b.kind == 1 && ((b.format != 2 && b.format != 4) || b.offset > UINT32_MAX ||
                                (_kind == 1 && (uint64_t(_first) + _count) > b.size / b.format))) {
                return false;
            }
            if (b.kind == 2) {
                if ((_kind != 2 && _kind != 3) || _count > b.size / (_kind == 2 ? 16 : 20)) return false;
                hasIndirect = true;
            }
        }
    }
    if (((_kind == 1 || _kind == 3) && !hasIndex) || ((_kind == 2 || _kind == 3) && !hasIndirect)) return false;
    _push = FramePushConstants(memory, {reinterpret_cast<const radray::byte*>(draw.bindings.push), draw.bindings.push_bytes},
                               _pipeline->Program->PushBytes);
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
    const auto at = argument * sizeof(Binding) + offsetof(Binding, offset);
    const auto end = argument * sizeof(Binding) + offsetof(Binding, kind);
    const auto binding = ReadBinding(_bindingBytes, argument);
    _argumentOffset = binding.offset;
    if (original && original->_pipeline == _pipeline && original->_kind == _kind &&
        _resources.size() == original->_resources.size() && !std::memcmp(_bindingBytes, original->_bindingBytes, at) &&
        !std::memcmp(_bindingBytes + end, original->_bindingBytes + end, _resources.size() * sizeof(Binding) - end)) {
        _preparedBy = original;
        _indirect.Size = binding.size;
    } else {
        original = this;
    }
}

void ImmediateDraw::MeasureInstances(luciora_gpu_frame_metrics& metrics) const noexcept {
    if (_meshPage) {
        auto& quads = _particle ? metrics.particle_quads : metrics.rigid_quads;
        quads += uint64_t(_instances) * (_count / 6);
    }
}

bool ImmediateDraw::BindInstances(const StaticGeometryRegistry& geometry, uint64_t bytes) {
    if (!_instanced) return true;
    bool instances = false;
    for (size_t i = 0; i < _resources.size(); ++i) {
        const auto b = ReadBinding(_bindingBytes, i);
        if (b.kind == 8) {
            if (_meshPage || b.resource > INT32_MAX || _base || _first) return false;
            const auto* mesh = geometry.Find(int32_t(b.resource));
            if (!mesh || mesh->IndexCount != _count) return false;
            _particle = b.resource == StaticGeometryRegistry::kParticleUnitQuadId;
            _meshPage = mesh->Geometry.GetGpuBuffer().Get();
            _meshOffset = mesh->Geometry.GetByteOffset();
            _meshBytes = mesh->Geometry.GetByteSize();
            if (!_meshPage) return false;
        } else if (b.kind == 9) {
            if (instances || _firstInstance || !_instances || b.offset > bytes || b.size > bytes - b.offset ||
                (b.size != uint64_t(_instances) * sizeof(luciora_rigid_instance_desc) && b.size != uint64_t(_instances) * sizeof(luciora_particle_instance_desc))) return false;
            if (!_meshPage || b.size != uint64_t(_instances) * (_particle ? sizeof(luciora_particle_instance_desc) : sizeof(luciora_rigid_instance_desc))) return false;
            instances = true;
        }
    }
    return instances == (_meshPage != nullptr);
}

void ImmediateDraw::Import(radray::RDGBuilder& graph, FrameTextureImports& imports, radray::RDGBufferHandle instances) {
    if (_preparedBy) return;
    if (_targets->World) _worldView = _pipeline->Program->Globals.Import(imports, _targets->Width, _targets->Height);
    for (auto& r : _resources) {
        if (r.Kind == 6) continue;
        if (r.Kind == 0 && !r.Buffer) {
            auto b = ReadBinding(_bindingBytes, size_t(&r - _resources.data()));
            r.BufferHandle = b.kind == 8 ? graph.ImportPersistentOwned(radray::IntrusivePtr<radray::GpuBuffer>(_meshPage)) : instances;
        } else if (r.Kind == 7)
            r.ImageHandle = imports.WaterMask;
        else if (r.Kind == 5)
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
                const auto delta = uint32_t(b.offset % _storageAlignment);
                if (b.kind == 0) words[8 + b.slot] = delta;
                if (b.kind == 1) {
                    words[4] = delta + _first * b.format;
                    words[5] = b.format;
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
                     CopyBases{args.BufferHandle, _drawBases, argBinding.offset, _count, _kind == 2 ? 16u : 20u},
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
            {.MaxSize = bytes, .Usage = radray::gpu::BufferUse::Index},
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
        if (r.Kind == 5 || r.Kind == 7) {
            if (r.ImageHandle.IsValid()) pass.ReadTexture(r.ImageHandle);
        } else {
            pass.ReadBuffer(r.BufferHandle, _pipeline->State.Points && r.Kind < 2 ? radray::gpu::BufferSyncState::ShaderRead() : kStates[r.Kind]);
        }
    }
    if (_pointParams.IsValid()) pass.ReadBuffer(_pointParams, radray::gpu::BufferSyncState::CBuffer());
    if (_emptyPointIndices.IsValid()) pass.ReadBuffer(_emptyPointIndices, radray::gpu::BufferSyncState::ShaderRead());
    if (_drawBases.IsValid()) pass.ReadBuffer(_drawBases, radray::gpu::BufferSyncState::CBuffer());
    _worldView.Declare(pass);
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
            continue;
        }
        if (r.Kind == 4) {
            if (program.RequiresBinding(group, b.slot)) {
                auto slice = ctx.ResolveBuffer(r.BufferHandle);
                slice.Offset += b.offset;
                slice.Size = b.size;
                bindings.Group(group).push_back({
                    b.slot,
                    0,
                    radray::gpu::ShaderTexelBufferBinding{slice.Buffer.Get(), {slice.Offset, slice.Size}, ToTextureFormat(luciora_gpu_pixel_format(b.format))},
                });
            }
            continue;
        }
        auto slice = ctx.ResolveBuffer(r.BufferHandle);
        slice.Offset += b.kind == 8 ? _meshOffset : b.offset;
        slice.Size = b.kind == 8 ? _meshBytes : b.size;
        if (_pipeline->State.Points && r.Kind < 2) {
            const auto binding = r.Kind == 1 ? program.PointIndices : program.PointVertices[b.slot];
            if (binding) {
                const auto delta = b.offset % _storageAlignment;
                slice.Offset -= delta;
                slice.Size = (slice.Size + delta + 3u) & ~uint64_t{3};
                bindWords(*binding, slice);
            }
            continue;
        }
        switch (r.Kind) {
            case 0: _vertices[vertex++] = {b.slot, FrameVertexView(slice)}; break;
            case 1:
                if (slice.Offset > UINT32_MAX) return false;
                _indices = {slice.Buffer.Get(), uint32_t(slice.Offset), b.format};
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
    if (!program.Globals.Bind(bindings, ctx, _worldView)) return false;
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
    return Record(enc, cache, _scissor, _push);
}

bool ImmediateDraw::Record(radray::gpu::GraphicsCommandEncoder& enc, ImmediatePassStateCache& cache, const radray::Rect& scissor, std::span<const radray::byte> push) const noexcept {
    cache.BindPipeline(enc, _pso);
    cache.SetScissor(enc, scissor);
    cache.SetStencil(enc, 0);
    for (uint32_t i = 0; i < _sets.size(); ++i) {
        if (_sets[i]) cache.BindParameterSet(enc, i, _sets[i]);
    }
    if (!push.empty() && !enc.SetPushConstants(_pipeline->Program->PushId, 0, push)) return false;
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
