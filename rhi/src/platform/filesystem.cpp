#include <luciora/platform/filesystem.h>

#include <luciora/platform.h>

#include <system_error>

#if defined(LUCIORA_PLATFORM_WINDOWS)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#else
#include <unistd.h>
#endif

namespace luciora::platform {

uint32_t CurrentProcessId() noexcept {
#if defined(LUCIORA_PLATFORM_WINDOWS)
    return static_cast<uint32_t>(::GetCurrentProcessId());
#else
    return static_cast<uint32_t>(::getpid());
#endif
}

bool AtomicReplaceFile(const std::filesystem::path& source, const std::filesystem::path& target) {
#if defined(LUCIORA_PLATFORM_WINDOWS)
    const auto src = source.wstring();
    const auto dst = target.wstring();
    if (::MoveFileExW(src.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0) {
        return true;
    }
    return ::MoveFileExW(src.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
#else
    std::error_code ec;
    std::filesystem::rename(source, target, ec);
    return !ec;
#endif
}

}  // namespace luciora::platform
