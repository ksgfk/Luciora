#include <luciora/graph/urp_lighting.h>

#include <algorithm>
#include <cmath>
#include <numbers>
#include <span>
#include <Eigen/Geometry>
#include <Eigen/LU>
#include <radray/types.h>

namespace luciora {
namespace {
float Smooth(float a, float b, float x) {
    const float t = std::clamp((x - a) / (b - a), 0.f, 1.f);
    return t * t * (3.f - 2.f * t);
}

Eigen::Vector3f Mix(const Eigen::Vector3f& a, const Eigen::Vector3f& b, float t) {
    return a + t * (b - a);
}

void Store(float (&dst)[4], const Eigen::Vector3f& color, float w) {
    Eigen::Map<Eigen::Vector3f> rgb(dst);
    rgb = color;
    dst[3] = w;
}

struct Palette {
    Eigen::Vector3f Sun, Sky, Ground, Zenith, Mist;
    float Density;
};

struct Swatch {
    radray::array<float, 3> Sun, Sky, Ground, Zenith, Mist;
    float Density;
};

// Sky and ground store hemispherical irradiance including the diffuse BRDF. Indices follow luciora_gpu_world_state.
constexpr radray::array<Swatch, 9> kDay{{
    {{1.64f, 1.44f, 1.08f}, {.43f, .64f, 1.02f}, {.54f, .46f, .35f}, {.020f, .245f, .90f}, {.46f, .91f, 1.20f}, .0036f},
    {{1.76f, 1.56f, .87f}, {.29f, .72f, .82f}, {.29f, .54f, .26f}, {.013f, .31f, .68f}, {.29f, .85f, .72f}, .0075f},
    {{2.00f, 1.55f, .90f}, {.55f, .70f, 1.08f}, {1.05f, .62f, .32f}, {.044f, .34f, .78f}, {1.45f, 1.00f, .56f}, .0050f},
    {{1.48f, 1.49f, 1.48f}, {.47f, .76f, 1.31f}, {.64f, .74f, .99f}, {.049f, .26f, .79f}, {.61f, .96f, 1.36f}, .0044f},
    {{1.69f, 1.34f, 1.16f}, {.61f, .57f, .99f}, {.69f, .41f, .53f}, {.135f, .35f, 1.13f}, {1.15f, .77f, 1.01f}, .0048f},
    {{1.64f, 1.51f, 1.20f}, {.36f, .72f, 1.07f}, {.30f, .57f, .57f}, {.019f, .275f, 1.00f}, {.37f, .89f, 1.18f}, .0031f},
    {{1.45f, 1.34f, .86f}, {.42f, .62f, .73f}, {.33f, .44f, .30f}, {.076f, .32f, .54f}, {.50f, .84f, .64f}, .0090f},
    {{1.94f, 1.42f, .75f}, {.50f, .60f, .91f}, {.83f, .58f, .28f}, {.065f, .34f, .93f}, {1.21f, .96f, .63f}, .0041f},
    {{1.80f, 1.48f, 1.08f}, {.38f, .58f, 1.04f}, {.54f, .48f, .41f}, {.036f, .25f, .92f}, {.48f, .93f, 1.09f}, .0026f},
}};

// The key comes from below. Keep the roof cool even above the lava sea.
constexpr radray::array<Swatch, 5> kNether{{
    {{.52f, .21f, .052f}, {.12f, .16f, .38f}, {.30f, .10f, .058f}, {.037f, .023f, .075f}, {.43f, .083f, .027f}, .016f},
    {{.44f, .20f, .12f}, {.071f, .43f, .49f}, {.21f, .13f, .36f}, {.008f, .065f, .114f}, {.015f, .35f, .34f}, .018f},
    {{.36f, .29f, .24f}, {.095f, .29f, .56f}, {.21f, .16f, .29f}, {.018f, .055f, .14f}, {.046f, .32f, .56f}, .021f},
    {{.63f, .19f, .056f}, {.29f, .29f, .40f}, {.21f, .099f, .091f}, {.045f, .037f, .091f}, {.31f, .25f, .32f}, .025f},
    {{.52f, .134f, .033f}, {.18f, .135f, .48f}, {.26f, .067f, .11f}, {.068f, .023f, .137f}, {.39f, .046f, .113f}, .018f},
}};

Palette Irradiance(const luciora_gpu_world_state& view) {
    const std::span<const Swatch> swatches = view.environment == LUCIORA_GPU_WORLD_ENV_NETHER ? std::span<const Swatch>(kNether) : std::span<const Swatch>(kDay);
    auto unpack = [](const Swatch& s) -> Palette {
        const auto rgb = [](const auto& color) { return Eigen::Vector3f(color.data()); };
        return {rgb(s.Sun), rgb(s.Sky), rgb(s.Ground), rgb(s.Zenith), rgb(s.Mist), s.Density};
    };
    const auto base = unpack(swatches.front());
    auto p = base;
    for (size_t i = 0; i + 1 < swatches.size(); ++i) {
        const float w = i < 4 ? view.climate[i] : view.landscape[i - 4];
        if (w <= 0.f) continue;
        const auto region = unpack(swatches[i + 1]);
        p.Sun += (region.Sun - base.Sun) * w;
        p.Sky += (region.Sky - base.Sky) * w;
        p.Ground += (region.Ground - base.Ground) * w;
        p.Zenith += (region.Zenith - base.Zenith) * w;
        p.Mist += (region.Mist - base.Mist) * w;
        p.Density += (region.Density - base.Density) * w;
    }
    return p;
}

// Tilt the orbital plane to keep an oblique key at noon while preserving east and west.
Eigen::Vector3f Orbit(float radians) {
    const float altitude = std::cos(radians);
    return {-std::sin(radians), .8660254f * altitude, -.5f * altitude};
}

void ShadowBasis(UrpLighting& result, const luciora_gpu_world_state& camera, const Eigen::Vector3f& direction, uint32_t resolution) {
    const Eigen::Vector3f axis = std::abs(direction.z()) > .99f ? Eigen::Vector3f::UnitX() : Eigen::Vector3f::UnitZ();
    const Eigen::Vector3f right = direction.cross(axis).normalized();
    const Eigen::Vector3f up = right.cross(direction);
    Store(result.ShadowRight, right, 0.f);
    Store(result.ShadowUp, up, 0.f);
    // Only the sub-texel residual reaches the GPU even at the world border.
    Eigen::Vector3d eye;
    for (size_t i = 0; i < 3; ++i) eye[i] = double(camera.camera_block[i]) + camera.camera_fraction[i];
    std::ranges::copy(UrpLighting::kRadii, result.ShadowRadii);
    for (size_t i = 0; i < 2 * UrpLighting::kRadii.size(); ++i) {
        const double step = UrpLighting::kRadii[i / 2] * 2.0 / resolution;
        const double pos = eye.dot((i % 2 ? up : right).cast<double>());
        result.ShadowOffset[i] = float(std::remainder(pos, step));
    }
}
}  // namespace

uint32_t UrpLighting::CascadeMask(const radray::array<float, 3>& center, const radray::array<float, 3>& extent) const noexcept {
    const auto project = [&](const float* axis) {
        float coordinate = 0, halfSize = 0;
        for (uint32_t i = 0; i < 3; ++i) {
            coordinate += axis[i] * center[i];
            halfSize += std::abs(axis[i]) * extent[i];
        }
        return radray::array{coordinate, halfSize};
    };
    const auto [z, dz] = project(Direction);
    // The light-facing half of the shared depth interval is 256 blocks.
    // A caster between the outer sphere and the light can shade all four levels.
    if (z - dz > kShadowHalfDepth || z + dz < -kRadii.back()) return 0;
    const auto [x, dx] = project(ShadowRight);
    const auto [y, dy] = project(ShadowUp);
    // The receiver sphere ends at .96 R. At the minimum 1024 texels,
    // the bias (1.30), PCSS kernel (10) and raster footprint (< 2)
    // still fit in the remaining .04 R. Test the unsnapped eye-centred
    // disk before the snapped viewport. Never limit the sunward depth
    // to the receiver sphere: a high or off-camera caster can cover it.
    const auto gapX = std::max(std::abs(x) - dx, 0.f);
    const auto gapY = std::max(std::abs(y) - dy, 0.f);
    const auto radial2 = gapX * gapX + gapY * gapY;
    uint32_t mask = 0;
    for (uint32_t i = 0; i < kRadii.size(); ++i) {
        const auto radius = kRadii[i];
        if (radial2 <= radius * radius && z + dz >= -radius && std::abs(x + ShadowOffset[i * 2]) <= radius + dx &&
            std::abs(y + ShadowOffset[i * 2 + 1]) <= radius + dy)
            mask |= 1u << i;
    }
    return mask;
}

std::optional<UrpShadowReceivers> UrpShadowReceivers::Create(const luciora_gpu_world_state& camera, const UrpLighting& rig,
                                                             uint32_t width, uint32_t height, uint32_t resolution) noexcept {
    if (!width || !height || !resolution) return std::nullopt;
    const Eigen::Matrix4d vp = Eigen::Map<const Eigen::Matrix4f>(camera.projection).cast<double>() *
                               Eigen::Map<const Eigen::Matrix4f>(camera.view_rotation).cast<double>();
    Eigen::Matrix4d inverse;
    bool valid = false;
    vp.computeInverseWithCheck(inverse, valid);
    if (!valid || !inverse.allFinite() || std::abs(inverse(3, 2)) < 1.e-8) return std::nullopt;
    const Eigen::Vector3d eye = inverse.col(2).hnormalized();
    const Eigen::Vector3d light = Eigen::Map<const Eigen::Vector3f>(rig.Direction).cast<double>().normalized();
    if (!light.allFinite() || light.squaredNorm() < .99) return std::nullopt;

    // Four rays enclose the jittered raster. Refracted light can leave the
    // water outside that cone. Include every such entry point on the way
    // to the sun, then extend the receiver cone towards the light.
    radray::array<Eigen::Vector3d, 6> ray;
    for (uint32_t i = 0; i < 4; ++i) {
        const double x = (i & 1 ? -1 : 1) * (1 + 2. / width);
        const double y = (i & 2 ? -1 : 1) * (1 + 2. / height);
        const Eigen::Vector4d p = inverse * Eigen::Vector4d(x, y, .5, 1);
        if (p.w() <= 1.e-8) return std::nullopt;
        ray[i] = (p.hnormalized() - eye).normalized();
    }
    ray[4] = light / 1.333;
    ray[4].y() = std::sqrt(1 - ray[4].x() * ray[4].x() - ray[4].z() * ray[4].z());
    ray[5] = light;

    UrpShadowReceivers result;
    const auto append = [&](const Eigen::Vector3d& axis, double bound, double lightCosine) {
        auto& plane = result._planes[result._count++];
        for (uint32_t k = 0; k < 3; ++k) plane.Axis[k] = float(axis[k]);
        for (size_t k = 0; k < plane.Margin.size(); ++k) {
            const double r = UrpLighting::kRadii[k];
            const double support = bound * (r + eye.norm()) - axis.dot(eye);
            // The independent hand and submerged reflection paths stay
            // inside the inner sphere. Reserve PCSS, bias and raster taps.
            // urpBlocker extrapolates the receiver plane at the tap.
            // Ten texels plus rounding at a slope of at most 1/.28 can
            // bring a blocker up to 39 texels behind the original point.
            const double footprint = (14 + 39 * lightCosine) * (2 * r / resolution);
            plane.Margin[k] = float(std::max(double(UrpLighting::kRadii.front()), support) + footprint);
        }
    };
    for (size_t i = 0; i < ray.size(); ++i) {
        for (size_t j = 0; j < i; ++j) {
            Eigen::Vector3d n = ray[j].cross(ray[i]);
            if (n.squaredNorm() < 1.e-16) continue;
            n.normalize();
            bool positive = false, negative = false;
            for (size_t k = 0; k < 5; ++k) {
                if (k == i || k == j) continue;
                const double side = n.dot(ray[k]);
                positive |= side > 0;
                negative |= side < 0;
            }
            if (positive == negative) continue;
            if (negative) n = -n;

            // A caster is r + t L, t >= 0. For n.L positive the original
            // plane n.r >= 0 remains valid, including for an off-screen
            // refracted receiver. The opposite light ray cannot occlude r.
            const double h = n.dot(light);
            if (i < 5 && h > 1.e-7) append(n, 0, h);

            // The atlas silhouette is independent of depth. Projecting
            // the normal rotates it by asin(|n.L|), so the new support
            // over a radius R is at worst -R * |n.L|.
            const Eigen::Vector3d tangent = n - h * light;
            if (tangent.squaredNorm() < 1.e-16) continue;
            append(tangent.normalized(), std::abs(h), 0);
        }
    }
    return result;
}

uint32_t UrpShadowReceivers::Filter(uint32_t mask, const radray::array<float, 3>& center,
                                    const radray::array<float, 3>& extent) const noexcept {
    for (uint32_t i = 0; i < _count && mask; ++i) {
        const auto& plane = _planes[i];
        float distance = 0;
        for (uint32_t k = 0; k < 3; ++k)
            distance -= center[k] * plane.Axis[k] + extent[k] * std::abs(plane.Axis[k]);
        if (distance <= plane.Margin.front()) continue;
        for (uint32_t k = 0; k < plane.Margin.size(); ++k) {
            if (distance <= plane.Margin[k]) break;
            mask &= ~(1u << k);
        }
    }
    return mask;
}

uint32_t UrpLighting::PointFaceMask(const radray::array<float, 3>& center, const radray::array<float, 3>& extent, const luciora_gpu_world_light& light) noexcept {
    radray::array<float, 3> relative{}, gap{};
    float distance2 = 0;
    for (uint32_t axis = 0; axis < 3; ++axis) {
        relative[axis] = center[axis] - light.position[axis];
        gap[axis] = std::max(0.f, std::abs(relative[axis]) - extent[axis]);
        distance2 += gap[axis] * gap[axis];
    }
    if (distance2 > light.radius * light.radius) return 0;
    uint32_t mask = 0;
    for (uint32_t axis = 0; axis < 3; ++axis) {
        // On a 90-degree face the two transverse distances must not
        // exceed the furthest corner along its principal axis.
        const float edge = std::max(gap[(axis + 1) % 3], gap[(axis + 2) % 3]);
        if (extent[axis] + relative[axis] >= edge) mask |= 1u << (axis * 2);
        if (extent[axis] - relative[axis] >= edge) mask |= 2u << (axis * 2);
    }
    return mask;
}

float UrpLighting::Rain(const luciora_gpu_world_state& camera) noexcept {
    return std::clamp(camera.rainfall * (1.f - .92f * camera.climate[1]), 0.f, 1.f);
}

UrpLighting UrpLighting::Evaluate(const luciora_gpu_world_state& camera, uint32_t shadowResolution) {
    UrpLighting result{};
    if (camera.environment == LUCIORA_GPU_WORLD_ENV_NONE) return result;
    auto p = Irradiance(camera);
    auto sun = Orbit(camera.sky_angles[0]);
    auto moon = Orbit(camera.sky_angles[1]);
    float day = Smooth(-.16f, .27f, sun.y());
    float dusk = (1.f - Smooth(.035f, .46f, std::abs(sun.y()))) * Smooth(-.24f, -.025f, sun.y());
    const float storm = std::clamp(camera.thunder, 0.f, 1.f);
    const float rain = Rain(camera);
    // The default star-brightness timeline peaks at 0.5. A dimension
    // may override this independently from the motion of the sun.
    float stars = 2.f * std::max(0.f, camera.weather[2]) * (1.f - rain);
    auto direction = sun.y() >= moon.y() ? sun : moon;
    const float sunStrength = Smooth(-.03f, .27f, sun.y());
    // Project the illuminated hemisphere of a Lambert sphere. Integrating
    // the same cosine law over the rendered disk gives this phase function.
    constexpr float kPi = std::numbers::pi_v<float>;
    const float angle = 2 * kPi * std::abs(std::remainder(camera.moon_phase, 1.f));
    const float phase = std::clamp((std::sin(angle) + (kPi - angle) * std::cos(angle)) / kPi, 0.f, 1.f);
    const Eigen::Vector3f lunarSpectrum(.165f, .26f, .50f);
    const float moonStrength = Smooth(.02f, .43f, moon.y()) * (1.f - day) * phase;
    const float warmth = 1.f - Smooth(0.f, .58f, sun.y());
    Eigen::Vector3f key = Mix(p.Sun, {2.6f, .88f, .26f}, warmth) * sunStrength + lunarSpectrum * moonStrength;
    Eigen::Vector3f ambient = Mix({.053f, .092f, .22f}, p.Sky, day);
    Eigen::Vector3f bounce = Mix({.055f, .046f, .105f}, p.Ground, day);
    Eigen::Vector3f zenith = Mix({.0035f, .007f, .039f}, p.Zenith, day);
    Eigen::Vector3f haze = Mix({.037f, .079f, .19f}, p.Mist, day);
    Eigen::Vector3f horizon = Mix({.058f, .12f, .27f}, p.Mist * 1.35f, day);
    ambient = Mix(ambient, {.44f, .34f, .62f}, dusk * .85f);
    bounce = Mix(bounce, {.50f, .20f, .14f}, dusk * .72f);
    zenith = Mix(zenith, {.069f, .081f, .36f}, dusk);
    haze = Mix(haze, {.74f, .35f, .42f}, dusk);
    horizon = Mix(horizon, {2.35f, .82f, .39f}, dusk);
    key *= 1.f - rain * .94f;
    const float overcast = (.115f + .885f * day) * (1.f - .52f * storm);
    ambient = Mix(ambient, Eigen::Vector3f(.55f, .68f, .85f) * overcast, rain);
    bounce = Mix(bounce, Eigen::Vector3f(.28f, .35f, .40f) * overcast, rain);
    zenith = Mix(zenith, Eigen::Vector3f(.13f, .22f, .36f) * overcast, rain);
    haze = Mix(haze, Eigen::Vector3f(.44f, .59f, .67f) * overcast, rain);
    horizon = Mix(horizon, Eigen::Vector3f(.59f, .72f, .80f) * overcast, rain);
    p.Density *= 1.f + 1.45f * rain + .7f * dusk;
    if (camera.environment == LUCIORA_GPU_WORLD_ENV_END) {
        day = dusk = 0.f;
        stars = 1.f;
        const float flash = std::max(0.f, camera.sky_color_flash[3]);
        direction = sun = Eigen::Vector3f(-.72f, .48f, .5f).normalized();
        key = Eigen::Vector3f(.86f, .51f, 1.34f) * (1.f + flash * .4f);
        ambient = {.18f, .15f, .51f};
        bounce = {.26f, .091f, .25f};
        zenith = {.022f, .009f, .078f};
        horizon = {.25f, .066f, .53f};
        haze = {.118f, .063f, .298f};
        p.Density = .0065f;
    } else if (camera.environment == LUCIORA_GPU_WORLD_ENV_NETHER) {
        day = dusk = stars = 0.f;
        direction = sun = Eigen::Vector3f(.44f, -.58f, -.68f).normalized();
        key = p.Sun;
        ambient = p.Sky;
        bounce = p.Ground;
        zenith = p.Zenith;
        haze = Mix(p.Mist, Eigen::Map<const Eigen::Vector3f>(camera.fog_color), .19f);
        horizon = Mix(haze, {1.23f, .241f, .044f}, .68f);
    }
    const float transient = std::clamp(camera.flash[3], 0.f, 1.f);
    if (transient > 0.f && camera.environment != LUCIORA_GPU_WORLD_ENV_NETHER) {
        const Eigen::Map<const Eigen::Vector3f> source(camera.flash);
        const bool end = camera.environment == LUCIORA_GPU_WORLD_ENV_END;
        const Eigen::Vector3f spectrum = end ? Eigen::Vector3f(5.6f, 3.1f, 7.2f) : Eigen::Vector3f(5.2f, 6.1f, 8.4f);
        // One directional atlas follows the dominant source. During the tail of
        // a flash the regular key resumes casting while cloud fill subsides.
        if (source.squaredNorm() > .5f && transient * spectrum.maxCoeff() > key.maxCoeff())
            direction = source.normalized();
        key += spectrum * transient;
        ambient += spectrum * (transient * .115f);
        bounce += spectrum * (transient * .046f);
        horizon += spectrum * (transient * .13f);
        haze += spectrum * (transient * .18f);
    }
    Store(result.Sun, sun, day);
    Store(result.Moon, moon, dusk);
    Store(result.Direction, direction, stars);
    Store(result.Key, key, rain);
    // Radiance incident on the atmosphere precedes attenuation by air
    // and the local horizon. Geometry retains the attenuated key above.
    const Eigen::Vector3f lunar = lunarSpectrum * (phase * (1.f - .94f * rain));
    Store(result.Ambient, ambient, lunar.x());
    Store(result.Bounce, bounce, lunar.y());
    Store(result.Zenith, zenith, lunar.z());
    Store(result.Horizon, horizon, phase);
    Store(result.Haze, haze, p.Density);
    if (shadowResolution) ShadowBasis(result, camera, direction, shadowResolution);
    return result;
}
}  // namespace luciora
