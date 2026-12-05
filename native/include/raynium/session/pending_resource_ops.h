#pragma once
#include <raynium/graph/resource_uploads.h>
#include <raynium/shader/srp_shader_library.h>
namespace raynium {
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

}  // namespace raynium
