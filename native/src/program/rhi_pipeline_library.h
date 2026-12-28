#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <variant>
#include <tuple>

#include <radray/runtime/gpu_device.h>
#include <radray/runtime/frame_slot.h>
#include <radray/gpu/tiled_pass.h>
#include "abi/device_info.h"
#include "program/rhi_program.h"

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

struct ProgramSource {
    std::array<uint8_t, 32> Digest{};
    // Metadata is immutable once published. Only the render worker consumes Bytecode.
    RhiPackage Pack;
};
struct RegisterPackMaterial {
    uint64_t Handle;
    radray::shared_ptr<ProgramSource> Source;
    radray::string Shader;
};
struct ReleaseMaterial {
    uint64_t Handle;
};
using MaterialChange = std::variant<RegisterPackMaterial, ReleaseMaterial>;

void SetPolygonMode(radray::gpu::PrimitiveState& primitive, bool narrowQuadrilateralLines, bool wireframe) noexcept;

// All library operations run on the render worker, including releasing asset references.
class RhiPipelineLibrary final {
public:
    RhiPipelineLibrary(radray::DeviceContext& device, const DeviceCaps& caps);
    [[nodiscard]] const DeviceCaps& Caps() const noexcept;
    bool Publish(std::span<const MaterialChange> changes);
    void Apply(std::span<const MaterialChange> changes, radray::FrameSlot& slot);
    [[nodiscard]] bool IsRegistered(uint64_t handle) const noexcept;
    const SrpMaterialPass* Find(uint64_t handle, std::string_view lightMode, uint64_t mask) const noexcept;
    radray::Nullable<radray::shared_ptr<RhiPipelineLayout>> Layout(const SrpMaterialPass& pass, uint32_t variant, bool pixelLocal = false);
    radray::Nullable<radray::gpu::GraphicsPipelineState*> Graphics(const RhiGraphicsKey& original, const radray::gpu::TiledStageTarget* target = nullptr);

private:
    struct CompiledPack {
        radray::weak_ptr<ProgramSource> Source;
        radray::map<radray::string, MaterialArchetype, std::less<>> Materials;
    };
    radray::shared_ptr<const CompiledPack> ResolvePack(const radray::shared_ptr<ProgramSource>& source);
    void Retire(radray::FrameSlot& slot, const RhiShaderProgram* shader);
    radray::gpu::Device& _device;
    DeviceCaps _caps;
    radray::Nullable<radray::gpu::PipelineCache*> _nativeCache;
    struct GroupCache {
        radray::vector<radray::gpu::BindingDescriptor> Entries;
        radray::weak_ptr<radray::gpu::BindingGroupLayout> Object;
    };
    radray::unordered_map<size_t, radray::vector<GroupCache>> _groups;
    radray::unordered_map<size_t, radray::vector<radray::weak_ptr<RhiPipelineLayout>>> _layouts;
    struct CustomGraphicsPipeline {
        RhiGraphicsKey Key;
        std::optional<radray::gpu::TiledStageTarget> Target;
        radray::unique_ptr<radray::gpu::GraphicsPipelineState> State;
    };
    radray::map<const RhiShaderProgram*, radray::vector<CustomGraphicsPipeline>> _customGraphicsPipelines;
    // Material aliases own the source. Packs stay here until all aliases expire.
    radray::vector<radray::shared_ptr<const CompiledPack>> _packs;
    radray::unordered_map<uint64_t, radray::shared_ptr<const MaterialArchetype>> _registered;
};
}  // namespace luciora
