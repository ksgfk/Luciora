#pragma once

#include <functional>
#include <optional>
#include <span>
#include <string_view>
#include <variant>
#include <tuple>

#include <radray/runtime/gpu_device.h>
#include <radray/runtime/frame_slot.h>
#include <radray/gpu/tiled_pass.h>
#include <luciora/shader/rhi_program.h>
#include <luciora/shader/pass_state.h>

namespace luciora {
struct RhiPipelineLayout {
    radray::map<uint32_t, radray::shared_ptr<radray::gpu::BindingGroupLayout>> Groups;
    radray::vector<radray::gpu::PushConstantDescriptor> Pushes;
    radray::unique_ptr<radray::gpu::PipelineLayout> Layout;
    radray::Nullable<radray::shared_ptr<radray::gpu::BindingGroupLayout>> GetGroupLayout(uint32_t slot) const;
};
struct RhiComputeKey {
    const RhiShaderProgram* Shader{};
    uint32_t Variant{};
    radray::shared_ptr<RhiPipelineLayout> ExplicitLayout;
    friend bool operator==(const RhiComputeKey&, const RhiComputeKey&) = default;
};
struct RhiGraphicsKey {
    const RhiShaderProgram* Shader{};
    uint32_t Variant{};
    radray::shared_ptr<RhiPipelineLayout> ExplicitLayout;
    radray::vector<radray::gpu::VertexBufferLayout> VertexLayouts;
    radray::vector<radray::VertexInputAttribute> VertexAttributes;
    radray::gpu::PrimitiveState Primitive = radray::gpu::PrimitiveState::Default();
    std::optional<radray::gpu::DepthStencilState> DepthStencil;
    radray::gpu::MultiSampleState MultiSample = radray::gpu::MultiSampleState::Default();
    radray::vector<radray::gpu::ColorTargetState> ColorTargets;
    bool EnablePixelStage{true};
    std::optional<RhiComputeKey> PixelLocalVariant;
    friend bool operator==(const RhiGraphicsKey&, const RhiGraphicsKey&) = default;
};
class SrpMaterialPass {
public:
    radray::string LightMode;
    uint64_t KeywordMask;
    SrpPassStateTemplate State;
    radray::shared_ptr<RhiShaderProgram> Shader;
    mutable radray::vector<radray::shared_ptr<RhiPipelineLayout>> VariantLayouts;
    bool UsesD3D12DrawBases{};
    radray::shared_ptr<RhiShaderProgram> PixelLocalShader;
    mutable radray::vector<radray::shared_ptr<RhiPipelineLayout>> PixelLocalLayouts;
    std::optional<uint32_t> FindVariant(std::string_view name) const noexcept;
};

class MaterialArchetype {
public:
    radray::vector<SrpMaterialPass> Passes;
    const SrpMaterialPass* Find(std::string_view lightMode, uint64_t mask) const noexcept;
};

radray::array<uint32_t, 8> PackDigest(std::span<const radray::byte> bytes) noexcept;

struct ProgramSource {
    radray::array<uint32_t, 8> Digest{};
    // Metadata is immutable once published. Only the render worker consumes Bytecode.
    RhiPackage Pack;
};
struct MountShaderPacks {
    uint64_t Generation;
    radray::vector<radray::shared_ptr<ProgramSource>> Packs;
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
    radray::shared_ptr<ProgramSource> Source;
    radray::string Shader;
};
struct ReleaseMaterial {
    uint64_t Handle;
};
using MaterialChange = std::variant<MountShaderPacks, RegisterMaterial, RetainMaterial, RegisterPackMaterial, ReleaseMaterial>;

void SetPolygonMode(radray::gpu::PrimitiveState& primitive, const radray::gpu::Device& device, bool wireframe) noexcept;

// All library operations run on the render worker, including releasing asset references.
class RhiPipelineLibrary final {
public:
    uint32_t IndirectDrawLimit() const noexcept;
    explicit RhiPipelineLibrary(radray::DeviceContext& device);
    // A world owns its PSOs and shares immutable shader assets with the session.
    radray::unique_ptr<RhiPipelineLibrary> CreateWorldLibrary() const;
    void ActivateWorldLibrary(RhiPipelineLibrary& world) noexcept;
    RhiPipelineLibrary& WorldLibrary() noexcept;
    uint64_t WorldRevision() const noexcept;
    const MaterialArchetype* Material(uint64_t handle) const noexcept;
    bool LoadDefaults(const radray::shared_ptr<ProgramSource>& source);
    const MaterialArchetype* Builtin(std::string_view shader) const noexcept;
    struct FullscreenPass {
        radray::shared_ptr<RhiPipelineLayout> Layout;
        radray::gpu::GraphicsPipelineState* Pipeline{};
        radray::map<radray::string, RhiBindingLocation, std::less<>> Bindings;
        uint64_t UniformAlignment{};
        // Fixed bindings for the window path. Other fullscreen passes use named inputs.
        radray::shared_ptr<radray::gpu::BindingGroupLayout> OutputGroup;
        RhiBindingRef SceneColor{}, OutputParameters{};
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
    radray::Nullable<radray::shared_ptr<RhiPipelineLayout>> Layout(const SrpMaterialPass& pass, uint32_t variant, bool pixelLocal = false);
    radray::Nullable<radray::gpu::GraphicsPipelineState*> Graphics(const RhiGraphicsKey& original, const radray::gpu::TiledStageTarget* target = nullptr);
    radray::Nullable<radray::gpu::ComputePipelineState*> Compute(const RhiComputeKey& key);

private:
    struct CompiledPack {
        radray::weak_ptr<ProgramSource> Source;
        radray::map<radray::string, MaterialArchetype, std::less<>> Materials;
    };
    radray::shared_ptr<const CompiledPack> ResolvePack(const radray::shared_ptr<ProgramSource>& source);
    void Retire(radray::FrameSlot& slot, const RhiShaderProgram* shader);
    bool Replace(std::span<const radray::shared_ptr<ProgramSource>> packs);
    radray::gpu::Device& _device;
    radray::Nullable<radray::gpu::PipelineCache*> _nativeCache;
    struct WorldTag {};
    RhiPipelineLibrary(const RhiPipelineLibrary& session, WorldTag);
    RhiPipelineLibrary* _activeWorld{};
    uint64_t _worldRevision{};
    bool _world{};
    struct GroupCache {
        radray::vector<radray::gpu::BindingDescriptor> Entries;
        radray::weak_ptr<radray::gpu::BindingGroupLayout> Object;
    };
    radray::unordered_map<size_t, radray::vector<GroupCache>> _groups;
    radray::unordered_map<size_t, radray::vector<radray::weak_ptr<RhiPipelineLayout>>> _layouts;
    struct ComputeObject {
        RhiComputeKey Key;
        radray::unique_ptr<radray::gpu::ComputePipelineState> State;
    };
    radray::vector<ComputeObject> _compute;
    struct CustomGraphicsPipeline {
        RhiGraphicsKey Key;
        std::optional<radray::gpu::TiledStageTarget> Target;
        radray::unique_ptr<radray::gpu::GraphicsPipelineState> State;
    };
    radray::map<const RhiShaderProgram*, radray::vector<CustomGraphicsPipeline>> _customGraphicsPipelines;
    uint64_t _generation{};
    radray::map<std::tuple<const RhiShaderProgram*, uint32_t, radray::gpu::TextureFormat, radray::gpu::TextureFormat, radray::string, uint64_t>, FullscreenPass> _fullscreen;
    // Material aliases own the source. Packs stay here until all aliases and queued mounts expire.
    radray::vector<radray::shared_ptr<const CompiledPack>> _packs;
    radray::shared_ptr<ProgramSource> _defaultSource;
    radray::shared_ptr<const CompiledPack> _defaults;
    radray::map<radray::string, radray::shared_ptr<const MaterialArchetype>, std::less<>> _materials;
    radray::unordered_map<uint64_t, radray::shared_ptr<const MaterialArchetype>> _registered;
};
}  // namespace luciora
