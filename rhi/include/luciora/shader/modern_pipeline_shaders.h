#pragma once

#include <luciora/shader/luisa_compiler.h>

#include <cstdint>

namespace luciora::compiler {

struct ModernResolveParams {
    float ExposureScale;
    uint32_t TonemapMode;
    uint32_t DebugView;
    uint32_t HasEnv;
    float SunDir[3];
    float RainLevel;
    float SkyColor[3];
    uint32_t Pad;
};
static_assert(sizeof(ModernResolveParams) == 48);

using WorldCanvasSignature = LuisaRasterSignature<LuisaImage2DTag<float>>;
using ModernDepthProbeSignature = LuisaRasterSignature<LuisaImage2DTag<float>>;
using ModernResolveSignature = LuisaRasterSignature<
    ModernResolveParams,
    LuisaImage2DTag<float>,
    LuisaImage2DTag<float>,
    LuisaImage2DTag<float>,
    LuisaImage2DTag<float>,
    LuisaImage2DTag<float>,
    LuisaImage2DTag<float>,
    LuisaImage2DTag<uint32_t>>;

[[nodiscard]] LUCIORA_LUISA_ADAPTER_API LuisaRasterShaderDesc<WorldCanvasSignature> WorldCanvasShaderDesc() noexcept;
[[nodiscard]] LUCIORA_LUISA_ADAPTER_API LuisaRasterShaderDesc<ModernDepthProbeSignature> ModernDepthProbeShaderDesc() noexcept;
[[nodiscard]] LUCIORA_LUISA_ADAPTER_API LuisaRasterShaderDesc<ModernResolveSignature> ModernResolveShaderDesc() noexcept;

}  // namespace luciora::compiler
