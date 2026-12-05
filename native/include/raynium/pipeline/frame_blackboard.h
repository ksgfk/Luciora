#pragma once

#include <raynium/pipeline/immediate_pass.h>

namespace raynium {
class FrameBlackboard final {
public:
    FrameBlackboard(const rn_world_frame_desc& frame, rn_renderer* owner) noexcept;
    RasterPassPlan::Target MainColor() const noexcept;
    RasterPassPlan::Target MainDepth() const noexcept;
    RasterPassPlan::Target Attachment(rn_world_attachment role) const noexcept;
    bool IsLocal(const RasterPassPlan::Target& target) const noexcept;

private:
    const rn_world_frame_desc& _frame;
    rn_renderer* _owner;
};
}  // namespace raynium
