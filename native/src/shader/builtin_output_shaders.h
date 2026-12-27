#pragma once

#include "compiler/luisa_compiler.h"

#include <cstdint>

namespace luciora::shaders {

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

using ImmediateOutputSignature = compiler::LuisaRasterSignature<OutputParameters, compiler::LuisaImage2DTag<float>>;
using LayeredHdrOutputSignature = compiler::LuisaRasterSignature<OutputParameters, compiler::LuisaImage2DTag<float>, compiler::LuisaImage2DTag<float>>;
using UiMirrorSignature = compiler::LuisaRasterSignature<compiler::LuisaImage2DTag<float>>;

[[nodiscard]] compiler::LuisaRasterShaderDesc<ImmediateOutputSignature> ImmediateOutputShaderDesc() noexcept;
[[nodiscard]] compiler::LuisaRasterShaderDesc<LayeredHdrOutputSignature> LayeredHdrOutputShaderDesc() noexcept;
[[nodiscard]] compiler::LuisaRasterShaderDesc<UiMirrorSignature> UiMirrorShaderDesc() noexcept;

}  // namespace luciora::shaders
