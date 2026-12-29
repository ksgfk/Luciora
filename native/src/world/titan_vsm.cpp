#include "world/titan_vsm.h"

#include "abi/exception.h"
#include "core/visible_scene.h"
#include "geometry/static_geometry_registry.h"
#include "graph/frame_upload.h"
#include "pipeline/immediate_draw.h"
#include "pipeline/luisa_pass.h"
#include "world/titan_atmosphere.h"
#include "world/world_renderer.h"

#include <radray/logger.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <numeric>
#include <vector>

namespace luciora {
namespace {

constexpr std::array<float, shaders::kTitanVsmMaxCascades> kCascadeRadii{16.0f, 48.0f, 128.0f, 288.0f};
constexpr float kLightQuantScale = 400.0f;  // ~0.0025 rad step without polar singularity.
constexpr uint32_t kIndirectWordsPerDraw = 5u;
constexpr uint32_t kCountBufferWords = 4u;
constexpr uint32_t kMaxDrawCapPerLayer = 1u << 20u;
constexpr uint32_t kMaxDynInstancesPerSubBatch = 1024u;
constexpr uint32_t kMaxDynPairsPerBatch = kMaxDynInstancesPerSubBatch * shaders::kTitanVsmMaxDynamicPages;
constexpr uint32_t kMaxComputeGroupsPerDim = 65535u;
constexpr uint32_t kCullComputeBlockSize = 64u;
constexpr uint32_t kFallbackQuadCount = 64u;
constexpr uint32_t kFallbackIndexCount = kFallbackQuadCount * 6u;
constexpr float kDirtyBoxMargin = 0.05f;
constexpr float kZSnapHysteresis = 16.0f;
constexpr float kClusterLocalMinBound = -8.05f;
constexpr float kClusterLocalMaxBound = 24.05f;
constexpr int64_t kReanchorDistance = 1024;

float Dot3(const float (&a)[3], const float (&b)[3]) noexcept {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

void Cross3(const float (&a)[3], const float (&b)[3], float (&out)[3]) noexcept {
    out[0] = a[1] * b[2] - a[2] * b[1];
    out[1] = a[2] * b[0] - a[0] * b[2];
    out[2] = a[0] * b[1] - a[1] * b[0];
}

bool Normalize3(float (&v)[3]) noexcept {
    const double lenSq = double(v[0]) * v[0] + double(v[1]) * v[1] + double(v[2]) * v[2];
    if (!std::isfinite(lenSq) || lenSq <= 1e-12) return false;
    const double invLen = 1.0 / std::sqrt(lenSq);
    v[0] = static_cast<float>(v[0] * invLen);
    v[1] = static_cast<float>(v[1] * invLen);
    v[2] = static_cast<float>(v[2] * invLen);
    return true;
}

bool SelectActiveLightDirection(const luciora_environment_desc& env,
                                float (&outDir)[3],
                                bool& outTrackingSun,
                                bool& outTrackingMoon) noexcept {
    outTrackingSun = false;
    outTrackingMoon = false;
    if ((env.dimension_flags & (LUCIORA_DIM_NETHER | LUCIORA_DIM_END)) != 0u) {
        return false;
    }
    const auto checkDir = [&](const float (&dir)[3]) noexcept {
        const float lenSq = Dot3(dir, dir);
        if (lenSq <= 0.25f) return false;
        float cand[3]{dir[0], dir[1], dir[2]};
        if (!Normalize3(cand) || cand[1] <= -0.02f) return false;
        outDir[0] = cand[0];
        outDir[1] = cand[1];
        outDir[2] = cand[2];
        return true;
    };
    if (checkDir(env.sun_direction)) {
        outTrackingSun = true;
        return true;
    }
    if (checkDir(env.moon_direction)) {
        outTrackingMoon = true;
        return true;
    }
    return false;
}

shaders::TitanVsmLightBox ProjectWorldBoxToLightSpace(
    const float (&bMin)[3],
    const float (&bMax)[3],
    const float (&right)[3],
    const float (&up)[3],
    const float (&fwd)[3]) noexcept {
    float minX = std::numeric_limits<float>::max();
    float minY = std::numeric_limits<float>::max();
    float minZ = std::numeric_limits<float>::max();
    float maxX = std::numeric_limits<float>::lowest();
    float maxY = std::numeric_limits<float>::lowest();
    float maxZ = std::numeric_limits<float>::lowest();
    for (uint32_t corner = 0u; corner < 8u; ++corner) {
        const float p[3]{
            (corner & 1u) != 0u ? bMax[0] : bMin[0],
            (corner & 2u) != 0u ? bMax[1] : bMin[1],
            (corner & 4u) != 0u ? bMax[2] : bMin[2]};
        const float lx = Dot3(p, right);
        const float ly = Dot3(p, up);
        const float lz = Dot3(p, fwd);
        minX = std::min(minX, lx);
        minY = std::min(minY, ly);
        minZ = std::min(minZ, lz);
        maxX = std::max(maxX, lx);
        maxY = std::max(maxY, ly);
        maxZ = std::max(maxZ, lz);
    }
    return {minX, minY, minZ, 0.0f, maxX, maxY, maxZ, 0.0f};
}

uint32_t EncodeFilterMode(uint32_t format, const luciora_gpu_texture_sampling& sampling) noexcept {
    const uint32_t bits = format & 63u;
    const bool noMip = (bits & 32u) != 0u || !std::isfinite(sampling.max_lod) || sampling.max_lod < 0.5f;
    const bool linear = ((bits & 4u) != 0u) || ((bits & 8u) != 0u);
    if (!noMip && sampling.max_anisotropy > 1u) return 3u;
    if (!noMip && linear && (bits & 16u) != 0u) return 2u;
    if (linear) return 1u;
    return 0u;
}

radray::gpu::SubresourceRange ClampedMipRange(uint32_t format, const luciora_gpu_texture& tex, const luciora_gpu_texture_sampling& sampling) noexcept {
    constexpr uint32_t kMaxReasonableMips = 64u;
    const uint32_t totalMips = std::clamp(tex.Desc.MipLevels, 1u, kMaxReasonableMips);
    const uint32_t baseMip = std::min(sampling.base_mip, totalMips - 1u);
    const uint32_t avail = totalMips - baseMip;
    uint32_t mipCount = sampling.mip_count ? std::min(sampling.mip_count, avail) : avail;
    const uint32_t bits = format & 63u;
    if ((bits & 32u) != 0u || !std::isfinite(sampling.max_lod) || sampling.max_lod < 0.5f) {
        mipCount = 1u;
    } else {
        const float maxLevelsF = std::floor(sampling.max_lod) + 1.0f;
        if (maxLevelsF < static_cast<float>(mipCount)) {
            mipCount = std::max(1u, static_cast<uint32_t>(maxLevelsF));
        }
    }
    return {
        .BaseArrayLayer = 0u,
        .ArrayLayerCount = 1u,
        .BaseMipLevel = baseMip,
        .MipLevelCount = std::max(1u, mipCount),
        .Aspects = radray::gpu::TextureAspect::Color};
}

uint32_t MaxElementsPerComputeDispatch(
    const DeviceCaps& caps,
    uint64_t elementBytes,
    uint64_t spirvElemAlignBytes,
    uint32_t blockSize) noexcept {
    const uint64_t safeBlock = std::max(1u, blockSize);
    uint64_t maxElems = uint64_t{kMaxComputeGroupsPerDim} * safeBlock;
    if (caps.MaxStorageBufferRange > 0u && elementBytes > 0u) {
        const uint64_t storageAlign = std::max<uint64_t>(4u, caps.StorageBufferOffsetAlignment);
        const uint64_t elemAlign = std::max<uint64_t>(4u, spirvElemAlignBytes);
        const uint64_t baseAlign = std::lcm(storageAlign, elemAlign);
        const uint64_t headroom = baseAlign + 4u;
        if (caps.MaxStorageBufferRange > headroom + elementBytes) {
            const uint64_t maxByStorage = (caps.MaxStorageBufferRange - headroom) / elementBytes;
            maxElems = std::min(maxElems, maxByStorage);
        } else {
            maxElems = 1u;
        }
    }
    if (maxElems > safeBlock) {
        maxElems = (maxElems / safeBlock) * safeBlock;
    }
    return static_cast<uint32_t>(std::clamp<uint64_t>(maxElems, 1u, UINT32_MAX));
}

int32_t SafeCpuPageFloor(float scaledCoord, int32_t origin) noexcept {
    const float lo = static_cast<float>(origin) - 2.0f;
    const float hi = static_cast<float>(origin + 16) + 2.0f;
    const float safe = (scaledCoord >= lo) ? std::min(scaledCoord, hi) : lo;
    return static_cast<int32_t>(std::floor(safe));
}

uint32_t EstimateClusterMaxPages(
    const int32_t (&origin)[3],
    const int32_t (&anchorBlock)[3],
    const float (&right)[3],
    const float (&up)[3],
    const float (&fwd)[3],
    const shaders::TitanVsmParams& params,
    uint32_t cascadeCount) noexcept {
    const float rel[3]{
        static_cast<float>(int64_t(origin[0]) - int64_t(anchorBlock[0])),
        static_cast<float>(int64_t(origin[1]) - int64_t(anchorBlock[1])),
        static_cast<float>(int64_t(origin[2]) - int64_t(anchorBlock[2]))};
    const float bMin[3]{
        rel[0] + kClusterLocalMinBound,
        rel[1] + kClusterLocalMinBound,
        rel[2] + kClusterLocalMinBound};
    const float bMax[3]{
        rel[0] + kClusterLocalMaxBound,
        rel[1] + kClusterLocalMaxBound,
        rel[2] + kClusterLocalMaxBound};
    const auto lBox = ProjectWorldBoxToLightSpace(bMin, bMax, right, up, fwd);
    uint32_t totalPages = 0u;
    for (uint32_t c = 0u; c < cascadeCount; ++c) {
        const int32_t originX = params.CascadeOriginSnap[c * 4u + 0u];
        const int32_t originY = params.CascadeOriginSnap[c * 4u + 1u];
        const float invPageSize = params.CascadeBounds[c * 4u + 1u];
        const float zOrigin = params.CascadeBounds[c * 4u + 3u];
        if (lBox.MaxZ >= zOrigin - params.ZHalfExtent - 0.05f &&
            lBox.MinZ <= zOrigin + params.ZHalfExtent + 0.05f) {
            const int32_t gxMin = std::max(SafeCpuPageFloor(lBox.MinX * invPageSize - 1e-3f, originX), originX);
            const int32_t gxMax = std::min(SafeCpuPageFloor(lBox.MaxX * invPageSize + 1e-3f, originX), originX + 15);
            const int32_t gyMin = std::max(SafeCpuPageFloor(lBox.MinY * invPageSize - 1e-3f, originY), originY);
            const int32_t gyMax = std::min(SafeCpuPageFloor(lBox.MaxY * invPageSize + 1e-3f, originY), originY + 15);
            if (gxMin <= gxMax && gyMin <= gyMax) {
                totalPages += static_cast<uint32_t>(gxMax - gxMin + 1) *
                              static_cast<uint32_t>(gyMax - gyMin + 1);
            }
        }
    }
    return totalPages;
}

void UploadZeroBytes(radray::RDGBuilder& graph, radray::RDGBufferHandle buf, uint64_t bytes) {
    graph.UploadBuffer(
        buf,
        0u,
        radray::RDGUploadSource::Generated(
            bytes,
            uint8_t{0},
            +[](const uint8_t&, radray::RDGUploadWriteContext& ctx) noexcept {
                std::fill(ctx.Bytes.begin(), ctx.Bytes.end(), radray::byte{0});
                return true;
            }));
}

template <class T>
void UploadValue(radray::RDGBuilder& graph, radray::RDGBufferHandle buf, const T& value) {
    graph.UploadBuffer(
        buf,
        0u,
        radray::RDGUploadSource::Generated(
            sizeof(T),
            value,
            +[](const T& val, radray::RDGUploadWriteContext& ctx) noexcept {
                if (ctx.Bytes.size() != sizeof(val)) return false;
                std::memcpy(ctx.Bytes.data(), &val, sizeof(val));
                return true;
            }));
}

radray::RDGTextureHandle MakeEmptyDepthPlaceholder(radray::RDGBuilder& graph) {
    using radray::gpu::TextureDimension;
    using radray::gpu::TextureFormat;
    using radray::gpu::TextureUse;
    const auto tex = graph.CreateTexture({.Dim = TextureDimension::Dim2D,
                                          .Width = 1u,
                                          .Height = 1u,
                                          .DepthOrArraySize = 1u,
                                          .MipLevels = 1u,
                                          .SampleCount = 1u,
                                          .Format = TextureFormat::D32_FLOAT,
                                          .Usage = TextureUse::DepthStencilWrite | TextureUse::Resource});
    graph.AddClearDepthStencil(tex, {0.0f, 0u}, true, false);
    return tex;
}

radray::RDGTextureHandle MakeEmptyHeightClipmapPlaceholder(radray::RDGBuilder& graph) {
    using radray::gpu::TextureDimension;
    using radray::gpu::TextureFormat;
    using radray::gpu::TextureUse;
    const auto tex = graph.CreateTexture({.Dim = TextureDimension::Dim2D,
                                          .Width = 1u,
                                          .Height = 1u,
                                          .DepthOrArraySize = 1u,
                                          .MipLevels = 1u,
                                          .SampleCount = 1u,
                                          .Format = TextureFormat::RG16_FLOAT,
                                          .Usage = TextureUse::Resource | TextureUse::CopyDestination});
    // IEEE binary16 0xF400 == -16384.0f (exact power of two sentinel for empty columns).
    const std::array<uint16_t, 2> sentinel{0xF400u, 0xF400u};
    auto upload = radray::RDGTextureUploadSource::Generated(
        sizeof(sentinel), sentinel,
        +[](const std::array<uint16_t, 2>& val, radray::RDGUploadWriteContext& ctx) noexcept {
            if (ctx.Bytes.size() != sizeof(val)) return false;
            std::memcpy(ctx.Bytes.data(), val.data(), sizeof(val));
            return true;
        });
    graph.UploadTexture(tex, {0u, 0u, 0u, 0u, 1u, 1u}, std::move(upload));
    return tex;
}

void UploadQuadIndices64(radray::RDGBuilder& graph, radray::RDGBufferHandle buf) {
    // FrameIndexView expects 32-bit indices (stride 4); covers both VsmClear (1 quad) and
    // pure-sky fallback for TITAN_CLUSTER_SOA static shadow draws (up to 64 quads/cluster).
    graph.UploadBuffer(
        buf,
        0u,
        radray::RDGUploadSource::Generated(
            uint64_t{kFallbackIndexCount} * sizeof(uint32_t),
            uint8_t{0},
            +[](const uint8_t&, radray::RDGUploadWriteContext& ctx) noexcept {
                if (ctx.Bytes.size() != uint64_t{kFallbackIndexCount} * sizeof(uint32_t)) return false;
                auto* dst = reinterpret_cast<uint32_t*>(ctx.Bytes.data());
                for (uint32_t q = 0u; q < kFallbackQuadCount; ++q) {
                    const uint32_t v = q * 4u;
                    const uint32_t i = q * 6u;
                    dst[i + 0u] = v + 0u;
                    dst[i + 1u] = v + 1u;
                    dst[i + 2u] = v + 2u;
                    dst[i + 3u] = v + 2u;
                    dst[i + 4u] = v + 3u;
                    dst[i + 5u] = v + 0u;
                }
                return true;
            }));
}

}  // namespace

bool SelectTitanShadowLight(
    const luciora_environment_desc& env,
    float (&outDir)[3],
    bool& outTrackingSun,
    bool& outTrackingMoon) noexcept {
    return SelectActiveLightDirection(env, outDir, outTrackingSun, outTrackingMoon);
}

bool IsVsmReplaceableRigidNode(const WorldNode& node) noexcept {
    constexpr uint32_t kRequired = LUCIORA_CAP_SHADER_REPLACEABLE | LUCIORA_CAP_VERTEX_POSITION_KNOWN;
    if (!node.ClaimedCanvas ||
        node.Domain != LUCIORA_WORLD_LIT ||
        node.Semantic != SemanticKind::Rigid ||
        node.AlphaMode >= 2u ||
        node.Draw == nullptr ||
        node.Draw->Instances() == nullptr ||
        (node.Capabilities & kRequired) != kRequired ||
        node.Draw->Instances()->Stride != sizeof(luciora_rigid_instance_desc)) {
        return false;
    }
    const auto* st = node.Draw->PipelineState();
    return st != nullptr &&
           !st->Points &&
           st->Primitive.Topology == radray::gpu::PrimitiveTopology::TriangleList &&
           st->Primitive.Poly == radray::gpu::PolygonMode::Fill;
}

void TitanVsm::Reset() noexcept {
    _staticAtlas = {};
    _pageTable = {};
    _pageMeta = {};
    _physMeta = {};
    _quadIndices64 = {};
    _staticClusterBuffer = {};
    _staticClusterCapacity = 0u;
    _staticAtlasDim = 0u;
    _staticPagesPerAxis = 0u;
    _staticPhysPageCount = 0u;
    _allowReadback = false;
    _staticAtlasNeedsClear = true;
    _quadIndicesNeedUpload = true;
    _hasState = false;
    _cachedHasStatic360 = false;
    _cachedDirtyCursor = {};
    _cachedDimensionFlags = 0u;
    std::fill(std::begin(_anchorBlock), std::end(_anchorBlock), 0);
    std::fill(std::begin(_cachedQuantLightDir), std::end(_cachedQuantLightDir), 0);
    _cachedZSnapStep = 0;
    _cachedCascadeCount = 0u;
    _frameIndex = 0u;
    _cachedCutoutState = {};
    _lastStatsBuffer = {};
    _hasCachedStaticClusters = false;
    _cachedStaticExtendedColor = false;
    _cachedStaticCursor = {};
    _cachedStaticClusterBufferPtr = nullptr;
    std::fill(std::begin(_cachedStaticMinBlock), std::end(_cachedStaticMinBlock), 0);
    std::fill(std::begin(_cachedStaticMaxBlock), std::end(_cachedStaticMaxBlock), 0);
    _cachedStaticSolidCount = 0u;
    _cachedStaticTotalCount = 0u;
    _cachedStaticPages.clear();
    _pendingStaticPages.clear();
    _cachedStaticRuns.clear();
    _pendingStaticRuns.clear();
    _staticClusterRebuildCount = 0u;
    _wasStaticClusterCacheHit = false;
    _wasFullInvalidateThisFrame = false;
    _lastReplayedDirtyBoxCount = 0u;
    _pending = {};
    _invalidateProgram = {};
    _markPagesProgram = {};
    _markRigidProgram = {};
    _allocProgram = {};
    _clearProgram = {};
    _cull360Program = {};
    _clampUintProgram = {};
    _zeroIndirectProgram = {};
    _staticSolidProgram = {};
    _cullDynamicProgram = {};
    _dynamicSolidProgram = {};
    _dynamicCutoutNearestProgram = {};
    _dynamicCutoutLinearProgram = {};
    _shadowResolveProgram = {};
}

void TitanVsm::InvalidateCache() noexcept {
    _hasState = false;
    _cachedDirtyCursor = {};
    _cachedDimensionFlags = 0u;
    _hasCachedStaticClusters = false;
    _cachedStaticCursor = {};
    _cachedStaticClusterBufferPtr = nullptr;
    _cachedStaticPages.clear();
    _cachedStaticRuns.clear();
    _wasStaticClusterCacheHit = false;
    _wasFullInvalidateThisFrame = false;
    _lastReplayedDirtyBoxCount = 0u;
    _cachedCutoutState = {};
    _lastStatsBuffer = {};
    _pending = {};
    _pendingStaticPages.clear();
    _pendingStaticRuns.clear();
    _staticAtlasNeedsClear = true;
}

void TitanVsm::CommitState() noexcept {
    if (!_pending.Valid) return;
    if (_pending.InvalidateOnCommit) {
        InvalidateCache();
        return;
    }
    _hasState = true;
    _cachedHasStatic360 = _pending.HasStatic360;
    _cachedDirtyCursor = _pending.Cursor;
    _cachedDimensionFlags = _pending.DimensionFlags;
    std::copy_n(_pending.AnchorBlock, 3u, _anchorBlock);
    std::copy_n(_pending.QuantLightDir, 3u, _cachedQuantLightDir);
    _cachedZSnapStep = _pending.ZSnapStep;
    _cachedCascadeCount = _pending.CascadeCount;
    _frameIndex = _pending.NextFrameIndex;
    _cachedCutoutState = _pending.CutoutState;
    _wasFullInvalidateThisFrame = _pending.FullInvalidate;
    _lastReplayedDirtyBoxCount = _pending.ReplayedDirtyBoxCount;
    _staticAtlasNeedsClear = false;
    if (_pending.UploadedQuadIndices) {
        _quadIndicesNeedUpload = false;
    }
    _hasCachedStaticClusters = _pending.StaticClustersValid;
    _wasStaticClusterCacheHit = _pending.StaticCacheHit;
    if (_pending.StaticClustersValid) {
        _cachedStaticCursor = _pending.StaticCursor;
        _cachedStaticExtendedColor = _pending.StaticExtendedColor;
        _cachedStaticClusterBufferPtr = _pending.StaticClusterBufferPtr;
        std::copy_n(_pending.StaticMinBlock, 3u, _cachedStaticMinBlock);
        std::copy_n(_pending.StaticMaxBlock, 3u, _cachedStaticMaxBlock);
        _cachedStaticSolidCount = _pending.StaticSolidCount;
        _cachedStaticTotalCount = _pending.StaticTotalCount;
        if (_pending.StaticRebuilt) {
            _cachedStaticPages.swap(_pendingStaticPages);
            _cachedStaticRuns.swap(_pendingStaticRuns);
            ++_staticClusterRebuildCount;
        }
    } else {
        _cachedStaticCursor = {};
        _cachedStaticClusterBufferPtr = nullptr;
        _cachedStaticPages.clear();
        _cachedStaticRuns.clear();
    }
    _pendingStaticPages.clear();
    _pendingStaticRuns.clear();
    _pending = {};
}

void TitanVsm::RollbackState() noexcept {
    if (_pending.StaticBufferReallocated) {
        _hasCachedStaticClusters = false;
        _cachedStaticCursor = {};
        _cachedStaticClusterBufferPtr = nullptr;
        _cachedStaticPages.clear();
        _cachedStaticRuns.clear();
    }
    _pending = {};
    _pendingStaticPages.clear();
    _pendingStaticRuns.clear();
    _lastStatsBuffer = {};
}

void TitanVsm::ClearTransientState() noexcept {
    _pending = {};
    _pendingStaticPages.clear();
    _pendingStaticRuns.clear();
    _lastStatsBuffer = {};
}

bool TitanVsm::HasCommittedState() const noexcept {
    return _hasState;
}

uint64_t TitanVsm::StaticClusterRebuildCount() const noexcept {
    return _staticClusterRebuildCount;
}

bool TitanVsm::WasStaticClusterCacheHitThisFrame() const noexcept {
    return _wasStaticClusterCacheHit;
}

bool TitanVsm::WasFullInvalidateThisFrame() const noexcept {
    return _wasFullInvalidateThisFrame;
}

uint32_t TitanVsm::LastReplayedDirtyBoxCount() const noexcept {
    return _lastReplayedDirtyBoxCount;
}

DirtyJournalCursor TitanVsm::LastCommittedCursor() const noexcept {
    return _hasState ? _cachedDirtyCursor : DirtyJournalCursor{};
}

uint64_t TitanVsm::StaticClusterCapacity() const noexcept {
    return _staticClusterCapacity;
}

bool TitanVsm::HasStaticAtlas() const noexcept {
    return bool(_staticAtlas);
}

uint32_t TitanVsm::CommittedFrameCount() const noexcept {
    return _frameIndex;
}

radray::RDGBufferHandle TitanVsm::LastStatsBuffer() const noexcept {
    return _lastStatsBuffer;
}

bool TitanVsm::EnsurePrograms(LuisaShaderRuntime& luisa) {
    if (!_invalidateProgram) _invalidateProgram = luisa.Acquire(shaders::TitanVsmInvalidateShaderDesc());
    if (!_markPagesProgram) _markPagesProgram = luisa.Acquire(shaders::TitanVsmMarkPagesShaderDesc());
    if (!_markRigidProgram) _markRigidProgram = luisa.Acquire(shaders::TitanVsmMarkRigidShaderDesc());
    if (!_allocProgram) _allocProgram = luisa.Acquire(shaders::TitanVsmAllocShaderDesc());
    if (!_clearProgram) _clearProgram = luisa.Acquire(shaders::TitanVsmClearShaderDesc());
    if (!_cull360Program) _cull360Program = luisa.Acquire(shaders::TitanVsmCull360ShaderDesc());
    if (!_clampUintProgram) _clampUintProgram = luisa.Acquire(shaders::TitanVsmClampUintShaderDesc());
    if (!_staticSolidProgram) _staticSolidProgram = luisa.Acquire(shaders::TitanVsmStaticSolidShaderDesc());
    if (!_cullDynamicProgram) _cullDynamicProgram = luisa.Acquire(shaders::TitanVsmCullDynamicShaderDesc());
    if (!_dynamicSolidProgram) _dynamicSolidProgram = luisa.Acquire(shaders::TitanVsmDynamicSolidShaderDesc());
    if (!_dynamicCutoutNearestProgram) _dynamicCutoutNearestProgram = luisa.Acquire(shaders::TitanVsmDynamicCutoutShaderDesc(false));
    if (!_dynamicCutoutLinearProgram) _dynamicCutoutLinearProgram = luisa.Acquire(shaders::TitanVsmDynamicCutoutShaderDesc(true));
    if (!_shadowResolveProgram) _shadowResolveProgram = luisa.Acquire(shaders::TitanShadowResolveShaderDesc());
    return bool(_invalidateProgram) && bool(_markPagesProgram) && bool(_markRigidProgram) &&
           bool(_allocProgram) && bool(_clearProgram) && bool(_cull360Program) &&
           bool(_clampUintProgram) && bool(_staticSolidProgram) && bool(_cullDynamicProgram) &&
           bool(_dynamicSolidProgram) && bool(_dynamicCutoutNearestProgram) &&
           bool(_dynamicCutoutLinearProgram) && bool(_shadowResolveProgram);
}

bool TitanVsm::EnsurePersistentResources(radray::gpu::Device& device, uint32_t maxTexture2DDim, bool allowReadback) {
    const uint32_t desiredDim = (maxTexture2DDim >= 4096u) ? 4096u : 2048u;
    const uint32_t desiredPagesAxis = desiredDim / shaders::kTitanVsmPageTexels;
    const uint32_t desiredPhysPages = desiredPagesAxis * desiredPagesAxis;
    const bool needReadbackUpgrade = allowReadback && !_allowReadback;
    if (_staticAtlas && _pageTable && _pageMeta && _physMeta && _quadIndices64 &&
        _staticAtlasDim == desiredDim && !needReadbackUpgrade) {
        return true;
    }

    using radray::gpu::BufferUse;
    using radray::gpu::TextureDimension;
    using radray::gpu::TextureFormat;
    using radray::gpu::TextureUse;
    const bool rb = allowReadback || _allowReadback;
    const auto texUsage = rb
                              ? (TextureUse::DepthStencilWrite | TextureUse::Resource | TextureUse::CopySource)
                              : (TextureUse::DepthStencilWrite | TextureUse::Resource);
    const auto bufUsage = rb
                              ? (BufferUse::Resource | BufferUse::UnorderedAccess | BufferUse::CopyDestination | BufferUse::CopySource)
                              : (BufferUse::Resource | BufferUse::UnorderedAccess | BufferUse::CopyDestination);

    auto atlas = radray::GpuTexture::Create(device, {.Dim = TextureDimension::Dim2D,
                                                     .Width = desiredDim,
                                                     .Height = desiredDim,
                                                     .ArrayLayers = 1u,
                                                     .MipLevels = 1u,
                                                     .Format = TextureFormat::D32_FLOAT,
                                                     .Usage = texUsage});
    auto pageTable = radray::GpuBuffer::Create(device, {.Size = uint64_t{shaders::kTitanVsmMaxVirtualPages} * sizeof(uint32_t),
                                                        .Usage = bufUsage,
                                                        .Memory = radray::GpuBufferMemory::DeviceLocal});
    auto pageMeta = radray::GpuBuffer::Create(device, {.Size = uint64_t{shaders::kTitanVsmMaxVirtualPages} * sizeof(shaders::TitanVsmUint4),
                                                       .Usage = bufUsage,
                                                       .Memory = radray::GpuBufferMemory::DeviceLocal});
    auto physMeta = radray::GpuBuffer::Create(device, {.Size = uint64_t{shaders::kTitanVsmMaxVirtualPages} * sizeof(shaders::TitanVsmUint4),
                                                       .Usage = bufUsage,
                                                       .Memory = radray::GpuBufferMemory::DeviceLocal});
    auto quadIndices = _quadIndices64
                           ? radray::IntrusivePtr<radray::GpuBuffer>{}
                           : radray::GpuBuffer::Create(device, {.Size = uint64_t{kFallbackIndexCount} * sizeof(uint32_t),
                                                                .Usage = BufferUse::Index | BufferUse::CopyDestination,
                                                                .Memory = radray::GpuBufferMemory::DeviceLocal});
    if (!atlas || !pageTable || !pageMeta || !physMeta || (!_quadIndices64 && !quadIndices)) {
        RADRAY_ERR_LOG("Failed creating persistent Titan VSM resources (atlas={}x{})", desiredDim, desiredDim);
        return false;
    }
    _staticAtlas = atlas.Release();
    _pageTable = pageTable.Release();
    _pageMeta = pageMeta.Release();
    _physMeta = physMeta.Release();
    if (!_quadIndices64) {
        _quadIndices64 = quadIndices.Release();
        _quadIndicesNeedUpload = true;
    }
    _staticAtlasDim = desiredDim;
    _staticPagesPerAxis = desiredPagesAxis;
    _staticPhysPageCount = desiredPhysPages;
    _allowReadback = rb;
    _staticAtlasNeedsClear = true;
    _hasState = false;
    _cachedDirtyCursor = {};
    _cachedDimensionFlags = 0u;
    _hasCachedStaticClusters = false;
    _cachedStaticCursor = {};
    _cachedStaticClusterBufferPtr = nullptr;
    _cachedStaticPages.clear();
    _cachedCutoutState = {};
    _pending = {};
    _pendingStaticPages.clear();
    _pendingStaticRuns.clear();
    _cachedStaticRuns.clear();
    return true;
}

bool TitanVsm::Build(
    WorldGraph& graph,
    const CompiledWorldFrame& frame,
    std::span<const WorldNode> opaqueNodes,
    radray::RDGTextureHandle mainDepth,
    uint32_t width,
    uint32_t height,
    const TitanVsmSettings& settings,
    TitanVsmOutputs& out) {
    auto& scratch = graph.Imports.Slot().GetScratchMemoryResource();
    std::pmr::vector<TitanVsmRigidInput> rigids(&scratch);
    for (const auto& node : opaqueNodes) {
        if (!IsVsmReplaceableRigidNode(node)) continue;
        const auto* batch = node.Draw->Instances();
        if (!batch->Mesh || !batch->Count || !batch->IndexCount) continue;
        ImmediateDraw::TextureRouteInfo albedoInfo{};
        if (!node.Draw->FindTextureRoute(node.AtlasRoute, albedoInfo) || !albedoInfo.Texture) continue;
        rigids.push_back({.Mesh = batch->Mesh,
                          .MeshOffset = batch->MeshOffset,
                          .MeshBytes = batch->MeshBytes,
                          .InstanceOffset = batch->InstanceOffset,
                          .InstanceBytes = batch->InstanceBytes,
                          .IndexCount = batch->IndexCount,
                          .InstanceCount = batch->Count,
                          .Albedo = albedoInfo.Texture,
                          .AlbedoSampling = albedoInfo.Sampling,
                          .Cutout = (node.AlphaMode == 1u),
                          .LinearFilter = (albedoInfo.Format & 12u) != 0u,
                          .AlphaCutoff = node.AlphaCutoff});
    }
    return BuildForRigids(graph, frame, rigids, mainDepth, width, height, settings, out);
}

bool TitanVsm::BuildForRigids(
    WorldGraph& graph,
    const CompiledWorldFrame& frame,
    std::span<const TitanVsmRigidInput> rigids,
    radray::RDGTextureHandle mainDepth,
    uint32_t width,
    uint32_t height,
    const TitanVsmSettings& settings,
    TitanVsmOutputs& out) {
    out = {};
    _lastStatsBuffer = {};
    _pending = {};
    _pendingStaticPages.clear();
    _pendingStaticRuns.clear();
    struct FailGuard {
        TitanVsm* Self{};
        bool Ok{false};
        ~FailGuard() noexcept {
            if (!Ok && Self) Self->RollbackState();
        }
    } failGuard{this, false};

    const auto finishInactive = [&]() noexcept {
        _pending.Valid = true;
        _pending.InvalidateOnCommit = true;
        failGuard.Ok = true;
        return true;
    };

    if (!frame.Scene || !frame.Scene->RawScene() || !frame.Scene->HasEnvironment() ||
        !mainDepth.IsValid() || width == 0u || height == 0u) {
        return finishInactive();
    }

    float rawLightDir[3]{};
    bool trackingSun = false;
    bool trackingMoon = false;
    if (!SelectActiveLightDirection(frame.Scene->Environment(), rawLightDir, trackingSun, trackingMoon)) {
        return finishInactive();
    }

    const auto& caps = graph.Luisa.Caps();
    const bool hasStatic360 = frame.Scene->BindlessEnabled() && frame.Scene->HasResident360() &&
                              frame.Scene->UploadBindless(graph.Graph);
    bool hasRigidSupport = false;
    if (!rigids.empty() && graph.Instances.IsValid() && frame.Scene->Indices().IsValid() &&
        caps.MaxTexture2DDimension >= shaders::kTitanVsmDynAtlasDim) {
        for (const auto& rigid : rigids) {
            if (!rigid.Mesh || !rigid.InstanceCount || !rigid.IndexCount || (rigid.Cutout && !rigid.Albedo)) continue;
            if (rigid.InstanceBytes >= sizeof(luciora_rigid_instance_desc)) {
                hasRigidSupport = true;
                break;
            }
        }
    }
    if (!hasStatic360 && !hasRigidSupport) {
        return finishInactive();
    }

    if (!EnsurePrograms(graph.Luisa) ||
        !EnsurePersistentResources(graph.Luisa.Device(), caps.MaxTexture2DDimension, settings.AllowReadback)) {
        return false;
    }

    const uint32_t cascadeCount = std::clamp(
        settings.CascadeCount, shaders::kTitanVsmMinCascades, shaders::kTitanVsmMaxCascades);
    const auto& view = frame.Scene->View();
    const auto* rawScene = frame.Scene->RawScene();

    // Quantize light direction to ~0.0025 rad steps and reconstruct normalized L_q so
    // matrices remain locked inside each quantization bucket.
    int32_t quantLightDir[3]{
        static_cast<int32_t>(std::lround(rawLightDir[0] * kLightQuantScale)),
        static_cast<int32_t>(std::lround(rawLightDir[1] * kLightQuantScale)),
        static_cast<int32_t>(std::lround(rawLightDir[2] * kLightQuantScale))};
    float lightDir[3]{
        static_cast<float>(quantLightDir[0]) / kLightQuantScale,
        static_cast<float>(quantLightDir[1]) / kLightQuantScale,
        static_cast<float>(quantLightDir[2]) / kLightQuantScale};
    if (!Normalize3(lightDir)) {
        lightDir[0] = rawLightDir[0];
        lightDir[1] = rawLightDir[1];
        lightDir[2] = rawLightDir[2];
    }

    // Maintain integer block anchor within ±1024m for high-precision anchor-relative coordinates.
    int32_t anchorBlock[3]{_anchorBlock[0], _anchorBlock[1], _anchorBlock[2]};
    bool reanchored = false;
    if (!_hasState) {
        std::copy_n(view.camera_block, 3u, anchorBlock);
        reanchored = true;
    } else {
        for (uint32_t a = 0u; a < 3u; ++a) {
            if (std::abs(int64_t(view.camera_block[a]) - int64_t(anchorBlock[a])) > kReanchorDistance) {
                std::copy_n(view.camera_block, 3u, anchorBlock);
                reanchored = true;
                break;
            }
        }
    }

    auto& scratch = graph.Imports.Slot().GetScratchMemoryResource();
    auto& memory = graph.Imports.Slot().GetMemoryResource();
    const auto sceneCursor = rawScene->CurrentDirtyCursor();
    const uint32_t dimFlags = frame.Scene->Environment().dimension_flags;
    std::pmr::vector<DirtySectionBox> journalBoxes(&scratch);
    const JournalStatus journalStatus =
        _hasState ? rawScene->QueryDirtyJournal(_cachedDirtyCursor, journalBoxes)
                  : JournalStatus::OverflowMustRebuild;
    const bool journalOverflow = (journalStatus == JournalStatus::OverflowMustRebuild);
    bool dirtyBoxesExceedLimit = false;
    if (journalStatus == JournalStatus::HasDelta && !journalBoxes.empty()) {
        const uint64_t dirtyBoxesBytes = uint64_t{journalBoxes.size()} * sizeof(shaders::TitanVsmLightBox);
        if ((caps.MaxStorageBufferRange > 0u && dirtyBoxesBytes + 64u > caps.MaxStorageBufferRange) ||
            (caps.MaxBufferSize > 0u && dirtyBoxesBytes > caps.MaxBufferSize)) {
            dirtyBoxesExceedLimit = true;
        }
    }
    const bool dimChanged = !_hasState || dimFlags != _cachedDimensionFlags;
    const bool static360Changed = !_hasState || hasStatic360 != _cachedHasStatic360;
    const bool lightChanged = !_hasState ||
                              quantLightDir[0] != _cachedQuantLightDir[0] ||
                              quantLightDir[1] != _cachedQuantLightDir[1] ||
                              quantLightDir[2] != _cachedQuantLightDir[2];
    const bool cascadeChanged = !_hasState || cascadeCount != _cachedCascadeCount;
    const bool fullInvalidate = _staticAtlasNeedsClear || reanchored || journalOverflow ||
                                dirtyBoxesExceedLimit || dimChanged ||
                                static360Changed || lightChanged || cascadeChanged;

    // Build stable right-handed orthonormal light basis (Right, Up, Forward = -L_q).
    const float fwd[3]{-lightDir[0], -lightDir[1], -lightDir[2]};
    const float refUp[3]{0.0f,
                         (std::abs(fwd[1]) > 0.99f) ? 0.0f : 1.0f,
                         (std::abs(fwd[1]) > 0.99f) ? 1.0f : 0.0f};
    float right[3]{};
    Cross3(refUp, fwd, right);
    if (!Normalize3(right)) {
        return finishInactive();
    }
    float up[3]{};
    Cross3(fwd, right, up);
    (void)Normalize3(up);

    float camRel[3]{};
    for (uint32_t a = 0u; a < 3u; ++a) {
        camRel[a] = static_cast<float>(
            double(int64_t(view.camera_block[a]) - int64_t(anchorBlock[a])) +
            double(view.camera_fraction[a]));
    }
    const float camLightX = Dot3(camRel, right);
    const float camLightY = Dot3(camRel, up);
    const float camLightZ = Dot3(camRel, fwd);
    int32_t zSnapStep = static_cast<int32_t>(std::floor(camLightZ / shaders::kTitanVsmZSnapStep));
    if (!fullInvalidate && _hasState) {
        const float holdMinZ = static_cast<float>(_cachedZSnapStep) * shaders::kTitanVsmZSnapStep - kZSnapHysteresis;
        const float holdMaxZ = static_cast<float>(_cachedZSnapStep + 1) * shaders::kTitanVsmZSnapStep + kZSnapHysteresis;
        if (camLightZ >= holdMinZ && camLightZ <= holdMaxZ) {
            zSnapStep = _cachedZSnapStep;
        }
    }
    const float zOrigin = static_cast<float>(zSnapStep) * shaders::kTitanVsmZSnapStep;

    shaders::TitanVsmParams params{};
    (void)InvertMatrix4x4(view.projection, params.InvProj);
    std::copy_n(view.inv_view_rotation, 16u, params.InvViewRot);
    std::copy_n(right, 3u, params.LightRight);
    std::copy_n(up, 3u, params.LightUp);
    std::copy_n(fwd, 3u, params.LightForward);
    std::copy_n(anchorBlock, 3u, params.AnchorBlock);
    params.CascadeCount = cascadeCount;
    std::copy_n(camRel, 3u, params.CameraRel);
    params.ScreenWidth = width;
    params.ScreenHeight = height;
    params.StaticAtlasDim = _staticAtlasDim;
    params.StaticPagesPerAxis = _staticPagesPerAxis;
    params.StaticPhysPageCount = _staticPhysPageCount;
    params.FullInvalidate = fullInvalidate ? shaders::kTitanVsmInvalidateFull : 0u;
    params.FrameIndex = _frameIndex + 1u;
    params.InvZSpan = 1.0f / (2.0f * shaders::kTitanVsmZHalfExtent);
    params.ZHalfExtent = shaders::kTitanVsmZHalfExtent;
    params.DynamicAtlasDim = shaders::kTitanVsmDynAtlasDim;
    params.DynamicPagesPerAxis = shaders::kTitanVsmDynAtlasPagesX;
    params.Active = 1u;

    for (uint32_t c = 0u; c < cascadeCount; ++c) {
        const float radius = kCascadeRadii[c];
        const float pageSize = (2.0f * radius) / static_cast<float>(shaders::kTitanVsmGridDim);
        const float invPageSize = 1.0f / pageSize;
        const int32_t originX = static_cast<int32_t>(std::floor(camLightX / pageSize)) - 8;
        const int32_t originY = static_cast<int32_t>(std::floor(camLightY / pageSize)) - 8;
        params.CascadeOriginSnap[c * 4u + 0u] = originX;
        params.CascadeOriginSnap[c * 4u + 1u] = originY;
        params.CascadeOriginSnap[c * 4u + 2u] = zSnapStep;
        params.CascadeOriginSnap[c * 4u + 3u] = 0;
        params.CascadeBounds[c * 4u + 0u] = pageSize;
        params.CascadeBounds[c * 4u + 1u] = invPageSize;
        params.CascadeBounds[c * 4u + 2u] = radius;
        params.CascadeBounds[c * 4u + 3u] = zOrigin;
    }

    // Project all missed dirty section boxes from DirtySectionJournal covering (cachedGen, currentGen].
    std::pmr::vector<shaders::TitanVsmLightBox> dirtyBoxes(&scratch);
    if (!fullInvalidate && journalStatus == JournalStatus::HasDelta && !journalBoxes.empty()) {
        dirtyBoxes.reserve(journalBoxes.size());
        for (const auto& sec : journalBoxes) {
            const float bMin[3]{
                static_cast<float>(double(int64_t(sec.Origin[0]) - int64_t(anchorBlock[0])) + double(sec.MinLocal[0]) - double(kDirtyBoxMargin)),
                static_cast<float>(double(int64_t(sec.Origin[1]) - int64_t(anchorBlock[1])) + double(sec.MinLocal[1]) - double(kDirtyBoxMargin)),
                static_cast<float>(double(int64_t(sec.Origin[2]) - int64_t(anchorBlock[2])) + double(sec.MinLocal[2]) - double(kDirtyBoxMargin))};
            const float bMax[3]{
                static_cast<float>(double(int64_t(sec.Origin[0]) - int64_t(anchorBlock[0])) + double(sec.MaxLocal[0]) + double(kDirtyBoxMargin)),
                static_cast<float>(double(int64_t(sec.Origin[1]) - int64_t(anchorBlock[1])) + double(sec.MaxLocal[1]) + double(kDirtyBoxMargin)),
                static_cast<float>(double(int64_t(sec.Origin[2]) - int64_t(anchorBlock[2])) + double(sec.MaxLocal[2]) + double(kDirtyBoxMargin))};
            dirtyBoxes.push_back(ProjectWorldBoxToLightSpace(bMin, bMax, right, up, fwd));
        }
    }
    params.DirtyBoxCount = static_cast<uint32_t>(dirtyBoxes.size());

    // Collect or reuse persistent 360-degree resident SOLID + CUTOUT TITAN_CLUSTER_SOA clusters
    // covering the page-aligned outer cascade.
    radray::RDGBufferHandle staticClusterBuf{};
    uint32_t solidCount = 0u;
    uint32_t cutoutCount = 0u;
    uint32_t totalClusters = 0u;
    int32_t staticMinBlock[3]{};
    int32_t staticMaxBlock[3]{};
    bool staticCacheHit = false;
    bool staticRebuilt = false;
    const auto& cutoutLayerState = frame.Scene->LayerAtlasState(LUCIORA_CUTOUT);
    const bool extendedColor = cutoutLayerState.ExtendedColor;
    if (hasStatic360) {
        const uint32_t outer = cascadeCount - 1u;
        const double outerOriginX = double(params.CascadeOriginSnap[outer * 4u + 0u]);
        const double outerOriginY = double(params.CascadeOriginSnap[outer * 4u + 1u]);
        const double outerPageSize = double(params.CascadeBounds[outer * 4u + 0u]);
        const double lMinX = outerOriginX * outerPageSize;
        const double lMaxX = (outerOriginX + 16.0) * outerPageSize;
        const double lMinY = outerOriginY * outerPageSize;
        const double lMaxY = (outerOriginY + 16.0) * outerPageSize;
        const double lMinZ = double(zOrigin) - double(shaders::kTitanVsmZHalfExtent);
        const double lMaxZ = double(zOrigin) + double(shaders::kTitanVsmZHalfExtent);
        double wMin[3]{std::numeric_limits<double>::max(), std::numeric_limits<double>::max(), std::numeric_limits<double>::max()};
        double wMax[3]{std::numeric_limits<double>::lowest(), std::numeric_limits<double>::lowest(), std::numeric_limits<double>::lowest()};
        for (uint32_t corner = 0u; corner < 8u; ++corner) {
            const double lx = (corner & 1u) != 0u ? lMaxX : lMinX;
            const double ly = (corner & 2u) != 0u ? lMaxY : lMinY;
            const double lz = (corner & 4u) != 0u ? lMaxZ : lMinZ;
            for (uint32_t a = 0u; a < 3u; ++a) {
                const double wp = double(anchorBlock[a]) + lx * double(right[a]) + ly * double(up[a]) + lz * double(fwd[a]);
                wMin[a] = std::min(wMin[a], wp);
                wMax[a] = std::max(wMax[a], wp);
            }
        }
        const auto clampBlock = [](double v) noexcept {
            return static_cast<int32_t>(std::clamp(v, double(INT32_MIN + 1), double(INT32_MAX - 1)));
        };
        staticMinBlock[0] = clampBlock(std::floor(wMin[0]));
        staticMinBlock[1] = clampBlock(std::floor(wMin[1]));
        staticMinBlock[2] = clampBlock(std::floor(wMin[2]));
        staticMaxBlock[0] = clampBlock(std::ceil(wMax[0]));
        staticMaxBlock[1] = clampBlock(std::ceil(wMax[1]));
        staticMaxBlock[2] = clampBlock(std::ceil(wMax[2]));

        const auto currentPages = frame.Scene->TerrainPageBuffers();
        const bool pagesMatch = [&]() noexcept {
            if (currentPages.size() != _cachedStaticPages.size()) return false;
            for (size_t i = 0u; i < currentPages.size(); ++i) {
                const auto* buf = currentPages[i];
                const TerrainPageKey key{
                    buf ? buf->Gpu.Get() : nullptr,
                    buf ? buf->Size : 0u,
                    (buf && buf->Gpu) ? buf->Gpu->GetDesc().Size : 0u};
                if (key != _cachedStaticPages[i]) return false;
            }
            return true;
        }();
        staticCacheHit =
            _hasCachedStaticClusters &&
            sceneCursor == _cachedStaticCursor &&
            extendedColor == _cachedStaticExtendedColor &&
            std::equal(std::begin(staticMinBlock), std::end(staticMinBlock), std::begin(_cachedStaticMinBlock)) &&
            std::equal(std::begin(staticMaxBlock), std::end(staticMaxBlock), std::begin(_cachedStaticMaxBlock)) &&
            pagesMatch &&
            (_cachedStaticTotalCount == 0u ||
             (_staticClusterBuffer != nullptr && _staticClusterBuffer.Get() == _cachedStaticClusterBufferPtr));

        if (staticCacheHit) {
            solidCount = _cachedStaticSolidCount;
            totalClusters = _cachedStaticTotalCount;
            cutoutCount = totalClusters - solidCount;
            if (totalClusters > 0u) {
                staticClusterBuf = graph.Graph.ImportPersistentOwned(_staticClusterBuffer);
            }
        } else {
            staticRebuilt = true;
            std::pmr::vector<VisibleLayer> solidLayers(&scratch);
            std::pmr::vector<VisibleLayer> cutoutLayers(&scratch);
            rawScene->CollectResidentAabb(staticMinBlock, staticMaxBlock, 0x7Fu, LUCIORA_SOLID, solidLayers);
            rawScene->CollectResidentAabb(staticMinBlock, staticMaxBlock, 0x7Fu, LUCIORA_CUTOUT, cutoutLayers);
            const auto notTitan = [](const VisibleLayer& l) noexcept {
                return !l.Layer || l.Layer->format != LUCIORA_TERRAIN_TITAN_CLUSTER_SOA;
            };
            std::erase_if(solidLayers, notTitan);
            std::erase_if(cutoutLayers, notTitan);

            std::pmr::vector<shaders::TitanClusterInstanceData> packedClusters(&scratch);
            if (!solidLayers.empty() && !frame.Scene->PackResidentClusters(scratch, solidLayers, extendedColor, packedClusters)) {
                RADRAY_ERR_LOG("TitanVsm: failed packing 360 resident SOLID clusters");
                return false;
            }
            solidCount = static_cast<uint32_t>(packedClusters.size());
            if (!cutoutLayers.empty() && !frame.Scene->PackResidentClusters(scratch, cutoutLayers, extendedColor, packedClusters)) {
                RADRAY_ERR_LOG("TitanVsm: failed packing 360 resident CUTOUT clusters");
                return false;
            }
            const uint64_t totalClusters64 = packedClusters.size();
            if (totalClusters64 > UINT32_MAX) {
                RADRAY_ERR_LOG("TitanVsm: resident cluster count overflow ({})", totalClusters64);
                return false;
            }
            totalClusters = static_cast<uint32_t>(totalClusters64);
            cutoutCount = totalClusters - solidCount;
            _pendingStaticRuns.clear();
            for (uint32_t idx = 0u; idx < totalClusters; ++idx) {
                const auto& cl = packedClusters[idx];
                const bool isCutout = idx >= solidCount;
                if (!_pendingStaticRuns.empty()) {
                    auto& back = _pendingStaticRuns.back();
                    if (back.Cutout == isCutout &&
                        back.Origin[0] == cl.Origin[0] &&
                        back.Origin[1] == cl.Origin[1] &&
                        back.Origin[2] == cl.Origin[2]) {
                        ++back.Count;
                        continue;
                    }
                }
                _pendingStaticRuns.push_back({{cl.Origin[0], cl.Origin[1], cl.Origin[2]}, 1u, isCutout});
            }
            if (totalClusters > 0u) {
                const uint64_t requiredBytes = totalClusters64 * sizeof(shaders::TitanClusterInstanceData);
                const radray::GpuBuffer* prevStaticBuf = _staticClusterBuffer.Get();
                if (!EnsurePersistentDeviceBuffer(
                        graph.Imports.Slot(),
                        graph.Luisa.Device(),
                        _staticClusterBuffer,
                        _staticClusterCapacity,
                        requiredBytes,
                        radray::gpu::BufferUse::Resource,
                        "TitanVsm.StaticClusters360")) {
                    return false;
                }
                if (_staticClusterBuffer.Get() != prevStaticBuf) {
                    _pending.StaticBufferReallocated = true;
                }
                staticClusterBuf = graph.Graph.ImportPersistentOwned(_staticClusterBuffer);
                UploadClusterBufferChunked(graph.Graph, scratch, staticClusterBuf, std::move(packedClusters));
                graph.Graph.MarkOutput(staticClusterBuf);
            }
            _pendingStaticPages.reserve(currentPages.size());
            for (const auto* buf : currentPages) {
                _pendingStaticPages.push_back({buf ? buf->Gpu.Get() : nullptr,
                                               buf ? buf->Size : 0u,
                                               (buf && buf->Gpu) ? buf->Gpu->GetDesc().Size : 0u});
            }
        }
    }
    const uint32_t maxIndirect = std::max(1u, caps.MaxDrawIndirectCount);
    uint32_t effectiveMaxDrawCapPerLayer = kMaxDrawCapPerLayer;
    if (caps.MaxStorageBufferRange > 0u) {
        const uint64_t maxBufferBytes =
            caps.MaxStorageBufferRange > 512u ? (caps.MaxStorageBufferRange - 512u) : caps.MaxStorageBufferRange;
        const uint64_t maxTotalDraws = maxBufferBytes / sizeof(shaders::TitanVsmDrawInstance);
        const uint64_t perLayerCap = std::max<uint64_t>(shaders::kTitanVsmMaxVirtualPages, maxTotalDraws / 2u);
        effectiveMaxDrawCapPerLayer = static_cast<uint32_t>(
            std::min<uint64_t>(kMaxDrawCapPerLayer, perLayerCap));
    }

    struct StaticDrawBatch {
        uint32_t ClusterOffset{0u};
        uint32_t ClusterCount{0u};
        uint32_t SolidClusters{0u};
        uint32_t CutoutClusters{0u};
        uint32_t SolidDrawCap{0u};
        uint32_t CutoutDrawCap{0u};
    };
    std::pmr::vector<StaticDrawBatch> staticBatches(&scratch);
    uint64_t totalSolidDrawCap64 = 0u;
    uint64_t totalCutoutDrawCap64 = 0u;
    if (totalClusters > 0u) {
        const std::span<const StaticOriginRun> activeRuns =
            staticCacheHit ? std::span<const StaticOriginRun>{_cachedStaticRuns}
                           : std::span<const StaticOriginRun>{_pendingStaticRuns};
        StaticDrawBatch curBatch{};
        uint32_t cursor = 0u;
        const auto flushBatch = [&]() {
            if (curBatch.ClusterCount == 0u) return;
            if (curBatch.SolidClusters > 0u) {
                curBatch.SolidDrawCap = std::min(
                    effectiveMaxDrawCapPerLayer,
                    std::max(curBatch.SolidDrawCap, 1024u));
            }
            if (curBatch.CutoutClusters > 0u) {
                curBatch.CutoutDrawCap = std::min(
                    effectiveMaxDrawCapPerLayer,
                    std::max(curBatch.CutoutDrawCap, 1024u));
            }
            totalSolidDrawCap64 += curBatch.SolidDrawCap;
            totalCutoutDrawCap64 += curBatch.CutoutDrawCap;
            staticBatches.push_back(curBatch);
            curBatch = {};
            curBatch.ClusterOffset = cursor;
        };
        for (const auto& run : activeRuns) {
            if (run.Count == 0u) continue;
            const uint32_t maxPages = EstimateClusterMaxPages(
                run.Origin, anchorBlock, right, up, fwd, params, cascadeCount);
            uint32_t rem = run.Count;
            while (rem > 0u) {
                if (curBatch.ClusterCount == 0u) {
                    curBatch.ClusterOffset = cursor;
                }
                uint32_t& layerCap = run.Cutout ? curBatch.CutoutDrawCap : curBatch.SolidDrawCap;
                uint32_t& layerClusters = run.Cutout ? curBatch.CutoutClusters : curBatch.SolidClusters;
                if (maxPages == 0u) {
                    curBatch.ClusterCount += rem;
                    layerClusters += rem;
                    cursor += rem;
                    break;
                }
                const uint32_t availDraws = effectiveMaxDrawCapPerLayer - layerCap;
                const uint32_t fit = availDraws / maxPages;
                if (fit == 0u) {
                    flushBatch();
                    continue;
                }
                const uint32_t take = std::min(rem, fit);
                curBatch.ClusterCount += take;
                layerClusters += take;
                layerCap += take * maxPages;
                cursor += take;
                rem -= take;
            }
        }
        flushBatch();
        if (cursor < totalClusters) {
            // Fallback in case cached runs were unexpectedly empty.
            staticBatches.clear();
            totalSolidDrawCap64 = 0u;
            totalCutoutDrawCap64 = 0u;
            constexpr uint32_t kWorstPages = shaders::kTitanVsmMaxVirtualPages;
            const uint32_t maxPerBatch = std::max(1u, effectiveMaxDrawCapPerLayer / kWorstPages);
            for (uint32_t start = 0u; start < totalClusters; start += maxPerBatch) {
                const uint32_t count = std::min(maxPerBatch, totalClusters - start);
                const uint32_t sEnd = std::min(start + count, solidCount);
                const uint32_t sCnt = sEnd > start ? (sEnd - start) : 0u;
                const uint32_t cCnt = count - sCnt;
                StaticDrawBatch b{};
                b.ClusterOffset = start;
                b.ClusterCount = count;
                b.SolidClusters = sCnt;
                b.CutoutClusters = cCnt;
                b.SolidDrawCap = sCnt * kWorstPages;
                b.CutoutDrawCap = cCnt * kWorstPages;
                totalSolidDrawCap64 += b.SolidDrawCap;
                totalCutoutDrawCap64 += b.CutoutDrawCap;
                staticBatches.push_back(b);
            }
        }
    }

    const bool hasStaticDraws = totalClusters > 0u && frame.Scene->TerrainPageCount() > 0u && !staticBatches.empty();
    luciora_gpu_texture* const cutoutBlock = cutoutLayerState.Atlas;
    const uint32_t cutoutSamplerFormat = cutoutLayerState.SamplerFormat;
    const luciora_gpu_texture_sampling cutoutSampling = cutoutLayerState.Sampling;
    LuisaRasterProgram<shaders::TitanVsmStaticCutoutSignature> cutoutProgram{};
    radray::RDGTextureHandle cutoutAtlas{};
    const uint32_t cutoutFilter = EncodeFilterMode(cutoutSamplerFormat, cutoutSampling);
    if (hasStaticDraws && cutoutCount > 0u) {
        if (!cutoutBlock) {
            RADRAY_ERR_LOG("TitanVsm: missing block atlas for static CUTOUT shadow pass");
            return false;
        }
        cutoutProgram = graph.Luisa.Acquire(shaders::TitanVsmStaticCutoutShaderDesc(cutoutFilter));
        if (!cutoutProgram) {
            RADRAY_ERR_LOG("Failed acquiring TitanVsmStaticCutout shader");
            return false;
        }
        // Import before sampling TextureWriteVersion so first-import initialization is stabilized on Frame 0.
        cutoutAtlas = graph.Imports.Import(cutoutBlock);
    }

    CutoutStateKey currentCutoutState{};
    if (hasStatic360) {
        currentCutoutState.Texture = (cutoutBlock && cutoutBlock->Texture) ? cutoutBlock->Texture.Get() : nullptr;
        currentCutoutState.WriteVersion =
            currentCutoutState.Texture ? graph.Imports.TextureWriteVersion(currentCutoutState.Texture) : 0u;
        currentCutoutState.FilterMode = cutoutFilter;
        if (cutoutBlock) {
            const auto mipRange = ClampedMipRange(cutoutSamplerFormat, *cutoutBlock, cutoutSampling);
            currentCutoutState.BaseMip = mipRange.BaseMipLevel;
            currentCutoutState.MipCount = mipRange.MipLevelCount;
        }
        currentCutoutState.MaxAnisotropy = std::max(1u, cutoutSampling.max_anisotropy);
        currentCutoutState.ExtendedColor = extendedColor;
        if (!fullInvalidate && _hasState && !(currentCutoutState == _cachedCutoutState)) {
            params.FullInvalidate |= shaders::kTitanVsmInvalidateCutout;
        }
    }

    params.SolidCandidateCount = solidCount;
    params.CutoutCandidateCount = cutoutCount;
    params.SolidDrawCap = static_cast<uint32_t>(std::min<uint64_t>(totalSolidDrawCap64, UINT32_MAX));
    params.CutoutDrawCap = static_cast<uint32_t>(std::min<uint64_t>(totalCutoutDrawCap64, UINT32_MAX));

    using radray::gpu::BufferUse;
    using radray::gpu::TextureAspect;
    using radray::gpu::TextureDimension;
    using radray::gpu::TextureFormat;
    using radray::gpu::TextureUse;
    using radray::gpu::TextureViewUsage;

    const auto staticAtlas = graph.Graph.ImportPersistentOwned(_staticAtlas);
    const auto pageTable = graph.Graph.ImportPersistentOwned(_pageTable);
    const auto pageMeta = graph.Graph.ImportPersistentOwned(_pageMeta);
    const auto physMeta = graph.Graph.ImportPersistentOwned(_physMeta);
    const auto quadIndices = graph.Graph.ImportPersistentOwned(_quadIndices64);
    const bool uploadedQuadIndices = _quadIndicesNeedUpload;
    if (uploadedQuadIndices) {
        UploadQuadIndices64(graph.Graph, quadIndices);
        graph.Graph.MarkOutput(quadIndices);
    }

    if (_staticAtlasNeedsClear) {
        graph.Graph.AddClearDepthStencil(staticAtlas, {0.0f, 0u}, true, false);
    }

    const auto pageRequestFlags = graph.Graph.CreateBuffer({.Size = uint64_t{shaders::kTitanVsmMaxVirtualPages} * sizeof(uint32_t),
                                                            .Usage = BufferUse::Resource | BufferUse::UnorderedAccess});
    const auto dirtyPageBitset = graph.Graph.CreateBuffer({.Size = uint64_t{shaders::kTitanVsmDirtyBitsetWords} * sizeof(uint32_t),
                                                           .Usage = BufferUse::Resource | BufferUse::UnorderedAccess});
    const auto dirtyStaticPages = graph.Graph.CreateBuffer({.Size = uint64_t{shaders::kTitanVsmMaxVirtualPages} * sizeof(uint32_t),
                                                            .Usage = BufferUse::Resource | BufferUse::UnorderedAccess});
    const auto activeDynamicPages = graph.Graph.CreateBuffer({.Size = uint64_t{shaders::kTitanVsmMaxDynamicPages} * sizeof(uint32_t),
                                                              .Usage = BufferUse::Resource | BufferUse::UnorderedAccess});
    const auto clearIndirectArgs = graph.Graph.CreateBuffer({.Size = uint64_t{kIndirectWordsPerDraw} * sizeof(uint32_t),
                                                             .Usage = BufferUse::Resource | BufferUse::UnorderedAccess | BufferUse::Indirect});
    const auto statsBuf = graph.Graph.CreateBuffer({.Size = uint64_t{kCountBufferWords} * sizeof(uint32_t),
                                                    .Usage = BufferUse::Resource | BufferUse::UnorderedAccess | BufferUse::CopyDestination | BufferUse::CopySource});

    const auto paramsBuf = graph.Graph.CreateDynamicBuffer(
        {.MaxSize = sizeof(params),
         .Usage = BufferUse::Resource,
         .Alignment = 16u,
         .Residency = ResolveDynamicBufferResidency()},
        radray::RDGUploadSource::Generated(
            sizeof(params), params,
            +[](const shaders::TitanVsmParams& val, radray::RDGUploadWriteContext& ctx) noexcept {
                if (ctx.Bytes.size() != sizeof(val)) return false;
                std::memcpy(ctx.Bytes.data(), &val, sizeof(val));
                return true;
            }));

    radray::RDGBufferHandle dirtyBoxesBuf{};
    if (!dirtyBoxes.empty()) {
        auto copied = FrameArray<shaders::TitanVsmLightBox>(memory, dirtyBoxes.size());
        std::copy(dirtyBoxes.begin(), dirtyBoxes.end(), copied.begin());
        dirtyBoxesBuf = graph.Graph.CreateDynamicBuffer(
            {.MaxSize = copied.size_bytes(),
             .Usage = BufferUse::Resource,
             .Alignment = sizeof(shaders::TitanVsmLightBox),
             .Residency = ResolveDynamicBufferResidency()},
            radray::RDGUploadSource::BorrowedBytes(std::as_bytes(copied)));
    } else {
        const shaders::TitanVsmLightBox dummy{};
        dirtyBoxesBuf = graph.Graph.CreateDynamicBuffer(
            {.MaxSize = sizeof(dummy),
             .Usage = BufferUse::Resource,
             .Alignment = sizeof(shaders::TitanVsmLightBox),
             .Residency = ResolveDynamicBufferResidency()},
            radray::RDGUploadSource::Generated(
                sizeof(dummy), dummy,
                +[](const shaders::TitanVsmLightBox& val, radray::RDGUploadWriteContext& ctx) noexcept {
                    if (ctx.Bytes.size() != sizeof(val)) return false;
                    std::memcpy(ctx.Bytes.data(), &val, sizeof(val));
                    return true;
                }));
    }

    // 1. Titan.VsmInvalidate
    if (!AddLuisaComputePass(
            graph.Graph,
            "Titan.VsmInvalidate",
            BindLuisaArgs(
                _invalidateProgram,
                params,
                LuisaBufferInput{.Buffer = dirtyBoxesBuf},
                LuisaBufferInput{.Buffer = pageTable},
                LuisaBufferInput{.Buffer = pageMeta},
                LuisaBufferInput{.Buffer = physMeta},
                LuisaBufferInput{.Buffer = pageRequestFlags},
                LuisaBufferInput{.Buffer = dirtyPageBitset}),
            shaders::kTitanVsmMaxVirtualPages, 1u, 1u)) {
        RADRAY_ERR_LOG("Failed building Titan.VsmInvalidate pass");
        return false;
    }

    // 2a. Titan.VsmMarkPages
    const radray::RDGTextureViewDescriptor depthSrv{
        .Dim = TextureDimension::Dim2D,
        .Range = {.BaseArrayLayer = 0u, .ArrayLayerCount = 1u, .BaseMipLevel = 0u, .MipLevelCount = 1u, .Aspects = TextureAspect::Depth},
        .Usage = TextureViewUsage::Resource};
    if (!AddLuisaComputePass(
            graph.Graph,
            "Titan.VsmMarkPages",
            BindLuisaArgs(
                _markPagesProgram,
                params,
                LuisaTextureInput{.Texture = mainDepth, .View = depthSrv},
                LuisaBufferInput{.Buffer = pageRequestFlags}),
            width, height, 1u)) {
        RADRAY_ERR_LOG("Failed building Titan.VsmMarkPages pass");
        return false;
    }

    const uint32_t maxRigidPerDispatch = MaxElementsPerComputeDispatch(
        caps, sizeof(luciora_rigid_instance_desc), 4u, kCullComputeBlockSize);

    // 2b. Titan.VsmMarkRigid (marks dynamic bit 2u directly from GPU rigid instance AABBs)
    if (hasRigidSupport) {
        for (const auto& rigid : rigids) {
            if (!rigid.Mesh || !rigid.InstanceCount || !rigid.IndexCount || (rigid.Cutout && !rigid.Albedo)) continue;
            const uint32_t validInstances = static_cast<uint32_t>(
                std::min<uint64_t>(rigid.InstanceCount, rigid.InstanceBytes / sizeof(luciora_rigid_instance_desc)));
            for (uint32_t subStart = 0u; subStart < validInstances; subStart += maxRigidPerDispatch) {
                const uint32_t subCount = std::min(maxRigidPerDispatch, validInstances - subStart);
                const uint64_t subOffset = rigid.InstanceOffset + uint64_t{subStart} * sizeof(luciora_rigid_instance_desc);
                const uint64_t subBytes = uint64_t{subCount} * sizeof(luciora_rigid_instance_desc);
                const shaders::TitanVsmDynamicBatchParams bp{
                    subCount, 0u, rigid.IndexCount, rigid.AlphaCutoff};
                if (!AddLuisaComputePass(
                        graph.Graph,
                        "Titan.VsmMarkRigid",
                        BindLuisaArgs(
                            _markRigidProgram,
                            params,
                            bp,
                            LuisaBufferInput{.Buffer = graph.Instances, .Offset = subOffset, .Size = subBytes},
                            LuisaBufferInput{.Buffer = pageRequestFlags}),
                        subCount, 1u, 1u)) {
                    RADRAY_ERR_LOG("Failed building Titan.VsmMarkRigid pass");
                    return false;
                }
            }
        }
    }

    // 3. Titan.VsmAlloc (single [256, 1, 1] group)
    if (!AddLuisaComputePass(
            graph.Graph,
            "Titan.VsmAlloc",
            BindLuisaArgs(
                _allocProgram,
                params,
                LuisaBufferInput{.Buffer = pageRequestFlags},
                LuisaBufferInput{.Buffer = pageTable},
                LuisaBufferInput{.Buffer = physMeta},
                LuisaBufferInput{.Buffer = dirtyPageBitset},
                LuisaBufferInput{.Buffer = dirtyStaticPages},
                LuisaBufferInput{.Buffer = activeDynamicPages},
                LuisaBufferInput{.Buffer = clearIndirectArgs},
                LuisaBufferInput{.Buffer = statsBuf}),
            256u, 1u, 1u)) {
        RADRAY_ERR_LOG("Failed building Titan.VsmAlloc pass");
        return false;
    }

    // 4a. Titan.VsmClear (clears only dirtyCount 128x128 tiles in _staticAtlas to 0.0f)
    {
        struct ClearPassData {
            LuisaRasterProgram<shaders::TitanVsmClearSignature> Program;
            LuisaGlobalAllocation Globals;
            radray::RDGBufferHandle DirtyPages;
            radray::RDGBufferHandle IndirectArgs;
            radray::RDGBufferHandle Indices;
            shaders::TitanVsmParams Params;
            uint32_t AtlasDim;
            radray::gpu::GraphicsPipelineState* Pso{};
            LuisaPreparedBinding Prepared{};
            radray::gpu::IndexBufferView IndexView{};
            radray::RDGBufferSlice ArgsSlice{};
        };
        const auto globals = AllocateLuisaGlobalBuffer(graph.Graph, *_clearProgram.Object(), 1u);
        auto pass = graph.Graph.AddRasterPass(
            "Titan.VsmClear",
            ClearPassData{_clearProgram, globals, dirtyStaticPages, clearIndirectArgs, quadIndices, params, _staticAtlasDim},
            +[](radray::RDGRasterPassBuilder& builder, ClearPassData& d) {
                using radray::gpu::BufferSyncState;
                if (d.Globals.IsValid()) builder.ReadBuffer(d.Globals.Buffer, BufferSyncState::ShaderRead());
                builder.ReadBuffer(d.DirtyPages, BufferSyncState::ShaderRead());
                builder.ReadBuffer(d.Indices, BufferSyncState::Index());
                builder.ReadBuffer(d.IndirectArgs, BufferSyncState::Indirect());
            },
            +[](const ClearPassData& d, radray::RDGRasterPassContext& ctx) noexcept {
                auto& enc = ctx.GetEncoder();
                enc.SetViewport({0.0f, 0.0f, float(d.AtlasDim), float(d.AtlasDim), 0.0f, 1.0f});
                enc.SetScissor({0, 0, d.AtlasDim, d.AtlasDim});
                enc.BindGraphicsPipelineState(d.Pso);
                if (!BindPreparedLuisa(enc, d.Prepared)) return false;
                enc.BindIndexBuffer(d.IndexView);
                enc.DrawIndexedIndirect(d.ArgsSlice.Buffer.Get(), d.ArgsSlice.Offset, 1u);
                return enc.IsValid();
            },
            +[](ClearPassData& d, radray::RDGPrepareContext& ctx) noexcept {
                try {
                    LuisaGraphicsKey key{};
                    key.Primitive.Cull = radray::gpu::CullMode::None;
                    key.DepthStencil = radray::gpu::DepthStencilState{
                        .Format = radray::gpu::TextureFormat::D32_FLOAT,
                        .DepthCompare = radray::gpu::CompareFunction::Always};
                    key.DepthStencil->DepthTestEnable = true;
                    key.DepthStencil->DepthWriteEnable = true;
                    d.Pso = d.Program.Graphics(key);
                    if (!d.Pso) return false;
                    const LuisaBufferInput dirtyIn{.Buffer = d.DirtyPages};
                    if (!PrepareLuisaBinding(ctx, BindLuisaArgs(d.Program, d.Params, dirtyIn), d.Globals, 0u, d.Prepared)) {
                        return false;
                    }
                    d.IndexView = FrameIndexView(ctx.ResolveBuffer(d.Indices));
                    d.ArgsSlice = ctx.ResolveBuffer(d.IndirectArgs);
                    return true;
                } catch (...) {
                    AbortUnexpectedException("TitanVsmClear::Prepare");
                }
            });
        pass.SetRenderArea({0, 0, _staticAtlasDim, _staticAtlasDim});
        pass.SetDepthStencil(
            staticAtlas,
            radray::gpu::TextureSyncState::DepthStencilWrite(),
            radray::gpu::LoadAction::Load,
            radray::gpu::StoreAction::Store,
            radray::gpu::LoadAction::DontCare,
            radray::gpu::StoreAction::Discard,
            {0.0f, 0u});
    }

    // 4b & 4c. Titan.VsmCull360 + Titan.VsmStatic (partitioned into overflow-free draw batches
    // and sub-chunked within device dispatch and storage buffer binding limits)
    if (hasStaticDraws) {
        const uint32_t maxClustersPerDispatch = MaxElementsPerComputeDispatch(
            caps,
            sizeof(shaders::TitanClusterInstanceData),
            sizeof(shaders::TitanClusterInstanceData),
            kCullComputeBlockSize);
        const auto pagesInput = frame.Scene->TerrainBindlessInput();
        // Static clusters hold up to 64 quads (384 indices), which may exceed the main view's
        // scene index buffer when only small foreground sections are visible.
        const radray::RDGBufferHandle staticIndices = quadIndices;

        struct StaticPassData {
            WorldRenderer* Scene{};
            bool UseIndirectCount{};
            LuisaRasterProgram<shaders::TitanVsmStaticSolidSignature> SolidProgram;
            LuisaRasterProgram<shaders::TitanVsmStaticCutoutSignature> CutoutProgram;
            LuisaGlobalAllocation SolidGlobals;
            LuisaGlobalAllocation CutoutGlobals;
            radray::RDGBufferHandle StaticIndices;
            radray::RDGBufferHandle Draws;
            radray::RDGBufferHandle IndirectArgs;
            radray::RDGBufferHandle IndirectCounts;
            radray::RDGTextureHandle CutoutAtlas;
            const luciora_gpu_texture* CutoutAtlasRaw{};
            uint32_t CutoutAtlasFormat{};
            luciora_gpu_texture_sampling CutoutSampling{};
            uint32_t SolidDrawCap{};
            uint32_t CutoutDrawCap{};
            uint32_t MaxDrawIndirectCount{};
            uint32_t AtlasDim{};
            shaders::TitanVsmParams Params{};
            radray::gpu::GraphicsPipelineState* SolidPso{};
            radray::gpu::GraphicsPipelineState* CutoutPso{};
            LuisaPreparedBinding SolidPrepared{};
            LuisaPreparedBinding CutoutPrepared{};
            radray::gpu::IndexBufferView IndexView{};
            radray::gpu::VertexBufferBinding DrawVbv{};
            radray::RDGBufferSlice IndirectArgsSlice{};
            radray::RDGBufferSlice IndirectCountsSlice{};
        };

        uint32_t maxBatchTotalDrawCap = 0u;
        bool anyFallbackBatch = false;
        for (const auto& batch : staticBatches) {
            const uint32_t totalDrawCap = batch.SolidDrawCap + batch.CutoutDrawCap;
            if (totalDrawCap == 0u || batch.ClusterCount == 0u) continue;
            maxBatchTotalDrawCap = std::max(maxBatchTotalDrawCap, totalDrawCap);
            const bool batchUseIndirectCount = !settings.ForceIndirectFallback &&
                                               caps.IndirectDrawCount &&
                                               batch.SolidDrawCap <= maxIndirect &&
                                               batch.CutoutDrawCap <= maxIndirect;
            if (!batchUseIndirectCount) anyFallbackBatch = true;
        }

        if (maxBatchTotalDrawCap > 0u) {
            if (anyFallbackBatch && !_zeroIndirectProgram) {
                _zeroIndirectProgram = graph.Luisa.Acquire(shaders::TitanVsmZeroIndirectShaderDesc());
                if (!_zeroIndirectProgram) {
                    RADRAY_ERR_LOG("Failed acquiring TitanVsmZeroIndirect shader");
                    return false;
                }
            }

            // Allocate one bounded reusable set of static draw/indirect/count buffers outside the batch loop
            // so RDG transient pool memory stays O(maxBatchTotalDrawCap) instead of accumulating across batches.
            const auto sharedOutDraws = graph.Graph.CreateBuffer(
                {.Size = uint64_t{maxBatchTotalDrawCap} * sizeof(shaders::TitanVsmDrawInstance),
                 .Usage = BufferUse::Vertex | BufferUse::UnorderedAccess | BufferUse::Resource});
            const auto sharedOutIndirect = graph.Graph.CreateBuffer(
                {.Size = uint64_t{maxBatchTotalDrawCap} * kIndirectWordsPerDraw * sizeof(uint32_t),
                 .Usage = BufferUse::UnorderedAccess | BufferUse::Indirect | BufferUse::Resource});
            const auto sharedOutCounts = graph.Graph.CreateBuffer(
                {.Size = uint64_t{kCountBufferWords} * sizeof(uint32_t),
                 .Usage = BufferUse::UnorderedAccess | BufferUse::Indirect | BufferUse::Resource | BufferUse::CopyDestination});
            UploadZeroBytes(graph.Graph, sharedOutCounts, uint64_t{kCountBufferWords} * sizeof(uint32_t));

            if (anyFallbackBatch) {
                const shaders::TitanVsmZeroIndirectParams initZero{maxBatchTotalDrawCap, 0u, 1u, 0u};
                if (!AddLuisaComputePass(
                        graph.Graph,
                        "Titan.VsmZeroIndirect",
                        BindLuisaArgs(
                            _zeroIndirectProgram,
                            initZero,
                            LuisaBufferInput{.Buffer = statsBuf},
                            LuisaBufferInput{.Buffer = sharedOutCounts},
                            LuisaBufferInput{.Buffer = sharedOutIndirect}),
                        maxBatchTotalDrawCap, 1u, 1u)) {
                    RADRAY_ERR_LOG("Failed building initial Titan.VsmZeroIndirect pass");
                    return false;
                }
            }

            uint32_t emittedBatchIdx = 0u;
            for (const auto& batch : staticBatches) {
                const uint32_t batchSolidCap = batch.SolidDrawCap;
                const uint32_t batchCutoutCap = batch.CutoutDrawCap;
                const uint32_t totalDrawCap = batchSolidCap + batchCutoutCap;
                if (totalDrawCap == 0u || batch.ClusterCount == 0u) continue;

                const bool useIndirectCount = !settings.ForceIndirectFallback &&
                                              caps.IndirectDrawCount &&
                                              batchSolidCap <= maxIndirect &&
                                              batchCutoutCap <= maxIndirect;

                if (emittedBatchIdx > 0u) {
                    const shaders::TitanVsmClampParams clearCounts{0u, 0u, 1u, 0u};
                    if (!AddLuisaComputePass(
                            graph.Graph,
                            "Titan.VsmClearCounts",
                            BindLuisaArgs(_clampUintProgram, clearCounts, LuisaBufferInput{.Buffer = sharedOutCounts}),
                            1u, 1u, 1u)) {
                        RADRAY_ERR_LOG("Failed building Titan.VsmClearCounts pass");
                        return false;
                    }
                }

                for (uint32_t subOff = 0u; subOff < batch.ClusterCount; subOff += maxClustersPerDispatch) {
                    const uint32_t subCount = std::min(maxClustersPerDispatch, batch.ClusterCount - subOff);
                    const uint32_t globalStart = batch.ClusterOffset + subOff;
                    const uint64_t sliceOffset = uint64_t{globalStart} * sizeof(shaders::TitanClusterInstanceData);
                    const uint64_t sliceBytes = uint64_t{subCount} * sizeof(shaders::TitanClusterInstanceData);
                    const shaders::TitanVsmCullBatchParams cullBatch{
                        globalStart, subCount, batchSolidCap, batchCutoutCap};
                    if (!AddLuisaComputePass(
                            graph.Graph,
                            "Titan.VsmCull360",
                            BindLuisaArgs(
                                _cull360Program,
                                params,
                                cullBatch,
                                pagesInput,
                                LuisaBufferInput{.Buffer = staticClusterBuf, .Offset = sliceOffset, .Size = sliceBytes},
                                LuisaBufferInput{.Buffer = pageTable},
                                LuisaBufferInput{.Buffer = dirtyPageBitset},
                                LuisaBufferInput{.Buffer = statsBuf},
                                LuisaBufferInput{.Buffer = sharedOutDraws},
                                LuisaBufferInput{.Buffer = sharedOutIndirect},
                                LuisaBufferInput{.Buffer = sharedOutCounts}),
                            subCount, 1u, 1u)) {
                        RADRAY_ERR_LOG("Failed building Titan.VsmCull360 pass");
                        return false;
                    }
                }

                const shaders::TitanVsmClampParams clampCounts{0u, batchSolidCap, 1u, batchCutoutCap};
                if (!AddLuisaComputePass(
                        graph.Graph,
                        "Titan.VsmClampCounts",
                        BindLuisaArgs(_clampUintProgram, clampCounts, LuisaBufferInput{.Buffer = sharedOutCounts}),
                        1u, 1u, 1u)) {
                    RADRAY_ERR_LOG("Failed building Titan.VsmClampCounts pass");
                    return false;
                }

                if (!useIndirectCount && emittedBatchIdx > 0u) {
                    const shaders::TitanVsmZeroIndirectParams tailZero{batchSolidCap, batchCutoutCap, 0u, 0u};
                    if (!AddLuisaComputePass(
                            graph.Graph,
                            "Titan.VsmZeroIndirect",
                            BindLuisaArgs(
                                _zeroIndirectProgram,
                                tailZero,
                                LuisaBufferInput{.Buffer = statsBuf},
                                LuisaBufferInput{.Buffer = sharedOutCounts},
                                LuisaBufferInput{.Buffer = sharedOutIndirect}),
                            totalDrawCap, 1u, 1u)) {
                        RADRAY_ERR_LOG("Failed building tail Titan.VsmZeroIndirect pass");
                        return false;
                    }
                }

                const auto solidGlobals = batchSolidCap ? AllocateLuisaGlobalBuffer(graph.Graph, *_staticSolidProgram.Object(), 1u) : LuisaGlobalAllocation{};
                const auto cutoutGlobals = batchCutoutCap ? AllocateLuisaGlobalBuffer(graph.Graph, *cutoutProgram.Object(), 1u) : LuisaGlobalAllocation{};
                auto pass = graph.Graph.AddRasterPass(
                    "Titan.VsmStatic",
                    StaticPassData{
                        frame.Scene, useIndirectCount, _staticSolidProgram, cutoutProgram,
                        solidGlobals, cutoutGlobals, staticIndices, sharedOutDraws, sharedOutIndirect, sharedOutCounts,
                        cutoutAtlas, cutoutBlock, cutoutSamplerFormat, cutoutSampling,
                        batchSolidCap, batchCutoutCap, maxIndirect, _staticAtlasDim, params},
                    +[](radray::RDGRasterPassBuilder& builder, StaticPassData& d) {
                        using radray::gpu::BufferSyncState;
                        builder.ReadBuffer(d.Draws, BufferSyncState::Vertex());
                        builder.ReadBuffer(d.StaticIndices, BufferSyncState::Index());
                        if (d.UseIndirectCount) {
                            builder.ReadIndexedIndirectCount(d.IndirectArgs, d.IndirectCounts);
                        } else {
                            builder.ReadBuffer(d.IndirectArgs, BufferSyncState::Indirect());
                        }
                        if (d.Scene->BindlessSlotTable().IsValid()) builder.ReadBuffer(d.Scene->BindlessSlotTable(), BufferSyncState::ShaderRead());
                        if (d.Scene->BindlessBufferMeta().IsValid()) builder.ReadBuffer(d.Scene->BindlessBufferMeta(), BufferSyncState::ShaderRead());
                        for (const auto& h : d.Scene->TerrainPageHandles()) {
                            builder.ReadBuffer(h, BufferSyncState::ShaderRead());
                        }
                        if (d.SolidDrawCap && d.SolidGlobals.IsValid()) builder.ReadBuffer(d.SolidGlobals.Buffer, BufferSyncState::ShaderRead());
                        if (d.CutoutDrawCap) {
                            if (d.CutoutGlobals.IsValid()) builder.ReadBuffer(d.CutoutGlobals.Buffer, BufferSyncState::ShaderRead());
                            builder.ReadTexture(
                                d.CutoutAtlas,
                                radray::gpu::SubresourceRange::AllSub(),
                                radray::gpu::TextureSyncState::ShaderRead(
                                    radray::gpu::PipelineStage::VertexShader | radray::gpu::PipelineStage::PixelShader));
                        }
                    },
                    +[](const StaticPassData& d, radray::RDGRasterPassContext& c) noexcept {
                        auto& enc = c.GetEncoder();
                        enc.SetViewport({0.0f, 0.0f, float(d.AtlasDim), float(d.AtlasDim), 0.0f, 1.0f});
                        enc.SetScissor({0, 0, d.AtlasDim, d.AtlasDim});
                        enc.BindIndexBuffer(d.IndexView);
                        const auto emitFallback = [&](uint64_t baseOffset, uint32_t total) {
                            for (uint32_t off = 0u; off < total; off += d.MaxDrawIndirectCount) {
                                const uint32_t chunk = std::min(d.MaxDrawIndirectCount, total - off);
                                enc.DrawIndexedIndirect(
                                    d.IndirectArgsSlice.Buffer.Get(),
                                    baseOffset + uint64_t{off} * sizeof(TerrainArgument),
                                    chunk);
                            }
                        };
                        if (d.SolidDrawCap) {
                            enc.BindGraphicsPipelineState(d.SolidPso);
                            if (!BindPreparedLuisa(enc, d.SolidPrepared)) return false;
                            enc.BindVertexBuffers({&d.DrawVbv, 1u});
                            if (d.UseIndirectCount) {
                                enc.DrawIndexedIndirectCount(
                                    d.IndirectArgsSlice.Buffer.Get(), d.IndirectArgsSlice.Offset,
                                    d.IndirectCountsSlice.Buffer.Get(), d.IndirectCountsSlice.Offset,
                                    d.SolidDrawCap);
                            } else {
                                emitFallback(d.IndirectArgsSlice.Offset, d.SolidDrawCap);
                            }
                        }
                        if (d.CutoutDrawCap) {
                            enc.BindGraphicsPipelineState(d.CutoutPso);
                            if (!BindPreparedLuisa(enc, d.CutoutPrepared)) return false;
                            enc.BindVertexBuffers({&d.DrawVbv, 1u});
                            const uint64_t cutoutArgOff = d.IndirectArgsSlice.Offset + uint64_t{d.SolidDrawCap} * sizeof(TerrainArgument);
                            if (d.UseIndirectCount) {
                                enc.DrawIndexedIndirectCount(
                                    d.IndirectArgsSlice.Buffer.Get(), cutoutArgOff,
                                    d.IndirectCountsSlice.Buffer.Get(), d.IndirectCountsSlice.Offset + sizeof(uint32_t),
                                    d.CutoutDrawCap);
                            } else {
                                emitFallback(cutoutArgOff, d.CutoutDrawCap);
                            }
                        }
                        return enc.IsValid();
                    },
                    +[](StaticPassData& d, radray::RDGPrepareContext& c) noexcept {
                        try {
                            using radray::gpu::VertexFormat;
                            using radray::gpu::VertexStepMode;
                            LuisaGraphicsKey key{};
                            key.Primitive.Cull = radray::gpu::CullMode::None;
                            key.DepthStencil = radray::gpu::DepthStencilState{
                                .Format = TextureFormat::D32_FLOAT,
                                .DepthCompare = radray::gpu::CompareFunction::GreaterEqual};
                            key.DepthStencil->DepthTestEnable = true;
                            key.DepthStencil->DepthWriteEnable = true;
                            key.VertexLayouts.push_back({0u, sizeof(shaders::TitanVsmDrawInstance), VertexStepMode::Instance});
                            key.VertexAttributes.push_back({0u, 0u, "ATTR", 0u, VertexFormat::SINT32X3, 0u});
                            key.VertexAttributes.push_back({0u, 12u, "ATTR", 1u, VertexFormat::UINT32X4, 1u});
                            key.VertexAttributes.push_back({0u, 32u, "ATTR", 2u, VertexFormat::SINT32X2, 2u});

                            d.IndexView = FrameIndexView(c.ResolveBuffer(d.StaticIndices));
                            d.DrawVbv = {0u, FrameVertexView(c.ResolveBuffer(d.Draws))};
                            d.IndirectArgsSlice = c.ResolveBuffer(d.IndirectArgs);
                            if (d.UseIndirectCount) d.IndirectCountsSlice = c.ResolveBuffer(d.IndirectCounts);

                            if (d.SolidDrawCap) {
                                d.SolidPso = d.SolidProgram.Graphics(key);
                                if (!d.SolidPso) return false;
                                auto* heapSet = d.Scene->PrepareBindlessHeap(c, d.SolidProgram.Object()->BindlessBufferLayout());
                                if (!heapSet) return false;
                                const LuisaBindlessInput pages{
                                    .SlotTable = d.Scene->BindlessSlotTable(),
                                    .BufferMetadata = d.Scene->BindlessBufferMeta(),
                                    .SlotCount = d.Scene->TerrainPageCount(),
                                    .BufferHeapSet = heapSet};
                                if (!PrepareLuisaBinding(c, BindLuisaArgs(d.SolidProgram, d.Params, pages), d.SolidGlobals, 0u, d.SolidPrepared)) {
                                    return false;
                                }
                            }
                            if (d.CutoutDrawCap && d.CutoutAtlasRaw) {
                                d.CutoutPso = d.CutoutProgram.Graphics(key);
                                if (!d.CutoutPso) return false;
                                auto* heapSet = d.Scene->PrepareBindlessHeap(c, d.CutoutProgram.Object()->BindlessBufferLayout());
                                if (!heapSet) return false;
                                const LuisaBindlessInput pages{
                                    .SlotTable = d.Scene->BindlessSlotTable(),
                                    .BufferMetadata = d.Scene->BindlessBufferMeta(),
                                    .SlotCount = d.Scene->TerrainPageCount(),
                                    .BufferHeapSet = heapSet};
                                const shaders::TitanVisCutoutPixelParams cutoutPx{
                                    {1.0f / float(d.CutoutAtlasRaw->Desc.Width),
                                     1.0f / float(d.CutoutAtlasRaw->Desc.Height)},
                                    0.5f,
                                    0u};
                                const LuisaTextureInput atlasIn{
                                    .Texture = d.CutoutAtlas,
                                    .View = {.Dim = TextureDimension::Dim2D,
                                             .Range = ClampedMipRange(d.CutoutAtlasFormat, *d.CutoutAtlasRaw, d.CutoutSampling),
                                             .Usage = TextureViewUsage::Resource},
                                    .MaxAnisotropy = std::max(1u, d.CutoutSampling.max_anisotropy)};
                                if (!PrepareLuisaBinding(c, BindLuisaArgs(d.CutoutProgram, d.Params, pages, cutoutPx, atlasIn), d.CutoutGlobals, 0u, d.CutoutPrepared)) {
                                    return false;
                                }
                            }
                            return true;
                        } catch (...) {
                            AbortUnexpectedException("TitanVsmStatic::Prepare");
                        }
                    });
                pass.SetRenderArea({0, 0, _staticAtlasDim, _staticAtlasDim});
                pass.SetDepthStencil(
                    staticAtlas,
                    radray::gpu::TextureSyncState::DepthStencilWrite(),
                    radray::gpu::LoadAction::Load,
                    radray::gpu::StoreAction::Store,
                    radray::gpu::LoadAction::DontCare,
                    radray::gpu::StoreAction::Discard,
                    {0.0f, 0u});
                ++emittedBatchIdx;
            }
        }
    }

    // 5. Titan.VsmDynamic (allocated only when matching rigid batches exist)
    radray::RDGTextureHandle dynamicAtlas{};
    if (!hasRigidSupport) {
        dynamicAtlas = MakeEmptyDepthPlaceholder(graph.Graph);
    } else {
        struct DynEntry {
            TitanVsmRigidInput Input{};
            radray::RDGBufferHandle MeshPage{};
            radray::RDGTextureHandle Albedo{};
            radray::RDGBufferHandle DynPairs{};
            radray::RDGBufferHandle DynIndirectArgs{};
            shaders::TitanVsmDynamicBatchParams BatchParams{};
            uint32_t VariantSlot{0u};
        };
        struct PreparedDynEntry {
            radray::gpu::GraphicsPipelineState* Pso{};
            LuisaPreparedBinding Prepared{};
            std::array<radray::gpu::VertexBufferBinding, 1> VertexStreams{};
            radray::RDGBufferSlice IndirectSlice{};
        };

        uint32_t maxInstancesPerDynSubBatch = std::min(kMaxDynInstancesPerSubBatch, maxRigidPerDispatch);
        if (caps.MaxStorageBufferRange > 0u) {
            const uint64_t maxPairBytes =
                caps.MaxStorageBufferRange > 512u ? (caps.MaxStorageBufferRange - 512u) : caps.MaxStorageBufferRange;
            const uint64_t maxPairsByStorage = maxPairBytes / sizeof(shaders::TitanVsmUint4);
            const uint64_t maxInstByPairs = std::max<uint64_t>(1u, maxPairsByStorage / shaders::kTitanVsmMaxDynamicPages);
            maxInstancesPerDynSubBatch = static_cast<uint32_t>(
                std::min<uint64_t>(maxInstancesPerDynSubBatch, maxInstByPairs));
        }

        std::pmr::vector<DynEntry> entries(&scratch);
        std::array<uint32_t, 3> variantCounts{};
        for (const auto& rigid : rigids) {
            if (!rigid.Mesh || !rigid.InstanceCount || !rigid.IndexCount || (rigid.Cutout && !rigid.Albedo)) continue;
            const uint32_t validInstances = static_cast<uint32_t>(
                std::min<uint64_t>(rigid.InstanceCount, rigid.InstanceBytes / sizeof(luciora_rigid_instance_desc)));
            if (validInstances == 0u) continue;
            const auto meshPage = graph.Graph.ImportPersistentOwned(radray::IntrusivePtr<radray::GpuBuffer>(rigid.Mesh));
            const auto albedoHandle = rigid.Cutout ? graph.Imports.Import(rigid.Albedo) : radray::RDGTextureHandle{};

            for (uint32_t subStart = 0u; subStart < validInstances; subStart += maxInstancesPerDynSubBatch) {
                const uint32_t subCount = std::min(maxInstancesPerDynSubBatch, validInstances - subStart);
                TitanVsmRigidInput subInput = rigid;
                subInput.InstanceOffset = rigid.InstanceOffset + uint64_t{subStart} * sizeof(luciora_rigid_instance_desc);
                subInput.InstanceBytes = uint64_t{subCount} * sizeof(luciora_rigid_instance_desc);
                subInput.InstanceCount = subCount;

                // Each instance can intersect at most kTitanVsmMaxDynamicPages (256) active dynamic pages,
                // so sizing maxPairs = subCount * 256 guarantees zero truncation while the dynamic pool has room.
                const uint32_t maxPairs = std::min(
                    subCount * shaders::kTitanVsmMaxDynamicPages,
                    kMaxDynPairsPerBatch);
                const auto dynPairs = graph.Graph.CreateBuffer({.Size = uint64_t{maxPairs} * sizeof(shaders::TitanVsmUint4),
                                                                .Usage = BufferUse::Resource | BufferUse::UnorderedAccess});
                const auto dynIndirect = graph.Graph.CreateBuffer({.Size = uint64_t{kIndirectWordsPerDraw} * sizeof(uint32_t),
                                                                   .Usage = BufferUse::Resource | BufferUse::UnorderedAccess | BufferUse::Indirect | BufferUse::CopyDestination});
                const std::array<uint32_t, kIndirectWordsPerDraw> initArgs{subInput.IndexCount, 0u, 0u, 0u, 0u};
                UploadValue(graph.Graph, dynIndirect, initArgs);

                const shaders::TitanVsmDynamicBatchParams bp{
                    subCount, maxPairs, subInput.IndexCount, subInput.AlphaCutoff};
                if (!AddLuisaComputePass(
                        graph.Graph,
                        "Titan.VsmCullDynamic",
                        BindLuisaArgs(
                            _cullDynamicProgram,
                            params,
                            bp,
                            LuisaBufferInput{.Buffer = graph.Instances, .Offset = subInput.InstanceOffset, .Size = subInput.InstanceBytes},
                            LuisaBufferInput{.Buffer = activeDynamicPages},
                            LuisaBufferInput{.Buffer = statsBuf},
                            LuisaBufferInput{.Buffer = dynPairs},
                            LuisaBufferInput{.Buffer = dynIndirect}),
                        subCount, 1u, 1u)) {
                    RADRAY_ERR_LOG("Failed building Titan.VsmCullDynamic pass");
                    return false;
                }

                const shaders::TitanVsmClampParams clampDyn{1u, maxPairs, 1u, maxPairs};
                if (!AddLuisaComputePass(
                        graph.Graph,
                        "Titan.VsmClampDynArgs",
                        BindLuisaArgs(_clampUintProgram, clampDyn, LuisaBufferInput{.Buffer = dynIndirect}),
                        1u, 1u, 1u)) {
                    RADRAY_ERR_LOG("Failed building Titan.VsmClampDynArgs pass");
                    return false;
                }

                DynEntry e{};
                e.Input = subInput;
                e.MeshPage = meshPage;
                e.Albedo = albedoHandle;
                e.DynPairs = dynPairs;
                e.DynIndirectArgs = dynIndirect;
                e.BatchParams = bp;
                const size_t varIdx = subInput.Cutout ? (subInput.LinearFilter ? 2u : 1u) : 0u;
                e.VariantSlot = variantCounts[varIdx]++;
                entries.push_back(e);
            }
        }

        if (entries.empty()) {
            dynamicAtlas = MakeEmptyDepthPlaceholder(graph.Graph);
        } else {
            dynamicAtlas = graph.Graph.CreateTexture({.Dim = TextureDimension::Dim2D,
                                                      .Width = shaders::kTitanVsmDynAtlasDim,
                                                      .Height = shaders::kTitanVsmDynAtlasDim,
                                                      .DepthOrArraySize = 1u,
                                                      .MipLevels = 1u,
                                                      .SampleCount = 1u,
                                                      .Format = TextureFormat::D32_FLOAT,
                                                      .Usage = TextureUse::DepthStencilWrite | TextureUse::Resource});
            graph.Graph.AddClearDepthStencil(dynamicAtlas, {0.0f, 0u}, true, false);

            auto copied = FrameArray<DynEntry>(memory, entries.size());
            std::copy(entries.begin(), entries.end(), copied.begin());
            auto prepared = FrameArray<PreparedDynEntry>(memory, entries.size());

            struct DynPassData {
                std::span<const DynEntry> Entries;
                std::span<PreparedDynEntry> Prepared;
                LuisaRasterProgram<shaders::TitanVsmDynamicSolidSignature> SolidProg;
                LuisaRasterProgram<shaders::TitanVsmDynamicCutoutSignature> CutoutNearestProg;
                LuisaRasterProgram<shaders::TitanVsmDynamicCutoutSignature> CutoutLinearProg;
                std::array<LuisaGlobalAllocation, 3> Globals;
                radray::RDGBufferHandle Instances;
                radray::RDGBufferHandle Indices;
                shaders::TitanVsmParams Params;
                radray::gpu::IndexBufferView IndexView{};
            };

            const std::array<LuisaGlobalAllocation, 3> globals{
                variantCounts[0] ? AllocateLuisaGlobalBuffer(graph.Graph, *_dynamicSolidProgram.Object(), variantCounts[0]) : LuisaGlobalAllocation{},
                variantCounts[1] ? AllocateLuisaGlobalBuffer(graph.Graph, *_dynamicCutoutNearestProgram.Object(), variantCounts[1]) : LuisaGlobalAllocation{},
                variantCounts[2] ? AllocateLuisaGlobalBuffer(graph.Graph, *_dynamicCutoutLinearProgram.Object(), variantCounts[2]) : LuisaGlobalAllocation{}};

            auto pass = graph.Graph.AddRasterPass(
                "Titan.VsmDynamic",
                DynPassData{copied, prepared, _dynamicSolidProgram, _dynamicCutoutNearestProgram, _dynamicCutoutLinearProgram,
                            globals, graph.Instances, frame.Scene->Indices(), params},
                +[](radray::RDGRasterPassBuilder& builder, DynPassData& d) {
                    using radray::gpu::BufferSyncState;
                    using radray::gpu::PipelineStage;
                    const auto vsPs = PipelineStage::VertexShader | PipelineStage::PixelShader;
                    for (const auto& g : d.Globals) {
                        if (g.IsValid()) builder.ReadBuffer(g.Buffer, BufferSyncState::ShaderRead(vsPs));
                    }
                    builder.ReadBuffer(d.Instances, BufferSyncState::ShaderRead(vsPs));
                    builder.ReadBuffer(d.Indices, BufferSyncState::Index());
                    for (const auto& e : d.Entries) {
                        builder.ReadBuffer(e.MeshPage, BufferSyncState::Vertex());
                        builder.ReadBuffer(e.DynPairs, BufferSyncState::ShaderRead(vsPs));
                        builder.ReadBuffer(e.DynIndirectArgs, BufferSyncState::Indirect());
                        if (e.Input.Cutout) {
                            builder.ReadTexture(e.Albedo, radray::gpu::SubresourceRange::AllSub(), radray::gpu::TextureSyncState::ShaderRead(vsPs));
                        }
                    }
                },
                +[](const DynPassData& d, radray::RDGRasterPassContext& c) noexcept {
                    auto& enc = c.GetEncoder();
                    enc.SetViewport({0.0f, 0.0f, float(shaders::kTitanVsmDynAtlasDim), float(shaders::kTitanVsmDynAtlasDim), 0.0f, 1.0f});
                    enc.SetScissor({0, 0, shaders::kTitanVsmDynAtlasDim, shaders::kTitanVsmDynAtlasDim});
                    enc.BindIndexBuffer(d.IndexView);
                    for (const auto& p : d.Prepared) {
                        enc.BindGraphicsPipelineState(p.Pso);
                        if (!BindPreparedLuisa(enc, p.Prepared)) return false;
                        enc.BindVertexBuffers(p.VertexStreams);
                        enc.DrawIndexedIndirect(p.IndirectSlice.Buffer.Get(), p.IndirectSlice.Offset, 1u);
                    }
                    return enc.IsValid();
                },
                +[](DynPassData& d, radray::RDGPrepareContext& c) noexcept {
                    try {
                        using radray::gpu::VertexFormat;
                        using radray::gpu::VertexStepMode;
                        LuisaGraphicsKey solidKey{};
                        solidKey.Primitive.Cull = radray::gpu::CullMode::None;
                        solidKey.DepthStencil = radray::gpu::DepthStencilState{
                            .Format = TextureFormat::D32_FLOAT,
                            .DepthCompare = radray::gpu::CompareFunction::GreaterEqual};
                        solidKey.DepthStencil->DepthTestEnable = true;
                        solidKey.DepthStencil->DepthWriteEnable = true;
                        solidKey.VertexLayouts.push_back({0u, StaticGeometryRegistry::kModelVertexStride, VertexStepMode::Vertex});
                        solidKey.VertexAttributes.push_back({0u, 0u, "ATTR", 0u, VertexFormat::FLOAT32X3, 0u});

                        LuisaGraphicsKey cutoutKey = solidKey;
                        cutoutKey.VertexAttributes.push_back({0u, 12u, "ATTR", 4u, VertexFormat::FLOAT32X2, 4u});

                        auto* solidPso = d.Globals[0].IsValid() ? d.SolidProg.Graphics(solidKey) : nullptr;
                        auto* cutNearPso = d.Globals[1].IsValid() ? d.CutoutNearestProg.Graphics(cutoutKey) : nullptr;
                        auto* cutLinPso = d.Globals[2].IsValid() ? d.CutoutLinearProg.Graphics(cutoutKey) : nullptr;
                        if ((d.Globals[0].IsValid() && !solidPso) ||
                            (d.Globals[1].IsValid() && !cutNearPso) ||
                            (d.Globals[2].IsValid() && !cutLinPso)) {
                            return false;
                        }
                        d.IndexView = FrameIndexView(c.ResolveBuffer(d.Indices));
                        for (size_t i = 0u; i < d.Entries.size(); ++i) {
                            const auto& e = d.Entries[i];
                            auto& outP = d.Prepared[i];
                            outP = {};
                            auto meshSlice = c.ResolveBuffer(e.MeshPage);
                            meshSlice.Offset += e.Input.MeshOffset;
                            meshSlice.Size = e.Input.MeshBytes;
                            outP.VertexStreams[0] = {0u, FrameVertexView(meshSlice)};
                            outP.IndirectSlice = c.ResolveBuffer(e.DynIndirectArgs);

                            const LuisaBufferInput instIn{.Buffer = d.Instances, .Offset = e.Input.InstanceOffset, .Size = e.Input.InstanceBytes};
                            const LuisaBufferInput pairIn{.Buffer = e.DynPairs};
                            if (!e.Input.Cutout) {
                                outP.Pso = solidPso;
                                if (!PrepareLuisaBinding(c, BindLuisaArgs(d.SolidProg, d.Params, e.BatchParams, instIn, pairIn),
                                                         d.Globals[0], e.VariantSlot, outP.Prepared)) {
                                    return false;
                                }
                            } else {
                                const size_t varIdx = e.Input.LinearFilter ? 2u : 1u;
                                outP.Pso = e.Input.LinearFilter ? cutLinPso : cutNearPso;
                                auto& prog = e.Input.LinearFilter ? d.CutoutLinearProg : d.CutoutNearestProg;
                                auto* albedoView = GetSamplingView(c, *e.Input.Albedo, e.Albedo, e.Input.AlbedoSampling);
                                if (!albedoView) return false;
                                const LuisaTextureInput albedoIn{
                                    .Texture = e.Albedo,
                                    .MaxAnisotropy = std::max(1u, e.Input.AlbedoSampling.max_anisotropy),
                                    .ExplicitReadView = albedoView};
                                if (!PrepareLuisaBinding(c, BindLuisaArgs(prog, d.Params, e.BatchParams, instIn, pairIn, e.BatchParams, albedoIn),
                                                         d.Globals[varIdx], e.VariantSlot, outP.Prepared)) {
                                    return false;
                                }
                            }
                        }
                        return true;
                    } catch (...) {
                        AbortUnexpectedException("TitanVsmDynamic::Prepare");
                    }
                });
            pass.SetRenderArea({0, 0, shaders::kTitanVsmDynAtlasDim, shaders::kTitanVsmDynAtlasDim});
            pass.SetDepthStencil(
                dynamicAtlas,
                radray::gpu::TextureSyncState::DepthStencilWrite(),
                radray::gpu::LoadAction::Load,
                radray::gpu::StoreAction::Store,
                radray::gpu::LoadAction::DontCare,
                radray::gpu::StoreAction::Discard,
                {0.0f, 0u});
        }
    }

    graph.Graph.MarkOutput(staticAtlas);
    graph.Graph.MarkOutput(pageTable);
    graph.Graph.MarkOutput(pageMeta);
    graph.Graph.MarkOutput(physMeta);

    _pending.Valid = true;
    _pending.InvalidateOnCommit = false;
    _pending.UploadedQuadIndices = uploadedQuadIndices;
    _pending.HasStatic360 = hasStatic360;
    _pending.FullInvalidate = fullInvalidate;
    _pending.StaticClustersValid = hasStatic360;
    _pending.StaticRebuilt = staticRebuilt;
    _pending.StaticCacheHit = staticCacheHit;
    _pending.StaticExtendedColor = extendedColor;
    _pending.Cursor = sceneCursor;
    _pending.DimensionFlags = dimFlags;
    _pending.ReplayedDirtyBoxCount = params.DirtyBoxCount;
    std::copy_n(anchorBlock, 3u, _pending.AnchorBlock);
    std::copy_n(quantLightDir, 3u, _pending.QuantLightDir);
    _pending.ZSnapStep = zSnapStep;
    _pending.CascadeCount = cascadeCount;
    _pending.NextFrameIndex = _frameIndex + 1u;
    _pending.CutoutState = currentCutoutState;
    _pending.StaticCursor = sceneCursor;
    _pending.StaticClusterBufferPtr = totalClusters > 0u ? _staticClusterBuffer.Get() : nullptr;
    std::copy_n(staticMinBlock, 3u, _pending.StaticMinBlock);
    std::copy_n(staticMaxBlock, 3u, _pending.StaticMaxBlock);
    _pending.StaticSolidCount = solidCount;
    _pending.StaticTotalCount = totalClusters;

    _lastStatsBuffer = statsBuf;
    out.StaticAtlas = staticAtlas;
    out.DynamicAtlas = dynamicAtlas;
    out.PageTable = pageTable;
    out.DirtyPageBitset = dirtyPageBitset;
    out.CascadeParamsBuffer = paramsBuf;
    out.StatsBuffer = statsBuf;
    out.Params = params;
    std::copy_n(lightDir, 3u, out.ActiveLightDir);
    out.TrackingSun = trackingSun;
    out.TrackingMoon = trackingMoon;
    out.HasStatic360 = hasStatic360;
    out.Active = true;
    failGuard.Ok = true;
    return true;
}

bool TitanVsm::ResolveScreenShadows(
    WorldGraph& graph,
    const CompiledWorldFrame& frame,
    const TitanVsmOutputs& vsmOut,
    radray::RDGTextureHandle gbufferB,
    radray::RDGTextureHandle gbufferC,
    radray::RDGTextureHandle mainDepth,
    radray::RDGTextureHandle tileMask,
    uint32_t width,
    uint32_t height,
    const TitanShadowResolveSettings& settings,
    radray::RDGTextureHandle& outDirectShadowMask,
    const TitanHeightmapOutputs& hmapOut) {
    outDirectShadowMask = {};
    const bool hasHmap = settings.EnableHorizonShadows && hmapOut.Active && hmapOut.Clipmap.IsValid();
    if (!frame.Scene || !gbufferB.IsValid() || !gbufferC.IsValid() ||
        !mainDepth.IsValid() || !tileMask.IsValid() ||
        width == 0u || height == 0u) {
        return false;
    }

    shaders::TitanVsmParams effectiveVsmParams{};
    float activeLightDir[3]{};
    radray::RDGBufferHandle pageTable{};
    radray::RDGTextureHandle staticAtlas{};
    radray::RDGTextureHandle dynamicAtlas{};
    bool enableVsm = false;

    if (vsmOut.Active) {
        if (!vsmOut.StaticAtlas.IsValid() || !vsmOut.DynamicAtlas.IsValid() ||
            !vsmOut.PageTable.IsValid() ||
            width != vsmOut.Params.ScreenWidth || height != vsmOut.Params.ScreenHeight) {
            return false;
        }
        effectiveVsmParams = vsmOut.Params;
        std::copy_n(vsmOut.ActiveLightDir, 3u, activeLightDir);
        pageTable = vsmOut.PageTable;
        staticAtlas = vsmOut.StaticAtlas;
        dynamicAtlas = vsmOut.DynamicAtlas;
        enableVsm = settings.EnableVsm;
    } else if (hasHmap || settings.EnableContactShadows) {
        if (!frame.Scene->HasEnvironment()) {
            return true;
        }
        bool trackingSun = false;
        bool trackingMoon = false;
        if (!SelectActiveLightDirection(frame.Scene->Environment(), activeLightDir, trackingSun, trackingMoon)) {
            return true;
        }
        const auto& view = frame.Scene->View();
        (void)InvertMatrix4x4(view.projection, effectiveVsmParams.InvProj);
        std::copy_n(view.inv_view_rotation, 16u, effectiveVsmParams.InvViewRot);
        effectiveVsmParams.LightForward[0] = -activeLightDir[0];
        effectiveVsmParams.LightForward[1] = -activeLightDir[1];
        effectiveVsmParams.LightForward[2] = -activeLightDir[2];
        effectiveVsmParams.ScreenWidth = width;
        effectiveVsmParams.ScreenHeight = height;
        effectiveVsmParams.Active = 1u;
        const uint32_t zeroWord = 0u;
        pageTable = graph.Graph.CreateDynamicBuffer(
            {.MaxSize = sizeof(zeroWord),
             .Usage = radray::gpu::BufferUse::Resource,
             .Alignment = sizeof(uint32_t),
             .Residency = ResolveDynamicBufferResidency()},
            radray::RDGUploadSource::Generated(
                sizeof(zeroWord), zeroWord,
                +[](const uint32_t& val, radray::RDGUploadWriteContext& ctx) noexcept {
                    if (ctx.Bytes.size() != sizeof(val)) return false;
                    std::memcpy(ctx.Bytes.data(), &val, sizeof(val));
                    return true;
                }));
        staticAtlas = MakeEmptyDepthPlaceholder(graph.Graph);
        dynamicAtlas = MakeEmptyDepthPlaceholder(graph.Graph);
        enableVsm = false;
    } else {
        return false;
    }

    if (!_shadowResolveProgram) {
        _shadowResolveProgram = graph.Luisa.Acquire(shaders::TitanShadowResolveShaderDesc());
        if (!_shadowResolveProgram) {
            RADRAY_ERR_LOG("Failed acquiring TitanShadowResolve shader");
            return false;
        }
    }

    using radray::gpu::TextureAspect;
    using radray::gpu::TextureDimension;
    using radray::gpu::TextureFormat;
    using radray::gpu::TextureUse;
    using radray::gpu::TextureViewUsage;

    const auto maskUsage = settings.AllowReadback
                               ? (TextureUse::Resource | TextureUse::UnorderedAccess | TextureUse::CopySource)
                               : (TextureUse::Resource | TextureUse::UnorderedAccess);
    const auto shadowMask = graph.Graph.CreateTexture({.Dim = TextureDimension::Dim2D,
                                                       .Width = width,
                                                       .Height = height,
                                                       .DepthOrArraySize = 1u,
                                                       .MipLevels = 1u,
                                                       .SampleCount = 1u,
                                                       .Format = TextureFormat::RG8_UNORM,
                                                       .Usage = maskUsage});

    const auto& view = frame.Scene->View();
    shaders::TitanShadowResolveParams resolveParams{};
    std::copy_n(view.projection, 16u, resolveParams.Proj);
    const auto& vr = view.view_rotation;
    resolveParams.LightDirCam[0] = vr[0] * activeLightDir[0] + vr[4] * activeLightDir[1] + vr[8] * activeLightDir[2];
    resolveParams.LightDirCam[1] = vr[1] * activeLightDir[0] + vr[5] * activeLightDir[1] + vr[9] * activeLightDir[2];
    resolveParams.LightDirCam[2] = vr[2] * activeLightDir[0] + vr[6] * activeLightDir[1] + vr[10] * activeLightDir[2];
    (void)Normalize3(resolveParams.LightDirCam);
    resolveParams.EnableVsm = enableVsm ? 1u : 0u;
    resolveParams.EnablePcss = settings.EnablePcss ? 1u : 0u;
    resolveParams.EnableContactShadows = settings.EnableContactShadows ? 1u : 0u;
    resolveParams.EnableHorizonShadows = hasHmap ? 1u : 0u;
    if (vsmOut.Active) {
        const uint32_t outer = std::clamp(effectiveVsmParams.CascadeCount, 1u, shaders::kTitanVsmMaxCascades) - 1u;
        resolveParams.VsmOuterRadius = effectiveVsmParams.CascadeBounds[outer * 4u + 2u];
    }

    radray::RDGTextureHandle hmapTex{};
    if (hasHmap) {
        hmapTex = hmapOut.Clipmap;
        std::copy_n(hmapOut.OriginCell, 4u, resolveParams.HmapOriginCell);
        std::copy_n(hmapOut.AnchorBlock, 4u, resolveParams.HmapAnchorBlock);
        std::copy_n(hmapOut.CameraRel, 4u, resolveParams.HmapCameraRel);
    } else {
        hmapTex = MakeEmptyHeightClipmapPlaceholder(graph.Graph);
    }
    resolveParams.HmapAnchorBlock[3] = (vsmOut.Active && vsmOut.HasStatic360) ? 1 : 0;

    const radray::RDGTextureViewDescriptor depthSrv{
        .Dim = TextureDimension::Dim2D,
        .Range = {.BaseArrayLayer = 0u, .ArrayLayerCount = 1u, .BaseMipLevel = 0u, .MipLevelCount = 1u, .Aspects = TextureAspect::Depth},
        .Usage = TextureViewUsage::Resource};
    if (!AddLuisaComputePass(
            graph.Graph,
            "Titan.ShadowResolve",
            BindLuisaArgs(
                _shadowResolveProgram,
                effectiveVsmParams,
                resolveParams,
                LuisaTextureInput{.Texture = gbufferB},
                LuisaTextureInput{.Texture = gbufferC},
                LuisaTextureInput{.Texture = mainDepth, .View = depthSrv},
                LuisaTextureInput{.Texture = tileMask},
                LuisaBufferInput{.Buffer = pageTable},
                LuisaTextureInput{.Texture = staticAtlas, .View = depthSrv},
                LuisaTextureInput{.Texture = dynamicAtlas, .View = depthSrv},
                LuisaTextureInput{.Texture = hmapTex},
                LuisaTextureInput{.Texture = shadowMask}),
            width, height, 1u)) {
        RADRAY_ERR_LOG("Failed building Titan.ShadowResolve pass");
        return false;
    }

    outDirectShadowMask = shadowMask;
    return true;
}

}  // namespace luciora
