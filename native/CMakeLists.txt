cmake_minimum_required(VERSION 3.25)
project(RayniumRuntime VERSION 0.1.0 LANGUAGES C CXX)
option(RAYNIUM_ENABLE_PROFILER "Enable on-demand Tracy instrumentation" OFF)
option(RAYNIUM_BUILD_SHADER_TOOLS "Build the explicit offline shader pack compiler" OFF)
option(RAYNIUM_BUILD_TESTS "Build native terrain parameter tests with prepared GTest" OFF)
set(RAYNIUM_PROFILER_JSON false)
if(RAYNIUM_ENABLE_PROFILER)
    set(RAYNIUM_PROFILER_JSON true)
endif()

if(NOT WIN32 OR NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "Raynium native currently requires a 64-bit Windows MSVC-compatible toolchain. Use an x64 developer terminal and the supplied presets.")
endif()
if(NOT CMAKE_BUILD_TYPE MATCHES "^(Debug|Release)$" OR CMAKE_CONFIGURATION_TYPES)
    message(FATAL_ERROR "Use the single-configuration Ninja Debug/Release presets.")
endif()
if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    set(RAYNIUM_CRT "MTd")
    if(NOT CMAKE_MSVC_RUNTIME_LIBRARY STREQUAL "MultiThreadedDebug" OR RADRAY_DEPENDENCY_TRIPLET)
        message(FATAL_ERROR "Raynium Debug requires /MTd and separately prepared Debug dependencies; use the Raynium preset.")
    endif()
else()
    set(RAYNIUM_CRT "MT")
    if(NOT CMAKE_MSVC_RUNTIME_LIBRARY STREQUAL "MultiThreaded" OR
       NOT RADRAY_DEPENDENCY_TRIPLET STREQUAL "windows-x64-msvc-staticcrt")
        message(FATAL_ERROR "Raynium Release requires /MT and the matching staticcrt dependencies.")
    endif()
endif()

get_filename_component(RAYNIUM_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)
if(RAYNIUM_ENABLE_PROFILER)
    set(Tracy_DIR "${RAYNIUM_ROOT}/build/native-dependencies/tracy/${CMAKE_BUILD_TYPE}/sdk/lib/cmake/Tracy")
    if(NOT EXISTS "${Tracy_DIR}/TracyConfig.cmake")
        message(FATAL_ERROR "Prepare DLL-safe Tracy explicitly: python tools/build_profiler_dependencies.py --config ${CMAKE_BUILD_TYPE}")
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
if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    set(debug_dependency_root "${RAYNIUM_ROOT}/build/native-dependencies/windows-x64-msvc-mtd")
    set(debug_dependency_identity "${debug_dependency_root}/dependency-build.json")
    if(NOT EXISTS "${debug_dependency_identity}")
        message(FATAL_ERROR "Prepare Debug /MTd dependencies explicitly: python tools/build_debug_dependencies.py")
    endif()
    file(READ "${debug_dependency_identity}" dependency_identity)
    string(JSON dependency_crt GET "${dependency_identity}" crt)
    string(JSON dependency_configuration GET "${dependency_identity}" configuration)
    string(JSON dependency_revision GET "${dependency_identity}" radrayCommit)
    if(NOT dependency_crt STREQUAL "MTd" OR NOT dependency_configuration STREQUAL "Debug" OR
       NOT dependency_revision STREQUAL RAYNIUM_RADRAY_REVISION)
        message(FATAL_ERROR "Debug dependency identity differs; rerun tools/build_debug_dependencies.py --clean.")
    endif()
    string(JSON dependency_count LENGTH "${dependency_identity}" packages)
    math(EXPR dependency_last "${dependency_count} - 1")
    foreach(index RANGE ${dependency_last})
        string(JSON package_name GET "${dependency_identity}" packages ${index})
        list(PREPEND CMAKE_PREFIX_PATH "${debug_dependency_root}/sdk/${package_name}")
    endforeach()
endif()
file(GLOB_RECURSE identity_files CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/include/*" "${CMAKE_CURRENT_SOURCE_DIR}/src/*" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/*"
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/*" "${RADRAY_SOURCE_DIR}/modules/*"
    "${RADRAY_SOURCE_DIR}/cmake/*")
list(APPEND identity_files "${CMAKE_CURRENT_LIST_FILE}" "${CMAKE_CURRENT_SOURCE_DIR}/CMakePresets.json"
    "${RAYNIUM_ROOT}/tools/build_debug_dependencies.py"
    "${RAYNIUM_ROOT}/tools/build_profiler_dependencies.py"
    "${CMAKE_CURRENT_SOURCE_DIR}/radray.lock.json" "${RADRAY_SOURCE_DIR}/CMakeLists.txt"
    "${RADRAY_SOURCE_DIR}/project_manifest.json")
if(EXISTS "${RADRAY_SOURCE_DIR}/project_manifest.lock.json")
    list(APPEND identity_files "${RADRAY_SOURCE_DIR}/project_manifest.lock.json")
endif()
if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    list(APPEND identity_files "${debug_dependency_identity}")
endif()
list(SORT identity_files)
set(identity "${RAYNIUM_RADRAY_REVISION};${radray_status};${CMAKE_BUILD_TYPE};${RAYNIUM_TOOLCHAIN};${RAYNIUM_CRT};${CMAKE_CXX_FLAGS};${CMAKE_CXX_FLAGS_DEBUG};${CMAKE_CXX_FLAGS_RELEASE};${RAYNIUM_ENABLE_PROFILER}")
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
set(RADRAY_ENABLE_D3D12 ON)
set(RADRAY_ENABLE_VULKAN ON)
set(RADRAY_BUILD_SHADER ON)
if(NOT RADRAY_DXC_ROOT)
    set(RADRAY_DXC_ROOT "${RADRAY_SOURCE_DIR}/SDKs/radray_dxc/extracted")
endif()
configure_file("${RADRAY_DXC_ROOT}/bin/dxcompiler.dll" "${CMAKE_CURRENT_BINARY_DIR}/bin/dxcompiler.dll" COPYONLY)
set(RADRAY_BUILD_SHADER_TOOLS OFF)
set(RADRAY_ENABLE_MIMALLOC ON)
set(RADRAY_ENABLE_PROFILER ${RAYNIUM_ENABLE_PROFILER})
set(RADRAY_ENABLE_ZLIB OFF)
set(RADRAY_ENABLE_LIBPNG OFF)
set(RADRAY_ENABLE_LIBJPEG OFF)
set(RADRAY_ENABLE_AUTO_OPTIMIZATION OFF)
set(RADRAY_INSTALL OFF)

add_subdirectory("${RADRAY_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/radray")
include(cmake/radray-frame-memory.cmake)
find_package(yyjson CONFIG REQUIRED)

if(NOT TARGET RadRay::runtime)
    message(FATAL_ERROR "RadRay::runtime is required. Use a RadRay checkout containing modules/runtime with -DRADRAY_SOURCE_DIR=<path>.")
endif()

add_library(rayniumruntime SHARED
    src/bridge.cpp include/raynium/bridge.h
    src/lazy_shader_compiler.cpp include/raynium/lazy_shader_compiler.h
    src/srp_shader_pack.cpp include/raynium/srp_shader_pack.h
    src/srp_shader_library.cpp include/raynium/srp_shader_library.h
    src/scriptable_renderer.cpp include/raynium/scriptable_renderer.h include/raynium/world_draw_stream.h
    src/frame_blackboard.cpp include/raynium/frame_blackboard.h
    src/data_driven_blit_pass.cpp include/raynium/data_driven_blit_pass.h
    src/shader_pack_compiler.cpp include/raynium/shader_pack_compiler.h
    src/exception.cpp include/raynium/exception.h
    src/resource_handles.cpp include/raynium/resource_handles.h
    src/render_channel.cpp include/raynium/render_channel.h
    src/batch_envelope.cpp include/raynium/batch_envelope.h
    src/renderer_frontend.cpp include/raynium/renderer_frontend.h
    src/surface_submission.cpp include/raynium/surface_submission.h
    src/buffer_pool.cpp include/raynium/buffer_pool.h
    src/frame_readbacks.cpp include/raynium/frame_readbacks.h
    src/timestamp_queries.cpp include/raynium/timestamp_queries.h
    src/terrain_feature.cpp include/raynium/terrain_feature.h
    src/static_geometry_registry.cpp include/raynium/static_geometry_registry.h
    src/world_features.cpp include/raynium/world_features.h
    src/immediate_draw.cpp include/raynium/immediate_draw.h
    src/immediate_pipeline.cpp include/raynium/immediate_pipeline.h
    src/immediate_pass.cpp include/raynium/immediate_pass.h
    src/command_tape.cpp include/raynium/command_tape.h include/raynium/raster_records.h
    src/renderer.cpp include/raynium/renderer.h
    src/terrain_residency.cpp include/raynium/terrain_residency.h
    src/terrain_draw.cpp include/raynium/terrain_draw.h
    src/modular_frame_pipeline.cpp include/raynium/modular_frame_pipeline.h
    src/frame_upload.cpp include/raynium/frame_upload.h include/raynium/frame_plan.h
    src/render_resources.cpp include/raynium/render_resources.h
    src/device_info.cpp include/raynium/device_info.h
    src/resource_uploads.cpp include/raynium/resource_uploads.h
    src/output_pass.cpp include/raynium/output_pass.h
    src/legacy_shader_programs.cpp include/raynium/legacy_shader_programs.h
    src/render_program.cpp include/raynium/render_program.h
    src/mesh_pass.cpp include/raynium/mesh_pass.h
    src/shader_pack.cpp include/raynium/shader_pack.h)
target_compile_features(rayniumruntime PRIVATE cxx_std_20)
target_include_directories(rayniumruntime PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include" "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_compile_definitions(rayniumruntime PRIVATE RAYNIUM_RUNTIME_EXPORTS)
target_compile_options(rayniumruntime PRIVATE /W4 /permissive- /Zc:preprocessor /utf-8)
target_link_libraries(rayniumruntime PRIVATE RadRay::runtime RadRay::shader yyjson::yyjson dxgi user32)
set_target_properties(rayniumruntime PROPERTIES
    CXX_EXTENSIONS OFF
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
    PDB_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

install(TARGETS rayniumruntime RUNTIME DESTINATION . COMPONENT runtime)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/bin/native-build.json" "${CMAKE_CURRENT_BINARY_DIR}/bin/dxcompiler.dll" DESTINATION . COMPONENT runtime)

add_library(raynium_d3d12_queue_gate SHARED EXCLUDE_FROM_ALL tests/d3d12_queue_gate.cpp)
target_compile_features(raynium_d3d12_queue_gate PRIVATE cxx_std_20)
target_include_directories(raynium_d3d12_queue_gate PRIVATE include)
target_compile_options(raynium_d3d12_queue_gate PRIVATE /W4 /permissive- /Zc:preprocessor /utf-8)
target_link_libraries(raynium_d3d12_queue_gate PRIVATE RadRay::runtime dxgi d3d12)
set_target_properties(raynium_d3d12_queue_gate PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests")

if(RAYNIUM_BUILD_TESTS)
    list(APPEND CMAKE_PREFIX_PATH "${RADRAY_SOURCE_DIR}/SDKs/googletest/${RADRAY_DEPENDENCY_TRIPLET}/${CMAKE_BUILD_TYPE}")
    find_package(GTest CONFIG REQUIRED)
    enable_testing()
    include(GoogleTest)
    add_executable(test_raynium_terrain
        "${RADRAY_SOURCE_DIR}/modules/runtime/tests/test_fakes.cpp"
        tests/test_terrain_draw.cpp
        tests/test_surface_submission.cpp
        src/exception.cpp
        src/resource_handles.cpp
        src/surface_submission.cpp
        src/terrain_draw.cpp
        src/frame_upload.cpp
        src/terrain_residency.cpp
        src/terrain_feature.cpp
        src/mesh_pass.cpp
        src/static_geometry_registry.cpp
        src/world_features.cpp
        src/buffer_pool.cpp
        src/immediate_pipeline.cpp
        src/legacy_shader_programs.cpp
        src/render_program.cpp
        src/srp_shader_library.cpp
        src/srp_shader_pack.cpp
        src/shader_pack.cpp
        src/resource_uploads.cpp
        src/render_resources.cpp)
    target_compile_features(test_raynium_terrain PRIVATE cxx_std_20)
    target_compile_definitions(test_raynium_terrain PRIVATE RAYNIUM_SHADER_PACK_PATH="${RAYNIUM_ROOT}/src/test/resources/assets/raynium/shaderpacks/default.rnsp")
    target_include_directories(test_raynium_terrain PRIVATE include "${RADRAY_SOURCE_DIR}/modules/runtime/tests")
    target_compile_options(test_raynium_terrain PRIVATE /W4 /permissive- /Zc:preprocessor /utf-8)
    target_link_libraries(test_raynium_terrain PRIVATE RadRay::runtime RadRay::shader GTest::gtest)
    gtest_discover_tests(test_raynium_terrain)
endif()

if(RAYNIUM_BUILD_SHADER_TOOLS)
    add_executable(raynium_shader_pack tools/shader_pack.cpp src/shader_pack.cpp src/srp_shader_pack.cpp src/shader_pack_compiler.cpp src/exception.cpp)
    target_include_directories(raynium_shader_pack PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
    target_link_libraries(raynium_shader_pack PRIVATE RadRay::shader yyjson::yyjson)
    target_compile_features(raynium_shader_pack PRIVATE cxx_std_20)
    target_compile_options(raynium_shader_pack PRIVATE /W4 /permissive- /Zc:preprocessor /utf-8)
    set_target_properties(raynium_shader_pack PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
endif()
