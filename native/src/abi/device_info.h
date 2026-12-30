#pragma once

#include <cstdint>

#include <radray/gpu/types.h>
#include <luciora/gpu.h>

namespace luciora {
inline constexpr uint32_t kRequiredBindlessBufferDescriptors = 4096u;

struct DeviceCaps {
    uint64_t MaxBufferSize{0};
    uint64_t MaxUniformBufferRange{0};
    uint64_t MaxStorageBufferRange{0};
    uint64_t CBufferOffsetAlignment{1};
    uint64_t StorageBufferOffsetAlignment{1};
    uint64_t TexelBufferOffsetAlignment{1};
    uint64_t BufferCopyOffsetAlignment{1};
    uint64_t TextureDataPlacementAlignment{1};
    uint32_t TextureDataPitchAlignment{1};
    uint32_t MaxTexture1DDimension{0};
    uint32_t MaxTexture2DDimension{0};
    uint32_t MaxTexture3DDimension{0};
    uint32_t MaxTextureArrayLayers{0};
    uint32_t MaxColorAttachments{0};
    uint32_t MaxVertexInputBindings{0};
    uint32_t MaxPushConstantBytes{0};
    uint32_t MaxDrawIndirectCount{0};
    uint32_t MaxBindlessBufferDescriptors{0};
    uint64_t HostCoherentAtomSize{1};
    float MaxSamplerAnisotropy{1.0f};
    bool SamplerAnisotropy{false};
    bool NarrowQuadrilateralLines{false};
    bool IndirectDraw{false};
    bool IndirectDrawCount{false};
    bool IndirectFirstInstance{false};
    bool TimestampQueries{false};
    bool DescriptorIndexing{false};
    bool SupportsMemorylessAttachments{false};
};

DeviceCaps QueryDeviceCaps(const radray::gpu::Device& device) noexcept;
void QueryDeviceInfo(radray::gpu::Device& device, radray::gpu::CommandQueue& queue, const DeviceCaps& caps, luciora_gpu_device_info& info);
}  // namespace luciora
