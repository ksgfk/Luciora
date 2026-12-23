#pragma once

#include <memory_resource>
#include <span>
#include <string_view>

#include <luciora/graph/resource_uploads.h>
#include <luciora/shader/rhi_pipeline_library.h>

namespace luciora {
class DataDrivenBlitPass final {
public:
    static std::optional<DataDrivenBlitPass> Decode(std::span<const radray::byte> payload, luciora_gpu_renderer* owner,
                                                    std::pmr::memory_resource& memory, const RhiPipelineLibrary* registrations);
    const luciora_gpu_texture* Destination() const noexcept;
    bool Samples(const luciora_gpu_texture* texture) const noexcept;
    void AddPass(radray::RDGBuilder& graph, FrameTextureImports& imports, RhiPipelineLibrary& library) const;

private:
    struct Input {
        std::string_view Name;
        const luciora_gpu_texture* Texture{};
        std::span<const radray::byte> Constants;
    };

    const luciora_gpu_texture* _destination{};
    std::string_view _shader, _mode, _variant;
    uint64_t _material{};
    uint64_t _mask{};
    std::span<Input> _inputs;
    std::pmr::memory_resource* _memory{};
};
}  // namespace luciora
