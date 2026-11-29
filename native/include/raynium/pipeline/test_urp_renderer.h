#pragma once

#include <raynium/pipeline/scriptable_renderer.h>

namespace raynium {
class TestUrpRenderer final : public ScriptableRenderer {
public:
    WorldRenderPlan* Prepare(const rn_world_frame_desc& frame, const WorldDrawContext& context) const override;
};
}  // namespace raynium
