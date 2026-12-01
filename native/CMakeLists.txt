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
    set(RAYNIUM_STATIC_CRT 1)
    set(raynium_warnings /EHsc /W4 /wd4324 /permissive- /Zc:preprocessor /utf-8)
    set(platform_libraries dxgi user32)
    set(dxc_library bin/dxcompiler.dll)
    set(gradle_wrapper gradlew.bat)
    if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
        set(host_toolchain clang-cl)
        set(dependency_triplet_prefix windows-x64-clangcl)
    else()
        set(host_toolchain msvc)
        set(dependency_triplet_prefix windows-x64-msvc)
    endif()
    if(CMAKE_BUILD_TYPE STREQUAL "Debug")
        set(RAYNIUM_CRT MTd)
        set(dependency_prefix "${dependency_triplet_prefix}-mtd")
        if(NOT CMAKE_MSVC_RUNTIME_LIBRARY STREQUAL "MultiThreadedDebug" OR RADRAY_DEPENDENCY_TRIPLET)
            message(FATAL_ERROR "Windows Debug requires the /MTd preset and dedicated dependency prefix.")
        endif()
    else()
        set(RAYNIUM_CRT MT)
        if(NOT CMAKE_MSVC_RUNTIME_LIBRARY STREQUAL "MultiThreaded" OR NOT RADRAY_DEPENDENCY_TRIPLET STREQUAL "${dependency_triplet_prefix}-staticcrt")
            message(FATAL_ERROR "Windows Release requires the matching /MT staticcrt preset.")
        endif()
    endif()
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64)$" AND CMAKE_CXX_COMPILER_ID MATCHES "^(GNU|Clang)$")
    set(host_os linux)
    set(RAYNIUM_STATIC_CRT 0)
    set(RAYNIUM_CRT gnu)
    set(raynium_warnings -Wall -Wextra -Wpedantic)
    set(dxc_library lib/libdxcompiler.so)
    set(gradle_wrapper gradlew)
    option(RAYNIUM_ENABLE_X11 "Enable X11 (XCB) Vulkan WSI support" ON)
    option(RAYNIUM_ENABLE_WAYLAND "Enable Wayland Vulkan WSI support" ON)
    set(RADRAY_ENABLE_X11 ${RAYNIUM_ENABLE_X11})
    set(RADRAY_ENABLE_WAYLAND ${RAYNIUM_ENABLE_WAYLAND})
    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        set(host_toolchain gcc)
        add_compile_options(-fno-gnu-unique)
    else()
        set(host_toolchain clang)
    endif()
    set(dependency_prefix "linux-x64-${host_toolchain}/${CMAKE_BUILD_TYPE}")
else()
    message(FATAL_ERROR "Raynium requires Windows x64 (clang-cl/MSVC) or Linux x86_64 (GCC/Clang).")
endif()
set(RAYNIUM_PLATFORM "${host_os}-x86_64")
file(STRINGS "include/raynium/bridge.h" abi_define REGEX "^#define RN_ABI_VERSION [0-9]+u$")
string(REGEX MATCH "[0-9]+" RAYNIUM_ABI_VERSION "${abi_define}")

get_filename_component(RAYNIUM_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)
if(RAYNIUM_ENABLE_PROFILER)
    set(Tracy_DIR "${RAYNIUM_ROOT}/build/native-dependencies/tracy/${RAYNIUM_PLATFORM}/${host_toolchain}/${CMAKE_BUILD_TYPE}/sdk/lib/cmake/Tracy")
    if(NOT EXISTS "${Tracy_DIR}/TracyConfig.cmake")
        message(FATAL_ERROR "Prepare DLL-safe Tracy explicitly: python tools/build_dependencies.py --config ${CMAKE_BUILD_TYPE} --toolchain ${host_toolchain} --profiler-only")
    endif()
endif()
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
if(dependency_prefix)
    set(dependency_root "${RAYNIUM_ROOT}/build/native-dependencies/${dependency_prefix}")
    set(dependency_stamp "${dependency_root}/dependency-build.json")
    if(NOT EXISTS "${dependency_stamp}")
        message(FATAL_ERROR "Prepare dependencies: python tools/build_dependencies.py --config ${CMAKE_BUILD_TYPE} --toolchain ${host_toolchain}")
    endif()
    file(READ "${dependency_stamp}" identity)
    file(READ "${CMAKE_CURRENT_SOURCE_DIR}/dependencies.json" recipe)
    foreach(key IN ITEMS platform configuration crt radrayCommit toolchain pic)
        string(JSON stamp_${key} GET "${identity}" ${key})
    endforeach()
    if(NOT stamp_platform STREQUAL RAYNIUM_PLATFORM OR NOT stamp_configuration STREQUAL CMAKE_BUILD_TYPE OR
       NOT stamp_crt STREQUAL RAYNIUM_CRT OR NOT stamp_toolchain STREQUAL host_toolchain OR
       NOT stamp_radrayCommit STREQUAL RAYNIUM_RADRAY_REVISION OR (NOT WIN32 AND NOT stamp_pic))
        message(FATAL_ERROR "Dependency build identity mismatch. Rebuild ${dependency_root} with tools/build_dependencies.py.")
    endif()
    string(JSON expected GET "${recipe}" packages)
    string(JSON count LENGTH "${recipe}" platformPackages ${host_os})
    if(count GREATER 0)
        math(EXPR last "${count} - 1")
        foreach(i RANGE ${last})
            string(JSON name GET "${recipe}" platformPackages ${host_os} ${i})
            string(JSON end LENGTH "${expected}")
            string(JSON expected SET "${expected}" ${end} "\"${name}\"")
        endforeach()
    endif()
    string(JSON actual GET "${identity}" packages)
    string(JSON matches EQUAL "${actual}" "${expected}")
    if(NOT matches)
        message(FATAL_ERROR "Dependency package list differs from native/dependencies.json")
    endif()
    string(JSON count LENGTH "${actual}")
    math(EXPR last "${count} - 1")
    foreach(i RANGE ${last})
        string(JSON package GET "${actual}" ${i})
        list(PREPEND CMAKE_PREFIX_PATH "${dependency_root}/sdk/${package}")
    endforeach()
endif()
set(managed_reflect "${RAYNIUM_ROOT}/external/SPIRV-Reflect")
set(RAYNIUM_SPIRV_REFLECT_SOURCE "${managed_reflect}" CACHE PATH "SPIRV-Reflect source checkout")
if(NOT EXISTS "${RAYNIUM_SPIRV_REFLECT_SOURCE}/spirv_reflect.c")
    message(FATAL_ERROR "Restore SPIRV-Reflect explicitly with tools/fetch_spirv_reflect.py restore")
endif()
if(RAYNIUM_SPIRV_REFLECT_SOURCE STREQUAL managed_reflect)
    file(READ "${CMAKE_CURRENT_SOURCE_DIR}/spirv-reflect.lock.json" reflect_lock)
    string(JSON revision GET "${reflect_lock}" commit)
    execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${managed_reflect}" rev-parse --verify HEAD
        OUTPUT_VARIABLE head OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
    if(NOT head STREQUAL revision)
        message(FATAL_ERROR "SPIRV-Reflect differs from its lock. Run tools/fetch_spirv_reflect.py restore")
    endif()
else()
    message(STATUS "Using local SPIRV-Reflect source override: ${RAYNIUM_SPIRV_REFLECT_SOURCE}")
endif()
file(GLOB_RECURSE identity_files CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/include/*" "${CMAKE_CURRENT_SOURCE_DIR}/src/*" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/*"
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/*" "${RADRAY_SOURCE_DIR}/modules/*"
    "${RADRAY_SOURCE_DIR}/cmake/*")
list(APPEND identity_files "${RAYNIUM_SPIRV_REFLECT_SOURCE}/spirv_reflect.c"
    "${RAYNIUM_SPIRV_REFLECT_SOURCE}/spirv_reflect.h" "${RAYNIUM_SPIRV_REFLECT_SOURCE}/include/spirv/unified1/spirv.h"
    "${CMAKE_CURRENT_LIST_FILE}" "${CMAKE_CURRENT_SOURCE_DIR}/CMakePresets.json"
    "${CMAKE_CURRENT_SOURCE_DIR}/spirv-reflect.lock.json" "${CMAKE_CURRENT_SOURCE_DIR}/dependencies.json"
    "${RAYNIUM_ROOT}/tools/build_dependencies.py"
    "${CMAKE_CURRENT_SOURCE_DIR}/radray.lock.json" "${RADRAY_SOURCE_DIR}/CMakeLists.txt"
    "${RADRAY_SOURCE_DIR}/project_manifest.json")
if(EXISTS "${RADRAY_SOURCE_DIR}/project_manifest.lock.json")
    list(APPEND identity_files "${RADRAY_SOURCE_DIR}/project_manifest.lock.json")
endif()
if(dependency_prefix)
    list(APPEND identity_files "${dependency_stamp}")
endif()
list(SORT identity_files)
set(identity "${RAYNIUM_PLATFORM};${RAYNIUM_ENABLE_X11};${RAYNIUM_ENABLE_WAYLAND};${RAYNIUM_RADRAY_REVISION};${radray_status};${CMAKE_BUILD_TYPE};${RAYNIUM_TOOLCHAIN};${RAYNIUM_CRT};${CMAKE_CXX_FLAGS};${CMAKE_CXX_FLAGS_DEBUG};${CMAKE_CXX_FLAGS_RELEASE};${RAYNIUM_ENABLE_PROFILER}")
foreach(source IN LISTS identity_files)
    file(SHA256 "${source}" source_hash)
    string(APPEND identity ";${source_hash}")
endforeach()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${identity_files})
string(SHA256 RAYNIUM_BUILD_ID "${identity}")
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
set(RADRAY_ENABLE_D3D12 ${WIN32})
set(RADRAY_ENABLE_VULKAN ON)
set(RADRAY_BUILD_SHADER ON)
if(NOT RADRAY_DXC_ROOT)
    set(isolated_dxc "${RAYNIUM_ROOT}/build/native-dependencies/${RAYNIUM_PLATFORM}/SDKs/radray_dxc/extracted")
    if(EXISTS "${isolated_dxc}/${dxc_library}")
        set(RADRAY_DXC_ROOT "${isolated_dxc}")
    else()
        set(RADRAY_DXC_ROOT "${RADRAY_SOURCE_DIR}/SDKs/radray_dxc/extracted")
    endif()
endif()
get_filename_component(dxc_name "${dxc_library}" NAME)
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
add_library(raynium_spirv_reflect STATIC "${RAYNIUM_SPIRV_REFLECT_SOURCE}/spirv_reflect.c")
target_include_directories(raynium_spirv_reflect PUBLIC "${RAYNIUM_SPIRV_REFLECT_SOURCE}")

if(NOT TARGET RadRay::runtime)
    message(FATAL_ERROR "RadRay::runtime is required. Use a RadRay checkout containing modules/runtime with -DRADRAY_SOURCE_DIR=<path>.")
endif()

add_library(rayniumruntime SHARED
    src/platform/thread_sync.cpp src/platform/native_surface.cpp src/platform/utf8_path.cpp
    src/platform/shader_compilation.cpp include/raynium/platform/shader_compilation.h
    src/bridge.cpp include/raynium/bridge.h
    src/shader/lazy_shader_compiler.cpp include/raynium/shader/lazy_shader_compiler.h
    src/shader/srp_shader_pack.cpp include/raynium/shader/srp_shader_pack.h
    src/shader/srp_shader_library.cpp include/raynium/shader/srp_shader_library.h
    src/pipeline/scriptable_renderer.cpp include/raynium/pipeline/scriptable_renderer.h
    src/pipeline/vanilla_renderer.cpp include/raynium/pipeline/vanilla_renderer.h
    src/pipeline/vanilla_oit_feature.cpp include/raynium/pipeline/vanilla_oit_feature.h
    src/pipeline/test_urp_renderer.cpp include/raynium/pipeline/test_urp_renderer.h
    src/pipeline/world_draw_list.cpp include/raynium/pipeline/world_draw_list.h
    src/pipeline/frame_blackboard.cpp include/raynium/pipeline/frame_blackboard.h
    src/pipeline/data_driven_blit_pass.cpp include/raynium/pipeline/data_driven_blit_pass.h
    src/shader/spirv_reflection.cpp include/raynium/shader/spirv_reflection.h
    src/shader/shader_pack_compiler.cpp include/raynium/shader/shader_pack_compiler.h
    src/abi/runtime_handle.cpp include/raynium/abi/runtime_handle.h
    src/abi/exception.cpp include/raynium/abi/exception.h
    src/abi/resource_handles.cpp include/raynium/abi/resource_handles.h
    src/session/render_channel.cpp include/raynium/session/render_channel.h
    src/session/batch_envelope.cpp include/raynium/session/batch_envelope.h
    src/session/renderer_frontend.cpp include/raynium/session/renderer_frontend.h
    src/session/surface_submission.cpp include/raynium/session/surface_submission.h
    src/session/buffer_pool.cpp include/raynium/session/buffer_pool.h
    src/session/frame_readbacks.cpp include/raynium/session/frame_readbacks.h
    src/session/timestamp_queries.cpp include/raynium/session/timestamp_queries.h
    src/scene/terrain_feature.cpp include/raynium/scene/terrain_feature.h
    src/scene/static_geometry_registry.cpp include/raynium/scene/static_geometry_registry.h
    src/scene/world_features.cpp include/raynium/scene/world_features.h
    src/tape/immediate_draw.cpp include/raynium/tape/immediate_draw.h
    src/tape/immediate_pipeline.cpp include/raynium/tape/immediate_pipeline.h
    src/tape/immediate_pass.cpp include/raynium/tape/immediate_pass.h
    src/tape/command_tape.cpp include/raynium/tape/command_tape.h include/raynium/tape/raster_records.h
    src/session/renderer.cpp include/raynium/session/renderer.h
    src/scene/terrain_residency.cpp include/raynium/scene/terrain_residency.h
    src/scene/terrain_draw.cpp include/raynium/scene/terrain_draw.h
    src/session/modular_frame_pipeline.cpp include/raynium/session/modular_frame_pipeline.h
    src/session/frame_upload.cpp include/raynium/session/frame_upload.h include/raynium/session/frame_plan.h
    src/session/render_resources.cpp include/raynium/session/render_resources.h
    src/abi/device_info.cpp include/raynium/abi/device_info.h
    src/session/resource_uploads.cpp include/raynium/session/resource_uploads.h
    src/tape/output_pass.cpp include/raynium/tape/output_pass.h
    src/shader/render_program.cpp include/raynium/shader/render_program.h
    src/scene/mesh_pass.cpp include/raynium/scene/mesh_pass.h
)
target_compile_features(rayniumruntime PRIVATE cxx_std_20)
target_include_directories(rayniumruntime PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include" "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_compile_definitions(rayniumruntime PRIVATE RAYNIUM_RUNTIME_EXPORTS)
target_compile_options(rayniumruntime PRIVATE ${raynium_warnings})
target_link_libraries(rayniumruntime PRIVATE RadRay::runtime RadRay::shader raynium_spirv_reflect yyjson::yyjson ${platform_libraries})
set_target_properties(rayniumruntime PROPERTIES
    CXX_EXTENSIONS OFF
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
    PDB_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

if(NOT WIN32)
    target_sources(rayniumruntime PRIVATE src/platform/module_allocator.c)
    set_target_properties(rayniumruntime PROPERTIES CXX_VISIBILITY_PRESET hidden C_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
    target_link_options(rayniumruntime PRIVATE "LINKER:--version-script=${CMAKE_CURRENT_SOURCE_DIR}/cmake/rayniumruntime.map")
    set_property(TARGET rayniumruntime APPEND PROPERTY LINK_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/cmake/rayniumruntime.map")
endif()
set(wsi_definitions $<$<BOOL:${RAYNIUM_ENABLE_X11}>:RADRAY_ENABLE_X11> $<$<BOOL:${RAYNIUM_ENABLE_WAYLAND}>:RADRAY_ENABLE_WAYLAND>)
set_property(SOURCE src/platform/native_surface.cpp APPEND PROPERTY COMPILE_DEFINITIONS ${wsi_definitions})
install(TARGETS rayniumruntime RUNTIME DESTINATION . COMPONENT runtime LIBRARY DESTINATION . COMPONENT runtime)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/bin/native-build.json" "${CMAKE_CURRENT_BINARY_DIR}/bin/${dxc_name}" DESTINATION . COMPONENT runtime)

add_library(raynium_queue_gate SHARED EXCLUDE_FROM_ALL tests/queue_gate.cpp)
target_compile_features(raynium_queue_gate PRIVATE cxx_std_20)
target_include_directories(raynium_queue_gate PRIVATE include)
target_compile_options(raynium_queue_gate PRIVATE ${raynium_warnings})
target_link_libraries(raynium_queue_gate PRIVATE RadRay::runtime)
if(WIN32)
    target_link_libraries(raynium_queue_gate PRIVATE dxgi d3d12)
else()
    find_package(VulkanHeaders CONFIG REQUIRED)
    target_sources(raynium_queue_gate PRIVATE src/platform/module_allocator.c)
    target_link_libraries(raynium_queue_gate PRIVATE Vulkan::Headers vulkan)
endif()
set_target_properties(raynium_queue_gate PROPERTIES LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests" RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests")

if(RAYNIUM_BUILD_TESTS)
    list(APPEND CMAKE_PREFIX_PATH "${RADRAY_SOURCE_DIR}/SDKs/googletest/${RADRAY_DEPENDENCY_TRIPLET}/${CMAKE_BUILD_TYPE}")
    find_package(GTest CONFIG REQUIRED)
    enable_testing()
    include(GoogleTest)
    add_executable(test_raynium_terrain
        "${RADRAY_SOURCE_DIR}/modules/runtime/tests/test_fakes.cpp"
        tests/test_terrain_draw.cpp
        tests/test_surface_submission.cpp
        src/platform/native_surface.cpp
        src/abi/exception.cpp
        src/abi/resource_handles.cpp
        src/session/surface_submission.cpp
        src/scene/terrain_draw.cpp
        src/session/frame_upload.cpp
        src/scene/terrain_residency.cpp
        src/scene/terrain_feature.cpp
        src/scene/mesh_pass.cpp
        src/scene/static_geometry_registry.cpp
        src/scene/world_features.cpp
        src/session/buffer_pool.cpp
        src/tape/immediate_pipeline.cpp
        src/shader/render_program.cpp
        src/shader/srp_shader_library.cpp
        src/shader/srp_shader_pack.cpp
        src/session/resource_uploads.cpp
        src/session/render_resources.cpp)
    target_compile_features(test_raynium_terrain PRIVATE cxx_std_20)
    target_compile_definitions(test_raynium_terrain PRIVATE RAYNIUM_SHADER_PACK_PATH="${RAYNIUM_ROOT}/build/generated/shader-pack/assets/raynium/raynium/shaders/default.rnsp")
    target_include_directories(test_raynium_terrain PRIVATE include "${RADRAY_SOURCE_DIR}/modules/runtime/tests")
    target_compile_options(test_raynium_terrain PRIVATE ${raynium_warnings})
    target_link_libraries(test_raynium_terrain PRIVATE ${platform_libraries} RadRay::runtime RadRay::shader GTest::gtest)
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

if(RAYNIUM_BUILD_SHADER_TOOLS)
    add_executable(raynium_shader_pack tools/shader_pack.cpp src/shader/srp_shader_pack.cpp src/shader/shader_pack_compiler.cpp src/shader/spirv_reflection.cpp src/abi/exception.cpp)
    target_include_directories(raynium_shader_pack PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
    target_link_libraries(raynium_shader_pack PRIVATE RadRay::shader raynium_spirv_reflect yyjson::yyjson)
    target_compile_features(raynium_shader_pack PRIVATE cxx_std_20)
    target_compile_options(raynium_shader_pack PRIVATE ${raynium_warnings})
    set_target_properties(raynium_shader_pack PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
endif()
