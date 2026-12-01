#include <raynium/platform/utf8_path.h>

#include <radray/platform.h>
#include <radray/text_encoding.h>

namespace raynium::platform {
std::optional<std::filesystem::path> AbsoluteUtf8Path(std::string_view text) {
    if (text.empty() || text.find('\0') != text.npos || !radray::IsValidUtf8(text)) return std::nullopt;
#ifdef RADRAY_PLATFORM_WINDOWS
    auto wide = radray::ToWideChar(text);
    if (!wide) return std::nullopt;
    std::filesystem::path path{wide->c_str()};
#else
    std::filesystem::path path{text};
#endif
    if (!path.is_absolute()) return std::nullopt;
    return path;
}
}  // namespace raynium::platform
