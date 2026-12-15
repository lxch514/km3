#pragma once
#include "lift_p3g_test_protocol.hpp"
#include "km3/core/runtime.hpp"
#include "km3/middleware/ipc.hpp"
#include "km3/lift/host_extensions.hpp"
#include "test_harness.hpp"
#include <array>
#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <vector>
namespace km3::lift::p3g {
extern thread_local bool binding_guard;
extern std::atomic<std::uint64_t> forbidden_calls, guarded_calls;
struct Guard {
    unsigned method; std::uint64_t start;
    explicit Guard(unsigned);
    ~Guard();
};
struct ModuleEvent {
    std::uint64_t at = 0, tid = 0;
    unsigned slot = 0;
    bool send = false, enter = false, has_frame = false;
    int error = 0, saved_errno = 0;
    CanFrame frame{};
    // Old enter/return interpretation is preserved; phase2 is P65-only exit.
    std::uint64_t call_id = 0, module_identity = 0;
    IpcGeneration generation{};
    unsigned phase = 0;
};
// Only the matching owner thread mutates its non-atomic wrapper sequence.
// Main arms bounded atomics; fixture retains this storage through owner join.
struct P65Probe {
    std::atomic<bool> abort{false}, park_rx{false}, release_rx{false}, pair_rx{false};
    std::atomic<bool> rx_parked{false}, timed_out{false};
    std::atomic<unsigned> post_send_ordinal{0}, sends{0}, pair_success{0};
    std::atomic<bool> pair_delay_done{false};
    std::atomic<std::uint64_t> park_at{0}, release_at{0}, pair_r1{0}, pair_e2{0}, pair_r2{0};
    std::uint64_t wrapper_sequence = 0;
};
void InstallP65Probe(unsigned, P65Probe*); // before owner start / after join only
struct P65HookState {
    std::atomic<unsigned> common{0}, physical{0};
    std::atomic<unsigned> arm_common{0}, arm_physical{0};
    std::atomic<bool> released{false}, abort{false}, timed_out{false};
    std::atomic<std::uint64_t> common_at{0}, physical_at{0}, hit_at{0}, release_at{0};
    std::atomic<std::uint64_t> accesses{0}, postjoin_accesses{0};
    std::atomic<bool> retired{false};
    unsigned module_index = 0, physical_channel = 0;
};
struct P65HookCopy {
    unsigned common = 0, physical = 0, module_index = 0, physical_channel = 0;
    std::uint64_t common_at = 0, physical_at = 0, hit_at = 0, release_at = 0, accesses = 0;
    bool timed_out = false;
};
// Test-only single boundary producer; protobuf serialization stays outside Guard.
struct ReplyCopy {
    std::uint64_t at = 0, tid = 0;
    std::uint32_t bytes = 0, route_bytes = 0;
    int error = 0, saved_errno = 0;
    std::array<char, 8192> data{};
    std::array<char, 256> route{};
};
bool TakeReply(ReplyCopy&);
std::uint64_t ReplyHits();
std::uint64_t ReplyOverflow();
void RetireReplyProducer();
// Actual CommandProcessor::Admit input/return and its first clock pair after
// successful ParseTimestampUs(input.ts). Fixed copies never retain product pointers.
struct AdmissionClockCopy {
    std::array<char, 64> command_id{}, timestamp{};
    std::uint64_t call = 0, tid = 0, parsed_us = 0, wall_us = 0, mono_us = 0;
    std::uint64_t deadline_us = 0;
    std::uintptr_t admit_caller = 0, parse_caller = 0, wall_caller = 0, mono_caller = 0;
    std::uint32_t timeout_ms = 0, id_bytes = 0, timestamp_bytes = 0;
    unsigned parse_matches = 0, pair_wall_hits = 0, pair_mono_hits = 0, phase = 0;
    bool input_fits = false, ambiguous = false, accepted = false, dispatch = false;
};
bool TakeAdmissionClock(AdmissionClockCopy&);
std::uint64_t AdmissionClockHits();
std::uint64_t AdmissionClockOverflow();
// Called only after Core (including its persistence worker) joined and final drain.
void RetireAdmissionClockProducers();
struct ReplyObservation {
    std::uint64_t at = 0, tid = 0;
    int error = 0, saved_errno = 0;
    std::string route;
    ipc::Reply reply;
};
struct NetworkHeader { bool framed = false; std::uint16_t sequence = 0; };
bool TakeModule(unsigned, ModuleEvent&);
std::uint64_t ModuleOverflow();
void AllocationPositive();
// Only after previous owners/manager/helper joined and final drain. Keeps cumulative errors.
void RetireModuleProducers();
void ProbeSummary(const std::string&);
struct Observation {
    enum Kind { Submit, Stop, Snapshot, Result } kind{};
    std::uint64_t at = 0, exit_at = 0;
    unsigned instance = 0;
    int error = 0;
    driver::CommandTicket ticket = 0;
    driver::DriverCommand command{};
    driver::StopRequest stop{};
    driver::DriverSnapshot snapshot{};
    driver::ResultEvent result{};
    CommandDetail detail{};
    // Copied at the actual RequestStop boundary; observes, never changes, revocation.
    std::uint64_t boundary_epoch_before = 0, boundary_epoch_after = 0;
    bool mailbox_epoch_observed = false;
};
// Fixed copies only: main owns the request queue, the existing boundary owns
// the descriptor and the sole child-control producer. No product callback/pointer.
enum class SubmitReleaseKind : unsigned {
    MainArm, BoundaryArm, GateEntered, SubmitReturned, ReleaseEnqueued,
    ChildRelease, ReleaseAck, ChildExpired, Cancel, CleanupEnqueued, Error, Retired,
    StopReturned
};
enum class SubmitReleaseTrigger : unsigned { Submit, Stop };
struct SubmitReleaseCopy {
    SubmitReleaseKind kind{};
    SubmitReleaseTrigger trigger{};
    std::uint64_t at = 0, tid = 0, main_at = 0, armed_at = 0;
    std::uint64_t arm_sequence = 0, release_sequence = 0;
    std::uint64_t submit_entry = 0, submit_return = 0, enqueue_at = 0;
    unsigned instance = 0, error = 0;
    int submit_error = 0;
    std::uint32_t script_id = 0;
    driver::CommandTicket ticket = 0;
    driver::DriverCommand command{};
    driver::StopRequest stop{};
    std::uint64_t stop_entry = 0, stop_return = 0;
    std::uint64_t boundary_epoch_before = 0, boundary_epoch_after = 0;
    unsigned api_source = 0;
    int stop_error = 0;
    bool mailbox_epoch_observed = false;
    IpcGeneration stop_generation{};
    IpcGeneration generation{};
    ScriptEvent gate{}, child{};
    bool outside_guard = false, cleanup = false;
};
static_assert(std::is_trivially_copyable<SubmitReleaseCopy>::value);
struct ApiSample {
    std::uint64_t entry = 0, exit = 0, tid = 0, fault_epoch = 0;
    unsigned method = 0, instance = 0, source = 0;
    int error = 0;
    bool ready = false;
    driver::CommandTicket ticket = 0;
    IpcGeneration generation{};
};
enum class SdkControlKind : unsigned { Arm, ProbeRejected, ProbeStop, Reopen, Presence, RetireOld, StartNext, ProbeOld };
struct SdkControl { SdkControlKind kind{}; std::uint64_t sequence = 0; };
struct SdkBoundaryCopy {
    std::uint64_t at = 0, tid = 0, sequence = 0, ticks = 0;
    unsigned generation_index = 0;
    bool retired = false, ready[3]{};
    EndpointReadiness endpoints[3]{};
    IpcGeneration generation[3]{};
    int local_open[3]{};
};
struct P65Options {
    bool enabled = false, four_p65 = false, cold_rx = false;
    bool install_hooks = false, physical_hook = false;
    unsigned hook_ordinal = 0;
    P65Scenario scenario = P65Scenario::Pass;
};
struct Options {
    bool core = true, action = true, cold = false;
    bool four_pmmp = false, observe_sdk = false, stop_policy_approved = true;
    NodeConfig nodes[4]{};
    P65Options p65{};
    SdkFault sdk_fault = SdkFault::None;
    bool follow_position = true, check_initial_probe = false;
    int direction = 1;
    std::uint32_t calibration_first = 12000, max_age_b = 100;
    double speed = 2, acceleration = 3, deceleration = 4;
    double kp = 3, kd = 0.3, torque = 2, feedforward = 0;
};
// Main thread sees only copied observations and sockets; actual Binding/Host/Runtime
// are private to the boundary thread. All waits share one absolute case deadline.
class Fixture {
public:
    Fixture(std::string name, std::string helper, std::string evidence, Options = {});
    ~Fixture();
    Fixture(const Fixture&) = delete;
    bool Wait(const std::function<bool()>&, std::uint64_t duration_us = 2000000);
    void Poll(unsigned milliseconds = 1);
    // Test-only main-thread signal consumer, bounded by an absolute case deadline.
    bool WaitSignals(const std::function<bool()>&, std::uint64_t deadline_us);
    bool Ready(unsigned instance) const;
    bool NetworkReady(const std::string& target) const;
    protocol::Message Signed(unsigned instance, std::string goal, std::uint32_t timeout = 3000,
                             std::string id = {}, std::string type = "lift.set_position");
    void Send(protocol::Message);
    protocol::Message Resign(protocol::Message, bool unknown_key = false);
    std::string IpcId() const;
    bool StopIpc();
    bool StopTargetIpc(unsigned instance);
    const driver::DriverSnapshot& Latest(unsigned) const;
    bool SendIpc(unsigned instance, std::string goal);
    // Absolute signal-only admission window; ordinary two-argument callers keep bulk Drain.
    bool SendIpc(unsigned instance, std::string goal, std::uint64_t signal_deadline_us);
    std::vector<protocol::Message> For(const std::string& id) const;
    const protocol::CommandResult* Terminal(const std::string& id) const;
    const protocol::CommandAck* Ack(const std::string& id) const;
    bool CheckDurable(const std::string& id);
    void Close();
    bool Script(const FaultRule&);
    bool ReleaseReply(std::uint32_t script_id);
    // Reserves adjacent original Arm/Release sequences before starting the gate.
    // Release is sent by the same boundary producer only after real Submit succeeds.
    bool ScriptReleaseOnSubmit(const FaultRule&, const driver::DriverCommand& expected);
    // Same single boundary producer and native deadline, triggered only after
    // the real targeted RequestStop returns and advances its mailbox epoch.
    bool ScriptReleaseOnStop(const FaultRule&, driver::InstanceId, driver::StopReason);
    bool SubmitReleaseDone(std::uint32_t script_id) const;
    void CancelSubmitRelease(std::uint32_t script_id) noexcept;
    const std::vector<SubmitReleaseCopy>& SubmitReleaseCopies() const;
    const std::vector<ScriptEvent>& ScriptEvents() const;
    void SilenceB();
    std::uint64_t P65ControlEnqueue(P65ControlKind);
    bool P65ControlAcked(std::uint64_t) const;
    bool P65ControlSync(P65ControlKind);
    const std::vector<P65Event>& P65Events() const;
    P65HookCopy P65Hook(unsigned physical = 0) const;
    void ReleaseP65Barriers();
    void ParkP65Rx();
    bool P65RxParked() const;
    void ReleaseP65Rx();
    void ArmP65Pair();
    std::array<std::uint64_t,3> P65PairTimes() const;
    void ArmP65PostSend(unsigned ordinal);
    bool CloseP65Endpoint();
    bool RetireP65Generation();
    bool StartP65Generation();
    bool SdkControlSync(SdkControlKind);
    bool SdkRebuild();
    const std::vector<SdkEvent>& SdkEvents() const;
    const std::vector<ApiSample>& ApiSamples() const;
    const std::vector<SdkBoundaryCopy>& BoundaryCopies() const;
    const SdkBoundaryCopy& BoundaryLatest() const;
    const std::string& Directory() const;
    const std::string& Output() const;
    DeviceConfig Config() const;
    const std::vector<Observation>& Observations() const;
    const std::vector<pipeline_test::Event>& Child() const;
    const std::vector<ModuleEvent>& Modules() const;
    const ipc::State& State() const;
    const std::vector<protocol::Message>& Network() const;
    std::uint64_t Submitted(unsigned instance) const;
    void Gate(const std::string& id, const std::string& phase, bool post);
    bool Gated(bool post) const;
    void Release(bool post);
    std::string Disk() const;
    std::string GateInput() const;
    const std::vector<NetworkHeader>& Headers() const;
    const std::vector<ReplyObservation>& Replies() const;
    const std::vector<AdmissionClockCopy>& AdmissionClocks() const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
void SetCaseDeadline(std::uint64_t);
void RunPositive(const std::string& id, const std::string& helper, const std::string& evidence);
int Main(int argc, char** argv, bool core);
int SdkMain(int argc, char** argv);
void RunP65MappingChecks(const std::string& helper, const std::string& evidence, unsigned group);
int P65Main(int argc, char** argv);
}
