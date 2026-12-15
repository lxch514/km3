#include "lift_pipeline_test_protocol.hpp"
#include "binding.hpp"
#include "km3/clock.hpp"
#include "km3/lift/runtime.hpp"
#include "km3/middleware/runtime_pipeline.hpp"
#include "km3/middleware/ipc.hpp"
#include "test_harness.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iomanip>
#include <new>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <thread>
#include <fcntl.h>
using namespace km3;
using namespace km3::lift;
using namespace km3::middleware;
namespace pt = km3::lift::pipeline_test;
thread_local bool binding_guard = false;
std::atomic<std::uint64_t> forbidden_calls{0}, guarded_calls{0};
static void Observe() noexcept { if (binding_guard) forbidden_calls.fetch_add(1); }
void* operator new(std::size_t n) { Observe(); if (void* p = std::malloc(n ? n : 1)) return p; throw std::bad_alloc(); }
void* operator new[](std::size_t n) { return ::operator new(n); }
void* operator new(std::size_t n, const std::nothrow_t&) noexcept { Observe(); return std::malloc(n ? n : 1); }
void* operator new[](std::size_t n, const std::nothrow_t& t) noexcept { return ::operator new(n, t); }
void* operator new(std::size_t n, std::align_val_t a) {
    Observe(); void* p = nullptr;
    if (::posix_memalign(&p, static_cast<std::size_t>(a), n ? n : 1) == 0) return p;
    throw std::bad_alloc();
}
void* operator new[](std::size_t n, std::align_val_t a) { return ::operator new(n, a); }
void* operator new(std::size_t n, std::align_val_t a, const std::nothrow_t&) noexcept {
    Observe(); void* p = nullptr;
    return ::posix_memalign(&p, static_cast<std::size_t>(a), n ? n : 1) == 0 ? p : nullptr;
}
void* operator new[](std::size_t n, std::align_val_t a, const std::nothrow_t& t) noexcept { return ::operator new(n, a, t); }
void operator delete(void* p) noexcept { Observe(); std::free(p); }
void operator delete[](void* p) noexcept { ::operator delete(p); }
void operator delete(void* p, std::size_t) noexcept { ::operator delete(p); }
void operator delete[](void* p, std::size_t) noexcept { ::operator delete(p); }
void operator delete(void* p, const std::nothrow_t&) noexcept { ::operator delete(p); }
void operator delete[](void* p, const std::nothrow_t&) noexcept { ::operator delete(p); }
void operator delete(void* p, std::align_val_t) noexcept { ::operator delete(p); }
void operator delete[](void* p, std::align_val_t) noexcept { ::operator delete(p); }
void operator delete(void* p, std::size_t, std::align_val_t) noexcept { ::operator delete(p); }
void operator delete[](void* p, std::size_t, std::align_val_t) noexcept { ::operator delete(p); }
void operator delete(void* p, std::align_val_t, const std::nothrow_t&) noexcept { ::operator delete(p); }
void operator delete[](void* p, std::align_val_t, const std::nothrow_t&) noexcept { ::operator delete(p); }
extern "C" {
int __real_poll(pollfd*, nfds_t, int);
int __wrap_poll(pollfd* p, nfds_t n, int t) { Observe(); return __real_poll(p, n, t); }
ssize_t __real_send(int, const void*, size_t, int);
ssize_t __wrap_send(int f, const void* p, size_t n, int flags) { Observe(); return __real_send(f, p, n, flags); }
ssize_t __real_recv(int, void*, size_t, int);
ssize_t __wrap_recv(int f, void* p, size_t n, int flags) { Observe(); return __real_recv(f, p, n, flags); }
int __real_pthread_mutex_lock(pthread_mutex_t*);
int __wrap_pthread_mutex_lock(pthread_mutex_t* p) { Observe(); return __real_pthread_mutex_lock(p); }
int __real_nanosleep(const timespec*, timespec*);
int __wrap_nanosleep(const timespec* a, timespec* b) { Observe(); return __real_nanosleep(a, b); }
pid_t __real_waitpid(pid_t, int*, int);
pid_t __wrap_waitpid(pid_t p, int* s, int o) { Observe(); return __real_waitpid(p, s, o); }
ssize_t __real_readlink(const char*, char*, size_t);
ssize_t __wrap_readlink(const char* p, char* b, size_t n) { Observe(); return __real_readlink(p, b, n); }
int __real_open(const char*, int, ...);
int __wrap_open(const char* p, int flags, ...) {
    Observe(); mode_t mode = 0;
    if (flags & O_CREAT) { va_list args; va_start(args, flags); mode = va_arg(args, mode_t); va_end(args); }
    return __real_open(p, flags, mode);
}
}
namespace {
std::string helper, evidence_root;
unsigned serial = 0;
struct Guard {
    Guard() { ++guarded_calls; binding_guard = true; }
    ~Guard() { binding_guard = false; }
};
unsigned Fds() {
    unsigned count = 0;
    for (const auto& entry : std::filesystem::directory_iterator("/proc/self/fd")) { (void)entry; ++count; }
    return count;
}
struct Context {
    std::string directory, output;
    pt::Shared* shared = nullptr;
    std::ofstream events;
    std::vector<pt::Event> history;
    std::vector<std::string> life;
    std::vector<driver::ResultEvent> result_events;
    std::vector<CommandDetail> result_details;
    std::array<unsigned, 6> reads{}, submits{};
    std::array<driver::DriverSnapshot, 6> samples{};
    std::array<MailboxBinding*, 6> mailboxes{};
    std::vector<std::weak_ptr<Binding>> actual_bindings;
    std::array<ICanDevice*, 2> endpoints{};
    std::array<IDelegatedLiftEndpoint*, 2> delegated{};
    unsigned filters = 0, receives = 0, live_endpoints = 0, live_proxies = 0;
    unsigned factory_creates = 0, fail_create = 0, throw_create = 0;
    bool order_ok = true, finalized = false, finished_checks = false;
    std::atomic<unsigned> publication{0};
    explicit Context(const std::string& name) {
        char path[] = "/tmp/km3-p3f-lift-XXXXXX";
        const auto* p = ::mkdtemp(path);
        if (!p) throw std::runtime_error("mkdtemp");
        directory = p;
        output = evidence_root + "/" + name + "-" + std::to_string(++serial);
        std::filesystem::create_directories(output);
        events.open(output + "/events.tsv");
        const int fd = ::open((directory + "/shared").c_str(), O_CREAT | O_EXCL | O_RDWR | O_CLOEXEC, 0600);
        if (fd < 0 || ::ftruncate(fd, static_cast<off_t>(sizeof(pt::Shared)))) throw std::runtime_error("shared file");
        void* memory = ::mmap(nullptr, sizeof(pt::Shared), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        ::close(fd);
        if (memory == MAP_FAILED) throw std::runtime_error("mmap");
        shared = new (memory) pt::Shared{};  // Sole construction, before helper spawn.
        std::printf("fixture %s shared_bytes=%zu lock_free=%d\n", output.c_str(), sizeof(pt::Shared),
                    __atomic_is_lock_free(8, &shared->head));
        if (!__atomic_is_lock_free(8, &shared->head)) throw std::runtime_error("non-lock-free");
    }
    void Drain() {
        auto tail = pt::Load(shared->tail);
        const auto head = pt::Load(shared->head);
        while (tail < head) {
            const auto event = shared->events[tail % pt::kCapacity];
            history.push_back(event);
            const auto& p = event.packet;
            events << unsigned(event.kind) << '\t' << event.at << '\t' << event.tid << '\t' << event.physical
                   << '\t' << unsigned(p.op) << '\t' << p.slot << '\t' << p.request_seq << '\t' << p.deadline_us
                   << '\t' << p.completed_us << '\t' << event.result << '\t' << event.saved_errno << '\t' << p.error
                   << '\t' << p.generation.module << '\t' << p.generation.helper << '\t';
            for (auto byte : p.generation.boot) events << std::hex << std::setw(2) << std::setfill('0') << unsigned(byte);
            events << std::dec << '\t' << p.frame.id << '\t' << p.frame.fd << '\t' << unsigned(p.frame.dlc) << '\t';
            for (unsigned i = 0; i < p.frame.dlc && i < 64; ++i)
                events << std::hex << std::setw(2) << std::setfill('0') << unsigned(p.frame.data[i]);
            events << std::dec << '\t' << event.nominal_bitrate << '\t' << event.data_bitrate
                   << '\t' << event.nominal_timing << '\t' << event.data_timing
                   << '\t' << event.fd_enable << '\t' << event.iso_enable << '\n';
            ++tail;
        }
        pt::Store(shared->tail, tail);
    }
    void Pulse() { pt::Store(shared->rx_gate, 1); pt::Add(shared->pulse); }
    void Finish() {
        if (finished_checks) return;
        finished_checks = true;
        Drain();
        KM3_CHECK_EQ(pt::Load(shared->overflow), std::uint64_t{0});
        KM3_CHECK_EQ(pt::Load(shared->invalid), std::uint64_t{0});
        KM3_CHECK(order_ok && finalized);
        KM3_CHECK_EQ(live_endpoints, 0U); KM3_CHECK_EQ(live_proxies, 0U);
        for (const auto& binding : actual_bindings) KM3_CHECK(binding.expired());
        const auto pid = static_cast<pid_t>(pt::Load(shared->helper_pid));
        if (pid > 0) {
            errno = 0; KM3_CHECK(::kill(pid, 0) == -1 && errno == ESRCH);
            int status = 0; errno = 0; KM3_CHECK(::waitpid(pid, &status, WNOHANG) == -1 && errno == ECHILD);
        }
        for (const auto& event : history)
            if (event.kind == pt::Kind::Tx && event.packet.frame.fd) {
                for (unsigned joint = 1; joint <= 6; ++joint) {
                    const auto offset = 2 + 10 * (joint - 1);
                    const auto& data = event.packet.frame.data;
                    const bool special = std::all_of(data.begin() + offset, data.begin() + offset + 9,
                                                     [](auto byte) { return byte == 0xff; });
                    KM3_CHECK(!(special && (data[offset + 9] == 0xfd || data[offset + 9] == 0xef)));
                }
            }
        std::ofstream out(output + "/lifetime.txt");
        for (const auto& event : life) out << event << '\n';
        out << "pid=" << pid << " finalized=" << finalized << " endpoints=" << live_endpoints
            << " proxies=" << live_proxies << " filters=" << filters << " receives=" << receives
            << " events=" << history.size() << " overflow=" << pt::Load(shared->overflow)
            << " finished=" << pt::Load(shared->finished) << '\n';
        for (unsigned i = 1; i <= 5; ++i)
            out << "binding=" << i << " reads=" << reads[i] << " seq=" << samples[i].sample_seq
                << " sample=" << samples[i].sample_mono_us << " received=" << samples[i].received_mono_us << '\n';
    }
    ~Context() {
        publication.store(2);
        if (shared) { if (finalized && !finished_checks) Finish(); Drain(); ::munmap(shared, sizeof(pt::Shared)); }
        std::filesystem::remove_all(directory);
    }
};
class ObservedBinding final : public Binding {
    std::shared_ptr<Binding> actual_;
    Context& context_;
public:
    ObservedBinding(std::shared_ptr<Binding> binding, Context& context) : actual_(std::move(binding)), context_(context) {
        ++context_.live_proxies;
        context_.mailboxes[actual_->Instance()] = dynamic_cast<MailboxBinding*>(actual_.get());
        context_.actual_bindings.push_back(actual_);
    }
    ~ObservedBinding() override { --context_.live_proxies; context_.life.push_back("binding-proxy-destroy"); }
    driver::InstanceId Instance() const noexcept override { return actual_->Instance(); }
    IpcGeneration Generation() const noexcept override { return actual_->Generation(); }
    bool Ready() const noexcept override { return actual_->Ready(); }
    Result<driver::CommandTicket> Submit(const driver::DriverCommand& c) override {
        ++context_.submits[c.instance_id]; Guard guard; return actual_->Submit(c);
    }
    Result<driver::CommandTicket> RequestStop(const driver::StopRequest& r) override { Guard guard; return actual_->RequestStop(r); }
    Status ReadSnapshot(driver::InstanceId id, driver::DriverSnapshot& out) const override {
        Status status;
        { Guard guard; status = actual_->ReadSnapshot(id, out); }
        ++context_.reads[id]; context_.samples[id] = out; return status;
    }
    Result<driver::ResultEvent> PollResult() override {
        auto event = [&] { Guard guard; return actual_->PollResult(); }();
        if (event) {
            CommandDetail detail{}; (void)actual_->ReadCommandDetail(event.value().ticket, detail);
            context_.result_events.push_back(event.value()); context_.result_details.push_back(detail);
            std::ofstream(context_.output + "/binding-results.tsv", std::ios::app)
                << event.value().instance_id << '\t' << event.value().ticket << '\t'
                << unsigned(event.value().phase) << '\t' << unsigned(event.value().completion_basis)
                << '\t' << event.value().event_mono_us << '\t' << detail.message << '\n';
        }
        return event;
    }
    bool ReadCommandDetail(driver::CommandTicket ticket, CommandDetail& out) const noexcept override {
        return actual_->ReadCommandDetail(ticket, out);
    }
};
class ObservedEndpoint final : public ICanDevice, public IDelegatedLiftEndpoint {
    std::unique_ptr<ICanDevice> actual_;
    IDelegatedLiftEndpoint& extension_;
    Context& context_;
    mutable std::array<std::shared_ptr<Binding>, 6> borrowed_{};
public:
    ObservedEndpoint(std::unique_ptr<ICanDevice> endpoint, Context& context, unsigned channel)
        : actual_(std::move(endpoint)), extension_(*dynamic_cast<IDelegatedLiftEndpoint*>(actual_.get())), context_(context) {
        ++context_.live_endpoints; context_.endpoints[channel] = this; context_.delegated[channel] = this;
    }
    ~ObservedEndpoint() override { context_.life.push_back("endpoint-destroy"); --context_.live_endpoints; }
    const std::string& LogicalName() const noexcept override { return actual_->LogicalName(); }
    CanBackend Backend() const noexcept override { return actual_->Backend(); }
    CanCapabilities Capabilities() const override { return actual_->Capabilities(); }
    Status Open() noexcept override { return actual_->Open(); }
    Status Close() noexcept override { context_.life.push_back("endpoint-close"); return actual_->Close(); }
    bool IsOpen() const noexcept override { return actual_->IsOpen(); }
    DeviceStatus StatusOf() const override { return actual_->StatusOf(); }
    Status Send(const CanFrame& frame) noexcept override { return actual_->Send(frame); }
    Result<CanFrame> Receive(int timeout) override { ++context_.receives; return actual_->Receive(timeout); }
    Status SetFilters(const std::vector<CanFilter>& filters) override { ++context_.filters; return actual_->SetFilters(filters); }
    CanBusStats Stats() const override { return actual_->Stats(); }
    Status RecoverFromBusOff() override { return actual_->RecoverFromBusOff(); }
    ReceiveOwnership Ownership() const noexcept override { return extension_.Ownership(); }
    EndpointReadiness Readiness() const noexcept override { return extension_.Readiness(); }
    Result<std::shared_ptr<Binding>> BorrowBinding(driver::InstanceId id) const noexcept override {
        auto actual = extension_.BorrowBinding(id);
        if (!actual || id > 5) return actual;
        if (!borrowed_[id]) borrowed_[id] = std::make_shared<ObservedBinding>(std::move(actual.value()), context_);
        return Result<std::shared_ptr<Binding>>::Ok(borrowed_[id]);
    }
};
class CountingProductionFactory final : public driver::HostTransportFactory {
    std::unique_ptr<ProductionLiftRuntime> actual_;
    Context& context_;
public:
    CountingProductionFactory(std::unique_ptr<ProductionLiftRuntime> runtime, Context& context)
        : actual_(std::move(runtime)), context_(context) {}
    ~CountingProductionFactory() override {
        context_.publication.store(2); // Also releases early REQUIRE/constructor-failure paths.
        context_.life.push_back("factory-finalize-begin");
        context_.order_ok = context_.order_ok && !context_.live_endpoints && !context_.live_proxies;
        actual_->ShutdownOnManagement(); context_.life.push_back("management-shutdown-return");
        actual_.reset(); context_.life.push_back("runtime-reset"); context_.finalized = true;
    }
    Result<std::unique_ptr<ICanDevice>> CreateCan(const BusEndpoint& endpoint) override {
        const auto call = ++context_.factory_creates;
        if (call == context_.throw_create) throw std::runtime_error("TEST constructor exception");
        if (call == context_.fail_create) return Result<std::unique_ptr<ICanDevice>>::Err(ErrorCode::EDeviceOffline);
        auto created = actual_->CreateCan(endpoint);
        if (!created) return created;
        return Result<std::unique_ptr<ICanDevice>>::Ok(std::make_unique<ObservedEndpoint>(std::move(created.value()), context_, endpoint.lys.channel));
    }
    Result<std::unique_ptr<IRs485Device>> CreateSerial(const BusEndpoint& endpoint) override { return actual_->CreateSerial(endpoint); }
};
DeviceConfig Configuration(Context& context, bool action = false, std::uint32_t status_ms = 1000) {
    auto loaded = LoadConfigFile(std::string(KM3_REPO_ROOT) + "/device/config/examples/lift-runtime.json");
    if (!loaded) throw std::runtime_error("example configuration");
    auto cfg = loaded.value();
    cfg.storage.data_root = context.directory; cfg.device_id = "fixture-lift-device";
    cfg.estop_latch_file = context.directory + "/latch.json";
    std::ofstream(cfg.estop_latch_file) << R"({"version":1,"state":"cleared","updated_us":1,"reasons":[]})";
    ::chmod(cfg.estop_latch_file.c_str(), 0600);
    cfg.ipc.command_endpoint = "ipc://" + context.directory + "/command";
    cfg.ipc.state_endpoint = "ipc://" + context.directory + "/state";
    cfg.status_interval_ms = status_ms;
    cfg.driver_queue_capacity = 64; cfg.driver_max_pending = 128;
    for (auto& bus : cfg.usb_can) { bus.lys.serial = "TEST-ONLY-ID"; bus.lys.ownership_directory = context.directory; }
    cfg.usb_can[0].lys.powered_joint_ids = {1, 2, 3, 4};
    const auto b = cfg.instances.back();
    for (unsigned joint = 2; joint <= 4; ++joint) {
        auto instance = b; instance.instance_id = static_cast<driver::InstanceId>(joint + 1);
        instance.runtime_id = "lift.b" + std::to_string(joint); instance.inventory_id = instance.runtime_id;
        instance.address = joint; cfg.instances.push_back(instance);
    }
    for (auto& instance : cfg.instances) {
        instance.stop_policy_approved = action;
        instance.lift_options.runtime.enable_policy = action ? LiftEnablePolicy::OnPosition : LiftEnablePolicy::Disabled;
    }
    return cfg;
}
driver::BootId Boot(unsigned generation = 1) {
    driver::BootId boot{}; boot.bytes[0] = 11; boot.bytes[15] = static_cast<std::uint8_t>(generation); return boot;
}
std::unique_ptr<CountingProductionFactory> Factory(Context& context, const DeviceConfig& cfg,
    const char* scenario = "normal", bool barrier = false, unsigned generation = 1) {
    IpcTestLaunch launch{helper, scenario, context.directory + "/shared", nullptr, barrier ? &context.publication : nullptr};
    auto runtime = ProductionLiftRuntime::CreateForTesting(cfg, Boot(generation), launch);
    if (!runtime) throw std::runtime_error(std::string("CreateForTesting: ") + ToString(runtime.code()));
    return std::make_unique<CountingProductionFactory>(std::move(runtime.value()), context);
}
struct Fixture {
    Context context;
    DeviceConfig cfg;
    RtBridge bridge{control::SafetyThresholds{}};
    std::unique_ptr<RuntimePipeline> pipeline;
    std::unique_ptr<IpcClient> client;
    std::vector<ipc::Reply> replies;
    std::uint64_t constructed = 0, construction_us = 0;
    unsigned request_seq = 0;
    Fixture(const std::string& name, bool action = false, const char* scenario = "normal", bool barrier = false,
            std::uint32_t status_ms = 1000, unsigned generation = 1) : context(name), cfg(Configuration(context, action, status_ms)) {
        auto factory = Factory(context, cfg, scenario, barrier, generation);
        const auto start = MonotonicUs();
        try { pipeline = std::make_unique<RuntimePipeline>(cfg, bridge, Boot(generation), 1024, driver::DriverModelRegistry{}, RuntimePipelineHooks{}, std::move(factory)); }
        catch (...) { context.publication.store(2); throw; }
        constructed = MonotonicUs(); construction_us = constructed - start;
        context.life.push_back("constructor-return at=" + std::to_string(constructed) +
            " sdk-open-entered=" + std::to_string(pt::Load(context.shared->sdk_open_entered)) +
            " sdk-open-returned=" + std::to_string(pt::Load(context.shared->sdk_open_returned)) +
            " publication=" + std::to_string(context.publication.load()) +
            " management-cleanup=" + std::to_string(context.delegated[0]->Readiness().cleanup_complete));
        client = std::make_unique<IpcClient>(cfg.ipc.command_endpoint, cfg.ipc.state_endpoint);
    }
    void Drive(unsigned count = 1, bool pulse = true) {
        for (unsigned i = 0; i < count; ++i) {
            if (pulse) context.Pulse();
            const auto now = MonotonicUs(); bridge.Step(now); pipeline->Tick(now);
            ipc::Reply reply; while (client->Poll(reply)) {
                std::ofstream(context.output + "/replies.txt", std::ios::app)
                    << "at=" << MonotonicUs() << "\n" << reply.DebugString();
                replies.push_back(reply);
            }
            context.Drain(); std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
    bool Until(const std::function<bool()>& done, std::uint64_t duration = 2000000, bool pulse = true) {
        const auto deadline = MonotonicUs() + duration;
        while (!done() && MonotonicUs() < deadline) Drive(1, pulse);
        return done();
    }
    bool Ready(unsigned id) const { return context.samples[id].validity == driver::Validity::Valid && context.samples[id].sample_seq > 0; }
    bool AllReady() const { for (unsigned id = 1; id <= 5; ++id) if (!Ready(id)) return false; return true; }
    bool Send(const ipc::Request& request, bool pulse = true) {
        bool sent = false;
        return Until([&] { if (!sent) sent = client->Send(request).ok(); return sent; }, 2000000, pulse);
    }
    ipc::Request Stop() {
        auto request = Position(1);
        auto* message = request.mutable_message();
        auto command = message->command(); command.set_type(protocol::CMD_ESTOP);
        command.set_priority(1); command.clear_params();
        message->clear_command(); message->set_type(protocol::ESTOP);
        *message->mutable_estop()->mutable_command() = command;
        return request;
    }
    ipc::State Query(bool pulse = true) {
        ipc::Request request; request.set_request_id("query-" + std::to_string(++request_seq)); request.set_query_state(true);
        if (!Send(request, pulse)) return {};
        ipc::State state;
        (void)Until([&] { for (const auto& reply : replies) if (reply.request_id() == request.request_id()) { state = reply.state(); return true; } return false; }, 2000000, pulse);
        return state;
    }
    ipc::Request Position(unsigned id, const char* goal = "1") {
        ipc::Request request; request.set_request_id("position-" + std::to_string(++request_seq)); request.set_channel(ipc::RELAY);
        request.set_deadline_mono_us(MonotonicUs() + 3000000);
        auto* message = request.mutable_message(); message->set_type(protocol::COMMAND);
        auto* command = message->mutable_command(); command->set_device_id(cfg.device_id);
        command->set_command_id(request.request_id()); command->set_type(protocol::CMD_SET_LIFT); command->set_priority(2); command->set_timeout_ms(3000);
        (*command->mutable_params())["target_id"] = cfg.instances[id - 1].runtime_id;
        (*command->mutable_params())["position"] = goal; (*command->mutable_params())["unit"] = id == 1 ? "mm" : "deg";
        return request;
    }
    bool Result(const ipc::Request& request, bool* ack = nullptr) const {
        bool success = false;
        for (const auto& reply : replies) if (reply.request_id() == request.request_id()) {
            if (ack && reply.message().has_command_ack()) *ack = reply.message().command_ack().accepted();
            if (reply.message().has_command_result()) success = reply.message().command_result().success();
        }
        return success;
    }
    void Close() {
        context.publication.store(2);
        if (pipeline) { (void)pipeline->Shutdown(MonotonicUs()); client.reset(); pipeline.reset(); }
        context.Finish();
    }
    ~Fixture() { context.publication.store(2); client.reset(); pipeline.reset(); }
};
bool Available(const ipc::State& state, const std::string& id) {
    for (const auto& target : state.message().status().capabilities().targets()) if (target.target_id() == id) return target.available();
    return false;
}
void CheckRoutes(Context& context) {
    context.Drain();
    std::array<unsigned, 2> tx{}, rx{}, init{}, start{};
    std::array<std::uint64_t, 2> last{};
    unsigned opens = 0;
    for (const auto& event : context.history) {
        if (event.kind == pt::Kind::Request) {
            KM3_CHECK(event.packet.slot < 2);
            const auto slot = std::min(event.packet.slot, 1u);
            KM3_CHECK(event.packet.request_seq > last[slot]); last[slot] = event.packet.request_seq;
            KM3_CHECK(event.packet.generation.boot[0] == 11 && event.packet.generation.boot[15] == 1);
        }
        if (event.kind == pt::Kind::Open) ++opens;
        if (event.physical > 1) continue;
        if (event.kind == pt::Kind::Init) {
            ++init[event.physical];
            KM3_CHECK_EQ(event.nominal_bitrate, 1000000U); KM3_CHECK_EQ(event.data_bitrate, 5000000U);
            KM3_CHECK_EQ(event.nominal_timing, 0x01400106U); KM3_CHECK_EQ(event.data_timing, 0x00800001U);
            KM3_CHECK_EQ(event.fd_enable, event.physical == 0 ? 1U : 0U); KM3_CHECK_EQ(event.iso_enable, 1U);
        }
        if (event.kind == pt::Kind::Start) ++start[event.physical];
        if (event.kind == pt::Kind::Tx || event.kind == pt::Kind::Rx) {
            KM3_CHECK_EQ(event.packet.slot, event.physical == 1 ? 0U : 1U);
            KM3_CHECK_EQ(event.packet.frame.fd, event.physical == 0);
            KM3_CHECK(event.packet.request_seq > 0);
            (event.kind == pt::Kind::Tx ? tx : rx)[event.physical]++;
        }
    }
    KM3_CHECK_EQ(opens, 1U);
    for (unsigned channel = 0; channel < 2; ++channel) { KM3_CHECK_EQ(init[channel], 1U); KM3_CHECK_EQ(start[channel], 1U); KM3_CHECK(rx[channel] > 0); }
    KM3_CHECK(tx[1] > 0);  // Passive B observation has no TX; action case checks actual B TX separately.
    KM3_CHECK_EQ(context.filters, 0U); KM3_CHECK_EQ(context.receives, 0U);
}
}  // namespace

KM3_TEST(allocation_probe_overload_family) {
    using New = void* (*)(std::size_t);
    using NewN = void* (*)(std::size_t, const std::nothrow_t&) noexcept;
    using NewA = void* (*)(std::size_t, std::align_val_t);
    using NewAN = void* (*)(std::size_t, std::align_val_t, const std::nothrow_t&) noexcept;
    using Del = void (*)(void*) noexcept;
    using DelS = void (*)(void*, std::size_t) noexcept;
    using DelN = void (*)(void*, const std::nothrow_t&) noexcept;
    using DelA = void (*)(void*, std::align_val_t) noexcept;
    using DelSA = void (*)(void*, std::size_t, std::align_val_t) noexcept;
    using DelAN = void (*)(void*, std::align_val_t, const std::nothrow_t&) noexcept;
    New ns = &::operator new, na = &::operator new[];
    NewN nns = &::operator new, nna = &::operator new[];
    NewA nas = &::operator new, naa = &::operator new[];
    NewAN nans = &::operator new, nana = &::operator new[];
    Del ds = &::operator delete, da = &::operator delete[];
    DelS dss = &::operator delete, dsa = &::operator delete[];
    DelN dns = &::operator delete, dna = &::operator delete[];
    DelA das = &::operator delete, daa = &::operator delete[];
    DelSA dsas = &::operator delete, dsaa = &::operator delete[];
    DelAN dans = &::operator delete, dana = &::operator delete[];
    constexpr auto align = std::align_val_t{64};
    void* p[8]{}; bool valid = true;
    const auto before = forbidden_calls.load();
    {
        Guard guard;
        p[0]=ns(0); p[1]=na(1); p[2]=nns(0, std::nothrow); p[3]=nna(1, std::nothrow);
        p[4]=nas(0, align); p[5]=naa(1, align);
        p[6]=nans(0, align, std::nothrow); p[7]=nana(1, align, std::nothrow);
        for (auto q : p) valid = valid && q != nullptr;
        for (unsigned i=4; i<8; ++i) valid = valid && (reinterpret_cast<std::uintptr_t>(p[i]) % 64 == 0);
        ds(p[0]); da(p[1]); dns(p[2], std::nothrow); dna(p[3], std::nothrow);
        dsas(p[4], 1, align); dsaa(p[5], 1, align);
        dans(p[6], align, std::nothrow); dana(p[7], align, std::nothrow);
        ds(nullptr); da(nullptr); dss(nullptr, 0); dsa(nullptr, 0);
        dns(nullptr, std::nothrow); dna(nullptr, std::nothrow);
        das(nullptr, align); daa(nullptr, align); dsas(nullptr, 0, align); dsaa(nullptr, 0, align);
        dans(nullptr, align, std::nothrow); dana(nullptr, align, std::nothrow);
    }
    const auto after = forbidden_calls.fetch_sub(28);
    KM3_CHECK(valid);
    KM3_CHECK_EQ(after - before, std::uint64_t{28});
}
KM3_TEST(production_wiring_observation_and_open_stats) {
    {
        Fixture f("B01-pipeline", false, "normal", true);
        KM3_REQUIRE(f.Until([&] { return f.context.publication.load() == 1; }, 2000000, false));
        for (unsigned id = 1; id <= 5; ++id) { KM3_CHECK(!f.Ready(id)); KM3_CHECK_EQ(f.context.samples[id].sample_seq, std::uint64_t{0}); }
        const auto initial = f.Query(); KM3_CHECK(!Available(initial, "lift.a1")); KM3_CHECK(!Available(initial, "lift.b1"));
        f.context.publication.store(2);
        KM3_REQUIRE(f.Until([&] { return f.AllReady(); }));
        auto state = f.Query(); for (const auto& instance : f.cfg.instances) KM3_CHECK(Available(state, instance.runtime_id));
        CheckRoutes(f.context); f.Close();
    }
    // Pipeline has no public endpoint-open stat. This separate real Host subcase observes it directly.
    Context context("B01-host-stats"); auto cfg = Configuration(context);
    auto factory = Factory(context, cfg, "normal", true); driver::DriverHost host;
    KM3_REQUIRE(host.Start(cfg, driver::BuiltinDriverRegistry(), Boot(), factory.get()));
    const auto deadline = MonotonicUs() + 2000000;
    while (context.publication.load() != 1 && MonotonicUs() < deadline) { context.Drain(); std::this_thread::yield(); }
    KM3_CHECK_EQ(host.Stats().endpoint_open_count, std::uint64_t{0}); context.publication.store(2);
    const auto end = MonotonicUs() + 2000000;
    while (host.Stats().endpoint_open_count != 2 && MonotonicUs() < end) { host.Tick(MonotonicUs()); context.Drain(); std::this_thread::yield(); }
    for (unsigned n = 0; n < 100; ++n) { host.Tick(MonotonicUs()); KM3_CHECK_EQ(host.Stats().endpoint_open_count, std::uint64_t{2}); context.Drain(); }
    (void)host.Close(); KM3_CHECK_EQ(host.Stats().endpoint_open_count, std::uint64_t{2}); factory.reset(); context.Finish();
}
KM3_TEST(no_initial_b_rx_keeps_missing) {
    Fixture f("B02-no-initial");
    KM3_REQUIRE(f.Until([&] { return f.Ready(1); }, 2000000, false));
    f.Drive(120, false);
    const auto state = f.Query(false);
    KM3_CHECK(Available(state, "lift.a1")); KM3_CHECK(!Available(state, "lift.b1"));
    // Assert the preceding no-pulse observation directly, rather than manufacturing a Missing snapshot.
    for (unsigned id = 2; id <= 5; ++id) {
        KM3_CHECK_EQ(f.context.samples[id].sample_seq, std::uint64_t{0});
        KM3_CHECK(f.context.samples[id].validity == driver::Validity::Missing);
    }
    for (const auto& event : f.context.history) KM3_CHECK(event.kind != pt::Kind::Tx || !event.packet.frame.fd);
    f.Close();
}
KM3_TEST(tick_drain_snapshot_and_per_binding_health) {
    Fixture f("B03-snapshot", false, "normal", false, 10000);
    // Prime through the public State path, then measure a window with no Query.
    // This lets the Tick-read mutation reach the exact per-Tick assertions.
    KM3_REQUIRE(f.Until([&] { (void)f.Query(); return f.AllReady(); }));
    const auto before = f.context.reads; const auto bridge_before = f.bridge.SnapshotCount();
    f.Drive(20);
    for (unsigned id = 1; id <= 5; ++id) KM3_CHECK_EQ(f.context.reads[id] - before[id], 20U);
    KM3_CHECK(f.bridge.SnapshotCount() > bridge_before);
    const auto drops = f.context.mailboxes[1]->SnapshotDrops();
    const auto paused = MonotonicUs() + 80000;
    while (MonotonicUs() < paused) { f.context.Pulse(); f.context.Drain(); std::this_thread::sleep_for(std::chrono::milliseconds(2)); }
    KM3_CHECK(f.context.mailboxes[1]->SnapshotDrops() > drops);
    const auto reads = f.context.reads[1]; f.Drive(1); KM3_CHECK_EQ(f.context.reads[1], reads + 1);
    f.Drive(20);
    pt::Store(f.context.shared->fault_b, 1);
    KM3_REQUIRE(f.Until([&] { return !f.Ready(2); }));
    const auto state = f.Query(); KM3_CHECK(Available(state, "lift.a1")); KM3_CHECK(!Available(state, "lift.b1"));
    pt::Store(f.context.shared->silence_b, 1); f.Drive(15, false);
    const auto old = f.context.samples[2]; f.Drive(120, false);
    KM3_CHECK(!f.Ready(2)); KM3_CHECK_EQ(f.context.samples[2].sample_mono_us, old.sample_mono_us);
    KM3_CHECK_EQ(f.context.samples[2].received_mono_us, old.received_mono_us);
    f.Close();
}
KM3_TEST(helper_death_and_stop_are_not_stopped) {
    Fixture f("B04-helper-death", true);
    KM3_REQUIRE(f.Until([&] { return f.AllReady(); }));
    const auto pid = static_cast<pid_t>(pt::Load(f.context.shared->helper_pid)); KM3_REQUIRE(pid > 0);
    KM3_REQUIRE(::kill(pid, SIGKILL) == 0);
    KM3_REQUIRE(f.Until([&] { const auto s = f.Query(); return !Available(s, "lift.a1") && !Available(s, "lift.b1"); }));
    const auto stop = f.Stop(); KM3_REQUIRE(f.Send(stop, false));
    KM3_REQUIRE(f.Until([&] { return f.Query(false).stop_unknown_count() > 0; }, 600000, false));
    const auto state = f.Query();
    KM3_CHECK(state.message().status().estop_clear_blockers_size() >= 5);
    KM3_CHECK(state.stop_unknown_count() > 0);
    for (const auto& outcome : state.stop_outcomes()) KM3_CHECK(outcome.execution_state() != "confirmed");
    f.Close();
}
struct TargetTrace {
    std::uint64_t target_at = 0, first_match = 0, last_match = 0;
    std::vector<std::pair<bool, bool>> observations;
};
TargetTrace ObserveTarget(const std::vector<pt::Event>& history, unsigned joint) {
    TargetTrace trace;
    const auto offset = 2 + 10 * (joint - 1);
    std::array<std::uint8_t, 2> target{};
    for (const auto& event : history) {
        const auto& frame = event.packet.frame;
        if (event.kind == pt::Kind::Tx && frame.fd && frame.dlc == 64 &&
            !(frame.data[offset] == 0xff && frame.data[offset + 1] == 0xff) &&
            !(frame.data[offset] == 0 && frame.data[offset + 1] == 0x80) && !trace.target_at) {
            trace.target_at = event.at; target = {frame.data[offset], frame.data[offset + 1]};
        }
        if (event.kind != pt::Kind::Rx || !trace.target_at || event.at <= trace.target_at || !frame.fd ||
            frame.id != joint || !(frame.data[0] || frame.data[1]) ||
            frame.data[2] != target[0] || frame.data[3] != target[1]) continue;
        bool causal = false;
        for (const auto& sent : history) {
            if (sent.at >= event.at) break;
            const auto& tx = sent.packet.frame;
            if (sent.at >= trace.target_at && sent.kind == pt::Kind::Tx && tx.fd && tx.dlc == 64 &&
                tx.data[0] == frame.data[0] && tx.data[1] == frame.data[1] &&
                tx.data[offset] == target[0] && tx.data[offset + 1] == target[1]) causal = true;
        }
        trace.observations.emplace_back(causal, (frame.data[9] & 3) == 1);
        if (!trace.first_match) trace.first_match = event.at;
        trace.last_match = event.at;
    }
    return trace;
}
KM3_TEST(real_native_positions_on_relay_budget) {
    Fixture f("B05-native", true);
    KM3_REQUIRE(f.Until([&] { return f.AllReady(); }));
    std::array<ipc::Request, 5> requests;
    const auto started = MonotonicUs();
    for (unsigned id = 1; id <= 5; ++id) { requests[id - 1] = f.Position(id); KM3_REQUIRE(f.Send(requests[id - 1])); f.Drive(1); }
    const auto deadline = started + 2900000;
    const auto all_results = [&] { return std::all_of(requests.begin(), requests.end(), [&](const auto& request) { return f.Result(request); }); };
    while (!all_results() && MonotonicUs() < deadline) f.Drive(1);
    KM3_REQUIRE(all_results());
    const auto observed_span = [&] {
        for (unsigned joint = 1; joint <= 4; ++joint) {
            const auto trace = ObserveTarget(f.context.history, joint);
            if (!trace.first_match || trace.last_match < trace.first_match + 400000) return false;
        }
        return true;
    };
    while (!observed_span() && MonotonicUs() < deadline) f.Drive(1);
    KM3_CHECK(observed_span()); // Later HOLD samples may occur after native Confirmed.

    KM3_CHECK(MonotonicUs() - started >= 400000);
    for (unsigned id = 1; id <= 5; ++id) KM3_CHECK_EQ(f.context.submits[id], 1U);
    for (const auto& request : requests) {
        bool ack = false; KM3_CHECK(f.Result(request, &ack)); KM3_CHECK(ack);
        for (const auto& reply : f.replies) if (reply.request_id() == request.request_id() && reply.message().has_command_result()) {
            KM3_CHECK(!reply.message().command_result().message().empty());
            KM3_CHECK_EQ(reply.message().command_result().data().at("completion_basis"), std::string("feedback_reached"));
        }
    }
    f.context.Drain(); CheckRoutes(f.context);
    unsigned fc = 0, ordinary = 0, target_write = 0, matched = 0;
    for (const auto& event : f.context.history) {
        const auto& frame = event.packet.frame;
        if (event.kind == pt::Kind::Tx && frame.fd) {
            bool any_fc = false;
            for (unsigned j = 1; j <= 4; ++j) { const auto o = 2 + 10 * (j - 1); if (frame.data[o] == 0xff && frame.data[o + 9] == 0xfc) { ++fc; any_fc = true; } }
            if (!any_fc) ++ordinary;
        }
        if (event.kind == pt::Kind::Tx && !frame.fd && frame.data[1] == 0x7a && frame.data[2] == 0x60 && frame.data[0] == 0x23) ++target_write;
        if (event.kind == pt::Kind::Rx && frame.fd && (frame.data[0] || frame.data[1])) ++matched;
    }
    KM3_CHECK_EQ(fc, 4U); KM3_CHECK(ordinary >= 3); KM3_CHECK_EQ(target_write, 2U); // Enable anchors current position before the actual goal write.
    KM3_CHECK(matched >= 12);
    // Correlate actual ordinary target TX and its exact MID RX per member.
    // MID0 TEST pulses never contribute to this proof or to native completion.
    std::ofstream proof(f.context.output + "/native-target-proof.tsv");
    for (unsigned joint = 1; joint <= 4; ++joint) {
        const auto trace = ObserveTarget(f.context.history, joint);
        const auto target_at = trace.target_at, first_match = trace.first_match, last_match = trace.last_match;
        const auto matches = trace.observations.size();
        std::uint64_t confirmed_at = 0;
        for (const auto& observation : trace.observations) {
            KM3_CHECK(observation.first); KM3_CHECK(observation.second);
        }
        unsigned phases = 0;
        for (std::size_t n = 0; n < f.context.result_events.size(); ++n) {
            const auto& event = f.context.result_events[n];
            if (event.instance_id != joint + 1) continue;
            phases |= 1U << unsigned(event.phase);
            if (event.phase == driver::Phase::Confirmed) {
                confirmed_at = event.event_mono_us;
                KM3_CHECK(event.completion_basis == driver::CompletionBasis::FeedbackReached);
                KM3_CHECK(std::strstr(f.context.result_details[n].message, "stable400ms") != nullptr);
            }
        }
        KM3_CHECK((phases & 7) == 7); KM3_CHECK(target_at > 0); KM3_CHECK(matches >= 3);
        KM3_CHECK(first_match > target_at && last_match >= first_match + 400000);
        KM3_CHECK(confirmed_at >= first_match + 400000);
        proof << joint << '\t' << target_at << '\t' << first_match << '\t' << last_match
              << '\t' << matches << '\t' << confirmed_at << '\n';
    }
    const auto stop = f.Stop(); KM3_REQUIRE(f.Send(stop));
    KM3_REQUIRE(f.Until([&] { return f.Query().stop_unknown_count() > 0; }, 600000));
    const auto state = f.Query(); KM3_CHECK(state.message().status().estop_clear_blockers_size() >= 5);
    for (const auto& outcome : state.stop_outcomes()) KM3_CHECK(outcome.execution_state() != "confirmed");
    f.Close();
}
KM3_TEST(async_open_and_owning_lifetime_cleanup) {
    const auto before = Fds();
    {
        Fixture f("B06-open-hang", false, "open-hang");
        KM3_CHECK(f.construction_us < 1000000); // Returns before the original 2s Open timeout; no enlarged budget.
        KM3_REQUIRE(f.Until([&] { return pt::Load(f.context.shared->sdk_open_entered) != 0; }, 1000000, false));
        KM3_CHECK_EQ(pt::Load(f.context.shared->sdk_open_returned), std::uint64_t{0});
        KM3_CHECK(!f.context.delegated[0]->Readiness().cleanup_complete);
        f.context.life.push_back("open-pending-observed at=" + std::to_string(MonotonicUs()));
        KM3_REQUIRE(f.Until([&] { return f.context.delegated[0]->Readiness().cleanup_complete; }, 2500000, false));
        f.context.life.push_back("management-cleanup-observed at=" + std::to_string(MonotonicUs()));
        f.Close();
    }
    {
        Fixture f("B06-publication", false, "normal", true);
        KM3_CHECK(f.construction_us < 1000000);
        KM3_REQUIRE(f.Until([&] { return f.context.publication.load() == 1; }, 1000000, false));
        KM3_CHECK(!f.Ready(1)); KM3_CHECK(!Available(f.Query(false), "lift.a1"));
        f.context.life.push_back("publication-release at=" + std::to_string(MonotonicUs()));
        f.context.publication.store(2); KM3_REQUIRE(f.Until([&] { return f.AllReady(); })); f.Close();
    }
    IpcGeneration previous{};
    {
        Fixture f("B06-generation1"); KM3_REQUIRE(f.Until([&] { return f.AllReady(); }));
        previous = f.context.actual_bindings.front().lock()->Generation(); f.Close();
    }
    {
        Fixture f("B06-generation2", false, "normal", true, 1000, 2);
        const auto fresh = f.context.actual_bindings.front().lock()->Generation();
        KM3_CHECK(fresh.boot[15] == 2 && previous.boot[15] == 1);
        KM3_CHECK(fresh.module != previous.module && fresh.helper != previous.helper);
        KM3_CHECK(!f.Ready(2)); KM3_CHECK_EQ(f.context.samples[2].sample_seq, std::uint64_t{0});
        KM3_REQUIRE(f.Until([&] { return f.context.publication.load() == 1; }, 1000000, false));
        f.context.publication.store(2);
        KM3_REQUIRE(f.Until([&] { return f.Ready(1); }, 2000000, false));
        const auto state = f.Query(false);
        for (unsigned id = 2; id <= 5; ++id) {
            KM3_CHECK_EQ(f.context.samples[id].sample_seq, std::uint64_t{0});
            KM3_CHECK(!Available(state, f.cfg.instances[id - 1].runtime_id));
        }
        f.Close();
    }
    for (unsigned mode : {1U, 2U}) {
        Context context(mode == 1 ? "B06-start-failed" : "B06-ctor-exception"); auto cfg = Configuration(context);
        context.fail_create = mode == 1 ? 2 : 0; context.throw_create = mode == 2 ? 2 : 0;
        auto factory = Factory(context, cfg); RtBridge bridge(control::SafetyThresholds{}); bool caught = false;
        try { RuntimePipeline pipeline(cfg, bridge, Boot(), 1024, {}, {}, std::move(factory)); }
        catch (const RuntimePipelineStartError& e) { caught = mode == 1 && e.Stage() == RuntimePipelineStartStage::DriverHost && e.Code() == ErrorCode::EDeviceOffline; }
        catch (const std::runtime_error&) { caught = mode == 2; }
        KM3_CHECK(caught); factory.reset(); context.Finish();
    }
    {
        Fixture f("B06-implicit-destructor"); KM3_REQUIRE(f.Until([&] { return f.AllReady(); }));
        f.client.reset(); f.pipeline.reset(); f.context.Finish();
    }
    KM3_CHECK_EQ(Fds(), before);
}
KM3_TEST(fake_sdo_target_edges) {
    const auto before = Fds();
    const auto path = evidence_root + "/fake-sdo-self-test.raw";
    const int fd = ::open(path.c_str(), O_CREAT | O_TRUNC | O_WRONLY | O_CLOEXEC, 0600);
    KM3_REQUIRE(fd >= 0);
    const auto pid = ::fork();
    if (pid == 0) {
        if (::dup2(fd, STDOUT_FILENO) < 0 || ::dup2(fd, STDERR_FILENO) < 0) _exit(126);
        ::close(fd);
        ::execl(helper.c_str(), helper.c_str(), "--self-test", static_cast<char*>(nullptr));
        _exit(127);
    }
    ::close(fd);
    KM3_REQUIRE(pid > 0);
    int status = 0;
    const auto waited = ::waitpid(pid, &status, 0);
    const auto after = Fds();
    std::printf("fake self-test pid=%ld waited=%ld status=%d exit=%d fd_before=%zu fd_after=%zu raw=%s\n",
                static_cast<long>(pid), static_cast<long>(waited), status,
                WIFEXITED(status) ? WEXITSTATUS(status) : -1,
                static_cast<std::size_t>(before), static_cast<std::size_t>(after), path.c_str());
    KM3_CHECK_EQ(waited, pid);
    KM3_CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    KM3_CHECK_EQ(after, before);
}
int main(int argc, char** argv) {
    if (argc < 2) return 2;
    helper = argv[1]; std::string selected;
    evidence_root = "rt-pipeline-lift-evidence";
    for (int i = 2; i + 1 < argc; i += 2) {
        if (!std::strcmp(argv[i], "--case")) selected = argv[i + 1];
        else if (!std::strcmp(argv[i], "--evidence-root")) evidence_root = argv[i + 1];
        else return 2;
    }
    std::filesystem::create_directories(evidence_root);
    unsigned ran = 0;
    for (int i = 0; i < km3test::Count(); ++i) {
        const auto& test = km3test::Registry()[i];
        if (!selected.empty() && selected != test.name) continue;
        ++ran; const int before = km3test::FailureCount();
        try { test.fn(); } catch (const RuntimePipelineStartError& e) {
            km3test::ReportFailure(__FILE__, __LINE__, std::string("production wiring start rejected: ") + e.what());
        } catch (const std::exception& e) { km3test::ReportFailure(__FILE__, __LINE__, std::string("exception: ") + e.what()); }
        std::printf("case %s %s\n", test.name, before == km3test::FailureCount() ? "ok" : "FAILED");
    }
    KM3_CHECK(ran > 0); KM3_CHECK_EQ(forbidden_calls.load(), std::uint64_t{0});
    std::printf("%u tests, %d checks, %d failures, guarded=%llu forbidden=%llu\n", ran, km3test::CheckCount(), km3test::FailureCount(),
                static_cast<unsigned long long>(guarded_calls.load()), static_cast<unsigned long long>(forbidden_calls.load()));
    return km3test::FailureCount() == 0 ? 0 : 1;
}
