#include "world/titan_ao.h"

#include "core/visible_scene.h"
#include "pipeline/luisa_pass.h"
#include "world/titan_atmosphere.h"
#include "world/world_renderer.h"

#include <radray/logger.h>

#include <algorithm>
#include <cstring>

namespace luciora {
namespace {

uint32_t ComputeMipLevels(uint32_t width, uint32_t height) noexcept {
    uint32_t maxDim = std::max(width, height);
    if (maxDim == 0u) return 0u;
    uint32_t levels = 1u;
    while (maxDim > 1u) {
        maxDim >>= 1u;
        ++levels;
    }
    return levels;
}

radray::RDGTextureHandle MakeZeroDummyTexture(radray::RDGBuilder& graph, radray::gpu::TextureFormat format, uint32_t byteSize) {
    using radray::gpu::TextureDimension;
    using radray::gpu::TextureUse;
    const auto tex = graph.CreateTexture({.Dim = TextureDimension::Dim2D,
                                          .Width = 1u,
                                          .Height = 1u,
                                          .DepthOrArraySize = 1u,
                                          .MipLevels = 1u,
                                          .SampleCount = 1u,
                                          .Format = format,
                                          .Usage = TextureUse::Resource | TextureUse::CopyDestination});
    constexpr std::array<uint32_t, 2> kZero{0u, 0u};
    graph.UploadTexture(
        tex,
        {0u, 0u, 0u, 0u, 1u, 1u},
        radray::RDGTextureUploadSource::Generated(
            byteSize,
            kZero,
            +[](const std::array<uint32_t, 2>& val, radray::RDGUploadWriteContext& ctx) noexcept {
                if (ctx.Bytes.size() > sizeof(val)) return false;
                std::memcpy(ctx.Bytes.data(), val.data(), ctx.Bytes.size());
                return true;
            }));
    return tex;
}

}  // namespace

void TitanAo::Reset() noexcept {
    _lut = {};
    _aoHistory = {};
    _depthHistory = {};
    _lutReady = false;
    _hasHistory = false;
    _historyAllowReadback = false;
    _historyWidth = 0u;
    _historyHeight = 0u;
    _historyWriteSlot = 0u;
    _cachedEpoch = 0u;
    _frameIndex = 0u;
    std::fill_n(_prevInvProj, 16u, 0.0f);
    std::fill_n(_prevViewRot, 16u, 0.0f);
    std::fill_n(_prevCameraBlock, 3u, 0);
    std::fill_n(_prevCameraFraction, 3u, 0.0f);
    std::fill_n(_prevJitterNdc, 2u, 0.0f);
    _pending = {};
    _lutProgram = {};
    _prepassProgram = {};
    _mipProgram = {};
    _mainLowProgram = {};
    _mainMediumProgram = {};
    _mainHighProgram = {};
    _filterProgram = {};
    _temporalProgram = {};
}

void TitanAo::InvalidateHistory() noexcept {
    _hasHistory = false;
    std::fill_n(_prevJitterNdc, 2u, 0.0f);
    _pending = {};
}

bool TitanAo::EnsurePrograms(LuisaShaderRuntime& luisa, uint32_t sampleCount) {
    if (!_lutProgram) _lutProgram = luisa.Acquire(shaders::TitanCortaoLutShaderDesc());
    if (!_prepassProgram) _prepassProgram = luisa.Acquire(shaders::TitanCortaoPrepassShaderDesc());
    if (!_mipProgram) _mipProgram = luisa.Acquire(shaders::TitanCortaoMipShaderDesc());
    if (!_filterProgram) _filterProgram = luisa.Acquire(shaders::TitanCortaoFilterShaderDesc());
    if (!_temporalProgram) _temporalProgram = luisa.Acquire(shaders::TitanCortaoTemporalShaderDesc());
    bool mainOk = false;
    if (sampleCount <= 8u) {
        if (!_mainLowProgram) _mainLowProgram = luisa.Acquire(shaders::TitanCortaoMainShaderDesc(8u));
        mainOk = bool(_mainLowProgram);
    } else if (sampleCount >= 16u) {
        if (!_mainHighProgram) _mainHighProgram = luisa.Acquire(shaders::TitanCortaoMainShaderDesc(16u));
        mainOk = bool(_mainHighProgram);
    } else {
        if (!_mainMediumProgram) _mainMediumProgram = luisa.Acquire(shaders::TitanCortaoMainShaderDesc(12u));
        mainOk = bool(_mainMediumProgram);
    }
    return bool(_lutProgram) && bool(_prepassProgram) && bool(_mipProgram) &&
           mainOk && bool(_filterProgram) && bool(_temporalProgram);
}

bool TitanAo::EnsureLut(radray::gpu::Device& device) {
    if (_lut) return true;
    using radray::gpu::TextureDimension;
    using radray::gpu::TextureFormat;
    using radray::gpu::TextureUse;
    auto created = radray::GpuTexture::Create(
        device,
        {.Dim = TextureDimension::Dim3D,
         .Width = shaders::kTitanCortaoLutWidth,
         .Height = shaders::kTitanCortaoLutHeight,
         .ArrayLayers = shaders::kTitanCortaoLutSlices,
         .MipLevels = 1u,
         .Format = TextureFormat::R32_UINT,
         .Usage = TextureUse::Resource | TextureUse::UnorderedAccess});
    if (!created) {
        RADRAY_ERR_LOG("Failed creating persistent Titan.CortaoLut 3D texture");
        return false;
    }
    _lut = created.Release();
    _lutReady = false;
    return true;
}

bool TitanAo::EnsureHistoryTextures(radray::gpu::Device& device, uint32_t width, uint32_t height, bool allowReadback) {
    const bool needReadbackUpgrade = allowReadback && !_historyAllowReadback;
    if (_aoHistory[0] && _aoHistory[1] && _depthHistory[0] && _depthHistory[1] &&
        _historyWidth == width && _historyHeight == height && !needReadbackUpgrade) {
        return true;
    }
    using radray::gpu::TextureDimension;
    using radray::gpu::TextureFormat;
    using radray::gpu::TextureUse;
    const auto usage = (allowReadback || _historyAllowReadback)
                           ? (TextureUse::Resource | TextureUse::UnorderedAccess | TextureUse::CopySource)
                           : (TextureUse::Resource | TextureUse::UnorderedAccess);
    const radray::GpuTextureDescriptor aoDesc{
        .Dim = TextureDimension::Dim2D,
        .Width = width,
        .Height = height,
        .ArrayLayers = 1u,
        .MipLevels = 1u,
        .Format = TextureFormat::RGBA16_FLOAT,
        .Usage = usage};
    const radray::GpuTextureDescriptor depthDesc{
        .Dim = TextureDimension::Dim2D,
        .Width = width,
        .Height = height,
        .ArrayLayers = 1u,
        .MipLevels = 1u,
        .Format = TextureFormat::R32_UINT,
        .Usage = usage};
    auto ao0 = radray::GpuTexture::Create(device, aoDesc);
    auto ao1 = radray::GpuTexture::Create(device, aoDesc);
    auto dp0 = radray::GpuTexture::Create(device, depthDesc);
    auto dp1 = radray::GpuTexture::Create(device, depthDesc);
    if (!ao0 || !ao1 || !dp0 || !dp1) {
        RADRAY_ERR_LOG("Failed creating persistent Titan CORTAO history textures ({}x{})", width, height);
        return false;
    }
    _aoHistory[0] = ao0.Release();
    _aoHistory[1] = ao1.Release();
    _depthHistory[0] = dp0.Release();
    _depthHistory[1] = dp1.Release();
    _historyWidth = width;
    _historyHeight = height;
    _historyWriteSlot = 0u;
    _historyAllowReadback = allowReadback || _historyAllowReadback;
    _hasHistory = false;
    return true;
}

bool TitanAo::Build(
    WorldGraph& graph,
    const CompiledWorldFrame& frame,
    radray::RDGTextureHandle gbufferB,
    radray::RDGTextureHandle gbufferC,
    radray::RDGTextureHandle mainDepth,
    radray::RDGTextureHandle velocity,
    uint32_t width,
    uint32_t height,
    const TitanAoSettings& settings,
    TitanAoOutputs& out) {
    out = {};
    _pending = {};
    if (!gbufferB.IsValid() || !gbufferC.IsValid() || !mainDepth.IsValid() || !velocity.IsValid() ||
        width == 0u || height == 0u) {
        return false;
    }
    if (frame.Scene && frame.Scene->WireframeEnabled()) {
        InvalidateHistory();
        return true;
    }
    if (!EnsurePrograms(graph.Luisa, settings.SampleCount) ||
        !EnsureLut(graph.Luisa.Device()) ||
        !EnsureHistoryTextures(graph.Luisa.Device(), width, height, settings.AllowReadback)) {
        RADRAY_ERR_LOG("Failed initializing Titan CORTAO programs or persistent resources");
        return false;
    }

    using radray::gpu::TextureAspect;
    using radray::gpu::TextureDimension;
    using radray::gpu::TextureFormat;
    using radray::gpu::TextureUse;
    using radray::gpu::TextureViewUsage;

    const auto lutHandle = graph.Graph.ImportPersistentOwned(_lut);
    const bool buildLut = !_lutReady;
    if (buildLut) {
        const LuisaTextureInput lutUav{
            .Texture = lutHandle,
            .View = {.Dim = TextureDimension::Dim3D,
                     .Range = radray::gpu::SubresourceRange::AllSub(),
                     .Usage = TextureViewUsage::UnorderedAccess}};
        if (!AddLuisaComputePass(
                graph.Graph,
                "Titan.CortaoLut",
                BindLuisaArgs(_lutProgram, lutUav),
                shaders::kTitanCortaoLutWidth,
                shaders::kTitanCortaoLutHeight,
                shaders::kTitanCortaoLutSlices)) {
            RADRAY_ERR_LOG("Failed building Titan.CortaoLut pass");
            return false;
        }
        graph.Graph.MarkOutput(lutHandle);
    }

    float proj[16]{};
    float invProj[16]{};
    float viewRot[16]{};
    float invViewRot[16]{};
    int32_t camBlock[3]{};
    float camFraction[3]{};
    proj[0] = proj[5] = proj[10] = proj[15] = 1.0f;
    invProj[0] = invProj[5] = invProj[10] = invProj[15] = 1.0f;
    viewRot[0] = viewRot[5] = viewRot[10] = viewRot[15] = 1.0f;
    invViewRot[0] = invViewRot[5] = invViewRot[10] = invViewRot[15] = 1.0f;
    if (frame.Scene) {
        const auto& view = frame.Scene->View();
        std::copy_n(view.projection, 16u, proj);
        (void)InvertMatrix4x4(view.projection, invProj);
        std::copy_n(view.view_rotation, 16u, viewRot);
        std::copy_n(view.inv_view_rotation, 16u, invViewRot);
        std::copy_n(view.camera_block, 3u, camBlock);
        std::copy_n(view.camera_fraction, 3u, camFraction);
    }

    const uint32_t mipCount = std::min(shaders::kTitanCortaoMaxMips, ComputeMipLevels(width, height));
    const auto extraUse = settings.AllowReadback ? TextureUse::CopySource : TextureUse::UNKNOWN;
    const auto packedData = graph.Graph.CreateTexture({.Dim = TextureDimension::Dim2D,
                                                       .Width = width,
                                                       .Height = height,
                                                       .DepthOrArraySize = 1u,
                                                       .MipLevels = mipCount,
                                                       .SampleCount = 1u,
                                                       .Format = TextureFormat::R32_UINT,
                                                       .Usage = TextureUse::Resource | TextureUse::UnorderedAccess | extraUse});
    const auto cortaoRaw = graph.Graph.CreateTexture({.Dim = TextureDimension::Dim2D,
                                                      .Width = width,
                                                      .Height = height,
                                                      .DepthOrArraySize = 1u,
                                                      .MipLevels = 1u,
                                                      .SampleCount = 1u,
                                                      .Format = TextureFormat::RGBA8_UNORM,
                                                      .Usage = TextureUse::Resource | TextureUse::UnorderedAccess | extraUse});
    const auto cortaoFiltered = graph.Graph.CreateTexture({.Dim = TextureDimension::Dim2D,
                                                           .Width = width,
                                                           .Height = height,
                                                           .DepthOrArraySize = 1u,
                                                           .MipLevels = 1u,
                                                           .SampleCount = 1u,
                                                           .Format = TextureFormat::RGBA8_UNORM,
                                                           .Usage = TextureUse::Resource | TextureUse::UnorderedAccess | extraUse});

    const radray::RDGTextureViewDescriptor depthSrv{
        .Dim = TextureDimension::Dim2D,
        .Range = {.BaseArrayLayer = 0u, .ArrayLayerCount = 1u, .BaseMipLevel = 0u, .MipLevelCount = 1u, .Aspects = TextureAspect::Depth},
        .Usage = TextureViewUsage::Resource};
    const auto makeMipView = [](uint32_t mip, TextureViewUsage usage) {
        return radray::RDGTextureViewDescriptor{
            .Dim = TextureDimension::Dim2D,
            .Range = {.BaseArrayLayer = 0u, .ArrayLayerCount = 1u, .BaseMipLevel = mip, .MipLevelCount = 1u, .Aspects = TextureAspect::Color},
            .Usage = usage};
    };

    shaders::TitanCortaoPrepassParams prepassParams{};
    std::copy_n(invProj, 16u, prepassParams.InvProj);
    std::copy_n(invViewRot, 16u, prepassParams.InvViewRot);
    prepassParams.ScreenWidth = width;
    prepassParams.ScreenHeight = height;
    prepassParams.FrameIndex = _frameIndex;
    if (!AddLuisaComputePass(
            graph.Graph,
            "Titan.CortaoPrepass",
            BindLuisaArgs(
                _prepassProgram,
                prepassParams,
                LuisaTextureInput{.Texture = gbufferB},
                LuisaTextureInput{.Texture = gbufferC},
                LuisaTextureInput{.Texture = mainDepth, .View = depthSrv},
                LuisaTextureInput{.Texture = packedData, .View = makeMipView(0u, TextureViewUsage::UnorderedAccess)}),
            width, height, 1u)) {
        RADRAY_ERR_LOG("Failed building Titan.CortaoPrepass pass");
        return false;
    }

    uint32_t srcW = width;
    uint32_t srcH = height;
    for (uint32_t mip = 1u; mip < mipCount; ++mip) {
        const uint32_t dstW = std::max(1u, srcW >> 1u);
        const uint32_t dstH = std::max(1u, srcH >> 1u);
        shaders::TitanCortaoMipParams mipParams{};
        std::copy_n(invProj, 16u, mipParams.InvProj);
        mipParams.SrcWidth = srcW;
        mipParams.SrcHeight = srcH;
        mipParams.DstWidth = dstW;
        mipParams.DstHeight = dstH;
        mipParams.MipLevel = mip;
        if (!AddLuisaComputePass(
                graph.Graph,
                "Titan.CortaoMip",
                BindLuisaArgs(
                    _mipProgram,
                    mipParams,
                    LuisaTextureInput{.Texture = packedData, .View = makeMipView(mip - 1u, TextureViewUsage::Resource)},
                    LuisaTextureInput{.Texture = packedData, .View = makeMipView(mip, TextureViewUsage::UnorderedAccess)}),
                dstW, dstH, 1u)) {
            RADRAY_ERR_LOG("Failed building Titan.CortaoMip pass (mip {})", mip);
            return false;
        }
        srcW = dstW;
        srcH = dstH;
    }

    shaders::TitanCortaoMainParams mainParams{};
    std::copy_n(proj, 16u, mainParams.Proj);
    std::copy_n(invProj, 16u, mainParams.InvProj);
    std::copy_n(invViewRot, 16u, mainParams.InvViewRot);
    mainParams.ScreenWidth = width;
    mainParams.ScreenHeight = height;
    mainParams.FrameIndex = _frameIndex;
    mainParams.MaxMipLevel = mipCount - 1u;
    mainParams.RadiusM = std::clamp(settings.RadiusM, 0.25f, 16.0f);

    const auto mipSrv = [&](uint32_t m) {
        return LuisaTextureInput{.Texture = packedData, .View = makeMipView(std::min(m, mipCount - 1u), TextureViewUsage::Resource)};
    };
    const LuisaTextureInput lutSrv{
        .Texture = lutHandle,
        .View = {.Dim = TextureDimension::Dim3D,
                 .Range = radray::gpu::SubresourceRange::AllSub(),
                 .Usage = TextureViewUsage::Resource}};
    const auto& mainProg = (settings.SampleCount <= 8u)    ? _mainLowProgram
                           : (settings.SampleCount >= 16u) ? _mainHighProgram
                                                           : _mainMediumProgram;
    if (!AddLuisaComputePass(
            graph.Graph,
            "Titan.CortaoMain",
            BindLuisaArgs(
                mainProg,
                mainParams,
                mipSrv(0u), mipSrv(1u), mipSrv(2u), mipSrv(3u), mipSrv(4u), mipSrv(5u),
                LuisaTextureInput{.Texture = gbufferB},
                LuisaTextureInput{.Texture = gbufferC},
                LuisaTextureInput{.Texture = mainDepth, .View = depthSrv},
                lutSrv,
                LuisaTextureInput{.Texture = cortaoRaw}),
            width, height, 1u)) {
        RADRAY_ERR_LOG("Failed building Titan.CortaoMain pass");
        return false;
    }

    const shaders::TitanCortaoFilterParams filterParams{width, height, {0u, 0u}};
    // Pad dispatch size to full 16x16 tiles so Luisa's auto-generated bounds guard never
    // exits edge-tile threads before the cooperative 20x20 LDS preload and sync_block().
    const uint32_t filterDispatchW = ((width + 15u) / 16u) * 16u;
    const uint32_t filterDispatchH = ((height + 15u) / 16u) * 16u;
    if (!AddLuisaComputePass(
            graph.Graph,
            "Titan.CortaoFilter",
            BindLuisaArgs(
                _filterProgram,
                filterParams,
                mipSrv(0u),
                LuisaTextureInput{.Texture = cortaoRaw},
                LuisaTextureInput{.Texture = cortaoFiltered}),
            filterDispatchW, filterDispatchH, 1u)) {
        RADRAY_ERR_LOG("Failed building Titan.CortaoFilter pass");
        return false;
    }

    const uint64_t sceneEpoch = (frame.Scene && frame.Scene->RawScene()) ? frame.Scene->RawScene()->Epoch() : 0u;
    const bool epochChanged = (frame.Scene && frame.Scene->RawScene() && frame.Scene->RawScene()->EpochChanged()) ||
                              (sceneEpoch != _cachedEpoch);
    const bool envAllowsHistory = frame.Scene != nullptr && frame.Scene->HasEnvironment() &&
                                  (frame.Scene->Environment().has_temporal_history != 0u);
    const bool useHistory = _hasHistory && !epochChanged && envAllowsHistory;
    float curJitterNdc[2]{};
    if (frame.Scene && frame.Scene->HasEnvironment()) {
        std::copy_n(frame.Scene->Environment().jitter_ndc, 2u, curJitterNdc);
    }

    const uint32_t currSlot = _historyWriteSlot;
    const uint32_t prevSlot = currSlot ^ 1u;
    const auto currAoHist = graph.Graph.ImportPersistentOwned(_aoHistory[currSlot]);
    const auto currDepthHist = graph.Graph.ImportPersistentOwned(_depthHistory[currSlot]);
    const auto prevAoHist = useHistory ? graph.Graph.ImportPersistentOwned(_aoHistory[prevSlot])
                                       : MakeZeroDummyTexture(graph.Graph, TextureFormat::RGBA16_FLOAT, 8u);
    const auto prevDepthHist = useHistory ? graph.Graph.ImportPersistentOwned(_depthHistory[prevSlot])
                                          : MakeZeroDummyTexture(graph.Graph, TextureFormat::R32_UINT, 4u);

    shaders::TitanCortaoTemporalParams temporalParams{};
    std::copy_n(invProj, 16u, temporalParams.InvProj);
    std::copy_n(invViewRot, 16u, temporalParams.InvViewRot);
    if (useHistory) {
        std::copy_n(_prevInvProj, 16u, temporalParams.PrevInvProj);
        std::copy_n(_prevViewRot, 16u, temporalParams.PrevViewRot);
        for (int a = 0; a < 3; ++a) {
            const double delta =
                static_cast<double>(int64_t(_prevCameraBlock[a]) - int64_t(camBlock[a])) +
                (static_cast<double>(_prevCameraFraction[a]) - static_cast<double>(camFraction[a]));
            temporalParams.PrevCameraDelta[a] = static_cast<float>(delta);
        }
        temporalParams.JitterUvDelta[0] = 0.5f * (_prevJitterNdc[0] - curJitterNdc[0]);
        temporalParams.JitterUvDelta[1] = 0.5f * (_prevJitterNdc[1] - curJitterNdc[1]);
    } else {
        std::copy_n(invProj, 16u, temporalParams.PrevInvProj);
        temporalParams.PrevViewRot[0] = temporalParams.PrevViewRot[5] =
            temporalParams.PrevViewRot[10] = temporalParams.PrevViewRot[15] = 1.0f;
    }
    temporalParams.RadiusM = mainParams.RadiusM;
    temporalParams.ScreenWidth = width;
    temporalParams.ScreenHeight = height;
    temporalParams.HasTemporalHistory = useHistory ? 1u : 0u;
    if (!AddLuisaComputePass(
            graph.Graph,
            "Titan.CortaoTemporal",
            BindLuisaArgs(
                _temporalProgram,
                temporalParams,
                LuisaTextureInput{.Texture = cortaoFiltered},
                mipSrv(0u),
                LuisaTextureInput{.Texture = velocity},
                LuisaTextureInput{.Texture = prevAoHist},
                LuisaTextureInput{.Texture = prevDepthHist},
                LuisaTextureInput{.Texture = currAoHist},
                LuisaTextureInput{.Texture = currDepthHist}),
            width, height, 1u)) {
        RADRAY_ERR_LOG("Failed building Titan.CortaoTemporal pass");
        return false;
    }
    graph.Graph.MarkOutput(currAoHist);
    graph.Graph.MarkOutput(currDepthHist);

    _pending.Valid = true;
    _pending.LutBuilt = buildLut;
    _pending.Epoch = sceneEpoch;
    _pending.NextWriteSlot = prevSlot;
    _pending.NextFrameIndex = _frameIndex + 1u;
    std::copy_n(invProj, 16u, _pending.InvProj);
    std::copy_n(viewRot, 16u, _pending.ViewRot);
    std::copy_n(camBlock, 3u, _pending.CameraBlock);
    std::copy_n(camFraction, 3u, _pending.CameraFraction);
    std::copy_n(curJitterNdc, 2u, _pending.JitterNdc);

    out.Cortao = currAoHist;
    out.CortaoRaw = cortaoRaw;
    out.CortaoFiltered = cortaoFiltered;
    out.PackedMip0 = packedData;
    out.Active = true;
    return true;
}

void TitanAo::CommitState() noexcept {
    if (!_pending.Valid) return;
    if (_pending.LutBuilt) {
        _lutReady = true;
    }
    _cachedEpoch = _pending.Epoch;
    _historyWriteSlot = _pending.NextWriteSlot;
    _frameIndex = _pending.NextFrameIndex;
    std::copy_n(_pending.InvProj, 16u, _prevInvProj);
    std::copy_n(_pending.ViewRot, 16u, _prevViewRot);
    std::copy_n(_pending.CameraBlock, 3u, _prevCameraBlock);
    std::copy_n(_pending.CameraFraction, 3u, _prevCameraFraction);
    std::copy_n(_pending.JitterNdc, 2u, _prevJitterNdc);
    _hasHistory = true;
    _pending = {};
}

}  // namespace luciora
