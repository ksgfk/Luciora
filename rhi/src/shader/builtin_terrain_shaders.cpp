#include <luciora/shader/builtin_terrain_shaders.h>
#include <luciora/shader/dsl_rhi_intrinsics.h>
#include <array>
#include <luisa/dsl/stmt.h>

namespace luciora::compiler {
namespace {
using Four = std::array<Float, 4>;
Four Transform(const Intrinsics& r, uint32_t base, const Four& v) {
    Four out;
    for (uint32_t row = 0; row < 4; row++) {
        out[row] = v[0] * r.Uniform(base + row);
        for (uint32_t col = 1; col < 4; col++) out[row] += v[col] * r.Uniform(base + 4 * col + row);
    }
    return out;
}
void TerrainVertex(const Intrinsics& r, bool depth, bool d3d) {
    auto vertex = r.InputU(VertexIndex, 0u);
    Four pos, color;
    std::array<Float, 2> light, uv;
    auto offset = [&](uint32_t k) { return r.InputU(2u, k); };
    auto asFloat = [](Word x) { return lc::cast<float>(x); };
    {
        auto corner = vertex & 3u;
        auto face = offset(0) * 16u + (vertex >> 2u) * 32u;
        auto a = r.LoadRawBuffer4(0u, face), b = r.LoadRawBuffer4(0u, face + 16u);
        auto data = [&](uint32_t k) { return r.WordAt(k < 4 ? a : b, k % 4); };
        auto address = offset(1) * 16u + data(5) * 128u + corner * 32u;
        auto p = r.LoadRawBuffer4(0u, address), t = r.LoadRawBuffer4(0u, address + 16u);
        auto baked = [&](uint32_t k) { return lc::as<float>(r.WordAt(k < 4 ? p : t, k % 4)); };
        auto byte = [&](Word value, Word k) { return asFloat((value >> (8u * k)) & 255u); };
        for (uint32_t k = 0; k < 3; k++) pos[k] = (byte(data(0), k) - 7.f) / 15.f + baked(k);
        if (!depth) {
            auto brightness = byte(data(2), corner) / 255.f;
            for (uint32_t k = 0; k < 3; k++) color[k] = byte(data(1), k + 1) / 255.f * brightness;
            const auto extended = r.Constant(39u) != 0u;
            color[3] = lc::select(1.f, byte(data(1), 0u) / 255.f, extended);
            for (uint32_t k = 0; k < 4; k++) color[k] *= lc::select(1.f, byte(r.WordAt(t, 1u), k) / 255.f, extended);
            auto packed = lc::select(data(4), data(3), corner < 2u) >> ((corner & 1u) * 16u);
            for (uint32_t k = 0; k < 2; k++) {
                light[k] = lc::clamp(byte(packed, k) / 255.f + 0.03125f, 0.03125f, 0.96875f);
                uv[k] = baked(3 + k);
            }
        }
    }
    for (uint32_t k = 0; k < 3; k++) pos[k] = (pos[k] + lc::cast<float>(r.InputI(0u, k) - r.Signed(32 + k))) - r.Uniform(36 + k);
    pos[3] = 1.f;
    auto clip = Transform(r, 0, Transform(r, 16, pos));
    if (d3d) clip[1] = -clip[1];
    for (uint32_t k = 0; k < 4; k++) r.Output(Position, k, clip[k]);
    if (depth) return;
    auto xz = pos[0] * pos[0] + pos[2] * pos[2];
    auto distance = lc::sqrt(xz + pos[1] * pos[1]);
    auto lighting = r.SampleLevelTex2D(3u, 4u, light[0], light[1], 0.f);
    for (uint32_t k = 0; k < 4; k++) r.Output(0u, k, color[k] * r.Channel(lighting, k));
    for (uint32_t k = 0; k < 2; k++) r.Output(1u, k, uv[k]);
    r.Output(2u, 0u, distance);
    r.Output(2u, 1u, lc::max(lc::sqrt(xz), lc::abs(pos[1])));
    r.Output(3u, 0u, 1.f + (r.Input(1u, 0u) - 1.f) * lc::saturate((distance - 16.f) / 16.f));
}
void TerrainPixel(const Intrinsics& r, bool cutout, bool linear) {
    std::array<Float, 2> coord, dx, dy, fog, footprint;
    for (uint32_t k = 0; k < 2; k++) {
        auto uv = r.Input(1u, k), pixel = r.Uniform(48 + k);
        dx[k] = r.Ddx(uv);
        dy[k] = r.Ddy(uv);
        auto size = lc::max(lc::sqrt(dx[k] * dx[k] + dy[k] * dy[k]), 1e-12f);
        footprint[k] = size;
        auto texel = uv / pixel;
        auto center = lc::round(texel) - 0.5f;
        auto delta = lc::saturate((texel - center - 0.5f) * pixel / size + 0.5f);
        coord[k] = (center + delta) * pixel;
        auto start = r.Uniform(44 + k * 2);
        fog[k] = lc::saturate((r.Input(2u, k) - start) / lc::max(0.00001f, r.Uniform(45 + k * 2) - start));
    }
    Four color;
    auto albedo = r.SampleGradTex2D(1u, 2u, coord[0], coord[1], dx[0], dx[1], dy[0], dy[1]);
    for (uint32_t k = 0; k < 4; ++k) color[k] = r.Channel(albedo, k);
    auto smooth = [](Real t) {
        auto x = lc::saturate(t);
        return x * x * (3.f - 2.f * x);
    };
    lc::if_(r.Constant(51u) == 1u, [&] {
        auto pixel = lc::min(r.Uniform(48), r.Uniform(49));
        auto blend = smooth(lc::max(footprint[0], footprint[1]) / pixel - 1.f);
        auto du = lc::sqrt(dx[0] * dx[0] + dx[1] * dx[1]);
        auto dv = lc::sqrt(dy[0] * dy[0] + dy[1] * dy[1]);
        auto level = lc::log2(lc::max(1.f, lc::sqrt(du * dv) / pixel));
        auto low = lc::floor(level);
        constexpr float kOffsets[][2] = {{.125f, .375f}, {-.125f, -.375f}, {.375f, -.125f}, {-.375f, .125f}};
        Four sum;
        for (auto& channel : sum) channel = 0.f;
        for (const auto& offset : kOffsets) {
            auto u = r.Input(1u, 0u) + offset[0] * r.Uniform(48);
            auto v = r.Input(1u, 1u) + offset[1] * r.Uniform(49);
            auto a = r.SampleLevelTex2D(1u, 2u, u, v, low);
            auto b = r.SampleLevelTex2D(1u, 2u, u, v, low + 1.f);
            for (uint32_t k = 0; k < 4; ++k) sum[k] += lc::lerp(r.Channel(a, k), r.Channel(b, k), level - low);
        }
        for (uint32_t k = 0; k < 4; ++k) color[k] = lc::lerp(color[k], sum[k] * .25f, blend);
    });
    for (uint32_t k = 0; k < 4; ++k) color[k] *= r.Input(0u, k);
    if (cutout) r.DiscardIf(color[3] < r.Uniform(35));
    auto features = r.Constant(50u);
    auto x = lc::cast<int>(r.Input(FragCoord, 0u));
    auto y = lc::cast<int>(r.Input(FragCoord, 1u));
    auto z = r.Input(FragCoord, 2u);
    lc::if_((features & 8u) != 0u, [&] {
        r.DiscardIf(z <= r.Channel(r.LoadTex2D(8u, x, y), 0u));
    });
    auto visibility = r.Input(3u, 0u);
    auto fogValue = lc::max(fog[0], fog[1]);
    auto backgroundFog = lc::max(smooth((fog[0] - .9f) * 10.f), fog[1]);
    std::array<Float, 3> background;
    for (uint32_t k = 0; k < 3; ++k) background[k] = r.Uniform(40 + k);
    lc::if_(((features & 1u) != 0u) & ((backgroundFog > 0.f) | (visibility < 1.f)), [&] {
        auto sky = r.LoadTex2D(5u, x, y);
        for (uint32_t k = 0; k < 3; ++k) background[k] = r.Channel(sky, k);
        lc::if_((features & 6u) == 6u, [&] {
            auto clouds = r.LoadTex2D(6u, x, y);
            auto alpha = r.Channel(clouds, 3u);
            auto depth = r.Channel(r.LoadTex2D(7u, x, y), 0u);
            auto behind = lc::select(0.f, alpha, z >= depth);
            for (uint32_t k = 0; k < 3; ++k) {
                auto straight = r.Channel(clouds, k) / lc::select(1.f, alpha, alpha > 0.f);
                background[k] = lc::lerp(background[k], straight, behind);
            }
        });
    });
    for (uint32_t k = 0; k < 3; k++) {
        auto target = lc::lerp(r.Uniform(40 + k), background[k], backgroundFog);
        auto value = lc::lerp(background[k], lc::lerp(color[k], target, fogValue), visibility);
        if (linear)
            r.Output(0u, k, lc::select(lc::pow((lc::max(value, 0.f) + 0.055f) / 1.055f, 2.4f), value / 12.92f, value <= 0.04045f));
        else
            r.Output(0u, k, value);
    }
    r.Output(0u, 3u, color[3]);
    if (linear) r.Output(1u, 0u, cutout ? 1.f : 0.f);
}
}  // namespace
void AddTerrainShaders(std::vector<Builtin>& result, bool d3d) {
    const Binding view{"View", Resource::Uniform, 0, 0, 1, sizeof(TerrainParameters)};
    const std::vector<Varying> varyings{{0, 4}, {1, 2}, {2, 2}, {3, 1}};
    std::array<Stage, 5> pixels;
    for (int pass = 0; pass < 5; pass++) {
        RasterStage ps{};
        ps.Pixel = true;
        if (pass != 2) {
            ps.Inputs = varyings;
            ps.Inputs.push_back({FragCoord, 4});
            ps.Outputs = {{0, 4}};
            if (pass > 2) ps.Outputs.push_back({1, 1});
            ps.Resources = {view, {"Atlas", Resource::Texture, 0, 1}, {"AtlasSampler", Resource::Sampler, 0, 2}, {"Sky", Resource::Texture, 0, 5}, {"Clouds", Resource::Texture, 0, 6}, {"CloudsDepth", Resource::Texture, 0, 7}, {"WaterMask", Resource::Texture, 0, 8}};
        }
        pixels[pass] = CompileStage(ps, d3d, [&](const Intrinsics& r) {if(pass!=2)TerrainPixel(r,pass==1 || pass==4,pass>2); });
    }
    {
        RasterStage rigid{false, {{0, 3}, {1, 4}, {2, 4}, {3, 4}, {4, 4}}, {{Position, 4}}, {view}};
        auto vertexDepth = CompileStage(rigid, d3d, [d3d](const Intrinsics& r) {
            Four pos;
            for (uint32_t i = 0; i < 4; ++i) {
                pos[i] = r.Input(4u, i);
                for (uint32_t j = 0; j < 3; ++j) pos[i] += r.Input(j + 1, i) * r.Input(0u, j);
            }
            auto clip = Transform(r, 0, Transform(r, 16, pos));
            if (d3d) clip[1] = -clip[1];
            for (uint32_t k = 0; k < 4; ++k) r.Output(Position, k, clip[k]);
        });
        result.push_back({"luciora:terrain", "luciora:rigid_depth", std::move(vertexDepth), pixels[2]});
        const std::string mode = "luciora:packed";
        for (bool depth : {false, true}) {
            RasterStage vs{false, {{VertexIndex, 1, Scalar::Unsigned}, {0, 3, Scalar::Signed}, {2, 2, Scalar::Unsigned}}, {{Position, 4}}, {view, {"Heap", Resource::Raw, 1, 0, 1u}}};
            if (!depth) {
                vs.Inputs.push_back({1, 1});
                vs.Outputs.insert(vs.Outputs.end(), varyings.begin(), varyings.end());
                vs.Resources.insert(vs.Resources.end(), {{"Lightmap", Resource::Texture, 0, 3}, {"LightSampler", Resource::Sampler, 0, 4}});
            }
            auto vertex = CompileStage(vs, d3d, [&](const Intrinsics& r) { TerrainVertex(r, depth, d3d); });
            if (depth)
                result.push_back({"luciora:terrain", mode + "_depth", vertex, pixels[2]});
            else {
                result.push_back({"luciora:terrain", mode, vertex, pixels[0]});
                result.push_back({"luciora:terrain", mode + "_cutout", vertex, pixels[1]});
                result.push_back({"luciora:terrain", mode + "_hdr", vertex, pixels[3]});
                result.push_back({"luciora:terrain", mode + "_cutout_hdr", vertex, pixels[4]});
                result.push_back({"luciora:terrain", mode + "_translucent", vertex, pixels[1]});
                result.push_back({"luciora:terrain", mode + "_translucent_hdr", vertex, pixels[4]});
            }
        }
    }
}
}  // namespace luciora::compiler
