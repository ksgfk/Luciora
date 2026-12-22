#include <luciora/gpu.h>

#include <algorithm>
#include <mutex>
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
#include <luciora/platform.h>
#include <luciora/platform/native_surface.h>
#include <radray/profiler.h>
#include <radray/runtime/gpu_device.h>
#include <radray/runtime/gpu_env.h>
#include <radray/scope_guard.h>
#include <radray/types.h>
#include <luciora/build_info.h>
#include <luciora/abi/device_info.h>
#include <luciora/abi/exception.h>
#include <luciora/shader/lazy_shader_compiler.h>
#include <luciora/shader/shader_pack_compiler.h>
#include <luciora/session/renderer.h>
#include <luciora/session/renderer_frontend.h>

struct luciora_gpu_runtime {
    struct {
        radray::unique_ptr<radray::DeviceContext> Context;
        // Both references are borrowed from Context for its entire lifetime.
        radray::gpu::Device& Device;
        radray::gpu::CommandQueue& Queue;
    } Runtime;
    luciora_gpu_renderer* Renderer{};
    luciora_gpu_device_info Info{};
};

#ifndef RADRAY_ENABLE_MIMALLOC
#error "Luciora requires mimalloc"
#endif
#ifdef LUCIORA_PLATFORM_WINDOWS
#ifndef _DLL
#error "Luciora runtime requires the dynamic CRT"
#endif
#if defined(RADRAY_IS_DEBUG)
static_assert(_ITERATOR_DEBUG_LEVEL == 2, "Debug requires the /MDd Debug CRT and STL iterator checks");
#else
static_assert(_ITERATOR_DEBUG_LEVEL == 0, "Release requires the /MD release CRT");
#endif
#endif

static_assert(std::is_same_v<std::underlying_type_t<luciora_status>, uint32_t>);
static_assert(std::is_same_v<std::underlying_type_t<luciora_gpu_backend>, uint32_t>);
static_assert(std::is_same_v<std::underlying_type_t<luciora_gpu_env_flags>, uint32_t>);

static_assert(sizeof(luciora_gpu_world_state) == 624 && offsetof(luciora_gpu_world_state, flags) == 204 && offsetof(luciora_gpu_world_state, flash) == 608);
static_assert(sizeof(luciora_gpu_water_wake) == 16 && offsetof(luciora_gpu_world_state, wakes) == 480);
static_assert(offsetof(luciora_gpu_world_state, climate) == 368 && offsetof(luciora_gpu_world_state, seconds) == 400);
static_assert(sizeof(luciora_gpu_world_light) == 32 && offsetof(luciora_gpu_world_light, tint) == 16 && offsetof(luciora_gpu_world_light, flags) == 24);
static_assert(sizeof(luciora_gpu_abi_info) == 248 && offsetof(luciora_gpu_abi_info, shader_toolchain) == 16);
static_assert(sizeof(luciora_gpu_shader_interface_query) == 136 && sizeof(luciora_gpu_shader_vertex_attr) == 24 && sizeof(luciora_gpu_shader_binding_info) == 32);
static_assert(offsetof(luciora_gpu_abi_info, build_id) == 24);
static_assert(offsetof(luciora_gpu_abi_info, toolchain) == 184);
static_assert(sizeof(LUCIORA_BUILD_ID) <= sizeof(luciora_gpu_abi_info::build_id));
static_assert(sizeof(LUCIORA_RADRAY_REVISION) <= sizeof(luciora_gpu_abi_info::radray_commit));
static_assert(sizeof(LUCIORA_CONFIGURATION) <= sizeof(luciora_gpu_abi_info::configuration));
static_assert(sizeof(LUCIORA_TOOLCHAIN) <= sizeof(luciora_gpu_abi_info::toolchain));
static_assert(sizeof(luciora_gpu_pipeline_desc) == 96 && offsetof(luciora_gpu_pipeline_desc, material) == 56 && offsetof(luciora_gpu_pipeline_desc, pass_layout) == 88);
static_assert(sizeof(luciora_gpu_env_desc) == 24 && alignof(luciora_gpu_env_desc) == 8);
static_assert(offsetof(luciora_gpu_env_desc, compiler_worker_path) == 16);
static_assert(sizeof(luciora_gpu_shader_pack_compile_desc) == 48 && offsetof(luciora_gpu_shader_pack_compile_desc, output_path) == 40);
static_assert(sizeof(luciora_gpu_shader_source) == 24);
static_assert(sizeof(luciora_gpu_shader_pack_bytes) == 16);
static_assert(sizeof(luciora_gpu_runtime_desc) == 32);
static_assert(alignof(luciora_gpu_runtime_desc) == 8);
static_assert(!std::is_default_constructible_v<radray::DeviceContext>);
static_assert(!std::is_default_constructible_v<radray::Environment>);
static_assert(sizeof(luciora_gpu_surface_handle) == 24 && offsetof(luciora_gpu_surface_handle, display) == 8 && offsetof(luciora_gpu_surface_handle, window) == 16);
static_assert(sizeof(luciora_gpu_hdr_config) == 16 && sizeof(luciora_gpu_display_status) == 28 && sizeof(luciora_gpu_surface_state) == 20 && sizeof(luciora_gpu_pacing_result) == 16 && offsetof(luciora_gpu_runtime_desc, compatible_surface) == 8);
static_assert(sizeof(luciora_gpu_wait_result) == 40 && offsetof(luciora_gpu_wait_result, completed_sequence) == 16 && offsetof(luciora_gpu_wait_result, flags) == 32);
static_assert(sizeof(luciora_gpu_pass_timing) == 48 && offsetof(luciora_gpu_pass_timing, name) == 8 && offsetof(luciora_gpu_batch_telemetry, passes) == 336);
static_assert(sizeof(luciora_gpu_batch_telemetry) == 4944 && offsetof(luciora_gpu_batch_telemetry, driver_render_queue_ns) == 320 && offsetof(luciora_gpu_batch_telemetry, host_present_start_ns) == 312 && offsetof(luciora_gpu_frame_metrics, slot_index) == 80 && offsetof(luciora_gpu_frame_metrics, dynamic_capacity) == 152);
static_assert(offsetof(luciora_gpu_batch_telemetry, metrics) + offsetof(luciora_gpu_frame_metrics, solid_indices) == 280);
static_assert(offsetof(luciora_gpu_batch_telemetry, flags) == 8 && offsetof(luciora_gpu_batch_telemetry, pass_count) == 12 &&
              offsetof(luciora_gpu_batch_telemetry, gpu_ns) == 16 && offsetof(luciora_gpu_batch_telemetry, wait_ns) == 24 && offsetof(luciora_gpu_batch_telemetry, prepare_ns) == 32 &&
              offsetof(luciora_gpu_batch_telemetry, rdg_ns) == 40 && offsetof(luciora_gpu_batch_telemetry, present_ns) == 48 && offsetof(luciora_gpu_batch_telemetry, metrics) == 56);
static_assert(sizeof(luciora_gpu_device_info) == 600 && offsetof(luciora_gpu_device_info, host_coherent_atom_size) == 592 && offsetof(luciora_gpu_device_info, max_buffer_size) == 488 &&
              offsetof(luciora_gpu_device_info, timestamp_period_ns) == 584 && offsetof(luciora_gpu_device_info, name) == 40 && offsetof(luciora_gpu_device_info, driver) == 360);
static_assert(sizeof(luciora_gpu_texture_desc) == 32 && offsetof(luciora_gpu_texture_desc, array_layers) == 20);
static_assert(sizeof(luciora_gpu_texture_upload_desc) == 56 && offsetof(luciora_gpu_texture_upload_desc, pixels) == 40 && offsetof(luciora_gpu_texture_upload_desc, byte_size) == 48 && offsetof(luciora_gpu_texture_upload_desc, texture) == 8);
static_assert(sizeof(luciora_gpu_renderer_desc) == 24 && offsetof(luciora_gpu_renderer_desc, shader_pack) == 8 && offsetof(luciora_gpu_renderer_desc, shader_pack_size) == 16);
static_assert(sizeof(luciora_gpu_terrain_mesh_layout) == 72 && alignof(luciora_gpu_terrain_mesh_layout) == 8);
static_assert(offsetof(luciora_gpu_terrain_mesh_layout, flags) == 28 && offsetof(luciora_gpu_terrain_mesh_layout, minimum) == 32 &&
              offsetof(luciora_gpu_terrain_mesh_layout, maximum) == 44 && offsetof(luciora_gpu_terrain_mesh_layout, original_quad_groups) == 56 &&
              offsetof(luciora_gpu_terrain_mesh_layout, original_quad_groups_bytes) == 64 && offsetof(luciora_gpu_terrain_mesh_layout, packed_bytes) == 68);
static_assert(sizeof(luciora_gpu_index_update) == 24);
static_assert(sizeof(luciora_gpu_mesh_update) == 32);
static_assert(offsetof(luciora_gpu_mesh_update, vertex_count) == 16 && offsetof(luciora_gpu_mesh_update, layer) == 20 && offsetof(luciora_gpu_mesh_update, layout) == 24);
static_assert(sizeof(luciora_gpu_visible_item) == 24);
static_assert(offsetof(luciora_gpu_visible_item, mesh) == 0 && offsetof(luciora_gpu_visible_item, element_mask) == 8);
static_assert(offsetof(luciora_gpu_visible_item, sort_key) == 12 && offsetof(luciora_gpu_visible_item, first_instance) == 16 && offsetof(luciora_gpu_visible_item, instance_count) == 20);
static_assert(sizeof(luciora_gpu_terrain_view_desc) == 328 && sizeof(luciora_gpu_texture_sampling) == 16);
static_assert(offsetof(luciora_gpu_terrain_view_desc, projection) == 84);
static_assert(offsetof(luciora_gpu_terrain_view_desc, indices) == 24);
static_assert(offsetof(luciora_gpu_terrain_view_desc, index_count) == 64);
static_assert(offsetof(luciora_gpu_terrain_view_desc, camera_block) == 212);
static_assert(offsetof(luciora_gpu_terrain_view_desc, fog_distances) == 252);
static_assert(offsetof(luciora_gpu_terrain_view_desc, visible_version) == 272);
static_assert(offsetof(luciora_gpu_terrain_view_desc, origins_version) == 280);
static_assert(offsetof(luciora_gpu_terrain_view_desc, instances_version) == 288);
static_assert(offsetof(luciora_gpu_terrain_view_desc, instance_slots) == 296 && offsetof(luciora_gpu_terrain_view_desc, instance_capacity) == 304 &&
              offsetof(luciora_gpu_terrain_view_desc, instance_base_version) == 312 &&
              offsetof(luciora_gpu_terrain_view_desc, fade_now_ms) == 320 && offsetof(luciora_gpu_terrain_view_desc, fade_duration_ms) == 324);
static_assert(sizeof(luciora_gpu_instance) == 16 && offsetof(luciora_gpu_instance, fade_start_ms) == 12);
static_assert(!std::is_default_constructible_v<luciora::Renderer>);

struct luciora_gpu_renderer {
    luciora_gpu_runtime* Owner{};
    radray::unique_ptr<luciora::Renderer> Renderer;
    radray::unique_ptr<luciora::RendererFrontend> Frames;
    bool Wireframe{};
};

namespace {
// Process-wide C ABI singleton state guarded by luciora_gpu_init_env / luciora_gpu_shutdown_env.
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables,fuchsia-statically-constructed-objects)
std::atomic_flag claimed = ATOMIC_FLAG_INIT;
thread_local luciora::RenderChannel* frontend = nullptr;
radray::unique_ptr<radray::Environment> environment;
std::shared_mutex compilerLifetime;
radray::unique_ptr<luciora::LazyShaderCompiler> shaderCompiler;
std::mutex reflectionMutex;
radray::vector<radray::byte> reflectionBytes;
luciora::SrpShaderPack reflectionPack;
radray::vector<uint32_t> reflectionOffsets;
luciora_gpu_runtime* activeRuntime = nullptr;
// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables,fuchsia-statically-constructed-objects)

template <class Action>
luciora_status Invoke(std::string_view operation, Action&& action) noexcept {
    try {
        return action() ? LUCIORA_STATUS_OK : LUCIORA_STATUS_FAILED;
    } catch (...) {
        luciora::AbortUnexpectedException(operation);
    }
}

bool Owner(luciora_gpu_renderer* renderer) {
    if (!environment || !activeRuntime || !renderer || activeRuntime->Renderer != renderer) {
        RADRAY_ERR_LOG("Invalid renderer owner or thread");
        return false;
    }
    return true;
}

// A hot pack may serve hundreds of queries. Never key this cache by a borrowed FFM address.
bool ReflectPack(const void* data, uint64_t size) {
    if (!data || !size || size > luciora::kShaderPackMaxSize) {
        RADRAY_ERR_LOG("Missing or oversized shader pack");
        return false;
    }
    const std::span bytes(static_cast<const radray::byte*>(data), size);
    if (size == reflectionBytes.size() && std::memcmp(data, reflectionBytes.data(), size) == 0) return true;
    if (!luciora::ReadSrpShaderPack(bytes, reflectionPack, &reflectionOffsets)) return false;
    // Queries use offsets into the caller's pack. The decoded bytecode
    // would duplicate the immutable comparison buffer for every stage.
    decltype(reflectionPack.Bytecode){}.swap(reflectionPack.Bytecode);
    reflectionBytes.assign(bytes.begin(), bytes.end());
    return true;
}

template <class Action>
luciora_status Barrier(std::string_view operation, Action&& action) noexcept {
    return Invoke(operation, [&] {
        if (!frontend) {
            RADRAY_ERR_LOG("{}: no render session on calling thread", operation);
            return false;
        }
        return frontend->Barrier(std::forward<Action>(action));
    });
}

bool FrontOwner(luciora_gpu_renderer* renderer) {
    return frontend && activeRuntime && renderer && activeRuntime->Renderer == renderer;
}

}  // namespace

uint32_t luciora_gpu_get_abi_version(void) noexcept {
    return LUCIORA_GPU_ABI_VERSION;
}

luciora_status luciora_gpu_query_abi(luciora_gpu_abi_info* info, uint32_t capacity) noexcept {
    return Invoke("luciora_gpu_query_abi", [&] {
        if (!info) {
            RADRAY_ERR_LOG("luciora_gpu_query_abi: info is null");
            return false;
        }
        if (capacity < sizeof(luciora_gpu_abi_info)) {
            RADRAY_ERR_LOG("luciora_gpu_query_abi: info capacity {} must be at least 248 bytes", capacity);
            return false;
        }
        *info = {};
        info->struct_size = sizeof(luciora_gpu_abi_info);
        info->abi_version = luciora_gpu_get_abi_version();
        info->shader_toolchain = radray::shader::kShaderToolchainIdentity;
        info->pointer_size = sizeof(void*);
        info->flags = 4u | (LUCIORA_STATIC_CRT << 1) | LUCIORA_RADRAY_DIRTY;
        std::memcpy(info->build_id, LUCIORA_BUILD_ID, sizeof(LUCIORA_BUILD_ID));
        std::memcpy(info->radray_commit, LUCIORA_RADRAY_REVISION, sizeof(LUCIORA_RADRAY_REVISION));
        std::memcpy(info->configuration, LUCIORA_CONFIGURATION, sizeof(LUCIORA_CONFIGURATION));
        std::memcpy(info->platform, LUCIORA_PLATFORM, sizeof(LUCIORA_PLATFORM));
        std::memcpy(info->toolchain, LUCIORA_TOOLCHAIN, sizeof(LUCIORA_TOOLCHAIN));
        return true;
    });
}

luciora_status luciora_gpu_init_env(const luciora_gpu_env_desc* desc) noexcept {
    return Invoke("luciora_gpu_init_env", [&] {
        if (!desc || desc->struct_size != sizeof(luciora_gpu_env_desc)) {
            RADRAY_ERR_LOG("Invalid luciora_gpu_env_desc; expected {} bytes", sizeof(luciora_gpu_env_desc));
            return false;
        }
        if (desc->flags & ~static_cast<uint32_t>(LUCIORA_GPU_ENV_VALIDATION | LUCIORA_GPU_ENV_SINGLE_THREAD)) {
            RADRAY_ERR_LOG("Invalid environment flags: {}", static_cast<uint32_t>(desc->flags));
            return false;
        }
        radray::gpu::GpuBackend backend;
        switch (desc->backend) {
#ifdef RADRAY_ENABLE_D3D12
            case LUCIORA_GPU_BACKEND_D3D12: backend = radray::gpu::GpuBackend::D3D12; break;
#endif
#ifdef RADRAY_ENABLE_VULKAN
            case LUCIORA_GPU_BACKEND_VULKAN: backend = radray::gpu::GpuBackend::Vulkan; break;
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
        auto compiler = luciora::LazyShaderCompiler::Create(desc->compiler_worker_path ? desc->compiler_worker_path : "");
        if (!compiler) return false;
        auto session = luciora::RenderChannel::Create((desc->flags & LUCIORA_GPU_ENV_SINGLE_THREAD) != 0);
        if (!session) return false;
        const bool started = session->Barrier([&] {
            radray::StartupProfiler();
            RADRAY_PROFILE_THREAD("Luciora Render");
            RADRAY_PROFILE_SCOPE_N("Luciora.Environment.Create");
            environment = radray::Environment::Create(backend, (desc->flags & LUCIORA_GPU_ENV_VALIDATION) != 0, "Luciora").Release();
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

luciora_status luciora_gpu_inspect_shader_pack(const void* data, uint64_t size, char* ids, uint32_t capacity, uint32_t* bytes, uint32_t* count) noexcept {
    return Invoke("luciora_gpu_inspect_shader_pack", [&] {
        if (!bytes || !count || (capacity && !ids)) {
            RADRAY_ERR_LOG("Invalid shader ID output buffers");
            return false;
        }
        std::lock_guard lock(reflectionMutex);
        if (!ReflectPack(data, size)) return false;
        *count = uint32_t(reflectionPack.Shaders.size());
        *bytes = 0;
        for (const auto& shader : reflectionPack.Shaders) *bytes += uint32_t(shader.Id.size() + 1);
        if (!capacity) return true;
        if (capacity < *bytes) {
            RADRAY_ERR_LOG("Insufficient shader ID capacity");
            return false;
        }
        for (const auto& shader : reflectionPack.Shaders) {
            std::memcpy(ids, shader.Id.c_str(), shader.Id.size() + 1);
            ids += shader.Id.size() + 1;
        }
        return true;
    });
}

luciora_status luciora_gpu_query_shader_interface(luciora_gpu_shader_interface_query* q) noexcept {
    return Invoke("luciora_gpu_query_shader_interface", [&] {
        if (!q || q->struct_size != sizeof(*q) || !q->shader_id || !q->light_mode || !q->variant ||
            (q->backend != LUCIORA_GPU_BACKEND_D3D12 && q->backend != LUCIORA_GPU_BACKEND_VULKAN)) {
            RADRAY_ERR_LOG("Invalid shader interface query");
            return false;
        }
        std::lock_guard lock(reflectionMutex);
        if (!ReflectPack(q->pack_data, q->pack_size)) return false;
        q->flags = q->stage_mask = q->vertex_count = q->binding_count = q->push_count = q->name_bytes = 0;
        q->pixel_local_offset = q->pixel_local_word_count = 0;
        const bool dx = q->backend == LUCIORA_GPU_BACKEND_D3D12;
        for (const auto& shader : reflectionPack.Shaders) {
            if (shader.Id != q->shader_id) continue;
            const auto tag = shader.Tags.find("luciora:draw_bases");
            if (dx && tag != shader.Tags.end() && tag->second == "d3d12") q->flags = 2;
            for (const auto& pass : shader.Passes) {
                if (pass.LightMode != q->light_mode || pass.KeywordMask != q->keyword_mask) continue;
                const auto& family = reflectionPack.Families[pass.Family];
                for (const auto& variant : family.Variants) {
                    if (variant.Name != q->variant) continue;
                    const auto& lane = dx ? variant.DXIL : variant.SPIRV;
                    if (!lane) break;
                    const auto index = uint32_t(&variant - family.Variants.data());
                    if (const auto* stage = reflectionPack.PixelLocalFragment(pass, index)) {
                        const auto offset = reflectionOffsets[stage->Bytecode];
                        const auto size = stage->ByteSize;
                        if (offset % alignof(uint32_t) || size % sizeof(uint32_t)) {
                            RADRAY_ERR_LOG("Invalid pixel-local SPIR-V word range");
                            return false;
                        }
                        q->pixel_local_offset = offset;
                        q->pixel_local_word_count = uint32_t(size / sizeof(uint32_t));
                    }
                    q->stage_mask = lane->Stages.value();
                    q->vertex_count = uint32_t(lane->VertexInputs.size());
                    q->binding_count = uint32_t(lane->ActiveBindings.size());
                    q->push_count = uint32_t(lane->ActivePushConstants.size());
                    const auto& layout = family.SharedLayout;
                    radray::vector<const radray::shader::ShaderBindingDesc*> bindings;
                    for (const auto& v : lane->VertexInputs) q->name_bytes += uint32_t(v.Semantic.size() + 1);
                    for (const auto& ref : lane->ActiveBindings) {
                        for (const auto& group : layout.Groups) {
                            if (group.GroupSlot != ref.GroupSlot) continue;
                            for (const auto& b : group.Bindings) {
                                if (b.Binding.BindingId != ref.BindingId) continue;
                                bindings.push_back(&b);
                                q->name_bytes += uint32_t(b.Name.size() + 1);
                            }
                        }
                    }
                    if (!(q->vertex_capacity || q->binding_capacity || q->push_capacity || q->name_capacity)) return true;
                    if (q->vertex_count > q->vertex_capacity || q->binding_count > q->binding_capacity ||
                        q->push_count > q->push_capacity || q->name_bytes > q->name_capacity ||
                        (q->vertex_count && !q->vertices) || (q->binding_count && !q->bindings) ||
                        (q->push_count && !q->pushes) || (q->name_bytes && !q->names) || bindings.size() != q->binding_count) {
                        RADRAY_ERR_LOG("Insufficient shader interface capacity");
                        return false;
                    }
                    char* next = q->names;
                    auto copy = [&](const radray::string& name) {
                        auto* dest = next;
                        std::memcpy(dest, name.c_str(), name.size() + 1);
                        next += name.size() + 1;
                        return dest;
                    };
                    for (uint32_t i = 0; i < q->vertex_count; ++i) {
                        const auto& v = lane->VertexInputs[i];
                        q->vertices[i] = {copy(v.Semantic), uint32_t(v.Semantic.size()), v.SemanticIndex, uint32_t(v.ComponentKind) - 1, v.ComponentCount};
                    }
                    for (uint32_t i = 0; i < q->binding_count; ++i) {
                        const auto& b = *bindings[i];
                        q->bindings[i] = {copy(b.Name), uint32_t(b.Name.size()), lane->ActiveBindings[i].GroupSlot, b.Binding.BindingId, uint32_t(b.Binding.Kind), b.Binding.Count};
                    }
                    for (uint32_t i = 0; i < q->push_count; ++i) {
                        const auto id = lane->ActivePushConstants[i];
                        for (const auto& pc : layout.PushConstants)
                            if (pc.Push.PushId == id) q->pushes[i] = {id, pc.Push.Size};
                    }
                    return true;
                }
                q->flags |= 1;
                return true;
            }
        }
        RADRAY_ERR_LOG("Missing shader pass {} / {}", q->shader_id, q->light_mode);
        return false;
    });
}

luciora_status luciora_gpu_compile_shader_pack(const luciora_gpu_shader_pack_compile_desc* desc) noexcept {
    return Invoke("luciora_gpu_compile_shader_pack", [&] {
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
        radray::vector<luciora::ShaderSourceInput> sources;
        radray::set<std::string_view> names;
        for (const auto& src : std::span{desc->sources, desc->source_count}) {
            if (!src.logical_name || !radray::shader::IsLogicalSourceName(src.logical_name) || !names.insert(src.logical_name).second ||
                !src.data || !src.size || src.size > luciora::kShaderPackMaxSize) {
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
            RADRAY_ERR_LOG("Staged shader compiler is unavailable");
            return false;
        }
        if (!luciora::CompileShaderPack(*client, {{&descriptor, 1}, sources, includes, {}}, bytes)) return false;
        if (!radray::WriteBinaryFile(*outputName, bytes)) {
            RADRAY_ERR_LOG("Cannot write compiled shader pack");
            return false;
        }
        return true;
    });
}

luciora_status luciora_gpu_destroy_env(void) noexcept {
    return Invoke("luciora_gpu_destroy_env", [&] {
        if (!frontend) {
            if (!claimed.test()) return true;
            RADRAY_ERR_LOG("Native environment belongs to another thread");
            return false;
        }
        if (activeRuntime) {
            RADRAY_ERR_LOG("Destroy the active runtime before destroying the environment");
            return false;
        }
        radray::unique_ptr<luciora::RenderChannel> session(std::exchange(frontend, nullptr));
        {
            std::unique_lock lock(compilerLifetime);
            shaderCompiler.reset();
            std::lock_guard guard(reflectionMutex);
            reflectionBytes = {};
            reflectionPack = {};
            reflectionOffsets = {};
        }
        session->Barrier([] {
            RADRAY_PROFILE_SCOPE_N("Luciora.Environment.Destroy");
            environment.reset();
            return true;
        });
        session.reset();
        radray::ShutdownProfiler();
        claimed.clear();
        return true;
    });
}

luciora_status luciora_gpu_create_runtime(const luciora_gpu_runtime_desc* desc, luciora_gpu_runtime** out_runtime) noexcept {
    if (out_runtime) *out_runtime = nullptr;
    return Barrier("luciora_gpu_create_runtime", [&] {
        if (!desc) {
            RADRAY_ERR_LOG("luciora_gpu_create_runtime: desc is null");
            return false;
        }
        if (!out_runtime) {
            RADRAY_ERR_LOG("luciora_gpu_create_runtime: out_runtime is null");
            return false;
        }
        if (desc->struct_size != sizeof(luciora_gpu_runtime_desc)) {
            RADRAY_ERR_LOG("Invalid luciora_gpu_runtime_desc struct_size {}; expected 32 bytes", desc->struct_size);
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
        RADRAY_PROFILE_SCOPE_N("Luciora.Runtime.Create");
        auto surface = luciora::platform::ResolveNativeSurface(desc->compatible_surface);
        if (!surface) return false;
        auto runtime = radray::DeviceContext::Create(*environment, *surface).Release();
        if (!runtime) return false;
        auto& device = runtime->GetDevice();
        auto& queue = runtime->GetQueue();
        auto owned = radray::unique_ptr<luciora_gpu_runtime>(new luciora_gpu_runtime{{std::move(runtime), device, queue}});
        luciora::QueryDeviceInfo(owned->Runtime.Device, owned->Runtime.Queue, owned->Info);
        *out_runtime = owned.release();
        activeRuntime = *out_runtime;
        return true;
    });
}

luciora_status luciora_gpu_destroy_runtime(luciora_gpu_runtime* runtime) noexcept {
    if (!runtime) return LUCIORA_STATUS_OK;
    return Barrier("luciora_gpu_destroy_runtime", [&] {
        if (runtime != activeRuntime || !environment || runtime->Renderer) {
            RADRAY_ERR_LOG("Cannot destroy runtime: wrong owner/thread or live renderer");
            return false;
        }
        RADRAY_PROFILE_SCOPE_N("Luciora.Runtime.Destroy");
        delete runtime;
        activeRuntime = nullptr;
        return true;
    });
}

luciora_status luciora_gpu_create_renderer(luciora_gpu_runtime* runtime, const luciora_gpu_renderer_desc* desc, luciora_gpu_renderer** output) noexcept {
    if (output) *output = nullptr;
    auto* session = frontend;
    return Barrier("luciora_gpu_create_renderer", [&] {
        if (!runtime || runtime != activeRuntime || !environment || runtime->Renderer ||
            !desc || desc->struct_size != sizeof(*desc) || !desc->shader_pack || !desc->shader_pack_size ||
            desc->shader_pack_size > luciora::kShaderPackMaxSize || !output) {
            RADRAY_ERR_LOG("Invalid renderer descriptor or owner/shader pack");
            return false;
        }
        if (desc->flags > LUCIORA_GPU_RENDERER_INDIRECT) {
            RADRAY_ERR_LOG("Unknown or mutually exclusive terrain submission flags: {}", desc->flags);
            return false;
        }
        auto owned = radray::unique_ptr<luciora_gpu_renderer>(new luciora_gpu_renderer{runtime, {}, {}, false});
        const std::span shaders{static_cast<const radray::byte*>(desc->shader_pack), size_t(desc->shader_pack_size)};
        auto defaults = radray::make_shared<luciora::SrpPackSource>();
        if (!luciora::ReadSrpShaderPack(shaders, defaults->Pack)) return false;
        defaults->Digest = luciora::PackDigest(shaders);
        if (!luciora::Renderer::Create(*runtime->Runtime.Context, defaults, desc->flags, owned->Renderer)) return false;
        owned->Frames = radray::make_unique<luciora::RendererFrontend>(owned.get(), *session, *owned->Renderer, defaults);
        const luciora_gpu_shader_pack_bytes pack{desc->shader_pack, desc->shader_pack_size};
        if (!owned->Frames->Resources.ReplaceShaderPacks({&pack, 1})) return false;
        owned->Wireframe = owned->Renderer->SupportsWireframe();
        runtime->Renderer = owned.release();
        *output = runtime->Renderer;
        return true;
    });
}

luciora_status luciora_gpu_destroy_renderer(luciora_gpu_renderer* renderer) noexcept {
    if (!renderer) return LUCIORA_STATUS_OK;
    return Barrier("luciora_gpu_destroy_renderer", [&] {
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

luciora_status luciora_gpu_query_device_info(luciora_gpu_runtime* runtime, luciora_gpu_device_info* info, uint32_t capacity) noexcept {
    return Invoke("luciora_gpu_query_device_info", [&] {
        if (!frontend || !runtime || runtime != activeRuntime || !info || capacity < sizeof(*info)) {
            RADRAY_ERR_LOG("Invalid device info owner, thread or capacity: {}", capacity);
            return false;
        }
        auto value = runtime->Info;
        if (runtime->Renderer && runtime->Renderer->Wireframe) value.flags |= LUCIORA_GPU_DEVICE_WIREFRAME;
        *info = value;
        return true;
    });
}

luciora_status luciora_gpu_attach_surface(luciora_gpu_renderer* renderer, const luciora_gpu_surface_handle* desc) noexcept {
    return Barrier("luciora_gpu_attach_surface", [&] {
        if (!Owner(renderer) || !renderer->Frames->Progress.Open() || !desc) return false;
        auto surface = luciora::platform::ResolveNativeSurface(*desc);
        return surface && surface->IsValid() && renderer->Renderer->AttachSurface(*surface);
    });
}

luciora_status luciora_gpu_detach_surface(luciora_gpu_renderer* renderer) noexcept {
    return Barrier("luciora_gpu_detach_surface", [&] {
        if (!Owner(renderer)) return false;
        renderer->Renderer->DetachSurface();
        return true;
    });
}

luciora_status luciora_gpu_replace_shader_packs(luciora_gpu_renderer* renderer, const luciora_gpu_shader_pack_bytes* packs, uint32_t count) noexcept {
    return Barrier("luciora_gpu_replace_shader_packs", [&] {
        return Owner(renderer) && (!count || packs) && renderer->Frames->Resources.ReplaceShaderPacks({packs, count});
    });
}

luciora_status luciora_gpu_set_hdr_config(luciora_gpu_renderer* renderer, const luciora_gpu_hdr_config* config) noexcept {
    return Invoke("luciora_gpu_set_hdr_config", [&] {
        return FrontOwner(renderer) && config && renderer->Renderer->SetHdrConfig(*config);
    });
}

luciora_status luciora_gpu_get_display_status(luciora_gpu_renderer* renderer, luciora_gpu_display_status* status) noexcept {
    return Invoke("luciora_gpu_get_display_status", [&] {
        if (!FrontOwner(renderer) || !status) return false;
        *status = renderer->Renderer->DisplayStatus();
        return true;
    });
}

luciora_status luciora_gpu_configure_world_renderer(luciora_gpu_renderer* renderer, const char* id, const char* json_utf8) noexcept {
    return Barrier("luciora_gpu_configure_world_renderer", [&] {
        if (!Owner(renderer) || !id || !json_utf8 || !renderer->Frames->Progress.Open()) return false;
        if (renderer->Renderer->ConfigureWorldRenderer(id, json_utf8)) return true;
        RADRAY_ERR_LOG("Invalid world renderer configuration for {}", id);
        return false;
    });
}

luciora_status luciora_gpu_set_active_world_renderer(luciora_gpu_renderer* renderer, const char* id) noexcept {
    return Barrier("luciora_gpu_set_active_world_renderer", [&] {
        if (!Owner(renderer) || !id || !renderer->Frames->Progress.Open()) return false;
        if (renderer->Renderer->SetActiveWorldRenderer(id)) return true;
        RADRAY_ERR_LOG("Cannot select built-in world renderer {}", id);
        return false;
    });
}

luciora_status luciora_gpu_register_material(luciora_gpu_renderer* renderer, const char* shader, uint64_t* handle) noexcept {
    if (handle) *handle = 0;
    return Invoke("luciora_gpu_register_material", [&] {
        return FrontOwner(renderer) && shader && handle && renderer->Frames->Resources.RegisterMaterial(shader, *handle);
    });
}

luciora_status luciora_gpu_destroy_material(luciora_gpu_renderer* renderer, uint64_t handle) noexcept {
    return Invoke("luciora_gpu_destroy_material", [&] {
        return FrontOwner(renderer) && renderer->Frames->Resources.RemoveMaterial(handle);
    });
}

luciora_status luciora_gpu_create_texture(luciora_gpu_renderer* renderer, const luciora_gpu_texture_desc* desc, luciora_gpu_texture** out) noexcept {
    if (out) *out = nullptr;
    return Invoke("luciora_gpu_create_texture", [&] {
        return FrontOwner(renderer) && desc && out && renderer->Frames->Resources.CreateTexture(*desc, *out);
    });
}

luciora_status luciora_gpu_upload_texture(luciora_gpu_renderer* renderer, const luciora_gpu_texture_upload_desc* desc) noexcept {
    return Invoke("luciora_gpu_upload_texture", [&] {
        return FrontOwner(renderer) && desc && renderer->Frames->Resources.UploadTexture(*desc);
    });
}

luciora_status luciora_gpu_destroy_texture(luciora_gpu_renderer* renderer, luciora_gpu_texture* id) noexcept {
    return Invoke("luciora_gpu_destroy_texture", [&] {
        return FrontOwner(renderer) && renderer->Frames->Resources.RemoveTexture(id);
    });
}

luciora_status luciora_gpu_upsert_model_mesh(
    luciora_gpu_renderer* renderer,
    int32_t mesh_id,
    const void* vertex_data,
    uint32_t vertex_bytes,
    uint32_t vertex_count,
    uint32_t index_count,
    uint32_t* out_page_id) noexcept {
    using Registry = luciora::StaticGeometryRegistry;
    if (!FrontOwner(renderer) || !out_page_id || !vertex_data || mesh_id < Registry::kFirstUserId || !vertex_count ||
        vertex_count % 4 || vertex_count > Registry::kMaxModelVertices ||
        vertex_bytes != uint64_t(vertex_count) * Registry::kModelVertexStride ||
        index_count != (vertex_count / 4) * 6) {
        RADRAY_ERR_LOG("Invalid rigid model mesh upsert: id={} bytes={} vertices={} indices={}", mesh_id, vertex_bytes, vertex_count, index_count);
        return LUCIORA_STATUS_FAILED;
    }
    return Barrier("luciora_gpu_upsert_model_mesh", [&] {
        if (!renderer->Frames->Progress.Open()) return false;
        renderer->Frames->Resources.ApplyModelRemovals();
        if (renderer->Renderer->UpsertModelMesh(mesh_id, {static_cast<const radray::byte*>(vertex_data), vertex_bytes}, vertex_count, index_count, *out_page_id)) {
            return true;
        }
        if (renderer->Renderer->IsTerminal()) renderer->Frames->Progress.DeviceFailure();
        return false;
    });
}

luciora_status luciora_gpu_remove_model_mesh(luciora_gpu_renderer* renderer, int32_t mesh_id) noexcept {
    return Invoke("luciora_gpu_remove_model_mesh", [&] {
        if (!FrontOwner(renderer) || mesh_id < 16) return false;
        renderer->Frames->Resources.RemoveModelMesh(mesh_id);
        return true;
    });
}

luciora_status luciora_gpu_create_query_pool(luciora_gpu_renderer* renderer, uint32_t count, luciora_gpu_query_pool** id) noexcept {
    if (id) *id = nullptr;
    return Invoke("luciora_gpu_create_query_pool", [&] {
        return FrontOwner(renderer) && id && renderer->Frames->Resources.CreateQueryPool(count, *id);
    });
}

luciora_status luciora_gpu_destroy_query_pool(luciora_gpu_renderer* renderer, luciora_gpu_query_pool* id) noexcept {
    return Invoke("luciora_gpu_destroy_query_pool", [&] {
        return FrontOwner(renderer) && renderer->Frames->Resources.RemoveQueryPool(id);
    });
}

luciora_status luciora_gpu_sync_query_pool(
    luciora_gpu_renderer* renderer,
    luciora_gpu_query_pool* id,
    uint32_t first,
    uint32_t count,
    luciora_gpu_query_sample* samples,
    luciora_gpu_wait_result* result) noexcept {
    return Invoke("luciora_gpu_sync_query_pool", [&] {
        if (!result) return false;
        *result = {};
        return FrontOwner(renderer) && (!count || samples) && renderer->Frames->Progress.Query(id, first, {samples, count}, *result);
    });
}

luciora_status luciora_gpu_create_pass_layout(luciora_gpu_renderer* renderer, const luciora_gpu_pass_layout_desc* desc, luciora_gpu_pass_layout** out) noexcept {
    if (out) *out = nullptr;
    return Invoke("luciora_gpu_create_pass_layout", [&] {
        return FrontOwner(renderer) && desc && out && renderer->Frames->Resources.CreatePassLayout(*desc, *out);
    });
}

luciora_status luciora_gpu_destroy_pass_layout(luciora_gpu_renderer* renderer, luciora_gpu_pass_layout* id) noexcept {
    return Invoke("luciora_gpu_destroy_pass_layout", [&] {
        return FrontOwner(renderer) && renderer->Frames->Resources.RemovePassLayout(id);
    });
}

luciora_status luciora_gpu_register_pipeline(luciora_gpu_renderer* renderer, const luciora_gpu_pipeline_desc* desc, luciora_gpu_pipeline** id) noexcept {
    if (id) *id = nullptr;
    return Invoke("luciora_gpu_register_pipeline", [&] {
        return FrontOwner(renderer) && desc && id && renderer->Frames->Resources.RegisterPipeline(*desc, *id);
    });
}

luciora_status luciora_gpu_destroy_pipeline(luciora_gpu_renderer* renderer, luciora_gpu_pipeline* id) noexcept {
    return Invoke("luciora_gpu_destroy_pipeline", [&] {
        return FrontOwner(renderer) && renderer->Frames->Resources.RemovePipeline(id);
    });
}

luciora_status luciora_gpu_create_buffer(luciora_gpu_renderer* renderer, const luciora_gpu_buffer_desc* desc, luciora_gpu_buffer_result* result) noexcept {
    return Invoke("luciora_gpu_create_buffer", [&] {
        if (!FrontOwner(renderer) || !desc || !result) return false;
        *result = {};
        return renderer->Frames->Resources.CreateBuffer(*desc, *result);
    });
}

luciora_status luciora_gpu_destroy_buffer(luciora_gpu_renderer* renderer, luciora_gpu_buffer* id) noexcept {
    return Invoke("luciora_gpu_destroy_buffer", [&] {
        return FrontOwner(renderer) && renderer->Frames->Resources.RemoveBuffer(id);
    });
}

static_assert(sizeof(luciora_gpu_buffer_desc) == 24 && sizeof(luciora_gpu_buffer_result) == 16 && sizeof(luciora_gpu_mapped_range) == 24);
static_assert(sizeof(luciora_gpu_world_binding) == 48 && sizeof(luciora_gpu_world_bindings) == 24 &&
              sizeof(luciora_gpu_world_dynamic_draw) == 72 && sizeof(luciora_gpu_world_instance_batch) == 88 &&
              sizeof(luciora_gpu_ordered_world_item) == 32 && sizeof(luciora_gpu_world_terrain) == 456 &&
              sizeof(luciora_gpu_water_section) == 2576 && offsetof(luciora_gpu_water_section, optics) == 2048 &&
              offsetof(luciora_gpu_water_section, exposure) == 2304 && offsetof(luciora_gpu_water_section, optics_mode) == 2560 && sizeof(luciora_gpu_world_volume) == 266988 &&
              offsetof(luciora_gpu_world_volume, detail_offset) == 264224 && offsetof(luciora_gpu_world_volume, detail_words) == 265596 &&
              offsetof(luciora_gpu_world_volume, reflection_mask) == 265600 && offsetof(luciora_gpu_world_volume, reflection_base) == 265604 &&
              offsetof(luciora_gpu_world_volume, bubble_count) == 265608 && offsetof(luciora_gpu_world_volume, water_index) == 265612 && offsetof(luciora_gpu_world_volume, water_count) == 266984 && offsetof(luciora_gpu_world_volume, boundaries) == 263424 && sizeof(luciora_gpu_wake_boundary) == 100 && sizeof(luciora_gpu_volume_section) == 768 && offsetof(luciora_gpu_world_frame_desc, volume) == 216 &&
              sizeof(luciora_gpu_world_frame_desc) == 240 && offsetof(luciora_gpu_world_frame_desc, volume_detail) == 232 && offsetof(luciora_gpu_world_frame_desc, water_sections) == 224 && offsetof(luciora_gpu_world_frame_desc, lights) == 192 && offsetof(luciora_gpu_world_frame_desc, light_count) == 200 &&
              sizeof(luciora_gpu_world_part) == 64 && offsetof(luciora_gpu_world_frame_desc, parts) == 208 && offsetof(luciora_gpu_world_frame_desc, part_count) == 204 &&
              offsetof(luciora_gpu_world_frame_desc, view_model_projection) == 80 && offsetof(luciora_gpu_world_frame_desc, terrain) == 144 &&
              offsetof(luciora_gpu_world_frame_desc, entity_outline) == 56 && offsetof(luciora_gpu_world_frame_desc, view) == 72);
static_assert(sizeof(luciora_gpu_batch_desc) == 160 && offsetof(luciora_gpu_batch_desc, latency_frame_id) == 152 && offsetof(luciora_gpu_batch_desc, host_submit_ns) == 144 && sizeof(luciora_gpu_submit_result) == 48 && offsetof(luciora_gpu_submit_result, progress) == 8);
static_assert(offsetof(luciora_gpu_batch_desc, instance_uploads) == 64 && offsetof(luciora_gpu_batch_desc, dirty_ranges) == 80 && offsetof(luciora_gpu_batch_desc, views) == 96);

luciora_status luciora_gpu_submit_frame(luciora_gpu_renderer* renderer, const luciora_gpu_batch_desc* batch, luciora_gpu_submit_result* result) noexcept {
    return Invoke("luciora_gpu_submit_frame", [&] {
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

luciora_status luciora_gpu_flush_renderer(luciora_gpu_renderer* renderer, luciora_gpu_wait_result* result) noexcept {
    return Invoke("luciora_gpu_flush_renderer", [&] {
        return result && FrontOwner(renderer) && renderer->Frames->Progress.Flush(*result);
    });
}

luciora_status luciora_gpu_drain_telemetry(luciora_gpu_renderer* renderer, luciora_gpu_batch_telemetry* reports, uint32_t capacity, uint32_t* count) noexcept {
    return Invoke("luciora_gpu_drain_telemetry", [&] {
        if (!count || (capacity && !reports) || !FrontOwner(renderer)) return false;
        *count = renderer->Frames->Progress.Drain({reports, capacity});
        return true;
    });
}

luciora_status luciora_gpu_wait_submit(luciora_gpu_renderer* renderer, uint64_t sequence, int64_t timeout_ns, luciora_gpu_wait_result* result) noexcept {
    return Invoke("luciora_gpu_wait_submit", [&] {
        if (!result) {
            RADRAY_ERR_LOG("Missing submission wait result");
            return false;
        }
        *result = {};
        return FrontOwner(renderer) && renderer->Frames->Progress.Wait(sequence, timeout_ns, *result);
    });
}

luciora_status luciora_gpu_wait_pacing(luciora_gpu_renderer* renderer, const luciora_gpu_surface_state* state, uint64_t timeout_ns, luciora_gpu_pacing_result* result) noexcept {
    return Invoke("luciora_gpu_wait_pacing", [&] {
        if (!result) {
            RADRAY_ERR_LOG("Missing presentation pacing result");
            return false;
        }
        *result = {};
        if (!FrontOwner(renderer) || !state || !luciora::ValidSurfaceState(*state)) {
            RADRAY_ERR_LOG("Invalid renderer or surface state for presentation pacing");
            return false;
        }
        return renderer->Frames->Progress.WaitPacing(*state, timeout_ns, *result);
    });
}

luciora_status luciora_gpu_mark_latency(luciora_gpu_renderer* renderer, uint64_t frame_id, luciora_gpu_latency_marker marker) noexcept {
    return Invoke("luciora_gpu_mark_latency", [&] {
        if (!FrontOwner(renderer) || !frame_id || marker > LUCIORA_GPU_LATENCY_TRIGGER_FLASH) {
            RADRAY_ERR_LOG("Invalid latency marker {} for renderer frame {}", static_cast<uint32_t>(marker), frame_id);
            return false;
        }
        renderer->Frames->Progress.MarkLatency(frame_id, static_cast<radray::gpu::LatencyMarker>(marker));
        return true;
    });
}
