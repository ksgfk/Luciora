#pragma once

#include <luciora/pipeline/scriptable_renderer.h>

namespace luciora {
class VanillaRenderer final : public ScriptableRenderer {
public:
    static WorldRenderPlan* Build(const lc_world_frame_desc& frame, const WorldDrawContext& context, RasterPassPlan::Target mainColor);
    WorldRenderPlan* Prepare(const lc_world_frame_desc& frame, const WorldDrawContext& context) const override;
};
}  // namespace luciora
