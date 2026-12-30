#pragma once

#if defined(_WIN32)
#define LUCIORA_EXPORT __declspec(dllexport)
#define LUCIORA_IMPORT __declspec(dllimport)
#elif defined(__linux__)
#define LUCIORA_EXPORT __attribute__((visibility("default")))
#define LUCIORA_IMPORT
#else
#error Unsupported Luciora platform
#endif
