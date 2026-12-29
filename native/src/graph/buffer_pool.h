#pragma once

#include <cstdint>

#include <radray/runtime/rdg.h>
#include <radray/types.h>
#include <luciora/gpu.h>
#include "abi/resource_handles.h"

namespace luciora {
class BufferPool final {
public:
    bool Prewarm(radray::gpu::Device& gpu);
    static bool Valid(const luciora_gpu_buffer_desc& desc, uint64_t maxSize);
    static radray::GpuBufferMemory SelectFenceRotatedMemory(radray::gpu::BufferUses gpuUses) noexcept;
    static radray::unique_ptr<luciora_gpu_buffer> Allocate(radray::gpu::Device& gpu, uint32_t uses, uint64_t size);
    radray::unique_ptr<luciora_gpu_buffer> Take(uint32_t uses, uint64_t size, uint64_t completed);
    void Retire(radray::unique_ptr<luciora_gpu_buffer> entry, uint64_t sequence);
    void Advance(uint64_t submitted);

private:
    struct Retired {
        radray::unique_ptr<luciora_gpu_buffer> Entry;
        uint64_t Sequence{};
    };

    radray::unordered_map<uint64_t, radray::vector<Retired>> _pool;
    uint64_t _poolBytes{};
    uint64_t _nextExpiry{UINT64_MAX};
};
}  // namespace luciora
