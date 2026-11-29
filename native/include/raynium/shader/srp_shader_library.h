#pragma once

#include <optional>
#include <span>
#include <string_view>
#include <variant>

#include <radray/runtime/gpu_device.h>
#include <radray/runtime/material_tag.h>
#include <radray/runtime/pipeline_layout_registry.h>
#include <radray/runtime/pso_cache.h>
#include <radray/runtime/shader_asset.h>
#include <raynium/shader/srp_shader_pack.h>

namespace raynium {
class SrpMaterialPass {
public:
    radray::string LightMode;
    uint64_t KeywordMask;
    radray::string RenderState;
    radray::AssetRef<radray::ShaderAsset> Shader;
    mutable radray::vector<radray::shared_ptr<radray::GpuPipelineLayout>> VariantLayouts;
    bool UsesD3D12DrawBases{};
    std::optional<uint32_t> FindVariant(std::string_view name) const noexcept;
};

class MaterialArchetype {
public:
    radray::MaterialTagSet Tags;
    radray::vector<SrpMaterialPass> Passes;
    const SrpMaterialPass* Find(std::string_view lightMode, uint64_t mask) const noexcept;
};

struct SrpPackSource {
    radray::vector<radray::byte> Bytes;
    SrpShaderPack Pack;
};
struct MountShaderPacks {
    uint64_t Generation;
    radray::vector<radray::shared_ptr<const SrpPackSource>> Packs;
};
struct RegisterMaterial {
    uint64_t Handle, Generation;
    radray::string Shader;
};
struct RetainMaterial {
    uint64_t Handle, Source;
};
struct RegisterPackMaterial {
    uint64_t Handle;
    radray::shared_ptr<const SrpPackSource> Source;
    radray::string Shader;
};
struct ReleaseMaterial {
    uint64_t Handle;
};
using MaterialChange = std::variant<MountShaderPacks, RegisterMaterial, RetainMaterial, RegisterPackMaterial, ReleaseMaterial>;

// All library operations run on the render worker, including releasing asset references.
class SrpShaderLibrary final {
public:
    explicit SrpShaderLibrary(radray::DeviceContext& device);
    const MaterialArchetype* Material(uint64_t handle) const noexcept;
    bool LoadDefaults(const radray::shared_ptr<const SrpPackSource>& source);
    const MaterialArchetype* Builtin(std::string_view shader) const noexcept;
    void Apply(std::span<const MaterialChange> changes, radray::FrameSlot& slot);
    [[nodiscard]] bool IsRegistered(uint64_t handle) const noexcept;
    const SrpMaterialPass* Find(std::string_view shader, std::string_view lightMode, uint64_t mask = 0) const noexcept;
    const SrpMaterialPass* Find(uint64_t handle, std::string_view lightMode, uint64_t mask) const noexcept;
    radray::Nullable<radray::shared_ptr<radray::GpuPipelineLayout>> Layout(const SrpMaterialPass& pass, uint32_t variant);
    radray::Nullable<radray::gpu::GraphicsPipelineState*> Graphics(const radray::GraphicsPsoKey& key);
    radray::Nullable<radray::gpu::GraphicsPipelineState*> TerrainWireframe(const radray::GraphicsPsoKey& key);
    radray::Nullable<radray::gpu::ComputePipelineState*> Compute(const radray::ComputePsoKey& key);

private:
    struct CompiledPack {
        radray::shared_ptr<const SrpPackSource> Source;
        radray::map<radray::string, MaterialArchetype, std::less<>> Materials;
    };
    radray::shared_ptr<const CompiledPack> ResolvePack(const radray::shared_ptr<const SrpPackSource>& source);
    bool Replace(std::span<const radray::shared_ptr<const SrpPackSource>> packs);
    radray::gpu::Device& _device;
    radray::Nullable<radray::gpu::PipelineCache*> _nativeCache;
    radray::AssetManager _assets;
    radray::PipelineLayoutRegistry _layouts;
    radray::PsoCache _pipelines;
    enum class GraphicsPipelineKind : uint8_t { WideVertexInput,
                                                TerrainWireframe };
    struct CustomGraphicsPipeline {
        radray::GraphicsPsoKey Key;
        GraphicsPipelineKind Kind;
        radray::unique_ptr<radray::gpu::GraphicsPipelineState> State;
    };
    radray::map<radray::UntypedAssetHandle, radray::vector<CustomGraphicsPipeline>> _customGraphicsPipelines;
    radray::MaterialTagTable _tags;
    uint64_t _generation{};
    radray::vector<radray::weak_ptr<const CompiledPack>> _packs;
    radray::shared_ptr<const CompiledPack> _defaults;
    radray::map<radray::string, radray::shared_ptr<const MaterialArchetype>, std::less<>> _materials;
    radray::unordered_map<uint64_t, radray::shared_ptr<const MaterialArchetype>> _registered;
};
}  // namespace raynium
