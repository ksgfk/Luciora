#pragma once

#include <radray/gpu/types.h>
#include <radray/inline_vector.h>
#include <radray/nullable.h>
#include <radray/types.h>
#include <luciora/shader/render_program.h>
#include <luciora/shader/srp_shader_library.h>
#include <luciora/abi/resource_handles.h>

namespace luciora {
struct RasterPassTargets {
    std::span<const radray::gpu::TextureFormat> Formats;
    bool World{};
    uint32_t Width{}, Height{};
    const radray::gpu::TiledStageTarget* Stage{};
};

class ImmediatePipeline final {
public:
    static radray::unique_ptr<ImmediatePipeline> Create(
        radray::gpu::Device& device,
        const luciora_gpu_pipeline_desc& desc,
        SrpShaderLibrary& library);

    bool Accepts(const RasterPassTargets& targets) const noexcept;
    ImmediatePipeline* SelectVanillaPass(luciora_gpu_world_draw_origin origin);
    ImmediatePipeline* SelectUrpPass(bool weather = false);
    ImmediatePipeline* SelectShadowCaster();
    ImmediatePipeline* SelectVelocity();
    ImmediatePipeline* SelectWaterCoverage();
    bool IsWaterCoverage() const noexcept;
    ImmediatePipeline* SelectGeometryPass(bool intrinsic = false);
    radray::gpu::GraphicsPipelineState* Resolve(radray::gpu::TextureFormat depthFormat, const RasterPassTargets& targets, bool compactTerrain = false);

    ImmediatePipeline* SelectStage(const RasterPassTargets& targets);
    bool Prewarm();
    bool ResolveProgram();
    bool SupportsResidentTerrain() const noexcept;
    bool UsesTerrainDrawIds() const noexcept;

    RasterPipelineState State;
    RasterProgram* Program{};

private:
    SrpShaderLibrary* _library{};
    const SrpPassStateTemplate* _state{};
    ImmediatePipeline* SelectWorldPass(std::string_view mode, bool remap);
    uint64_t _material{}, _mask{};
    radray::string _sourceMode;
    std::optional<radray::gpu::TiledStageTarget> _compatible;
    radray::unique_ptr<ImmediatePipeline> _local;
    bool _pixelLocal{};
    radray::string _mode, _variant;
    radray::unique_ptr<RasterProgram> _materialProgram;
    radray::map<radray::string, radray::unique_ptr<ImmediatePipeline>, std::less<>> _worldPrograms;
    struct CachedState {
        std::optional<radray::gpu::TiledStageTarget> Stage;
        bool CompactTerrain{};
        radray::gpu::TextureFormat Depth;
        radray::InlineVector<radray::gpu::TextureFormat, 2> Colors;
        radray::gpu::GraphicsPipelineState* State;
    };
    uint64_t _worldRevision{};
    radray::InlineVector<CachedState, 2> _worldStates;
    radray::InlineVector<CachedState, 2> _states;
    radray::GraphicsPsoKey _materialKey;
};
}  // namespace luciora

struct luciora_gpu_pipeline : luciora::ResourceHandle<luciora_gpu_pipeline> {
    uint64_t MaterialHandle{};
    radray::unique_ptr<luciora::ImmediatePipeline> Impl;
};
