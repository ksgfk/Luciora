#pragma once

#include <luciora/pipeline/immediate_pass.h>

namespace luciora {
class FrameBlackboard final {
public:
    FrameBlackboard(const lc_world_frame_desc& frame, lc_renderer* owner, RasterPassPlan::Target mainColor) noexcept;
    RasterPassPlan::Target MainColor() const noexcept;
    RasterPassPlan::Target MainDepth() const noexcept;
    RasterPassPlan::Target Attachment(lc_world_attachment role) const noexcept;
    bool IsLocal(const RasterPassPlan::Target& target) const noexcept;

private:
    const lc_world_frame_desc& _frame;
    lc_renderer* _owner;
    RasterPassPlan::Target _mainColor;
};
}  // namespace luciora
