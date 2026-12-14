#include <luciora/pipeline/urp_clusters.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <numbers>
#include <span>
#include <utility>
#include <luciora/pipeline/kernel_pass.h>

namespace luciora {
namespace {
// Integrate Planck radiance against the CIE 1931 2-degree observer.
// Asymmetric Gaussian fit from Wyman, Sloan & Shirley, JCGT 2(2), table 1.
// The fixed reference wavelength cancels when the MC light level sets power.
radray::array<float, 3> ThermalRadiance(double kelvin) {
    const auto lobe = [](double wavelength, double peak, double left, double right) {
        const double distance = (wavelength - peak) * (wavelength < peak ? left : right);
        return std::exp(-.5 * distance * distance);
    };
    double x = 0, y = 0, z = 0;
    for (double nm = 380; nm <= 780; nm += 5) {
        const double ratio = 555. / nm;
        const double power = ratio * ratio * ratio * ratio * ratio / std::expm1(14387769. / (nm * kelvin));
        x += power * (.362 * lobe(nm, 442, .0624, .0374) + 1.056 * lobe(nm, 599.8, .0264, .0323) - .065 * lobe(nm, 501.1, .049, .0382));
        y += power * (.821 * lobe(nm, 568.8, .0213, .0247) + .286 * lobe(nm, 530.9, .0613, .0322));
        z += power * (1.217 * lobe(nm, 437, .0845, .0278) + .681 * lobe(nm, 459, .0385, .0725));
    }
    return {float(3.24097 * x - 1.53738 * y - .49861 * z),
            float(-.96924 * x + 1.87597 * y + .04156 * z),
            float(.05563 * x - .20398 * y + 1.05697 * z)};
}

radray::array<float, 3> Blackbody(float kelvin) {
    // Pad both ends of the 1000..4000 K contract for flame fluctuations.
    static const auto spectrum = [] {
        radray::array<radray::array<float, 3>, 321> table;
        for (size_t i = 0; i < table.size(); ++i) table[i] = ThermalRadiance(900 + 10. * double(i));
        return table;
    }();
    const float index = std::clamp((kelvin - 900.f) / 10.f, 0.f, 320.f);
    const auto lower = std::min(size_t(index), spectrum.size() - 2);
    auto color = spectrum[lower];
    for (uint32_t i = 0; i < 3; ++i) color[i] = std::lerp(color[i], spectrum[lower + 1][i], index - float(lower));
    return color;
}

// Integer lattice noise wraps on the same 2^20 game ticks as WorldSeconds.
// Interpolate both sides of the wrap, including the derivative.
float FlameNoise(uint32_t seed, float ticks, uint32_t shift) {
    const auto mask = (1u << (20 - shift)) - 1;
    const auto sample = [&](uint32_t index) {
        uint32_t hash = ((index & mask) + (seed << 16)) * 747796405u + 2891336453u;
        hash = ((hash >> ((hash >> 28u) + 4u)) ^ hash) * 277803737u;
        return float((hash >> 22u) ^ hash) * 0x1p-31f - 1;
    };
    const float cell = ticks / float(1u << shift);
    const auto index = uint32_t(cell);
    const float fraction = cell - float(index);
    return std::lerp(sample(index), sample(index + 1), fraction * fraction * (3 - 2 * fraction));
}
}  // namespace

lc_world_light UrpClusters::SampleLight(lc_world_light source, float seconds) noexcept {
    float flicker = 0;
    if ((source.flags & LC_LIGHT_FLAME) && std::isfinite(seconds) && std::isfinite(source.phase)) {
        const float wrapped = std::fmod(seconds, 52428.8f);
        const float ticks = (wrapped < 0 ? wrapped + 52428.8f : wrapped) * 20;
        constexpr float kTurn = 2 * std::numbers::pi_v<float>;
        const auto seed = source.flags & LC_LIGHT_DISK_MASK ? (source.flags & LC_LIGHT_DISK_SEED_MASK) >> 12
            : uint32_t(std::abs(std::fmod(source.phase, kTurn)) * (65536 / kTurn) + .5f) & 65535u;
        flicker = .65f * FlameNoise(seed, ticks, 2) + .35f * FlameNoise(seed ^ 0xcad5u, ticks, 0);
    }
    if (source.flags & LC_LIGHT_DISK_MASK) source.flags &= ~LC_LIGHT_DISK_SEED_MASK;
    if (source.flags & LC_LIGHT_BLACKBODY) {
        const float kelvin = float(source.tint);
        const auto nominal = Blackbody(kelvin);
        // Modulate temperature by at most one percent. For incandescent
        // emitters the red band dominates over the whole supported range.
        const auto rgb = flicker != 0 ? Blackbody(kelvin * (1 + .01f * flicker)) : nominal;
        const auto channel = [&](float c) { return uint32_t(.5f + 255.f * std::clamp(c / rgb[0], 0.f, 1.f)); };
        source.intensity *= rgb[0] / nominal[0];
        source.tint = (channel(rgb[0]) << 16) | (channel(rgb[1]) << 8) | channel(rgb[2]);
        source.flags &= ~uint32_t(LC_LIGHT_BLACKBODY);
    } else {
        // Non-thermal flames (soul fire, dragon breath) vary in emitting area only.
        source.intensity *= 1 + .1f * flicker;
    }
    return source;
}

UrpClusters UrpClusters::Layout(uint32_t width, uint32_t height, uint32_t lights) {
    constexpr uint64_t kBudget = 24ull << 20;
    constexpr uint32_t kSlices = 24;
    const auto words = (uint64_t(lights) + 31) / 32;
    const auto stride = uint32_t(words + (words + 31) / 32);
    auto x = std::max(1u, (width + 31) / 32);
    auto y = std::max(1u, (height + 31) / 32);
    // Coarsen spatially under pressure. Every light retains its bit, including at
    // the final 1x1 grid. One extra cell covers the independent hand projection.
    for (;;) {
        const auto bytes = (uint64_t(x) * y * kSlices + 1) * stride * sizeof(uint32_t);
        if (bytes <= kBudget || (x == 1 && y == 1)) return {x, y, stride, bytes};
        x = (x + 1) / 2;
        y = (y + 1) / 2;
    }
}

radray::RDGBufferHandle UrpClusters::UploadVolume(radray::RDGBuilder& graph, const lc_world_volume& volume, const lc_water_section* water, const uint32_t* detail) {
    // Frame packets own the source arrays through RDG Prepare. Fill one shader buffer
    // directly in the upload stream, retaining a contiguous fast path on dry land.
    struct Source {
        const lc_world_volume* Volume;
        const lc_water_section* Water;
        const uint32_t* Detail;
    };
    const auto size = sizeof(volume) + volume.water_count * sizeof(lc_water_section) + volume.detail_words * sizeof(uint32_t);
    auto upload = volume.water_count || volume.detail_words
                      ? radray::RDGUploadSource::Generated(size, Source{&volume, water, detail}, +[](const Source& source, radray::RDGUploadWriteContext& ctx) noexcept {
                            std::memcpy(ctx.Bytes.data(), source.Volume, sizeof(lc_world_volume));
                            const auto waterBytes = source.Volume->water_count * sizeof(lc_water_section);
                            auto* tail = ctx.Bytes.data() + sizeof(lc_world_volume);
                            if (waterBytes) std::memcpy(tail, source.Water, waterBytes);
                            if (source.Volume->detail_words) std::memcpy(tail + waterBytes, source.Detail, source.Volume->detail_words * sizeof(uint32_t));
                            return true; })
                      : radray::RDGUploadSource::BorrowedBytes(std::as_bytes(std::span{&volume, 1}));
    return graph.CreateDynamicBuffer(
        {.MaxSize = size, .Usage = radray::gpu::BufferUse::Resource, .Alignment = sizeof(uint32_t), .Residency = StreamResidency(size)}, std::move(upload));
}

UrpClusters UrpClusters::Upload(WorldDraws& draws, bool secondary) {
    using radray::gpu::BufferUse;
    const auto& frame = draws.Input.Frame;
    auto& imports = draws.Imports;
    const auto layout = Layout(draws.Width, draws.Height, frame.light_count);
    imports.Scene.LightCount = frame.light_count;
    imports.Scene.ClusterWidth = layout.Width;
    imports.Scene.ClusterHeight = layout.Height;
    static constexpr lc_world_light kEmpty{};
    struct LightFrame {
        std::span<const lc_world_light> Lights;
        float Seconds;
    };
    const LightFrame emitters{frame.light_count ? std::span{frame.lights, frame.light_count} : std::span{&kEmpty, 1},
                              draws.Shared.View ? draws.Shared.View->seconds : 0.f};
    const auto size = emitters.Lights.size_bytes();
    const bool varying = std::ranges::any_of(emitters.Lights, [](const auto& light) { return light.flags & (LC_LIGHT_FLAME | LC_LIGHT_BLACKBODY); });
    auto upload = varying ? radray::RDGUploadSource::Generated(size, emitters, +[](const LightFrame& source, radray::RDGUploadWriteContext& ctx) noexcept {
        auto* dst = ctx.Bytes.data();
        for (const auto& emitter : source.Lights) {
            const auto light = SampleLight(emitter, source.Seconds);
            std::memcpy(dst, &light, sizeof(light));
            dst += sizeof(light);
        }
        return true;
    }) : radray::RDGUploadSource::BorrowedBytes(std::as_bytes(emitters.Lights));
    imports.Scene.Lights = draws.Graph.CreateDynamicBuffer(
        {.MaxSize = size, .Usage = BufferUse::Resource, .Alignment = sizeof(lc_world_light), .Residency = StreamResidency(size)}, std::move(upload));
    imports.Scene.Volume = imports.Scene.Lights;
    const auto* camera = draws.Shared.View;
    const bool motes = camera && (camera->flags & LC_WORLD_VIEW_MOTES) && camera->medium != LC_WORLD_DENSE_FOG &&
                       !(camera->flags & LC_WORLD_VIEW_WIREFRAME);
    if (frame.volume && (frame.light_count || imports.Scene.FogStrength > 0 || frame.volume->water_count || motes || secondary)) {
        imports.Scene.Volume = UploadVolume(draws.Graph, *frame.volume, frame.water_sections, frame.volume_detail);
        imports.Scene.ViewEffects |= WorldLightingBindings::WorldVolume;
        if (frame.volume->water_count) imports.Scene.ViewEffects |= WorldLightingBindings::WaterColumns;
        if (frame.volume->reflection_mask && frame.volume->water_count) imports.Scene.ViewEffects |= WorldLightingBindings::WaterBed;
        if (frame.volume->detail_words && std::ranges::any_of(frame.volume->detail_offset, [](auto offset) { return offset != 0; }))
            imports.Scene.ViewEffects |= WorldLightingBindings::LightGeometry;
    }
    imports.Scene.LightGrid = frame.light_count
                                  ? draws.Graph.CreateBuffer({.Size = layout.Bytes, .Usage = BufferUse::Resource | BufferUse::UnorderedAccess})
                                  : imports.Scene.Lights;
    return layout;
}

bool UrpClusters::Record(SrpShaderLibrary& library, WorldDraws& draws) const {
    auto& imports = draws.Imports;
    if (!imports.Scene.LightCount) return true;
    const auto* material = library.Builtin("luciora:urp_lighting");
    return material && Build(library, *material, draws.Graph, imports.WorldViewBuffer(draws.Width, draws.Height), imports.Scene.Lights, imports.Scene.LightGrid, imports.Scene.LightCount, Bytes);
}

bool UrpClusters::Build(SrpShaderLibrary& library, const MaterialArchetype& material, radray::RDGBuilder& graph, radray::RDGBufferHandle view, radray::RDGBufferHandle lights,
                        radray::RDGBufferHandle grid, uint32_t count, uint64_t bytes) {
    const auto* clear = material.Find("luciora:cluster_clear", 0);
    const auto* fill = material.Find("luciora:cluster_build", 0);
    if (!clear || !fill) return false;
    KernelPass::Binding output{.Name = "GridOutput", .Buffer = grid, .Stride = sizeof(uint32_t)};
    auto reset = KernelPass::Create(library, *clear, 0, {&output, 1});
    const uint32_t clearGroups = uint32_t((bytes + 1023) / 1024);
    if (!reset || !std::move(*reset).AddCompute(graph, "Urp.ClearClusters", {clearGroups, 1, 1})) return false;
    output.ReadWrite = true;
    const radray::array inputs{KernelPass::Binding{.Name = "PerView", .Buffer = view},
                               KernelPass::Binding{.Name = "UrpLights", .Buffer = lights, .Stride = sizeof(lc_world_light)}, output};
    auto build = KernelPass::Create(library, *fill, 0, inputs);
    return build && std::move(*build).AddCompute(graph, "Urp.BuildClusters", {std::min(count, 65535u), (count + 65534) / 65535, 1});
}
}  // namespace luciora
