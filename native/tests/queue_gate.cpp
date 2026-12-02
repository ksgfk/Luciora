#include <raynium/abi/runtime_handle.h>
#include <raynium_queue_gate_export.h>

extern "C" RAYNIUM_QUEUE_GATE_EXPORT int setQueueGate(rn_runtime* runtime, radray::gpu::Fence** gate, int hold) noexcept {
    if (!runtime || !gate) return -1;
    auto& queue = runtime->Runtime.Queue;
    if (hold) {
        if (*gate) return -1;
        auto fence = runtime->Runtime.Device.CreateFence().Release();
        if (!fence) return -1;
        const radray::gpu::FenceWaitDescriptor wait{fence.get(), 1};
        if (!queue.Submit({.WaitFences = {&wait, 1}})) return -1;
        *gate = fence.release();
    } else {
        if (!*gate) return -1;
        radray::unique_ptr<radray::gpu::Fence> fence(std::exchange(*gate, nullptr));
        if (!fence->Signal(1)) return -1;
        queue.Wait();
    }
    return 0;
}
