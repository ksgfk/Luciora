add_library(luciora_shader_artifact INTERFACE)
target_compile_features(luciora_shader_artifact INTERFACE cxx_std_20)
target_include_directories(luciora_shader_artifact INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(luciora_shader_artifact INTERFACE luisa::luisa-compute-core)

add_library(luciora_shader_codegen SHARED
    include/luciora/shader_artifact.h
    include/luciora/shader_codegen.h
    src/shader_artifact.cpp
    src/shader_codegen.cpp
)
# DxilTarget's validation and cache-policy methods live in the DXIL archive.
target_link_libraries(luciora_shader_codegen
    PUBLIC luciora_shader_artifact luisa::luisa-compute-dsl luisa::luisa-compute-dxil-codegen
    PRIVATE luisa::luisa-compute-spirv
)
set_target_properties(luciora_shader_codegen PROPERTIES
    DEFINE_SYMBOL LUCIORA_SHADER_CODEGEN_EXPORTS
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
)
target_link_options(luciora_shader_codegen PRIVATE "$<$<PLATFORM_ID:Linux>:LINKER:--exclude-libs,ALL>")
