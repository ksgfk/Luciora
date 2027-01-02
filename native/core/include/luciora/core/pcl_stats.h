#pragma once

#include <cstdint>
#include <thread>

namespace luciora {
// Optional ETW producer for FrameView. Its window belongs to the render
// thread so the system event pump samples pings together with regular input.
class PclStats final {
public:
    PclStats();
    ~PclStats();
    PclStats(const PclStats&) = delete;
    PclStats& operator=(const PclStats&) = delete;
    void start();
    void mark(uint64_t frameId, uint32_t marker) noexcept;

private:
    void* _window{};
    uint32_t _message{};
    uint64_t _frame{};
    std::jthread _worker;
    void sendPings(const std::stop_token& token) const noexcept;
};
}  // namespace luciora
