#pragma once

#include <memory_resource>
#include <span>
#include <string_view>

#include <raynium/session/resource_uploads.h>
#include <raynium/shader/srp_shader_library.h>

namespace raynium {
class DataDrivenBlitPass final {
public:
    static std::optional<DataDrivenBlitPass> Decode(std::span<const radray::byte> payload, rn_renderer* owner,
                                                    std::pmr::memory_resource& memory, const SrpShaderLibrary* registrations);
    void AddPass(radray::RDGBuilder& graph, FrameTextureImports& imports, SrpShaderLibrary& library) const;

private:
    struct Input {
        std::string_view Name;
        const rn_texture* Texture{};
        std::span<const radray::byte> Constants;
    };

    const rn_texture* _destination{};
    std::string_view _shader, _mode, _variant;
    uint64_t _material{};
    uint64_t _mask{};
    std::span<Input> _inputs;
    std::pmr::memory_resource* _memory{};
};
}  // namespace raynium
