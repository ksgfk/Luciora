#pragma once
#include <luciora/session/submission_tracker.h>
#include <luciora/pipeline/pass_layout.h>
namespace luciora {
class FrontendResourceRegistry final {
public:
    FrontendResourceRegistry(lc_renderer* owner, Renderer& renderer, SubmissionTracker& progress, const radray::shared_ptr<SrpPackSource>& defaults);
    PendingResourceOps& Pending() noexcept;
    bool CreateQueryPool(uint32_t count, lc_query_pool*& out);
    bool CreateTexture(const lc_texture_desc& desc, lc_texture*& out);
    bool RemoveTexture(lc_texture* texture);
    bool UploadTexture(const lc_texture_upload_desc& desc);
    bool CreatePassLayout(const lc_pass_layout_desc& desc, lc_pass_layout*& out);
    bool RemovePassLayout(lc_pass_layout* layout);
    bool RegisterPipeline(const lc_pipeline_desc& desc, lc_pipeline*& out);
    bool ReplaceShaderPacks(std::span<const lc_shader_pack_bytes> blobs);
    bool RegisterMaterial(std::string_view shader, uint64_t& handle);
    bool RemoveMaterial(uint64_t handle);
    bool RemovePipeline(lc_pipeline* pipeline);
    bool RemoveQueryPool(lc_query_pool* pool);
    bool CreateBuffer(const lc_buffer_desc& desc, lc_buffer_result& out);
    bool RemoveBuffer(lc_buffer* buffer);
    void RemoveModelMesh(int32_t id);
    void ApplyModelRemovals();

private:
    lc_renderer* _owner;
    Renderer& _renderer;
    SubmissionTracker& _progress;
    radray::shared_ptr<SrpPackSource> _defaults;
    radray::shared_ptr<SrpPackSource> DecodePack(const lc_shader_pack_bytes& blob, bool registration);
    PendingResourceOps _pending;
    uint64_t _shaderGeneration{};
    radray::vector<radray::weak_ptr<SrpPackSource>> _packSources;
    struct RegistrationPack {
        radray::weak_ptr<SrpPackSource> Source;
        radray::vector<radray::byte> Bytes;
    } _registrationPack;
    radray::set<radray::string, std::less<>> _shaderIds;
    radray::unordered_set<uint64_t> _materialHandles;
    HandleList<lc_texture> _textures;
    HandleList<lc_buffer> _buffers;
    HandleList<lc_pipeline> _pipelines;
    HandleList<lc_pass_layout> _layouts;
    HandleList<lc_query_pool> _queries;
};
}  // namespace luciora
