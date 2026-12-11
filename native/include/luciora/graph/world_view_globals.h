#pragma once

#include <optional>
#include <radray/runtime/shader_asset.h>
#include <luciora/bridge.h>
#include <luciora/graph/frame_upload.h>

namespace luciora {
struct alignas(16) PerViewUniforms {
    lc_world_state Camera;
    float UnjitteredProjection[16], InvProjection[16], ViewProj[16], InvViewProj[16], PrevViewProj[16];
    float ViewportRect[4], OutputRect[4], JitterOffset[4];
    uint32_t FrameIndex, Padding[3];
};
static_assert(alignof(PerViewUniforms) == 16 && sizeof(PerViewUniforms) == 752);
static_assert(offsetof(PerViewUniforms, UnjitteredProjection) == 368 && offsetof(PerViewUniforms, ViewportRect) == 688);

class WorldViewGlobals final {
public:
    static PerViewUniforms Build(const lc_world_state& camera, uint32_t width, uint32_t height,
                                 uint32_t outputWidth, uint32_t outputHeight, uint32_t frameIndex, const float* previous = nullptr);
    static lc_world_state TerrainCamera(const lc_terrain_view_desc& view);
    static WorldViewGlobals Reflect(const radray::ShaderAsset& asset, const radray::shader::ShaderVariantTargetInterfaceDesc& iface);
    bool Bind(FrameParameterBindings& bindings, radray::RDGPrepareContext& ctx, radray::RDGBufferHandle buffer) const;
    std::optional<uint32_t> PerView;
    radray::array<std::optional<uint32_t>, 3> Samplers{};
};
}  // namespace luciora
