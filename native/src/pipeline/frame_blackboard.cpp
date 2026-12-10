#include <luciora/pipeline/frame_blackboard.h>

namespace luciora {
FrameBlackboard::FrameBlackboard(const lc_world_frame_desc& frame, lc_renderer* owner, RasterPassPlan::Target mainColor) noexcept
    : _frame(frame), _owner(owner), _mainColor(mainColor) {}
RasterPassPlan::Target FrameBlackboard::MainColor() const noexcept { return _mainColor; }
RasterPassPlan::Target FrameBlackboard::MainDepth() const noexcept { return {_frame.depth}; }
RasterPassPlan::Target FrameBlackboard::Attachment(lc_world_attachment role) const noexcept { return {_frame.attachments[role]}; }

bool FrameBlackboard::IsLocal(const RasterPassPlan::Target& target) const noexcept {
    const auto* texture = ResolveHandle(_owner, target.View.texture);
    return texture && (texture->Flags & LC_TEXTURE_FRAME_LOCAL);
}
}  // namespace luciora
