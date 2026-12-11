#include <luciora/pipeline/vanilla_oit_feature.h>

#include <limits>

namespace luciora {
namespace {
using Target = WorldPassBuilder::Target;

}  // namespace

bool VanillaOitFeature::Build(WorldPassBuilder& builder, const lc_world_helpers& helpers) {
    const auto mainDepth = builder.Targets.MainDepth();
    const auto culled = builder.Targets.Attachment(LC_WORLD_DEPTH_BOUNDS_CULLED);
    auto bounds = builder.Targets.Attachment(LC_WORLD_DEPTH_BOUNDS);
    auto accumulation = builder.Targets.Attachment(LC_WORLD_ACCUMULATION);
    Target coefficients[]{builder.Targets.Attachment(LC_WORLD_TRANSMITTANCE_0), builder.Targets.Attachment(LC_WORLD_TRANSMITTANCE_1)};
    if (!bounds.View.texture || !culled.View.texture || !accumulation.View.texture ||
        !coefficients[0].View.texture || !coefficients[1].View.texture) return false;
    const auto stage = [&](TerrainPass phase, std::span<const Target> colors, std::span<const lc_world_target> inputs) {
        const auto queueOffset = 100u * (phase - OitBounds);
        auto* pass = builder.Begin("VanillaOitStage", colors, &mainDepth);
        if (!pass || !builder.AddTerrain(*pass, phase, inputs) ||
            !builder.AddQueue(*pass, OitFeatures + queueOffset) || !builder.AddQueue(*pass, OitBorder + queueOffset) ||
            !builder.AddQueue(*pass, OitWeather + queueOffset) || !builder.AddQueue(*pass, OitClouds + queueOffset)) return false;
        builder.End(*pass);
        return true;
    };

    bounds.Clear = builder.Targets.IsLocal(bounds);
    bounds.Value = {{-std::numeric_limits<float>::max(), 0.0f, 0.0f, 0.0f}};
    if (!stage(OitBounds, std::span{&bounds, 1}, {})) return false;

    const bool mergeCopy = builder.CanAttachDepth(helpers.blit_depth_bounds, mainDepth);
    auto* copy = builder.Begin("VanillaOitBlitDepthBounds", culled, mergeCopy ? &mainDepth : nullptr);
    if (!copy || !builder.AddFullscreen(*copy, helpers.blit_depth_bounds)) return false;
    if (!mergeCopy) builder.End(*copy);
    auto* cull = mergeCopy ? copy : builder.Begin("VanillaOitDepthBoundsCull", culled, &mainDepth);
    if (!cull || !builder.AddFullscreen(*cull, helpers.oit_depth_bounds_cull)) return false;
    builder.End(*cull);
    const lc_world_target inputs[]{culled.View, coefficients[0].View, coefficients[1].View};
    for (auto& coefficient : coefficients) coefficient.Clear = builder.Targets.IsLocal(coefficient);
    if (!stage(OitTransmittance, coefficients, std::span{inputs, 1})) return false;
    accumulation.Clear = builder.Targets.IsLocal(accumulation);
    if (!stage(OitAccumulate, std::span{&accumulation, 1}, inputs)) return false;

    auto* composite = builder.Begin("VanillaOitComposite", builder.Targets.MainColor(), &mainDepth);
    if (!composite || !builder.AddFullscreen(*composite, helpers.oit_composite)) return false;
    builder.End(*composite);
    return true;
}

}  // namespace luciora
