#include <raynium/session/renderer_frontend.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <utility>

#include <radray/logger.h>
#include <radray/profiler.h>
#include <raynium/tape/output_pass.h>

namespace raynium {
namespace {
uint64_t NextMaterialHandle() {
    static std::atomic<uint64_t> nextHandle{1};
    const uint64_t id = nextHandle.fetch_add(1, std::memory_order_relaxed);
    if (!id) RADRAY_ABORT("Material handle space exhausted");
    return id;
}
}  // namespace

RendererFrontend::RendererFrontend(rn_renderer* owner, RenderChannel& session, Renderer& renderer, const radray::shared_ptr<const SrpPackSource>& defaults)
    : _owner(owner), _session(session), _renderer(renderer) {
    if (defaults) _packSources.push_back(defaults);
    _session.SetIdlePoll([this] { return _pendingReads && Collect() && _pendingReads; });
}

RendererFrontend::~RendererFrontend() {
    _session.SetIdlePoll({});
}

radray::shared_ptr<const SrpPackSource> RendererFrontend::DecodePack(const rn_shader_pack_bytes& blob) {
    if (!blob.data || !blob.size || blob.size > kShaderPackMaxSize) return {};
    const std::span bytes{static_cast<const radray::byte*>(blob.data), size_t(blob.size)};
    std::erase_if(_packSources, [](const auto& source) { return source.expired(); });
    for (const auto& weak : _packSources) {
        if (auto source = weak.lock(); source && std::ranges::equal(source->Bytes, bytes)) return source;
    }
    auto source = radray::make_shared<SrpPackSource>();
    if (!ReadSrpShaderPack(bytes, source->Pack)) return {};
    source->Bytes.assign(bytes.begin(), bytes.end());
    _packSources.push_back(source);
    return source;
}

bool RendererFrontend::ReplaceShaderPacks(std::span<const rn_shader_pack_bytes> blobs) {
    if (!Open()) return false;
    radray::vector<radray::shared_ptr<const SrpPackSource>> packs;
    decltype(_shaderIds) ids;
    for (auto blob : blobs) {
        auto source = DecodePack(blob);
        if (!source) return false;
        packs.push_back(source);
        for (const auto& shader : source->Pack.Shaders) {
            if (shader.Id == "raynium:output") {
                for (const auto& pass : shader.Passes) {
                    if (pass.LightMode == "raynium:immediate" && pass.KeywordMask == 0 &&
                        !OutputPassResources::Accepts(source->Pack.Families[pass.Family])) {
                        RADRAY_ERR_LOG("Mounted raynium:output does not match the fullscreen output interface");
                        return false;
                    }
                }
            }
            if (!ids.insert(shader.Id).second) {
                RADRAY_ERR_LOG("Duplicate mounted shader {}", shader.Id);
                return false;
            }
        }
    }
    auto& changes = _pending.MaterialChanges;
    if (!changes.empty() && std::holds_alternative<MountShaderPacks>(changes.back())) changes.pop_back();
    changes.emplace_back(MountShaderPacks{++_shaderGeneration, std::move(packs)});
    _shaderIds.swap(ids);
    return true;
}

bool RendererFrontend::RegisterMaterial(std::string_view shader, uint64_t& handle) {
    if (!Open() || !_shaderIds.contains(shader)) {
        RADRAY_ERR_LOG("Cannot register unmounted material {}", shader);
        return false;
    }
    const uint64_t id = NextMaterialHandle();
    _pending.MaterialChanges.emplace_back(raynium::RegisterMaterial{id, _shaderGeneration, radray::string(shader)});
    _materialHandles.insert(id);
    handle = id;
    return true;
}

bool RendererFrontend::RemoveMaterial(uint64_t handle) {
    if (!_materialHandles.erase(handle)) {
        RADRAY_ERR_LOG("Material handle does not belong to this renderer or has already been released");
        return false;
    }
    _pending.MaterialChanges.emplace_back(ReleaseMaterial{handle});
    return true;
}

bool RendererFrontend::Open() {
    return !_flags.load(std::memory_order_acquire);
}

void RendererFrontend::RemoveModelMesh(int32_t id) {
    _pending.RemovedModelMeshes.push_back(id);
}

void RendererFrontend::Snapshot(rn_wait_result& out) {
    out.flags = _flags.load();
    if (out.flags && _consumed.load() < _enqueued)
        _session.WaitUntil([this] { return _consumed.load() == _enqueued; });
    out.completed_sequence = _completed.load();
    out.submitted_sequence = _submitted.load();
    out.consumed_sequence = _consumed.load();
    out.presented_frames = _presented.load();
    out.reserved = 0;
    if (_hasWrites.load(std::memory_order_acquire)) {
        std::lock_guard lock(_publishMutex);
        while (!_writes.empty() && _writes.front().Sequence <= out.completed_sequence) {
            for (const auto& write : _writes.front().Writes) ApplyHostBufferWrite(write);
            _writes.pop_front();
        }
        _hasWrites.store(!_writes.empty());
    }
}

// Caller holds _progressMutex. A span includes every following packet that issued no GPU work.
void RendererFrontend::RetireReady(uint64_t done) {
    while (_spanCount && !_spans[0].Readback && _spans[0].Ticket <= done) {
        _completed.store(_spans[0].LastPacket, std::memory_order_release);
        _spans[0] = _spans[1];
        --_spanCount;
    }
}

void RendererFrontend::Advance(uint64_t done) {
    std::lock_guard lock(_progressMutex);
    done = std::min(done, _submittedGpuTicket);
    if (done > _completedGpuTicket.load()) _completedGpuTicket.store(done);
    RetireReady(done);
}

void RendererFrontend::SettleDeviceLoss() {
    if (_renderer.Runtime().GetDevice().IsDeviceLost() && Open()) {
        _session.Barrier([this] { return Collect(true); });
    }
}

void RendererFrontend::SampleProgress() {
    if (!Open()) return;
    if (_session.IsInline() && _pendingReads) {
        Collect();
        return;
    }
    const auto done = _renderer.Pipeline().SampleFence();
    if (_renderer.Runtime().GetDevice().IsDeviceLost()) {
        SettleDeviceLoss();
        return;
    }
    Advance(done);
}

bool RendererFrontend::FailInput(rn_submit_result& out) {
    RADRAY_ERR_LOG("Invalid frame submission");
    _session.Barrier([this] { return Collect(true); });
    Snapshot(out.progress);
    return false;
}

bool RendererFrontend::Submit(const rn_batch_desc& desc, rn_submit_result& out) {
    RADRAY_PROFILE_SCOPE_N("Raynium.Frontend.Freeze");
    {
        RADRAY_PROFILE_SCOPE_N("Raynium.Frontend.QueueCapacity");
        _session.WaitUntil([&] { return _session.HasCapacity() || !Open(); });
    }
    if (!Open()) {
        Snapshot(out.progress);
        return false;
    }
    auto& envelope = _envelopes[_enqueued % 2];
    envelope.Reset();
    if (desc.dirty_count && !desc.dirty_ranges) return FailInput(out);
    auto frozen = desc;
    frozen.dirty_ranges = nullptr;
    frozen.dirty_count = 0;
    if (!envelope.Freeze(frozen)) return FailInput(out);
    for (auto range : std::span(desc.dirty_ranges, desc.dirty_count)) {
        auto* buffer = ResolveHandle(_owner, range.buffer);
        if (!buffer || !BufferContainsRange(*buffer, range.offset, range.length) || !(buffer->Usage & RN_BUFFER_MAP_WRITE) ||
            (buffer->Usage & RN_BUFFER_COPY_DST)) {
            return FailInput(out);
        }
        if (IsHostVisibleBuffer(*buffer)) {
            if (!buffer->Gpu->FlushMappedRange({range.offset, range.length})) return FailInput(out);
        } else {
            auto* copy = static_cast<radray::byte*>(envelope.Memory().allocate(range.length, 1));
            std::memcpy(copy, buffer->ShadowHost.data() + range.offset, range.length);
            envelope.Shadows.push_back({buffer->Gpu, range.offset, {copy, size_t(range.length)}});
        }
    }
    for (auto query : std::span(desc.queries, desc.query_count)) {
        if (query.reserved || !ResolveHandle(_owner, query.pool) || query.slot >= query.pool->Storage->Slots.size()) {
            return FailInput(out);
        }
    }
    const auto seq = _enqueued + 1;
    if (desc.capture_count && !_renderer.Pipeline().RegisterCaptures({desc.captures, desc.capture_count}, seq)) {
        return FailInput(out);
    }
    for (auto query : std::span(desc.queries, desc.query_count)) {
        auto& pool = *query.pool->Storage;
        std::lock_guard lock(pool.Mutex);
        pool.Slots[query.slot] = {seq, 0, false};
    }
    std::swap(envelope.Resources, _pending);
    envelope.Frontend = this;
    envelope.Sequence = _enqueued = out.sequence = seq;
#ifdef RADRAY_ENABLE_PROFILER
    if ((desc.flags & RN_BATCH_MEASURE) && seq % 128 == 0) ZoneTextF("%llu", static_cast<unsigned long long>(seq));
#endif
    _session.Publish(envelope);
    SampleProgress();
    Snapshot(out.progress);
    _renderer.Buffers().Advance(seq);
    return true;
}

void RendererFrontend::Consume(BatchEnvelope& envelope) {
    if (!Open()) {
        if (envelope.Batch.capture_count) {
            _renderer.Pipeline().CancelUnsubmittedCaptures({envelope.Batch.captures, envelope.Batch.capture_count});
        }
        envelope.Batch = {};
        _consumed.store(envelope.Sequence);
        _session.NotifyProgress();
        return;
    }
    RADRAY_PROFILE_SCOPE_N("Raynium.Worker.Frame");
    FrameExecution frame{};
    const bool queries = envelope.Batch.query_count != 0;
    const auto seq = envelope.Sequence;
    const bool ok = _renderer.SubmitFrame(_owner, envelope, frame, [this] { return OnSlotAvailable(); });
    envelope.Batch = {};
    if (ok || frame.Sequence) {
        const bool reads = frame.Sequence && (queries || _renderer.Pipeline().HasInFlightReadbacks(frame.Sequence));
        std::lock_guard lock(_progressMutex);
        if (frame.Sequence) {
            if (_spanCount == _spans.size()) RADRAY_ABORT("Unretired GPU ticket at slot reuse");
            _submittedGpuTicket = frame.Sequence;
            _spans[_spanCount++] = {frame.Sequence, seq, seq, reads};
            if (reads) ++_pendingReads;
        } else if (_spanCount) {
            _spans[_spanCount - 1].LastPacket = seq;
        }
        _consumed.store(seq);
        _submitted.store(seq);
        if (!_spanCount)
            _completed.store(seq);
        else
            RetireReady(_completedGpuTicket.load());
        if (frame.Presented) ++_presented;
    } else {
        _consumed.store(seq);
    }
    _session.NotifyProgress();
    if (!ok) Collect(true);
}

bool RendererFrontend::Wait(uint64_t sequence, int64_t timeout, rn_wait_result& out) {
    const auto start = std::chrono::steady_clock::now();
    auto remaining = [&]() -> int64_t {
        if (timeout < 0) return -1;
        const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count();
        return std::max<int64_t>(0, timeout - elapsed);
    };
    SampleProgress();
    if (sequence > _enqueued) {
        Snapshot(out);
        return false;
    }
    if (timeout && Open() && sequence > _submitted.load()) {
        RADRAY_PROFILE_SCOPE_N("Raynium.Frontend.WaitForSubmission");
        _session.WaitUntil([&] { return !Open() || sequence <= _submitted.load(); }, remaining());
    }
    while (timeout && Open() && sequence > _completed.load() && sequence <= _submitted.load()) {
        const auto left = remaining();
        if (!left) break;
        constexpr uint64_t kSliceNs = 2'000'000;
        RADRAY_PROFILE_SCOPE_N("Raynium.Frontend.WaitForGpu");
        uint64_t ticket{};
        {
            std::lock_guard lock(_progressMutex);
            for (size_t i = 0; i < _spanCount; ++i) {
                if (sequence <= _spans[i].LastPacket) {
                    ticket = _spans[i].Ticket;
                    break;
                }
            }
        }
        if (!ticket) break;
        const auto status = _renderer.Pipeline().WaitFence(ticket, left < 0 ? kSliceNs : std::min<uint64_t>(kSliceNs, left));
        if (status == radray::gpu::FenceStatus::DeviceLost) {
            SettleDeviceLoss();
            break;
        }
        if (status == radray::gpu::FenceStatus::Completed) {
            if (_session.IsInline())
                Collect();
            else
                Advance(ticket);
            _session.WaitUntil([&] { return !Open() || sequence <= _completed.load(); }, remaining());
            break;
        }
        _session.PumpSentMessages();
    }
    Snapshot(out);
    return !out.flags;
}

bool RendererFrontend::Flush(rn_wait_result& out) {
    _session.Barrier([&] {
        if (Open()) {
            _renderer.Finish();
            _renderer.Runtime().GetQueue().Wait();
            Collect(_renderer.IsTerminal());
        }
        return true;
    });
    Snapshot(out);
    return !out.flags && out.completed_sequence == _enqueued;
}

bool RendererFrontend::Collect(bool terminal) {
    if (!Open()) return false;
    auto& pipe = _renderer.Pipeline();
    auto& device = _renderer.Runtime().GetDevice();
    const auto done = pipe.SampleFence();
    {
        std::lock_guard progress(_progressMutex);
        if (!device.IsDeviceLost()) {
            const auto published = std::min(done, _submittedGpuTicket);
            if (published > _completedGpuTicket.load()) _completedGpuTicket.store(published);
            RetireReady(done);
        }
        while (!device.IsDeviceLost() && _spanCount && _spans[0].Ticket <= done) {
            auto& span = _spans[0];
            radray::vector<PublishedTimestamp> timestamps;
            radray::vector<HostBufferWrite> writes;
            if (!pipe.Collect(span.Ticket, writes, timestamps) || device.IsDeviceLost()) {
                terminal = true;
                break;
            }
            for (auto& value : timestamps) {
                std::lock_guard lock(value.Pool->Mutex);
                auto& slot = value.Pool->Slots[value.Slot];
                if (slot.Sequence == span.FirstPacket) slot = {span.FirstPacket, value.Ticks, true};
            }
            if (!writes.empty()) {
                std::lock_guard lock(_publishMutex);
                _writes.push_back({span.FirstPacket, std::move(writes)});
                _hasWrites.store(true);
            }
            span.Readback = false;
            --_pendingReads;
            RetireReady(done);
        }
    }
    const bool lost = device.IsDeviceLost();
    OnSlotAvailableTelemetry();
    if (terminal || lost) _flags.store(RN_SUBMIT_FLAG_TERMINAL_ERROR | (lost ? uint32_t(RN_SUBMIT_FLAG_DEVICE_LOST) : 0u));
    _session.NotifyProgress();
    return Open();
}

void RendererFrontend::OnSlotAvailableTelemetry() {
    rn_batch_telemetry report{};
    if (!_renderer.Pipeline().PopTelemetry(report)) return;
    std::lock_guard lock(_telemetryMutex);
    do {
        _telemetry.push_back(report);
    } while (_renderer.Pipeline().PopTelemetry(report));
}

bool RendererFrontend::OnSlotAvailable() {
    return Collect();
}

void RendererFrontend::DeviceFailure() {
    Collect(true);
}

bool RendererFrontend::PollCapture(uint64_t id, rn_capture_info& info, void* pixels, uint64_t capacity) {
    SampleProgress();
    return _renderer.Pipeline().PollCapture(id, _completedGpuTicket.load(std::memory_order_acquire), Open(), info, pixels, capacity);
}

bool RendererFrontend::CreateQueryPool(uint32_t count, rn_query_pool*& out) {
    auto& runtime = _renderer.Runtime();
    if (!Open() || !count || !runtime.GetDevice().GetCapabilities().Features.TimestampQueries ||
        !runtime.GetQueue().GetTimestampValidBits()) {
        return false;
    }
    auto pool = radray::make_unique<rn_query_pool>();
    pool->Storage = radray::IntrusivePtr<QueryPoolStorage>(new QueryPoolStorage(count));
    out = _queries.Insert(_owner, std::move(pool));
    return true;
}

bool RendererFrontend::RemoveQueryPool(rn_query_pool* pool) {
    if (!ResolveHandle(_owner, pool)) return false;
    delete _queries.Remove(pool);
    return true;
}

bool RendererFrontend::Query(rn_query_pool* pool, uint32_t first, std::span<rn_query_sample> samples, rn_wait_result& out) {
    SampleProgress();
    Snapshot(out);
    if (!ResolveHandle(_owner, pool)) return false;
    auto& storage = *pool->Storage;
    std::lock_guard lock(storage.Mutex);
    if (first > storage.Slots.size() || samples.size() > storage.Slots.size() - first) return false;
    for (size_t i = 0; i < samples.size(); ++i) {
        const auto& slot = storage.Slots[first + i];
        samples[i] = {slot.Available && slot.Sequence <= out.completed_sequence ? slot.Sequence : 0, slot.Ticks};
    }
    return true;
}

bool RendererFrontend::CreateTexture(const rn_texture_desc& desc, rn_texture*& out) {
    auto& device = _renderer.Runtime().GetDevice();
    if (!Open() || !ValidateTextureDesc(device.GetCapabilities(), desc)) return false;
    auto texture = radray::make_unique<rn_texture>();
    texture->Desc = DescribeSceneTexture(desc);
    texture->Flags = desc.flags;
    if (!(desc.flags & RN_TEXTURE_FRAME_LOCAL)) {
        texture->Texture = radray::GpuTexture::Create(device, texture->Desc).Release();
        if (!texture->Texture) {
            SettleDeviceLoss();
            return false;
        }
    }
    out = _textures.Insert(_owner, std::move(texture));
    return true;
}

bool RendererFrontend::RemoveTexture(rn_texture* texture) {
    if (!ResolveHandle(_owner, texture)) return false;
    delete _textures.Remove(texture);
    return true;
}

bool RendererFrontend::UploadTexture(const rn_texture_upload_desc& desc) {
    if (!Open() || !ResolveHandle(_owner, desc.texture)) return false;
    PendingTextureUpload upload;
    if (!PrepareTextureUpload(*desc.texture, desc, upload)) return false;
    _pending.TextureUploads.push_back(std::move(upload));
    return true;
}

bool RendererFrontend::RegisterPipeline(const rn_pipeline_desc& desc, rn_pipeline*& out) {
    if (!Open()) return false;
    auto& runtime = _renderer.Runtime();
    if (desc.struct_size != sizeof(desc)) return false;
    auto* worldSource = ResolveHandle(_owner, desc.world_source);
    if (desc.world_source && !worldSource) return false;
    auto material = desc;
    radray::shared_ptr<const SrpPackSource> pack;
    uint64_t originalHandle;
    {
        originalHandle = material.material;
        if (originalHandle) {
            if (desc.shader_pack || desc.shader_pack_size || !_materialHandles.contains(originalHandle)) return false;
        } else {
            pack = DecodePack({desc.shader_pack, desc.shader_pack_size});
            if (!pack || !desc.program || !material.light_mode || !material.variant) return false;
            const auto shader = std::ranges::find(pack->Pack.Shaders, std::string_view(desc.program), &SrpShaderRecord::Id);
            if (shader == pack->Pack.Shaders.end()) return false;
            const auto pass = std::ranges::find_if(shader->Passes, [&](const auto& p) {
                return p.LightMode == material.light_mode && p.KeywordMask == material.keyword_mask;
            });
            if (pass == shader->Passes.end() || !std::ranges::any_of(pack->Pack.Families[pass->Family].Variants,
                                                                     [&](const auto& v) { return v.Name == material.variant; })) return false;
            material.shader_pack = nullptr;
            material.shader_pack_size = 0;
        }
        material.material = NextMaterialHandle();
    }
    auto impl = ImmediatePipeline::Create(runtime.GetDevice(), material, _renderer.Pipeline().ShaderLibrary());
    if (!impl) {
        SettleDeviceLoss();
        return false;
    }
    auto pipeline = radray::make_unique<rn_pipeline>();
    if (worldSource) {
        const auto alias = NextMaterialHandle();
        pipeline->WorldSource = worldSource->Impl->WithMaterial(alias);
        pipeline->WorldSourceMaterial = alias;
        _pending.MaterialChanges.emplace_back(RetainMaterial{alias, worldSource->MaterialHandle});
    }
    if (pack) {
        _pending.MaterialChanges.emplace_back(RegisterPackMaterial{material.material, std::move(pack), desc.program});
        pipeline->MaterialHandle = material.material;
    } else if (originalHandle) {
        _pending.MaterialChanges.emplace_back(RetainMaterial{material.material, originalHandle});
        pipeline->MaterialHandle = material.material;
    }
    pipeline->Impl = std::move(impl);
    out = _pipelines.Insert(_owner, std::move(pipeline));
    return true;
}

bool RendererFrontend::RemovePipeline(rn_pipeline* pipeline) {
    if (!ResolveHandle(_owner, pipeline)) return false;
    if (pipeline->MaterialHandle) _pending.MaterialChanges.emplace_back(ReleaseMaterial{pipeline->MaterialHandle});
    if (pipeline->WorldSourceMaterial) _pending.MaterialChanges.emplace_back(ReleaseMaterial{pipeline->WorldSourceMaterial});
    if (pipeline->WorldSource) _pending.RetiredPipelines.push_back(std::move(pipeline->WorldSource));
    _pending.RetiredPipelines.push_back(std::move(pipeline->Impl));
    delete _pipelines.Remove(pipeline);
    return true;
}

bool RendererFrontend::CreateBuffer(const rn_buffer_desc& desc, rn_buffer_result& out) {
    auto& device = _renderer.Runtime().GetDevice();
    if (!BufferPool::Valid(desc, device.GetCapabilities().Limits.MaxBufferSize)) return false;
    SampleProgress();
    if (!Open()) return false;
    const auto usage = desc.usage & ~RN_BUFFER_CLIENT_STORAGE;
    auto buffer = _renderer.Buffers().Take(usage, desc.size, _completed.load());
    if (!buffer) buffer = BufferPool::Allocate(device, usage, desc.size);
    if (!buffer) {
        SettleDeviceLoss();
        return false;
    }
    if (IsReadbackBuffer(*buffer)) {
        buffer->ReadbackHost = radray::IntrusivePtr<HostReadStorage>(new HostReadStorage(desc.size));
        buffer->Mapped = buffer->ReadbackHost->Bytes.data();
    } else if ((usage & RN_BUFFER_MAP_WRITE) && !(usage & (RN_BUFFER_COPY_DST | RN_BUFFER_FENCE_ROTATED))) {
        buffer->ShadowHost.resize(desc.size);
        buffer->Mapped = buffer->ShadowHost.data();
    } else {
        buffer->Mapped = IsHostVisibleBuffer(*buffer) ? buffer->Gpu->GetMappedData().Get() : nullptr;
    }
    if (desc.initial) {
        if (buffer->Mapped) std::memcpy(buffer->Mapped, desc.initial, desc.size);
        if (IsHostVisibleBuffer(*buffer) && !buffer->Gpu->FlushMappedRange({0, desc.size})) {
            SettleDeviceLoss();
            return false;
        }
        if (buffer->Gpu && !IsHostVisibleBuffer(*buffer)) {
            auto* bytes = static_cast<const radray::byte*>(desc.initial);
            _pending.BufferUploads.push_back({buffer->Gpu, {bytes, bytes + desc.size}});
        }
    }
    out.mapped = buffer->Mapped;
    out.buffer = _buffers.Insert(_owner, std::move(buffer));
    return true;
}

bool RendererFrontend::RemoveBuffer(rn_buffer* buffer) {
    if (!ResolveHandle(_owner, buffer)) return false;
    if (buffer->ReadbackHost) buffer->ReadbackHost->Alive.store(false);
    _renderer.Buffers().Retire(radray::unique_ptr<rn_buffer>(_buffers.Remove(buffer)), _enqueued);
    return true;
}

void RendererFrontend::ApplyModelRemovals() {
    for (auto id : _pending.RemovedModelMeshes) _renderer.RemoveModelMesh(id);
    _pending.RemovedModelMeshes.clear();
}

uint32_t RendererFrontend::Drain(std::span<rn_batch_telemetry> out) {
    std::lock_guard lock(_telemetryMutex);
    const auto count = std::min(out.size(), _telemetry.size());
    for (size_t i = 0; i < count; ++i) {
        out[i] = _telemetry.front();
        _telemetry.pop_front();
    }
    return static_cast<uint32_t>(count);
}
}  // namespace raynium
