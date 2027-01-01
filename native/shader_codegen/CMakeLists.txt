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
# Keep the static compiler archives and their fmt/spdlog definitions out of RadRay consumers.
target_link_libraries(luciora_shader_codegen
    PUBLIC luciora_shader_artifact luisa::luisa-compute-dsl
    PRIVATE luisa::luisa-compute-dxil-codegen luisa::luisa-compute-spirv
)
set_target_properties(luciora_shader_codegen PROPERTIES
    OUTPUT_NAME luciora-shader-codegen
    DEFINE_SYMBOL LUCIORA_SHADER_CODEGEN_EXPORTS
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
)
target_link_options(luciora_shader_codegen PRIVATE "$<$<PLATFORM_ID:Linux>:LINKER:--exclude-libs,ALL>")

if(WIN32)
    add_custom_command(TARGET luciora_shader_codegen POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_RUNTIME_DLLS:luciora_shader_codegen> $<TARGET_FILE_DIR:luciora_shader_codegen>
        COMMAND_EXPAND_LISTS VERBATIM)
endif()

if(BUILD_TESTING AND LUCIORA_BUILD_SHADER_CODEGEN)
    add_executable(test_luciora_shader_codegen tests/test_shader_codegen.cpp)
    target_link_libraries(test_luciora_shader_codegen PRIVATE luciora_shader_codegen)
    add_test(NAME luciora_shader_codegen COMMAND test_luciora_shader_codegen)
endif()
