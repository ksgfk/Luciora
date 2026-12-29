#include "graph/buffer_pool.h"

#include <algorithm>
#include <climits>
#include <cstring>

#include <radray/logger.h>
#include <radray/profiler.h>

#include "platform/capture_probe.h"

namespace luciora {
namespace {
constexpr uint64_t kMaxPooledBuffer = 16u << 20;
constexpr uint64_t kPoolBudget = 64u << 20;
constexpr uint64_t kIdleSubmissions = 120;

uint64_t PoolKey(uint32_t usage, uint64_t size) {
    return (uint64_t(usage & ~(LUCIORA_GPU_BUFFER_COPY_DST | LUCIORA_GPU_BUFFER_MAP_WRITE)) << 32) | size;
}

bool IsHostUploadEntry(const luciora_gpu_buffer& entry) noexcept {
    if (!entry.Gpu) return false;
    const auto* nativeBuf = entry.Gpu->GetBuffer();
    return entry.Gpu->GetDesc().Memory == radray::GpuBufferMemory::HostUpload &&
           nativeBuf != nullptr &&
           nativeBuf->GetDesc().Memory == radray::gpu::MemoryType::HostUpload;
}

bool RefreshAndCheckGpuUploadDisabled() noexcept {
    bool transitioned = false;
    const auto reason = platform::RefreshCaptureProbeIfEnabled(&transitioned);
    if (transitioned) {
        RADRAY_INFO_LOG("GPU upload heap disabled at runtime ({}); falling back to HostUpload/HostOnly",
                        platform::GpuUploadDisableReasonName(reason));
    }
    return reason != platform::GpuUploadDisableReason::None;
}
}  // namespace

bool BufferPool::Valid(const luciora_gpu_buffer_desc& desc, uint64_t maxSize) {
    const uint32_t uses = desc.usage & ~LUCIORA_GPU_BUFFER_CLIENT_STORAGE;
    return desc.struct_size == sizeof(desc) && uses && !(uses & ~2047u) && desc.size &&
           (!(uses & LUCIORA_GPU_BUFFER_FENCE_ROTATED) || ((uses & LUCIORA_GPU_BUFFER_MAP_WRITE) && !(uses & LUCIORA_GPU_BUFFER_COPY_DST))) &&
           desc.size <= maxSize && desc.size <= PTRDIFF_MAX &&
           (!(uses & LUCIORA_GPU_BUFFER_MAP_READ) || !(uses & ~(LUCIORA_GPU_BUFFER_MAP_READ | LUCIORA_GPU_BUFFER_COPY_DST)));
}

radray::GpuBufferMemory BufferPool::SelectFenceRotatedMemory(radray::gpu::BufferUses gpuUses) noexcept {
    if (gpuUses == radray::gpu::BufferUse::CopySource || platform::IsGpuUploadHeapDisabled()) {
        return radray::GpuBufferMemory::HostUpload;
    }
    return radray::GpuBufferMemory::DeviceUploadWithFallback;
}

radray::unique_ptr<luciora_gpu_buffer> BufferPool::Allocate(radray::gpu::Device& gpu, uint32_t uses, uint64_t size) {
    auto entry = radray::make_unique<luciora_gpu_buffer>();
    entry->Size = size;
    entry->Usage = uses;
    radray::gpu::BufferUses gpuUses{};
    if (uses & LUCIORA_GPU_BUFFER_COPY_SRC) gpuUses |= radray::gpu::BufferUse::CopySource;
    if (uses & LUCIORA_GPU_BUFFER_COPY_DST) gpuUses |= radray::gpu::BufferUse::CopyDestination;
    if (uses & LUCIORA_GPU_BUFFER_VERTEX) gpuUses |= radray::gpu::BufferUse::Vertex;
    if (uses & LUCIORA_GPU_BUFFER_INDEX) gpuUses |= radray::gpu::BufferUse::Index;
    if (uses & LUCIORA_GPU_BUFFER_UNIFORM) gpuUses |= radray::gpu::BufferUse::CBuffer;
    if (!(uses & LUCIORA_GPU_BUFFER_MAP_READ) && (uses & (LUCIORA_GPU_BUFFER_TEXEL | LUCIORA_GPU_BUFFER_VERTEX | LUCIORA_GPU_BUFFER_INDEX))) gpuUses |= radray::gpu::BufferUse::Resource;
    if (uses & LUCIORA_GPU_BUFFER_INDIRECT) gpuUses |= radray::gpu::BufferUse::Indirect | radray::gpu::BufferUse::CopySource;
    if (uses & LUCIORA_GPU_BUFFER_MAP_READ) return entry;
    if (uses & (LUCIORA_GPU_BUFFER_VERTEX | LUCIORA_GPU_BUFFER_INDEX)) size = (size + 3u) & ~uint64_t{3};
    if (uses & LUCIORA_GPU_BUFFER_FENCE_ROTATED) {
        // A map-only allocation still needs a valid upload-buffer binding.
        if (!gpuUses) gpuUses = radray::gpu::BufferUse::CopySource;
        if (gpuUses != radray::gpu::BufferUse::CopySource) {
            (void)RefreshAndCheckGpuUploadDisabled();
        }
        const auto memory = SelectFenceRotatedMemory(gpuUses);
        entry->Gpu = radray::GpuBuffer::Create(gpu, {size, gpuUses, memory}).Release();
        if (!entry->Gpu) return {};
        entry->Mapped = entry->Gpu->GetMappedData().Get();
        if (!entry->Mapped) return {};
    } else {
        entry->Gpu = radray::GpuBuffer::Create(gpu, {size, gpuUses | radray::gpu::BufferUse::CopyDestination}).Release();
        if (!entry->Gpu) return {};
    }
    return entry;
}

bool BufferPool::Prewarm(radray::gpu::Device& gpu) {
    const auto disableReason = platform::RefreshCaptureProbe();
    if (disableReason != platform::GpuUploadDisableReason::None) {
        RADRAY_INFO_LOG("GPU upload heap disabled ({}); falling back to HostUpload/HostOnly",
                        platform::GpuUploadDisableReasonName(disableReason));
    }
    constexpr uint64_t kPrewarmSize = 512u << 10;
    for (uint32_t binding : {LUCIORA_GPU_BUFFER_UNIFORM, LUCIORA_GPU_BUFFER_COPY_SRC}) {
        const uint32_t usage = LUCIORA_GPU_BUFFER_FENCE_ROTATED | LUCIORA_GPU_BUFFER_MAP_WRITE | binding;
        auto entry = Allocate(gpu, usage, kPrewarmSize);
        if (!entry) return false;
        _pool[PoolKey(usage, kPrewarmSize)].push_back({std::move(entry), 0});
        _poolBytes += kPrewarmSize;
    }
    _nextExpiry = kIdleSubmissions;
    return true;
}

radray::unique_ptr<luciora_gpu_buffer> BufferPool::Take(uint32_t uses, uint64_t size, uint64_t completed) {
    if (size > kMaxPooledBuffer || (uses & LUCIORA_GPU_BUFFER_MAP_READ)) {
#ifdef RADRAY_ENABLE_PROFILER
        static uint64_t bypasses = 0;
        RADRAY_PROFILE_PLOT("Luciora.BufferPool.TakeBypasses", double(++bypasses));
#endif
        return {};
    }
    auto found = _pool.find(PoolKey(uses, size));
    if (found == _pool.end()) {
#ifdef RADRAY_ENABLE_PROFILER
        static uint64_t misses = 0;
        RADRAY_PROFILE_PLOT("Luciora.BufferPool.TakeMisses", double(++misses));
#endif
        return {};
    }
    const bool disableGpuUpload =
        (uses & LUCIORA_GPU_BUFFER_FENCE_ROTATED) != 0u && RefreshAndCheckGpuUploadDisabled();
    auto& bucket = found->second;
    for (size_t i = bucket.size(); i > 0; --i) {
        auto& retired = bucket[i - 1];
        if (retired.Sequence > completed || retired.Entry->Gpu->UseCount() != 1) continue;
        if (disableGpuUpload && !IsHostUploadEntry(*retired.Entry)) {
            // Fence completed and no GPU owner remains; evict incompatible DeviceUpload entry.
            _poolBytes -= retired.Entry->Size;
            if (i != bucket.size()) retired = std::move(bucket.back());
            bucket.pop_back();
            continue;
        }
        auto entry = std::move(retired.Entry);
        if (i != bucket.size()) retired = std::move(bucket.back());
        bucket.pop_back();
        if (bucket.empty()) _pool.erase(found);
        entry->Usage = uses;
        _poolBytes -= size;
#ifdef RADRAY_ENABLE_PROFILER
        static uint64_t hits = 0;
        RADRAY_PROFILE_PLOT("Luciora.BufferPool.TakeHits", double(++hits));
#endif
        return entry;
    }
    if (bucket.empty()) _pool.erase(found);
#ifdef RADRAY_ENABLE_PROFILER
    static uint64_t unavailable = 0;
    RADRAY_PROFILE_PLOT("Luciora.BufferPool.TakeUnavailable", double(++unavailable));
#endif
    return {};
}

void BufferPool::Retire(radray::unique_ptr<luciora_gpu_buffer> entry, uint64_t sequence) {
    if (IsReadbackBuffer(*entry)) {
#ifdef RADRAY_ENABLE_PROFILER
        static uint64_t readback = 0;
        RADRAY_PROFILE_PLOT("Luciora.BufferPool.RetireReadbackRejected", double(++readback));
#endif
        return;
    }
    if (entry->Size > kMaxPooledBuffer) {
#ifdef RADRAY_ENABLE_PROFILER
        static uint64_t oversized = 0;
        RADRAY_PROFILE_PLOT("Luciora.BufferPool.RetireOversizedRejected", double(++oversized));
#endif
        return;
    }
    if (entry->Size > kPoolBudget - _poolBytes) {
#ifdef RADRAY_ENABLE_PROFILER
        static uint64_t overBudget = 0;
        RADRAY_PROFILE_PLOT("Luciora.BufferPool.RetireOverBudgetRejected", double(++overBudget));
#endif
        return;
    }
    if ((entry->Usage & LUCIORA_GPU_BUFFER_FENCE_ROTATED) != 0u &&
        platform::IsGpuUploadHeapDisabled() &&
        !IsHostUploadEntry(*entry)) {
        return;
    }
    radray::vector<radray::byte>().swap(entry->ShadowHost);
    entry->Mapped = entry->Gpu->GetMappedData().Get();
    const auto key = PoolKey(entry->Usage, entry->Size);
    _poolBytes += entry->Size;
    _pool[key].push_back({std::move(entry), sequence});
    _nextExpiry = std::min(_nextExpiry, sequence + kIdleSubmissions);
#ifdef RADRAY_ENABLE_PROFILER
    static uint64_t accepted = 0;
    RADRAY_PROFILE_PLOT("Luciora.BufferPool.RetiredAccepted", double(++accepted));
#endif
}

void BufferPool::Advance(uint64_t submitted) {
    (void)RefreshAndCheckGpuUploadDisabled();
    if (submitted < _nextExpiry) {
#ifdef RADRAY_ENABLE_PROFILER
        uint64_t entries = 0;
        for (const auto& [key, bucket] : _pool) {
            (void)key;
            entries += bucket.size();
        }
        RADRAY_PROFILE_PLOT("Luciora.BufferPool.Bytes", double(_poolBytes));
        RADRAY_PROFILE_PLOT("Luciora.BufferPool.Entries", double(entries));
#endif
        return;
    }
    _nextExpiry = UINT64_MAX;
    for (auto it = _pool.begin(); it != _pool.end();) {
        std::erase_if(it->second, [&](Retired& item) {
            const auto expiry = item.Sequence + kIdleSubmissions;
            if (expiry <= submitted) {
                _poolBytes -= item.Entry->Size;
#ifdef RADRAY_ENABLE_PROFILER
                static uint64_t expired = 0;
                static uint64_t expiredBytes = 0;
                RADRAY_PROFILE_PLOT("Luciora.BufferPool.ExpiredEntries", double(++expired));
                expiredBytes += item.Entry->Size;
                RADRAY_PROFILE_PLOT("Luciora.BufferPool.ExpiredBytes", double(expiredBytes));
#endif
                return true;
            }
            _nextExpiry = std::min(_nextExpiry, expiry);
            return false;
        });
        if (it->second.empty())
            it = _pool.erase(it);
        else
            ++it;
    }
#ifdef RADRAY_ENABLE_PROFILER
    uint64_t entries = 0;
    for (const auto& [key, bucket] : _pool) {
        (void)key;
        entries += bucket.size();
    }
    RADRAY_PROFILE_PLOT("Luciora.BufferPool.Bytes", double(_poolBytes));
    RADRAY_PROFILE_PLOT("Luciora.BufferPool.Entries", double(entries));
#endif
}
}  // namespace luciora
