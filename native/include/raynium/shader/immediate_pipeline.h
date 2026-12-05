#pragma once

#include <radray/gpu/types.h>
#include <radray/inline_vector.h>
#include <radray/nullable.h>
#include <radray/types.h>
#include <raynium/shader/render_program.h>
#include <raynium/shader/srp_shader_library.h>
#include <raynium/abi/resource_handles.h>

namespace raynium {
struct RasterPassTargets {
    std::span<const radray::gpu::TextureFormat> Formats;
    bool World{};
    uint32_t Width{}, Height{};
};

class ImmediatePipeline final {
public:
    static radray::unique_ptr<ImmediatePipeline> Create(
        radray::gpu::Device& device,
        const rn_pipeline_desc& desc,
        SrpShaderLibrary& library);

    bool Accepts(const RasterPassTargets& targets) const noexcept;
    radray::unique_ptr<ImmediatePipeline> WithMaterial(uint64_t material) const;
    ImmediatePipeline* SelectWorldMode(std::string_view mode, rn_world_draw_origin origin);
    std::string_view LightMode() const noexcept;
    radray::gpu::GraphicsPipelineState* Resolve(radray::gpu::TextureFormat depthFormat, const RasterPassTargets& targets, bool compactTerrain = false);

    bool ResolveProgram();
    bool SupportsResidentTerrain() const noexcept;
    bool UsesTerrainDrawIds() const noexcept;

    RasterPipelineState State;
    RasterProgram* Program{};

private:
    SrpShaderLibrary* _library{};
    uint64_t _material{}, _mask{};
    radray::string _mode, _variant;
    radray::unique_ptr<RasterProgram> _materialProgram;
    radray::map<radray::string, radray::unique_ptr<ImmediatePipeline>, std::less<>> _worldPrograms;
    struct CachedState {
        bool CompactTerrain{};
        radray::gpu::TextureFormat Depth;
        radray::InlineVector<radray::gpu::TextureFormat, 2> Colors;
        radray::gpu::GraphicsPipelineState* State;
    };
    radray::InlineVector<CachedState, 2> _states;
    radray::GraphicsPsoKey _materialKey;
};
}  // namespace raynium

struct rn_pipeline : raynium::ResourceHandle<rn_pipeline> {
    uint64_t MaterialHandle{};
    uint64_t WorldSourceMaterial{};
    radray::unique_ptr<raynium::ImmediatePipeline> Impl;
    radray::unique_ptr<raynium::ImmediatePipeline> WorldSource;
};
