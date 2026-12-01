#include <raynium/platform/shader_compilation.h>

#include <radray/platform.h>

#ifdef RADRAY_PLATFORM_LINUX
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <future>
#include <thread>

#include <linux/filter.h>
#include <linux/seccomp.h>
#include <sys/prctl.h>
#include <sys/syscall.h>

#include <radray/logger.h>
#endif

namespace raynium::platform {
#ifdef RADRAY_PLATFORM_LINUX
namespace {
bool PreserveHostSignalHandlers() noexcept {
    // DXC's LLVM file cleanup installs process-wide crash handlers during code generation.
    // Only this compiler thread and its children inherit the filter. Queries remain available.
    constexpr auto action = offsetof(seccomp_data, args[1]);
    sock_filter instructions[] = {
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, nr)),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_rt_sigaction, 0, 5),
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, action),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, 0, 0, 2),
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, action + sizeof(uint32_t)),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, 0, 1, 0),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EPERM),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
    };
    sock_fprog filter{static_cast<unsigned short>(std::size(instructions)), instructions};
    if (prctl(PR_SET_NO_NEW_PRIVS, 1L, 0L, 0L, 0L) == 0 &&
        prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &filter) == 0) return true;
    RADRAY_ERR_LOG("Cannot protect host signal handlers for DXC: errno {}", errno);
    return false;
}
}  // namespace
#endif

bool RunShaderCompilation(const std::function<bool()>& compile) {
#ifdef RADRAY_PLATFORM_LINUX
    std::packaged_task<bool()> task([&] { return PreserveHostSignalHandlers() && compile(); });
    auto result = task.get_future();
    std::thread worker(std::move(task));
    worker.join();
    return result.get();
#else
    return compile();
#endif
}
}  // namespace raynium::platform
