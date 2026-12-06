#pragma once
#include <luciora/shader/srp_shader_library.h>

#include <cstdint>
#include <span>
#include <string_view>

#include <radray/gpu/types.h>
#include <radray/nullable.h>
#include <radray/runtime/pso_cache.h>
#include <radray/types.h>
#include <luciora/bridge.h>
#include <luciora/graph/resource_uploads.h>

namespace luciora {
enum TerrainPass : uint32_t {
    Solid = 0,
    Cutout = 1,
    Translucent = 2,
    OitBounds = 3,
    OitTransmittance = 4,
    OitAccumulate = 5,
    Wireframe = 6
};

class SrpShaderLibrary;
class MaterialArchetype;

enum class TerrainInput { Frame,
                          Atlas,
                          Lightmap,
                          AtlasSampler,
                          LightSampler,
                          DepthBounds,
                          Coeff0,
                          Coeff1 };

struct TerrainBindingGroup {
    struct Binding {
        TerrainInput Input;
        uint32_t Id;
    };
    radray::shared_ptr<radray::gpu::BindingGroupLayout> Layout;
    radray::vector<Binding> Bindings;
};

class MeshPassResources final {
public:
    static bool Create(radray::gpu::Device& device, SrpShaderLibrary& library, const MaterialArchetype& terrain,
                       radray::unique_ptr<MeshPassResources>& output, std::string_view forwardMode = "luciora:vanilla_forward");
    std::span<const TerrainBindingGroup> Groups(uint32_t stage) const noexcept;
    bool SupportsWireframe() const noexcept;
    radray::gpu::GraphicsPipelineState* WireframePipeline() const noexcept;
    radray::gpu::GraphicsPipelineState* Pipeline(uint32_t pass, bool wireframe = false, bool compact = false) const noexcept;

private:
    static bool SupportsTerrainTargets(radray::gpu::Device& device);
    static radray::GraphicsPsoKey TerrainRasterState(uint32_t stage);
    struct Objects {
        radray::array<radray::array<TerrainBindingGroup, 3>, 6> Groups;
        radray::array<radray::gpu::GraphicsPipelineState*, 7> States{};
        radray::gpu::GraphicsPipelineState* CompactSolid{};
        radray::gpu::GraphicsPipelineState* CompactCutout{};
        radray::gpu::GraphicsPipelineState* CompactWire{};
    };

    explicit MeshPassResources(radray::unique_ptr<Objects> objects);

    radray::unique_ptr<Objects> _objects;
};
}  // namespace luciora
