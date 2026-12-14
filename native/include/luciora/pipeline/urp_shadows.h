#pragma once

#include <cstddef>
#include <cstdint>
#include <memory_resource>
#include <optional>
#include <span>
#include <radray/types.h>
#include <luciora/graph/world_view_globals.h>
#include <luciora/pipeline/world_renderer.h>

namespace luciora {
// A tile contains caster indices in vertex-page order, stable within a page.
// The ranges are borrowed from the same frame arena as their source meshes.
struct UrpShadowBins {
    struct Key {
        uint32_t Mask;
        uint16_t Page;
    };
    struct Tile {
        std::span<const size_t> Indices;
    };
    radray::array<Tile, 32> Tiles{};

    static UrpShadowBins Partition(std::span<const Key> keys, std::pmr::memory_resource& memory);
};

class UrpShadows final {
public:
    static std::optional<UrpShadows> Create(SrpShaderLibrary& library, const SrpMaterialPass& caster, const SrpMaterialPass& transmission);
    static void SelectLocal(WorldDraws& draws, uint32_t limit);
    bool Record(WorldDraws& draws, bool colored) const;

private:
    struct Program {
        radray::gpu::GraphicsPipelineState* Pipeline{};
        radray::shared_ptr<radray::gpu::BindingGroupLayout> Globals, Material;
        WorldViewGlobals View;
        uint32_t Texture{}, Sampler{}, Vertices{};
    };
    struct Pass;
    UrpShadows(SrpShaderLibrary& library, const SrpMaterialPass& caster, const SrpMaterialPass& transmission);
    const Program* Resolve(uint32_t index) const;
    enum class Projection : uint8_t { Sun,
                                      Transmission,
                                      Point };
    std::optional<Pass> Gather(WorldDraws& draws, Projection projection, std::span<const UrpShadowBins::Tile> tiles) const;
    static bool RecordAtlas(WorldDraws& draws, Projection projection, Pass&& data);
    SrpShaderLibrary& _library;
    const SrpMaterialPass& _caster;
    const SrpMaterialPass& _transmission;
    mutable radray::array<std::optional<Program>, 4> _programs{};
};
}  // namespace luciora
