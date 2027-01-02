#pragma once
#include <array>
#include <functional>
#include <list>
#include <vector>
#include <radray/runtime/frame_scheduler.h>
#include <radray/runtime/gpu_resource.h>
#include <radray/runtime/rdg.h>
#include <radray/runtime/readback_queue.h>

namespace luciora {

enum class ResourceStatus {
    Ok,
    Unsupported,
    Invalid,
    Lost,
    Error
};

struct TextureDesc {
    uint32_t Width, Height, ArrayLayers, MipLevels;
    radray::gpu::TextureFormat Format;
    bool RenderTarget{};
};

struct TextureViewDesc {
    uint32_t BaseMipLevel, MipLevelCount, BaseArrayLayer, ArrayLayerCount;
};

struct TextureRegion {
    uint32_t MipLevel, ArrayLayer, X, Y, Width, Height;
};

struct ResourceStats {
    uint64_t Textures, Views, PendingUploads, PendingBytes;
    uint64_t RecordedUploads, DroppedUploads, AutomaticFlushes, PeakStagingBytes, PeakStagingCapacity;
};

struct ResourceWarehouse;

struct TextureRecord {
    ResourceWarehouse& Owner;
    std::array<radray::IntrusivePtr<radray::GpuTexture>, 6> Images;
    uint32_t Bpp, Layers;
    std::list<TextureRecord>::iterator Self;
    bool Open{true};
    size_t References{}, Pending{};

    void Close() noexcept {
        Open = false;
        Collect();
    }
    void Retain() noexcept { ++References; }
    void Release() noexcept {
        --References;
        Collect();
    }
    bool Live() const noexcept { return Open || References; }
    void Collect() noexcept;
};

struct TextureViewRecord {
    TextureRecord& Texture;
    radray::gpu::SubresourceRange Range;
    std::list<TextureViewRecord>::iterator Self;
    size_t References{1};
    void Retain() noexcept { ++References; }
    void Release() noexcept;
};

// Called once during graph setup, or discarded if the target was closed. Capture owned data.
using CustomUploadTask = std::function<bool(radray::RDGBuilder&, radray::RDGTextureHandle)>;

struct PendingUpload;

struct ResourceWarehouse {
    static constexpr uint64_t Budget = 32ull << 20;
    ResourceWarehouse(radray::DeviceContext& device, bool validation);
    ~ResourceWarehouse();
    ResourceWarehouse(const ResourceWarehouse&) = delete;
    ResourceWarehouse& operator=(const ResourceWarehouse&) = delete;
    ResourceStatus Create(const TextureDesc& desc, TextureRecord*& out);
    ResourceStatus CreateView(TextureRecord& texture, const TextureViewDesc& desc, TextureViewRecord*& out);
    ResourceStatus Upload(radray::FrameScheduler& scheduler, TextureRecord& texture, const TextureRegion& region, const void* src, size_t size, uint32_t pitch);
    ResourceStatus QueueCustom(radray::FrameScheduler& scheduler, TextureRecord& target, uint32_t mipLevel, uint64_t estimatedStagingBytes, CustomUploadTask record);
    ResourceStatus Readback(radray::FrameScheduler& scheduler, TextureViewRecord& view, const TextureRegion& region, void* dst, size_t size);
    ResourceStats Statistics() const noexcept;
    void RecordPendingUploads(radray::RDGBuilder& graph);
    radray::RDGTextureHandle ImportFace(radray::RDGBuilder& graph, const TextureRecord& texture, uint32_t layer);
    uint32_t BaseMip(const TextureViewRecord& view) const noexcept;
    // Call after RecordPendingUploads. Only graph-owned handles leave the warehouse. A single cube face is a real 2D image at layer 0.
    radray::RDGTextureHandle ImportToGraph(radray::RDGBuilder& graph, const TextureViewRecord& view);
    ResourceStatus Flush(radray::FrameScheduler& scheduler) noexcept;

    radray::gpu::Device& Device;
    const radray::RDGDeviceConstraints Constraints;
    const bool Validation;
    bool GraphFailed{};
    ResourceStats Stats{};

private:
    friend struct TextureRecord;
    friend struct TextureViewRecord;
    ResourceStatus Queue(radray::FrameScheduler& scheduler, PendingUpload&& upload, uint64_t bytes, uint64_t staged);
    // Stable node addresses. Iterators on the handles permit O(1) release; the lists own any stragglers at shutdown.
    std::list<TextureRecord> Textures;
    std::list<TextureViewRecord> Views;
    std::vector<PendingUpload> Pending;
    uint64_t EstimatedStaging{};

    struct ReadRequest {
        radray::AsyncReadbackQueue& Queue;
        const TextureViewRecord& View;
        radray::gpu::TextureRegion2D Region;
        bool Enqueued{};
    };
    ReadRequest* Read{};
};

}  // namespace luciora
