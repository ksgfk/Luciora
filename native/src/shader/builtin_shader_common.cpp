#include "builtin_shader_common.h"

namespace luciora::shaders {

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

SamplerFilter ResolveAtlasFilter(uint32_t filterMode, bool supportsAniso) noexcept {
    switch (filterMode) {
        case 0u: return SamplerFilter::POINT;
        case 1u: return SamplerFilter::LINEAR_POINT;
        case 2u: return SamplerFilter::LINEAR_LINEAR;
        default: return supportsAniso ? SamplerFilter::ANISOTROPIC : SamplerFilter::LINEAR_LINEAR;
    }
}

Float4 SampleTerrainAtlasRgss(const ImageVar<float>& atlas,
                              const Float2& uv,
                              const Float2& dx,
                              const Float2& dy,
                              const Float2& pixel,
                              const UInt& useRgss,
                              SamplerFilter atlasFilter) {
    auto smooth = Callable{[](const Float& t) noexcept {
        $float x = saturate(t);
        return x * x * (3.f - 2.f * x);
    }};
    $float2 safePixel = max(pixel, make_float2(1e-7f));
    $float2 size = max(sqrt(dx * dx + dy * dy), make_float2(1e-12f));
    $float2 texel = uv / safePixel;
    $float2 center = round(texel) - 0.5f;
    $float2 delta = saturate((texel - center - 0.5f) * safePixel / size + 0.5f);
    $float2 coord = (center + delta) * safePixel;

    $float4 color = atlas.sample(coord, dx, dy, atlasFilter, SamplerAddress::EDGE);
    $if(useRgss == 1u) {
        $float minPixel = min(safePixel.x, safePixel.y);
        $float blend = smooth(max(size.x, size.y) / minPixel - 1.f);
        $float du = sqrt(dx.x * dx.x + dx.y * dx.y);
        $float dv = sqrt(dy.x * dy.x + dy.y * dy.y);
        $float level = log2(max(1.f, sqrt(du * dv) / minPixel));
        $float low = floor(level);
        constexpr float kOffsets[][2] = {{.125f, .375f}, {-.125f, -.375f}, {.375f, -.125f}, {-.375f, .125f}};
        $float4 sum = make_float4(0.f);
        for (const auto& offset : kOffsets) {
            $float2 sampleUv = uv + make_float2(offset[0], offset[1]) * safePixel;
            $float4 a = atlas.sample(sampleUv, low, atlasFilter, SamplerAddress::EDGE);
            $float4 b = atlas.sample(sampleUv, low + 1.f, atlasFilter, SamplerAddress::EDGE);
            sum += lerp(a, b, level - low);
        }
        color = lerp(color, sum * 0.25f, blend);
    };
    return color;
}

Float4 ShadeTerrainPixel(const Var<TerrainVarying>& in,
                         const Var<TerrainPixelParameters>& params,
                         const ImageVar<float>& atlas,
                         const ImageVar<float>& sky,
                         const ImageVar<float>& clouds,
                         const ImageVar<float>& cloudsDepth,
                         const ImageVar<float>& waterMask,
                         bool cutout,
                         bool linear,
                         SamplerFilter atlasFilter) {
    auto decodeSrgb = MakeDecodeSrgbCallable();
    auto smooth = Callable{[](const Float& t) noexcept {
        $float x = saturate(t);
        return x * x * (3.f - 2.f * x);
    }};

    $float2 pixel = make_float2(params.Pixel[0], params.Pixel[1]);
    $float2 dx = ddx(in.Uv);
    $float2 dy = ddy(in.Uv);

    $float fog0 = saturate((in.Fog.x - params.Fog[0]) / max(0.00001f, params.Fog[1] - params.Fog[0]));
    $float fog1 = saturate((in.Fog.y - params.Fog[2]) / max(0.00001f, params.Fog[3] - params.Fog[2]));

    $float4 color = SampleTerrainAtlasRgss(atlas, in.Uv, dx, dy, pixel, params.UseRgss, atlasFilter);
    color *= in.Color;
    if (cutout) {
        $if(color.w < params.Cutoff) {
            raster_discard();
        };
    }

    $uint features = params.Features;
    $uint px = cast<uint32_t>(in.Position.x);
    $uint py = cast<uint32_t>(in.Position.y);
    $float pz = in.Position.z;
    $if((features & 8u) != 0u) {
        $if(pz <= waterMask.read(make_uint2(px, py)).x) {
            raster_discard();
        };
    };

    $float fogValue = max(fog0, fog1);
    $float backgroundFog = max(smooth((fog0 - 0.9f) * 10.f), fog1);
    $float3 fogColor = make_float3(params.Color[0], params.Color[1], params.Color[2]);
    $float3 background = fogColor;
    $if(((features & 1u) != 0u) & ((backgroundFog > 0.f) | (in.Visibility < 1.f))) {
        background = sky.read(make_uint2(px, py)).xyz();
        $if((features & 6u) == 6u) {
            $float4 cloud = clouds.read(make_uint2(px, py));
            $float alpha = cloud.w;
            $float depth = cloudsDepth.read(make_uint2(px, py)).x;
            $float behind = select(0.f, alpha, pz >= depth);
            $float3 straight = cloud.xyz() / select(1.f, alpha, alpha > 0.f);
            background = lerp(background, straight, behind);
        };
    };

    $float3 target = lerp(fogColor, background, backgroundFog);
    $float3 value = lerp(background, lerp(color.xyz(), target, fogValue), in.Visibility);
    if (linear) {
        return make_float4(decodeSrgb(value.x), decodeSrgb(value.y), decodeSrgb(value.z), color.w);
    }
    return make_float4(value.x, value.y, value.z, color.w);
}

}  // namespace luciora::shaders
