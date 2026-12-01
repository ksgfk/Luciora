#pragma once

#include <cstdint>
#include <string_view>
#include <radray/platform.h>
#include <radray/types.h>
#ifdef RADRAY_PLATFORM_POSIX
#include <condition_variable>
#include <mutex>
#endif

namespace raynium::platform {
constexpr uint32_t kInfiniteTimeout = UINT32_MAX;
void SetCurrentThreadName(std::string_view name) noexcept;
void PumpFrontendMessages() noexcept;

// Auto-reset event. One pending signal survives a signal-before-wait race.
class ThreadEvent final {
public:
    static radray::unique_ptr<ThreadEvent> Create();
    ~ThreadEvent();
    void Signal() noexcept;
    void WaitWorker(uint32_t timeoutMs) noexcept;
    bool WaitFrontend(int64_t timeoutNs) noexcept;

private:
#ifdef RADRAY_PLATFORM_WINDOWS
    explicit ThreadEvent(void* handle) noexcept;
    void* _handle;
#else
    ThreadEvent() = default;
    std::mutex _mutex;
    std::condition_variable _changed;
    bool _signaled{};
#endif
};
}  // namespace raynium::platform
