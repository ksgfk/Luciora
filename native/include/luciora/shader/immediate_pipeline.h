#pragma once

#include <radray/gpu/types.h>
#include <radray/inline_vector.h>
#include <radray/nullable.h>
#include <radray/types.h>
#include <luciora/shader/render_program.h>
#include <luciora/shader/srp_shader_library.h>
#include <luciora/abi/resource_handles.h>

namespace luciora {
enum class OverlayBlend { None,
                          Coverage,
                          Attenuate,
                          CrosshairMask };

struct RasterPassTargets {
    std::span<const radray::gpu::TextureFormat> Formats;
    bool World{};
    uint32_t Width{}, Height{};
    OverlayBlend Overlay{};
    bool LinearWorld{};
};

class ImmediatePipeline final {
public:
    static radray::unique_ptr<ImmediatePipeline> Create(
        radray::gpu::Device& device,
        const lc_pipeline_desc& desc,
        SrpShaderLibrary& library);

    bool Accepts(const RasterPassTargets& targets) const noexcept;
    ImmediatePipeline* SelectWorldMode(std::string_view mode, lc_world_draw_origin origin);
    std::string_view LightMode() const noexcept;
    radray::gpu::GraphicsPipelineState* Resolve(radray::gpu::TextureFormat depthFormat, const RasterPassTargets& targets, bool compactTerrain = false);

    ImmediatePipeline* LinearWorldProgram();
    bool ResolveProgram();
    bool SupportsResidentTerrain() const noexcept;
    bool UsesTerrainDrawIds() const noexcept;

    RasterPipelineState State;
    RasterProgram* Program{};

private:
    SrpShaderLibrary* _library{};
    static constexpr uint64_t kLinearWorld = uint64_t{1} << 31;
    uint64_t _material{}, _mask{};
    radray::unique_ptr<ImmediatePipeline> _linearWorld;
    radray::string _mode, _variant;
    radray::unique_ptr<RasterProgram> _materialProgram;
    radray::map<radray::string, radray::unique_ptr<ImmediatePipeline>, std::less<>> _worldPrograms;
    struct CachedState {
        bool CompactTerrain{};
        OverlayBlend Overlay{};
        radray::gpu::TextureFormat Depth;
        radray::InlineVector<radray::gpu::TextureFormat, 2> Colors;
        radray::gpu::GraphicsPipelineState* State;
    };
    radray::InlineVector<CachedState, 2> _states;
    radray::GraphicsPsoKey _materialKey;
};
}  // namespace luciora

struct lc_pipeline : luciora::ResourceHandle<lc_pipeline> {
    uint64_t MaterialHandle{};
    radray::unique_ptr<luciora::ImmediatePipeline> Impl;
};
