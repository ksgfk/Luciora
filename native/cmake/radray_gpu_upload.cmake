# The pinned runtime records GPU read -> host write -> GPU read together when a mapped
# page is reused. Keep its abstract barriers intact (including RHI validation and Vulkan).
# Backport the D3D12 legacy-barrier fold in the build tree only. Recheck on a lock update.
function(luciora_patch_upload_barriers)
    if(NOT RADRAY_ENABLE_D3D12 OR NOT LUCIORA_RADRAY_REVISION STREQUAL "5ecb1730b1a657a9dc550e7525de65b297a1974a")
        return()
    endif()

    set(source_dir "${RADRAY_SOURCE_DIR}/modules/gpu_impl/src/d3d12")
    set(source "${source_dir}/d3d12_impl.cpp")
    set(patch "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/radray_gpu_upload.patch")
    set(work "${CMAKE_CURRENT_BINARY_DIR}/radray-upload")
    set(output "${work}/d3d12_impl.cpp")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${source}" "${patch}")

    file(MAKE_DIRECTORY "${work}/stage")
    file(READ "${source}" contents)
    file(WRITE "${work}/stage/d3d12_impl.cpp" "${contents}")
    file(READ "${patch}" change)
    file(WRITE "${work}/stage/upload.patch" "${change}")
    execute_process(
        COMMAND "${CMAKE_COMMAND}" -E env "GIT_CEILING_DIRECTORIES=${work}" -- "${GIT_EXECUTABLE}" apply --no-index upload.patch
        WORKING_DIRECTORY "${work}/stage"
        COMMAND_ERROR_IS_FATAL ANY)
    file(COPY_FILE "${work}/stage/d3d12_impl.cpp" "${output}" ONLY_IF_DIFFERENT)
    get_target_property(sources radraygpu_impl SOURCES)
    if(NOT source IN_LIST sources)
        message(FATAL_ERROR "Missing pinned RadRay D3D12 implementation")
    endif()
    list(REMOVE_ITEM sources "${source}")
    list(APPEND sources "${output}")
    set_property(TARGET radraygpu_impl PROPERTY SOURCES "${sources}")
    set_source_files_properties("${output}" TARGET_DIRECTORY radraygpu_impl PROPERTIES INCLUDE_DIRECTORIES "${source_dir}")
endfunction()
