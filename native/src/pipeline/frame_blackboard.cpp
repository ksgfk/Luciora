#include <raynium/pipeline/frame_blackboard.h>

namespace raynium {
FrameBlackboard::FrameBlackboard(const rn_world_frame_desc& frame, rn_renderer* owner) noexcept : _frame(frame), _owner(owner) {}
RasterPassPlan::Target FrameBlackboard::MainColor() const noexcept { return {_frame.color}; }
RasterPassPlan::Target FrameBlackboard::MainDepth() const noexcept { return {_frame.depth}; }
RasterPassPlan::Target FrameBlackboard::Attachment(rn_world_attachment role) const noexcept { return {_frame.attachments[role]}; }

bool FrameBlackboard::IsLocal(const RasterPassPlan::Target& target) const noexcept {
    const auto* texture = ResolveHandle(_owner, target.View.texture);
    return texture && (texture->Flags & RN_TEXTURE_FRAME_LOCAL);
}
}  // namespace raynium
