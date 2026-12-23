cmake_minimum_required(VERSION 3.25)
project(LucioraRuntime VERSION 0.1.0 LANGUAGES C CXX)
option(LUCIORA_ENABLE_PROFILER "Enable on-demand Tracy instrumentation" OFF)
set(LUCIORA_PROFILER_JSON false)
if(LUCIORA_ENABLE_PROFILER)
    set(LUCIORA_PROFILER_JSON true)
endif()

if(NOT CMAKE_BUILD_TYPE MATCHES "^(Debug|Release)$" OR CMAKE_CONFIGURATION_TYPES OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "Use a single-configuration x86_64 Debug/Release preset.")
endif()
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
if(WIN32 AND MSVC AND CMAKE_CXX_COMPILER_ARCHITECTURE_ID STREQUAL "x64")
    set(host_os windows)
    set(LUCIORA_STATIC_CRT 0)
    set(luciora_warnings /EHsc /W4 /wd4324 /permissive- $<$<CXX_COMPILER_ID:MSVC>:/Zc:preprocessor> /utf-8)
    set(platform_libraries dxgi user32)
    set(gradle_wrapper gradlew.bat)
    if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
        set(host_toolchain clang-cl)
    else()
        set(host_toolchain msvc)
    endif()
    if(CMAKE_BUILD_TYPE STREQUAL "Debug")
        set(LUCIORA_CRT MDd)
        set(expected_crt MultiThreadedDebugDLL)
    else()
        set(LUCIORA_CRT MD)
        set(expected_crt MultiThreadedDLL)
    endif()
    if(NOT CMAKE_MSVC_RUNTIME_LIBRARY STREQUAL expected_crt)
        message(FATAL_ERROR "Use the matching dynamic CRT preset for ${CMAKE_BUILD_TYPE}.")
    endif()
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64)$" AND CMAKE_CXX_COMPILER_ID MATCHES "^(GNU|Clang)$")
    set(host_os linux)
    set(LUCIORA_STATIC_CRT 0)
    set(LUCIORA_CRT gnu)
    set(luciora_warnings -Wall -Wextra -Wpedantic)
    set(gradle_wrapper gradlew)
    option(LUCIORA_ENABLE_X11 "Enable Xlib Vulkan WSI support" ON)
    option(LUCIORA_ENABLE_WAYLAND "Enable Wayland Vulkan WSI support" ON)
    set(RADRAY_ENABLE_XCB OFF)
    set(RADRAY_ENABLE_XLIB ${LUCIORA_ENABLE_X11})
    set(RADRAY_ENABLE_WAYLAND ${LUCIORA_ENABLE_WAYLAND})
    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        set(host_toolchain gcc)
    else()
        set(host_toolchain clang)
    endif()
else()
    message(FATAL_ERROR "Luciora requires Windows x64 (clang-cl/MSVC) or Linux x86_64 (GCC/Clang).")
endif()
set(LUCIORA_PLATFORM "${host_os}-x86_64")
file(STRINGS "include/luciora/gpu.h" abi_define REGEX "^#define LUCIORA_GPU_ABI_VERSION [0-9]+u$")
string(REGEX MATCH "[0-9]+" LUCIORA_ABI_VERSION "${abi_define}")
file(READ ../radray.lock.json lock)
string(JSON LUCIORA_RADRAY_REVISION GET "${lock}" commit)
set(LUCIORA_RADRAY_DIRTY 0)
set(LUCIORA_RADRAY_DIRTY_JSON false)
list(PREPEND CMAKE_PREFIX_PATH "${RADRAY_PREFIX}")
find_package(RadRay CONFIG REQUIRED COMPONENTS gpu_impl)
include(cmake/runtime.cmake)
file(READ ../luisa.lock.json luisa_lock)
string(JSON LUCIORA_LUISA_REVISION GET "${luisa_lock}" commit)
find_package(LuisaCompiler CONFIG REQUIRED)
if(NOT LuisaCompiler_REVISION STREQUAL LUCIORA_LUISA_REVISION OR NOT LuisaCompiler_CONFIGURATION STREQUAL CMAKE_BUILD_TYPE)
    message(FATAL_ERROR "LuisaCompiler revision or build configuration mismatch")
endif()
file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
foreach(lib IN LISTS LuisaCompiler_SHARED)
    get_target_property(path LuisaCompiler::${lib} IMPORTED_LOCATION)
    configure_file("${path}" "${CMAKE_BINARY_DIR}/bin/" COPYONLY)
endforeach()

find_package(yyjson CONFIG REQUIRED)
set(LUCIORA_TOOLCHAIN "${CMAKE_CXX_COMPILER_ID}-${CMAKE_CXX_COMPILER_VERSION}")
file(GLOB_RECURSE identity_files CONFIGURE_DEPENDS include/*.h src/*.cpp cmake/* ../luisa/*)
list(APPEND identity_files "${CMAKE_CURRENT_LIST_FILE}" "${CMAKE_CURRENT_SOURCE_DIR}/../include/luciora/platform.h" "${CMAKE_CURRENT_SOURCE_DIR}/../include/luciora/bridge.h")
list(SORT identity_files)
set(identity "${LUCIORA_PLATFORM};${LUCIORA_ENABLE_X11};${LUCIORA_ENABLE_WAYLAND};${LUCIORA_RADRAY_REVISION};${LUCIORA_LUISA_REVISION};${CMAKE_BUILD_TYPE};${LUCIORA_TOOLCHAIN};${LUCIORA_CRT};${CMAKE_CXX_FLAGS};${CMAKE_CXX_FLAGS_DEBUG};${CMAKE_CXX_FLAGS_RELEASE};${LUCIORA_ENABLE_PROFILER}")
foreach(source IN LISTS identity_files)
    file(SHA256 "${source}" source_hash)
    string(APPEND identity ";${source_hash}")
endforeach()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${identity_files})
string(SHA256 LUCIORA_BUILD_ID "${identity}")
string(SUBSTRING "${LUCIORA_BUILD_ID}" 0 16 compiler_id)
configure_file(cmake/build_info.h.in generated/luciora/build_info.h @ONLY)
configure_file(cmake/native-build.json.in bin/native-build.json @ONLY)

# Keep Luisa's EASTL, spdlog and bundled fmt definitions private.
add_library(luciora_compiler STATIC
    src/shader/dsl_rhi_intrinsics.cpp
    src/shader/builtin_output_shaders.cpp
    src/shader/builtin_terrain_shaders.cpp
    src/shader/world_cull.cpp
    src/shader/xir_rhi_compiler.cpp
    src/shader/xir_spirv_emitter.cpp
    src/shader/xir_dxil_emitter.cpp
    src/shader/spirv_reflection.cpp
    src/shader/spirv_dxil_translator.cpp)
target_include_directories(luciora_compiler PUBLIC include ../include)
target_compile_features(luciora_compiler PUBLIC cxx_std_20)
target_link_libraries(luciora_compiler PRIVATE LuisaCompiler::luisa-compute-dsl LuisaCompiler::luisa-compute-xir
    LuisaCompiler::luisa-compute-ext-dxil-builder LuisaCompiler::glslang LuisaCompiler::SPIRV-Tools-opt)
target_compile_options(luciora_compiler PRIVATE ${luciora_warnings})
set_target_properties(luciora_compiler PROPERTIES CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)

add_library(luciora_base STATIC
    src/abi/device_info.cpp
    src/abi/exception.cpp
    src/abi/resource_handles.cpp
    src/platform/native_surface.cpp
    src/platform/thread_sync.cpp
)
target_link_libraries(luciora_base PUBLIC RadRay::runtime RadRay::gpu)
add_library(luciora_graph STATIC
    src/graph/buffer_pool.cpp
    src/graph/frame_readbacks.cpp
    src/graph/frame_plan.cpp
    src/graph/frame_upload.cpp
    src/graph/urp_lighting.cpp
    src/graph/world_view_globals.cpp
    src/graph/resource_uploads.cpp
    src/pipeline/pass_layout.cpp
    src/graph/timestamp_queries.cpp
)
target_link_libraries(luciora_graph PUBLIC luciora_base)
add_library(luciora_shader STATIC
    src/shader/immediate_pipeline.cpp
    src/shader/pass_state.cpp
    src/shader/rhi_program.cpp
    src/shader/render_program.cpp
    src/shader/rhi_pipeline_library.cpp
)
target_link_libraries(luciora_shader PUBLIC luciora_graph PRIVATE luciora_compiler)
add_library(luciora_world STATIC
    src/geometry/geometry_pool.cpp
    src/geometry/mesh_pass.cpp
    src/geometry/static_geometry_registry.cpp
    src/geometry/terrain_draw.cpp
    src/geometry/world_color.cpp
    src/geometry/terrain_feature.cpp
    src/geometry/terrain_residency.cpp
    src/geometry/world_features.cpp
    src/pipeline/data_driven_blit_pass.cpp
    src/pipeline/kernel_pass.cpp
    src/world/visible_scene.cpp
    src/world/world_renderer.cpp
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
target_link_libraries(luciora_shader PRIVATE yyjson::yyjson)
foreach(layer base graph shader world tape session)
    target_compile_features(luciora_${layer} PUBLIC cxx_std_20)
    target_include_directories(luciora_${layer} PUBLIC include ../include PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
    target_compile_options(luciora_${layer} PRIVATE ${luciora_warnings})
    set_target_properties(luciora_${layer} PROPERTIES CXX_EXTENSIONS OFF CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
endforeach()
add_library(luciora-runtime SHARED src/gpu.cpp include/luciora/gpu.h)
target_compile_features(luciora-runtime PRIVATE cxx_std_20)
target_include_directories(luciora-runtime PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include" "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_compile_definitions(luciora-runtime PRIVATE LUCIORA_RUNTIME_EXPORTS)
target_compile_options(luciora-runtime PRIVATE ${luciora_warnings})
target_link_libraries(luciora-runtime PRIVATE luciora_session RadRay::gpu_impl)
set_target_properties(luciora-runtime PROPERTIES
    CXX_EXTENSIONS OFF
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
    PDB_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

if(NOT WIN32)
    set_target_properties(luciora-runtime PROPERTIES BUILD_WITH_INSTALL_RPATH ON INSTALL_RPATH "$ORIGIN" CXX_VISIBILITY_PRESET hidden C_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
    target_link_options(luciora-runtime PRIVATE "LINKER:--version-script=${CMAKE_CURRENT_SOURCE_DIR}/cmake/luciora-runtime.map")
    set_property(TARGET luciora-runtime APPEND PROPERTY LINK_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/cmake/luciora-runtime.map")
endif()
set(wsi_definitions $<$<BOOL:${LUCIORA_ENABLE_X11}>:RADRAY_ENABLE_XLIB> $<$<BOOL:${LUCIORA_ENABLE_WAYLAND}>:RADRAY_ENABLE_WAYLAND>)
set_property(SOURCE src/platform/native_surface.cpp APPEND PROPERTY COMPILE_DEFINITIONS ${wsi_definitions})
enable_testing()
add_executable(luciora_gpu_abi tests/gpu_abi.c)
target_compile_features(luciora_gpu_abi PRIVATE c_std_11)
target_include_directories(luciora_gpu_abi PRIVATE include ../include)
target_link_libraries(luciora_gpu_abi PRIVATE luciora-runtime)
set_target_properties(luciora_gpu_abi PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
add_test(NAME gpu.abi COMMAND luciora_gpu_abi)

add_executable(luciora_visible_scene tests/visible_scene_test.cpp src/world/visible_scene.cpp)
target_compile_features(luciora_visible_scene PRIVATE cxx_std_20)
target_include_directories(luciora_visible_scene PRIVATE include ../include)
target_compile_options(luciora_visible_scene PRIVATE ${luciora_warnings})
add_test(NAME gpu.visible_scene COMMAND luciora_visible_scene)

foreach(test xir_rhi spirv_dxil world_cull)
    add_executable(luciora_${test} tests/${test}.cpp)
    target_link_libraries(luciora_${test} PRIVATE luciora_compiler LuisaCompiler::SPIRV-Tools)
    if(test STREQUAL "xir_rhi")
        target_link_libraries(luciora_xir_rhi PRIVATE LuisaCompiler::luisa-compute-dsl)
    endif()
    target_compile_options(luciora_${test} PRIVATE ${luciora_warnings})
    set_target_properties(luciora_${test} PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
    add_test(NAME gpu.${test} COMMAND luciora_${test})
endforeach()
