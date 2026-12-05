#include <raynium/session/frontend_resource_registry.h>

#include <algorithm>
#include <cstring>
#include <utility>

#include <radray/logger.h>
#include <radray/profiler.h>
#include <raynium/tape/output_pass.h>

namespace raynium {
namespace {
uint64_t NextMaterialHandle() {
    static std::atomic<uint64_t> nextHandle{1};
    const uint64_t id = nextHandle.fetch_add(1, std::memory_order_relaxed);
    if (!id) RADRAY_ABORT("Material handle space exhausted");
    return id;
}
}  // namespace

FrontendResourceRegistry::FrontendResourceRegistry(rn_renderer* owner, Renderer& renderer, SubmissionTracker& progress, const radray::shared_ptr<SrpPackSource>& defaults)
    : _owner(owner), _renderer(renderer), _progress(progress), _defaults(defaults) {
    if (defaults) _packSources.push_back(defaults);
}

PendingResourceOps& FrontendResourceRegistry::Pending() noexcept { return _pending; }

radray::shared_ptr<SrpPackSource> FrontendResourceRegistry::DecodePack(const rn_shader_pack_bytes& blob) {
    if (!blob.data || !blob.size || blob.size > kShaderPackMaxSize) return {};
    const std::span bytes{static_cast<const radray::byte*>(blob.data), size_t(blob.size)};
    std::erase_if(_packSources, [](const auto& source) { return source.expired(); });
    const auto digest = PackDigest(bytes);
    for (const auto& weak : _packSources) {
        if (auto source = weak.lock(); source && source->Digest == digest) return source;
    }
    auto source = radray::make_shared<SrpPackSource>();
    if (!ReadSrpShaderPack(bytes, source->Pack)) return {};
    source->Digest = digest;
    _packSources.push_back(source);
    return source;
}

bool FrontendResourceRegistry::ReplaceShaderPacks(std::span<const rn_shader_pack_bytes> blobs) {
    if (!_progress.Open()) return false;
    radray::vector<radray::shared_ptr<SrpPackSource>> packs;
    decltype(_shaderIds) ids;
    for (auto blob : blobs) {
        auto source = DecodePack(blob);
        if (!source) return false;
        packs.push_back(source);
        for (const auto& shader : source->Pack.Shaders) {
            if (shader.Id == "raynium:output") {
                for (const auto& pass : shader.Passes) {
                    if (pass.LightMode == "raynium:immediate" && pass.KeywordMask == 0 &&
                        !OutputPassResources::Accepts(source->Pack.Families[pass.Family])) {
                        RADRAY_ERR_LOG("Mounted raynium:output does not match the fullscreen output interface");
                        return false;
                    }
                }
            }
            if (!ids.insert(shader.Id).second) {
                RADRAY_ERR_LOG("Duplicate mounted shader {}", shader.Id);
                return false;
            }
        }
    }
    auto& changes = _pending.MaterialChanges;
    if (!changes.empty() && std::holds_alternative<MountShaderPacks>(changes.back())) changes.pop_back();
    changes.emplace_back(MountShaderPacks{++_shaderGeneration, std::move(packs)});
    _shaderIds.swap(ids);
    return true;
}

bool FrontendResourceRegistry::RegisterMaterial(std::string_view shader, uint64_t& handle) {
    if (!_progress.Open() || !_shaderIds.contains(shader)) {
        RADRAY_ERR_LOG("Cannot register unmounted material {}", shader);
        return false;
    }
    const uint64_t id = NextMaterialHandle();
    _pending.MaterialChanges.emplace_back(raynium::RegisterMaterial{id, _shaderGeneration, radray::string(shader)});
    _materialHandles.insert(id);
    handle = id;
    return true;
}

bool FrontendResourceRegistry::RemoveMaterial(uint64_t handle) {
    if (!_materialHandles.erase(handle)) {
        RADRAY_ERR_LOG("Material handle does not belong to this renderer or has already been released");
        return false;
    }
    _pending.MaterialChanges.emplace_back(ReleaseMaterial{handle});
    return true;
}

void FrontendResourceRegistry::RemoveModelMesh(int32_t id) {
    _pending.RemovedModelMeshes.push_back(id);
}

bool FrontendResourceRegistry::CreateQueryPool(uint32_t count, rn_query_pool*& out) {
    auto& runtime = _renderer.Runtime();
    if (!_progress.Open() || !count || !runtime.GetDevice().GetCapabilities().Features.TimestampQueries ||
        !runtime.GetQueue().GetTimestampValidBits()) {
        return false;
    }
    auto pool = radray::make_unique<rn_query_pool>();
    pool->Storage = radray::IntrusivePtr<QueryPoolStorage>(new QueryPoolStorage(count));
    out = _queries.Insert(_owner, std::move(pool));
    return true;
}

bool FrontendResourceRegistry::RemoveQueryPool(rn_query_pool* pool) {
    if (!ResolveHandle(_owner, pool)) return false;
    delete _queries.Remove(pool);
    return true;
}

bool FrontendResourceRegistry::CreateTexture(const rn_texture_desc& desc, rn_texture*& out) {
    auto& device = _renderer.Runtime().GetDevice();
    if (!_progress.Open() || !ValidateTextureDesc(device.GetCapabilities(), desc)) return false;
    auto texture = radray::make_unique<rn_texture>();
    texture->Desc = DescribeSceneTexture(desc);
    texture->Flags = desc.flags;
    if (!(desc.flags & RN_TEXTURE_FRAME_LOCAL)) {
        texture->Texture = radray::GpuTexture::Create(device, texture->Desc).Release();
        if (!texture->Texture) {
            _progress.SettleDeviceLoss();
            return false;
        }
    }
    out = _textures.Insert(_owner, std::move(texture));
    return true;
}

bool FrontendResourceRegistry::RemoveTexture(rn_texture* texture) {
    if (!ResolveHandle(_owner, texture)) return false;
    delete _textures.Remove(texture);
    return true;
}

bool FrontendResourceRegistry::UploadTexture(const rn_texture_upload_desc& desc) {
    if (!_progress.Open() || !ResolveHandle(_owner, desc.texture)) return false;
    PendingTextureUpload upload;
    if (!PrepareTextureUpload(*desc.texture, desc, upload)) return false;
    _pending.TextureUploads.push_back(std::move(upload));
    return true;
}

bool FrontendResourceRegistry::RegisterPipeline(const rn_pipeline_desc& desc, rn_pipeline*& out) {
    if (!_progress.Open()) return false;
    auto& runtime = _renderer.Runtime();
    if (desc.struct_size != sizeof(desc)) return false;
    auto* worldSource = ResolveHandle(_owner, desc.world_source);
    if (desc.world_source && !worldSource) return false;
    auto material = desc;
    radray::shared_ptr<SrpPackSource> pack;
    uint64_t originalHandle;
    {
        originalHandle = material.material;
        if (originalHandle) {
            if (desc.shader_pack || desc.shader_pack_size || !_materialHandles.contains(originalHandle)) return false;
        } else {
            pack = !desc.shader_pack && !desc.shader_pack_size ? _defaults : DecodePack({desc.shader_pack, desc.shader_pack_size});
            if (!pack || !desc.program || !material.light_mode || !material.variant) return false;
            const auto shader = std::ranges::find(pack->Pack.Shaders, std::string_view(desc.program), &SrpShaderRecord::Id);
            if (shader == pack->Pack.Shaders.end()) return false;
            const auto pass = std::ranges::find_if(shader->Passes, [&](const auto& p) {
                return p.LightMode == material.light_mode && p.KeywordMask == material.keyword_mask;
            });
            if (pass == shader->Passes.end() || !std::ranges::any_of(pack->Pack.Families[pass->Family].Variants,
                                                                     [&](const auto& v) { return v.Name == material.variant; })) return false;
            material.shader_pack = nullptr;
            material.shader_pack_size = 0;
        }
        material.material = NextMaterialHandle();
    }
    auto impl = ImmediatePipeline::Create(runtime.GetDevice(), material, _renderer.Pipeline().ShaderLibrary());
    if (!impl) {
        _progress.SettleDeviceLoss();
        return false;
    }
    auto pipeline = radray::make_unique<rn_pipeline>();
    if (worldSource) {
        const auto alias = NextMaterialHandle();
        pipeline->WorldSource = worldSource->Impl->WithMaterial(alias);
        pipeline->WorldSourceMaterial = alias;
        _pending.MaterialChanges.emplace_back(RetainMaterial{alias, worldSource->MaterialHandle});
    }
    if (pack) {
        _pending.MaterialChanges.emplace_back(RegisterPackMaterial{material.material, std::move(pack), desc.program});
        pipeline->MaterialHandle = material.material;
    } else if (originalHandle) {
        _pending.MaterialChanges.emplace_back(RetainMaterial{material.material, originalHandle});
        pipeline->MaterialHandle = material.material;
    }
    pipeline->Impl = std::move(impl);
    out = _pipelines.Insert(_owner, std::move(pipeline));
    return true;
}

bool FrontendResourceRegistry::RemovePipeline(rn_pipeline* pipeline) {
    if (!ResolveHandle(_owner, pipeline)) return false;
    if (pipeline->MaterialHandle) _pending.MaterialChanges.emplace_back(ReleaseMaterial{pipeline->MaterialHandle});
    if (pipeline->WorldSourceMaterial) _pending.MaterialChanges.emplace_back(ReleaseMaterial{pipeline->WorldSourceMaterial});
    if (pipeline->WorldSource) _pending.RetiredPipelines.push_back(std::move(pipeline->WorldSource));
    _pending.RetiredPipelines.push_back(std::move(pipeline->Impl));
    delete _pipelines.Remove(pipeline);
    return true;
}

bool FrontendResourceRegistry::CreateBuffer(const rn_buffer_desc& desc, rn_buffer_result& out) {
    auto& device = _renderer.Runtime().GetDevice();
    if (!BufferPool::Valid(desc, device.GetCapabilities().Limits.MaxBufferSize)) return false;
    _progress.SampleProgress();
    if (!_progress.Open()) return false;
    const auto usage = desc.usage & ~RN_BUFFER_CLIENT_STORAGE;
    auto buffer = _renderer.Buffers().Take(usage, desc.size, _progress.Completed());
    if (!buffer) buffer = BufferPool::Allocate(device, usage, desc.size);
    if (!buffer) {
        _progress.SettleDeviceLoss();
        return false;
    }
    if (IsReadbackBuffer(*buffer)) {
        buffer->ReadbackHost = radray::IntrusivePtr<HostReadStorage>(new HostReadStorage(desc.size));
        buffer->Mapped = buffer->ReadbackHost->Bytes.data();
    } else if ((usage & RN_BUFFER_MAP_WRITE) && !(usage & (RN_BUFFER_COPY_DST | RN_BUFFER_FENCE_ROTATED))) {
        buffer->ShadowHost.resize(desc.size);
        buffer->Mapped = buffer->ShadowHost.data();
    } else {
        buffer->Mapped = IsHostVisibleBuffer(*buffer) ? buffer->Gpu->GetMappedData().Get() : nullptr;
    }
    if (desc.initial) {
        if (buffer->Mapped) std::memcpy(buffer->Mapped, desc.initial, desc.size);
        if (IsHostVisibleBuffer(*buffer) && !buffer->Gpu->FlushMappedRange({0, desc.size})) {
            _progress.SettleDeviceLoss();
            return false;
        }
        if (buffer->Gpu && !IsHostVisibleBuffer(*buffer)) {
            auto* bytes = static_cast<const radray::byte*>(desc.initial);
            _pending.BufferUploads.push_back({buffer->Gpu, {bytes, bytes + desc.size}});
        }
    }
    out.mapped = buffer->Mapped;
    out.buffer = _buffers.Insert(_owner, std::move(buffer));
    return true;
}

bool FrontendResourceRegistry::RemoveBuffer(rn_buffer* buffer) {
    if (!ResolveHandle(_owner, buffer)) return false;
    if (buffer->ReadbackHost) buffer->ReadbackHost->Alive.store(false);
    _renderer.Buffers().Retire(radray::unique_ptr<rn_buffer>(_buffers.Remove(buffer)), _progress.Enqueued());
    return true;
}

void FrontendResourceRegistry::ApplyModelRemovals() {
    for (auto id : _pending.RemovedModelMeshes) _renderer.RemoveModelMesh(id);
    _pending.RemovedModelMeshes.clear();
}

}  // namespace raynium
