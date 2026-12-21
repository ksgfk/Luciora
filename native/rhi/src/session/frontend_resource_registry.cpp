#include <luciora/session/frontend_resource_registry.h>

#include <algorithm>
#include <cstring>
#include <utility>

#include <radray/hash.h>
#include <radray/logger.h>
#include <radray/profiler.h>
#include <luciora/tape/output_pass.h>

namespace luciora {
namespace {
uint64_t NextMaterialHandle() {
    static std::atomic<uint64_t> nextHandle{1};
    const uint64_t id = nextHandle.fetch_add(1, std::memory_order_relaxed);
    if (!id) RADRAY_ABORT("Material handle space exhausted");
    return id;
}
}  // namespace

FrontendResourceRegistry::FrontendResourceRegistry(luciora_gpu_renderer* owner, Renderer& renderer, SubmissionTracker& progress, const radray::shared_ptr<SrpPackSource>& defaults)
    : _owner(owner), _renderer(renderer), _progress(progress), _defaults(defaults) {
    if (defaults) _packSources.push_back(defaults);
}

PendingResourceOps& FrontendResourceRegistry::Pending() noexcept { return _pending; }

radray::shared_ptr<SrpPackSource> FrontendResourceRegistry::DecodePack(const luciora_gpu_shader_pack_bytes& blob, bool registration) {
    if (!blob.data || !blob.size || blob.size > kShaderPackMaxSize) return {};
    const std::span bytes{static_cast<const radray::byte*>(blob.data), size_t(blob.size)};
    // One resource pack can register hundreds of variants before publication.
    // Compare owned bytes, never borrowed addresses or a caller-provided CRC.
    auto& recent = _registrationPack;
    if (auto source = recent.Source.lock(); source && recent.Bytes.size() == bytes.size() &&
                                            std::memcmp(recent.Bytes.data(), bytes.data(), bytes.size()) == 0)
        return source;

    std::erase_if(_packSources, [](const auto& source) { return source.expired(); });
    const auto digest = PackDigest(bytes);
    radray::shared_ptr<SrpPackSource> source;
    for (const auto& weak : _packSources) {
        if (auto candidate = weak.lock(); candidate && candidate->Digest == digest) {
            source = std::move(candidate);
            break;
        }
    }
    if (!source) {
        source = radray::make_shared<SrpPackSource>();
        if (!ReadSrpShaderPack(bytes, source->Pack)) return {};
        source->Digest = digest;
        _packSources.push_back(source);
    }
    if (registration && source != _defaults) {
        recent.Bytes.assign(bytes.begin(), bytes.end());
        recent.Source = source;
    }
    return source;
}

bool FrontendResourceRegistry::ReplaceShaderPacks(std::span<const luciora_gpu_shader_pack_bytes> blobs) {
    if (!_progress.Open()) return false;
    radray::vector<radray::shared_ptr<SrpPackSource>> packs;
    decltype(_shaderIds) ids;
    for (auto blob : blobs) {
        auto source = DecodePack(blob, false);
        if (!source) return false;
        packs.push_back(source);
        for (const auto& shader : source->Pack.Shaders) {
            if (shader.Id == "luciora:output") {
                for (const auto& pass : shader.Passes) {
                    if (pass.LightMode == "luciora:immediate" && pass.KeywordMask == 0 &&
                        !OutputPassResources::Accepts(source->Pack.Families[pass.Family])) {
                        RADRAY_ERR_LOG("Mounted luciora:output does not match the fullscreen output interface");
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
    _registrationPack = {};
    auto& changes = _pending.MaterialChanges;
    // This barrier orders pending registrations before the mount, even without a frame between them.
    auto& pipeline = _renderer.Pipeline();
    changes.emplace_back(MountShaderPacks{_shaderGeneration + 1, std::move(packs)});
    const bool mounted = pipeline.ShaderLibrary().Publish(changes, [&] {
        return true;
    });
    changes.clear();
    if (!mounted) return false;
    ++_shaderGeneration;
    _shaderIds.swap(ids);
    return true;
}

bool FrontendResourceRegistry::RegisterMaterial(std::string_view shader, uint64_t& handle) {
    if (!_progress.Open() || !_shaderIds.contains(shader)) {
        RADRAY_ERR_LOG("Cannot register unmounted material {}", shader);
        return false;
    }
    const uint64_t id = NextMaterialHandle();
    _pending.MaterialChanges.emplace_back(luciora::RegisterMaterial{id, _shaderGeneration, radray::string(shader)});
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

bool FrontendResourceRegistry::CreateQueryPool(uint32_t count, luciora_gpu_query_pool*& out) {
    auto& runtime = _renderer.Runtime();
    if (!_progress.Open() || !count || !runtime.GetDevice().GetCapabilities().Features.TimestampQueries ||
        !runtime.GetQueue().GetTimestampValidBits()) {
        return false;
    }
    auto pool = radray::make_unique<luciora_gpu_query_pool>();
    pool->Storage = radray::IntrusivePtr<QueryPoolStorage>(new QueryPoolStorage(count));
    out = _queries.Insert(_owner, std::move(pool));
    return true;
}

bool FrontendResourceRegistry::RemoveQueryPool(luciora_gpu_query_pool* pool) {
    if (!ResolveHandle(_owner, pool)) return false;
    delete _queries.Remove(pool);
    return true;
}

bool FrontendResourceRegistry::CreateTexture(const luciora_gpu_texture_desc& desc, luciora_gpu_texture*& out) {
    auto& device = _renderer.Runtime().GetDevice();
    if (!_progress.Open() || !ValidateTextureDesc(device.GetCapabilities(), desc)) return false;
    auto texture = radray::make_unique<luciora_gpu_texture>();
    texture->Desc = DescribeSceneTexture(desc);
    texture->Flags = desc.flags;

    texture->Texture = radray::GpuTexture::Create(device, texture->Desc).Release();
    if (!texture->Texture) {
        _progress.SettleDeviceLoss();
        return false;
    }
    out = _textures.Insert(_owner, std::move(texture));
    return true;
}

bool FrontendResourceRegistry::RemoveTexture(luciora_gpu_texture* texture) {
    if (!ResolveHandle(_owner, texture)) return false;
    delete _textures.Remove(texture);
    return true;
}

bool FrontendResourceRegistry::UploadTexture(const luciora_gpu_texture_upload_desc& desc) {
    if (!_progress.Open() || !ResolveHandle(_owner, desc.texture)) return false;
    PendingTextureUpload upload;
    if (!PrepareTextureUpload(*desc.texture, desc, upload)) return false;
    _pending.TextureUploads.push_back(std::move(upload));
    return true;
}

bool FrontendResourceRegistry::CreatePassLayout(const luciora_gpu_pass_layout_desc& desc, luciora_gpu_pass_layout*& out) {
    if (!_progress.Open()) return false;
    auto layout = PassLayout::Create(_renderer.Runtime().GetDevice(), desc);
    if (!layout) {
        RADRAY_ERR_LOG("Invalid or unsupported tiled pass layout ({} attachments, {} stages)", desc.attachment_count, desc.stage_count);
        return false;
    }
    auto handle = radray::make_unique<luciora_gpu_pass_layout>();
    handle->Impl = std::move(layout);
    out = _layouts.Insert(_owner, std::move(handle));
    return true;
}

bool FrontendResourceRegistry::RemovePassLayout(luciora_gpu_pass_layout* layout) {
    if (!ResolveHandle(_owner, layout)) return false;
    delete _layouts.Remove(layout);
    return true;
}

bool FrontendResourceRegistry::RegisterPipeline(const luciora_gpu_pipeline_desc& desc, luciora_gpu_pipeline*& out) {
    if (!_progress.Open()) return false;
    auto& runtime = _renderer.Runtime();
    if (desc.struct_size != sizeof(desc)) return false;
    if (desc.pass_layout ? (!ResolveHandle(_owner, desc.pass_layout) || desc.subpass_index >= desc.pass_layout->Impl->Compatible()->GetDescription().Stages.size()) : desc.subpass_index != 0) {
        RADRAY_ERR_LOG("Pipeline subpass does not belong to its render pass layout");
        return false;
    }
    if (bool(desc.pixel_local_words) != bool(desc.pixel_local_word_count) || desc.pixel_local_word_count > kShaderPackMaxSize / sizeof(uint32_t) ||
        (desc.pixel_local_words && (!desc.pass_layout || desc.material))) {
        RADRAY_ERR_LOG("Invalid SPIR-V fragment descriptor for a tiled pipeline");
        return false;
    }
    auto material = desc;
    radray::shared_ptr<SrpPackSource> pack;
    uint64_t originalHandle;
    {
        originalHandle = material.material;
        if (originalHandle) {
            if (desc.shader_pack || desc.shader_pack_size || !_materialHandles.contains(originalHandle)) return false;
        } else {
            pack = !desc.shader_pack && !desc.shader_pack_size ? _defaults : DecodePack({desc.shader_pack, desc.shader_pack_size}, true);
            if (!pack || !desc.program || !material.light_mode || !material.variant) {
                RADRAY_ERR_LOG("Missing shader pack or pass name");
                return false;
            }
            const auto shader = std::ranges::find(pack->Pack.Shaders, std::string_view(desc.program), &SrpShaderRecord::Id);
            if (shader == pack->Pack.Shaders.end()) {
                RADRAY_ERR_LOG("Shader missing from pack");
                return false;
            }
            const auto pass = std::ranges::find_if(shader->Passes, [&](const auto& p) {
                return p.LightMode == material.light_mode && p.KeywordMask == material.keyword_mask;
            });
            if (pass == shader->Passes.end()) {
                RADRAY_ERR_LOG("Unknown pass or keyword mask");
                return false;
            }
            const auto& variants = pack->Pack.Families[pass->Family].Variants;
            const auto entry = std::ranges::find(variants, std::string_view(material.variant), &radray::shader::ShaderVariantInterfaceDesc::Name);
            if (entry == variants.end()) {
                RADRAY_ERR_LOG("Unknown variant");
                return false;
            }
            if (desc.pixel_local_words) {
                const auto* stage = pack->Pack.PixelLocalFragment(*pass, uint32_t(entry - variants.begin()));
                if (!stage) {
                    RADRAY_ERR_LOG("Shader pass has no paired pixel-local stage");
                    return false;
                }
                const auto size = size_t(desc.pixel_local_word_count) * sizeof(uint32_t);
                if (stage->ByteSize != size || radray::HashData128(desc.pixel_local_words, size) != stage->Digest) {
                    RADRAY_ERR_LOG("Pixel-local SPIR-V does not match the registered shader pass");
                    return false;
                }
                material.pixel_local_words = nullptr;
                material.pixel_local_word_count = 0;
            }
            material.shader_pack = nullptr;
            material.shader_pack_size = 0;
        }
        material.material = NextMaterialHandle();
    }
    auto impl = ImmediatePipeline::Create(runtime.GetDevice(), material, _renderer.Pipeline().ShaderLibrary());
    if (!impl) {
        RADRAY_ERR_LOG("Invalid RenderPearl pipeline {} variant {} with {} descriptor words",
                       desc.program, desc.variant, desc.word_count);
        _progress.SettleDeviceLoss();
        return false;
    }
    auto pipeline = radray::make_unique<luciora_gpu_pipeline>();
    if (pack) {
        _pending.MaterialChanges.emplace_back(RegisterPackMaterial{material.material, std::move(pack), desc.program});
        pipeline->MaterialHandle = material.material;
    } else if (originalHandle) {
        _pending.MaterialChanges.emplace_back(RetainMaterial{material.material, originalHandle});
        pipeline->MaterialHandle = material.material;
    }
    if (desc.pass_layout) _pending.Warmup.push_back(impl.get());
    pipeline->Impl = std::move(impl);
    out = _pipelines.Insert(_owner, std::move(pipeline));
    return true;
}

bool FrontendResourceRegistry::RemovePipeline(luciora_gpu_pipeline* pipeline) {
    if (!ResolveHandle(_owner, pipeline)) return false;
    if (pipeline->MaterialHandle) _pending.MaterialChanges.emplace_back(ReleaseMaterial{pipeline->MaterialHandle});
    _pending.RetiredPipelines.push_back(std::move(pipeline->Impl));
    delete _pipelines.Remove(pipeline);
    return true;
}

bool FrontendResourceRegistry::CreateBuffer(const luciora_gpu_buffer_desc& desc, luciora_gpu_buffer_result& out) {
    auto& device = _renderer.Runtime().GetDevice();
    if (!BufferPool::Valid(desc, device.GetCapabilities().Limits.MaxBufferSize)) return false;
    _progress.SampleProgress();
    if (!_progress.Open()) return false;
    const auto usage = desc.usage & ~LUCIORA_GPU_BUFFER_CLIENT_STORAGE;
    auto buffer = _renderer.Buffers().Take(usage, desc.size, _progress.Completed());
    if (!buffer) buffer = BufferPool::Allocate(device, usage, desc.size);
    if (!buffer) {
        _progress.SettleDeviceLoss();
        return false;
    }
    if (IsReadbackBuffer(*buffer)) {
        buffer->ReadbackHost = radray::IntrusivePtr<HostReadStorage>(new HostReadStorage(desc.size));
        buffer->Mapped = buffer->ReadbackHost->Bytes.data();
    } else if ((usage & LUCIORA_GPU_BUFFER_MAP_WRITE) && !(usage & (LUCIORA_GPU_BUFFER_COPY_DST | LUCIORA_GPU_BUFFER_FENCE_ROTATED))) {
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

bool FrontendResourceRegistry::RemoveBuffer(luciora_gpu_buffer* buffer) {
    if (!ResolveHandle(_owner, buffer)) return false;
    if (buffer->ReadbackHost) buffer->ReadbackHost->Alive.store(false);
    _renderer.Buffers().Retire(radray::unique_ptr<luciora_gpu_buffer>(_buffers.Remove(buffer)), _progress.Enqueued());
    return true;
}

void FrontendResourceRegistry::ApplyModelRemovals() {
    for (auto id : _pending.RemovedModelMeshes) _renderer.RemoveModelMesh(id);
    _pending.RemovedModelMeshes.clear();
}

}  // namespace luciora
