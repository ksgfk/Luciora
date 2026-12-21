#pragma once
#include <luciora/session/submission_tracker.h>
#include <luciora/pipeline/pass_layout.h>
namespace luciora {
class FrontendResourceRegistry final {
public:
    FrontendResourceRegistry(luciora_gpu_renderer* owner, Renderer& renderer, SubmissionTracker& progress, const radray::shared_ptr<SrpPackSource>& defaults);
    PendingResourceOps& Pending() noexcept;
    bool CreateQueryPool(uint32_t count, luciora_gpu_query_pool*& out);
    bool CreateTexture(const luciora_gpu_texture_desc& desc, luciora_gpu_texture*& out);
    bool RemoveTexture(luciora_gpu_texture* texture);
    bool UploadTexture(const luciora_gpu_texture_upload_desc& desc);
    bool CreatePassLayout(const luciora_gpu_pass_layout_desc& desc, luciora_gpu_pass_layout*& out);
    bool RemovePassLayout(luciora_gpu_pass_layout* layout);
    bool RegisterPipeline(const luciora_gpu_pipeline_desc& desc, luciora_gpu_pipeline*& out);
    bool ReplaceShaderPacks(std::span<const luciora_gpu_shader_pack_bytes> blobs);
    bool RegisterMaterial(std::string_view shader, uint64_t& handle);
    bool RemoveMaterial(uint64_t handle);
    bool RemovePipeline(luciora_gpu_pipeline* pipeline);
    bool RemoveQueryPool(luciora_gpu_query_pool* pool);
    bool CreateBuffer(const luciora_gpu_buffer_desc& desc, luciora_gpu_buffer_result& out);
    bool RemoveBuffer(luciora_gpu_buffer* buffer);
    void RemoveModelMesh(int32_t id);
    void ApplyModelRemovals();

private:
    luciora_gpu_renderer* _owner;
    Renderer& _renderer;
    SubmissionTracker& _progress;
    radray::shared_ptr<SrpPackSource> _defaults;
    radray::shared_ptr<SrpPackSource> DecodePack(const luciora_gpu_shader_pack_bytes& blob, bool registration);
    PendingResourceOps _pending;
    uint64_t _shaderGeneration{};
    radray::vector<radray::weak_ptr<SrpPackSource>> _packSources;
    struct RegistrationPack {
        radray::weak_ptr<SrpPackSource> Source;
        radray::vector<radray::byte> Bytes;
    } _registrationPack;
    radray::set<radray::string, std::less<>> _shaderIds;
    radray::unordered_set<uint64_t> _materialHandles;
    HandleList<luciora_gpu_texture> _textures;
    HandleList<luciora_gpu_buffer> _buffers;
    HandleList<luciora_gpu_pipeline> _pipelines;
    HandleList<luciora_gpu_pass_layout> _layouts;
    HandleList<luciora_gpu_query_pool> _queries;
};
}  // namespace luciora
