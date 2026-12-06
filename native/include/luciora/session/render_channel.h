#pragma once

#include <cstdint>
#include <functional>
#include <thread>

#include <radray/types.h>

namespace luciora {
struct RenderTask {
    void* Context;
    void* Payload;
    void (*Run)(void*, void*);
};

class RenderChannel final {
public:
    static radray::unique_ptr<RenderChannel> Create(bool inlineExecution);
    ~RenderChannel();
    bool IsInline() const noexcept;
    bool HasCapacity() const;
    // Each task releases capacity once it stops borrowing producer storage.
    void Publish(RenderTask task);
    void ReleaseCapacity();
    void WakeWorker();
    static void PumpSentMessages() noexcept;
    bool Barrier(std::function<bool()> task);
    bool WaitUntil(const std::function<bool()>& ready, int64_t timeoutNs = -1);
    void NotifyProgress();
    void SetIdlePoll(std::function<bool()> poll);

private:
    class State;

    RenderChannel(radray::unique_ptr<State> state, std::thread worker) noexcept;

    radray::unique_ptr<State> _state;
    std::thread _worker;
};
}  // namespace luciora
