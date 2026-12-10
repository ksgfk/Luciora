#pragma once
#include <luciora/shader/srp_shader_library.h>

#include <cstdint>
#include <span>

#include <radray/gpu/types.h>
#include <radray/inline_vector.h>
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
                       radray::unique_ptr<MeshPassResources>& output, bool linearWorld = false);
    const MeshPassResources* LinearWorld() const;
    std::span<const TerrainBindingGroup> Groups(uint32_t stage) const noexcept;
    bool SupportsWireframe() const noexcept;
    radray::gpu::GraphicsPipelineState* Pipeline(uint32_t stage, bool wireframe, bool compact,
                                                 std::span<const radray::gpu::TextureFormat> colors,
                                                 radray::gpu::TextureFormat depth) const;

private:
    static bool SupportsTerrainTargets(radray::gpu::Device& device);
    static radray::GraphicsPsoKey TerrainRasterState(uint32_t stage);
    struct Program {
        struct State {
            radray::InlineVector<radray::gpu::TextureFormat, 2> Colors;
            radray::gpu::TextureFormat Depth;
            radray::gpu::GraphicsPipelineState* Pso;
        };
        radray::GraphicsPsoKey Key;
        radray::InlineVector<State, 2> States;
    };
    struct Objects {
        radray::array<radray::array<TerrainBindingGroup, 3>, 6> Groups;
        radray::array<Program, 7> Regular;
        radray::array<Program, 2> Compact;
        Program CompactWire;
    };

    MeshPassResources(radray::gpu::Device& device, SrpShaderLibrary& library, const MaterialArchetype& terrain);
    radray::gpu::GraphicsPipelineState* Resolve(Program& program, std::span<const radray::gpu::TextureFormat> colors,
                                                radray::gpu::TextureFormat depth) const;
    radray::gpu::Device& _device;
    SrpShaderLibrary& _library;
    const MaterialArchetype& _terrain;
    mutable radray::unique_ptr<MeshPassResources> _linear;

    radray::unique_ptr<Objects> _objects;
};
}  // namespace luciora
