add_library(luciora_runtime SHARED
    include/luciora/runtime.h
    src/runtime.cpp
)
target_include_directories(luciora_runtime PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(luciora_runtime PRIVATE RadRay::gpu RadRay::gpu_impl RadRay::runtime)
set_target_properties(luciora_runtime PROPERTIES
    OUTPUT_NAME luciora-runtime
    DEFINE_SYMBOL LUCIORA_RUNTIME_EXPORTS
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
)
if(WIN32)
    target_sources(luciora_runtime PRIVATE include/luciora/pcl_stats.h src/pcl_stats.cpp)
    target_link_libraries(luciora_runtime PRIVATE advapi32 user32)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_options(luciora_runtime PRIVATE LINKER:--exclude-libs,ALL LINKER:--no-undefined)
endif()

if(BUILD_TESTING)
    add_executable(test_luciora_runtime tests/test_runtime.cpp)
    target_link_libraries(test_luciora_runtime PRIVATE luciora_runtime)
    add_test(NAME luciora_runtime_abi COMMAND test_luciora_runtime)
    if(WIN32)
        add_executable(test_luciora_present tests/test_present.cpp)
        target_link_libraries(test_luciora_present PRIVATE luciora_runtime user32)
        foreach(backend IN ITEMS vulkan d3d12)
            add_test(NAME luciora_runtime_${backend} COMMAND test_luciora_present ${backend})
            set_tests_properties(luciora_runtime_${backend} PROPERTIES TIMEOUT 60
                FAIL_REGULAR_EXPRESSION "Validation Error;VUID-;D3D12 ERROR;DXGI ERROR;\\[error\\];\\[critical\\]")
        endforeach()
    endif()
endif()
