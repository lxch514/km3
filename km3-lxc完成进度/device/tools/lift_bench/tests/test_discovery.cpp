#include "discovery.hpp"
#include "km3/clock.hpp"
#include "transport_handoff_c.h"
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <thread>
#include <unistd.h>

using namespace km3;
using namespace km3::lift_bench;
namespace {
unsigned checks = 0;
#define CHECK(x)                                                                                   \
    do {                                                                                           \
        ++checks;                                                                                  \
        if (!(x)) {                                                                                \
            std::fprintf(stderr, "line %d: %s\n", __LINE__, #x);                                   \
            std::abort();                                                                          \
        }                                                                                          \
    } while (false)
struct Peer {
    std::mutex mutex;
    std::vector<CanFrame> sent;
    std::deque<CanFrame> replies;
    std::vector<unsigned> nodes, joints;
    bool abort = false, other = false, invalid_before_valid = false;
    bool echo = true, send_error = false, receive_error = false;
    bool echo_enabled = false, mismatch_echo = false;
    ErrorCode open_error = ErrorCode::Ok, close_error = ErrorCode::Ok;
    ErrorCode send_error_code = ErrorCode::EDeviceError;
    unsigned open_delay_ms = 0, send_delay_ms = 0, receive_delay_ms = 0;
    std::atomic<bool> send_entered{false};
    unsigned block_send_node = 0;
    bool block_fd_send = false;
    std::atomic<bool> blocked_send_entered{false}, release_send{false}, send_barrier_expired{false};
    std::atomic<bool> block_open{false};
    std::atomic<unsigned> opened{0}, closed{0};
};
CanFrame FdStatus(unsigned node, unsigned msgid = 0, bool enabled = false) {
    CanFrame f;
    f.id = node;
    f.fd = true;
    f.dlc = 12;
    f.data = {static_cast<std::uint8_t>(msgid),
              static_cast<std::uint8_t>(msgid >> 8),
              0x36,
              0x93,
              0xff,
              0x7f,
              0xff,
              0x7f,
              0x45,
              static_cast<std::uint8_t>(enabled),
              0x30,
              1};
    return f;
}
class WirePeer final : public ICanDevice {
public:
    WirePeer(std::shared_ptr<Peer> p, bool fd) : peer_(std::move(p)), fd_(fd) {}
    const std::string& LogicalName() const noexcept override { return name_; }
    CanBackend Backend() const noexcept override { return CanBackend::UsbCan; }
    CanCapabilities Capabilities() const override { return {fd_, 1000000, true, false}; }
    Status Open() noexcept override {
        ++peer_->opened;
        SleepUntilMonotonic(MonotonicUs() + peer_->open_delay_ms * 1000ULL);
        while (peer_->block_open.load()) SleepUntilMonotonic(MonotonicUs() + 1000);
        if (peer_->open_error != ErrorCode::Ok)
            return Status(peer_->open_error);
        open_ = true;
        return Status::Ok();
    }
    Status Close() noexcept override {
        ++peer_->closed;
        open_ = false;
        return Status(peer_->close_error);
    }
    bool IsOpen() const noexcept override { return open_; }
    DeviceStatus StatusOf() const override { return {}; }
    Status SetFilters(const std::vector<CanFilter>&) override { return Status::Ok(); }
    CanBusStats Stats() const override { return {}; }
    Status RecoverFromBusOff() override { return Status(ErrorCode::ECommandRejected); }
    Status Send(const CanFrame& f) noexcept override {
        peer_->send_entered = true;
        if ((fd_ && peer_->block_fd_send) ||
            (!fd_ && peer_->block_send_node && f.id == 0x600 + peer_->block_send_node)) {
            peer_->blocked_send_entered = true;
            const auto deadline = MonotonicUs() + 2000000;
            while (!peer_->release_send.load() && MonotonicUs() < deadline)
                SleepUntilMonotonic(MonotonicUs() + 1000);
            if (!peer_->release_send.load()) peer_->send_barrier_expired = true;
        }
        SleepUntilMonotonic(MonotonicUs() + peer_->send_delay_ms * 1000ULL);
        std::lock_guard<std::mutex> lock(peer_->mutex);
        peer_->sent.push_back(f);
        if (peer_->send_error)
            return Status(peer_->send_error_code);
        if (fd_) {
            // Independent simulated responders: the real scanner must select by
            // CAN-ID and MSGID, never by the order in which replies arrive.
            const auto msgid = unsigned(f.data[0]) + 256 * unsigned(f.data[1]);
            for (unsigned node : peer_->joints) {
                peer_->replies.push_back(FdStatus(node, 0));
                if (peer_->echo)
                    peer_->replies.push_back(FdStatus(node, msgid + (peer_->mismatch_echo ? 1 : 0),
                                                      peer_->echo_enabled));
            }
        } else {
            const unsigned node = f.id - 0x600;
            if (std::find(peer_->nodes.begin(), peer_->nodes.end(), node) == peer_->nodes.end())
                return Status::Ok();
            CanFrame reply;
            reply.id = 0x580 + node;
            reply.dlc = 8;
            reply.data = {0x43, 0, 0x10, 0, 0x92, 1, 2, 0};
            if (peer_->other)
                reply.data[4] = 0x93;
            if (peer_->abort)
                reply.data = {0x80, 0, 0x10, 0, 0, 0, 2, 6};
            if (peer_->invalid_before_valid) {
                auto bad = reply;
                bad.extended = true;
                peer_->replies.push_back(bad);
                bad = reply;
                bad.fd = true;
                peer_->replies.push_back(bad);
                bad = reply;
                bad.remote = true;
                peer_->replies.push_back(bad);
                bad = reply;
                bad.dlc = 7;
                peer_->replies.push_back(bad);
                bad = reply;
                ++bad.id;
                peer_->replies.push_back(bad);
                bad = reply;
                bad.data[0] = 0x4b;
                peer_->replies.push_back(bad);
                bad = reply;
                bad.data[1] = 1;
                peer_->replies.push_back(bad);
                bad = reply;
                bad.data[3] = 1;
                peer_->replies.push_back(bad);
            }
            peer_->replies.push_back(reply);
        }
        return Status::Ok();
    }
    Result<CanFrame> Receive(int) override {
        std::lock_guard<std::mutex> lock(peer_->mutex);
        if (peer_->receive_error)
            return Result<CanFrame>::Err(ErrorCode::EDeviceError);
        if (peer_->replies.empty())
            return Result<CanFrame>::Err(ErrorCode::ECommandTimeout);
        SleepUntilMonotonic(MonotonicUs() + peer_->receive_delay_ms * 1000ULL);
        const auto f = peer_->replies.front();
        peer_->replies.pop_front();
        return Result<CanFrame>::Ok(f);
    }

private:
    std::shared_ptr<Peer> peer_;
    bool fd_, open_ = false;
    std::string name_ = "independent-wire-peer";
};
std::string test_dir;
unsigned scenario = 0;
Km3LiftDiscoveryConfig Config() {
    Km3LiftDiscoveryConfig c{};
    c.size = sizeof(c);
    c.abi_version = KM3_LIFT_DISCOVERY_ABI;
    c.transport.size = sizeof(c.transport);
    c.transport.abi_version = KM3_LIFT_BENCH_ABI;
    c.transport.mock = 1;
    c.transport.device_type = 41;
    c.transport.channel_a = 1;
    c.transport.channel_b = 0;
    const auto dir = test_dir + "/" + std::to_string(++scenario);
    std::snprintf(c.transport.log_dir, sizeof(c.transport.log_dir), "%s", dir.c_str());
    c.node_timeout_ms = 1;
    c.passive_ms = 10;
    c.probe_ms = 20;
    return c;
}
std::unique_ptr<Discovery> Make(const Km3LiftDiscoveryConfig& c, const std::shared_ptr<Peer>& a,
                                const std::shared_ptr<Peer>& b, const std::string& key = {},
                                bool auto_fd = false) {
    SharedIsolatedChannels channels;
    channels.channels[0] = std::make_unique<WirePeer>(a, false);
    channels.channels[1] = std::make_unique<WirePeer>(b, true);
    return std::make_unique<Discovery>(c, std::move(channels),
                                       key.empty() ? c.transport.log_dir : key, auto_fd);
}
Km3LiftDiscoverySnapshot Snap(Discovery& d) {
    Km3LiftDiscoverySnapshot s{};
    s.size = sizeof(s);
    s.abi_version = KM3_LIFT_DISCOVERY_ABI;
    CHECK(d.Poll(&s) == 0);
    return s;
}
template <class F>
void Wait(F predicate, unsigned ms = 3000) {
    const auto deadline = MonotonicUs() + ms * 1000ULL;
    while (!predicate() && MonotonicUs() < deadline) SleepUntilMonotonic(MonotonicUs() + 1000);
    CHECK(predicate());
}
std::size_t Tx(const std::shared_ptr<Peer>& p) {
    std::lock_guard<std::mutex> lock(p->mutex);
    return p->sent.size();
}
void Passive(const std::shared_ptr<Peer>& b, unsigned node) {
    std::lock_guard<std::mutex> lock(b->mutex);
    b->replies.push_back(FdStatus(node));
}
void NoUnsafeA(const std::shared_ptr<Peer>& a) {
    std::lock_guard<std::mutex> lock(a->mutex);
    std::array<bool, 128> seen{};
    for (const auto& f : a->sent) {
        CHECK(f.id >= 0x601 && f.id <= 0x67f);
        CHECK(!seen[f.id - 0x600]);
        seen[f.id - 0x600] = true;
        CHECK(!f.fd && !f.extended && !f.remote && f.dlc == 8);
        CHECK(f.data[0] == 0x40 && f.data[1] == 0 && f.data[2] == 0x10 && f.data[3] == 0);
        CHECK(std::all_of(f.data.begin() + 4, f.data.end(), [](auto byte) { return byte == 0; }));
    }
}
void TestOneAndMany() {
    for (bool many : {false, true}) {
        auto c = Config();
        auto a = std::make_shared<Peer>();
        auto b = std::make_shared<Peer>();
        a->nodes = many ? std::vector<unsigned>{7, 1} : std::vector<unsigned>{1};
        Passive(b, 1);
        if (many) {
            Passive(b, 4);
            Passive(b, 4);
        }
        auto d = Make(c, a, b);
        Wait([&] { return Snap(*d).resources_closed; });
        const auto s = Snap(*d);
        CHECK(s.phase == KM3_LIFT_DISCOVERY_COMPLETE);
        CHECK(s.a_candidates == (many ? 2u : 1u) && s.b_candidates == (many ? 2u : 1u));
        CHECK(s.nodes[0].state == KM3_LIFT_DISCOVERY_PROFILE402);
        CHECK(s.nodes[0].device_type == 0x00020192);
        CHECK(s.joints[0].observed && s.joints[0].source == 1);
        CHECK(!s.joints[0].disable_confirmed && s.joints[0].msgid == 0);
        CHECK(s.joints[0].raw[11] == 1);
        CHECK(Tx(b) == 0 && Tx(a) == 127);
        CHECK(a->closed == 1 && b->closed == 1);
        NoUnsafeA(a);
    }
}
void TestStrictSdo() {
    auto c = Config();
    c.node_timeout_ms = 20;
    c.passive_ms = 30;
    auto a = std::make_shared<Peer>();
    auto b = std::make_shared<Peer>();
    a->nodes = {1};
    a->invalid_before_valid = true;
    Passive(b, 1);
    auto d = Make(c, a, b);
    Wait([&] { return Snap(*d).nodes[0].state == KM3_LIFT_DISCOVERY_PROFILE402; });
    CHECK(Snap(*d).rx_a == 9);
    const auto cancelled = d->Cancel();
    CHECK(cancelled == 0 || cancelled == 2002);
    Wait([&] { return Snap(*d).resources_closed; });
    CHECK(d->Cancel() == 0);
    CHECK(Snap(*d).a_candidates == 1 && Tx(b) == 0);
    for (bool abort : {false, true}) {
        c = Config();
        a = std::make_shared<Peer>();
        b = std::make_shared<Peer>();
        a->nodes = {1};
        a->abort = abort;
        a->other = !abort;
        Passive(b, 1);
        d = Make(c, a, b);
        Wait([&] { return Snap(*d).resources_closed; });
        const auto s = Snap(*d);
        CHECK(s.a_candidates == 0);
        CHECK(s.nodes[0].state ==
              (abort ? KM3_LIFT_DISCOVERY_SDO_ABORT : KM3_LIFT_DISCOVERY_OTHER_PROFILE));
        CHECK(s.nodes[0].abort_code == (abort ? 0x06020000u : 0));
        CHECK(s.nodes[1].state == KM3_LIFT_DISCOVERY_NO_RESPONSE);
    }
}
void TestEmptyAndQuarantine() {
    auto c = Config();
    auto a = std::make_shared<Peer>();
    auto b = std::make_shared<Peer>();
    const auto key = std::string(c.transport.log_dir) + ":quarantine";
    auto d = Make(c, a, b, key);
    Wait([&] { return Snap(*d).a_complete; });
    CHECK(Snap(*d).phase == KM3_LIFT_DISCOVERY_NEEDS_LOAD_SUPPORT_CONFIRMATION);
    CHECK(Snap(*d).a_candidates == 0 && Snap(*d).b_candidates == 0);
    CHECK(Tx(a) == 127 && Tx(b) == 0);
    for (unsigned count : {0u, 1u, 3u}) CHECK(d->ConfirmP65(count) == 2005);
    CHECK(Tx(b) == 0);
    CHECK(d->Close() == 2002);
    Wait([&] { return d->Close() == 0; });
    d.reset();
    c = Config();
    a = std::make_shared<Peer>();
    b = std::make_shared<Peer>();
    Passive(b, 1);
    a->nodes = {1};  // late availability MUST NOT clear the earlier timeout isolation
    d = Make(c, a, b, key);
    Wait([&] { return Snap(*d).resources_closed; });
    CHECK(Tx(a) == 0 && Snap(*d).a_candidates == 0);
    for (const auto& node : Snap(*d).nodes) CHECK(node.state == KM3_LIFT_DISCOVERY_QUARANTINED);
}
void TestProbe(bool echo, bool enabled = false) {
    auto c = Config();
    auto a = std::make_shared<Peer>();
    auto b = std::make_shared<Peer>();
    a->nodes = {1};
    b->joints = {1, 6};
    b->echo = echo;
    b->echo_enabled = enabled;
    auto d = Make(c, a, b);
    Wait([&] { return Snap(*d).phase == KM3_LIFT_DISCOVERY_NEEDS_LOAD_SUPPORT_CONFIRMATION; });
    CHECK(Tx(b) == 0);
    CHECK(d->ConfirmP65(0) == 2005 && d->ConfirmP65(1) == 2005);
    CHECK(Tx(b) == 0);
    CHECK(d->ConfirmP65(2) == 0);
    CHECK(d->ConfirmP65(2) == 2005);
    Wait([&] { return Snap(*d).resources_closed; });
    const auto s = Snap(*d);
    CHECK(s.probe_sent == 1 && s.tx_b == 1 && Tx(b) == 1 && s.probe_msgid != 0);
    CHECK(s.b_candidates == 2);
    CHECK(s.joints[0].source == (echo ? 2u : 1u));
    CHECK(s.joints[5].disable_confirmed == (echo && !enabled));
    CHECK(s.joints[0].disable_confirmed == (echo && !enabled));
    CanFrame f;
    {
        std::lock_guard<std::mutex> lock(b->mutex);
        f = b->sent[0];
    }
    CHECK(f.id == 0 && f.fd && f.bitrate_switch && !f.extended && !f.remote && f.dlc == 64);
    // Literal factory example, six complete 10-byte disable slots; tests compare
    // all 62 trailing bytes, including reserved zeros, independently of encoder.
    const char* expected = "fffffffffffffffffffdfffffffffffffffffffdfffffffffffffffffffd"
                           "fffffffffffffffffffdfffffffffffffffffffdfffffffffffffffffffd0000";
    CHECK(std::strlen(expected) == 124);
    for (unsigned i = 2; i < 64; ++i) {
        unsigned value = 0;
        CHECK(std::sscanf(expected + 2 * (i - 2), "%2x", &value) == 1);
        CHECK(f.data[i] == value);
    }
    NoUnsafeA(a);
}
void CheckAutoProbe(const std::shared_ptr<Peer>& b, std::uint32_t msgid) {
    std::lock_guard<std::mutex> lock(b->mutex);
    CHECK(b->sent.size() == 1);
    const auto& f = b->sent.front();
    CHECK(f.id == 0 && f.fd && f.bitrate_switch && !f.extended && !f.remote && f.dlc == 64);
    CHECK(msgid != 0 && f.data[0] + 256u * f.data[1] == msgid);
    for (unsigned slot = 0; slot < 6; ++slot) {
        for (unsigned byte = 0; byte < 9; ++byte) CHECK(f.data[2 + slot * 10 + byte] == 0xff);
        CHECK(f.data[11 + slot * 10] == 0xfd);
    }
    CHECK(f.data[62] == 0 && f.data[63] == 0);
}
void TestAutoProbe() {
    std::uint32_t previous_msgid = 0;
    // Silent, single, multiple, pre-existing status, wrong MSGID, enabled echo.
    for (unsigned mode = 0; mode < 6; ++mode) {
        auto c = Config();
        c.passive_ms = 2000;  // auto must not wait for this legacy window
        auto a = std::make_shared<Peer>();
        auto b = std::make_shared<Peer>();
        a->nodes = {1};
        if (mode)
            b->joints = mode == 2 ? std::vector<unsigned>{1, 4, 6} : std::vector<unsigned>{1};
        if (mode == 3)
            Passive(b, 1);
        b->mismatch_echo = mode == 4;
        b->echo_enabled = mode == 5;
        const auto began = MonotonicUs();
        auto d = Make(c, a, b, {}, true);
        CHECK(d->ConfirmP65(2) == 2005);
        Wait(
            [&] {
                const auto s = Snap(*d);
                CHECK(s.phase != KM3_LIFT_DISCOVERY_NEEDS_LOAD_SUPPORT_CONFIRMATION);
                return s.b_complete;
            },
            1000);
        CHECK(MonotonicUs() - began < 1000000);
        Wait([&] { return Snap(*d).resources_closed; });
        const auto s = Snap(*d);
        CHECK(s.phase == KM3_LIFT_DISCOVERY_COMPLETE && s.error == 0);
        CHECK(s.probe_sent == 1 && s.tx_b == 1 && s.tx_a == 127);
        CHECK(s.probe_msgid > previous_msgid);
        previous_msgid = s.probe_msgid;
        CHECK(s.b_candidates == (mode == 0 ? 0u : mode == 2 ? 3u : 1u));
        if (mode) {
            CHECK(s.joints[0].source == (mode == 4 ? 1u : 2u));
            CHECK(s.joints[0].disable_confirmed == (mode != 4 && mode != 5));
            if (mode == 4)
                CHECK(s.joints[0].msgid != s.probe_msgid);
        }
        CHECK(a->opened == 1 && b->opened == 1 && a->closed == 1 && b->closed == 1);
        CHECK(d->ConfirmP65(2) == 2005);
        CheckAutoProbe(b, s.probe_msgid);
        NoUnsafeA(a);
    }
}
void TestAutoCancellationAndFailures() {
    auto c = Config();
    auto a = std::make_shared<Peer>();
    auto b = std::make_shared<Peer>();
    b->block_open = true;
    auto d = Make(c, a, b, {}, true);
    Wait([&] { return b->opened.load() == 1; });
    CHECK(a->opened == 1 && Tx(a) == 0 && Tx(b) == 0);
    CHECK(d->Cancel() == 0);  // both Open calls started, FD not admitted
    b->block_open = false;
    Wait([&] { return Snap(*d).resources_closed; });
    CHECK(Snap(*d).phase == KM3_LIFT_DISCOVERY_CANCELLED);
    CHECK(Snap(*d).tx_b == 0 && Snap(*d).probe_sent == 0 && Tx(a) == 0 && Tx(b) == 0);
    CHECK(a->closed == 1 && b->closed == 1);

    c = Config();
    a = std::make_shared<Peer>();
    b = std::make_shared<Peer>();
    b->block_fd_send = true;
    b->joints = {1};
    d = Make(c, a, b, {}, true);
    Wait([&] { return b->send_entered.load(); });
    Wait([&] { return b->blocked_send_entered.load(); });
    CHECK(!b->send_barrier_expired.load());
    CHECK(a->opened == 1 && b->opened == 1 && Tx(a) == 0);
    CHECK(d->Cancel() == 2002);
    CHECK(Snap(*d).probe_sent == 1 && Snap(*d).tx_b == 1);
    b->release_send = true;
    Wait([&] { return Snap(*d).resources_closed; });
    CHECK(!b->send_barrier_expired.load());
    auto s = Snap(*d);
    CHECK(s.phase == KM3_LIFT_DISCOVERY_CANCELLED && s.tx_a == 0 && s.tx_b == 1);
    CHECK(s.b_candidates == 0 && !s.joints[0].disable_confirmed);
    CHECK(a->closed == 1 && b->closed == 1 && d->Cancel() == 0);
    CheckAutoProbe(b, s.probe_msgid);

    // Open A/B, FD Send, subsequent A Send, and B Receive failures all close
    // owned endpoints. FD is never retried, including its own failed Send.
    for (unsigned mode = 0; mode < 6; ++mode) {
        c = Config();
        a = std::make_shared<Peer>();
        b = std::make_shared<Peer>();
        if (mode == 0)
            a->open_error = ErrorCode::EDeviceError;
        if (mode == 1)
            b->open_error = ErrorCode::EDeviceError;
        if (mode == 2)
            b->send_error = true;
        if (mode == 3)
            a->send_error = true;
        if (mode == 4)
            b->receive_error = true;
        if (mode == 5) {
            b->send_error = true;
            b->send_error_code = ErrorCode::ECommandTimeout;
        }
        d = Make(c, a, b, {}, true);
        Wait([&] { return Snap(*d).resources_closed; });
        s = Snap(*d);
        CHECK(s.phase == KM3_LIFT_DISCOVERY_ERROR && s.error == (mode == 5 ? 2004 : 2003));
        CHECK(s.tx_b == (mode < 2 ? 0u : 1u) && Tx(b) == s.tx_b);
        CHECK(s.probe_sent == (mode < 2 ? 0u : 1u));
        CHECK(s.tx_a == (mode == 3 || mode == 4 ? 1u : 0u) && Tx(a) == s.tx_a);
        CHECK(s.b_candidates == 0 && !s.joints[0].disable_confirmed);
        CHECK(a->closed == 1 && b->closed == 1 && d->ConfirmP65(2) == 2005);
        if (s.tx_b)
            CheckAutoProbe(b, s.probe_msgid);
    }
}
void TestAutoAbi() {
    CHECK(km3_lift_discovery_create_auto_fd(nullptr) == nullptr);
    for (unsigned mode = 0; mode < 5; ++mode) {
        auto c = Config();
        c.mock_scenario = mode;
        // C ABI sessions use the process-global configured-target quarantine;
        // independent mock scenarios must not contaminate old caller tests.
        std::snprintf(c.transport.serial, sizeof(c.transport.serial), "AUTO-ABI-%u", mode);
        void* h = km3_lift_discovery_create_auto_fd(&c);
        CHECK(h);
        Km3LiftDiscoverySnapshot s{};
        s.size = sizeof(s);
        s.abi_version = KM3_LIFT_DISCOVERY_ABI;
        CHECK(km3_lift_discovery_confirm_p65(h, 2) == 2005);
        Wait([&] {
            CHECK(km3_lift_discovery_poll(h, &s) == 0);
            CHECK(s.phase != KM3_LIFT_DISCOVERY_NEEDS_LOAD_SUPPORT_CONFIRMATION);
            return s.resources_closed;
        });
        CHECK(s.phase == KM3_LIFT_DISCOVERY_COMPLETE && s.tx_b == 1 && s.probe_sent == 1);
        CHECK(s.b_candidates == (mode == 1 || mode == 3 ? 0u : mode == 2 ? 2u : 1u));
        CHECK(km3_lift_discovery_close(h) == 0);
        km3_lift_discovery_destroy(h);
    }
    // R/new session on the same target may send exactly one new FD with a new
    // MSGID. It does not clear the independent CANopen timeout quarantine.
    auto c = Config();
    std::strcpy(c.transport.serial, "AUTO-RESTART");
    c.mock_scenario = 1;
    std::uint32_t previous_msgid = 0;
    for (unsigned session = 0; session < 2; ++session) {
        void* h = km3_lift_discovery_create_auto_fd(&c);
        CHECK(h);
        Km3LiftDiscoverySnapshot s{};
        s.size = sizeof(s);
        s.abi_version = KM3_LIFT_DISCOVERY_ABI;
        Wait([&] {
            CHECK(km3_lift_discovery_poll(h, &s) == 0);
            return s.resources_closed;
        });
        CHECK(s.phase == KM3_LIFT_DISCOVERY_COMPLETE && s.tx_b == 1 && s.probe_sent == 1);
        CHECK(s.probe_msgid > previous_msgid && !s.joints[0].disable_confirmed);
        CHECK(s.tx_a == (session ? 0u : 127u));
        previous_msgid = s.probe_msgid;
        km3_lift_discovery_destroy(h);
    }
}
void TestCancelErrorAndUi() {
    auto c = Config();
    c.node_timeout_ms = 50;
    auto a = std::make_shared<Peer>();
    auto b = std::make_shared<Peer>();
    a->open_delay_ms = 200;
    auto start = MonotonicUs();
    auto d = Make(c, a, b);
    CHECK(MonotonicUs() - start < 50000);
    start = MonotonicUs();
    for (unsigned i = 0; i < 100; ++i) (void)Snap(*d);
    CHECK(MonotonicUs() - start < 50000);
    CHECK(d->Cancel() == 0);
    Wait([&] { return Snap(*d).resources_closed; });
    CHECK(Snap(*d).phase == KM3_LIFT_DISCOVERY_CANCELLED);
    CHECK(Tx(a) == 0 && Tx(b) == 0);
    CHECK(a->closed == 1 && b->closed == 1);
    for (bool receive_error : {false, true}) {
        c = Config();
        a = std::make_shared<Peer>();
        b = std::make_shared<Peer>();
        a->send_error = !receive_error;
        b->receive_error = receive_error;
        d = Make(c, a, b);
        Wait([&] { return Snap(*d).resources_closed; });
        const auto s = Snap(*d);
        CHECK(s.phase == KM3_LIFT_DISCOVERY_ERROR && s.error != 0);
        CHECK(s.nodes[0].state == KM3_LIFT_DISCOVERY_INTERRUPTED);
        CHECK(a->closed == 1 && b->closed == 1 && Tx(a) == 1 && Tx(b) == 0);
    }
}
void TestCancelPendingAndProbeFailure() {
    auto c = Config();
    c.node_timeout_ms = 50;
    auto a = std::make_shared<Peer>();
    auto b = std::make_shared<Peer>();
    Passive(b, 1);
    auto d = Make(c, a, b);
    Wait([&] { return Snap(*d).nodes[0].state == KM3_LIFT_DISCOVERY_PENDING && Tx(a) == 1; });
    const auto cancelled = d->Cancel();
    CHECK(cancelled == 0 || cancelled == 2002);
    Wait([&] { return Snap(*d).resources_closed; });
    CHECK(Tx(a) == 1 && Tx(b) == 0);
    CHECK(Snap(*d).nodes[0].state == KM3_LIFT_DISCOVERY_INTERRUPTED);
    c = Config();
    a = std::make_shared<Peer>();
    b = std::make_shared<Peer>();
    a->nodes = {1};
    b->send_error = true;
    d = Make(c, a, b);
    Wait([&] { return Snap(*d).phase == KM3_LIFT_DISCOVERY_NEEDS_LOAD_SUPPORT_CONFIRMATION; });
    CHECK(d->ConfirmP65(2) == 0);
    Wait([&] { return Snap(*d).resources_closed; });
    const auto s = Snap(*d);
    CHECK(s.phase == KM3_LIFT_DISCOVERY_ERROR && s.error != 0);
    CHECK(s.probe_sent == 1 && Tx(b) == 1 && s.b_candidates == 0);
    CHECK(d->ConfirmP65(2) == 2005 && Tx(b) == 1);
    CHECK(a->closed == 1 && b->closed == 1);
}
void TestCancellationDuringAdmittedTx() {
    auto c = Config();
    auto a = std::make_shared<Peer>();
    auto b = std::make_shared<Peer>();
    a->block_send_node = 1;
    auto d = Make(c, a, b);
    Wait([&] { return a->send_entered.load(); });
    Wait([&] { return a->blocked_send_entered.load(); });
    CHECK(!a->send_barrier_expired.load());
    const auto start = MonotonicUs();
    CHECK(d->Cancel() == 2002);  // cannot claim the admitted send was cancelled
    CHECK(MonotonicUs() - start < 50000);
    a->release_send = true;
    Wait([&] { return Snap(*d).resources_closed; });
    CHECK(!a->send_barrier_expired.load());
    CHECK(d->Cancel() == 0);
    const auto tx = Tx(a);
    SleepUntilMonotonic(MonotonicUs() + 10000);
    CHECK(tx == 1 && Tx(a) == tx && Tx(b) == 0);
    CHECK(Snap(*d).phase == KM3_LIFT_DISCOVERY_CANCELLED);
}
void TestCancelAfterTimeoutDuringNextNodeSend() {
    auto c = Config();
    auto a = std::make_shared<Peer>();
    auto b = std::make_shared<Peer>();
    a->nodes = {1};
    a->receive_delay_ms = 10;
    a->block_send_node = 2;
    const auto key = std::string(c.transport.log_dir) + ":barrier";
    auto d = Make(c, a, b, key);
    Wait([&] { return a->blocked_send_entered.load(); });
    CHECK(!a->send_barrier_expired.load());
    CHECK(Snap(*d).nodes[0].state == KM3_LIFT_DISCOVERY_NO_RESPONSE);
    CHECK(IsLiftTargetQuarantined(key, 1));
    CHECK(Tx(a) == 1);
    const auto start = MonotonicUs();
    CHECK(d->Cancel() == 2002);
    CHECK(MonotonicUs() - start < 50000);
    a->release_send = true;
    Wait([&] { return Snap(*d).resources_closed; });
    CHECK(!a->send_barrier_expired.load());
    CHECK(Snap(*d).phase == KM3_LIFT_DISCOVERY_CANCELLED);
    const auto tx = Tx(a);
    SleepUntilMonotonic(MonotonicUs() + 10000);
    CHECK(tx == 2 && Tx(a) == tx && Tx(b) == 0);
    NoUnsafeA(a);
}
void TestLateReplyAndPriority() {
    auto c = Config();
    auto a = std::make_shared<Peer>();
    auto b = std::make_shared<Peer>();
    a->nodes = {1};
    a->receive_delay_ms = 10;
    Passive(b, 1);
    const auto key = std::string(c.transport.log_dir) + ":late";
    auto d = Make(c, a, b, key);
    Wait([&] { return Snap(*d).nodes[0].state == KM3_LIFT_DISCOVERY_NO_RESPONSE; });
    CHECK(Snap(*d).a_candidates == 0 && IsLiftTargetQuarantined(key, 1));
    const auto cancelled = d->Cancel();
    CHECK(cancelled == 0 || cancelled == 2002);
    Wait([&] { return Snap(*d).resources_closed; });
    CHECK(d->Cancel() == 0);
    c = Config();
    c.preferred_node_a = 7;
    a = std::make_shared<Peer>();
    b = std::make_shared<Peer>();
    a->nodes = {7};
    Passive(b, 1);
    d = Make(c, a, b);
    Wait([&] { return Snap(*d).resources_closed; });
    CHECK(Snap(*d).nodes[6].state == KM3_LIFT_DISCOVERY_PROFILE402);
    {
        std::lock_guard<std::mutex> lock(a->mutex);
        CHECK(a->sent.front().id == 0x607);
    }
}
void TestDiscoveryToFormalSessionQuarantine() {
    const char* old = std::getenv("KM3_LIFT_FIXED_FD2_PORT");
    const bool had_old = old != nullptr;
    const std::string saved = old ? old : "";
    CHECK(::setenv("KM3_LIFT_FIXED_FD2_PORT", "5-999.1", 1) == 0);
    auto c = Config();
    c.mock_scenario = 1;
    std::strcpy(c.transport.serial, "FIRST-ALIAS");
    void* discovery = km3_lift_discovery_create(&c);
    CHECK(discovery);
    Km3LiftDiscoverySnapshot s{};
    s.size = sizeof(s);
    s.abi_version = 1;
    Wait([&] {
        CHECK(km3_lift_discovery_poll(discovery, &s) == 0);
        return s.a_complete;
    });
    CHECK(s.nodes[0].state == KM3_LIFT_DISCOVERY_NO_RESPONSE);
    CHECK(km3_lift_discovery_cancel(discovery) == 0);
    Wait([&] {
        CHECK(km3_lift_discovery_poll(discovery, &s) == 0);
        return s.resources_closed;
    });
    km3_lift_discovery_destroy(discovery);
    const auto key = LiftTargetKey(c.transport);
    CHECK(IsLiftTargetQuarantined(key, 1));
    auto formal = c.transport;
    formal.node_a = 1;
    formal.joint_b = 1;
    formal.mm_per_rev = 1;
    formal.min_mm = -10;
    formal.max_mm = 10;
    formal.min_deg = -10;
    formal.max_deg = 10;
    formal.kp = 3;
    formal.kd = 1;
    formal.max_speed_rad_s = 1;
    formal.torque_limit_nm = 5;
    std::strcpy(formal.serial, "DIFFERENT-ALIAS");
    CHECK(LiftTargetKey(formal) == key);
    CHECK(km3_lift_bench_create(&formal) == nullptr);  // rejects BEFORE any motor/session IO
    CHECK(km3_lift_bench_create(&formal) == nullptr);  // new handle cannot bypass isolation
    std::strcpy(c.transport.serial, "THIRD-ALIAS");
    c.mock_scenario = 0;
    discovery = km3_lift_discovery_create(&c);
    CHECK(discovery);
    Wait([&] {
        CHECK(km3_lift_discovery_poll(discovery, &s) == 0);
        return s.resources_closed;
    });
    CHECK(s.tx_a == 0 && s.nodes[0].state == KM3_LIFT_DISCOVERY_QUARANTINED);
    CHECK(s.a_candidates == 0);
    km3_lift_discovery_destroy(discovery);
    CHECK(had_old ? ::setenv("KM3_LIFT_FIXED_FD2_PORT", saved.c_str(), 1) == 0
                  : ::unsetenv("KM3_LIFT_FIXED_FD2_PORT") == 0);
}
void TestRealHelperBoundary(const char* executable) {
    auto c = Config();
    const auto raw_a = std::string(c.transport.log_dir) + "/A/raw-sdk.jsonl";
    const auto raw_b = std::string(c.transport.log_dir) + "/B/raw-sdk.jsonl";
    std::filesystem::create_directories(std::filesystem::path(raw_a).parent_path());
    std::filesystem::create_directories(std::filesystem::path(raw_b).parent_path());
    std::array<LysConfig, 2> configs;
    for (unsigned i = 0; i < 2; ++i) {
        configs[i].device_type = 41;
        configs[i].serial = "FAKE-CARD";
        configs[i].channel = i ? 0 : 1;
        configs[i].mode = i ? LysMode::Fd : LysMode::Classic;
    }
    // The real child process and parent timeout/reap path, only SDK callbacks
    // replaced by the pre-existing deterministic hang fake. No USB is opened.
    auto transport = MakeSharedIsolatedCan(configs, executable, "hang", {raw_a, raw_b});
    const auto failure = transport.failure;
    const auto start = MonotonicUs();
    Discovery discovery(c, std::move(transport), std::string(c.transport.log_dir) + ":helper");
    Wait([&] { return Snap(discovery).resources_closed; });
    CHECK(MonotonicUs() - start < 2000000);
    const auto s = Snap(discovery);
    CHECK(s.phase == KM3_LIFT_DISCOVERY_ERROR);
    CHECK(s.error == static_cast<int>(ErrorCode::ECommandTimeout));
    CHECK(failure->load() == s.error);
    CHECK(s.tx_a == 1 && s.tx_b == 0 && s.a_candidates == 0);
    CHECK(s.nodes[0].state == KM3_LIFT_DISCOVERY_INTERRUPTED);
    std::ifstream marker(raw_a + ".sdk-entered");
    std::string line;
    CHECK(static_cast<bool>(std::getline(marker, line)));
    const auto at = line.find("pid=");
    CHECK(at != std::string::npos);
    const auto pid = static_cast<pid_t>(std::stoi(line.substr(at + 4)));
    CHECK(::kill(pid, 0) == -1 && errno == ESRCH);
    std::ifstream log(raw_a);
    bool attempt = false, returned = false;
    while (std::getline(log, line)) {
        attempt = attempt || line.find("\"phase\":\"Attempt\"") != std::string::npos;
        returned = returned || line.find("\"phase\":\"Returned\"") != std::string::npos;
    }
    CHECK(attempt && !returned);  // UNKNOWN delivery, never a fabricated TX success
}
void TestHelperCloseBoundary(const char* executable) {
    for (const auto* mode : {"discovery-close-delay", "discovery-close-error",
                             "discovery-close-hang"}) {
        auto c = Config();
        c.node_timeout_ms = 10;
        const auto root = std::string(c.transport.log_dir);
        const auto raw_a = root + "/discovery/A/raw-sdk.jsonl";
        const auto raw_b = root + "/discovery/B/raw-sdk.jsonl";
        std::filesystem::create_directories(std::filesystem::path(raw_a).parent_path());
        std::filesystem::create_directories(std::filesystem::path(raw_b).parent_path());
        std::array<LysConfig, 2> configs;
        for (unsigned i = 0; i < 2; ++i) {
            configs[i].device_type = 41;
            configs[i].serial = "FAKE-CARD";
            configs[i].channel = i ? 0 : 1;
            configs[i].mode = i ? LysMode::Fd : LysMode::Classic;
        }
        auto transport = MakeSharedIsolatedCan(configs, executable, mode, {raw_a, raw_b});
        Discovery discovery(c, std::move(transport), root + ":close");
        Wait([&] { return Snap(discovery).a_complete; });
        CHECK(Snap(discovery).phase == KM3_LIFT_DISCOVERY_NEEDS_LOAD_SUPPORT_CONFIRMATION);
        CHECK(Snap(discovery).tx_b == 0);
        // Human confirmation is independent of both scan and close deadlines.
        SleepUntilMonotonic(MonotonicUs() + 100000);
        CHECK(discovery.ConfirmP65(2) == 0);
        if (std::strcmp(mode, "discovery-close-delay") == 0) {
            Wait([&] { return Snap(discovery).b_complete; });
            CHECK(!Snap(discovery).resources_closed);
            const auto polling = MonotonicUs();
            for (unsigned i = 0; i < 100; ++i)
                CHECK(!Snap(discovery).resources_closed);
            CHECK(MonotonicUs() - polling < 50000);
        }
        Wait([&] { return Snap(discovery).resources_closed; }, 4000);
        const auto s = Snap(discovery);
        std::ifstream raw(raw_a);
        const std::string content((std::istreambuf_iterator<char>(raw)), {});
        const bool timing = content.find("\"kind\":\"sdk_timing\"") != std::string::npos;
        std::fprintf(stderr, "%s: phase=%u error=%d candidates=%u/%u tx=%llu/%llu "
                             "closed=%u timing=%d root=%s\n", mode, s.phase, s.error,
                     s.a_candidates, s.b_candidates,
                     static_cast<unsigned long long>(s.tx_a),
                     static_cast<unsigned long long>(s.tx_b), s.resources_closed, timing,
                     root.c_str());
        CHECK(s.a_candidates == 1 && s.b_candidates == 1);
        CHECK(s.tx_a == 127 && s.tx_b == 1);
        CHECK(s.joints[2].source == 1 && s.joints[2].msgid == 0 &&
              !s.joints[2].disable_confirmed);
        if (std::strcmp(mode, "discovery-close-delay") == 0) {
            CHECK(s.phase == KM3_LIFT_DISCOVERY_COMPLETE && s.error == 0);
            CHECK(timing);
        } else {
            CHECK(s.phase == KM3_LIFT_DISCOVERY_ERROR && s.error != 0);
            CHECK(s.error == static_cast<int>(std::strcmp(mode, "discovery-close-hang") == 0
                                                 ? ErrorCode::ECommandTimeout
                                                 : ErrorCode::EDeviceError));
        }
        CHECK(discovery.ConfirmP65(2) == 2005 && discovery.Close() == 0);
        std::ifstream lifecycle(root + "/discovery/lifecycle.jsonl");
        const std::string events((std::istreambuf_iterator<char>(lifecycle)), {});
        CHECK(events.find("\"operation\":\"Close\",\"phase\":\"Returned\",\"axis\":1,\"error\":" +
                          std::to_string(s.error)) != std::string::npos);
        CHECK(events.find("\"operation\":\"ResourcesClosed\"") != std::string::npos);
        if (std::strcmp(mode, "discovery-close-hang") == 0) {
            std::ifstream marker(raw_a + ".sdk-entered");
            std::string line;
            CHECK(static_cast<bool>(std::getline(marker, line)));
            CHECK(line.find("LCAN_CloseDevice") != std::string::npos);
            const auto at = line.find("pid=");
            CHECK(at != std::string::npos);
            const auto pid = static_cast<pid_t>(std::stoi(line.substr(at + 4)));
            CHECK(::kill(pid, 0) == -1 && errno == ESRCH);
            CHECK(!timing);
        }
    }
}
void TestRuntimeBudgetsUnchanged(const char* executable) {
    for (const auto* mode : {"discovery-send-delay", "discovery-receive-delay"}) {
        auto c = Config();
        const auto root = std::string(c.transport.log_dir);
        const auto raw_a = root + "/discovery/A/raw-sdk.jsonl";
        const auto raw_b = root + "/discovery/B/raw-sdk.jsonl";
        std::filesystem::create_directories(std::filesystem::path(raw_a).parent_path());
        std::filesystem::create_directories(std::filesystem::path(raw_b).parent_path());
        std::array<LysConfig, 2> configs;
        for (unsigned i = 0; i < 2; ++i) {
            configs[i].device_type = 41;
            configs[i].serial = "FAKE-CARD";
            configs[i].channel = i ? 0 : 1;
            configs[i].mode = i ? LysMode::Fd : LysMode::Classic;
        }
        auto transport = MakeSharedIsolatedCan(configs, executable, mode, {raw_a, raw_b});
        const auto failure = transport.failure;
        const auto began = MonotonicUs();
        Discovery discovery(c, std::move(transport), root);
        Wait([&] { return Snap(discovery).resources_closed; });
        const auto s = Snap(discovery);
        CHECK(MonotonicUs() - began < 500000);
        CHECK(s.phase == KM3_LIFT_DISCOVERY_ERROR && s.error == 2004);
        CHECK(failure->load() == 2004 && s.tx_a == 1 && s.tx_b == 0);
        CHECK(IsLiftTargetQuarantined(root, 1));
        std::ifstream lifecycle(root + "/discovery/lifecycle.jsonl");
        const std::string events((std::istreambuf_iterator<char>(lifecycle)), {});
        CHECK(events.find(std::string("\"operation\":\"") +
                          (std::strcmp(mode, "discovery-send-delay") == 0 ? "Send" : "Receive") +
                          "\",\"phase\":\"Returned\",\"axis\":0,\"error\":2004") !=
              std::string::npos);
    }
}
void TestFirstErrorSurvivesCloseFailure() {
    auto c = Config();
    auto a = std::make_shared<Peer>();
    auto b = std::make_shared<Peer>();
    a->send_error = true;
    b->close_error = ErrorCode::ECommandTimeout;
    auto d = Make(c, a, b);
    Wait([&] { return Snap(*d).resources_closed; });
    CHECK(Snap(*d).phase == KM3_LIFT_DISCOVERY_ERROR);
    CHECK(Snap(*d).error == static_cast<int>(ErrorCode::EDeviceError));
    std::ifstream lifecycle(std::string(c.transport.log_dir) + "/discovery/lifecycle.jsonl");
    const std::string events((std::istreambuf_iterator<char>(lifecycle)), {});
    CHECK(events.find("\"operation\":\"Send\",\"phase\":\"Returned\",\"axis\":0,\"error\":2003") !=
          std::string::npos);
    CHECK(events.find("\"operation\":\"Close\",\"phase\":\"Returned\",\"axis\":1,\"error\":2004") !=
          std::string::npos);
    CHECK(events.find("\"operation\":\"ResourcesClosed\",\"phase\":\"Returned\",\"axis\":-1,\"error\":2003") !=
          std::string::npos);
}
void TestLifecycleLogFailureStopsAdmission() {
    auto c = Config();
    const auto log = std::filesystem::path(c.transport.log_dir) / "discovery/lifecycle.jsonl";
    std::filesystem::create_directories(log.parent_path());
    std::filesystem::create_symlink("/dev/full", log);
    auto a = std::make_shared<Peer>();
    auto b = std::make_shared<Peer>();
    auto d = Make(c, a, b);
    Wait([&] { return Snap(*d).resources_closed; });
    const auto s = Snap(*d);
    CHECK(s.phase == KM3_LIFT_DISCOVERY_ERROR && s.error == 1000);
    CHECK(a->opened == 0 && b->opened == 0);
    CHECK(a->closed == 1 && b->closed == 1);
    CHECK(Tx(a) == 0 && Tx(b) == 0);
}
void TestAbi() {
    CHECK(sizeof(Km3LiftConfig) == 1704 && sizeof(Km3LiftSnapshot) == 200);
    auto c = Config();
    CHECK(Discovery::Valid(&c));
    c.transport.node_a = c.transport.joint_b = 0;
    CHECK(Discovery::Valid(&c));
    c.preferred_node_a = 128;
    CHECK(km3_lift_discovery_create(&c) == nullptr);
    c.preferred_node_a = 0;
    c.node_timeout_ms = 51;
    CHECK(!Discovery::Valid(&c));
    c.node_timeout_ms = 1;
    c.mock_scenario = 2;
    void* h = km3_lift_discovery_create(&c);
    CHECK(h);
    Km3LiftDiscoverySnapshot s{};
    s.size = sizeof(s);
    s.abi_version = 1;
    CHECK(km3_lift_discovery_poll(nullptr, &s) == 1001);
    CHECK(km3_lift_discovery_confirm_p65(h, 2) == 2005);
    Wait([&] {
        CHECK(km3_lift_discovery_poll(h, &s) == 0);
        return s.resources_closed;
    });
    CHECK(s.a_candidates == 2 && s.b_candidates == 2);
    CHECK(km3_lift_discovery_close(h) == 0);
    km3_lift_discovery_destroy(h);
}
void TestRetainedTransport(const char* helper = nullptr) {
    auto c = Config();
    c.transport.kp = 500;
    c.transport.kd = .2;
    c.transport.max_speed_rad_s = 1;
    c.transport.torque_limit_nm = 2.1;
    auto a = std::make_shared<Peer>(), b = std::make_shared<Peer>();
    a->nodes = {1};
    b->joints = {4, 2, 1, 3};  // Deliberately unrelated to working-set order.
    SharedIsolatedChannels channels;
    channels.channels[0] = std::make_unique<WirePeer>(a, false);
    channels.channels[1] = std::make_unique<WirePeer>(b, true);
    const auto lifecycle_path = std::string(c.transport.log_dir) + "/raw-A.sdk-entered.lifecycle";
    const auto lifecycle = [&] {
        std::ifstream input(lifecycle_path);
        std::string line;
        unsigned opens = 0, closes = 0;
        while (std::getline(input, line)) {
            opens += line == "SDK.Open";
            closes += line == "SDK.Close";
        }
        return std::make_pair(opens, closes);
    };
    if (helper) {
        std::filesystem::create_directories(c.transport.log_dir);
        std::array<LysConfig, 2> configs;
        for (unsigned i = 0; i < 2; ++i) {
            configs[i].serial = "FAKE-CARD";
            configs[i].device_type = 41;
            configs[i].channel = i ? 0 : 1;
            configs[i].mode = i ? LysMode::Fd : LysMode::Classic;
        }
        channels = MakeSharedIsolatedCan(configs, helper, "discovery-handoff-four",
                                         {std::string(c.transport.log_dir) + "/raw-A",
                                          std::string(c.transport.log_dir) + "/raw-B"});
    }
    auto d =
        std::make_unique<Discovery>(c, std::move(channels), LiftTargetKey(c.transport), true, true);
    Wait([&] { return d->HandoffReady(); });
    CHECK(Snap(*d).resources_closed == 0);
    CHECK(helper ? lifecycle() == std::make_pair(1u, 0u) : a->opened == 1 && b->opened == 1);
    CHECK(a->closed == 0 && b->closed == 0);
    CHECK(d->Restart() == 0);
    Wait([&] { return d->HandoffReady(); });
    CHECK(helper ? lifecycle() == std::make_pair(1u, 0u) : a->opened == 1 && b->opened == 1);
    CHECK(a->closed == 0 && b->closed == 0);
    Km3LiftMultiConfig multi{};
    multi.size = sizeof(multi);
    multi.abi_version = KM3_LIFT_MULTI_ABI;
    multi.transport = c.transport;
    multi.powered_b_mask = 15;
    multi.b_count = 4;
    for (unsigned i = 0; i < 4; ++i) multi.b[i] = {i + 1, 0, 1., -30., 30.};
    auto mismatch = multi;
    mismatch.transport.channel_b = 1;
    CHECK(!km3_lift_multi_create_from_discovery_native_position(&mismatch, 30000, d.get()));
    CHECK(d->HandoffReady());
    CHECK(a->closed == 0 && b->closed == 0);
    auto* runtime = km3_lift_multi_create_from_discovery_native_position(&multi, 30000, d.get());
    CHECK(runtime);
    CHECK(!d->HandoffReady());
    CHECK(!km3_lift_multi_create_from_discovery_native_position(&multi, 30000, d.get()));
    d.reset();  // Must not destroy the transferred B owner.
    CHECK(b->closed == 0);
    CHECK(helper ? lifecycle() == std::make_pair(1u, 0u) : a->opened == 1 && b->opened == 1);
    CHECK(km3_lift_multi_acquire_p65_disabled(runtime, 1, 2) == 0);
    Wait([&] {
        for (unsigned id = 1; id <= 4; ++id) {
            Km3LiftMultiMemberSnapshot s{};
            s.size = sizeof(s);
            s.abi_version = KM3_LIFT_MULTI_ABI;
            CHECK(km3_lift_multi_member_snapshot(runtime, 1, id, &s) == 0);
            CHECK(s.id == id);
            if (!s.state.fresh || s.state.enabled || !s.diagnostics.disable_admitted)
                return false;
        }
        return true;
    });
    if (helper) {
        // Real request-only fake SDK: after D, reproduce the operator's pause
        // beyond the 100 ms feedback age before enabling just one member.
        SleepUntilMonotonic(MonotonicUs() + 300000);
        const auto member = [&](unsigned id) {
            Km3LiftMultiMemberSnapshot s{};
            s.size = sizeof(s);
            s.abi_version = KM3_LIFT_MULTI_ABI;
            CHECK(km3_lift_multi_member_snapshot(runtime, 1, id, &s) == 0);
            CHECK(s.id == id);
            return s;
        };
        CHECK(!member(1).state.fresh);
        CHECK(km3_lift_multi_request(runtime, 1, 1, KM3_LIFT_ENABLE_WITH_CAPTURE, 0, 1, 2) == 0);
        Wait([&] {
            const auto target = member(1);
            for (unsigned id = 2; id <= 4; ++id) {
                const auto other = member(id);
                // busy includes shared owner processing, not a non-target action.
                CHECK(!other.state.enabled && !other.motion.trajectory_active);
            }
            return target.state.enabled && target.state.fresh && !target.state.busy;
        });
        std::uint64_t sequence = 0;
        std::int32_t result = -1;
        CHECK(km3_lift_multi_action_result(runtime, 1, 1, KM3_LIFT_ENABLE_WITH_CAPTURE, &sequence,
                                           &result) == 0);
        CHECK(sequence && result == 0);
        CHECK(lifecycle() == std::make_pair(1u, 0u));
        CHECK(km3_lift_multi_request(runtime, 1, 1, KM3_LIFT_DISABLE, 0, 1, 2) == 0);
        Wait([&] {
            const auto target = member(1);
            return !target.state.enabled && target.diagnostics.disable_admitted &&
                   !target.state.busy;
        });
    }
    CHECK(km3_lift_multi_close(runtime) == 2002);
    Wait([&] { return km3_lift_multi_release_unknown(runtime, 2) == 0; });
    km3_lift_multi_destroy(runtime);
    CHECK(helper ? lifecycle() == std::make_pair(1u, 1u) : a->closed == 1 && b->closed == 1);
}
void TestRetainedCancel(bool inject_thread_failure = false) {
    auto c = Config();
    auto a = std::make_shared<Peer>(), b = std::make_shared<Peer>();
    b->joints = {1};
    SharedIsolatedChannels channels;
    channels.channels[0] = std::make_unique<WirePeer>(a, false);
    channels.channels[1] = std::make_unique<WirePeer>(b, true);
    std::atomic<bool> fail_thread{false};
    auto hooks = std::make_shared<Discovery::TestHooks>();
    hooks->before_thread_start = [&] {
        if (fail_thread.exchange(false))
            throw std::system_error(
                std::make_error_code(std::errc::resource_unavailable_try_again));
    };
    Discovery d(c, std::move(channels), LiftTargetKey(c.transport), true, true, hooks);
    Wait([&] { return d.HandoffReady(); });
    if (inject_thread_failure) {
        fail_thread = true;
        CHECK(d.Restart() == 1000);
        CHECK(d.HandoffReady());
        CHECK(!Snap(d).resources_closed);
        fail_thread = true;
        CHECK(d.Close() == 1000);
        CHECK(Snap(d).error == 1000);
        CHECK(!Snap(d).resources_closed);
        CHECK(a->closed == 0 && b->closed == 0);
    }
    CHECK(d.Cancel() == 2002);
    CHECK(!d.HandoffReady());
    Wait([&] { return Snap(d).resources_closed; });
    CHECK(d.Restart() == 2005);
    CHECK(a->opened == 1 && b->opened == 1);
    CHECK(a->closed == 1 && b->closed == 1);
    if (inject_thread_failure)
        CHECK(Snap(d).error == 1000);  // A later successful close does not erase failure.
}
void TestRetainedSingle(const char* helper) {
    auto c = Config();
    auto& t = c.transport;
    std::strcpy(t.serial, "HANDOFF-SINGLE");
    t.node_a = 1;
    t.joint_b = 3;
    t.mm_per_rev = 1;
    t.min_mm = t.min_deg = -30;
    t.max_mm = t.max_deg = 30;
    t.kp = 500;
    t.kd = .2;
    t.max_speed_rad_s = 1;
    t.torque_limit_nm = 2.1;
    const auto root = std::string(t.log_dir);
    std::filesystem::create_directories(root);
    std::array<LysConfig, 2> configs;
    for (unsigned i = 0; i < 2; ++i) {
        configs[i].serial = "FAKE-CARD";
        configs[i].device_type = 41;
        configs[i].channel = i ? 0 : 1;
        configs[i].mode = i ? LysMode::Fd : LysMode::Classic;
    }
    auto transport = MakeSharedIsolatedCan(configs, helper, "discovery-handoff-single",
                                           {root + "/raw-A", root + "/raw-B"});
    auto d = std::make_unique<Discovery>(c, std::move(transport), LiftTargetKey(t), true, true);
    Wait([&] { return d->HandoffReady(); });
    CHECK(Snap(*d).b_candidates == 1);
    auto* runtime = km3_lift_bench_create_from_discovery_native_position(&t, 30000, d.get());
    CHECK(runtime);
    CHECK(!d->HandoffReady());
    d.reset();
    CHECK(km3_lift_bench_request(runtime, 1, 3, 0, 1, 2) == 0);
    Wait([&] {
        Km3LiftDiagnostics state{};
        state.size = sizeof(state);
        state.abi_version = KM3_LIFT_DIAGNOSTICS_ABI;
        CHECK(km3_lift_bench_diagnostics(runtime, 1, &state) == 0);
        return state.disable_admitted;
    });
    (void)km3_lift_bench_close(runtime);
    Wait([&] { return km3_lift_bench_release_unknown(runtime, 2) == 0; });
    km3_lift_bench_destroy(runtime);
    std::ifstream input(root + "/raw-A.sdk-entered.lifecycle");
    std::string line;
    unsigned opens = 0, closes = 0;
    while (std::getline(input, line)) {
        opens += line == "SDK.Open";
        closes += line == "SDK.Close";
    }
    CHECK(opens == 1 && closes == 1);
}
void TestRetainedDestructor() {
    auto c = Config();
    auto a = std::make_shared<Peer>(), b = std::make_shared<Peer>();
    b->joints = {1};
    SharedIsolatedChannels channels;
    channels.channels[0] = std::make_unique<WirePeer>(a, false);
    channels.channels[1] = std::make_unique<WirePeer>(b, true);
    {
        Discovery d(c, std::move(channels), LiftTargetKey(c.transport), true, true);
        Wait([&] { return d.HandoffReady(); });
        CHECK(a->closed == 0 && b->closed == 0);
    }
    CHECK(a->opened == 1 && b->opened == 1);
    CHECK(a->closed == 1 && b->closed == 1);
}
}  // namespace
int main(int argc, char** argv) {
    CHECK(argc == 2 || argc == 3);
    char pattern[] = "/tmp/km3-discovery-test-XXXXXX";
    const auto dir = ::mkdtemp(pattern);
    CHECK(dir);
    test_dir = dir;
    if (const auto* evidence = std::getenv("KM3_LIFT_DISCOVERY_TEST_EVIDENCE")) {
        std::filesystem::remove(test_dir);  // unused mkdtemp only
        test_dir = evidence;
        std::filesystem::create_directories(test_dir);
    }
    if (argc == 3) {
        if (std::strcmp(argv[2], "handoff-only") == 0) {
            TestRetainedTransport();
            TestRetainedTransport(argv[1]);
            TestRetainedCancel();
            TestRetainedCancel(true);
            TestRetainedSingle(argv[1]);
            TestRetainedDestructor();
            std::printf("discovery handoff: %u checks, 0 failures\n", checks);
            return 0;
        }
        CHECK(std::strcmp(argv[2], "close-boundary") == 0);
        TestHelperCloseBoundary(argv[1]);
        TestRuntimeBudgetsUnchanged(argv[1]);
        std::printf("discovery close boundary: %u checks, 0 failures\n", checks);
        return 0;
    }
    TestOneAndMany();
    TestStrictSdo();
    TestEmptyAndQuarantine();
    TestProbe(true);
    TestProbe(false);
    TestProbe(true, true);
    TestAutoProbe();
    TestAutoCancellationAndFailures();
    TestAutoAbi();
    TestCancelErrorAndUi();
    TestCancelPendingAndProbeFailure();
    TestCancellationDuringAdmittedTx();
    TestCancelAfterTimeoutDuringNextNodeSend();
    TestLateReplyAndPriority();
    TestDiscoveryToFormalSessionQuarantine();
    TestRealHelperBoundary(argv[1]);
    TestHelperCloseBoundary(argv[1]);
    TestRuntimeBudgetsUnchanged(argv[1]);
    TestFirstErrorSurvivesCloseFailure();
    TestLifecycleLogFailureStopsAdmission();
    TestAbi();
    TestRetainedTransport();
    TestRetainedTransport(argv[1]);
    TestRetainedCancel();
    TestRetainedCancel(true);
    TestRetainedSingle(argv[1]);
    TestRetainedDestructor();
    if (!std::getenv("KM3_LIFT_DISCOVERY_TEST_EVIDENCE"))
        std::filesystem::remove_all(test_dir);
    std::printf("discovery: %u checks, 0 failures\n", checks);
}
