#pragma once
#include <luciora/shader/xir_rhi_compiler.h>
#include <radray/gpu/types.h>
#include <radray/hash.h>
#include <radray/types.h>
#include <optional>
#include <span>
#include <string_view>

namespace luciora {
constexpr uint32_t kProgramMaxSize = 64u << 20;
struct RhiBindingRef {
    uint32_t GroupSlot{}, BindingId{};
    friend bool operator==(const RhiBindingRef&, const RhiBindingRef&) = default;
};
struct RhiBindingEntry {
    radray::string Name;
    radray::gpu::BindingDescriptor Binding;
    uint32_t BufferByteSize{};
};
struct RhiBindingLocation {
    RhiBindingRef Reference;
    radray::gpu::BindingKind Kind;
    uint32_t Count, BufferByteSize;
};
struct RhiPushConstantEntry {
    radray::gpu::PushConstantDescriptor Push;
};
struct RhiGroup {
    uint32_t GroupSlot;
    radray::vector<RhiBindingEntry> Bindings;
};
struct RhiLayout {
    radray::vector<RhiGroup> Groups;
    radray::vector<RhiPushConstantEntry> PushConstants;
};
struct RhiVertexInputAttr {
    radray::string Semantic;
    uint32_t SemanticIndex, Location;
    compiler::Scalar ComponentKind;
    uint32_t ComponentCount;
};
struct RhiInterface {
    radray::gpu::ShaderStages Stages{};
    radray::vector<RhiVertexInputAttr> VertexInputs;
    radray::vector<RhiBindingRef> ActiveBindings;
    radray::vector<uint32_t> ActivePushConstants;
};
struct RhiStageCode {
    radray::gpu::ShaderStage Stage;
    radray::string Entry;
    radray::vector<radray::byte> Bytes;
    uint32_t Offset{}, ByteSize{};
    radray::Hash128 Digest{};
};
struct RhiProgramData {
    bool D3D12{}, UsesD3D12DrawBases{};
    RhiLayout SharedLayout;
    RhiInterface Interface;
    radray::vector<RhiStageCode> Code;
};
struct RhiPass {
    radray::string LightMode;
    uint32_t Family{};
    uint64_t KeywordMask{};
    int32_t PixelLocalFamily{-1};
    radray::string RenderState{"{}"};
};
struct RhiMaterial {
    radray::string Id;
    radray::vector<RhiPass> Passes;
};
struct RhiPackage {
    radray::vector<RhiMaterial> Shaders;
    radray::vector<RhiProgramData> Families;
    const RhiStageCode* PixelLocalFragment(const RhiPass& pass, uint32_t variant) const;
};
struct ProgramInput {
    compiler::Words Vertex, Pixel, Local;
};
bool CompileProgram(std::string_view id, bool d3d, std::span<const ProgramInput> inputs, radray::vector<radray::byte>& bytes);
bool ReadProgram(std::span<const radray::byte> bytes, RhiPackage& output);
bool CreateBuiltins(bool d3d, RhiPackage& output);

class RhiShaderProgram final {
public:
    static radray::shared_ptr<RhiShaderProgram> Create(radray::gpu::Device& device, const RhiProgramData& desc);
    const RhiLayout& GetLayoutDesc() const noexcept;
    const RhiProgramData& GetFamilyDesc() const noexcept;
    const RhiInterface* GetVariantInterface(uint32_t index) const noexcept;
    radray::gpu::GpuBackend GetBackend() const noexcept;
    std::optional<RhiBindingLocation> FindBinding(std::string_view name) const;
    std::optional<radray::gpu::ShaderEntry> GetStage(uint32_t index, radray::gpu::ShaderStage stage) const;

private:
    using Objects = radray::vector<radray::unique_ptr<radray::gpu::Shader>>;
    RhiShaderProgram(RhiProgramData data, Objects objects);
    RhiProgramData _data;
    Objects _objects;
};
}  // namespace luciora
