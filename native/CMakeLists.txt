cmake_minimum_required(VERSION 3.25)
project(LucioraRuntime VERSION 0.1.0 LANGUAGES C CXX)
option(LUCIORA_ENABLE_PROFILER "Enable on-demand Tracy instrumentation" OFF)
option(LUCIORA_BUILD_SHADER_TOOLS "Build the explicit offline shader pack compiler" OFF)
option(LUCIORA_BUILD_TESTS "Build native terrain parameter tests with prepared GTest" OFF)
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
    set(dxc_library bin/dxcompiler.dll)
    set(RADRAY_BUILD_SHADER_WORKER OFF)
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
    set(dxc_library lib/libdxcompiler.so)
    set(RADRAY_BUILD_SHADER_WORKER ON)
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
file(STRINGS "include/luciora/bridge.h" abi_define REGEX "^#define LC_ABI_VERSION [0-9]+u$")
string(REGEX MATCH "[0-9]+" LUCIORA_ABI_VERSION "${abi_define}")

get_filename_component(LUCIORA_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)
set(LUCIORA_MANAGED_RADRAY_DIR "${LUCIORA_ROOT}/external/RadRay")
set(RADRAY_SOURCE_DIR "${LUCIORA_MANAGED_RADRAY_DIR}" CACHE PATH "RadRay source checkout; defaults to the script-managed dependency")
get_filename_component(RADRAY_SOURCE_DIR "${RADRAY_SOURCE_DIR}" ABSOLUTE BASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")

if(NOT EXISTS "${RADRAY_SOURCE_DIR}/CMakeLists.txt" OR
   NOT EXISTS "${RADRAY_SOURCE_DIR}/modules/gpu/include/radray/gpu/types.h")
    message(FATAL_ERROR "RadRay source is missing at ${RADRAY_SOURCE_DIR}. Run: python ${LUCIORA_ROOT}/tools/fetch_radray.py restore. CMake never downloads dependencies.")
endif()

if(RADRAY_SOURCE_DIR STREQUAL LUCIORA_MANAGED_RADRAY_DIR)
    file(READ "${CMAKE_CURRENT_SOURCE_DIR}/radray.lock.json" LUCIORA_RADRAY_LOCK)
    string(JSON LUCIORA_RADRAY_COMMIT GET "${LUCIORA_RADRAY_LOCK}" commit)
    find_package(Git REQUIRED)
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" -C "${RADRAY_SOURCE_DIR}" rev-parse --verify HEAD
        RESULT_VARIABLE LUCIORA_RADRAY_GIT_RESULT
        OUTPUT_VARIABLE LUCIORA_RADRAY_HEAD
        OUTPUT_STRIP_TRAILING_WHITESPACE
    )
    if(NOT LUCIORA_RADRAY_GIT_RESULT EQUAL 0 OR
       NOT LUCIORA_RADRAY_HEAD STREQUAL LUCIORA_RADRAY_COMMIT)
        message(FATAL_ERROR "The managed RadRay revision differs from native/radray.lock.json. Run tools/fetch_radray.py restore explicitly.")
    endif()
else()
    message(STATUS "Using local RadRay source override: ${RADRAY_SOURCE_DIR}; the dependency lock is not enforced for this override.")
endif()

find_package(Git REQUIRED)
execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${RADRAY_SOURCE_DIR}" rev-parse HEAD
    RESULT_VARIABLE revision_result OUTPUT_VARIABLE LUCIORA_RADRAY_REVISION OUTPUT_STRIP_TRAILING_WHITESPACE)
execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${RADRAY_SOURCE_DIR}" status --porcelain --untracked-files=normal
    RESULT_VARIABLE status_result OUTPUT_VARIABLE radray_status OUTPUT_STRIP_TRAILING_WHITESPACE)
if(NOT revision_result EQUAL 0 OR NOT status_result EQUAL 0)
    message(FATAL_ERROR "Cannot record RadRay source identity.")
endif()
set(LUCIORA_RADRAY_DIRTY 0)
set(LUCIORA_RADRAY_DIRTY_JSON false)
if(radray_status)
    set(LUCIORA_RADRAY_DIRTY 1)
    set(LUCIORA_RADRAY_DIRTY_JSON true)
endif()
set(LUCIORA_TOOLCHAIN "${CMAKE_CXX_COMPILER_ID}-${CMAKE_CXX_COMPILER_VERSION}")
file(GLOB_RECURSE identity_files CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/include/*" "${CMAKE_CURRENT_SOURCE_DIR}/src/*" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/*"
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/*" "${RADRAY_SOURCE_DIR}/modules/*"
    "${RADRAY_SOURCE_DIR}/cmake/*" "${RADRAY_SOURCE_DIR}/tools/shader_worker/*")
list(APPEND identity_files "${CMAKE_CURRENT_LIST_FILE}" "${CMAKE_CURRENT_SOURCE_DIR}/CMakePresets.json"
    "${LUCIORA_ROOT}/tools/build_dependencies.py"
    "${CMAKE_CURRENT_SOURCE_DIR}/radray.lock.json" "${RADRAY_SOURCE_DIR}/CMakeLists.txt"
    "${RADRAY_SOURCE_DIR}/project_manifest.json")
if(EXISTS "${RADRAY_SOURCE_DIR}/project_manifest.lock.json")
    list(APPEND identity_files "${RADRAY_SOURCE_DIR}/project_manifest.lock.json")
endif()
list(SORT identity_files)
set(identity "${LUCIORA_PLATFORM};${LUCIORA_ENABLE_X11};${LUCIORA_ENABLE_WAYLAND};${LUCIORA_RADRAY_REVISION};${radray_status};${CMAKE_BUILD_TYPE};${LUCIORA_TOOLCHAIN};${LUCIORA_CRT};${CMAKE_CXX_FLAGS};${CMAKE_CXX_FLAGS_DEBUG};${CMAKE_CXX_FLAGS_RELEASE};${LUCIORA_ENABLE_PROFILER}")
foreach(source IN LISTS identity_files)
    file(SHA256 "${source}" source_hash)
    string(APPEND identity ";${source_hash}")
endforeach()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${identity_files})
string(SHA256 LUCIORA_BUILD_ID "${identity}")
get_filename_component(dxc_name "${dxc_library}" NAME)
configure_file(cmake/build_info.h.in generated/luciora/build_info.h @ONLY)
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
if(NOT RADRAY_DXC_ROOT)
    set(isolated_dxc "${LUCIORA_ROOT}/build/native-dependencies/${LUCIORA_PLATFORM}/SDKs/radray_dxc/extracted")
    if(EXISTS "${isolated_dxc}/${dxc_library}")
        set(RADRAY_DXC_ROOT "${isolated_dxc}")
    else()
        set(RADRAY_DXC_ROOT "${RADRAY_SOURCE_DIR}/SDKs/radray_dxc/extracted")
    endif()
endif()
configure_file("${RADRAY_DXC_ROOT}/${dxc_library}" "${CMAKE_CURRENT_BINARY_DIR}/bin/${dxc_name}" COPYONLY)
set(RADRAY_BUILD_SHADER_TOOLS OFF)
set(RADRAY_ENABLE_MIMALLOC ON)
set(RADRAY_ENABLE_PROFILER ${LUCIORA_ENABLE_PROFILER})
set(RADRAY_ENABLE_ZLIB OFF)
set(RADRAY_ENABLE_LIBPNG OFF)
set(RADRAY_ENABLE_LIBJPEG OFF)
set(RADRAY_ENABLE_AUTO_OPTIMIZATION OFF)
set(RADRAY_INSTALL OFF)

add_subdirectory("${RADRAY_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/radray" SYSTEM)
include(cmake/radray_gpu_upload.cmake)
luciora_patch_upload_barriers()
find_package(yyjson CONFIG REQUIRED)
if(TARGET radray_shader_worker)
    set(shader_worker_target radray_shader_worker)
    set_target_properties(${shader_worker_target} PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
endif()

if(NOT TARGET RadRay::runtime)
    message(FATAL_ERROR "RadRay::runtime is required. Use a RadRay checkout containing modules/runtime with -DRADRAY_SOURCE_DIR=<path>.")
endif()

add_library(luciora_base STATIC
    src/abi/device_info.cpp
    src/abi/exception.cpp
    src/abi/resource_handles.cpp
    src/platform/native_surface.cpp
    src/platform/thread_sync.cpp
)
target_link_libraries(luciora_base PUBLIC RadRay::runtime RadRay::shader)
add_library(luciora_graph STATIC
    src/graph/buffer_pool.cpp
    src/graph/frame_readbacks.cpp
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
    src/shader/lazy_shader_compiler.cpp
    src/shader/render_program.cpp
    src/shader/shader_pack_compiler.cpp
    src/shader/srp_shader_library.cpp
    src/shader/srp_shader_pack.cpp
)
target_link_libraries(luciora_shader PUBLIC luciora_graph)
add_library(luciora_world STATIC
    src/scene/geometry_pool.cpp
    src/scene/mesh_pass.cpp
    src/scene/static_geometry_registry.cpp
    src/scene/terrain_draw.cpp
    src/scene/world_color.cpp
    src/scene/terrain_feature.cpp
    src/scene/terrain_residency.cpp
    src/scene/world_features.cpp
    src/pipeline/data_driven_blit_pass.cpp
    src/pipeline/kernel_pass.cpp
    src/pipeline/immediate_draw.cpp
    src/tape/output_pass.cpp
    src/pipeline/immediate_pass.cpp
    src/pipeline/world_renderer.cpp
    src/pipeline/urp_diagnostic.cpp
    src/pipeline/urp_effects.cpp
    src/pipeline/urp_exposure.cpp
    src/pipeline/urp_atmosphere.cpp
    src/pipeline/urp_clusters.cpp
    src/pipeline/urp_history.cpp
    src/pipeline/urp_ripples.cpp
    src/pipeline/urp_indirect.cpp
    src/pipeline/urp_media.cpp
    src/pipeline/urp_motion.cpp
    src/pipeline/urp_visibility.cpp
    src/pipeline/urp_shadows.cpp
    src/pipeline/urp_world_renderer.cpp
    src/pipeline/world_renderer_registry.cpp
    src/pipeline/world_oit.cpp
    src/pipeline/vanilla_world_renderer.cpp
    src/pipeline/world_draw_list.cpp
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
    target_include_directories(luciora_${layer} PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include" PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
    target_compile_options(luciora_${layer} PRIVATE ${luciora_warnings})
    set_target_properties(luciora_${layer} PROPERTIES CXX_EXTENSIONS OFF CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
endforeach()
add_library(lucioraruntime SHARED src/bridge.cpp include/luciora/bridge.h)
target_compile_features(lucioraruntime PRIVATE cxx_std_20)
target_include_directories(lucioraruntime PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include" "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_compile_definitions(lucioraruntime PRIVATE LUCIORA_RUNTIME_EXPORTS)
target_compile_options(lucioraruntime PRIVATE ${luciora_warnings})
target_link_libraries(lucioraruntime PRIVATE luciora_session RadRay::gpu_impl)
set_target_properties(lucioraruntime PROPERTIES
    CXX_EXTENSIONS OFF
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
    PDB_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

if(NOT WIN32)
    set_target_properties(lucioraruntime PROPERTIES CXX_VISIBILITY_PRESET hidden C_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
    target_link_options(lucioraruntime PRIVATE "LINKER:--version-script=${CMAKE_CURRENT_SOURCE_DIR}/cmake/lucioraruntime.map")
    set_property(TARGET lucioraruntime APPEND PROPERTY LINK_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/cmake/lucioraruntime.map")
endif()
set(wsi_definitions $<$<BOOL:${LUCIORA_ENABLE_X11}>:RADRAY_ENABLE_XLIB> $<$<BOOL:${LUCIORA_ENABLE_WAYLAND}>:RADRAY_ENABLE_WAYLAND>)
set_property(SOURCE src/platform/native_surface.cpp APPEND PROPERTY COMPILE_DEFINITIONS ${wsi_definitions})
if(shader_worker_target)
    install(PROGRAMS "$<TARGET_FILE:${shader_worker_target}>" DESTINATION . COMPONENT runtime)
endif()
install(TARGETS lucioraruntime RUNTIME DESTINATION . COMPONENT runtime LIBRARY DESTINATION . COMPONENT runtime)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/bin/native-build.json" "${CMAKE_CURRENT_BINARY_DIR}/bin/${dxc_name}" DESTINATION . COMPONENT runtime)

add_library(luciora_queue_gate SHARED EXCLUDE_FROM_ALL tests/queue_gate.cpp)
target_compile_features(luciora_queue_gate PRIVATE cxx_std_20)
include(GenerateExportHeader)
generate_export_header(luciora_queue_gate)
target_include_directories(luciora_queue_gate PRIVATE include "${CMAKE_CURRENT_BINARY_DIR}")
target_compile_options(luciora_queue_gate PRIVATE ${luciora_warnings})
target_link_libraries(luciora_queue_gate PRIVATE RadRay::gpu)
set_target_properties(luciora_queue_gate PROPERTIES LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests" RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests")

if(LUCIORA_BUILD_TESTS)
    list(APPEND CMAKE_PREFIX_PATH "${RADRAY_SOURCE_DIR}/SDKs/googletest/${RADRAY_DEPENDENCY_TRIPLET}/${CMAKE_BUILD_TYPE}")
    find_package(GTest CONFIG REQUIRED)
    enable_testing()
    include(GoogleTest)
    add_executable(test_luciora_terrain
        "${RADRAY_SOURCE_DIR}/modules/runtime/tests/test_fakes.cpp"
        tests/test_terrain_draw.cpp
        tests/test_frame_packet.cpp
        tests/test_output_pass.cpp
        tests/test_kernel_pass.cpp)
    target_compile_features(test_luciora_terrain PRIVATE cxx_std_20)
    target_compile_definitions(test_luciora_terrain PRIVATE LUCIORA_SHADER_PACK_PATH="${LUCIORA_ROOT}/build/generated/shader-pack/assets/luciora/luciora/shaders/default.lcsp")
    target_include_directories(test_luciora_terrain PRIVATE include "${RADRAY_SOURCE_DIR}/modules/runtime/tests")
    target_compile_options(test_luciora_terrain PRIVATE ${luciora_warnings})
    target_link_libraries(test_luciora_terrain PRIVATE luciora_session RadRay::gpu_impl GTest::gtest)
    add_test(NAME luciora_generate_shader_pack
        COMMAND "${LUCIORA_ROOT}/${gradle_wrapper}" --offline generateShaderPack "-PradraySourceDir=${RADRAY_SOURCE_DIR}"
            "-PlucioraNativeToolchain=${host_toolchain}"
        WORKING_DIRECTORY "${LUCIORA_ROOT}")
    add_test(NAME luciora_mod_shader_compat
        COMMAND "${LUCIORA_ROOT}/${gradle_wrapper}" --offline nativeTestDebug --tests dev.luciora.bridge.NativeModShaderCompatTest
            "-Dluciora.rhi.validation=true" -x vulkanSurfaceTestDebug "-PradraySourceDir=${RADRAY_SOURCE_DIR}"
            "-PlucioraNativeToolchain=${host_toolchain}"
        WORKING_DIRECTORY "${LUCIORA_ROOT}")
    set_tests_properties(luciora_mod_shader_compat PROPERTIES FIXTURES_REQUIRED luciora_shader_pack)
    set_tests_properties(luciora_generate_shader_pack PROPERTIES FIXTURES_SETUP luciora_shader_pack)
    gtest_discover_tests(test_luciora_terrain PROPERTIES FIXTURES_REQUIRED luciora_shader_pack)
endif()

if(NOT LUCIORA_BUILD_SHADER_TOOLS)
    set(shader_tool_exclude EXCLUDE_FROM_ALL)
endif()
add_executable(luciora_shader_pack ${shader_tool_exclude} tools/shader_pack.cpp src/shader/pass_state.cpp src/shader/srp_shader_pack.cpp src/shader/shader_pack_compiler.cpp src/abi/exception.cpp)
target_include_directories(luciora_shader_pack PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(luciora_shader_pack PRIVATE RadRay::shader yyjson::yyjson)
target_compile_features(luciora_shader_pack PRIVATE cxx_std_20)
target_compile_options(luciora_shader_pack PRIVATE ${luciora_warnings})
set_target_properties(luciora_shader_pack PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
if(LUCIORA_BUILD_TESTS)
    # Kernel fixtures include production shaders transitively. The standalone
    # packer has no depfile, so invalidate on any shared URP include change.
    file(GLOB_RECURSE kernel_shaders CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/shaders/ui/*.hlsl"
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/urp/*.hlsl"
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/urp/*.hlsli"
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/common/*.hlsli")
    foreach(fixture IN ITEMS legacy scaled kernel)
        set(fixture_shaders)
        set(shader_id luciora:output)
        if(fixture STREQUAL "legacy")
            set(source output)
        else()
            set(source ${fixture})
            if(fixture STREQUAL "kernel")
                set(shader_id test:kernel)
                set(fixture_shaders ${kernel_shaders})
            endif()
        endif()
        set(pack "${CMAKE_CURRENT_BINARY_DIR}/generated/${fixture}_output.lcsp")
        add_custom_command(OUTPUT "${pack}"
            COMMAND luciora_shader_pack --root "${CMAKE_CURRENT_SOURCE_DIR}/tests/shaders"
                --include "${CMAKE_CURRENT_SOURCE_DIR}/shaders" --include "${RADRAY_SOURCE_DIR}/shaderlib"
                --descriptor "${CMAKE_CURRENT_SOURCE_DIR}/tests/shaders/ui/${source}.shader.json"
                --output "${pack}" --standalone ${shader_id}
            DEPENDS luciora_shader_pack ${shader_worker_target} "${CMAKE_CURRENT_BINARY_DIR}/bin/${dxc_name}"
                tests/shaders/ui/${source}.hlsl tests/shaders/ui/${source}.shader.json tests/shaders/ui/overlay.hlsl shaders/screen.hlsli
                ${fixture_shaders}
                "${RADRAY_SOURCE_DIR}/shaderlib/core/platform.hlsli"
                "${RADRAY_SOURCE_DIR}/shaderlib/core/pixel_local.hlsli"
            VERBATIM)
        add_custom_target(luciora_${fixture}_output DEPENDS "${pack}")
        add_dependencies(test_luciora_terrain luciora_${fixture}_output)
        string(TOUPPER "${fixture}" fixture_upper)
        target_compile_definitions(test_luciora_terrain PRIVATE LUCIORA_${fixture_upper}_OUTPUT_PATH="${pack}")
    endforeach()
    target_include_directories(test_luciora_terrain PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
endif()
