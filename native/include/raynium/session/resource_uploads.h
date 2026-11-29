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
#include <raynium/session/render_resources.h>
#include <raynium/abi/resource_handles.h>
#include <raynium/shader/srp_shader_library.h>

namespace raynium {
void CopyRegion(
    radray::RDGBuilder& graph,
    radray::RDGTextureHandle source,
    const radray::gpu::TextureRegion2D& from,
    radray::RDGTextureHandle destination,
    const radray::gpu::TextureRegion2D& to);

radray::gpu::TextureFormat ToTextureFormat(rn_pixel_format format) noexcept;

class FrameTextureImports final {
public:
    struct DrawBaseBinding {
        radray::RDGBufferHandle Buffer;
        uint32_t Offset;
    };
    FrameTextureImports(radray::RDGBuilder& graph, radray::FrameSlot& slot, const radray::gpu::DeviceLimits& limits);
    radray::RDGTextureHandle Import(const radray::IntrusivePtr<radray::GpuTexture>& texture, bool overwritesWholeSubresource = false);
    radray::RDGTextureHandle Import(const rn_texture* texture, bool overwrite = false);
    void RegisterTextureWrite(const radray::GpuTexture* texture);
    radray::RDGTextureHandle ImportSample(const rn_texture& texture);
    uint64_t PointBufferAlignment() const noexcept;
    radray::RDGBufferHandle EmptyPointIndices();
    DrawBaseBinding DrawBaseBuffer(uint32_t first, uint32_t instance);
    std::pmr::memory_resource* Scratch() const noexcept;
    void SetWorldView(const rn_world_state* view);
    radray::RDGBufferHandle WorldViewBuffer();

private:
    radray::RDGBuilder& _graph;
    radray::FrameSlot& _slot;
    const radray::gpu::DeviceLimits& _limits;
    const rn_world_state* _view{};
    radray::RDGBufferHandle _viewBuffer;
    radray::RDGBufferHandle _emptyPointIndices;
    radray::RDGBufferHandle _packedDrawBases;
    radray::vector<uint64_t>* _drawBaseValues{};
    std::pmr::unordered_map<uint64_t, DrawBaseBinding> _drawBases;
    std::pmr::unordered_set<radray::GpuTexture*> _cleared;
    std::pmr::unordered_map<const rn_texture*, radray::RDGTextureHandle> _local;
    std::pmr::unordered_set<const radray::GpuTexture*> _textureWrites;
    std::pmr::unordered_set<const radray::GpuTexture*> _stableSamples;
    radray::vector<radray::IntrusivePtr<radray::GpuTexture>>* _stableOwners{};
};

radray::GpuTextureDescriptor DescribeSceneTexture(const rn_texture_desc& desc);
radray::gpu::TextureView* GetSamplingView(radray::RDGPrepareContext& ctx, const rn_texture& texture, radray::RDGTextureHandle handle,
                                          const rn_texture_sampling& sampling, bool arrayView = false);
radray::gpu::TextureView* GetSamplingView(radray::gpu::Device& device, radray::GpuTexture& owner, const rn_texture_sampling& sampling,
                                          bool arrayView = false);
radray::gpu::Sampler* GetTextureSampler(radray::gpu::Device& device, uint32_t bits, const rn_texture_sampling& sampling);

struct PendingTextureUpload {
    radray::IntrusivePtr<radray::GpuTexture> Target;
    rn_texture_upload_desc Desc{};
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

class ImmediatePipeline;

class PendingResourceOps final {
public:
    PendingResourceOps();
    ~PendingResourceOps();
    PendingResourceOps(PendingResourceOps&&) noexcept;
    PendingResourceOps& operator=(PendingResourceOps&&) noexcept;
    radray::vector<radray::unique_ptr<ImmediatePipeline>> RetiredPipelines;
    radray::vector<PendingTextureUpload> TextureUploads;
    radray::vector<PendingBufferUpload> BufferUploads;
    radray::vector<int32_t> RemovedModelMeshes;
    radray::vector<MaterialChange> MaterialChanges;

    void AddUploads(radray::RDGBuilder& graph, FrameTextureImports& imports, std::span<const ShadowWrite> shadows);
    void Clear() noexcept;
};

bool ValidateTextureDesc(const radray::gpu::GpuDeviceCapabilities& caps, const rn_texture_desc& desc);
bool PrepareTextureUpload(const rn_texture& handle, const rn_texture_upload_desc& desc, PendingTextureUpload& pending);
}  // namespace raynium
