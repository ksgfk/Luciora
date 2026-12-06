#pragma once
#include <luciora/session/frontend_resource_registry.h>
#include <luciora/session/submission_tracker.h>

namespace luciora {
class RendererFrontend final {
public:
    RendererFrontend(lc_renderer* owner, RenderChannel& session, Renderer& renderer, const radray::shared_ptr<SrpPackSource>& defaults);
    bool Submit(const lc_batch_desc& desc, lc_submit_result& out);

    SubmissionTracker Progress;
    FrontendResourceRegistry Resources;

private:
    radray::array<BatchEnvelope, 2> _envelopes;
};
}  // namespace luciora
