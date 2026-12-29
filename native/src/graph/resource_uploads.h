#pragma once

#include <cstdint>
#include <memory_resource>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <radray/runtime/frame_slot.h>
#include <radray/runtime/gpu_device.h>
#include <radray/runtime/gpu_resource.h>
#include <radray/runtime/rdg.h>
#include <radray/types.h>
#include <luciora/gpu.h>
#include "abi/device_info.h"
#include "abi/resource_handles.h"

namespace luciora {
void CopyRegion(
    radray::RDGBuilder& graph,
    radray::RDGTextureHandle source,
    const radray::gpu::TextureRegion2D& from,
    radray::RDGTextureHandle destination,
    const radray::gpu::TextureRegion2D& to);

radray::gpu::TextureFormat ToTextureFormat(luciora_gpu_pixel_format format) noexcept;

class FrameTextureImports final {
public:
    struct DrawBaseBinding {
        radray::RDGBufferHandle Buffer;
        uint32_t Offset;
    };
    FrameTextureImports(radray::RDGBuilder& graph, radray::FrameSlot& slot, const DeviceCaps& caps);
    radray::RDGTextureHandle Import(const radray::IntrusivePtr<radray::GpuTexture>& texture, bool overwritesWholeSubresource = false);
    radray::RDGTextureHandle Import(const luciora_gpu_texture* texture, bool overwrite = false);
    void RegisterTextureWrite(const radray::GpuTexture* texture);
    void NotifyTextureMutated(const radray::GpuTexture* texture) noexcept;
    [[nodiscard]] uint64_t TextureWriteVersion(const radray::GpuTexture* texture) const noexcept;
    radray::RDGTextureHandle ImportSample(const luciora_gpu_texture& texture);
    uint64_t PointBufferAlignment() const noexcept;
    radray::RDGBufferHandle EmptyPointIndices();
    DrawBaseBinding DrawBaseBuffer(uint32_t first, uint32_t instance);
    radray::FrameSlot& Slot() const noexcept;

private:
    radray::RDGBuilder& _graph;
    radray::FrameSlot& _slot;
    const DeviceCaps& _caps;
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
radray::gpu::TextureView* GetSamplingView(radray::RDGPrepareContext& ctx, const luciora_gpu_texture& texture, radray::RDGTextureHandle handle,
                                          const luciora_gpu_texture_sampling& sampling, bool arrayView = false);
radray::gpu::TextureView* GetSamplingView(radray::gpu::Device& device, radray::GpuTexture& owner, const luciora_gpu_texture_sampling& sampling,
                                          bool arrayView = false);
radray::gpu::Sampler* GetTextureSampler(radray::gpu::Device& device, uint32_t bits, const luciora_gpu_texture_sampling& sampling,
                                        float maxSamplerAnisotropy);

struct PendingTextureUpload {
    radray::IntrusivePtr<radray::GpuTexture> Target;
    luciora_gpu_texture_upload_desc Desc{};
    radray::vector<radray::byte> Bytes;
};

struct PendingBufferUpload {
    radray::IntrusivePtr<radray::GpuBuffer> Target;
    radray::vector<radray::byte> Bytes;
    uint64_t Offset{};
};

struct ShadowWrite {
    radray::IntrusivePtr<radray::GpuBuffer> Target;
    uint64_t Offset{};
    std::span<const radray::byte> Bytes;
};

bool ValidateTextureDesc(const DeviceCaps& caps, const luciora_gpu_texture_desc& desc);
bool PrepareTextureUpload(const luciora_gpu_texture& handle, const luciora_gpu_texture_upload_desc& desc, PendingTextureUpload& pending);
}  // namespace luciora
