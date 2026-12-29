#pragma once

#include <cstdint>
#include <string_view>

namespace luciora::platform {

enum class GpuUploadDisableReason : uint8_t {
    None = 0u,
    EnvOverride = 1u,
    NsightInterception = 2u,
    RenderDoc = 3u,
    WinPixGpuCapturer = 4u,
};

// Probes the current process for loaded graphics capture/interception layers without loading them.
// Windows checks Nvda.Graphics.Interception.dll, renderdoc.dll, and WinPixGpuCapturer.dll;
// non-Windows always returns GpuUploadDisableReason::None.
[[nodiscard]] GpuUploadDisableReason ProbeGraphicsCaptureLayer() noexcept;

// Returns true when LUCIORA_DISABLE_GPU_UPLOAD is set to a truthy ASCII token
// ("1", "true", "yes", or "on", case-insensitive after trimming ASCII whitespace).
[[nodiscard]] bool IsGpuUploadDisabledByEnv() noexcept;

// Evaluates live capture DLL presence and LUCIORA_DISABLE_GPU_UPLOAD without using the cache.
// A loaded capture layer takes precedence over EnvOverride when reporting the reason.
[[nodiscard]] GpuUploadDisableReason ProbeGpuUploadDisableReason() noexcept;

// Returns the cached reason for disabling D3D12_HEAP_TYPE_GPU_UPLOAD / DeviceUpload allocations.
// Lazily probes once on first call for lock-free hot-path reads; call RefreshCaptureProbe() after
// mutating process environment variables in tests or diagnostics.
[[nodiscard]] GpuUploadDisableReason CachedGpuUploadDisableReason() noexcept;

// Convenience query: returns true when GPU upload heaps must fall back to HostUpload / HostOnly.
[[nodiscard]] bool IsGpuUploadHeapDisabled() noexcept;

// Re-evaluates ProbeGpuUploadDisableReason(), updates the cached policy, and returns it.
GpuUploadDisableReason RefreshCaptureProbe() noexcept;

// Re-evaluates ProbeGpuUploadDisableReason() only when the cached policy is uninitialized or None,
// allowing late-loaded capture layers or dynamic env overrides to take effect at runtime boundaries
// without repeating OS queries once disabled. When outTransitionedFromNone is non-null, sets it to
// true iff this call transitioned the cached policy from None to a non-None disable reason.
GpuUploadDisableReason RefreshCaptureProbeIfEnabled(bool* outTransitionedFromNone = nullptr) noexcept;

// Returns a stable diagnostic name for logging a GpuUploadDisableReason value.
[[nodiscard]] std::string_view GpuUploadDisableReasonName(GpuUploadDisableReason reason) noexcept;

}  // namespace luciora::platform
