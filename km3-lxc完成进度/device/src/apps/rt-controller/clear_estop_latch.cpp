#include "km3/config.hpp"
#include "km3/middleware/estop_latch.hpp"
#include <cstdio>
#include <sys/wait.h>
#include <unistd.h>
namespace {
bool Service(const char* action) {
    const auto pid = ::fork();
    if (pid < 0)
        return false;
    if (!pid) {
        ::execl("/usr/bin/systemctl", "systemctl", action, "km3-rt-controller.service", nullptr);
        ::_exit(127);
    }
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0)
        if (errno != EINTR)
            return false;
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}
}  // namespace
int main(int argc, char** argv) {
    if (::geteuid() != 0) {
        std::fprintf(stderr, "仅 root 可本地清除急停锁存\n");
        return 2;
    }
    if (argc != 3 || std::string(argv[1]) != "--config")
        return 2;
    const auto cfg = km3::LoadConfigFile(argv[2]);
    if (!cfg || !km3::ValidateRuntimeConfig(cfg.value()).ok())
        return 2;
    // systemctl waits for orderly shutdown (and its latch fsync). The lifetime lock
    // below also rejects any concurrently restarting/manual controller instance.
    km3::middleware::EstopLatch operation(cfg.value().estop_latch_file);
    if (!operation.LockClearOperation().ok())
        return 3;
    if (!Service("stop"))
        return 3;
    {
        km3::middleware::EstopLatch latch(cfg.value().estop_latch_file);
        if (!latch.Open().ok() || !latch.ClearForRoot().ok())
            return 4;
    }
    if (!Service("start"))
        return 5;
    std::puts("急停锁存已审计清除，RT 服务已启动");
    return 0;
}
