#include <luciora/frame.h>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <memory>
#include <string_view>

#define CHECK(expr)                                                           \
    do {                                                                      \
        if (!(expr)) {                                                        \
            std::fprintf(stderr, "Failed at line %d: %s\n", __LINE__, #expr); \
            return 1;                                                         \
        }                                                                     \
    } while (false)

int main(int argc, char** argv) {
    CHECK(argc == 2);
    const std::string_view name{argv[1]};
    CHECK(name == "vulkan" || name == "d3d12");
    const bool dxgi = name == "d3d12";
    constexpr auto kInvalid = LUCIORA_RUNTIME_INVALID_ARGUMENT;
    const auto hwnd = CreateWindowExW(0, L"STATIC", L"Luciora", WS_OVERLAPPEDWINDOW, 0, 0, 480, 360, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    CHECK(hwnd);
    const std::unique_ptr<HWND__, decltype(&DestroyWindow)> window(hwnd, DestroyWindow);
    const luciora_runtime_desc desc{
        .CompatibleHwnd = dxgi ? nullptr : hwnd,
        .Flags = LUCIORA_RUNTIME_VALIDATION | LUCIORA_RUNTIME_PCL_STATS,
        .Backend = static_cast<uint32_t>(dxgi ? LUCIORA_BACKEND_D3D12 : LUCIORA_BACKEND_VULKAN),
    };
    luciora_device_info info{};
    luciora_runtime* ctx{};
    CHECK(luciora_runtime_create(&desc, &ctx, &info) == LUCIORA_RUNTIME_OK && ctx);
    const std::unique_ptr<luciora_runtime, decltype(&luciora_runtime_destroy)> runtime(ctx, luciora_runtime_destroy);
    CHECK(info.GpuName[0] && info.DriverVersion[0] && info.MaxBufferSize && info.MaxTextureSize && info.MinUniformOffsetAlignment);
    CHECK(info.DeviceType <= 4 && info.LowLatencySupported <= 1 && !info.Reserved);
    if (dxgi) CHECK(info.DeviceType != 0);
    std::printf("GPU: %s, driver: %s, Reflex: %u\n", info.GpuName, info.DriverVersion, info.LowLatencySupported);
    luciora_surface* surface{};
    CHECK(luciora_surface_create(ctx, nullptr, &surface) == kInvalid);
    CHECK(luciora_surface_create(ctx, hwnd, &surface) == LUCIORA_RUNTIME_OK && surface);
    std::unique_ptr<luciora_surface, decltype(&luciora_surface_destroy)> owner(surface, luciora_surface_destroy);
    luciora_surface* second{};
    CHECK(luciora_surface_create(ctx, hwnd, &second) == kInvalid && !second);
    uint64_t id{};
    uint32_t paced{}, count{};
    luciora_pacing_desc pacing{};
    luciora_frame* token{};
    CHECK(luciora_frame_begin(surface, &pacing, nullptr, &id, &paced) == kInvalid);
    CHECK(luciora_frame_begin(surface, nullptr, &token, &id, &paced) == kInvalid);
    pacing = {.ReflexMode = 4};
    CHECK(luciora_frame_begin(surface, &pacing, &token, &id, &paced) == kInvalid);
    pacing = {.ReflexMode = LUCIORA_REFLEX_DISABLED, .MinimumIntervalUs = 1};
    CHECK(luciora_frame_begin(surface, &pacing, &token, &id, &paced) == kInvalid);
    pacing = {.ReflexMode = LUCIORA_REFLEX_OFF, .Vsync = 2};
    CHECK(luciora_frame_begin(surface, &pacing, &token, &id, &paced) == kInvalid);
    pacing = {.ReflexMode = LUCIORA_REFLEX_OFF, .Reserved = 1};
    CHECK(luciora_frame_begin(surface, &pacing, &token, &id, &paced) == kInvalid);
    pacing = {.ReflexMode = LUCIORA_REFLEX_ON};
    CHECK(luciora_frame_begin(surface, &pacing, &token, nullptr, &paced) == kInvalid);
    CHECK(luciora_frame_begin(surface, &pacing, &token, &id, nullptr) == kInvalid);
    CHECK(luciora_surface_set_latency_marker(surface, 1, 8) == kInvalid);
    CHECK(luciora_surface_set_latency_marker(surface, 0, 1) == kInvalid);
    CHECK(luciora_surface_get_latency_timings(surface, nullptr, 1, &count) == kInvalid);
    CHECK(luciora_surface_get_latency_timings(surface, nullptr, 0, nullptr) == kInvalid);
    luciora_present_desc frame{};
    luciora_present_result result{};
    pacing = {};
    auto invalid = [&](const luciora_present_desc* desc, luciora_present_result* out) {
        return !luciora_frame_begin(surface, &pacing, &token, &id, &paced) && token && !id && !paced && luciora_frame_submit(token, desc, out) == kInvalid;
    };
    CHECK(invalid(nullptr, &result));
    CHECK(invalid(&frame, nullptr));
    CHECK(invalid(&frame, &result));
    frame.Width = 1;
    CHECK(invalid(&frame, &result));
    frame.Width = 0;
    frame.Height = 1;
    CHECK(invalid(&frame, &result));
    frame.Width = frame.Height = 1;
    frame.Flags = 2;
    CHECK(invalid(&frame, &result));
    frame.Flags = 0;
    frame.Reserved = 1;
    CHECK(invalid(&frame, &result));
    uint64_t previous{};
    CHECK(!luciora_frame_begin(surface, &pacing, &token, &id, &paced));
    luciora_frame* duplicate{};
    CHECK(luciora_frame_begin(surface, &pacing, &duplicate, &id, &paced) == kInvalid && !duplicate);
    luciora_frame_cancel(token);
    CHECK(luciora_frame_submit(token, &frame, &result) == kInvalid);
    CHECK(!luciora_frame_begin(surface, &pacing, &token, &id, &paced));
    CHECK(!luciora_surface_notify_hidden(surface));
    CHECK(luciora_frame_submit(token, &frame, &result) == kInvalid);
    for (unsigned i = 0; i < 36; ++i) {
        if (i == 18) CHECK(MoveWindow(hwnd, 0, 0, 640, 480, FALSE));
        if (i == 24) {
            CHECK(luciora_surface_notify_hidden(surface) == LUCIORA_RUNTIME_OK);
            CHECK(luciora_surface_notify_hidden(surface) == LUCIORA_RUNTIME_OK);
        }
        RECT rect{};
        CHECK(GetClientRect(hwnd, &rect));
        const unsigned mode = 1 + (i / 6) % 3;
        const uint32_t interval_us = mode == 1 && (i % 2 == 0) ? 0u : 4167u;
        const uint32_t vsync = i >= 30 ? 1u : 0u;
        pacing = {.WaitTimeoutMs = 100, .ReflexMode = mode, .MinimumIntervalUs = interval_us, .Vsync = vsync};
        const auto status = luciora_frame_begin(surface, &pacing, &token, &id, &paced);
        if (info.LowLatencySupported) {
            CHECK(status == LUCIORA_RUNTIME_OK || status == LUCIORA_RUNTIME_TIMEOUT);
            CHECK(id > previous && (!paced || ((mode != 1 || interval_us > 0) && status == LUCIORA_RUNTIME_OK)));
            if (previous) CHECK(luciora_surface_set_latency_marker(surface, previous, LUCIORA_INPUT_SAMPLE) == kInvalid);
            previous = id;
            CHECK(luciora_surface_set_latency_marker(surface, id, LUCIORA_SIMULATION_START) == LUCIORA_RUNTIME_OK);
            CHECK(luciora_surface_set_latency_marker(surface, id, LUCIORA_INPUT_SAMPLE) == LUCIORA_RUNTIME_OK);
            CHECK(luciora_surface_set_latency_marker(surface, id, LUCIORA_SIMULATION_END) == LUCIORA_RUNTIME_OK);
        } else {
            CHECK(status == LUCIORA_RUNTIME_UNSUPPORTED && !id && !paced);
            pacing = {.WaitTimeoutMs = 100, .ReflexMode = LUCIORA_REFLEX_DISABLED, .Vsync = vsync};
            CHECK(!luciora_frame_begin(surface, &pacing, &token, &id, &paced));
        }
        frame = {static_cast<uint32_t>(rect.right), static_cast<uint32_t>(rect.bottom), {i / 36.0f, 0.2f, 0.5f, 1.0f}, i == 27 ? 1u : 0u, 0u};
        CHECK(luciora_frame_submit(token, &frame, &result) == LUCIORA_RUNTIME_OK && result.Presented);
        CHECK(luciora_frame_submit(token, &frame, &result) == kInvalid);
    }
    luciora_latency_timing_sample samples[64]{};
    const auto expected = info.LowLatencySupported ? LUCIORA_RUNTIME_OK : LUCIORA_RUNTIME_UNSUPPORTED;
    CHECK(luciora_surface_get_latency_timings(surface, samples, 64, &count) == expected && count <= 64);
    pacing = {.WaitTimeoutMs = 100, .ReflexMode = LUCIORA_REFLEX_DISABLED, .Vsync = 1};
    CHECK(luciora_frame_begin(surface, &pacing, &token, &id, &paced) == LUCIORA_RUNTIME_OK && id > previous && !paced);
    CHECK(luciora_surface_set_latency_marker(surface, id, LUCIORA_SIMULATION_START) == LUCIORA_RUNTIME_OK);
    CHECK(luciora_surface_set_latency_marker(surface, id, LUCIORA_INPUT_SAMPLE) == LUCIORA_RUNTIME_OK);
    CHECK(luciora_surface_set_latency_marker(surface, id, LUCIORA_SIMULATION_END) == LUCIORA_RUNTIME_OK);
    frame.Flags = 0;
    CHECK(luciora_frame_submit(token, &frame, &result) == LUCIORA_RUNTIME_OK && result.Presented);
    CHECK(luciora_frame_submit(token, &frame, &result) == kInvalid);
    CHECK(luciora_surface_set_latency_marker(surface, id, LUCIORA_INPUT_SAMPLE) == (info.LowLatencySupported ? kInvalid : LUCIORA_RUNTIME_UNSUPPORTED));
    previous = id;
    pacing = {.WaitTimeoutMs = 0, .ReflexMode = LUCIORA_REFLEX_DISABLED, .Vsync = 0};
    CHECK(luciora_frame_begin(surface, &pacing, &token, &id, &paced) == LUCIORA_RUNTIME_OK && !id && !paced);
    CHECK(luciora_frame_submit(token, &frame, &result) == LUCIORA_RUNTIME_OK && result.Presented);

    // Destroying a surface with an open frame must free the runtime's slot for its replacement.
    CHECK(luciora_frame_begin(surface, &pacing, &token, &id, &paced) == LUCIORA_RUNTIME_OK);
    owner.reset();
    CHECK(luciora_surface_create(ctx, hwnd, &surface) == LUCIORA_RUNTIME_OK && surface);
    owner.reset(surface);
    CHECK(luciora_frame_begin(surface, &pacing, &token, &id, &paced) == LUCIORA_RUNTIME_OK);
    CHECK(luciora_frame_submit(token, &frame, &result) == LUCIORA_RUNTIME_OK && result.Presented);
}
