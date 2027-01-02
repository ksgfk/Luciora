add_library(luciora_core STATIC
    src/device_context.cpp
    src/raster_limits.cpp
    src/shader_binder.cpp
    src/surface_session.cpp
)
target_include_directories(luciora_core PUBLIC include)
target_link_libraries(luciora_core PUBLIC RadRay::gpu RadRay::gpu_impl RadRay::runtime luciora_shader_codegen)
# RadRay links fmt.lib; Luisa's header-only flag would duplicate its symbols.
target_compile_options(luciora_core PUBLIC -UFMT_HEADER_ONLY)
set_target_properties(luciora_core PROPERTIES CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
if(WIN32)
    target_sources(luciora_core PRIVATE src/pcl_stats.cpp)
    target_link_libraries(luciora_core PRIVATE advapi32 user32)
endif()
