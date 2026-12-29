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

if(LUCIORA_ENABLE_AVX2 AND CMAKE_BUILD_TYPE STREQUAL "Release")
    include(CheckCXXCompilerFlag)
    if(WIN32 AND MSVC)
        set(candidate_cpu_flags /arch:AVX2)
    else()
        set(candidate_cpu_flags -mavx2 -mfma -mno-avx512f)
    endif()
    string(JOIN " " candidate_cpu_flags_str ${candidate_cpu_flags})
    check_cxx_compiler_flag("${candidate_cpu_flags_str}" luciora_have_avx2_flags)
    if(luciora_have_avx2_flags)
        set(luciora_runtime_cpu_flags ${candidate_cpu_flags})
    endif()
endif()

include(cmake/dependencies.cmake)

set(LUCIORA_RADRAY_DIRTY 0)
set(LUCIORA_RADRAY_DIRTY_JSON false)
file(STRINGS include/luciora/gpu.h gpu_abi_define REGEX "^#define LUCIORA_GPU_ABI_VERSION [0-9]+u$")
string(REGEX MATCH "[0-9]+" LUCIORA_GPU_ABI_VERSION "${gpu_abi_define}")
set(LUCIORA_RUNTIME_LIB_NAME "${CMAKE_SHARED_LIBRARY_PREFIX}luciora-runtime${CMAKE_SHARED_LIBRARY_SUFFIX}")
set(LUCIORA_ADAPTER_LIB_NAME "${CMAKE_SHARED_LIBRARY_PREFIX}luciora-luisa-rt-adapter${CMAKE_SHARED_LIBRARY_SUFFIX}")
set(LUCIORA_COMPANION_FILES ${LUCIORA_LUISA_SHARED_FILES} "${LUCIORA_ADAPTER_LIB_NAME}")
set(companion_json_items "")
foreach(file IN LISTS LUCIORA_COMPANION_FILES)
    list(APPEND companion_json_items "\"${file}\"")
endforeach()
string(JOIN ", " LUCIORA_COMPANION_NAMES_JSON ${companion_json_items})

file(GLOB_RECURSE rhi_inputs CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/core/*.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/core/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/compiler/*.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/compiler/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/shader/*.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/shader/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/abi/*.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/abi/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/platform/*.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/platform/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/graph/*.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/graph/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/geometry/*.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/geometry/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/program/*.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/program/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/pipeline/*.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/pipeline/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/world/*.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/world/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/tape/*.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/tape/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/session/*.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/session/*.cpp")
luciora_build_id(LUCIORA_RUNTIME_BUILD_ID "runtime;${LUCIORA_ENABLE_X11};${LUCIORA_ENABLE_WAYLAND};${LUCIORA_LTO_ENABLED};${LUCIORA_ENABLE_AVX2}"
    "${PROJECT_SOURCE_DIR}/CMakeLists.txt"
    "${PROJECT_SOURCE_DIR}/LICENSE"
    "${CMAKE_CURRENT_SOURCE_DIR}/CMakeLists.txt"
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/lto.cmake"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/luciora/platform.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/luciora/bridge.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/luciora/gpu.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/gpu.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/dependencies.cmake"
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/rhi.cmake"
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/build_info.h.in"
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/luciora-runtime.map"
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/luciora-luisa-rt-adapter.map"
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/native-build.json.in"
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/luisa/CMakeLists.txt"
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/luisa/targets.cmake.in"
    "${dependency_lock}"
    ${rhi_inputs})
set(LUCIORA_BUILD_ID "${LUCIORA_RUNTIME_BUILD_ID}")
string(SUBSTRING "${LUCIORA_RUNTIME_BUILD_ID}" 0 16 compiler_id)
configure_file(cmake/build_info.h.in generated/build_info.h @ONLY)
set(LUCIORA_RUNTIME_BUILD_JSON ",\n    \"runtime\": {\n      \"abiVersion\": ${LUCIORA_GPU_ABI_VERSION},\n      \"abiInfoSize\": 248,\n      \"buildId\": \"${LUCIORA_RUNTIME_BUILD_ID}\",\n      \"libraryName\": \"${LUCIORA_RUNTIME_LIB_NAME}\",\n      \"companionNames\": [${LUCIORA_COMPANION_NAMES_JSON}],\n      \"dependencies\": {\n        \"radray\": {\n          \"commit\": \"${LUCIORA_RADRAY_REVISION}\",\n          \"dirty\": ${LUCIORA_RADRAY_DIRTY_JSON}\n        },\n        \"luisa\": {\n          \"commit\": \"${LUCIORA_LUISA_REVISION}\"\n        }\n      }\n    }")

# Pure C++20 core layer shared by compiler and runtime without third-party dependencies.
add_library(luciora_core STATIC
    src/core/sha256.cpp
    src/core/filesystem.cpp
    src/core/quad_indices.cpp
    src/core/terrain_packer.cpp
    src/core/visible_scene.cpp)
target_compile_features(luciora_core PUBLIC cxx_std_20)
target_include_directories(luciora_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(luciora_core PUBLIC luciora_abi)
target_compile_options(luciora_core PRIVATE ${luciora_warnings} ${luciora_runtime_cpu_flags})

# Pure LuisaCompute shader compiler DLL: zero business shaders, zero RadRay dependency, LUISA_CUSTOM_LOGGER + shared deps.
add_library(luciora-luisa-rt-adapter SHARED
    src/compiler/luisa_compiler.cpp
    src/compiler/luisa_dsl_compile.cpp
    src/compiler/spirv_reflection.cpp
    src/compiler/spirv_dxil_translator.cpp)
target_compile_features(luciora-luisa-rt-adapter PUBLIC cxx_std_20)
target_compile_definitions(luciora-luisa-rt-adapter PRIVATE LUCIORA_LUISA_ADAPTER_EXPORTS)
target_include_directories(luciora-luisa-rt-adapter PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_link_libraries(luciora-luisa-rt-adapter PRIVATE
    luciora_core
    LuisaCompiler::luisa-compute-dsl
    LuisaCompiler::luisa-compute-xir
    LuisaCompiler::luisa-compute-ext-dxil-builder
    LuisaCompiler::luisa-compute-dxil-codegen
    LuisaCompiler::luisa-compute-spirv
    LuisaCompiler::SPIRV-Tools-opt)
target_compile_options(luciora-luisa-rt-adapter PRIVATE ${luciora_warnings} ${luciora_runtime_cpu_flags})
set_target_properties(luciora-luisa-rt-adapter PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/bin"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/bin"
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/lib"
    PDB_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/bin")
if(NOT WIN32)
    set_target_properties(luciora-luisa-rt-adapter PROPERTIES
        BUILD_WITH_INSTALL_RPATH ON INSTALL_RPATH "$ORIGIN" CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
    target_link_options(luciora-luisa-rt-adapter PRIVATE
        "LINKER:--version-script=${CMAKE_CURRENT_SOURCE_DIR}/cmake/luciora-luisa-rt-adapter.map"
        "LINKER:--exclude-libs,ALL")
    set_property(TARGET luciora-luisa-rt-adapter APPEND PROPERTY LINK_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/cmake/luciora-luisa-rt-adapter.map")
endif()

# Runtime LuisaCompute DSL shaders: compiled via luciora-luisa-rt-adapter, isolated from RadRay headers.
add_library(luciora_shaders STATIC
    src/shader/builtin_shader_common.cpp
    src/shader/builtin_output_shaders.cpp
    src/shader/builtin_terrain_shaders.cpp
    src/shader/titan_pipeline_shaders.cpp
    src/shader/titan_cull_shaders.cpp
    src/shader/titan_shadow_shaders.cpp
    src/shader/titan_atmosphere_shaders.cpp
    src/shader/titan_ao_shaders.cpp
    src/shader/titan_lighting_shaders.cpp
    src/shader/titan_post_shaders.cpp)
target_compile_features(luciora_shaders PUBLIC cxx_std_20)
target_include_directories(luciora_shaders PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(luciora_shaders PRIVATE
    luciora_core
    luciora-luisa-rt-adapter
    LuisaCompiler::luisa-compute-dsl)
target_compile_options(luciora_shaders PRIVATE ${luciora_warnings} ${luciora_runtime_cpu_flags}
    $<$<CXX_COMPILER_ID:GNU,Clang>:-Wno-dollar-in-identifier-extension>)

file(GLOB luciora_rhi_sources CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/abi/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/platform/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/graph/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/geometry/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/program/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/pipeline/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/world/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/tape/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/session/*.cpp")
add_library(luciora_rhi STATIC ${luciora_rhi_sources})
target_compile_features(luciora_rhi PUBLIC cxx_std_20)
target_compile_definitions(luciora_rhi PRIVATE LUCIORA_GPU_EXPORTS)
target_include_directories(luciora_rhi PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_link_libraries(luciora_rhi
    PUBLIC luciora_core
    PRIVATE luciora_shaders luciora-luisa-rt-adapter RadRay::runtime yyjson::yyjson ${platform_libraries})
target_compile_options(luciora_rhi PRIVATE ${luciora_warnings} ${luciora_runtime_cpu_flags})
set(wsi_definitions $<$<BOOL:${LUCIORA_ENABLE_X11}>:RADRAY_ENABLE_XLIB> $<$<BOOL:${LUCIORA_ENABLE_WAYLAND}>:RADRAY_ENABLE_WAYLAND>)
set_property(SOURCE src/platform/native_surface.cpp APPEND PROPERTY COMPILE_DEFINITIONS ${wsi_definitions})

add_library(luciora-runtime SHARED src/gpu.cpp include/luciora/gpu.h)
target_compile_features(luciora-runtime PRIVATE cxx_std_20)
target_include_directories(luciora-runtime PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_compile_definitions(luciora-runtime PRIVATE LUCIORA_GPU_EXPORTS)
target_compile_options(luciora-runtime PRIVATE ${luciora_warnings} ${luciora_runtime_cpu_flags})
target_link_libraries(luciora-runtime PRIVATE luciora_rhi luciora-luisa-rt-adapter RadRay::runtime)
set_target_properties(luciora-runtime PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/bin"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/bin"
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/lib"
    PDB_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/bin")
if(NOT WIN32)
    set_target_properties(luciora-runtime PROPERTIES BUILD_WITH_INSTALL_RPATH ON INSTALL_RPATH "$ORIGIN" C_VISIBILITY_PRESET hidden)
    target_link_options(luciora-runtime PRIVATE "LINKER:--version-script=${CMAKE_CURRENT_SOURCE_DIR}/cmake/luciora-runtime.map")
    set_property(TARGET luciora-runtime APPEND PROPERTY LINK_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/cmake/luciora-runtime.map")
endif()

add_executable(luciora_gpu_abi tests/gpu_abi.c)
target_compile_features(luciora_gpu_abi PRIVATE c_std_11)
target_link_libraries(luciora_gpu_abi PRIVATE luciora_abi luciora-runtime)
add_test(NAME gpu.abi COMMAND luciora_gpu_abi)

add_executable(luciora_visible_scene tests/visible_scene_test.cpp)
target_compile_features(luciora_visible_scene PRIVATE cxx_std_20)
target_link_libraries(luciora_visible_scene PRIVATE luciora_core)
target_compile_options(luciora_visible_scene PRIVATE ${luciora_warnings})
add_test(NAME gpu.visible_scene COMMAND luciora_visible_scene)

add_executable(luciora_world_depth tests/world_depth_test.cpp)
target_compile_features(luciora_world_depth PRIVATE cxx_std_20)
target_include_directories(luciora_world_depth PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(luciora_world_depth PRIVATE luciora_rhi luciora-luisa-rt-adapter RadRay::runtime)
target_compile_options(luciora_world_depth PRIVATE ${luciora_warnings})
add_test(NAME gpu.world_depth COMMAND luciora_world_depth)

foreach(test luisa_rhi spirv_dxil)
    add_executable(luciora_${test} tests/${test}.cpp)
    target_include_directories(luciora_${test} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(luciora_${test} PRIVATE luciora_core luciora-luisa-rt-adapter LuisaCompiler::SPIRV-Tools)
    if(test STREQUAL "luisa_rhi")
        target_link_libraries(luciora_luisa_rhi PRIVATE luciora_rhi luciora_shaders RadRay::runtime LuisaCompiler::luisa-compute-dsl)
        target_compile_options(luciora_luisa_rhi PRIVATE ${luciora_warnings}
            $<$<CXX_COMPILER_ID:GNU,Clang>:-Wno-dollar-in-identifier-extension>)
    else()
        target_compile_options(luciora_${test} PRIVATE ${luciora_warnings})
    endif()
    add_test(NAME gpu.${test} COMMAND luciora_${test})
endforeach()
