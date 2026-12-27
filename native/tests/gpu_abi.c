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

#define SPV_OP(words, op) ((((uint32_t)(words)) << 16u) | ((uint32_t)(op)))

static const uint32_t kMinimalVertexSpv[] = {
    0x07230203u,
    0x00010000u,
    0u,
    14u,
    0u,
    SPV_OP(2, 17),
    1u,  // OpCapability Shader
    SPV_OP(3, 14),
    0u,
    1u,  // OpMemoryModel Logical GLSL450
    SPV_OP(7, 15),
    0u,
    4u,
    0x6e69616du,
    0u,
    9u,
    11u,  // OpEntryPoint Vertex %4 "main" %9 %11
    SPV_OP(4, 71),
    9u,
    30u,
    0u,  // OpDecorate %9 Location 0
    SPV_OP(4, 71),
    11u,
    11u,
    0u,  // OpDecorate %11 BuiltIn Position
    SPV_OP(2, 19),
    2u,  // %2 = OpTypeVoid
    SPV_OP(3, 33),
    3u,
    2u,  // %3 = OpTypeFunction %2
    SPV_OP(3, 22),
    6u,
    32u,  // %6 = OpTypeFloat 32
    SPV_OP(4, 23),
    7u,
    6u,
    4u,  // %7 = OpTypeVector %6 4
    SPV_OP(4, 32),
    8u,
    1u,
    7u,  // %8 = OpTypePointer Input %7
    SPV_OP(4, 32),
    10u,
    3u,
    7u,  // %10 = OpTypePointer Output %7
    SPV_OP(4, 59),
    8u,
    9u,
    1u,  // %9 = OpVariable %8 Input
    SPV_OP(4, 59),
    10u,
    11u,
    3u,  // %11 = OpVariable %10 Output
    SPV_OP(5, 54),
    2u,
    4u,
    0u,
    3u,  // %4 = OpFunction %2 None %3
    SPV_OP(2, 248),
    5u,  // %5 = OpLabel
    SPV_OP(4, 61),
    7u,
    12u,
    9u,  // %12 = OpLoad %7 %9
    SPV_OP(3, 62),
    11u,
    12u,             // OpStore %11 %12
    SPV_OP(1, 253),  // OpReturn
    SPV_OP(1, 56),   // OpFunctionEnd
};

static const uint32_t kMinimalFragmentSpv[] = {
    0x07230203u,
    0x00010000u,
    0u,
    18u,
    0u,
    SPV_OP(2, 17),
    1u,  // OpCapability Shader
    SPV_OP(3, 14),
    0u,
    1u,  // OpMemoryModel Logical GLSL450
    SPV_OP(6, 15),
    4u,
    4u,
    0x6e69616du,
    0u,
    14u,  // OpEntryPoint Fragment %4 "main" %14
    SPV_OP(3, 16),
    4u,
    7u,  // OpExecutionMode %4 OriginUpperLeft
    SPV_OP(4, 5),
    12u,
    0x61726150u,
    0x0000736du,  // OpName %12 "Params"
    SPV_OP(4, 71),
    14u,
    30u,
    0u,  // OpDecorate %14 Location 0
    SPV_OP(3, 71),
    10u,
    2u,  // OpDecorate %10 Block
    SPV_OP(5, 72),
    10u,
    0u,
    35u,
    0u,  // OpMemberDecorate %10 0 Offset 0
    SPV_OP(4, 71),
    12u,
    34u,
    0u,  // OpDecorate %12 DescriptorSet 0
    SPV_OP(4, 71),
    12u,
    33u,
    0u,  // OpDecorate %12 Binding 0
    SPV_OP(2, 19),
    2u,  // %2 = OpTypeVoid
    SPV_OP(3, 33),
    3u,
    2u,  // %3 = OpTypeFunction %2
    SPV_OP(3, 22),
    6u,
    32u,  // %6 = OpTypeFloat 32
    SPV_OP(4, 23),
    7u,
    6u,
    4u,  // %7 = OpTypeVector %6 4
    SPV_OP(4, 21),
    8u,
    32u,
    1u,  // %8 = OpTypeInt 32 1
    SPV_OP(4, 43),
    8u,
    9u,
    0u,  // %9 = OpConstant %8 0
    SPV_OP(3, 30),
    10u,
    7u,  // %10 = OpTypeStruct %7
    SPV_OP(4, 32),
    11u,
    2u,
    10u,  // %11 = OpTypePointer Uniform %10
    SPV_OP(4, 32),
    15u,
    2u,
    7u,  // %15 = OpTypePointer Uniform %7
    SPV_OP(4, 32),
    13u,
    3u,
    7u,  // %13 = OpTypePointer Output %7
    SPV_OP(4, 59),
    11u,
    12u,
    2u,  // %12 = OpVariable %11 Uniform
    SPV_OP(4, 59),
    13u,
    14u,
    3u,  // %14 = OpVariable %13 Output
    SPV_OP(5, 54),
    2u,
    4u,
    0u,
    3u,  // %4 = OpFunction %2 None %3
    SPV_OP(2, 248),
    5u,  // %5 = OpLabel
    SPV_OP(5, 65),
    15u,
    16u,
    12u,
    9u,  // %16 = OpAccessChain %15 %12 %9
    SPV_OP(4, 61),
    7u,
    17u,
    16u,  // %17 = OpLoad %7 %16
    SPV_OP(3, 62),
    14u,
    17u,             // OpStore %14 %17
    SPV_OP(1, 253),  // OpReturn
    SPV_OP(1, 56),   // OpFunctionEnd
};

static int check_reflection(void) {
    for (uint32_t api = LUCIORA_GPU_BACKEND_D3D12; api <= LUCIORA_GPU_BACKEND_VULKAN; ++api) {
        // Empty program_data must deterministically fail (default builtin pack retired in ABI 79).
        luciora_gpu_shader_interface_query empty_query = {0};
        empty_query.struct_size = sizeof(empty_query);
        empty_query.backend = api;
        empty_query.shader_id = "luciora:output";
        empty_query.light_mode = "luciora:immediate";
        empty_query.variant = "Default";
        REQUIRE(luciora_gpu_query_shader_interface(&empty_query) == LUCIORA_STATUS_FAILED);

        empty_query.program_size = 1;
        REQUIRE(luciora_gpu_query_shader_interface(&empty_query) == LUCIORA_STATUS_FAILED);

        // Compile a real LPC8 package and verify interface reflection.
        const luciora_gpu_program_bytes stages[3] = {
            {kMinimalVertexSpv, sizeof(kMinimalVertexSpv)},
            {kMinimalFragmentSpv, sizeof(kMinimalFragmentSpv)},
            {NULL, 0},
        };
        luciora_gpu_program_desc prog = {0};
        prog.struct_size = sizeof(prog);
        prog.backend = api;
        prog.shader_id = "luciora:abi_probe";
        prog.stages = stages;
        prog.pair_count = 1;
        REQUIRE(luciora_gpu_compile_program(&prog) == LUCIORA_STATUS_OK);
        REQUIRE(prog.output.data != NULL && prog.output.size > 16);

        luciora_gpu_shader_interface_query query = {0};
        query.struct_size = sizeof(query);
        query.backend = api;
        query.program_data = prog.output.data;
        query.program_size = prog.output.size;
        query.shader_id = "luciora:abi_probe";
        query.light_mode = "luciora:immediate";
        query.variant = "Default";
        REQUIRE(luciora_gpu_query_shader_interface(&query) == LUCIORA_STATUS_OK);
        REQUIRE(query.stage_mask == 3u && query.vertex_count == 1u && query.binding_count == 1u && query.push_count == 0u);

        luciora_gpu_shader_vertex_attr vertices[2] = {0};
        luciora_gpu_shader_binding_info bindings[2] = {0};
        char names[128] = {0};
        query.vertex_capacity = 2u;
        query.vertices = vertices;
        query.binding_capacity = 2u;
        query.bindings = bindings;
        query.name_capacity = sizeof(names);
        query.names = names;
        REQUIRE(luciora_gpu_query_shader_interface(&query) == LUCIORA_STATUS_OK);
        REQUIRE(vertices[0].width == 4u && strcmp(bindings[0].name, "Params") == 0);

        luciora_gpu_release_program(&prog.output);
        REQUIRE(prog.output.data == NULL && prog.output.size == 0);
    }
    return 0;
}

int main(void) {
    luciora_gpu_abi_info info = {0};
    REQUIRE(LUCIORA_GPU_ABI_VERSION == 82u);
    REQUIRE(luciora_gpu_get_abi_version() == LUCIORA_GPU_ABI_VERSION);
    REQUIRE(sizeof(luciora_gpu_extraction_profile) == 32);
    REQUIRE(offsetof(luciora_gpu_extraction_profile, terrain_layout) == 12);
    REQUIRE(offsetof(luciora_gpu_extraction_profile, quad_stride_bytes) == 24);
    REQUIRE(sizeof(luciora_gpu_world_renderer_info) == 104);
    REQUIRE(offsetof(luciora_gpu_world_renderer_info, id) == 8);
    REQUIRE(offsetof(luciora_gpu_world_renderer_info, profile) == 72);
    uint32_t world_count = 0;
    REQUIRE(luciora_gpu_list_world_renderers(NULL, 0, &world_count) == LUCIORA_STATUS_OK);
    REQUIRE(world_count == 3u);
    luciora_gpu_world_renderer_info renderers[4];
    memset(renderers, 0, sizeof(renderers));
    REQUIRE(luciora_gpu_list_world_renderers(renderers, 2u, &world_count) == LUCIORA_STATUS_FAILED);
    REQUIRE(luciora_gpu_list_world_renderers(renderers, 4u, &world_count) == LUCIORA_STATUS_OK);
    REQUIRE(world_count == 3u);
    REQUIRE(strcmp(renderers[0].id, "luciora:passthrough") == 0);
    REQUIRE(strcmp(renderers[1].id, "luciora:vanilla") == 0);
    REQUIRE(strcmp(renderers[2].id, "luciora:titan") == 0);
    REQUIRE(renderers[1].profile.struct_size == sizeof(luciora_gpu_extraction_profile));
    REQUIRE(renderers[1].profile.terrain_layout == LUCIORA_GPU_TERRAIN_LAYOUT_NATIVE_RAW);
    REQUIRE(renderers[1].profile.quad_stride_bytes == 0u);
    REQUIRE(renderers[1].profile.preferred_streams == LUCIORA_GPU_EXTRACT_NONE);
    REQUIRE((renderers[2].profile.preferred_streams & LUCIORA_GPU_EXTRACT_MATERIALS) != 0u);
    REQUIRE(sizeof(luciora_gpu_pack_terrain_result) == 96);
    REQUIRE(offsetof(luciora_gpu_pack_terrain_result, packed_bytes) == 8);
    REQUIRE(offsetof(luciora_gpu_pack_terrain_result, bounds) == 16);
    REQUIRE(offsetof(luciora_gpu_pack_terrain_result, buckets) == 40);
    uint64_t slim_bytes = 0;
    REQUIRE(luciora_gpu_measure_terrain_layer(LUCIORA_GPU_TERRAIN_LAYOUT_VANILLA_SLIM, LUCIORA_SOLID, 160u, 1u, &slim_bytes) == LUCIORA_STATUS_OK);
    REQUIRE(slim_bytes == 80u);
    uint64_t raw_bytes = 0;
    REQUIRE(luciora_gpu_measure_terrain_layer(LUCIORA_GPU_TERRAIN_LAYOUT_NATIVE_RAW, LUCIORA_SOLID, 160u, 1u, &raw_bytes) == LUCIORA_STATUS_OK);
    REQUIRE(raw_bytes == 160u);
    uint64_t titan_bytes = 0;
    REQUIRE(luciora_gpu_measure_terrain_layer(LUCIORA_GPU_TERRAIN_LAYOUT_TITAN_CLUSTER_SOA, LUCIORA_SOLID, 160u, 1u, &titan_bytes) == LUCIORA_STATUS_OK);
    REQUIRE(titan_bytes == 112u);
    REQUIRE(sizeof(luciora_gpu_pipeline_desc) == 88);
    REQUIRE(offsetof(luciora_gpu_pipeline_desc, light_mode) == 56);
    REQUIRE(offsetof(luciora_gpu_pipeline_desc, pass_layout) == 80);
    REQUIRE(sizeof(luciora_gpu_runtime_desc) == 40);
    REQUIRE(offsetof(luciora_gpu_runtime_desc, compatible_surface) == 8);
    REQUIRE(offsetof(luciora_gpu_runtime_desc, cache_dir) == 32);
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
