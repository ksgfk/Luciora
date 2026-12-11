#include <luciora/pipeline/vanilla_renderer.h>

#include <luciora/pipeline/vanilla_oit_feature.h>

namespace luciora {
namespace {
using Target = WorldPassBuilder::Target;

bool VanillaOpaque(WorldPassBuilder& builder) {
    const auto depth = builder.Targets.MainDepth();
    auto* pass = builder.Begin("VanillaOpaquePass", builder.Targets.MainColor(), &depth);
    if (!pass || !builder.AddTerrain(*pass, Solid) || !builder.AddTerrain(*pass, Cutout) ||
        !builder.AddQueue(*pass, Opaque)) return false;
    builder.End(*pass);
    return true;
}

bool VanillaClassicTransparency(WorldPassBuilder& builder) {
    const auto depth = builder.Targets.MainDepth();
    auto* pass = builder.Begin("VanillaClassicTranslucentPass", builder.Targets.MainColor(), &depth);
    if (!pass || !builder.AddQueue(*pass, TranslucentBeforeTerrain) || !builder.AddTerrain(*pass, Translucent) ||
        !builder.AddQueue(*pass, TranslucentAfterTerrain) || !builder.AddQueue(*pass, Clouds) ||
        !builder.AddQueue(*pass, Weather) || !builder.AddQueue(*pass, WorldBorder)) return false;
    builder.End(*pass);
    return true;
}

bool VanillaOverlays(WorldPassBuilder& builder, const lc_world_helpers& helpers) {
    auto outline = builder.Targets.Attachment(LC_WORLD_ENTITY_OUTLINE);
    if (outline.View.texture) {
        outline.Clear = 1;
        auto* pass = builder.Begin("VanillaEntityOutlineMaskFeature", outline);
        if (!pass || !builder.AddQueue(*pass, Outline)) return false;
        builder.End(*pass);
    }
    if (builder.HasQueue(SeeThrough)) {
        auto* pass = builder.Begin("VanillaSeeThroughGizmos", builder.Targets.MainColor());
        if (!pass || !builder.AddQueue(*pass, SeeThrough)) return false;
        builder.End(*pass);
    }
    if (builder.HasQueue(AlwaysOnTop)) {
        const auto mainDepth = builder.Targets.MainDepth();
        auto depth = builder.Targets.Attachment(LC_WORLD_GIZMO_DEPTH);
        const bool independent = depth.View.texture != nullptr;
        if (!independent) depth = mainDepth;
        depth.Clear = 1;
        auto* pass = builder.Begin("VanillaAlwaysOnTopGizmos", builder.Targets.MainColor(), &depth);
        if (!pass || !builder.AddQueue(*pass, AlwaysOnTop)) return false;
        builder.End(*pass);
        if (independent) {
            auto* integrate = builder.Begin("VanillaIntegrateGizmoDepth", std::span<const Target>{}, &mainDepth);
            if (!integrate || !builder.AddFullscreen(*integrate, helpers.integrate_depth)) return false;
            builder.End(*integrate);
        }
    }
    return true;
}
}  // namespace

WorldRenderPlan* VanillaRenderer::Prepare(const lc_world_frame_desc& frame, const WorldDrawContext& context) const {
    return Build(frame, context, {frame.color});
}

WorldRenderPlan* VanillaRenderer::Build(const lc_world_frame_desc& frame, const WorldDrawContext& context, RasterPassPlan::Target mainColor) {
    auto list = WorldDrawList::Create({frame.items, frame.item_count}, context.Scratch);
    if (!list) return nullptr;
    WorldPassBuilder builder(frame, context, *list, mainColor);
    if (!builder.ClearAndSky()) return nullptr;
    if (frame.flags & LC_WORLD_MAIN) {
        auto mask = builder.Targets.Attachment(LC_WORLD_WATER_MASK);
        if (mask.View.texture && builder.HasQueue(WaterMask)) {
            mask.Clear = 1;
            mask.Value = {{-1.0f, 0.0f, 0.0f, 0.0f}};
            auto* pass = builder.Begin("VanillaWaterMask", mask);
            if (!pass || !builder.AddQueue(*pass, WaterMask)) return nullptr;
            builder.End(*pass);
        }
        if (!VanillaOpaque(builder)) return nullptr;
        const bool oit = frame.view ? (frame.view->flags & LC_WORLD_VIEW_OIT) != 0 : frame.helpers.oit_composite.pipeline != nullptr;
        if (oit ? !VanillaOitFeature::Build(builder, frame.helpers) : !VanillaClassicTransparency(builder)) return nullptr;
        if (!VanillaOverlays(builder, frame.helpers)) return nullptr;
    }
    return builder.Finish();
}

}  // namespace luciora
