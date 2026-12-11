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
#include <luciora/bridge.h>
#include <luciora/abi/resource_handles.h>

namespace luciora {
void CopyRegion(
    radray::RDGBuilder& graph,
    radray::RDGTextureHandle source,
    const radray::gpu::TextureRegion2D& from,
    radray::RDGTextureHandle destination,
    const radray::gpu::TextureRegion2D& to);

radray::gpu::TextureFormat ToTextureFormat(lc_pixel_format format) noexcept;

class FrameTextureImports final {
public:
    struct DrawBaseBinding {
        radray::RDGBufferHandle Buffer;
        uint32_t Offset;
    };
    FrameTextureImports(radray::RDGBuilder& graph, radray::FrameSlot& slot, const radray::gpu::DeviceLimits& limits);
    radray::RDGTextureHandle Import(const radray::IntrusivePtr<radray::GpuTexture>& texture, bool overwritesWholeSubresource = false);
    radray::RDGTextureHandle Import(const lc_texture* texture, bool overwrite = false);
    void RegisterTextureWrite(const radray::GpuTexture* texture);
    radray::RDGTextureHandle ImportSample(const lc_texture& texture);
    uint64_t PointBufferAlignment() const noexcept;
    radray::RDGBufferHandle EmptyPointIndices();
    DrawBaseBinding DrawBaseBuffer(uint32_t first, uint32_t instance);
    radray::RDGTextureHandle WaterMask{};
    radray::FrameSlot& Slot() const noexcept;
    std::pmr::memory_resource* Scratch() const noexcept;
    void SetWorldView(const lc_world_state* view, uint32_t outputWidth = 0, uint32_t outputHeight = 0, uint32_t frameIndex = 0, const float* previous = nullptr);
    radray::RDGBufferHandle WorldViewBuffer(uint32_t width, uint32_t height, const lc_world_state* fallback = nullptr);

private:
    radray::RDGBuilder& _graph;
    radray::FrameSlot& _slot;
    const radray::gpu::DeviceLimits& _limits;
    const lc_world_state* _view{};
    const float* _previous{};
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

radray::GpuTextureDescriptor DescribeSceneTexture(const lc_texture_desc& desc);
radray::gpu::TextureFormat SamplingFormat(radray::gpu::TextureFormat format, bool srgb) noexcept;
radray::gpu::TextureView* GetSamplingView(radray::RDGPrepareContext& ctx, const lc_texture& texture, radray::RDGTextureHandle handle,
                                          const lc_texture_sampling& sampling, bool arrayView = false, bool srgb = false);
radray::gpu::TextureView* GetSamplingView(radray::gpu::Device& device, radray::GpuTexture& owner, const lc_texture_sampling& sampling,
                                          bool arrayView = false, bool srgb = false);
radray::gpu::Sampler* GetTextureSampler(radray::gpu::Device& device, uint32_t bits, const lc_texture_sampling& sampling);

struct PendingTextureUpload {
    radray::IntrusivePtr<radray::GpuTexture> Target;
    lc_texture_upload_desc Desc{};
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

bool ValidateTextureDesc(const radray::gpu::GpuDeviceCapabilities& caps, const lc_texture_desc& desc);
bool PrepareTextureUpload(const lc_texture& handle, const lc_texture_upload_desc& desc, PendingTextureUpload& pending);
}  // namespace luciora
