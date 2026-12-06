cmake_minimum_required(VERSION 3.25)
project(RayniumRuntime VERSION 0.1.0 LANGUAGES C CXX)
option(RAYNIUM_ENABLE_PROFILER "Enable on-demand Tracy instrumentation" OFF)
option(RAYNIUM_BUILD_SHADER_TOOLS "Build the explicit offline shader pack compiler" OFF)
option(RAYNIUM_BUILD_TESTS "Build native terrain parameter tests with prepared GTest" OFF)
set(RAYNIUM_PROFILER_JSON false)
if(RAYNIUM_ENABLE_PROFILER)
    set(RAYNIUM_PROFILER_JSON true)
endif()

if(NOT CMAKE_BUILD_TYPE MATCHES "^(Debug|Release)$" OR CMAKE_CONFIGURATION_TYPES OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "Use a single-configuration x86_64 Debug/Release preset.")
endif()
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
if(WIN32 AND MSVC AND CMAKE_CXX_COMPILER_ARCHITECTURE_ID STREQUAL "x64")
    set(host_os windows)
    set(RAYNIUM_STATIC_CRT 0)
    set(raynium_warnings /EHsc /W4 /wd4324 /permissive- $<$<CXX_COMPILER_ID:MSVC>:/Zc:preprocessor> /utf-8)
    set(platform_libraries dxgi user32)
    set(dxc_library bin/dxcompiler.dll)
    set(gradle_wrapper gradlew.bat)
    if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
        set(host_toolchain clang-cl)
    else()
        set(host_toolchain msvc)
    endif()
    if(CMAKE_BUILD_TYPE STREQUAL "Debug")
        set(RAYNIUM_CRT MDd)
        set(expected_crt MultiThreadedDebugDLL)
    else()
        set(RAYNIUM_CRT MD)
        set(expected_crt MultiThreadedDLL)
    endif()
    if(NOT CMAKE_MSVC_RUNTIME_LIBRARY STREQUAL expected_crt)
        message(FATAL_ERROR "Use the matching dynamic CRT preset for ${CMAKE_BUILD_TYPE}.")
    endif()
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64)$" AND CMAKE_CXX_COMPILER_ID MATCHES "^(GNU|Clang)$")
    set(host_os linux)
    set(RAYNIUM_STATIC_CRT 0)
    set(RAYNIUM_CRT gnu)
    set(raynium_warnings -Wall -Wextra -Wpedantic)
    set(dxc_library lib/libdxcompiler.so)
    set(gradle_wrapper gradlew)
    option(RAYNIUM_ENABLE_X11 "Enable Xlib Vulkan WSI support" ON)
    option(RAYNIUM_ENABLE_WAYLAND "Enable Wayland Vulkan WSI support" ON)
    set(RADRAY_ENABLE_XCB OFF)
    set(RADRAY_ENABLE_XLIB ${RAYNIUM_ENABLE_X11})
    set(RADRAY_ENABLE_WAYLAND ${RAYNIUM_ENABLE_WAYLAND})
    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        set(host_toolchain gcc)
    else()
        set(host_toolchain clang)
    endif()
else()
    message(FATAL_ERROR "Raynium requires Windows x64 (clang-cl/MSVC) or Linux x86_64 (GCC/Clang).")
endif()
set(RAYNIUM_PLATFORM "${host_os}-x86_64")
file(STRINGS "include/raynium/bridge.h" abi_define REGEX "^#define RN_ABI_VERSION [0-9]+u$")
string(REGEX MATCH "[0-9]+" RAYNIUM_ABI_VERSION "${abi_define}")

get_filename_component(RAYNIUM_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)
set(RAYNIUM_MANAGED_RADRAY_DIR "${RAYNIUM_ROOT}/external/RadRay")
set(RADRAY_SOURCE_DIR "${RAYNIUM_MANAGED_RADRAY_DIR}" CACHE PATH "RadRay source checkout; defaults to the script-managed dependency")
get_filename_component(RADRAY_SOURCE_DIR "${RADRAY_SOURCE_DIR}" ABSOLUTE BASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")

if(NOT EXISTS "${RADRAY_SOURCE_DIR}/CMakeLists.txt" OR
   NOT EXISTS "${RADRAY_SOURCE_DIR}/modules/gpu/include/radray/gpu/types.h")
    message(FATAL_ERROR "RadRay source is missing at ${RADRAY_SOURCE_DIR}. Run: python ${RAYNIUM_ROOT}/tools/fetch_radray.py restore. CMake never downloads dependencies.")
endif()

if(RADRAY_SOURCE_DIR STREQUAL RAYNIUM_MANAGED_RADRAY_DIR)
    file(READ "${CMAKE_CURRENT_SOURCE_DIR}/radray.lock.json" RAYNIUM_RADRAY_LOCK)
    string(JSON RAYNIUM_RADRAY_COMMIT GET "${RAYNIUM_RADRAY_LOCK}" commit)
    find_package(Git REQUIRED)
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" -C "${RADRAY_SOURCE_DIR}" rev-parse --verify HEAD
        RESULT_VARIABLE RAYNIUM_RADRAY_GIT_RESULT
        OUTPUT_VARIABLE RAYNIUM_RADRAY_HEAD
        OUTPUT_STRIP_TRAILING_WHITESPACE
    )
    if(NOT RAYNIUM_RADRAY_GIT_RESULT EQUAL 0 OR
       NOT RAYNIUM_RADRAY_HEAD STREQUAL RAYNIUM_RADRAY_COMMIT)
        message(FATAL_ERROR "The managed RadRay revision differs from native/radray.lock.json. Run tools/fetch_radray.py restore explicitly.")
    endif()
else()
    message(STATUS "Using local RadRay source override: ${RADRAY_SOURCE_DIR}; the dependency lock is not enforced for this override.")
endif()

find_package(Git REQUIRED)
execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${RADRAY_SOURCE_DIR}" rev-parse HEAD
    RESULT_VARIABLE revision_result OUTPUT_VARIABLE RAYNIUM_RADRAY_REVISION OUTPUT_STRIP_TRAILING_WHITESPACE)
execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${RADRAY_SOURCE_DIR}" status --porcelain --untracked-files=normal
    RESULT_VARIABLE status_result OUTPUT_VARIABLE radray_status OUTPUT_STRIP_TRAILING_WHITESPACE)
if(NOT revision_result EQUAL 0 OR NOT status_result EQUAL 0)
    message(FATAL_ERROR "Cannot record RadRay source identity.")
endif()
set(RAYNIUM_RADRAY_DIRTY 0)
set(RAYNIUM_RADRAY_DIRTY_JSON false)
if(radray_status)
    set(RAYNIUM_RADRAY_DIRTY 1)
    set(RAYNIUM_RADRAY_DIRTY_JSON true)
endif()
set(RAYNIUM_TOOLCHAIN "${CMAKE_CXX_COMPILER_ID}-${CMAKE_CXX_COMPILER_VERSION}")
file(GLOB_RECURSE identity_files CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/include/*" "${CMAKE_CURRENT_SOURCE_DIR}/src/*" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/*"
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/*" "${RADRAY_SOURCE_DIR}/modules/*"
    "${RADRAY_SOURCE_DIR}/cmake/*" "${RADRAY_SOURCE_DIR}/tools/shader_worker/*")
list(APPEND identity_files "${CMAKE_CURRENT_LIST_FILE}" "${CMAKE_CURRENT_SOURCE_DIR}/CMakePresets.json"
    "${RAYNIUM_ROOT}/tools/build_dependencies.py"
    "${CMAKE_CURRENT_SOURCE_DIR}/radray.lock.json" "${RADRAY_SOURCE_DIR}/CMakeLists.txt"
    "${RADRAY_SOURCE_DIR}/project_manifest.json")
if(EXISTS "${RADRAY_SOURCE_DIR}/project_manifest.lock.json")
    list(APPEND identity_files "${RADRAY_SOURCE_DIR}/project_manifest.lock.json")
endif()
list(SORT identity_files)
set(identity "${RAYNIUM_PLATFORM};${RAYNIUM_ENABLE_X11};${RAYNIUM_ENABLE_WAYLAND};${RAYNIUM_RADRAY_REVISION};${radray_status};${CMAKE_BUILD_TYPE};${RAYNIUM_TOOLCHAIN};${RAYNIUM_CRT};${CMAKE_CXX_FLAGS};${CMAKE_CXX_FLAGS_DEBUG};${CMAKE_CXX_FLAGS_RELEASE};${RAYNIUM_ENABLE_PROFILER}")
foreach(source IN LISTS identity_files)
    file(SHA256 "${source}" source_hash)
    string(APPEND identity ";${source_hash}")
endforeach()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${identity_files})
string(SHA256 RAYNIUM_BUILD_ID "${identity}")
get_filename_component(dxc_name "${dxc_library}" NAME)
configure_file(cmake/build_info.h.in generated/raynium/build_info.h @ONLY)
configure_file(cmake/native-build.json.in bin/native-build.json @ONLY)

# RadRay finds prepared packages; this host never fetches or builds third-party dependencies.
set(RADRAY_BUILD_TESTS OFF)
set(RADRAY_BUILD_EXAMPLES OFF)
set(RADRAY_BUILD_BENCHMARKS OFF)
set(RADRAY_BUILD_COMPILE_COMMANDS OFF)
set(RADRAY_BUILD_WINDOW OFF)
set(RADRAY_BUILD_GPU_IMPL ON)
set(RADRAY_BUILD_RUNTIME ON)
set(RADRAY_ENABLE_NVAPI ${WIN32})
set(RADRAY_ENABLE_D3D12 ${WIN32})
set(RADRAY_ENABLE_VULKAN ON)
set(RADRAY_BUILD_SHADER ON)
set(RADRAY_BUILD_SHADER_WORKER ON)
if(NOT RADRAY_DXC_ROOT)
    set(isolated_dxc "${RAYNIUM_ROOT}/build/native-dependencies/${RAYNIUM_PLATFORM}/SDKs/radray_dxc/extracted")
    if(EXISTS "${isolated_dxc}/${dxc_library}")
        set(RADRAY_DXC_ROOT "${isolated_dxc}")
    else()
        set(RADRAY_DXC_ROOT "${RADRAY_SOURCE_DIR}/SDKs/radray_dxc/extracted")
    endif()
endif()
configure_file("${RADRAY_DXC_ROOT}/${dxc_library}" "${CMAKE_CURRENT_BINARY_DIR}/bin/${dxc_name}" COPYONLY)
set(RADRAY_BUILD_SHADER_TOOLS OFF)
set(RADRAY_ENABLE_MIMALLOC ON)
set(RADRAY_ENABLE_PROFILER ${RAYNIUM_ENABLE_PROFILER})
set(RADRAY_ENABLE_ZLIB OFF)
set(RADRAY_ENABLE_LIBPNG OFF)
set(RADRAY_ENABLE_LIBJPEG OFF)
set(RADRAY_ENABLE_AUTO_OPTIMIZATION OFF)
set(RADRAY_INSTALL OFF)

add_subdirectory("${RADRAY_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/radray" SYSTEM)
find_package(yyjson CONFIG REQUIRED)
set_target_properties(radray_shader_worker PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")

if(NOT TARGET RadRay::runtime)
    message(FATAL_ERROR "RadRay::runtime is required. Use a RadRay checkout containing modules/runtime with -DRADRAY_SOURCE_DIR=<path>.")
endif()

add_library(raynium_base STATIC
    src/abi/device_info.cpp
    src/abi/exception.cpp
    src/abi/resource_handles.cpp
    src/platform/native_surface.cpp
    src/platform/thread_sync.cpp
)
target_link_libraries(raynium_base PUBLIC RadRay::runtime RadRay::shader)
add_library(raynium_graph STATIC
    src/graph/buffer_pool.cpp
    src/graph/frame_readbacks.cpp
    src/graph/frame_upload.cpp
    src/graph/resource_uploads.cpp
    src/graph/timestamp_queries.cpp
)
target_link_libraries(raynium_graph PUBLIC raynium_base)
add_library(raynium_shader STATIC
    src/shader/immediate_pipeline.cpp
    src/shader/lazy_shader_compiler.cpp
    src/shader/render_program.cpp
    src/shader/shader_pack_compiler.cpp
    src/shader/srp_shader_library.cpp
    src/shader/srp_shader_pack.cpp
)
target_link_libraries(raynium_shader PUBLIC raynium_graph)
add_library(raynium_world STATIC
    src/scene/mesh_pass.cpp
    src/scene/static_geometry_registry.cpp
    src/scene/terrain_draw.cpp
    src/scene/terrain_feature.cpp
    src/scene/terrain_residency.cpp
    src/scene/world_features.cpp
    src/pipeline/data_driven_blit_pass.cpp
    src/pipeline/frame_blackboard.cpp
    src/pipeline/immediate_draw.cpp
    src/pipeline/immediate_pass.cpp
    src/pipeline/scriptable_renderer.cpp
    src/pipeline/test_urp_renderer.cpp
    src/pipeline/vanilla_oit_feature.cpp
    src/pipeline/vanilla_renderer.cpp
    src/pipeline/world_draw_list.cpp
)
target_link_libraries(raynium_world PUBLIC raynium_shader)
add_library(raynium_tape STATIC
    src/tape/command_tape.cpp
    src/tape/output_pass.cpp
)
target_link_libraries(raynium_tape PUBLIC raynium_world)
add_library(raynium_session STATIC
    src/session/batch_envelope.cpp
    src/session/frontend_resource_registry.cpp
    src/session/modular_frame_pipeline.cpp
    src/session/pending_resource_ops.cpp
    src/session/render_channel.cpp
    src/session/renderer.cpp
    src/session/renderer_frontend.cpp
    src/session/submission_tracker.cpp
)
target_link_libraries(raynium_session PUBLIC raynium_tape)
target_link_libraries(raynium_base PRIVATE ${platform_libraries})
target_link_libraries(raynium_shader PRIVATE yyjson::yyjson)
foreach(layer base graph shader world tape session)
    target_compile_features(raynium_${layer} PUBLIC cxx_std_20)
    target_include_directories(raynium_${layer} PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include" PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
    target_compile_options(raynium_${layer} PRIVATE ${raynium_warnings})
    set_target_properties(raynium_${layer} PROPERTIES CXX_EXTENSIONS OFF CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
endforeach()
add_library(rayniumruntime SHARED src/bridge.cpp include/raynium/bridge.h)
add_dependencies(rayniumruntime radray_shader_worker)
target_compile_features(rayniumruntime PRIVATE cxx_std_20)
target_include_directories(rayniumruntime PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include" "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_compile_definitions(rayniumruntime PRIVATE RAYNIUM_RUNTIME_EXPORTS)
target_compile_options(rayniumruntime PRIVATE ${raynium_warnings})
target_link_libraries(rayniumruntime PRIVATE raynium_session)
set_target_properties(rayniumruntime PROPERTIES
    CXX_EXTENSIONS OFF
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
    PDB_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

if(NOT WIN32)
    set_target_properties(rayniumruntime PROPERTIES CXX_VISIBILITY_PRESET hidden C_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
    target_link_options(rayniumruntime PRIVATE "LINKER:--version-script=${CMAKE_CURRENT_SOURCE_DIR}/cmake/rayniumruntime.map")
    set_property(TARGET rayniumruntime APPEND PROPERTY LINK_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/cmake/rayniumruntime.map")
endif()
set(wsi_definitions $<$<BOOL:${RAYNIUM_ENABLE_X11}>:RADRAY_ENABLE_XLIB> $<$<BOOL:${RAYNIUM_ENABLE_WAYLAND}>:RADRAY_ENABLE_WAYLAND>)
set_property(SOURCE src/platform/native_surface.cpp APPEND PROPERTY COMPILE_DEFINITIONS ${wsi_definitions})
install(PROGRAMS "$<TARGET_FILE:radray_shader_worker>" DESTINATION . COMPONENT runtime)
install(TARGETS rayniumruntime RUNTIME DESTINATION . COMPONENT runtime LIBRARY DESTINATION . COMPONENT runtime)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/bin/native-build.json" "${CMAKE_CURRENT_BINARY_DIR}/bin/${dxc_name}" DESTINATION . COMPONENT runtime)

add_library(raynium_queue_gate SHARED EXCLUDE_FROM_ALL tests/queue_gate.cpp)
target_compile_features(raynium_queue_gate PRIVATE cxx_std_20)
include(GenerateExportHeader)
generate_export_header(raynium_queue_gate)
target_include_directories(raynium_queue_gate PRIVATE include "${CMAKE_CURRENT_BINARY_DIR}")
target_compile_options(raynium_queue_gate PRIVATE ${raynium_warnings})
target_link_libraries(raynium_queue_gate PRIVATE RadRay::gpu)
set_target_properties(raynium_queue_gate PROPERTIES LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests" RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests")

if(RAYNIUM_BUILD_TESTS)
    list(APPEND CMAKE_PREFIX_PATH "${RADRAY_SOURCE_DIR}/SDKs/googletest/${RADRAY_DEPENDENCY_TRIPLET}/${CMAKE_BUILD_TYPE}")
    find_package(GTest CONFIG REQUIRED)
    enable_testing()
    include(GoogleTest)
    add_executable(test_raynium_terrain
        "${RADRAY_SOURCE_DIR}/modules/runtime/tests/test_fakes.cpp"
        tests/test_terrain_draw.cpp
        tests/test_frame_packet.cpp
        tests/test_output_pass.cpp)
    target_compile_features(test_raynium_terrain PRIVATE cxx_std_20)
    target_compile_definitions(test_raynium_terrain PRIVATE RAYNIUM_SHADER_PACK_PATH="${RAYNIUM_ROOT}/build/generated/shader-pack/assets/raynium/raynium/shaders/default.rnsp")
    target_include_directories(test_raynium_terrain PRIVATE include "${RADRAY_SOURCE_DIR}/modules/runtime/tests")
    target_compile_options(test_raynium_terrain PRIVATE ${raynium_warnings})
    target_link_libraries(test_raynium_terrain PRIVATE raynium_session GTest::gtest)
    add_test(NAME raynium_generate_shader_pack
        COMMAND "${RAYNIUM_ROOT}/${gradle_wrapper}" generateShaderPack "-PradraySourceDir=${RADRAY_SOURCE_DIR}"
            "-PrayniumNativeToolchain=${host_toolchain}"
        WORKING_DIRECTORY "${RAYNIUM_ROOT}")
    add_test(NAME raynium_mod_shader_compat
        COMMAND "${RAYNIUM_ROOT}/${gradle_wrapper}" nativeTestDebug --tests dev.raynium.bridge.NativeModShaderCompatTest
            "-Draynium.rhi.validation=true" -x vulkanSurfaceTestDebug "-PradraySourceDir=${RADRAY_SOURCE_DIR}"
            "-PrayniumNativeToolchain=${host_toolchain}"
        WORKING_DIRECTORY "${RAYNIUM_ROOT}")
    set_tests_properties(raynium_mod_shader_compat PROPERTIES FIXTURES_REQUIRED raynium_shader_pack)
    set_tests_properties(raynium_generate_shader_pack PROPERTIES FIXTURES_SETUP raynium_shader_pack)
    gtest_discover_tests(test_raynium_terrain PROPERTIES FIXTURES_REQUIRED raynium_shader_pack)
endif()

if(NOT RAYNIUM_BUILD_SHADER_TOOLS)
    set(shader_tool_exclude EXCLUDE_FROM_ALL)
endif()
add_executable(raynium_shader_pack ${shader_tool_exclude} tools/shader_pack.cpp src/shader/srp_shader_pack.cpp src/shader/shader_pack_compiler.cpp src/abi/exception.cpp)
target_include_directories(raynium_shader_pack PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(raynium_shader_pack PRIVATE RadRay::shader yyjson::yyjson)
target_compile_features(raynium_shader_pack PRIVATE cxx_std_20)
target_compile_options(raynium_shader_pack PRIVATE ${raynium_warnings})
set_target_properties(raynium_shader_pack PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
if(RAYNIUM_BUILD_TESTS)
    set(legacy_output "${CMAKE_CURRENT_BINARY_DIR}/generated/legacy_output.rnsp")
    add_custom_command(OUTPUT "${legacy_output}"
        COMMAND raynium_shader_pack --root "${CMAKE_CURRENT_SOURCE_DIR}/tests/shaders"
            --include "${CMAKE_CURRENT_SOURCE_DIR}/shaders" --include "${RADRAY_SOURCE_DIR}/shaderlib"
            --descriptor "${CMAKE_CURRENT_SOURCE_DIR}/shaders/ui/output.shader.json"
            --output "${legacy_output}" --standalone raynium:output
        DEPENDS raynium_shader_pack radray_shader_worker tests/shaders/ui/output.hlsl
            shaders/ui/output.shader.json shaders/screen.hlsli "${RADRAY_SOURCE_DIR}/shaderlib/core/platform.hlsli"
        VERBATIM)
    add_custom_target(raynium_legacy_output DEPENDS "${legacy_output}")
    add_dependencies(test_raynium_terrain raynium_legacy_output)
    target_compile_definitions(test_raynium_terrain PRIVATE
        RAYNIUM_LEGACY_OUTPUT_PATH="${legacy_output}")
    target_include_directories(test_raynium_terrain PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
endif()
