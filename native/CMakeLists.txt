add_library(luciora_headers INTERFACE)
target_include_directories(luciora_headers INTERFACE include)

add_library(luciora-scene SHARED src/bridge.cpp src/scene/scene_sink.cpp)
target_link_libraries(luciora-scene PUBLIC luciora_headers)
target_compile_features(luciora-scene PUBLIC cxx_std_20)
target_compile_definitions(luciora-scene PRIVATE LUCIORA_RUNTIME_EXPORTS)
target_compile_options(luciora-scene PRIVATE ${luciora_warnings})
set_target_properties(luciora-scene PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/bin"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/bin")
if(NOT WIN32)
    target_link_options(luciora-scene PRIVATE "LINKER:--version-script=${CMAKE_CURRENT_SOURCE_DIR}/cmake/luciora-scene.map")
    set_property(TARGET luciora-scene APPEND PROPERTY LINK_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/cmake/luciora-scene.map")
endif()

file(STRINGS include/luciora/bridge.h abi_define REGEX "^#define LUCIORA_ABI_VERSION ")
string(REGEX MATCH "[0-9]+" LUCIORA_ABI_VERSION "${abi_define}")
luciora_build_id(scene)
configure_file(cmake/native-build.json.in bin/native-build.json @ONLY)
