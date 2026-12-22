#include <luciora/shader/dsl_rhi_intrinsics.h>
namespace luciora::compiler {
const lc::Type* ViewType(const Binding& b) {
    if (b.Attachment) return lc::Type::custom("SubpassInputView");
    switch (b.Kind) {
        case Resource::Uniform:
        case Resource::Push: return lc::Type::custom("CBufferView");
        case Resource::Raw: return lc::Type::custom(b.Count == 1 ? "RawBufferView" : "RawBufferArrayView");
        case Resource::Texel: return lc::Type::custom("TexelBufferView");
        case Resource::Sampler: return lc::Type::custom("SamplerView");
        case Resource::Texture:
            if (b.Shape == ImageShape::Cube) return lc::Type::custom("TexCubeView");
            return lc::Type::custom(b.Shape == ImageShape::Array ? "Tex2DArrayView" : "Tex2DView");
    }
    return nullptr;
}
Float Intrinsics::Uniform(uint32_t word) const { return lc::as<float>(Constant(word)); }
Int Intrinsics::Signed(uint32_t word) const { return lc::as<int>(Constant(word)); }
}  // namespace luciora::compiler
