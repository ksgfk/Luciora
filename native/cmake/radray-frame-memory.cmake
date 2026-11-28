# Build the instrumented runtime against the same headers as Raynium. Leave the dependency checkout intact.
set(runtime_root "${RADRAY_SOURCE_DIR}/modules/runtime")
set(overlay "${CMAKE_CURRENT_BINARY_DIR}/radray-frame-memory")
set(staging "${overlay}/source")
set(patched_files
    include/radray/runtime/frame_slot.h
    include/radray/runtime/mapped_buffer_pages.h
    include/radray/runtime/render_graph_pipeline.h
    src/frame_slot.cpp
    src/render_graph_pipeline.cpp)
foreach(path IN LISTS patched_files)
    get_filename_component(parent "${path}" DIRECTORY)
    file(MAKE_DIRECTORY "${staging}/${parent}" "${overlay}/${parent}")
    file(COPY_FILE "${runtime_root}/${path}" "${staging}/${path}")
endforeach()
execute_process(
    COMMAND "${CMAKE_COMMAND}" -E env "GIT_CEILING_DIRECTORIES=${overlay}" "${GIT_EXECUTABLE}"
            apply --no-index --ignore-space-change "${CMAKE_CURRENT_LIST_DIR}/radray-frame-memory.patch"
    WORKING_DIRECTORY "${staging}" COMMAND_ERROR_IS_FATAL ANY)
get_target_property(runtime_sources radrayruntime SOURCES)
foreach(path IN LISTS patched_files)
    file(COPY_FILE "${staging}/${path}" "${overlay}/${path}" ONLY_IF_DIFFERENT)
    list(REMOVE_ITEM runtime_sources "${runtime_root}/${path}")
    list(APPEND runtime_sources "${overlay}/${path}")
endforeach()
set_property(TARGET radrayruntime PROPERTY SOURCES "${runtime_sources}")
target_include_directories(radrayruntime BEFORE PUBLIC "$<BUILD_INTERFACE:${overlay}/include>")
