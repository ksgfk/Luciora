set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/bin")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/bin")
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/lib")

# Public C ABI boundary: only native/include is exported.
add_library(luciora_abi INTERFACE)
target_include_directories(luciora_abi INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/include")

option(LUCIORA_ENABLE_AVX2 "Enable Release AVX2/FMA codegen (non-portable; requires AVX2-capable CPUs)" OFF)
set(luciora_runtime_cpu_flags "")

add_library(luciora-scene SHARED
    src/bridge.cpp
    src/scene/scene_sink.cpp)
target_link_libraries(luciora-scene PUBLIC luciora_abi)
target_include_directories(luciora-scene PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_compile_features(luciora-scene PUBLIC cxx_std_20)
target_compile_definitions(luciora-scene PRIVATE LUCIORA_SCENE_EXPORTS)
target_compile_options(luciora-scene PRIVATE ${luciora_warnings})
set_target_properties(luciora-scene PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/bin"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/bin"
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/lib")
if(NOT WIN32)
    target_link_options(luciora-scene PRIVATE "LINKER:--version-script=${CMAKE_CURRENT_SOURCE_DIR}/cmake/luciora-scene.map")
    set_property(TARGET luciora-scene APPEND PROPERTY LINK_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/cmake/luciora-scene.map")
endif()

file(STRINGS include/luciora/bridge.h scene_abi_define REGEX "^#define LUCIORA_ABI_VERSION ")
string(REGEX MATCH "[0-9]+" LUCIORA_SCENE_ABI_VERSION "${scene_abi_define}")
set(LUCIORA_SCENE_LIB_NAME "${CMAKE_SHARED_LIBRARY_PREFIX}luciora-scene${CMAKE_SHARED_LIBRARY_SUFFIX}")
luciora_build_id(LUCIORA_SCENE_BUILD_ID "scene;${LUCIORA_LTO_ENABLED}"
    "${PROJECT_SOURCE_DIR}/CMakeLists.txt"
    "${PROJECT_SOURCE_DIR}/LICENSE"
    "${CMAKE_CURRENT_SOURCE_DIR}/CMakeLists.txt"
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/lto.cmake"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/luciora/platform.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/luciora/bridge.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/bridge.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/scene/scene_sink.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/scene/scene_sink.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/luciora-scene.map"
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/native-build.json.in")
set(LUCIORA_RUNTIME_BUILD_JSON "")

if(LUCIORA_BUILD_RHI)
    set(LUCIORA_STATIC_CRT 0)
    include(cmake/rhi.cmake)
endif()

configure_file(cmake/native-build.json.in bin/native-build.json @ONLY)
