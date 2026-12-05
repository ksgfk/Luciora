#include <raynium/pipeline/test_urp_renderer.h>

namespace raynium {
WorldRenderPlan* TestUrpRenderer::Prepare(const rn_world_frame_desc& frame, const WorldDrawContext& context) const {
    auto list = WorldDrawList::Create({frame.items, frame.item_count}, context.Scratch);
    if (!list) return nullptr;
    WorldPassBuilder builder(frame, context, *list);
    if (!builder.ClearAndSky()) return nullptr;
    if (frame.flags & RN_WORLD_MAIN) {
        constexpr uint32_t kQueues[]{Opaque, TranslucentBeforeTerrain, TranslucentAfterTerrain, Clouds, Weather, WorldBorder};
        constexpr FilteringSettings kForward{{}, RN_WORLD_ORIGIN_CUSTOM, "raynium:urp_forward"};
        constexpr FilteringSettings kCompat{RN_WORLD_ORIGIN_CUSTOM, {}, {}};
        const auto depth = builder.Targets.MainDepth();
        auto* primary = builder.Begin("TestUrpForwardPass", builder.Targets.MainColor(), &depth);
        if (!primary || !builder.AddTerrain(*primary, Solid) || !builder.AddTerrain(*primary, Cutout) ||
            !builder.AddQueue(*primary, Opaque, kForward) ||
            !builder.AddQueue(*primary, TranslucentBeforeTerrain, kForward) ||
            !builder.AddTerrain(*primary, Translucent)) return nullptr;
        for (auto queue : std::span{kQueues}.subspan(2))
            if (!builder.AddQueue(*primary, queue, kForward)) return nullptr;
        builder.End(*primary);

        auto* overlay = builder.Begin("ForwardCompatOverlayPass", builder.Targets.MainColor(), &depth);
        if (!overlay) return nullptr;
        for (auto queue : kQueues)
            if (!builder.AddQueue(*overlay, queue, kCompat)) return nullptr;
        builder.End(*overlay);
    }
    return builder.Finish();
}

}  // namespace raynium
