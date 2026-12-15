#include "km3/clock.hpp"
#include "km3/core/runtime.hpp"
#include "km3/core/safety_journal.hpp"
#include "km3/middleware/ipc.hpp"
#include "test_harness.hpp"
#include <atomic>
#include <chrono>
#include <filesystem>
#include <netinet/in.h>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
using namespace km3;
namespace {
struct Directory {
    std::string path;
    Directory() {
        char value[] = "/tmp/km3-core-shutdown-XXXXXX";
        path = ::mkdtemp(value);
    }
    ~Directory() { std::filesystem::remove_all(path); }
};
struct CoreThread {
    std::atomic<bool> running{true};
    int result = -1;
    std::thread thread;
    explicit CoreThread(const DeviceConfig& cfg)
        : thread([this, cfg] { result = core::RunCoreWithTrustedKeys(cfg, running, {}); }) {}
    void Stop() {
        running.store(false);
        if (thread.joinable())
            thread.join();
    }
    ~CoreThread() { Stop(); }
};
std::uint16_t FreePort() {
    int socket = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (socket < 0 || ::bind(socket, reinterpret_cast<sockaddr*>(&address), sizeof(address)))
        return 0;
    socklen_t size = sizeof(address);
    ::getsockname(socket, reinterpret_cast<sockaddr*>(&address), &size);
    ::close(socket);
    return ntohs(address.sin_port);
}
}  // namespace
KM3_TEST(durable_safety_receipt_after_a_query_is_acknowledged_inside_200ms_without_query_loop) {
    Directory directory;
    DeviceConfig cfg;
    cfg.schema_version = 2;
    cfg.device_id = "km3-ipc-test-1";
    cfg.listen_address = "127.0.0.1";
        cfg.direct_allowed_peers = {"127.0.0.1"};
    cfg.listen_port = FreePort();
    cfg.iface_g30 = "lo";
    cfg.iface_uplink = "fixture-unused";
    cfg.server_url = "";
    cfg.storage.data_root = directory.path;
    cfg.storage.recording_root = directory.path + "/recordings";
    cfg.authorized_users_file = directory.path + "/trust";
    cfg.device_key_file = directory.path + "/device-key";
    cfg.replay_state_file = directory.path + "/replay";
    cfg.ipc.command_endpoint = "ipc://" + directory.path + "/command";
    cfg.ipc.state_endpoint = "ipc://" + directory.path + "/state";
    cfg.ipc.video_endpoint = "ipc://" + directory.path + "/video";
    KM3_REQUIRE(ValidateRuntimeConfig(cfg).ok());
    KM3_REQUIRE(core::AtomicFileStore::Initialize(cfg.replay_state_file).ok());
    middleware::RtIpcServer server(cfg.ipc.command_endpoint, cfg.ipc.state_endpoint);
    CoreThread core(cfg);
    const std::string boot = "550e8400-e29b-41d4-a716-446655440000";
    std::uint64_t sequence = 0;
    auto state = [&](bool event) {
        ipc::State value;
        auto* message = value.mutable_message();
        message->set_type(protocol::STATUS_REPORT);
        auto* report = message->mutable_status();
        report->set_device_id(cfg.device_id);
        report->set_boot_id(boot);
        report->set_schema_version(2);
        report->set_sample_seq(++sequence);
        const auto now = MonotonicUs();
        report->set_sample_mono_us(now);
        report->set_received_mono_us(now);
        report->set_clock_domain("device_monotonic");
        report->set_validity(protocol::VALIDITY_VALID);
        report->set_mode("stopped");
        if (event) {
            value.set_safety_event_seq(1);
            auto* stopped = value.add_safety_events();
            stopped->set_instance_id(1);
            stopped->set_runtime_id("fixture.mock");
            stopped->set_execution_state("confirmed");
            stopped->set_completion_basis("write_ack");
            stopped->set_error_code("EOK");
            stopped->set_event_seq(1);
        }
        return value;
    };
    auto receive = [&](ipc::Request& request, std::string& route, std::uint64_t deadline) {
        while (MonotonicUs() < deadline)
            if (server.Receive(request, route, 5))
                return true;
        return false;
    };
    ipc::Request query;
    std::string route;
    KM3_REQUIRE(receive(query, route, MonotonicUs() + 3000000));
    KM3_CHECK(query.query_state());
    ipc::Reply reply;
    reply.set_request_id(query.request_id());
    *reply.mutable_state() = state(false);
    *reply.mutable_message() = reply.state().message();
    KM3_REQUIRE(server.SendReply(route, reply).ok());
    // Obtain the query which has just acknowledged this boot, then make the
    // shutdown event available immediately after that query was sent.
    KM3_REQUIRE(receive(query, route, MonotonicUs() + 2000000));
    KM3_CHECK_EQ(query.acknowledged_safety_boot_id(), boot);
    KM3_CHECK_EQ(query.acknowledged_safety_event_seq(), std::uint64_t{0});
    const auto event_state = state(true);
    reply.set_request_id(query.request_id());
    *reply.mutable_state() = event_state;
    *reply.mutable_message() = event_state.message();
    const auto start = MonotonicUs();
    KM3_REQUIRE(server.SendReply(route, reply).ok());
    bool acknowledged = false;
    while (MonotonicUs() - start < 200000) {
        if (server.Receive(query, route, 5) && query.acknowledged_safety_boot_id() == boot &&
            query.acknowledged_safety_event_seq() == 1) {
            acknowledged = true;
            break;
        }
    }
    std::printf(
        "durable safety ACK after fresh query: received=%d elapsed_us=%llu budget_us=200000\n",
        acknowledged ? 1 : 0, static_cast<unsigned long long>(MonotonicUs() - start));
    KM3_CHECK(acknowledged);
    core::SafetyJournal reopened(directory.path + "/core-safety-events.jsonl");
    KM3_REQUIRE(reopened.Open().ok());
    KM3_CHECK_EQ(reopened.Acknowledged(boot), std::uint64_t{1});
    // Repeated identical PUB state is not a new durable receipt. It must not
    // produce an unbounded query/reply feedback loop.
    if (acknowledged) {
        reply.set_request_id(query.request_id());
        KM3_REQUIRE(server.SendReply(route, reply).ok());
    }
    unsigned repeated_queries = 0;
    const auto duplicate_until = MonotonicUs() + 80000;
    while (MonotonicUs() < duplicate_until) {
        server.Publish(event_state);
        if (server.Receive(query, route, 5))
            ++repeated_queries;
    }
    KM3_CHECK_EQ(repeated_queries, 0U);
    core.Stop();
    KM3_CHECK_EQ(core.result, 0);
}
KM3_TEST_MAIN()
