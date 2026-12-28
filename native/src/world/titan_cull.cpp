#include "world/titan_cull.h"

#include "core/visible_scene.h"
#include "pipeline/luisa_pass.h"
#include "world/world_renderer.h"

#include <radray/logger.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>

namespace luciora {
namespace {
constexpr uint32_t kIndirectWordsPerDraw = 5u;
constexpr uint32_t kCountBufferWords = 4u;
static_assert(sizeof(TerrainArgument) == kIndirectWordsPerDraw * sizeof(uint32_t));
static_assert(sizeof(radray::gpu::DrawIndexedIndirectArguments) == kIndirectWordsPerDraw * sizeof(uint32_t));
}  // namespace

void TitanCull::Reset() noexcept {
    _cullP1Program = {};
    _hiZMip0Program = {};
    _hiZMipProgram = {};
}

bool TitanCull::EnsurePrograms(LuisaShaderRuntime& luisa) {
    if (!_cullP1Program) _cullP1Program = luisa.Acquire(shaders::TitanClusterCullP1ShaderDesc());
    if (!_hiZMip0Program) _hiZMip0Program = luisa.Acquire(shaders::TitanHiZMip0ShaderDesc());
    if (!_hiZMipProgram) _hiZMipProgram = luisa.Acquire(shaders::TitanHiZMipShaderDesc());
    return bool(_cullP1Program) && bool(_hiZMip0Program) && bool(_hiZMipProgram);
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
    if (totalCandidates64 > std::numeric_limits<uint32_t>::max()) {
        RADRAY_ERR_LOG("TitanCull candidate count overflow: solid={} cutout={}", solidCandidateCount, cutoutCandidateCount);
        return false;
    }
    const uint32_t totalCandidates = static_cast<uint32_t>(totalCandidates64);
    if (totalCandidates == 0u || width == 0u || height == 0u) return true;
    if (!EnsurePrograms(graph.Luisa)) {
        RADRAY_ERR_LOG("Failed acquiring TitanCull Luisa programs");
        return false;
    }

    using radray::gpu::BufferUse;
    const auto& caps = graph.Luisa.Caps();
    const bool useIndirectCount = !forceIndirectFallback &&
                                  caps.IndirectDrawCount &&
                                  solidCandidateCount <= caps.MaxDrawIndirectCount &&
                                  cutoutCandidateCount <= caps.MaxDrawIndirectCount;
    const auto extraUse = allowReadback ? BufferUse::CopySource : BufferUse::UNKNOWN;

    const auto outClusters = graph.Graph.CreateBuffer({
        .Size = uint64_t{totalCandidates} * sizeof(shaders::TitanClusterInstanceData),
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

    const std::array<uint32_t, kCountBufferWords> zeroCounts{};
    graph.Graph.UploadBuffer(
        outCounts,
        0u,
        radray::RDGUploadSource::Generated(
            sizeof(zeroCounts),
            zeroCounts,
            +[](const std::array<uint32_t, kCountBufferWords>& val, radray::RDGUploadWriteContext& ctx) noexcept {
                if (ctx.Bytes.size() != sizeof(val)) return false;
                std::memcpy(ctx.Bytes.data(), val.data(), sizeof(val));
                return true;
            }));
    if (!useIndirectCount) {
        graph.Graph.UploadBuffer(
            outIndirect,
            0u,
            radray::RDGUploadSource::Generated(
                indirectBytes,
                uint8_t{0},
                +[](const uint8_t&, radray::RDGUploadWriteContext& ctx) noexcept {
                    std::fill(ctx.Bytes.begin(), ctx.Bytes.end(), radray::byte{0});
                    return true;
                }));
    }

    const auto& view = scene.View();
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
    params.Flags = cullFlags;

    const auto pagesSpan = scene.TerrainPageHandles();
    const LuisaBindlessInput pagesInput{
        .SlotTable = scene.BindlessSlotTable(),
        .BufferMetadata = scene.BindlessBufferMeta(),
        .SlotCount = scene.TerrainPageCount(),
        .Buffers = pagesSpan};

    if (!AddLuisaComputePass(
            graph.Graph,
            "Titan.CullP1",
            BindLuisaArgs(
                _cullP1Program,
                params,
                pagesInput,
                LuisaBufferInput{.Buffer = candidateClusters},
                LuisaBufferInput{.Buffer = outClusters},
                LuisaBufferInput{.Buffer = outIndirect},
                LuisaBufferInput{.Buffer = outCounts}),
            totalCandidates, 1u, 1u)) {
        RADRAY_ERR_LOG("Failed building Titan.CullP1 pass");
        return false;
    }

    out.SurvivingClusters = outClusters;
    out.IndirectArgs = outIndirect;
    out.IndirectCounts = outCounts;
    out.UseIndirectCount = useIndirectCount;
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

    using radray::gpu::TextureAspect;
    using radray::gpu::TextureDimension;
    using radray::gpu::TextureFormat;
    using radray::gpu::TextureUse;
    using radray::gpu::TextureViewUsage;

    const uint32_t mipLevels = ComputeHiZMipLevels(width, height);
    auto usage = TextureUse::Resource | TextureUse::UnorderedAccess;
    if (allowReadback) {
        usage = usage | TextureUse::CopySource;
    }
    const auto hiZ = graph.Graph.CreateTexture({.Dim = TextureDimension::Dim2D,
                                                .Width = width,
                                                .Height = height,
                                                .DepthOrArraySize = 1u,
                                                .MipLevels = mipLevels,
                                                .SampleCount = 1u,
                                                .Format = TextureFormat::R32_FLOAT,
                                                .Usage = usage});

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
            "Titan.HiZMip0",
            BindLuisaArgs(
                _hiZMip0Program,
                mip0Params,
                LuisaTextureInput{.Texture = mainDepth, .View = depthSrv},
                LuisaTextureInput{.Texture = hiZ, .View = mip0Uav}),
            width, height, 1u)) {
        RADRAY_ERR_LOG("Failed building Titan.HiZMip0 pass");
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
                "Titan.HiZMip",
                BindLuisaArgs(
                    _hiZMipProgram,
                    mipParams,
                    LuisaTextureInput{.Texture = hiZ, .View = srcSrv},
                    LuisaTextureInput{.Texture = hiZ, .View = dstUav}),
                dstW, dstH, 1u)) {
            RADRAY_ERR_LOG("Failed building Titan.HiZMip pass (mip {})", mip);
            return false;
        }
        srcW = dstW;
        srcH = dstH;
    }

    outHiZ = hiZ;
    return true;
}

}  // namespace luciora
