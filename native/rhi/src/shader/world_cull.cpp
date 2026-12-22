#include <luciora/shader/world_cull.h>
#include <luciora/shader/dsl_rhi_intrinsics.h>
#include <luisa/dsl/stmt.h>

namespace luciora::compiler {
Stage CompileWorldCull(bool d3d) {
    RasterStage stage{};
    stage.Compute = true;
    stage.Resources = {{"CullView", Resource::Uniform, 0, 0, 1, sizeof(CullView)},
                       {"Sections", Resource::Raw, 0, 1},
                       {"Commands", Resource::Raw, 0, 2, 1, 0, {}, ImageShape::Plane, false, true}};
    return CompileStage(stage, d3d, [](const Intrinsics& r) {
        auto i = r.DispatchIndex();
        lc::if_(i < r.Constant(24u), [&] {
            auto base = i * 64u;
            auto a = r.LoadRawBuffer4(0u, base), b = r.LoadRawBuffer4(0u, base + 16u);
            auto lo = [&](uint32_t axis) { return lc::as<float>(r.WordAt(a, axis)); };
            auto hi = [&](uint32_t axis) { return lc::as<float>(r.WordAt(b, axis)); };
            UInt mask = 64u;
            Float distance = 0.f;
            for (uint32_t axis = 0; axis < 3; ++axis) {
                mask |= lc::select(0u, 1u << (axis * 2), lo(axis) <= 0.f);
                mask |= lc::select(0u, 2u << (axis * 2), hi(axis) >= 0.f);
                distance = lc::max(distance, lc::max(lo(axis), -hi(axis)));
            }
            for (uint32_t p = 0; p < 6; p++) {
                Float d = r.Uniform(p * 4 + 3);
                for (uint32_t axis = 0; axis < 3; ++axis) {
                    auto n = r.Uniform(p * 4 + axis);
                    d += n * lc::select(lo(axis), hi(axis), n >= 0.f);
                }
                mask = lc::select(mask, 0u, d < -0.001f);
            }
            auto counts = r.LoadRawBuffer4(0u, base + 32u), tail = r.LoadRawBuffer4(0u, base + 48u);
            auto bin = lc::select(0u, 1u, distance > 32.f) + lc::select(0u, 1u, distance > 96.f) + lc::select(0u, 1u, distance > 224.f);
            auto counter = r.WordAt(a, 3u) + bin * 4u;
            auto output = r.WordAt(b, 3u) + bin * r.WordAt(tail, 3u);
            UInt first = 0u;
            for (uint32_t j = 0; j < 7; ++j) {
                auto count = r.WordAt(j < 4 ? counts : tail, j % 4) * 6u;
                auto visible = lc::select(0u, count, (mask & (1u << j)) != 0u);
                lc::if_(visible != 0u, [&] {
                    auto address = output + 20u * r.Increment(counter);
                    r.StoreRawBuffer(0u, address, count);
                    r.StoreRawBuffer(0u, address + 4u, 1u);
                    r.StoreRawBuffer(0u, address + 8u, first);
                    r.StoreRawBuffer(0u, address + 12u, 0u);
                    r.StoreRawBuffer(0u, address + 16u, i);
                });
                first += count;
            }
        });
    });
}
}  // namespace luciora::compiler
