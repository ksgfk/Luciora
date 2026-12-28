#pragma once

#include "program/luisa_program.h"
#include "shader/titan_cull_shaders.h"
#include "world/world_pipeline.h"

#include <cstdint>

namespace luciora {

class WorldRenderer;

struct TitanCullOutputs {
    radray::RDGBufferHandle SurvivingClusters{};
    radray::RDGBufferHandle IndirectArgs{};
    radray::RDGBufferHandle IndirectCounts{};
    bool UseIndirectCount{false};
};

class TitanCull final {
public:
    void Reset() noexcept;

    [[nodiscard]] bool CullMainFrustum(
        WorldGraph& graph,
        const WorldRenderer& scene,
        radray::RDGBufferHandle candidateClusters,
        uint32_t solidCandidateCount,
        uint32_t cutoutCandidateCount,
        uint32_t width,
        uint32_t height,
        uint32_t cullFlags,
        TitanCullOutputs& out,
        bool allowReadback = false,
        bool forceIndirectFallback = false);

    [[nodiscard]] bool BuildHiZ(
        WorldGraph& graph,
        radray::RDGTextureHandle mainDepth,
        uint32_t width,
        uint32_t height,
        radray::RDGTextureHandle& outHiZ,
        bool allowReadback = false);

    [[nodiscard]] static uint32_t ComputeHiZMipLevels(uint32_t width, uint32_t height) noexcept;

private:
    bool EnsurePrograms(LuisaShaderRuntime& luisa);

    LuisaComputeProgram<shaders::TitanClusterCullP1Signature> _cullP1Program;
    LuisaComputeProgram<shaders::TitanHiZMip0Signature> _hiZMip0Program;
    LuisaComputeProgram<shaders::TitanHiZMipSignature> _hiZMipProgram;
};

}  // namespace luciora
