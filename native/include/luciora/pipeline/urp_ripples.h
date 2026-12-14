#pragma once

#include <optional>
#include <luciora/pipeline/world_renderer.h>

namespace luciora {
class UrpRipples final {
public:
    static constexpr uint32_t kBlocks = 24, kExtent = kBlocks * 8;
    struct Patch {
        float X, Z;
        uint32_t Motion, Remap;
        radray::array<uint32_t, kBlocks> Rows;

        // Bits 0..15 are signed displacements in blocks. Zero in the high word
        // starts with calm water, otherwise it is the one-based previous tile.
        static uint32_t Mapping(uint32_t tile, int32_t dx, int32_t dz);
    };
    static_assert(sizeof(Patch) == 112);

    static bool Record(SrpShaderLibrary& library, WorldDraws& draws, std::optional<UrpRipples>& history, bool enabled);
    static bool Integrate(SrpShaderLibrary& library, const MaterialArchetype& material, radray::RDGBuilder& graph,
                          radray::RDGBufferHandle patches, radray::RDGTextureHandle previous, radray::RDGTextureHandle output,
                          uint32_t count, float seconds);

private:
    struct Origin {
        int32_t Entity, X, Z, Level;
    };
    explicit UrpRipples(radray::IntrusivePtr<radray::GpuTexture> image);
    static radray::IntrusivePtr<radray::GpuTexture> CreateImage(radray::gpu::Device& device, uint32_t count);
    radray::IntrusivePtr<radray::GpuTexture> _image, _spare;
    radray::array<Origin, 8> _origins{};
    float _seconds{};
    uint32_t _frame{}, _environment{}, _count{};
};
}  // namespace luciora
