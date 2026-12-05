#pragma once
#include <raynium/session/submission_tracker.h>
namespace raynium {
class FrontendResourceRegistry final {
public:
    FrontendResourceRegistry(rn_renderer* owner, Renderer& renderer, SubmissionTracker& progress, const radray::shared_ptr<SrpPackSource>& defaults);
    PendingResourceOps& Pending() noexcept;
    bool CreateQueryPool(uint32_t count, rn_query_pool*& out);
    bool CreateTexture(const rn_texture_desc& desc, rn_texture*& out);
    bool RemoveTexture(rn_texture* texture);
    bool UploadTexture(const rn_texture_upload_desc& desc);
    bool RegisterPipeline(const rn_pipeline_desc& desc, rn_pipeline*& out);
    bool ReplaceShaderPacks(std::span<const rn_shader_pack_bytes> blobs);
    bool RegisterMaterial(std::string_view shader, uint64_t& handle);
    bool RemoveMaterial(uint64_t handle);
    bool RemovePipeline(rn_pipeline* pipeline);
    bool RemoveQueryPool(rn_query_pool* pool);
    bool CreateBuffer(const rn_buffer_desc& desc, rn_buffer_result& out);
    bool RemoveBuffer(rn_buffer* buffer);
    void RemoveModelMesh(int32_t id);
    void ApplyModelRemovals();

private:
    rn_renderer* _owner;
    Renderer& _renderer;
    SubmissionTracker& _progress;
    radray::shared_ptr<SrpPackSource> _defaults;
    radray::shared_ptr<SrpPackSource> DecodePack(const rn_shader_pack_bytes& blob);
    PendingResourceOps _pending;
    uint64_t _shaderGeneration{};
    radray::vector<radray::weak_ptr<SrpPackSource>> _packSources;
    radray::set<radray::string, std::less<>> _shaderIds;
    radray::unordered_set<uint64_t> _materialHandles;
    HandleList<rn_texture> _textures;
    HandleList<rn_buffer> _buffers;
    HandleList<rn_pipeline> _pipelines;
    HandleList<rn_query_pool> _queries;
};
}  // namespace raynium
