#pragma once
#include <luciora/frame.h>
#include <luciora/core/surface_session.h>

namespace luciora {
class AtlasBlitter;
class FrameSession;
class UiFeature;
struct ResourceWarehouse;
}  // namespace luciora

struct luciora_runtime {
    luciora_runtime();
    ~luciora_runtime();
    luciora::DeviceStatus Initialize(const luciora_runtime_desc& desc);
    luciora::PclStats* GetStats() const noexcept;

    luciora::RuntimeDevice Core;
    std::unique_ptr<luciora::ResourceWarehouse> Resources;
    std::unique_ptr<luciora::AtlasBlitter> Atlas;
    std::unique_ptr<luciora::UiFeature> Ui;
    luciora::FrameSession* Frames{};  // Owned by Scheduler, drained before features/resources.
    radray::unique_ptr<radray::FrameScheduler> Scheduler;
#ifdef _WIN32
    std::unique_ptr<luciora::PclStats> Stats;
#endif
    std::unique_ptr<luciora_surface> Surface;
};

struct luciora_frame {
    luciora::FrameSession& Session;
    radray::FrameScheduler& Scheduler;
};

struct luciora_surface {
    explicit luciora_surface(luciora_runtime& runtime);
    ~luciora_surface();
    luciora::DeviceStatus Initialize(void* hwnd);

    luciora_runtime& Runtime;
    luciora_frame Frame;
    luciora::SurfaceSession Session;
};
