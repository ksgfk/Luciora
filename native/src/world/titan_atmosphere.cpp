#include "world/titan_atmosphere.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

#include <radray/logger.h>

#include "pipeline/luisa_pass.h"
#include "world/world_renderer.h"

namespace luciora {
namespace {
constexpr uint32_t kTurquinSize = 32u;
constexpr uint32_t kTransWidth = 256u;
constexpr uint32_t kTransHeight = 64u;
constexpr uint32_t kMultiScatterSize = 32u;
constexpr uint32_t kSkyViewWidth = 192u;
constexpr uint32_t kSkyViewHeight = 108u;
constexpr uint32_t kAerialSize = 32u;
constexpr float kPlanetRadiusKm = 6360.0f;
constexpr float kAtmosphereRadiusKm = 6460.0f;
constexpr float kDefaultAltitudeKm = 0.08f;
}  // namespace

bool InvertMatrix4x4(const float (&m)[16], float (&invOut)[16]) noexcept {
    // Standard cofactor inversion for column-major 4x4 matrices.
    std::array<double, 16> inv{};
    inv[0] = m[5] * m[10] * m[15] - m[5] * m[11] * m[14] - m[9] * m[6] * m[15] + m[9] * m[7] * m[14] + m[13] * m[6] * m[11] - m[13] * m[7] * m[10];
    inv[4] = -m[4] * m[10] * m[15] + m[4] * m[11] * m[14] + m[8] * m[6] * m[15] - m[8] * m[7] * m[14] - m[12] * m[6] * m[11] + m[12] * m[7] * m[10];
    inv[8] = m[4] * m[9] * m[15] - m[4] * m[11] * m[13] - m[8] * m[5] * m[15] + m[8] * m[7] * m[13] + m[12] * m[5] * m[11] - m[12] * m[7] * m[9];
    inv[12] = -m[4] * m[9] * m[14] + m[4] * m[10] * m[13] + m[8] * m[5] * m[14] - m[8] * m[6] * m[13] - m[12] * m[5] * m[10] + m[12] * m[6] * m[9];
    inv[1] = -m[1] * m[10] * m[15] + m[1] * m[11] * m[14] + m[9] * m[2] * m[15] - m[9] * m[3] * m[14] - m[13] * m[2] * m[11] + m[13] * m[3] * m[10];
    inv[5] = m[0] * m[10] * m[15] - m[0] * m[11] * m[14] - m[8] * m[2] * m[15] + m[8] * m[3] * m[14] + m[12] * m[2] * m[11] - m[12] * m[3] * m[10];
    inv[9] = -m[0] * m[9] * m[15] + m[0] * m[11] * m[13] + m[8] * m[1] * m[15] - m[8] * m[3] * m[13] - m[12] * m[1] * m[11] + m[12] * m[3] * m[9];
    inv[13] = m[0] * m[9] * m[14] - m[0] * m[10] * m[13] - m[8] * m[1] * m[14] + m[8] * m[2] * m[13] + m[12] * m[1] * m[10] - m[12] * m[2] * m[9];
    inv[2] = m[1] * m[6] * m[15] - m[1] * m[7] * m[14] - m[5] * m[2] * m[15] + m[5] * m[3] * m[14] + m[13] * m[2] * m[7] - m[13] * m[3] * m[6];
    inv[6] = -m[0] * m[6] * m[15] + m[0] * m[7] * m[14] + m[4] * m[2] * m[15] - m[4] * m[3] * m[14] - m[12] * m[2] * m[7] + m[12] * m[3] * m[6];
    inv[10] = m[0] * m[5] * m[15] - m[0] * m[7] * m[13] - m[4] * m[1] * m[15] + m[4] * m[3] * m[13] + m[12] * m[1] * m[7] - m[12] * m[3] * m[5];
    inv[14] = -m[0] * m[5] * m[14] + m[0] * m[6] * m[13] + m[4] * m[1] * m[14] - m[4] * m[2] * m[13] - m[12] * m[1] * m[6] + m[12] * m[2] * m[5];
    inv[3] = -m[1] * m[6] * m[11] + m[1] * m[7] * m[10] + m[5] * m[2] * m[11] - m[5] * m[3] * m[10] - m[9] * m[2] * m[7] + m[9] * m[3] * m[6];
    inv[7] = m[0] * m[6] * m[11] - m[0] * m[7] * m[10] - m[4] * m[2] * m[11] + m[4] * m[3] * m[10] + m[8] * m[2] * m[7] - m[8] * m[3] * m[6];
    inv[11] = -m[0] * m[5] * m[11] + m[0] * m[7] * m[9] + m[4] * m[1] * m[11] - m[4] * m[3] * m[9] - m[8] * m[1] * m[7] + m[8] * m[3] * m[5];
    inv[15] = m[0] * m[5] * m[10] - m[0] * m[6] * m[9] - m[4] * m[1] * m[10] + m[4] * m[2] * m[9] + m[8] * m[1] * m[6] - m[8] * m[2] * m[5];

    const double det = m[0] * inv[0] + m[1] * inv[4] + m[2] * inv[8] + m[3] * inv[12];
    if (!std::isfinite(det) || std::abs(det) < 1e-12) {
        std::memset(invOut, 0, sizeof(invOut));
        invOut[0] = invOut[5] = invOut[10] = invOut[15] = 1.0f;
        return false;
    }
    const double invDet = 1.0 / det;
    for (size_t i = 0; i < 16u; ++i) {
        invOut[i] = static_cast<float>(inv[i] * invDet);
    }
    return true;
}

void TitanAtmosphere::Reset() noexcept {
    _turquinLut = {};
    _transmittanceLut = {};
    _multiScatterLut = {};
    _turquinReady = false;
    _staticLutsReady = false;
    _cachedTurbidity = -1.0f;
    _cachedRain = -1.0f;
    _cachedThunder = -1.0f;
    _cachedDimensionFlags = UINT32_MAX;
    _pending = {};
}

void TitanAtmosphere::CommitState() noexcept {
    if (!_pending.Valid) return;
    if (_pending.BuiltTurquin) {
        _turquinReady = true;
    }
    if (_pending.BuiltStaticLuts) {
        _staticLutsReady = true;
        _cachedTurbidity = _pending.Turbidity;
        _cachedRain = _pending.Rain;
        _cachedThunder = _pending.Thunder;
        _cachedDimensionFlags = _pending.DimensionFlags;
    }
    _pending = {};
}

void TitanAtmosphere::RollbackState() noexcept {
    _pending = {};
}

bool TitanAtmosphere::EnsurePrograms(LuisaShaderRuntime& luisa) {
    if (!_turquinProgram) _turquinProgram = luisa.Acquire(shaders::TurquinMultiScatterLutShaderDesc());
    if (!_transmittanceProgram) _transmittanceProgram = luisa.Acquire(shaders::AtmosphereTransmittanceShaderDesc());
    if (!_multiScatterProgram) _multiScatterProgram = luisa.Acquire(shaders::AtmosphereMultiScatterShaderDesc());
    if (!_skyViewProgram) _skyViewProgram = luisa.Acquire(shaders::AtmosphereSkyViewShaderDesc());
    if (!_aerialProgram) _aerialProgram = luisa.Acquire(shaders::AtmosphereAerialPerspectiveShaderDesc());
    return bool(_turquinProgram) && bool(_transmittanceProgram) && bool(_multiScatterProgram) &&
           bool(_skyViewProgram) && bool(_aerialProgram);
}

bool TitanAtmosphere::EnsurePersistentTextures(radray::gpu::Device& device) {
    using radray::gpu::TextureDimension;
    using radray::gpu::TextureFormat;
    using radray::gpu::TextureUse;
    const auto makeTex = [&](uint32_t w, uint32_t h, radray::IntrusivePtr<radray::GpuTexture>& dst) {
        if (dst) return true;
        auto created = radray::GpuTexture::Create(device, {
                                                              .Dim = TextureDimension::Dim2D,
                                                              .Width = w,
                                                              .Height = h,
                                                              .ArrayLayers = 1u,
                                                              .MipLevels = 1u,
                                                              .Format = TextureFormat::RGBA16_FLOAT,
                                                              .Usage = TextureUse::Resource | TextureUse::UnorderedAccess,
                                                          });
        if (!created) return false;
        dst = created.Release();
        return true;
    };
    return makeTex(kTurquinSize, kTurquinSize, _turquinLut) &&
           makeTex(kTransWidth, kTransHeight, _transmittanceLut) &&
           makeTex(kMultiScatterSize, kMultiScatterSize, _multiScatterLut);
}

bool TitanAtmosphere::Build(
    WorldGraph& graph,
    const CompiledWorldFrame& frame,
    float turbidity,
    TitanAtmosphereOutputs& out) {
    out = {};
    _pending = {};
    if (!EnsurePrograms(graph.Luisa) || !EnsurePersistentTextures(graph.Luisa.Device())) {
        RADRAY_ERR_LOG("Failed initializing Titan atmosphere shaders or persistent LUTs");
        return false;
    }

    shaders::TitanAtmosphereParams atmo{};
    atmo.SunDir[1] = 1.0f;
    atmo.SunIntensity = 10.0f;
    atmo.MoonDir[1] = -1.0f;
    atmo.MoonIntensity = 0.35f;
    atmo.PlanetRadiusKm = kPlanetRadiusKm;
    atmo.AtmosphereRadiusKm = kAtmosphereRadiusKm;
    atmo.CameraAltitudeKm = kDefaultAltitudeKm;
    atmo.Turbidity = std::clamp(turbidity, 0.1f, 10.0f);
    atmo.DimensionFlags = LUCIORA_DIM_OVERWORLD | LUCIORA_DIM_HAS_SKYLIGHT;

    float maxDistM = 512.0f;
    float invProj[16]{};
    float invViewRot[16]{};
    invProj[0] = invProj[5] = invProj[10] = invProj[15] = 1.0f;
    invViewRot[0] = invViewRot[5] = invViewRot[10] = invViewRot[15] = 1.0f;

    if (frame.Scene) {
        const auto& view = frame.Scene->View();
        (void)InvertMatrix4x4(view.projection, invProj);
        std::copy_n(view.inv_view_rotation, 16, invViewRot);
        if (view.fog_distances[3] > 32.0f && std::isfinite(view.fog_distances[3])) {
            maxDistM = std::clamp(view.fog_distances[3] * 1.25f, 128.0f, 1024.0f);
        }
        if (frame.Scene->HasEnvironment()) {
            const auto& env = frame.Scene->Environment();
            std::copy_n(env.sun_direction, 3, atmo.SunDir);
            std::copy_n(env.moon_direction, 3, atmo.MoonDir);
            atmo.RainLevel = env.rain_level;
            atmo.ThunderLevel = env.thunder_level;
            atmo.DimensionFlags = env.dimension_flags ? env.dimension_flags : uint32_t(LUCIORA_DIM_OVERWORLD | LUCIORA_DIM_HAS_SKYLIGHT);
            atmo.CameraMedium = static_cast<uint32_t>(env.camera_medium);
        }
    }

    const auto turquin = graph.Graph.ImportPersistentOwned(_turquinLut);
    const auto transmittance = graph.Graph.ImportPersistentOwned(_transmittanceLut);
    const auto multiScatter = graph.Graph.ImportPersistentOwned(_multiScatterLut);

    const bool buildTurquin = !_turquinReady;
    if (buildTurquin) {
        if (!AddLuisaComputePass(
                graph.Graph,
                "Titan.TurquinLUT",
                BindLuisaArgs(_turquinProgram, LuisaTextureInput{.Texture = turquin}),
                kTurquinSize, kTurquinSize, 1u)) {
            return false;
        }
        graph.Graph.MarkOutput(turquin);
    }

    const bool staticChanged =
        !_staticLutsReady ||
        std::abs(atmo.Turbidity - _cachedTurbidity) > 1e-3f ||
        std::abs(atmo.RainLevel - _cachedRain) > 1e-3f ||
        std::abs(atmo.ThunderLevel - _cachedThunder) > 1e-3f ||
        atmo.DimensionFlags != _cachedDimensionFlags;

    if (staticChanged) {
        if (!AddLuisaComputePass(
                graph.Graph,
                "Titan.AtmoTransmittance",
                BindLuisaArgs(_transmittanceProgram, atmo, LuisaTextureInput{.Texture = transmittance}),
                kTransWidth, kTransHeight, 1u)) {
            return false;
        }
        if (!AddLuisaComputePass(
                graph.Graph,
                "Titan.AtmoMultiScatter",
                BindLuisaArgs(_multiScatterProgram, atmo,
                              LuisaTextureInput{.Texture = transmittance},
                              LuisaTextureInput{.Texture = multiScatter}),
                kMultiScatterSize, kMultiScatterSize, 1u)) {
            return false;
        }
        graph.Graph.MarkOutput(transmittance);
        graph.Graph.MarkOutput(multiScatter);
    }

    using radray::gpu::TextureDimension;
    using radray::gpu::TextureFormat;
    using radray::gpu::TextureUse;
    const auto skyView = graph.Graph.CreateTexture({.Dim = TextureDimension::Dim2D,
                                                    .Width = kSkyViewWidth,
                                                    .Height = kSkyViewHeight,
                                                    .DepthOrArraySize = 1u,
                                                    .MipLevels = 1u,
                                                    .SampleCount = 1u,
                                                    .Format = TextureFormat::RGBA16_FLOAT,
                                                    .Usage = TextureUse::Resource | TextureUse::UnorderedAccess});
    const auto aerial3D = graph.Graph.CreateTexture({.Dim = TextureDimension::Dim3D,
                                                     .Width = kAerialSize,
                                                     .Height = kAerialSize,
                                                     .DepthOrArraySize = kAerialSize,
                                                     .MipLevels = 1u,
                                                     .SampleCount = 1u,
                                                     .Format = TextureFormat::RGBA16_FLOAT,
                                                     .Usage = TextureUse::Resource | TextureUse::UnorderedAccess});

    if (!AddLuisaComputePass(
            graph.Graph,
            "Titan.AtmoSkyView",
            BindLuisaArgs(_skyViewProgram, atmo,
                          LuisaTextureInput{.Texture = transmittance},
                          LuisaTextureInput{.Texture = multiScatter},
                          LuisaTextureInput{.Texture = skyView}),
            kSkyViewWidth, kSkyViewHeight, 1u)) {
        return false;
    }

    shaders::TitanAerialParams aerialParams{};
    std::copy_n(invProj, 16, aerialParams.InvProj);
    std::copy_n(invViewRot, 16, aerialParams.InvViewRot);
    aerialParams.Atmo = atmo;
    aerialParams.MaxDistKm = maxDistM * 0.001f;
    aerialParams.VolumeSize = kAerialSize;
    const LuisaTextureInput aerialOut{.Texture = aerial3D,
                                      .View = {.Dim = TextureDimension::Dim3D,
                                               .Range = radray::gpu::SubresourceRange::AllSub(),
                                               .Usage = radray::gpu::TextureViewUsage::UnorderedAccess}};
    if (!AddLuisaComputePass(
            graph.Graph,
            "Titan.AtmoAerial3D",
            BindLuisaArgs(_aerialProgram, aerialParams,
                          LuisaTextureInput{.Texture = transmittance},
                          LuisaTextureInput{.Texture = multiScatter},
                          aerialOut),
            kAerialSize, kAerialSize, kAerialSize)) {
        return false;
    }

    _pending.Valid = true;
    _pending.BuiltTurquin = buildTurquin;
    _pending.BuiltStaticLuts = staticChanged;
    _pending.Turbidity = atmo.Turbidity;
    _pending.Rain = atmo.RainLevel;
    _pending.Thunder = atmo.ThunderLevel;
    _pending.DimensionFlags = atmo.DimensionFlags;

    out.TurquinLut = turquin;
    out.TransmittanceLut = transmittance;
    out.MultiScatterLut = multiScatter;
    out.SkyViewLut = skyView;
    out.AerialPerspective3D = aerial3D;
    out.Params = atmo;
    out.AerialMaxDistM = maxDistM;
    return true;
}

}  // namespace luciora
