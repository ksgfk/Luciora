#include <luciora/pipeline/urp_indirect.h>

#include <luciora/pipeline/kernel_pass.h>

namespace luciora {
UrpIndirect::UrpIndirect(SrpShaderLibrary& library, radray::gpu::Sampler* linear) : _library(library), _linear(linear) {}

bool UrpIndirect::Record(WorldDraws& draws, RasterPassPlan::Target& color, const RasterPassPlan::Target& depth, const RendererConfig& config,
                         UrpVisibility& visibility) {
    const bool packed = visibility.Distance.IsValid();
    const bool indirect = config.IndirectLight > 0 && packed;
    const bool trace = config.AmbientOcclusion > 0 || indirect;
    const bool reflections = config.SurfaceReflections && packed;
    if (!reflections) _reflections.reset();
    if (!indirect) _radiance.reset();
    if (!trace) {
        _irradiance.reset();
        _visibility.reset();
        if (!reflections) return true;
    }
    using radray::gpu::LoadAction;
    using radray::gpu::TextureUse;
    const auto* programs = _library.Builtin("luciora:urp_lighting");
    if (!programs) return false;
    auto& imports = draws.Imports;
    const auto scene = color.Local->Handle;
    const auto pyramid = visibility.Hierarchy;
    const auto sample = [](std::string_view name, radray::RDGTextureHandle texture) {
        return KernelPass::Binding{.Name = name, .Texture = texture};
    };
    const auto z = [](std::string_view name, radray::RDGTextureHandle texture) {
        return KernelPass::Binding{.Name = name, .Texture = texture, .View = {.Dim = radray::gpu::TextureDimension::Dim2D, .Range = {0, 1, 0, 1, radray::gpu::TextureAspect::Depth}}};
    };
    const KernelPass::Binding view{.Name = "PerView", .Buffer = imports.WorldViewBuffer(draws.Width, draws.Height)};
    const auto sceneColor = sample("SceneColor", scene);
    const KernelPass::Binding volume{.Name = "UrpWorldVolume", .Buffer = imports.Scene.Volume, .Stride = sizeof(uint32_t)};
    const auto shading = sample("Shading", packed ? visibility.Shading : pyramid);
    const auto distance = sample("SurfaceDistance", packed ? visibility.Distance : pyramid);
    const auto hierarchy = sample("DepthPyramid", pyramid);
    auto previousRadiance = scene;
    uint32_t resetRadiance = 1;
    if (indirect) {
        // Capture the pre-bounce HDR sample. Feeding the integrated result back every frame would
        // recursively amplify bright emissive hits instead of tracing a single diffuse bounce.
        if (!UrpHistory::Ensure(_radiance, draws, draws.Width, draws.Height)) return false;
        const auto* snapshot = programs->Find("luciora:opaque_snapshot", 0);
        if (!snapshot) return false;
        previousRadiance = imports.Import(_radiance->Images[_radiance->Read]);
        resetRadiance = _radiance->Reproject(draws).Reset;
        const auto current = imports.Import(_radiance->Images[_radiance->Read ^ 1u], true);
        const radray::array inputs{view, z("SceneDepth", depth.Local->Handle), sceneColor};
        auto pass = KernelPass::Create(_library, *snapshot, 0, inputs);
        const KernelPass::Target target{.Texture = current, .Load = LoadAction::DontCare};
        if (!pass || !std::move(*pass).AddFullscreenRaster(draws.Graph, "Urp.RadianceHistory", draws.Area, {&target, 1})) return false;
        _radiance->Commit(draws, current);
    }

    auto light = scene, meta = scene;
    if (trace) {
        const auto* shader = programs->Find("luciora:scattering", 0);
        const radray::Rect half{0, 0, (draws.Width + 1) / 2, (draws.Height + 1) / 2};
        if (!shader || !UrpHistory::Ensure(_irradiance, draws, half.Width, half.Height) || !UrpHistory::Ensure(_visibility, draws, half.Width, half.Height)) return false;
        const auto previousLight = imports.Import(_irradiance->Images[_irradiance->Read]);
        const auto previousSurface = imports.Import(_visibility->Images[_visibility->Read]);
        light = imports.Import(_irradiance->Images[_irradiance->Read ^ 1u], true);
        meta = imports.Import(_visibility->Images[_visibility->Read ^ 1u], true);
        const radray::array inputs{view, sceneColor, hierarchy, shading, distance, volume, sample("PreviousIrradiance", previousLight),
                                   sample("PreviousVisibility", previousSurface), sample("PreviousRadiance", previousRadiance)};
        struct Parameters {
            TemporalReprojection Reprojection;
            float Occlusion, Bounce;
            uint32_t Packed, ResetRadiance;
        };
        const Parameters params{_irradiance->Reproject(draws), config.AmbientOcclusion, config.IndirectLight, packed, resetRadiance};
        auto pass = KernelPass::Create(_library, *shader, 0, inputs, std::as_bytes(std::span{&params, 1}));
        const radray::array targets{KernelPass::Target{.Texture = light, .Load = LoadAction::DontCare},
                                    KernelPass::Target{.Texture = meta, .Load = LoadAction::DontCare}};
        if (!pass || !std::move(*pass).AddFullscreenRaster(draws.Graph, "Urp.GtaoAndSsgi", half, targets)) return false;
        visibility.Irradiance = light;
        visibility.Occlusion = meta;
        _irradiance->Commit(draws, light);
        _visibility->Commit(draws, meta);
    }
    auto reflected = scene;
    if (reflections) {
        if (!UrpHistory::Ensure(_reflections, draws, draws.Width, draws.Height)) return false;
        const auto* reflection = programs->Find("luciora:reflections", 0);
        if (!reflection) return false;
        const auto previous = imports.Import(_reflections->Images[_reflections->Read]);
        reflected = imports.Import(_reflections->Images[_reflections->Read ^ 1u], true);
        const auto reprojection = _reflections->Reproject(draws);
        const radray::array bindings{view, sceneColor, shading, distance, volume, sample("UrpDepthPyramid", pyramid),
                                     sample("BaseReflectance", visibility.BaseReflectance), sample("UrpGgxEnergy", imports.GgxEnergy),
                                     sample("UrpSkyProbe", imports.Scene.SkyProbe), sample("PreviousReflection", previous),
                                     KernelPass::Binding{.Name = "LinearClampSampler", .Sampler = _linear}};
        auto specular = KernelPass::Create(_library, *reflection, 0, bindings, std::as_bytes(std::span{&reprojection, 1}));
        const KernelPass::Target target{.Texture = reflected, .Load = LoadAction::DontCare};
        if (!specular || !std::move(*specular).AddFullscreenRaster(draws.Graph, "Urp.GlossyReflections", draws.Area, {&target, 1})) return false;
        visibility.Reflection = reflected;
        _reflections->Commit(draws, reflected);
    }
    const auto* integrate = programs->Find("luciora:integrate_light", 0);
    if (!integrate) return false;
    const radray::array inputs{view, sceneColor, hierarchy, shading, distance, sample("BaseReflectance", packed ? visibility.BaseReflectance : pyramid),
                               sample("Reflections", reflected), sample("Irradiance", light), sample("Visibility", meta),
                               sample("UrpSkyView", imports.Scene.SkyView), sample("UrpAerialLut", imports.Scene.Aerial),
                               sample("UrpWaveField", imports.Scene.WaveField), sample("UrpFogVolume", imports.Scene.FogVolume),
                               volume,
                               sample("UrpGgxEnergy", packed ? imports.GgxEnergy : pyramid), KernelPass::Binding{.Name = "LinearClampSampler", .Sampler = _linear}};
    struct Strength {
        float Occlusion, Bounce;
        uint32_t Packed, Padding;
    };
    const Strength strength{config.AmbientOcclusion, indirect ? config.IndirectLight : 0.f, packed, 0};
    auto pass = KernelPass::Create(_library, *integrate, 0, inputs, std::as_bytes(std::span{&strength, 1}));
    auto* resolved = draws.Local(radray::gpu::TextureFormat::RGBA16_FLOAT, TextureUse::RenderTarget | TextureUse::Resource);
    const KernelPass::Target target{.Texture = resolved->Handle, .Load = LoadAction::DontCare};
    if (!pass || !std::move(*pass).AddFullscreenRaster(draws.Graph, "Urp.IndirectResolve", draws.Area, {&target, 1})) return false;
    color.Local = resolved;
    return true;
}
}  // namespace luciora
