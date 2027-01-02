#include <luciora/core/pcl_stats.h>
#include <radray/gpu/swap_chain.h>
#include <radray/win32_headers.h>
#include <TraceLoggingProvider.h>
#include <chrono>
#include <random>

namespace luciora {
namespace {
// NVIDIA PC Latency Stats TraceLogging schema. One provider for the sole live runtime.
TRACELOGGING_DEFINE_PROVIDER(kProvider, "PCLStatsTraceLoggingProvider", (0x0d216f06, 0x82a6, 0x4d49, 0xbc, 0x4f, 0x8f, 0x38, 0xae, 0x56, 0xef, 0xab));

void trace(uint64_t frame, uint32_t marker) noexcept {
    TraceLoggingWrite(kProvider, "PCLStatsEvent", TraceLoggingUInt32(marker, "Marker"), TraceLoggingUInt64(frame, "FrameID"));
}

LRESULT CALLBACK receive(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == WM_NCCREATE) {
        const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lparam);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
    }
    auto* state = reinterpret_cast<PclStats*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (state && message == RegisterWindowMessageW(L"PC_Latency_Stats_Ping")) {
        state->mark(0, 8);
        return 0;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

constexpr wchar_t kClass[] = L"Luciora.PclStats";
}  // namespace

PclStats::PclStats() {
    _message = RegisterWindowMessageW(L"PC_Latency_Stats_Ping");
    WNDCLASSW wc{};
    wc.lpfnWndProc = receive;
    wc.lpszClassName = kClass;
    wc.hInstance = GetModuleHandleW(nullptr);
    if (!_message || !RegisterClassW(&wc)) return;
    _window = CreateWindowExW(0, kClass, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, wc.hInstance, this);
    if (!_window) {
        UnregisterClassW(kClass, wc.hInstance);
        return;
    }
    TraceLoggingRegister(kProvider);
    TraceLoggingWrite(kProvider, "PCLStatsInit");
    TraceLoggingWrite(kProvider, "PCLStatsFlags", TraceLoggingUInt32(0, "Flags"));
}

void PclStats::start() {
    if (_window && !_worker.joinable()) _worker = std::jthread([this](const std::stop_token& token) { sendPings(token); });
}

PclStats::~PclStats() {
    if (!_window) return;
    _worker.request_stop();
    if (_worker.joinable()) _worker.join();
    DestroyWindow(static_cast<HWND>(_window));
    UnregisterClassW(kClass, GetModuleHandleW(nullptr));
    TraceLoggingWrite(kProvider, "PCLStatsShutdown");
    TraceLoggingUnregister(kProvider);
}

void PclStats::sendPings(const std::stop_token& token) const noexcept {
    std::minstd_rand rng{GetTickCount()};
    std::uniform_int_distribution<int> interval{100, 300};
    while (!token.stop_requested()) {
        std::this_thread::sleep_for(std::chrono::milliseconds{interval(rng)});
        if (token.stop_requested()) return;
        if (!TraceLoggingProviderEnabled(kProvider, 0, 0)) continue;
        DWORD pid{};
        GetWindowThreadProcessId(GetForegroundWindow(), &pid);
        if (pid != GetCurrentProcessId()) continue;
        TraceLoggingWrite(kProvider, "PCLStatsInput", TraceLoggingUInt32(_message, "MsgId"));
        PostMessageW(static_cast<HWND>(_window), _message, 0, 0);
    }
}

void PclStats::mark(uint64_t frameId, uint32_t marker) noexcept {
    if (!_window) return;
    if (marker == 8) {
        if (_frame) trace(_frame, marker);
        return;
    }
    if (marker == static_cast<uint32_t>(radray::gpu::LatencyMarker::InputSample))
        _frame = frameId;
    else {
        if (marker != static_cast<uint32_t>(radray::gpu::LatencyMarker::TriggerFlash)) _frame = 0;
        trace(frameId, marker);
    }
}
}  // namespace luciora
