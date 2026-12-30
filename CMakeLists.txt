cmake_minimum_required(VERSION 3.26)

project(Luciora LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

find_package(LuisaCompute CONFIG REQUIRED COMPONENTS dsl dxil_codegen spirv_codegen)

add_subdirectory(native/shader_codegen)
