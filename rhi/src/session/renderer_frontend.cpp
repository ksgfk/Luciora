#include <luciora/session/renderer_frontend.h>

#include <algorithm>
#include <cstring>
#include <chrono>
#include <utility>

#include <radray/logger.h>
#include <radray/profiler.h>

namespace luciora {
RendererFrontend::RendererFrontend(luciora_gpu_renderer* owner, RenderChannel& session, Renderer& renderer, const radray::shared_ptr<ProgramSource>& defaults)
    : Progress(owner, session, renderer), Resources(owner, renderer, Progress, defaults) {}

bool RendererFrontend::Submit(const luciora_gpu_batch_desc& desc, luciora_gpu_submit_result& out) {
    const auto start = (desc.flags & LUCIORA_GPU_BATCH_MEASURE) && desc.host_submit_ns
                           ? std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count()
                           : 0;
    RADRAY_PROFILE_SCOPE_N("Luciora.Frontend.Freeze");
    {
        RADRAY_PROFILE_SCOPE_N("Luciora.Frontend.QueueCapacity");
        Progress._session.WaitUntil([&] { return Progress._session.HasCapacity() || !Progress.Open(); });
    }
    if (!Progress.Open()) {
        Progress.Snapshot(out.progress);
        return false;
    }
    auto& envelope = _envelopes[Progress._enqueued % 2];
    envelope.Reset();
    if (desc.dirty_count && !desc.dirty_ranges) return Progress.FailInput(out);
    auto frozen = desc;
    frozen.dirty_ranges = nullptr;
    frozen.dirty_count = 0;
    if (!envelope.Freeze(frozen)) return Progress.FailInput(out);
    for (auto range : std::span(desc.dirty_ranges, desc.dirty_count)) {
        auto* buffer = ResolveHandle(Progress._owner, range.buffer);
        if (!buffer || !BufferContainsRange(*buffer, range.offset, range.length) || !(buffer->Usage & LUCIORA_GPU_BUFFER_MAP_WRITE) ||
            (buffer->Usage & LUCIORA_GPU_BUFFER_COPY_DST)) {
            return Progress.FailInput(out);
        }
        if (IsHostVisibleBuffer(*buffer)) {
            if (!buffer->Gpu->FlushMappedRange({range.offset, range.length})) return Progress.FailInput(out);
        } else {
            auto* copy = static_cast<radray::byte*>(envelope.Memory().allocate(range.length, 1));
            std::memcpy(copy, buffer->ShadowHost.data() + range.offset, range.length);
            envelope.Shadows.push_back({buffer->Gpu, range.offset, {copy, size_t(range.length)}});
        }
    }
    for (auto query : std::span(desc.queries, desc.query_count)) {
        if (query.reserved || !ResolveHandle(Progress._owner, query.pool) || query.slot >= query.pool->Storage->Slots.size()) {
            return Progress.FailInput(out);
        }
    }
    const auto seq = Progress._enqueued + 1;
    for (auto query : std::span(desc.queries, desc.query_count)) {
        auto& pool = *query.pool->Storage;
        std::lock_guard lock(pool.Mutex);
        pool.Slots[query.slot] = {seq, 0, false};
    }
    std::swap(envelope.Resources, Resources.Pending());
    envelope.NativeSubmitNs = start;
    envelope.Sequence = Progress._enqueued = out.sequence = seq;
#ifdef RADRAY_ENABLE_PROFILER
    if ((desc.flags & LUCIORA_GPU_BATCH_MEASURE) && seq % 128 == 0) ZoneTextF("%llu", static_cast<unsigned long long>(seq));
#endif
    if (desc.latency_frame_id) Progress.MarkLatency(desc.latency_frame_id, radray::gpu::LatencyMarker::SimulationEnd);
    Progress._session.Publish({&Progress, &envelope, +[](void* tracker, void* batch) {
                                   static_cast<SubmissionTracker*>(tracker)->Consume(*static_cast<BatchEnvelope*>(batch));
                               }});
    Progress.SampleProgress();
    Progress.Snapshot(out.progress);
    Progress._renderer.Buffers().Advance(seq);
    return true;
}

}  // namespace luciora
