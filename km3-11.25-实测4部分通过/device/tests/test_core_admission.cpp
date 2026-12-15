#include "km3/clock.hpp"
#include "km3/core/protocol_adapter.hpp"
#include "km3/core/runtime.hpp"
#include "km3/driver_host.hpp"
#include "km3/frame.hpp"
#include "km3/middleware/ipc.hpp"
#include "km3/security.hpp"
#include "test_harness.hpp"
#include "../src/core/state_refresh.hpp"
#include <algorithm>
#include <atomic>
#include <arpa/inet.h>
#include <cerrno>
#include <condition_variable>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <netinet/in.h>
#include <nlohmann/json.hpp>
#include <openssl/ec.h>
#include <openssl/evp.h>
#include <openssl/x509.h>
#include <sys/socket.h>
#include <sys/timex.h>
#include <thread>
#include <unistd.h>
// Test-only kernel clock-sync seam: no production clock gate is weakened.
extern "C" int __wrap_adjtimex(struct timex* state) {
    state->status = 0;
    return 0;
}
namespace {
using namespace km3;
struct Fixture {
    std::string directory;
    DeviceConfig cfg;
    std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> key{nullptr, EVP_PKEY_free};
    core::TrustedKeys keys;
    std::unique_ptr<middleware::RtIpcServer> server;
    std::atomic<bool> running{true};
    std::thread core;
    int socket = -1;
    int result = -1;
    uint64_t report_seq = 0, command_seq = 0;
    bool clear_latched_state = false;
    std::vector<uint8_t> network;
    std::vector<protocol::Message> replies;
    explicit Fixture(bool oversized_replay = false, core::RuntimeHooks hooks = {},
                     std::vector<std::string> allowed = {"127.0.0.1"},
                     uint32_t takeover_idle_ms = 10000, bool clear_capability = false,
                     uint32_t refresh_age_ms = 0) {
        char pattern[] = "/tmp/km3-core-admission-XXXXXX";
        directory = ::mkdtemp(pattern);
        cfg.schema_version = 2;
        cfg.device_id = "km3-admission-test-1";
        cfg.storage.data_root = directory;
        cfg.replay_state_file = directory + "/replay.json";
        cfg.listen_address = "127.0.0.1";
        cfg.direct_allowed_peers = std::move(allowed);
        cfg.direct_takeover_idle_ms = takeover_idle_ms;
        cfg.status_interval_ms = 100;
        if (refresh_age_ms) {
            // Runtime-only IPC fixture: no HAL/driver is constructed. The new
            // scenarios use the production 1Hz network period and configured age.
            cfg.status_interval_ms = 1000;
            cfg.instances.emplace_back();
            cfg.instances.back().instance_id = 1;
            cfg.instances.back().runtime_id = "lift.b1";
            cfg.instances.back().max_age_ms = refresh_age_ms;
        }
        cfg.heartbeat_interval_ms = takeover_idle_ms < 10000 ? 50 : 10000;
        cfg.heartbeat_timeout_ms = 10000;
        cfg.ipc.command_endpoint = "ipc://" + directory + "/command";
        cfg.ipc.state_endpoint = "ipc://" + directory + "/state";
        cfg.ipc.video_endpoint = "ipc://" + directory + "/video";
        int temporary = ::socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        ::bind(temporary, reinterpret_cast<sockaddr*>(&address), sizeof(address));
        socklen_t size = sizeof(address);
        ::getsockname(temporary, reinterpret_cast<sockaddr*>(&address), &size);
        cfg.listen_port = ntohs(address.sin_port);
        ::close(temporary);
        std::unique_ptr<EC_KEY, decltype(&EC_KEY_free)> ec(
            EC_KEY_new_by_curve_name(NID_X9_62_prime256v1), EC_KEY_free);
        EC_KEY_generate_key(ec.get());
        key.reset(EVP_PKEY_new());
        EVP_PKEY_set1_EC_KEY(key.get(), ec.get());
        std::vector<uint8_t> spki(static_cast<size_t>(i2d_PUBKEY(key.get(), nullptr)));
        auto* cursor = spki.data();
        i2d_PUBKEY(key.get(), &cursor);
        keys[security::P256KeyId(spki).value()] = spki;
        if (clear_capability) keys.capabilities[keys.begin()->first] = {"estop.clear"};
        core::AtomicFileStore::Initialize(cfg.replay_state_file);
        if (oversized_replay) {
            const int replay = ::open(cfg.replay_state_file.c_str(), O_WRONLY | O_CLOEXEC);
            (void)::ftruncate(replay, 64U * 1024U * 1024U);
            ::close(replay);
        }
        server = std::make_unique<middleware::RtIpcServer>(cfg.ipc.command_endpoint,
                                                           cfg.ipc.state_endpoint);
        core = std::thread(
            [this, hooks] { result = core::RunCoreWithTrustedKeys(cfg, running, keys, hooks); });
        for (unsigned n = 0; n < 200; ++n) {
            socket = ::socket(AF_INET, SOCK_STREAM, 0);
            if (::connect(socket, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0)
                break;
            ::close(socket);
            socket = -1;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    }
    int OpenPeer(const char* source = "127.0.0.1") {
        const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in local{}, remote{};
        local.sin_family = remote.sin_family = AF_INET;
        ::inet_pton(AF_INET, source, &local.sin_addr);
        ::inet_pton(AF_INET, cfg.listen_address.c_str(), &remote.sin_addr);
        remote.sin_port = htons(cfg.listen_port);
        if (::bind(fd, reinterpret_cast<sockaddr*>(&local), sizeof(local)) != 0 ||
            ::connect(fd, reinterpret_cast<sockaddr*>(&remote), sizeof(remote)) != 0) {
            ::close(fd);
            return -1;
        }
        return fd;
    }
    bool Closed(int fd, unsigned timeout_ms = 500) {
        const auto until = MonotonicUs() + static_cast<uint64_t>(timeout_ms) * 1000;
        do {
            char bytes[4096];
            const auto n = ::recv(fd, bytes, sizeof(bytes), MSG_DONTWAIT);
            if (n == 0 || (n < 0 && errno == ECONNRESET)) return true;
            if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) return false;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        } while (MonotonicUs() < until);
        return false;
    }
    void Heartbeat() {
        core::SystemClock clock;
        auto heartbeat = core::NewMessage(protocol::HEARTBEAT, clock);
        heartbeat.set_seq_num(static_cast<uint32_t>(command_seq));
        heartbeat.mutable_heartbeat()->set_sequence(1);
        Send(heartbeat);
    }
    ~Fixture() {
        if (socket >= 0)
            ::close(socket);
        running = false;
        if (core.joinable())
            core.join();
        server.reset();
        std::filesystem::remove_all(directory);
    }
    protocol::Message Signed(bool stop = false, std::string id = "", uint32_t timeout_ms = 3000,
                             uint64_t sequence_override = 0, uint64_t future_offset_us = 0, bool clear = false) {
        core::SystemClock clock;
        protocol::SignedCommand c;
        c.command.device_id = cfg.device_id;
        char generated[80];
        std::snprintf(generated, sizeof(generated), "019c0000-0000-7000-8000-%012llx",
                      static_cast<unsigned long long>(++command_seq));
        c.command.command_id = id.empty() ? generated : id;
        c.command.command_seq = std::to_string(sequence_override ? sequence_override : command_seq);
        c.command.command_type = stop ? "estop" : "climb.set_velocity";
        c.command.priority = stop ? 1 : 2;
        c.command.timeout_ms = timeout_ms;
        c.command.ts = stop ? "2020-01-01T00:00:00Z" : FormatRfc3339(WallClockUs() + future_offset_us);
        c.command.key_id = keys.begin()->first;
        c.estop = stop;
        c.message_id = core::NewUuidV4();
        c.message_ts = FormatRfc3339(WallClockUs());
        if (!stop)
            c.command.params = {
                {"target_id", "climb.main"}, {"speed_mps", "0.25"}, {"direction", "up"}};
        if (clear) { c.command.command_type="estop.clear"; c.command.params.clear(); }
        const auto canonical = security::CanonicalizeCommand(c.command).value();
        std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> context(EVP_MD_CTX_new(),
                                                                        EVP_MD_CTX_free);
        EVP_DigestSignInit(context.get(), nullptr, EVP_sha256(), nullptr, key.get());
        size_t size = 0;
        EVP_DigestSign(context.get(), nullptr, &size,
                       reinterpret_cast<const uint8_t*>(canonical.data()), canonical.size());
        std::vector<uint8_t> signature(size);
        EVP_DigestSign(context.get(), signature.data(), &size,
                       reinterpret_cast<const uint8_t*>(canonical.data()), canonical.size());
        signature.resize(size);
        c.sig = security::EncodeBase64(signature);
        auto encoded = core::EncodeCommandMessage(c, clock).value();
        encoded.set_seq_num(static_cast<uint32_t>(command_seq));
        return encoded;
    }
    void Send(const protocol::Message& message) {
        const auto bytes = message.SerializeAsString();
        const auto frame =
            EncodeFrame(static_cast<FrameType>(message.type()), static_cast<uint16_t>(command_seq),
                        reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size());
        (void)::send(socket, frame.data(), frame.size(), MSG_NOSIGNAL);
    }
    void Poll(unsigned milliseconds = 30) {
        const auto until = MonotonicUs() + milliseconds * 1000U;
        do {
            uint8_t bytes[8192];
            const auto n = ::recv(socket, bytes, sizeof(bytes), MSG_DONTWAIT);
            if (n > 0)
                network.insert(network.end(), bytes, bytes + n);
            while (network.size() >= 4) {
                const size_t size = (static_cast<size_t>(network[0]) << 24U) |
                                    (static_cast<size_t>(network[1]) << 16U) |
                                    (static_cast<size_t>(network[2]) << 8U) | network[3];
                if (size < 10 || network.size() < size)
                    break;
                const auto frame = DecodeFrame(network.data() + 4, size - 4);
                if (frame) {
                    protocol::Message message;
                    if (message.ParseFromArray(frame.value().payload.data(),
                                               static_cast<int>(frame.value().payload.size())))
                        replies.push_back(message);
                }
                network.erase(network.begin(), network.begin() + static_cast<ptrdiff_t>(size));
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        } while (MonotonicUs() < until);
    }
    void WaitReplies(const std::string& id, size_t count, unsigned timeout_ms = 1500) {
        const auto until = MonotonicUs() + static_cast<uint64_t>(timeout_ms) * 1000U;
        while (For(id).size() < count && MonotonicUs() < until) Poll(5);
    }
    std::vector<protocol::Message> For(const std::string& id) {
        std::vector<protocol::Message> found;
        for (const auto& message : replies)
            if ((message.has_command_ack() && message.command_ack().command_id() == id) ||
                (message.has_command_result() && message.command_result().command_id() == id))
                found.push_back(message);
        return found;
    }
    void State(const ipc::Request& request, const std::string& route,
               const std::string& boot = "550e8400-e29b-41d4-a716-446655440000") {
        ipc::Reply reply;
        reply.set_request_id(request.request_id());
        auto* report = reply.mutable_state()->mutable_message()->mutable_status();
        reply.mutable_state()->mutable_message()->set_type(protocol::STATUS_REPORT);
        report->set_device_id(cfg.device_id);
        report->set_boot_id(boot);
        report->set_sample_seq(++report_seq);
        report->set_sample_mono_us(MonotonicUs());
        report->set_received_mono_us(MonotonicUs());
        report->set_clock_domain("device_monotonic");
        report->set_max_age_ms(1000);
        report->set_mode(clear_latched_state ? "estop" : "mock");
        report->set_estop_state_known(true);
        report->set_estop_latched(clear_latched_state);
        report->set_estop_clear_supported(true);
        auto* cap = report->mutable_capabilities()->add_targets();
        cap->set_target_id("climb.main");
        cap->set_available(true);
        cap->add_supported_commands(protocol::CMD_CLIMB);
        auto* range = cap->add_ranges();
        range->set_parameter("speed_mps");
        range->set_min_value("0");
        range->set_max_value("1");
        *reply.mutable_message() = reply.state().message();
        server->SendReply(route, reply);
    }
    bool Receive(ipc::Request& request, std::string& route, bool command = true) {
        const auto until = MonotonicUs() + 2000000;
        while (MonotonicUs() < until)
            if (server->Receive(request, route, 5)) {
                if (request.query_state()) {
                    State(request, route);
                    if (!command)
                        return true;
                } else if (request.has_message())
                    return true;
            }
        Poll(5);
        for (const auto& message : replies)
            if (message.has_command_ack())
                std::fprintf(stderr, "fixture timed out: received ACK id=%s accepted=%d error=%s\n",
                             message.command_ack().command_id().c_str(),
                             message.command_ack().accepted(),
                             message.command_ack().error_code().c_str());
        return false;
    }
    // A received IPC query only proves listener progress. The matching network
    // echo proves ConsumeState's persistence completion ran; startup completion
    // precedes it on the same FIFO worker. Call before sending any commands.
    bool WaitForState(unsigned timeout_ms = 2000) {
        const auto expected_seq = report_seq;
        if (!expected_seq) return false;
        const auto until = MonotonicUs() + static_cast<uint64_t>(timeout_ms) * 1000U;
        do {
            ipc::Request query;
            std::string route;
            if (server->Receive(query, route, 5) && query.query_state()) State(query, route);
            Poll(5);
            for (const auto& reply : replies) {
                if (!reply.has_status()) continue;
                const auto& report = reply.status();
                if (report.device_id() == cfg.device_id &&
                    report.boot_id() == "550e8400-e29b-41d4-a716-446655440000" &&
                    report.sample_seq() >= expected_seq && report.estop_state_known() &&
                    report.estop_latched() == clear_latched_state &&
                    report.mode() == (clear_latched_state ? "estop" : "mock"))
                    return true;
            }
        } while (MonotonicUs() < until);
        return false;
    }
    void Ack(const ipc::Request& request, const std::string& route, bool accepted,
             bool latched = false) {
        ipc::Reply reply;
        reply.set_request_id(request.request_id());
        reply.mutable_message()->set_type(protocol::COMMAND_ACK);
        auto* ack = reply.mutable_message()->mutable_command_ack();
        ack->set_command_id(request.message().has_command()
                                ? request.message().command().command_id()
                                : request.message().estop().command().command_id());
        ack->set_accepted(accepted);
        ack->set_error_code(accepted ? "EOK" : "ECOMMAND_REJECTED");
        if (latched) {
            auto* message = reply.mutable_state()->mutable_message();
            message->set_type(protocol::STATUS_REPORT);
            auto* status = message->mutable_status();
            status->set_device_id(cfg.device_id);
            status->set_boot_id("550e8400-e29b-41d4-a716-446655440000");
            status->set_sample_seq(++report_seq);
            status->set_sample_mono_us(MonotonicUs());
            status->set_received_mono_us(MonotonicUs());
            status->set_clock_domain("device_monotonic");
            status->set_mode("estop");
            status->set_estop_state_known(true);
            status->set_estop_latched(true);
            status->set_estop_clear_supported(true);
            status->set_max_age_ms(1000);
        }
        server->SendReply(route, reply);
    }
};
}  // namespace
KM3_TEST(core_holds_ordinary_ack_until_authoritative_boundary_admission_and_orders_result) {
    Fixture f;
    KM3_REQUIRE(f.socket >= 0);
    ipc::Request query;
    std::string route;
    KM3_REQUIRE(f.Receive(query, route, false));
    KM3_REQUIRE(f.WaitForState());
    auto command = f.Signed();
    const auto id = command.command().command_id();
    f.Send(command);
    ipc::Request request;
    KM3_REQUIRE(f.Receive(request, route));
    f.Poll(50);
    KM3_CHECK(f.For(id).empty());  // No accepted ACK from stale mock PUB state.
    f.Ack(request, route, false);
    f.WaitReplies(id, 1);
    const auto rejected = f.For(id);
    KM3_REQUIRE(rejected.size() == 1);
    KM3_CHECK(rejected[0].has_command_ack() && !rejected[0].command_ack().accepted());
    KM3_CHECK_EQ(rejected[0].command_ack().error_code(), std::string("ECOMMAND_REJECTED"));
    {
        std::ifstream audit(f.directory + "/core-events.log");
        const std::string text((std::istreambuf_iterator<char>(audit)), {});
        KM3_CHECK(text.find("急停锁存中") == std::string::npos);
    }
    auto next = f.Signed();
    const auto next_id = next.command().command_id();
    f.Send(next);
    KM3_REQUIRE(f.Receive(request, route));
    f.Poll(20);
    KM3_CHECK(f.For(next_id).empty());
    f.Ack(request, route, true);
    ipc::Reply result;
    result.set_request_id(request.request_id());
    result.mutable_message()->set_type(protocol::COMMAND_RESULT);
    auto* terminal = result.mutable_message()->mutable_command_result();
    terminal->set_command_id(next_id);
    terminal->set_success(true);
    terminal->set_error_code("EOK");
    (*terminal->mutable_data())["target_id"] = "climb.main";
    (*terminal->mutable_data())["execution_state"] = "confirmed";
    (*terminal->mutable_data())["completion_basis"] = "write_ack";
    KM3_REQUIRE(f.server->SendReply(route, result).ok());
    f.WaitReplies(next_id, 2);
    const auto accepted = f.For(next_id);
    KM3_REQUIRE(accepted.size() == 2);
    KM3_CHECK(accepted[0].has_command_ack() && accepted[0].command_ack().accepted());
    KM3_CHECK(accepted[1].has_command_result() && accepted[1].command_result().success());
}
KM3_TEST(expired_stop_with_ordinary_id_keeps_separate_fresh_result_correlation) {
    Fixture f;
    KM3_REQUIRE(f.socket >= 0);
    ipc::Request query;
    std::string route;
    KM3_REQUIRE(f.Receive(query, route, false));
    KM3_REQUIRE(f.WaitForState());
    auto ordinary = f.Signed();
    const auto id = ordinary.command().command_id();
    f.Send(ordinary);
    ipc::Request normal;
    std::string normal_route;
    KM3_REQUIRE(f.Receive(normal, normal_route));
    auto stop = f.Signed(true, id);
    f.Send(stop);
    ipc::Request stopped;
    std::string stop_route;
    KM3_REQUIRE(f.Receive(stopped, stop_route));
    KM3_CHECK(stopped.message().has_estop());
    KM3_CHECK(stopped.request_id() != normal.request_id());
    f.Ack(stopped, stop_route, true);
    f.Poll(40);
    KM3_REQUIRE(f.For(id).size() == 1);
    f.Ack(normal, normal_route, false);
    f.Poll(40);
    KM3_REQUIRE(f.For(id).size() == 2);
    KM3_CHECK(f.For(id)[0].command_ack().accepted());
    KM3_CHECK(!f.For(id)[1].command_ack().accepted());
}
KM3_TEST(oversized_replay_file_poisoning_keeps_actual_core_stop_listener_live) {
    Fixture f(true);
    KM3_REQUIRE(f.socket >= 0);
    ipc::Request query;
    std::string route;
    KM3_REQUIRE(f.Receive(query, route, false));
    f.Poll();
    auto ordinary = f.Signed();
    f.Send(ordinary);
    f.Poll(50);
    const auto rejected = f.For(ordinary.command().command_id());
    KM3_REQUIRE(rejected.size() == 1);
    KM3_CHECK(!rejected[0].command_ack().accepted());
    KM3_CHECK_EQ(rejected[0].command_ack().error_code(), std::string("EINTERNAL"));
    auto stop = f.Signed(true);
    f.Send(stop);
    ipc::Request request;
    KM3_REQUIRE(f.Receive(request, route));
    KM3_CHECK(request.message().has_estop());
    f.Ack(request, route, true);
    f.Poll(50);
    const auto accepted = f.For(stop.estop().command().command_id());
    KM3_REQUIRE(accepted.size() == 1);
    KM3_CHECK(accepted[0].command_ack().accepted());
    KM3_CHECK(f.running.load());
}
namespace {
struct BlockingIo final : core::StateStore {
    std::string data = R"({"version":1,"keys":{},"commands":{}})";
    std::mutex mutex;
    std::condition_variable cv;
    std::atomic<bool> enabled{false}, entered{false}, released{false};
    std::atomic<unsigned> commits{0};
    std::thread timer;
    void Enable() {
        enabled = true;
        timer = std::thread([this] {
            std::this_thread::sleep_for(std::chrono::seconds(2));
            {
                std::lock_guard<std::mutex> lock(mutex);
                released = true;
            }
            cv.notify_all();
        });
    }
    void Block() {
        if (enabled) {
            entered = true;
            std::unique_lock<std::mutex> lock(mutex);
            cv.wait(lock, [this] { return released.load(); });
        }
    }
    static void Journal(void* context) { static_cast<BlockingIo*>(context)->Block(); }
    Result<std::string> Load() override { return Result<std::string>::Ok(data); }
    Status Save(const std::string& bytes) override {
        Block();
        data = bytes;
        ++commits;
        return Status::Ok();
    }
    ~BlockingIo() {
        if (timer.joinable())
            timer.join();
    }
};
bool MockStopNow() {
    DriverInstance instance;
    instance.instance_id = 1;
    instance.runtime_id = "climb.main";
    instance.stop_policy_approved = true;
    instance.max_age_ms = 1000;
    instance.completion_basis = driver::CompletionBasis::WriteAck;
    const driver::Operation operations[]{driver::Operation::Climb, driver::Operation::StopClimb};
    driver::BootId boot{};
    boot.bytes[0] = 1;
    driver::SoftwareDriver mock({&instance, boot, nullptr, nullptr, nullptr}, operations, 2);
    const auto ticket =
        mock.RequestStop({1, driver::StopReason::Emergency, MonotonicUs() + 500000});
    if (!ticket)
        return false;
    for (unsigned n = 0; n < 10; ++n) {
        const auto result = mock.PollResult();
        if (result && result.value().ticket == ticket.value() &&
            result.value().phase == driver::Phase::Confirmed)
            return true;
    }
    return false;
}
}  // namespace
KM3_TEST(two_second_disk_stall_does_not_block_signed_stop_or_late_dispatch_expired_ordinary) {
    for (bool journal : {false, true}) {
        BlockingIo blocked;
        core::RuntimeHooks hooks;
        if (journal) {
            hooks.before_safety_persist = &BlockingIo::Journal;
            hooks.context = &blocked;
        } else
            hooks.replay_store = &blocked;
        Fixture f(false, hooks);
        KM3_REQUIRE(f.socket >= 0);
        ipc::Request query;
        std::string route;
        KM3_REQUIRE(f.Receive(query, route, false));
        KM3_REQUIRE(f.WaitForState());
        blocked.Enable();
        if (journal) {
            KM3_REQUIRE(f.Receive(query, route, false));
            const auto waiting_for_journal = MonotonicUs() + 1000000;
            while (!blocked.entered && MonotonicUs() < waiting_for_journal)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            KM3_REQUIRE(blocked.entered.load());
        }
        auto ordinary = f.Signed(false, "", 250);
        const auto id = ordinary.command().command_id();
        f.Send(ordinary);
        const auto entered_by = MonotonicUs() + 1000000;
        while (!blocked.entered && MonotonicUs() < entered_by)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        KM3_REQUIRE(blocked.entered.load());
        const auto before = blocked.commits.load();
        const auto pressed = MonotonicUs();
        auto stop = f.Signed(true);
        f.Send(stop);
        ipc::Request request;
        KM3_REQUIRE(f.Receive(request, route));
        KM3_CHECK(request.message().has_estop());
        KM3_CHECK(!blocked.released.load());
        KM3_CHECK(MockStopNow());
        const auto stop_us = MonotonicUs() - pressed;
        std::printf("blocked %s IO: actual mock stop_us=%llu before_2s_unblock=%d\n",
                    journal ? "safety-journal" : "replay", static_cast<unsigned long long>(stop_us),
                    !blocked.released.load());
        KM3_CHECK(stop_us < 1000000 && !blocked.released.load());
        f.Ack(request, route, true);
        auto queued_after_stop = f.Signed(false, "", 250);
        f.Send(queued_after_stop);
        f.Poll(350);
        const auto denied = f.For(id);
        KM3_REQUIRE(denied.size() == 1);
        KM3_CHECK(!denied[0].command_ack().accepted());
        KM3_CHECK_EQ(denied[0].command_ack().error_code(), std::string("ECOMMAND_REJECTED"));
        const auto timed_out = f.For(queued_after_stop.command().command_id());
        KM3_REQUIRE(timed_out.size() == 1);
        KM3_CHECK_EQ(timed_out[0].command_ack().error_code(), std::string("ECOMMAND_TIMEOUT"));
        KM3_CHECK(blocked.commits.load() == before);
        while (!blocked.released) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        const auto until = MonotonicUs() + 300000;
        unsigned late = 0;
        while (MonotonicUs() < until)
            if (f.server->Receive(query, route, 5)) {
                if (query.query_state())
                    f.State(query, route);
                else if (query.has_message() && query.message().has_command() &&
                         (query.message().command().command_id() == id ||
                          query.message().command().command_id() ==
                              queued_after_stop.command().command_id()))
                    ++late;
            }
        KM3_CHECK_EQ(late, unsigned{0});
    }
}
KM3_TEST(latched_rejections_use_exact_existing_audit_reason_and_other_guards_do_not) {
    Fixture f;
    ipc::Request request;
    std::string route;
    KM3_REQUIRE(f.Receive(request, route, false));
    KM3_REQUIRE(f.WaitForState());
    auto ordinary = f.Signed();
    f.Send(ordinary);
    KM3_REQUIRE(f.Receive(request, route));
    f.Ack(request, route, false, true);
    f.Poll(100);
    const auto rejected = f.For(ordinary.command().command_id());
    KM3_REQUIRE(rejected.size() == 1);
    KM3_CHECK(!rejected[0].command_ack().accepted());
    auto next = f.Signed();
    f.Send(next);
    f.Poll(100);
    const auto early = f.For(next.command().command_id());
    KM3_REQUIRE(early.size() == 1);
    KM3_CHECK_EQ(early[0].command_ack().error_code(), std::string("ECOMMAND_REJECTED"));
    std::ifstream audit(f.directory + "/core-events.log");
    const std::string text((std::istreambuf_iterator<char>(audit)), {});
    KM3_CHECK(text.find(" 急停锁存中\n") != std::string::npos);
    KM3_CHECK(text.find("or_boundary_guard") == std::string::npos);
}
KM3_TEST(saturated_best_effort_stop_note_never_permits_ordinary_below_observed_stop_sequence) {
    BlockingIo blocked;
    core::RuntimeHooks hooks;
    hooks.replay_store = &blocked;
    Fixture f(false, hooks);
    ipc::Request request;
    std::string route;
    KM3_REQUIRE(f.Receive(request, route, false));
    KM3_REQUIRE(f.WaitForState());
    blocked.Enable();
    auto first = f.Signed();
    f.Send(first);
    const auto until = MonotonicUs() + 1000000;
    while (!blocked.entered && MonotonicUs() < until)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    KM3_REQUIRE(blocked.entered.load());
    for (unsigned n = 0; n < 140; ++n) f.Send(f.Signed());
    auto stop = f.Signed(true, "", 3000, 500);
    f.Send(stop);
    KM3_REQUIRE(f.Receive(request, route));
    KM3_CHECK(request.message().has_estop());
    KM3_CHECK(!blocked.released.load());
    KM3_CHECK(MockStopNow());
    auto old = f.Signed(false, "", 3000, 499);
    f.Send(old);
    f.Poll(100);
    const auto denied = f.For(old.command().command_id());
    KM3_REQUIRE(denied.size() == 1);
    KM3_CHECK(!denied[0].command_ack().accepted());
    KM3_CHECK(denied[0].command_ack().error_code() == "EINTERNAL" ||
              denied[0].command_ack().error_code() == "ECOMMAND_REJECTED");
    f.Ack(request, route, true);
    while (!blocked.released) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    f.Poll(100);
    auto fresh = f.Signed(false, "", 3000, 501);
    f.Send(fresh);
    f.Poll(100);
    const auto closed = f.For(fresh.command().command_id());
    KM3_REQUIRE(closed.size() == 1);
    KM3_CHECK(!closed[0].command_ack().accepted());
}
KM3_TEST(long_durable_save_cannot_dispatch_with_stale_source_or_changed_rt_boot) {
    for (bool reboot : {false, true}) {
        BlockingIo blocked;
        core::RuntimeHooks hooks;
        hooks.replay_store = &blocked;
        Fixture f(false, hooks);
        ipc::Request query;
        std::string route;
        KM3_REQUIRE(f.Receive(query, route, false));
        KM3_REQUIRE(f.WaitForState());
        blocked.Enable();
        auto ordinary = f.Signed(false, "", 15000);
        const auto id = ordinary.command().command_id();
        f.Send(ordinary);
        const auto until = MonotonicUs() + 1000000;
        while (!blocked.entered && MonotonicUs() < until)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        KM3_REQUIRE(blocked.entered.load());
        if (reboot) {
            bool sent = false;
            const auto query_by = MonotonicUs() + 500000;
            while (MonotonicUs() < query_by)
                if (f.server->Receive(query, route, 5) && query.query_state()) {
                    f.State(query, route, "550e8400-e29b-41d4-a716-446655440001");
                    sent = true;
                    break;
                }
            KM3_REQUIRE(sent);
            f.Poll(30);
        }
        KM3_CHECK(f.For(id).empty());
        while (!blocked.released) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        f.WaitReplies(id, 1);
        const auto denied = f.For(id);
        KM3_REQUIRE(denied.size() == 1);
        KM3_CHECK(!denied[0].command_ack().accepted());
        KM3_CHECK_EQ(denied[0].command_ack().error_code(),
                     std::string(reboot ? "ECOMMAND_REJECTED" : "EDEVICE_OFFLINE"));
        unsigned dispatched = 0;
        const auto drain_by = MonotonicUs() + 100000;
        while (MonotonicUs() < drain_by)
            if (f.server->Receive(query, route, 5)) {
                if (query.has_message() && query.message().has_command() &&
                    query.message().command().command_id() == id)
                    ++dispatched;
            }
        KM3_CHECK_EQ(dispatched, unsigned{0});
    }
}
KM3_TEST(direct_peers_are_checked_before_slot_and_empty_list_denies_all) {
    for (const auto& allowed : {std::vector<std::string>{}, std::vector<std::string>{"127.0.0.2"}}) {
        Fixture f(false, {}, allowed);
        KM3_REQUIRE(f.socket >= 0);
        KM3_CHECK(f.Closed(f.socket));
        if (allowed.empty()) {
            const auto again = f.OpenPeer();
            KM3_REQUIRE(again >= 0);
            KM3_CHECK(f.Closed(again));
            ::close(again);
        } else {
            ::close(f.socket);
            f.socket = f.OpenPeer("127.0.0.2");
            KM3_REQUIRE(f.socket >= 0);
            ipc::Request request;
            std::string route;
            KM3_REQUIRE(f.Receive(request, route, false));
            f.Poll(50);
            f.Send(f.Signed(true));
            KM3_REQUIRE(f.Receive(request, route));
            KM3_CHECK(request.message().has_estop());
        }
    }
}
KM3_TEST(disallowed_and_active_legal_new_peers_cannot_evict_current_source) {
    Fixture f(false, {}, {"127.0.0.1"}, 250);
    ipc::Request request;
    std::string route;
    KM3_REQUIRE(f.Receive(request, route, false));
    f.Poll(30);
    for (const auto* source : {"127.0.0.2", "127.0.0.1"}) {
        f.Heartbeat();
        f.Poll(10);
        const auto rejected = f.OpenPeer(source);
        KM3_REQUIRE(rejected >= 0);
        KM3_CHECK(f.Closed(rejected));
        ::close(rejected);
        auto stop = f.Signed(true);
        f.Send(stop);
        KM3_REQUIRE(f.Receive(request, route));
        KM3_CHECK(request.message().has_estop());
        f.Ack(request, route, true);
        f.WaitReplies(stop.estop().command().command_id(), 1);
        KM3_REQUIRE(f.For(stop.estop().command().command_id()).size() == 1);
    }
}
KM3_TEST(legal_idle_takeover_retires_old_route_and_never_routes_old_reply_to_new_connection) {
    Fixture f(false, {}, {"127.0.0.1"}, 250);
    ipc::Request request;
    std::string route;
    KM3_REQUIRE(f.Receive(request, route, false));
    KM3_REQUIRE(f.WaitForState());
    const auto old_command = f.Signed();
    f.Send(old_command);
    KM3_REQUIRE(f.Receive(request, route));
    const auto old_request = request;
    const auto old_route = route;
    f.Ack(request, route, true);
    f.WaitReplies(old_command.command().command_id(), 1);
    f.Poll(300);
    const int replacement = f.OpenPeer();
    KM3_REQUIRE(replacement >= 0);
    KM3_CHECK(f.Closed(f.socket));
    ::close(f.socket);
    f.socket = replacement;
    f.network.clear(); f.replies.clear();
    f.Ack(old_request, old_route, true); // Delayed old boundary reply cannot bind to the new source.
    f.Poll(80);
    KM3_CHECK(f.For(old_command.command().command_id()).empty());
    f.Send(f.Signed(true));
    KM3_REQUIRE(f.Receive(request, route));
    KM3_CHECK(request.message().has_estop());
    f.Poll(50);
    std::ifstream replay(f.cfg.replay_state_file);
    const auto journal = nlohmann::json::parse(replay);
    KM3_CHECK_EQ(journal["commands"][old_command.command().command_id()]["phase"].get<std::string>(),
                 std::string("terminal"));
}
KM3_TEST(time_cap_rejections_do_not_consume_sequence_or_persistence_before_valid_command) {
    Fixture f;
    ipc::Request request;
    std::string route;
    KM3_REQUIRE(f.Receive(request, route, false));
    KM3_REQUIRE(f.WaitForState());
    const auto bad_timeout = f.Signed(false, "", 60001, 999);
    f.Send(bad_timeout);
    f.WaitReplies(bad_timeout.command().command_id(), 1);
    KM3_REQUIRE(f.For(bad_timeout.command().command_id()).size() == 1);
    KM3_CHECK_EQ(f.For(bad_timeout.command().command_id())[0].command_ack().error_code(), std::string("EINVALID_REQUEST"));
    const auto bad_future = f.Signed(false, "", 3000, 1000, 31000000);
    f.Send(bad_future);
    f.WaitReplies(bad_future.command().command_id(), 1);
    KM3_REQUIRE(f.For(bad_future.command().command_id()).size() == 1);
    KM3_CHECK_EQ(f.For(bad_future.command().command_id())[0].command_ack().error_code(), std::string("EINVALID_REQUEST"));
    { std::ifstream replay(f.cfg.replay_state_file);
      const auto journal = nlohmann::json::parse(replay);
      KM3_CHECK(journal["keys"].empty() && journal["commands"].empty()); }
    auto valid = f.Signed();
    f.Send(valid);
    KM3_REQUIRE(f.Receive(request, route));
    KM3_CHECK_EQ(request.message().command().command_id(), valid.command().command_id());
    const auto stop = f.Signed(true, "", UINT32_MAX, 1001, 31000000);
    f.Send(stop);
    KM3_REQUIRE(f.Receive(request, route));
    KM3_CHECK(request.message().has_estop());
}
KM3_TEST(idle_takeover_during_blocked_persistence_cannot_dispatch_or_reply_for_old_source) {
    BlockingIo blocked;
    core::RuntimeHooks hooks;
    hooks.replay_store = &blocked;
    Fixture f(false, hooks, {"127.0.0.1"}, 250);
    ipc::Request query;
    std::string route;
    KM3_REQUIRE(f.Receive(query, route, false));
    KM3_REQUIRE(f.WaitForState());
    blocked.Enable();
    auto ordinary = f.Signed(false, "", 15000);
    f.Send(ordinary);
    const auto entered_by = MonotonicUs() + 1000000;
    while (!blocked.entered && MonotonicUs() < entered_by)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    KM3_REQUIRE(blocked.entered.load());
    f.Poll(300);
    const auto replacement = f.OpenPeer();
    KM3_REQUIRE(replacement >= 0);
    KM3_CHECK(f.Closed(f.socket));
    ::close(f.socket); f.socket = replacement;
    f.network.clear(); f.replies.clear();
    const auto stop = f.Signed(true);
    f.Send(stop);
    KM3_REQUIRE(f.Receive(query, route));
    KM3_CHECK(query.message().has_estop());
    KM3_CHECK(!blocked.released.load());
    while (!blocked.released) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    unsigned late = 0;
    const auto drain_by = MonotonicUs() + 150000;
    while (MonotonicUs() < drain_by) {
        if (f.server->Receive(query, route, 5)) {
            if (query.query_state()) f.State(query, route);
            else if (query.has_message() && query.message().has_command() &&
                     query.message().command().command_id() == ordinary.command().command_id()) ++late;
        }
    }
    f.Poll(50);
    KM3_CHECK_EQ(late, unsigned{0});
    KM3_CHECK(f.For(ordinary.command().command_id()).empty());
}
namespace {
ipc::Reply ClearResult(Fixture& f,const ipc::Request& clear,const std::string& boot) {
    ipc::Reply result;result.set_request_id(clear.request_id());
    auto* message=result.mutable_message();message->set_type(protocol::COMMAND_RESULT);
    auto* terminal=message->mutable_command_result();terminal->set_command_id(clear.message().command().command_id());
    terminal->set_success(true);terminal->set_error_code("EOK");
    (*terminal->mutable_data())["execution_state"]="confirmed";
    (*terminal->mutable_data())["completion_basis"]="feedback_reached";
    auto* state=result.mutable_state()->mutable_message();state->set_type(protocol::STATUS_REPORT);
    auto* report=state->mutable_status();report->set_device_id(f.cfg.device_id);report->set_boot_id(boot);
    report->set_sample_seq(++f.report_seq);report->set_sample_mono_us(MonotonicUs());
    report->set_received_mono_us(MonotonicUs());report->set_clock_domain("device_monotonic");
    report->set_max_age_ms(1000);report->set_mode("mock");report->set_estop_state_known(true);
    report->set_estop_latched(false);report->set_estop_clear_supported(true);
    auto* cap=report->mutable_capabilities()->add_targets();cap->set_target_id("climb.main");
    cap->set_available(true);cap->add_supported_commands(protocol::CMD_CLIMB);
    auto* range=cap->add_ranges();range->set_parameter("speed_mps");range->set_min_value("0");range->set_max_value("1");
    return result;
}
}
KM3_TEST(actual_core_accepts_signed_clear_same_boot_and_rejects_tunnel_provenance) {
    Fixture f(false,{}, {"127.0.0.1"},10000,true);f.clear_latched_state=true;
    ipc::Request query;std::string route;KM3_REQUIRE(f.Receive(query,route,false));
    KM3_REQUIRE(f.WaitForState());
    auto clear=f.Signed(false,"",3000,0,0,true);const auto id=clear.command().command_id();
    core::SystemClock clock;
    auto signed_clear=core::DecodeCommandMessage(clear,protocol::COMMAND);KM3_REQUIRE(signed_clear);
    auto payload=protocol::EncodeCommandEnvelope(signed_clear.value());KM3_REQUIRE(payload);
    auto tunnel=core::NewMessage(protocol::TUNNEL_DATA,clock);
    tunnel.set_seq_num(clear.seq_num());
    tunnel.mutable_tunnel_data()->set_payload(payload.value());f.Send(tunnel);f.WaitReplies(id,1);
    KM3_REQUIRE(f.For(id).size()==1);KM3_CHECK(!f.For(id)[0].command_ack().accepted());
    KM3_CHECK_EQ(f.For(id)[0].command_ack().error_code(),std::string("ECOMMAND_REJECTED"));
    f.replies.clear();
    auto wrapped=nlohmann::json::parse(payload.value());wrapped["type"]="estop";
    tunnel.mutable_tunnel_data()->set_payload(wrapped.dump());f.Send(tunnel);f.WaitReplies(id,1);
    KM3_REQUIRE(f.For(id).size()==1);
    KM3_CHECK_EQ(f.For(id)[0].command_ack().error_code(),std::string("ECOMMAND_REJECTED"));
    f.replies.clear();
    auto forged=clear;forged.set_type(protocol::ESTOP);
    *forged.mutable_estop()->mutable_command()=clear.command();
    f.Send(forged);f.WaitReplies(id,1);KM3_REQUIRE(f.For(id).size()==1);
    KM3_CHECK(!f.For(id)[0].command_ack().accepted());
    f.Poll(30);
    { std::ifstream audit(f.directory+"/core-events.log");
      const std::string text((std::istreambuf_iterator<char>(audit)),{});
      KM3_CHECK(text.find("estop_clear_tunnel_forbidden_requires_path_a")!=std::string::npos); }
    f.replies.clear();f.Send(clear);ipc::Request request;KM3_REQUIRE(f.Receive(request,route));
    KM3_CHECK(request.message().command().type()==protocol::CMD_ESTOP_CLEAR);
    // Batch ACK+RESULT: core receive time may be later than both source samples.
    f.Ack(request,route,true);
    auto result=ClearResult(f,request,"550e8400-e29b-41d4-a716-446655440000");
    f.clear_latched_state=false;KM3_REQUIRE(f.server->SendReply(route,result).ok());f.WaitReplies(id,2);
    KM3_REQUIRE(f.For(id).size()==2);KM3_CHECK(f.For(id).back().command_result().success());
    auto motion=f.Signed();f.Send(motion);KM3_REQUIRE(f.Receive(request,route));
    KM3_CHECK(request.message().command().type()==protocol::CMD_CLIMB);
}
KM3_TEST(actual_core_new_stop_or_rt_restart_defeats_late_signed_clear_result) {
    for(bool restart:{false,true}) {
        Fixture f(false,{}, {"127.0.0.1"},10000,true);f.clear_latched_state=true;
        ipc::Request query;std::string route;KM3_REQUIRE(f.Receive(query,route,false));
        KM3_REQUIRE(f.WaitForState());
        auto clear=f.Signed(false,"",3000,0,0,true);const auto id=clear.command().command_id();
        f.Send(clear);ipc::Request request;KM3_REQUIRE(f.Receive(request,route));
        f.Ack(request,route,true);f.WaitReplies(id,1);
        auto late=ClearResult(f,request,"550e8400-e29b-41d4-a716-446655440000");
        if(!restart) {
            auto stop=f.Signed(true);f.Send(stop);ipc::Request stopping;
            KM3_REQUIRE(f.Receive(stopping,route));f.Ack(stopping,route,true,true);f.Poll(50);
        } else {
            const auto until=MonotonicUs()+1000000;bool published=false;
            while(MonotonicUs()<until && !published)
                if(f.server->Receive(query,route,5) && query.query_state()) {
                    f.State(query,route,"550e8400-e29b-41d4-a716-446655440001");published=true;
                }
            KM3_REQUIRE(published);f.Poll(50);
        }
        KM3_REQUIRE(f.server->SendReply(route,late).ok());f.Poll(100);
        const auto replies=f.For(id);
        for(const auto& reply:replies)
            if(reply.has_command_result())KM3_CHECK(!reply.command_result().success());
        auto motion=f.Signed();f.Send(motion);f.WaitReplies(motion.command().command_id(),1);
        KM3_REQUIRE(!f.For(motion.command().command_id()).empty());
        KM3_CHECK(!f.For(motion.command().command_id())[0].command_ack().accepted());
    }
}
namespace {
DeviceConfig RefreshConfig() {
    DeviceConfig cfg;
    cfg.status_interval_ms = 1000;
    cfg.instances.emplace_back();
    cfg.instances.back().max_age_ms = 100;
    return cfg;
}
protocol::StatusReport TargetReport() {
    protocol::StatusReport report;
    for (const auto& id : {"a", "b", "missing", "fault", "latched", "source-stale"}) {
        auto* cap = report.mutable_capabilities()->add_targets();
        cap->set_target_id(id);
        cap->set_available(true);
        cap->set_reason("hardware");
        auto* target = report.add_targets();
        target->set_target_id(id);
        target->set_validity(protocol::VALIDITY_VALID);
        target->set_sample_mono_us(1000000);
        target->set_received_mono_us(1000000);
        target->set_max_age_ms(100);
    }
    report.mutable_targets(1)->set_max_age_ms(200);
    report.mutable_targets(2)->set_validity(protocol::VALIDITY_MISSING);
    report.mutable_targets(3)->set_validity(protocol::VALIDITY_FAULT);
    report.mutable_capabilities()->mutable_targets(4)->set_available(false);
    report.mutable_capabilities()->mutable_targets(4)->set_reason("急停锁存中");
    report.mutable_targets(5)->set_validity(protocol::VALIDITY_STALE);
    auto* ack_only = report.mutable_capabilities()->add_targets();
    ack_only->set_target_id("ack-only");
    ack_only->set_available(true);
    return report;
}
bool FeedbackState(Fixture& f, const ipc::Request& request, const std::string& route,
                   uint64_t target_sample, bool latched = false, uint64_t event_seq = 0,
                   const std::string& boot = "550e8400-e29b-41d4-a716-446655440000") {
    const auto now = MonotonicUs();
    ipc::Reply reply;
    reply.set_request_id(request.request_id());
    auto* message = reply.mutable_state()->mutable_message();
    message->set_type(protocol::STATUS_REPORT);
    auto* report = message->mutable_status();
    report->set_device_id(f.cfg.device_id);
    report->set_boot_id(boot);
    report->set_schema_version(2);
    report->set_sample_seq(++f.report_seq);
    report->set_sample_mono_us(now);
    report->set_received_mono_us(now);
    report->set_clock_domain("device_monotonic");
    report->set_validity(protocol::VALIDITY_VALID);
    report->set_max_age_ms(3000);
    report->set_mode(latched ? "estop" : "mock");
    report->set_estop_state_known(true);
    report->set_estop_latched(latched);
    report->set_estop_clear_supported(true);
    if (event_seq) {
        reply.mutable_state()->set_safety_event_seq(event_seq);
        auto* event = reply.mutable_state()->add_safety_events();
        event->set_instance_id(1);
        event->set_runtime_id("lift.b1");
        event->set_event_seq(event_seq);
        event->set_execution_state("unknown");
        event->set_completion_basis("unconfirmed");
        event->set_error_code("ECOMMAND_TIMEOUT");
    }
    auto* cap = report->mutable_capabilities()->add_targets();
    cap->set_target_id("lift.b1");
    cap->set_available(true);
    cap->set_reason("hardware");
    auto* target = report->add_targets();
    target->set_target_id("lift.b1");
    target->set_boot_id(report->boot_id());
    target->set_sample_seq(f.report_seq);
    target->set_sample_mono_us(target_sample);
    target->set_received_mono_us(target_sample);
    target->set_clock_domain("device_monotonic");
    target->set_timestamp_source(protocol::TS_HOST_RECEIVE);
    target->set_validity(protocol::VALIDITY_VALID);
    target->set_max_age_ms(100);
    *reply.mutable_message() = *message;
    return f.server->SendReply(route, reply).ok();
}
struct RefreshGate {
    std::mutex mutex;
    std::condition_variable cv;
    std::atomic<bool> entered{false};
    bool released = false;
    static void Block(void* context) {
        auto& gate = *static_cast<RefreshGate*>(context);
        std::unique_lock<std::mutex> lock(gate.mutex);
        gate.entered = true;
        gate.cv.wait(lock, [&] { return gate.released; });
    }
    void Release() {
        { std::lock_guard<std::mutex> lock(mutex); released = true; }
        cv.notify_all();
    }
};
}  // namespace

KM3_TEST(state_refresh_cold_config_and_single_flight_follow_actual_completion) {
    auto cfg = RefreshConfig();
    KM3_CHECK_EQ(core::detail::RefreshIntervalUs(cfg), uint64_t{25000});
    cfg.instances.emplace_back(); cfg.instances.back().max_age_ms = 300;
    KM3_CHECK_EQ(core::detail::RefreshIntervalUs(cfg), uint64_t{25000});
    cfg.instances.back().max_age_ms = 1;
    KM3_CHECK_EQ(core::detail::RefreshIntervalUs(cfg), uint64_t{10000});
    cfg.instances.back().max_age_ms = 0;
    KM3_CHECK_EQ(core::detail::RefreshIntervalUs(cfg), uint64_t{1000000});
    cfg.instances.clear();
    KM3_CHECK_EQ(core::detail::RefreshIntervalUs(cfg), uint64_t{1000000});

    core::detail::StateRefresh refresh(RefreshConfig());
    KM3_REQUIRE(refresh.Begin("a", 1000000));
    KM3_REQUIRE(refresh.Receive("a", 1001000));
    for (const auto now : {1001001ULL, 2000000ULL, 5000000ULL}) {
        KM3_CHECK(!refresh.Due(now));
        KM3_CHECK(!refresh.Begin("second-while-blocked", now));
    }
    // Timeout does not release a token already queued to the actual worker.
    refresh.Complete("unrelated-PUB", 5000001, true);
    KM3_CHECK(!refresh.Due(5000001));
    refresh.Complete("a", 5000001, true);
    KM3_CHECK(!refresh.Due(6000000));
    KM3_REQUIRE(refresh.Begin("b", 6000001));
    refresh.Complete("a", 6000002, true); // old completion cannot clear b
    KM3_CHECK(!refresh.Receive("a", 6000002));
    KM3_REQUIRE(refresh.Receive("b", 6000002));
    refresh.Complete("b", 6000003, true);
    KM3_CHECK(!refresh.Due(6025002));
    KM3_CHECK(refresh.Due(6025003));
    KM3_REQUIRE(refresh.Begin("ack-pending", 6025003));
    KM3_REQUIRE(refresh.Receive("ack-pending", 6025004));
    refresh.SafetyAcknowledgmentAdvanced();
    KM3_CHECK(!refresh.Due(9000000)); // ACK does not release a blocked completion
    refresh.Complete("ack-pending", 9000001, true);
    KM3_REQUIRE(refresh.Begin("ack-carried-once", 9000001));
    refresh.SendFailed("ack-carried-once", 9000002);
    KM3_CHECK(!refresh.Due(10000001)); // consumed ACK cannot repeatedly bypass backoff
    KM3_CHECK(refresh.Due(10000002));
}

KM3_TEST(state_refresh_lost_invalid_and_failed_requests_back_off_without_token_aliasing) {
    core::detail::StateRefresh refresh(RefreshConfig());
    KM3_REQUIRE(refresh.Begin("lost", 1000000));
    KM3_CHECK(!refresh.Due(1999999));
    KM3_CHECK(!refresh.Due(2000000)); // exact request deadline retires, then backs off
    KM3_CHECK(!refresh.Receive("lost", 2000001));
    KM3_CHECK(!refresh.Due(2999999));
    KM3_REQUIRE(refresh.Begin("new", 3000000));
    KM3_CHECK(!refresh.Receive("lost", 3000001));
    KM3_REQUIRE(refresh.Receive("new", 3000002));
    refresh.Complete("new", 3000003, false); // malformed state / submit-full
    KM3_CHECK(!refresh.Due(4000002));
    KM3_REQUIRE(refresh.Begin("send-failed", 4000003));
    refresh.SendFailed("old-token", 4000004);
    KM3_CHECK(!refresh.Due(4000004));
    refresh.SendFailed("send-failed", 4000005);
    KM3_CHECK(!refresh.Due(5000004));
    KM3_CHECK(refresh.Due(5000005));
}

KM3_TEST(published_target_age_boundary_and_metadata_preserve_raw_feedback_and_latch_priority) {
    const auto source = TargetReport();
    const auto raw = source.SerializeAsString();
    auto exact = source;
    core::detail::ExpirePublishedTargets(exact, 1100000);
    KM3_CHECK(exact.targets(0).validity() == protocol::VALIDITY_VALID);
    auto expired = source;
    core::detail::ExpirePublishedTargets(expired, 1100001);
    KM3_CHECK_EQ(source.SerializeAsString(), raw);
    KM3_CHECK(expired.targets(0).validity() == protocol::VALIDITY_STALE);
    KM3_CHECK(!expired.capabilities().targets(0).available());
    KM3_CHECK_EQ(expired.targets(0).sample_mono_us(), uint64_t{1000000});
    KM3_CHECK_EQ(expired.targets(0).received_mono_us(), uint64_t{1000000});
    KM3_CHECK_EQ(expired.targets(0).max_age_ms(), uint32_t{100});
    KM3_CHECK(expired.targets(1).validity() == protocol::VALIDITY_VALID);
    KM3_CHECK(expired.capabilities().targets(1).available());
    KM3_CHECK(expired.targets(2).validity() == protocol::VALIDITY_MISSING);
    KM3_CHECK(expired.targets(3).validity() == protocol::VALIDITY_FAULT);
    KM3_CHECK_EQ(expired.capabilities().targets(4).reason(), std::string("急停锁存中"));
    KM3_CHECK(expired.targets(5).validity() == protocol::VALIDITY_STALE);
    KM3_CHECK(!expired.capabilities().targets(5).available());
    KM3_CHECK_EQ(expired.targets_size(), 6);
    KM3_CHECK(expired.capabilities().targets(6).available()); // no invented ACK-only target
    for (const unsigned malformed : {0U, 1U, 2U, 3U, 4U}) {
        auto report = source;
        auto* target = report.mutable_targets(0);
        if (malformed == 0) target->set_max_age_ms(0);
        if (malformed == 1) target->set_sample_mono_us(0);
        if (malformed == 2) target->set_received_mono_us(999999);
        if (malformed == 3) target->set_received_mono_us(1100001);
        if (malformed == 4) { target->set_sample_mono_us(1100001); target->set_received_mono_us(1100001); }
        core::detail::ExpirePublishedTargets(report, 1100000);
        KM3_CHECK(report.targets(0).validity() == protocol::VALIDITY_STALE);
        KM3_CHECK(!report.capabilities().targets(0).available());
    }
}

// These real-clock integration cases run unchanged against old/candidate Core
// archives. They inspect actual IPC/persistence/TCP, not helper outputs. They do
// not turn userspace RX observations into Core Tick/Publish timestamps.
KM3_TEST(actual_core_expires_old_target_inside_fresh_outer_network_report) {
    Fixture f;
    KM3_REQUIRE(f.socket >= 0);
    const auto stamp = MonotonicUs() - 200000;
    const auto until = MonotonicUs() + 2000000;
    bool observed = false;
    while (!observed && MonotonicUs() < until) {
        ipc::Request request; std::string route;
        if (f.server->Receive(request, route, 1) && request.query_state())
            KM3_REQUIRE(FeedbackState(f, request, route, stamp));
        f.Poll(1);
        for (const auto& message : f.replies) if (message.has_status() && message.status().targets_size()) {
            const auto& report = message.status();
            if (report.targets(0).target_id() != "lift.b1") continue;
            observed = true;
            KM3_CHECK(report.validity() == protocol::VALIDITY_VALID);
            KM3_CHECK(report.targets(0).validity() == protocol::VALIDITY_STALE);
            KM3_CHECK(!report.capabilities().targets(0).available());
            KM3_CHECK_EQ(report.targets(0).sample_mono_us(), stamp);
            KM3_CHECK_EQ(report.targets(0).received_mono_us(), stamp);
        }
    }
    KM3_CHECK(observed);
}

KM3_TEST(actual_core_refresh_waits_through_blocked_worker_and_recovers_without_flood) {
    RefreshGate gate;
    core::RuntimeHooks hooks; hooks.before_safety_persist = &RefreshGate::Block; hooks.context = &gate;
    Fixture f(false, hooks, {"127.0.0.1"}, 10000, false, 100);
    struct ReleaseOnExit { RefreshGate& gate; ~ReleaseOnExit() { gate.Release(); } } release{gate};
    ipc::Request first; std::string route;
    const auto query_until = MonotonicUs() + 2000000;
    bool got_first = false;
    while (!got_first && MonotonicUs() < query_until)
        got_first = f.server->Receive(first, route, 1) && first.query_state();
    KM3_REQUIRE(got_first);
    KM3_REQUIRE(FeedbackState(f, first, route, MonotonicUs()));
    const auto entered_by = MonotonicUs() + 1000000;
    while (!gate.entered && MonotonicUs() < entered_by) f.Poll(1);
    KM3_REQUIRE(gate.entered.load());
    unsigned extra_while_blocked = 0;
    const auto blocked_until = MonotonicUs() + 1100000;
    while (MonotonicUs() < blocked_until) {
        ipc::Request request; std::string extra_route;
        if (f.server->Receive(request, extra_route, 1) && request.query_state()) ++extra_while_blocked;
        f.Poll(1);
    }
    KM3_CHECK_EQ(extra_while_blocked, 0U);
    const auto released_at = MonotonicUs();
    gate.Release();
    unsigned after_release = 0;
    uint64_t first_recovery_at = 0;
    const auto recovered_by = released_at + 2000000;
    while (after_release < 3 && MonotonicUs() < recovered_by) {
        ipc::Request request; std::string recovery_route;
        if (f.server->Receive(request, recovery_route, 1) && request.query_state()) {
            if (!first_recovery_at) first_recovery_at = MonotonicUs();
            ++after_release;
            KM3_REQUIRE(FeedbackState(f, request, recovery_route, MonotonicUs()));
        }
        f.Poll(1);
    }
    KM3_CHECK(after_release >= 3);
    // The first adopted boot advances the durable safety ACK. Its single prompt
    // query has priority over slow-refresh backoff, but never over active work.
    KM3_CHECK(first_recovery_at >= released_at && first_recovery_at - released_at < 1000000);
    std::printf("refresh-worker blocked_extra=%u recovered=%u release=%llu first=%llu\n",
                extra_while_blocked, after_release,
                static_cast<unsigned long long>(released_at),
                static_cast<unsigned long long>(first_recovery_at));
}

KM3_TEST(actual_core_adaptive_ipc_refresh_keeps_external_network_one_hz) {
    Fixture f(false, {}, {"127.0.0.1"}, 10000, false, 100);
    const auto until = MonotonicUs() + 2200000;
    unsigned queries = 0, cold_reports = 0, fresh_reports = 0;
    size_t checked = 0;
    uint64_t previous_frame_wall = 0;
    while (MonotonicUs() < until) {
        ipc::Request request; std::string route;
        if (f.server->Receive(request, route, 1) && request.query_state()) {
            ++queries;
            KM3_REQUIRE(FeedbackState(f, request, route, MonotonicUs()));
        }
        f.Poll(1);
        const auto observed_at = MonotonicUs();
        while (checked < f.replies.size()) {
            const auto& message = f.replies[checked++];
            if (!message.has_status()) continue;
            const auto& report = message.status();
            if (previous_frame_wall) {
                // Message timestamps are actual Core wall-clock construction
                // samples, not kernel TX times. Preserve their raw interval;
                // clock jumps or excess delay are failures, not rounded to 1Hz.
                const auto interval = message.ts_us() - previous_frame_wall;
                KM3_CHECK(message.ts_us() >= previous_frame_wall && interval >= 1000000 && interval <= 1100000);
                std::printf("refresh-network frame_wall_interval_us=%llu RX_mono=%llu\n",
                            static_cast<unsigned long long>(interval),
                            static_cast<unsigned long long>(observed_at));
            }
            previous_frame_wall = message.ts_us();
            std::printf("refresh-network frame_wall=%llu RX_mono=%llu targets=%d\n",
                        static_cast<unsigned long long>(message.ts_us()),
                        static_cast<unsigned long long>(observed_at), report.targets_size());
            if (!fresh_reports && report.targets_size() == 0) {
                ++cold_reports;
                KM3_CHECK(report.validity() == protocol::VALIDITY_MISSING);
                for (const auto& cap : report.capabilities().targets()) KM3_CHECK(!cap.available());
                continue;
            }
            KM3_REQUIRE(report.targets_size() == 1);
            KM3_REQUIRE(report.capabilities().targets_size() == 1);
            const auto& target = report.targets(0);
            KM3_CHECK(target.validity() == protocol::VALIDITY_VALID);
            KM3_CHECK(report.capabilities().targets(0).available());
            KM3_CHECK(target.sample_mono_us() && target.received_mono_us() >= target.sample_mono_us() &&
                      target.received_mono_us() <= observed_at && target.max_age_ms() == 100 &&
                      observed_at - target.sample_mono_us() <= 100000 &&
                      observed_at - target.received_mono_us() <= 100000);
            ++fresh_reports;
        }
    }
    const auto reports = static_cast<unsigned>(std::count_if(f.replies.begin(), f.replies.end(),
        [](const auto& message) { return message.type() == protocol::STATUS_REPORT; }));
    KM3_CHECK(queries >= 8); // old 1Hz query cannot satisfy this observed progress
    KM3_CHECK(reports >= 2 && reports <= 3);
    KM3_CHECK(fresh_reports >= 2);
    std::printf("refresh-rate ipc_queries=%u network_status=%u cold=%u target_reports=%u observation_us=2200000\n",
                queries, reports, cold_reports, fresh_reports);
}

KM3_TEST(actual_core_late_refresh_state_preserves_new_boot_latch_and_durable_safety_event) {
    Fixture f;
    ipc::Request warm; std::string warm_route;
    KM3_REQUIRE(f.Receive(warm, warm_route, false));
    KM3_REQUIRE(f.WaitForState()); // actual completion and old boot observed over TCP
    ipc::Request late, current; std::string late_route, current_route;
    const auto query_by = MonotonicUs() + 2000000;
    bool have_late = false, have_current = false;
    while (!have_current && MonotonicUs() < query_by) {
        ipc::Request request; std::string route;
        if (f.server->Receive(request, route, 1) && request.query_state()) {
            if (!have_late) { late = request; late_route = route; have_late = true; }
            else { current = request; current_route = route; have_current = true; }
        }
        f.Poll(1);
    }
    KM3_REQUIRE(have_late && have_current);
    KM3_CHECK(late.request_id() != current.request_id());
    const std::string new_boot = "550e8400-e29b-41d4-a716-446655440001";
    // The first reply was retired by the time a different refresh began. Its
    // State is still authoritative: neither its new boot/latch nor its retained
    // safety event may be dropped just because the refresh token expired.
    KM3_REQUIRE(FeedbackState(f, late, late_route, MonotonicUs(), true, 1, new_boot));
    bool durable_ack = false, latched_network = false;
    const auto accepted_by = MonotonicUs() + 2000000;
    while ((!durable_ack || !latched_network) && MonotonicUs() < accepted_by) {
        ipc::Request request; std::string route;
        if (f.server->Receive(request, route, 1) && request.query_state()) {
            durable_ack |= request.acknowledged_safety_boot_id() == new_boot &&
                           request.acknowledged_safety_event_seq() == 1;
            KM3_REQUIRE(FeedbackState(f, request, route, MonotonicUs(), true, 1, new_boot));
        }
        f.Poll(1);
        for (const auto& message : f.replies) if (message.has_status()) {
            const auto& report = message.status();
            if (report.boot_id() != new_boot || report.mode() != "estop") continue;
            latched_network = report.estop_latched() && report.estop_state_known();
            for (const auto& cap : report.capabilities().targets()) KM3_CHECK(!cap.available());
        }
    }
    KM3_CHECK(durable_ack);
    KM3_CHECK(latched_network);
    std::ifstream journal(f.directory + "/core-safety-events.jsonl");
    KM3_REQUIRE(journal.is_open());
    std::string line;
    size_t journal_bytes = 0;
    bool matching_event = false;
    while (std::getline(journal, line)) {
        journal_bytes += line.size() + 1;
        const auto row = nlohmann::json::parse(line, nullptr, false);
        KM3_REQUIRE(!row.is_discarded() && row.is_object());
        KM3_REQUIRE(row.contains("boot_id") && row.at("boot_id").is_string());
        KM3_REQUIRE(row.contains("event") && row.at("event").is_string());
        const auto bytes = security::DecodeBase64(row.at("event").get<std::string>());
        KM3_REQUIRE(bytes.ok());
        ipc::StopOutcome event;
        KM3_REQUIRE(event.ParseFromArray(bytes.value().data(), static_cast<int>(bytes.value().size())));
        if (row.at("boot_id").get<std::string>() == new_boot &&
            event.runtime_id() == "lift.b1" && event.event_seq() == 1) {
            matching_event = true;
            KM3_CHECK_EQ(event.execution_state(), std::string("unknown"));
            KM3_CHECK_EQ(event.completion_basis(), std::string("unconfirmed"));
            KM3_CHECK_EQ(event.error_code(), std::string("ECOMMAND_TIMEOUT"));
        }
    }
    KM3_CHECK(matching_event);
    std::printf("refresh-late-state durable_ack=%d latched_network=%d journal_bytes=%zu\n",
                durable_ack ? 1 : 0, latched_network ? 1 : 0, journal_bytes);
}

KM3_TEST_MAIN()
