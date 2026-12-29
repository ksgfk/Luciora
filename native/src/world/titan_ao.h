#pragma once

#include "program/luisa_program.h"
#include "shader/titan_ao_shaders.h"
#include "world/world_pipeline.h"

#include <radray/runtime/gpu_resource.h>

#include <array>
#include <cstdint>

namespace luciora {

struct TitanAoSettings {
    uint32_t SampleCount{12u};  // 8 (low), 12 (medium), 16 (high)
    float RadiusM{2.5f};
    bool AllowReadback{false};
};

struct TitanAoOutputs {
    radray::RDGTextureHandle Cortao{};          // RGBA16_FLOAT: RG=oct bentWorld, B=AO, A=frames/12
    radray::RDGTextureHandle CortaoRaw{};       // RGBA8_UNORM pre-filter output
    radray::RDGTextureHandle CortaoFiltered{};  // RGBA8_UNORM LDS bilateral output
    radray::RDGTextureHandle PackedMip0{};      // R32_UINT mip 0 (22b viewZ + 10b oct normal)
    bool Active{false};
};

class TitanAo final {
public:
    void Reset() noexcept;
    void InvalidateHistory() noexcept;

    [[nodiscard]] bool Build(
        WorldGraph& graph,
        const CompiledWorldFrame& frame,
        radray::RDGTextureHandle gbufferB,
        radray::RDGTextureHandle gbufferC,
        radray::RDGTextureHandle mainDepth,
        radray::RDGTextureHandle velocity,
        uint32_t width,
        uint32_t height,
        const TitanAoSettings& settings,
        TitanAoOutputs& out);

    // Advances LUT readiness, ping-pong slot, epoch, and frame counter only after SetupGraph succeeds.
    void CommitState() noexcept;

private:
    struct PendingState {
        bool Valid{false};
        bool LutBuilt{false};
        uint64_t Epoch{0u};
        uint32_t NextWriteSlot{0u};
        uint32_t NextFrameIndex{0u};
        float InvProj[16]{};
        float ViewRot[16]{};
        int32_t CameraBlock[3]{};
        float CameraFraction[3]{};
        float JitterNdc[2]{};
    };

    [[nodiscard]] bool EnsurePrograms(LuisaShaderRuntime& luisa, uint32_t sampleCount);
    [[nodiscard]] bool EnsureLut(radray::gpu::Device& device);
    [[nodiscard]] bool EnsureHistoryTextures(radray::gpu::Device& device, uint32_t width, uint32_t height, bool allowReadback);

    radray::IntrusivePtr<radray::GpuTexture> _lut;
    std::array<radray::IntrusivePtr<radray::GpuTexture>, 2> _aoHistory{};
    std::array<radray::IntrusivePtr<radray::GpuTexture>, 2> _depthHistory{};
    bool _lutReady{false};
    bool _hasHistory{false};
    bool _historyAllowReadback{false};
    uint32_t _historyWidth{0u};
    uint32_t _historyHeight{0u};
    uint32_t _historyWriteSlot{0u};
    uint64_t _cachedEpoch{0u};
    uint32_t _frameIndex{0u};
    float _prevInvProj[16]{};
    float _prevViewRot[16]{};
    int32_t _prevCameraBlock[3]{};
    float _prevCameraFraction[3]{};
    float _prevJitterNdc[2]{};
    PendingState _pending{};

    LuisaComputeProgram<shaders::TitanCortaoLutSignature> _lutProgram;
    LuisaComputeProgram<shaders::TitanCortaoPrepassSignature> _prepassProgram;
    LuisaComputeProgram<shaders::TitanCortaoMipSignature> _mipProgram;
    LuisaComputeProgram<shaders::TitanCortaoMainSignature> _mainLowProgram;
    LuisaComputeProgram<shaders::TitanCortaoMainSignature> _mainMediumProgram;
    LuisaComputeProgram<shaders::TitanCortaoMainSignature> _mainHighProgram;
    LuisaComputeProgram<shaders::TitanCortaoFilterSignature> _filterProgram;
    LuisaComputeProgram<shaders::TitanCortaoTemporalSignature> _temporalProgram;
};

}  // namespace luciora
