set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/bin")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/bin")
set(LUCIORA_STATIC_CRT 0)
if(WIN32)
    list(APPEND luciora_warnings /wd4324 $<$<CXX_COMPILER_ID:MSVC>:/Zc:preprocessor>)
    set(platform_libraries dxgi user32)
else()
    option(LUCIORA_ENABLE_X11 "Enable Xlib Vulkan WSI support" ON)
    option(LUCIORA_ENABLE_WAYLAND "Enable Wayland Vulkan WSI support" ON)
    set(RADRAY_ENABLE_XCB OFF)
    set(RADRAY_ENABLE_XLIB ${LUCIORA_ENABLE_X11})
    set(RADRAY_ENABLE_WAYLAND ${LUCIORA_ENABLE_WAYLAND})
endif()

include(cmake/dependencies.cmake)
include(cmake/runtime.cmake)

set(LUCIORA_RADRAY_DIRTY 0)
set(LUCIORA_RADRAY_DIRTY_JSON false)
file(STRINGS include/luciora/gpu.h abi_define REGEX "^#define LUCIORA_GPU_ABI_VERSION [0-9]+u$")
string(REGEX MATCH "[0-9]+" LUCIORA_ABI_VERSION "${abi_define}")
luciora_build_id("rhi;${LUCIORA_ENABLE_X11};${LUCIORA_ENABLE_WAYLAND}"
    "${dependency_lock}"
    "${PROJECT_SOURCE_DIR}/native/luisa/CMakeLists.txt"
    "${PROJECT_SOURCE_DIR}/native/luisa/targets.cmake.in"
    "${PROJECT_SOURCE_DIR}/native/include/luciora/platform.h"
    "${PROJECT_SOURCE_DIR}/native/include/luciora/bridge.h")
string(SUBSTRING "${LUCIORA_BUILD_ID}" 0 16 compiler_id)
configure_file(cmake/build_info.h.in generated/luciora/build_info.h @ONLY)
configure_file(cmake/native-build.json.in bin/native-build.json @ONLY)

add_library(luciora_rhi_headers INTERFACE)
target_include_directories(luciora_rhi_headers INTERFACE include)
target_link_libraries(luciora_rhi_headers INTERFACE luciora_headers)

# Pure C++20 helpers shared by compiler and runtime without pulling RadRay or Luisa into either side.
add_library(luciora_common STATIC
    src/abi/sha256.cpp
    src/platform/filesystem.cpp)
target_compile_features(luciora_common PUBLIC cxx_std_20)
target_link_libraries(luciora_common PUBLIC luciora_rhi_headers)
target_compile_options(luciora_common PRIVATE ${luciora_warnings})

# Keep Luisa's EASTL, spdlog and bundled fmt definitions private inside a dedicated adapter DLL.
add_library(luciora-luisa-rt-adapter SHARED
    src/shader/luisa_compiler.cpp
    src/shader/luisa_dsl_compile.cpp
    src/shader/builtin_shader_common.cpp
    src/shader/builtin_output_shaders.cpp
    src/shader/builtin_terrain_shaders.cpp
    src/shader/modern_pipeline_shaders.cpp
    src/shader/spirv_reflection.cpp
    src/shader/spirv_dxil_translator.cpp)
target_compile_features(luciora-luisa-rt-adapter PUBLIC cxx_std_20)
target_compile_definitions(luciora-luisa-rt-adapter PRIVATE LUCIORA_LUISA_ADAPTER_EXPORTS)
target_include_directories(luciora-luisa-rt-adapter PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_link_libraries(luciora-luisa-rt-adapter PUBLIC luciora_rhi_headers PRIVATE luciora_common LuisaCompiler::luisa-compute-dsl LuisaCompiler::luisa-compute-xir
    LuisaCompiler::luisa-compute-ext-dxil-builder LuisaCompiler::luisa-compute-dxil-codegen LuisaCompiler::luisa-compute-spirv
    LuisaCompiler::SPIRV-Tools-opt)
target_compile_options(luciora-luisa-rt-adapter PRIVATE ${luciora_warnings}
    $<$<CXX_COMPILER_ID:GNU,Clang>:-Wno-dollar-in-identifier-extension>)
set_target_properties(luciora-luisa-rt-adapter PROPERTIES
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/lib"
    PDB_OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}")
if(NOT WIN32)
    set_target_properties(luciora-luisa-rt-adapter PROPERTIES
        BUILD_WITH_INSTALL_RPATH ON INSTALL_RPATH "$ORIGIN" CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
endif()

add_library(luciora_base STATIC
    src/abi/device_info.cpp
    src/abi/exception.cpp
    src/abi/resource_handles.cpp
    src/platform/native_surface.cpp
    src/platform/thread_sync.cpp
)
target_link_libraries(luciora_base PUBLIC luciora_rhi_headers luciora_common RadRay::runtime RadRay::gpu)
add_library(luciora_graph STATIC
    src/graph/buffer_pool.cpp
    src/graph/frame_readbacks.cpp
    src/graph/frame_plan.cpp
    src/graph/frame_upload.cpp
    src/graph/resource_uploads.cpp
    src/pipeline/pass_layout.cpp
    src/graph/timestamp_queries.cpp
)
target_link_libraries(luciora_graph PUBLIC luciora_base)
add_library(luciora_shader STATIC
    src/shader/immediate_pipeline.cpp
    src/shader/luisa_program.cpp
    src/shader/rhi_program.cpp
    src/shader/render_program.cpp
    src/shader/rhi_pipeline_library.cpp
)
target_link_libraries(luciora_shader PUBLIC luciora_graph PRIVATE luciora-luisa-rt-adapter)
add_library(luciora_world STATIC
    src/geometry/geometry_pool.cpp
    src/geometry/quad_indices.cpp
    src/geometry/static_geometry_registry.cpp
    src/pipeline/luisa_pass.cpp
    src/world/visible_scene.cpp
    src/world/world_renderer.cpp
    src/world/world_pipeline.cpp
    src/world/vanilla_world_pipeline.cpp
    src/world/modern_world_pipeline.cpp
    src/world/rigid_depth.cpp
    src/pipeline/immediate_draw.cpp
    src/tape/output_pass.cpp
    src/pipeline/immediate_pass.cpp
    src/pipeline/raster_records.cpp
)
target_link_libraries(luciora_world PUBLIC luciora_shader PRIVATE yyjson::yyjson)
add_library(luciora_tape STATIC
    src/tape/command_tape.cpp
)
target_link_libraries(luciora_tape PUBLIC luciora_world)
add_library(luciora_session STATIC
    src/session/batch_envelope.cpp
    src/session/frontend_resource_registry.cpp
    src/session/modular_frame_pipeline.cpp
    src/session/pending_resource_ops.cpp
    src/session/render_channel.cpp
    src/session/renderer.cpp
    src/session/renderer_frontend.cpp
    src/session/submission_tracker.cpp
)
target_link_libraries(luciora_session PUBLIC luciora_tape)
target_link_libraries(luciora_base PRIVATE ${platform_libraries})
foreach(layer base graph shader world tape session)
    target_compile_features(luciora_${layer} PUBLIC cxx_std_20)
    target_include_directories(luciora_${layer} PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
    target_compile_options(luciora_${layer} PRIVATE ${luciora_warnings})
endforeach()
add_library(luciora-runtime SHARED src/gpu.cpp include/luciora/gpu.h)
target_compile_features(luciora-runtime PRIVATE cxx_std_20)
target_include_directories(luciora-runtime PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_compile_definitions(luciora-runtime PRIVATE LUCIORA_RUNTIME_EXPORTS)
target_compile_options(luciora-runtime PRIVATE ${luciora_warnings})
target_link_libraries(luciora-runtime PRIVATE luciora_session RadRay::gpu_impl)
set_target_properties(luciora-runtime PROPERTIES
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/lib"
    PDB_OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}")

if(NOT WIN32)
    set_target_properties(luciora-runtime PROPERTIES BUILD_WITH_INSTALL_RPATH ON INSTALL_RPATH "$ORIGIN" C_VISIBILITY_PRESET hidden)
    target_link_options(luciora-runtime PRIVATE "LINKER:--version-script=${CMAKE_CURRENT_SOURCE_DIR}/cmake/luciora-runtime.map")
    set_property(TARGET luciora-runtime APPEND PROPERTY LINK_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/cmake/luciora-runtime.map")
endif()
set(wsi_definitions $<$<BOOL:${LUCIORA_ENABLE_X11}>:RADRAY_ENABLE_XLIB> $<$<BOOL:${LUCIORA_ENABLE_WAYLAND}>:RADRAY_ENABLE_WAYLAND>)
set_property(SOURCE src/platform/native_surface.cpp APPEND PROPERTY COMPILE_DEFINITIONS ${wsi_definitions})

add_executable(luciora_gpu_abi tests/gpu_abi.c)
target_compile_features(luciora_gpu_abi PRIVATE c_std_11)
target_link_libraries(luciora_gpu_abi PRIVATE luciora_rhi_headers luciora-runtime)
add_test(NAME gpu.abi COMMAND luciora_gpu_abi)

add_executable(luciora_visible_scene tests/visible_scene_test.cpp src/world/visible_scene.cpp src/geometry/quad_indices.cpp)
target_compile_features(luciora_visible_scene PRIVATE cxx_std_20)
target_link_libraries(luciora_visible_scene PRIVATE luciora_rhi_headers)
target_compile_options(luciora_visible_scene PRIVATE ${luciora_warnings})
add_test(NAME gpu.visible_scene COMMAND luciora_visible_scene)

foreach(test luisa_rhi spirv_dxil)
    add_executable(luciora_${test} tests/${test}.cpp)
    target_link_libraries(luciora_${test} PRIVATE luciora-luisa-rt-adapter LuisaCompiler::SPIRV-Tools)
    if(test STREQUAL "luisa_rhi")
        target_include_directories(luciora_luisa_rhi PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src/shader")
        target_link_libraries(luciora_luisa_rhi PRIVATE LuisaCompiler::luisa-compute-dsl)
        target_compile_options(luciora_luisa_rhi PRIVATE ${luciora_warnings}
            $<$<CXX_COMPILER_ID:GNU,Clang>:-Wno-dollar-in-identifier-extension>)
    else()
        target_compile_options(luciora_${test} PRIVATE ${luciora_warnings})
    endif()
    add_test(NAME gpu.${test} COMMAND luciora_${test})
endforeach()
