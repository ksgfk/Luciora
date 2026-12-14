#include <luciora/pipeline/urp_diagnostic.h>

#include <span>
#include <utility>
#include <luciora/pipeline/kernel_pass.h>

namespace luciora {
bool UrpDiagnostic::Motion(UrpDebugView mode) {
    return mode == UrpDebugView::MotionVectors || mode == UrpDebugView::ReactiveMask;
}

bool UrpDiagnostic::OpaqueDepth(UrpDebugView mode) {
    return mode == UrpDebugView::Albedo || mode == UrpDebugView::Normal || mode == UrpDebugView::RoughnessF0 || mode == UrpDebugView::Shadows ||
           mode == UrpDebugView::WaterDepth || mode == UrpDebugView::SkyLight || mode == UrpDebugView::BlockLight;
}

bool UrpDiagnostic::Water(WorldDraws& draws, const RasterPassPlan::Target& depth, UrpVisibility& visibility) {
    using radray::gpu::TextureUse;
    auto* mask = draws.Local(radray::gpu::TextureFormat::R8_UNORM, TextureUse::RenderTarget | TextureUse::Resource);
    auto* pass = draws.Begin("Urp.WaterCoverage", {.Clear = 1, .Local = mask}, &depth);
    if (!pass) return false;
    const auto* terrain = draws.Input.Frame.terrain;
    const auto layer = terrain && (terrain->stage_mask & (1u << OitBounds)) ? OitBounds : Translucent;
    if (!draws.Terrain(*pass, layer, WorldDraws::TerrainOutput::Water)) return false;
    draws.Record(*pass);
    visibility.Water = mask->Handle;
    return true;
}

bool UrpDiagnostic::Record(SrpShaderLibrary& library, WorldDraws& draws, RasterPassPlan::Target& color, radray::RDGTextureHandle composite,
                           radray::RDGTextureHandle depth, const UrpVisibility& visibility, UrpDebugView mode) {
    using radray::gpu::TextureUse;
    const auto* programs = library.Builtin("luciora:urp_lighting");
    const auto* kernel = programs ? programs->Find("luciora:diagnostic", 0) : nullptr;
    if (!kernel) return false;
    auto& imports = draws.Imports;
    auto source = visibility.Shading;
    auto auxiliary = visibility.Distance;
    switch (mode) {
        case UrpDebugView::Off: return true;
        case UrpDebugView::Albedo: source = visibility.BaseReflectance; break;
        case UrpDebugView::Normal:
        case UrpDebugView::WaterDepth:
        case UrpDebugView::SkyLight:
        case UrpDebugView::BlockLight:
        case UrpDebugView::Shadows: break;
        case UrpDebugView::RoughnessF0:
            if (visibility.BaseReflectance.IsValid()) composite = visibility.BaseReflectance;
            break;
        case UrpDebugView::MotionVectors:
        case UrpDebugView::ReactiveMask:
            source = visibility.Motion;
            auxiliary = imports.Scene.OpaqueScene;
            break;
        case UrpDebugView::ClusteredLights: source = composite; break;
        case UrpDebugView::Gtao:
        case UrpDebugView::BentNormal: source = visibility.Occlusion; break;
        case UrpDebugView::Ssgi: source = visibility.Irradiance; break;
        case UrpDebugView::Ssr: source = visibility.Reflection; break;
        case UrpDebugView::WaterMask: source = visibility.Water; break;
        case UrpDebugView::HiZ: source = visibility.Hierarchy; break;
        case UrpDebugView::Froxels: source = imports.Scene.FogStrength > 0 ? imports.Scene.FogVolume : radray::RDGTextureHandle{}; break;
    }
    auto* target = draws.Local(radray::gpu::TextureFormat::RGBA16_FLOAT, TextureUse::RenderTarget | TextureUse::Resource);
    const KernelPass::Target destination{.Texture = target->Handle, .Load = radray::gpu::LoadAction::DontCare};
    // G-buffer ownership is fixed before water and precipitation update depth.
    // Compare the radial stamp against the opaque mip, even when TAA is off.
    const bool opaque = OpaqueDepth(mode) && visibility.Hierarchy.IsValid();
    if (opaque) depth = visibility.Hierarchy;
    const auto aspect = opaque ? radray::gpu::TextureAspect::Color : radray::gpu::TextureAspect::Depth;
    const radray::RDGTextureViewDescriptor depthView{.Dim = radray::gpu::TextureDimension::Dim2D, .Range = {0, 1, 0, 1, aspect}};
    const radray::array inputs{
        KernelPass::Binding{.Name = "PerView", .Buffer = imports.WorldViewBuffer(draws.Width, draws.Height)},
        KernelPass::Binding{.Name = "Channel", .Texture = source.IsValid() ? source : composite},
        KernelPass::Binding{.Name = "Auxiliary", .Texture = auxiliary.IsValid() ? auxiliary : composite},
        KernelPass::Binding{.Name = "Composite", .Texture = composite},
        KernelPass::Binding{.Name = "SceneDepth", .Texture = depth, .View = depthView},
        KernelPass::Binding{.Name = "UrpWorldVolume", .Buffer = imports.Scene.Volume, .Stride = sizeof(uint32_t)},
        KernelPass::Binding{.Name = "UrpLightGrid", .Buffer = imports.Scene.LightGrid, .Stride = sizeof(uint32_t)},
        KernelPass::Binding{.Name = "UrpShadowMap", .Texture = imports.Scene.ShadowMap},
        KernelPass::Binding{.Name = "UrpTransmission", .Texture = imports.Scene.Transmission}, KernelPass::Binding{.Name = "UrpTransmissionMoment", .Texture = imports.Scene.TransmissionMoment}};
    struct Params {
        float InvX, InvY;
        uint32_t Mode, Available;
    };
    const Params params{1.f / float(draws.Width), 1.f / float(draws.Height), uint32_t(mode), uint32_t(source.IsValid())};
    auto pass = KernelPass::Create(library, *kernel, 0, inputs, std::as_bytes(std::span{&params, 1}));
    if (!pass || !std::move(*pass).AddFullscreenRaster(draws.Graph, "Urp.Diagnostic", draws.Area, {&destination, 1})) return false;
    color.Local = target;
    return true;
}
}  // namespace luciora
