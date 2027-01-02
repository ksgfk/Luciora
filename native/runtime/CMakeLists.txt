set(luciora_ui_sources
    src/resource_handles.cpp
    src/features/raster_pass.cpp
    src/features/ui_feature.cpp
)
add_library(luciora_runtime SHARED
    src/abi/status.cpp
    src/abi/core.cpp
    src/abi/surface.cpp
    src/abi/resources.cpp
    src/abi/atlas.cpp
    src/abi/frame.cpp
    src/abi/ui.cpp
    src/runtime_context.cpp
    src/frame_session.cpp
    src/features/atlas_blitter.cpp
    ${luciora_ui_sources}
)
target_include_directories(luciora_runtime PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(luciora_runtime PRIVATE luciora_core luciora_resources)
set_target_properties(luciora_runtime PROPERTIES
    OUTPUT_NAME luciora-runtime
    DEFINE_SYMBOL LUCIORA_RUNTIME_EXPORTS
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
)
if(WIN32)
    target_link_libraries(luciora_runtime PRIVATE user32)
    # Include the compiler's private DLLs. Refresh even when only its implementation changed.
    add_custom_target(luciora_runtime_dlls
        COMMAND ${CMAKE_COMMAND} -E make_directory $<TARGET_FILE_DIR:luciora_runtime>
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<REMOVE_DUPLICATES:$<TARGET_RUNTIME_DLLS:luciora_runtime>$<SEMICOLON>$<TARGET_RUNTIME_DLLS:luciora_shader_codegen>>"
            $<TARGET_FILE_DIR:luciora_runtime>
        DEPENDS luciora_shader_codegen COMMAND_EXPAND_LISTS VERBATIM)
    add_dependencies(luciora_runtime luciora_runtime_dlls)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_options(luciora_runtime PRIVATE LINKER:--exclude-libs,ALL LINKER:--no-undefined)
endif()

if(BUILD_TESTING)
    add_executable(test_luciora_abi tests/test_abi.cpp)
    target_link_libraries(test_luciora_abi PRIVATE luciora_runtime)
    add_test(NAME luciora_runtime_abi COMMAND test_luciora_abi)
    if(WIN32)
        add_executable(test_luciora_raster tests/test_raster.cpp ${luciora_ui_sources})
        # Exercise warehouse imports with the offscreen scheduler and the production Image<float> binder.
        target_link_libraries(test_luciora_raster PRIVATE luciora_core luciora_resources)
        target_include_directories(test_luciora_raster PRIVATE include src)
        add_dependencies(test_luciora_raster luciora_runtime_dlls)
        add_executable(test_luciora_present tests/test_present.cpp)
        target_link_libraries(test_luciora_present PRIVATE luciora_runtime user32)
        add_executable(test_luciora_resources tests/test_resources.cpp)
        target_link_libraries(test_luciora_resources PRIVATE luciora_runtime)
        add_test(NAME luciora_raster_limits COMMAND test_luciora_raster limits)
        add_test(NAME luciora_d3d12_pipeline_cache COMMAND test_luciora_raster d3d12-cache)
        set(gpu_tests luciora_d3d12_pipeline_cache)
        foreach(backend IN ITEMS vulkan d3d12)
            add_test(NAME luciora_runtime_${backend} COMMAND test_luciora_present ${backend})
            add_test(NAME luciora_resources_${backend} COMMAND test_luciora_resources ${backend})
            add_test(NAME luciora_raster_${backend} COMMAND test_luciora_raster ${backend})
            list(APPEND gpu_tests luciora_runtime_${backend} luciora_raster_${backend} luciora_resources_${backend})
        endforeach()
        set_tests_properties(${gpu_tests} PROPERTIES TIMEOUT 60
            FAIL_REGULAR_EXPRESSION "Validation (Error|Warning);VUID-;(D3D12|DXGI) (ERROR|WARNING);\\[(warning|error|critical)\\]")
    endif()
endif()
