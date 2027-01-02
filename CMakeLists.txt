cmake_minimum_required(VERSION 3.26)

project(Luciora LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

option(LUCIORA_BUILD_SHADER_CODEGEN "Build shader code generators" ON)
option(LUCIORA_BUILD_RUNTIME "Build the client runtime" ON)
include(CTest)

if(LUCIORA_BUILD_SHADER_CODEGEN OR LUCIORA_BUILD_RUNTIME)
    find_package(LuisaCompute CONFIG REQUIRED COMPONENTS dsl dxil_codegen spirv_codegen)
    add_subdirectory(native/shader_codegen)
endif()
if(LUCIORA_BUILD_RUNTIME)
    find_package(RadRay CONFIG REQUIRED COMPONENTS gpu gpu_impl runtime)
    add_subdirectory(native/core)
    add_subdirectory(native/resources)
    add_subdirectory(native/runtime)
endif()
