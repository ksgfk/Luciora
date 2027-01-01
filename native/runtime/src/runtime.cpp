#include <luciora/runtime.h>
#include "shader_binder.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdio>
#include <memory>
#include <string_view>
#include <radray/gpu/capabilities.h>
#include <radray/gpu_impl/backend/vulkan_impl.h>
#include <radray/gpu_impl/rhi_validation.h>
#include <radray/profiler.h>
#include <radray/runtime/frame_scheduler.h>
#include <radray/runtime/render_graph_pipeline.h>
#include <radray/runtime/surface_presenter.h>
#ifdef _WIN32
#include <luciora/pcl_stats.h>
#include <radray/win32_headers.h>
#endif

namespace gpu = radray::gpu;
static_assert(sizeof(luciora_runtime_desc) == 16 && offsetof(luciora_runtime_desc, Flags) == 8 && offsetof(luciora_runtime_desc, Backend) == 12);
static_assert(sizeof(luciora_device_info) == 432 && offsetof(luciora_device_info, DriverVersion) == 256 &&
              offsetof(luciora_device_info, MaxBufferSize) == 384 && offsetof(luciora_device_info, VendorId) == 400 &&
              offsetof(luciora_device_info, LowLatencySupported) == 424);
static_assert(sizeof(luciora_pacing_desc) == 24 && offsetof(luciora_pacing_desc, ReflexMode) == 8 &&
              offsetof(luciora_pacing_desc, MinimumIntervalUs) == 12 && offsetof(luciora_pacing_desc, Vsync) == 16 &&
              offsetof(luciora_pacing_desc, Reserved) == 20);
static_assert(sizeof(luciora_frame_desc) == 64 && offsetof(luciora_frame_desc, Pacing) == 8 &&
              offsetof(luciora_frame_desc, Width) == 32 && offsetof(luciora_frame_desc, ClearColor) == 40 &&
              offsetof(luciora_frame_desc, Flags) == 56 && offsetof(luciora_frame_desc, Reserved) == 60);
static_assert(sizeof(luciora_present_result) == 8 && offsetof(luciora_present_result, ReflexFallback) == 4);
static_assert(sizeof(luciora_latency_timing_sample) == 112 && offsetof(luciora_latency_timing_sample, GpuRenderEndTimeUs) == 104);
static_assert(sizeof(gpu::LatencyTimingSample) == sizeof(luciora_latency_timing_sample));
static_assert(static_cast<int>(radray::LowLatencyMode::ReflexBoost) == LUCIORA_REFLEX_ON_BOOST);
static_assert(static_cast<int>(gpu::LatencyMarker::TriggerFlash) == LUCIORA_TRIGGER_FLASH);

namespace {
constexpr uint32_t kSlots = 2;
constexpr uint32_t kRuntimeFlags = LUCIORA_RUNTIME_VALIDATION | LUCIORA_RUNTIME_PCL_STATS;

class ClearSurfacePipeline final : public radray::RenderGraphFramePipeline {
public:
    using RenderGraphFramePipeline::RenderGraphFramePipeline;

    radray::FrameRunResult run(radray::FrameScheduler& scheduler, radray::SurfaceFrame& frame, const float (&color)[4]) noexcept {
        _frame = &frame;
        _color.Value = std::to_array(color);
        const auto result = scheduler.RunFrame();
        _frame = nullptr;
        return result;
    }

private:
    radray::SurfaceFrame* _frame{};
    gpu::ColorClearValue _color{};

    bool SubmitFrame(radray::FrameSlot& slot, radray::RDGSubmitPlan& plan) noexcept override {
        // Register the presenter's shared fence on the slot before it can recycle command buffers.
        const auto signal = slot.ReserveCompletionSignal();
        if (!signal) return false;
        plan.AddSignalFence(signal->Target, signal->Value);
        return plan.Submit(slot.GetQueue());
    }
    void Wait(radray::FrameSlot& slot) noexcept override { slot.WaitCompletion(); }
    void ExtractFrameData(radray::FrameSlot&) noexcept override {}
    void SetupGraph(radray::RDGBuilder& graph, radray::FrameSlot&) noexcept override {
        if (_frame && _frame->HasImage()) graph.AddClearColor(_frame->ImportToGraph(graph), _color);
    }
};

gpu::NativeSurfaceHandle windowHandle(void* hwnd) noexcept {
    return hwnd ? gpu::NativeSurfaceHandle{gpu::NativeSurfaceType::Win32, nullptr, hwnd} : gpu::NativeSurfaceHandle{};
}

template <size_t N>
void copyString(char (&dest)[N], std::string_view value) noexcept {
    size_t size = std::min(N - 1, value.size());
    while (size && size < value.size() && (value[size] & 0xc0) == 0x80) --size;
    std::copy_n(value.begin(), size, dest);
    dest[size] = '\0';
}

bool parsePacing(const luciora_pacing_desc& desc, radray::SurfacePacingConfig& out) noexcept {
    if (desc.ReflexMode > LUCIORA_REFLEX_ON_BOOST || desc.Vsync > 1 || desc.Reserved) return false;
    if (desc.ReflexMode == LUCIORA_REFLEX_DISABLED && desc.MinimumIntervalUs) return false;
    out = {
        .MaxFrameLatency = kSlots,
        .WaitTimeoutMs = desc.WaitTimeoutMs,
        .Vsync = desc.Vsync != 0,
        .LatencyPacing = radray::SurfaceLatencyPacing::Auto,
        .LowLatency = {static_cast<radray::LowLatencyMode>(desc.ReflexMode), desc.MinimumIntervalUs},
    };
    return true;
}

luciora_device_info deviceInfo(gpu::Device& device) noexcept {
    const auto& caps = device.GetCapabilities();
    luciora_device_info info{};
    copyString(info.GpuName, caps.Detail.GpuName);
    copyString(info.DriverVersion, caps.Detail.DriverVersion);
    info.MaxBufferSize = device.GetCapability(gpu::capabilities::MaxBufferSize);
    info.DeviceLocalBytes = caps.Memory.DeviceLocalBytes;
    info.VendorId = caps.Detail.VendorId;
    if (device.GetBackend() == gpu::GpuBackend::D3D12) {
        // DXGI reports software adapters and D3D12 exposes UMA through the memory topology.
        const auto arch = caps.Memory.Architecture;
        const bool uma = arch == gpu::MemoryArchitecture::IntegratedUMA || arch == gpu::MemoryArchitecture::CacheCoherentUMA;
        info.DeviceType = uma ? 1u : 2u;
        if (caps.Detail.IsSoftware) info.DeviceType = 4;
    } else if (auto* vk = dynamic_cast<gpu::vulkan::DeviceVulkan*>(gpu::detail::UnwrapValidationObject(&device).Get())) {
        const auto type = vk->Properties.deviceType;
        if (type >= VK_PHYSICAL_DEVICE_TYPE_OTHER && type <= VK_PHYSICAL_DEVICE_TYPE_CPU) info.DeviceType = static_cast<uint32_t>(type);
        const auto& driver = vk->ExtProperties.Vulkan12;
        if (driver.driverInfo[0]) copyString(info.DriverVersion, driver.driverInfo);
    }
    info.MaxTextureSize = device.GetCapability(gpu::capabilities::MaxTexture2DDimension);
    info.MinUniformOffsetAlignment = static_cast<uint32_t>(device.GetCapability(gpu::capabilities::CBufferOffsetAlignment));
    info.MaxAnisotropy = static_cast<uint32_t>(device.GetCapability(gpu::capabilities::MaxSamplerAnisotropy));
    info.MaxDrawIndirectCount = device.GetCapability(gpu::capabilities::MaxDrawIndirectCount);
    info.LowLatencySupported = device.GetCapability(gpu::capabilities::LowLatency) ? 1 : 0;
    return info;
}
}  // namespace

struct luciora_runtime {
    radray::ScopedProfiler Profiler;
    radray::unique_ptr<radray::Environment> Environment;
    radray::unique_ptr<radray::DeviceContext> Device;
    std::unique_ptr<luciora::ShaderAbiBinder> Shaders;
    ClearSurfacePipeline* Pipeline{};  // Owned by Scheduler.
    radray::unique_ptr<radray::FrameScheduler> Scheduler;
#ifdef _WIN32
    std::unique_ptr<luciora::PclStats> Stats;
#endif
    luciora_surface* Surface{};

    // Reverse declaration order: stop ETW, drain slots, wait for Direct, release the environment.
    ~luciora_runtime() = default;
};

struct luciora_surface {
    luciora_runtime* Runtime{};
    radray::unique_ptr<radray::SurfacePresenter> Presenter;
    radray::SurfacePacer Pacer;
    radray::LowLatencyConfig LowLatency{};
    uint64_t FrameId{};

    bool lost() const noexcept { return Runtime->Device->GetDevice().IsDeviceLost(); }

    int32_t checkLatency() const noexcept {
        if (lost()) return LUCIORA_RUNTIME_DEVICE_LOST;
        return Pacer.IsLowLatencySupported() ? LUCIORA_RUNTIME_OK : LUCIORA_RUNTIME_UNSUPPORTED;
    }

    void clearFrame() noexcept {
        FrameId = 0;
        LowLatency = {};
    }

    void markStats([[maybe_unused]] uint64_t id, [[maybe_unused]] uint32_t marker) const noexcept {
#ifdef _WIN32
        if (id && Runtime->Stats) Runtime->Stats->mark(id, marker);
#endif
    }

    void mark(uint64_t id, uint32_t marker) const noexcept {
        if (!id) return;
        Pacer.SetMarker(id, static_cast<gpu::LatencyMarker>(marker));
        markStats(id, marker);
    }
};

int32_t luciora_runtime_create(const luciora_runtime_desc* desc, luciora_runtime** out_runtime, luciora_device_info* out_info) {
    if (!out_runtime) return LUCIORA_RUNTIME_INVALID_ARGUMENT;
    *out_runtime = nullptr;
    if (!desc || !out_info || (desc->Flags & ~kRuntimeFlags)) return LUCIORA_RUNTIME_INVALID_ARGUMENT;
    *out_info = {};
    if (desc->Backend != LUCIORA_BACKEND_VULKAN && desc->Backend != LUCIORA_BACKEND_D3D12) return LUCIORA_RUNTIME_INVALID_ARGUMENT;
    const auto backend = desc->Backend == LUCIORA_BACKEND_D3D12 ? gpu::GpuBackend::D3D12 : gpu::GpuBackend::Vulkan;
#ifdef _WIN32
    if (desc->CompatibleHwnd && !IsWindow(static_cast<HWND>(desc->CompatibleHwnd))) return LUCIORA_RUNTIME_INVALID_ARGUMENT;
#else
    return LUCIORA_RUNTIME_UNSUPPORTED;
#endif
    try {
        auto ctx = std::make_unique<luciora_runtime>();
        const bool validation = (desc->Flags & LUCIORA_RUNTIME_VALIDATION) != 0;
        ctx->Environment = radray::Environment::Create(backend, validation, "Luciora").Release();
        if (!ctx->Environment) return LUCIORA_RUNTIME_ERROR;
        ctx->Device = radray::DeviceContext::Create(*ctx->Environment, windowHandle(desc->CompatibleHwnd)).Release();
        if (!ctx->Device) return LUCIORA_RUNTIME_UNSUPPORTED;
        ctx->Shaders = luciora::ShaderAbiBinder::Create(*ctx->Device, validation);
        if (!ctx->Shaders) return LUCIORA_RUNTIME_ERROR;
        if (validation) {
            std::string diagnostic;
            if (!ctx->Shaders->CompileFullscreen(diagnostic)) {
                std::fprintf(stderr, "Luciora raster validation: %s\n", diagnostic.c_str());
                return LUCIORA_RUNTIME_ERROR;
            }
        }
        auto pipeline = radray::make_unique<ClearSurfacePipeline>(*ctx->Device, kSlots);
        ctx->Pipeline = pipeline.get();
        ctx->Scheduler = radray::FrameScheduler::Create(*ctx->Device, std::move(pipeline), kSlots).Release();
        if (!ctx->Scheduler) return LUCIORA_RUNTIME_ERROR;
        const auto info = deviceInfo(ctx->Device->GetDevice());
#ifdef _WIN32
        if (desc->Flags & LUCIORA_RUNTIME_PCL_STATS) {
            ctx->Stats = std::make_unique<luciora::PclStats>();
            ctx->Stats->start();
        }
#endif
        *out_info = info;
        *out_runtime = ctx.release();
        return LUCIORA_RUNTIME_OK;
    } catch (...) {
        return LUCIORA_RUNTIME_ERROR;
    }
}

void luciora_runtime_destroy(luciora_runtime* runtime) {
    if (runtime) luciora_surface_destroy(runtime->Surface);
    delete runtime;
}

int32_t luciora_surface_create(luciora_runtime* runtime, void* hwnd, luciora_surface** out_surface) {
    if (!out_surface) return LUCIORA_RUNTIME_INVALID_ARGUMENT;
    *out_surface = nullptr;
    if (!runtime || !hwnd || runtime->Surface) return LUCIORA_RUNTIME_INVALID_ARGUMENT;
#ifdef _WIN32
    if (!IsWindow(static_cast<HWND>(hwnd))) return LUCIORA_RUNTIME_INVALID_ARGUMENT;
#endif
    try {
        auto surface = std::make_unique<luciora_surface>();
        surface->Runtime = runtime;
        surface->Presenter = radray::SurfacePresenter::Create(*runtime->Device, *runtime->Scheduler, windowHandle(hwnd)).Release();
        if (!surface->Presenter) return surface->lost() ? LUCIORA_RUNTIME_DEVICE_LOST : LUCIORA_RUNTIME_ERROR;
        surface->Pacer = surface->Presenter->GetPacer();
        if (!surface->Pacer) return surface->lost() ? LUCIORA_RUNTIME_DEVICE_LOST : LUCIORA_RUNTIME_ERROR;
        runtime->Surface = surface.release();
        *out_surface = runtime->Surface;
        return LUCIORA_RUNTIME_OK;
    } catch (...) {
        return LUCIORA_RUNTIME_ERROR;
    }
}

void luciora_surface_destroy(luciora_surface* surface) {
    if (!surface) return;
    surface->Runtime->Surface = nullptr;
    delete surface;
}

int32_t luciora_surface_notify_hidden(luciora_surface* surface) {
    if (!surface) return LUCIORA_RUNTIME_INVALID_ARGUMENT;
    surface->clearFrame();
    surface->Presenter->NotifyHidden();
    return surface->lost() ? LUCIORA_RUNTIME_DEVICE_LOST : LUCIORA_RUNTIME_OK;
}

int32_t luciora_surface_begin_frame(luciora_surface* surface, const luciora_pacing_desc* pacing, uint64_t* out_frame_id, uint32_t* out_paced) {
    if (!out_frame_id || !out_paced) return LUCIORA_RUNTIME_INVALID_ARGUMENT;
    *out_frame_id = 0;
    *out_paced = 0;
    radray::SurfacePacingConfig config{};
    if (!surface || !pacing || !parsePacing(*pacing, config)) return LUCIORA_RUNTIME_INVALID_ARGUMENT;
    if (surface->lost()) return LUCIORA_RUNTIME_DEVICE_LOST;
    surface->clearFrame();
    if (!surface->Pacer) return LUCIORA_RUNTIME_UNSUPPORTED;
    if (pacing->ReflexMode != LUCIORA_REFLEX_DISABLED && !surface->Pacer.IsLowLatencySupported()) return LUCIORA_RUNTIME_UNSUPPORTED;
    const auto id = surface->Pacer.NextFrameId();
    if (!id) return surface->lost() ? LUCIORA_RUNTIME_DEVICE_LOST : LUCIORA_RUNTIME_ERROR;
    using Wait = radray::SurfacePacingStatus;
    switch (surface->Pacer.Wait(config, id)) {
        case Wait::Ready:
            surface->FrameId = id;
            surface->LowLatency = config.LowLatency;
            *out_frame_id = id;
            *out_paced = surface->Pacer.GetEffectiveLowLatencyMode() != radray::LowLatencyMode::Disabled &&
                                 (pacing->ReflexMode > LUCIORA_REFLEX_OFF || pacing->MinimumIntervalUs > 0)
                             ? 1u
                             : 0u;
            return LUCIORA_RUNTIME_OK;
        case Wait::Skipped:
            surface->FrameId = id;
            surface->LowLatency = config.LowLatency;
            *out_frame_id = id;
            return LUCIORA_RUNTIME_OK;
        case Wait::TimedOut:
            surface->FrameId = id;
            surface->LowLatency = config.LowLatency;
            *out_frame_id = id;
            return LUCIORA_RUNTIME_TIMEOUT;
        case Wait::DeviceLost: return LUCIORA_RUNTIME_DEVICE_LOST;
        case Wait::Unsupported: return surface->lost() ? LUCIORA_RUNTIME_DEVICE_LOST : LUCIORA_RUNTIME_UNSUPPORTED;
    }
    return LUCIORA_RUNTIME_ERROR;
}

int32_t luciora_surface_present(luciora_surface* surface, const luciora_frame_desc* desc, luciora_present_result* out_result) {
    if (!out_result) return LUCIORA_RUNTIME_INVALID_ARGUMENT;
    *out_result = {};
    radray::SurfacePacingConfig pacing{};
    if (!surface || !desc || !desc->Width || !desc->Height || (desc->Flags & ~LUCIORA_FRAME_FORCE_RECREATE) || desc->Reserved ||
        !parsePacing(desc->Pacing, pacing)) {
        return LUCIORA_RUNTIME_INVALID_ARGUMENT;
    }
    if (surface->lost()) return LUCIORA_RUNTIME_DEVICE_LOST;
    const auto id = desc->FrameId;
    if (!id) {
        if (pacing.LowLatency.Mode != radray::LowLatencyMode::Disabled) return LUCIORA_RUNTIME_INVALID_ARGUMENT;
    } else if (id != surface->FrameId || pacing.LowLatency != surface->LowLatency) {
        return LUCIORA_RUNTIME_INVALID_ARGUMENT;
    }
    surface->clearFrame();
    const radray::SurfaceFrameRequest request{
        .Width = desc->Width,
        .Height = desc->Height,
        .Format = gpu::SwapChainFormat::BT709_G22_8BIT,
        .BackBufferCount = 3,
        .AllowTearing = !pacing.Vsync,
        .ForceRecreate = (desc->Flags & LUCIORA_FRAME_FORCE_RECREATE) != 0,
        .Pacing = pacing,
    };
    auto acquired = surface->Presenter->AcquireFrame(request, id);
    out_result->ReflexFallback = surface->Pacer.GetLowLatencyState() == radray::LowLatencySessionState::Fallback;
    using Acquire = radray::SurfaceAcquireStatus;
    if (acquired.Status != Acquire::Acquired) {
        if (acquired.Status == Acquire::DeviceLost) return LUCIORA_RUNTIME_DEVICE_LOST;
        return acquired.Status == Acquire::Unsupported ? LUCIORA_RUNTIME_UNSUPPORTED : LUCIORA_RUNTIME_OK;
    }
    auto& runtime = *surface->Runtime;
    surface->mark(id, LUCIORA_RENDER_SUBMIT_START);
    const auto run = runtime.Pipeline->run(*runtime.Scheduler, acquired.Frame, desc->ClearColor);
    surface->mark(id, LUCIORA_RENDER_SUBMIT_END);
    if (run == radray::FrameRunResult::DeviceLost) return LUCIORA_RUNTIME_DEVICE_LOST;
    if (run == radray::FrameRunResult::Skipped) return LUCIORA_RUNTIME_OK;
    // SurfacePresenter emits driver PresentStart/PresentEnd around native present; only forward host PCL Stats here.
    surface->markStats(id, LUCIORA_PRESENT_START);
    const auto status = surface->Presenter->Present(std::move(acquired.Frame));
    surface->markStats(id, LUCIORA_PRESENT_END);
    out_result->Presented = status == radray::SurfacePresentStatus::Presented;
    return status == radray::SurfacePresentStatus::DeviceLost ? LUCIORA_RUNTIME_DEVICE_LOST : LUCIORA_RUNTIME_OK;
}

int32_t luciora_surface_set_latency_marker(luciora_surface* surface, uint64_t frame_id, uint32_t marker) {
    if (!surface || !frame_id || marker > LUCIORA_TRIGGER_FLASH) return LUCIORA_RUNTIME_INVALID_ARGUMENT;
    if (surface->lost()) return LUCIORA_RUNTIME_DEVICE_LOST;
    if (!surface->Pacer || (!surface->Pacer.IsLowLatencySupported() && !surface->FrameId)) return LUCIORA_RUNTIME_UNSUPPORTED;
    if (frame_id != surface->FrameId) return LUCIORA_RUNTIME_INVALID_ARGUMENT;
    surface->mark(frame_id, marker);
    return LUCIORA_RUNTIME_OK;
}

int32_t luciora_surface_get_latency_timings(luciora_surface* surface, luciora_latency_timing_sample* samples, uint32_t capacity, uint32_t* out_count) {
    if (!out_count) return LUCIORA_RUNTIME_INVALID_ARGUMENT;
    *out_count = 0;
    if (!surface || (capacity && !samples)) return LUCIORA_RUNTIME_INVALID_ARGUMENT;
    if (const auto status = surface->checkLatency()) return status;
    std::array<gpu::LatencyTimingSample, 64> buffer;
    const auto count = surface->Pacer.QueryTimings(std::span{buffer}.first(std::min<size_t>(capacity, buffer.size())));
    for (size_t i = 0; i < count; ++i) samples[i] = std::bit_cast<luciora_latency_timing_sample>(buffer[i]);
    *out_count = static_cast<uint32_t>(count);
    return LUCIORA_RUNTIME_OK;
}
