cmake_minimum_required(VERSION 3.26)
include("${CMAKE_CURRENT_LIST_DIR}/../lto.cmake")
project(LuisaCompiler LANGUAGES C CXX)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(FETCHCONTENT_FULLY_DISCONNECTED ON)
set(LUCIORA_SHARED_DEPS_ROOT "" CACHE PATH "Shared third-party dependency install root built for RadRay")
set(LUCIORA_SHARED_DEPS_TRIPLET "" CACHE STRING "Dependency triplet subdirectory under LUCIORA_SHARED_DEPS_ROOT")
set(LUCIORA_SHARED_DEPS_CONFIG "" CACHE STRING "Dependency configuration subdirectory under LUCIORA_SHARED_DEPS_ROOT")
if(NOT LUCIORA_SHARED_DEPS_ROOT OR NOT LUCIORA_SHARED_DEPS_TRIPLET OR NOT LUCIORA_SHARED_DEPS_CONFIG)
    message(FATAL_ERROR "LUCIORA_SHARED_DEPS_ROOT, LUCIORA_SHARED_DEPS_TRIPLET, and LUCIORA_SHARED_DEPS_CONFIG are required.")
endif()
foreach(_dep IN ITEMS fmt spdlog magic_enum xxHash yyjson)
    set(_prefix "${LUCIORA_SHARED_DEPS_ROOT}/${_dep}/${LUCIORA_SHARED_DEPS_TRIPLET}/${LUCIORA_SHARED_DEPS_CONFIG}")
    if(NOT EXISTS "${_prefix}")
        message(FATAL_ERROR "Missing shared dependency prefix: ${_prefix}")
    endif()
    list(PREPEND CMAKE_PREFIX_PATH "${_prefix}")
endforeach()
unset(_dep)
unset(_prefix)

foreach(feature DX VULKAN CUDA METAL METAL4 HIP FALLBACK GUI CLANG_CXX REMOTE SIMD TRACY)
    set(LUISA_COMPUTE_ENABLE_${feature} OFF CACHE BOOL "" FORCE)
endforeach()
set(LUISA_COMPUTE_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(LUISA_COMPUTE_USE_SYSTEM_STL ON CACHE BOOL "" FORCE)
set(LUISA_COMPUTE_USE_SYSTEM_LIBS OFF CACHE BOOL "" FORCE)
set(LUISA_COMPUTE_USE_SYSTEM_SPDLOG ON CACHE BOOL "" FORCE)
set(LUISA_COMPUTE_USE_SYSTEM_XXHASH ON CACHE BOOL "" FORCE)
set(LUISA_COMPUTE_USE_SYSTEM_YYJSON ON CACHE BOOL "" FORCE)
set(LUISA_COMPUTE_USE_SYSTEM_MAGIC_ENUM ON CACHE BOOL "" FORCE)
set(LUISA_COMPUTE_ENABLE_DXIL_BUILDER ON CACHE BOOL "" FORCE)
set(LUISA_COMPUTE_ENABLE_DSL ON CACHE BOOL "" FORCE)
# native/cmake/lto.cmake owns Full LTO; keep Luisa's internal IPO toggle off to avoid ThinLTO flags.
set(LUISA_COMPUTE_ENABLE_LTO OFF CACHE BOOL "" FORCE)
add_subdirectory("${LUISA_SOURCE_DIR}" lc EXCLUDE_FROM_ALL)
# Decouple Luisa logging from spdlog headers so runtime shaders and RadRay share zero spdlog ABI surface.
target_compile_definitions(luisa-compute-ext INTERFACE LUISA_CUSTOM_LOGGER=1)
# Upstream dynamic_module.cpp and constant_data.cpp relied on <spdlog/spdlog.h> transitively including <mutex>.
if(MSVC)
    set(_luciora_force_mutex "$<$<COMPILE_LANGUAGE:CXX>:/FImutex>")
else()
    set(_luciora_force_mutex "$<$<COMPILE_LANGUAGE:CXX>:SHELL:-include mutex>")
endif()
target_compile_options(luisa-compute-core PRIVATE "${_luciora_force_mutex}")
target_compile_options(luisa-compute-ast PRIVATE "${_luciora_force_mutex}")
unset(_luciora_force_mutex)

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
string(APPEND content "set(LuisaCompiler_LTO_ENABLED \"${LUCIORA_LTO_ENABLED}\")\n")
string(APPEND content "set(LuisaCompiler_CUSTOM_LOGGER ON)\n")
string(APPEND content "set(LuisaCompiler_SHARED_DEPS ON)\n")
string(APPEND content "get_filename_component(_sdk \"\${CMAKE_CURRENT_LIST_DIR}/../../..\" ABSOLUTE)\n")
set(shared_files "")
foreach(target IN LISTS shared)
    list(APPEND shared_files "$<TARGET_FILE_NAME:${target}>")
endforeach()
string(APPEND content "set(LuisaCompiler_SHARED_FILES \"${shared_files}\")\n")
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
foreach(path BTree/include
        marl/include half/include dxil_builder/include spirv-headers/include SPIRV-Tools/include)
    install(DIRECTORY "${ext}/${path}/" DESTINATION include FILES_MATCHING
            PATTERN "*.h" PATTERN "*.hpp" PATTERN "*.inl" PATTERN ".git" EXCLUDE)
endforeach()
install(DIRECTORY "${ext}/glslang/SPIRV" DESTINATION include FILES_MATCHING PATTERN "*.h" PATTERN "*.hpp*")
install(FILES "${ext}/glslang/glslang/Include/visibility.h" DESTINATION include/glslang/Include)

install(FILES "${LUISA_SOURCE_DIR}/LICENSE" DESTINATION licenses RENAME LuisaCompute.txt)
foreach(component spdlog magic_enum xxHash reproc yyjson half BTree glslang SPIRV-Tools spirv-headers)
    file(GLOB license "${ext}/${component}/LICENSE" "${ext}/${component}/LICENSE.md" "${ext}/${component}/LICENSE.txt")
    install(FILES ${license} DESTINATION licenses RENAME "${component}.txt")
endforeach()
