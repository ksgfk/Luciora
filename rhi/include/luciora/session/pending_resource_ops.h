#pragma once
#include <luciora/graph/resource_uploads.h>
#include <luciora/shader/rhi_pipeline_library.h>
namespace luciora {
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
    radray::vector<ImmediatePipeline*> Warmup;

    void AddUploads(radray::RDGBuilder& graph, FrameTextureImports& imports, std::span<const ShadowWrite> shadows);
    void Clear() noexcept;
};

}  // namespace luciora
