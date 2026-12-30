#include "pipeline/luisa_pass.h"

#include "abi/exception.h"
#include "graph/frame_upload.h"

#include <radray/logger.h>

#include <algorithm>
#include <cstring>

namespace luciora {
namespace {

radray::gpu::SubresourceRange NormalizedTextureRange(const radray::gpu::SubresourceRange& range) noexcept {
    if (range.ArrayLayerCount == 0u || range.MipLevelCount == 0u) {
        return radray::gpu::SubresourceRange::AllSub();
    }
    return range;
}

template <class Builder>
void DeclareLuisaResourcesImpl(
    Builder& pass,
    const LuisaBoundArgs& args,
    const LuisaGlobalAllocation& globals,
    radray::gpu::PipelineStages stages) {
    if (!args.Program) return;
    const auto& artifact = args.Program->Artifact();
    if (globals.IsValid()) {
        pass.ReadBuffer(globals.Buffer, radray::gpu::BufferSyncState::ShaderRead(stages));
    }
    const size_t count = std::min(args.Slots.size(), artifact.Params.size());
    for (size_t i = 0; i < count; ++i) {
        const auto& slot = args.Slots[i];
        const auto& param = artifact.Params[i];
        if (param.Kind == compiler::LuisaParamKind::Value) continue;
        if (param.Kind == compiler::LuisaParamKind::Image2D ||
            param.Kind == compiler::LuisaParamKind::RWImage2D ||
            param.Kind == compiler::LuisaParamKind::Volume3D ||
            param.Kind == compiler::LuisaParamKind::RWVolume3D) {
            if (!slot.Texture.Texture.IsValid()) continue;
            const auto range = NormalizedTextureRange(slot.Texture.View.Range);
            if (param.ShaderReads && param.ShaderWrites) {
                pass.ReadWriteTexture(slot.Texture.Texture, range);
            } else if (param.ShaderWrites) {
                pass.WriteTexture(slot.Texture.Texture, range);
            } else {
                pass.ReadTexture(slot.Texture.Texture, range,
                                 radray::gpu::TextureSyncState::ShaderRead(stages));
            }
        } else if (param.Kind == compiler::LuisaParamKind::BindlessArray) {
            if (slot.Bindless.SlotTable.IsValid()) {
                pass.ReadBuffer(slot.Bindless.SlotTable, radray::gpu::BufferSyncState::ShaderRead(stages));
            }
            if (slot.Bindless.BufferMetadata.IsValid()) {
                pass.ReadBuffer(slot.Bindless.BufferMetadata, radray::gpu::BufferSyncState::ShaderRead(stages));
            }
            for (uint32_t j = 0u; j < slot.BindlessBufferCount; ++j) {
                const auto handle = args.BindlessBuffers[slot.BindlessBufferOffset + j];
                if (handle.IsValid()) {
                    pass.ReadBuffer(handle, radray::gpu::BufferSyncState::ShaderRead(stages));
                }
            }
            for (uint32_t j = 0u; j < slot.BindlessTex2DCount; ++j) {
                const auto& tex = args.BindlessTex2Ds[slot.BindlessTex2DOffset + j];
                if (tex.Texture.IsValid()) {
                    pass.ReadTexture(tex.Texture, NormalizedTextureRange(tex.View.Range),
                                     radray::gpu::TextureSyncState::ShaderRead(stages));
                }
            }
        } else {
            if (!slot.Buffer.Buffer.IsValid()) continue;
            if (param.ShaderReads && param.ShaderWrites) {
                pass.ReadWriteBuffer(slot.Buffer.Buffer);
            } else if (param.ShaderWrites) {
                pass.WriteBuffer(slot.Buffer.Buffer);
            } else {
                pass.ReadBuffer(slot.Buffer.Buffer, radray::gpu::BufferSyncState::ShaderRead(stages));
            }
        }
    }
}

uint32_t CeilDiv(uint32_t total, uint32_t block) noexcept {
    if (total == 0u || block == 0u) return 0u;
    return (total - 1u) / block + 1u;
}

bool AddLuisaComputePassImpl(
    radray::RDGBuilder& graph,
    std::string_view name,
    LuisaBoundArgs args,
    uint32_t threadsX,
    uint32_t threadsY,
    uint32_t threadsZ,
    uint32_t kernelId,
    bool fullWorkgroups) {
    if (!args.Program || args.Program->Artifact().Kind != compiler::LuisaArtifactKind::Compute) return false;
    const auto block = args.Program->Artifact().BlockSize;
    LuisaComputeDispatchPlan plan{};
    if (!PlanLuisaComputeDispatch(block, threadsX, threadsY, threadsZ, fullWorkgroups, plan)) {
        RADRAY_ERR_LOG(
            "Invalid Luisa compute dispatch '{}' (threads={}x{}x{}, block={}x{}x{}, fullWorkgroups={}, maxGroups={})",
            name, threadsX, threadsY, threadsZ, block[0], block[1], block[2], fullWorkgroups,
            kMaxLuisaComputeGroupsPerDim);
        return false;
    }
    auto* pso = args.Program->Compute();
    if (!pso) return false;

    const auto globals = AllocateLuisaGlobalBuffer(graph, *args.Program, 1u);
    struct PassData {
        LuisaBoundArgs Args;
        LuisaGlobalAllocation Globals;
        radray::gpu::ComputePipelineState* Pso{nullptr};
        std::array<uint32_t, 3> Groups{};
        std::array<uint32_t, 4> Push{};
        LuisaPreparedBinding Prepared{};
    };
    graph.AddComputePass(
        name,
        PassData{std::move(args), globals, pso, plan.Groups, {plan.PushSize[0], plan.PushSize[1], plan.PushSize[2], kernelId}, {}},
        +[](radray::RDGComputePassBuilder& builder, PassData& data) {
            DeclareLuisaComputeResources(builder, data.Args, data.Globals);
        },
        +[](const PassData& data, radray::RDGComputePassContext& ctx) noexcept {
            auto& encoder = ctx.GetEncoder();
            encoder.BindComputePipelineState(data.Pso);
            if (!BindPreparedLuisa(encoder, data.Prepared)) return false;
            encoder.Dispatch(data.Groups[0], data.Groups[1], data.Groups[2]);
            return encoder.IsValid();
        },
        +[](PassData& data, radray::RDGPrepareContext& ctx) noexcept {
            return PrepareLuisaBinding(ctx, data.Args, data.Globals, 0u, data.Prepared, data.Push);
        });
    return true;
}

}  // namespace

LuisaGlobalAllocation AllocateLuisaGlobalBuffer(
    radray::RDGBuilder& graph,
    const LuisaProgramObject& program,
    uint32_t count) {
    const auto& artifact = program.Artifact();
    if (artifact.GlobalBlockBytes == 0u || count == 0u) return {};
    const uint64_t stride = program.GlobalSliceStride();
    const uint64_t totalBytes = stride * count;
    auto handle = graph.CreateDynamicBuffer(
        {
            .MaxSize = totalBytes,
            .Usage = radray::gpu::BufferUse::Resource,
            .Alignment = program.GlobalSliceAlignment(),
            .Residency = radray::DynamicBufferResidency::HostOnly,
        },
        radray::RDGUploadSource::Generated(
            totalBytes,
            uint8_t{0},
            +[](const uint8_t&, radray::RDGUploadWriteContext& ctx) noexcept {
                std::fill(ctx.Bytes.begin(), ctx.Bytes.end(), radray::byte{0});
                return true;
            }));
    return {handle, stride, count};
}

void DeclareLuisaRasterResources(
    radray::RDGRasterPassBuilder& builder,
    const LuisaBoundArgs& args,
    const LuisaGlobalAllocation& globals) {
    DeclareLuisaResourcesImpl(
        builder, args, globals,
        radray::gpu::PipelineStage::VertexShader | radray::gpu::PipelineStage::PixelShader);
}

void DeclareLuisaTiledResources(
    radray::RDGTiledStageBuilder& builder,
    const LuisaBoundArgs& args,
    const LuisaGlobalAllocation& globals) {
    DeclareLuisaResourcesImpl(
        builder, args, globals,
        radray::gpu::PipelineStage::VertexShader | radray::gpu::PipelineStage::PixelShader);
}

void DeclareLuisaComputeResources(
    radray::RDGComputePassBuilder& builder,
    const LuisaBoundArgs& args,
    const LuisaGlobalAllocation& globals) {
    DeclareLuisaResourcesImpl(builder, args, globals, radray::gpu::PipelineStage::ComputeShader);
}

bool PrepareLuisaBinding(
    radray::RDGPrepareContext& ctx,
    const LuisaBoundArgs& args,
    const LuisaGlobalAllocation& globals,
    uint32_t globalSlotIndex,
    LuisaPreparedBinding& out,
    std::array<uint32_t, 4> basePush) noexcept try {
    out = {};
    if (!args.Program) return false;
    auto& program = *args.Program;
    const auto& artifact = program.Artifact();
    if (args.Slots.size() != artifact.Params.size()) {
        RADRAY_ERR_LOG("Luisa parameter count mismatch ({} provided, {} expected)",
                       args.Slots.size(), artifact.Params.size());
        return false;
    }

    const auto& caps = program.Runtime().Caps();
    const uint64_t storageAlign = std::max<uint64_t>(4u, caps.StorageBufferOffsetAlignment);
    const bool isCompute = artifact.Kind == compiler::LuisaArtifactKind::Compute;

    out.PushBytes = artifact.PushConstantBytes;
    if (out.PushBytes > out.PushWords.size() * sizeof(uint32_t)) {
        RADRAY_ERR_LOG("Luisa push constant size ({} bytes) exceeds 128-byte buffer", out.PushBytes);
        return false;
    }
    if (out.PushBytes >= 16u) {
        std::copy(basePush.begin(), basePush.end(), out.PushWords.begin());
    }

    std::byte* globalDst = nullptr;
    radray::RDGBufferSlice globalSlice{};
    if (artifact.GlobalBlockBytes > 0u) {
        if (!globals.IsValid() || globalSlotIndex >= globals.Count) {
            RADRAY_ERR_LOG("Missing or out-of-range Luisa _Global allocation");
            return false;
        }
        globalSlice = ctx.ResolveBuffer(globals.Buffer);
        const uint64_t sliceOffset = uint64_t{globalSlotIndex} * globals.Stride;
        if (!globalSlice.Buffer || sliceOffset + artifact.GlobalBlockBytes > globalSlice.Size) {
            RADRAY_ERR_LOG("Resolved Luisa _Global buffer slice too small");
            return false;
        }
        auto* mappedBase = static_cast<std::byte*>(globalSlice.Buffer->GetMappedData().Get());
        if (!mappedBase) {
            RADRAY_ERR_LOG("Luisa _Global dynamic buffer is not host-mapped");
            return false;
        }
        globalSlice.Offset += sliceOffset;
        globalSlice.Size = artifact.GlobalBlockBytes;
        globalDst = mappedBase + globalSlice.Offset;
        std::memset(globalDst, 0, artifact.GlobalBlockBytes);
    }

    auto& memory = ctx.GetSlot().GetScratchMemoryResource();
    std::pmr::vector<radray::TransientParameterBinding> group0(&memory);
    group0.reserve(artifact.Group0Bindings.size());

    if (artifact.GlobalBindingId != compiler::kLuisaInvalidIndex) {
        const uint32_t stride = artifact.GlobalIsRawBuffer ? 0u : artifact.GlobalBlockBytes;
        group0.push_back({artifact.GlobalBindingId, 0u,
                          radray::gpu::ShaderBufferBinding{
                              globalSlice.Buffer.Get(),
                              {globalSlice.Offset, artifact.GlobalBlockBytes},
                              stride}});
    }
    if (artifact.ConstantUboBindingId != compiler::kLuisaInvalidIndex) {
        auto* ubo = program.ConstantUbo();
        if (!ubo) return false;
        group0.push_back({artifact.ConstantUboBindingId, 0u,
                          radray::gpu::ShaderBufferBinding{
                              ubo->GetBuffer(), {0u, ubo->GetDesc().Size}, 0u}});
    }

    uint32_t maxAnisotropy = 1u;
    for (size_t i = 0; i < artifact.Params.size(); ++i) {
        const auto& param = artifact.Params[i];
        const auto& slot = args.Slots[i];
        if (param.Kind == compiler::LuisaParamKind::Value) {
            if (!globalDst || slot.ValueBytes != param.ByteSize ||
                uint64_t{slot.ValueOffset} + slot.ValueBytes > args.ValueBytes.size()) {
                return false;
            }
            std::memcpy(globalDst + param.GlobalByteOffset,
                        args.ValueBytes.data() + slot.ValueOffset,
                        slot.ValueBytes);
            continue;
        }

        if (param.Kind == compiler::LuisaParamKind::Image2D ||
            param.Kind == compiler::LuisaParamKind::RWImage2D ||
            param.Kind == compiler::LuisaParamKind::Volume3D ||
            param.Kind == compiler::LuisaParamKind::RWVolume3D) {
            // Require a valid RDG texture handle even with ExplicitReadView so barrier declarations stay paired with bindings.
            if (!slot.Texture.Texture.IsValid()) {
                RADRAY_ERR_LOG("Luisa texture binding {} is missing its RDG texture handle", i);
                return false;
            }
            if (slot.Texture.ExplicitReadView && !param.CanUseExplicitReadView()) {
                RADRAY_ERR_LOG("Luisa texture binding {} rejects ExplicitReadView on writable texture", i);
                return false;
            }
            maxAnisotropy = std::max(maxAnisotropy, std::max(1u, slot.Texture.MaxAnisotropy));
            if (param.ReadBindingId != compiler::kLuisaInvalidIndex) {
                radray::gpu::TextureView* view = slot.Texture.ExplicitReadView;
                if (!view) {
                    auto viewDesc = slot.Texture.View;
                    viewDesc.Range = NormalizedTextureRange(viewDesc.Range);
                    viewDesc.Usage = radray::gpu::TextureViewUsage::Resource;
                    view = ctx.ResolveView(slot.Texture.Texture, viewDesc).Get();
                }
                if (!view) return false;
                group0.push_back({param.ReadBindingId, 0u, view});
            }
            if (param.WriteBindingId != compiler::kLuisaInvalidIndex) {
                auto viewDesc = slot.Texture.View;
                viewDesc.Range = NormalizedTextureRange(viewDesc.Range);
                viewDesc.Usage = radray::gpu::TextureViewUsage::UnorderedAccess;
                radray::gpu::TextureView* view = ctx.ResolveView(slot.Texture.Texture, viewDesc).Get();
                if (!view) return false;
                group0.push_back({param.WriteBindingId, 0u, view});
            }
            if (param.TrailerIndex != compiler::kLuisaInvalidIndex && globalDst) {
                if (!artifact.D3D12) {
                    const compiler::LuisaSpirvBufferMetadata meta{};
                    std::memcpy(globalDst + artifact.TrailerOffsetBytes + size_t{param.TrailerIndex} * sizeof(meta),
                                &meta, sizeof(meta));
                } else if (artifact.ValidationWordCount > 0u) {
                    const uint32_t baseMip = 0u;
                    std::memcpy(globalDst + artifact.TrailerOffsetBytes + size_t{param.TrailerIndex} * sizeof(uint32_t),
                                &baseMip, sizeof(uint32_t));
                }
            }
            continue;
        }

        if (param.Kind == compiler::LuisaParamKind::BindlessArray) {
            const auto bindBindlessBuffer = [&](uint32_t bindingId, radray::RDGBufferHandle handle) -> bool {
                if (bindingId == compiler::kLuisaInvalidIndex || bindingId >= artifact.Group0Bindings.size()) {
                    return false;
                }
                if (!handle.IsValid()) return false;
                const auto resolved = ctx.ResolveBuffer(handle);
                if (!resolved.Buffer || resolved.Size == 0u) return false;
                const auto& desc = artifact.Group0Bindings[bindingId];
                const uint64_t maxStorageRange = caps.MaxStorageBufferRange;
                compiler::LuisaBufferRangePlan rangePlan{};
                std::string rangeErr;
                if (!compiler::PlanLuisaBufferBindingRange(
                        compiler::LuisaBufferRangeRequest{
                            .D3D12 = artifact.D3D12,
                            .RawOffset = resolved.Offset,
                            .LogicalSize = resolved.Size,
                            .TotalBufferBytes = resolved.Buffer->GetDesc().Size,
                            .ElementStride = 0u,
                            .D3D12StructStride = desc.StructStride,
                            .StorageOffsetAlignment = storageAlign,
                            .MaxStorageBufferRange = maxStorageRange},
                        rangePlan,
                        &rangeErr)) {
                    RADRAY_ERR_LOG("Invalid Luisa bindless table binding {}: {}", i, rangeErr);
                    return false;
                }
                group0.push_back({bindingId, 0u,
                                  radray::gpu::ShaderBufferBinding{
                                      resolved.Buffer.Get(),
                                      {rangePlan.BoundOffset, rangePlan.BoundSize},
                                      rangePlan.D3D12Stride}});
                return true;
            };
            if (!bindBindlessBuffer(param.ReadBindingId, slot.Bindless.SlotTable)) return false;
            if (param.MetadataBindingId != compiler::kLuisaInvalidIndex &&
                !bindBindlessBuffer(param.MetadataBindingId, slot.Bindless.BufferMetadata)) {
                return false;
            }
            if (artifact.D3D12 && param.TrailerIndex != compiler::kLuisaInvalidIndex &&
                artifact.ValidationWordCount > 0u && globalDst) {
                const uint32_t word = slot.Bindless.SlotCount;
                std::memcpy(globalDst + artifact.TrailerOffsetBytes + size_t{param.TrailerIndex} * sizeof(uint32_t),
                            &word, sizeof(uint32_t));
            }
            if (artifact.BindlessBufferHeapSpace != compiler::kLuisaInvalidIndex) {
                if (slot.Bindless.BufferHeapSet) {
                    out.Group2 = slot.Bindless.BufferHeapSet;
                } else if (slot.Bindless.PrepareBufferHeapSet) {
                    out.Group2 = slot.Bindless.PrepareBufferHeapSet(
                        slot.Bindless.PrepareBufferHeapUserData, ctx, program.BindlessBufferLayout());
                    if (!out.Group2) return false;
                } else {
                    if (slot.BindlessBufferCount == 0u ||
                        uint64_t{slot.BindlessBufferOffset} + slot.BindlessBufferCount > args.BindlessBuffers.size()) {
                        return false;
                    }
                    auto* set = program.Runtime().AcquireBindlessSet(
                        ctx.GetSlot(), program.BindlessBufferLayout(), slot.BindlessBufferCount);
                    if (!set) return false;
                    for (uint32_t j = 0u; j < slot.BindlessBufferCount; ++j) {
                        const auto handle = args.BindlessBuffers[slot.BindlessBufferOffset + j];
                        if (!handle.IsValid()) continue;
                        const auto resolved = ctx.ResolveBuffer(handle);
                        if (!resolved.Buffer ||
                            !set->Set(0u, j, radray::gpu::ShaderBufferBinding{resolved.Buffer.Get(), {resolved.Offset, resolved.Size}, 0u})) {
                            RADRAY_ERR_LOG("Failed writing Luisa bindless buffer slot {}", j);
                            return false;
                        }
                    }
                    if (!set->FlushWrites()) {
                        RADRAY_ERR_LOG("Failed flushing Luisa bindless buffer heap set");
                        return false;
                    }
                    out.Group2 = set;
                }
            }
            if (artifact.BindlessTex2DHeapSpace != compiler::kLuisaInvalidIndex) {
                if (slot.Bindless.Tex2DHeapSet) {
                    out.Group3 = slot.Bindless.Tex2DHeapSet;
                } else {
                    if (slot.BindlessTex2DCount == 0u ||
                        uint64_t{slot.BindlessTex2DOffset} + slot.BindlessTex2DCount > args.BindlessTex2Ds.size()) {
                        return false;
                    }
                    auto* set = program.Runtime().AcquireBindlessSet(
                        ctx.GetSlot(), program.BindlessTex2DLayout(), slot.BindlessTex2DCount);
                    if (!set) return false;
                    for (uint32_t j = 0u; j < slot.BindlessTex2DCount; ++j) {
                        const auto& tex = args.BindlessTex2Ds[slot.BindlessTex2DOffset + j];
                        if (!tex.Texture.IsValid()) continue;
                        maxAnisotropy = std::max(maxAnisotropy, std::max(1u, tex.MaxAnisotropy));
                        radray::gpu::TextureView* view = tex.ExplicitReadView;
                        if (!view) {
                            auto viewDesc = tex.View;
                            viewDesc.Range = NormalizedTextureRange(viewDesc.Range);
                            viewDesc.Usage = radray::gpu::TextureViewUsage::Resource;
                            view = ctx.ResolveView(tex.Texture, viewDesc).Get();
                        }
                        if (!view || !set->Set(0u, j, view)) {
                            RADRAY_ERR_LOG("Failed writing Luisa bindless tex2d slot {}", j);
                            return false;
                        }
                    }
                    if (!set->FlushWrites()) {
                        RADRAY_ERR_LOG("Failed flushing Luisa bindless tex2d heap set");
                        return false;
                    }
                    out.Group3 = set;
                }
            }
            if (artifact.BindlessTex3DHeapSpace != compiler::kLuisaInvalidIndex) {
                if (!slot.Bindless.Tex3DHeapSet) return false;
                out.Group4 = slot.Bindless.Tex3DHeapSet;
            }
            continue;
        }

        const uint32_t bindingId = param.WriteBindingId != compiler::kLuisaInvalidIndex
                                       ? param.WriteBindingId
                                       : param.ReadBindingId;
        if (bindingId == compiler::kLuisaInvalidIndex || bindingId >= artifact.Group0Bindings.size()) {
            return false;
        }
        if (!slot.Buffer.Buffer.IsValid()) return false;
        const auto resolved = ctx.ResolveBuffer(slot.Buffer.Buffer);
        if (!resolved.Buffer || slot.Buffer.Offset > resolved.Size) return false;
        const uint64_t avail = resolved.Size - slot.Buffer.Offset;
        const uint64_t logicalSize = slot.Buffer.Size == radray::gpu::BufferRange::All()
                                         ? avail
                                         : std::min(avail, slot.Buffer.Size);
        const uint64_t rawOffset = resolved.Offset + slot.Buffer.Offset;
        const auto& desc = artifact.Group0Bindings[bindingId];
        const uint64_t maxStorageRange = caps.MaxStorageBufferRange;

        compiler::LuisaBufferRangePlan rangePlan{};
        std::string rangeErr;
        if (!compiler::PlanLuisaBufferBindingRange(
                compiler::LuisaBufferRangeRequest{
                    .D3D12 = artifact.D3D12,
                    .RawOffset = rawOffset,
                    .LogicalSize = logicalSize,
                    .TotalBufferBytes = resolved.Buffer->GetDesc().Size,
                    .ElementStride = param.ByteSize,
                    .D3D12StructStride = desc.StructStride,
                    .StorageOffsetAlignment = storageAlign,
                    .MaxStorageBufferRange = maxStorageRange},
                rangePlan,
                &rangeErr)) {
            RADRAY_ERR_LOG("Invalid Luisa buffer binding {}: {}", i, rangeErr);
            return false;
        }

        group0.push_back({bindingId, 0u,
                          radray::gpu::ShaderBufferBinding{
                              resolved.Buffer.Get(),
                              {rangePlan.BoundOffset, rangePlan.BoundSize},
                              rangePlan.D3D12Stride}});
        if (!artifact.D3D12) {
            if (param.TrailerIndex != compiler::kLuisaInvalidIndex && globalDst) {
                const compiler::LuisaSpirvBufferMetadata meta{rangePlan.BiasBytes, rangePlan.LogicalSize, 0u, 0u};
                std::memcpy(globalDst + artifact.TrailerOffsetBytes + size_t{param.TrailerIndex} * sizeof(meta),
                            &meta, sizeof(meta));
                if (artifact.PushBiasWordCount > 0u && param.TrailerIndex < artifact.PushBiasWordCount) {
                    const uint64_t biasValue = (param.PushBiasUsesElements && param.ByteSize > 0u)
                                                   ? (rangePlan.BiasBytes / param.ByteSize)
                                                   : rangePlan.BiasBytes;
                    out.PushWords[artifact.PushBiasWordOffset / 4u + param.TrailerIndex] =
                        static_cast<uint32_t>(biasValue);
                }
            }
        } else if (param.TrailerIndex != compiler::kLuisaInvalidIndex &&
                   artifact.ValidationWordCount > 0u && globalDst) {
            const uint64_t logicalCount =
                param.ByteSize > 0u ? (rangePlan.LogicalSize / param.ByteSize) : rangePlan.LogicalSize;
            const uint32_t word = static_cast<uint32_t>(std::min<uint64_t>(logicalCount, UINT32_MAX));
            std::memcpy(globalDst + artifact.TrailerOffsetBytes + size_t{param.TrailerIndex} * sizeof(uint32_t),
                        &word, sizeof(uint32_t));
        }
    }

    if (const auto& layout0 = program.Group0Layout()) {
        EnsureOrderedBindings(group0);
        out.Group0 = ctx.GetSlot().AcquireParameterSet(layout0, group0).Get();
        if (!out.Group0) return false;
    }
    if (artifact.HasSamplerHeap) {
        out.Group1 = program.Runtime().SamplerSet(isCompute, maxAnisotropy);
        if (!out.Group1) return false;
    }
    return true;
} catch (...) {
    AbortUnexpectedException("PrepareLuisaBinding");
}

bool BindPreparedLuisa(
    radray::gpu::CommandEncoder& encoder,
    const LuisaPreparedBinding& prepared) noexcept {
    if (prepared.Group0) {
        encoder.BindShaderParameterSet(0u, prepared.Group0);
    }
    if (prepared.Group1) {
        encoder.BindShaderParameterSet(1u, prepared.Group1);
    }
    if (prepared.Group2) {
        encoder.BindShaderParameterSet(2u, prepared.Group2);
    }
    if (prepared.Group3) {
        encoder.BindShaderParameterSet(3u, prepared.Group3);
    }
    if (prepared.Group4) {
        encoder.BindShaderParameterSet(4u, prepared.Group4);
    }
    if (prepared.PushBytes > 0u) {
        const auto bytes = std::as_bytes(std::span{prepared.PushWords}).first(prepared.PushBytes);
        if (!encoder.SetPushConstants(0u, 0u, bytes)) return false;
    }
    return encoder.IsValid();
}

bool AddLuisaFullscreenPass(
    radray::RDGBuilder& graph,
    std::string_view name,
    LuisaBoundArgs args,
    radray::Rect area,
    std::span<const LuisaTarget> colors,
    const LuisaTarget* depth,
    std::array<uint32_t, 4> pushConstants) {
    if (!args.Program || args.Program->Artifact().Kind != compiler::LuisaArtifactKind::Raster) return false;
    LuisaGraphicsKey key{};
    key.Primitive.Cull = radray::gpu::CullMode::None;
    for (const auto& target : colors) {
        const auto texDesc = graph.GetTextureDescriptor(target.Texture);
        if (!texDesc) return false;
        if (!key.ColorTargets.empty() && texDesc->SampleCount != key.MultiSample.Count) return false;
        key.MultiSample.Count = texDesc->SampleCount;
        auto colorState = radray::gpu::ColorTargetState::Default(texDesc->Format);
        colorState.Blend = target.Blend;
        key.ColorTargets.push_back(colorState);
    }
    if (depth) {
        const auto texDesc = graph.GetTextureDescriptor(depth->Texture);
        if (!texDesc) return false;
        if (!key.ColorTargets.empty() && texDesc->SampleCount != key.MultiSample.Count) return false;
        key.MultiSample.Count = texDesc->SampleCount;
        key.DepthStencil = radray::gpu::DepthStencilState{
            .Format = texDesc->Format,
            .DepthCompare = radray::gpu::CompareFunction::Always,
        };
    }
    auto* pso = args.Program->Graphics(key);
    if (!pso) return false;

    const auto globals = AllocateLuisaGlobalBuffer(graph, *args.Program, 1u);
    struct PassData {
        LuisaBoundArgs Args;
        LuisaGlobalAllocation Globals;
        radray::Rect Area;
        radray::gpu::GraphicsPipelineState* Pso{nullptr};
        std::array<uint32_t, 4> Push{};
        LuisaPreparedBinding Prepared{};
    };
    auto pass = graph.AddRasterPass(
        name,
        PassData{std::move(args), globals, area, pso, pushConstants, {}},
        +[](radray::RDGRasterPassBuilder& builder, PassData& data) {
            DeclareLuisaRasterResources(builder, data.Args, data.Globals);
        },
        +[](const PassData& data, radray::RDGRasterPassContext& ctx) noexcept {
            auto& encoder = ctx.GetEncoder();
            encoder.SetViewport({float(data.Area.X), float(data.Area.Y),
                                 float(data.Area.Width), float(data.Area.Height), 0.0f, 1.0f});
            encoder.SetScissor(data.Area);
            encoder.BindGraphicsPipelineState(data.Pso);
            if (!BindPreparedLuisa(encoder, data.Prepared)) return false;
            encoder.Draw(3u, 1u, 0u, 0u);
            return encoder.IsValid();
        },
        +[](PassData& data, radray::RDGPrepareContext& ctx) noexcept {
            return PrepareLuisaBinding(ctx, data.Args, data.Globals, 0u, data.Prepared, data.Push);
        });
    pass.SetRenderArea(area);
    for (uint32_t i = 0; i < colors.size(); ++i) {
        const auto& target = colors[i];
        pass.WriteColor(i, target.Texture, target.Load, target.Store, target.Clear, target.Slice);
    }
    if (depth) {
        pass.SetDepthStencil(
            depth->Texture,
            radray::gpu::TextureSyncState::DepthStencilWrite(),
            depth->Load,
            depth->Store,
            radray::gpu::LoadAction::DontCare,
            radray::gpu::StoreAction::Discard,
            {depth->Clear.Value[0], 0u},
            depth->Slice);
    }
    return true;
}

bool PlanLuisaComputeDispatch(
    std::array<uint32_t, 3> blockSize,
    uint32_t threadsX,
    uint32_t threadsY,
    uint32_t threadsZ,
    bool fullWorkgroups,
    LuisaComputeDispatchPlan& out) noexcept {
    out = {};
    if (threadsX == 0u || threadsY == 0u || threadsZ == 0u) return false;
    if (blockSize[0] == 0u || blockSize[1] == 0u || blockSize[2] == 0u) return false;
    const std::array<uint32_t, 3> groups{
        CeilDiv(threadsX, blockSize[0]),
        CeilDiv(threadsY, blockSize[1]),
        CeilDiv(threadsZ, blockSize[2])};
    if (groups[0] == 0u || groups[1] == 0u || groups[2] == 0u ||
        groups[0] > kMaxLuisaComputeGroupsPerDim ||
        groups[1] > kMaxLuisaComputeGroupsPerDim ||
        groups[2] > kMaxLuisaComputeGroupsPerDim) {
        return false;
    }

    std::array<uint32_t, 3> push{threadsX, threadsY, threadsZ};
    if (fullWorkgroups) {
        for (size_t i = 0; i < 3; ++i) {
            const uint64_t full = uint64_t{groups[i]} * blockSize[i];
            if (full > UINT32_MAX) return false;
            push[i] = static_cast<uint32_t>(full);
        }
    }
    out.Groups = groups;
    out.PushSize = push;
    return true;
}

bool AddLuisaComputePass(
    radray::RDGBuilder& graph,
    std::string_view name,
    LuisaBoundArgs args,
    uint32_t threadsX,
    uint32_t threadsY,
    uint32_t threadsZ,
    uint32_t kernelId) {
    return AddLuisaComputePassImpl(
        graph, name, std::move(args), threadsX, threadsY, threadsZ, kernelId, false);
}

bool AddLuisaComputePassFullWorkgroups(
    radray::RDGBuilder& graph,
    std::string_view name,
    LuisaBoundArgs args,
    uint32_t logicalThreadsX,
    uint32_t logicalThreadsY,
    uint32_t logicalThreadsZ,
    uint32_t kernelId) {
    return AddLuisaComputePassImpl(
        graph, name, std::move(args), logicalThreadsX, logicalThreadsY, logicalThreadsZ, kernelId, true);
}

}  // namespace luciora
