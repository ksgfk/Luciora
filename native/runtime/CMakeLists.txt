add_library(luciora_runtime SHARED
    include/luciora/runtime.h
    src/runtime.cpp
)
target_include_directories(luciora_runtime PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(luciora_runtime PRIVATE RadRay::gpu RadRay::gpu_impl)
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
    find_package(Vulkan QUIET)
    if(TARGET Vulkan::Vulkan)
        add_executable(test_luciora_vulkan tests/test_vulkan.cpp)
        target_link_libraries(test_luciora_vulkan PRIVATE luciora_runtime Vulkan::Vulkan)
        add_test(NAME luciora_runtime_vulkan COMMAND test_luciora_vulkan)
        set_tests_properties(luciora_runtime_vulkan PROPERTIES SKIP_RETURN_CODE 77)
    endif()
endif()
