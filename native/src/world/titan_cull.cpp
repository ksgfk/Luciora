#include "world/titan_cull.h"

#include "core/visible_scene.h"
#include "pipeline/luisa_pass.h"
#include "world/world_renderer.h"

#include <radray/logger.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>

namespace luciora {
namespace {
constexpr uint32_t kIndirectWordsPerDraw = 5u;
constexpr uint32_t kCountBufferWords = 4u;
constexpr uint32_t kCullBlockSize = 64u;
constexpr uint32_t kScanBlockSize = 256u;
constexpr uint32_t kMaxGroupsX = 32768u;
constexpr uint32_t kMaxCullCandidates = std::numeric_limits<uint32_t>::max() - kMaxGroupsX * kCullBlockSize;
static_assert(sizeof(TerrainArgument) == kIndirectWordsPerDraw * sizeof(uint32_t));
static_assert(sizeof(radray::gpu::DrawIndexedIndirectArguments) == kIndirectWordsPerDraw * sizeof(uint32_t));

struct Dispatch2DGrid {
    uint32_t GroupsX{};
    uint32_t GroupsY{};
    uint32_t ThreadsX{};
    uint32_t ThreadsY{};
};

Dispatch2DGrid Compute2DGrid(uint32_t totalItems, uint32_t blockSize) noexcept {
    const uint32_t totalGroups = static_cast<uint32_t>((uint64_t{totalItems} + blockSize - 1u) / blockSize);
    const uint32_t groupsX = std::min(totalGroups, kMaxGroupsX);
    const uint32_t groupsY = static_cast<uint32_t>((uint64_t{totalGroups} + groupsX - 1u) / groupsX);
    return {groupsX, groupsY, groupsX * blockSize, groupsY};
}

radray::RDGBufferHandle MakeDummyU32Srv(radray::RDGBuilder& graph) {
    constexpr std::array<uint32_t, 4> kZeros{};
    return graph.CreateDynamicBuffer(
        {
            .MaxSize = sizeof(kZeros),
            .Usage = radray::gpu::BufferUse::Resource,
            .Alignment = 16u,
            .Residency = radray::DynamicBufferResidency::HostOnly,
        },
        radray::RDGUploadSource::Generated(
            sizeof(kZeros),
            kZeros,
            +[](const std::array<uint32_t, 4>& val, radray::RDGUploadWriteContext& ctx) noexcept {
                if (ctx.Bytes.size() != sizeof(val)) return false;
                std::memcpy(ctx.Bytes.data(), val.data(), sizeof(val));
                return true;
            }));
}

bool CheckStorageBufferCapacity(const LuisaShaderRuntime& luisa, uint64_t requiredBytes) noexcept {
    const auto& caps = luisa.Caps();
    if (caps.MaxBufferSize > 0u && requiredBytes > caps.MaxBufferSize) return false;
    if (!luisa.TargetConfig().D3D12 && caps.MaxStorageBufferRange > 0u && requiredBytes > caps.MaxStorageBufferRange) {
        return false;
    }
    return true;
}

radray::RDGTextureHandle MakeDummyHiZ(radray::RDGBuilder& graph) {
    using radray::gpu::TextureDimension;
    using radray::gpu::TextureFormat;
    using radray::gpu::TextureUse;
    const auto tex = graph.CreateTexture({.Dim = TextureDimension::Dim2D,
                                          .Width = 1u,
                                          .Height = 1u,
                                          .DepthOrArraySize = 1u,
                                          .MipLevels = 1u,
                                          .SampleCount = 1u,
                                          .Format = TextureFormat::R32_FLOAT,
                                          .Usage = TextureUse::Resource | TextureUse::CopyDestination});
    constexpr float kZero = 0.0f;
    graph.UploadTexture(
        tex,
        {0u, 0u, 0u, 0u, 1u, 1u},
        radray::RDGTextureUploadSource::Generated(
            sizeof(kZero),
            kZero,
            +[](const float& val, radray::RDGUploadWriteContext& ctx) noexcept {
                if (ctx.Bytes.size() != sizeof(val)) return false;
                std::memcpy(ctx.Bytes.data(), &val, sizeof(val));
                return true;
            }));
    return tex;
}

}  // namespace

void TitanCull::Reset() noexcept {
    _hiZHistory = {};
    _historyWidth = 0u;
    _historyHeight = 0u;
    _historyMipLevels = 0u;
    _historyWriteSlot = 0u;
    _historyAllowReadback = false;
    _hasValidHistory = false;
    _historyEpoch = 0u;
    std::fill(std::begin(_prevProjection), std::end(_prevProjection), 0.0f);
    std::fill(std::begin(_prevViewRotation), std::end(_prevViewRotation), 0.0f);
    std::fill(std::begin(_prevCameraBlock), std::end(_prevCameraBlock), 0);
    std::fill(std::begin(_prevCameraFraction), std::end(_prevCameraFraction), 0.0f);
    _cullP1Program = {};
    _cullP2Program = {};
    _cullScanBlocksProgram = {};
    _cullScanAddProgram = {};
    _cullScatterProgram = {};
    _hiZMip0Program = {};
    _hiZMipProgram = {};
    _visMergeP2Program = {};
}

void TitanCull::InvalidateHistory() noexcept {
    _hasValidHistory = false;
}

bool TitanCull::EnsurePrograms(LuisaShaderRuntime& luisa) {
    if (!_cullP1Program) _cullP1Program = luisa.Acquire(shaders::TitanClusterCullP1ShaderDesc());
    if (!_cullP2Program) _cullP2Program = luisa.Acquire(shaders::TitanClusterCullP2ShaderDesc());
    if (!_cullScanBlocksProgram) _cullScanBlocksProgram = luisa.Acquire(shaders::TitanCullScanBlocksShaderDesc());
    if (!_cullScanAddProgram) _cullScanAddProgram = luisa.Acquire(shaders::TitanCullScanAddShaderDesc());
    if (!_cullScatterProgram) _cullScatterProgram = luisa.Acquire(shaders::TitanClusterCullScatterShaderDesc());
    if (!_hiZMip0Program) _hiZMip0Program = luisa.Acquire(shaders::TitanHiZMip0ShaderDesc());
    if (!_hiZMipProgram) _hiZMipProgram = luisa.Acquire(shaders::TitanHiZMipShaderDesc());
    if (!_visMergeP2Program) _visMergeP2Program = luisa.Acquire(shaders::TitanVisBufferMergeP2ShaderDesc());
    return bool(_cullP1Program) && bool(_cullP2Program) &&
           bool(_cullScanBlocksProgram) && bool(_cullScanAddProgram) && bool(_cullScatterProgram) &&
           bool(_hiZMip0Program) && bool(_hiZMipProgram) && bool(_visMergeP2Program);
}

bool TitanCull::EnsureHistoryTextures(radray::gpu::Device& device, uint32_t width, uint32_t height, bool allowReadback) {
    const uint32_t mipLevels = ComputeHiZMipLevels(width, height);
    const bool needReadbackUpgrade = allowReadback && !_historyAllowReadback;
    if (_hiZHistory[0] && _hiZHistory[1] &&
        _historyWidth == width && _historyHeight == height &&
        _historyMipLevels == mipLevels && !needReadbackUpgrade) {
        return true;
    }

    using radray::gpu::TextureDimension;
    using radray::gpu::TextureFormat;
    using radray::gpu::TextureUse;
    const auto usage = (allowReadback || _historyAllowReadback)
                           ? (TextureUse::Resource | TextureUse::UnorderedAccess | TextureUse::CopySource)
                           : (TextureUse::Resource | TextureUse::UnorderedAccess);
    const radray::GpuTextureDescriptor desc{
        .Dim = TextureDimension::Dim2D,
        .Width = width,
        .Height = height,
        .ArrayLayers = 1u,
        .MipLevels = mipLevels,
        .Format = TextureFormat::R32_FLOAT,
        .Usage = usage};
    auto tex0 = radray::GpuTexture::Create(device, desc);
    auto tex1 = radray::GpuTexture::Create(device, desc);
    if (!tex0 || !tex1) {
        RADRAY_ERR_LOG("Failed creating persistent Titan Hi-Z history textures ({}x{}, mips={})", width, height, mipLevels);
        return false;
    }
    _hiZHistory[0] = tex0.Release();
    _hiZHistory[1] = tex1.Release();
    _historyWidth = width;
    _historyHeight = height;
    _historyMipLevels = mipLevels;
    _historyWriteSlot = 0u;
    _historyAllowReadback = allowReadback || _historyAllowReadback;
    _hasValidHistory = false;
    return true;
}

bool TitanCull::CanUsePrevHiZ(const WorldRenderer& scene, uint32_t width, uint32_t height) const noexcept {
    if (scene.WireframeEnabled()) return false;
    if (!_hasValidHistory || !_hiZHistory[0] || !_hiZHistory[1] ||
        _historyWidth != width || _historyHeight != height || _historyMipLevels == 0u) {
        return false;
    }
    if (scene.RawScene()) {
        if (scene.RawScene()->EpochChanged() || scene.RawScene()->Epoch() != _historyEpoch) {
            return false;
        }
    } else if (_historyEpoch != 0u) {
        return false;
    }
    if (scene.HasEnvironment() && scene.Environment().has_temporal_history == 0u) {
        return false;
    }
    return true;
}

uint32_t TitanCull::ComputeHiZMipLevels(uint32_t width, uint32_t height) noexcept {
    uint32_t maxDim = std::max(width, height);
    if (maxDim == 0u) return 0u;
    uint32_t levels = 1u;
    while (maxDim > 1u) {
        maxDim >>= 1u;
        ++levels;
    }
    return levels;
}

bool TitanCull::RecordPrefixScanAndScatter(
    WorldGraph& graph,
    radray::RDGBufferHandle candidateClusters,
    uint64_t candidateBytes,
    radray::RDGBufferHandle decisionBuf,
    radray::RDGBufferHandle blockSums,
    radray::RDGBufferHandle inPhase2Queue,
    radray::RDGBufferHandle outClusters,
    radray::RDGBufferHandle outIndirect,
    radray::RDGBufferHandle outCounts,
    radray::RDGBufferHandle outPhase2Queue,
    uint32_t totalCandidates,
    uint32_t solidCandidateCount,
    bool isPhase2,
    bool useIndirectCount) {
    using radray::gpu::BufferUse;
    struct ScanLevel {
        uint32_t Count{};
        radray::RDGBufferHandle InSums{};
        radray::RDGBufferHandle Excl{};
    };
    std::array<ScanLevel, 4> levels{};
    uint32_t numLevels = 0u;
    uint32_t curCount = static_cast<uint32_t>((uint64_t{totalCandidates} + kCullBlockSize - 1u) / kCullBlockSize);
    radray::RDGBufferHandle curIn = blockSums;

    const auto dummySuperUav = graph.Graph.CreateBuffer({.Size = sizeof(shaders::TitanCullUint4),
                                                         .Usage = BufferUse::UnorderedAccess | BufferUse::Resource});
    const auto dummyCountsUav = graph.Graph.CreateBuffer({.Size = kCountBufferWords * sizeof(uint32_t),
                                                          .Usage = BufferUse::UnorderedAccess | BufferUse::Resource});

    while (true) {
        if (numLevels >= levels.size()) return false;
        const auto exclBuf = graph.Graph.CreateBuffer({.Size = uint64_t{curCount} * sizeof(shaders::TitanCullUint4),
                                                       .Usage = BufferUse::UnorderedAccess | BufferUse::Resource});
        levels[numLevels] = {curCount, curIn, exclBuf};
        ++numLevels;

        const bool isTop = curCount <= kScanBlockSize;
        const uint32_t superCount = static_cast<uint32_t>((uint64_t{curCount} + kScanBlockSize - 1u) / kScanBlockSize);
        const auto superBuf = isTop
                                  ? dummySuperUav
                                  : graph.Graph.CreateBuffer({.Size = uint64_t{superCount} * sizeof(shaders::TitanCullUint4),
                                                              .Usage = BufferUse::UnorderedAccess | BufferUse::Resource});
        const auto targetCounts = isTop ? outCounts : dummyCountsUav;
        const auto grid = Compute2DGrid(curCount, kScanBlockSize);
        const shaders::TitanCullScanParams scanParams{curCount, grid.GroupsX, isTop ? 1u : 0u, 0u};
        if (!AddLuisaComputePass(
                graph.Graph,
                isPhase2 ? "Titan.CullScanBlocksP2" : "Titan.CullScanBlocksP1",
                BindLuisaArgs(
                    _cullScanBlocksProgram,
                    scanParams,
                    LuisaBufferInput{.Buffer = curIn},
                    LuisaBufferInput{.Buffer = exclBuf},
                    LuisaBufferInput{.Buffer = superBuf},
                    LuisaBufferInput{.Buffer = targetCounts}),
                grid.ThreadsX, grid.ThreadsY, 1u)) {
            RADRAY_ERR_LOG("Failed building TitanCull block scan pass");
            return false;
        }
        if (isTop) break;
        curCount = superCount;
        curIn = superBuf;
    }

    for (uint32_t lvl = numLevels; lvl > 1u; --lvl) {
        const auto& child = levels[lvl - 2u];
        const auto& parent = levels[lvl - 1u];
        const auto grid = Compute2DGrid(child.Count, kScanBlockSize);
        const shaders::TitanCullScanParams addParams{child.Count, grid.GroupsX, 0u, 0u};
        if (!AddLuisaComputePass(
                graph.Graph,
                isPhase2 ? "Titan.CullScanAddP2" : "Titan.CullScanAddP1",
                BindLuisaArgs(
                    _cullScanAddProgram,
                    addParams,
                    LuisaBufferInput{.Buffer = parent.Excl},
                    LuisaBufferInput{.Buffer = child.Excl}),
                grid.ThreadsX, grid.ThreadsY, 1u)) {
            RADRAY_ERR_LOG("Failed building TitanCull block scan propagate pass");
            return false;
        }
    }

    const auto scatterGrid = Compute2DGrid(totalCandidates, kCullBlockSize);
    const uint32_t scatterFlags = (isPhase2 ? shaders::kTitanCullScatterIsPhase2 : 0u) |
                                  (useIndirectCount ? 0u : shaders::kTitanCullScatterZeroTailIndirect);
    const shaders::TitanCullScatterParams scatterParams{
        totalCandidates,
        solidCandidateCount,
        scatterGrid.GroupsX,
        scatterFlags};
    if (!AddLuisaComputePass(
            graph.Graph,
            isPhase2 ? "Titan.CullScatterP2" : "Titan.CullScatterP1",
            BindLuisaArgs(
                _cullScatterProgram,
                scatterParams,
                LuisaBufferInput{.Buffer = candidateClusters, .Offset = 0u, .Size = candidateBytes},
                LuisaBufferInput{.Buffer = decisionBuf},
                LuisaBufferInput{.Buffer = levels[0].Excl},
                LuisaBufferInput{.Buffer = outCounts},
                LuisaBufferInput{.Buffer = inPhase2Queue},
                LuisaBufferInput{.Buffer = outClusters},
                LuisaBufferInput{.Buffer = outIndirect},
                LuisaBufferInput{.Buffer = outPhase2Queue}),
            scatterGrid.ThreadsX, scatterGrid.ThreadsY, 1u)) {
        RADRAY_ERR_LOG("Failed building TitanCull scatter pass");
        return false;
    }
    return true;
}

bool TitanCull::CullMainFrustum(
    WorldGraph& graph,
    const WorldRenderer& scene,
    radray::RDGBufferHandle candidateClusters,
    uint32_t solidCandidateCount,
    uint32_t cutoutCandidateCount,
    uint32_t width,
    uint32_t height,
    uint32_t cullFlags,
    TitanCullOutputs& out,
    bool allowReadback,
    bool forceIndirectFallback) {
    out = {};
    const uint64_t totalCandidates64 = uint64_t{solidCandidateCount} + uint64_t{cutoutCandidateCount};
    if (totalCandidates64 > kMaxCullCandidates) {
        RADRAY_ERR_LOG("TitanCull candidate count overflow: solid={} cutout={}", solidCandidateCount, cutoutCandidateCount);
        return false;
    }
    const uint32_t totalCandidates = static_cast<uint32_t>(totalCandidates64);
    if (totalCandidates == 0u || width == 0u || height == 0u) return true;

    const auto& caps = graph.Luisa.Caps();
    if (!caps.IndirectDraw || !caps.IndirectFirstInstance || caps.MaxDrawIndirectCount == 0u) {
        RADRAY_ERR_LOG("TitanCull requires IndirectDraw and IndirectFirstInstance device capabilities");
        return false;
    }
    const uint64_t candidateBytes = uint64_t{totalCandidates} * sizeof(shaders::TitanClusterInstanceData);
    if (!CheckStorageBufferCapacity(graph.Luisa, candidateBytes)) {
        RADRAY_ERR_LOG("TitanCull candidate buffer ({} bytes) exceeds device storage buffer limit", candidateBytes);
        return false;
    }
    if (!EnsurePrograms(graph.Luisa)) {
        RADRAY_ERR_LOG("Failed acquiring TitanCull Luisa programs");
        return false;
    }

    using radray::gpu::BufferUse;
    const bool useIndirectCount = !forceIndirectFallback &&
                                  caps.IndirectDrawCount &&
                                  solidCandidateCount <= caps.MaxDrawIndirectCount &&
                                  cutoutCandidateCount <= caps.MaxDrawIndirectCount;
    const auto extraUse = allowReadback ? BufferUse::CopySource : BufferUse::UNKNOWN;

    const auto outClusters = graph.Graph.CreateBuffer({
        .Size = candidateBytes,
        .Usage = BufferUse::Vertex | BufferUse::UnorderedAccess | BufferUse::Resource | BufferUse::CopyDestination | extraUse,
    });
    const uint64_t indirectBytes = uint64_t{totalCandidates} * kIndirectWordsPerDraw * sizeof(uint32_t);
    const auto outIndirect = graph.Graph.CreateBuffer({
        .Size = indirectBytes,
        .Usage = BufferUse::UnorderedAccess | BufferUse::Indirect | BufferUse::Resource | BufferUse::CopyDestination | extraUse,
    });
    const auto outCounts = graph.Graph.CreateBuffer({
        .Size = kCountBufferWords * sizeof(uint32_t),
        .Usage = BufferUse::UnorderedAccess | BufferUse::Indirect | BufferUse::Resource | BufferUse::CopyDestination | extraUse,
    });
    const auto phase2Queue = graph.Graph.CreateBuffer({
        .Size = uint64_t{totalCandidates} * sizeof(uint32_t),
        .Usage = BufferUse::UnorderedAccess | BufferUse::Resource | BufferUse::CopyDestination | extraUse,
    });

    const uint32_t numGroups = static_cast<uint32_t>((uint64_t{totalCandidates} + kCullBlockSize - 1u) / kCullBlockSize);
    const auto decisionBuf = graph.Graph.CreateBuffer({.Size = uint64_t{totalCandidates} * sizeof(uint32_t),
                                                       .Usage = BufferUse::UnorderedAccess | BufferUse::Resource});
    const auto blockSums = graph.Graph.CreateBuffer({.Size = uint64_t{numGroups} * sizeof(shaders::TitanCullUint4),
                                                     .Usage = BufferUse::UnorderedAccess | BufferUse::Resource});

    uint32_t effectiveFlags = cullFlags;
    if (scene.WireframeEnabled()) {
        // 1px wireframe lines can rasterize pixels even when filled triangle bounds miss half-integer
        // centers or extend 0.5px outside projected triangle UV bounds.
        effectiveFlags &= ~(shaders::kTitanCullSubpixel | shaders::kTitanCullPrevHiZ);
    }

    const auto& view = scene.View();
    float backfaceEyeOffset[3]{};
    if ((effectiveFlags & shaders::kTitanCullBackface) != 0u &&
        !ComputeBackfaceEyeOffset(view, backfaceEyeOffset)) {
        effectiveFlags &= ~shaders::kTitanCullBackface;
    }

    const bool usePrevHiZ = ((effectiveFlags & shaders::kTitanCullPrevHiZ) != 0u) && CanUsePrevHiZ(scene, width, height);
    radray::RDGTextureHandle prevHiZHandle{};
    radray::RDGTextureViewDescriptor prevHiZView{};
    if (usePrevHiZ) {
        const uint32_t prevSlot = _historyWriteSlot ^ 1u;
        prevHiZHandle = graph.Graph.ImportPersistentOwned(_hiZHistory[prevSlot]);
        prevHiZView = {
            .Dim = radray::gpu::TextureDimension::Dim2D,
            .Range = {.BaseArrayLayer = 0u,
                      .ArrayLayerCount = 1u,
                      .BaseMipLevel = 0u,
                      .MipLevelCount = _historyMipLevels,
                      .Aspects = radray::gpu::TextureAspect::Color},
            .Usage = radray::gpu::TextureViewUsage::Resource};
    } else {
        prevHiZHandle = MakeDummyHiZ(graph.Graph);
        prevHiZView = {
            .Dim = radray::gpu::TextureDimension::Dim2D,
            .Range = radray::gpu::SubresourceRange::AllSub(),
            .Usage = radray::gpu::TextureViewUsage::Resource};
    }

    const auto evalGrid = Compute2DGrid(totalCandidates, kCullBlockSize);
    const auto frustum = Frustum::From(view);
    shaders::TitanClusterCullParams params{};
    std::copy_n(view.projection, 16u, params.Projection);
    std::copy_n(view.view_rotation, 16u, params.ViewRotation);
    for (uint32_t i = 0u; i < 6u; ++i) {
        std::copy_n(frustum.Planes[i].data(), 4u, params.FrustumPlanes + i * 4u);
    }
    std::copy_n(view.camera_block, 3u, params.CameraBlock);
    params.SolidCandidateCount = solidCandidateCount;
    std::copy_n(view.camera_fraction, 3u, params.CameraFraction);
    params.CutoutCandidateCount = cutoutCandidateCount;
    params.ScreenWidth = width;
    params.ScreenHeight = height;
    params.Flags = effectiveFlags;
    params.GridGroupsX = evalGrid.GroupsX;
    std::copy_n(backfaceEyeOffset, 3u, params.BackfaceEyeOffset);

    if (usePrevHiZ) {
        std::copy_n(_prevProjection, 16u, params.PrevProjection);
        std::copy_n(_prevViewRotation, 16u, params.PrevViewRotation);
        for (uint32_t axis = 0u; axis < 3u; ++axis) {
            const double delta = (double(view.camera_block[axis]) - double(_prevCameraBlock[axis])) +
                                 (double(view.camera_fraction[axis]) - double(_prevCameraFraction[axis]));
            params.PrevCameraOffset[axis] = static_cast<float>(delta);
        }
        params.HasPrevHiZ = 1u;
        params.PrevWidth = _historyWidth;
        params.PrevHeight = _historyHeight;
        params.PrevHiZMipCount = _historyMipLevels;
    }

    const auto pagesInput = scene.TerrainBindlessInput();
    if (!AddLuisaComputePass(
            graph.Graph,
            "Titan.CullP1",
            BindLuisaArgs(
                _cullP1Program,
                params,
                pagesInput,
                LuisaBufferInput{.Buffer = candidateClusters, .Offset = 0u, .Size = candidateBytes},
                LuisaTextureInput{.Texture = prevHiZHandle, .View = prevHiZView},
                LuisaBufferInput{.Buffer = decisionBuf},
                LuisaBufferInput{.Buffer = blockSums}),
            evalGrid.ThreadsX, evalGrid.ThreadsY, 1u)) {
        RADRAY_ERR_LOG("Failed building Titan.CullP1 pass");
        return false;
    }

    const auto dummyInQueue = MakeDummyU32Srv(graph.Graph);
    if (!RecordPrefixScanAndScatter(
            graph, candidateClusters, candidateBytes, decisionBuf, blockSums, dummyInQueue,
            outClusters, outIndirect, outCounts, phase2Queue,
            totalCandidates, solidCandidateCount, false, useIndirectCount)) {
        return false;
    }

    out.SurvivingClusters = outClusters;
    out.IndirectArgs = outIndirect;
    out.IndirectCounts = outCounts;
    out.Phase2Queue = phase2Queue;
    out.UseIndirectCount = useIndirectCount;
    out.HasPhase2 = usePrevHiZ;
    return true;
}

bool TitanCull::CullPhase2(
    WorldGraph& graph,
    const WorldRenderer& scene,
    radray::RDGBufferHandle candidateClusters,
    const TitanCullOutputs& phase1,
    radray::RDGTextureHandle earlyHiZ,
    uint32_t solidCandidateCount,
    uint32_t cutoutCandidateCount,
    uint32_t width,
    uint32_t height,
    uint32_t cullFlags,
    TitanCullOutputs& out,
    bool allowReadback,
    bool forceIndirectFallback) {
    out = {};
    const uint64_t totalCandidates64 = uint64_t{solidCandidateCount} + uint64_t{cutoutCandidateCount};
    if (totalCandidates64 > kMaxCullCandidates) {
        RADRAY_ERR_LOG("TitanCull Phase2 candidate count overflow: solid={} cutout={}", solidCandidateCount, cutoutCandidateCount);
        return false;
    }
    const uint32_t totalCandidates = static_cast<uint32_t>(totalCandidates64);
    if (totalCandidates == 0u || width == 0u || height == 0u || !phase1.HasPhase2) return true;

    const auto& caps = graph.Luisa.Caps();
    if (!caps.IndirectDraw || !caps.IndirectFirstInstance || caps.MaxDrawIndirectCount == 0u) {
        RADRAY_ERR_LOG("TitanCull Phase2 requires IndirectDraw and IndirectFirstInstance device capabilities");
        return false;
    }
    const uint64_t candidateBytes = uint64_t{totalCandidates} * sizeof(shaders::TitanClusterInstanceData);
    if (!CheckStorageBufferCapacity(graph.Luisa, candidateBytes)) {
        RADRAY_ERR_LOG("TitanCull Phase2 candidate buffer ({} bytes) exceeds device storage buffer limit", candidateBytes);
        return false;
    }
    if (!EnsurePrograms(graph.Luisa)) {
        RADRAY_ERR_LOG("Failed acquiring TitanCull Phase2 Luisa programs");
        return false;
    }

    using radray::gpu::BufferUse;
    const bool useIndirectCount = !forceIndirectFallback &&
                                  caps.IndirectDrawCount &&
                                  solidCandidateCount <= caps.MaxDrawIndirectCount &&
                                  cutoutCandidateCount <= caps.MaxDrawIndirectCount;
    const auto extraUse = allowReadback ? BufferUse::CopySource : BufferUse::UNKNOWN;

    const auto outClusters = graph.Graph.CreateBuffer({
        .Size = candidateBytes,
        .Usage = BufferUse::Vertex | BufferUse::UnorderedAccess | BufferUse::Resource | BufferUse::CopyDestination | extraUse,
    });
    const uint64_t indirectBytes = uint64_t{totalCandidates} * kIndirectWordsPerDraw * sizeof(uint32_t);
    const auto outIndirect = graph.Graph.CreateBuffer({
        .Size = indirectBytes,
        .Usage = BufferUse::UnorderedAccess | BufferUse::Indirect | BufferUse::Resource | BufferUse::CopyDestination | extraUse,
    });
    const auto outCounts = graph.Graph.CreateBuffer({
        .Size = kCountBufferWords * sizeof(uint32_t),
        .Usage = BufferUse::UnorderedAccess | BufferUse::Indirect | BufferUse::Resource | BufferUse::CopyDestination | extraUse,
    });

    const uint32_t numGroups = static_cast<uint32_t>((uint64_t{totalCandidates} + kCullBlockSize - 1u) / kCullBlockSize);
    const auto decisionBuf = graph.Graph.CreateBuffer({.Size = uint64_t{totalCandidates} * sizeof(uint32_t),
                                                       .Usage = BufferUse::UnorderedAccess | BufferUse::Resource});
    const auto blockSums = graph.Graph.CreateBuffer({.Size = uint64_t{numGroups} * sizeof(shaders::TitanCullUint4),
                                                     .Usage = BufferUse::UnorderedAccess | BufferUse::Resource});
    const auto dummyOutQueue = graph.Graph.CreateBuffer({.Size = sizeof(shaders::TitanCullUint4),
                                                         .Usage = BufferUse::UnorderedAccess | BufferUse::Resource});

    const uint32_t mipLevels = ComputeHiZMipLevels(width, height);
    const radray::RDGTextureViewDescriptor earlyHiZView{
        .Dim = radray::gpu::TextureDimension::Dim2D,
        .Range = {.BaseArrayLayer = 0u,
                  .ArrayLayerCount = 1u,
                  .BaseMipLevel = 0u,
                  .MipLevelCount = mipLevels,
                  .Aspects = radray::gpu::TextureAspect::Color},
        .Usage = radray::gpu::TextureViewUsage::Resource};

    const auto evalGrid = Compute2DGrid(totalCandidates, kCullBlockSize);
    const auto& view = scene.View();
    shaders::TitanClusterCullP2Params params{};
    std::copy_n(view.projection, 16u, params.Projection);
    std::copy_n(view.view_rotation, 16u, params.ViewRotation);
    std::copy_n(view.camera_block, 3u, params.CameraBlock);
    params.SolidCandidateCount = solidCandidateCount;
    std::copy_n(view.camera_fraction, 3u, params.CameraFraction);
    params.CutoutCandidateCount = cutoutCandidateCount;
    params.ScreenWidth = width;
    params.ScreenHeight = height;
    params.HiZMipCount = mipLevels;
    params.Flags = cullFlags;
    params.GridGroupsX = evalGrid.GroupsX;

    const auto pagesInput = scene.TerrainBindlessInput();
    if (!AddLuisaComputePass(
            graph.Graph,
            "Titan.CullP2",
            BindLuisaArgs(
                _cullP2Program,
                params,
                pagesInput,
                LuisaBufferInput{.Buffer = candidateClusters, .Offset = 0u, .Size = candidateBytes},
                LuisaTextureInput{.Texture = earlyHiZ, .View = earlyHiZView},
                LuisaBufferInput{.Buffer = phase1.IndirectCounts},
                LuisaBufferInput{.Buffer = phase1.Phase2Queue},
                LuisaBufferInput{.Buffer = decisionBuf},
                LuisaBufferInput{.Buffer = blockSums}),
            evalGrid.ThreadsX, evalGrid.ThreadsY, 1u)) {
        RADRAY_ERR_LOG("Failed building Titan.CullP2 pass");
        return false;
    }

    if (!RecordPrefixScanAndScatter(
            graph, candidateClusters, candidateBytes, decisionBuf, blockSums, phase1.Phase2Queue,
            outClusters, outIndirect, outCounts, dummyOutQueue,
            totalCandidates, solidCandidateCount, true, useIndirectCount)) {
        return false;
    }

    out.SurvivingClusters = outClusters;
    out.IndirectArgs = outIndirect;
    out.IndirectCounts = outCounts;
    out.UseIndirectCount = useIndirectCount;
    out.HasPhase2 = false;
    return true;
}

bool TitanCull::MergePhase2VisBuffer(
    WorldGraph& graph,
    radray::RDGTextureHandle visP1,
    radray::RDGTextureHandle visP2,
    radray::RDGTextureHandle earlyHiZ,
    radray::RDGTextureHandle mainDepth,
    radray::RDGTextureHandle dstVisBuffer,
    uint32_t width,
    uint32_t height) {
    if (!visP1.IsValid() || !visP2.IsValid() || !earlyHiZ.IsValid() ||
        !mainDepth.IsValid() || !dstVisBuffer.IsValid() || width == 0u || height == 0u) {
        return false;
    }
    if (!EnsurePrograms(graph.Luisa)) {
        RADRAY_ERR_LOG("Failed acquiring Titan.VisBufferMergeP2 Luisa program");
        return false;
    }

    using radray::gpu::TextureAspect;
    using radray::gpu::TextureDimension;
    using radray::gpu::TextureViewUsage;

    const radray::RDGTextureViewDescriptor colorSrv{
        .Dim = TextureDimension::Dim2D,
        .Range = {.BaseArrayLayer = 0u, .ArrayLayerCount = 1u, .BaseMipLevel = 0u, .MipLevelCount = 1u, .Aspects = TextureAspect::Color},
        .Usage = TextureViewUsage::Resource};
    const radray::RDGTextureViewDescriptor depthSrv{
        .Dim = TextureDimension::Dim2D,
        .Range = {.BaseArrayLayer = 0u, .ArrayLayerCount = 1u, .BaseMipLevel = 0u, .MipLevelCount = 1u, .Aspects = TextureAspect::Depth},
        .Usage = TextureViewUsage::Resource};
    const radray::RDGTextureViewDescriptor visUav{
        .Dim = TextureDimension::Dim2D,
        .Range = {.BaseArrayLayer = 0u, .ArrayLayerCount = 1u, .BaseMipLevel = 0u, .MipLevelCount = 1u, .Aspects = TextureAspect::Color},
        .Usage = TextureViewUsage::UnorderedAccess};

    const shaders::TitanHiZMip0Params mergeParams{width, height, {0u, 0u}};
    if (!AddLuisaComputePass(
            graph.Graph,
            "Titan.VisBufferMergeP2",
            BindLuisaArgs(
                _visMergeP2Program,
                mergeParams,
                LuisaTextureInput{.Texture = visP1, .View = colorSrv},
                LuisaTextureInput{.Texture = visP2, .View = colorSrv},
                LuisaTextureInput{.Texture = earlyHiZ, .View = colorSrv},
                LuisaTextureInput{.Texture = mainDepth, .View = depthSrv},
                LuisaTextureInput{.Texture = dstVisBuffer, .View = visUav}),
            width, height, 1u)) {
        RADRAY_ERR_LOG("Failed building Titan.VisBufferMergeP2 pass");
        return false;
    }
    return true;
}

bool TitanCull::RecordHiZPasses(
    WorldGraph& graph,
    radray::RDGTextureHandle mainDepth,
    radray::RDGTextureHandle dstHiZ,
    uint32_t width,
    uint32_t height,
    uint32_t mipLevels,
    const char* mip0Name,
    const char* mipName) {
    using radray::gpu::TextureAspect;
    using radray::gpu::TextureDimension;
    using radray::gpu::TextureViewUsage;

    const radray::RDGTextureViewDescriptor depthSrv{
        .Dim = TextureDimension::Dim2D,
        .Range = {.BaseArrayLayer = 0u, .ArrayLayerCount = 1u, .BaseMipLevel = 0u, .MipLevelCount = 1u, .Aspects = TextureAspect::Depth},
        .Usage = TextureViewUsage::Resource};
    const radray::RDGTextureViewDescriptor mip0Uav{
        .Dim = TextureDimension::Dim2D,
        .Range = {.BaseArrayLayer = 0u, .ArrayLayerCount = 1u, .BaseMipLevel = 0u, .MipLevelCount = 1u, .Aspects = TextureAspect::Color},
        .Usage = TextureViewUsage::UnorderedAccess};
    const shaders::TitanHiZMip0Params mip0Params{width, height, {0u, 0u}};
    if (!AddLuisaComputePass(
            graph.Graph,
            mip0Name,
            BindLuisaArgs(
                _hiZMip0Program,
                mip0Params,
                LuisaTextureInput{.Texture = mainDepth, .View = depthSrv},
                LuisaTextureInput{.Texture = dstHiZ, .View = mip0Uav}),
            width, height, 1u)) {
        RADRAY_ERR_LOG("Failed building {} pass", mip0Name);
        return false;
    }

    uint32_t srcW = width;
    uint32_t srcH = height;
    for (uint32_t mip = 1u; mip < mipLevels; ++mip) {
        const uint32_t dstW = std::max(1u, srcW >> 1u);
        const uint32_t dstH = std::max(1u, srcH >> 1u);
        const radray::RDGTextureViewDescriptor srcSrv{
            .Dim = TextureDimension::Dim2D,
            .Range = {.BaseArrayLayer = 0u, .ArrayLayerCount = 1u, .BaseMipLevel = mip - 1u, .MipLevelCount = 1u, .Aspects = TextureAspect::Color},
            .Usage = TextureViewUsage::Resource};
        const radray::RDGTextureViewDescriptor dstUav{
            .Dim = TextureDimension::Dim2D,
            .Range = {.BaseArrayLayer = 0u, .ArrayLayerCount = 1u, .BaseMipLevel = mip, .MipLevelCount = 1u, .Aspects = TextureAspect::Color},
            .Usage = TextureViewUsage::UnorderedAccess};
        const shaders::TitanHiZMipParams mipParams{srcW, srcH, dstW, dstH};
        if (!AddLuisaComputePass(
                graph.Graph,
                mipName,
                BindLuisaArgs(
                    _hiZMipProgram,
                    mipParams,
                    LuisaTextureInput{.Texture = dstHiZ, .View = srcSrv},
                    LuisaTextureInput{.Texture = dstHiZ, .View = dstUav}),
                dstW, dstH, 1u)) {
            RADRAY_ERR_LOG("Failed building {} pass (mip {})", mipName, mip);
            return false;
        }
        srcW = dstW;
        srcH = dstH;
    }
    return true;
}

bool TitanCull::BuildHiZ(
    WorldGraph& graph,
    radray::RDGTextureHandle mainDepth,
    uint32_t width,
    uint32_t height,
    radray::RDGTextureHandle& outHiZ,
    bool allowReadback) {
    outHiZ = {};
    if (!mainDepth.IsValid() || width == 0u || height == 0u) return false;
    if (!EnsurePrograms(graph.Luisa)) {
        RADRAY_ERR_LOG("Failed acquiring Titan Hi-Z Luisa programs");
        return false;
    }

    using radray::gpu::TextureDimension;
    using radray::gpu::TextureFormat;
    using radray::gpu::TextureUse;

    const uint32_t mipLevels = ComputeHiZMipLevels(width, height);
    const auto usage = allowReadback
                           ? (TextureUse::Resource | TextureUse::UnorderedAccess | TextureUse::CopySource)
                           : (TextureUse::Resource | TextureUse::UnorderedAccess);
    const auto hiZ = graph.Graph.CreateTexture({.Dim = TextureDimension::Dim2D,
                                                .Width = width,
                                                .Height = height,
                                                .DepthOrArraySize = 1u,
                                                .MipLevels = mipLevels,
                                                .SampleCount = 1u,
                                                .Format = TextureFormat::R32_FLOAT,
                                                .Usage = usage});
    if (!RecordHiZPasses(graph, mainDepth, hiZ, width, height, mipLevels, "Titan.HiZEarlyMip0", "Titan.HiZEarlyMip")) {
        return false;
    }
    outHiZ = hiZ;
    return true;
}

bool TitanCull::BuildOpaqueDepthSnapshot(
    WorldGraph& graph,
    radray::RDGTextureHandle mainDepth,
    uint32_t width,
    uint32_t height,
    radray::RDGTextureHandle& outDepth) {
    outDepth = {};
    if (!mainDepth.IsValid() || width == 0u || height == 0u) return false;
    if (!EnsurePrograms(graph.Luisa)) {
        RADRAY_ERR_LOG("Failed acquiring Titan Hi-Z Luisa programs");
        return false;
    }

    using radray::gpu::TextureDimension;
    using radray::gpu::TextureFormat;
    using radray::gpu::TextureUse;

    const auto snap = graph.Graph.CreateTexture({.Dim = TextureDimension::Dim2D,
                                                 .Width = width,
                                                 .Height = height,
                                                 .DepthOrArraySize = 1u,
                                                 .MipLevels = 1u,
                                                 .SampleCount = 1u,
                                                 .Format = TextureFormat::R32_FLOAT,
                                                 .Usage = TextureUse::Resource | TextureUse::UnorderedAccess});
    if (!RecordHiZPasses(graph, mainDepth, snap, width, height, 1u, "Titan.OpaqueDepthSnap", "Titan.OpaqueDepthSnap")) {
        return false;
    }
    outDepth = snap;
    return true;
}

bool TitanCull::BuildFinalHiZ(
    WorldGraph& graph,
    radray::RDGTextureHandle mainDepth,
    uint32_t width,
    uint32_t height,
    radray::RDGTextureHandle& outHiZ,
    bool allowReadback) {
    outHiZ = {};
    if (!mainDepth.IsValid() || width == 0u || height == 0u) return false;
    if (!EnsurePrograms(graph.Luisa) || !EnsureHistoryTextures(graph.Luisa.Device(), width, height, allowReadback)) {
        return false;
    }

    const auto finalHiZ = graph.Graph.ImportPersistentOwned(_hiZHistory[_historyWriteSlot]);
    if (!RecordHiZPasses(graph, mainDepth, finalHiZ, width, height, _historyMipLevels, "Titan.HiZMip0", "Titan.HiZMip")) {
        return false;
    }
    graph.Graph.MarkOutput(finalHiZ);
    outHiZ = finalHiZ;
    return true;
}

void TitanCull::CommitHistory(const WorldRenderer& scene, uint32_t width, uint32_t height) noexcept {
    if (!_hiZHistory[0] || !_hiZHistory[1] || _historyWidth != width || _historyHeight != height) {
        return;
    }
    const auto& view = scene.View();
    std::copy_n(view.projection, 16u, _prevProjection);
    std::copy_n(view.view_rotation, 16u, _prevViewRotation);
    std::copy_n(view.camera_block, 3u, _prevCameraBlock);
    std::copy_n(view.camera_fraction, 3u, _prevCameraFraction);
    _historyWriteSlot ^= 1u;
    _historyEpoch = scene.RawScene() ? scene.RawScene()->Epoch() : 0u;
    _hasValidHistory = true;
}

}  // namespace luciora
