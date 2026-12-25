#include "builtin_shader_common.h"

namespace luciora::compiler {

using namespace luisa::compute;  // NOLINT(google-build-using-namespace)

RasterStageKernel<float4(ScreenVertexIn)> MakeScreenVertexKernel() {
    return [](const Var<ScreenVertexIn>& in) {
        return make_float4(
            select(-1.f, 3.f, in.VertexId == 1u),
            select(-1.f, 3.f, in.VertexId == 2u),
            0.f,
            1.f);
    };
}

Callable<float(float)> MakeDecodeSrgbCallable() {
    return [](const Float& channel) noexcept {
        $float x = abs(channel);
        $float y = 0.f;
        $if(x <= 0.04045f) {
            y = x / 12.92f;
        }
        $else {
            y = pow((x + 0.055f) / 1.055f, 2.4f);
        };
        return select(y, -y, channel < 0.f);
    };
}

Callable<float(float)> MakeEncodeSrgbCallable() {
    return [](const Float& channel) noexcept {
        $float x = abs(channel);
        $float y = 0.f;
        $if(x < 0.0031308f) {
            y = x * 12.92f;
        }
        $else {
            y = 1.055f * pow(x, 1.f / 2.4f) - 0.055f;
        };
        return select(y, -y, channel < 0.f);
    };
}

Callable<float4x4(std::array<float, 16>)> MakeLoadMat4Callable() {
    return [](const ArrayVar<float, 16>& m) noexcept {
        return make_float4x4(
            make_float4(m[0], m[1], m[2], m[3]),
            make_float4(m[4], m[5], m[6], m[7]),
            make_float4(m[8], m[9], m[10], m[11]),
            make_float4(m[12], m[13], m[14], m[15]));
    };
}

}  // namespace luciora::compiler
