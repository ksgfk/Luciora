#include <luciora/shader/builtin_output_shaders.h>
#include <luciora/shader/dsl_rhi_intrinsics.h>
#include <array>
namespace luciora::compiler {
namespace {
Float Decode(Real channel) {
    auto x = lc::abs(channel);
    auto y = lc::select(lc::pow((x + 0.055f) / 1.055f, 2.4f), x / 12.92f, x <= 0.04045f);
    return lc::select(y, -y, channel < 0.f);
}
Float Encode(Real channel) {
    auto x = lc::abs(channel);
    auto y = lc::select(1.055f * lc::pow(x, 1.f / 2.4f) - 0.055f, x * 12.92f, x < 0.0031308f);
    return lc::select(y, -y, channel < 0.f);
}
void Screen(const Intrinsics& r) {
    auto vertex = r.InputU(VertexIndex, 0u);
    r.Output(Position, 0u, lc::select(-1.f, 3.f, vertex == 1u));
    r.Output(Position, 1u, lc::select(-1.f, 3.f, vertex == 2u));
    r.Output(Position, 2u, 0.f);
    r.Output(Position, 3u, 1.f);
}
void Pixel(const Intrinsics& r, bool layers, bool mirror) {
    auto coord = [&](uint32_t k) {
        auto p = lc::cast<int>(r.Input(FragCoord, k));
        if (mirror) return p;
        auto src = r.Signed(4 + k), dst = r.Signed(6 + k);
        auto scaled = lc::clamp((p * src) / lc::max(dst, 1), 0, src - 1);
        return lc::select(p, scaled, r.Signed(4) > 0);
    };
    auto x = coord(0), y = coord(1);
    if (mirror) {
        auto pixel = r.LoadTex2D(0u, x, y);
        for (uint32_t k = 0; k < 4; k++) r.Output(0u, k, r.Channel(pixel, k));
        return;
    }
    auto height = lc::select(r.Signed(0), r.Signed(5), r.Signed(5) > 0);
    y = lc::select(y, height - 1 - y, r.Signed(0) > 0);
    auto pixel = r.LoadTex2D(0u, x, y);
    auto alpha = r.Channel(pixel, 3u);
    auto transfer = r.Signed(2), linear = r.Signed(1);
    auto bypass = (transfer == 0) & (linear == 0);
    std::array<Float, 3> src, light;
    Float coverage = 0.f, norm = 0.f;
    std::array<Float, 4> overlay;
    if (layers) {
        auto top = r.LoadTex2D(2u, x, y);
        for (uint32_t k = 0; k < 4; k++) overlay[k] = r.Channel(top, k);
        coverage = overlay[3];
        norm = coverage;
        for (uint32_t k = 0; k < 3; k++) norm = lc::max(norm, overlay[k]);
    }
    for (uint32_t k = 0; k < 3; k++) {
        src[k] = r.Channel(pixel, k);
        light[k] = lc::select(Decode(src[k]), src[k], linear != 0) * r.Uniform(3);
        if (layers) {
            auto ui = Decode(overlay[k] / lc::max(norm, 0.0001f)) * norm;
            light[k] = light[k] * (1.f - coverage) + lc::select(0.f, ui, norm > 0.0001f) * r.Uniform(8);
        }
    }
    auto seed = lc::cast<uint32_t>(x) * 1664525u + lc::cast<uint32_t>(y) * 1013904223u;
    seed = (seed ^ (seed >> 16u)) * 2246822519u;
    auto dither = (lc::cast<float>(seed & 1023u) - lc::cast<float>((seed >> 16u) & 1023u)) / (1023.f * 1023.f);
    constexpr float kMatrix[][3] = {{0.627404f, 0.329283f, 0.043313f}, {0.069097f, 0.919540f, 0.011362f}, {0.016392f, 0.088013f, 0.895595f}};
    for (uint32_t k = 0; k < 3; k++) {
        auto c = light[0] * kMatrix[k][0] + light[1] * kMatrix[k][1] + light[2] * kMatrix[k][2];
        auto p = lc::pow(lc::saturate(c * 0.008f), 2610.f / 16384.f);
        auto pq = lc::pow((3424.f / 4096.f + (2413.f / 128.f) * p) / (1.f + (2392.f / 128.f) * p), 2523.f / 32.f);
        auto hdr = lc::select(lc::saturate(pq + dither), light[k], transfer == 1);
        r.Output(0u, k, lc::select(lc::select(hdr, Encode(light[k]), transfer == 0), src[k], bypass));
    }
    r.Output(0u, 3u, lc::select(1.f, alpha, bypass));
}
}  // namespace
void AddOutputShaders(std::vector<Builtin>& result, bool d3d) {
    RasterStage vertex{false, {{VertexIndex, 1, Scalar::Unsigned}}, {{Position, 4}}, {}};
    auto vs = CompileStage(vertex, d3d, Screen);
    RasterStage canvas{true, {{FragCoord, 4}}, {{0, 4}}, {{"SceneColor", Resource::Texture, 2, 0}, {"BlockAtlas", Resource::Texture, 2, 1}, {"Lightmap", Resource::Texture, 2, 2}, {"NormalAtlas", Resource::Texture, 2, 3}, {"SpecularAtlas", Resource::Texture, 2, 4}, {"Materials", Resource::Raw, 2, 5}, {"MaterialLut", Resource::Texture, 2, 6}}};
    canvas.Resources.back().UnsignedImage = true;
    auto decode = CompileStage(canvas, d3d, [](const Intrinsics& r) {
        auto pixel = r.LoadTex2D(0u, lc::cast<int>(r.Input(FragCoord, 0u)), lc::cast<int>(r.Input(FragCoord, 1u)));
        for (uint32_t k = 0; k < 3; ++k) r.Output(0u, k, Decode(r.Channel(pixel, k)));
        r.Output(0u, 3u, 1.f);
    });
    result.push_back({"luciora:output", "luciora:world_canvas", vs, std::move(decode)});
    for (int pass = 0; pass < 3; pass++) {
        bool layers = pass == 1, mirror = pass == 2;
        RasterStage pixel{true, {{FragCoord, 4}}, {{0, 4}}, {{mirror ? "UiLayer" : "SceneColor", Resource::Texture, 2, 0}}};
        if (!mirror) pixel.Resources.push_back({"OutputParameters", Resource::Uniform, 2, 1, 1, 48});
        if (layers) pixel.Resources.push_back({"UiLayer", Resource::Texture, 2, 2});
        auto ps = CompileStage(pixel, d3d, [&](const Intrinsics& r) { Pixel(r, layers, mirror); });
        result.push_back({"luciora:output", mirror ? "luciora:ui_mirror" : layers ? "luciora:hdr_layers"
                                                                                  : "luciora:immediate",
                          vs, std::move(ps)});
    }
}
}  // namespace luciora::compiler
