#pragma once

#include <cstdint>
#include <optional>
#include <radray/types.h>
#include <luciora/gpu.h>

namespace luciora {
// Linear Rec.709. The same rig lights geometry, atmosphere and reflection rays.
struct alignas(16) UrpLighting {
    static constexpr uint32_t kShadowResolution = 1536;
    static constexpr radray::array kRadii{18.f, 44.f, 96.f, 192.f};
    static constexpr float kShadowHalfDepth = 256.f;
    static constexpr float kCasterRangeSquared = kRadii.back() * kRadii.back() + kShadowHalfDepth * kShadowHalfDepth;

    float Sun[4], Moon[4], Direction[4], Key[4];
    // The first four W channels carry the incident lunar spectrum and phase.
    float Ambient[4], Bounce[4], Zenith[4], Horizon[4], Haze[4];
    float ShadowRight[4], ShadowUp[4], ShadowOffset[8], ShadowRadii[4];

    uint32_t CascadeMask(const radray::array<float, 3>& center, const radray::array<float, 3>& extent) const noexcept;
    static uint32_t PointFaceMask(const radray::array<float, 3>& center, const radray::array<float, 3>& extent, const luciora_gpu_world_light& light) noexcept;
    static float Rain(const luciora_gpu_world_state& camera) noexcept;
    static UrpLighting Evaluate(const luciora_gpu_world_state& camera, uint32_t shadowResolution = kShadowResolution);
};
static_assert(sizeof(UrpLighting) == 224);

// Per-view CPU bounds for all receivers in light space. A failed projection
// leaves the renderer with the unrestricted 360-degree cascade masks.
class UrpShadowReceivers {
public:
    static std::optional<UrpShadowReceivers> Create(const luciora_gpu_world_state& camera, const UrpLighting& rig,
                                                    uint32_t width, uint32_t height, uint32_t resolution) noexcept;
    uint32_t Filter(uint32_t mask, const radray::array<float, 3>& center, const radray::array<float, 3>& extent) const noexcept;

private:
    struct Plane {
        radray::array<float, 3> Axis;
        radray::array<float, UrpLighting::kRadii.size()> Margin;
    };
    UrpShadowReceivers() = default;
    // At most C(6, 2) silhouettes and C(5, 2) light-facing planes.
    radray::array<Plane, 25> _planes{};
    uint32_t _count{};
};
}  // namespace luciora
