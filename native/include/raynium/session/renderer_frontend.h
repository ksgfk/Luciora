#pragma once
#include <raynium/session/frontend_resource_registry.h>
#include <raynium/session/submission_tracker.h>

namespace raynium {
class RendererFrontend final {
public:
    RendererFrontend(rn_renderer* owner, RenderChannel& session, Renderer& renderer, const radray::shared_ptr<SrpPackSource>& defaults);
    bool Submit(const rn_batch_desc& desc, rn_submit_result& out);

    SubmissionTracker Progress;
    FrontendResourceRegistry Resources;

private:
    radray::array<BatchEnvelope, 2> _envelopes;
};
}  // namespace raynium
