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
#if defined(LUCIORA_RUNTIME_EXPORTS)
#define LUCIORA_API __declspec(dllexport)
#else
#define LUCIORA_API __declspec(dllimport)
#endif
#else
#define LUCIORA_API __attribute__((visibility("default")))
#endif
