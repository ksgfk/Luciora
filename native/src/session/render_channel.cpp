#include <radray/thread.h>
#include <raynium/session/render_channel.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <utility>

#include <radray/logger.h>
#include <radray/scope_guard.h>
#include <raynium/abi/exception.h>
#include <raynium/session/renderer_frontend.h>

#include <raynium/platform/thread_sync.h>

namespace raynium {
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
        radray::SetCurrentThreadName("Raynium Render");
        for (;;) {
            // A barrier may arrive just after a batch publication. Observe the barrier first,
            // then drain the mailbox before servicing that barrier.
            auto* barrier = BarrierSlotPtr.load(std::memory_order_acquire);
            if (auto* batch = QueuedBatch.exchange(nullptr, std::memory_order_acq_rel)) {
                SignalProgress();
                batch->Frontend->Consume(*batch);
                continue;
            }
            if (barrier) {
                barrier->Result = (*barrier->Task)();
                BarrierSlotPtr.store(nullptr, std::memory_order_release);
                SignalProgress();
                continue;
            }
            if (Stopping.load(std::memory_order_acquire)) return;
            const bool pending = Poll && Poll();
            Wake->WaitWorker(pending ? 2 : platform::kInfiniteTimeout);
        }
    } catch (...) {
        AbortUnexpectedException("Raynium Render");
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
    alignas(64) std::atomic<BatchEnvelope*> QueuedBatch{};
    std::atomic<BarrierSlot*> BarrierSlotPtr{};
    std::function<bool()> Poll;
    std::atomic<bool> Stopping{};
    alignas(64) std::atomic<uint32_t> ProgressWaiters{};
};

radray::unique_ptr<RenderChannel> RenderChannel::Create() {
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
    _state->Stopping.store(true, std::memory_order_release);
    _state->Wake->Signal();
    _worker.join();
}

void RenderChannel::PumpSentMessages() noexcept {
    platform::PumpFrontendMessages();
}

bool RenderChannel::HasCapacity() const {
    return !_state->QueuedBatch.load(std::memory_order_acquire);
}

void RenderChannel::Publish(BatchEnvelope& batch) {
    if (_state->QueuedBatch.exchange(&batch, std::memory_order_release)) RADRAY_ABORT("Render mailbox occupied");
    _state->Wake->Signal();
}

bool RenderChannel::Barrier(std::function<bool()> task) {
    State::BarrierSlot slot{&task, false};
    _state->BarrierSlotPtr.store(&slot, std::memory_order_release);
    _state->Wake->Signal();
    WaitUntil([&] { return !_state->BarrierSlotPtr.load(std::memory_order_acquire); });
    return slot.Result;
}

bool RenderChannel::WaitUntil(const std::function<bool()>& ready, int64_t timeoutNs) {
    return _state->Wait(ready, timeoutNs);
}

void RenderChannel::NotifyProgress() {
    _state->SignalProgress();
}

void RenderChannel::SetIdlePoll(std::function<bool()> poll) {
    _state->Poll = std::move(poll);
}
}  // namespace raynium
