#pragma once

#include <luciora/pipeline/scriptable_renderer.h>

namespace luciora {
class TestUrpRenderer final : public ScriptableRenderer {
public:
    WorldRenderPlan* Prepare(const lc_world_frame_desc& frame, const WorldDrawContext& context) const override;
};
}  // namespace luciora
