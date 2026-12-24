#include <luciora/shader/builtin_terrain_shaders.h>
#include <luciora/shader/dsl_rhi_intrinsics.h>
#include <array>

namespace luciora::compiler {
namespace {
struct TerrainVertexIn {
    luisa::int3 origin;
    float visibility;
    luisa::uint2 offsets;
    uint32_t vertex_id;
    [[nodiscard]] static auto luisa_compute_member_attributes() noexcept {
        return std::array{SemanticAttribute("TEXCOORD0"), SemanticAttribute("TEXCOORD1"),
                          SemanticAttribute("TEXCOORD2"), SemanticAttribute("SV_VertexID")};
    }
};

struct TerrainDepthVertexIn {
    luisa::int3 origin;
    luisa::uint2 offsets;
    uint32_t vertex_id;
    [[nodiscard]] static auto luisa_compute_member_attributes() noexcept {
        return std::array{SemanticAttribute("TEXCOORD0"), SemanticAttribute("TEXCOORD2"),
                          SemanticAttribute("SV_VertexID")};
    }
};

struct RigidDepthVertexIn {
    luisa::float3 position;
    luisa::float4 col0;
    luisa::float4 col1;
    luisa::float4 col2;
    luisa::float4 col3;
    [[nodiscard]] static auto luisa_compute_member_attributes() noexcept {
        return std::array{SemanticAttribute("TEXCOORD0"), SemanticAttribute("TEXCOORD1"),
                          SemanticAttribute("TEXCOORD2"), SemanticAttribute("TEXCOORD3"),
                          SemanticAttribute("TEXCOORD4")};
    }
};

struct TerrainVarying {
    luisa::float4 position;
    luisa::float4 color;
    luisa::float2 uv;
    luisa::float2 fog;
    float visibility;
    LUISA_RASTER_VARYING_INTERPOLATION(
        CENTER_PERSPECTIVE,
        CENTER_PERSPECTIVE,
        CENTER_PERSPECTIVE,
        CENTER_PERSPECTIVE)
};

struct TerrainHdrOut {
    luisa::float4 color;
    float reactive;
};
}  // namespace
}  // namespace luciora::compiler

LUISA_STRUCT(luciora::compiler::TerrainParameters, Projection, Rotation, Camera, Cutoff, Fraction, ExtendedColor, Color, Fog, Pixel, Features, UseRgss) {};
LUISA_STRUCT(luciora::compiler::TerrainVertexIn, origin, visibility, offsets, vertex_id) {};
LUISA_STRUCT(luciora::compiler::TerrainDepthVertexIn, origin, offsets, vertex_id) {};
LUISA_STRUCT(luciora::compiler::RigidDepthVertexIn, position, col0, col1, col2, col3) {};
LUISA_STRUCT(luciora::compiler::TerrainVarying, position, color, uv, fog, visibility) {};
LUISA_STRUCT(luciora::compiler::TerrainHdrOut, color, reactive) {};

namespace luciora::compiler {
namespace {
using Four = std::array<Float, 4>;

Four Transform(const lc::Var<TerrainParameters>& params, bool projection, const Four& v) {
    Four out;
    for (uint32_t row = 0; row < 4; ++row) {
        auto acc = v[0] * (projection ? params.Projection[row] : params.Rotation[row]);
        for (uint32_t col = 1; col < 4; ++col) {
            acc += v[col] * (projection ? params.Projection[4 * col + row] : params.Rotation[4 * col + row]);
        }
        out[row] = acc;
    }
    return out;
}

Float4 LinearToSrgbInput(Real value) {
    (void)value;
    return lc::make_float4(0.f);
}

Float SrgbToLinear(Real value) {
    return lc::select(lc::pow((lc::max(value, 0.f) + 0.055f) / 1.055f, 2.4f), value / 12.92f, value <= 0.04045f);
}

Float UnpackByte(Word value, uint32_t lane) {
    return lc::cast<float>((value >> (8u * lane)) & 255u);
}

Float4 UnpackWord4(Word word) {
    return lc::make_float4(UnpackByte(word, 0), UnpackByte(word, 1), UnpackByte(word, 2), UnpackByte(word, 3));
}

Float WordAt(lc::Expr<luisa::uint4> vec, uint32_t k) {
    return lc::as<float>(k == 0 ? vec.x : k == 1 ? vec.y : k == 2 ? vec.z : vec.w);
}

UInt UintAt(lc::Expr<luisa::uint4> vec, uint32_t k) {
    return k == 0 ? vec.x : k == 1 ? vec.y : k == 2 ? vec.z : vec.w;
}

lc::Var<TerrainVarying> ShadeTerrainVertex(lc::Expr<luisa::int3> origin, Real visibility, lc::Expr<luisa::uint2> offsets,
                                          Word vertexId, const lc::Var<TerrainParameters>& params, const lc::Var<lc::ByteBuffer>& heap,
                                          SampledTexture2D lightmap, SamplerHandle lightSampler, bool d3d) {
    auto corner = vertexId & 3u;
    auto face = offsets.x * 16u + (vertexId >> 2u) * 32u;
    auto a = heap.read<luisa::uint4>(face);
    auto b = heap.read<luisa::uint4>(face + 16u);
    auto address = offsets.y * 16u + b.y * 128u + corner * 32u;
    auto p = heap.read<luisa::uint4>(address);
    auto t = heap.read<luisa::uint4>(address + 16u);

    Four pos;
    pos[0] = (UnpackByte(a.x, 0) - 7.f) / 15.f + lc::as<float>(p.x);
    pos[1] = (UnpackByte(a.x, 1) - 7.f) / 15.f + lc::as<float>(p.y);
    pos[2] = (UnpackByte(a.x, 2) - 7.f) / 15.f + lc::as<float>(p.z);
    for (uint32_t k = 0; k < 3; ++k) {
        auto cam = k == 0 ? params.Camera[0] : k == 1 ? params.Camera[1] : params.Camera[2];
        auto ori = k == 0 ? origin.x : k == 1 ? origin.y : origin.z;
        auto frac = k == 0 ? params.Fraction[0] : k == 1 ? params.Fraction[1] : params.Fraction[2];
        pos[k] = (pos[k] + lc::cast<float>(ori - cam)) - frac;
    }
    pos[3] = 1.f;
    auto clip = Transform(params, true, Transform(params, false, pos));
    if (d3d) clip[1] = -clip[1];

    auto brightness = lc::select(
        lc::select(UnpackByte(a.z, 3), UnpackByte(a.z, 2), corner == 2u),
        lc::select(UnpackByte(a.z, 1), UnpackByte(a.z, 0), corner == 0u),
        corner < 2u) / 255.f;
    const auto extended = params.ExtendedColor != 0u;
    auto baseColor = lc::make_float4(
        UnpackByte(a.y, 1) / 255.f * brightness,
        UnpackByte(a.y, 2) / 255.f * brightness,
        UnpackByte(a.y, 3) / 255.f * brightness,
        lc::select(1.f, UnpackByte(a.y, 0) / 255.f, extended));
    auto tint = UnpackWord4(t.y) / 255.f;
    auto color = baseColor * lc::select(lc::make_float4(1.f), tint, extended);

    auto packed = lc::select(b.x, a.w, corner < 2u) >> ((corner & 1u) * 16u);
    auto lightUv = lc::make_float2(
        lc::clamp(UnpackByte(packed, 0) / 255.f + 0.03125f, 0.03125f, 0.96875f),
        lc::clamp(UnpackByte(packed, 1) / 255.f + 0.03125f, 0.03125f, 0.96875f));
    auto lighting = lightmap.SampleLevel(lightSampler, lightUv, 0.f);
    auto xz = pos[0] * pos[0] + pos[2] * pos[2];
    auto distance = lc::sqrt(xz + pos[1] * pos[1]);
    lc::Var<TerrainVarying> out;
    out.position = lc::make_float4(clip[0], clip[1], clip[2], clip[3]);
    out.color = color * lighting;
    out.uv = lc::make_float2(lc::as<float>(p.w), lc::as<float>(t.x));
    out.fog = lc::make_float2(distance, lc::max(lc::sqrt(xz), lc::abs(pos[1])));
    out.visibility = 1.f + (visibility - 1.f) * lc::saturate((distance - 16.f) / 16.f);
    return out;
}

Float4 ShadeTerrainPixel(const lc::Var<TerrainVarying>& in, const lc::Var<TerrainParameters>& params,
                         SampledTexture2D atlas, SamplerHandle atlasSampler,
                         const lc::Var<lc::Image<float>>& sky, const lc::Var<lc::Image<float>>& clouds,
                         const lc::Var<lc::Image<float>>& cloudsDepth, const lc::Var<lc::Image<float>>& waterMask,
                         bool cutout, bool linear) {
    auto pixel = lc::make_float2(params.Pixel[0], params.Pixel[1]);
    auto dx = lc::ddx(in.uv);
    auto dy = lc::ddy(in.uv);
    auto size = lc::max(lc::sqrt(dx * dx + dy * dy), lc::make_float2(1e-12f));
    auto texel = in.uv / pixel;
    auto center = lc::round(texel) - 0.5f;
    auto delta = lc::saturate((texel - center - 0.5f) * pixel / size + 0.5f);
    auto coord = (center + delta) * pixel;

    auto fog0 = lc::saturate((in.fog.x - params.Fog[0]) / lc::max(0.00001f, params.Fog[1] - params.Fog[0]));
    auto fog1 = lc::saturate((in.fog.y - params.Fog[2]) / lc::max(0.00001f, params.Fog[3] - params.Fog[2]));

    Float4 color = atlas.SampleGrad(atlasSampler, coord, dx, dy);
    auto smooth = [](Real t) {
        auto x = lc::saturate(t);
        return x * x * (3.f - 2.f * x);
    };
    lc::if_(params.UseRgss == 1u, [&] {
        auto minPixel = lc::min(pixel.x, pixel.y);
        auto blend = smooth(lc::max(size.x, size.y) / minPixel - 1.f);
        auto du = lc::sqrt(dx.x * dx.x + dx.y * dx.y);
        auto dv = lc::sqrt(dy.x * dy.x + dy.y * dy.y);
        auto level = lc::log2(lc::max(1.f, lc::sqrt(du * dv) / minPixel));
        auto low = lc::floor(level);
        constexpr float kOffsets[][2] = {{.125f, .375f}, {-.125f, -.375f}, {.375f, -.125f}, {-.375f, .125f}};
        Float4 sum = lc::make_float4(0.f);
        for (const auto& offset : kOffsets) {
            auto sampleUv = in.uv + lc::make_float2(offset[0], offset[1]) * pixel;
            auto a = atlas.SampleLevel(atlasSampler, sampleUv, low);
            auto b = atlas.SampleLevel(atlasSampler, sampleUv, low + 1.f);
            sum += lc::lerp(a, b, level - low);
        }
        color = lc::lerp(color, sum * 0.25f, blend);
    });
    color *= in.color;
    lc::if_(cutout ? (color.w < params.Cutoff) : lc::def(false), [&] { lc::raster_discard(); });

    auto features = params.Features;
    auto px = lc::cast<uint32_t>(in.position.x);
    auto py = lc::cast<uint32_t>(in.position.y);
    auto pz = in.position.z;
    lc::if_((features & 8u) != 0u, [&] {
        lc::if_(pz <= waterMask.read(lc::make_uint2(px, py)).x, [&] { lc::raster_discard(); });
    });

    auto fogValue = lc::max(fog0, fog1);
    auto backgroundFog = lc::max(smooth((fog0 - 0.9f) * 10.f), fog1);
    auto fogColor = lc::make_float3(params.Color[0], params.Color[1], params.Color[2]);
    Float3 background = fogColor;
    lc::if_(((features & 1u) != 0u) & ((backgroundFog > 0.f) | (in.visibility < 1.f)), [&] {
        background = sky.read(lc::make_uint2(px, py)).xyz();
        lc::if_((features & 6u) == 6u, [&] {
            auto cloud = clouds.read(lc::make_uint2(px, py));
            auto alpha = cloud.w;
            auto depth = cloudsDepth.read(lc::make_uint2(px, py)).x;
            auto behind = lc::select(0.f, alpha, pz >= depth);
            auto straight = cloud.xyz() / lc::select(1.f, alpha, alpha > 0.f);
            background = lc::lerp(background, straight, behind);
        });
    });

    auto target = lc::lerp(fogColor, background, backgroundFog);
    auto value = lc::lerp(background, lc::lerp(color.xyz(), target, fogValue), in.visibility);
    if (linear) {
        return lc::make_float4(SrgbToLinear(value.x), SrgbToLinear(value.y), SrgbToLinear(value.z), color.w);
    }
    return lc::make_float4(value.x, value.y, value.z, color.w);
}
}  // namespace

void AddTerrainShaders(std::vector<Builtin>& result, bool d3d) {
    (void)&LinearToSrgbInput;
    (void)&WordAt;
    (void)&UintAt;
    const SampledTexture2D atlas{{0, 1}};
    const SamplerHandle atlasSampler{{0, 2}};
    const SampledTexture2D lightmap{{0, 3}};
    const SamplerHandle lightSampler{{0, 4}};

    const NativeStageSpec pixelSpec{
        .Pixel = true,
        .Bindings = {
            {0, 0, "View"},
            {0, 5, "Sky"},
            {0, 6, "Clouds"},
            {0, 7, "CloudsDepth"},
            {0, 8, "WaterMask"},
        },
        .ExtraResources = {
            atlas.Bind("Atlas"),
            atlasSampler.Bind("AtlasSampler"),
        },
    };

    auto makeLdrPixel = [&](bool cutout) {
        lc::RasterStageKernel<luisa::float4(TerrainVarying, TerrainParameters, lc::Image<float>, lc::Image<float>, lc::Image<float>, lc::Image<float>)> ps =
            [&](lc::Var<TerrainVarying> in, lc::Var<TerrainParameters> params, const lc::Var<lc::Image<float>>& sky,
                const lc::Var<lc::Image<float>>& clouds, const lc::Var<lc::Image<float>>& cloudsDepth, const lc::Var<lc::Image<float>>& waterMask) {
                return ShadeTerrainPixel(in, params, atlas, atlasSampler, sky, clouds, cloudsDepth, waterMask, cutout, false);
            };
        return CompileRaster(pixelSpec, d3d, ps);
    };

    auto makeHdrPixel = [&](bool cutout) {
        lc::RasterStageKernel<TerrainHdrOut(TerrainVarying, TerrainParameters, lc::Image<float>, lc::Image<float>, lc::Image<float>, lc::Image<float>)> ps =
            [&](lc::Var<TerrainVarying> in, lc::Var<TerrainParameters> params, const lc::Var<lc::Image<float>>& sky,
                const lc::Var<lc::Image<float>>& clouds, const lc::Var<lc::Image<float>>& cloudsDepth, const lc::Var<lc::Image<float>>& waterMask) {
                lc::Var<TerrainHdrOut> out;
                out.color = ShadeTerrainPixel(in, params, atlas, atlasSampler, sky, clouds, cloudsDepth, waterMask, cutout, true);
                out.reactive = cutout ? 1.f : 0.f;
                return out;
            };
        return CompileRaster(pixelSpec, d3d, ps);
    };

    lc::RasterStageKernel<void()> emptyPs = []() {};
    const Stage depthPs = CompileRaster({.Pixel = true, .HasStageInput = false, .Bindings = {}, .ExtraResources = {}}, d3d, emptyPs);
    const Stage solidPs = makeLdrPixel(false);
    const Stage cutoutPs = makeLdrPixel(true);
    const Stage solidHdrPs = makeHdrPixel(false);
    const Stage cutoutHdrPs = makeHdrPixel(true);

    lc::RasterStageKernel<luisa::float4(RigidDepthVertexIn, TerrainParameters)> rigidVs =
        [d3d](lc::Var<RigidDepthVertexIn> in, lc::Var<TerrainParameters> params) {
            Four pos;
            pos[0] = in.col3.x + in.col0.x * in.position.x + in.col1.x * in.position.y + in.col2.x * in.position.z;
            pos[1] = in.col3.y + in.col0.y * in.position.x + in.col1.y * in.position.y + in.col2.y * in.position.z;
            pos[2] = in.col3.z + in.col0.z * in.position.x + in.col1.z * in.position.y + in.col2.z * in.position.z;
            pos[3] = in.col3.w + in.col0.w * in.position.x + in.col1.w * in.position.y + in.col2.w * in.position.z;
            auto clip = Transform(params, true, Transform(params, false, pos));
            if (d3d) clip[1] = -clip[1];
            return lc::make_float4(clip[0], clip[1], clip[2], clip[3]);
        };
    result.push_back({"luciora:terrain", "luciora:rigid_depth",
                      CompileRaster({.Pixel = false, .PreciseMath = true, .Bindings = {{0, 0, "View"}}, .ExtraResources = {}}, d3d, rigidVs),
                      depthPs});

    lc::RasterStageKernel<luisa::float4(TerrainDepthVertexIn, TerrainParameters, lc::ByteBuffer)> terrainDepthVs =
        [d3d](lc::Var<TerrainDepthVertexIn> in, lc::Var<TerrainParameters> params, const lc::Var<lc::ByteBuffer>& heap) {
            auto corner = in.vertex_id & 3u;
            auto face = in.offsets.x * 16u + (in.vertex_id >> 2u) * 32u;
            auto a = heap.read<luisa::uint4>(face);
            auto b = heap.read<luisa::uint4>(face + 16u);
            auto address = in.offsets.y * 16u + b.y * 128u + corner * 32u;
            auto p = heap.read<luisa::uint4>(address);
            Four pos;
            pos[0] = (UnpackByte(a.x, 0) - 7.f) / 15.f + lc::as<float>(p.x) + lc::cast<float>(in.origin.x - params.Camera[0]) - params.Fraction[0];
            pos[1] = (UnpackByte(a.x, 1) - 7.f) / 15.f + lc::as<float>(p.y) + lc::cast<float>(in.origin.y - params.Camera[1]) - params.Fraction[1];
            pos[2] = (UnpackByte(a.x, 2) - 7.f) / 15.f + lc::as<float>(p.z) + lc::cast<float>(in.origin.z - params.Camera[2]) - params.Fraction[2];
            pos[3] = 1.f;
            auto clip = Transform(params, true, Transform(params, false, pos));
            if (d3d) clip[1] = -clip[1];
            return lc::make_float4(clip[0], clip[1], clip[2], clip[3]);
        };
    result.push_back({"luciora:terrain", "luciora:packed_depth",
                      CompileRaster({.Pixel = false, .PreciseMath = true, .Bindings = {{0, 0, "View"}, {1, 0, "Heap"}}, .ExtraResources = {}}, d3d, terrainDepthVs),
                      depthPs});

    lc::RasterStageKernel<TerrainVarying(TerrainVertexIn, TerrainParameters, lc::ByteBuffer)> terrainVs =
        [&](lc::Var<TerrainVertexIn> in, lc::Var<TerrainParameters> params, const lc::Var<lc::ByteBuffer>& heap) {
            return ShadeTerrainVertex(in.origin, in.visibility, in.offsets, in.vertex_id, params, heap, lightmap, lightSampler, d3d);
        };
    const NativeStageSpec terrainVsSpec{
        .Pixel = false,
        .PreciseMath = true,
        .Bindings = {
            {0, 0, "View"},
            {1, 0, "Heap"},
        },
        .ExtraResources = {
            lightmap.Bind("Lightmap"),
            lightSampler.Bind("LightSampler"),
        },
    };
    const Stage vs = CompileRaster(terrainVsSpec, d3d, terrainVs);
    result.push_back({"luciora:terrain", "luciora:packed", vs, solidPs});
    result.push_back({"luciora:terrain", "luciora:packed_cutout", vs, cutoutPs});
    result.push_back({"luciora:terrain", "luciora:packed_hdr", vs, solidHdrPs});
    result.push_back({"luciora:terrain", "luciora:packed_cutout_hdr", vs, cutoutHdrPs});
    result.push_back({"luciora:terrain", "luciora:packed_translucent", vs, cutoutPs});
    result.push_back({"luciora:terrain", "luciora:packed_translucent_hdr", vs, cutoutHdrPs});
}
}  // namespace luciora::compiler
