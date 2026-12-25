#pragma once

#include <luciora/shader/luisa_compiler.h>

#include <cstdint>

namespace luciora::compiler {

struct OutputParameters {
    int32_t FlipHeight;
    int32_t LinearSource;
    int32_t Encoding;
    float PaperScale;
    int32_t SrcWidth;
    int32_t SrcHeight;
    int32_t DstWidth;
    int32_t DstHeight;
    float UiScale;
    uint32_t Pad[3];
};
static_assert(sizeof(OutputParameters) == 48);

using ImmediateOutputSignature = LuisaRasterSignature<OutputParameters, LuisaImage2DTag<float>>;
using LayeredHdrOutputSignature = LuisaRasterSignature<OutputParameters, LuisaImage2DTag<float>, LuisaImage2DTag<float>>;
using UiMirrorSignature = LuisaRasterSignature<LuisaImage2DTag<float>>;

[[nodiscard]] LUCIORA_LUISA_ADAPTER_API LuisaRasterShaderDesc<ImmediateOutputSignature> ImmediateOutputShaderDesc() noexcept;
[[nodiscard]] LUCIORA_LUISA_ADAPTER_API LuisaRasterShaderDesc<LayeredHdrOutputSignature> LayeredHdrOutputShaderDesc() noexcept;
[[nodiscard]] LUCIORA_LUISA_ADAPTER_API LuisaRasterShaderDesc<UiMirrorSignature> UiMirrorShaderDesc() noexcept;

}  // namespace luciora::compiler
