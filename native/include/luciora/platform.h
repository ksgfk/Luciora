#pragma once

#if defined(_WIN32)
#define LUCIORA_PLATFORM_WINDOWS 1
#elif defined(__linux__)
#define LUCIORA_PLATFORM_LINUX 1
#else
#error Unsupported Luciora platform
#endif

#if defined(__clang__)
#define LUCIORA_COMPILER_CLANG 1
#elif defined(_MSC_VER)
#define LUCIORA_COMPILER_MSVC 1
#elif defined(__GNUC__)
#define LUCIORA_COMPILER_GCC 1
#else
#error Unsupported Luciora compiler
#endif

#if defined(LUCIORA_PLATFORM_WINDOWS)
#if defined(LUCIORA_SCENE_EXPORTS)
#define LUCIORA_SCENE_API __declspec(dllexport)
#else
#define LUCIORA_SCENE_API __declspec(dllimport)
#endif
#if defined(LUCIORA_GPU_EXPORTS)
#define LUCIORA_GPU_API __declspec(dllexport)
#else
#define LUCIORA_GPU_API __declspec(dllimport)
#endif
#if defined(LUCIORA_LUISA_ADAPTER_EXPORTS)
#define LUCIORA_LUISA_ADAPTER_API __declspec(dllexport)
#else
#define LUCIORA_LUISA_ADAPTER_API __declspec(dllimport)
#endif
#if defined(__cplusplus)
#include <cstddef>
#ifndef _DLL
#error "Luciora requires the dynamic CRT"
#endif
#if defined(_ITERATOR_DEBUG_LEVEL)
#if defined(_DEBUG)
static_assert(_ITERATOR_DEBUG_LEVEL == 2, "Debug requires the /MDd Debug CRT and STL iterator checks");
#else
static_assert(_ITERATOR_DEBUG_LEVEL == 0, "Release requires the /MD release CRT");
#endif
#endif
#endif
#else
#define LUCIORA_SCENE_API __attribute__((visibility("default")))
#define LUCIORA_GPU_API __attribute__((visibility("default")))
#define LUCIORA_LUISA_ADAPTER_API __attribute__((visibility("default")))
#endif
