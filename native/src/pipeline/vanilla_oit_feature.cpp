#include <luciora/pipeline/vanilla_oit_feature.h>

#include <limits>

namespace luciora {
namespace {
using Target = WorldPassBuilder::Target;

bool WaterDepthMask(WorldPassBuilder& builder, const Target& water, const lc_world_helpers& helpers) {
    auto* pass = builder.Begin("VanillaOitWaterMask", std::span<const Target>{}, &water);
    if (!pass || !builder.AddFullscreen(*pass, helpers.blit_depth) || !builder.AddQueue(*pass, WaterMask)) return false;
    builder.End(*pass);
    return true;
}

}  // namespace

bool VanillaOitFeature::Build(WorldPassBuilder& builder, const lc_world_helpers& helpers) {
    const auto mainDepth = builder.Targets.MainDepth();
    const auto water = builder.Targets.Attachment(LC_WORLD_WATER_DEPTH);
    const auto cloud = builder.Targets.Attachment(LC_WORLD_CLOUD_DEPTH);
    const auto culled = builder.Targets.Attachment(LC_WORLD_DEPTH_BOUNDS_CULLED);
    auto bounds = builder.Targets.Attachment(LC_WORLD_DEPTH_BOUNDS);
    auto accumulation = builder.Targets.Attachment(LC_WORLD_ACCUMULATION);
    Target coefficients[]{builder.Targets.Attachment(LC_WORLD_TRANSMITTANCE_0), builder.Targets.Attachment(LC_WORLD_TRANSMITTANCE_1)};
    if (!bounds.View.texture || !culled.View.texture || !accumulation.View.texture ||
        !coefficients[0].View.texture || !coefficients[1].View.texture) return false;
    auto terrainDepth = water.View.texture ? water : mainDepth;
    if (water.View.texture && !WaterDepthMask(builder, water, helpers)) return false;
    const auto stage = [&](TerrainPass phase, std::span<const Target> colors, std::span<const lc_world_target> inputs) {
        const auto queueOffset = 100u * (phase - OitBounds);
        auto* pass = builder.Begin("VanillaOitStage", colors, &terrainDepth);
        if (!pass || !builder.AddTerrain(*pass, phase, inputs)) return false;
        if (water.View.texture) {
            builder.End(*pass);
            if (!builder.HasQueue(OitFeatures + queueOffset) && !builder.HasQueue(OitBorder + queueOffset) &&
                !builder.HasQueue(OitWeather + queueOffset)) return true;
            radray::InlineVector<Target, 2> loaded;
            for (auto color : colors) {
                color.Clear = 0;
                loaded.push_back(color);
            }
            pass = builder.Begin("VanillaOitFeatures", {loaded.data(), loaded.size()}, &mainDepth);
            if (!pass) return false;
        }
        if (!builder.AddQueue(*pass, OitFeatures + queueOffset) ||
            !builder.AddQueue(*pass, OitBorder + queueOffset) || !builder.AddQueue(*pass, OitWeather + queueOffset)) return false;
        builder.End(*pass);
        return true;
    };
    const auto clouds = [&](TerrainPass phase, std::span<const Target> colors) {
        const auto queue = OitClouds + 100u * (phase - OitBounds);
        if (!builder.HasQueue(queue) && (phase != OitBounds || (!builder.HasQueue(OitClouds + 100u) && !builder.HasQueue(OitClouds + 200u)))) return true;
        if (!cloud.View.texture) return false;
        auto* pass = builder.Begin("VanillaOitClouds", colors, &cloud);
        if (!pass || (phase == OitBounds && !builder.AddFullscreen(*pass, helpers.blit_depth_during_depth_bounds)) ||
            !builder.AddQueue(*pass, queue)) return false;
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
    if (!clouds(OitBounds, std::span{&culled, 1})) return false;

    // Water is read-only during bounds, but the mask also samples main depth.
    // A depth-writing cull or feature invalidates the first snapshot.
    if (water.View.texture) {
        const auto& depth = helpers.oit_depth_bounds_cull.pipeline->Impl->State.Depth;
        const bool changed = (depth && depth->DepthWriteEnable) || builder.QueueWritesDepth(OitFeatures) ||
                             builder.QueueWritesDepth(OitBorder) || builder.QueueWritesDepth(OitWeather);
        if (changed && !WaterDepthMask(builder, water, helpers)) return false;
    }
    const lc_world_target inputs[]{culled.View, coefficients[0].View, coefficients[1].View};
    for (auto& coefficient : coefficients) coefficient.Clear = builder.Targets.IsLocal(coefficient);
    if (!stage(OitTransmittance, coefficients, std::span{inputs, 1})) return false;
    coefficients[0].Clear = coefficients[1].Clear = 0;
    if (!clouds(OitTransmittance, coefficients)) return false;
    accumulation.Clear = builder.Targets.IsLocal(accumulation);
    if (!stage(OitAccumulate, std::span{&accumulation, 1}, inputs)) return false;
    accumulation.Clear = 0;
    if (!clouds(OitAccumulate, std::span{&accumulation, 1})) return false;

    auto* composite = builder.Begin("VanillaOitComposite", builder.Targets.MainColor(), &mainDepth);
    if (!composite || !builder.AddFullscreen(*composite, helpers.oit_composite)) return false;
    builder.End(*composite);
    return true;
}

}  // namespace luciora
