#include "world/titan_post_process.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

#include <radray/logger.h>

#include "graph/frame_upload.h"
#include "pipeline/luisa_pass.h"

namespace luciora {
namespace {
constexpr uint32_t kHistogramBins = 256u;
constexpr uint32_t kHistogramBytes = kHistogramBins * sizeof(uint32_t);
constexpr uint32_t kBloomLevels = 5u;
constexpr float kMinLogLum = -8.0f;
constexpr float kMaxLogLum = 12.0f;
constexpr float kLogLumRange = kMaxLogLum - kMinLogLum;
}  // namespace

void TitanPostProcess::Reset() noexcept {
    _exposureState = {};
    _hasHistory = false;
    _lastFrameTime = {};
    _pending = {};
}

void TitanPostProcess::InvalidateHistory() noexcept {
    _hasHistory = false;
    _lastFrameTime = {};
    _pending = {};
}

void TitanPostProcess::CommitState() noexcept {
    if (!_pending.Valid) return;
    _hasHistory = true;
    _lastFrameTime = _pending.FrameTime;
    _pending = {};
}

void TitanPostProcess::RollbackState() noexcept {
    InvalidateHistory();
}

bool TitanPostProcess::HasHistory() const noexcept {
    return _hasHistory;
}

bool TitanPostProcess::EnsurePrograms(LuisaShaderRuntime& luisa) {
    if (!_histogramProgram) _histogramProgram = luisa.Acquire(shaders::TitanLuminanceHistogramShaderDesc());
    if (!_adaptProgram) _adaptProgram = luisa.Acquire(shaders::TitanAdaptExposureShaderDesc());
    if (!_bloomDownProgram) _bloomDownProgram = luisa.Acquire(shaders::TitanBloomDownsampleShaderDesc());
    if (!_bloomUpProgram) _bloomUpProgram = luisa.Acquire(shaders::TitanBloomUpsampleShaderDesc());
    if (!_displayResolveProgram) _displayResolveProgram = luisa.Acquire(shaders::TitanDisplayResolveShaderDesc());
    return bool(_histogramProgram) && bool(_adaptProgram) && bool(_bloomDownProgram) &&
           bool(_bloomUpProgram) && bool(_displayResolveProgram);
}

bool TitanPostProcess::EnsureExposureBuffer(radray::gpu::Device& device) {
    if (_exposureState) return true;
    using radray::gpu::BufferUse;
    auto created = radray::GpuBuffer::Create(device, {
                                                         .Size = 16u,
                                                         .Usage = BufferUse::Resource | BufferUse::UnorderedAccess | BufferUse::CopyDestination,
                                                         .Memory = radray::GpuBufferMemory::DeviceLocal,
                                                     });
    if (!created) return false;
    _exposureState = created.Release();
    _hasHistory = false;
    return true;
}

bool TitanPostProcess::Build(
    WorldGraph& graph,
    const TitanPostSettings& settings,
    const TitanPostInputs& inputs) {
    _pending = {};
    if (!EnsurePrograms(graph.Luisa) || !EnsureExposureBuffer(graph.Luisa.Device())) {
        RADRAY_ERR_LOG("Failed initializing Titan post-process shaders or exposure buffer");
        return false;
    }

    const auto now = std::chrono::steady_clock::now();
    float dtSec = 1.0f / 60.0f;
    if (_hasHistory) {
        dtSec = std::clamp(std::chrono::duration<float>(now - _lastFrameTime).count(), 0.0001f, 0.5f);
    }
    const bool resetHistory = inputs.ResetHistory || !_hasHistory;

    const auto histogram = graph.Graph.CreateBuffer({
        .Size = kHistogramBytes,
        .Usage = radray::gpu::BufferUse::Resource | radray::gpu::BufferUse::UnorderedAccess | radray::gpu::BufferUse::CopyDestination,
    });
    graph.Graph.UploadBuffer(
        histogram,
        0u,
        radray::RDGUploadSource::Generated(
            kHistogramBytes,
            uint8_t{0},
            +[](const uint8_t&, radray::RDGUploadWriteContext& ctx) noexcept {
                std::fill(ctx.Bytes.begin(), ctx.Bytes.end(), radray::byte{0});
                return true;
            }));

    const auto exposureState = graph.Graph.ImportPersistentOwned(_exposureState);
    if (resetHistory) {
        const std::array<float, 4> initState{std::exp2(settings.ExposureEv), settings.ExposureEv, -2.5f, settings.ExposureEv};
        graph.Graph.UploadBuffer(
            exposureState,
            0u,
            radray::RDGUploadSource::Generated(
                sizeof(initState),
                initState,
                +[](const std::array<float, 4>& val, radray::RDGUploadWriteContext& ctx) noexcept {
                    if (ctx.Bytes.size() != sizeof(val)) return false;
                    std::memcpy(ctx.Bytes.data(), val.data(), sizeof(val));
                    return true;
                }));
    }

    shaders::TitanHistogramParams histParams{};
    histParams.Width = inputs.Width;
    histParams.Height = inputs.Height;
    histParams.MinLogLum = kMinLogLum;
    histParams.InvLogLumRange = 1.0f / kLogLumRange;
    if (!AddLuisaComputePassFullWorkgroups(
            graph.Graph,
            "Titan.LumHistogram",
            BindLuisaArgs(_histogramProgram, histParams,
                          LuisaTextureInput{.Texture = inputs.HdrColor},
                          LuisaBufferInput{.Buffer = histogram}),
            inputs.Width, inputs.Height, 1u)) {
        return false;
    }

    shaders::TitanAdaptExposureParams adaptParams{};
    adaptParams.PixelCount = inputs.Width * inputs.Height;
    adaptParams.MinLogLum = kMinLogLum;
    adaptParams.LogLumRange = kLogLumRange;
    adaptParams.DeltaTimeSec = dtSec;
    adaptParams.SpeedUp = 3.0f;
    adaptParams.SpeedDown = 1.1f;
    adaptParams.ManualExposureEv = settings.ExposureEv;
    adaptParams.Flags = (settings.AutoExposure ? 1u : 0u) | (resetHistory ? 2u : 0u);
    adaptParams.MinEv = settings.MinEv;
    adaptParams.MaxEv = settings.MaxEv;
    if (!AddLuisaComputePassFullWorkgroups(
            graph.Graph,
            "Titan.AdaptExposure",
            BindLuisaArgs(_adaptProgram, adaptParams,
                          LuisaBufferInput{.Buffer = histogram},
                          LuisaBufferInput{.Buffer = exposureState}),
            kHistogramBins, 1u, 1u)) {
        return false;
    }
    graph.Graph.MarkOutput(exposureState);

    radray::RDGTextureHandle bloomTex = inputs.FallbackBlack;
    const bool enableBloom = settings.BloomStrength > 0.0f && inputs.Width >= 64u && inputs.Height >= 64u;
    if (enableBloom) {
        using radray::gpu::TextureDimension;
        using radray::gpu::TextureFormat;
        using radray::gpu::TextureUse;
        std::array<radray::RDGTextureHandle, kBloomLevels> downMips{};
        std::array<uint32_t, kBloomLevels> mipW{};
        std::array<uint32_t, kBloomLevels> mipH{};
        uint32_t w = inputs.Width;
        uint32_t h = inputs.Height;
        for (uint32_t i = 0; i < kBloomLevels; ++i) {
            w = std::max(1u, w >> 1u);
            h = std::max(1u, h >> 1u);
            mipW[i] = w;
            mipH[i] = h;
            downMips[i] = graph.Graph.CreateTexture({.Dim = TextureDimension::Dim2D,
                                                     .Width = w,
                                                     .Height = h,
                                                     .DepthOrArraySize = 1u,
                                                     .MipLevels = 1u,
                                                     .SampleCount = 1u,
                                                     .Format = TextureFormat::RGBA16_FLOAT,
                                                     .Usage = TextureUse::Resource | TextureUse::UnorderedAccess});
            const auto src = i == 0u ? inputs.HdrColor : downMips[i - 1u];
            const shaders::TitanBloomParams bp{w, h, i == 0u ? 1u : 0u, 1.0f};
            if (!AddLuisaComputePass(
                    graph.Graph,
                    "Titan.BloomDown",
                    BindLuisaArgs(_bloomDownProgram, bp,
                                  LuisaTextureInput{.Texture = src},
                                  LuisaTextureInput{.Texture = downMips[i]}),
                    w, h, 1u)) {
                return false;
            }
        }
        radray::RDGTextureHandle currentLow = downMips[kBloomLevels - 1u];
        for (int32_t i = static_cast<int32_t>(kBloomLevels) - 2; i >= 0; --i) {
            const uint32_t idx = static_cast<uint32_t>(i);
            const auto dst = graph.Graph.CreateTexture({.Dim = TextureDimension::Dim2D,
                                                        .Width = mipW[idx],
                                                        .Height = mipH[idx],
                                                        .DepthOrArraySize = 1u,
                                                        .MipLevels = 1u,
                                                        .SampleCount = 1u,
                                                        .Format = TextureFormat::RGBA16_FLOAT,
                                                        .Usage = TextureUse::Resource | TextureUse::UnorderedAccess});
            const shaders::TitanBloomParams bp{mipW[idx], mipH[idx], 0u, 1.0f};
            if (!AddLuisaComputePass(
                    graph.Graph,
                    "Titan.BloomUp",
                    BindLuisaArgs(_bloomUpProgram, bp,
                                  LuisaTextureInput{.Texture = currentLow},
                                  LuisaTextureInput{.Texture = downMips[idx]},
                                  LuisaTextureInput{.Texture = dst}),
                    mipW[idx], mipH[idx], 1u)) {
                return false;
            }
            currentLow = dst;
        }
        bloomTex = currentLow;
    }

    const radray::RDGTextureHandle fallbackWhite =
        inputs.FallbackWhite.IsValid() ? inputs.FallbackWhite : inputs.FallbackBlack;
    const bool hasDirectShadow = inputs.HasDirectShadow && inputs.DirectShadowMask.IsValid();
    const bool hasHeightmap = inputs.HasHeightmap && inputs.HeightClipmap.IsValid();
    const bool hasCortao = inputs.HasCortao && inputs.Cortao.IsValid();
    const bool hasVsm = inputs.HasVsm && inputs.VsmPageTable.IsValid() &&
                        inputs.VsmDirtyPageBitset.IsValid() && inputs.VsmCascadeCount > 0u;

    const radray::RDGTextureHandle directShadowTex = hasDirectShadow ? inputs.DirectShadowMask : fallbackWhite;
    const radray::RDGTextureHandle heightClipmapTex = hasHeightmap ? inputs.HeightClipmap : inputs.FallbackBlack;
    const radray::RDGTextureHandle cortaoTex = hasCortao ? inputs.Cortao : fallbackWhite;

    radray::RDGBufferHandle vsmPageTable = inputs.VsmPageTable;
    radray::RDGBufferHandle vsmDirtyBitset = inputs.VsmDirtyPageBitset;
    if (!hasVsm) {
        const std::array<uint32_t, 4> zeros{0u, 0u, 0u, 0u};
        const auto dummyBuf = graph.Graph.CreateDynamicBuffer(
            {.MaxSize = sizeof(zeros),
             .Usage = radray::gpu::BufferUse::Resource,
             .Alignment = 16u,
             .Residency = ResolveDynamicBufferResidency()},
            radray::RDGUploadSource::Generated(
                sizeof(zeros), zeros,
                +[](const std::array<uint32_t, 4>& val, radray::RDGUploadWriteContext& ctx) noexcept {
                    if (ctx.Bytes.size() != sizeof(val)) return false;
                    std::memcpy(ctx.Bytes.data(), val.data(), sizeof(val));
                    return true;
                }));
        vsmPageTable = dummyBuf;
        vsmDirtyBitset = dummyBuf;
    }

    const radray::Rect area{0, 0, inputs.Width, inputs.Height};
    shaders::TitanDisplayResolveParams resolveParams{};
    resolveParams.ViewTransform = settings.ViewTransform;
    resolveParams.DebugView = settings.DebugView;
    resolveParams.ManualExposureScale = std::exp2(settings.ExposureEv);
    resolveParams.BloomStrength = enableBloom ? settings.BloomStrength : 0.0f;
    resolveParams.UseAutoExposure = settings.AutoExposure ? 1u : 0u;
    resolveParams.MinEv = settings.MinEv;
    resolveParams.MaxEv = settings.MaxEv;
    resolveParams.DebugFlags =
        (hasDirectShadow ? shaders::kTitanDisplayFlagHasDirectShadow : 0u) |
        (hasVsm ? shaders::kTitanDisplayFlagHasVsm : 0u) |
        (hasHeightmap ? shaders::kTitanDisplayFlagHasHeightmap : 0u) |
        (hasCortao ? shaders::kTitanDisplayFlagHasCortao : 0u);
    std::copy_n(inputs.InvProj, 16u, resolveParams.InvProj);
    std::copy_n(inputs.InvViewRot, 16u, resolveParams.InvViewRot);
    if (hasVsm) {
        std::copy_n(inputs.VsmLightRight, 3u, resolveParams.VsmLightRight);
        resolveParams.VsmZHalfExtent = inputs.VsmZHalfExtent;
        std::copy_n(inputs.VsmLightUp, 3u, resolveParams.VsmLightUp);
        resolveParams.VsmCascadeCount = inputs.VsmCascadeCount;
        std::copy_n(inputs.VsmLightForward, 3u, resolveParams.VsmLightForward);
        std::copy_n(inputs.VsmCameraRel, 3u, resolveParams.VsmCameraRel);
        std::copy_n(inputs.VsmCascadeOriginSnap, 16u, resolveParams.VsmCascadeOriginSnap);
        std::copy_n(inputs.VsmCascadeBounds, 16u, resolveParams.VsmCascadeBounds);
    }
    if (hasHeightmap) {
        std::copy_n(inputs.HmapOriginCell, 4u, resolveParams.HmapOriginCell);
        std::copy_n(inputs.HmapAnchorBlock, 4u, resolveParams.HmapAnchorBlock);
        std::copy_n(inputs.HmapCameraRel, 4u, resolveParams.HmapCameraRel);
    }

    const LuisaTextureInput aerialIn{
        .Texture = inputs.AerialPerspective3D,
        .View = {.Dim = radray::gpu::TextureDimension::Dim3D,
                 .Range = radray::gpu::SubresourceRange::AllSub(),
                 .Usage = radray::gpu::TextureViewUsage::Resource}};
    const LuisaTextureInput depthIn =
        inputs.MainDepth.IsValid()
            ? LuisaTextureInput{
                  .Texture = inputs.MainDepth,
                  .View = {.Dim = radray::gpu::TextureDimension::Dim2D,
                           .Range = {.BaseArrayLayer = 0u,
                                     .ArrayLayerCount = 1u,
                                     .BaseMipLevel = 0u,
                                     .MipLevelCount = 1u,
                                     .Aspects = inputs.MainDepthIsColor
                                                    ? radray::gpu::TextureAspect::Color
                                                    : radray::gpu::TextureAspect::Depth},
                           .Usage = radray::gpu::TextureViewUsage::Resource}}
            : LuisaTextureInput{.Texture = inputs.FallbackBlack};
    const LuisaTarget resolveTarget{.Texture = inputs.Mirror, .Load = radray::gpu::LoadAction::Clear};
    if (!AddLuisaFullscreenPass(
            graph.Graph,
            "Titan.DisplayResolve",
            BindLuisaArgs(
                _displayResolveProgram,
                resolveParams,
                LuisaTextureInput{.Texture = inputs.HdrColor},
                LuisaTextureInput{.Texture = bloomTex},
                LuisaTextureInput{.Texture = inputs.VisBuffer},
                LuisaTextureInput{.Texture = inputs.TileMask},
                LuisaTextureInput{.Texture = inputs.GBufferA},
                LuisaTextureInput{.Texture = inputs.GBufferB},
                LuisaTextureInput{.Texture = inputs.GBufferC},
                LuisaTextureInput{.Texture = inputs.Velocity},
                LuisaTextureInput{.Texture = inputs.SkyViewLut},
                LuisaTextureInput{.Texture = inputs.TransmittanceLut},
                aerialIn,
                depthIn,
                LuisaTextureInput{.Texture = directShadowTex},
                LuisaTextureInput{.Texture = heightClipmapTex},
                LuisaTextureInput{.Texture = cortaoTex},
                LuisaBufferInput{.Buffer = exposureState},
                LuisaBufferInput{.Buffer = histogram},
                LuisaBufferInput{.Buffer = vsmPageTable},
                LuisaBufferInput{.Buffer = vsmDirtyBitset}),
            area,
            {&resolveTarget, 1})) {
        RADRAY_ERR_LOG("Failed building Titan.DisplayResolve pass");
        return false;
    }
    _pending.Valid = true;
    _pending.FrameTime = now;
    return true;
}

}  // namespace luciora
