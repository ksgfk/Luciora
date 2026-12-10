#pragma once

#include <memory_resource>
#include <span>
#include <string_view>

#include <luciora/graph/resource_uploads.h>
#include <luciora/shader/srp_shader_library.h>

namespace luciora {
class DataDrivenBlitPass final {
public:
    static std::optional<DataDrivenBlitPass> Decode(std::span<const radray::byte> payload, lc_renderer* owner,
                                                    std::pmr::memory_resource& memory, const SrpShaderLibrary* registrations);
    const lc_texture* Destination() const noexcept;
    bool Samples(const lc_texture* texture) const noexcept;
    void AddPass(radray::RDGBuilder& graph, FrameTextureImports& imports, SrpShaderLibrary& library) const;

private:
    struct Input {
        std::string_view Name;
        const lc_texture* Texture{};
        std::span<const radray::byte> Constants;
    };

    const lc_texture* _destination{};
    std::string_view _shader, _mode, _variant;
    uint64_t _material{};
    uint64_t _mask{};
    std::span<Input> _inputs;
    std::pmr::memory_resource* _memory{};
};
}  // namespace luciora
