#pragma once

#include <cstdint>
#include <memory_resource>
#include <span>
#include <unordered_map>
#include <unordered_set>

#include <radray/runtime/gpu_device.h>
#include <radray/runtime/gpu_resource.h>
#include <radray/runtime/rdg.h>
#include <radray/types.h>
#include <luciora/gpu.h>
#include <luciora/abi/resource_handles.h>
#include <luciora/graph/urp_lighting.h>

namespace luciora {
void CopyRegion(
    radray::RDGBuilder& graph,
    radray::RDGTextureHandle source,
    const radray::gpu::TextureRegion2D& from,
    radray::RDGTextureHandle destination,
    const radray::gpu::TextureRegion2D& to);

radray::gpu::TextureFormat ToTextureFormat(luciora_gpu_pixel_format format) noexcept;

// Frame-local lighting can be reused by a later hand projection in the same RDG.
struct WorldLightingBindings {
    // ViewEffects shared with the terrain DSL. Shadow bits describe populated atlases.
    enum Effect : uint32_t {
        SurfaceReflections = 1u,
        SoftParticles = 2u,
        WaterReflections = 4u,
        Lens = 8u,
        WorldVolume = 16u,
        ColoredShadows = 32u,
        DirectionalShadows = 64u,
        SkyRadiance = 128u,
        InteractiveWater = 256u,
        WaterRefraction = 512u,
        WaterColumns = 1024u,
        WindMotion = 2048u,
        LightGeometry = 4096u,
        WaterBed = 8192u,
        ScreenOptics = SurfaceReflections | WaterReflections | WaterRefraction
    };
    radray::RDGBufferHandle Lights{}, LightGrid{}, Volume{};
    uint32_t LightCount{}, ClusterWidth{}, ClusterHeight{};
    radray::array<radray::array<float, 4>, 4> PointEmitters{};
    uint32_t PointCount{};
    radray::array<float, 3> PreviousOffset{};
    float PreviousSeconds{-1.f};
    radray::array<float, 2> PreviousStorm{};
    float FogStrength{};
    uint32_t ViewEffects{};
    radray::RDGTextureHandle PointShadows{}, Transmission{}, TransmissionMoment{}, CloudExtinction{}, SkyView{}, Aerial{}, FogVolume{}, DepthPyramid{}, WaveField{}, ShadowMap{}, OpaqueScene{}, SkyProbe{};
};

class FrameTextureImports final {
public:
    struct DrawBaseBinding {
        radray::RDGBufferHandle Buffer;
        uint32_t Offset;
    };
    FrameTextureImports(radray::RDGBuilder& graph, radray::FrameSlot& slot, const radray::gpu::DeviceLimits& limits);
    radray::RDGTextureHandle Import(const radray::IntrusivePtr<radray::GpuTexture>& texture, bool overwritesWholeSubresource = false);
    radray::RDGTextureHandle Import(const luciora_gpu_texture* texture, bool overwrite = false);
    void RegisterTextureWrite(const radray::GpuTexture* texture);
    radray::RDGTextureHandle ImportSample(const luciora_gpu_texture& texture);
    uint64_t PointBufferAlignment() const noexcept;
    radray::RDGBufferHandle EmptyPointIndices();
    DrawBaseBinding DrawBaseBuffer(uint32_t first, uint32_t instance);
    radray::RDGBufferHandle Parts{};
    radray::RDGTextureHandle WaterMask{}, GgxEnergy{};
    WorldLightingBindings Scene{};
    UrpLighting Lighting{};
    uint32_t ShadowResolution{};
    radray::FrameSlot& Slot() const noexcept;
    std::pmr::memory_resource* Scratch() const noexcept;
    uint32_t ViewFrame() const noexcept;
    void SetWorldView(const luciora_gpu_world_state* view, uint32_t outputWidth = 0, uint32_t outputHeight = 0, uint32_t frameIndex = 0, const float* previous = nullptr, bool temporal = false, uint32_t shadowResolution = 0);
    radray::RDGBufferHandle WorldViewBuffer(uint32_t width, uint32_t height, const luciora_gpu_world_state* fallback = nullptr);

private:
    radray::RDGBuilder& _graph;
    radray::FrameSlot& _slot;
    const radray::gpu::DeviceLimits& _limits;
    const luciora_gpu_world_state* _view{};
    const float* _previous{};
    bool _temporal{};
    uint32_t _outputWidth{}, _outputHeight{}, _frameIndex{};
    radray::RDGBufferHandle _viewBuffer;
    radray::RDGBufferHandle _emptyPointIndices;
    radray::RDGBufferHandle _packedDrawBases;
    std::pmr::vector<uint64_t>* _drawBaseValues{};
    std::pmr::unordered_map<uint64_t, DrawBaseBinding> _drawBases;
    std::pmr::unordered_set<radray::GpuTexture*> _cleared;

    std::pmr::unordered_set<const radray::GpuTexture*> _textureWrites;
    std::pmr::unordered_set<const radray::GpuTexture*> _stableSamples;
    std::pmr::vector<radray::IntrusivePtr<radray::GpuTexture>>* _stableOwners{};
};

radray::GpuTextureDescriptor DescribeSceneTexture(const luciora_gpu_texture_desc& desc);
radray::gpu::TextureFormat SamplingFormat(radray::gpu::TextureFormat format, bool srgb) noexcept;
radray::gpu::TextureView* GetSamplingView(radray::RDGPrepareContext& ctx, const luciora_gpu_texture& texture, radray::RDGTextureHandle handle,
                                          const luciora_gpu_texture_sampling& sampling, bool arrayView = false, bool srgb = false);
radray::gpu::TextureView* GetSamplingView(radray::gpu::Device& device, radray::GpuTexture& owner, const luciora_gpu_texture_sampling& sampling,
                                          bool arrayView = false, bool srgb = false);
radray::gpu::Sampler* GetTextureSampler(radray::gpu::Device& device, uint32_t bits, const luciora_gpu_texture_sampling& sampling);

struct PendingTextureUpload {
    radray::IntrusivePtr<radray::GpuTexture> Target;
    luciora_gpu_texture_upload_desc Desc{};
    radray::vector<radray::byte> Bytes;
};

struct PendingBufferUpload {
    radray::IntrusivePtr<radray::GpuBuffer> Target;
    radray::vector<radray::byte> Bytes;
};

struct ShadowWrite {
    radray::IntrusivePtr<radray::GpuBuffer> Target;
    uint64_t Offset{};
    std::span<const radray::byte> Bytes;
};

bool ValidateTextureDesc(const radray::gpu::GpuDeviceCapabilities& caps, const luciora_gpu_texture_desc& desc);
bool PrepareTextureUpload(const luciora_gpu_texture& handle, const luciora_gpu_texture_upload_desc& desc, PendingTextureUpload& pending);
}  // namespace luciora
