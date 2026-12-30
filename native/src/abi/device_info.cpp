#include "abi/device_info.h"
#include <radray/gpu/capabilities.h>
#include <radray/gpu/low_latency.h>
#include <radray/gpu/tiled_pass.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace luciora {
DeviceCaps QueryDeviceCaps(const radray::gpu::Device& device) noexcept {
    DeviceCaps caps{};
    caps.MaxBufferSize = device.GetCapability(radray::gpu::capabilities::MaxBufferSize);
    caps.MaxUniformBufferRange = device.GetCapability(radray::gpu::capabilities::MaxUniformBufferRange);
    caps.MaxStorageBufferRange = device.GetCapability(radray::gpu::capabilities::MaxStorageBufferRange);
    caps.CBufferOffsetAlignment = device.GetCapability(radray::gpu::capabilities::CBufferOffsetAlignment);
    caps.StorageBufferOffsetAlignment = device.GetCapability(radray::gpu::capabilities::StorageBufferOffsetAlignment);
    caps.TexelBufferOffsetAlignment = device.GetCapability(radray::gpu::capabilities::TexelBufferOffsetAlignment);
    caps.BufferCopyOffsetAlignment = device.GetCapability(radray::gpu::capabilities::BufferCopyOffsetAlignment);
    caps.TextureDataPlacementAlignment = device.GetCapability(radray::gpu::capabilities::TextureDataPlacementAlignment);
    caps.TextureDataPitchAlignment = device.GetCapability(radray::gpu::capabilities::TextureDataPitchAlignment);
    caps.MaxTexture1DDimension = device.GetCapability(radray::gpu::capabilities::MaxTexture1DDimension);
    caps.MaxTexture2DDimension = device.GetCapability(radray::gpu::capabilities::MaxTexture2DDimension);
    caps.MaxTexture3DDimension = device.GetCapability(radray::gpu::capabilities::MaxTexture3DDimension);
    caps.MaxTextureArrayLayers = device.GetCapability(radray::gpu::capabilities::MaxTextureArrayLayers);
    caps.MaxColorAttachments = device.GetCapability(radray::gpu::capabilities::MaxColorAttachments);
    caps.MaxVertexInputBindings = device.GetCapability(radray::gpu::capabilities::MaxVertexInputBindings);
    caps.MaxPushConstantBytes = device.GetCapability(radray::gpu::capabilities::MaxPushConstantBytes);
    caps.MaxDrawIndirectCount = device.GetCapability(radray::gpu::capabilities::MaxDrawIndirectCount);
    caps.HostCoherentAtomSize = device.GetCapability(radray::gpu::capabilities::HostCoherentAtomSize);
    caps.MaxSamplerAnisotropy = device.GetCapability(radray::gpu::capabilities::MaxSamplerAnisotropy);
    caps.SamplerAnisotropy = device.GetCapability(radray::gpu::capabilities::SamplerAnisotropy);
    caps.NarrowQuadrilateralLines = device.GetCapability(radray::gpu::capabilities::NarrowQuadrilateralLines);
    caps.IndirectDraw = device.GetCapability(radray::gpu::capabilities::IndirectDraw);
    caps.IndirectDrawCount = device.GetCapability(radray::gpu::capabilities::IndirectDrawCount);
    caps.IndirectFirstInstance = device.GetCapability(radray::gpu::capabilities::IndirectFirstInstance);
    caps.TimestampQueries = device.GetCapability(radray::gpu::capabilities::TimestampQueries);
    caps.DescriptorIndexing = device.GetCapability(radray::gpu::capabilities::DescriptorIndexing);
    caps.MaxBindlessBufferDescriptors = caps.DescriptorIndexing ? kRequiredBindlessBufferDescriptors : 0u;
    caps.SupportsMemorylessAttachments = device.GetCapability(radray::gpu::capabilities::SupportsMemorylessAttachments);
    return caps;
}

void QueryDeviceInfo(radray::gpu::Device& device, radray::gpu::CommandQueue& queue, const DeviceCaps& cached, luciora_gpu_device_info& info) {
    const auto& caps = device.GetCapabilities();
    info = {};
    info.struct_size = sizeof(info);
    info.backend = device.GetBackend() == radray::gpu::GpuBackend::Vulkan ? LUCIORA_GPU_BACKEND_VULKAN : LUCIORA_GPU_BACKEND_D3D12;
    info.vendor_id = caps.Detail.VendorId;
    const bool uma = caps.Memory.Architecture == radray::gpu::MemoryArchitecture::IntegratedUMA ||
                     caps.Memory.Architecture == radray::gpu::MemoryArchitecture::CacheCoherentUMA;
    info.device_type = caps.Detail.IsSoftware ? 3 : uma ? 1
                                                        : 2;
    info.uniform_offset_alignment = std::max(uint64_t(1), cached.CBufferOffsetAlignment);
    info.max_texture_size = cached.MaxTexture2DDimension;
    info.max_color_attachments = cached.MaxColorAttachments;
    info.max_buffer_size = cached.MaxBufferSize;
    info.max_uniform_buffer_range = cached.MaxUniformBufferRange;
    info.max_storage_buffer_range = cached.MaxStorageBufferRange;
    info.storage_offset_alignment = cached.StorageBufferOffsetAlignment;
    info.texel_offset_alignment = cached.TexelBufferOffsetAlignment;
    info.buffer_copy_offset_alignment = cached.BufferCopyOffsetAlignment;
    info.texture_placement_alignment = cached.TextureDataPlacementAlignment;
    info.texture_pitch_alignment = cached.TextureDataPitchAlignment;
    info.max_texture_1d = cached.MaxTexture1DDimension;
    info.max_texture_3d = cached.MaxTexture3DDimension;
    info.max_array_layers = cached.MaxTextureArrayLayers;
    info.max_vertex_bindings = cached.MaxVertexInputBindings;
    info.max_push_constant_bytes = cached.MaxPushConstantBytes;
    info.max_draw_indirect_count = cached.MaxDrawIndirectCount;
    info.host_coherent_atom_size = std::max<uint64_t>(1, cached.HostCoherentAtomSize);
    info.flags = LUCIORA_GPU_DEVICE_PERSISTENT_MAPPING;
    if (info.backend == LUCIORA_GPU_BACKEND_D3D12) info.flags |= LUCIORA_GPU_DEVICE_WIREFRAME;
    if (device.GetExtension<radray::gpu::LowLatencyExtension>()) info.flags |= LUCIORA_GPU_DEVICE_LOW_LATENCY;
    if (cached.NarrowQuadrilateralLines) info.flags |= LUCIORA_GPU_DEVICE_NARROW_QUADRILATERAL_LINES;
    if (cached.IndirectDraw) info.flags |= LUCIORA_GPU_DEVICE_INDIRECT_DRAW;
    if (cached.IndirectFirstInstance) info.flags |= LUCIORA_GPU_DEVICE_INDIRECT_FIRST_INSTANCE;
    if (cached.TimestampQueries && queue.GetTimestampValidBits()) {
        auto pool = device.CreateQueryPool({radray::gpu::QueryType::Timestamp, 1, "Device timestamp calibration"});
        if (pool) {
            const auto calibration = pool->GetTimestampCalibration(&queue);
            if (calibration.TickPeriodNs > 0) {
                info.timestamp_valid_bits = queue.GetTimestampValidBits();
                info.timestamp_frequency = calibration.FrequencyHz;
                info.timestamp_period_ns = calibration.TickPeriodNs;
                info.flags |= LUCIORA_GPU_DEVICE_TIMESTAMP_QUERIES;
            }
        }
    }
    info.max_anisotropy = std::max(1.f, cached.MaxSamplerAnisotropy);
    std::snprintf(info.name, sizeof(info.name), "%s", caps.Detail.GpuName.c_str());
    const char* vendor = caps.Detail.VendorId == 0x10de ? "NVIDIA" : caps.Detail.VendorId == 0x1002 ? "AMD"
                                                                 : caps.Detail.VendorId == 0x8086   ? "Intel"
                                                                                                    : nullptr;
    if (vendor)
        std::snprintf(info.vendor, sizeof(info.vendor), "%s", vendor);
    else
        std::snprintf(info.vendor, sizeof(info.vendor), "PCI vendor 0x%04x", caps.Detail.VendorId);
    std::snprintf(info.driver, sizeof(info.driver), "%s", caps.Detail.DriverVersion.empty() ? "unavailable" : caps.Detail.DriverVersion.c_str());
}
}  // namespace luciora
