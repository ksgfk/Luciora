#include <luciora/platform.h>
#include <luciora/gpu.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define REQUIRE(expr)                                                  \
    do {                                                               \
        if (!(expr)) {                                                 \
            fprintf(stderr, "Failed line %d (%s)\n", __LINE__, #expr); \
            return 1;                                                  \
        }                                                              \
    } while (0)

static int check_reflection(void) {
    for (uint32_t api = LUCIORA_GPU_BACKEND_D3D12; api <= LUCIORA_GPU_BACKEND_VULKAN; ++api) {
        luciora_gpu_shader_interface_query query = {0};
        query.struct_size = sizeof(query);
        query.backend = api;
        query.shader_id = "luciora:output";
        query.light_mode = "luciora:immediate";
        query.variant = "Default";
        REQUIRE(luciora_gpu_query_shader_interface(&query) == LUCIORA_STATUS_OK);
        REQUIRE(query.stage_mask && query.binding_count && query.name_bytes > query.binding_count);
        const char* terrain[][2] = {
            {"luciora:packed", "luciora:packed_cutout"},
            {"luciora:packed_translucent", "luciora:packed_translucent_hdr"},
        };
        query.shader_id = "luciora:terrain";
        for (size_t i = 0; i < sizeof(terrain) / sizeof(terrain[0]); ++i) {
            query.light_mode = terrain[i][0];
            REQUIRE(luciora_gpu_query_shader_interface(&query) == LUCIORA_STATUS_OK);
            const uint32_t bindings = query.binding_count;
            const uint32_t stages = query.stage_mask;
            query.light_mode = terrain[i][1];
            REQUIRE(luciora_gpu_query_shader_interface(&query) == LUCIORA_STATUS_OK);
            REQUIRE(bindings && query.binding_count == bindings && stages && query.stage_mask == stages);
        }
        query.program_size = 1;
        REQUIRE(luciora_gpu_query_shader_interface(&query) == LUCIORA_STATUS_FAILED);
    }
    return 0;
}

int main(void) {
    luciora_gpu_abi_info info = {0};
    REQUIRE(LUCIORA_GPU_ABI_VERSION == 77u);
    REQUIRE(luciora_gpu_get_abi_version() == LUCIORA_GPU_ABI_VERSION);
    REQUIRE(sizeof(luciora_gpu_batch_desc) == 160);
    REQUIRE(offsetof(luciora_gpu_batch_desc, reserved_before_queries) == 96);
    REQUIRE(offsetof(luciora_gpu_batch_desc, queries) == 112);
    REQUIRE(offsetof(luciora_gpu_batch_desc, reserved_after_queries) == 128);
    REQUIRE(offsetof(luciora_gpu_batch_desc, host_submit_ns) == 144);
    REQUIRE(offsetof(luciora_gpu_batch_desc, latency_frame_id) == 152);
    REQUIRE(luciora_gpu_query_abi(&info, sizeof(info) - 1) == LUCIORA_STATUS_FAILED);
    REQUIRE(info.struct_size == 0);
    REQUIRE(luciora_gpu_query_abi(&info, sizeof(info)) == LUCIORA_STATUS_OK);
    REQUIRE(info.abi_version == LUCIORA_GPU_ABI_VERSION && info.struct_size == sizeof(info));
    REQUIRE(info.pointer_size == sizeof(void*) && strlen(info.radray_commit) == 40 && strlen(info.build_id) == 64);
    REQUIRE(luciora_gpu_init_env(NULL) == LUCIORA_STATUS_FAILED);
    REQUIRE(luciora_gpu_destroy_env() == LUCIORA_STATUS_OK);
    luciora_gpu_program_desc invalid = {0};
    REQUIRE(luciora_gpu_compile_program(&invalid) == LUCIORA_STATUS_FAILED);
    luciora_gpu_release_program(&invalid.output);
    return check_reflection();
}
