#pragma once

#include <radray/gpu/types.h>
#include <radray/inline_vector.h>
#include <radray/nullable.h>
#include <radray/types.h>
#include "program/render_program.h"
#include "program/rhi_pipeline_library.h"
#include "abi/resource_handles.h"

namespace luciora {
struct RasterPassTargets {
    std::span<const radray::gpu::TextureFormat> Formats;
    uint32_t Width{}, Height{};
    const radray::gpu::TiledStageTarget* Stage{};
};

class ImmediatePipeline final {
public:
    static radray::unique_ptr<ImmediatePipeline> Create(
        radray::gpu::Device& device,
        const luciora_gpu_pipeline_desc& desc,
        RhiPipelineLibrary& library,
        uint64_t materialHandle);

    bool Accepts(const RasterPassTargets& targets) const noexcept;
    radray::gpu::GraphicsPipelineState* Resolve(radray::gpu::TextureFormat depthFormat, const RasterPassTargets& targets);

    ImmediatePipeline* SelectStage(const RasterPassTargets& targets);
    [[nodiscard]] RhiPipelineLibrary& Library() const noexcept;
    bool Prewarm();
    bool ResolveProgram();

    RasterPipelineState State;
    RasterProgram* Program{};

private:
    RhiPipelineLibrary* _library{};
    uint64_t _material{}, _mask{};
    std::optional<radray::gpu::TiledStageTarget> _compatible;
    radray::unique_ptr<ImmediatePipeline> _local;
    bool _pixelLocal{};
    radray::string _mode, _variant;
    radray::unique_ptr<RasterProgram> _materialProgram;
    struct CachedState {
        std::optional<radray::gpu::TiledStageTarget> Stage;
        radray::gpu::TextureFormat Depth;
        radray::InlineVector<radray::gpu::TextureFormat, 2> Colors;
        radray::gpu::GraphicsPipelineState* State;
    };
    radray::InlineVector<CachedState, 2> _states;
    RhiGraphicsKey _materialKey;
};
}  // namespace luciora

struct luciora_gpu_pipeline : luciora::ResourceHandle<luciora_gpu_pipeline> {
    uint64_t MaterialHandle{};
    radray::unique_ptr<luciora::ImmediatePipeline> Impl;
};
