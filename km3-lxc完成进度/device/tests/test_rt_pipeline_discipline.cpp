// Link-time syscall seams simulate successful FIFO promotion without privileges.
// The interval starts inside pthread_setschedparam and ends only at demotion;
// therefore startup reporting and the complete cyclic body are instrumented.
#include <atomic>
#include "km3/middleware/rt_bridge.hpp"
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <new>
#include <nlohmann/json.hpp>
#include <pthread.h>
#include <sched.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <sys/random.h>
#include <unistd.h>
// Capture before the original complete FIFO test narrows this test thread.
static const cpu_set_t startup_original_allowed=[] {cpu_set_t mask;CPU_ZERO(&mask);::sched_getaffinity(0,sizeof(mask),&mask);return mask;}();
static std::atomic<int> startup_failure_mode{0};
static std::atomic<bool> startup_allow_main_demotion{false};
static thread_local bool in_fifo = false;
static thread_local int fake_priority = 0;
static std::atomic<unsigned> allocations{0}, io_calls{0}, locks{0}, promotions{0}, demotions{0},
    affinity_checks{0};
extern "C" {
void* __real_malloc(size_t);
void __real_free(void*);
int __real_pthread_mutex_lock(pthread_mutex_t*);
int __real_pthread_getaffinity_np(pthread_t, size_t, cpu_set_t*);
ssize_t __real_getrandom(void*, size_t, unsigned);
ssize_t __wrap_getrandom(void* buffer, size_t length, unsigned flags) {
    if (startup_failure_mode.load() == 3) return -1;
    return __real_getrandom(buffer,length,flags);
}
ssize_t __real_write(int, const void*, size_t);
ssize_t __real_read(int, void*, size_t);
int __real_close(int);
int __real_open(const char*, int, ...);
int __real_socket(int, int, int);
ssize_t __real_send(int, const void*, size_t, int);
ssize_t __real_recv(int, void*, size_t, int);
void* __wrap_malloc(size_t n) {
    if (in_fifo)
        ++allocations;
    return __real_malloc(n);
}
void __wrap_free(void* p) {
    if (in_fifo)
        ++allocations;
    __real_free(p);
}
int __wrap_pthread_mutex_lock(pthread_mutex_t* p) {
    if (in_fifo)
        ++locks;
    return __real_pthread_mutex_lock(p);
}
ssize_t __wrap_write(int fd, const void* b, size_t n) {
    if (in_fifo)
        ++io_calls;
    return __real_write(fd, b, n);
}
ssize_t __wrap_read(int fd, void* b, size_t n) {
    if (in_fifo)
        ++io_calls;
    return __real_read(fd, b, n);
}
int __wrap_close(int fd) {
    if (in_fifo)
        ++io_calls;
    return __real_close(fd);
}
int __wrap_open(const char* p, int flags, ...) {
    if (in_fifo)
        ++io_calls;
    mode_t mode = 0;
    if (flags & O_CREAT) {
        va_list a;
        va_start(a, flags);
        mode = static_cast<mode_t>(va_arg(a, int));
        va_end(a);
    }
    return __real_open(p, flags, mode);
}
int __wrap_socket(int a, int b, int c) {
    if (in_fifo)
        ++io_calls;
    return __real_socket(a, b, c);
}
ssize_t __wrap_send(int a, const void* b, size_t c, int d) {
    if (in_fifo)
        ++io_calls;
    return __real_send(a, b, c, d);
}
ssize_t __wrap_recv(int a, void* b, size_t c, int d) {
    if (in_fifo)
        ++io_calls;
    return __real_recv(a, b, c, d);
}
int __wrap_printf(const char* format, ...) {
    if (in_fifo)
        ++io_calls;
    va_list a;
    va_start(a, format);
    int r = vprintf(format, a);
    va_end(a);
    return r;
}
int __wrap_fprintf(FILE* out, const char* format, ...) {
    if (in_fifo)
        ++io_calls;
    va_list a;
    va_start(a, format);
    int r = vfprintf(out, format, a);
    va_end(a);
    return r;
}
int __wrap_snprintf(char* out, size_t n, const char* format, ...) {
    if (in_fifo)
        ++io_calls;
    va_list a;
    va_start(a, format);
    int r = vsnprintf(out, n, format, a);
    va_end(a);
    return r;
}
int __wrap_puts(const char* text) {
    if (in_fifo)
        ++io_calls;
    return fputs(text, stdout);
}
int __wrap_pthread_setschedparam(pthread_t, int policy, const sched_param* param) {
    if (policy == SCHED_OTHER && startup_failure_mode.load() == 1 &&
        !startup_allow_main_demotion.exchange(false)) return EPERM;
    if (policy == SCHED_FIFO) {
        in_fifo = true;
        fake_priority = param->sched_priority;
        ++promotions;
    } else {
        if (in_fifo)
            ++demotions;
        in_fifo = false;
        fake_priority = 0;
    }
    return 0;
}
int __wrap_pthread_getschedparam(pthread_t, int* policy, sched_param* param) {
    *policy = in_fifo ? SCHED_FIFO : SCHED_OTHER;
    param->sched_priority = fake_priority;
    return 0;
}
int __wrap_pthread_getaffinity_np(pthread_t thread, size_t n, cpu_set_t* mask) {
    if (startup_failure_mode.load() == 2) return EPERM;
    ++affinity_checks;
    return __real_pthread_getaffinity_np(thread, n, mask);
}
int __wrap_mlockall(int) {
    return 0;
}
}
void* operator new(size_t n) {
    if (in_fifo)
        ++allocations;
    if (auto* p = std::malloc(n ? n : 1))
        return p;
    throw std::bad_alloc();
}
void* operator new[](size_t n) {
    return ::operator new(n);
}
void operator delete(void* p) noexcept {
    std::free(p);
}
void operator delete[](void* p) noexcept {
    std::free(p);
}
void operator delete(void* p, size_t) noexcept {
    std::free(p);
}
void operator delete[](void* p, size_t) noexcept {
    std::free(p);
}
void* operator new(size_t n, std::align_val_t align) {
    if (in_fifo)
        ++allocations;
    void* p = nullptr;
    if (posix_memalign(&p, static_cast<size_t>(align), n ? n : 1) != 0)
        throw std::bad_alloc();
    return p;
}
void operator delete(void* p, std::align_val_t) noexcept {
    std::free(p);
}
void operator delete(void* p, size_t, std::align_val_t) noexcept {
    std::free(p);
}
void* operator new(size_t n, const std::nothrow_t&) noexcept {
    try {
        return ::operator new(n);
    } catch (...) {
        return nullptr;
    }
}
void* operator new[](size_t n, const std::nothrow_t&) noexcept {
    return ::operator new(n, std::nothrow);
}
void operator delete(void* p, const std::nothrow_t&) noexcept {
    std::free(p);
}
void operator delete[](void* p, const std::nothrow_t&) noexcept {
    std::free(p);
}
void* operator new(size_t n, std::align_val_t align, const std::nothrow_t&) noexcept {
    try {
        return ::operator new(n, align);
    } catch (...) {
        return nullptr;
    }
}
void* operator new[](size_t n, std::align_val_t align) {
    return ::operator new(n, align);
}
void* operator new[](size_t n, std::align_val_t align, const std::nothrow_t&) noexcept {
    return ::operator new(n, align, std::nothrow);
}
void operator delete[](void* p, std::align_val_t) noexcept {
    std::free(p);
}
void operator delete[](void* p, size_t, std::align_val_t) noexcept {
    std::free(p);
}
void operator delete(void* p, std::align_val_t, const std::nothrow_t&) noexcept {
    std::free(p);
}
void operator delete[](void* p, std::align_val_t, const std::nothrow_t&) noexcept {
    std::free(p);
}
#define main Km3RuntimeMain
#include "../src/apps/rt-controller/main.cpp"
#undef main
#include "test_harness.hpp"
KM3_TEST(complete_fifo_interval_has_no_allocation_io_or_lock_and_boundary_is_other_pinned) {
    // Positive controls prove these wrappers are live; discard their counters
    // before exercising the real application entry point.
    in_fifo = true;
    void* allocation = ::operator new(16);
    ::operator delete(allocation);
    pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
    __wrap_pthread_mutex_lock(&mutex);
    pthread_mutex_unlock(&mutex);
    __wrap_write(STDOUT_FILENO, "", 0);
    in_fifo = false;
    KM3_CHECK(allocations.load() > 0);
    KM3_CHECK(io_calls.load() > 0);
    KM3_CHECK(locks.load() > 0);
    allocations = 0;
    io_calls = 0;
    locks = 0;
    char temp[] = "/tmp/km3-fifo-interval-XXXXXX";
    const std::string directory = mkdtemp(temp);
    nlohmann::json config;
    std::ifstream input(std::string(KM3_REPO_ROOT) + "/device/config/device.json");
    input >> config;
    config["device"]["id"] = "km3-fifo-test-1";
    config["network"]["server_url"] = "wss://localhost/api/v1/device/ws";
    config["network"]["listen_address"] = "127.0.0.1";
    config["network"]["direct_allowed_peers"] = {"127.0.0.1"};
    config["network"]["listen_port"] = 19231;
    config["storage"]["data_root"] = directory;
    config["storage"]["recording_root"] = directory + "/recordings";
    config["security"] = {{"authorized_users_file", directory + "/trust"},
                          {"device_key_file", directory + "/key"},
                          {"replay_state_file", directory + "/replay"}};
    config["ipc"] = {{"command_endpoint", "ipc://" + directory + "/command"},
                     {"state_endpoint", "ipc://" + directory + "/state"},
                     {"video_endpoint", "ipc://" + directory + "/video"}};
    cpu_set_t allowed;
    CPU_ZERO(&allowed);
    sched_getaffinity(0, sizeof(allowed), &allowed);
    std::vector<int> cpus;
    for (int cpu = 0; cpu < CPU_SETSIZE; ++cpu)
        if (CPU_ISSET(cpu, &allowed)) {
            cpus.push_back(cpu);
            if (cpus.size() == 2)
                break;
        }
    KM3_REQUIRE(!cpus.empty());
    // Host mask is explicit fixture data; production defaults remain 4-7/0-3.
    config["runtime"]["rt_cpus"] = {cpus.front()};
    config["runtime"]["boundary_cpus"] = {cpus.back()};
    config["runtime"]["require_realtime"] = false;
    for (const char* group : {"rs485", "rs485_usb", "can", "usb_can"})
        config["bus"][group] = nlohmann::json::array();
    const auto path = directory + "/device.json";
    {
        std::ofstream out(path);
        out << config.dump();
    }
    char name[] = "km3-rt-controller", flag[] = "--config", duration[] = "--duration-s",
         one[] = "1";
    std::vector<char> writable(path.begin(), path.end());
    writable.push_back(0);
    char* argv[]{name, flag, writable.data(), duration, one, nullptr};
    const int rc = Km3RuntimeMain(5, argv);
    // No durable core is running, hence shutdown explicitly reports journal
    // delivery pending; this is not a failed physical/mock stop.
    KM3_CHECK_EQ(rc, 3);
    KM3_CHECK_EQ(promotions.load(), 1U);
    KM3_CHECK_EQ(demotions.load(), 1U);
    KM3_CHECK(affinity_checks.load() >= 2U);
    KM3_CHECK(!in_fifo);
    KM3_CHECK_EQ(allocations.load(), 0U);
    KM3_CHECK_EQ(io_calls.load(), 0U);
    KM3_CHECK_EQ(locks.load(), 0U);
    std::filesystem::remove_all(directory);
}
KM3_TEST(clear_prepare_commit_cyclic_path_has_no_allocations_io_or_locks) {
    km3::middleware::RtBridge bridge(km3::control::SafetyThresholds{});
    bridge.LatchEmergency();
    km3::driver::DriverSnapshot sample{}; sample.instance_id=1;sample.boot_id.bytes[0]=1;
    sample.timestamp_source=km3::driver::TimestampSource::HostReceive;sample.sample_seq=1;sample.sample_mono_us=sample.received_mono_us=1000000;
    sample.validity=km3::driver::Validity::Valid;sample.max_age_ms=1000;
    sample.measured_fields=km3::driver::FieldMask(km3::driver::ValueField::Percent);
    KM3_REQUIRE(bridge.PushSnapshot(sample));
    km3::middleware::RtClearWork work{};work.token=1;work.stop_epoch=bridge.StopEpoch();
    work.deadline=2000000;work.count=1;work.targets[0]={1,sample.measured_fields};
    KM3_REQUIRE(bridge.EnqueueClear(work));
    const auto before_allocations=allocations.load(),before_io=io_calls.load(),before_locks=locks.load();
    in_fifo=true;bridge.Step(1000000);in_fifo=false;bridge.RefreshHealth();
    km3::middleware::RtClearDecision result{};
    KM3_REQUIRE(bridge.PopClearDecision(result));KM3_REQUIRE(result.accepted);
    work.commit=true;KM3_REQUIRE(bridge.EnqueueClear(work));
    in_fifo=true;bridge.Step(1000001);in_fifo=false;bridge.RefreshHealth();
    KM3_REQUIRE(bridge.PopClearDecision(result));KM3_CHECK(result.accepted);
    KM3_CHECK(bridge.ConfirmClear(work.stop_epoch));
    KM3_CHECK_EQ(allocations.load(),before_allocations);KM3_CHECK_EQ(io_calls.load(),before_io);
    KM3_CHECK_EQ(locks.load(),before_locks);
}
KM3_TEST(p3f_startup_pending_timeout_never_consumes_poison_payload_and_ready_is_immutable){
    BoundaryStartup startup;
    startup.payload={BoundaryStartupStage::DriverHost,km3::ErrorCode::EInvalidConfig};
    std::atomic<bool> after_timeout{false},runtime_failed{false};
    std::thread writer([&]{while(!after_timeout.load(std::memory_order_acquire))std::this_thread::yield();
        PublishStartupFailure(startup,BoundaryStartupStage::Entropy,km3::ErrorCode::EInternal);});
    // Reader decides while the payload is unpublished. A writer may publish
    // after this local decision, including during join; it cannot change it.
    const auto decision=ReadStartupDecision(startup);
    after_timeout.store(true,std::memory_order_release);writer.join();
    KM3_CHECK(decision.stage==BoundaryStartupStage::Timeout);KM3_CHECK(decision.code==km3::ErrorCode::ECommandTimeout);
    const auto failed=ReadStartupDecision(startup);KM3_CHECK(failed.stage==BoundaryStartupStage::Entropy);KM3_CHECK(failed.code==km3::ErrorCode::EInternal);
    BoundaryStartup ready;ready.state.store(BoundaryStartupState::Ready,std::memory_order_release);
    std::thread runtime([&]{runtime_failed.store(true,std::memory_order_release);});runtime.join();
    KM3_CHECK(runtime_failed.load(std::memory_order_acquire));KM3_CHECK(ready.state.load()==BoundaryStartupState::Ready);
    KM3_CHECK(ReadStartupDecision(ready).code==km3::ErrorCode::Ok);
}
KM3_TEST(p3f_real_boundary_preserves_scheduler_affinity_entropy_stage_codes){
    cpu_set_t allowed;CPU_ZERO(&allowed);KM3_REQUIRE(sched_getaffinity(0,sizeof(allowed),&allowed)==0);
    int cpu=-1;for(int i=0;i<CPU_SETSIZE;++i)if(CPU_ISSET(i,&allowed)){cpu=i;break;}
    KM3_REQUIRE(cpu>=0);
    for(int mode:{1,2,3}){
        km3::DeviceConfig cfg;cfg.runtime.boundary_cpus={cpu};km3::middleware::RtBridge bridge(km3::control::SafetyThresholds{});
        BoundaryStartup startup;std::atomic<bool> running{false},runtime_failed{false};startup_failure_mode=mode;
        std::thread boundary(BoundaryLoop,std::ref(running),nullptr,std::ref(startup),std::ref(runtime_failed),&cfg,&bridge);boundary.join();startup_failure_mode=0;
        const auto decision=ReadStartupDecision(startup);
        KM3_CHECK(startup.state.load()==BoundaryStartupState::Failed);
        KM3_CHECK(decision.stage==(mode==1?BoundaryStartupStage::Scheduler:mode==2?BoundaryStartupStage::Affinity:BoundaryStartupStage::Entropy));
        KM3_CHECK(decision.code==(mode==3?km3::ErrorCode::EInternal:km3::ErrorCode::EPermission));
        KM3_CHECK(!runtime_failed.load());
    }
}

KM3_TEST(p3f_included_real_main_reports_each_wrapped_startup_failure){
    char temp[] = "/tmp/km3-startup-stages-XXXXXX";
    const std::string directory = mkdtemp(temp);
    nlohmann::json config;
    std::ifstream input(std::string(KM3_REPO_ROOT) + "/device/config/device.json");
    input >> config;
    config["device"]["id"] = "km3-fifo-test-1";
    config["network"]["server_url"] = "wss://localhost/api/v1/device/ws";
    config["network"]["listen_address"] = "127.0.0.1";
    config["network"]["direct_allowed_peers"] = {"127.0.0.1"};
    config["network"]["listen_port"] = 19231;
    config["storage"]["data_root"] = directory;
    config["storage"]["recording_root"] = directory + "/recordings";
    config["security"] = {{"authorized_users_file", directory + "/trust"},
                          {"device_key_file", directory + "/key"},
                          {"replay_state_file", directory + "/replay"}};
    config["ipc"] = {{"command_endpoint", "ipc://" + directory + "/command"},
                     {"state_endpoint", "ipc://" + directory + "/state"},
                     {"video_endpoint", "ipc://" + directory + "/video"}};
    cpu_set_t allowed;
    CPU_ZERO(&allowed);
    allowed=startup_original_allowed;
    std::vector<int> cpus;
    for (int cpu = 0; cpu < CPU_SETSIZE; ++cpu)
        if (CPU_ISSET(cpu, &allowed)) {
            cpus.push_back(cpu);
            if (cpus.size() == 2)
                break;
        }
    KM3_REQUIRE(!cpus.empty());
    // Host mask is explicit fixture data; production defaults remain 4-7/0-3.
    config["runtime"]["rt_cpus"] = {cpus.front()};
    config["runtime"]["boundary_cpus"] = {cpus.back()};
    config["runtime"]["require_realtime"] = false;
    for (const char* group : {"rs485", "rs485_usb", "can", "usb_can"})
        config["bus"][group] = nlohmann::json::array();
    const auto path = directory + "/device.json";
    {
        std::ofstream out(path);
        out << config.dump();
    }

    for(int mode:{1,2,3}){
        const auto log=directory+"/failure-"+std::to_string(mode)+".log";
        std::fflush(nullptr);
        const auto pid=::fork();KM3_REQUIRE(pid>=0);
        if(pid==0){int fd=::open(log.c_str(),O_CREAT|O_WRONLY|O_TRUNC,0600);if(fd<0)_exit(125);::dup2(fd,1);::dup2(fd,2);::close(fd);
            startup_failure_mode=mode;startup_allow_main_demotion=mode==1;g_running=true;
            char name[]="km3-rt-controller",flag[]="--config",required[]="--require-config";
            std::vector<char> writable(path.begin(),path.end());writable.push_back(0);char* argv[]{name,flag,writable.data(),required,nullptr};
            const auto result=Km3RuntimeMain(4,argv);std::fflush(nullptr);_exit(result);
        }
        int status=0;KM3_REQUIRE(::waitpid(pid,&status,0)==pid);KM3_REQUIRE(WIFEXITED(status));KM3_CHECK_EQ(WEXITSTATUS(status),3);
        std::ifstream raw(log);const std::string text((std::istreambuf_iterator<char>(raw)),{});
        std::printf("wrapped startup mode=%d pid=%ld raw:\n%s",mode,static_cast<long>(pid),text.c_str());
        KM3_CHECK(text.find(mode==1?"boundary SCHED_OTHER setup":mode==2?"boundary exact affinity":"boundary entropy")!=std::string::npos);
        KM3_CHECK(text.find(mode==3?"EINTERNAL":"EPERMISSION")!=std::string::npos);
        KM3_CHECK(text.find("realtime    : configuring")==std::string::npos);
    }
    std::filesystem::remove_all(directory);
}

KM3_TEST_MAIN()
