#pragma once
#include <luciora/shader/luisa_program.h>
#include <luciora/shader/modern_pipeline_shaders.h>
#include <luciora/world/world_pipeline.h>
#include <cstdint>

namespace luciora {
class ModernWorldPipeline final : public WorldPipeline {
public:
    enum class TonemapMode : uint32_t {
        Neutral = 0,
        Aces = 1,
        Clamp = 2
    };

    enum class DebugView : uint32_t {
        None = 0,
        SceneDepth = 1,
        MaterialId = 2,
        NormalAtlas = 3,
        RoughnessMetallic = 4,
        Ao = 5,
        ReactiveMask = 6,
        SunSky = 7
    };

    bool Configure(std::string_view json) override;
    TranslucencyRequirements Translucency() const noexcept override;
    CanvasMode Mode() const noexcept override;
    bool SetupGraph(WorldGraph& graph, const CompiledWorldFrame& frame) override;

private:
    bool EnsurePrograms(LuisaShaderRuntime& luisa);

    float _exposureEv{0.0f};
    TonemapMode _tonemap{TonemapMode::Neutral};
    DebugView _debugView{DebugView::None};
    LuisaRasterProgram<compiler::WorldCanvasSignature> _canvasProgram;
    LuisaRasterProgram<compiler::ModernDepthProbeSignature> _depthProbeProgram;
    LuisaRasterProgram<compiler::ModernResolveSignature> _resolveProgram;
};
}  // namespace luciora
