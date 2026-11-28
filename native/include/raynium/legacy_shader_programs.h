#pragma once

#include <raynium/render_program.h>

namespace raynium {
class LegacyShaderPrograms final {
public:
    static bool Create(std::span<const radray::byte> bytes, radray::unique_ptr<LegacyShaderPrograms>& result);
    RasterProgram* GetProgram(
        radray::gpu::Device& device,
        std::string_view name,
        std::span<const radray::byte> external = {});

private:
    explicit LegacyShaderPrograms(radray::vector<radray::byte> bytes);

    radray::vector<radray::byte> _bytes;
    radray::vector<ShaderPackEntry> _entries;
    radray::unordered_map<radray::string, radray::unique_ptr<RasterProgram>> _programs;
};
}  // namespace raynium
