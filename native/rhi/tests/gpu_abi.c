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

static int check_reflection(const void* data, uint64_t size) {
    uint32_t count = 0, bytes = 0;
    REQUIRE(luciora_gpu_inspect_shader_pack(data, size, NULL, 0, &bytes, &count) == LUCIORA_STATUS_OK);
    REQUIRE(count && bytes >= sizeof("luciora:output"));
    char names[4096];
    REQUIRE(luciora_gpu_inspect_shader_pack(data, size, names, bytes - 1, &bytes, &count) == LUCIORA_STATUS_FAILED);
    REQUIRE(luciora_gpu_inspect_shader_pack(data, size, names, sizeof(names), &bytes, &count) == LUCIORA_STATUS_OK);
    for (uint32_t api = LUCIORA_GPU_BACKEND_D3D12; api <= LUCIORA_GPU_BACKEND_VULKAN; ++api) {
        luciora_gpu_shader_interface_query query = {0};
        query.struct_size = sizeof(query);
        query.backend = api;
        query.pack_data = data;
        query.pack_size = size;
        query.shader_id = "luciora:output";
        query.light_mode = "luciora:immediate";
        query.variant = "Default";
        REQUIRE(luciora_gpu_query_shader_interface(&query) == LUCIORA_STATUS_OK);
        REQUIRE(query.stage_mask && query.binding_count && query.name_bytes > query.binding_count);
        const char* terrain[][2] = {
            {"luciora:packed", "luciora:packed_cutout"},
            {"luciora:compact", "luciora:compact_cutout"},
            {"luciora:compact_pages", "luciora:compact_pages_cutout"},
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
        query.pack_size = size - 1;
        REQUIRE(luciora_gpu_query_shader_interface(&query) == LUCIORA_STATUS_FAILED);
    }
    return 0;
}

int main(int argc, char** argv) {
    REQUIRE(argc == 2);
    luciora_gpu_abi_info info = {0};
    REQUIRE(luciora_gpu_get_abi_version() == LUCIORA_GPU_ABI_VERSION);
    REQUIRE(luciora_gpu_query_abi(&info, sizeof(info) - 1) == LUCIORA_STATUS_FAILED);
    REQUIRE(info.struct_size == 0);
    REQUIRE(luciora_gpu_query_abi(&info, sizeof(info)) == LUCIORA_STATUS_OK);
    REQUIRE(info.abi_version == LUCIORA_GPU_ABI_VERSION && info.struct_size == sizeof(info));
    REQUIRE(info.pointer_size == sizeof(void*) && strlen(info.radray_commit) == 40 && strlen(info.build_id) == 64);
    REQUIRE(luciora_gpu_init_env(NULL) == LUCIORA_STATUS_FAILED);
    REQUIRE(luciora_gpu_destroy_env() == LUCIORA_STATUS_OK);
#ifdef LUCIORA_PLATFORM_WINDOWS
    FILE* file = NULL;
    REQUIRE(fopen_s(&file, argv[1], "rb") == 0);
#else
    FILE* file = fopen(argv[1], "rb");
#endif
    REQUIRE(file && fseek(file, 0, SEEK_END) == 0);
    const long size = ftell(file);
    REQUIRE(size > 0 && fseek(file, 0, SEEK_SET) == 0);
    void* data = malloc((size_t)size);
    REQUIRE(data && fread(data, 1, (size_t)size, file) == (size_t)size);
    fclose(file);
    const int status = check_reflection(data, (uint64_t)size);
    free(data);
    return status;
}
