#include <luciora/runtime.h>

#include <cstddef>

static_assert(offsetof(luciora_vulkan_borrow_desc, Queues) == 40);
static_assert(offsetof(luciora_vulkan_borrow_desc, QueueCount) == 64);
static_assert(offsetof(luciora_vulkan_borrow_desc, Flags) == 76);
static_assert(offsetof(luciora_vulkan_borrow_desc, Features) == 80);
static_assert(offsetof(luciora_latency_timing_sample, GpuRenderEndTimeUs) == 104);

int main() {
    luciora_vulkan_borrow_desc desc{};
    desc.StructSize = sizeof(desc);
    desc.AbiVersion = 2;
    auto* ctx = reinterpret_cast<luciora_runtime*>(&desc);
    if (luciora_runtime_create_borrowed_vulkan(&desc, &ctx) != LUCIORA_RUNTIME_INVALID_ARGUMENT || ctx) return 1;
    if (luciora_runtime_has_low_latency(ctx)) return 2;
    if (luciora_runtime_set_sleep_mode(ctx, 1, 0, 1, 0) != LUCIORA_RUNTIME_INVALID_ARGUMENT) return 3;
    if (luciora_runtime_sleep(ctx, 0, 0) != LUCIORA_RUNTIME_INVALID_ARGUMENT) return 4;
    if (luciora_runtime_set_latency_marker(ctx, 1, 0, 8) != LUCIORA_RUNTIME_INVALID_ARGUMENT) return 5;
    uint32_t count = 999;
    if (luciora_runtime_get_latency_timings(ctx, 0, nullptr, 1, &count) != LUCIORA_RUNTIME_INVALID_ARGUMENT || count != 0) return 6;
    luciora_runtime_destroy(ctx);
}
