#include "km3/hal/lys_can_device.hpp"
#include "test_harness.hpp"
#include <atomic>
#include <chrono>
#include <cstring>
#include <deque>
#include <fcntl.h>
#include <filesystem>
#include <poll.h>
#include <signal.h>
#include <stdexcept>
#include <sys/stat.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {
struct Fake {
    std::array<std::string, 4> serials{{"A", "B", "", ""}};
    std::array<bool, 4> opened{};
    std::array<std::deque<LCAN_CANFD_OBJ>, 4> fd_rx;
    std::array<std::deque<LCAN_CAN_OBJ>, 4> can_rx;
    int opens = 0, closes = 0, infos = 0, inits = 0, starts = 0, stops = 0, tx = 0;
    UINT info_result = 1, init_result = 1, start_result = 1, stop_result = 1, close_result = 1;
    UINT tx_result = 1, rx_result = 1;
    unsigned tx_delay_ms = 0;
    LCAN_CANFD_OBJ last_fd{};
    LCAN_CAN_OBJ last_can{};
    LCAN_INITFD_CONFIG last_init{};
    int last_wait = -1;
    bool mismatch_reopen = false;
    std::uint32_t open_mask = 0, close_mask = 0;
    std::atomic<int> active{0}, max_active{0};
    std::atomic<bool> tx_entered{false};
};
Fake* fake = nullptr;
UINT Open(UINT type, UINT index) {
    if (index < 32)
        fake->open_mask |= 1u << index;
    if (type != 43 || index >= fake->serials.size() || fake->serials[index].empty())
        return 0;
    ++fake->opens;
    fake->opened[index] = true;
    return 1;
}
UINT Close(UINT, UINT index) {
    if (index < 32)
        fake->close_mask |= 1u << index;
    ++fake->closes;
    if (fake->close_result == 1)
        fake->opened[index] = false;
    return fake->close_result;
}
UINT Info(UINT, UINT index, LCAN_BOARD_INFO* out) {
    ++fake->infos;
    std::strncpy(out->serialNumber, fake->serials[index].c_str(), sizeof(out->serialNumber));
    if (fake->mismatch_reopen && fake->infos > 2)
        out->serialNumber[0] = 'Z';
    return fake->info_result;
}
UINT Init(UINT, UINT, UINT, LCAN_INITFD_CONFIG* config) {
    ++fake->inits;
    fake->last_init = *config;
    return fake->init_result;
}
UINT Start(UINT, UINT, UINT) {
    ++fake->starts;
    return fake->start_result;
}
UINT Stop(UINT, UINT, UINT) {
    ++fake->stops;
    return fake->stop_result;
}
UINT TxCommon() {
    const int active = ++fake->active;
    auto previous = fake->max_active.load();
    while (active > previous && !fake->max_active.compare_exchange_weak(previous, active)) {
    }
    ++fake->tx;
    fake->tx_entered = true;
    if (fake->tx_delay_ms)
        std::this_thread::sleep_for(std::chrono::milliseconds(fake->tx_delay_ms));
    --fake->active;
    return fake->tx_result;
}
UINT Tx(UINT, UINT, UINT, LCAN_CAN_OBJ* raw, UINT count) {
    fake->last_can = *raw;
    return count == 1 ? TxCommon() : 0;
}
UINT TxFd(UINT, UINT, UINT, LCAN_CANFD_OBJ* raw, UINT count) {
    fake->last_fd = *raw;
    return count == 1 ? TxCommon() : 0;
}
UINT Rx(UINT, UINT index, UINT, LCAN_CAN_OBJ* out, UINT count, INT wait) {
    fake->last_wait = wait;
    if (fake->rx_result != 1)
        return fake->rx_result;
    if (count != 1 || fake->can_rx[index].empty())
        return 0;
    *out = fake->can_rx[index].front();
    fake->can_rx[index].pop_front();
    return 1;
}
UINT RxFd(UINT, UINT index, UINT, LCAN_CANFD_OBJ* out, UINT count, INT wait) {
    fake->last_wait = wait;
    if (fake->rx_result != 1)
        return fake->rx_result;
    if (count != 1 || fake->fd_rx[index].empty())
        return 0;
    *out = fake->fd_rx[index].front();
    fake->fd_rx[index].pop_front();
    return 1;
}
km3::LysSdk Table() {
    return {Open, Close, Info, Init, Start, Stop, Tx, TxFd, Rx, RxFd};
}
km3::LysConfig Config(std::string serial = "A", bool fd = false) {
    km3::LysConfig c;
    c.serial = std::move(serial);
    c.scan_limit = 4;
    c.mode = fd ? km3::LysMode::Fd : km3::LysMode::Classic;
    c.call_budget_us = 100000;
    return c;
}
km3::CanFrame Frame(bool fd = false) {
    km3::CanFrame f;
    f.id = 0x123;
    f.dlc = fd ? 12 : 8;
    f.fd = fd;
    f.bitrate_switch = fd;
    for (unsigned i = 0; i < f.dlc; ++i) f.data[i] = static_cast<std::uint8_t>(i);
    return f;
}
}  // namespace

KM3_TEST(lys_readonly_enumeration_never_initializes_or_sends) {
    Fake f;
    fake = &f;
    const auto result = km3::EnumerateLysModules(Config(), Table());
    KM3_REQUIRE(result);
    KM3_CHECK_EQ(result.value().size(), 2u);
    KM3_CHECK_EQ(result.value()[0].serial, "A");
    KM3_CHECK_EQ(result.value()[1].index, 1u);
    KM3_CHECK_EQ(f.opens, f.closes);
    KM3_CHECK_EQ(f.inits, 0);
    KM3_CHECK_EQ(f.starts, 0);
    KM3_CHECK_EQ(f.stops, 0);
    KM3_CHECK_EQ(f.tx, 0);
}
KM3_TEST(lys_serial_required_mismatch_and_duplicate_rejected) {
    Fake f;
    fake = &f;
    km3::LysCanDevice missing(Config(""), Table());
    KM3_CHECK_EQ(missing.Open().code(), km3::ErrorCode::EInvalidConfig);
    KM3_CHECK_EQ(f.opens, 0);
    km3::LysCanDevice wrong(Config("other"), Table());
    KM3_CHECK_EQ(wrong.Open().code(), km3::ErrorCode::ENotFound);
    f.serials[1] = "A";
    km3::LysCanDevice duplicate(Config(), Table());
    KM3_CHECK_EQ(duplicate.Open().code(), km3::ErrorCode::EConfigConflict);
    KM3_CHECK_EQ(f.inits, 0);
    KM3_CHECK_EQ(f.opens, f.closes);
}
KM3_TEST(lys_index_reorder_and_reopen_identity_checked) {
    Fake f;
    fake = &f;
    f.serials[0] = "B";
    f.serials[1] = "A";
    {
        km3::LysCanDevice d(Config(), Table());
        KM3_REQUIRE(d.Open());
        KM3_CHECK_EQ(d.DeviceIndex(), 1u);
    }
    KM3_CHECK_EQ(f.opens, f.closes);
    f.infos = 0;
    f.mismatch_reopen = true;
    km3::LysCanDevice d(Config(), Table());
    KM3_CHECK_EQ(d.Open().code(), km3::ErrorCode::EConfigConflict);
    KM3_CHECK(!d.IsOpen());
    KM3_CHECK_EQ(f.opens, f.closes);
}
KM3_TEST(lys_lifecycle_failures_close_handles) {
    for (int failure = 0; failure < 4; ++failure) {
        Fake f;
        fake = &f;
        if (failure == 0)
            f.info_result = 0;
        if (failure == 1)
            f.init_result = 0;
        if (failure == 2)
            f.start_result = 0;
        {
            km3::LysCanDevice d(Config(), Table());
            if (failure == 3) {
                KM3_REQUIRE(d.Open());
                f.stop_result = 0;
                KM3_CHECK_EQ(d.Close().code(), km3::ErrorCode::EDeviceError);
            } else
                KM3_CHECK_EQ(d.Open().code(), km3::ErrorCode::EDeviceError);
            KM3_CHECK(!d.IsOpen());
        }
        KM3_CHECK_EQ(f.opens, f.closes);
        KM3_CHECK(!f.opened[0]);
        KM3_CHECK(!f.opened[1]);
    }
}
KM3_TEST(lys_close_failure_is_reported_and_explicit_cleanup_can_retry) {
    Fake f;
    fake = &f;
    km3::LysCanDevice d(Config(), Table());
    KM3_REQUIRE(d.Open());
    f.close_result = 0;
    KM3_CHECK_EQ(d.Close().code(), km3::ErrorCode::EDeviceError);
    KM3_CHECK(!d.IsOpen());
    KM3_CHECK(f.opened[0]);
    f.close_result = 1;
    KM3_CHECK(d.Close());
    KM3_CHECK(!f.opened[0]);
    KM3_CHECK(d.Open());
    KM3_CHECK(d.Close());
}
KM3_TEST(lys_empty_board_serial_and_missing_sdk_fail_closed) {
    Fake f;
    fake = &f;
    // Use a successful BoardInfoGet that supplies no serial, as supplied binary may do.
    auto sdk = Table();
    sdk.board_info = [](UINT, UINT, LCAN_BOARD_INFO*) -> UINT { return 1; };
    KM3_CHECK_EQ(km3::EnumerateLysModules(Config(), sdk).code(), km3::ErrorCode::EInvalidConfig);
    KM3_CHECK_EQ(f.opens, f.closes);
    km3::LysCanDevice host(Config(), {});
    KM3_CHECK_EQ(host.Open().code(), km3::ErrorCode::EDeviceOffline);
    KM3_CHECK_EQ(km3::EnumerateLysModules(Config(), {}).code(), km3::ErrorCode::EDeviceOffline);
}
KM3_TEST(lys_classic_and_fd_wire_fields_and_validation) {
    Fake f;
    fake = &f;
    {
        km3::LysCanDevice d(Config(), Table());
        KM3_REQUIRE(d.Open());
        KM3_CHECK_EQ(f.last_init.fdEn, 0);
        KM3_CHECK_EQ(f.last_init.isoEn, 1);
        KM3_CHECK(d.Send(Frame()));
        KM3_CHECK_EQ(f.last_can.dataLen, 8);
        KM3_CHECK_EQ(f.last_can.sendType, SEND_MODE_SINGLE);
        KM3_CHECK_EQ(f.last_can.data[7], 7);
        KM3_CHECK(!d.Send(Frame(true)));
        auto bad = Frame();
        bad.dlc = 9;
        KM3_CHECK(!d.Send(bad));
        bad = Frame();
        bad.id = 0x800;
        KM3_CHECK(!d.Send(bad));
        bad = Frame();
        bad.bitrate_switch = true;
        KM3_CHECK(!d.Send(bad));
        KM3_CHECK(!d.SupportsTxConfirmation());
    }
    {
        km3::LysCanDevice d(Config("A", true), Table());
        KM3_REQUIRE(d.Open());
        KM3_CHECK(d.Capabilities().supports_fd);
        KM3_CHECK_EQ(f.last_init.fdEn, 1);
        KM3_CHECK_EQ(f.last_init.abit_timing, 0x01400106u);
        KM3_CHECK(d.Send(Frame(true)));
        KM3_CHECK_EQ(f.last_fd.flag, LCAN_CANFD_BRS);
        KM3_CHECK_EQ(f.last_fd.dataLen, 12);
        KM3_CHECK_EQ(f.last_fd.sendType, SEND_MODE_SINGLE);
        auto bad = Frame(true);
        bad.dlc = 9;
        KM3_CHECK(!d.Send(bad));
        bad = Frame(true);
        bad.remote = true;
        KM3_CHECK(!d.Send(bad));
    }
}
KM3_TEST(lys_tx_failure_and_timeout_unknown_never_retried) {
    for (int failure = 0; failure < 2; ++failure) {
        Fake f;
        fake = &f;
        auto config = Config();
        config.call_budget_us = 1000;
        km3::LysCanDevice d(config, Table());
        KM3_REQUIRE(d.Open());
        if (failure == 0)
            f.tx_result = 0;
        else
            f.tx_delay_ms = 5;
        const auto result = d.Send(Frame());
        KM3_CHECK_EQ(result.code(),
                     failure ? km3::ErrorCode::ECommandTimeout : km3::ErrorCode::EDeviceError);
        KM3_CHECK_EQ(d.LastTxOutcome(), km3::LysTxOutcome::Unknown);
        KM3_CHECK_EQ(f.tx, 1);
        KM3_CHECK(!d.Send(Frame()));
        KM3_CHECK_EQ(f.tx, 1);
    }
}
KM3_TEST(lys_rx_filters_esi_errors_and_nonblocking_sdk) {
    Fake f;
    fake = &f;
    km3::LysCanDevice d(Config("A", true), Table());
    KM3_REQUIRE(d.Open());
    KM3_CHECK(d.SetFilters({{0x123, 0x7ff}}));
    LCAN_CANFD_OBJ raw{};
    raw.id = 0x123;
    raw.dataLen = 12;
    raw.flag = LCAN_CANFD_ESI;
    f.fd_rx[0].push_back(raw);
    raw.flag = 0;
    raw.id = 0x222;
    f.fd_rx[0].push_back(raw);
    raw.id = 0x123;
    raw.dataLen = 65;
    f.fd_rx[0].push_back(raw);
    raw.dataLen = 12;
    raw.flag = LCAN_CANFD_BRS;
    raw.data[3] = 42;
    f.fd_rx[0].push_back(raw);
    const auto got = d.Receive(0);
    KM3_REQUIRE(got);
    KM3_CHECK_EQ(got.value().data[3], 42);
    KM3_CHECK(got.value().bitrate_switch);
    KM3_CHECK_EQ(f.last_wait, 0);
    KM3_CHECK_EQ(d.Stats().rx_errors, 2u);
    KM3_CHECK_EQ(d.Receive(0).code(), km3::ErrorCode::ECommandTimeout);
    f.rx_result = ~0u;
    KM3_CHECK_EQ(d.Receive(0).code(), km3::ErrorCode::EDeviceError);
    KM3_CHECK_EQ(d.RecoverFromBusOff().code(), km3::ErrorCode::ECommandRejected);
}
KM3_TEST(lys_classic_rx_and_filter_flags) {
    Fake f;
    fake = &f;
    km3::LysCanDevice d(Config(), Table());
    KM3_REQUIRE(d.Open());
    KM3_CHECK(d.SetFilters({{0x80000123u, 0x800007ffu}}));
    LCAN_CAN_OBJ raw{};
    raw.id = 0x123;
    raw.dataLen = 8;
    f.can_rx[0].push_back(raw);
    raw.externFlag = 1;
    raw.data[7] = 73;
    f.can_rx[0].push_back(raw);
    auto got = d.Receive(0);
    KM3_REQUIRE(got);
    KM3_CHECK(got.value().extended);
    KM3_CHECK_EQ(got.value().data[7], 73);
    KM3_CHECK_EQ(f.last_wait, 0);
}
KM3_TEST(lys_two_adapters_concurrent_global_serialization) {
    Fake f;
    fake = &f;
    auto config = Config();
    config.lock_timeout_us = 100000;
    auto config_b = config;
    config_b.serial = "B";
    config_b.mode = km3::LysMode::Fd;
    km3::LysCanDevice a(config, Table()), b(config_b, Table());
    KM3_REQUIRE(a.Open());
    KM3_REQUIRE(b.Open());
    KM3_CHECK_EQ(a.DeviceIndex(), 0u);
    KM3_CHECK_EQ(b.DeviceIndex(), 1u);
    KM3_CHECK_EQ(km3::EnumerateLysModules(config, Table()).code(), km3::ErrorCode::EDeviceBusy);
    for (unsigned i = 0; i < 1000; ++i) {
        LCAN_CAN_OBJ classic{};
        classic.id = 0x101;
        classic.dataLen = 8;
        f.can_rx[0].push_back(classic);
        LCAN_CANFD_OBJ fd{};
        fd.id = 0x202;
        fd.dataLen = 12;
        f.fd_rx[1].push_back(fd);
    }
    std::atomic<unsigned> good{0};
    auto task = [&](km3::LysCanDevice& d, bool fd) {
        for (unsigned i = 0; i < 1000; ++i) {
            if (d.Send(Frame(fd)))
                ++good;
            auto received = d.Receive(0);
            if (received && received.value().fd == fd)
                ++good;
        }
    };
    std::thread first(task, std::ref(a), false), second(task, std::ref(b), true);
    first.join();
    second.join();
    KM3_CHECK_EQ(good.load(), 4000u);
    KM3_CHECK_EQ(f.tx, 2000);
    KM3_CHECK_EQ(a.Stats().rx_frames, 1000u);
    KM3_CHECK_EQ(b.Stats().rx_frames, 1000u);
    KM3_CHECK_EQ(f.max_active.load(), 1);
    KM3_CHECK_EQ(f.last_wait, 0);
}
KM3_TEST(lys_stalled_sdk_bounds_admission_but_cannot_isolate_bus) {
    Fake f;
    fake = &f;
    auto config = Config();
    config.call_budget_us = 100000;
    auto config_b = config;
    config_b.serial = "B";
    km3::LysCanDevice a(config, Table()), b(config_b, Table());
    KM3_REQUIRE(a.Open());
    KM3_REQUIRE(b.Open());
    f.tx_delay_ms = 30;
    std::thread blocked([&] { a.Send(Frame()); });
    while (!f.tx_entered.load()) std::this_thread::yield();
    const auto result = b.Send(Frame());
    KM3_CHECK_EQ(result.code(), km3::ErrorCode::EDeviceBusy);
    KM3_CHECK_EQ(b.LastTxOutcome(), km3::LysTxOutcome::NotSent);
    blocked.join();
    KM3_CHECK_EQ(f.tx, 1);
    const auto timing = km3::GetLysSdkTiming();
    KM3_CHECK(timing.admission_timeouts > 0);
    KM3_CHECK(timing.max_hold_us >= 20000);
    std::printf("MOCK SDK holds us: calls=%llu timeouts=%llu overruns=%llu max=%llu buckets=",
                static_cast<unsigned long long>(timing.calls),
                static_cast<unsigned long long>(timing.admission_timeouts),
                static_cast<unsigned long long>(timing.overruns),
                static_cast<unsigned long long>(timing.max_hold_us));
    for (auto count : timing.hold_histogram)
        std::printf("%llu,", static_cast<unsigned long long>(count));
    std::printf("\n");
}

namespace {
struct TemporaryDirectory {
    std::string path;
    TemporaryDirectory() {
        char pattern[] = "/tmp/km3-lys-leases-XXXXXX";
        if (char* result = ::mkdtemp(pattern))
            path = result;
    }
    ~TemporaryDirectory() {
        if (!path.empty())
            std::filesystem::remove_all(path);
    }
};
struct ProcessReply {
    int code = 0;
    std::uint32_t open_mask = 0, close_mask = 0;
    bool opened = false;
};
class LeaseChild {
public:
    LeaseChild(const std::string& directory, const std::string& serial) {
        int commands[2]{-1, -1}, replies[2]{-1, -1};
        if (::pipe2(commands, O_CLOEXEC))
            return;
        if (::pipe2(replies, O_CLOEXEC)) {
            ::close(commands[0]);
            ::close(commands[1]);
            return;
        }
        const auto input = std::to_string(commands[0]), output = std::to_string(replies[1]);
        pid_ = ::fork();
        if (pid_ < 0) {
            ::close(commands[0]);
            ::close(commands[1]);
            ::close(replies[0]);
            ::close(replies[1]);
            return;
        }
        if (pid_ == 0) {
            ::close(commands[1]);
            ::close(replies[0]);
            ::fcntl(commands[0], F_SETFD, 0);
            ::fcntl(replies[1], F_SETFD, 0);
            ::execl("/proc/self/exe", "test_lys_can_device", "--lease-child", directory.c_str(),
                    serial.c_str(), input.c_str(), output.c_str(), static_cast<char*>(nullptr));
            ::_exit(127);
        }
        ::close(commands[0]);
        ::close(replies[1]);
        input_ = commands[1];
        output_ = replies[0];
    }
    ~LeaseChild() { Kill(); }
    bool Request(char command, ProcessReply& reply) {
        if (pid_ <= 0 || ::write(input_, &command, 1) != 1)
            return false;
        pollfd descriptor{output_, POLLIN, 0};
        return ::poll(&descriptor, 1, 5000) > 0 &&
               ::read(output_, &reply, sizeof(reply)) == sizeof(reply);
    }
    void Kill() {
        if (pid_ > 0) {
            ::kill(pid_, SIGKILL);
            int status = 0;
            while (::waitpid(pid_, &status, 0) < 0 && errno == EINTR) {
            }
            pid_ = -1;
        }
        if (input_ >= 0) {
            ::close(input_);
            input_ = -1;
        }
        if (output_ >= 0) {
            ::close(output_);
            output_ = -1;
        }
    }

private:
    pid_t pid_ = -1;
    int input_ = -1, output_ = -1;
};
int LeaseChildMain(int argc, char** argv) {
    if (argc != 6)
        return 2;
    Fake state;
    fake = &state;
    auto config = Config(argv[3]);
    config.ownership_directory = argv[2];
    auto sdk = Table();
    sdk.requires_ownership = true;
    km3::LysCanDevice device(config, sdk);
    const int input = std::stoi(argv[4]), output = std::stoi(argv[5]);
    char command = 0;
    while (::read(input, &command, 1) == 1) {
        state.open_mask = state.close_mask = 0;
        km3::ErrorCode code = km3::ErrorCode::EInvalidRequest;
        if (command == 'O')
            code = device.Open().code();
        if (command == 'D') {
            state.close_result = 0;
            code = device.Open().code();
        }
        if (command == 'E')
            code = km3::EnumerateLysModules(config, sdk).code();
        if (command == 'C')
            code = device.Close().code();
        if (command == 'F') {
            state.close_result = 0;
            code = device.Close().code();
        }
        if (command == 'R') {
            state.close_result = 1;
            code = device.Close().code();
        }
        ProcessReply reply{static_cast<int>(code), state.open_mask, state.close_mask,
                           device.IsOpen()};
        if (::write(output, &reply, sizeof(reply)) != sizeof(reply))
            return 3;
    }
    return 0;
}
bool WriteFile(const std::string& path, const std::string& text) {
    int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0)
        return false;
    const bool written = ::write(fd, text.data(), text.size()) == static_cast<ssize_t>(text.size());
    return ::close(fd) == 0 && written;
}
struct TraceContext {
    std::vector<km3::LysTraceRecord> records;
    km3::LysCanDevice* probe = nullptr;
    unsigned busy = 0;
    bool throws = false;
};
void TraceObserver(void* raw, const km3::LysTraceRecord& record) {
    auto& context = *static_cast<TraceContext*>(raw);
    context.records.push_back(record);
    if (context.probe && context.probe->Receive(0).code() == km3::ErrorCode::EDeviceBusy)
        ++context.busy;
    if (context.throws)
        throw std::runtime_error("fake trace sink failure");
}
}  // namespace

KM3_TEST(lys_crossprocess_leases_skip_live_adapter_and_release_after_death) {
    TemporaryDirectory directory;
    KM3_REQUIRE(!directory.path.empty());
    LeaseChild first(directory.path, "A"), second(directory.path, "B"), same(directory.path, "A");
    ProcessReply reply;
    KM3_REQUIRE(first.Request('O', reply));
    KM3_CHECK_EQ(reply.code, 0);
    KM3_CHECK(reply.opened);
    KM3_REQUIRE(second.Request('O', reply));
    KM3_CHECK_EQ(reply.code, 0);
    KM3_CHECK(reply.opened);
    KM3_CHECK_EQ(reply.open_mask & 1u, 0u);
    KM3_CHECK_EQ(reply.close_mask & 1u, 0u);
    KM3_CHECK((reply.open_mask & 2u) != 0u);
    KM3_REQUIRE(same.Request('O', reply));
    KM3_CHECK_EQ(reply.code, static_cast<int>(km3::ErrorCode::EDeviceBusy));
    KM3_CHECK_EQ(reply.open_mask, 0u);
    KM3_CHECK_EQ(reply.close_mask, 0u);
    KM3_REQUIRE(same.Request('E', reply));
    KM3_CHECK_EQ(reply.code, static_cast<int>(km3::ErrorCode::EDeviceBusy));
    KM3_CHECK_EQ(reply.open_mask, 0u);  // Never falsely report zero modules.
    KM3_REQUIRE(first.Request('F', reply));
    KM3_CHECK_EQ(reply.code, static_cast<int>(km3::ErrorCode::EDeviceError));
    KM3_REQUIRE(same.Request('O', reply));
    KM3_CHECK_EQ(reply.code, static_cast<int>(km3::ErrorCode::EDeviceBusy));
    KM3_CHECK_EQ(reply.open_mask, 0u);  // Failed close keeps both identity/index leases.
    KM3_REQUIRE(first.Request('R', reply));
    KM3_CHECK_EQ(reply.code, 0);
    KM3_REQUIRE(same.Request('O', reply));
    KM3_CHECK_EQ(reply.code, 0);
    KM3_CHECK_EQ(reply.open_mask & 2u, 0u);
    KM3_CHECK_EQ(reply.close_mask & 2u, 0u);
    same.Kill();  // Kernel releases flock; persistent lock files have no stale PID semantics.
    LeaseChild replacement(directory.path, "A");
    KM3_REQUIRE(replacement.Request('O', reply));
    KM3_CHECK_EQ(reply.code, 0);
    KM3_CHECK(reply.opened);
    KM3_CHECK_EQ(reply.open_mask & 2u, 0u);
    KM3_CHECK_EQ(reply.close_mask & 2u, 0u);
    KM3_REQUIRE(replacement.Request('C', reply));
    KM3_CHECK_EQ(reply.code, 0);
    KM3_REQUIRE(second.Request('C', reply));
    KM3_CHECK_EQ(reply.code, 0);
    KM3_REQUIRE(first.Request('E', reply));
    KM3_CHECK_EQ(reply.code, 0);
    KM3_CHECK_EQ(reply.open_mask & 3u, 3u);
}
KM3_TEST(lys_failed_discovery_close_retains_identity_and_index_until_process_death) {
    TemporaryDirectory directory;
    KM3_REQUIRE(!directory.path.empty());
    LeaseChild broken(directory.path, "A"), replacement(directory.path, "A");
    ProcessReply reply;
    KM3_REQUIRE(broken.Request('D', reply));
    KM3_CHECK_EQ(reply.code, static_cast<int>(km3::ErrorCode::EDeviceError));
    KM3_CHECK_EQ(reply.open_mask, 1u);
    KM3_CHECK_EQ(reply.close_mask, 1u);
    KM3_REQUIRE(replacement.Request('O', reply));
    KM3_CHECK_EQ(reply.code, static_cast<int>(km3::ErrorCode::EDeviceBusy));
    KM3_CHECK_EQ(reply.open_mask, 0u);
    broken.Kill();
    KM3_REQUIRE(replacement.Request('O', reply));
    KM3_CHECK_EQ(reply.code, 0);
    KM3_REQUIRE(replacement.Request('C', reply));
    KM3_CHECK_EQ(reply.code, 0);
}
KM3_TEST(lys_real_table_requires_guard_and_guarded_duplicate_scan_stays_strict) {
    Fake f;
    fake = &f;
    auto sdk = Table();
    sdk.requires_ownership = true;
    km3::LysCanDevice no_guard(Config(), sdk);
    KM3_CHECK_EQ(no_guard.Open().code(), km3::ErrorCode::EInvalidConfig);
    KM3_CHECK_EQ(km3::EnumerateLysModules(Config(), sdk).code(), km3::ErrorCode::EInvalidConfig);
    KM3_CHECK_EQ(f.open_mask, 0u);
    TemporaryDirectory directory;
    auto config = Config();
    config.ownership_directory = directory.path;
    f.serials[1] = "A";
    km3::LysCanDevice duplicate(config, sdk);
    KM3_CHECK_EQ(duplicate.Open().code(), km3::ErrorCode::EConfigConflict);
    KM3_CHECK_EQ(f.inits, 0);
    KM3_CHECK_EQ(f.opens, f.closes);
}
KM3_TEST(lys_unsafe_directory_and_malformed_lock_paths_fail_before_sdk_open) {
    for (int kind = 0; kind < 9; ++kind) {
        TemporaryDirectory directory;
        KM3_REQUIRE(!directory.path.empty());
        Fake f;
        fake = &f;
        auto config = Config();
        config.ownership_directory = directory.path;
        const auto lock = directory.path + "/index-43-0.lock";
        if (kind == 0)
            config.ownership_directory = "relative/path";
        if (kind == 1)
            config.ownership_directory += "/../";
        if (kind == 2)
            ::chmod(directory.path.c_str(), 0755);
        if (kind == 3) {
            config.ownership_directory += "/alias";
            KM3_REQUIRE(::symlink("/tmp", config.ownership_directory.c_str()) == 0);
        }
        if (kind == 4) {
            KM3_REQUIRE(WriteFile(directory.path + "/target", "km3-lys-ownership-v1\n"));
            KM3_REQUIRE(::symlink("target", lock.c_str()) == 0);
        }
        if (kind == 5)
            KM3_REQUIRE(WriteFile(lock, "stale-pid=12345\n"));
        if (kind == 6) {
            KM3_REQUIRE(WriteFile(lock, "km3-lys-ownership-v1\n"));
            KM3_REQUIRE(::link(lock.c_str(), (lock + "-other").c_str()) == 0);
        }
        if (kind == 7)
            ::mkfifo(lock.c_str(), 0600);
        if (kind == 8) {
            KM3_REQUIRE(WriteFile(lock, "km3-lys-ownership-v1\n"));
            ::chmod(lock.c_str(), 0666);
        }
        km3::LysCanDevice device(config, Table());
        KM3_CHECK_EQ(device.Open().code(), km3::ErrorCode::EInvalidConfig);
        KM3_CHECK_EQ(f.open_mask, 0u);
    }
}
KM3_TEST(lys_safe_hex_identity_filename_and_directory_replacement_rejected) {
    TemporaryDirectory directory;
    Fake f;
    fake = &f;
    f.serials[0] = "../A";
    auto config = Config("../A");
    config.ownership_directory = directory.path;
    {
        km3::LysCanDevice device(config, Table());
        KM3_REQUIRE(device.Open());
    }
    KM3_CHECK(std::filesystem::is_regular_file(directory.path + "/serial-43-2e2e2f41.lock"));
    // Replace the namespace while a discovery call runs; no channel may initialize.
    auto sdk = Table();
    static std::string* path_to_replace = nullptr;
    path_to_replace = &directory.path;
    sdk.board_info = [](UINT type, UINT index, LCAN_BOARD_INFO* info) -> UINT {
        const auto result = Info(type, index, info);
        if (index == 0) {
            const auto moved = *path_to_replace + "-moved";
            ::rename(path_to_replace->c_str(), moved.c_str());
            ::mkdir(path_to_replace->c_str(), 0700);
        }
        return result;
    };
    f.inits = 0;
    km3::LysCanDevice replaced(config, sdk);
    KM3_CHECK_EQ(replaced.Open().code(), km3::ErrorCode::EInvalidConfig);
    KM3_CHECK_EQ(f.inits, 0);
    std::filesystem::remove_all(directory.path + "-moved");
}
KM3_TEST(lys_replaced_index_lease_inode_rejected_before_reopening_sdk) {
    TemporaryDirectory directory;
    Fake f;
    fake = &f;
    auto config = Config();
    config.ownership_directory = directory.path;
    auto sdk = Table();
    static std::string* active_directory = nullptr;
    active_directory = &directory.path;
    sdk.board_info = [](UINT type, UINT index, LCAN_BOARD_INFO* info) -> UINT {
        const auto result = Info(type, index, info);
        if (index == 0) {
            const auto path = *active_directory + "/index-43-0.lock";
            ::rename(path.c_str(), (path + "-old").c_str());
            KM3_CHECK(WriteFile(path, "km3-lys-ownership-v1\n"));
        }
        return result;
    };
    km3::LysCanDevice device(config, sdk);
    KM3_CHECK_EQ(device.Open().code(), km3::ErrorCode::EInvalidConfig);
    KM3_CHECK_EQ(f.inits, 0);
    KM3_CHECK_EQ(f.opens, 2);
    KM3_CHECK_EQ(f.opens, f.closes);
}
KM3_TEST(lys_trace_records_raw_esi_filtered_frames_and_tx_results_outside_mutex) {
    Fake f;
    fake = &f;
    TraceContext context;
    auto config = Config("A", true);
    config.trace_callback = TraceObserver;
    config.trace_context = &context;
    km3::LysCanDevice a(config, Table()), b(Config("B"), Table());
    KM3_REQUIRE(a.Open());
    KM3_REQUIRE(b.Open());
    context.probe = &b;
    KM3_CHECK(a.SetFilters({{0x123, 0x7ff}}));
    LCAN_CANFD_OBJ raw{};
    raw.id = 0x123;
    raw.dataLen = 12;
    raw.flag = LCAN_CANFD_ESI;
    raw.data[7] = 71;
    raw.timeStamp = 1234;
    raw.sendType = 2;
    f.fd_rx[0].push_back(raw);
    raw.id = 0x321;
    raw.flag = 0;
    f.fd_rx[0].push_back(raw);
    raw.id = 0x123;
    raw.dataLen = 65;
    f.fd_rx[0].push_back(raw);
    raw.dataLen = 12;
    raw.flag = LCAN_CANFD_BRS;
    f.fd_rx[0].push_back(raw);
    KM3_REQUIRE(a.Receive(0));
    KM3_CHECK_EQ(context.records.size(), 4u);
    KM3_CHECK_EQ(context.records[0].raw_flags, LCAN_CANFD_ESI);
    KM3_CHECK_EQ(context.records[0].data[7], 71);
    KM3_CHECK_EQ(context.records[0].sdk_timestamp, 1234u);
    KM3_CHECK_EQ(context.records[0].send_type, 2);
    KM3_CHECK_EQ(context.records[1].id, 0x321u);
    KM3_CHECK_EQ(context.records[2].dlc, 65);
    KM3_CHECK_EQ(context.records[3].raw_flags, LCAN_CANFD_BRS);
    for (const auto& record : context.records) {
        KM3_CHECK_EQ(record.direction, km3::LysTraceDirection::Rx);
        KM3_CHECK(record.sdk_invoked);
        KM3_CHECK_EQ(std::string(record.serial.data()), "A");
        KM3_CHECK_EQ(record.device_index, 0u);
        KM3_CHECK(record.monotonic_us > 0);
    }
    f.tx_result = 0;
    KM3_CHECK_EQ(a.Send(Frame(true)).code(), km3::ErrorCode::EDeviceError);
    KM3_REQUIRE(context.records.size() == 6u);
    const auto& attempt = context.records[4];
    const auto& returned = context.records[5];
    KM3_CHECK_EQ(attempt.phase, km3::LysTracePhase::Attempt);
    KM3_CHECK(!attempt.sdk_invoked);
    KM3_CHECK_EQ(returned.phase, km3::LysTracePhase::Returned);
    KM3_CHECK(returned.sdk_invoked);
    KM3_CHECK_EQ(returned.sdk_result, 0u);
    KM3_CHECK_EQ(returned.send_type, SEND_MODE_SINGLE);
    KM3_CHECK_EQ(returned.raw_flags, LCAN_CANFD_BRS);
    KM3_CHECK_EQ(returned.data[11], 11);
    KM3_CHECK(returned.monotonic_us >= attempt.monotonic_us);
    KM3_CHECK_EQ(context.busy, 0u);
    KM3_CHECK_EQ(f.tx, 1);
    KM3_CHECK(!a.Send(Frame(true)));
    KM3_CHECK_EQ(context.records.size(), 6u);
    KM3_CHECK(a.Close());
    KM3_CHECK(a.Open());
    f.tx_result = 1;
    context.throws = true;
    KM3_CHECK(a.Send(Frame(true)));
    KM3_CHECK_EQ(a.TraceFailures(), 2u);
    KM3_CHECK_EQ(f.tx, 2);
}

int main(int argc, char** argv) {
    ::signal(SIGPIPE, SIG_IGN);
    if (argc > 1 && std::strcmp(argv[1], "--lease-child") == 0)
        return LeaseChildMain(argc, argv);
    return km3test::RunAll();
}
