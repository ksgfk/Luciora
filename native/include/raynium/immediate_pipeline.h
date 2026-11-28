#pragma once

#include <radray/gpu/types.h>
#include <radray/nullable.h>
#include <radray/types.h>
#include <raynium/render_program.h>
#include <raynium/srp_shader_library.h>
#include <raynium/resource_handles.h>
#include <raynium/world_draw_stream.h>

namespace raynium {
class LegacyShaderPrograms;
struct RasterPassTargets {
    std::span<const radray::gpu::TextureFormat> Formats;
    bool World{};
};

class ImmediatePipeline final {
public:
    static radray::unique_ptr<ImmediatePipeline> Create(
        radray::gpu::Device& device,
        LegacyShaderPrograms* legacy,
        const rn_pipeline_desc& desc,
        SrpShaderLibrary& library,
        radray::Nullable<radray::gpu::PipelineCache*> cache);

    bool Accepts(const RasterPassTargets& targets) const noexcept;
    ImmediatePipeline* SelectWorldMode(std::string_view mode, WorldDrawOrigin origin);
    std::string_view LightMode() const noexcept { return _mode; }
    radray::gpu::GraphicsPipelineState* Resolve(radray::gpu::Device& device, radray::gpu::TextureFormat depthFormat, const RasterPassTargets& targets);

    bool ResolveProgram();
    bool SupportsResidentTerrain() const noexcept;
    bool UsesTerrainDrawIds() const noexcept;

    RasterPipelineState State;
    RasterProgram* Program{};

private:
    radray::gpu::GraphicsPipelineState* ResolveLegacy(radray::gpu::Device& device, radray::gpu::TextureFormat depthFormat,
                                                     const std::optional<radray::gpu::DepthStencilState>& depth);
    SrpShaderLibrary* _library{};
    uint64_t _material{}, _mask{};
    radray::string _mode, _variant;
    radray::unique_ptr<RasterProgram> _materialProgram;
    radray::map<radray::string, radray::unique_ptr<ImmediatePipeline>, std::less<>> _worldPrograms;
    radray::GraphicsPsoKey _materialKey;
    radray::Nullable<radray::gpu::PipelineCache*> _cache{};
    radray::unordered_map<radray::gpu::TextureFormat, radray::unique_ptr<radray::gpu::GraphicsPipelineState>> _variants;
};
}  // namespace raynium

struct rn_pipeline : raynium::ResourceHandle<rn_pipeline> {
    uint64_t MaterialHandle{};
    radray::unique_ptr<raynium::ImmediatePipeline> Impl;
};
