#pragma once

#include <optional>
#include <radray/runtime/shader_asset.h>
#include <radray/types.h>
#include <luciora/gpu.h>
#include <luciora/graph/frame_upload.h>
#include <luciora/graph/urp_lighting.h>

namespace luciora {
struct alignas(16) PerViewUniforms {
    luciora_gpu_world_state Camera;
    float UnjitteredProjection[16], InvProjection[16], ViewProj[16], InvViewProj[16], PrevViewProj[16];
    float ViewportRect[4], OutputRect[4], JitterOffset[2], FogStrength;
    uint32_t ViewEffects;
    uint32_t FrameIndex, LightCount, ClusterWidth, ClusterHeight;
    UrpLighting Lighting;
    radray::array<radray::array<float, 4>, 4> PointEmitters;
    radray::array<float, 3> PreviousOffset;
    float PreviousSeconds;
    radray::array<float, 2> PreviousStorm, PreviousJitter;
};
static_assert(alignof(PerViewUniforms) == 16 && sizeof(PerViewUniforms) == 1328);
static_assert(offsetof(PerViewUniforms, PreviousOffset) == 1296 && offsetof(PerViewUniforms, PreviousJitter) == 1320);
static_assert(offsetof(PerViewUniforms, UnjitteredProjection) == 624 && offsetof(PerViewUniforms, ViewportRect) == 944);
static_assert(offsetof(PerViewUniforms, Lighting) == 1008);

struct TemporalReprojection {
    float Translation[3];
    uint32_t Reset;

    static TemporalReprojection Between(const luciora_gpu_world_state& camera, const luciora_gpu_world_state& previous);
};
static_assert(sizeof(TemporalReprojection) == 16);

class FrameTextureImports;

struct WorldViewInputs {
    radray::RDGBufferHandle PerView, Parts, Lights, LightGrid, Volume;
    radray::RDGTextureHandle PointShadows, Transmission, TransmissionMoment, CloudExtinction, SkyView, Aerial, FogVolume, DepthPyramid, GgxEnergy, WaveField, ShadowMap, OpaqueScene, SkyProbe;

    template <class Builder>
    void Declare(Builder& pass) const {
        if (PerView.IsValid()) pass.ReadBuffer(PerView, radray::gpu::BufferSyncState::CBuffer());
        if (Parts.IsValid()) pass.ReadBuffer(Parts, radray::gpu::BufferSyncState::ShaderRead());
        if (Lights.IsValid()) pass.ReadBuffer(Lights, radray::gpu::BufferSyncState::ShaderRead());
        if (Volume.IsValid() && Volume != Lights) pass.ReadBuffer(Volume, radray::gpu::BufferSyncState::ShaderRead());
        if (LightGrid.IsValid() && LightGrid != Lights) pass.ReadBuffer(LightGrid, radray::gpu::BufferSyncState::ShaderRead());
        if (PointShadows.IsValid() && PointShadows != ShadowMap) pass.ReadTexture(PointShadows);
        if (Transmission.IsValid()) pass.ReadTexture(Transmission);
        if (TransmissionMoment.IsValid() && TransmissionMoment != Transmission) pass.ReadTexture(TransmissionMoment);
        if (CloudExtinction.IsValid() && CloudExtinction != GgxEnergy) pass.ReadTexture(CloudExtinction);
        if (SkyView.IsValid()) pass.ReadTexture(SkyView);
        if (Aerial.IsValid()) pass.ReadTexture(Aerial);
        if (FogVolume.IsValid()) pass.ReadTexture(FogVolume);
        if (DepthPyramid.IsValid()) pass.ReadTexture(DepthPyramid);
        if (GgxEnergy.IsValid()) pass.ReadTexture(GgxEnergy);
        if (WaveField.IsValid() && WaveField != GgxEnergy) pass.ReadTexture(WaveField);
        if (ShadowMap.IsValid()) pass.ReadTexture(ShadowMap);
        if (OpaqueScene.IsValid()) pass.ReadTexture(OpaqueScene);
        if (SkyProbe.IsValid()) pass.ReadTexture(SkyProbe);
    }
};

class WorldViewGlobals final {
public:
    static PerViewUniforms Build(const luciora_gpu_world_state& camera, uint32_t width, uint32_t height,
                                 uint32_t outputWidth, uint32_t outputHeight, uint32_t frameIndex, const float* previous = nullptr,
                                 bool temporal = false, const UrpLighting* lighting = nullptr);
    static luciora_gpu_world_state TerrainCamera(const luciora_gpu_terrain_view_desc& view);
    static WorldViewGlobals Reflect(const radray::ShaderAsset& asset, const radray::shader::ShaderVariantTargetInterfaceDesc& iface);
    WorldViewInputs Import(FrameTextureImports& imports, uint32_t width, uint32_t height) const;
    bool Bind(FrameParameterBindings& bindings, radray::RDGPrepareContext& ctx, const WorldViewInputs& inputs) const;
    static radray::gpu::TextureView* TextureView2D(radray::RDGPrepareContext& ctx, radray::RDGTextureHandle texture);
    static radray::gpu::TextureView* OpaqueView(radray::RDGPrepareContext& ctx, radray::RDGTextureHandle scene);
    std::optional<uint32_t> PerView, Parts, Lights, LightGrid, Volume, PointShadows, Transmission, TransmissionMoment, CloudExtinction, SkyView, Aerial, FogVolume, DepthPyramid, GgxEnergy, WaveField, ShadowMap, OpaqueScene, SkyProbe;
    radray::array<std::optional<uint32_t>, 3> Samplers{};
};
}  // namespace luciora
