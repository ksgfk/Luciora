#pragma once
#include "features/ui_feature.h"
#include <luciora/core/surface_session.h>
#include <radray/runtime/render_graph_pipeline.h>

namespace luciora {
class FrameSession final : public radray::RenderGraphFramePipeline {
public:
    static constexpr uint32_t Slots = 2;
    FrameSession(radray::DeviceContext& device, ResourceWarehouse& warehouse, UiFeature& ui)
        : RenderGraphFramePipeline(device, Slots), _warehouse(warehouse), _ui(ui) {}
    int32_t Begin(SurfaceSession& surface, const luciora_pacing_desc& pacing, uint64_t& id, uint32_t& paced) noexcept;
    int32_t SubmitUi(const luciora_ui_frame_desc& desc);
    int32_t Submit(radray::FrameScheduler& scheduler, const luciora_present_desc* present, luciora_present_result* result) noexcept;
    void Cancel() noexcept;

private:
    ResourceWarehouse& _warehouse;
    UiFeature& _ui;
    UiPacket _packet;
    SurfaceSession* _surface{};
    radray::SurfaceFrame* _frame{};
    const luciora_present_desc* _present{};
    bool SubmitFrame(radray::FrameSlot& slot, radray::RDGSubmitPlan& plan) noexcept override;
    void Wait(radray::FrameSlot& slot) noexcept override { slot.WaitCompletion(); }
    void ExtractFrameData(radray::FrameSlot&) noexcept override {}
    void SetupGraph(radray::RDGBuilder& graph, radray::FrameSlot&) noexcept override;
    void OnFramePrepared(radray::FrameSlot& slot) noexcept override;
};
}  // namespace luciora
