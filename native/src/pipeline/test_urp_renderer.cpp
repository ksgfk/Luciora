#include <raynium/pipeline/test_urp_renderer.h>

namespace raynium {
WorldRenderPlan* TestUrpRenderer::Prepare(const rn_world_frame_desc& frame, const WorldDrawContext& context) const {
    auto list = WorldDrawList::Create({frame.items, frame.item_count}, context.Scratch);
    if (!list) return nullptr;
    WorldPassBuilder builder(frame, context, *list);
    if (!builder.ClearAndSky()) return nullptr;
    if (frame.flags & RN_WORLD_MAIN) {
        constexpr uint32_t queues[]{Opaque, TranslucentBeforeTerrain, TranslucentAfterTerrain, Clouds, Weather, WorldBorder};
        constexpr FilteringSettings forward{{}, RN_WORLD_ORIGIN_CUSTOM, "raynium:urp_forward"};
        constexpr FilteringSettings compat{RN_WORLD_ORIGIN_CUSTOM, {}, {}};
        const auto depth = builder.Targets.MainDepth();
        auto* primary = builder.Begin("TestUrpForwardPass", builder.Targets.MainColor(), &depth);
        if (!primary || !builder.AddTerrain(*primary, Solid) || !builder.AddTerrain(*primary, Cutout) ||
            !builder.AddQueue(*primary, Opaque, forward) ||
            !builder.AddQueue(*primary, TranslucentBeforeTerrain, forward) ||
            !builder.AddTerrain(*primary, Translucent)) return nullptr;
        for (auto queue : std::span{queues}.subspan(2))
            if (!builder.AddQueue(*primary, queue, forward)) return nullptr;
        builder.End(*primary);

        auto* overlay = builder.Begin("ForwardCompatOverlayPass", builder.Targets.MainColor(), &depth);
        if (!overlay) return nullptr;
        for (auto queue : queues)
            if (!builder.AddQueue(*overlay, queue, compat)) return nullptr;
        builder.End(*overlay);
    }
    return builder.Finish();
}

}  // namespace raynium
