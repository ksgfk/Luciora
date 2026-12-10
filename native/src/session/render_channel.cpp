#include <radray/thread.h>
#include <luciora/session/render_channel.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <utility>

#include <radray/logger.h>
#include <radray/profiler.h>
#include <radray/scope_guard.h>
#include <luciora/abi/exception.h>

#include <luciora/platform/thread_sync.h>

namespace luciora {
// The producer and worker counters occupy separate cache lines.
class RenderChannel::State final {
public:
    struct BarrierSlot {
        std::function<bool()>* Task{};
        bool Result{};
    };

    State(radray::unique_ptr<platform::ThreadEvent> progress, radray::unique_ptr<platform::ThreadEvent> wake) noexcept
        : Progress(std::move(progress)), Wake(std::move(wake)) {}

    void SignalProgress() noexcept {
        std::atomic_thread_fence(std::memory_order_seq_cst);
        if (ProgressWaiters.load(std::memory_order_relaxed) != 0) {
            Progress->Signal();
        }
    }

    void Run() noexcept try {
        radray::SetCurrentThreadName("Luciora Render");
        for (;;) {
            // A barrier may arrive just after a batch publication. Observe the barrier first,
            // then drain the mailbox before servicing that barrier.
            auto* barrier = BarrierSlotPtr.load(std::memory_order_acquire);
            if (Queued.exchange(false, std::memory_order_acq_rel)) {
                const auto task = Task;
                task.Run(task.Context, task.Payload);
                continue;
            }
            if (barrier) {
                if (Poll) {
                    RADRAY_PROFILE_SCOPE_N("Luciora.Worker.Barrier");
                    barrier->Result = (*barrier->Task)();
                } else {
                    barrier->Result = (*barrier->Task)();
                }
                BarrierSlotPtr.store(nullptr, std::memory_order_release);
                SignalProgress();
                continue;
            }
            if (Stopping.load(std::memory_order_acquire)) return;
            // The boot barrier starts the profiler on this worker before installing Poll.
            if (Poll) {
                const bool pending = Poll();
                RADRAY_PROFILE_SCOPE_N("Luciora.Worker.WaitForWork");
                Wake->WaitWorker(pending ? 2 : platform::kInfiniteTimeout);
            } else {
                Wake->WaitWorker(platform::kInfiniteTimeout);
            }
        }
    } catch (...) {
        AbortUnexpectedException("Luciora Render");
    }

    bool Wait(const std::function<bool()>& ready, int64_t timeoutNs) {
        if (ready()) return true;
        const auto start = std::chrono::steady_clock::now();
        ProgressWaiters.fetch_add(1, std::memory_order_seq_cst);
        auto releaseWaiter = radray::MakeScopeGuard([&]() noexcept {
            ProgressWaiters.fetch_sub(1, std::memory_order_release);
        });
        std::atomic_thread_fence(std::memory_order_seq_cst);
        while (!ready()) {
            int64_t remaining = -1;
            if (timeoutNs >= 0) {
                const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count();
                if (elapsed >= timeoutNs) return false;
                remaining = timeoutNs - elapsed;
            }
            Progress->WaitFrontend(remaining);
        }
        return true;
    }

    radray::unique_ptr<platform::ThreadEvent> Progress;
    radray::unique_ptr<platform::ThreadEvent> Wake;
    alignas(64) std::atomic<bool> Queued{};
    RenderTask Task{};
    std::atomic<bool> Busy{};
    std::atomic<BarrierSlot*> BarrierSlotPtr{};
    std::function<bool()> Poll;
    std::atomic<bool> Stopping{};
    alignas(64) std::atomic<uint32_t> ProgressWaiters{};
};

radray::unique_ptr<RenderChannel> RenderChannel::Create(bool inlineExecution) {
    if (inlineExecution) return radray::unique_ptr<RenderChannel>(new RenderChannel({}, {}));
    auto progress = platform::ThreadEvent::Create();
    auto wake = platform::ThreadEvent::Create();
    if (!progress || !wake) return {};
    auto state = radray::make_unique<State>(std::move(progress), std::move(wake));
    try {
        std::thread worker(&State::Run, state.get());
        return radray::unique_ptr<RenderChannel>(new RenderChannel(std::move(state), std::move(worker)));
    } catch (const std::system_error& failure) {
        RADRAY_ERR_LOG("Cannot start render thread: {}", failure.what());
        return {};
    }
}

RenderChannel::RenderChannel(radray::unique_ptr<State> state, std::thread worker) noexcept
    : _state(std::move(state)), _worker(std::move(worker)) {}

RenderChannel::~RenderChannel() {
    if (IsInline()) return;
    _state->Stopping.store(true, std::memory_order_release);
    _state->Wake->Signal();
    _worker.join();
}

void RenderChannel::PumpSentMessages() noexcept {
    platform::PumpFrontendMessages();
}

bool RenderChannel::IsInline() const noexcept { return !_state; }

bool RenderChannel::HasCapacity() const {
    return IsInline() || !_state->Busy.load(std::memory_order_acquire);
}

void RenderChannel::Publish(RenderTask task) {
    if (IsInline()) {
        task.Run(task.Context, task.Payload);
        return;
    }
    if (_state->Busy.exchange(true, std::memory_order_acq_rel)) RADRAY_ABORT("Render mailbox occupied");
    _state->Task = task;
    _state->Queued.store(true, std::memory_order_release);
    WakeWorker();
}

void RenderChannel::ReleaseCapacity() {
    if (_state) {
        _state->Busy.store(false, std::memory_order_release);
        _state->SignalProgress();
    }
}

void RenderChannel::WakeWorker() {
    if (_state) _state->Wake->Signal();
}

bool RenderChannel::Barrier(std::function<bool()> task) {
    if (IsInline()) return task();
    auto& state = *_state;
    State::BarrierSlot slot{&task, false};
    state.BarrierSlotPtr.store(&slot, std::memory_order_release);
    state.Wake->Signal();
    state.Wait([&state] { return !state.BarrierSlotPtr.load(std::memory_order_acquire); }, -1);
    return slot.Result;
}

bool RenderChannel::WaitUntil(const std::function<bool()>& ready, int64_t timeoutNs) {
    return IsInline() ? ready() : _state->Wait(ready, timeoutNs);
}

void RenderChannel::NotifyProgress() {
    if (_state) _state->SignalProgress();
}

void RenderChannel::SetIdlePoll(std::function<bool()> poll) {
    if (_state) _state->Poll = std::move(poll);
}
}  // namespace luciora
