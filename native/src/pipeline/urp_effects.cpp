#include <luciora/pipeline/urp_effects.h>

#include <algorithm>
#include <cmath>
#include <span>
#include <utility>
#include <radray/logger.h>
#include <luciora/graph/world_view_globals.h>
#include <luciora/pipeline/urp_atmosphere.h>
#include <luciora/pipeline/urp_diagnostic.h>
#include <luciora/pipeline/urp_clusters.h>
#include <luciora/pipeline/urp_media.h>

namespace luciora {
namespace {
radray::RDGTextureHandle ScratchColor(WorldDraws& draws, radray::Rect area) {
    using radray::gpu::TextureUse;
    return draws.Graph.CreateTexture({.Dim = radray::gpu::TextureDimension::Dim2D,
                                      .Width = area.Width,
                                      .Height = area.Height,
                                      .DepthOrArraySize = 1,
                                      .MipLevels = 1,
                                      .SampleCount = 1,
                                      .Format = radray::gpu::TextureFormat::RGBA16_FLOAT,
                                      .Usage = TextureUse::RenderTarget | TextureUse::Resource});
}

radray::Rect Half(radray::Rect rect) {
    return {0, 0, (rect.Width + 1) / 2, (rect.Height + 1) / 2};
}

KernelPass::Binding Depth(std::string_view name, radray::RDGTextureHandle texture) {
    return {.Name = name, .Texture = texture, .View = {.Dim = radray::gpu::TextureDimension::Dim2D, .Range = {0, 1, 0, 1, radray::gpu::TextureAspect::Depth}}};
}

KernelPass::Binding View(WorldDraws& draws) {
    return {.Name = "PerView", .Buffer = draws.Imports.WorldViewBuffer(draws.Width, draws.Height)};
}
}  // namespace

UrpEffects::UrpEffects(SrpShaderLibrary& library, Programs programs, UrpShadows shadows, radray::gpu::Sampler* linear)
    : _indirect(library, linear), _shadows(std::move(shadows)), _library(library), _programs(programs), _linear(linear) {}

std::optional<UrpEffects> UrpEffects::Create(radray::gpu::Device& device, SrpShaderLibrary& library) {
    const auto* material = library.Builtin("luciora:urp_lighting");
    if (!material) return {};
    const auto* caster = material->Find("luciora:shadow_caster", 0);
    const Programs programs{material->Find("luciora:sky", 0), material->Find("luciora:cloud_volume", 0),
                            material->Find("luciora:bloom_down", 0),
                            material->Find("luciora:bloom_up", 0), material->Find("luciora:opaque_snapshot", 0),
                            material->Find("luciora:temporal", 0), material->Find("luciora:sky_probe", 0), material->Find("luciora:hi_z", 0), material->Find("luciora:local_lighting", 0)};
    for (const auto* kernel : {programs.Sky, programs.Clouds, programs.Down, programs.Up, programs.Snapshot, programs.Temporal, programs.SkyProbe, programs.HiZ, programs.Local})
        if (!kernel || !library.Layout(*kernel, 0)) return {};
    auto* linear = GetTextureSampler(device, 28, {0, 1, 1000.f, 1});
    const auto* transmission = material->Find("luciora:shadow_transmission", 0);
    if (!caster || !linear || !transmission) return {};
    auto shadows = UrpShadows::Create(library, *caster, *transmission);
    if (!shadows) return {};
    return UrpEffects(library, programs, std::move(*shadows), linear);
}

bool UrpEffects::Reflectance(WorldDraws& draws) {
    const auto& frame = draws.Input.Frame;
    if (!frame.terrain && !frame.draw_count && !frame.instance_count && (!draws.Shared.View || !draws.Shared.View->environment)) return true;
    auto& table = draws.Imports.GgxEnergy;
    if (table.IsValid()) return true;
    if (!_ggxEnergy) {
        using radray::gpu::TextureUse;
        const radray::GpuTextureDescriptor desc{.Dim = radray::gpu::TextureDimension::Dim2D, .Width = 194, .Height = 64, .Format = radray::gpu::TextureFormat::RGBA16_FLOAT, .Usage = TextureUse::UnorderedAccess | TextureUse::Resource};
        _ggxEnergy = radray::GpuTexture::Create(draws.Imports.Slot().GetDevice(), desc).Release();
        if (!_ggxEnergy) return false;
    }
    table = draws.Imports.Import(_ggxEnergy, true);
    // A cancelled graph never transitions the persistent image. Check submitted
    // state instead of setting a flag while recording the first frame.
    if (_ggxEnergy->GetSubmittedStates().UniformState() != radray::gpu::TextureSyncState::Undefined()) return true;
    const auto* kernel = _library.Builtin("luciora:urp_lighting")->Find("luciora:ggx_energy", 0);
    if (!kernel) return false;
    const KernelPass::Binding output{.Name = "Result", .Texture = table};
    auto integrate = KernelPass::Create(_library, *kernel, 0, {&output, 1});
    if (!integrate || !std::move(*integrate).AddCompute(draws.Graph, "Urp.GgxEnergy", {1, 64, 1})) return false;
    draws.Graph.MarkOutput(table);
    return true;
}

bool UrpEffects::PrepareWorld(WorldDraws& draws, const RendererConfig& config) {
    _resolved = false;
    auto& imports = draws.Imports;
    const auto* view = draws.Shared.View;
    const auto* terrain = draws.Input.Frame.terrain;
    const auto* batches = terrain && terrain->view_index < draws.Input.Views.size() ? draws.Input.Views[terrain->view_index].Draws : nullptr;
    const bool screen = (draws.Input.Frame.flags & LC_WORLD_MAIN) && view && view->environment && !(view->flags & LC_WORLD_VIEW_WIREFRAME) &&
                        draws.Area.Width == draws.Width && draws.Area.Height == draws.Height;
    const bool translucent = screen && batches && (terrain->stage_mask & ((1u << Translucent) | (1u << OitAccumulate))) && batches->Layers[Translucent].RecordCount;
    const bool reflection = translucent && config.WaterReflections;
    const bool refraction = translucent && config.WaterRefraction;
    const bool probe = screen && (reflection || config.SurfaceReflections || (refraction && view->medium == LC_WORLD_WATER)) &&
                       view->medium != LC_WORLD_DENSE_FOG && (view->environment == LC_WORLD_ENV_SURFACE || view->environment == LC_WORLD_ENV_END);
    using Effects = WorldLightingBindings;
    imports.Scene.ViewEffects = (config.SurfaceReflections ? Effects::SurfaceReflections : 0u) |
                                (reflection ? Effects::WaterReflections : 0u) |
                                (refraction ? Effects::WaterRefraction : 0u) |
                                (config.SoftParticles ? Effects::SoftParticles : 0u) |
                                (config.LensEffects ? Effects::Lens : 0u) | (probe ? Effects::SkyRadiance : 0u);
    if (screen && (_history || UrpDiagnostic::Motion(config.DebugView) || config.AmbientOcclusion > 0 || config.IndirectLight > 0 || config.SurfaceReflections)) {
        const UrpViewHistory& prior = _history ? *_history : _unresolvedView;
        _motion = prior.Reproject(draws);
        if (view->environment == LC_WORLD_ENV_SURFACE && batches && (terrain->stage_mask & (1u << Cutout)) && batches->Layers[Cutout].RecordCount) {
            imports.Scene.ViewEffects |= Effects::WindMotion;
            if (!_motion.Reset) {
                imports.Scene.PreviousSeconds = prior.View.seconds;
                imports.Scene.PreviousStorm = {UrpLighting::Rain(prior.View), prior.View.thunder};
                std::copy_n(_motion.Translation, 3, imports.Scene.PreviousOffset.begin());
            }
        }
        if (!_history) _unresolvedView.Remember(draws);
    }
    // Select and cull lights and casters before the first immutable per-view upload.
    const auto* volume = draws.Input.Frame.volume;
    const bool filters = config.SurfaceReflections && config.ColoredShadows && volume && volume->detail_words;
    const bool secondary = screen && (config.IndirectLight > 0 || filters) && UrpVisibility::Supports(terrain);
    const auto clusters = UrpClusters::Upload(draws, secondary);
    UrpShadows::SelectLocal(draws, config.LocalShadows);
    if (!Reflectance(draws) || !UrpRipples::Record(_library, draws, _waves, config.WaterInteractions) ||
        !_shadows.Record(draws, config.ColoredShadows) || !clusters.Record(_library, draws) ||
        !UrpAtmosphere::Record(_library, draws, _linear, _opticalColumns)) return false;
    imports.Scene.FogVolume = imports.GgxEnergy;
    imports.Scene.DepthPyramid = imports.GgxEnergy;
    return Probe(draws, probe);
}

bool UrpEffects::Media(WorldDraws& draws, const RasterPassPlan::Target& depth, const UrpVisibility& visibility) {
    // A subset of solid terrain is a conservative upper bound on the
    // visible range. Reuse it when the indirect cull already built it.
    auto bounds = visibility.Occluders;
    if (draws.Imports.Scene.FogStrength > 0 && visibility.Distance.IsValid() && !bounds.IsValid()) {
        const auto* reduce = _library.Builtin("luciora:urp_lighting")->Find("luciora:occluders", 0);
        if (!reduce) return false;
        bounds = UrpVisibility::ReduceDepth(_library, *reduce, draws.Graph, depth.Local->Handle, 8, true);
        if (!bounds.IsValid()) return false;
    }
    return UrpMedia::Record(_library, draws, _linear, _fogHistory, bounds);
}

bool UrpEffects::Sky(WorldDraws& draws, const RasterPassPlan::Target& color, const RasterPassPlan::Target& depth) {
    const auto view = View(draws);
    const auto& camera = *draws.Shared.View;
    const bool active = camera.environment == LC_WORLD_ENV_SURFACE && camera.medium == LC_WORLD_AIR && (camera.flags & LC_WORLD_VIEW_CLOUDS);
    auto volume = draws.Imports.GgxEnergy;
    auto support = volume;
    const KernelPass::Binding skyView{.Name = "UrpSkyView", .Texture = draws.Imports.Scene.SkyView};
    const KernelPass::Binding sampler{.Name = "LinearClampSampler", .Sampler = _linear};
    const auto sceneDepth = Depth("SceneDepth", depth.Local->Handle);
    if (active) {
        const auto area = Half({0, 0, draws.Width, draws.Height});
        if (!UrpHistory::Ensure(_cloudHistory, draws, area.Width, area.Height)) return false;
        auto& history = *_cloudHistory;
        auto settings = history.Reproject(draws);
        const auto delta = camera.seconds - history.View.seconds;
        if (std::abs(delta) > 1.f) settings.Reset = 1;
        settings.Translation[0] += 1.25f * delta;
        settings.Translation[2] += .625f * delta;
        volume = draws.Imports.Import(history.Images[history.Read ^ 1u], true);
        const auto previous = draws.Imports.Import(history.Images[history.Read]);
        const radray::array inputs{view, sceneDepth, skyView, sampler, KernelPass::Binding{.Name = "PreviousClouds", .Texture = previous}};
        using radray::gpu::TextureUse;
        support = draws.Graph.CreateTexture({.Dim = radray::gpu::TextureDimension::Dim2D, .Width = area.Width, .Height = area.Height, .DepthOrArraySize = 1, .MipLevels = 1, .SampleCount = 1,
                                             .Format = radray::gpu::TextureFormat::RG16_FLOAT, .Usage = TextureUse::RenderTarget | TextureUse::Resource});
        const radray::array outputs{KernelPass::Target{.Texture = volume, .Load = radray::gpu::LoadAction::DontCare},
                                    KernelPass::Target{.Texture = support, .Load = radray::gpu::LoadAction::DontCare}};
        auto clouds = KernelPass::Create(_library, *_programs.Clouds, 0, inputs, std::as_bytes(std::span{&settings, 1}));
        if (!clouds || !std::move(*clouds).AddFullscreenRaster(draws.Graph, "Urp.CloudVolume", area, outputs)) return false;
        history.Commit(draws, volume);
    } else {
        _cloudHistory.reset();
    }
    const auto& scene = draws.Imports.Scene;
    const auto* terrain = draws.Input.Frame.terrain;
    KernelPass::Binding bed{.Name = "BedAtlas"};
    if (terrain && (scene.ViewEffects & WorldLightingBindings::WaterBed)) {
        const auto& atlas = *terrain->atlas.texture;
        bed.Texture = draws.Imports.ImportSample(atlas);
        bed.View.Format = SamplingFormat(atlas.Desc.Format, true);
    }
    const auto variant = _programs.Sky->FindVariant(bed.Texture.IsValid() ? "RETURN_PATH=SUBMERGED" : "RETURN_PATH=BACKGROUND");
    if (!variant) return false;
    const radray::array skyInputs{view, bed, KernelPass::Binding{.Name = "UrpWaveField", .Texture = scene.WaveField},
                                  KernelPass::Binding{.Name = "UrpWorldVolume", .Buffer = scene.Volume, .Stride = sizeof(uint32_t)},
                                  KernelPass::Binding{.Name = "UrpLights", .Buffer = scene.Lights, .Stride = sizeof(lc_world_light)},
                                  KernelPass::Binding{.Name = "UrpLightGrid", .Buffer = scene.LightGrid, .Stride = sizeof(uint32_t)},
                                  KernelPass::Binding{.Name = "UrpShadowMap", .Texture = scene.ShadowMap},
                                  KernelPass::Binding{.Name = "UrpPointShadows", .Texture = scene.PointShadows},
                                  KernelPass::Binding{.Name = "UrpTransmission", .Texture = scene.Transmission},
                                  KernelPass::Binding{.Name = "UrpTransmissionMoment", .Texture = scene.TransmissionMoment},
                                  KernelPass::Binding{.Name = "UrpCloudExtinction", .Texture = scene.CloudExtinction},
                                  KernelPass::Binding{.Name = "UrpFogVolume", .Texture = draws.Imports.Scene.FogVolume},
                                  KernelPass::Binding{.Name = "CloudRadiance", .Texture = volume},
                                  KernelPass::Binding{.Name = "CloudSupport", .Texture = support}, sceneDepth, skyView, sampler};
    auto pass = KernelPass::Create(_library, *_programs.Sky, *variant, skyInputs);
    const KernelPass::Target target{.Texture = color.Local->Handle};
    return pass && std::move(*pass).AddFullscreenRaster(draws.Graph, "Urp.Atmosphere", draws.Area, {&target, 1});
}

bool UrpEffects::Light(WorldDraws& draws, RasterPassPlan::Target& color, const RasterPassPlan::Target& depth, const RendererConfig& config, UrpVisibility& visibility, bool atmosphere) {
    const bool scattering = config.AmbientOcclusion > 0 || config.IndirectLight > 0 || config.ContactShadows;
    const bool optics = (draws.Imports.Scene.ViewEffects & WorldLightingBindings::ScreenOptics) != 0;
    const bool pyramid = config.DebugView == UrpDebugView::HiZ || scattering || optics;
    // Only consumers that outlive opaque lighting need a frozen depth
    // copy. Soft particles and G-buffer diagnostics only read level zero.
    if (pyramid || config.SoftParticles || UrpDiagnostic::OpaqueDepth(config.DebugView)) {
        visibility.Hierarchy = UrpVisibility::ReduceDepth(_library, *_programs.HiZ, draws.Graph, depth.Local->Handle, 1, !pyramid);
        if (!visibility.Hierarchy.IsValid()) return false;
        if (optics || config.SoftParticles) draws.Imports.Scene.DepthPyramid = visibility.Hierarchy;
    }
    if (visibility.Distance.IsValid()) {
        const auto& scene = draws.Imports.Scene;
        const auto view = View(draws);
        const auto distances = visibility.Hierarchy.IsValid()
                                   ? KernelPass::Binding{.Name = "DepthPyramid", .Texture = visibility.Hierarchy}
                                   : KernelPass::Binding{.Name = "DepthPyramid", .Texture = depth.Local->Handle,
                                                         .View = {.Dim = radray::gpu::TextureDimension::Dim2D, .Range = {0, 1, 0, 1, radray::gpu::TextureAspect::Depth}}};
        const radray::array lighting{view, KernelPass::Binding{.Name = "SceneColor", .Texture = color.Local->Handle},
                                     KernelPass::Binding{.Name = "UrpShadowMap", .Texture = scene.ShadowMap},
                                     KernelPass::Binding{.Name = "UrpCloudExtinction", .Texture = scene.CloudExtinction},
                                     KernelPass::Binding{.Name = "UrpTransmission", .Texture = scene.Transmission},
                                     KernelPass::Binding{.Name = "UrpTransmissionMoment", .Texture = scene.TransmissionMoment},
                                     KernelPass::Binding{.Name = "UrpWaveField", .Texture = scene.WaveField},
                                     KernelPass::Binding{.Name = "UrpPointShadows", .Texture = scene.PointShadows},
                                     KernelPass::Binding{.Name = "UrpSkyView", .Texture = scene.SkyView},
                                     KernelPass::Binding{.Name = "UrpFogVolume", .Texture = scene.FogVolume},
                                     KernelPass::Binding{.Name = "UrpGgxEnergy", .Texture = draws.Imports.GgxEnergy},
                                     KernelPass::Binding{.Name = "UrpAerialLut", .Texture = scene.Aerial},
                                     KernelPass::Binding{.Name = "LinearClampSampler", .Sampler = _linear}, distances,
                                     KernelPass::Binding{.Name = "Shading", .Texture = visibility.Shading},
                                     KernelPass::Binding{.Name = "BaseReflectance", .Texture = visibility.BaseReflectance},
                                     KernelPass::Binding{.Name = "SurfaceDistance", .Texture = visibility.Distance},
                                     KernelPass::Binding{.Name = "UrpLights", .Buffer = scene.Lights, .Stride = sizeof(lc_world_light)},
                                     KernelPass::Binding{.Name = "UrpWorldVolume", .Buffer = scene.Volume, .Stride = sizeof(uint32_t)},
                                     KernelPass::Binding{.Name = "UrpLightGrid", .Buffer = scene.LightGrid, .Stride = sizeof(uint32_t)}};
        const bool indirect = config.AmbientOcclusion > 0 || config.IndirectLight > 0 || config.SurfaceReflections;
        const auto variant = _programs.Local->FindVariant(indirect
            ? (config.ContactShadows ? "RESOLVE=INDIRECT_CONTACT" : "RESOLVE=INDIRECT")
            : (config.ContactShadows ? "RESOLVE=DIRECT_CONTACT" : "RESOLVE=DIRECT"));
        if (!variant) return false;
        auto shade = KernelPass::Create(_library, *_programs.Local, *variant, lighting);
        auto* lit = draws.Local(radray::gpu::TextureFormat::RGBA16_FLOAT, radray::gpu::TextureUse::RenderTarget | radray::gpu::TextureUse::Resource);
        const KernelPass::Target target{.Texture = lit->Handle, .Load = radray::gpu::LoadAction::DontCare};
        if (!shade || !std::move(*shade).AddFullscreenRaster(draws.Graph, scene.LightCount ? "Urp.LocalLighting" : "Urp.TerrainLighting", draws.Area, {&target, 1})) return false;
        color.Local = lit;
    }
    // Keep the eye path out of reflected radiance and diffuse history.
    // Sky and clouds composite over the final attenuated opaque surface.
    if (!_indirect.Record(draws, color, depth, config, visibility)) return false;
    return !atmosphere || Sky(draws, color, depth);
}

bool UrpEffects::Motes(WorldDraws& draws, const RasterPassPlan::Target& color, const RasterPassPlan::Target& depth, radray::RDGTextureHandle velocity) const {
    const auto& camera = *draws.Shared.View;
    if (!(camera.flags & LC_WORLD_VIEW_MOTES) || camera.medium == LC_WORLD_DENSE_FOG) return true;
    const auto view = View(draws);
    const auto* material = _library.Builtin("luciora:urp_lighting");
    const bool motion = velocity.IsValid();
    const radray::array outputs{KernelPass::Target{.Texture = color.Local->Handle},
                                KernelPass::Target{.Texture = draws.Imports.Scene.OpaqueScene},
                                KernelPass::Target{.Texture = velocity}};
    const std::span targets{outputs.data(), motion ? 3u : 1u};
    const KernelPass::Target z{.Texture = depth.Local->Handle};
    const auto& scene = draws.Imports.Scene;
    const radray::array inputs{view, KernelPass::Binding{.Name = "LinearClampSampler", .Sampler = _linear},
                               KernelPass::Binding{.Name = "UrpWorldVolume", .Buffer = scene.Volume, .Stride = sizeof(uint32_t)},
                               KernelPass::Binding{.Name = "UrpWaveField", .Texture = scene.WaveField},
                               KernelPass::Binding{.Name = "UrpLights", .Buffer = scene.Lights, .Stride = sizeof(lc_world_light)},
                               KernelPass::Binding{.Name = "UrpLightGrid", .Buffer = scene.LightGrid, .Stride = sizeof(uint32_t)},
                               KernelPass::Binding{.Name = "UrpShadowMap", .Texture = scene.ShadowMap},
                               KernelPass::Binding{.Name = "UrpPointShadows", .Texture = scene.PointShadows},
                               KernelPass::Binding{.Name = "UrpTransmission", .Texture = scene.Transmission},
                               KernelPass::Binding{.Name = "UrpTransmissionMoment", .Texture = scene.TransmissionMoment},
                               KernelPass::Binding{.Name = "UrpCloudExtinction", .Texture = scene.CloudExtinction},
                               KernelPass::Binding{.Name = "UrpSkyView", .Texture = scene.SkyView},
                               KernelPass::Binding{.Name = "UrpAerialLut", .Texture = scene.Aerial},
                               KernelPass::Binding{.Name = "UrpFogVolume", .Texture = scene.FogVolume}};
    if (const auto* volume = draws.Input.Frame.volume; volume && volume->bubble_count) {
        const auto* kernel = material->Find(motion ? "luciora:motion_bubbles" : "luciora:bubbles", 0);
        if (!kernel) return false;
        auto bubbles = KernelPass::Create(_library, *kernel, 0, inputs);
        const auto streams = (camera.flags & LC_WORLD_VIEW_FEWER_MOTES) ? 4u : 12u;
        if (!bubbles || !std::move(*bubbles).AddProceduralRaster(draws.Graph, "Urp.Bubbles", draws.Area, targets, &z, 6, streams * volume->bubble_count)) return false;
    }
    const auto* kernel = material->Find(motion ? "luciora:motion_motes" : "luciora:motes", 0);
    if (!kernel) return false;
    auto pass = KernelPass::Create(_library, *kernel, 0, inputs);
    return pass && std::move(*pass).AddProceduralRaster(draws.Graph, "Urp.Motes", draws.Area, targets, &z, 6, 13 * 13 * 13);
}

bool UrpEffects::Probe(WorldDraws& draws, bool enabled) const {
    const auto view = View(draws);
    if (!enabled) {
        draws.Imports.Scene.SkyProbe = draws.Imports.Scene.SkyView;
        return true;
    }
    const uint32_t extent = std::clamp((draws.Height + 63u) / 64u * 16u, 160u, 320u);
    // All levels share one UAV allocation. Placed textures with render
    // target usage would require separate attachment initialization at
    // every level before the first full-chain sampling view is bound.
    using radray::gpu::TextureUse;
    draws.Imports.Scene.SkyProbe = draws.Graph.CreateTexture({.Dim = radray::gpu::TextureDimension::Dim2D,
                                                              .Width = extent, .Height = extent, .DepthOrArraySize = 1,
                                                              .MipLevels = UrpAtmosphere::kProbeLevels, .SampleCount = 1,
                                                              .Format = radray::gpu::TextureFormat::RGBA16_FLOAT,
                                                              .Usage = TextureUse::Resource | TextureUse::UnorderedAccess});
    const KernelPass::Binding probe{.Name = "SkyDisk", .Texture = draws.Imports.Scene.SkyProbe,
        .View = {.Dim = radray::gpu::TextureDimension::Dim2D, .Range = {0, 1, 0, 1, radray::gpu::TextureAspect::Color}}};
    const radray::array skyInputs{view, probe, KernelPass::Binding{.Name = "UrpSkyView", .Texture = draws.Imports.Scene.SkyView},
                                  KernelPass::Binding{.Name = "LinearClampSampler", .Sampler = _linear}};
    auto environment = KernelPass::Create(_library, *_programs.SkyProbe, 0, skyInputs);
    const auto* prefilter = _library.Builtin("luciora:urp_lighting")->Find("luciora:prefilter_sky", 0);
    return prefilter && environment && std::move(*environment).AddCompute(draws.Graph, "Urp.SkyProbe", {extent / 8, extent / 8, 1}) &&
           UrpAtmosphere::Prefilter(_library, *prefilter, draws.Graph, probe.Texture, view.Buffer, _linear);
}

bool UrpEffects::Snapshot(WorldDraws& draws, const RasterPassPlan::Target& color, const RasterPassPlan::Target& depth, bool enabled) const {
    const auto view = View(draws);
    // Translucent geometry samples a separate image so a tiled OIT stage never reads its active attachment.
    if (!enabled) {
        draws.Imports.Scene.OpaqueScene = draws.Imports.GgxEnergy;
        return true;
    }
    const auto area = draws.Area;
    draws.Imports.Scene.OpaqueScene = ScratchColor(draws, area);
    const KernelPass::Target target{.Texture = draws.Imports.Scene.OpaqueScene, .Load = radray::gpu::LoadAction::DontCare};
    const radray::array bindings{view, Depth("SceneDepth", depth.Local->Handle),
                                 KernelPass::Binding{.Name = "SceneColor", .Texture = color.Local->Handle}};
    auto pass = KernelPass::Create(_library, *_programs.Snapshot, 0, bindings);
    return pass && std::move(*pass).AddFullscreenRaster(draws.Graph, "Urp.OpaqueSnapshot", area, {&target, 1});
}

bool UrpEffects::Resolved() const noexcept { return _resolved; }

bool UrpEffects::UseTemporal(WorldDraws& draws, const RendererConfig& config, uint32_t width, uint32_t height) {
    const auto* view = draws.Shared.View;
    const auto& frame = draws.Input.Frame;
    if (!view || !view->environment || config.DebugView != UrpDebugView::Off || !config.AntiAliasing || !config.TemporalAntiAliasing ||
        (view->flags & LC_WORLD_VIEW_WIREFRAME) || view->medium == LC_WORLD_DENSE_FOG ||
        frame.color.mip || frame.color.layer || !(frame.flags & LC_WORLD_CLEAR) || std::abs(view->projection[11]) < .001f ||
        draws.Area.Width != draws.Width || draws.Area.Height != draws.Height) {
        _history.reset();
        return false;
    }
    if (UrpHistory::Ensure(_history, draws, width, height)) return true;
    RADRAY_WARN_LOG("URP temporal history allocation failed, falling back to spatial filtering");
    return false;
}

const TemporalReprojection& UrpEffects::MotionFrame() const noexcept { return _motion; }

bool UrpEffects::ResolveTemporal(WorldDraws& draws, RasterPassPlan::Target& color, RasterPassPlan::Target& depth, radray::RDGTextureHandle velocity, float sharpness) {
    auto& history = *_history;
    const auto& settings = MotionFrame();
    const auto read = draws.Imports.Import(history.Images[history.Read]);
    const auto write = draws.Imports.Import(history.Images[history.Read ^ 1u], true);
    const radray::array inputs{View(draws), Depth("SceneDepth", depth.Local->Handle),
                               KernelPass::Binding{.Name = "SceneColor", .Texture = color.Local->Handle},
                               KernelPass::Binding{.Name = "PreviousScene", .Texture = read},
                               KernelPass::Binding{.Name = "MotionVectors", .Texture = velocity},
                               KernelPass::Binding{.Name = "OpaqueBefore", .Texture = draws.Imports.Scene.OpaqueScene}};
    const auto* material = _library.Builtin("luciora:urp_lighting");
    if (!material) return false;
    const auto& extent = history.Images[0]->GetDesc();
    const bool upscale = draws.Width != extent.Width || draws.Height != extent.Height;
    const auto* kernel = upscale ? material->Find("luciora:taau", 0) : _programs.Temporal;
    if (!kernel) return false;
    auto pass = KernelPass::Create(_library, *kernel, 0, inputs, std::as_bytes(std::span{&settings, 1}));
    using radray::gpu::LoadAction;
    using radray::gpu::TextureUse;
    // The input view and velocity remain at raster resolution. Every subsequent overlay
    // and continued view-model invocation consumes the presentation-sized colour and Z.
    draws.Width = extent.Width;
    draws.Height = extent.Height;
    draws.Area = {0, 0, draws.Width, draws.Height};
    KernelPass::Target resolvedDepth{};
    if (upscale) {
        depth.Local = draws.Local(radray::gpu::TextureFormat::D32_FLOAT, TextureUse::DepthStencilWrite | TextureUse::DepthStencilRead | TextureUse::Resource);
        resolvedDepth = {.Texture = depth.Local->Handle, .Load = LoadAction::DontCare};
    }
    auto* resolved = draws.Local(radray::gpu::TextureFormat::RGBA16_FLOAT, TextureUse::RenderTarget | TextureUse::Resource);
    const radray::array targets{KernelPass::Target{.Texture = resolved->Handle, .Load = LoadAction::DontCare},
                                KernelPass::Target{.Texture = write, .Load = LoadAction::DontCare}};
    if (!pass || !std::move(*pass).AddFullscreenRaster(draws.Graph, upscale ? "Urp.TAAU" : "Urp.TemporalResolve", draws.Area, targets, upscale ? &resolvedDepth : nullptr)) return false;
    history.Commit(draws, write);
    _resolved = true;
    color.Local = resolved;
    if (sharpness > 0.f) {
        const auto* sharpen = material->Find("luciora:rcas", 0);
        if (!sharpen) return false;
        const KernelPass::Binding radiance{.Name = "Reconstructed", .Texture = resolved->Handle};
        const radray::array params{sharpness, 0.f, 0.f, 0.f};
        auto detail = KernelPass::Create(_library, *sharpen, 0, {&radiance, 1}, std::as_bytes(std::span{params}));
        color.Local = draws.Local(radray::gpu::TextureFormat::RGBA16_FLOAT, TextureUse::RenderTarget | TextureUse::Resource);
        const KernelPass::Target dst{.Texture = color.Local->Handle, .Load = LoadAction::DontCare};
        if (!detail || !std::move(*detail).AddFullscreenRaster(draws.Graph, "Urp.RCAS", draws.Area, {&dst, 1})) return false;
    }
    return true;
}

bool UrpEffects::Lens(WorldDraws& draws, RasterPassPlan::Target& color, const RasterPassPlan::Target& depth, const RendererConfig& config) const {
    const auto& frame = draws.Input.Frame;
    const auto& eye = *draws.Shared.View;
    const bool water = config.LensEffects && (eye.lens_water > 0.f || std::abs(eye.surface_y) < .18f);
    const bool heat = config.HeatHaze && eye.medium == LC_WORLD_AIR && std::ranges::any_of(std::span{frame.lights, frame.light_count}, [](const lc_world_light& source) {
                          const auto& p = source.position;
                          return (source.flags & LC_LIGHT_LAVA) && p[0] * p[0] + p[1] * p[1] + p[2] * p[2] < 32.f * 32.f;
                      });
    if (!heat && !water && !eye.immersion && eye.darkness <= 0.f && eye.blindness <= 0.f) return true;
    const auto* material = _library.Builtin("luciora:urp_lighting");
    if (!material) return false;
    using radray::gpu::LoadAction;
    using radray::gpu::TextureUse;
    auto view = View(draws);
    auto z = Depth("SceneDepth", depth.Local->Handle);
    radray::RDGTextureHandle gradient;
    if (heat) {
        const auto* plume = material->Find("luciora:heat", 0);
        if (!plume) return false;
        const auto grid = Half(draws.Area);
        gradient = draws.Graph.CreateTexture({.Dim = radray::gpu::TextureDimension::Dim2D, .Width = grid.Width, .Height = grid.Height, .DepthOrArraySize = 1, .MipLevels = 1, .SampleCount = 1, .Format = radray::gpu::TextureFormat::RG16_FLOAT, .Usage = TextureUse::RenderTarget | TextureUse::Resource});
        const radray::array inputs{view, z, KernelPass::Binding{.Name = "UrpLights", .Buffer = draws.Imports.Scene.Lights, .Stride = sizeof(lc_world_light)}};
        auto pass = KernelPass::Create(_library, *plume, 0, inputs);
        const KernelPass::Target target{.Texture = gradient, .Load = LoadAction::Clear};
        if (!pass || !std::move(*pass).AddProceduralRaster(draws.Graph, "Urp.ThermalGradient", grid, {&target, 1}, nullptr, 6, frame.light_count)) return false;
    }
    const auto* lens = material->Find("luciora:lens", 0);
    if (!lens) return false;
    const auto variant = lens->FindVariant(heat ? "HEAT=ON" : "HEAT=OFF");
    if (!variant) return false;
    const radray::array inputs{view, z, KernelPass::Binding{.Name = "UrpWaveField", .Texture = draws.Imports.Scene.WaveField},
                               KernelPass::Binding{.Name = "UrpWorldVolume", .Buffer = draws.Imports.Scene.Volume, .Stride = sizeof(uint32_t)},
                               KernelPass::Binding{.Name = "Radiance", .Texture = color.Local->Handle},
                               KernelPass::Binding{.Name = "Heat", .Texture = gradient}, KernelPass::Binding{.Name = "LinearClampSampler", .Sampler = _linear}};
    auto pass = KernelPass::Create(_library, *lens, *variant, inputs);
    auto* resolved = draws.Local(radray::gpu::TextureFormat::RGBA16_FLOAT, TextureUse::RenderTarget | TextureUse::Resource);
    const KernelPass::Target output{.Texture = resolved->Handle, .Load = LoadAction::DontCare};
    if (!pass || !std::move(*pass).AddFullscreenRaster(draws.Graph, "Urp.Lens", draws.Area, {&output, 1})) return false;
    color.Local = resolved;
    return true;
}

bool UrpEffects::Meter(WorldDraws& draws, const RasterPassPlan::Target& color, bool enabled) {
    auto& exposure = draws.Shared.Output.Exposure;
    if (!enabled) {
        exposure = {};
        _exposure.reset();
        return true;
    }
    if (!_exposure) _exposure = UrpExposure::Create(draws.Imports.Slot().GetDevice());
    if (!_exposure) return false;
    exposure = _exposure->Meter(_library, draws, color.Local->Handle);
    return exposure.IsValid();
}

bool UrpEffects::Bloom(WorldDraws& draws, const RasterPassPlan::Target& color, float strength) const {
    if (strength == 0.f) return true;
    struct Level {
        radray::RDGTextureHandle Texture;
        radray::Rect Area;
    };
    // Level zero is always the linear scene. Blend into it after view-model lighting and before overlays and tone mapping.
    radray::array<Level, 6> levels{};
    levels[0] = {color.Local->Handle, draws.Area};
    auto filter = [&](const Level& source, const Level& destination, uint32_t stage, float intensity) {
        const bool up = stage == 2;
        const radray::array bindings{KernelPass::Binding{.Name = "Radiance", .Texture = source.Texture},
                                     KernelPass::Binding{.Name = "LinearClampSampler", .Sampler = _linear}};
        struct Settings {
            float InvWidth, InvHeight, Intensity;
            uint32_t Stage;
        };
        const auto area = destination.Area;
        const Settings settings{1.f / float(area.Width), 1.f / float(area.Height), intensity, stage};
        auto pass = KernelPass::Create(_library, up ? *_programs.Up : *_programs.Down, 0, bindings, std::as_bytes(std::span{&settings, 1}));
        using radray::gpu::LoadAction;
        const KernelPass::Target target{.Texture = destination.Texture, .Load = up ? LoadAction::Load : LoadAction::DontCare};
        return pass && std::move(*pass).AddFullscreenRaster(draws.Graph, up ? "Urp.BloomUp" : "Urp.BloomDown", area, {&target, 1});
    };
    size_t last = 0;
    while (last + 1 < levels.size() && std::min(levels[last].Area.Width, levels[last].Area.Height) > 4) {
        const auto area = Half(levels[last].Area);
        levels[last + 1] = {ScratchColor(draws, area), area};
        if (!filter(levels[last], levels[last + 1], last == 0 ? 0 : 1, 1.f)) return false;
        ++last;
    }
    for (size_t i = last; i > 0; --i) {
        if (!filter(levels[i], levels[i - 1], 2, i == 1 ? .085f * strength : .74f)) return false;
    }
    return true;
}
}  // namespace luciora
