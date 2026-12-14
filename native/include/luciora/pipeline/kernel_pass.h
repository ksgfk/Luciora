#pragma once

#include <luciora/graph/frame_upload.h>
#include <luciora/shader/srp_shader_library.h>

namespace luciora {
// A kernel owns its resolved binding plan. Argument names and push bytes may be temporary.
class KernelPass final {
public:
    struct Binding {
        std::string_view Name;
        radray::RDGTextureHandle Texture{};
        radray::RDGBufferHandle Buffer{};
        uint32_t Input{UINT32_MAX};
        radray::gpu::Sampler* Sampler{};
        radray::RDGTextureViewDescriptor View{};
        uint32_t Stride{};
        bool ReadWrite{};
    };
    struct Target {
        radray::RDGTextureHandle Texture{};
        radray::gpu::LoadAction Load{radray::gpu::LoadAction::Load};
        radray::gpu::StoreAction Store{radray::gpu::StoreAction::Store};
        radray::RDGAttachmentSlice Slice{0, 0, 1};
        radray::gpu::ColorClearValue Clear{};
    };

    static std::optional<KernelPass> Create(SrpShaderLibrary& library, const SrpMaterialPass& pass, uint32_t variant,
                                            std::span<const Binding> inputs, std::span<const radray::byte> push = {});
    bool AddFullscreenRaster(radray::RDGBuilder& graph, std::string_view name, radray::Rect area,
                             std::span<const Target> colors, const Target* depth = nullptr) &&;
    bool AddProceduralRaster(radray::RDGBuilder& graph, std::string_view name, radray::Rect area,
                             std::span<const Target> colors, const Target* depth, uint32_t vertices, uint32_t instances) &&;
    // Only for a kernel that writes every sample in the tiled render area without a test, discard or blend.
    void DeclareFullColorOverwrite(uint32_t attachment);
    static bool RecordTiledFullscreenStage(radray::RDGTiledPassBuilder& group, std::string_view name, radray::Rect area,
                                           const radray::gpu::TiledStageTarget& target, std::span<KernelPass> kernels);
    bool AddCompute(radray::RDGBuilder& graph, std::string_view name, radray::array<uint32_t, 3> groups) &&;

private:
    KernelPass(SrpShaderLibrary& library, const SrpMaterialPass& pass, uint32_t variant);
    struct Entry {
        radray::ShaderBindingLocation Location;
        Binding Value;
    };
    bool Graphics(const radray::gpu::AttachmentSignature& signature, const radray::gpu::TiledStageTarget* target);
    template <class Builder>
    void Declare(Builder& pass) const;
    static bool Prepare(KernelPass& pass, radray::RDGPrepareContext& ctx) noexcept;
    bool Bind(radray::gpu::CommandEncoder& encoder) const noexcept;
    static bool Draw(const KernelPass& pass, radray::RDGRasterPassContext& ctx) noexcept;
    static bool Dispatch(const KernelPass& pass, radray::RDGComputePassContext& ctx) noexcept;

    SrpShaderLibrary* _library;
    const SrpMaterialPass* _pass;
    uint32_t _variant;
    bool _compute{}, _pixelLocal{};
    radray::shared_ptr<radray::GpuPipelineLayout> _layout;
    radray::gpu::GraphicsPipelineState* _graphics{};
    radray::gpu::ComputePipelineState* _computeState{};
    radray::InlineVector<Entry, 4> _bindings;
    radray::array<radray::gpu::ShaderParameterSet*, kRasterBindingGroups> _sets{};
    radray::vector<radray::byte> _push;
    uint32_t _pushId{}, _fullColor{UINT32_MAX};
    uint32_t _vertices{3}, _instances{1};
    radray::array<uint32_t, 3> _groups{};
    radray::Rect _area{};
};
}  // namespace luciora
