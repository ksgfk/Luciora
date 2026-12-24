cmake_minimum_required(VERSION 3.26)
project(LuisaCompiler LANGUAGES C CXX)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(FETCHCONTENT_FULLY_DISCONNECTED ON)
foreach(feature DX VULKAN CUDA METAL METAL4 HIP FALLBACK GUI CLANG_CXX REMOTE SIMD TRACY)
    set(LUISA_COMPUTE_ENABLE_${feature} OFF CACHE BOOL "" FORCE)
endforeach()
set(LUISA_COMPUTE_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(LUISA_COMPUTE_USE_SYSTEM_STL OFF CACHE BOOL "" FORCE)
set(LUISA_COMPUTE_USE_SYSTEM_LIBS OFF CACHE BOOL "" FORCE)
set(LUISA_COMPUTE_ENABLE_DXIL_BUILDER ON CACHE BOOL "" FORCE)
set(LUISA_COMPUTE_ENABLE_DSL ON CACHE BOOL "" FORCE)
add_subdirectory("${LUISA_SOURCE_DIR}" lc EXCLUDE_FROM_ALL)

# Luisa only adds the tools when its Vulkan backend is enabled.
set(ext "${LUISA_SOURCE_DIR}/src/ext")
set(SPIRV-Headers_SOURCE_DIR "${ext}/spirv-headers" CACHE PATH "" FORCE)
set(SPIRV_HEADER_INCLUDE_DIR "${ext}/spirv-headers/include" CACHE PATH "" FORCE)
set(SPIRV_SKIP_EXECUTABLES ON CACHE BOOL "" FORCE)
set(SPIRV_SKIP_TESTS ON CACHE BOOL "" FORCE)
set(SPIRV_WERROR OFF CACHE BOOL "" FORCE)
set(SKIP_SPIRV_TOOLS_INSTALL ON CACHE BOOL "" FORCE)
set(BUILD_SHARED_LIBS OFF)
add_subdirectory("${ext}/SPIRV-Tools" spv EXCLUDE_FROM_ALL)
# Luisa only configures common/spirv when its Vulkan backend is enabled.
add_subdirectory("${LUISA_SOURCE_DIR}/src/backends/common/spirv" lc_spirv EXCLUDE_FROM_ALL)
# Route bundled fmt/spdlog calls in exported static codegen archives to the
# host's compiled fmt/spdlog so they do not collide with RadRay in luciora-runtime.
if(TARGET spdlog_header_only)
    get_target_property(_spdlog_defs spdlog_header_only INTERFACE_COMPILE_DEFINITIONS)
    if(_spdlog_defs)
        list(REMOVE_ITEM _spdlog_defs "FMT_HEADER_ONLY=1" "FMT_HEADER_ONLY")
        list(APPEND _spdlog_defs
            "$<$<NOT:$<BOOL:$<TARGET_PROPERTY:LUCIORA_EXTERNAL_FMT>>>:FMT_HEADER_ONLY=1>"
            "$<$<BOOL:$<TARGET_PROPERTY:LUCIORA_EXTERNAL_FMT>>:SPDLOG_COMPILED_LIB=1>")
        set_target_properties(spdlog_header_only PROPERTIES INTERFACE_COMPILE_DEFINITIONS "${_spdlog_defs}")
    endif()
endif()
set_target_properties(
    luisa-compute-shader-abi
    luisa-compute-shader-cost
    luisa-compute-dxil-codegen
    luisa-compute-spirv
    PROPERTIES LUCIORA_EXTERNAL_FMT ON)
set(shared luisa-compute-core luisa-compute-ast luisa-compute-runtime luisa-compute-dsl
           luisa-compute-xir luisa-compute-ext-dxil-builder)
set(archives glslang SPIRV-Tools-static SPIRV-Tools-opt
             luisa-compute-shader-abi luisa-compute-shader-cost
             luisa-compute-dxil-codegen luisa-compute-spirv)
if(MSVC)
    foreach(target SPIRV-Tools-static SPIRV-Tools-opt)
        target_compile_options(${target} PRIVATE /WX-)
    endforeach()
endif()
add_custom_target(compiler ALL DEPENDS ${shared} ${archives})

# Only install the selected artifacts. In particular do not install Luisa's
# umbrella target (it also exports validation, OSL and backend plugins).
set(package lib/cmake/LuisaCompiler)
set(config "${CMAKE_CURRENT_BINARY_DIR}/LuisaCompilerConfig.cmake")
set(content "set(LuisaCompiler_REVISION \"${LUISA_REVISION}\")\n")
string(APPEND content "get_filename_component(_sdk \"\${CMAKE_CURRENT_LIST_DIR}/../../..\" ABSOLUTE)\n")
foreach(target IN LISTS shared archives)
    if(target IN_LIST shared)
        set(kind SHARED)
        set(dir bin)
    else()
        set(kind STATIC)
        set(dir lib)
    endif()
    install(FILES "$<TARGET_FILE:${target}>" DESTINATION ${dir})
    string(APPEND content "add_library(LuisaCompiler::${target} ${kind} IMPORTED)\n"
        "set_property(TARGET LuisaCompiler::${target} PROPERTY IMPORTED_LOCATION \"\${_sdk}/${dir}/$<TARGET_FILE_NAME:${target}>\")\n")
    if(WIN32 AND target IN_LIST shared)
        install(FILES "$<TARGET_LINKER_FILE:${target}>" DESTINATION lib)
        string(APPEND content "set_property(TARGET LuisaCompiler::${target} PROPERTY IMPORTED_IMPLIB \"\${_sdk}/lib/$<TARGET_LINKER_FILE_NAME:${target}>\")\n")
    endif()
endforeach()
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/targets.cmake.in" interfaces)
string(CONFIGURE "${interfaces}" interfaces @ONLY)
file(GENERATE OUTPUT "${config}" CONTENT "${content}${interfaces}")
install(FILES "${config}" DESTINATION ${package})
install(DIRECTORY "${LUISA_SOURCE_DIR}/include/luisa" DESTINATION include)
set(codegen_root "${LUISA_SOURCE_DIR}/src/backends/common")
set(codegen_headers
    dxil/dxil_codegen/entry.h
    dxil/dxil_codegen/layout.h
    dxil/dxil_codegen/raster.h
    dxil/dxil_codegen/resource_plan.h
    dxil/dxil_codegen/target.h
    spirv/spirv_codegen/aggregate_index.h
    spirv/spirv_codegen/argument_usage.h
    spirv/spirv_codegen/atomic_buffer_plan.h
    spirv/spirv_codegen/bindless_usage.h
    spirv/spirv_codegen/control_flow_optimization.h
    spirv/spirv_codegen/control_flow_plan.h
    spirv/spirv_codegen/entry.h
    spirv/spirv_codegen/kernel_argument_layout.h
    spirv/spirv_codegen/kernel_argument_role.h
    spirv/spirv_codegen/property.h
    spirv/spirv_codegen/raster.h
    spirv/spirv_codegen/runtime_target_plan.h
    spirv/spirv_codegen/target_feature_mask.h
    spirv/spirv_codegen/target_features.h
    shader_abi/raster_plan.h
    shader_abi/shader_property.h
    shader_abi/type_md5.h
    shader_cost/shader_cost_types.h
    xir/raster_stage.h
    argument_block_layout.h
    storage_buffer_metadata.h)
foreach(rel_header IN LISTS codegen_headers)
    get_filename_component(rel_dir "${rel_header}" DIRECTORY)
    if(rel_dir)
        install(FILES "${codegen_root}/${rel_header}" DESTINATION "include/luisa_codegen/${rel_dir}")
    else()
        install(FILES "${codegen_root}/${rel_header}" DESTINATION "include/luisa_codegen")
    endif()
endforeach()
foreach(path BTree/include spdlog/include magic_enum/include EASTL/include EASTL/packages/EABase/include/Common
        reproc/reproc/include reproc/reproc++/include marl/include half/include stb stb/compat yyjson/src
        dxil_builder/include spirv-headers/include SPIRV-Tools/include)
    install(DIRECTORY "${ext}/${path}/" DESTINATION include FILES_MATCHING
            PATTERN "*.h" PATTERN "*.hpp" PATTERN "*.inl" PATTERN ".git" EXCLUDE)
endforeach()
install(DIRECTORY "${ext}/glslang/SPIRV" DESTINATION include FILES_MATCHING PATTERN "*.h" PATTERN "*.hpp*")
install(DIRECTORY "${ext}/glslang/glslang/Include" DESTINATION include/glslang FILES_MATCHING PATTERN "*.h")
install(FILES "${ext}/xxHash/xxhash.h" "${ext}/xxHash/xxh3.h" DESTINATION include)

install(FILES "${LUISA_SOURCE_DIR}/LICENSE" DESTINATION licenses RENAME LuisaCompute.txt)
foreach(component EASTL spdlog magic_enum xxHash reproc yyjson half BTree glslang SPIRV-Tools spirv-headers)
    file(GLOB license "${ext}/${component}/LICENSE" "${ext}/${component}/LICENSE.md" "${ext}/${component}/LICENSE.txt")
    install(FILES ${license} DESTINATION licenses RENAME "${component}.txt")
endforeach()
