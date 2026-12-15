// Only this executable injects a LysSdk. It always uses real bootstrap/RunHelper.
#include "lift_pipeline_test_protocol.hpp"
#include "lift_test_plant.hpp"
#include "helper_backend.hpp"
#include "km3/clock.hpp"
#include "od_access_generated.hpp"
#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>
#include <cstdio>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
using namespace km3;
using namespace km3::lift;
namespace pt = km3::lift::pipeline_test;
using namespace km3::lift::test_plant;
namespace {
int SelfTest() {
    static pt::Shared state{};
    shared = &state;
    Initialize();
    int failures = 0;
    auto exchange = [&](std::uint16_t index, std::uint32_t value, bool read) {
        CanFrame request; request.id = 0x601; request.dlc = 8;
        request.data[0] = read ? 0x40 : (index == 0x6040 ? 0x2b : 0x23);
        request.data[1] = static_cast<std::uint8_t>(index);
        request.data[2] = static_cast<std::uint8_t>(index >> 8);
        Word(request, value);
        Sdo(request);
        CanFrame reply;
        const bool got = rx_a.Pop(reply);
        std::printf("tx="); for (unsigned i = 0; i < 8; ++i) std::printf("%02x", unsigned(request.data[i]));
        std::printf(" rx="); if (got) for (unsigned i = 0; i < 8; ++i) std::printf("%02x", unsigned(reply.data[i]));
        std::printf(" position=%u status=%u\n", Find(0x6064)->value, Find(0x6041)->value);
        if (!got || reply.id != 0x581 || reply.dlc != 8 || reply.data[0] != (read ? 0x43 : 0x60) ||
            reply.data[1] != request.data[1] || reply.data[2] != request.data[2] || reply.data[3] != 0) ++failures;
        return got ? Word(reply) : UINT32_MAX;
    };
    auto write = [&](std::uint16_t index, std::uint32_t value) { (void)exchange(index, value, false); };
    auto position = [&](std::uint32_t expected) {
        const auto observed = exchange(0x6064, 0, true);
        if (observed != expected) { std::printf("FAIL position expected=%u actual=%u\n", expected, observed); ++failures; }
    };
    write(0x6040, 15); write(0x607a, 100); write(0x6040, 31); write(0x6040, 15); position(100);
    write(0x607a, 200); write(0x6040, 15); position(100);
    write(0x6040, 31); write(0x607a, 300); write(0x6040, 31); write(0x6040, 15); position(200);
    write(0x6040, 15); position(200);
    write(0x6040, 31); write(0x6040, 15); position(300);
    write(0x607a, 400); write(0x6040, 31); write(0x6040, 2); write(0x6040, 15); position(300);
    write(0x607a, 500); write(0x6040, 31); write(0x6040, 6); write(0x6040, 15); position(300);
    write(0x607a, 600); write(0x6040, 31); write(0x6040, 11); write(0x6040, 15); position(300);
    write(0x607a, 700); write(0x6040, 31); write(0x6040, 7); write(0x6040, 15); position(300);
    std::printf("self-test failures=%d\n", failures);
    return failures ? 1 : 0;
}
}
extern "C" ssize_t __real_recv(int, void*, size_t, int);
extern "C" ssize_t __real_send(int, const void*, size_t, int);
extern "C" ssize_t __wrap_recv(int fd, void* data, size_t size, int flags) {
    const auto result = __real_recv(fd, data, size, flags); const int saved = errno;
    if (shared && (fd == 198 || fd == 199) && size == sizeof(Packet) && result == ssize_t(sizeof(Packet))) {
        current = *static_cast<Packet*>(data); Record(pt::Kind::Request, 99, nullptr, result, saved);
    }
    errno = saved; return result;
}
extern "C" ssize_t __wrap_send(int fd, const void* data, size_t size, int flags) {
    const auto result = __real_send(fd, data, size, flags); const int saved = errno;
    if (shared && (fd == 198 || fd == 199) && size == sizeof(Packet)) {
        current = *static_cast<const Packet*>(data); Record(pt::Kind::Reply, 99, nullptr, result, saved);
    }
    errno = saved; return result;
}
int main(int argc, char** argv) {
    if (argc == 2 && !std::strcmp(argv[1], "--self-test")) return SelfTest();
    if (argc != 4 || std::strcmp(argv[1], "--runtime")) return 2;
    const int fd = ::open(argv[3], O_RDWR | O_CLOEXEC);
    struct stat st{};
    if (fd < 0 || ::fstat(fd, &st) || st.st_size != off_t(sizeof(pt::Shared))) return 3;
    auto* memory = ::mmap(nullptr, sizeof(pt::Shared), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    ::close(fd);
    if (memory == MAP_FAILED) return 3;
    shared = static_cast<pt::Shared*>(memory);  // Parent constructed exactly once.
    if (shared->magic != pt::kMagic || shared->version != pt::kVersion || shared->bytes != sizeof(pt::Shared) ||
        shared->capacity != pt::kCapacity || !__atomic_is_lock_free(8, &shared->head)) return 3;
    pt::Store(shared->helper_pid, static_cast<std::uint64_t>(::getpid()));
    hang_open = !std::strcmp(argv[2], "open-hang");
    IpcGeneration generation;
    auto configs = ReadRuntimeBootstrap({198, 199}, generation);
    if (!configs) { pt::Store(shared->invalid, 1); return 4; }
    current.generation = generation; Record(pt::Kind::Bootstrap);
    Initialize();
    const int result = RunHelper({198, 199}, std::move(configs.value()), Fake(), {}, generation);
    pt::Store(shared->finished, 1);
    ::munmap(memory, sizeof(pt::Shared));
    return result;
}
