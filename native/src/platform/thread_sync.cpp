#include <raynium/platform/thread_sync.h>

#include <algorithm>
#include <chrono>
#include <radray/logger.h>
#ifdef RADRAY_PLATFORM_WINDOWS
#include <radray/scope_guard.h>
#include <radray/text_encoding.h>
#define NOMINMAX
#include <windows.h>
#else
#include <cstring>
#include <pthread.h>
#endif

namespace raynium::platform {
void SetCurrentThreadName(std::string_view name) noexcept {
#ifdef RADRAY_PLATFORM_WINDOWS
    if (auto wide = radray::ToWideChar(name)) SetThreadDescription(GetCurrentThread(), wide->c_str());
#else
    char shortName[16]{};
    std::memcpy(shortName, name.data(), std::min(name.size(), sizeof(shortName) - 1));
    pthread_setname_np(pthread_self(), shortName);
#endif
}

void PumpFrontendMessages() noexcept {
#ifdef RADRAY_PLATFORM_WINDOWS
    MSG message{};
    PeekMessageW(&message, nullptr, 0, 0, PM_NOREMOVE | PM_QS_SENDMESSAGE);
#endif
}

#ifdef RADRAY_PLATFORM_WINDOWS
ThreadEvent::ThreadEvent(void* handle) noexcept : _handle(handle) {}
ThreadEvent::~ThreadEvent() { CloseHandle(_handle); }
radray::unique_ptr<ThreadEvent> ThreadEvent::Create() {
    auto handle = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!handle) {
        RADRAY_ERR_LOG("Cannot create render event: {}", GetLastError());
        return {};
    }
    auto close = radray::MakeScopeGuard([&]() noexcept { if (handle) CloseHandle(handle); });
    return radray::unique_ptr<ThreadEvent>(new ThreadEvent(std::exchange(handle, nullptr)));
}

void ThreadEvent::Signal() noexcept { SetEvent(_handle); }
void ThreadEvent::WaitWorker(uint32_t timeoutMs) noexcept {
    if (WaitForSingleObject(_handle, timeoutMs) == WAIT_FAILED) RADRAY_ABORT("Render worker wait failed: {}", GetLastError());
}
bool ThreadEvent::WaitFrontend(int64_t timeoutNs) noexcept {
    const DWORD timeout = timeoutNs < 0 ? INFINITE : static_cast<DWORD>(std::min<int64_t>(timeoutNs / 1000000 + (timeoutNs % 1000000 != 0), INFINITE - 1));
    const auto result = MsgWaitForMultipleObjectsEx(1, &_handle, timeout, QS_SENDMESSAGE, MWMO_INPUTAVAILABLE);
    if (result == WAIT_OBJECT_0 + 1)
        PumpFrontendMessages();
    else if (result != WAIT_OBJECT_0 && result != WAIT_TIMEOUT)
        RADRAY_ABORT("Render frontend wait failed: {}", GetLastError());
    return result != WAIT_TIMEOUT;
}
#else
ThreadEvent::~ThreadEvent() = default;
radray::unique_ptr<ThreadEvent> ThreadEvent::Create() {
    return radray::unique_ptr<ThreadEvent>(new ThreadEvent());
}
void ThreadEvent::Signal() noexcept {
    {
        std::lock_guard lock(_mutex);
        _signaled = true;
    }
    _changed.notify_one();
}
void ThreadEvent::WaitWorker(uint32_t timeoutMs) noexcept {
    WaitFrontend(timeoutMs == kInfiniteTimeout ? -1 : int64_t(timeoutMs) * 1000000);
}
bool ThreadEvent::WaitFrontend(int64_t timeoutNs) noexcept {
    std::unique_lock lock(_mutex);
    auto pending = [&] { return _signaled; };
    if (timeoutNs < 0)
        _changed.wait(lock, pending);
    else if (!_changed.wait_for(lock, std::chrono::nanoseconds(std::min<int64_t>(timeoutNs, int64_t(kInfiniteTimeout) * 1000000)), pending))
        return false;
    _signaled = false;
    return true;
}
#endif
}  // namespace raynium::platform
