#pragma once
// Same-build test POD only; legacy protocol and production ABI are unchanged.
#include "lift_pipeline_test_protocol.hpp"
#include "km3/hal/lys_can_device.hpp"
#include <cstring>
#include <cstddef>
#include <type_traits>
namespace km3::lift::p3g {
constexpr std::uint64_t kMagic = 0x5033474131464958ULL;
struct NodeConfig {
    std::uint32_t calibration[4] = {12000, 2, 3, 5};
    std::uint32_t statusword = 0x40, position = 0, history = 0, error_register = 0;
};
struct PlantConfig {
    std::uint8_t powered_mask = 1;
    bool follow_position = true;
    std::uint32_t calibration[4] = {12000, 2, 3, 5};
    bool four_pmmp = false, observe_sdk = false;
    NodeConfig nodes[4]{};
};
enum class SdoPhase : std::uint32_t {
    Observation, PreActionObservation, EnableAnchor, EnablePoll, ReviewPoll1,
    MoveToGoal, MoveToRisingEdge, FinalFallingEdge, ExplicitQuickStop
};
enum class ReplyEffect : std::uint32_t { Pass, Drop, Late, Gate, WarningOverlay };
struct FaultRule {
    std::uint32_t script_id = 0, node = 1, index = 0x608f, sub = 1;
    bool upload = true, gate_epoch = false;
    SdoPhase phase = SdoPhase::PreActionObservation;
    std::uint32_t occurrence = 1, value_mask = 0, value = 0;
    std::int32_t prior_bit4 = -1;
    ReplyEffect effect = ReplyEffect::Pass;
    std::uint32_t delay_us = 0, update_index = 0, update_sub = 0, update_value = 0;
};
enum class ScriptControlKind : std::uint32_t { Arm, Release };
struct ScriptControl {
    std::uint32_t version = 1, bytes = sizeof(ScriptControl);
    std::uint64_t sequence = 0;
    ScriptControlKind kind{};
    FaultRule rule{};
};
enum class ScriptEventKind : std::uint32_t {
    Ack, Arm, EpochStart, Generated, Complete, GateEntered, Match, Due, Release,
    Delivered, Expired, Updated
};
struct ScriptEvent {
    std::uint64_t at = 0, tid = 0, sequence = 0, epoch = 0, tx_at = 0, due = 0;
    ScriptEventKind kind{};
    SdoPhase phase{};
    std::uint32_t script_id = 0, node = 0, mask = 0, hits = 0;
    std::uint32_t statusword = 0, history = 0, error_register = 0;
    std::uint64_t staged = 0, consumed = 0;
    // Actual post-request child bank values, including ACK-suppressed downloads.
    std::uint32_t controlword = 0, position = 0, target = 0;
    Packet packet{};
    CanFrame request{}, reply{}, waiting{};
};
template<class T, std::size_t N> struct alignas(64) PodRing {
    alignas(8) std::uint64_t head = 0, tail = 0, overflow = 0, invalid = 0, producer_tid = 0;
    T records[N]{};
    bool Push(const T& value) noexcept {
        const auto tid = static_cast<std::uint64_t>(::syscall(SYS_gettid));
        const auto producer = pipeline_test::Load(producer_tid);
        if (producer && producer != tid) { pipeline_test::Store(invalid, 1); return false; }
        if (!producer) pipeline_test::Store(producer_tid, tid);
        const auto h = pipeline_test::Load(head);
        if (h - pipeline_test::Load(tail) >= N) { pipeline_test::Store(overflow, 1); return false; }
        records[h % N] = value; pipeline_test::Store(head, h + 1); return true;
    }
    bool Pop(T& value) noexcept {
        const auto t = pipeline_test::Load(tail);
        if (t == pipeline_test::Load(head)) return false;
        value = records[t % N]; pipeline_test::Store(tail, t + 1); return true;
    }
};
// Immutable selector published before spawn. Only the boundary writes control
// epochs; only RunHelper's dispatch thread produces SDK/HAL records.
enum class SdkFault : std::uint32_t { None, OpenHang, TxHangAfterAnchor, RxHangAfterAnchor, DisconnectAfterAnchor };
struct SdkFaultSpec {
    SdkFault kind = SdkFault::None;
    std::uint32_t physical = 1, node = 1, index = 0x607a, sub = 0, occurrence = 1;
    char initial_serial[64] = "TEST-ONLY-ID";
};
enum class SdkCall : std::uint32_t { Open, Close, BoardInfo, Init, Start, Stop, Transmit, TransmitFd, Receive, ReceiveFd, Hal };
enum class SdkPhase : std::uint32_t { Enter, Return, FaultHit, Trace };
struct SdkEvent {
    std::uint64_t at = 0, pid = 0, tid = 0, call_id = 0, ordinal = 0;
    SdkCall call{}; SdkPhase phase{};
    std::uint32_t physical = 99, slot = 99, type = 0, device_index = 0, count = 0;
    std::int32_t wait = 0, saved_errno = 0;
    std::int64_t result = 0;
    Packet packet{};
    CanFrame frame{};
    LysTraceRecord trace{};
    char serial[64]{};
};
constexpr std::uint64_t kSdkCapacity = 32768;
struct alignas(64) SdkRing {
    alignas(8) std::uint64_t head = 0, tail = 0, overflow = 0, invalid = 0, producer_tid = 0;
    SdkEvent events[kSdkCapacity]{};
};
struct Shared {
    std::uint64_t magic = kMagic, bytes = sizeof(Shared);
    std::uint32_t version = 3, reserved = 0;
    PlantConfig config{}; // Immutable before spawn; no shared C++ container or mutex.
    SdkFaultSpec fault{};
    alignas(8) std::uint64_t published = 0, arm_epoch = 0, presence_epoch = 0;
    std::uint64_t arm_ack = 0, fault_hits = 0, fault_enter_us = 0;
    PodRing<ScriptControl, 64> controls{};
    PodRing<ScriptEvent, 32768> scripts{};
    SdkRing sdk{};
    pipeline_test::Shared legacy{};
};
static_assert(std::is_trivially_copyable<Shared>::value);
static_assert(std::is_trivially_copyable<SdkEvent>::value);
static_assert(std::is_trivially_copyable<ScriptControl>::value);
static_assert(std::is_trivially_copyable<ScriptEvent>::value);
inline bool Valid(const Shared& s) noexcept {
    const auto n = ::strnlen(s.fault.initial_serial, sizeof(s.fault.initial_serial));
    return s.magic == kMagic && s.bytes == sizeof(s) && s.version == 3 &&
        pipeline_test::Load(s.published) == 1 && n > 0 && n <= 19 &&
        unsigned(s.fault.kind) <= unsigned(SdkFault::DisconnectAfterAnchor) &&
        s.fault.physical == 1 && s.fault.node == 1 && s.fault.index == 0x607a &&
        s.fault.sub == 0 && s.fault.occurrence == 1 && __atomic_is_lock_free(8, &s.arm_epoch);
}
inline bool LogSdk(Shared& s, const SdkEvent& e) noexcept {
    auto& r=s.sdk; const auto tid=static_cast<std::uint64_t>(::syscall(SYS_gettid));
    const auto producer=pipeline_test::Load(r.producer_tid);
    if (producer && producer!=tid) { pipeline_test::Store(r.invalid,1); return false; }
    if (!producer) pipeline_test::Store(r.producer_tid,tid);
    const auto head=pipeline_test::Load(r.head);
    if (head-pipeline_test::Load(r.tail)>=kSdkCapacity) { pipeline_test::Store(r.overflow,1); return false; }
    r.events[head%kSdkCapacity]=e; pipeline_test::Store(r.head,head+1); return true;
}

// Separate prefix extension: Shared/version3 and its B0 selector domain stay exact.
enum class P65Scenario : std::uint32_t { Pass, DropTarget, OldMid, LateTarget, CarryLoss, AggregateFail };
struct P65Config {
    std::uint32_t version = 1, bytes = sizeof(P65Config), module_index = 0;
    P65Scenario scenario = P65Scenario::Pass;
    std::uint32_t selected_joint = 1, physical = 0, slot = 1, occurrence = 1;
    std::uint32_t delay_us = 35000;
    std::uint8_t powered_mask = 1;
    bool cold_rx = false, four_p65 = false;
};
enum class P65ControlKind : std::uint32_t { Silence, Resume, PulsePair };
struct P65Control {
    std::uint32_t version = 1, bytes = sizeof(P65Control);
    std::uint64_t sequence = 0;
    P65ControlKind kind = P65ControlKind::Resume;
};
enum class P65EventKind : std::uint32_t { ControlAck, Tx, Generated, Withheld, Due, Delivered, OldDelivered, FailedAggregate, Physical };
struct P65Event {
    std::uint64_t at = 0, pid = 0, tid = 0, call_id = 0, sequence = 0, tx_at = 0, due = 0, occurrence = 0;
    std::uint32_t module_index = 0, physical = 0, slot = 1, joint = 0, mid = 0, old_mid = 0;
    P65EventKind kind{};
    std::int64_t sdk_result = 0;
    int saved_errno = 0;
    Packet packet{};
    CanFrame tx{}, rx{};
};
struct P65PhysicalState {
    bool enabled[4]{};
    std::uint8_t position[4][2]{};
};
constexpr std::uint64_t kP65Magic = 0x5033475036354558ULL;
struct alignas(64) P65Shared {
    Shared base{};
    std::uint64_t magic = kP65Magic, bytes = sizeof(P65Shared);
    std::uint32_t version = 1, reserved = 0;
    P65Config config{};
    PodRing<P65Control, 64> controls{};
    PodRing<P65Event, 32768> events{};
    P65PhysicalState physical{};
    bool import_physical = false;
    std::uint64_t physical_epoch = 0;
};
static_assert(std::is_trivially_copyable_v<P65Shared>);
static_assert(std::is_standard_layout_v<P65Shared> && offsetof(P65Shared, base) == 0);
inline bool Valid(const P65Shared& s) noexcept {
    const auto& c = s.config;
    return Valid(s.base) && s.magic == kP65Magic && s.bytes == sizeof(s) && s.version == 1 &&
        c.version == 1 && c.bytes == sizeof(c) && c.module_index <= 1 &&
        unsigned(c.scenario) <= unsigned(P65Scenario::AggregateFail) &&
        c.physical == 0 && c.slot == 1 && c.selected_joint >= 1 && c.selected_joint <= 4 &&
        c.occurrence == 1 && c.delay_us == 35000 &&
        (c.powered_mask == 1 || c.powered_mask == 15) &&
        c.four_p65 == (c.powered_mask == 15) &&
        (c.scenario != P65Scenario::AggregateFail || c.four_p65) &&
        s.base.config.powered_mask == c.powered_mask && !s.base.config.four_pmmp &&
        s.base.fault.kind == SdkFault::None;
}
}
