#include "platform/capture_probe.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <string>

#include <luciora/platform.h>

#if defined(LUCIORA_PLATFORM_WINDOWS)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#else
#include <cstdlib>
#endif

namespace luciora::platform {
namespace {

constexpr uint8_t kUncachedReason = 0xFFu;

std::atomic<uint8_t>& CachedReasonSlot() noexcept {
    static std::atomic<uint8_t> cached{kUncachedReason};
    return cached;
}

bool IsAsciiSpace(char ch) noexcept {
    return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n';
}

bool ParseTruthyFlag(std::string_view value) noexcept {
    while (!value.empty() && IsAsciiSpace(value.front())) {
        value.remove_prefix(1u);
    }
    while (!value.empty() && IsAsciiSpace(value.back())) {
        value.remove_suffix(1u);
    }
    if (value.empty() || value.size() > 5u) {
        return false;
    }
    std::array<char, 5u> lower{};
    for (size_t i = 0u; i < value.size(); ++i) {
        const auto ch = static_cast<unsigned char>(value[i]);
        lower[i] = (ch >= 'A' && ch <= 'Z') ? static_cast<char>(ch - 'A' + 'a') : static_cast<char>(ch);
    }
    const std::string_view token{lower.data(), value.size()};
    return token == "1" || token == "true" || token == "yes" || token == "on";
}

#if defined(LUCIORA_PLATFORM_WINDOWS)
bool ParseWideTruthyFlag(std::wstring_view value) noexcept {
    auto isWideSpace = [](wchar_t ch) noexcept {
        return ch == L' ' || ch == L'\t' || ch == L'\r' || ch == L'\n';
    };
    while (!value.empty() && isWideSpace(value.front())) {
        value.remove_prefix(1u);
    }
    while (!value.empty() && isWideSpace(value.back())) {
        value.remove_suffix(1u);
    }
    if (value.empty() || value.size() > 5u) {
        return false;
    }
    std::array<char, 5u> narrowed{};
    for (size_t i = 0u; i < value.size(); ++i) {
        if (static_cast<unsigned int>(value[i]) > 0x7Fu) {
            return false;
        }
        narrowed[i] = static_cast<char>(value[i]);
    }
    return ParseTruthyFlag(std::string_view{narrowed.data(), value.size()});
}
#endif

}  // namespace

GpuUploadDisableReason ProbeGraphicsCaptureLayer() noexcept {
#if defined(LUCIORA_PLATFORM_WINDOWS)
    if (::GetModuleHandleW(L"Nvda.Graphics.Interception.dll") != nullptr) {
        return GpuUploadDisableReason::NsightInterception;
    }
    if (::GetModuleHandleW(L"renderdoc.dll") != nullptr) {
        return GpuUploadDisableReason::RenderDoc;
    }
    if (::GetModuleHandleW(L"WinPixGpuCapturer.dll") != nullptr) {
        return GpuUploadDisableReason::WinPixGpuCapturer;
    }
#endif
    return GpuUploadDisableReason::None;
}

bool IsGpuUploadDisabledByEnv() noexcept {
#if defined(LUCIORA_PLATFORM_WINDOWS)
    std::array<wchar_t, 64u> stackBuf{};
    const DWORD written = ::GetEnvironmentVariableW(
        L"LUCIORA_DISABLE_GPU_UPLOAD",
        stackBuf.data(),
        static_cast<DWORD>(stackBuf.size()));
    if (written == 0u) {
        return false;
    }
    if (written < stackBuf.size()) {
        return ParseWideTruthyFlag(std::wstring_view{stackBuf.data(), written});
    }
    try {
        std::wstring dynamicBuf(written, L'\0');
        for (int attempt = 0; attempt < 4; ++attempt) {
            const DWORD copied = ::GetEnvironmentVariableW(
                L"LUCIORA_DISABLE_GPU_UPLOAD",
                dynamicBuf.data(),
                static_cast<DWORD>(dynamicBuf.size()));
            if (copied == 0u) {
                return false;
            }
            if (copied < dynamicBuf.size()) {
                return ParseWideTruthyFlag(std::wstring_view{dynamicBuf.data(), copied});
            }
            dynamicBuf.resize(copied);
        }
    } catch (...) {
        return false;
    }
    return false;
#else
    const char* value = std::getenv("LUCIORA_DISABLE_GPU_UPLOAD");  // NOLINT(concurrency-mt-unsafe)
    if (value == nullptr) {
        return false;
    }
    return ParseTruthyFlag(std::string_view{value});
#endif
}

GpuUploadDisableReason ProbeGpuUploadDisableReason() noexcept {
    const auto capture = ProbeGraphicsCaptureLayer();
    if (capture != GpuUploadDisableReason::None) {
        return capture;
    }
    if (IsGpuUploadDisabledByEnv()) {
        return GpuUploadDisableReason::EnvOverride;
    }
    return GpuUploadDisableReason::None;
}

GpuUploadDisableReason RefreshCaptureProbe() noexcept {
    const auto reason = ProbeGpuUploadDisableReason();
    CachedReasonSlot().store(static_cast<uint8_t>(reason), std::memory_order_relaxed);
    return reason;
}

GpuUploadDisableReason RefreshCaptureProbeIfEnabled(bool* outTransitionedFromNone) noexcept {
    if (outTransitionedFromNone != nullptr) {
        *outTransitionedFromNone = false;
    }
    uint8_t prev = CachedReasonSlot().load(std::memory_order_relaxed);
    if (prev != kUncachedReason && prev != static_cast<uint8_t>(GpuUploadDisableReason::None)) {
        return static_cast<GpuUploadDisableReason>(prev);
    }
    const auto reason = ProbeGpuUploadDisableReason();
    const auto next = static_cast<uint8_t>(reason);
    if (CachedReasonSlot().compare_exchange_strong(prev, next, std::memory_order_relaxed)) {
        if (outTransitionedFromNone != nullptr &&
            prev == static_cast<uint8_t>(GpuUploadDisableReason::None) &&
            reason != GpuUploadDisableReason::None) {
            *outTransitionedFromNone = true;
        }
        return reason;
    }
    // Another thread updated the slot concurrently; never downgrade a disabled state back to None.
    if (prev != kUncachedReason && prev != static_cast<uint8_t>(GpuUploadDisableReason::None)) {
        return static_cast<GpuUploadDisableReason>(prev);
    }
    if (reason != GpuUploadDisableReason::None &&
        CachedReasonSlot().compare_exchange_strong(prev, next, std::memory_order_relaxed)) {
        if (outTransitionedFromNone != nullptr && prev == static_cast<uint8_t>(GpuUploadDisableReason::None)) {
            *outTransitionedFromNone = true;
        }
        return reason;
    }
    return static_cast<GpuUploadDisableReason>(prev == kUncachedReason ? next : prev);
}

GpuUploadDisableReason CachedGpuUploadDisableReason() noexcept {
    const uint8_t raw = CachedReasonSlot().load(std::memory_order_relaxed);
    if (raw != kUncachedReason) {
        return static_cast<GpuUploadDisableReason>(raw);
    }
    return RefreshCaptureProbe();
}

bool IsGpuUploadHeapDisabled() noexcept {
    return CachedGpuUploadDisableReason() != GpuUploadDisableReason::None;
}

std::string_view GpuUploadDisableReasonName(GpuUploadDisableReason reason) noexcept {
    switch (reason) {
        case GpuUploadDisableReason::None: return "none";
        case GpuUploadDisableReason::EnvOverride: return "LUCIORA_DISABLE_GPU_UPLOAD";
        case GpuUploadDisableReason::NsightInterception: return "Nvda.Graphics.Interception.dll";
        case GpuUploadDisableReason::RenderDoc: return "renderdoc.dll";
        case GpuUploadDisableReason::WinPixGpuCapturer: return "WinPixGpuCapturer.dll";
        default: return "unknown";
    }
}

}  // namespace luciora::platform
