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
void TerrainVertex(const Intrinsics& r, bool compact, bool pages, bool depth, bool d3d) {
    auto vertex = r.InputU(VertexIndex, 0u);
    Four pos, color;
    std::array<Float, 2> light, uv;
    auto offset = [&](uint32_t k) { return r.InputU(2u, k); };
    auto asFloat = [](Word x) { return lc::cast<float>(x); };
    if (compact) {
        UInt local = vertex;
        if (!d3d) local -= offset(2);
        auto address = offset(3) + (local >> 2u) * 16u;
        auto enabled = offset(3) != UINT32_MAX;
        UInt page = 0u;
        if (pages) page = r.InputU(3u, 0u);
        UInt mask = UINT32_MAX;
        lc::if_(enabled, [&]() {
            for (const auto& tag : r.LoadRawBuffer4(page, address)) mask = mask & tag;
        }).else_([&]() {
            for (uint32_t k = 0; k < 4; k++) mask = mask & r.InputU(3u, k);
        });
        for (uint32_t k = 0; k < 3; k++) {
            auto bits = [&](uint32_t n) { return (r.InputU(4u, n) >> (10u * k)) & 1023u; };
            auto relative = asFloat((bits(0) << 10u) | bits(1)) * (32.f / 1048576.f) - 8.f;
            pos[k] = lc::select(relative, 0.f, mask == UINT32_MAX);
        }
        if (!depth) {
            for (uint32_t k = 0; k < 4; k++) color[k] = r.Input(5u, k);
            for (uint32_t k = 0; k < 2; k++) {
                light[k] = asFloat(r.InputU(7u, k)) / 256.f;
                auto tex = r.InputU(6u, k);
                uv[k] = asFloat(tex & 32767u) / 32768.f + (2.f * asFloat(tex >> 15u) - 1.f) * r.Uniform(50 + k);
            }
        }
    } else {
        auto corner = vertex & 3u;
        auto face = offset(0) * 16u + (vertex >> 2u) * 32u;
        auto data = [&](uint32_t k) { return r.LoadRawBuffer(0u, face + k * 4u); };
        auto address = offset(1) * 16u + data(5) * 128u + corner * 32u;
        auto baked = [&](uint32_t k) { return lc::as<float>(r.LoadRawBuffer(0u, address + k * 4u)); };
        auto byte = [&](Word value, Word k) { return asFloat((value >> (8u * k)) & 255u); };
        for (uint32_t k = 0; k < 3; k++) pos[k] = (byte(data(0), k) - 7.f) / 15.f + baked(k);
        if (!depth) {
            auto brightness = byte(data(2), corner) / 255.f;
            for (uint32_t k = 0; k < 3; k++) color[k] = byte(data(1), k + 1) / 255.f * brightness;
            color[3] = 1.f;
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
    for (uint32_t k = 0; k < 4; k++) r.Output(0u, k, color[k] * r.SampleLevelTex2D(3u, 4u, light[0], light[1], 0.f, k));
    for (uint32_t k = 0; k < 2; k++) r.Output(1u, k, uv[k]);
    r.Output(2u, 0u, distance);
    r.Output(2u, 1u, lc::max(lc::sqrt(xz), lc::abs(pos[1])));
    r.Output(3u, 0u, 1.f + (r.Input(1u, 0u) - 1.f) * lc::saturate((distance - 16.f) / 16.f));
}
void TerrainPixel(const Intrinsics& r, bool cutout) {
    std::array<Float, 2> coord, dx, dy, fog;
    for (uint32_t k = 0; k < 2; k++) {
        auto uv = r.Input(1u, k), pixel = r.Uniform(48 + k);
        dx[k] = r.Ddx(uv);
        dy[k] = r.Ddy(uv);
        auto size = lc::max(lc::sqrt(dx[k] * dx[k] + dy[k] * dy[k]), 1e-12f);
        auto texel = uv / pixel;
        auto center = lc::round(texel) - 0.5f;
        auto delta = lc::saturate((texel - center - 0.5f) * pixel / size + 0.5f);
        coord[k] = (center + delta) * pixel;
        auto start = r.Uniform(44 + k * 2);
        fog[k] = lc::saturate((r.Input(2u, k) - start) / lc::max(0.00001f, r.Uniform(45 + k * 2) - start));
    }
    Four color;
    for (uint32_t k = 0; k < 4; k++) color[k] = r.SampleGradTex2D(1u, 2u, coord[0], coord[1], dx[0], dx[1], dy[0], dy[1], k) * r.Input(0u, k);
    if (cutout) r.DiscardIf(color[3] < r.Uniform(35));
    auto weight = (1.f - lc::max(fog[0], fog[1])) * r.Input(3u, 0u);
    for (uint32_t k = 0; k < 3; k++) {
        auto base = r.Uniform(40 + k);
        r.Output(0u, k, base + (color[k] - base) * weight);
    }
    r.Output(0u, 3u, color[3]);
}
}  // namespace
void AddTerrainShaders(std::vector<Builtin>& result, bool d3d) {
    const Binding view{"View", Resource::Uniform, 0, 0, 1, sizeof(TerrainParameters)};
    const std::vector<Varying> varyings{{0, 4}, {1, 2}, {2, 2}, {3, 1}};
    std::array<Stage, 3> pixels;
    for (int pass = 0; pass < 3; pass++) {
        RasterStage ps{};
        ps.Pixel = true;
        if (pass != 2) {
            ps.Inputs = varyings;
            ps.Outputs = {{0, 4}};
            ps.Resources = {view, {"Atlas", Resource::Texture, 0, 1}, {"AtlasSampler", Resource::Sampler, 0, 2}};
        }
        pixels[pass] = CompileStage(ps, d3d, [&](const Intrinsics& r) {if(pass!=2)TerrainPixel(r,pass==1); });
    }
    for (int source = 0; source < 3; source++) {
        bool compact = source != 0, pages = source == 2;
        std::string mode = pages ? "luciora:compact_pages" : compact ? "luciora:compact"
                                                                     : "luciora:packed";
        for (bool depth : {false, true}) {
            RasterStage vs{false, {{VertexIndex, 1, Scalar::Unsigned}, {0, 3, Scalar::Signed}, {2, 4, Scalar::Unsigned}}, {{Position, 4}}, {view, {pages ? "Pages" : "Heap", Resource::Raw, 1, 0, pages ? 24u : 1u}}};
            if (compact) {
                vs.Inputs.push_back({3, 4, Scalar::Unsigned});
                vs.Inputs.push_back({4, 2, Scalar::Unsigned});
                if (!depth) vs.Inputs.insert(vs.Inputs.end(), {{5, 4}, {6, 2, Scalar::Unsigned}, {7, 4, Scalar::Unsigned}});
            }
            if (!depth) {
                vs.Inputs.push_back({1, 1});
                vs.Outputs.insert(vs.Outputs.end(), varyings.begin(), varyings.end());
                vs.Resources.insert(vs.Resources.end(), {{"Lightmap", Resource::Texture, 0, 3}, {"LightSampler", Resource::Sampler, 0, 4}});
            }
            auto vertex = CompileStage(vs, d3d, [&](const Intrinsics& r) { TerrainVertex(r, compact, pages, depth, d3d); });
            if (depth)
                result.push_back({"luciora:terrain", mode + "_depth", vertex, pixels[2]});
            else {
                result.push_back({"luciora:terrain", mode, vertex, pixels[0]});
                result.push_back({"luciora:terrain", mode + "_cutout", vertex, pixels[1]});
            }
        }
    }
}
}  // namespace luciora::compiler
