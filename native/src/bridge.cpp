#include <raynium/bridge.h>

#include <atomic>
#include <cstddef>
#include <cstring>
#include <shared_mutex>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>

#include <radray/logger.h>
#include <radray/file.h>
#include <radray/platform.h>
#include <raynium/platform/native_surface.h>
#include <radray/profiler.h>
#include <radray/runtime/gpu_device.h>
#include <radray/runtime/gpu_env.h>
#include <radray/scope_guard.h>
#include <radray/types.h>
#include <raynium/build_info.h>
#include <raynium/abi/device_info.h>
#include <raynium/abi/exception.h>
#include <raynium/shader/lazy_shader_compiler.h>
#include <raynium/shader/shader_pack_compiler.h>
#include <raynium/session/renderer.h>
#include <raynium/session/renderer_frontend.h>
#include <raynium/abi/runtime_handle.h>

#ifndef RADRAY_ENABLE_MIMALLOC
#error "Raynium requires mimalloc"
#endif
#ifdef RADRAY_PLATFORM_WINDOWS
#ifndef _DLL
#error "Raynium runtime requires the dynamic CRT"
#endif
#if defined(RADRAY_IS_DEBUG)
static_assert(_ITERATOR_DEBUG_LEVEL == 2, "Debug requires the /MDd Debug CRT and STL iterator checks");
#else
static_assert(_ITERATOR_DEBUG_LEVEL == 0, "Release requires the /MD release CRT");
#endif
#endif

static_assert(std::is_same_v<std::underlying_type_t<rn_status>, uint32_t>);
static_assert(std::is_same_v<std::underlying_type_t<rn_backend>, uint32_t>);
static_assert(std::is_same_v<std::underlying_type_t<rn_env_flags>, uint32_t>);

static_assert(sizeof(rn_world_state) == 352 && offsetof(rn_world_state, flags) == 204);
static_assert(sizeof(rn_abi_info) == 240);
static_assert(offsetof(rn_abi_info, build_id) == 16);
static_assert(offsetof(rn_abi_info, toolchain) == 176);
static_assert(sizeof(RAYNIUM_BUILD_ID) <= sizeof(rn_abi_info::build_id));
static_assert(sizeof(RAYNIUM_RADRAY_REVISION) <= sizeof(rn_abi_info::radray_commit));
static_assert(sizeof(RAYNIUM_CONFIGURATION) <= sizeof(rn_abi_info::configuration));
static_assert(sizeof(RAYNIUM_TOOLCHAIN) <= sizeof(rn_abi_info::toolchain));
static_assert(sizeof(rn_pipeline_desc) == 80 && offsetof(rn_pipeline_desc, material) == 40);
static_assert(sizeof(rn_env_desc) == 24 && alignof(rn_env_desc) == 8);
static_assert(offsetof(rn_env_desc, compiler_worker_path) == 16);
static_assert(sizeof(rn_shader_pack_compile_desc) == 48 && offsetof(rn_shader_pack_compile_desc, output_path) == 40);
static_assert(sizeof(rn_shader_source) == 24);
static_assert(sizeof(rn_shader_pack_bytes) == 16);
static_assert(sizeof(rn_runtime_desc) == 32);
static_assert(alignof(rn_runtime_desc) == 8);
static_assert(!std::is_default_constructible_v<radray::DeviceContext>);
static_assert(!std::is_default_constructible_v<radray::Environment>);
static_assert(sizeof(rn_surface_handle) == 24 && offsetof(rn_surface_handle, display) == 8 && offsetof(rn_surface_handle, window) == 16);
static_assert(sizeof(rn_surface_state) == 20 && sizeof(rn_pacing_result) == 16 && offsetof(rn_runtime_desc, compatible_surface) == 8);
static_assert(sizeof(rn_wait_result) == 40 && offsetof(rn_wait_result, completed_sequence) == 16 && offsetof(rn_wait_result, flags) == 32);
static_assert(sizeof(rn_batch_telemetry) == 240 && offsetof(rn_batch_telemetry, driver_render_queue_ns) == 224 && offsetof(rn_batch_telemetry, host_present_start_ns) == 216 && offsetof(rn_frame_metrics, slot_index) == 80 && offsetof(rn_frame_metrics, dynamic_capacity) == 152);
static_assert(offsetof(rn_batch_telemetry, flags) == 8 && offsetof(rn_batch_telemetry, reserved) == 12 &&
              offsetof(rn_batch_telemetry, gpu_ns) == 16 && offsetof(rn_batch_telemetry, wait_ns) == 24 && offsetof(rn_batch_telemetry, prepare_ns) == 32 &&
              offsetof(rn_batch_telemetry, rdg_ns) == 40 && offsetof(rn_batch_telemetry, present_ns) == 48 && offsetof(rn_batch_telemetry, metrics) == 56);
static_assert(sizeof(rn_device_info) == 600 && offsetof(rn_device_info, host_coherent_atom_size) == 592 && offsetof(rn_device_info, max_buffer_size) == 488 &&
              offsetof(rn_device_info, timestamp_period_ns) == 584 && offsetof(rn_device_info, name) == 40 && offsetof(rn_device_info, driver) == 360);
static_assert(sizeof(rn_texture_desc) == 32 && offsetof(rn_texture_desc, array_layers) == 20);
static_assert(sizeof(rn_texture_upload_desc) == 56 && offsetof(rn_texture_upload_desc, pixels) == 40 && offsetof(rn_texture_upload_desc, byte_size) == 48 && offsetof(rn_texture_upload_desc, texture) == 8);
static_assert(sizeof(rn_renderer_desc) == 24 && offsetof(rn_renderer_desc, shader_pack) == 8 && offsetof(rn_renderer_desc, shader_pack_size) == 16);
static_assert(sizeof(rn_terrain_mesh_layout) == 72 && alignof(rn_terrain_mesh_layout) == 8);
static_assert(offsetof(rn_terrain_mesh_layout, flags) == 28 && offsetof(rn_terrain_mesh_layout, minimum) == 32 &&
              offsetof(rn_terrain_mesh_layout, maximum) == 44 && offsetof(rn_terrain_mesh_layout, original_quad_groups) == 56 &&
              offsetof(rn_terrain_mesh_layout, original_quad_groups_bytes) == 64 && offsetof(rn_terrain_mesh_layout, reserved) == 68);
static_assert(sizeof(rn_index_update) == 24);
static_assert(sizeof(rn_mesh_update) == 32);
static_assert(offsetof(rn_mesh_update, vertex_count) == 16 && offsetof(rn_mesh_update, layer) == 20 && offsetof(rn_mesh_update, layout) == 24);
static_assert(sizeof(rn_visible_item) == 24);
static_assert(offsetof(rn_visible_item, mesh) == 0 && offsetof(rn_visible_item, element_mask) == 8);
static_assert(offsetof(rn_visible_item, sort_key) == 12 && offsetof(rn_visible_item, first_instance) == 16 && offsetof(rn_visible_item, instance_count) == 20);
static_assert(sizeof(rn_terrain_view_desc) == 328 && sizeof(rn_texture_sampling) == 16);
static_assert(offsetof(rn_terrain_view_desc, projection) == 84);
static_assert(offsetof(rn_terrain_view_desc, indices) == 24);
static_assert(offsetof(rn_terrain_view_desc, index_count) == 64);
static_assert(offsetof(rn_terrain_view_desc, camera_block) == 212);
static_assert(offsetof(rn_terrain_view_desc, fog_distances) == 252);
static_assert(offsetof(rn_terrain_view_desc, visible_version) == 272);
static_assert(offsetof(rn_terrain_view_desc, origins_version) == 280);
static_assert(offsetof(rn_terrain_view_desc, instances_version) == 288);
static_assert(offsetof(rn_terrain_view_desc, instance_slots) == 296 && offsetof(rn_terrain_view_desc, instance_capacity) == 304 &&
              offsetof(rn_terrain_view_desc, instance_base_version) == 312 &&
              offsetof(rn_terrain_view_desc, fade_now_ms) == 320 && offsetof(rn_terrain_view_desc, fade_duration_ms) == 324);
static_assert(sizeof(rn_instance) == 16 && offsetof(rn_instance, fade_start_ms) == 12);
static_assert(!std::is_default_constructible_v<raynium::Renderer>);

struct rn_renderer {
    rn_runtime* Owner{};
    radray::unique_ptr<raynium::Renderer> Renderer;
    radray::unique_ptr<raynium::RendererFrontend> Frames;
    bool Wireframe{};
};

namespace {
// Process-wide C ABI singleton state guarded by rn_init_env / rn_shutdown_env.
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables,fuchsia-statically-constructed-objects)
std::atomic_flag claimed = ATOMIC_FLAG_INIT;
thread_local raynium::RenderChannel* frontend = nullptr;
radray::unique_ptr<radray::Environment> environment;
std::shared_mutex compilerLifetime;
radray::unique_ptr<raynium::LazyShaderCompiler> shaderCompiler;
rn_runtime* activeRuntime = nullptr;
// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables,fuchsia-statically-constructed-objects)

template <class Action>
rn_status Invoke(std::string_view operation, Action&& action) noexcept {
    try {
        return action() ? RN_STATUS_OK : RN_STATUS_FAILED;
    } catch (...) {
        raynium::AbortUnexpectedException(operation);
    }
}

bool Owner(rn_renderer* renderer) {
    if (!environment || !activeRuntime || !renderer || activeRuntime->Renderer != renderer) {
        RADRAY_ERR_LOG("Invalid renderer owner or thread");
        return false;
    }
    return true;
}

template <class Action>
rn_status Barrier(std::string_view operation, Action&& action) noexcept {
    return Invoke(operation, [&] {
        if (!frontend) {
            RADRAY_ERR_LOG("{}: no render session on calling thread", operation);
            return false;
        }
        return frontend->Barrier(std::forward<Action>(action));
    });
}

bool FrontOwner(rn_renderer* renderer) {
    return frontend && activeRuntime && renderer && activeRuntime->Renderer == renderer;
}

}  // namespace

uint32_t rn_get_abi_version(void) noexcept {
    return RN_ABI_VERSION;
}

rn_status rn_query_abi(rn_abi_info* info, uint32_t capacity) noexcept {
    return Invoke("rn_query_abi", [&] {
        if (!info) {
            RADRAY_ERR_LOG("rn_query_abi: info is null");
            return false;
        }
        if (capacity < sizeof(rn_abi_info)) {
            RADRAY_ERR_LOG("rn_query_abi: info capacity {} must be at least 240 bytes", capacity);
            return false;
        }
        *info = {};
        info->struct_size = sizeof(rn_abi_info);
        info->abi_version = rn_get_abi_version();
        info->pointer_size = sizeof(void*);
        info->flags = 4u | (RAYNIUM_STATIC_CRT << 1) | RAYNIUM_RADRAY_DIRTY;
        std::memcpy(info->build_id, RAYNIUM_BUILD_ID, sizeof(RAYNIUM_BUILD_ID));
        std::memcpy(info->radray_commit, RAYNIUM_RADRAY_REVISION, sizeof(RAYNIUM_RADRAY_REVISION));
        std::memcpy(info->configuration, RAYNIUM_CONFIGURATION, sizeof(RAYNIUM_CONFIGURATION));
        std::memcpy(info->platform, RAYNIUM_PLATFORM, sizeof(RAYNIUM_PLATFORM));
        std::memcpy(info->toolchain, RAYNIUM_TOOLCHAIN, sizeof(RAYNIUM_TOOLCHAIN));
        return true;
    });
}

rn_status rn_init_env(const rn_env_desc* desc) noexcept {
    return Invoke("rn_init_env", [&] {
        if (!desc || desc->struct_size != sizeof(rn_env_desc)) {
            RADRAY_ERR_LOG("Invalid rn_env_desc; expected {} bytes", sizeof(rn_env_desc));
            return false;
        }
        if (desc->flags & ~static_cast<uint32_t>(RN_ENV_VALIDATION | RN_ENV_SINGLE_THREAD)) {
            RADRAY_ERR_LOG("Invalid environment flags: {}", static_cast<uint32_t>(desc->flags));
            return false;
        }
        radray::gpu::GpuBackend backend;
        switch (desc->backend) {
#ifdef RADRAY_ENABLE_D3D12
            case RN_BACKEND_D3D12: backend = radray::gpu::GpuBackend::D3D12; break;
#endif
#ifdef RADRAY_ENABLE_VULKAN
            case RN_BACKEND_VULKAN: backend = radray::gpu::GpuBackend::Vulkan; break;
#endif
            default:
                RADRAY_ERR_LOG("Unsupported RHI backend {} in this build", static_cast<uint32_t>(desc->backend));
                return false;
        }
        if (claimed.test_and_set()) {
            RADRAY_ERR_LOG("Native environment is already initialized");
            return false;
        }
        auto releaseClaim = radray::MakeScopeGuard([]() noexcept {
            if (!frontend) claimed.clear();
        });
        auto stopFailedProfiler = radray::MakeScopeGuard([]() noexcept {
            if (!frontend) radray::ShutdownProfiler();
        });
        auto compiler = raynium::LazyShaderCompiler::Create(desc->compiler_worker_path ? desc->compiler_worker_path : "");
        if (!compiler) return false;
        auto session = raynium::RenderChannel::Create((desc->flags & RN_ENV_SINGLE_THREAD) != 0);
        if (!session) return false;
        const bool started = session->Barrier([&] {
            radray::StartupProfiler();
            RADRAY_PROFILE_THREAD("Raynium Render");
            RADRAY_PROFILE_SCOPE_N("Raynium.Environment.Create");
            environment = radray::Environment::Create(backend, (desc->flags & RN_ENV_VALIDATION) != 0, "Raynium").Release();
            return static_cast<bool>(environment);
        });
        if (started) {
            std::unique_lock lock(compilerLifetime);
            shaderCompiler = std::move(compiler);
            frontend = session.release();
        }
        return started;
    });
}

rn_status rn_compile_shader_pack(const rn_shader_pack_compile_desc* desc) noexcept {
    return Invoke("rn_compile_shader_pack", [&] {
        if (!desc || desc->struct_size != sizeof(*desc) || desc->reserved || !desc->descriptor_json ||
            !desc->source_count || !desc->sources || (desc->include_count && !desc->include_dirs) || !desc->output_path) {
            RADRAY_ERR_LOG("Invalid shader pack compilation descriptor");
            return false;
        }
        std::shared_lock lock(compilerLifetime);
        if (!shaderCompiler) {
            RADRAY_ERR_LOG("Cannot compile a shader pack without an active environment");
            return false;
        }
        auto outputName = radray::Utf8ToPath(desc->output_path);
        if (!outputName || !outputName->is_absolute()) {
            RADRAY_ERR_LOG("Shader pack output path must be absolute UTF-8");
            return false;
        }
        radray::vector<raynium::ShaderSourceInput> sources;
        radray::set<std::string_view> names;
        for (const auto& src : std::span{desc->sources, desc->source_count}) {
            if (!src.logical_name || !radray::shader::IsLogicalSourceName(src.logical_name) || !names.insert(src.logical_name).second ||
                !src.data || !src.size || src.size > raynium::kShaderPackMaxSize) {
                RADRAY_ERR_LOG("Invalid HLSL source input");
                return false;
            }
            sources.push_back({src.logical_name, std::as_bytes(std::span{src.data, size_t(src.size)})});
        }
        radray::vector<std::filesystem::path> includes;
        for (auto dir : std::span{desc->include_dirs, desc->include_count}) {
            auto path = dir ? radray::Utf8ToPath(dir) : std::nullopt;
            if (!path || !path->is_absolute()) {
                RADRAY_ERR_LOG("Shader include path must be absolute UTF-8");
                return false;
            }
            includes.push_back(std::move(*path));
        }
        const std::string_view descriptor{desc->descriptor_json};
        radray::vector<radray::byte> bytes;
        const auto* client = shaderCompiler->Get();
        if (!client) {
            RADRAY_ERR_LOG("Staged shader compiler worker is unavailable");
            return false;
        }
        if (!raynium::CompileShaderPack(*client, {{&descriptor, 1}, sources, includes, {}}, bytes)) return false;
        if (!radray::WriteBinaryFile(*outputName, bytes)) {
            RADRAY_ERR_LOG("Cannot write compiled shader pack");
            return false;
        }
        return true;
    });
}

rn_status rn_destroy_env(void) noexcept {
    return Invoke("rn_destroy_env", [&] {
        if (!frontend) {
            if (!claimed.test()) return true;
            RADRAY_ERR_LOG("Native environment belongs to another thread");
            return false;
        }
        if (activeRuntime) {
            RADRAY_ERR_LOG("Destroy the active runtime before destroying the environment");
            return false;
        }
        radray::unique_ptr<raynium::RenderChannel> session(std::exchange(frontend, nullptr));
        {
            std::unique_lock lock(compilerLifetime);
            shaderCompiler.reset();
        }
        session->Barrier([] {
            RADRAY_PROFILE_SCOPE_N("Raynium.Environment.Destroy");
            environment.reset();
            return true;
        });
        session.reset();
        radray::ShutdownProfiler();
        claimed.clear();
        return true;
    });
}

rn_status rn_create_runtime(const rn_runtime_desc* desc, rn_runtime** out_runtime) noexcept {
    if (out_runtime) *out_runtime = nullptr;
    return Barrier("rn_create_runtime", [&] {
        if (!desc) {
            RADRAY_ERR_LOG("rn_create_runtime: desc is null");
            return false;
        }
        if (!out_runtime) {
            RADRAY_ERR_LOG("rn_create_runtime: out_runtime is null");
            return false;
        }
        if (desc->struct_size != sizeof(rn_runtime_desc)) {
            RADRAY_ERR_LOG("Invalid rn_runtime_desc struct_size {}; expected 32 bytes", desc->struct_size);
            return false;
        }
        if (desc->reserved) {
            RADRAY_ERR_LOG("Invalid runtime reserved field: {}", desc->reserved);
            return false;
        }
        if (!environment) {
            RADRAY_ERR_LOG("Native environment is not initialized on this thread");
            return false;
        }
        if (activeRuntime) {
            RADRAY_ERR_LOG("Native environment already has an active runtime");
            return false;
        }
        RADRAY_PROFILE_SCOPE_N("Raynium.Runtime.Create");
        auto surface = raynium::platform::ResolveNativeSurface(desc->compatible_surface);
        if (!surface) return false;
        auto runtime = radray::DeviceContext::Create(*environment, *surface).Release();
        if (!runtime) return false;
        auto& device = runtime->GetDevice();
        auto& queue = runtime->GetQueue();
        auto owned = radray::unique_ptr<rn_runtime>(new rn_runtime{{std::move(runtime), device, queue}});
        raynium::QueryDeviceInfo(owned->Runtime.Device, owned->Runtime.Queue, owned->Info);
        *out_runtime = owned.release();
        activeRuntime = *out_runtime;
        return true;
    });
}

rn_status rn_destroy_runtime(rn_runtime* runtime) noexcept {
    if (!runtime) return RN_STATUS_OK;
    return Barrier("rn_destroy_runtime", [&] {
        if (runtime != activeRuntime || !environment || runtime->Renderer) {
            RADRAY_ERR_LOG("Cannot destroy runtime: wrong owner/thread or live renderer");
            return false;
        }
        RADRAY_PROFILE_SCOPE_N("Raynium.Runtime.Destroy");
        delete runtime;
        activeRuntime = nullptr;
        return true;
    });
}

rn_status rn_create_renderer(rn_runtime* runtime, const rn_renderer_desc* desc, rn_renderer** output) noexcept {
    if (output) *output = nullptr;
    auto* session = frontend;
    return Barrier("rn_create_renderer", [&] {
        if (!runtime || runtime != activeRuntime || !environment || runtime->Renderer ||
            !desc || desc->struct_size != sizeof(*desc) || !desc->shader_pack || !desc->shader_pack_size ||
            desc->shader_pack_size > raynium::kShaderPackMaxSize || !output) {
            RADRAY_ERR_LOG("Invalid renderer descriptor or owner/shader pack");
            return false;
        }
        if (desc->flags > RN_RENDERER_INDIRECT) {
            RADRAY_ERR_LOG("Unknown or mutually exclusive terrain submission flags: {}", desc->flags);
            return false;
        }
        auto owned = radray::unique_ptr<rn_renderer>(new rn_renderer{runtime, {}, {}, false});
        const std::span shaders{static_cast<const radray::byte*>(desc->shader_pack), size_t(desc->shader_pack_size)};
        auto defaults = radray::make_shared<raynium::SrpPackSource>();
        if (!raynium::ReadSrpShaderPack(shaders, defaults->Pack)) return false;
        defaults->Digest = raynium::PackDigest(shaders);
        if (!raynium::Renderer::Create(*runtime->Runtime.Context, defaults, desc->flags, owned->Renderer)) return false;
        owned->Frames = radray::make_unique<raynium::RendererFrontend>(owned.get(), *session, *owned->Renderer, defaults);
        const rn_shader_pack_bytes pack{desc->shader_pack, desc->shader_pack_size};
        if (!owned->Frames->Resources.ReplaceShaderPacks({&pack, 1})) return false;
        owned->Wireframe = owned->Renderer->SupportsWireframe();
        runtime->Renderer = owned.release();
        *output = runtime->Renderer;
        return true;
    });
}

rn_status rn_destroy_renderer(rn_renderer* renderer) noexcept {
    if (!renderer) return RN_STATUS_OK;
    return Barrier("rn_destroy_renderer", [&] {
        if (!Owner(renderer)) return false;
        if (renderer->Renderer->HasSurface()) {
            RADRAY_ERR_LOG("Renderer still has live output resources");
            return false;
        }
        renderer->Renderer->Finish();
        renderer->Owner->Renderer = nullptr;
        delete renderer;
        return true;
    });
}

rn_status rn_query_device_info(rn_runtime* runtime, rn_device_info* info, uint32_t capacity) noexcept {
    return Invoke("rn_query_device_info", [&] {
        if (!frontend || !runtime || runtime != activeRuntime || !info || capacity < sizeof(*info)) {
            RADRAY_ERR_LOG("Invalid device info owner, thread or capacity: {}", capacity);
            return false;
        }
        auto value = runtime->Info;
        if (runtime->Renderer && runtime->Renderer->Wireframe) value.flags |= RN_DEVICE_WIREFRAME;
        *info = value;
        return true;
    });
}

rn_status rn_attach_surface(rn_renderer* renderer, const rn_surface_handle* desc) noexcept {
    return Barrier("rn_attach_surface", [&] {
        if (!Owner(renderer) || !renderer->Frames->Progress.Open() || !desc) return false;
        auto surface = raynium::platform::ResolveNativeSurface(*desc);
        return surface && surface->IsValid() && renderer->Renderer->AttachSurface(*surface);
    });
}

rn_status rn_detach_surface(rn_renderer* renderer) noexcept {
    return Barrier("rn_detach_surface", [&] {
        if (!Owner(renderer)) return false;
        renderer->Renderer->DetachSurface();
        return true;
    });
}

rn_status rn_replace_shader_packs(rn_renderer* renderer, const rn_shader_pack_bytes* packs, uint32_t count) noexcept {
    return Invoke("rn_replace_shader_packs", [&] {
        return FrontOwner(renderer) && (!count || packs) && renderer->Frames->Resources.ReplaceShaderPacks({packs, count});
    });
}

rn_status rn_set_active_world_renderer(rn_renderer* renderer, const char* id) noexcept {
    return Barrier("rn_set_active_world_renderer", [&] {
        if (!Owner(renderer) || !id || !renderer->Frames->Progress.Open()) return false;
        if (renderer->Renderer->SetActiveWorldRenderer(id)) return true;
        RADRAY_ERR_LOG("Unknown built-in world renderer {}", id);
        return false;
    });
}

rn_status rn_register_material(rn_renderer* renderer, const char* shader, uint64_t* handle) noexcept {
    if (handle) *handle = 0;
    return Invoke("rn_register_material", [&] {
        return FrontOwner(renderer) && shader && handle && renderer->Frames->Resources.RegisterMaterial(shader, *handle);
    });
}

rn_status rn_destroy_material(rn_renderer* renderer, uint64_t handle) noexcept {
    return Invoke("rn_destroy_material", [&] {
        return FrontOwner(renderer) && renderer->Frames->Resources.RemoveMaterial(handle);
    });
}

rn_status rn_create_texture(rn_renderer* renderer, const rn_texture_desc* desc, rn_texture** out) noexcept {
    if (out) *out = nullptr;
    return Invoke("rn_create_texture", [&] {
        return FrontOwner(renderer) && desc && out && renderer->Frames->Resources.CreateTexture(*desc, *out);
    });
}

rn_status rn_upload_texture(rn_renderer* renderer, const rn_texture_upload_desc* desc) noexcept {
    return Invoke("rn_upload_texture", [&] {
        return FrontOwner(renderer) && desc && renderer->Frames->Resources.UploadTexture(*desc);
    });
}

rn_status rn_destroy_texture(rn_renderer* renderer, rn_texture* id) noexcept {
    return Invoke("rn_destroy_texture", [&] {
        return FrontOwner(renderer) && renderer->Frames->Resources.RemoveTexture(id);
    });
}

rn_status rn_upsert_model_mesh(
    rn_renderer* renderer,
    int32_t mesh_id,
    const void* vertex_data,
    uint32_t vertex_bytes,
    uint32_t vertex_count,
    uint32_t index_count,
    uint32_t* out_page_id) noexcept {
    using Registry = raynium::StaticGeometryRegistry;
    if (!FrontOwner(renderer) || !out_page_id || !vertex_data || mesh_id < Registry::kFirstUserId || !vertex_count ||
        vertex_count % 4 || vertex_count > Registry::kMaxModelVertices ||
        vertex_bytes != uint64_t(vertex_count) * Registry::kModelVertexStride ||
        index_count != (vertex_count / 4) * 6) {
        RADRAY_ERR_LOG("Invalid rigid model mesh upsert: id={} bytes={} vertices={} indices={}", mesh_id, vertex_bytes, vertex_count, index_count);
        return RN_STATUS_FAILED;
    }
    return Barrier("rn_upsert_model_mesh", [&] {
        if (!renderer->Frames->Progress.Open()) return false;
        renderer->Frames->Resources.ApplyModelRemovals();
        if (renderer->Renderer->UpsertModelMesh(mesh_id, {static_cast<const radray::byte*>(vertex_data), vertex_bytes}, vertex_count, index_count, *out_page_id)) {
            return true;
        }
        if (renderer->Renderer->IsTerminal()) renderer->Frames->Progress.DeviceFailure();
        return false;
    });
}

rn_status rn_remove_model_mesh(rn_renderer* renderer, int32_t mesh_id) noexcept {
    return Invoke("rn_remove_model_mesh", [&] {
        if (!FrontOwner(renderer) || mesh_id < 16) return false;
        renderer->Frames->Resources.RemoveModelMesh(mesh_id);
        return true;
    });
}

rn_status rn_create_query_pool(rn_renderer* renderer, uint32_t count, rn_query_pool** id) noexcept {
    if (id) *id = nullptr;
    return Invoke("rn_create_query_pool", [&] {
        return FrontOwner(renderer) && id && renderer->Frames->Resources.CreateQueryPool(count, *id);
    });
}

rn_status rn_destroy_query_pool(rn_renderer* renderer, rn_query_pool* id) noexcept {
    return Invoke("rn_destroy_query_pool", [&] {
        return FrontOwner(renderer) && renderer->Frames->Resources.RemoveQueryPool(id);
    });
}

rn_status rn_sync_query_pool(
    rn_renderer* renderer,
    rn_query_pool* id,
    uint32_t first,
    uint32_t count,
    rn_query_sample* samples,
    rn_wait_result* result) noexcept {
    return Invoke("rn_sync_query_pool", [&] {
        if (!result) return false;
        *result = {};
        return FrontOwner(renderer) && (!count || samples) && renderer->Frames->Progress.Query(id, first, {samples, count}, *result);
    });
}

rn_status rn_register_pipeline(rn_renderer* renderer, const rn_pipeline_desc* desc, rn_pipeline** id) noexcept {
    if (id) *id = nullptr;
    return Invoke("rn_register_pipeline", [&] {
        return FrontOwner(renderer) && desc && id && renderer->Frames->Resources.RegisterPipeline(*desc, *id);
    });
}

rn_status rn_destroy_pipeline(rn_renderer* renderer, rn_pipeline* id) noexcept {
    return Invoke("rn_destroy_pipeline", [&] {
        return FrontOwner(renderer) && renderer->Frames->Resources.RemovePipeline(id);
    });
}

rn_status rn_create_buffer(rn_renderer* renderer, const rn_buffer_desc* desc, rn_buffer_result* result) noexcept {
    return Invoke("rn_create_buffer", [&] {
        if (!FrontOwner(renderer) || !desc || !result) return false;
        *result = {};
        return renderer->Frames->Resources.CreateBuffer(*desc, *result);
    });
}

rn_status rn_destroy_buffer(rn_renderer* renderer, rn_buffer* id) noexcept {
    return Invoke("rn_destroy_buffer", [&] {
        return FrontOwner(renderer) && renderer->Frames->Resources.RemoveBuffer(id);
    });
}

static_assert(sizeof(rn_buffer_desc) == 24 && sizeof(rn_buffer_result) == 16 && sizeof(rn_mapped_range) == 24);
static_assert(sizeof(rn_world_binding) == 48 && sizeof(rn_world_bindings) == 24 &&
              sizeof(rn_world_dynamic_draw) == 72 && sizeof(rn_world_instance_batch) == 88 &&
              sizeof(rn_ordered_world_item) == 16 && sizeof(rn_world_terrain) == 280 &&
              sizeof(rn_world_helper_pass) == 32 && sizeof(rn_world_frame_desc) == 448 &&
              offsetof(rn_world_frame_desc, helpers) == 200 && offsetof(rn_world_frame_desc, view) == 392);
static_assert(sizeof(rn_batch_desc) == 160 && offsetof(rn_batch_desc, latency_frame_id) == 152 && offsetof(rn_batch_desc, host_submit_ns) == 144 && sizeof(rn_submit_result) == 48 && offsetof(rn_submit_result, progress) == 8);
static_assert(offsetof(rn_batch_desc, instance_uploads) == 64 && offsetof(rn_batch_desc, dirty_ranges) == 80 && offsetof(rn_batch_desc, views) == 96);

rn_status rn_submit_frame(rn_renderer* renderer, const rn_batch_desc* batch, rn_submit_result* result) noexcept {
    return Invoke("rn_submit_frame", [&] {
        if (!result) return false;
        *result = {};
        if (!FrontOwner(renderer)) return false;
        if (!batch || batch->struct_size != sizeof(*batch)) {
            renderer->Frames->Progress.Snapshot(result->progress);
            return false;
        }
        return renderer->Frames->Submit(*batch, *result);
    });
}

rn_status rn_flush_renderer(rn_renderer* renderer, rn_wait_result* result) noexcept {
    return Invoke("rn_flush_renderer", [&] {
        return result && FrontOwner(renderer) && renderer->Frames->Progress.Flush(*result);
    });
}

rn_status rn_drain_telemetry(rn_renderer* renderer, rn_batch_telemetry* reports, uint32_t capacity, uint32_t* count) noexcept {
    return Invoke("rn_drain_telemetry", [&] {
        if (!count || (capacity && !reports) || !FrontOwner(renderer)) return false;
        *count = renderer->Frames->Progress.Drain({reports, capacity});
        return true;
    });
}

rn_status rn_wait_submit(rn_renderer* renderer, uint64_t sequence, int64_t timeout_ns, rn_wait_result* result) noexcept {
    return Invoke("rn_wait_submit", [&] {
        if (!result) {
            RADRAY_ERR_LOG("Missing submission wait result");
            return false;
        }
        *result = {};
        return FrontOwner(renderer) && renderer->Frames->Progress.Wait(sequence, timeout_ns, *result);
    });
}

rn_status rn_wait_pacing(rn_renderer* renderer, const rn_surface_state* state, uint64_t timeout_ns, rn_pacing_result* result) noexcept {
    return Invoke("rn_wait_pacing", [&] {
        if (!result) {
            RADRAY_ERR_LOG("Missing presentation pacing result");
            return false;
        }
        *result = {};
        if (!FrontOwner(renderer) || !state || !raynium::ValidSurfaceState(*state)) {
            RADRAY_ERR_LOG("Invalid renderer or surface state for presentation pacing");
            return false;
        }
        return renderer->Frames->Progress.WaitPacing(*state, timeout_ns, *result);
    });
}

rn_status rn_mark_latency(rn_renderer* renderer, uint64_t frame_id, rn_latency_marker marker) noexcept {
    return Invoke("rn_mark_latency", [&] {
        if (!FrontOwner(renderer) || !frame_id || marker > RN_LATENCY_TRIGGER_FLASH) {
            RADRAY_ERR_LOG("Invalid latency marker {} for renderer frame {}", static_cast<uint32_t>(marker), frame_id);
            return false;
        }
        renderer->Frames->Progress.MarkLatency(frame_id, static_cast<radray::gpu::LatencyMarker>(marker));
        return true;
    });
}
