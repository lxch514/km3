#include "lift_p3g_fixture.hpp"
#include "binding.hpp"
#include "km3/clock.hpp"
#include "km3/core/protocol_adapter.hpp"
#include "km3/frame.hpp"
#include "km3/lift/runtime.hpp"
#include "km3/middleware/runtime_pipeline.hpp"
#include "km3/spsc_ring.hpp"
#include <algorithm>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <mutex>
#include <map>
#include <cmath>
#include <nlohmann/json.hpp>
#include <openssl/ec.h>
#include <openssl/evp.h>
#include <openssl/x509.h>
#include <arpa/inet.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <thread>
using namespace km3;
using namespace km3::lift;
using namespace km3::middleware;
namespace pt = km3::lift::pipeline_test;
namespace km3::lift::p3g {
namespace {
using Json = nlohmann::json;
std::uint64_t case_deadline = 0;
unsigned serial = 0;
driver::BootId Boot() { driver::BootId b{}; b.bytes[0] = 36; b.bytes[15] = 1; return b; }
void Require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
std::string ReadFile(const std::string& path) {
    std::ifstream f(path); return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}
// This thread-safe wrapper always delegates to the production atomic file store.
// Gates affect the persistence worker only; the actual boundary never enters it.
class GateStore final : public core::StateStore {
    core::AtomicFileStore actual_;
    std::string output_;
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    std::string id_, phase_, selected_input_;
    bool post_ = false, pre_entered_ = false, post_entered_ = false;
    bool pre_release_ = false, post_release_ = false, shutdown_ = false;
    unsigned sequence_ = 0;
public:
    GateStore(std::string path, std::string output) : actual_(std::move(path)), output_(std::move(output)) {}
    Result<std::string> Load() override { return actual_.Load(); }
    Status Save(const std::string& state) override {
        bool selected = false, post = false;
        const auto parsed = Json::parse(state);
        const auto entered = MonotonicUs();
        unsigned sequence;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            sequence = ++sequence_;
            selected = !id_.empty() && parsed.at("commands").contains(id_) &&
                parsed.at("commands").at(id_).at("phase") == phase_ && !pre_entered_;
            if (selected) {
                selected_input_ = state; pre_entered_ = true; post = post_; cv_.notify_all();
                cv_.wait_until(lock, std::chrono::steady_clock::now() + std::chrono::seconds(3), [&] { return pre_release_ || shutdown_; });
            }
        }
        if (selected) std::ofstream(output_ + "/gate-input-" + std::to_string(sequence) + ".json") << state;
        const auto result = actual_.Save(state);
        const auto delegated = MonotonicUs();
        std::ofstream(output_ + "/store-" + std::to_string(sequence) + ".json") << state;
        std::ofstream(output_ + "/store.tsv", std::ios::app)
            << sequence << '\t' << entered << '\t' << delegated << '\t' << int(result.code()) << '\t' << selected << '\n';
        if (selected && post) {
            std::unique_lock<std::mutex> lock(mutex_); post_entered_ = true; cv_.notify_all();
            cv_.wait_until(lock, std::chrono::steady_clock::now() + std::chrono::seconds(3), [&] { return post_release_ || shutdown_; });
        }
        return result;
    }
    void Arm(std::string id, std::string phase, bool post) {
        std::lock_guard<std::mutex> lock(mutex_); id_ = std::move(id); phase_ = std::move(phase); post_ = post;
        pre_entered_ = post_entered_ = pre_release_ = post_release_ = false;
    }
    std::string Input() const { std::lock_guard<std::mutex> lock(mutex_); return selected_input_; }
    bool Entered(bool post) const { std::lock_guard<std::mutex> lock(mutex_); return post ? post_entered_ : pre_entered_; }
    void Release(bool post) { std::lock_guard<std::mutex> lock(mutex_); (post ? post_release_ : pre_release_) = true; cv_.notify_all(); }
    void Shutdown() { std::lock_guard<std::mutex> lock(mutex_); shutdown_ = true; cv_.notify_all(); }
};
struct StateCopy { std::uint32_t bytes = 0; std::array<char, 32768> data{}; };
struct BoundaryScriptControl {
    enum Kind { Script, ArmSubmitRelease, CancelSubmitRelease } kind{};
    ScriptControl script{};
    SubmitReleaseCopy descriptor{};
};
enum class P65MaintenanceKind { CloseEndpoint, Retire, Start };
struct P65Maintenance { P65MaintenanceKind kind{}; std::uint64_t sequence = 0; };
void P65HookWait(P65HookState& state, bool physical) noexcept {
    ++state.accesses;
    if (state.retired.load()) ++state.postjoin_accesses;
    auto& count = physical ? state.physical : state.common;
    const auto ordinal = ++count;
    const auto at = MonotonicUs();
    if (physical) state.physical_at = at; else state.common_at = at;
    const auto arm = physical ? state.arm_physical.load() : state.arm_common.load();
    if (!arm || arm != ordinal) return;
    state.hit_at = at;
    const auto until = at + 300000;
    while (!state.released.load() && !state.abort.load() && MonotonicUs() < until)
        std::this_thread::yield();
    if (!state.released.load() && !state.abort.load()) state.timed_out = true;
}
struct Context {
    bool sdk = false, observe_sdk = false, p65 = false;
    SpscRing<P65Control,64> p65_controls;
    SpscRing<P65Maintenance,16> p65_maintenance;
    SpscRing<P65Event,32768> p65_events;
    std::atomic<std::uint64_t> p65_maintenance_ack{0};
    std::atomic<bool> p65_retired{false};
    std::array<ICanDevice*,6> p65_endpoints{};
    std::array<Binding*,6> p65_proxies{};
    Shared* active_shared = nullptr;
    unsigned api_source = 0;
    SpscRing<ApiSample,32768> api;
    SpscRing<SdkEvent,32768> sdk_events;
    SpscRing<SdkBoundaryCopy,16384> boundary_copies;
    SpscRing<SdkControl,64> controls;
    SpscRing<BoundaryScriptControl,64> script_controls;
    SpscRing<SubmitReleaseCopy,64> submit_release_copies;
    // These fields are touched exclusively on the existing boundary thread.
    Shared* script_shared = nullptr;
    SubmitReleaseCopy submit_release{};
    driver::DriverCommand expected_submit{};
    driver::StopRequest expected_stop{};
    std::uint64_t boundary_tid = 0, child_control_sequence = 0;
    bool submit_release_active = false, release_enqueued = false;
    bool gate_seen = false, gate_finished = false, cancel_requested = false;
    void CopySubmitRelease(SubmitReleaseKind kind, const ScriptEvent* child = nullptr) {
        auto copy = submit_release; copy.kind = kind; copy.at = MonotonicUs();
        copy.tid = static_cast<std::uint64_t>(::syscall(SYS_gettid));
        if (child) copy.child = *child;
        if (!submit_release_copies.Push(copy)) ++drops;
    }
    void SubmitReleaseError(unsigned error) {
        submit_release.error = error; ++drops; CopySubmitRelease(SubmitReleaseKind::Error);
    }
    bool PushChildControl(const ScriptControl& control) {
        if (!script_shared || static_cast<std::uint64_t>(::syscall(SYS_gettid)) != boundary_tid ||
            control.sequence != child_control_sequence + 1) {
            SubmitReleaseError(1); return false;
        }
        if (!script_shared->controls.Push(control)) { SubmitReleaseError(2); return false; }
        child_control_sequence = control.sequence; return true;
    }
    void EnqueueSubmitRelease(bool cleanup) {
        if (!submit_release_active || release_enqueued || !gate_seen || gate_finished) return;
        // Retire the one-shot before publishing: no second trigger, including on
        // cancellation or close. Queue failure is a recorded real failure, no retry.
        release_enqueued = true; submit_release.cleanup = cleanup;
        ScriptControl release{}; release.kind = ScriptControlKind::Release;
        release.sequence = submit_release.release_sequence;
        release.rule.script_id = submit_release.script_id;
        submit_release.enqueue_at = MonotonicUs();
        if (!PushChildControl(release)) return;
        CopySubmitRelease(cleanup ? SubmitReleaseKind::CleanupEnqueued : SubmitReleaseKind::ReleaseEnqueued);
    }
    void ProcessScriptControls() {
        BoundaryScriptControl control{};
        while (script_controls.Pop(control)) {
            if (control.kind == BoundaryScriptControl::Script) {
                if (submit_release_active) { SubmitReleaseError(3); continue; }
                Require(PushChildControl(control.script), "child control ring");
            } else if (control.kind == BoundaryScriptControl::ArmSubmitRelease) {
                if (submit_release_active) { SubmitReleaseError(4); continue; }
                submit_release = control.descriptor; expected_submit = control.descriptor.command;
                expected_stop = control.descriptor.stop;
                submit_release_active = true;
                release_enqueued = gate_seen = gate_finished = cancel_requested = false;
                submit_release.armed_at = MonotonicUs();
                CopySubmitRelease(SubmitReleaseKind::BoundaryArm);
                Require(PushChildControl(control.script), "child one-shot Arm ring");
            } else if (submit_release_active && control.descriptor.script_id == submit_release.script_id) {
                cancel_requested = true; CopySubmitRelease(SubmitReleaseKind::Cancel);
                EnqueueSubmitRelease(true);
            }
        }
    }
    void ObserveScript(const ScriptEvent& script) {
        if (!submit_release_active || script.script_id != submit_release.script_id) return;
        if (script.kind == ScriptEventKind::GateEntered) {
            if (gate_seen || script.node != submit_release.instance || !script.tx_at ||
                script.request.id != 0x600 + submit_release.instance ||
                !script.packet.generation.module || !script.packet.generation.helper) {
                SubmitReleaseError(5); return;
            }
            gate_seen = true; submit_release.gate = script;
            submit_release.generation = script.packet.generation;
            CopySubmitRelease(SubmitReleaseKind::GateEntered, &script);
            if (cancel_requested) EnqueueSubmitRelease(true);
        } else if (script.kind == ScriptEventKind::Release) {
            gate_finished = true; CopySubmitRelease(SubmitReleaseKind::ChildRelease, &script);
        } else if (script.kind == ScriptEventKind::Expired) {
            gate_finished = true; CopySubmitRelease(SubmitReleaseKind::ChildExpired, &script);
        } else if (script.kind == ScriptEventKind::Ack &&
                   script.sequence == submit_release.release_sequence) {
            CopySubmitRelease(SubmitReleaseKind::ReleaseAck, &script);
            submit_release_active = false;
        }
    }
    void AfterSubmit(const Observation& observed, const IpcGeneration& generation) {
        if (!submit_release_active || release_enqueued ||
            submit_release.trigger != SubmitReleaseTrigger::Submit ||
            observed.instance != submit_release.instance) return;
        const auto expected = expected_submit;
        submit_release.command = observed.command;
        submit_release.ticket = observed.ticket; submit_release.submit_error = observed.error;
        submit_release.submit_entry = observed.at; submit_release.submit_return = observed.exit_at;
        submit_release.outside_guard = !binding_guard;
        CopySubmitRelease(SubmitReleaseKind::SubmitReturned);
        const auto& a = expected.payload; const auto& b = observed.command.payload;
        const bool exact = observed.command.instance_id == expected.instance_id &&
            observed.command.operation == expected.operation && a.kind == b.kind &&
            a.value == b.value && a.direction == b.direction && a.enabled == b.enabled && a.channel == b.channel;
        if (!exact || !submit_release.outside_guard ||
            static_cast<std::uint64_t>(::syscall(SYS_gettid)) != boundary_tid ||
            !gate_seen || gate_finished || !(generation == submit_release.generation)) {
            SubmitReleaseError(6); return;
        }
        // This decoration never changes the actual result or manufactures a ticket.
        // The real child Release/Expired timestamps, not main observation time,
        // decide whether the unchanged TX+20000us deadline was met.
        if (observed.error || !observed.ticket) return;
        if (observed.exit_at >= submit_release.gate.tx_at + 20000) {
            SubmitReleaseError(7); return;
        }
        EnqueueSubmitRelease(false);
    }
    void AfterStop(const Observation& observed, const IpcGeneration& generation) {
        if (!submit_release_active || release_enqueued ||
            submit_release.trigger != SubmitReleaseTrigger::Stop ||
            observed.instance != submit_release.instance) return;
        const auto expected = expected_stop;
        submit_release.stop = observed.stop;
        submit_release.ticket = observed.ticket; submit_release.stop_error = observed.error;
        submit_release.stop_entry = observed.at; submit_release.stop_return = observed.exit_at;
        submit_release.stop_generation = generation;
        submit_release.mailbox_epoch_observed = observed.mailbox_epoch_observed;
        submit_release.boundary_epoch_before = observed.boundary_epoch_before;
        submit_release.boundary_epoch_after = observed.boundary_epoch_after;
        submit_release.api_source = api_source;
        submit_release.outside_guard = !binding_guard;
        CopySubmitRelease(SubmitReleaseKind::StopReturned);
        if (observed.stop.instance_id != expected.instance_id || observed.stop.reason != expected.reason ||
            observed.stop.deadline_mono_us <= observed.exit_at || api_source != 0 ||
            !submit_release.outside_guard ||
            static_cast<std::uint64_t>(::syscall(SYS_gettid)) != boundary_tid ||
            !gate_seen || gate_finished || !(generation == submit_release.generation) ||
            !observed.mailbox_epoch_observed ||
            observed.boundary_epoch_after <= observed.boundary_epoch_before) {
            SubmitReleaseError(10); return;
        }
        // Observe the real result only. This callback runs after Guard destruction,
        // uses the existing boundary producer, and never calls a product API.
        if (observed.error || !observed.ticket) return;
        if (observed.exit_at >= submit_release.gate.tx_at + 20000) {
            SubmitReleaseError(11); return;
        }
        EnqueueSubmitRelease(false);
    }
    SpscRing<ScriptEvent,32768> script_events;
    std::array<std::shared_ptr<Binding>,3> retained{};
    std::array<ICanDevice*,3> endpoints_raw{};
    std::array<Binding*,3> proxies_raw{};
    void Sample(unsigned method, std::uint64_t entry, std::uint64_t exit, const Binding& binding,
                int error, driver::CommandTicket ticket=0) {
        if (!sdk && !observe_sdk) return;
        ApiSample a{}; a.entry=entry; a.exit=exit; a.tid=::syscall(SYS_gettid);
        a.method=method; a.instance=binding.Instance(); a.generation=binding.Generation();
        a.error=error; a.ticket=ticket; a.source=api_source; a.ready=binding.Ready();
        a.fault_epoch=active_shared?pt::Load(active_shared->fault_hits):0;
        if (!api.Push(a)) ++drops;
    }
    SpscRing<Observation, 32768> observed;
    SpscRing<StateCopy, 32> states;
    unsigned endpoints = 0, proxies = 0;
    bool finalized = false, order_ok = true;
    std::atomic<std::uint64_t> drops{0};
    void Publish(const Observation& v) { if (!observed.Push(v)) ++drops; }
};
class ObservedBinding final : public Binding {
    std::shared_ptr<Binding> actual_;
    Context& context_;
public:
    ObservedBinding(std::shared_ptr<Binding> actual, Context& context) : actual_(std::move(actual)), context_(context) { ++context_.proxies; }
    ~ObservedBinding() override { --context_.proxies; }
    driver::InstanceId Instance() const noexcept override { return actual_->Instance(); }
    IpcGeneration Generation() const noexcept override { return actual_->Generation(); }
    bool Ready() const noexcept override { return actual_->Ready(); }
    Result<driver::CommandTicket> Submit(const driver::DriverCommand& command) override {
        Observation e{}; e.kind = Observation::Submit; e.at = MonotonicUs(); e.instance = Instance(); e.command = command;
        auto r = [&] { Guard g(0); return actual_->Submit(command); }();
        e.exit_at = MonotonicUs(); e.error = int(r.code()); if (r) e.ticket = r.value();
        if (context_.submit_release_active) context_.AfterSubmit(e, actual_->Generation());
        context_.Publish(e); context_.Sample(0,e.at,e.exit_at,*actual_,e.error,e.ticket); return r;
    }
    Result<driver::CommandTicket> RequestStop(const driver::StopRequest& stop) override {
        Observation e{}; e.kind = Observation::Stop; e.at = MonotonicUs(); e.instance = Instance(); e.stop = stop;
        const auto* mailbox = dynamic_cast<const MailboxBinding*>(actual_.get());
        if (context_.observe_sdk && mailbox) {
            e.mailbox_epoch_observed = true; e.boundary_epoch_before = mailbox->BoundaryEpoch();
        }
        auto r = [&] { Guard g(1); return actual_->RequestStop(stop); }();
        if (e.mailbox_epoch_observed) e.boundary_epoch_after = mailbox->BoundaryEpoch();
        e.exit_at = MonotonicUs(); e.error = int(r.code()); if (r) e.ticket = r.value();
        if (context_.submit_release_active) context_.AfterStop(e, actual_->Generation());
        context_.Publish(e); context_.Sample(1,e.at,e.exit_at,*actual_,e.error,e.ticket); return r;
    }
    Status ReadSnapshot(driver::InstanceId id, driver::DriverSnapshot& out) const override {
        Observation e{}; e.kind = Observation::Snapshot; e.at = MonotonicUs(); e.instance = id;
        auto r = [&] { Guard g(2); return actual_->ReadSnapshot(id, out); }();
        e.exit_at = MonotonicUs(); e.error = int(r.code()); e.snapshot = out; context_.Publish(e); context_.Sample(2,e.at,e.exit_at,*actual_,e.error); return r;
    }
    Result<driver::ResultEvent> PollResult() override {
        const auto entry=MonotonicUs();
        auto r = [&] { Guard g(3); return actual_->PollResult(); }();
        const auto exit=MonotonicUs();
        context_.Sample(3,entry,exit,*actual_,int(r.code()),r?r.value().ticket:0);
        if (r) {
            Observation e{}; e.kind = Observation::Result; e.at = MonotonicUs(); e.instance = Instance(); e.result = r.value();
            (void)actual_->ReadCommandDetail(e.result.ticket, e.detail); context_.Publish(e);
        }
        return r;
    }
    bool ReadCommandDetail(driver::CommandTicket ticket, CommandDetail& detail) const noexcept override { return actual_->ReadCommandDetail(ticket, detail); }
};
class ObservedEndpoint final : public ICanDevice, public IDelegatedLiftEndpoint {
    std::unique_ptr<ICanDevice> actual_;
    IDelegatedLiftEndpoint& extension_;
    Context& context_;
    mutable std::array<std::shared_ptr<Binding>, 6> borrowed_{};
public:
    ObservedEndpoint(std::unique_ptr<ICanDevice> actual, Context& c) : actual_(std::move(actual)),
        extension_(*dynamic_cast<IDelegatedLiftEndpoint*>(actual_.get())), context_(c) { ++context_.endpoints; }
    ~ObservedEndpoint() override { --context_.endpoints; }
    const std::string& LogicalName() const noexcept override { return actual_->LogicalName(); }
    CanBackend Backend() const noexcept override { return actual_->Backend(); }
    CanCapabilities Capabilities() const override { return actual_->Capabilities(); }
    Status Open() noexcept override { return actual_->Open(); }
    Status Close() noexcept override { return actual_->Close(); }
    bool IsOpen() const noexcept override { return actual_->IsOpen(); }
    DeviceStatus StatusOf() const override { return actual_->StatusOf(); }
    Status Send(const CanFrame& f) noexcept override { return actual_->Send(f); }
    Result<CanFrame> Receive(int t) override { return actual_->Receive(t); }
    Status SetFilters(const std::vector<CanFilter>& f) override { return actual_->SetFilters(f); }
    CanBusStats Stats() const override { return actual_->Stats(); }
    Status RecoverFromBusOff() override { return actual_->RecoverFromBusOff(); }
    ReceiveOwnership Ownership() const noexcept override { return extension_.Ownership(); }
    EndpointReadiness Readiness() const noexcept override { return extension_.Readiness(); }
    Result<std::shared_ptr<Binding>> BorrowBinding(driver::InstanceId id) const noexcept override {
        auto r = extension_.BorrowBinding(id);
        if (!r || id >= borrowed_.size()) return r;
        if (!borrowed_[id]) {
            if (context_.sdk) context_.retained[id]=r.value();
            borrowed_[id] = std::make_shared<ObservedBinding>(std::move(r.value()), context_);
            if (context_.sdk) { context_.proxies_raw[id]=borrowed_[id].get(); context_.endpoints_raw[id]=const_cast<ObservedEndpoint*>(this); }
            if (context_.p65) { context_.p65_proxies[id]=borrowed_[id].get(); context_.p65_endpoints[id]=const_cast<ObservedEndpoint*>(this); }
        }
        return Result<std::shared_ptr<Binding>>::Ok(borrowed_[id]);
    }
};
class Factory final : public driver::HostTransportFactory {
    std::unique_ptr<ProductionLiftRuntime> actual_;
    Context& context_;
    std::vector<std::unique_ptr<ICanDevice>> cached_;
public:
    Factory(std::unique_ptr<ProductionLiftRuntime> r, Context& c) : actual_(std::move(r)), context_(c) {}
    ~Factory() override {
        context_.order_ok = !context_.endpoints && !context_.proxies;
        actual_->ShutdownOnManagement(); actual_.reset(); context_.finalized = true;
    }
    void Prepare(const DeviceConfig& cfg) {
        for (const auto& endpoint:cfg.usb_can) {
            auto r=actual_->CreateCan(endpoint); Require(r.ok(),"B0 precreate actual endpoint");
            auto observed=std::make_unique<ObservedEndpoint>(std::move(r.value()),context_);
            for (const auto& i:cfg.instances) if (i.bus==endpoint.logical) {
                auto binding=observed->BorrowBinding(i.instance_id); Require(binding.ok(),"B0 preborrow actual Binding");
            }
            cached_.push_back(std::move(observed));
        }
    }
    Result<std::unique_ptr<ICanDevice>> CreateCan(const BusEndpoint& endpoint) override {
        for (auto& item:cached_) if (item && item->LogicalName()==endpoint.logical)
            return Result<std::unique_ptr<ICanDevice>>::Ok(std::move(item));
        auto r = actual_->CreateCan(endpoint); if (!r) return r;
        return Result<std::unique_ptr<ICanDevice>>::Ok(std::make_unique<ObservedEndpoint>(std::move(r.value()), context_));
    }
    Result<std::unique_ptr<IRs485Device>> CreateSerial(const BusEndpoint& endpoint) override { return actual_->CreateSerial(endpoint); }
};
}
struct Fixture::Impl {
    std::string directory, output, helper;
    Options options;
    DeviceConfig cfg;
    Shared* shared = nullptr;
    Shared* next_shared = nullptr;
    P65Shared* p65_shared = nullptr;
    P65Shared* p65_next = nullptr;
    P65Probe p65_probe{};
    std::array<P65HookState,2> p65_hooks{};
    std::vector<P65Event> p65_events;
    std::uint64_t p65_sequence = 0, p65_ack = 0, p65_maintenance_sequence = 0;
    DeviceConfig next_cfg;
    std::uint64_t sdk_control_sequence = 0, script_sequence = 0, script_ack = 0;
    std::vector<ScriptEvent> script_events;
    std::vector<SubmitReleaseCopy> submit_release_copies;
    bool submit_release_pending = false;
    std::uint32_t submit_release_script = 0;
    std::vector<SdkEvent> sdk_events;
    std::vector<ApiSample> api_samples;
    std::vector<SdkBoundaryCopy> boundary_copies;
    SdkBoundaryCopy boundary_latest{};
    bool sdk_rebuilt = false;
    std::unique_ptr<Context> context = std::make_unique<Context>();
    std::atomic<bool> boundary_running{true}, core_running{true}, boundary_ready{false};
    std::thread boundary, core_thread;
    std::string boundary_error;
    int core_result = -1, socket = -1;
    bool closed = false;
    std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> key{nullptr, EVP_PKEY_free};
    core::TrustedKeys keys;
    std::unique_ptr<GateStore> store;
    std::unique_ptr<IpcClient> direct;
    std::uint64_t sequence = 0;
    std::string last_ipc_id;
    std::vector<Observation> observations;
    std::vector<pt::Event> child;
    std::vector<ModuleEvent> modules;
    std::vector<protocol::Message> network;
    std::vector<NetworkHeader> headers;
    std::vector<ReplyObservation> replies;
    std::vector<AdmissionClockCopy> admission_clocks;
    const std::uint64_t reply_hits_before = ReplyHits();
    std::vector<ipc::Reply> ipc_replies;
    std::array<driver::DriverSnapshot, 6> latest{};
    ipc::State state;
    std::vector<std::uint8_t> pending;
    std::ofstream child_out, module_out, binding_out, network_out, state_out;
    Impl(std::string name, std::string executable, std::string evidence, Options opts)
        : helper(std::move(executable)), options(opts) {
        char pattern[] = "/tmp/km3-p3g-a1-XXXXXX";
        const auto* root = ::mkdtemp(pattern); Require(root, "mkdtemp"); directory = root;
        struct stat st{}; Require(!::stat(root, &st) && (st.st_mode & 0777) == 0700, "private temp mode");
        output = evidence + "/" + name + "-" + std::to_string(::getpid()) + "-" + std::to_string(++serial);
        std::filesystem::create_directories(output);
        child_out.open(output + "/child.tsv"); module_out.open(output + "/module.tsv");
        binding_out.open(output + "/binding.tsv"); network_out.open(output + "/network.tsv"); state_out.open(output + "/state.tsv");
        const int fd = ::open((directory + "/shared").c_str(), O_CREAT | O_EXCL | O_RDWR | O_CLOEXEC, 0600);
        const auto mapping_bytes = opts.p65.enabled ? sizeof(P65Shared) : sizeof(Shared);
        Require(fd >= 0 && !::ftruncate(fd, mapping_bytes), "shared file");
        void* mem = ::mmap(nullptr, mapping_bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0); ::close(fd);
        Require(mem != MAP_FAILED, "mmap");
        if (opts.p65.enabled) {
            p65_shared = new (mem) P65Shared{}; shared = &p65_shared->base;
            context->p65 = true;
            p65_shared->config.scenario = opts.p65.scenario;
            p65_shared->config.four_p65 = opts.p65.four_p65;
            p65_shared->config.powered_mask = opts.p65.four_p65 ? 15 : 1;
            p65_shared->config.cold_rx = opts.p65.cold_rx;
            shared->config.powered_mask = p65_shared->config.powered_mask;
            for (unsigned ch=0;ch<2;++ch) {
                p65_hooks[ch].physical_channel=ch;
                if (opts.p65.install_hooks && ch==0) {
                    if (opts.p65.physical_hook) p65_hooks[ch].arm_physical=opts.p65.hook_ordinal;
                    else p65_hooks[ch].arm_common=opts.p65.hook_ordinal;
                }
            }
        } else shared = new (mem) Shared{};
        shared->fault.kind=opts.sdk_fault;
        context->sdk=opts.sdk_fault!=SdkFault::None; context->active_shared=shared;
        context->observe_sdk=opts.observe_sdk || opts.p65.enabled;
        shared->config.observe_sdk=context->observe_sdk; shared->config.four_pmmp=opts.four_pmmp;
        std::copy_n(opts.nodes,4,shared->config.nodes);
        shared->config.follow_position = opts.follow_position; shared->config.calibration[0] = opts.calibration_first;
        if (opts.cold) { pt::Store(shared->legacy.silence_a, 1); pt::Store(shared->legacy.silence_b, 1); }
        auto loaded = LoadConfigFile(std::string(KM3_REPO_ROOT) + "/device/config/examples/lift-runtime.json");
        Require(loaded.ok(), "example config"); cfg = loaded.value();
        cfg.schema_version = 2; cfg.device_id = "p3g-test-1"; cfg.storage.data_root = directory;
        cfg.storage.recording_root = directory + "/recordings";
        cfg.iface_g30 = "eth1"; cfg.iface_uplink = "eth0";
        cfg.authorized_users_file = directory + "/authorized-users.json";
        cfg.device_key_file = directory + "/device-key.json";
        cfg.estop_latch_file = directory + "/latch.json"; cfg.replay_state_file = directory + "/replay.json";
        std::ofstream(cfg.estop_latch_file) << R"({"version":1,"state":"cleared","updated_us":1,"reasons":[]})";
        ::chmod(cfg.estop_latch_file.c_str(), 0600);
        cfg.ipc.command_endpoint = "ipc://" + directory + "/command"; cfg.ipc.state_endpoint = "ipc://" + directory + "/state";
        cfg.ipc.video_endpoint = "ipc://" + directory + "/video";
        cfg.driver_queue_capacity = 64; cfg.driver_max_pending = 128;
        cfg.listen_address = "127.0.0.1"; cfg.direct_allowed_peers = {"127.0.0.1"};
        for (auto& bus : cfg.usb_can) { bus.lys.serial = "TEST-ONLY-ID"; bus.lys.ownership_directory = directory; }
        for (auto& i : cfg.instances) {
            i.stop_policy_approved = opts.action;
            i.lift_options.runtime.enable_policy = opts.action ? LiftEnablePolicy::OnPosition : LiftEnablePolicy::Disabled;
            i.lift_options.direction = opts.direction;
        }
        if (opts.four_pmmp) {
            const auto a_template = cfg.instances[0]; auto observer = cfg.instances[1];
            cfg.instances.clear();
            for (unsigned node = 1; node <= 4; ++node) {
                auto member = a_template; member.instance_id = static_cast<driver::InstanceId>(node); member.address = node;
                member.runtime_id = "lift.a" + std::to_string(node);
                member.inventory_id = "TEST-A" + std::to_string(node);
                member.stop_policy_approved = opts.stop_policy_approved;
                cfg.instances.push_back(member);
            }
            observer.instance_id = 5; observer.stop_policy_approved = false;
            observer.lift_options.runtime.enable_policy = LiftEnablePolicy::Disabled;
            cfg.instances.push_back(observer);
        }
        auto& a = cfg.instances[0].lift_options.runtime.pmmp;
        a.speed_mm_s = opts.speed; a.acceleration_mm_s2 = opts.acceleration; a.deceleration_mm_s2 = opts.deceleration;
        auto& b = cfg.instances[opts.four_pmmp ? 4 : 1].lift_options.runtime.p65;
        b.kp = opts.kp; b.kd = opts.kd; b.torque_limit_nm = opts.torque; b.feedforward_nm = opts.feedforward;
        cfg.instances[opts.four_pmmp ? 4 : 1].max_age_ms = opts.max_age_b;
        if (opts.four_pmmp) for (unsigned i = 1; i < 4; ++i)
            cfg.instances[i].lift_options.runtime.pmmp = a;
        if (opts.p65.enabled) {
            Require(!opts.four_pmmp && opts.sdk_fault==SdkFault::None, "separate P65 test extension");
            auto prototype = cfg.instances[1]; cfg.instances.clear();
            const unsigned count = opts.p65.four_p65 ? 4 : 1;
            for (unsigned joint=1;joint<=count;++joint) {
                auto member=prototype; member.instance_id=joint; member.address=joint;
                member.runtime_id="lift.b"+std::to_string(joint);
                member.inventory_id="TEST-B"+std::to_string(joint);
                member.max_age_ms=opts.max_age_b; cfg.instances.push_back(member);
            }
            for (auto& bus:cfg.usb_can) if (bus.lys.channel==0) {
                bus.lys.powered_joint_ids.clear();
                for (unsigned joint=1;joint<=count;++joint) bus.lys.powered_joint_ids.push_back(joint);
            }
        }
        // Immutable fake options/config bytes are recorded before any helper is spawned.
        std::ofstream config(output + "/fixture.json");
        Json config_json{{"core",opts.core},{"action",opts.action},{"cold",opts.cold},{"follow",opts.follow_position},
            {"powered_mask",1},{"calibration",{opts.calibration_first,2,3,5}},{"direction",opts.direction},
            {"speed",opts.speed},{"acceleration",opts.acceleration},{"deceleration",opts.deceleration},
            {"kp",opts.kp},{"kd",opts.kd},{"torque",opts.torque},{"feedforward",opts.feedforward},{"max_age_b",opts.max_age_b}};
        {
            const int temp = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0); Require(temp >= 0, "port socket");
            sockaddr_in address{}; address.sin_family = AF_INET; address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            Require(!::bind(temp, reinterpret_cast<sockaddr*>(&address), sizeof(address)), "bind port");
            socklen_t bytes = sizeof(address); Require(!::getsockname(temp, reinterpret_cast<sockaddr*>(&address), &bytes), "port");
            cfg.listen_port = ntohs(address.sin_port); ::close(temp);
            const auto valid = ValidateRuntimeConfig(cfg);
            config_json["runtime_config"] = {{"validator_ok", valid.ok()}, {"validator_code", ToString(valid.code())},
                {"device_id", cfg.device_id}, {"data_root", cfg.storage.data_root},
                {"recording_root", cfg.storage.recording_root}, {"authorized_users_file", cfg.authorized_users_file},
                {"device_key_file", cfg.device_key_file}, {"iface_g30", cfg.iface_g30}, {"iface_uplink", cfg.iface_uplink},
                {"listen_address", cfg.listen_address}, {"listen_port", cfg.listen_port},
                {"status_interval_ms", cfg.status_interval_ms}, {"heartbeat_interval_ms", cfg.heartbeat_interval_ms},
                {"heartbeat_timeout_ms", cfg.heartbeat_timeout_ms}, {"direct_takeover_idle_ms", cfg.direct_takeover_idle_ms}};
            const auto mapped = BuildRuntimeConfig(cfg);
            Require(mapped.ok(), "effective typed runtime config");
            for (const auto& i : mapped.value().instances) config_json["effective_instances"].push_back({
                {"instance_id", i.instance_id}, {"model", unsigned(i.model)}, {"channel", i.channel},
                {"enable_policy", unsigned(i.enable_policy)}, {"stop_policy_approved", i.stop_policy_approved},
                {"instance_max_age_us", i.instance_max_age_us}, {"speed_mm_s", i.speed_mm_s}});
            config_json["p65_extension"] = {{"enabled",opts.p65.enabled},{"four_p65",opts.p65.four_p65},
                {"scenario",unsigned(opts.p65.scenario)},{"cold_rx",opts.p65.cold_rx},
                {"install_hooks",opts.p65.install_hooks},{"physical_hook",opts.p65.physical_hook},
                {"hook_ordinal",opts.p65.hook_ordinal}};
            config_json["four_pmmp"] = opts.four_pmmp;
            config_json["observe_sdk"] = opts.observe_sdk;
            if (opts.four_pmmp) for (const auto& n : opts.nodes)
                config_json["node_banks"].push_back({{"calibration",n.calibration},{"statusword",n.statusword},
                    {"position",n.position},{"history",n.history},{"error_register",n.error_register}});
            config << config_json.dump(2); config.close();
            Require(valid.ok(), ToString(valid.code()));
        }
        if (opts.core) {
            std::unique_ptr<EC_KEY, decltype(&EC_KEY_free)> ec(EC_KEY_new_by_curve_name(NID_X9_62_prime256v1), EC_KEY_free);
            Require(ec && EC_KEY_generate_key(ec.get()) == 1, "P256 generate"); key.reset(EVP_PKEY_new());
            Require(key && EVP_PKEY_set1_EC_KEY(key.get(), ec.get()) == 1, "P256 key");
            std::vector<std::uint8_t> spki(static_cast<std::size_t>(i2d_PUBKEY(key.get(), nullptr)));
            auto* cursor = spki.data(); i2d_PUBKEY(key.get(), &cursor);
            keys[security::P256KeyId(spki).value()] = spki; keys.capabilities[keys.begin()->first] = {"estop.clear"};
            std::ofstream(output + "/public-key-sha.txt") << keys.begin()->first << '\n';
            Require(core::AtomicFileStore::Initialize(cfg.replay_state_file).ok(), "initialize replay");
            store = std::make_unique<GateStore>(cfg.replay_state_file, output);
        }
        if (context->sdk && opts.sdk_fault==SdkFault::DisconnectAfterAnchor) {
            next_cfg=cfg;
            for (auto& bus:next_cfg.usb_can) bus.lys.serial="TEST-ONLY-ID-NEXT";
            for (auto& instance:next_cfg.instances) instance.stop_policy_approved=false;
            Require(ValidateRuntimeConfig(next_cfg).ok(),"new identity typed config");
            Json policies=Json::array();
            for (std::size_t i=0;i<cfg.instances.size();++i) {
                Require(!next_cfg.instances[i].stop_policy_approved,"next observation policy");
                policies.push_back({{"instance_id",cfg.instances[i].instance_id},
                    {"old_stop_policy_approved",cfg.instances[i].stop_policy_approved},
                    {"next_stop_policy_approved",next_cfg.instances[i].stop_policy_approved}});
            }
            std::ofstream(output+"/observation-policies.json")<<policies.dump(2);
            const int next_fd=::open((directory+"/shared-next").c_str(),O_CREAT|O_EXCL|O_RDWR|O_CLOEXEC,0600);
            Require(next_fd>=0 && !::ftruncate(next_fd,sizeof(Shared)),"next shared file");
            void* next_mem=::mmap(nullptr,sizeof(Shared),PROT_READ|PROT_WRITE,MAP_SHARED,next_fd,0);::close(next_fd);
            Require(next_mem!=MAP_FAILED,"next mmap");next_shared=new(next_mem) Shared{};
            next_shared->config=shared->config;
            std::strcpy(next_shared->fault.initial_serial,"TEST-ONLY-ID-NEXT");
            pt::Store(next_shared->legacy.silence_b,1);pt::Store(next_shared->legacy.rx_gate,0);
            pt::Store(next_shared->published,1);Require(Valid(*next_shared),"new immutable fault spec");
        }
        pt::Store(shared->published,1);Require(Valid(*shared),"immutable fault spec");
        if (p65_shared) Require(Valid(*p65_shared), "immutable P65 extension");
        // Installation happens only after every throwing configuration check.
        // If thread creation throws, the constructor has no destructor: undo it.
        if (context->p65) InstallP65Probe(1, &p65_probe);
        try {
            boundary = std::thread([this] { if (context->p65) BoundaryP65(); else if (context->sdk) BoundarySdk(); else Boundary(); });
        } catch (...) {
            if (context->p65) InstallP65Probe(1, nullptr);
            throw;
        }
    }
    void DrainSdk(Shared& source) {
        auto& r=source.sdk;auto tail=pt::Load(r.tail);const auto head=pt::Load(r.head);
        while(tail<head) { if(!context->sdk_events.Push(r.events[tail%kSdkCapacity])) ++context->drops; ++tail; }
        pt::Store(r.tail,tail);
    }
    void ReleaseP65() noexcept {
        p65_probe.abort=true; p65_probe.release_at=MonotonicUs(); p65_probe.release_rx=true;
        for (auto& h:p65_hooks) { h.abort=true; h.release_at=MonotonicUs(); h.released=true; }
    }
    void DrainP65(P65Shared& source) {
        P65Event event{};
        while (source.events.Pop(event)) if (!context->p65_events.Push(event)) ++context->drops;
        DrainSdk(source.base);
    }
    void BoundaryP65() {
        try {
            RtBridge bridge{control::SafetyThresholds{}};
            std::unique_ptr<RuntimePipeline> pipeline;
            std::unique_ptr<IpcClient> query;
            // This guard is declared after owning pointers, before build: on any
            // exception it releases every barrier BEFORE factory/owner joins.
            struct ReleaseGuard { Impl* self; ~ReleaseGuard() { self->ReleaseP65(); } } release{this};
            P65Shared* active=p65_shared;
            unsigned generation_index=0;
            bool retired=false;
            bool emit_pulses=!options.cold && !active->config.cold_rx;
            std::uint64_t next_query=0,query_sequence=0;
            auto build=[&](driver::BootId boot,const std::string& mapping) {
                IpcTestLaunch launch{helper,"normal",mapping,nullptr,nullptr};
                auto mapped=BuildRuntimeConfig(cfg); Require(mapped.ok(),"P65 typed bridge");
                std::vector<RuntimeTestHooks::Module> table(mapped.value().modules.size());
                for (unsigned ch=0;ch<2;++ch) table[0].physical_channels[ch]={
                    [](void* p) { P65HookWait(*static_cast<P65HookState*>(p),false); },
                    [](void* p) { P65HookWait(*static_cast<P65HookState*>(p),true); }, &p65_hooks[ch]};
                RuntimeTestHooks descriptor{table.data(),table.size()};
                auto r=ProductionLiftRuntime::CreateForTesting(cfg,boot,launch,
                    options.p65.install_hooks ? &descriptor : nullptr);
                Require(r.ok(),"P65 typed factory");
                // Table storage dies after this call. Only copied callbacks and
                // fixture-owned contexts may be accessed by running owners.
                auto factory=std::make_unique<Factory>(std::move(r.value()),*context);
                pipeline=std::make_unique<RuntimePipeline>(cfg,bridge,boot,1024,
                    driver::DriverModelRegistry{},RuntimePipelineHooks{},std::move(factory));
                query=std::make_unique<IpcClient>(cfg.ipc.command_endpoint,cfg.ipc.state_endpoint);
                next_query=0;
            };
            build(Boot(),directory+"/shared"); boundary_ready=true;
            while (boundary_running.load()) {
                P65Control control{};
                while (context->p65_controls.Pop(control)) {
                    emit_pulses=control.kind==P65ControlKind::Resume;
                    pt::Store(active->base.legacy.rx_gate,emit_pulses ? 1 : 0);
                    Require(active->controls.Push(control),"P65 child control ring");
                }
                P65Maintenance maintenance{};
                while (context->p65_maintenance.Pop(maintenance)) {
                    if (maintenance.kind==P65MaintenanceKind::CloseEndpoint) {
                        Require(pipeline && context->p65_endpoints[1],"P65 live maintenance endpoint");
                        (void)context->p65_endpoints[1]->Close();
                        // Keep Host/Pipeline/query/Core routes alive. Host remains
                        // the sole PollResult consumer of management final drain.
                    } else if (maintenance.kind==P65MaintenanceKind::Retire) {
                        Require(pipeline && !retired,"P65 old generation active");
                        ReleaseP65();
                        (void)pipeline->Shutdown(MonotonicUs()); pipeline.reset(); query.reset();
                        context->p65_endpoints={};context->p65_proxies={};
                        Require(context->order_ok && context->finalized,"P65 old factory joined");
                        DrainP65(*active); retired=true; context->p65_retired=true;
                    } else {
                        Require(retired && p65_next,"P65 main final-drain/retirement handshake");
                        active=p65_next; context->active_shared=&active->base;
                        generation_index=1;
                        auto boot=Boot();boot.bytes[15]=2;
                        emit_pulses=!active->config.cold_rx;
                        build(boot,directory+"/shared-next");retired=false;context->p65_retired=false;
                    }
                    context->p65_maintenance_ack=maintenance.sequence;
                }
                if (!retired) {
                    if (emit_pulses) {
                        pt::Store(active->base.legacy.rx_gate,1);pt::Add(active->base.legacy.pulse);
                    }
                    const auto now=MonotonicUs();bridge.Step(now);pipeline->Tick(now);
                    if (now>=next_query) {
                        ipc::Request request;request.set_request_id("p65-query-"+std::to_string(++query_sequence));request.set_query_state(true);
                        (void)query->Send(request);next_query=now+20000;
                    }
                    ipc::Reply reply;
                    while (query->Poll(reply)) if (reply.has_state()) {
                        StateCopy copy{};const auto bytes=reply.state().ByteSizeLong();
                        if (bytes<=copy.data.size()) { copy.bytes=bytes;reply.state().SerializeToArray(copy.data.data(),bytes);
                            if (!context->states.Push(copy)) ++context->drops;
                        } else ++context->drops;
                    }
                    DrainP65(*active);
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            ReleaseP65();
            if (pipeline) { (void)pipeline->Shutdown(MonotonicUs());pipeline.reset(); }
            query.reset();context->p65_endpoints={};context->p65_proxies={};
            DrainP65(*p65_shared);if(p65_next)DrainP65(*p65_next);
            (void)generation_index;
        } catch(const std::exception& e) { ReleaseP65();boundary_error=e.what();boundary_ready=true; }
    }
    driver::DriverCommand ProbeCommand(unsigned id, driver::BootId) {
        driver::DriverCommand c{};c.instance_id=id;
        c.operation=id==1?driver::Operation::SetLiftPositionMm:driver::Operation::SetLiftPositionDeg;
        c.deadline_mono_us=MonotonicUs()+500000;c.payload.kind=driver::PayloadKind::Position;c.payload.value=1;
        return c;
    }
    void ProbeBindings(const std::array<Binding*,3>& bindings, bool submit, bool stop, bool poll) {
        for(unsigned id=1;id<=2;++id) if(auto* b=bindings[id]) {
            if(submit) (void)b->Submit(ProbeCommand(id,Boot()));
            if(stop) {driver::StopRequest request{static_cast<driver::InstanceId>(id),driver::StopReason::Emergency,MonotonicUs()+500000};(void)b->RequestStop(request);}
            driver::DriverSnapshot snapshot{};(void)b->ReadSnapshot(id,snapshot);
            if(poll) while(b->PollResult()) {}
        }
    }
    void BoundarySdk() {
        try {
            RtBridge bridge{control::SafetyThresholds{}};
            std::unique_ptr<RuntimePipeline> pipeline;
            std::unique_ptr<IpcClient> query;
            Shared* active=shared; unsigned generation_index=0;
            bool retired=false; std::uint64_t ticks=0,next_query=0,seq=0,last_control=0;
            auto build=[&](const DeviceConfig& config,driver::BootId boot,const std::string& mapping) {
                IpcTestLaunch launch{helper,"normal",mapping,nullptr,nullptr};
                auto r=ProductionLiftRuntime::CreateForTesting(config,boot,launch);Require(r.ok(),"B0 typed factory");
                auto factory=std::make_unique<Factory>(std::move(r.value()),*context);factory->Prepare(config);
                if(options.sdk_fault==SdkFault::OpenHang && generation_index==0) {
                    context->api_source=1;ProbeBindings(context->proxies_raw,false,true,true);context->api_source=0;
                }
                pipeline=std::make_unique<RuntimePipeline>(config,bridge,boot,1024,driver::DriverModelRegistry{},RuntimePipelineHooks{},std::move(factory));
                query=std::make_unique<IpcClient>(config.ipc.command_endpoint,config.ipc.state_endpoint);
            };
            build(cfg,Boot(),directory+"/shared");boundary_ready=true;
            while(boundary_running.load()) {
                SdkControl control{};
                while(context->controls.Pop(control)) {
                    context->api_source=2;
                    switch(control.kind) {
                    case SdkControlKind::Arm:pt::Store(active->arm_epoch,control.sequence);break;
                    case SdkControlKind::ProbeRejected:ProbeBindings(context->proxies_raw,true,false,false);break;
                    case SdkControlKind::ProbeStop:ProbeBindings(context->proxies_raw,false,true,false);break;
                    case SdkControlKind::Presence:pt::Store(active->presence_epoch,control.sequence);break;
                    case SdkControlKind::Reopen:
                        for(unsigned id=1;id<=2;++id) if(context->endpoints_raw[id]) boundary_latest_unused_[id]=int(context->endpoints_raw[id]->Open().code());
                        break;
                    case SdkControlKind::RetireOld:
                        // Host is the sole result consumer until destroyed. Retain only
                        // actual MailboxBindings (their immutable config+signals survive).
                        if(pipeline) {(void)pipeline->Shutdown(MonotonicUs());pipeline.reset();}
                        query.reset();context->endpoints_raw={};context->proxies_raw={};
                        Require(context->order_ok && context->finalized && !context->endpoints && !context->proxies,"old actual factory shutdown order");
                        retired=true;break;
                    case SdkControlKind::StartNext: {
                        Require(retired && next_shared,"retirement handshake before new owners");
                        context->retained.swap(old_bindings_);
                        active=next_shared;context->active_shared=active;generation_index=1;
                        auto boot=Boot();boot.bytes[15]=2;
                        build(next_cfg,boot,directory+"/shared-next");retired=false;next_query=0;break;
                    }
                    case SdkControlKind::ProbeOld: {
                        Require(generation_index==1,"old Binding probes after explicit maintenance");
                        context->api_source=3;
                        for(unsigned id=1;id<=2;++id) {
                            Require(bool(old_bindings_[id]),"retained underlying old Binding");
                            ObservedBinding old(old_bindings_[id],*context);
                            std::array<Binding*,3> bindings{};bindings[id]=&old;
                            ProbeBindings(bindings,true,true,true);
                        }
                        break;
                    }
                    }
                    context->api_source=0;last_control=control.sequence;
                }
                if(generation_index==0) {pt::Store(active->legacy.rx_gate,1);pt::Add(active->legacy.pulse);}
                const auto now=MonotonicUs();
                if(pipeline) {bridge.Step(now);pipeline->Tick(now);++ticks;}
                // During SDK Open hang, no owner exists yet. The boundary still
                // executes all four actual APIs; stop coalesces the accepted tickets.
                if(generation_index==0 && options.sdk_fault==SdkFault::OpenHang && pt::Load(active->fault_hits)) {
                    context->api_source=4;ProbeBindings(context->proxies_raw,true,true,false);context->api_source=0;
                }
                // ReadSnapshot/PollResult through Host and this snapshot probe keep
                // progressing in the real IO hang. No race for an accepted Stop.
                ProbeBindings(context->proxies_raw,false,false,false);
                if(query && now>=next_query) {
                    ipc::Request request;request.set_request_id("b0-query-"+std::to_string(++seq));request.set_query_state(true);
                    (void)query->Send(request);next_query=now+20000;
                }
                ipc::Reply reply;
                while(query && query->Poll(reply)) if(reply.has_state()) {
                    StateCopy copy{};const auto size=reply.state().ByteSizeLong();
                    if(size<=copy.data.size()) {copy.bytes=size;reply.state().SerializeToArray(copy.data.data(),size);if(!context->states.Push(copy))++context->drops;} else ++context->drops;
                }
                DrainSdk(*active);
                SdkBoundaryCopy copy{};copy.at=MonotonicUs();copy.tid=::syscall(SYS_gettid);copy.sequence=last_control;
                copy.ticks=ticks;copy.generation_index=generation_index;copy.retired=retired;
                for(unsigned id=1;id<=2;++id) {
                    copy.local_open[id]=boundary_latest_unused_[id];
                    if(context->endpoints_raw[id]) copy.endpoints[id]=dynamic_cast<IDelegatedLiftEndpoint*>(context->endpoints_raw[id])->Readiness();
                    if(context->proxies_raw[id]) {copy.generation[id]=context->proxies_raw[id]->Generation();copy.ready[id]=context->proxies_raw[id]->Ready();}
                }
                if(!context->boundary_copies.Push(copy))++context->drops;
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            if(pipeline) {(void)pipeline->Shutdown(MonotonicUs());pipeline.reset();}
            query.reset();context->endpoints_raw={};context->proxies_raw={};
            old_bindings_={};context->retained={};
            DrainSdk(*shared);if(next_shared)DrainSdk(*next_shared);
        } catch(const std::exception& e) {
            boundary_error=e.what();old_bindings_={};context->retained={};context->endpoints_raw={};context->proxies_raw={};boundary_ready=true;
        }
    }
    std::array<std::shared_ptr<Binding>,3> old_bindings_{}; // boundary-owned only
    std::array<int,3> boundary_latest_unused_{};
    // Called on the boundary before the pipeline/factory can be destroyed,
    // including exception unwinding. Never used as a normal success fallback.
    void FinishSubmitRelease() noexcept {
        try {
            context->ProcessScriptControls();
            if (!context->submit_release_active) return;
            context->cancel_requested = true;
            context->CopySubmitRelease(SubmitReleaseKind::Cancel);
            const auto cancel_until = MonotonicUs() + 20000;
            while (context->submit_release_active && MonotonicUs() < cancel_until) {
                ScriptEvent script{};
                while (shared->scripts.Pop(script)) {
                    context->ObserveScript(script);
                    if (!context->script_events.Push(script)) ++context->drops;
                }
                context->EnqueueSubmitRelease(true);
                if (!context->submit_release_active) break;
                if (!options.cold) { pt::Store(shared->legacy.rx_gate, 1); pt::Add(shared->legacy.pulse); }
                if (context->observe_sdk) DrainSdk(*shared);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            if (context->submit_release_active) context->SubmitReleaseError(8);
        } catch (...) { context->SubmitReleaseError(9); }
        if (context->submit_release_active) {
            context->CopySubmitRelease(SubmitReleaseKind::Retired);
            context->submit_release_active = false;
        }
    }
    void Boundary() {
        context->script_shared = shared;
        context->boundary_tid = static_cast<std::uint64_t>(::syscall(SYS_gettid));
        try {
            IpcTestLaunch launch{helper, "normal", directory + "/shared", nullptr, nullptr};
            if (options.check_initial_probe) {
                auto invalid = cfg;
                invalid.instances[1].lift_options.runtime.allow_initial_disable_probe = true;
                const auto valid = ValidateRuntimeConfig(invalid);
                KM3_CHECK(!valid && valid.code() == ErrorCode::EInvalidConfig);
                auto rejected = ProductionLiftRuntime::CreateForTesting(invalid, Boot(), launch);
                std::ofstream(output + "/initial-probe.json") << Json{{"validator",ToString(valid.code())},
                    {"factory",ToString(rejected.code())},{"helper_pid",pt::Load(shared->legacy.helper_pid)},
                    {"child_events",pt::Load(shared->legacy.head)}}.dump(2);
                const bool accepted = rejected.ok();
                if (accepted) { rejected.value()->ShutdownOnManagement(); rejected.value().reset(); }
                KM3_CHECK(!accepted && rejected.code() == ErrorCode::EInvalidConfig);
                KM3_CHECK_EQ(pt::Load(shared->legacy.helper_pid), std::uint64_t{0});
                KM3_CHECK_EQ(pt::Load(shared->legacy.head), std::uint64_t{0});
            }
            auto r = ProductionLiftRuntime::CreateForTesting(cfg, Boot(), launch);
            Require(r.ok(), "typed factory");
            auto factory = std::make_unique<Factory>(std::move(r.value()), *context);
            RtBridge bridge{control::SafetyThresholds{}};
            auto pipeline = std::make_unique<RuntimePipeline>(cfg, bridge, Boot(), 1024,
                driver::DriverModelRegistry{}, RuntimePipelineHooks{}, std::move(factory));
            struct PendingSubmitReleaseCleanup {
                Impl& fixture;
                ~PendingSubmitReleaseCleanup() { fixture.FinishSubmitRelease(); }
            } pending_submit_release_cleanup{*this};
            IpcClient query(cfg.ipc.command_endpoint, cfg.ipc.state_endpoint);
            boundary_ready = true;
            std::uint64_t next_query = 0, seq = 0;
            while (boundary_running.load()) {
                context->ProcessScriptControls();
                if (!options.cold) { pt::Store(shared->legacy.rx_gate, 1); pt::Add(shared->legacy.pulse); }
                const auto now = MonotonicUs(); bridge.Step(now); pipeline->Tick(now);
                if (now >= next_query) {
                    ipc::Request request; request.set_request_id("p3g-query-" + std::to_string(++seq)); request.set_query_state(true);
                    (void)query.Send(request); next_query = now + 20000;
                }
                ipc::Reply reply;
                while (query.Poll(reply)) if (reply.has_state()) {
                    StateCopy copy{}; const auto size = reply.state().ByteSizeLong();
                    if (size <= copy.data.size()) { copy.bytes = static_cast<std::uint32_t>(size);
                        reply.state().SerializeToArray(copy.data.data(), static_cast<int>(size));
                        if (!context->states.Push(copy)) ++context->drops;
                    } else ++context->drops;
                }
                if (context->observe_sdk) DrainSdk(*shared);
                ScriptEvent script{};
                while (shared->scripts.Pop(script)) {
                    context->ObserveScript(script);
                    if (!context->script_events.Push(script)) ++context->drops;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            FinishSubmitRelease();
            (void)pipeline->Shutdown(MonotonicUs()); pipeline.reset();
            if (context->observe_sdk) DrainSdk(*shared);
            ScriptEvent script{};
            while (shared->scripts.Pop(script)) {
                context->ObserveScript(script);
                if (!context->script_events.Push(script)) ++context->drops;
            }
        } catch (const std::exception& e) {
            boundary_error = e.what(); boundary_ready = true;
            if (context->submit_release_active) {
                context->SubmitReleaseError(9);
                context->CopySubmitRelease(SubmitReleaseKind::Retired);
                context->submit_release_active = false;
            }
        }
        context->script_shared = nullptr;
    }
    void StartCore() {
        core::RuntimeHooks hooks; hooks.replay_store = store.get();
        core_thread = std::thread([this, hooks] { core_result = core::RunCoreWithTrustedKeys(cfg, core_running, keys, hooks); });
        sockaddr_in address{}; address.sin_family = AF_INET; address.sin_addr.s_addr = htonl(INADDR_LOOPBACK); address.sin_port = htons(cfg.listen_port);
        const auto until = std::min(case_deadline, MonotonicUs() + 1000000);
        do {
            socket = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
            if (::connect(socket, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0) return;
            ::close(socket); socket = -1; Drain(); std::this_thread::sleep_for(std::chrono::milliseconds(2));
        } while (MonotonicUs() < until);
        throw std::runtime_error("Core loopback connect");
    }
    void Frame(std::ostream& out, const CanFrame& f) {
        out << f.id << '\t' << f.fd << '\t' << unsigned(f.dlc) << '\t';
        for (unsigned i = 0; i < f.dlc && i < 64; ++i) out << std::hex << std::setw(2) << std::setfill('0') << unsigned(f.data[i]);
        out << std::dec;
    }
    void DrainScripts() {
        ScriptEvent script{};
        while (context->script_events.Pop(script)) {
            script_events.push_back(script);
            if (script.kind == ScriptEventKind::Ack) script_ack = std::max(script_ack,script.sequence);
        }
        SubmitReleaseCopy copy{};
        while (context->submit_release_copies.Pop(copy)) {
            submit_release_copies.push_back(copy);
            if (copy.kind == SubmitReleaseKind::ReleaseAck || copy.kind == SubmitReleaseKind::Retired)
                submit_release_pending = false;
        }
    }
    void DrainObservations() {
        Observation e;
        while (context->observed.Pop(e)) {
            observations.push_back(e); if (e.kind == Observation::Snapshot && e.instance < latest.size()) latest[e.instance] = e.snapshot;
            binding_out << int(e.kind) << '\t' << e.at << '\t' << e.exit_at << '\t' << e.instance << '\t' << e.error << '\t' << e.ticket;
            if (e.kind == Observation::Submit) binding_out << '\t' << unsigned(e.command.operation) << '\t' << e.command.deadline_mono_us;
            if (e.kind == Observation::Snapshot) binding_out << '\t' << unsigned(e.snapshot.validity) << '\t' << e.snapshot.sample_seq
                << '\t' << e.snapshot.sample_mono_us << '\t' << e.snapshot.received_mono_us
                << '\t' << e.snapshot.measured_fields << '\t' << e.snapshot.target_fields
                << '\t' << e.snapshot.measured.position_mm << '\t' << e.snapshot.measured.position_deg
                << '\t' << e.snapshot.measured.position_counts << '\t' << e.snapshot.measured.enabled
                << '\t' << e.snapshot.measured.temperature_c << '\t' << e.snapshot.measured.voltage_v
                << '\t' << e.snapshot.manufacturer_error;
            if (e.kind == Observation::Result) binding_out << '\t' << unsigned(e.result.phase) << '\t' << unsigned(e.result.completion_basis)
                << '\t' << e.result.event_mono_us << '\t' << e.detail.message;
            if (e.kind == Observation::Stop) binding_out << '\t' << unsigned(e.stop.reason) << '\t' << e.stop.deadline_mono_us;
            if (e.kind == Observation::Result) binding_out << '\t' << int(e.result.error) << '\t' << e.result.has_manufacturer_error
                << '\t' << e.result.manufacturer_error << '\t' << e.result.instance_id << '\t' << e.detail.ticket << '\t' << e.detail.instance_id;
            if (e.kind == Observation::Snapshot) binding_out << '\t' << int(e.snapshot.error) << '\t' << e.snapshot.has_manufacturer_error
                << '\t' << e.snapshot.max_age_ms << '\t' << unsigned(e.snapshot.timestamp_source) << '\t' << e.snapshot.capture_uncertainty_us
                << '\t' << e.snapshot.target.position_mm << '\t' << e.snapshot.target.position_deg << '\t' << e.snapshot.measured.speed_mps;
            binding_out << '\t';
            const auto& boot = e.kind == Observation::Result ? e.result.boot_id : e.snapshot.boot_id;
            for (auto v : boot.bytes) binding_out << std::hex << std::setw(2) << std::setfill('0') << unsigned(v);
            binding_out << std::dec;
            if (e.kind == Observation::Stop) binding_out << '\t' << e.mailbox_epoch_observed
                << '\t' << e.boundary_epoch_before << '\t' << e.boundary_epoch_after;
            binding_out << '\n';
        }
    }
    void Drain(bool signals_only = false) {
        P65Event p65_event{};
        while (context->p65_events.Pop(p65_event)) {
            p65_events.push_back(p65_event);
            if (p65_event.kind==P65EventKind::ControlAck) p65_ack=std::max(p65_ack,p65_event.sequence);
        }
        // The main thread remains the sole consumer. During the existing 20ms
        // child gate, defer bulk evidence work while retaining these same copies.
        if (signals_only) { DrainScripts(); DrainObservations(); return; }
        AdmissionClockCopy admission{};
        while (TakeAdmissionClock(admission)) {
            admission_clocks.push_back(admission);
            std::ofstream(output + "/admission-clocks.jsonl", std::ios::app) << Json{
                {"call",admission.call},{"tid",admission.tid},
                {"command_id",std::string(admission.command_id.data(),admission.id_bytes)},
                {"timestamp",std::string(admission.timestamp.data(),admission.timestamp_bytes)},
                {"timeout_ms",admission.timeout_ms},{"input_fits",admission.input_fits},
                {"parse_matches",admission.parse_matches},{"phase",admission.phase},
                {"pair_wall_hits",admission.pair_wall_hits},{"pair_mono_hits",admission.pair_mono_hits},
                {"parsed_us",admission.parsed_us},{"wall_us",admission.wall_us},{"mono_us",admission.mono_us},
                {"accepted",admission.accepted},{"dispatch",admission.dispatch},{"deadline_us",admission.deadline_us},
                {"ambiguous",admission.ambiguous},{"admit_caller",admission.admit_caller},
                {"parse_caller",admission.parse_caller},{"wall_caller",admission.wall_caller},
                {"mono_caller",admission.mono_caller}}.dump() << '\n';
        }
        const auto drain_legacy=[&](Shared* mapping) {
        auto& legacy = mapping->legacy;
        auto tail = pt::Load(legacy.tail); const auto head = pt::Load(legacy.head);
        while (tail < head) {
            const auto e = legacy.events[tail++ % pt::kCapacity]; child.push_back(e);
            const auto& p = e.packet;
            child_out << unsigned(e.kind) << '\t' << e.at << '\t' << e.tid << '\t' << e.physical
                << '\t' << unsigned(p.op) << '\t' << p.slot << '\t' << p.request_seq << '\t' << p.deadline_us
                << '\t' << p.completed_us << '\t' << e.result << '\t' << e.saved_errno << '\t' << p.error
                << '\t' << p.generation.module << '\t' << p.generation.helper << '\t';
            for (auto v : p.generation.boot) child_out << std::hex << std::setw(2) << std::setfill('0') << unsigned(v);
            child_out << std::dec << '\t'; Frame(child_out, p.frame); child_out << '\n';
        }
        pt::Store(legacy.tail, tail);
        };
        drain_legacy(shared);if(next_shared)drain_legacy(next_shared);
        DrainScripts();
        ApiSample sample{};while(context->api.Pop(sample)) api_samples.push_back(sample);
        SdkEvent sdk{};while(context->sdk_events.Pop(sdk)) sdk_events.push_back(sdk);
        SdkBoundaryCopy copied{};while(context->boundary_copies.Pop(copied)) {boundary_latest=copied;boundary_copies.push_back(copied);}
        for (unsigned slot = 0; slot < 2; ++slot) {
            ModuleEvent e;
            while (TakeModule(slot, e)) {
                modules.push_back(e); module_out << e.at << '\t' << e.tid << '\t' << e.slot << '\t' << e.send << '\t' << e.enter
                    << '\t' << e.has_frame << '\t' << e.error << '\t' << e.saved_errno << '\t'; Frame(module_out, e.frame); module_out << '\n';
            }
        }
        DrainObservations();
        ReplyCopy reply_copy;
        while (TakeReply(reply_copy)) {
            ReplyObservation r{}; r.at = reply_copy.at; r.tid = reply_copy.tid;
            r.error = reply_copy.error; r.saved_errno = reply_copy.saved_errno;
            r.route.assign(reply_copy.route.data(), reply_copy.route_bytes);
            Require(r.reply.ParseFromArray(reply_copy.data.data(), static_cast<int>(reply_copy.bytes)), "outbound IPC decode");
            std::ofstream raw(output + "/rt-reply-" + std::to_string(replies.size() + 1) + ".bin", std::ios::binary);
            raw.write(reply_copy.data.data(), reply_copy.bytes);
            std::ofstream(output + "/rt-reply.tsv", std::ios::app) << r.at << '\t' << r.tid << '\t' << r.error << '\t' << r.saved_errno
                << '\t' << security::EncodeBase64(std::vector<std::uint8_t>(r.route.begin(),r.route.end())) << '\t' << r.reply.ShortDebugString() << '\n';
            replies.push_back(std::move(r));
        }
        StateCopy s;
        while (context->states.Pop(s)) { state.ParseFromArray(s.data.data(), static_cast<int>(s.bytes)); state_out << MonotonicUs() << '\t' << state.ShortDebugString() << '\n'; }
        if (direct) { ipc::Reply reply; while (direct->Poll(reply)) { ipc_replies.push_back(reply); if (reply.has_message()) { network.push_back(reply.message()); headers.push_back({false,0}); } network_out << MonotonicUs() << "\tIPC\t" << reply.ShortDebugString() << '\n'; } }
        if (socket < 0) return;
        for (;;) {
            std::uint8_t bytes[8192]; const auto n = ::recv(socket, bytes, sizeof(bytes), MSG_DONTWAIT);
            if (n <= 0) break;
            pending.insert(pending.end(), bytes, bytes + n);
        }
        while (pending.size() >= 4) {
            const auto size = (std::size_t{pending[0]} << 24) | (std::size_t{pending[1]} << 16) | (std::size_t{pending[2]} << 8) | pending[3];
            Require(size >= 10 && size <= 1048576, "network frame length"); if (pending.size() < size) break;
            const auto f = DecodeFrame(pending.data() + 4, size - 4); Require(f.ok(), "network frame decode");
            protocol::Message m; Require(m.ParseFromArray(f.value().payload.data(), static_cast<int>(f.value().payload.size())), "protobuf decode");
            network.push_back(m); headers.push_back({true,f.value().seq_num});
            network_out << MonotonicUs() << "\tRX\t" << f.value().seq_num << '\t' << m.ShortDebugString() << '\n';
            std::ofstream raw(output + "/network-rx-" + std::to_string(network.size()) + ".bin", std::ios::binary);
            raw.write(reinterpret_cast<const char*>(pending.data()), static_cast<std::streamsize>(size));
            pending.erase(pending.begin(), pending.begin() + static_cast<std::ptrdiff_t>(size));
        }
    }
    void WriteSdkEvidence() {
        std::ofstream events(output+"/sdk.jsonl"),samples(output+"/api.jsonl"),copies(output+"/boundary.jsonl");
        std::ofstream binary(output+"/sdk-events.bin",std::ios::binary);
        binary.write(reinterpret_cast<const char*>(sdk_events.data()),sdk_events.size()*sizeof(SdkEvent));
        const auto generation=[](const IpcGeneration& g){return Json{{"boot",g.boot},{"module",g.module},{"helper",g.helper}};};
        // Render the fixed integer/bool schema in Json's lexicographic key order.
        // 32 bytes cover every <=64-bit decimal integer, including INT64_MIN.
        const auto append_value = [](std::string& text, const auto value) {
            using T = std::decay_t<decltype(value)>;
            static_assert(std::is_integral_v<T> && sizeof(T) <= sizeof(std::uint64_t));
            if constexpr (std::is_same_v<T, bool>) {
                text += value ? "true" : "false";
            } else {
                char digits[32];
                const auto converted = std::to_chars(digits, digits + sizeof(digits), value);
                text.append(digits, converted.ptr);
            }
        };
        // Compare every byte, including bytes beyond frame DLC; never reuse text
        // for a changed payload. These byte arrays contain no padding.
        const auto cache_bytes = [&](const auto& source, const auto* previous,
                                     std::string& text) {
            if (previous && std::memcmp(source.data(), previous->data(),
                                       source.size() * sizeof(source[0])) == 0) return;
            text.clear();
            text += '[';
            bool first = true;
            for (const auto value : source) {
                if (!first) text += ',';
                first = false;
                append_value(text, value);
            }
            text += ']';
        };
        // Keep strict Json string escaping and invalid-UTF8 rejection. Compare
        // full fixed buffers so every changed byte invalidates the cache.
        const auto cache_string = [](const char* source, const char* previous,
                                     std::size_t size, std::string& text) {
            if (!previous || std::memcmp(source, previous, size) != 0)
                text = Json(source).dump();
        };
        std::string line;
        line.reserve(2048);
        std::string cached_frame_data;
        std::string cached_hal_data;
        std::string cached_hal_serial;
        std::string cached_packet_generation_boot;
        std::string cached_serial;
        const SdkEvent* previous = nullptr;
        for (const auto& e : sdk_events) {
            cache_bytes(e.frame.data, previous ? &previous->frame.data : nullptr, cached_frame_data);
            cache_bytes(e.trace.data, previous ? &previous->trace.data : nullptr, cached_hal_data);
            cache_string(e.trace.serial.data(), previous ? previous->trace.serial.data() : nullptr,
                         e.trace.serial.size(), cached_hal_serial);
            cache_bytes(e.packet.generation.boot, previous ? &previous->packet.generation.boot : nullptr, cached_packet_generation_boot);
            cache_string(e.serial, previous ? previous->serial : nullptr,
                         sizeof(e.serial), cached_serial);
            line.clear();
            line += "{\"at\":";
            append_value(line, e.at);
            line += ",\"call\":";
            append_value(line, unsigned(e.call));
            line += ",\"call_id\":";
            append_value(line, e.call_id);
            line += ",\"count\":";
            append_value(line, e.count);
            line += ",\"device_index\":";
            append_value(line, e.device_index);
            line += ",\"errno\":";
            append_value(line, e.saved_errno);
            line += ",\"frame\":{\"data\":";
            line += cached_frame_data;
            line += ",\"dlc\":";
            append_value(line, e.frame.dlc);
            line += ",\"extended\":";
            append_value(line, e.frame.extended);
            line += ",\"fd\":";
            append_value(line, e.frame.fd);
            line += ",\"id\":";
            append_value(line, e.frame.id);
            line += ",\"remote\":";
            append_value(line, e.frame.remote);
            line += "},\"hal\":{\"at\":";
            append_value(line, e.trace.monotonic_us);
            line += ",\"data\":";
            line += cached_hal_data;
            line += ",\"direction\":";
            append_value(line, unsigned(e.trace.direction));
            line += ",\"dlc\":";
            append_value(line, e.trace.dlc);
            line += ",\"fd\":";
            append_value(line, e.trace.fd);
            line += ",\"id\":";
            append_value(line, e.trace.id);
            line += ",\"phase\":";
            append_value(line, unsigned(e.trace.phase));
            line += ",\"raw_flags\":";
            append_value(line, e.trace.raw_flags);
            line += ",\"result\":";
            append_value(line, e.trace.sdk_result);
            line += ",\"sdk_invoked\":";
            append_value(line, e.trace.sdk_invoked);
            line += ",\"serial\":";
            line += cached_hal_serial;
            line += "},\"ordinal\":";
            append_value(line, e.ordinal);
            line += ",\"packet\":{\"completed\":";
            append_value(line, e.packet.completed_us);
            line += ",\"deadline\":";
            append_value(line, e.packet.deadline_us);
            line += ",\"generation\":{\"boot\":";
            line += cached_packet_generation_boot;
            line += ",\"helper\":";
            append_value(line, e.packet.generation.helper);
            line += ",\"module\":";
            append_value(line, e.packet.generation.module);
            line += "},\"op\":";
            append_value(line, unsigned(e.packet.op));
            line += ",\"seq\":";
            append_value(line, e.packet.request_seq);
            line += ",\"slot\":";
            append_value(line, e.packet.slot);
            line += "},\"phase\":";
            append_value(line, unsigned(e.phase));
            line += ",\"physical\":";
            append_value(line, e.physical);
            line += ",\"pid\":";
            append_value(line, e.pid);
            line += ",\"result\":";
            append_value(line, e.result);
            line += ",\"serial\":";
            line += cached_serial;
            line += ",\"slot\":";
            append_value(line, e.slot);
            line += ",\"tid\":";
            append_value(line, e.tid);
            line += ",\"type\":";
            append_value(line, e.type);
            line += ",\"wait\":";
            append_value(line, e.wait);
            line += "}\n";
            events.write(line.data(), static_cast<std::streamsize>(line.size()));
            previous = &e;
        }
        for(const auto& a:api_samples) samples<<Json{{"entry",a.entry},{"exit",a.exit},{"tid",a.tid},{"fault_epoch",a.fault_epoch},
            {"method",a.method},{"instance",a.instance},{"source",a.source},{"ready",a.ready},{"error",a.error},{"ticket",a.ticket},{"generation",generation(a.generation)}}.dump()<<'\n';
        for(const auto& c:boundary_copies) {
            Json j{{"at",c.at},{"tid",c.tid},{"sequence",c.sequence},{"ticks",c.ticks},{"generation_index",c.generation_index},{"retired",c.retired}};
            for(unsigned id=1;id<=2;++id) {const auto&r=c.endpoints[id];j["endpoints"].push_back({{"instance",id},{"binding_ready",c.ready[id]},
                {"generation",generation(c.generation[id])},{"transport_open",r.transport_open},{"owner_ready",r.owner_ready},{"cleanup_complete",r.cleanup_complete},
                {"error",int(r.error)},{"physical_open_count",r.physical_open_count},{"local_open",c.local_open[id]}});}
            copies<<j.dump()<<'\n';
        }
    }
    void CloseSdk() {
        if(closed)return;closed=true;const auto start=MonotonicUs();
        direct.reset();boundary_running=false;if(boundary.joinable())boundary.join();Drain();
        RetireModuleProducers();RetireReplyProducer();WriteSdkEvidence();
        KM3_CHECK(ReplyHits()>reply_hits_before);KM3_CHECK_EQ(ReplyOverflow(),std::uint64_t{0});
        KM3_CHECK(boundary_error.empty());KM3_CHECK(context->order_ok&&context->finalized);
        KM3_CHECK_EQ(context->endpoints,0U);KM3_CHECK_EQ(context->proxies,0U);KM3_CHECK_EQ(context->drops.load(),std::uint64_t{0});
        Json lifetime{{"directory",directory},{"boundary_error",boundary_error},{"cleanup_us",MonotonicUs()-start},
            {"endpoints",context->endpoints},{"proxies",context->proxies},{"drops",context->drops.load()},
            {"rt_wrap_hits",ReplyHits()-reply_hits_before},{"rt_copied_replies",replies.size()}};
        for(auto* mapping:{shared,next_shared}) if(mapping) {
            KM3_CHECK_EQ(pt::Load(mapping->legacy.invalid),std::uint64_t{0});KM3_CHECK_EQ(pt::Load(mapping->legacy.overflow),std::uint64_t{0});
            KM3_CHECK_EQ(pt::Load(mapping->sdk.invalid),std::uint64_t{0});KM3_CHECK_EQ(pt::Load(mapping->sdk.overflow),std::uint64_t{0});
            KM3_CHECK_EQ(pt::Load(mapping->sdk.head),pt::Load(mapping->sdk.tail));
            KM3_CHECK_EQ(pt::Load(mapping->legacy.head),pt::Load(mapping->legacy.tail));
            const auto pid=static_cast<pid_t>(pt::Load(mapping->legacy.helper_pid));int status=0;
            if(pid>0) {errno=0;KM3_CHECK(::kill(pid,0)==-1&&errno==ESRCH);errno=0;KM3_CHECK(::waitpid(pid,&status,WNOHANG)==-1&&errno==ECHILD);}
            lifetime["helpers"].push_back({{"pid",pid},{"finished",pt::Load(mapping->legacy.finished)}});
            ::munmap(mapping,sizeof(Shared));
        }
        shared=next_shared=nullptr;std::filesystem::remove_all(directory);KM3_CHECK(!std::filesystem::exists(directory));
        lifetime["directory_absent"]=!std::filesystem::exists(directory);lifetime["elapsed_us"]=MonotonicUs()-start;
        std::ofstream(output+"/lifetime.json")<<lifetime.dump(2);KM3_CHECK(MonotonicUs()-start<5000000);
        child_out.flush();module_out.flush();binding_out.flush();network_out.flush();state_out.flush();
    }
    void Close() {
        if(context->sdk) {CloseSdk();return;}
        if (closed) return;
        closed = true;
        const auto start = MonotonicUs();
        if (submit_release_pending) {
            BoundaryScriptControl cancel{}; cancel.kind = BoundaryScriptControl::CancelSubmitRelease;
            cancel.descriptor.script_id = submit_release_script;
            if (!context->script_controls.Push(cancel)) ++context->drops;
        }
        if (context->p65) ReleaseP65();
        if (store) store->Shutdown();
        if (socket >= 0) { ::close(socket); socket = -1; }
        core_running = false;
        const auto before_core_join = MonotonicUs();
        if (core_thread.joinable()) core_thread.join();
        const auto after_core_join = MonotonicUs();
        direct.reset(); boundary_running = false;
        const auto before_boundary_join = MonotonicUs();
        if (boundary.joinable()) boundary.join();
        const auto after_boundary_join = MonotonicUs();
        Drain();
        const auto after_final_drain = MonotonicUs();
        RetireModuleProducers();
        RetireReplyProducer();
        RetireAdmissionClockProducers();
        if (!submit_release_copies.empty()) {
            std::ofstream raw(output + "/submit-release.bin", std::ios::binary);
            raw.write(reinterpret_cast<const char*>(submit_release_copies.data()),
                      static_cast<std::streamsize>(submit_release_copies.size()*sizeof(SubmitReleaseCopy)));
            std::ofstream out(output + "/submit-release.jsonl");
            for (const auto& e : submit_release_copies) out << Json{
                {"kind",unsigned(e.kind)},{"trigger",unsigned(e.trigger)},{"at",e.at},{"tid",e.tid},{"main_at",e.main_at},
                {"armed_at",e.armed_at},{"arm_sequence",e.arm_sequence},{"release_sequence",e.release_sequence},
                {"instance",e.instance},{"script",e.script_id},{"error",e.error},{"submit_error",e.submit_error},{"ticket",e.ticket},
                {"submit_entry",e.submit_entry},{"submit_return",e.submit_return},{"enqueue_at",e.enqueue_at},
                {"outside_guard",e.outside_guard},{"cleanup",e.cleanup},
                {"stop",{{"instance",e.stop.instance_id},{"reason",unsigned(e.stop.reason)},
                    {"deadline",e.stop.deadline_mono_us}}},
                {"stop_entry",e.stop_entry},{"stop_return",e.stop_return},{"api_source",e.api_source},
                {"stop_error",e.stop_error},
                {"stop_generation",{{"module",e.stop_generation.module},{"helper",e.stop_generation.helper},
                    {"boot",e.stop_generation.boot}}},
                {"mailbox_epoch_observed",e.mailbox_epoch_observed},
                {"boundary_epoch_before",e.boundary_epoch_before},{"boundary_epoch_after",e.boundary_epoch_after},
                {"generation",{{"module",e.generation.module},{"helper",e.generation.helper},{"boot",e.generation.boot}}},
                {"command",{{"instance",e.command.instance_id},{"operation",unsigned(e.command.operation)},
                    {"deadline",e.command.deadline_mono_us},{"payload_kind",unsigned(e.command.payload.kind)},
                    {"value",e.command.payload.value},{"direction",unsigned(e.command.payload.direction)},
                    {"enabled",e.command.payload.enabled},{"channel",e.command.payload.channel}}},
                {"gate",{{"at",e.gate.at},{"tid",e.gate.tid},{"tx_at",e.gate.tx_at},{"epoch",e.gate.epoch},
                    {"packet_seq",e.gate.packet.request_seq},{"deadline",e.gate.packet.deadline_us}}},
                {"child",{{"kind",unsigned(e.child.kind)},{"at",e.child.at},{"tid",e.child.tid},
                    {"sequence",e.child.sequence},{"tx_at",e.child.tx_at}}}}.dump() << '\n';
        }
        KM3_CHECK(!context->submit_release_active && !submit_release_pending);
        KM3_CHECK(context->script_controls.Empty());
        KM3_CHECK_EQ(context->script_controls.Dropped(),std::uint64_t{0});
        KM3_CHECK_EQ(context->submit_release_copies.Dropped(),std::uint64_t{0});
        if (context->p65) {
            InstallP65Probe(1,nullptr);
            KM3_CHECK(!p65_probe.timed_out.load());
            std::ofstream raw(output+"/p65-events.bin",std::ios::binary);
            raw.write(reinterpret_cast<const char*>(p65_events.data()),p65_events.size()*sizeof(P65Event));
            std::ofstream records(output+"/p65-events.jsonl");
            for (const auto& e:p65_events) records << Json{{"at",e.at},{"pid",e.pid},{"tid",e.tid},
                {"call_id",e.call_id},{"sequence",e.sequence},{"kind",unsigned(e.kind)},
                {"module_index",e.module_index},{"physical",e.physical},{"slot",e.slot},
                {"joint",e.joint},{"mid",e.mid},{"old_mid",e.old_mid},{"tx_at",e.tx_at},{"due",e.due},
                {"occurrence",e.occurrence},{"sdk_result",e.sdk_result},{"errno",e.saved_errno},
                {"tx",{{"id",e.tx.id},{"fd",e.tx.fd},{"bitrate_switch",e.tx.bitrate_switch},{"dlc",e.tx.dlc},{"extended",e.tx.extended},{"remote",e.tx.remote},{"data",e.tx.data}}},
                {"rx",{{"id",e.rx.id},{"fd",e.rx.fd},{"bitrate_switch",e.rx.bitrate_switch},{"dlc",e.rx.dlc},{"extended",e.rx.extended},{"remote",e.rx.remote},{"data",e.rx.data}}},
                {"packet",{{"op",unsigned(e.packet.op)},{"deadline",e.packet.deadline_us},{"completed",e.packet.completed_us},{"seq",e.packet.request_seq},{"slot",e.packet.slot},
                    {"module",e.packet.generation.module},{"helper",e.packet.generation.helper},{"boot",e.packet.generation.boot}}}}.dump()<<'\n';
            // Retain contexts through a real post-join observation interval and
            // subsequent evidence serialization, with a callback-visible canary.
            std::array<std::uint64_t,2> joined_accesses{};
            for (unsigned i=0;i<2;++i) {
                joined_accesses[i]=p65_hooks[i].accesses.load();
                p65_hooks[i].retired=true;
                KM3_CHECK(!p65_hooks[i].timed_out.load());
            }
            const auto canary_until=MonotonicUs()+2000;
            while (MonotonicUs()<canary_until) std::this_thread::yield();
            std::ofstream canary(output+"/p65-context-after-join.jsonl");
            for (unsigned i=0;i<2;++i) {
                const auto& h=p65_hooks[i];
                KM3_CHECK_EQ(h.accesses.load(),joined_accesses[i]);
                KM3_CHECK_EQ(h.postjoin_accesses.load(),std::uint64_t{0});
                canary<<Json{{"physical",i},{"joined",joined_accesses[i]},
                    {"after_interval",h.accesses.load()},{"postjoin_accesses",h.postjoin_accesses.load()},
                    {"until",canary_until},{"observed_at",MonotonicUs()}}.dump()<<'\n';
            }
            std::ofstream module_binary(output+"/module-events.bin",std::ios::binary);
            module_binary.write(reinterpret_cast<const char*>(modules.data()),modules.size()*sizeof(ModuleEvent));
            std::ofstream module_json(output+"/module-events.jsonl");
            for (const auto& e:modules) module_json<<Json{{"at",e.at},{"tid",e.tid},{"slot",e.slot},
                {"send",e.send},{"enter",e.enter},{"has_frame",e.has_frame},{"error",e.error},{"errno",e.saved_errno},
                {"call_id",e.call_id},{"module_identity",e.module_identity},{"phase",e.phase},
                {"generation",{{"boot",e.generation.boot},{"module",e.generation.module},{"helper",e.generation.helper}}},
                {"frame",{{"id",e.frame.id},{"fd",e.frame.fd},{"bitrate_switch",e.frame.bitrate_switch},{"dlc",e.frame.dlc},
                    {"extended",e.frame.extended},{"remote",e.frame.remote},{"data",e.frame.data}}}}.dump()<<'\n';
            for (auto* mapping:{p65_shared,p65_next}) if(mapping) {
                KM3_CHECK_EQ(pt::Load(mapping->events.invalid),std::uint64_t{0});
                KM3_CHECK_EQ(pt::Load(mapping->events.overflow),std::uint64_t{0});
                KM3_CHECK_EQ(pt::Load(mapping->events.head),pt::Load(mapping->events.tail));
                KM3_CHECK_EQ(pt::Load(mapping->controls.invalid),std::uint64_t{0});
                KM3_CHECK_EQ(pt::Load(mapping->controls.overflow),std::uint64_t{0});
                const auto pid=static_cast<pid_t>(pt::Load(mapping->base.legacy.helper_pid));int status=0;
                if(pid>0) {errno=0;KM3_CHECK(::kill(pid,0)==-1&&errno==ESRCH);errno=0;KM3_CHECK(::waitpid(pid,&status,WNOHANG)==-1&&errno==ECHILD);}
            }
        }
        const auto before_sdk_serialization = MonotonicUs();
        auto after_sdk_serialization = before_sdk_serialization;
        if (options.observe_sdk || context->p65) {
            WriteSdkEvidence();
            after_sdk_serialization = MonotonicUs();
            std::ofstream raw(output + "/scripts.bin", std::ios::binary);
            raw.write(reinterpret_cast<const char*>(script_events.data()),script_events.size()*sizeof(ScriptEvent));
            std::ofstream out(output + "/scripts.jsonl");
            // Render the fixed integer/bool schema in Json's lexicographic key order.
            // 32 bytes cover every <=64-bit decimal integer, including INT64_MIN.
            const auto append_value = [](std::string& text, const auto value) {
                using T = std::decay_t<decltype(value)>;
                static_assert(std::is_integral_v<T> && sizeof(T) <= sizeof(std::uint64_t));
                if constexpr (std::is_same_v<T, bool>) {
                    text += value ? "true" : "false";
                } else {
                    char digits[32];
                    const auto converted = std::to_chars(digits, digits + sizeof(digits), value);
                    text.append(digits, converted.ptr);
                }
            };
            // Compare every byte, including bytes beyond frame DLC; never reuse text
            // for a changed payload. These byte arrays contain no padding.
            const auto cache_bytes = [&](const auto& source, const auto* previous,
                                         std::string& text) {
                if (previous && std::memcmp(source.data(), previous->data(),
                                           source.size() * sizeof(source[0])) == 0) return;
                text.clear();
                text += '[';
                bool first = true;
                for (const auto value : source) {
                    if (!first) text += ',';
                    first = false;
                    append_value(text, value);
                }
                text += ']';
            };
            std::string line;
            line.reserve(2048);
            std::string cached_packet_boot;
            std::string cached_reply_data;
            std::string cached_request_data;
            std::string cached_waiting_data;
            const ScriptEvent* previous = nullptr;
            for (const auto& e : script_events) {
                cache_bytes(e.packet.generation.boot, previous ? &previous->packet.generation.boot : nullptr, cached_packet_boot);
                cache_bytes(e.reply.data, previous ? &previous->reply.data : nullptr, cached_reply_data);
                cache_bytes(e.request.data, previous ? &previous->request.data : nullptr, cached_request_data);
                cache_bytes(e.waiting.data, previous ? &previous->waiting.data : nullptr, cached_waiting_data);
                line.clear();
                line += "{\"at\":";
                append_value(line, e.at);
                line += ",\"consumed\":";
                append_value(line, e.consumed);
                line += ",\"controlword\":";
                append_value(line, e.controlword);
                line += ",\"due\":";
                append_value(line, e.due);
                line += ",\"epoch\":";
                append_value(line, e.epoch);
                line += ",\"error_register\":";
                append_value(line, e.error_register);
                line += ",\"history\":";
                append_value(line, e.history);
                line += ",\"hits\":";
                append_value(line, e.hits);
                line += ",\"kind\":";
                append_value(line, unsigned(e.kind));
                line += ",\"mask\":";
                append_value(line, e.mask);
                line += ",\"node\":";
                append_value(line, e.node);
                line += ",\"packet\":{\"boot\":";
                line += cached_packet_boot;
                line += ",\"completed\":";
                append_value(line, e.packet.completed_us);
                line += ",\"deadline\":";
                append_value(line, e.packet.deadline_us);
                line += ",\"helper\":";
                append_value(line, e.packet.generation.helper);
                line += ",\"module\":";
                append_value(line, e.packet.generation.module);
                line += ",\"op\":";
                append_value(line, unsigned(e.packet.op));
                line += ",\"seq\":";
                append_value(line, e.packet.request_seq);
                line += ",\"slot\":";
                append_value(line, e.packet.slot);
                line += "},\"phase\":";
                append_value(line, unsigned(e.phase));
                line += ",\"position\":";
                append_value(line, e.position);
                line += ",\"raw_statusword\":";
                append_value(line, e.statusword);
                line += ",\"reply\":{\"data\":";
                line += cached_reply_data;
                line += ",\"id\":";
                append_value(line, e.reply.id);
                line += "},\"request\":{\"data\":";
                line += cached_request_data;
                line += ",\"id\":";
                append_value(line, e.request.id);
                line += "},\"script\":";
                append_value(line, e.script_id);
                line += ",\"sequence\":";
                append_value(line, e.sequence);
                line += ",\"staged\":";
                append_value(line, e.staged);
                line += ",\"target\":";
                append_value(line, e.target);
                line += ",\"tid\":";
                append_value(line, e.tid);
                line += ",\"tx_at\":";
                append_value(line, e.tx_at);
                line += ",\"waiting\":{\"data\":";
                line += cached_waiting_data;
                line += ",\"id\":";
                append_value(line, e.waiting.id);
                line += "}}\n";
                out.write(line.data(), static_cast<std::streamsize>(line.size()));
                previous = &e;
            }
            for (const auto* r : {&shared->sdk}) {
                KM3_CHECK_EQ(pt::Load(r->invalid),std::uint64_t{0}); KM3_CHECK_EQ(pt::Load(r->overflow),std::uint64_t{0});
                KM3_CHECK_EQ(pt::Load(r->head),pt::Load(r->tail));
            }
            KM3_CHECK_EQ(pt::Load(shared->controls.invalid),std::uint64_t{0});
            KM3_CHECK_EQ(pt::Load(shared->controls.overflow),std::uint64_t{0});
            KM3_CHECK_EQ(pt::Load(shared->controls.head),pt::Load(shared->controls.tail));
            KM3_CHECK_EQ(pt::Load(shared->scripts.invalid),std::uint64_t{0});
            KM3_CHECK_EQ(pt::Load(shared->scripts.overflow),std::uint64_t{0});
            KM3_CHECK_EQ(pt::Load(shared->scripts.head),pt::Load(shared->scripts.tail));
        }
        const auto after_script_serialization = MonotonicUs();
        std::ofstream(output + "/admission-process-maps.txt") << ReadFile("/proc/self/maps");
        KM3_CHECK(ReplyHits() > reply_hits_before);
        KM3_CHECK(!replies.empty());
        KM3_CHECK_EQ(ReplyOverflow(), std::uint64_t{0});
        KM3_CHECK_EQ(headers.size(), network.size());
        std::ofstream(output + "/oracle-observers.json") << Json{{"rt_wrap_hits",ReplyHits()-reply_hits_before},
            {"rt_copied_replies",replies.size()},{"rt_overflow",ReplyOverflow()},
            {"framed_messages",std::count_if(headers.begin(),headers.end(),[](const auto& h){return h.framed;})}}.dump(2);
        // Additive diagnosis stays inside the original serialization-inclusive
        // Close budget; retain every original SDK/script record and guard.
        std::ofstream(output + "/close-phases.json") << Json{{"start",start},
            {"before_core_join",before_core_join},{"after_core_join",after_core_join},
            {"before_boundary_join",before_boundary_join},{"after_boundary_join",after_boundary_join},
            {"after_final_drain",after_final_drain},{"before_sdk_serialization",before_sdk_serialization},
            {"after_sdk_serialization",after_sdk_serialization},
            {"after_script_serialization",after_script_serialization},
            {"core_join_us",after_core_join-before_core_join},
            {"boundary_join_us",after_boundary_join-before_boundary_join},
            {"final_drain_us",after_final_drain-after_boundary_join},
            {"sdk_serialization_us",after_sdk_serialization-before_sdk_serialization},
            {"script_serialization_us",after_script_serialization-after_sdk_serialization},
            {"sdk_events",sdk_events.size()},{"script_events",script_events.size()},
            {"elapsed_before_diagnostic_us",MonotonicUs()-start}}.dump(2);
        KM3_CHECK(MonotonicUs() - start < 5000000);
        KM3_CHECK(context->order_ok && context->finalized);
        KM3_CHECK_EQ(context->endpoints, 0U); KM3_CHECK_EQ(context->proxies, 0U);
        KM3_CHECK_EQ(context->drops.load(), std::uint64_t{0});
        KM3_CHECK_EQ(pt::Load(shared->legacy.invalid), std::uint64_t{0});
        KM3_CHECK_EQ(pt::Load(shared->legacy.overflow), std::uint64_t{0});
        const auto pid = static_cast<pid_t>(pt::Load(shared->legacy.helper_pid));
        int status = 0;
        if (pid > 0) { errno = 0; KM3_CHECK(::kill(pid,0) == -1 && errno == ESRCH); errno = 0; KM3_CHECK(::waitpid(pid,&status,WNOHANG) == -1 && errno == ECHILD); }
        std::ofstream(output + "/lifetime.json") << Json{{"directory",directory},{"helper_pid",pid},{"core_result",core_result},
            {"finished",pt::Load(shared->legacy.finished)},{"cleanup_us",MonotonicUs()-start},{"boundary_error",boundary_error},
            {"endpoints",context->endpoints},{"proxies",context->proxies},{"drops",context->drops.load()}}.dump(2);
        for (const auto& e : child) if (e.kind == pt::Kind::Tx && e.packet.frame.fd) for (unsigned j=1;j<=6;++j) {
            const auto& d=e.packet.frame.data; const auto o=2+10*(j-1);
            const bool special=std::all_of(d.begin()+o,d.begin()+o+9,[](auto b){return b==0xff;});
            KM3_CHECK(!(special&&(d[o+9]==0xfd||d[o+9]==0xef)));
        }
        child_out.flush();module_out.flush();binding_out.flush();network_out.flush();state_out.flush();
        if (store) { std::ofstream(output + "/replay-final.json") << ReadFile(cfg.replay_state_file); }
        if (p65_next) { ::munmap(p65_next,sizeof(P65Shared));p65_next=nullptr;next_shared=nullptr; }
        ::munmap(shared, context->p65 ? sizeof(P65Shared) : sizeof(Shared)); shared = nullptr;p65_shared=nullptr;
        std::filesystem::remove_all(directory);
        KM3_CHECK(!std::filesystem::exists(directory));
    }
    ~Impl() { Close(); }
};
Fixture::Fixture(std::string name, std::string helper, std::string evidence, Options opts)
    : impl_(std::make_unique<Impl>(std::move(name),std::move(helper),std::move(evidence),opts)) {
    const auto start = MonotonicUs();
    const auto deadline = std::min(case_deadline, start + 2500000);
    std::uint64_t boundary_at = 0, stage_at = 0, before_core = 0;
    bool staged = false;
    const auto write_stage = [&](const char* result) {
        Json j{{"start_mono_us", start}, {"deadline_mono_us", deadline},
            {"boundary_ready_mono_us", boundary_at}, {"stage_mono_us", stage_at},
            {"before_core_mono_us", before_core}, {"elapsed_us", MonotonicUs()-start},
            {"core", opts.core}, {"cold", opts.cold}, {"staged", staged}, {"result", result},
            {"bypass_reason", !opts.core ? "no_core" : opts.cold ? "cold" : ""},
            {"boundary_state", impl_->state.ShortDebugString()}};
        for (unsigned id=1; id<=2; ++id) {
            const auto& snap = impl_->latest[id];
            j["copied_bindings"].push_back({{"instance",id},{"ready",Ready(id)},
                {"validity",unsigned(snap.validity)},{"sample_seq",snap.sample_seq},
                {"sample_mono_us",snap.sample_mono_us},{"received_mono_us",snap.received_mono_us},
                {"max_age_ms",snap.max_age_ms}});
        }
        std::ofstream(impl_->output + "/startup-stage.json") << j.dump(2);
    };
    const auto remaining = [&]() { const auto now=MonotonicUs(); return now < deadline ? deadline-now : 0; };
    const auto boundary_wait = remaining();
    if (!boundary_wait || !Wait([&]{return impl_->boundary_ready.load();},boundary_wait) || MonotonicUs() >= deadline) {
        write_stage("boundary_timeout"); throw std::runtime_error("boundary startup");
    }
    boundary_at = MonotonicUs();
    if (!impl_->boundary_error.empty()) { write_stage("boundary_error"); throw std::runtime_error(impl_->boundary_error); }
    if (opts.core && !opts.cold) {
        const auto fresh = [](std::uint64_t sample, std::uint64_t received, std::uint32_t age, std::uint64_t now) {
            return age && sample && received >= sample && received <= now && now-sample <= std::uint64_t(age)*1000 && now-received <= std::uint64_t(age)*1000;
        };
        const auto ready = [&] {
            if (opts.p65.enabled) {
                if (!impl_->state.has_message() || !impl_->state.message().has_status()) return false;
                const auto& status=impl_->state.message().status();const auto now=MonotonicUs();
                for (const auto& config:impl_->cfg.instances) {
                    const auto& copy=impl_->latest[config.instance_id];
                    if(!Ready(config.instance_id) || copy.max_age_ms!=config.max_age_ms ||
                        !fresh(copy.sample_mono_us,copy.received_mono_us,copy.max_age_ms,now)) return false;
                    bool cap=false,target=false;
                    for(const auto& c:status.capabilities().targets()) if(c.target_id()==config.runtime_id && c.available())cap=true;
                    for(const auto& t:status.targets()) if(t.target_id()==config.runtime_id && t.validity()==protocol::VALIDITY_VALID &&
                        fresh(t.sample_mono_us(),t.received_mono_us(),t.max_age_ms(),now))target=true;
                    if(!cap || !target)return false;
                }
                return true;
            }
            if (!Ready(1) || !Ready(2) || !impl_->state.has_message() || !impl_->state.message().has_status()) return false;
            const auto& status = impl_->state.message().status(); const auto now = MonotonicUs();
            const std::string boot = "24000000-0000-0000-0000-000000000001";
            if (status.device_id()!=impl_->cfg.device_id || status.boot_id()!=boot || status.schema_version()!=2 ||
                status.validity()!=protocol::VALIDITY_VALID || status.clock_domain()!="device_monotonic" ||
                !status.sample_seq() || !fresh(status.sample_mono_us(),status.received_mono_us(),status.max_age_ms(),now)) return false;
            for (unsigned id=1; id<=2; ++id) {
                const auto& config=impl_->cfg.instances.at(id-1); const auto& copy=impl_->latest[id];
                if (copy.instance_id!=id || copy.max_age_ms!=config.max_age_ms ||
                    !fresh(copy.sample_mono_us,copy.received_mono_us,copy.max_age_ms,now)) return false;
                bool cap=false, target=false;
                for (const auto& c : status.capabilities().targets()) if(c.target_id()==config.runtime_id && c.available()) cap=true;
                for (const auto& t : status.targets()) if(t.target_id()==config.runtime_id && t.boot_id()==boot &&
                    t.clock_domain()=="device_monotonic" && t.validity()==protocol::VALIDITY_VALID && t.sample_seq() &&
                    t.max_age_ms()==config.max_age_ms && fresh(t.sample_mono_us(),t.received_mono_us(),t.max_age_ms(),now)) target=true;
                if (!cap || !target) return false;
            }
            return true;
        };
        const auto stage_wait=remaining();
        if (!stage_wait || !Wait(ready,stage_wait) || MonotonicUs() >= deadline) { stage_at=MonotonicUs(); write_stage("stage_timeout"); throw std::runtime_error("warm startup staging"); }
        staged=true; stage_at=MonotonicUs();
    }
    before_core=MonotonicUs(); write_stage("ready");
    if (opts.core) impl_->StartCore();
    else impl_->direct = std::make_unique<IpcClient>(impl_->cfg.ipc.command_endpoint, impl_->cfg.ipc.state_endpoint);
    if (opts.p65.enabled && opts.core && !opts.cold) {
        // Core installs Direct asynchronously and publishes on its own schedule.
        // Observe a genuine framed STATUS; RT-only readiness is not that receipt.
        // This stage spends only the remainder of the original absolute budget.
        const auto network_start = MonotonicUs();
        std::uint64_t polls = 0, max_poll_us = 0;
        std::size_t observed = 0, selected = impl_->network.size();
        Json received = Json::array();
        const std::string target_boot = "24000000-0000-0000-0000-000000000001";
        const auto local_boot = Boot();
        const auto fresh = [](std::uint64_t sample, std::uint64_t receipt, std::uint32_t age, std::uint64_t now) {
            return age && sample && receipt >= sample && receipt <= now &&
                now-sample <= std::uint64_t(age)*1000 && now-receipt <= std::uint64_t(age)*1000;
        };
        const auto network_ready = [&](std::uint64_t now) {
            if (!impl_->state.has_message() || !impl_->state.message().has_status()) return false;
            const auto& rt = impl_->state.message().status();
            selected = impl_->network.size();
            for (std::size_t i=impl_->network.size(); i>0; --i) if (impl_->network[i-1].has_status()) { selected=i-1; break; }
            if (selected==impl_->network.size() || selected>=impl_->headers.size() || !impl_->headers[selected].framed) return false;
            const auto& message = impl_->network[selected]; const auto& status = message.status();
            // The outer status boot is the published RT source boot, not Core's
            // separate process identity. Target boots remain this fixture's RT boot.
            if (message.type()!=protocol::STATUS_REPORT || status.device_id()!=impl_->cfg.device_id ||
                status.boot_id()!=rt.boot_id() || rt.boot_id()!=target_boot || status.schema_version()!=2 ||
                status.validity()!=protocol::VALIDITY_VALID || status.clock_domain()!="device_monotonic" ||
                !status.sample_seq() || status.max_age_ms()!=impl_->cfg.status_interval_ms*3U ||
                !fresh(status.sample_mono_us(),status.received_mono_us(),status.max_age_ms(),now)) return false;
            for (const auto& config:impl_->cfg.instances) {
                const auto& local = impl_->latest[config.instance_id];
                if (!Ready(config.instance_id) || local.instance_id!=config.instance_id || std::memcmp(local.boot_id.bytes,local_boot.bytes,sizeof(local_boot.bytes))!=0 ||
                    local.max_age_ms!=config.max_age_ms || local.timestamp_source!=driver::TimestampSource::HostReceive ||
                    !fresh(local.sample_mono_us,local.received_mono_us,local.max_age_ms,now) || !NetworkReady(config.runtime_id)) return false;
                bool available=false, valid=false;
                for (const auto& cap:status.capabilities().targets()) if (cap.target_id()==config.runtime_id && cap.available()) available=true;
                for (const auto& target:status.targets()) if (target.target_id()==config.runtime_id && target.boot_id()==target_boot &&
                    target.clock_domain()=="device_monotonic" && target.validity()==protocol::VALIDITY_VALID && target.sample_seq() &&
                    target.timestamp_source()==protocol::TS_HOST_RECEIVE && target.max_age_ms()==config.max_age_ms &&
                    fresh(target.sample_mono_us(),target.received_mono_us(),target.max_age_ms(),now)) valid=true;
                if (!available || !valid) return false;
            }
            return true;
        };
        bool network_staged=false;
        for (;;) {
            const auto now=MonotonicUs();
            if (now>=deadline) break;
            if (network_ready(now)) { network_staged=true; break; }
            const auto poll_start=MonotonicUs();
            if (poll_start>=deadline) break;
            // Poll(0) adds no sleep or newly anchored wait. Drain is nonpreemptible:
            // its observation/IO cost can overrun the deadline and must be reported.
            Poll(0); ++polls;
            const auto polled_at=MonotonicUs(); max_poll_us=std::max(max_poll_us,polled_at-poll_start);
            while (observed<impl_->network.size()) {
                const auto& message=impl_->network[observed]; const auto& header=impl_->headers.at(observed);
                received.push_back({{"index",observed},{"observed_after_poll_mono_us",polled_at},
                    {"framed",header.framed},{"frame_sequence",header.sequence},{"message_type",int(message.type())},
                    {"has_status",message.has_status()},{"message",message.ShortDebugString()}});
                ++observed;
            }
        }
        const auto gate_at=MonotonicUs();
        network_staged=network_staged && gate_at<deadline;
        Json j{{"start_mono_us",start},{"deadline_mono_us",deadline},{"before_core_mono_us",before_core},
            {"network_wait_start_mono_us",network_start},{"remaining_at_network_start_us",network_start<deadline?deadline-network_start:0},
            {"gate_mono_us",gate_at},{"elapsed_us",gate_at-start},{"poll_count",polls},{"max_poll_us",max_poll_us},
            {"deadline_overrun_us",gate_at>deadline?gate_at-deadline:0},{"staged",network_staged},
            {"result",network_staged?"ready":"network_stage_timeout"},{"received_frames",received},
            {"expected_target_boot",target_boot},{"actual_copied_rt_status",impl_->state.message().status().ShortDebugString()},
            {"observation_clock","main thread after actual Poll/Drain; not kernel receive or Core Tick/Accept time"},
            {"return_bound","Poll/Drain and evidence IO are nonpreemptible; absolute budget checked before each Poll and success"}};
        if (selected<impl_->network.size()) {
            j["selected_network_index"]=selected;
            j["selected_status"]=impl_->network[selected].status().ShortDebugString();
        }
        for (const auto& config:impl_->cfg.instances) {
            const auto& local=impl_->latest[config.instance_id];
            j["local_readiness"].push_back({{"instance",config.instance_id},{"runtime_id",config.runtime_id},
                {"ready",Ready(config.instance_id)},{"network_ready",NetworkReady(config.runtime_id)},
                {"sample_seq",local.sample_seq},{"sample_mono_us",local.sample_mono_us},
                {"received_mono_us",local.received_mono_us},{"max_age_ms",local.max_age_ms},
                {"expected_max_age_ms",config.max_age_ms},{"validity",unsigned(local.validity)}});
        }
        std::ofstream(impl_->output+"/startup-network-stage.json") << j.dump(2);
        if (!network_staged) throw std::runtime_error("warm P65 Core network startup staging");
    }
}
Fixture::~Fixture() = default;
void Fixture::Poll(unsigned ms) {
    const auto until=std::min(case_deadline,MonotonicUs()+static_cast<std::uint64_t>(ms)*1000);
    do { impl_->Drain(); if(MonotonicUs()>=until)break;std::this_thread::sleep_for(std::chrono::milliseconds(1)); }while(true);
}
bool Fixture::Wait(const std::function<bool()>& predicate,std::uint64_t duration) {
    const auto until=std::min(case_deadline,MonotonicUs()+duration);
    while(!predicate()&&MonotonicUs()<until) Poll(1);
    impl_->Drain();return predicate();
}
bool Fixture::WaitSignals(const std::function<bool()>& predicate, std::uint64_t deadline) {
    const auto until = std::min(case_deadline, deadline);
    for (;;) {
        impl_->Drain(true);
        if (predicate()) return true;
        if (MonotonicUs() >= until) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}
bool Fixture::Ready(unsigned id) const { return id<impl_->latest.size() && impl_->latest[id].validity==driver::Validity::Valid && impl_->latest[id].sample_seq>0; }
bool Fixture::NetworkReady(const std::string& target) const {
    for(auto it=impl_->network.rbegin();it!=impl_->network.rend();++it) if(it->has_status()) {
        for(const auto& c:it->status().capabilities().targets()) if(c.target_id()==target)return c.available();
        return false;
    }return false;
}
protocol::Message Fixture::Signed(unsigned instance,std::string goal,std::uint32_t timeout,std::string id,std::string type) {
    auto& s=*impl_; core::SystemClock clock;protocol::SignedCommand c;
    const auto seq=++s.sequence;char generated[80];std::snprintf(generated,sizeof(generated),"019c0000-0000-7000-8000-%012llx",(unsigned long long)seq);
    c.command.device_id=s.cfg.device_id;c.command.command_id=id.empty()?generated:id;c.command.command_seq=std::to_string(seq);
    c.command.command_type=type;c.command.priority=2;c.command.timeout_ms=timeout;c.command.ts=FormatRfc3339(WallClockUs());c.command.key_id=s.keys.begin()->first;
    c.message_id=core::NewUuidV4();c.message_ts=FormatRfc3339(WallClockUs());
    c.command.params={{"target_id",s.cfg.instances.at(instance-1).runtime_id},{"position",goal},{"unit",s.cfg.instances.at(instance-1).model=="pmp4010"?"mm":"deg"}};
    if (type=="motion.stop") c.command.params={{"target_id",s.cfg.instances.at(instance-1).runtime_id}};
    if (type=="estop.clear") c.command.params.clear();
    if (type=="estop") { c.estop=true;c.command.priority=1;c.command.params.clear(); }
    const auto canonical=security::CanonicalizeCommand(c.command).value();
    std::unique_ptr<EVP_MD_CTX,decltype(&EVP_MD_CTX_free)> ctx(EVP_MD_CTX_new(),EVP_MD_CTX_free);
    Require(EVP_DigestSignInit(ctx.get(),nullptr,EVP_sha256(),nullptr,s.key.get())==1,"sign init");
    size_t size=0;Require(EVP_DigestSign(ctx.get(),nullptr,&size,reinterpret_cast<const uint8_t*>(canonical.data()),canonical.size())==1,"sign length");
    std::vector<uint8_t> sig(size);Require(EVP_DigestSign(ctx.get(),sig.data(),&size,reinterpret_cast<const uint8_t*>(canonical.data()),canonical.size())==1,"sign");
    sig.resize(size);c.sig=security::EncodeBase64(sig);auto message=core::EncodeCommandMessage(c,clock).value();message.set_seq_num(static_cast<uint32_t>(seq));return message;
}
protocol::Message Fixture::Resign(protocol::Message message, bool unknown) {
    auto decoded=core::DecodeCommandMessage(message, message.type());
    Require(decoded.ok(), "resign decode"); auto c=decoded.value();
    std::unique_ptr<EVP_PKEY,decltype(&EVP_PKEY_free)> other(nullptr,EVP_PKEY_free);
    EVP_PKEY* signing=impl_->key.get();
    if(unknown) {
        std::unique_ptr<EC_KEY,decltype(&EC_KEY_free)> ec(EC_KEY_new_by_curve_name(NID_X9_62_prime256v1),EC_KEY_free);
        Require(ec&&EC_KEY_generate_key(ec.get())==1,"unknown key generate");other.reset(EVP_PKEY_new());
        Require(other&&EVP_PKEY_set1_EC_KEY(other.get(),ec.get())==1,"unknown key");signing=other.get();
        std::vector<uint8_t> spki(i2d_PUBKEY(signing,nullptr));auto* p=spki.data();i2d_PUBKEY(signing,&p);
        c.command.key_id=security::P256KeyId(spki).value();
    }
    auto canonical=security::CanonicalizeCommand(c.command).value();
    std::unique_ptr<EVP_MD_CTX,decltype(&EVP_MD_CTX_free)> ctx(EVP_MD_CTX_new(),EVP_MD_CTX_free);
    Require(EVP_DigestSignInit(ctx.get(),nullptr,EVP_sha256(),nullptr,signing)==1,"resign init");
    size_t n=0;Require(EVP_DigestSign(ctx.get(),nullptr,&n,reinterpret_cast<const uint8_t*>(canonical.data()),canonical.size())==1,"resign size");
    std::vector<uint8_t> sig(n);Require(EVP_DigestSign(ctx.get(),sig.data(),&n,reinterpret_cast<const uint8_t*>(canonical.data()),canonical.size())==1,"resign");
    sig.resize(n);c.sig=security::EncodeBase64(sig);core::SystemClock clock;
    auto out=core::EncodeCommandMessage(c,clock).value();out.set_seq_num(message.seq_num());return out;
}
std::string Fixture::IpcId() const { return impl_->last_ipc_id; }
const driver::DriverSnapshot& Fixture::Latest(unsigned id)const{return impl_->latest.at(id);}
bool Fixture::StopIpc() {
    ipc::Request r;r.set_request_id("stop-"+std::to_string(++impl_->sequence));r.set_channel(ipc::DIRECT);
    auto* m=r.mutable_message();m->set_type(protocol::ESTOP);auto* c=m->mutable_estop()->mutable_command();
    c->set_command_id(r.request_id());c->set_device_id(impl_->cfg.device_id);c->set_timeout_ms(3000);c->set_type(protocol::CMD_ESTOP);c->set_priority(1);
    impl_->last_ipc_id=r.request_id();bool sent=false;
    return Wait([&]{if(!sent)sent=impl_->direct->Send(r).ok();return sent;});
}
bool Fixture::StopTargetIpc(unsigned instance) {
    auto& s = *impl_; ipc::Request r;
    r.set_request_id("target-stop-" + std::to_string(++s.sequence));
    r.set_channel(ipc::DIRECT); r.set_deadline_mono_us(MonotonicUs() + 3000000);
    auto* m = r.mutable_message(); m->set_type(protocol::COMMAND);
    auto* c = m->mutable_command(); c->set_device_id(s.cfg.device_id);
    c->set_command_id(r.request_id()); c->set_type(protocol::CMD_STOP);
    c->set_priority(2); c->set_timeout_ms(3000);
    (*c->mutable_params())["target_id"] = s.cfg.instances.at(instance - 1).runtime_id;
    s.last_ipc_id = r.request_id(); bool sent = false;
    return Wait([&] { if (!sent) sent = s.direct->Send(r).ok(); return sent; });
}
void Fixture::Send(protocol::Message message) {
    auto& s=*impl_;const auto bytes=message.SerializeAsString();
    const auto frame=EncodeFrame(static_cast<FrameType>(message.type()),static_cast<uint16_t>(message.seq_num()),reinterpret_cast<const uint8_t*>(bytes.data()),bytes.size());
    s.network_out<<MonotonicUs()<<"\tTX\t"<<message.seq_num()<<'\t'<<message.ShortDebugString()<<'\n';
    std::ofstream raw(s.output+"/network-tx-"+std::to_string(message.seq_num())+".bin",std::ios::binary);raw.write(reinterpret_cast<const char*>(frame.data()),frame.size());
    size_t done=0;while(done<frame.size()) {const auto n=::send(s.socket,frame.data()+done,frame.size()-done,MSG_NOSIGNAL);if(n<0&&errno==EINTR)continue;Require(n>0,"network send");done+=static_cast<size_t>(n);}
}
bool Fixture::SendIpc(unsigned instance,std::string goal) {
    return SendIpc(instance,std::move(goal),0);
}
bool Fixture::SendIpc(unsigned instance,std::string goal,std::uint64_t signal_deadline_us) {
    auto& s=*impl_;ipc::Request r;r.set_request_id("direct-"+std::to_string(++s.sequence));r.set_channel(ipc::DIRECT);r.set_deadline_mono_us(MonotonicUs()+3000000);
    auto* m=r.mutable_message();m->set_type(protocol::COMMAND);auto* c=m->mutable_command();c->set_device_id(s.cfg.device_id);c->set_command_id(r.request_id());c->set_type(protocol::CMD_SET_LIFT);c->set_priority(2);c->set_timeout_ms(3000);
    (*c->mutable_params())["target_id"]=s.cfg.instances.at(instance-1).runtime_id;(*c->mutable_params())["position"]=goal;(*c->mutable_params())["unit"]=s.cfg.instances.at(instance-1).model=="pmp4010"?"mm":"deg";
    s.last_ipc_id=r.request_id();bool sent=false;
    const auto send=[&]{
        if(!sent) {
            if(signal_deadline_us && MonotonicUs() >= std::min(case_deadline,signal_deadline_us)) return false;
            sent=s.direct->Send(r).ok();
        }
        return sent;
    };
    // Gate users must not enter Wait's unconditional final bulk Drain after Send.
    return signal_deadline_us ? WaitSignals(send,signal_deadline_us) : Wait(send);
}
std::vector<protocol::Message> Fixture::For(const std::string& id) const {
    std::vector<protocol::Message> out;
    for(const auto& m:impl_->network)if((m.has_command_ack()&&m.command_ack().command_id()==id)||(m.has_command_result()&&m.command_result().command_id()==id))out.push_back(m);
    return out;
}
const protocol::CommandResult* Fixture::Terminal(const std::string& id) const {for(const auto& m:impl_->network)if(m.has_command_result()&&m.command_result().command_id()==id)return &m.command_result();return nullptr;}
const protocol::CommandAck* Fixture::Ack(const std::string& id) const {for(const auto& m:impl_->network)if(m.has_command_ack()&&m.command_ack().command_id()==id)return &m.command_ack();return nullptr;}
bool Fixture::CheckDurable(const std::string& id) {
    const auto disk=Json::parse(Disk());if(!disk.at("commands").contains(id))return false;
    const auto& record=disk.at("commands").at(id);if(record.at("phase")!="terminal")return false;
    const auto b=security::DecodeBase64(record.at("result").get<std::string>());if(!b)return false;
    protocol::CommandResult result;if(!result.ParseFromArray(b.value().data(),static_cast<int>(b.value().size())))return false;
    const auto* actual=Terminal(id);
    bool same=actual&&actual->command_id()==result.command_id()&&actual->success()==result.success()&&
        actual->error_code()==result.error_code()&&actual->message()==result.message()&&actual->data_size()==result.data_size();
    if (actual) for (const auto& entry:result.data()) {
        const auto found=actual->data().find(entry.first);
        same= same && found!=actual->data().end() && found->second==entry.second;
    }
    std::ofstream(impl_->output+"/durable-"+id+".json")<<disk.dump(2);
    return same&&disk.at("keys").at(impl_->keys.begin()->first).at("high_seq").get<std::string>()==std::to_string(impl_->sequence);
}
void SetCaseDeadline(std::uint64_t deadline) { case_deadline = deadline; }
std::uint64_t Fixture::P65ControlEnqueue(P65ControlKind kind) {
    auto& s=*impl_;Require(s.p65_shared,"P65 extension required");
    P65Control control{};control.kind=kind;control.sequence=++s.p65_sequence;
    Require(s.context->p65_controls.Push(control),"P65 main-to-boundary control");
    return control.sequence;
}
bool Fixture::P65ControlAcked(std::uint64_t sequence) const { return impl_->p65_ack>=sequence; }
bool Fixture::P65ControlSync(P65ControlKind kind) {
    const auto sequence=P65ControlEnqueue(kind);
    return Wait([&]{return P65ControlAcked(sequence);},300000);
}
const std::vector<P65Event>& Fixture::P65Events() const { return impl_->p65_events; }
P65HookCopy Fixture::P65Hook(unsigned physical) const {
    const auto& h=impl_->p65_hooks.at(physical);
    return {h.common.load(),h.physical.load(),h.module_index,h.physical_channel,
        h.common_at.load(),h.physical_at.load(),h.hit_at.load(),h.release_at.load(),
        h.accesses.load(),h.timed_out.load()};
}
void Fixture::ReleaseP65Barriers() {
    auto& s=*impl_;const auto at=MonotonicUs();
    for(auto& h:s.p65_hooks) {h.release_at=at;h.released=true;}
    s.p65_probe.release_at=at;s.p65_probe.release_rx=true;
}
void Fixture::ParkP65Rx() {
    auto& p=impl_->p65_probe;p.release_rx=false;p.rx_parked=false;p.park_rx=true;
}
bool Fixture::P65RxParked() const {return impl_->p65_probe.rx_parked.load();}
void Fixture::ReleaseP65Rx() {impl_->p65_probe.release_at=MonotonicUs();impl_->p65_probe.release_rx=true;}
void Fixture::ArmP65Pair() {
    auto& p=impl_->p65_probe;p.pair_success=0;p.pair_delay_done=false;
    p.pair_r1=p.pair_e2=p.pair_r2=0;p.pair_rx=true;
}
std::array<std::uint64_t,3> Fixture::P65PairTimes() const {
    const auto& p=impl_->p65_probe;return {p.pair_r1.load(),p.pair_e2.load(),p.pair_r2.load()};
}
void Fixture::ArmP65PostSend(unsigned ordinal) {impl_->p65_probe.post_send_ordinal=ordinal;}
bool Fixture::CloseP65Endpoint() {
    auto& s=*impl_;Require(s.p65_shared,"P65 maintenance mode");
    const auto sequence=++s.p65_maintenance_sequence;
    Require(s.context->p65_maintenance.Push({P65MaintenanceKind::CloseEndpoint,sequence}),"P65 close handshake");
    return Wait([&]{return s.context->p65_maintenance_ack.load()>=sequence;},500000);
}
bool Fixture::RetireP65Generation() {
    auto& s=*impl_;Require(s.p65_shared,"P65 generation retirement");
    const auto sequence=++s.p65_maintenance_sequence;
    Require(s.context->p65_maintenance.Push({P65MaintenanceKind::Retire,sequence}),"P65 retire handshake");
    if(!Wait([&]{return s.context->p65_maintenance_ack.load()>=sequence && s.context->p65_retired.load();},2000000))return false;
    // Boundary has joined/reaped old owners/helper and stopped all old routes.
    // Main alone drains and retires the observers before permitting a new producer.
    s.Drain();RetireModuleProducers();RetireReplyProducer();
    const auto pid=static_cast<pid_t>(pt::Load(s.p65_shared->base.legacy.helper_pid));int status=0;
    if(pid>0) {errno=0;Require(::kill(pid,0)==-1&&errno==ESRCH,"old helper no longer exists");
        errno=0;Require(::waitpid(pid,&status,WNOHANG)==-1&&errno==ECHILD,"old helper fully reaped");}
    Require(pt::Load(s.p65_shared->events.head)==pt::Load(s.p65_shared->events.tail),"old P65 final event drain");
    const int fd=::open((s.directory+"/shared-next").c_str(),O_CREAT|O_EXCL|O_RDWR|O_CLOEXEC,0600);
    Require(fd>=0&&!::ftruncate(fd,sizeof(P65Shared)),"new P65 generation mapping");
    void* memory=::mmap(nullptr,sizeof(P65Shared),PROT_READ|PROT_WRITE,MAP_SHARED,fd,0);::close(fd);
    Require(memory!=MAP_FAILED,"new P65 mmap");s.p65_next=new(memory)P65Shared{};
    s.p65_next->base.config=s.p65_shared->base.config;
    s.p65_next->config=s.p65_shared->config;s.p65_next->config.scenario=P65Scenario::Pass;
    s.p65_next->config.cold_rx=true;s.p65_next->physical=s.p65_shared->physical;
    s.p65_next->import_physical=true;
    pt::Store(s.p65_next->base.published,1);Require(Valid(*s.p65_next),"new P65 immutable extension");
    s.next_shared=&s.p65_next->base;
    return true;
}
bool Fixture::StartP65Generation() {
    auto& s=*impl_;Require(s.p65_next && s.context->p65_retired.load(),"main retirement before new generation");
    const auto sequence=++s.p65_maintenance_sequence;
    Require(s.context->p65_maintenance.Push({P65MaintenanceKind::Start,sequence}),"new P65 factory handshake");
    return Wait([&]{return s.context->p65_maintenance_ack.load()>=sequence && !s.context->p65_retired.load();},2500000);
}
bool Fixture::Script(const FaultRule& rule) {
    auto& s = *impl_; Require(s.options.four_pmmp && !s.context->sdk,"ordinary H script mode");
    Require(!s.submit_release_pending,"one-shot reserved Release must finish before next Script");
    ScriptControl c{}; c.sequence=++s.script_sequence; c.rule=rule;
    BoundaryScriptControl request{}; request.script=c;
    Require(s.context->script_controls.Push(request),"boundary script queue");
    return Wait([&]{return s.script_ack>=c.sequence;},2000000);
}
bool Fixture::ReleaseReply(std::uint32_t id) {
    auto& s=*impl_; ScriptControl c{}; c.kind=ScriptControlKind::Release;
    Require(!s.submit_release_pending,"one-shot reserved Release must finish before next Release");
    c.sequence=++s.script_sequence; c.rule.script_id=id;
    BoundaryScriptControl request{}; request.script=c;
    Require(s.context->script_controls.Push(request),"boundary release queue");
    return Wait([&]{return s.script_ack>=c.sequence;},20000);
}
bool Fixture::ScriptReleaseOnSubmit(const FaultRule& rule, const driver::DriverCommand& expected) {
    auto& s=*impl_;
    Require(s.options.four_pmmp && !s.context->sdk && !s.closed && !s.submit_release_pending,
            "one active ordinary boundary Submit release");
    Require(rule.node==expected.instance_id && rule.gate_epoch && rule.script_id,
            "one-shot exact node/epoch rule");
    BoundaryScriptControl request{}; request.kind=BoundaryScriptControl::ArmSubmitRelease;
    request.script.sequence=++s.script_sequence; request.script.rule=rule;
    auto& d=request.descriptor; d.kind=SubmitReleaseKind::MainArm;
    d.at=d.main_at=MonotonicUs(); d.tid=static_cast<std::uint64_t>(::syscall(SYS_gettid));
    d.arm_sequence=request.script.sequence; d.release_sequence=++s.script_sequence;
    d.script_id=rule.script_id; d.instance=expected.instance_id; d.command=expected;
    s.submit_release_copies.push_back(d);
    s.submit_release_pending=true; s.submit_release_script=rule.script_id;
    Require(s.context->script_controls.Push(request),"boundary one-shot descriptor queue");
    // The copied original child Arm ACK confirms readiness; no extra handshake.
    return WaitSignals([&]{return s.script_ack>=request.script.sequence;},MonotonicUs()+2000000);
}
bool Fixture::ScriptReleaseOnStop(const FaultRule& rule, driver::InstanceId instance,
                                  driver::StopReason reason) {
    auto& s=*impl_;
    Require(s.options.four_pmmp && s.context->observe_sdk && !s.context->sdk &&
            !s.closed && !s.submit_release_pending,"one active ordinary boundary Stop release");
    Require(rule.node==instance && rule.script_id && rule.effect==ReplyEffect::Gate &&
            !rule.upload && rule.phase==SdoPhase::FinalFallingEdge,
            "one-shot exact targeted falling-edge rule");
    BoundaryScriptControl request{}; request.kind=BoundaryScriptControl::ArmSubmitRelease;
    request.script.sequence=++s.script_sequence; request.script.rule=rule;
    auto& d=request.descriptor; d.kind=SubmitReleaseKind::MainArm;
    d.trigger=SubmitReleaseTrigger::Stop;
    d.at=d.main_at=MonotonicUs(); d.tid=static_cast<std::uint64_t>(::syscall(SYS_gettid));
    d.arm_sequence=request.script.sequence; d.release_sequence=++s.script_sequence;
    d.script_id=rule.script_id; d.instance=instance;
    d.stop.instance_id=instance; d.stop.reason=reason;
    s.submit_release_copies.push_back(d);
    s.submit_release_pending=true; s.submit_release_script=rule.script_id;
    Require(s.context->script_controls.Push(request),"boundary one-shot Stop descriptor queue");
    return WaitSignals([&]{return s.script_ack>=request.script.sequence;},MonotonicUs()+2000000);
}
bool Fixture::SubmitReleaseDone(std::uint32_t id) const {
    const auto& s=*impl_;
    return std::any_of(s.submit_release_copies.begin(),s.submit_release_copies.end(),[&](const auto& e){
        return e.script_id==id && e.kind==SubmitReleaseKind::ReleaseAck && !e.cleanup && !e.error;
    });
}
void Fixture::CancelSubmitRelease(std::uint32_t id) noexcept {
    auto& s=*impl_; if(s.closed || !s.submit_release_pending || id!=s.submit_release_script) return;
    BoundaryScriptControl cancel{}; cancel.kind=BoundaryScriptControl::CancelSubmitRelease;
    cancel.descriptor.script_id=id;
    if(!s.context->script_controls.Push(cancel)) ++s.context->drops;
}
const std::vector<SubmitReleaseCopy>& Fixture::SubmitReleaseCopies() const { return impl_->submit_release_copies; }
const std::vector<ScriptEvent>& Fixture::ScriptEvents() const { return impl_->script_events; }
void Fixture::Close(){impl_->Close();}
void Fixture::SilenceB(){pt::Store(impl_->shared->legacy.silence_b,1);}
bool Fixture::SdkControlSync(SdkControlKind kind) {
    auto& s=*impl_;const auto sequence=++s.sdk_control_sequence;
    Require(s.context->sdk,"B0 control only");Require(s.context->controls.Push({kind,sequence}),"B0 control queue");
    return Wait([&]{return s.boundary_latest.sequence>=sequence;},2000000);
}
bool Fixture::SdkRebuild() {
    auto& s=*impl_;s.direct.reset();
    if(!SdkControlSync(SdkControlKind::RetireOld)||!s.boundary_latest.retired)return false;
    const auto latch_before=ReadFile(s.cfg.estop_latch_file);
    const auto latch_before_json=Json::parse(latch_before);
    KM3_CHECK(latch_before_json.at("state")=="latched");
    std::ofstream(s.output+"/latch-before-next.json")<<latch_before;
    s.Drain(); // All old owner+manager producers joined before their retirement.
    RetireModuleProducers();
    const auto pid=static_cast<pid_t>(pt::Load(s.shared->legacy.helper_pid));
    errno=0;KM3_CHECK(pid>0&&::kill(pid,0)==-1&&errno==ESRCH);
    if(!SdkControlSync(SdkControlKind::StartNext))return false;
    s.sdk_rebuilt=true;s.direct=std::make_unique<IpcClient>(s.next_cfg.ipc.command_endpoint,s.next_cfg.ipc.state_endpoint);
    return true;
}
const std::vector<SdkEvent>& Fixture::SdkEvents()const{return impl_->sdk_events;}
const std::vector<ApiSample>& Fixture::ApiSamples()const{return impl_->api_samples;}
const std::vector<SdkBoundaryCopy>& Fixture::BoundaryCopies()const{return impl_->boundary_copies;}
const SdkBoundaryCopy& Fixture::BoundaryLatest()const{return impl_->boundary_latest;}
const std::string& Fixture::Directory()const{return impl_->directory;}
const std::string& Fixture::Output()const{return impl_->output;}
DeviceConfig Fixture::Config()const{return impl_->cfg;}
const std::vector<Observation>& Fixture::Observations()const{return impl_->observations;}
const std::vector<pt::Event>& Fixture::Child()const{return impl_->child;}
const std::vector<ModuleEvent>& Fixture::Modules()const{return impl_->modules;}
const ipc::State& Fixture::State()const{return impl_->state;}
const std::vector<protocol::Message>& Fixture::Network()const{return impl_->network;}
const std::vector<NetworkHeader>& Fixture::Headers()const{return impl_->headers;}
const std::vector<ReplyObservation>& Fixture::Replies()const{return impl_->replies;}
const std::vector<AdmissionClockCopy>& Fixture::AdmissionClocks()const{return impl_->admission_clocks;}
std::string Fixture::GateInput()const{return impl_->store->Input();}
std::uint64_t Fixture::Submitted(unsigned id)const {return std::count_if(impl_->observations.begin(),impl_->observations.end(),[&](const auto&e){return e.kind==Observation::Submit&&e.instance==id;});}
void Fixture::Gate(const std::string&id,const std::string&phase,bool post){impl_->store->Arm(id,phase,post);}
bool Fixture::Gated(bool post)const{return impl_->store->Entered(post);}
void Fixture::Release(bool post){std::ofstream(impl_->output+"/gate-release.tsv",std::ios::app)<<MonotonicUs()<<'\t'<<post<<'\n';impl_->store->Release(post);}
std::string Fixture::Disk()const{return ReadFile(impl_->cfg.replay_state_file);}

void RunPositive(const std::string& test, const std::string& helper, const std::string& evidence) {
    const bool b = test == "C02";
    Fixture f(test,helper,evidence);
    KM3_REQUIRE(f.Wait([&]{return f.Ready(1)&&f.Ready(2)&&f.NetworkReady(b?"lift.b1":"lift.a1");}));
    const auto message=f.Signed(b?2:1,b?"0.05":"1.0");
    const auto id=message.command().command_id();
    const auto sent=MonotonicUs(); f.Send(message);
    const bool terminal=f.Wait([&]{return f.Terminal(id)!=nullptr;},2000000);
    KM3_CHECK(terminal);
    if (const auto* ack=f.Ack(id)) KM3_CHECK(ack->accepted()); else KM3_CHECK(false);
    if (const auto* result=f.Terminal(id)) {
        KM3_CHECK(result->success());
        KM3_CHECK(result->data().count("execution_state")&&result->data().at("execution_state")=="confirmed");
        KM3_CHECK(result->data().count("completion_basis")&&result->data().at("completion_basis")=="feedback_reached");
        KM3_CHECK(!result->message().empty());
        KM3_CHECK(f.CheckDurable(id));
    }
    KM3_CHECK_EQ(f.Submitted(b?2:1),std::uint64_t{1});
    unsigned tx=0, parent_send=0, parent_rx=0, correlated=0, fc=0;
    std::uint64_t target_at=0, first=0, last=0, confirmed=0, deadline=0;
    unsigned samples=0;
    std::ofstream proof(f.Output()+"/positive-proof.tsv");
    for(const auto& o:f.Observations()) {
        if(o.kind==Observation::Submit&&o.instance==(b?2u:1u)) deadline=o.command.deadline_mono_us;
        if(o.kind==Observation::Result&&o.instance==(b?2u:1u)&&o.result.phase==driver::Phase::Confirmed) confirmed=o.result.event_mono_us;
    }
    for(const auto& e:f.Child())if(e.kind==pt::Kind::Tx) {
        const auto& frame=e.packet.frame;
        if(!b&&!frame.fd&&frame.id==0x601&&frame.data[0]==0x23&&frame.data[1]==0x7a&&frame.data[2]==0x60) {
            const auto value=std::uint32_t{frame.data[4]}|(std::uint32_t{frame.data[5]}<<8)|(std::uint32_t{frame.data[6]}<<16)|(std::uint32_t{frame.data[7]}<<24);
            if(value==1250) { ++tx;target_at=e.at; }
        }
        if(b&&frame.fd) {
            const auto& d=frame.data; const bool special=std::all_of(d.begin()+2,d.begin()+11,[](auto v){return v==0xff;});
            if(special&&d[11]==0xfc)++fc;
            if(!special && !(d[2]==0&&d[3]==0x80)) {++tx;if(!target_at)target_at=e.at;}
            for(unsigned j=2;j<=6;++j) {const auto offset=2+10*(j-1);KM3_CHECK(d[offset]==0&&d[offset+1]==0x80);}
        }
    }
    for(const auto& m:f.Modules()) {
        if(m.send&&m.enter) {
            ++parent_send;
            for(const auto& e:f.Child())if(e.kind==pt::Kind::Tx&&e.at>=m.at&&e.packet.frame.id==m.frame.id&&e.packet.frame.fd==m.frame.fd&&e.packet.frame.dlc==m.frame.dlc&&e.packet.frame.data==m.frame.data){++correlated;break;}
        }
        if(!m.send&&!m.enter&&m.has_frame)++parent_rx;
    }
    KM3_CHECK(parent_send>0&&parent_rx>0&&correlated>0);KM3_CHECK(tx>0);
    if(b) {
        KM3_CHECK_EQ(fc,1U);
        const auto scan=[&](std::uint64_t end) {
            std::vector<const pt::Event*> matching;
            for(const auto& e:f.Child()) {
                const auto& frame=e.packet.frame;
                if(e.kind!=pt::Kind::Rx||!frame.fd||frame.id!=1||e.at<=target_at||e.at>end||(!frame.data[0]&&!frame.data[1]))continue;
                for(const auto& t:f.Child())if(t.kind==pt::Kind::Tx&&t.at>=target_at&&t.at<e.at&&t.packet.frame.fd&&t.packet.frame.data[0]==frame.data[0]&&t.packet.frame.data[1]==frame.data[1]&&t.packet.frame.data[2]==frame.data[2]&&t.packet.frame.data[3]==frame.data[3]){matching.push_back(&e);break;}
            }
            return matching;
        };
        const auto pre=scan(confirmed);
        samples=pre.size();
        if(!pre.empty())first=pre.front()->at;
        const auto pre_last=pre.empty()?0:pre.back()->at;
        proof<<"pre_summary\t"<<confirmed<<'\t'<<first<<'\t'<<pre_last<<'\t'<<samples<<'\n';
        for(const auto* e:pre)proof<<"pre_matching\t"<<e->at<<'\t'<<unsigned(e->packet.frame.data[0])<<'\t'<<unsigned(e->packet.frame.data[1])<<'\n';
        const auto observation_end=std::min(sent+2000000,case_deadline);
        const auto covered=[&]{const auto all=scan(observation_end);return first&&!all.empty()&&all.back()->at>=first+400000;};
        // Preserve the original absolute send/case bounds. Scan and each Poll
        // are non-preemptible; they may finish after the bound, so this is an
        // observation cutoff, not a hard real-time wall-clock return guarantee.
        while(MonotonicUs()<observation_end) {
            if(covered())break;
            if(MonotonicUs()>=observation_end)break;
            f.Poll(0);
        }
        const auto all=scan(observation_end);
        if(!all.empty())last=all.back()->at;
        for(const auto* e:all)if(e->at>confirmed)proof<<"post_matching\t"<<e->at<<'\t'<<unsigned(e->packet.frame.data[0])<<'\t'<<unsigned(e->packet.frame.data[1])<<'\n';
        proof<<"extended_summary\t"<<observation_end<<'\t'<<first<<'\t'<<last<<'\t'<<all.size()<<'\n';
        KM3_CHECK(samples>=3);KM3_CHECK(first>target_at);KM3_CHECK(last>=first+400000);
        KM3_CHECK(confirmed>=first+400000);KM3_CHECK(confirmed<=deadline);
    }
    proof<<"summary\t"<<sent<<'\t'<<deadline<<'\t'<<target_at<<'\t'<<first<<'\t'<<last<<'\t'<<confirmed<<'\t'<<samples<<'\t'<<parent_send<<'\t'<<parent_rx<<'\t'<<correlated<<'\n';
    std::printf("%s signed_positive terminal=%d tx=%u parent_send=%u parent_rx=%u correlated=%u deadline=%llu confirmed=%llu\n",test.c_str(),terminal,tx,parent_send,parent_rx,correlated,(unsigned long long)deadline,(unsigned long long)confirmed);
    // Exercise the fourth actual Binding method with a separately signed explicit safety action.
    // This is after the ordinary positive observation window, never an implicit destructor action.
    auto stop=f.Signed(1,"0",3000,{},"estop");f.Send(stop);
    KM3_CHECK(f.Wait([&]{return f.State().stop_request_count()>0;},500000));
    f.Close();
}

namespace {
unsigned Word16(const CanFrame& f, unsigned n) { return f.data[n] | (unsigned(f.data[n+1])<<8); }
std::uint32_t Word32(const CanFrame& f) {
    return std::uint32_t(f.data[4])|(std::uint32_t(f.data[5])<<8)|(std::uint32_t(f.data[6])<<16)|(std::uint32_t(f.data[7])<<24);
}
bool Special(const CanFrame& f, unsigned code) {
    return f.fd && std::all_of(f.data.begin()+2,f.data.begin()+11,[](auto b){return b==0xff;}) && f.data[11]==code;
}
bool Action(const CanFrame& f) {
    return f.fd || (f.id>=0x600&&f.id<0x680&&f.data[0]!=0x40&&f.data[0]!=0x80);
}
std::size_t Actions(const Fixture& f) {
    return std::count_if(f.Modules().begin(),f.Modules().end(),[](const auto& m){return m.send&&m.enter&&Action(m.frame);});
}
struct Counts { std::uint64_t submit,dispatch;std::size_t binding,action,tx; };
Counts Count(Fixture& f) {
    f.Poll(25);return {f.State().driver_submit_count(),f.State().driver_dispatch_count(),
        f.Submitted(1)+f.Submitted(2),Actions(f),static_cast<std::size_t>(std::count_if(f.Child().begin(),f.Child().end(),[](const auto&e){return e.kind==pt::Kind::Tx&&Action(e.packet.frame);}))};
}
void Unchanged(Fixture& f,const Counts& before) {
    const auto after=Count(f);KM3_CHECK_EQ(before.submit,after.submit);KM3_CHECK_EQ(before.dispatch,after.dispatch);
    KM3_CHECK_EQ(before.binding,after.binding);KM3_CHECK_EQ(before.action,after.action);KM3_CHECK_EQ(before.tx,after.tx);
}
const protocol::CommandAck* NewAck(const Fixture& f,const std::string& id,std::size_t from) {
    const auto& n=f.Network();for(auto i=from;i<n.size();++i)if(n[i].has_command_ack()&&n[i].command_ack().command_id()==id)return &n[i].command_ack();return nullptr;
}
const protocol::CommandResult* NewTerminal(const Fixture& f,const std::string& id,std::size_t from) {
    const auto& n=f.Network();for(auto i=from;i<n.size();++i)if(n[i].has_command_result()&&n[i].command_result().command_id()==id)return &n[i].command_result();return nullptr;
}
bool SameRoute(const NetworkHeader& header,const protocol::Message& message,std::uint32_t sequence) {
    return header.framed && header.sequence==static_cast<std::uint16_t>(sequence) && message.seq_num()==sequence;
}
void CheckRoute(const Fixture& f,const std::string& id,std::size_t from,std::uint32_t sequence,bool terminal) {
    unsigned matched=0;
    for(auto i=from;i<f.Network().size();++i) {
        const auto& m=f.Network()[i];
        if(terminal ? m.has_command_result()&&m.command_result().command_id()==id
                    : m.has_command_ack()&&m.command_ack().command_id()==id) {
            ++matched;KM3_CHECK(SameRoute(f.Headers().at(i),m,sequence));
        }
    }
    KM3_CHECK(matched>0);
}
bool SameResult(const protocol::CommandResult& a,const protocol::CommandResult& b) {
    if(a.command_id()!=b.command_id()||a.success()!=b.success()||a.error_code()!=b.error_code()||a.message()!=b.message()||a.data_size()!=b.data_size())return false;
    for(const auto& x:a.data()){auto it=b.data().find(x.first);if(it==b.data().end()||it->second!=x.second)return false;}return true;
}
void Reject(Fixture& f,protocol::Message m,const char* code) {
    const auto counts=Count(f);const auto from=f.Network().size();const auto id=m.command().command_id();f.Send(m);
    KM3_REQUIRE(f.Wait([&]{return NewAck(f,id,from)!=nullptr;},500000));
    const auto* a=NewAck(f,id,from);KM3_CHECK(!a->accepted());KM3_CHECK_EQ(a->error_code(),std::string(code));
    CheckRoute(f,id,from,m.seq_num(),false);
    Unchanged(f,counts);KM3_CHECK(NewTerminal(f,id,from)==nullptr);
}
void Safety(Fixture& f,bool core) {
    auto n=f.State().stop_request_count();
    if(core) f.Send(f.Signed(1,"0",3000,{},"estop")); else {
        KM3_CHECK(f.StopIpc());const auto id=f.IpcId();
        KM3_CHECK(f.Wait([&]{return f.Ack(id)!=nullptr;},500000));
        KM3_CHECK(f.Ack(id)&&f.Ack(id)->accepted());
    }
    KM3_CHECK(f.Wait([&]{return f.State().stop_request_count()>n;},500000));
}
void CheckSnapshot(const Fixture& f,unsigned instance) {
    const auto& s=f.Latest(instance);KM3_CHECK(s.instance_id==instance);KM3_CHECK(driver::IsValidBootId(s.boot_id));
    KM3_CHECK(s.sample_seq>0&&s.sample_mono_us>0&&s.received_mono_us>=s.sample_mono_us);
    KM3_CHECK(s.timestamp_source==driver::TimestampSource::HostReceive);KM3_CHECK(s.max_age_ms==f.Config().instances[instance-1].max_age_ms);
    KM3_CHECK(s.validity==driver::Validity::Valid);KM3_CHECK(s.error==ErrorCode::Ok);KM3_CHECK(s.has_manufacturer_error);
}
void CheckPhases(const Fixture& f,unsigned instance) {
    bool accepted=false,sent=false,confirmed=false;
    for(const auto& o:f.Observations())if(o.kind==Observation::Result&&o.instance==instance){
        KM3_CHECK(o.result.ticket>0&&o.result.instance_id==instance&&driver::IsValidBootId(o.result.boot_id));
        KM3_CHECK(o.detail.ticket==o.result.ticket&&o.detail.instance_id==instance);
        accepted|=o.result.phase==driver::Phase::Accepted;sent|=o.result.phase==driver::Phase::Sent;
        confirmed|=o.result.phase==driver::Phase::Confirmed;
    }
    KM3_CHECK(accepted&&sent&&confirmed);
}
void HostA(const std::string& helper,const std::string& evidence) {
    for(unsigned scale=1;scale<=2;++scale) {
        Options o;o.core=false;o.direction=-1;o.speed=2.4;o.acceleration=3.2;o.deceleration=4.8;o.calibration_first=12000*scale;
        Fixture f("H01-v"+std::to_string(scale),helper,evidence,o);
        KM3_REQUIRE(f.Wait([&]{return f.Ready(1)&&f.Ready(2);}));
        KM3_REQUIRE(f.SendIpc(1,"1.2"));const auto id=f.IpcId();
        KM3_REQUIRE(f.Wait([&]{return f.Terminal(id)!=nullptr;}));
        KM3_CHECK(f.Ack(id)&&f.Ack(id)->accepted());KM3_CHECK(f.Terminal(id)->success());
        KM3_CHECK_EQ(f.Terminal(id)->data().at("completion_basis"),std::string("feedback_reached"));
        KM3_CHECK_EQ(f.Submitted(1),std::uint64_t{1});
        std::map<unsigned,std::vector<std::uint32_t>> od;unsigned calibrations=0,edges=0;
        for(const auto& e:f.Child())if(e.kind==pt::Kind::Tx&&!e.packet.frame.fd&&e.packet.frame.id==0x601) {
            const auto& v=e.packet.frame;const auto index=Word16(v,1);
            if(v.data[0]==0x40&&(index==0x608f||index==0x6091))++calibrations;
            if((v.data[0]&0xe0)==0x20){od[index].push_back(Word32(v));if(index==0x6040&&(Word32(v)&16))++edges;}
        }
        KM3_CHECK(calibrations>=4);KM3_CHECK_EQ(edges,1U);
        std::map<std::pair<unsigned,unsigned>,std::uint32_t> raw;
        for(const auto& e:f.Child())if(e.kind==pt::Kind::Rx&&!e.packet.frame.fd&&e.packet.frame.id==0x581&&(e.packet.frame.data[0]&0xe0)==0x40)
            raw[{Word16(e.packet.frame,1),e.packet.frame.data[3]}]=Word32(e.packet.frame);
        KM3_CHECK_EQ((raw[{0x608f,1}]),12000U*scale);KM3_CHECK_EQ((raw[{0x608f,2}]),2U);
        KM3_CHECK_EQ((raw[{0x6091,1}]),3U);KM3_CHECK_EQ((raw[{0x6091,2}]),5U);
        KM3_CHECK_EQ((raw[{0x6041,0}]),0x427U);KM3_CHECK_EQ((raw[{0x603f,0}]),0U);
        KM3_CHECK_EQ(static_cast<std::int32_t>(raw[{0x6064,0}]),-1500*int(scale));
        CheckSnapshot(f,1);CheckPhases(f,1);KM3_CHECK_EQ(f.Latest(1).manufacturer_error,0U);
        KM3_CHECK_EQ(f.Latest(1).measured_fields,driver::FieldMask(driver::ValueField::PositionMm)|driver::FieldMask(driver::ValueField::PositionCounts)|driver::FieldMask(driver::ValueField::Enabled)|driver::FieldMask(driver::ValueField::SpeedMps));
        KM3_CHECK_EQ(f.Latest(1).target_fields,driver::FieldMask(driver::ValueField::PositionMm));
        KM3_CHECK(std::abs(f.Latest(1).target.position_mm-1.2)<0.01);KM3_CHECK(f.Latest(1).measured.enabled);
        KM3_CHECK_EQ(f.Latest(1).measured.speed_mps,0.0F);
        KM3_CHECK(!od[0x607a].empty()&&od[0x607a].back()==static_cast<std::uint32_t>(-1500*int(scale)));
        KM3_CHECK(!od[0x6081].empty()&&od[0x6081].back()==3000*scale);
        KM3_CHECK(!od[0x6083].empty()&&od[0x6083].back()==4000*scale);
        KM3_CHECK(!od[0x6084].empty()&&od[0x6084].back()==6000*scale);
        KM3_CHECK(std::abs(f.Latest(1).measured.position_mm-1.2)<0.01);
        KM3_CHECK_EQ(f.Latest(1).measured.position_counts,-1500*int(scale));
        const auto before=Count(f);const auto from=f.Network().size();KM3_REQUIRE(f.SendIpc(1,"10.01"));const auto rejected=f.IpcId();
        KM3_REQUIRE(f.Wait([&]{return NewAck(f,rejected,from)!=nullptr;}));KM3_CHECK(!NewAck(f,rejected,from)->accepted());Unchanged(f,before);
        Safety(f,false);f.Close();
    }
}
void HostB(const std::string& helper,const std::string& evidence) {
    for(unsigned part=0;part<3;++part) {
        Options o;o.core=false;o.direction=-1;o.kp=7.5;o.kd=1.25;o.torque=part==1?0.5:1.5;o.feedforward=0.25;o.max_age_b=part==2?25:100;
        Fixture f("H02-"+std::to_string(part),helper,evidence,o);KM3_REQUIRE(f.Wait([&]{return f.Ready(1)&&f.Ready(2);}));
        if(part==2) {
            const auto seq=f.Latest(2).sample_seq;f.SilenceB();
            KM3_REQUIRE(f.Wait([&]{const auto& s=f.Latest(2);const auto now=MonotonicUs();return s.validity!=driver::Validity::Valid&&s.sample_mono_us&&now>s.sample_mono_us+25000;},150000));
            const auto sample=f.Latest(2).sample_mono_us;const auto at=MonotonicUs();
            KM3_CHECK(at>sample+25000&&at<sample+100000);KM3_CHECK(f.Latest(2).sample_seq>=seq);
            // No 25ms sleep here: preserve the actual 25..100ms window.
            const auto submit=f.Submitted(2),actions=Actions(f);const auto from=f.Network().size();
            KM3_REQUIRE(f.SendIpc(2,"0.5"));const auto id=f.IpcId();KM3_REQUIRE(f.Wait([&]{return NewAck(f,id,from)!=nullptr;},40000));
            KM3_CHECK(!NewAck(f,id,from)->accepted());KM3_CHECK(MonotonicUs()<sample+100000);
            KM3_CHECK_EQ(f.Submitted(2),submit);KM3_CHECK_EQ(Actions(f),actions);
            std::ofstream(f.Output()+"/age.json")<<Json{{"sample",sample},{"gate_observed",at},{"ack_at",MonotonicUs()},{"max_age_ms",25}}.dump(2);
        } else {
            KM3_REQUIRE(f.SendIpc(2,part==0?"0.5":"10"));const auto id=f.IpcId();
            KM3_REQUIRE(f.Wait([&]{return f.Terminal(id)!=nullptr;}));KM3_CHECK(f.Ack(id)&&f.Ack(id)->accepted());
            const auto* r=f.Terminal(id);unsigned fc=0,targets=0;bool kp=false;
            for(const auto& e:f.Child())if(e.kind==pt::Kind::Tx&&e.packet.frame.fd) {
                const auto& v=e.packet.frame;if(Special(v,0xfc))++fc;
                if(!Special(v,0xfc)&&Word16(v,2)==32745) {
                    ++targets;KM3_CHECK_EQ(Word16(v,4),32768U);KM3_CHECK_EQ(Word16(v,6),983U);
                    KM3_CHECK_EQ(Word16(v,8),16384U);KM3_CHECK_EQ(Word16(v,10),32850U);kp=true;
                }
                for(unsigned j=2;j<=6;++j) {const auto n=2+10*(j-1);KM3_CHECK(Word16(v,n)==32768&&Word16(v,n+2)==32768&&Word16(v,n+4)==0&&Word16(v,n+6)==0&&Word16(v,n+8)==32768);}
            }
            KM3_CHECK_EQ(fc,1U);KM3_CHECK(Actions(f)>0);
            if(!part) {
                KM3_CHECK(r->success());KM3_CHECK_EQ(r->data().at("completion_basis"),std::string("feedback_reached"));KM3_CHECK(targets>0&&kp);
                const auto& snap=f.Latest(2);const auto fields=snap.measured_fields;
                KM3_CHECK(fields&driver::FieldMask(driver::ValueField::PositionDeg));KM3_CHECK(fields&driver::FieldMask(driver::ValueField::Enabled));
                KM3_CHECK(fields&driver::FieldMask(driver::ValueField::TemperatureC));KM3_CHECK(fields&driver::FieldMask(driver::ValueField::Voltage));
                KM3_CHECK(!(fields&(driver::FieldMask(driver::ValueField::PositionMm)|driver::FieldMask(driver::ValueField::CurrentA)|driver::FieldMask(driver::ValueField::SpeedMps))));
                KM3_CHECK(std::abs(snap.measured.position_deg-0.5)<0.1);KM3_CHECK(snap.measured.enabled);
                CheckSnapshot(f,2);CheckPhases(f,2);KM3_CHECK_EQ(snap.measured_fields,driver::FieldMask(driver::ValueField::PositionDeg)|driver::FieldMask(driver::ValueField::Enabled)|driver::FieldMask(driver::ValueField::TemperatureC)|driver::FieldMask(driver::ValueField::Voltage));
                KM3_CHECK_EQ(snap.target_fields,driver::FieldMask(driver::ValueField::PositionDeg));KM3_CHECK(std::abs(snap.target.position_deg-0.5)<0.01);
                KM3_CHECK_EQ(snap.measured.temperature_c,25.0F);KM3_CHECK_EQ(snap.measured.voltage_v,48.0F);KM3_CHECK_EQ(snap.manufacturer_error,1U);
                bool raw=false;for(const auto& e:f.Child())if(e.kind==pt::Kind::Rx&&e.packet.frame.fd){KM3_CHECK_EQ(e.packet.frame.id,1U);const auto& v=e.packet.frame;if(Word16(v,2)==32745){KM3_CHECK(v.data[8]==65&&v.data[9]==1&&v.data[10]==48);raw=true;}}
                KM3_CHECK(raw);
            } else {
                KM3_CHECK(!r->success());KM3_CHECK_EQ(r->data().at("execution_state"),std::string("unknown"));
                KM3_CHECK_EQ(targets,0U);
                for(const auto& e:f.Child())if(e.kind==pt::Kind::Tx&&e.packet.frame.fd&&!Special(e.packet.frame,0xfc))KM3_CHECK_EQ(Word16(e.packet.frame,2),32768U);
            }
        }
        Safety(f,false);f.Close();
    }
}
void SecurityCases(const std::string& helper,const std::string& evidence) {
    Fixture f("C03",helper,evidence);KM3_REQUIRE(f.Wait([&]{return f.Ready(1)&&f.Ready(2)&&f.NetworkReady("lift.a1");}));
    // Observer control: payload sequence alone cannot satisfy routing equality.
    protocol::Message route_control;route_control.set_seq_num(7);
    KM3_CHECK(SameRoute({true,7},route_control,7));
    KM3_CHECK(!SameRoute({true,8},route_control,7));
    KM3_CHECK(!SameRoute({false,7},route_control,7));
    route_control.set_seq_num(8);KM3_CHECK(!SameRoute({true,7},route_control,7));
    auto tamper=f.Signed(1,"0.05");(*tamper.mutable_command()->mutable_params())["position"]="0.06";Reject(f,tamper,"EUNAUTHORIZED");
    Reject(f,f.Resign(f.Signed(1,"0.05"),true),"EUNAUTHORIZED");
    auto expired=f.Signed(1,"0.05",100);expired.mutable_command()->set_ts(FormatRfc3339(WallClockUs()-200000));Reject(f,f.Resign(expired),"ECOMMAND_TIMEOUT");
    auto legacy=f.Signed(1,"0.05");legacy.mutable_command()->mutable_params()->erase("position");legacy.mutable_command()->mutable_params()->erase("unit");(*legacy.mutable_command()->mutable_params())["position_steps"]="1";
    legacy=f.Resign(legacy);Reject(f,legacy,"EINVALID_REQUEST");KM3_CHECK_EQ(f.Ack(legacy.command().command_id())->message(),std::string("改用 position + unit"));
    Reject(f,f.Signed(1,"10.01"),"EINVALID_REQUEST");
    auto good=f.Signed(1,"0.05");const auto id=good.command().command_id();f.Send(good);KM3_REQUIRE(f.Wait([&]{return f.Terminal(id)!=nullptr;}));
    KM3_CHECK(f.Ack(id)&&f.Ack(id)->accepted());KM3_CHECK(f.Terminal(id)->success());KM3_CHECK(f.CheckDurable(id));
    CheckRoute(f,id,0,good.seq_num(),false);CheckRoute(f,id,0,good.seq_num(),true);
    const auto saved=*f.Terminal(id);const auto count=Count(f);auto from=f.Network().size();f.Send(good);
    KM3_REQUIRE(f.Wait([&]{return NewAck(f,id,from)!=nullptr;}));KM3_CHECK(!NewAck(f,id,from)->accepted());KM3_CHECK_EQ(NewAck(f,id,from)->error_code(),std::string("ECOMMAND_REJECTED"));CheckRoute(f,id,from,good.seq_num(),false);Unchanged(f,count);
    auto retry=f.Signed(1,"0.05",3000,id);from=f.Network().size();f.Send(retry);
    KM3_REQUIRE(f.Wait([&]{return NewAck(f,id,from)&&NewTerminal(f,id,from);}));KM3_CHECK(NewAck(f,id,from)->accepted());KM3_CHECK(SameResult(saved,*NewTerminal(f,id,from)));KM3_CHECK(f.CheckDurable(id));
    CheckRoute(f,id,from,retry.seq_num(),false);CheckRoute(f,id,from,retry.seq_num(),true);Unchanged(f,count);
    auto conflict=f.Signed(1,"0.06",3000,id);from=f.Network().size();f.Send(conflict);KM3_REQUIRE(f.Wait([&]{return NewAck(f,id,from)!=nullptr;}));KM3_CHECK(!NewAck(f,id,from)->accepted());CheckRoute(f,id,from,conflict.seq_num(),false);Unchanged(f,count);
    Safety(f,true);f.Close();
}
std::string PhaseOnDisk(Fixture& f,const std::string& id) {
    const auto d=Json::parse(f.Disk());return d.at("commands").contains(id)?d.at("commands").at(id).at("phase").get<std::string>():"absent";
}
void PersistenceCases(const std::string& helper,const std::string& evidence) {
    // Complete also persists expiry/STOP MarkUnknown: exercise the actual RT
    // terminal gate first so a skipped terminal Persist reaches its intended
    // observer assertion before either independent revalidation fixture.
    for(unsigned part:{2U,0U,1U}) {
        Fixture f("C04-"+std::to_string(part),helper,evidence);KM3_REQUIRE(f.Wait([&]{return f.Ready(1)&&f.Ready(2)&&f.NetworkReady("lift.a1");}));
        auto m=f.Signed(1,"0.05",part==0?120:3000);const auto id=m.command().command_id();const auto counts=Count(f);
        f.Gate(id,part==2?"terminal":"pending",part==2);const auto sent=MonotonicUs();f.Send(m);
        KM3_REQUIRE(f.Wait([&]{return f.Gated(false)||f.Terminal(id);},1000000));
        KM3_REQUIRE(f.Gated(false));KM3_CHECK(f.Terminal(id)==nullptr);
        if(part<2) {
            KM3_CHECK_EQ(PhaseOnDisk(f,id),std::string("absent"));
            if(part==0) {f.Poll(150);KM3_CHECK(MonotonicUs()>sent+120000);}
            else {
                auto stop=f.Signed(1,"0",3000,{},"motion.stop");const auto stop_id=stop.command().command_id();const auto stop_at=MonotonicUs();
                const auto n=f.State().stop_request_count();const auto from=f.Network().size();f.Send(stop);
                KM3_REQUIRE(f.Wait([&]{return NewAck(f,stop_id,from)!=nullptr;},500000));KM3_CHECK(NewAck(f,stop_id,from)->accepted());
                KM3_CHECK(f.Wait([&]{return f.State().stop_request_count()>n;},500000));
                bool actual_stop=false;for(const auto& ob:f.Observations())if(ob.kind==Observation::Stop&&ob.instance==1&&ob.at>=stop_at){actual_stop=true;KM3_CHECK(ob.ticket>0&&ob.error==0);}
                KM3_CHECK(actual_stop);std::ofstream(f.Output()+"/pending-stop-ack.txt")<<NewAck(f,stop_id,from)->ShortDebugString();
            }
            const auto released=MonotonicUs();f.Release(false);
            KM3_CHECK(f.Wait([&]{return PhaseOnDisk(f,id)=="terminal";}));
            const auto disk=Json::parse(f.Disk());std::ofstream(f.Output()+"/gate-terminal.json")<<disk.dump(2);
            auto b=security::DecodeBase64(disk.at("commands").at(id).at("result").get<std::string>());KM3_REQUIRE(b.ok());protocol::CommandResult r;KM3_REQUIRE(r.ParseFromArray(b.value().data(),static_cast<int>(b.value().size())));
            KM3_CHECK_EQ(r.data().at("execution_state"),std::string("unknown"));
            f.Poll(100);KM3_CHECK_EQ(f.Submitted(1)+f.Submitted(2),counts.binding);KM3_CHECK_EQ(f.State().driver_dispatch_count(),counts.dispatch);
            if(part==0)Unchanged(f,counts);
            for(const auto& o:f.Observations())if(o.kind==Observation::Submit)KM3_CHECK(o.at<released);
        } else {
            KM3_CHECK_EQ(PhaseOnDisk(f,id),std::string("pending"));
            bool real_terminal=false;for(const auto& o:f.Observations())if(o.kind==Observation::Result&&o.instance==1&&o.result.phase==driver::Phase::Confirmed)real_terminal=true;KM3_CHECK(real_terminal);
            // This is the actual outbound SendReply after a successful transport send,
            // not a reconstruction from Binding detail or from persisted/network data.
            std::vector<ReplyObservation> terminals;
            for(const auto& r:f.Replies())if(r.error==0&&r.reply.has_message()&&r.reply.message().has_command_result()&&r.reply.message().command_result().command_id()==id)terminals.push_back(r);
            KM3_REQUIRE(terminals.size()==1);
            const auto actual=terminals.front();const auto terminal=actual.reply.message().command_result();
            KM3_CHECK(!actual.reply.request_id().empty()&&!actual.route.empty());
            KM3_CHECK_EQ(actual.reply.message().id(),actual.reply.request_id());
            unsigned matching_ack=0;
            for(const auto& r:f.Replies())if(r.error==0&&r.reply.has_message()&&r.reply.message().has_command_ack()&&r.reply.message().command_ack().command_id()==id) {
                ++matching_ack;KM3_CHECK(r.reply.message().command_ack().accepted());
                KM3_CHECK_EQ(r.reply.request_id(),actual.reply.request_id());KM3_CHECK_EQ(r.route,actual.route);
                KM3_CHECK_EQ(r.reply.message().id(),actual.reply.request_id());
                KM3_CHECK(r.at<=actual.at);
            }
            KM3_CHECK_EQ(matching_ack,1U);
            const auto input=Json::parse(f.GateInput());
            std::ofstream(f.Output()+"/pre-delegate-input.json")<<input.dump(2);
            auto input_bytes=security::DecodeBase64(input.at("commands").at(id).at("result").get<std::string>());KM3_REQUIRE(input_bytes.ok());
            protocol::CommandResult before_save;KM3_REQUIRE(before_save.ParseFromArray(input_bytes.value().data(),static_cast<int>(input_bytes.value().size())));
            KM3_CHECK(SameResult(terminal,before_save));
            // Pure copied-data controls exercise every scalar and exact map equality.
            auto changed=terminal;changed.set_command_id(id+"-different");KM3_CHECK(!SameResult(terminal,changed));
            changed=terminal;changed.set_success(!terminal.success());KM3_CHECK(!SameResult(terminal,changed));
            changed=terminal;changed.set_error_code(terminal.error_code()+"-different");KM3_CHECK(!SameResult(terminal,changed));
            changed=terminal;changed.set_message(terminal.message()+"-different");KM3_CHECK(!SameResult(terminal,changed));
            changed=terminal;(*changed.mutable_data())["execution_state"]="different";KM3_CHECK(!SameResult(terminal,changed));
            changed=terminal;changed.mutable_data()->erase("target_id");KM3_CHECK(!SameResult(terminal,changed));
            changed=terminal;(*changed.mutable_data())["extra-oracle-control"]="different";KM3_CHECK(!SameResult(terminal,changed));
            f.Poll(30);KM3_CHECK(f.Terminal(id)==nullptr);std::ofstream(f.Output()+"/pre-delegate.json")<<f.Disk();f.Release(false);
            KM3_REQUIRE(f.Wait([&]{return f.Gated(true);}));KM3_CHECK_EQ(PhaseOnDisk(f,id),std::string("terminal"));
            const auto committed=Json::parse(f.Disk());std::ofstream(f.Output()+"/post-delegate.json")<<committed.dump(2);
            auto bytes=security::DecodeBase64(committed.at("commands").at(id).at("result").get<std::string>());KM3_REQUIRE(bytes.ok());
            protocol::CommandResult stored;KM3_REQUIRE(stored.ParseFromArray(bytes.value().data(),static_cast<int>(bytes.value().size())));
            KM3_CHECK(SameResult(terminal,stored));KM3_CHECK(SameResult(before_save,stored));
            KM3_CHECK_EQ(stored.command_id(),id);KM3_CHECK(stored.success());KM3_CHECK_EQ(stored.data().at("execution_state"),std::string("confirmed"));
            KM3_CHECK_EQ(stored.data().at("completion_basis"),std::string("feedback_reached"));KM3_CHECK_EQ(stored.data().at("target_id"),std::string("lift.a1"));
            f.Poll(30);KM3_CHECK(f.Terminal(id)==nullptr);f.Release(true);
            KM3_REQUIRE(f.Wait([&]{return f.Terminal(id)!=nullptr;}));KM3_CHECK(f.Terminal(id)->success());KM3_CHECK(SameResult(stored,*f.Terminal(id)));KM3_CHECK(SameResult(terminal,*f.Terminal(id)));KM3_CHECK(f.CheckDurable(id));
            CheckRoute(f,id,0,m.seq_num(),false);CheckRoute(f,id,0,m.seq_num(),true);
            std::ofstream(f.Output()+"/terminal-oracle.json")<<Json{{"request_id",actual.reply.request_id()},{"command_id",id},
                {"routing_id_base64",security::EncodeBase64(std::vector<std::uint8_t>(actual.route.begin(),actual.route.end()))},
                {"rt_message_sequence",actual.reply.message().seq_num()},{"request_network_sequence",m.seq_num()},
                {"actual_send_return",actual.error},{"actual_send_errno",actual.saved_errno},{"actual_send_at",actual.at},
                {"successful_rt_terminal_count",terminals.size()},{"successful_same_route_ack_count",matching_ack},
                {"all_actual_rt_to_input_to_disk_to_network_equal",SameResult(terminal,before_save)&&SameResult(terminal,stored)&&SameResult(terminal,*f.Terminal(id))}}.dump(2);
        }
        Safety(f,true);f.Close();
    }
}
void ExpiryCases(const std::string& helper,const std::string& evidence) {
    for(unsigned timeout:{120U,3000U}) {
        Options o;o.follow_position=false;Fixture f("C05-"+std::to_string(timeout),helper,evidence,o);
        KM3_REQUIRE(f.Wait([&]{return f.Ready(1)&&f.Ready(2)&&f.NetworkReady("lift.b1");}));auto m=f.Signed(2,"1",timeout);const auto id=m.command().command_id();
        const auto wall=WallClockUs(),mono=MonotonicUs();const auto mono_after=MonotonicUs();
        const std::uint64_t expiry=core::ParseTimestampUs(m.command().ts()).value()+std::uint64_t{timeout}*1000;
        // This external pair predates the real persistence-thread conversion;
        // retain its prediction for diagnostics, never as that conversion's oracle.
        const auto diagnostic_upper=mono_after+(expiry>wall?expiry-wall:0);f.Send(m);KM3_REQUIRE(f.Wait([&]{return f.Submitted(2)>0;}));
        f.Poll(0); // Admit publication precedes Submit; collect it even if Drain raced publication.
        AdmissionClockCopy actual{};unsigned matches=0;
        for(const auto& clock:f.AdmissionClocks())if(clock.input_fits&&
            std::string(clock.command_id.data(),clock.id_bytes)==id&&
            std::string(clock.timestamp.data(),clock.timestamp_bytes)==m.command().ts()&&
            clock.timeout_ms==timeout) {actual=clock;++matches;}
        KM3_REQUIRE(matches==1);
        KM3_REQUIRE(actual.accepted&&actual.dispatch&&!actual.ambiguous);
        KM3_REQUIRE(actual.tid>0&&actual.call>0&&actual.parse_matches==1&&actual.phase==3);
        KM3_REQUIRE(actual.pair_wall_hits==1&&actual.pair_mono_hits==1);
        KM3_REQUIRE(actual.admit_caller&&actual.parse_caller&&actual.wall_caller&&actual.mono_caller);
        KM3_REQUIRE(actual.parsed_us==core::ParseTimestampUs(m.command().ts()).value());
        KM3_REQUIRE(actual.parsed_us<=UINT64_MAX-std::uint64_t{timeout}*1000);
        const auto actual_expiry=actual.parsed_us+std::uint64_t{timeout}*1000;
        KM3_REQUIRE(actual.wall_us<actual_expiry&&actual_expiry-actual.wall_us<=UINT64_MAX-actual.mono_us);
        // Exactly CommandProcessor's real formula; no epsilon, fake clock or
        // deduction of an input from its resulting deadline. Runtime's separate
        // conversion is not observed here; final min must not exceed this one.
        const auto upper=actual.mono_us+std::min(actual_expiry-actual.wall_us,std::uint64_t{timeout}*1000);
        KM3_CHECK_EQ(actual.deadline_us,upper);
        KM3_CHECK_EQ(AdmissionClockOverflow(),std::uint64_t{0});
        std::uint64_t deadline=0;for(const auto& ob:f.Observations())if(ob.kind==Observation::Submit&&ob.instance==2){deadline=ob.command.deadline_mono_us;KM3_CHECK(deadline<=upper);KM3_CHECK(deadline<=ob.at+500000);}
        KM3_REQUIRE(deadline>0);KM3_CHECK(f.Wait([&]{return f.Terminal(id)!=nullptr;}));
        if(const auto* r=f.Terminal(id)){KM3_CHECK(!r->success());KM3_CHECK_EQ(r->data().at("execution_state"),std::string("unknown"));KM3_CHECK_EQ(r->data().at("completion_basis"),std::string("unconfirmed"));KM3_CHECK(f.CheckDurable(id));}
        const auto until=deadline+100000;KM3_REQUIRE(f.Wait([&]{return MonotonicUs()>=until;},1000000));
        unsigned target=0,fc=0;for(const auto& e:f.Child())if(e.kind==pt::Kind::Tx&&e.packet.frame.fd){if(Special(e.packet.frame,0xfc))++fc;if(!Special(e.packet.frame,0xfc)&&Word16(e.packet.frame,2)==32814){++target;KM3_CHECK(e.at<=deadline);}}
        KM3_CHECK_EQ(fc,1U);KM3_CHECK(target>0);KM3_CHECK(Actions(f)>0);
        unsigned parent_target=0,late_parent_target=0,late_sdk_target=0,parent_hold=0,sdk_hold=0;
        for(const auto& e:f.Modules())if(e.send&&e.enter&&e.frame.fd&&!Special(e.frame,0xfc)) {
            if(Word16(e.frame,2)==32814){++parent_target;if(e.at>deadline)++late_parent_target;}
            else if(Word16(e.frame,2)==32768)++parent_hold;
        }
        for(const auto& e:f.Child())if(e.kind==pt::Kind::Tx&&e.packet.frame.fd&&!Special(e.packet.frame,0xfc)) {
            if(Word16(e.packet.frame,2)==32814&&e.at>deadline)++late_sdk_target;
            else if(Word16(e.packet.frame,2)==32768)++sdk_hold;
        }
        KM3_CHECK(parent_target>0);KM3_CHECK_EQ(late_parent_target,0U);KM3_CHECK_EQ(late_sdk_target,0U);
        std::ofstream(f.Output()+"/expiry-frame-classes.json")<<Json{{"parent_ordinary_target",parent_target},{"late_parent_ordinary_target",late_parent_target},{"late_sdk_ordinary_target",late_sdk_target},{"parent_anchor_hold",parent_hold},{"sdk_anchor_hold",sdk_hold},{"mono_after_wall_read",mono_after}}.dump(2);
        for(const auto& ob:f.Observations())if(ob.kind==Observation::Result&&ob.instance==2)KM3_CHECK(ob.result.phase!=driver::Phase::Confirmed);
        std::ofstream(f.Output()+"/expiry.json")<<Json{{"send_wall",wall},{"send_mono",mono},{"signed_expiry",expiry},
            {"diagnostic_external_upper",diagnostic_upper},{"external_upper_is_diagnostic_only",true},
            {"conversion_upper",upper},{"actual_deadline",deadline},{"observed_until",MonotonicUs()},{"target_tx",target},
            {"observer_source","CommandProcessor::Admit after matching successful ParseTimestampUs"},
            {"runtime_conversion_observed",false},{"admit_call",actual.call},{"admit_tid",actual.tid},
            {"command_id",id},{"timestamp",m.command().ts()},{"timeout_ms",actual.timeout_ms},
            {"actual_parsed_us",actual.parsed_us},{"actual_wall_us",actual.wall_us},{"actual_mono_us",actual.mono_us},
            {"actual_admit_deadline",actual.deadline_us},{"matching_admit_count",matches},
            {"admit_wrap_hits",AdmissionClockHits()},{"observer_overflow",AdmissionClockOverflow()},
            {"pair_wall_hits",actual.pair_wall_hits},{"pair_mono_hits",actual.pair_mono_hits},
            {"parse_matches",actual.parse_matches},{"phase",actual.phase},{"ambiguous",actual.ambiguous}}.dump(2);
        Safety(f,true);f.Close();
    }
}
void ColdCases(const std::string& helper,const std::string& evidence) {
    Options o;o.cold=true;o.check_initial_probe=true;Fixture f("C06",helper,evidence,o);
    KM3_REQUIRE(f.Wait([&]{return f.State().has_message()&&f.State().message().has_status()&&f.Network().size()>0;}));
    f.Poll(120);KM3_CHECK(!f.Ready(1)&&!f.Ready(2));KM3_CHECK_EQ(f.Latest(1).sample_seq,std::uint64_t{0});KM3_CHECK_EQ(f.Latest(2).sample_seq,std::uint64_t{0});
    Reject(f,f.Signed(2,"0.05"),"ECOMMAND_REJECTED");
    auto stop=f.Signed(2,"0",100,{},"motion.stop");
    for(unsigned part=0;part<3;++part) {
        if(part==1){stop=f.Signed(2,"0",100,{},"motion.stop");stop.mutable_command()->set_ts(FormatRfc3339(WallClockUs()-500000));stop=f.Resign(stop);}
        const auto from=f.Network().size(),count=f.State().stop_request_count();const auto stop_at=MonotonicUs();f.Send(stop);
        KM3_REQUIRE(f.Wait([&]{return NewAck(f,stop.command().command_id(),from)&&f.State().stop_request_count()>count;},500000));
        KM3_CHECK(NewAck(f,stop.command().command_id(),from)->accepted());
        KM3_CHECK(f.Wait([&]{return std::any_of(f.Observations().begin(),f.Observations().end(),[&](const auto& ob){return ob.kind==Observation::Stop&&ob.instance==2&&ob.at>=stop_at&&ob.ticket>0&&ob.error==0;});},500000));
        KM3_REQUIRE(f.Wait([&]{return NewTerminal(f,stop.command().command_id(),from)!=nullptr;},1000000));
        const auto* terminal=NewTerminal(f,stop.command().command_id(),from);KM3_CHECK(!terminal->success());
        KM3_CHECK_EQ(terminal->data().at("execution_state"),std::string("unknown"));KM3_CHECK_EQ(terminal->data().at("completion_basis"),std::string("unconfirmed"));
        CheckRoute(f,stop.command().command_id(),from,stop.seq_num(),false);CheckRoute(f,stop.command().command_id(),from,stop.seq_num(),true);
        // Targeted routes complete through Pending::stops; the cumulative
        // safety outcome counter is populated by global StopAll tracking only.
        KM3_CHECK_EQ(terminal->error_code(),std::string("ECOMMAND_REJECTED"));
        KM3_CHECK_EQ(terminal->message(),std::string("no_stop_predicate: no owned HOLD; zero action"));
    }
    Safety(f,true);KM3_CHECK(f.Wait([&]{return f.State().message().status().estop_latched();}));
    const auto before=Count(f);auto clear=f.Signed(1,"0",3000,{},"estop.clear");const auto id=clear.command().command_id();f.Send(clear);
    KM3_REQUIRE(f.Wait([&]{return f.Ack(id)!=nullptr;}));KM3_CHECK(!f.Ack(id)->accepted());
    KM3_CHECK(f.State().message().status().estop_latched());KM3_CHECK(f.State().message().status().estop_clear_blockers_size()>0);Unchanged(f,before);
    unsigned outcomes=0;for(const auto& x:f.State().stop_outcomes()){KM3_CHECK_EQ(x.execution_state(),std::string("unknown"));KM3_CHECK_EQ(x.completion_basis(),std::string("unconfirmed"));KM3_CHECK(x.event_seq()>0);++outcomes;}
    KM3_CHECK_EQ(outcomes,2U);bool no_a=false,no_b=false,stop_unknown=false;
    for(const auto& b:f.State().message().status().estop_clear_blockers()){no_a|=b=="lift.a1:no_stop_predicate";no_b|=b=="lift.b1:no_stop_predicate";}
    for(const auto& reason:f.State().message().status().estop_reasons())stop_unknown|=reason=="stop_unknown";
    KM3_CHECK(no_a&&no_b&&stop_unknown);
    std::ofstream(f.Output()+"/cold-stop-clear.json")<<Json{{"clear_ack",f.Ack(id)->ShortDebugString()},{"state",f.State().ShortDebugString()}}.dump(2);
    KM3_CHECK_EQ(f.Submitted(1)+f.Submitted(2),std::uint64_t{0});KM3_CHECK_EQ(f.State().driver_dispatch_count(),std::uint64_t{0});KM3_CHECK_EQ(Actions(f),std::size_t{0});
    unsigned opens=0;for(const auto& e:f.Child()){if(e.kind==pt::Kind::Open)++opens;if(e.kind==pt::Kind::Rx)KM3_CHECK(false);}
    KM3_CHECK(opens>0);for(const auto& ob:f.Observations())if(ob.kind==Observation::Result)KM3_CHECK(ob.result.phase!=driver::Phase::Confirmed);
    f.Close();
}
}
namespace {
void SdkCheck(bool value,const std::string& name) {
    ++km3test::CheckCount();if(!value)km3test::ReportFailure(__FILE__,__LINE__,name);
}
const SdkEvent* FaultEvent(const Fixture& f) {
    for(const auto& e:f.SdkEvents())if(e.phase==SdkPhase::FaultHit)return &e;return nullptr;
}
bool Sealed(const Fixture& f) {
    const auto& c=f.BoundaryLatest();
    return c.generation[1].module && c.endpoints[1].cleanup_complete && c.endpoints[2].cleanup_complete &&
        !c.endpoints[1].transport_open && !c.endpoints[2].transport_open && !c.ready[1] && !c.ready[2];
}
void NoUnapprovedTraffic(const Fixture& f,std::uint64_t module=0,bool reads_only=false) {
    unsigned sends=0;
    for(const auto&e:f.Child())if(e.kind==pt::Kind::Tx && (!module||e.packet.generation.module==module)) {
        const auto& frame=e.packet.frame;++sends;
        if(reads_only)KM3_CHECK(!Action(frame));
        if(frame.fd) for(unsigned slot=1;slot<=6;++slot) {
            const unsigned offset=2+10*(slot-1);
            const bool special=std::all_of(frame.data.begin()+offset,frame.data.begin()+offset+9,[](auto b){return b==0xff;});
            KM3_CHECK(!(special&&(frame.data[offset+9]==0xfc||frame.data[offset+9]==0xfd||frame.data[offset+9]==0xef)));
        }
    }
    if(reads_only)KM3_CHECK(sends>0); // Scheduled A uploads, no injected command.
    for(const auto&e:f.SdkEvents())if(e.phase==SdkPhase::Enter && (e.call==SdkCall::Transmit||e.call==SdkCall::TransmitFd) &&
        (!module||e.packet.generation.module==module)) {
        if(reads_only)KM3_CHECK(!Action(e.frame));
        if(e.frame.fd)for(unsigned slot=1;slot<=6;++slot) {
            const unsigned offset=2+10*(slot-1);const auto& d=e.frame.data;
            const bool special=std::all_of(d.begin()+offset,d.begin()+offset+9,[](auto b){return b==0xff;});
            KM3_CHECK(!(special&&(d[offset+9]==0xfc||d[offset+9]==0xfd||d[offset+9]==0xef)));
        }
    }
}
void CheckTicket(const Fixture& f,driver::CommandTicket ticket,unsigned instance,const std::string& named,bool sent) {
    bool accepted=false,attempted=false,unknown=false;unsigned terminal=0;
    for(const auto& e:f.Observations())if(e.kind==Observation::Result&&e.result.ticket==ticket&&e.instance==instance) {
        accepted|=e.result.phase==driver::Phase::Accepted;attempted|=e.result.phase==driver::Phase::Sent;
        if(e.result.phase==driver::Phase::Unknown||e.result.phase==driver::Phase::Failed||e.result.phase==driver::Phase::Confirmed)++terminal;
        unknown|=e.result.phase==driver::Phase::Unknown&&e.result.completion_basis==driver::CompletionBasis::Unconfirmed;
        KM3_CHECK(e.result.phase!=driver::Phase::Confirmed);
    }
    SdkCheck(ticket&&accepted&&unknown&&terminal==1&&attempted==sent,named);
}
struct SelectedCall {std::uint64_t entry=0,exit=0,tid=0;int error=0;};
SelectedCall SelectedParent(const Fixture& f,const SdkEvent& fault,bool send) {
    SelectedCall call{};
    // One native producer per slot; every call is synchronous/nested. The
    // selected child's Packet seq links Request→SDK, while parent TID/order
    // links the exact wrapper pair without inventing a private start time.
    for(const auto&e:f.Modules())if(e.slot==fault.packet.slot&&e.send==send&&e.enter&&e.at<=fault.at)
        call={e.at,0,e.tid,0};
    for(const auto&e:f.Modules())if(e.slot==fault.packet.slot&&e.send==send&&!e.enter&&e.tid==call.tid&&e.at>=fault.at) {
        call.exit=e.at;call.error=e.error;break;
    }
    bool request=false;
    for(const auto&e:f.Child())if(e.kind==pt::Kind::Request&&e.packet.request_seq==fault.packet.request_seq&&
        e.packet.slot==fault.packet.slot&&e.packet.generation==fault.packet.generation&&e.at>=call.entry&&e.at<=fault.at)request=true;
    KM3_CHECK(call.entry&&call.exit>=fault.at&&request);return call;
}
void ApiProof(const Fixture& f,const SdkEvent& fault,std::uint64_t end,bool open) {
    std::array<std::uint64_t,4> total{},window{},nominal{},maximum{};
    for(const auto&a:f.ApiSamples())if(a.source!=3) {
        KM3_CHECK(a.method<4&&a.exit>=a.entry);if(a.method>=4)continue;
        ++total[a.method];maximum[a.method]=std::max(maximum[a.method],a.exit-a.entry);
        if(a.entry>=fault.at&&a.exit<=end) {++window[a.method];if(a.exit<=fault.packet.deadline_us)++nominal[a.method];}
    }
    Json j{{"fault_enter_us",fault.at},{"parent_return_or_first_failure_us",end},{"packet_deadline_us",fault.packet.deadline_us},
        {"static_open_budget_us",2000000},{"static_io_budget_us",10000},{"private_exchange_start_available",false},
        {"actual_binding_calls",total},{"actual_hang_completed",window},{"completed_by_nominal_deadline",nominal},{"actual_max_elapsed_us",maximum},
        {"criterion",open?"all_four_completed_during_sdk_open_hang":"read_snapshot_and_poll_result_completed_during_sdk_io_hang; submit_stop_total_reported_separately"}};
    std::ofstream(f.Output()+"/api-proof.json")<<j.dump(2);
    for(unsigned method=0;method<4;++method) {
        KM3_CHECK(total[method]>0);
        if(open||method>=2)KM3_CHECK(window[method]>0);
        std::printf("B0 actual_api method=%u total=%llu hang_completed=%llu nominal_completed=%llu max_us=%llu\n",method,
            (unsigned long long)total[method],(unsigned long long)window[method],(unsigned long long)nominal[method],(unsigned long long)maximum[method]);
    }
    KM3_CHECK(end>=fault.at);
}
void SameGenerationFence(Fixture& f,const IpcGeneration& generation,const std::string& suffix) {
    const auto begin=MonotonicUs();unsigned opens=0,boots=0;
    for(const auto&e:f.SdkEvents())if(e.call==SdkCall::Open&&e.phase==SdkPhase::Enter)++opens;
    for(const auto&e:f.Child())if(e.kind==pt::Kind::Bootstrap)++boots;
    KM3_REQUIRE(f.SdkControlSync(SdkControlKind::ProbeRejected));
    KM3_REQUIRE(f.SdkControlSync(SdkControlKind::ProbeStop));
    KM3_REQUIRE(f.SdkControlSync(SdkControlKind::Reopen));
    KM3_REQUIRE(f.SendIpc(1,"1.0"));const auto rejected=f.IpcId();
    KM3_REQUIRE(f.Wait([&]{return f.Ack(rejected)!=nullptr;},500000));
    KM3_CHECK(!f.Ack(rejected)->accepted());KM3_CHECK(f.Terminal(rejected)==nullptr);
    f.Poll(250);
    const auto& copy=f.BoundaryLatest();
    for(unsigned id=1;id<=2;++id) {KM3_CHECK(copy.generation[id]==generation);KM3_CHECK(!copy.ready[id]);
        KM3_CHECK(!copy.endpoints[id].transport_open&&!copy.endpoints[id].owner_ready);KM3_CHECK(copy.local_open[id]!=0);}
    unsigned after_opens=0,after_boots=0;
    for(const auto&e:f.SdkEvents())if(e.call==SdkCall::Open&&e.phase==SdkPhase::Enter)++after_opens;
    for(const auto&e:f.Child())if(e.kind==pt::Kind::Bootstrap)++after_boots;
    KM3_CHECK_EQ(opens,after_opens);KM3_CHECK_EQ(boots,after_boots);
    for(const auto&a:f.ApiSamples())if(a.entry>=begin&&(a.method==0||a.method==1))KM3_CHECK(a.error!=0&&a.ticket==0);
    for(const auto&o:f.Observations())if(o.kind==Observation::Result&&o.at>=begin)KM3_CHECK(o.result.phase!=driver::Phase::Confirmed);
    std::ofstream(f.Output()+"/fence-"+suffix+".json")<<Json{{"begin",begin},{"end",MonotonicUs()},
        {"sdk_open_before",opens},{"sdk_open_after",after_opens},{"bootstrap_before",boots},{"bootstrap_after",after_boots},
        {"rejected_ack",f.Ack(rejected)->ShortDebugString()},{"ordinary_result","N/A"}}.dump(2);
}
void SdkCase(const std::string& test,const std::string& helper,const std::string& evidence) {
    Options options;options.core=false;
    options.sdk_fault=test=="F01"?SdkFault::OpenHang:test=="F02"?SdkFault::TxHangAfterAnchor:test=="F03"?SdkFault::RxHangAfterAnchor:SdkFault::DisconnectAfterAnchor;
    const auto construction=MonotonicUs();Fixture f(test,helper,evidence,options);
    KM3_CHECK(MonotonicUs()-construction<5000000);
    if(test!="F01") {KM3_REQUIRE(f.Wait([&]{return f.Ready(1)&&f.Ready(2);},2000000));
        KM3_REQUIRE(f.SdkControlSync(SdkControlKind::Arm));KM3_REQUIRE(f.SendIpc(1,"1.0"));}
    const auto command=f.IpcId();
    KM3_REQUIRE(f.Wait([&]{return FaultEvent(f)!=nullptr;},2500000));
    const auto fault=*FaultEvent(f);KM3_CHECK(fault.pid!=unsigned(::getpid())&&fault.pid>0&&fault.tid>0);
    KM3_CHECK(fault.ordinal==1&&fault.packet.generation.module&&fault.packet.generation.helper);
    KM3_CHECK(fault.type==41&&fault.device_index==0);
    KM3_CHECK(fault.packet.deadline_us>fault.at);
    KM3_REQUIRE(f.Wait([&]{return Sealed(f);},3000000));
    const auto old=f.BoundaryLatest().generation[1];KM3_CHECK(old==fault.packet.generation);
    KM3_CHECK(f.BoundaryLatest().generation[2]==old);
    std::uint64_t first_failure=0;
    const auto expected_failure=test=="F04"?ErrorCode::EDeviceError:ErrorCode::ECommandTimeout;
    for(const auto& c:f.BoundaryCopies())if(c.generation_index==0&&c.at>=fault.at&&c.endpoints[1].error==expected_failure) {first_failure=c.at;break;}
    KM3_CHECK(first_failure>fault.at);
    for(unsigned id=1;id<=2;++id) {
        const auto&r=f.BoundaryLatest().endpoints[id];KM3_CHECK(!r.transport_open&&!r.owner_ready);
        KM3_CHECK_EQ(r.physical_open_count,test=="F01"?std::uint64_t{0}:std::uint64_t{2});
        KM3_CHECK(f.Latest(id).validity!=driver::Validity::Valid);
    }
    if(test=="F01") {
        SdkCheck(f.BoundaryLatest().endpoints[1].error==ErrorCode::ECommandTimeout&&f.BoundaryLatest().endpoints[2].error==ErrorCode::ECommandTimeout,"F01.shared_open_timeout_error");
        KM3_CHECK(fault.call==SdkCall::Open&&fault.packet.op==Op::Open);
        std::array<driver::CommandTicket,3> pre_fault_stop{};
        for(unsigned id=1;id<=2;++id)
            for(const auto&o:f.Observations())if(o.kind==Observation::Stop&&o.instance==id&&o.at<fault.at&&o.ticket){pre_fault_stop[id]=o.ticket;break;}
        KM3_REQUIRE(f.Wait([&]{
            for(unsigned id=1;id<=2;++id) {
                bool arrived=false;
                for(const auto&o:f.Observations())if(pre_fault_stop[id]&&o.kind==Observation::Result&&o.instance==id&&
                    o.result.ticket==pre_fault_stop[id]&&o.result.phase==driver::Phase::Unknown&&
                    std::strstr(o.detail.message,"no_stop_predicate")) arrived=true;
                if(!arrived)return false;
            }
            return true;
        },1000000));
        for(unsigned id=1;id<=2;++id) {
            driver::CommandTicket ticket=0;
            for(const auto&o:f.Observations())if(o.kind==Observation::Stop&&o.instance==id&&o.at<fault.at&&o.ticket){ticket=o.ticket;break;}
            CheckTicket(f,ticket,id,"F01.preopen_stop_unknown",false);
            bool no_predicate=false;for(const auto&o:f.Observations())if(o.kind==Observation::Result&&o.result.ticket==ticket&&o.result.phase==driver::Phase::Unknown)
                no_predicate|=std::strstr(o.detail.message,"no_stop_predicate")!=nullptr;
            KM3_CHECK(no_predicate);
        }
        unsigned sdk_open=0;for(const auto&e:f.SdkEvents()) {
            if(e.call==SdkCall::Open&&e.phase==SdkPhase::Enter)++sdk_open;
            if(e.phase==SdkPhase::Return||e.call==SdkCall::Init||e.call==SdkCall::Start||e.call==SdkCall::Transmit||e.call==SdkCall::Receive||e.call==SdkCall::TransmitFd||e.call==SdkCall::ReceiveFd)KM3_CHECK(false);
        }
        KM3_CHECK_EQ(sdk_open,1U);
        for(const auto&e:f.Child())KM3_CHECK(e.kind!=pt::Kind::Open&&e.kind!=pt::Kind::Init&&e.kind!=pt::Kind::Start&&e.kind!=pt::Kind::Tx&&e.kind!=pt::Kind::Rx);
        for(const auto&o:f.Observations())if(o.kind==Observation::Submit)KM3_CHECK(o.ticket==0&&o.error!=0);
    } else {
        KM3_REQUIRE(f.Wait([&]{return f.Terminal(command)!=nullptr;},1000000));
        KM3_CHECK(f.Ack(command)&&f.Ack(command)->accepted());
        const auto* result=f.Terminal(command);KM3_CHECK(result&&!result->success());
        if(result) {KM3_CHECK(result->data().count("execution_state")&&result->data().at("execution_state")=="unknown");KM3_CHECK(result->data().count("completion_basis")&&result->data().at("completion_basis")=="unconfirmed");}
        driver::CommandTicket ticket=0;for(const auto&o:f.Observations())if(o.kind==Observation::Submit&&o.instance==1&&o.ticket){ticket=o.ticket;break;}
        CheckTicket(f,ticket,1,test=="F02"?"F02.attempted_ticket_unknown":"B0.attempted_ticket_unknown",true);
        bool anchor_enter=false,anchor_return=false,hal_attempt=false;std::uint64_t returned_at=0;unsigned target=0,edge=0;
        for(const auto&e:f.SdkEvents()) {
            if(e.call==SdkCall::Transmit&&e.frame.id==0x601&&Word16(e.frame,1)==0x607a&&e.frame.data[0]==0x23) {
                KM3_CHECK_EQ(Word32(e.frame),0U);
                if(e.phase==SdkPhase::Enter)anchor_enter=true;
                if(e.phase==SdkPhase::Return&&e.result==1){anchor_return=true;returned_at=e.at;}
            }
            if(e.call==SdkCall::Hal&&e.phase==SdkPhase::Trace&&e.trace.direction==LysTraceDirection::Tx&&e.trace.phase==LysTracePhase::Attempt&&
                e.trace.id==0x601&&e.trace.data[0]==0x23&&e.trace.data[1]==0x7a&&e.trace.data[2]==0x60)hal_attempt=true;
            if(e.phase==SdkPhase::Return&&e.call_id==fault.call_id&&test!="F04")KM3_CHECK(false);
        }
        for(const auto&e:f.Child())if(e.kind==pt::Kind::Tx&&!e.packet.frame.fd) {
            if(Word16(e.packet.frame,1)==0x607a&&Word32(e.packet.frame)==1250)++target;
            if(Word16(e.packet.frame,1)==0x6040&&(Word32(e.packet.frame)&16))++edge;
        }
        KM3_CHECK(anchor_enter&&hal_attempt);KM3_CHECK_EQ(target,0U);KM3_CHECK_EQ(edge,0U);
        if(test=="F03") {
            KM3_CHECK(anchor_return&&returned_at<fault.at);KM3_CHECK(fault.call==SdkCall::Receive&&fault.physical==1&&fault.count==1&&fault.wait==0&&fault.packet.op==Op::Receive);
        } else {KM3_CHECK(!anchor_return);KM3_CHECK(fault.call==SdkCall::Transmit&&fault.physical==1&&fault.packet.op==Op::Send);}
    }
    const auto selected=test=="F01"?SelectedCall{}:SelectedParent(f,fault,test!="F03");
    if(test=="F03")SdkCheck(selected.error==int(ErrorCode::ECommandTimeout),"F03.selected_receive_timeout_propagated");
    if(test=="F04") {
        KM3_CHECK(selected.error==int(ErrorCode::EDeviceError));
        bool disconnected=false;for(const auto&e:f.SdkEvents())if(e.call_id==fault.call_id&&e.phase==SdkPhase::Return)
            disconnected=e.result==0&&e.saved_errno==ENODEV;KM3_CHECK(disconnected);
        KM3_CHECK(f.BoundaryLatest().endpoints[1].error==ErrorCode::EDeviceError);
    }
    SameGenerationFence(f,old,"old");
    std::uint64_t next_module=0;
    if(test!="F04")ApiProof(f,fault,test=="F01"?first_failure:selected.exit,test=="F01");
    else {
        // F04 has no long callback hang. Actual all-four totals remain measured,
        // with no fabricated within-hang claim for the immediate disconnect.
        std::array<std::uint64_t,4> totals{};for(const auto&a:f.ApiSamples())++totals[a.method];for(auto n:totals)KM3_CHECK(n>0);
        std::ofstream(f.Output()+"/api-proof.json")<<Json{{"actual_binding_calls",totals},{"hang_window_applicable",false}}.dump(2);
        KM3_REQUIRE(f.SdkControlSync(SdkControlKind::Presence));SameGenerationFence(f,old,"appearance");
        const auto maintenance=MonotonicUs();KM3_REQUIRE(f.SdkRebuild());
        KM3_REQUIRE(f.Wait([&]{const auto&c=f.BoundaryLatest();return c.generation_index==1&&c.endpoints[1].transport_open&&c.endpoints[2].transport_open&&c.endpoints[1].physical_open_count==2&&f.Ready(1);},2500000));
        const auto next=f.BoundaryLatest().generation[1];
        next_module=next.module;
        const auto latch_after=ReadFile(f.Config().estop_latch_file);
        const auto latch_after_json=Json::parse(latch_after);
        KM3_CHECK(latch_after_json.at("state")=="latched");
        std::ofstream(f.Output()+"/latch-after-next.json")<<latch_after;
        KM3_CHECK(next.boot!=old.boot&&next.module&&next.module!=old.module);
        SdkCheck(next.helper&&next.helper!=old.helper,"F04.helper_generation_changes");
        KM3_CHECK(next==f.BoundaryLatest().generation[2]);KM3_CHECK(next.boot.back()==2);
        bool next_identity=false,bootstrap=false;
        for(const auto&e:f.SdkEvents())if(e.packet.generation==next&&e.call==SdkCall::BoardInfo&&e.phase==SdkPhase::Return&&e.result==1&&std::string(e.serial)=="TEST-ONLY-ID-NEXT")next_identity=true;
        for(const auto&e:f.Child())if(e.kind==pt::Kind::Bootstrap&&e.packet.generation==next)bootstrap=true;
        KM3_CHECK(next_identity&&bootstrap);KM3_CHECK(!f.Ready(2));
        const auto old_probe=MonotonicUs();KM3_REQUIRE(f.SdkControlSync(SdkControlKind::ProbeOld));f.Poll(250);
        std::array<unsigned,4> old_methods{};
        for(const auto&a:f.ApiSamples())if(a.source==3) {++old_methods[a.method];KM3_CHECK(a.generation==old&&!a.ready);
            if(a.method<2)KM3_CHECK(a.error!=0&&!a.ticket);}
        for(auto n:old_methods)KM3_CHECK_EQ(n,2U);
        for(const auto&o:f.Observations())if(o.at>=old_probe) {
            if(o.kind==Observation::Snapshot&&std::equal(std::begin(o.snapshot.boot_id.bytes),std::end(o.snapshot.boot_id.bytes),old.boot.begin()))KM3_CHECK(o.snapshot.validity!=driver::Validity::Valid);
            if(o.kind==Observation::Result)KM3_CHECK(o.result.phase!=driver::Phase::Confirmed);
        }
        for(const auto&e:f.Child())if(e.packet.generation==next) {KM3_CHECK(e.at>=maintenance);if(e.kind==pt::Kind::Rx)KM3_CHECK(!e.packet.frame.fd);}
        NoUnapprovedTraffic(f,next.module,true);
        std::ofstream(f.Output()+"/generation-proof.json")<<Json{{"old_boot",old.boot},{"new_boot",next.boot},{"old_module",old.module},{"new_module",next.module},
            {"old_helper",old.helper},{"new_helper",next.helper},{"actual_returned_identity",next_identity?"TEST-ONLY-ID-NEXT":""},
            {"old_api_counts",old_methods},{"maintenance",maintenance},{"old_probe",old_probe}}.dump(2);
    }
    NoUnapprovedTraffic(f);f.Close();NoUnapprovedTraffic(f);
    if(next_module)NoUnapprovedTraffic(f,next_module,true);
}
}
int SdkMain(int argc,char** argv) {
    std::string test,helper,evidence;
    for(int i=1;i+1<argc;i+=2) {const std::string option=argv[i];if(option=="--case")test=argv[i+1];else if(option=="--helper")helper=argv[i+1];else if(option=="--evidence")evidence=argv[i+1];else return 2;}
    if(argc!=7||helper.empty()||evidence.empty()||(test!="F01"&&test!="F02"&&test!="F03"&&test!="F04")) {std::fprintf(stderr,"invalid or unimplemented SDK case selector\n");return 2;}
    std::filesystem::create_directories(evidence);
    const auto run_path=std::filesystem::path(evidence)/(test+"-"+std::to_string(::getpid())+"-"+std::to_string(MonotonicUs()));
    if(!std::filesystem::create_directory(run_path)){std::fprintf(stderr,"exclusive SDK evidence directory unavailable\n");return 2;}
    case_deadline=MonotonicUs()+25000000;
    std::printf("evidence run directory=%s\nrunning 1 test case=%s skips=0 pid=%ld\n",run_path.c_str(),test.c_str(),long(::getpid()));
    AllocationPositive();
    try {SdkCase(test,helper,run_path.string());}catch(const std::exception&e){KM3_CHECK(false);std::fprintf(stderr,"fixture exception: %s\n",e.what());}
    ProbeSummary(run_path.string());
    std::printf("1 case, %d checks, %d failures, 0 skips\n",km3test::CheckCount(),km3test::FailureCount());
    return km3test::FailureCount()?1:0;
}
int Main(int argc,char** argv,bool core) {
    std::string test,helper,evidence;
    for(int i=1;i+1<argc;i+=2){const std::string option=argv[i];if(option=="--case")test=argv[i+1];else if(option=="--helper")helper=argv[i+1];else if(option=="--evidence")evidence=argv[i+1];else return 2;}
    if(argc!=7||helper.empty()||evidence.empty()||(core?(test!="C01"&&test!="C02"&&test!="C03"&&test!="C04"&&test!="C05"&&test!="C06"):(test!="H01"&&test!="H02"))) {std::fprintf(stderr,"invalid or unimplemented case selector\n");return 2;}
    std::filesystem::create_directories(evidence);
    const auto run_path = std::filesystem::path(evidence) / (test + "-" + std::to_string(::getpid()) + "-" + std::to_string(MonotonicUs()));
    std::error_code ec;
    if (!std::filesystem::create_directory(run_path, ec)) {
        std::fprintf(stderr, "cannot create exclusive evidence directory %s: %s\n", run_path.c_str(), ec ? ec.message().c_str() : "already exists");
        return 2;
    }
    case_deadline=MonotonicUs()+25000000;
    std::printf("evidence run directory=%s\n",run_path.c_str());
    std::printf("running 1 test case=%s skips=0 pid=%ld\n",test.c_str(),long(::getpid()));
    AllocationPositive();
    try {
        if(test=="C01"||test=="C02")RunPositive(test,helper,run_path.string());
        else if(test=="H01")HostA(helper,run_path.string());
        else if(test=="H02")HostB(helper,run_path.string());
        else if(test=="C03")SecurityCases(helper,run_path.string());
        else if(test=="C04")PersistenceCases(helper,run_path.string());
        else if(test=="C05")ExpiryCases(helper,run_path.string());
        else if(test=="C06")ColdCases(helper,run_path.string());
    }catch(const std::exception&e){KM3_CHECK(false);std::fprintf(stderr,"fixture exception: %s\n",e.what());}
    ProbeSummary(run_path.string());
    std::printf("1 case, %d checks, %d failures, 0 skips\n",km3test::CheckCount(),km3test::FailureCount());
    return km3test::FailureCount()?1:0;
}
}

namespace km3::lift::p3g {
namespace {
void MappingRequire(bool value,const char* message) {
    ++km3test::CheckCount();
    if(!value){km3test::ReportFailure(__FILE__,__LINE__,message);throw std::runtime_error(message);}
}
struct MappingContext {
    std::atomic<unsigned> common{0},physical{0};
    std::atomic<std::uint64_t> common_first{0},physical_first{0},accesses{0},after_join{0};
    std::atomic<bool> retired{false};
};
void MappingHook(MappingContext& c,bool physical) noexcept {
    ++c.accesses;if(c.retired.load())++c.after_join;
    auto& count=physical?c.physical:c.common;
    if(++count==1)(physical?c.physical_first:c.common_first)=MonotonicUs();
}
// Owns contexts before runtime creation. Every failure joins the only requested
// module, drains its true producers, and writes evidence before unmapping.
struct MappingRun {
    std::string directory,output;
    Shared* shared=nullptr;
    std::array<MappingContext,4> contexts{};
    std::unique_ptr<ProductionLiftRuntime> runtime;
    std::unique_ptr<ICanDevice> endpoint;
    std::shared_ptr<Binding> binding;
    std::vector<ModuleEvent> modules;
    std::vector<SdkEvent> sdk;
    std::vector<pt::Event> child;
    bool closed=false;
    void Drain() {
        for(unsigned slot=0;slot<2;++slot) {ModuleEvent e{};while(TakeModule(slot,e))modules.push_back(e);}
        if(!shared)return;
        auto& r=shared->sdk;auto tail=pt::Load(r.tail);const auto head=pt::Load(r.head);
        while(tail<head){sdk.push_back(r.events[tail%kSdkCapacity]);++tail;}pt::Store(r.tail,tail);
        auto& legacy=shared->legacy;auto t=pt::Load(legacy.tail);const auto h=pt::Load(legacy.head);
        while(t<h){child.push_back(legacy.events[t%pt::kCapacity]);++t;}pt::Store(legacy.tail,t);
    }
    void Close() noexcept {
        if(closed)return;closed=true;
        const auto start=MonotonicUs();
        if(endpoint)(void)endpoint->Close();
        if(runtime)runtime->ShutdownOnManagement();
        Drain();
        for(auto& c:contexts)c.retired=true;
        std::array<std::uint64_t,4> counts{};
        for(unsigned i=0;i<4;++i)counts[i]=contexts[i].accesses.load();
        // These reads are separated by an actual postjoin interval and all
        // evidence serialization. Context remains valid until runtime destruction.
        const auto until=MonotonicUs()+2000;
        while(MonotonicUs()<until)std::this_thread::yield();
        std::ofstream hooks(output+"/contexts.jsonl");
        for(unsigned i=0;i<4;++i) {
            auto& c=contexts[i];KM3_CHECK_EQ(c.accesses.load(),counts[i]);KM3_CHECK_EQ(c.after_join.load(),std::uint64_t{0});
            hooks<<Json{{"module",i/2},{"physical",i%2},{"common",c.common.load()},{"physical_hits",c.physical.load()},
                {"common_first",c.common_first.load()},{"physical_first",c.physical_first.load()},{"joined_accesses",counts[i]},
                {"postjoin_accesses",c.after_join.load()},{"observed_at",MonotonicUs()}}.dump()<<'\n';
        }
        auto binary=[&](const char* name,const auto& records) {
            std::ofstream out(output+"/"+name,std::ios::binary);
            out.write(reinterpret_cast<const char*>(records.data()),records.size()*sizeof(records.front()));
        };
        binary("module-events.bin",modules);binary("sdk-events.bin",sdk);binary("child-events.bin",child);
        // Preserve every SDK record; the full POD binaries carry all frame flags,
        // packet deadlines and trace fields, including any later added columns.
        std::ofstream records(output+"/module-events.jsonl");
        for(const auto& e:modules)records<<Json{{"at",e.at},{"tid",e.tid},{"slot",e.slot},{"phase",e.phase},
            {"send",e.send},{"enter",e.enter},{"error",e.error},{"errno",e.saved_errno},{"has_frame",e.has_frame},
            {"call_id",e.call_id},{"module_identity",e.module_identity},
            {"generation",{{"boot",e.generation.boot},{"module",e.generation.module},{"helper",e.generation.helper}}},
            {"frame",{{"id",e.frame.id},{"fd",e.frame.fd},{"brs",e.frame.bitrate_switch},{"dlc",e.frame.dlc},
                {"extended",e.frame.extended},{"remote",e.frame.remote},{"data",e.frame.data}}}}.dump()<<'\n';
        if(binding)while(binding->PollResult()){}
        binding.reset();endpoint.reset();runtime.reset();
        for(unsigned i=0;i<4;++i) {KM3_CHECK_EQ(contexts[i].accesses.load(),counts[i]);KM3_CHECK_EQ(contexts[i].after_join.load(),std::uint64_t{0});}
        RetireModuleProducers();
        if(shared) {
            const auto pid=static_cast<pid_t>(pt::Load(shared->legacy.helper_pid));int status=0;
            if(pid>0){errno=0;KM3_CHECK(::kill(pid,0)==-1&&errno==ESRCH);errno=0;KM3_CHECK(::waitpid(pid,&status,WNOHANG)==-1&&errno==ECHILD);}
            KM3_CHECK_EQ(pt::Load(shared->legacy.invalid),std::uint64_t{0});KM3_CHECK_EQ(pt::Load(shared->legacy.overflow),std::uint64_t{0});
            KM3_CHECK_EQ(pt::Load(shared->sdk.invalid),std::uint64_t{0});KM3_CHECK_EQ(pt::Load(shared->sdk.overflow),std::uint64_t{0});
            std::ofstream(output+"/lifetime.json")<<Json{{"pid",pid},{"finished",pt::Load(shared->legacy.finished)},
                {"joined_at",start},{"final_at",MonotonicUs()},{"cleanup_us",MonotonicUs()-start}}.dump(2);
            ::munmap(shared,sizeof(Shared));shared=nullptr;
        }
        std::filesystem::remove_all(directory);KM3_CHECK(!std::filesystem::exists(directory));
        KM3_CHECK(MonotonicUs()-start<5000000);
    }
    ~MappingRun(){Close();}
};
void MappingOne(const std::string& helper,const std::string& evidence,unsigned module,unsigned physical,unsigned mode) {
    // mode0 copied real callbacks, mode1 original three-argument default-null,
    // mode2 explicitly zeroed table. No runtime opens more than one module.
    MappingRequire(MonotonicUs()<case_deadline,"D17 shared absolute budget");
    MappingRun run;
    char pattern[]="/tmp/km3-p3g-d17-XXXXXX";
    const auto* root=::mkdtemp(pattern);MappingRequire(root,"D17 private directory");run.directory=root;
    run.output=evidence+"/D17-m"+std::to_string(module)+"-p"+std::to_string(physical)+"-mode"+std::to_string(mode);
    MappingRequire(std::filesystem::create_directory(run.output),"D17 exclusive evidence directory");
    const int fd=::open((run.directory+"/shared").c_str(),O_CREAT|O_EXCL|O_RDWR|O_CLOEXEC,0600);
    MappingRequire(fd>=0&&!::ftruncate(fd,sizeof(Shared)),"D17 shared file");
    void* memory=::mmap(nullptr,sizeof(Shared),PROT_READ|PROT_WRITE,MAP_SHARED,fd,0);::close(fd);
    MappingRequire(memory!=MAP_FAILED,"D17 mapping");run.shared=new(memory)Shared{};run.shared->config.observe_sdk=true;
    auto loaded=LoadConfigFile(std::string(KM3_REPO_ROOT)+"/device/config/examples/lift-runtime.json");MappingRequire(loaded.ok(),"D17 original typed example");
    auto cfg=loaded.value();const auto buses=cfg.usb_can;const auto prototype=cfg.instances[physical?0:1];
    cfg.instances.clear();cfg.usb_can.clear();
    for(unsigned m=0;m<=module;++m) {
        for(auto bus:buses) {
            bus.logical="d17."+std::to_string(m)+"."+std::to_string(bus.lys.channel);
            bus.device="lys:d17-"+std::to_string(m)+"-"+std::to_string(bus.lys.channel);
            bus.lys.serial=m==module?"TEST-ONLY-ID":"TEST-UNREQUESTED";
            // PMMP-only mapping has no powered joints on its paired FD channel.
            if(physical==1 && bus.lys.channel==0) {
                bus.lys.powered_joint_ids.clear();bus.lys.powered_joint_ids_present=false;
            }
            bus.lys.ownership_directory=run.directory;cfg.usb_can.push_back(bus);
        }
        auto i=prototype;i.instance_id=m+1;i.runtime_id="lift.map"+std::to_string(m);i.inventory_id="MAP"+std::to_string(m);
        i.bus="d17."+std::to_string(m)+"."+std::to_string(physical);i.address=1;
        i.stop_policy_approved=true;i.lift_options.runtime.enable_policy=LiftEnablePolicy::OnPosition;cfg.instances.push_back(i);
    }
    const auto bridge=BuildRuntimeConfig(cfg);MappingRequire(bridge.ok()&&bridge.value().modules.size()==module+1,"D17 actual module first-occurrence bridge");
    MappingRequire(bridge.value().instances.back().module_index==module && bridge.value().instances.back().channel==physical,"D17 requested descriptor index physical mapping");
    pt::Store(run.shared->published,1);MappingRequire(Valid(*run.shared),"D17 immutable legacy fake descriptor");
    IpcTestLaunch launch{helper,"normal",run.directory+"/shared",nullptr,nullptr};
    {
        std::vector<RuntimeTestHooks::Module> table(module+1);
        if(mode==0)for(unsigned m=0;m<=module;++m)for(unsigned ch=0;ch<2;++ch) {
            auto& c=table[m].physical_channels[ch];c.context=&run.contexts[2*m+ch];
            c.before_common_admission=[](void* p){MappingHook(*static_cast<MappingContext*>(p),false);};
            c.before_physical_admission=[](void* p){MappingHook(*static_cast<MappingContext*>(p),true);};
        }
        RuntimeTestHooks descriptor{table.data(),table.size()};
        auto created=mode==1?ProductionLiftRuntime::CreateForTesting(cfg,Boot(),launch):
            ProductionLiftRuntime::CreateForTesting(cfg,Boot(),launch,&descriptor);
        MappingRequire(created.ok(),"D17 actual factory construction");run.runtime=std::move(created.value());
        // Destroy every descriptor value and its storage immediately after the
        // factory returns, before requesting/opening any module/owner.
        for(auto& m:table)m={};
    }
    const auto endpoint_config=std::find_if(cfg.usb_can.begin(),cfg.usb_can.end(),[&](const auto& b){return b.logical==cfg.instances.back().bus;});
    MappingRequire(endpoint_config!=cfg.usb_can.end(),"D17 selected endpoint config");
    auto made=run.runtime->CreateCan(*endpoint_config);MappingRequire(made.ok(),"D17 only one requested module endpoint");run.endpoint=std::move(made.value());
    auto* delegated=dynamic_cast<IDelegatedLiftEndpoint*>(run.endpoint.get());MappingRequire(delegated,"D17 actual delegated endpoint");
    auto borrowed=delegated->BorrowBinding(module+1);MappingRequire(borrowed.ok(),"D17 exact active module binding");run.binding=borrowed.value();
    MappingRequire(run.endpoint->Open().ok(),"D17 actual local Open intent");
    auto wait=[&](const auto& predicate,std::uint64_t duration) {
        const auto end=std::min(case_deadline,MonotonicUs()+duration);
        while(!predicate()&&MonotonicUs()<end) {
            pt::Store(run.shared->legacy.rx_gate,1);pt::Add(run.shared->legacy.pulse);run.Drain();std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        run.Drain();return predicate();
    };
    driver::DriverSnapshot snapshot{};
    MappingRequire(wait([&]{(void)run.binding->ReadSnapshot(module+1,snapshot);return delegated->Readiness().owner_ready && snapshot.sample_seq && snapshot.validity==driver::Validity::Valid;},2500000),"D17 real calibration_or_MID0 readiness");
    driver::DriverCommand command{};command.instance_id=module+1;
    command.operation=physical?driver::Operation::SetLiftPositionMm:driver::Operation::SetLiftPositionDeg;
    command.payload.kind=driver::PayloadKind::Position;command.payload.value=0.5;command.deadline_mono_us=MonotonicUs()+500000;
    // Preserve readiness uploads separately. Only the requested post-cut action
    // can establish this asynchronous Submit's copied physical callback.
    run.Drain();const auto ledger_cut=run.modules.size();
    const auto& active=run.contexts[module*2+physical];
    const auto physical_before=active.physical.load();
    const auto submit_at=MonotonicUs();
    auto submitted=run.binding->Submit(command);MappingRequire(submitted.ok(),"D17 actual original Binding Submit");
    const auto ticket=submitted.value();const auto generation=run.binding->Generation();
    ModuleEvent action{};
    MappingRequire(wait([&]{
        for(std::size_t n=ledger_cut;n<run.modules.size();++n) {
            const auto& e=run.modules[n];
            if(!e.send || !e.enter || e.phase!=0 || e.at<submit_at ||
                e.slot!=(physical?0U:1U) || e.generation!=generation || !e.module_identity || !e.call_id)continue;
            const auto node=cfg.instances.back().address;
            // PMMP upload (cs=0x40) is readiness evidence, never an action.
            // P65's first action is FC in this configured joint's common slot.
            const auto offset=2+10*(node-1);
            const bool intended=physical ? (!e.frame.fd && !e.frame.extended && !e.frame.remote &&
                e.frame.dlc==8 && e.frame.id==0x600U+node && (e.frame.data[0]&0xe0)==0x20) :
                (e.frame.fd && e.frame.dlc==64 && e.frame.data[offset+9]==0xfc &&
                 std::all_of(e.frame.data.begin()+offset,e.frame.data.begin()+offset+9,[](auto v){return v==255;}));
            if(intended && (mode!=0 || (active.physical.load()>physical_before &&
                active.physical_first.load()>=submit_at && active.physical_first.load()<=e.at))) {action=e;return true;}
        }
        return false;
    },200000),"D17 actual post_Submit intended_node action Send and copied physical hook mapping");
    if(mode==0) {
        MappingRequire(active.physical.load()>0,"D17 copied_descriptor_physical_context_called");
        if(!physical)MappingRequire(active.common.load()>0 && active.common_first.load()<=active.physical_first.load(),"D17 common_before_native_Admit_before_physical");
        else MappingRequire(active.common.load()==0,"D17 PMMP_does_not_invent_P65_common_hook");
    }
    for(unsigned m=0;m<=module;++m)for(unsigned ch=0;ch<2;++ch)if(mode || m!=module || ch!=physical)
        MappingRequire(run.contexts[2*m+ch].accesses.load()==0,"D17 defaultnull_zeroed_unused_module_channel_no_callback");
    for(const auto& e:run.modules) {
        MappingRequire(e.slot==(physical?0U:1U),"D17 physical0_slot1_physical1_slot0");
        if(e.send && e.enter)MappingRequire(e.generation==run.binding->Generation(),"D17 actual module generation matches requested Binding");
    }
    unsigned opens=0;for(const auto& e:run.sdk)if(e.call==SdkCall::Open && e.phase==SdkPhase::Enter)++opens;
    MappingRequire(opens==1,"D17 exactly_one_open_module_no_two_helpers_global_SPSC");
    std::ofstream(run.output+"/mapping.json")<<Json{{"module",module},{"physical",physical},{"paired_slot",physical?0:1},
        {"mode",mode},{"original_3arg",mode==1},{"zeroed_table",mode==2},{"descriptor_storage_destroyed_before_open",true},
        {"actual_open_modules",opens},{"sample_seq",snapshot.sample_seq},{"ticket",ticket},
        {"readiness_ledger_cut",ledger_cut},{"submit_at",submit_at},{"action_entry",action.at},
        {"action_call_id",action.call_id},{"action_module_identity",action.module_identity},
        {"physical_before",physical_before},{"physical_first",active.physical_first.load()},
        {"action_frame_id",action.frame.id},{"action_cs",action.frame.data[0]}}.dump(2);
    run.Close();
}
void MappingInvalid(const std::string& helper,const std::string& evidence) {
    auto loaded=LoadConfigFile(std::string(KM3_REPO_ROOT)+"/device/config/examples/lift-runtime.json");MappingRequire(loaded.ok(),"D17 invalid-table example");
    auto cfg=loaded.value();for(auto& bus:cfg.usb_can){bus.lys.serial="TEST-ONLY-ID";bus.lys.ownership_directory=evidence;}
    const auto bridge=BuildRuntimeConfig(cfg);MappingRequire(bridge.ok(),"D17 invalid-table typed config");
    IpcTestLaunch launch{helper,"normal",evidence+"/must-not-open",nullptr,nullptr};
    RuntimeTestHooks null_table{nullptr,bridge.value().modules.size()};
    RuntimeTestHooks null_zero{nullptr,0};RuntimeTestHooks::Module one{};
    RuntimeTestHooks wrong_count{&one,bridge.value().modules.size()+1};
    for(const auto* descriptor:{&null_table,&null_zero,&wrong_count}) {
        auto result=ProductionLiftRuntime::CreateForTesting(cfg,Boot(),launch,descriptor);
        MappingRequire(!result && result.code()==ErrorCode::EInvalidConfig,"D17 invalid_null_count_rejected_before_manager_HAL");
    }
    cfg.instances.clear();cfg.usb_can.clear();
    auto production=ProductionLiftRuntime::Create(cfg,Boot());MappingRequire(production.ok(),"D17 production_fixednull_empty_valid_config");
    MappingRequire(production.value()->Configuration().modules.empty(),"D17 production_empty_zero_modules_zero_SDK");production.value()->ShutdownOnManagement();
    auto default_empty=ProductionLiftRuntime::CreateForTesting(cfg,Boot(),launch);MappingRequire(default_empty.ok(),"D17 old_3arg_empty_compatibility");default_empty.value()->ShutdownOnManagement();
    auto invalid_empty=ProductionLiftRuntime::CreateForTesting(cfg,Boot(),launch,&null_zero);
    MappingRequire(!invalid_empty && invalid_empty.code()==ErrorCode::EInvalidConfig,"D17 nonnull_nulltable_zero_count_empty_invalid");
    std::ofstream(evidence+"/D17-invalid-production.json")<<Json{{"invalid_descriptors",4},{"error","EINVALID_CONFIG"},
        {"manager_or_HAL_on_invalid","excluded by validation-before-allocation source and immediate error"},
        {"production_fixednull_empty_modules",0},{"original_3arg_empty",true}}.dump(2);
}
}
void RunP65MappingChecks(const std::string& helper,const std::string& evidence,unsigned group) {
    if(group==1){MappingInvalid(helper,evidence);MappingOne(helper,evidence,0,0,0);}
    else if(group==2){MappingOne(helper,evidence,1,0,0);MappingOne(helper,evidence,0,1,0);}
    else if(group==3){MappingOne(helper,evidence,0,0,1);MappingOne(helper,evidence,0,0,2);}
    else MappingRequire(false,"D17 exact mapping group");
}
}
