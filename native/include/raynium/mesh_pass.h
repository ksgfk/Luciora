#pragma once

#include <cstdint>
#include <span>

#include <radray/gpu/types.h>
#include <radray/nullable.h>
#include <radray/runtime/pso_cache.h>
#include <radray/types.h>
#include <raynium/render_resources.h>
#include <raynium/resource_uploads.h>
#include <raynium/shader_pack.h>

namespace raynium {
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
struct MaterialArchetype;

enum class TerrainInput { Frame, Atlas, Lightmap, AtlasSampler, LightSampler, DepthBounds, Coeff0, Coeff1 };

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
    static bool CreateLegacy(
        radray::gpu::Device& device,
        std::span<const radray::byte> shaders,
        radray::unique_ptr<MeshPassResources>& output,
        radray::Nullable<radray::gpu::PipelineCache*> cache = nullptr);
    static bool Create(radray::gpu::Device& device, SrpShaderLibrary& library, const MaterialArchetype& terrain,
                       radray::unique_ptr<MeshPassResources>& output);
    std::span<const TerrainBindingGroup> Groups(uint32_t stage) const noexcept;
    bool SupportsWireframe() const noexcept;
    radray::gpu::GraphicsPipelineState* WireframePipeline() const noexcept;
    radray::gpu::GraphicsPipelineState* Pipeline(uint32_t pass, bool wireframe = false) const noexcept;

private:
    static bool SupportsTerrainTargets(radray::gpu::Device& device);
    static radray::GraphicsPsoKey TerrainRasterState(uint32_t stage, bool wireframe);
    static radray::unique_ptr<radray::gpu::GraphicsPipelineState> CreateLegacyTerrainPipeline(
        radray::gpu::Device& device, const ShaderProgram& program, radray::gpu::Shader* vs, radray::gpu::Shader* ps,
        radray::gpu::PipelineLayout* layout, uint32_t stage, bool wireframe, radray::Nullable<radray::gpu::PipelineCache*> cache);

    struct Program {
        radray::unique_ptr<ShaderProgram> Shader;
        radray::unique_ptr<radray::gpu::PipelineLayout> PipelineLayout;
        radray::unique_ptr<radray::gpu::Shader> Vs;
        radray::unique_ptr<radray::gpu::Shader> Ps;
        radray::unique_ptr<radray::gpu::GraphicsPipelineState> Pipeline;
    };

    struct LegacyObjects {
        radray::shared_ptr<radray::gpu::BindingGroupLayout> PassGroupLayout;
        radray::shared_ptr<radray::gpu::BindingGroupLayout> MaterialGroupLayout;
        radray::shared_ptr<radray::gpu::BindingGroupLayout> OitGroupLayout;
        radray::array<Program, 6> Programs;
        radray::unique_ptr<radray::gpu::GraphicsPipelineState> Wireframe;
    };

    struct Objects {
        radray::unique_ptr<LegacyObjects> Legacy;
        radray::array<radray::array<TerrainBindingGroup, 3>, 6> Groups;
        radray::array<radray::gpu::GraphicsPipelineState*, 7> States{};
    };

    explicit MeshPassResources(radray::unique_ptr<Objects> objects);

    radray::unique_ptr<Objects> _objects;
};
}  // namespace raynium
