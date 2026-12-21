#pragma once

#include <functional>
#include <optional>
#include <span>
#include <string_view>
#include <variant>
#include <tuple>

#include <radray/runtime/gpu_device.h>
#include <radray/runtime/material_tag.h>
#include <radray/runtime/pipeline_layout_registry.h>
#include <radray/runtime/pso_cache.h>
#include <radray/runtime/shader_asset.h>
#include <luciora/shader/srp_shader_pack.h>
#include <luciora/shader/pass_state.h>

namespace luciora {
class SrpMaterialPass {
public:
    radray::string LightMode;
    uint64_t KeywordMask;
    SrpPassStateTemplate State;
    radray::AssetRef<radray::ShaderAsset> Shader;
    mutable radray::vector<radray::shared_ptr<radray::GpuPipelineLayout>> VariantLayouts;
    bool UsesD3D12DrawBases{};
    radray::AssetRef<radray::ShaderAsset> PixelLocalShader;
    mutable radray::vector<radray::shared_ptr<radray::GpuPipelineLayout>> PixelLocalLayouts;
    std::optional<uint32_t> FindVariant(std::string_view name) const noexcept;
};

class MaterialArchetype {
public:
    radray::MaterialTagSet Tags;
    radray::vector<SrpMaterialPass> Passes;
    const SrpMaterialPass* Find(std::string_view lightMode, uint64_t mask) const noexcept;
};

radray::array<uint32_t, 8> PackDigest(std::span<const radray::byte> bytes) noexcept;

struct SrpPackSource {
    radray::array<uint32_t, 8> Digest{};
    // Metadata is immutable once published. Only the render worker consumes Bytecode.
    SrpShaderPack Pack;
};
struct MountShaderPacks {
    uint64_t Generation;
    radray::vector<radray::shared_ptr<SrpPackSource>> Packs;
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
    radray::shared_ptr<SrpPackSource> Source;
    radray::string Shader;
};
struct ReleaseMaterial {
    uint64_t Handle;
};
using MaterialChange = std::variant<MountShaderPacks, RegisterMaterial, RetainMaterial, RegisterPackMaterial, ReleaseMaterial>;

void SetPolygonMode(radray::gpu::PrimitiveState& primitive, const radray::gpu::Device& device, bool wireframe) noexcept;

// All library operations run on the render worker, including releasing asset references.
class SrpShaderLibrary final {
public:
    explicit SrpShaderLibrary(radray::DeviceContext& device);
    // A world owns its PSOs and shares immutable shader assets with the session.
    radray::unique_ptr<SrpShaderLibrary> CreateWorldLibrary() const;
    void ActivateWorldLibrary(SrpShaderLibrary& world) noexcept;
    SrpShaderLibrary& WorldLibrary() noexcept;
    uint64_t WorldRevision() const noexcept;
    const MaterialArchetype* Material(uint64_t handle) const noexcept;
    bool LoadDefaults(const radray::shared_ptr<SrpPackSource>& source);
    const MaterialArchetype* Builtin(std::string_view shader) const noexcept;
    static bool HasOutputSizes(const radray::shader::ShaderFamilyLayoutDesc& family, uint32_t type);
    struct FullscreenPass {
        radray::shared_ptr<radray::GpuPipelineLayout> Layout;
        radray::gpu::GraphicsPipelineState* Pipeline{};
        radray::map<radray::string, radray::ShaderBindingLocation, std::less<>> Bindings;
        uint64_t UniformAlignment{};
        // Fixed bindings for the window path. Other fullscreen passes use named inputs.
        radray::shared_ptr<radray::gpu::BindingGroupLayout> OutputGroup;
        radray::shader::ShaderBindingReference SceneColor{}, OutputParameters{};
        uint32_t OutputBytes{};
        bool OutputSizes{};
    };
    const FullscreenPass* Fullscreen(const SrpMaterialPass& pass, uint32_t variant, radray::gpu::TextureFormat format,
                                     radray::gpu::TextureFormat second = radray::gpu::TextureFormat::UNKNOWN);
    bool Publish(std::span<const MaterialChange> changes, const std::function<bool()>& rebuildWorld = {});
    void Apply(std::span<const MaterialChange> changes, radray::FrameSlot& slot);
    [[nodiscard]] bool IsRegistered(uint64_t handle) const noexcept;
    const SrpMaterialPass* Find(std::string_view shader, std::string_view lightMode, uint64_t mask = 0) const noexcept;
    const SrpMaterialPass* Find(uint64_t handle, std::string_view lightMode, uint64_t mask) const noexcept;
    radray::Nullable<radray::shared_ptr<radray::GpuPipelineLayout>> Layout(const SrpMaterialPass& pass, uint32_t variant, bool pixelLocal = false);
    radray::Nullable<radray::gpu::GraphicsPipelineState*> Graphics(const radray::GraphicsPsoKey& key, const radray::gpu::TiledStageTarget* target = nullptr);
    radray::Nullable<radray::gpu::ComputePipelineState*> Compute(const radray::ComputePsoKey& key);

private:
    struct CompiledPack {
        radray::weak_ptr<SrpPackSource> Source;
        radray::map<radray::string, MaterialArchetype, std::less<>> Materials;
    };
    radray::shared_ptr<const CompiledPack> ResolvePack(const radray::shared_ptr<SrpPackSource>& source);
    void RetireInvalidated(radray::FrameSlot& slot);
    bool Replace(std::span<const radray::shared_ptr<SrpPackSource>> packs);
    radray::gpu::Device& _device;
    radray::Nullable<radray::gpu::PipelineCache*> _nativeCache;
    struct WorldTag {};
    SrpShaderLibrary(const SrpShaderLibrary& session, WorldTag);
    SrpShaderLibrary* _activeWorld{};
    uint64_t _worldRevision{};
    bool _world{};
    radray::shared_ptr<radray::AssetManager> _assets;
    radray::PipelineLayoutRegistry _layouts;
    radray::PsoCache _pipelines;
    struct CustomGraphicsPipeline {
        radray::GraphicsPsoKey Key;
        std::optional<radray::gpu::TiledStageTarget> Target;
        radray::unique_ptr<radray::gpu::GraphicsPipelineState> State;
    };
    radray::map<radray::UntypedAssetHandle, radray::vector<CustomGraphicsPipeline>> _customGraphicsPipelines;
    radray::MaterialTagTable _tags;
    uint64_t _generation{};
    radray::map<std::tuple<radray::UntypedAssetHandle, uint32_t, radray::gpu::TextureFormat, radray::gpu::TextureFormat, radray::string, uint64_t>, FullscreenPass> _fullscreen;
    // Material aliases own the source. Packs stay here until all aliases and queued mounts expire.
    radray::vector<radray::shared_ptr<const CompiledPack>> _packs;
    radray::shared_ptr<SrpPackSource> _defaultSource;
    radray::shared_ptr<const CompiledPack> _defaults;
    radray::map<radray::string, radray::shared_ptr<const MaterialArchetype>, std::less<>> _materials;
    radray::unordered_map<uint64_t, radray::shared_ptr<const MaterialArchetype>> _registered;
};
}  // namespace luciora
