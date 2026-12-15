// km3-rt-controller：实时控制进程。
//
// 约束见 docs/架构设计/设备端程序架构.md §2.2.0 与 开发规范.md §1.4：
//   - SCHED_FIFO 优先级 90，绑定 CPU 4-7（A76 大核），内存锁定
//   - 周期用单调时钟**绝对推进**，不用相对睡眠
//   - 周期内不得分配内存、加锁、写日志、做网络或序列化
//   - 状态经预分配无锁环形缓冲交给本进程的 BoundaryThread
//
// 本程序当前是**骨架**：实时环境设置与周期循环已到位并可验证，
// 运动 HAL 与控制律待接入；经典 SocketCAN 与显式 SYNC 发送已接入。
//
// 用法：
//   km3-rt-controller [--config PATH] [--require-realtime]
//                     [--period-us N] [--duration-s N] [--require-config]
//                     [--enable-sync] [--validate-config-only]
//
// 配置来源：--config 指定的 JSON（默认 /etc/km3/device.json）。
// 周期与控制参数**来自配置**，不在代码里写死；见 docs/架构设计/设备端程序架构.md §2.3.5。
//
// --require-realtime 时，实时环境设置失败即退出（非零）。
// 默认**不要求**，便于在开发机上跑通逻辑；但生产单元文件应带上该标志 ——
// 静默地以非实时方式运行一个"实时"进程，比启动失败危险得多。
//
// --require-config 时，配置缺失或校验不过即退出。生产同样应带上：
// 用默认值继续跑一个"看起来正常"的控制回路，比拒绝启动危险得多。

#include "km3/middleware/rt_bridge.hpp"
#include "km3/core/log_retention.hpp"
#include "km3/middleware/runtime_pipeline.hpp"
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <pthread.h>
#include <sched.h>
#include <string>
#include <sys/random.h>
#include <thread>

#include "km3/canopen_sync.hpp"
#include "km3/clock.hpp"
#include "km3/config.hpp"
#include "km3/config_snapshot.hpp"
#include "km3/deadline.hpp"
#include "km3/hal/socketcan_device.hpp"
#include "km3/rt_types.hpp"
#include "km3/rt_util.hpp"
#include "km3/spsc_ring.hpp"

namespace {

std::atomic<bool> g_running{true};

void HandleSignal(int) {
    g_running.store(false);
}

// 预分配的边界缓冲：容量编译期确定，运行期不再分配。
constexpr std::size_t kStateRingCapacity = 1024;
constexpr std::size_t kSampleRingCapacity = 4096;

km3::SpscRing<km3::MotionSnapshot, kStateRingCapacity> g_state_ring;
km3::SpscRing<km3::SensorSample, kSampleRingCapacity> g_sample_ring;
km3::SpscRing<km3::SafetyEvent, 64> g_safety_ring;
struct LoopReport {
    std::uint64_t elapsed_s, ticks, overruns, late_ticks, max_late_us, dropped;
};
km3::SpscRing<LoopReport, 16> g_report_ring;
struct RtStartupReport {
    int policy, priority, cpu;
};
km3::SpscRing<RtStartupReport, 2> g_rt_startup_ring;
bool ExactAffinity(const std::vector<int>& cpus) {
    if (!km3::BindCurrentThreadToCpus(cpus).ok())
        return false;
    cpu_set_t actual, expected;
    CPU_ZERO(&actual);
    CPU_ZERO(&expected);
    for (int cpu : cpus) {
        if (cpu < 0 || cpu >= CPU_SETSIZE)
            return false;
        CPU_SET(cpu, &expected);
    }
    return ::pthread_getaffinity_np(::pthread_self(), sizeof(actual), &actual) == 0 &&
           CPU_EQUAL(&actual, &expected);
}

void PrintSyncStats(const km3::canopen::SyncWorker& sync) {
    const auto stats = sync.Stats();
    char margin[32] = "n/a";
    if (stats.min_send_margin_us != km3::canopen::kNoSyncSendMarginUs)
        std::snprintf(margin, sizeof(margin), "%lldus", (long long)stats.min_send_margin_us);
    std::printf("  SYNC: attempts=%llu sent=%llu failures=%llu consecutive=%llu"
                " skipped=%llu wake_late_max=%lluus send_margin_min=%s"
                " last_error=%s worker_error=%s errno=%d\n",
                (unsigned long long)stats.attempts, (unsigned long long)stats.sent,
                (unsigned long long)stats.failures, (unsigned long long)stats.consecutive_failures,
                (unsigned long long)stats.skipped, (unsigned long long)stats.max_late_us, margin,
                km3::ToString(stats.last_error), km3::ToString(sync.WorkerError()),
                sync.LastSystemError());
}

// 边界线程：非实时（SCHED_OTHER）。负责出队、序列化、交给消息总线。
// 所有可能阻塞或分配的工作都在这里，绝不在实时线程里做。
enum class BoundaryStartupStage : std::uint8_t {
    Scheduler, Affinity, Entropy, TransportFactory, DriverHost, Unexpected, Timeout
};
enum class BoundaryStartupState : std::uint8_t { Pending, Ready, Failed };
struct BoundaryStartupPayload {
    BoundaryStartupStage stage = BoundaryStartupStage::Unexpected;
    km3::ErrorCode code = km3::ErrorCode::EInternal;
};
struct BoundaryStartup {
    std::atomic<BoundaryStartupState> state{BoundaryStartupState::Pending};
    BoundaryStartupPayload payload{}; // one writer; immutable after release publication
};
void PublishStartupFailure(BoundaryStartup& startup, BoundaryStartupStage stage,
                           km3::ErrorCode code) {
    startup.payload = {stage,code};
    startup.state.store(BoundaryStartupState::Failed,std::memory_order_release);
}
// This is also the last acquire at the original deadline. Pending never reads
// the unpublished POD, even if its writer completes while the caller joins.
BoundaryStartupPayload ReadStartupDecision(const BoundaryStartup& startup) {
    const auto state = startup.state.load(std::memory_order_acquire);
    if (state == BoundaryStartupState::Failed) return startup.payload;
    if (state == BoundaryStartupState::Ready) return {BoundaryStartupStage::Unexpected,km3::ErrorCode::Ok};
    return {BoundaryStartupStage::Timeout,km3::ErrorCode::ECommandTimeout};
}
const char* StartupStageName(BoundaryStartupStage stage) {
    switch(stage) {
    case BoundaryStartupStage::Scheduler: return "boundary SCHED_OTHER setup";
    case BoundaryStartupStage::Affinity: return "boundary exact affinity";
    case BoundaryStartupStage::Entropy: return "boundary entropy";
    case BoundaryStartupStage::TransportFactory: return "TransportFactory start";
    case BoundaryStartupStage::DriverHost: return "DriverHost start";
    case BoundaryStartupStage::Timeout: return "boundary startup timeout";
    default: return "boundary unexpected startup";
    }
}
void BoundaryLoop(std::atomic<bool>& running, const km3::canopen::SyncWorker* sync,
                  BoundaryStartup& startup, std::atomic<bool>& runtime_failed, const km3::DeviceConfig* config,
                  km3::middleware::RtBridge* bridge) {
    // std::thread otherwise inherits a systemd FIFO policy. Drop and VERIFY
    // before any dequeuing/log formatting, and acknowledge to the startup caller.
    sched_param param{};
    const int changed = ::pthread_setschedparam(::pthread_self(), SCHED_OTHER, &param);
    int policy = -1;
    const int checked = ::pthread_getschedparam(::pthread_self(), &policy, &param);
    if (changed != 0 || checked != 0 || policy != SCHED_OTHER || param.sched_priority != 0) {
        PublishStartupFailure(startup, BoundaryStartupStage::Scheduler, km3::ErrorCode::EPermission);
        return;
    }
    // Policy and exact affinity are established before protobuf/ZMQ/Host allocation.
    if (config && !ExactAffinity(config->runtime.boundary_cpus)) {
        PublishStartupFailure(startup, BoundaryStartupStage::Affinity, km3::ErrorCode::EPermission);
        return;
    }
    std::unique_ptr<km3::middleware::RuntimePipeline> pipeline;
    if (config && bridge) {
        km3::driver::BootId boot{};
        if (::getrandom(boot.bytes, sizeof(boot.bytes), 0) !=
            static_cast<ssize_t>(sizeof(boot.bytes))) {
            PublishStartupFailure(startup, BoundaryStartupStage::Entropy, km3::ErrorCode::EInternal);
            return;
        }
        boot.bytes[6] = (boot.bytes[6] & 15U) | 64U;
        boot.bytes[8] = (boot.bytes[8] & 63U) | 128U;
        try {
            pipeline = std::make_unique<km3::middleware::RuntimePipeline>(*config, *bridge, boot);
        } catch (const km3::middleware::RuntimePipelineStartError& error) {
            PublishStartupFailure(startup,
                error.Stage() == km3::middleware::RuntimePipelineStartStage::DriverHost
                    ? BoundaryStartupStage::DriverHost : BoundaryStartupStage::TransportFactory,
                error.Code());
            return;
        } catch (...) {
            PublishStartupFailure(startup, BoundaryStartupStage::Unexpected, km3::ErrorCode::EInternal);
            return;
        }
    }
    startup.state.store(BoundaryStartupState::Ready, std::memory_order_release);
    km3::MotionSnapshot motion;
    km3::SensorSample sample;
    km3::SafetyEvent event;
    std::uint64_t drained = 0;
    std::uint64_t last_sync_report_us = km3::MonotonicUs();
    std::uint64_t next_log_rotation_us = 0;

    while (running.load(std::memory_order_acquire)) {
        if (pipeline) {
            try {
                pipeline->Tick(km3::MonotonicUs());
            } catch (const std::exception& error) {
                // Boundary is verified OTHER: stop before formatting the error.
                pipeline->FailClosed(km3::MonotonicUs());
                try {
                    (void)pipeline->Shutdown(km3::MonotonicUs());
                } catch (...) {
                }
                std::fprintf(stderr, "framework boundary runtime: %s\n", error.what());
                runtime_failed.store(true, std::memory_order_release);
                running.store(false, std::memory_order_release);
                return;
            } catch (...) {
                pipeline->FailClosed(km3::MonotonicUs());
                try {
                    (void)pipeline->Shutdown(km3::MonotonicUs());
                } catch (...) {
                }
                runtime_failed.store(true, std::memory_order_release);
                running.store(false, std::memory_order_release);
                return;
            }
        }
        if (config && km3::MonotonicUs() >= next_log_rotation_us) {
            next_log_rotation_us = km3::MonotonicUs() + 1000000;
            if (!km3::core::RotateProcessLog(config->storage).ok() && pipeline)
                pipeline->FailClosed(km3::MonotonicUs());
        }
        RtStartupReport rt_report{};
        while (g_rt_startup_ring.Pop(rt_report))
            std::printf("  realtime    : policy=%d priority=%d cpu=%d\n", rt_report.policy,
                        rt_report.priority, rt_report.cpu);
        while (g_safety_ring.Pop(event)) {
            // TODO: 安全事件优先上报，走 P1 通道
            ++drained;
        }
        while (g_state_ring.Pop(motion)) {
            // TODO: 序列化并交给 km3-core
            ++drained;
        }
        while (g_sample_ring.Pop(sample)) {
            // TODO: 批量落盘 / 上报
            ++drained;
        }
        LoopReport report{};
        while (g_report_ring.Pop(report)) {
            std::printf("  [%llus] ticks=%llu overrun=%llu late=%llu max_late=%lluus drop=%llu\n",
                        (unsigned long long)report.elapsed_s, (unsigned long long)report.ticks,
                        (unsigned long long)report.overruns, (unsigned long long)report.late_ticks,
                        (unsigned long long)report.max_late_us, (unsigned long long)report.dropped);
        }
        if (sync != nullptr && km3::MonotonicUs() - last_sync_report_us >= 1000000) {
            last_sync_report_us = km3::MonotonicUs();
            PrintSyncStats(*sync);
        }
        // 边界线程允许睡眠；它不在实时路径上。
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    if (pipeline) {
        try {
            if (!pipeline->Shutdown(km3::MonotonicUs()).ok())
                runtime_failed.store(true, std::memory_order_release);
        } catch (...) {
            runtime_failed.store(true, std::memory_order_release);
        }
    }
}

struct Options {
    bool require_realtime = false;
    bool require_config = false;
    bool enable_sync = false;
    bool validate_config_only = false;
    std::string config_path = "/etc/km3/device.json";
    std::uint64_t period_us = 1000;  // 1kHz；配置有效时以配置为准
    bool period_overridden_by_cli = false;
    int duration_s = 0;  // 0 = 直到收到信号
};

// 实时线程只读的参数快照。由启动阶段一次性填入，运行期不再分配。
km3::ConfigSnapshot<km3::RtParams> g_rt_params{km3::RtParams{}};

Options ParseArgs(int argc, char** argv) {
    Options o;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--require-realtime") {
            o.require_realtime = true;
        } else if (arg == "--enable-sync") {
            o.enable_sync = true;
        } else if (arg == "--validate-config-only") {
            o.validate_config_only = true;
        } else if (arg == "--require-config") {
            o.require_config = true;
        } else if (arg == "--config" && i + 1 < argc) {
            o.config_path = argv[++i];
        } else if (arg == "--period-us" && i + 1 < argc) {
            o.period_us = std::strtoull(argv[++i], nullptr, 10);
            o.period_overridden_by_cli = true;
        } else if (arg == "--duration-s" && i + 1 < argc) {
            o.duration_s = std::atoi(argv[++i]);
        } else if (arg == "--help" || arg == "-h") {
            std::printf("usage: %s [--config PATH] [--require-realtime] [--require-config]"
                        " [--period-us N] [--duration-s N] [--enable-sync]"
                        " [--validate-config-only]\n",
                        argv[0]);
            std::exit(0);
        } else {
            std::fprintf(stderr, "unknown argument: %s\n", arg.c_str());
            std::exit(2);
        }
    }
    if (o.period_us == 0) {
        o.period_us = 1000;
    }
    return o;
}

int Fail(const char* what, km3::ErrorCode code) {
    std::fprintf(stderr, "km3-rt-controller: %s failed (%s)\n", what, km3::ToString(code));
    return 3;
}

}  // namespace

int main(int argc, char** argv) {
    // systemd 下 stdout 是**块缓冲**（fd 1 是 socket），printf 的内容会滞留在
    // 缓冲区里，直到进程退出才落盘 —— 表现为"启动信息在 journal 里查不到"，
    // 而直接前台运行同一个二进制却能看到（实测于 TL3588，2026-10-14）。
    // 服务进程的启动日志必须立即可见，否则现场排障只能靠猜。
    // systemd may start the process FIFO. Demote before parsing/allocating; only
    // the final fixed-record cyclic section is promoted again.
    sched_param startup_normal{};
    if (::pthread_setschedparam(::pthread_self(), SCHED_OTHER, &startup_normal) != 0)
        return 3;
    std::setvbuf(stdout, nullptr, _IOLBF, 0);

    Options opts = ParseArgs(argc, argv);

    std::signal(SIGINT, HandleSignal);
    std::signal(SIGTERM, HandleSignal);

    std::printf("km3-rt-controller starting\n");

    // Disabled by default. Neither missing configuration nor an invalid file may
    // turn into implicit hardware sending. --enable-sync makes config mandatory.
    std::unique_ptr<km3::DeviceConfig> framework_config;
    std::unique_ptr<km3::middleware::RtBridge> rt_bridge;
    std::string sync_iface;
    std::unique_ptr<km3::SocketCanDevice> sync_device;
    std::unique_ptr<km3::canopen::SyncWorker> sync_worker;
    // ---- 配置：加载 → 校验 → 填入实时快照 ----
    //
    // 实时线程绝不解析 JSON：那会分配内存、需要加锁，且异常被吞掉后会
    // 静默用默认值继续运动，比崩溃更危险。这里在启动阶段一次性完成，
    // 之后周期循环只读原子快照。
    {
        const auto cfg = km3::LoadConfigFile(opts.config_path);
        if (!cfg.ok()) {
            std::printf("  config      : %s (%s)\n", km3::ToString(cfg.code()),
                        opts.config_path.c_str());
            if (opts.require_config || opts.enable_sync || opts.validate_config_only) {
                std::fprintf(stderr,
                             "km3-rt-controller: --require-config 已指定但配置不可用，退出。\n"
                             "  用默认参数运行控制回路是危险配置，不应静默继续。\n");
                return Fail("config load", cfg.code());
            }
            std::printf("  → 以默认参数继续（仅供开发验证；生产必须传 --require-config）\n");
        } else {
            const km3::Status v = km3::ValidateConfig(cfg.value());
            if (!v.ok()) {
                std::printf("  config      : INVALID (%s) %s\n", km3::ToString(v.code()),
                            opts.config_path.c_str());
                if (opts.require_config || opts.enable_sync || opts.validate_config_only) {
                    std::fprintf(
                        stderr, "km3-rt-controller: 配置校验未通过，拒绝以默认值继续。\n"
                                "  常见原因：device.id 仍是 REPLACE 占位、server_url 缺 /api/v1、\n"
                                "  data_root 落在根分区、看门狗阈值层级颠倒。\n");
                    return Fail("config validate", v.code());
                }
                std::printf("  → 忽略校验结果继续（仅供开发验证）\n");
            } else {
                std::printf("  config      : ok  (%s)\n", opts.config_path.c_str());
                if (cfg.value().schema_version >= 2) {
                    const auto runtime_valid = km3::ValidateRuntimeConfig(cfg.value());
                    if (!runtime_valid.ok())
                        return Fail("framework config validate", runtime_valid.code());
                    framework_config = std::make_unique<km3::DeviceConfig>(cfg.value());
                    if (cfg.value().runtime.default_rt_priority)
                        std::printf("  realtime    : 默认回退：runtime.rt_priority 缺失，使用 90\n");
                    if (cfg.value().runtime.default_rt_cpus)
                        std::printf("  realtime    : 默认回退：runtime.rt_cpus 缺失，使用 CPUs=4,5,6,7\n");
                    if (cfg.value().runtime.default_boundary_cpus)
                        std::printf("  realtime    : 默认回退：runtime.boundary_cpus 缺失，使用 CPUs=0,1,2,3\n");
                    km3::control::SafetyThresholds thresholds;
                    thresholds.watchdog_direct_us = cfg.value().rt.watchdog_direct_us;
                    thresholds.watchdog_relay_us = cfg.value().rt.watchdog_relay_us;
                    rt_bridge = std::make_unique<km3::middleware::RtBridge>(thresholds);
                    opts.require_realtime =
                        opts.require_realtime || cfg.value().runtime.require_realtime;
                }
                // 发布到实时快照
                g_rt_params.Publish(cfg.value().rt);
                if (!opts.period_overridden_by_cli) {
                    opts.period_us = cfg.value().rt.control_period_us;
                }
                std::printf("  device id   : %s\n", cfg.value().device_id.c_str());
                std::printf("  data root   : %s\n", cfg.value().storage.data_root.c_str());
                if (opts.enable_sync) {
                    // 刮条/吊点占了 can-2 的收发，SYNC 再挂上去就是两个 owner 抢同一路。
                    if (km3::UsesAuxiliaryCan2(cfg.value()))
                        return Fail("SYNC can-2 owner conflict", km3::ErrorCode::EConfigConflict);
                    const km3::BusEndpoint* selected = nullptr;
                    for (const auto& endpoint : cfg.value().can) {
                        if (endpoint.logical == "can-2")
                            selected = &endpoint;
                    }
                    if (selected == nullptr || selected->protocol != "canopen")
                        return Fail("SYNC can-2 endpoint", km3::ErrorCode::EInvalidConfig);
                    sync_iface = selected->device;
                    sync_device = std::make_unique<km3::SocketCanDevice>(*selected);
                    sync_worker = std::make_unique<km3::canopen::SyncWorker>(
                        *sync_device, cfg.value().rt.sync_period_us, cfg.value().rt.sync_cob_id);
                }
            }
        }
    }
    if (opts.validate_config_only) {
        std::printf("configuration valid (no threads or hardware opened)\n");
        return 0;
    }
    const km3::RtParams rt_params = g_rt_params.Get();
    std::printf("  period      : %llu us\n", (unsigned long long)opts.period_us);
    std::printf("  watchdog    : direct=%llu ms relay=%llu ms\n",
                (unsigned long long)(rt_params.watchdog_direct_us / 1000),
                (unsigned long long)(rt_params.watchdog_relay_us / 1000));
    std::printf("  late thresh : %llu us (周期/10；超阈值才计入 late ticks)\n",
                (unsigned long long)(opts.period_us / 10 > 0 ? opts.period_us / 10 : 1));
    std::printf("  ring caps   : state=%zu sample=%zu safety=%zu\n", g_state_ring.Capacity(),
                g_sample_ring.Capacity(), g_safety_ring.Capacity());

    // 取时钟会触发一次性初始化，必须在实时循环之前完成，避免首周期抖动。
    km3::WarmUpClock();

    // Explicit start boundary: validated config, open configured classic CAN,
    // verified SCHED_OTHER worker. No NMT/SDO/PDO or motor-object writes occur.
    if (sync_worker) {
        const auto opened = sync_device->Open();
        if (!opened.ok()) {
            std::fprintf(stderr, "SocketCAN open errno=%d\n", sync_device->LastSystemError());
            return Fail("SYNC device open", opened.code());
        }
        const auto started = sync_worker->Start();
        if (!started.ok())
            return Fail("SYNC worker start", started.code());
        std::printf("  SYNC        : enabled on %s (%s), period=%lluus policy=%d priority=%d\n",
                    sync_device->LogicalName().c_str(), sync_iface.c_str(),
                    (unsigned long long)rt_params.sync_period_us, sync_worker->ActualPolicy(),
                    sync_worker->ActualPriority());
    } else {
        std::printf("  SYNC        : disabled (use --enable-sync with validated config)\n");
    }

    // Start the logging boundary before entering the cyclic section. Blocking
    // handshake yields to SCHED_OTHER even if systemd starts this process FIFO.
    BoundaryStartup boundary_startup;
    std::atomic<bool> boundary_runtime_failed{false};
    std::thread boundary(BoundaryLoop, std::ref(g_running), sync_worker.get(),
                         std::ref(boundary_startup), std::ref(boundary_runtime_failed), framework_config.get(), rt_bridge.get());
    const auto boundary_deadline = km3::MonotonicUs() + 5000000;
    while (boundary_startup.state.load(std::memory_order_acquire) == BoundaryStartupState::Pending &&
           km3::MonotonicUs() < boundary_deadline) {
        km3::SleepUntilMonotonic(km3::MonotonicUs() + 1000);
    }
    const auto startup_decision = ReadStartupDecision(boundary_startup);
    if (startup_decision.code != km3::ErrorCode::Ok) {
        if (sync_worker)
            sync_worker->Stop();
        g_running.store(false);
        boundary.join();
        std::fprintf(stderr, "framework boundary startup: %s: %s\n",
                     StartupStageName(startup_decision.stage),
                     km3::ToString(startup_decision.code));
        return 3;
    }

    // ---- 实时环境设置 ----
    km3::RealtimeConfig rt;
    if (!framework_config)
        std::printf("  realtime    : 默认回退：未使用 schema2 runtime 配置，priority=90 CPUs=4,5,6,7\n");
    rt.priority = framework_config ? static_cast<int>(framework_config->runtime.rt_priority) : 90;
    rt.cpus = framework_config
                  ? framework_config->runtime.rt_cpus
                  : std::vector<int>{4, 5, 6, 7};  // A76 大核簇（实测依据见 实测基线.md §二）

    if (framework_config && !ExactAffinity(rt.cpus)) {
        if (sync_worker)
            sync_worker->Stop();
        g_running.store(false);
        boundary.join();
        return Fail("RT exact affinity", km3::ErrorCode::EPermission);
    }
    // Initialize timer, strings, and every potentially allocating object before
    // ConfigureRealtimeThread can switch this thread into SCHED_FIFO.
    std::printf("  realtime    : configuring priority=%d\n", rt.priority);
    km3::PeriodicTimer timer(opts.period_us);
    const std::uint64_t start_us = km3::MonotonicUs();
    std::uint64_t last_report_us = start_us;
    km3::MotionSnapshot snapshot;
    const km3::Status rt_status = km3::ConfigureRealtimeThread(rt);
    if (!rt_status.ok()) {
        // Promotion is the final setup step; verify demotion before any output.
        sched_param fallback{};
        if (::pthread_setschedparam(::pthread_self(), SCHED_OTHER, &fallback) != 0) {
            g_running.store(false);
            boundary.join();
            return 3;
        }
        std::printf("  realtime    : FAILED (%s)\n", km3::ToString(rt_status.code()));
        if (opts.require_realtime) {
            if (sync_worker)
                sync_worker->Stop();
            g_running.store(false);
            boundary.join();
            return Fail("realtime setup", rt_status.code());
        }
        std::printf("  → 以非实时方式继续（仅供开发验证；生产必须传 --require-realtime）\n");
    }
    int actual_policy = 0;
    sched_param actual_param{};
    ::pthread_getschedparam(::pthread_self(), &actual_policy, &actual_param);
    g_rt_startup_ring.Push(
        RtStartupReport{actual_policy, actual_param.sched_priority, km3::CurrentCpu()});

    // ---- 实时周期循环 ----
    //
    // 时基用绝对推进（DeadlineSchedule 内部 next += period），
    // 因此每一周期的抖动不会累积成长期漂移。
    while (g_running.load(std::memory_order_acquire)) {
        timer.WaitNext();

        const std::uint64_t now = km3::MonotonicUs();

        if (rt_bridge)
            rt_bridge->Step(now);

        // ---- 实时工作（此处只放采样与控制计算）----
        // TODO: 接入 HAL 后在此读取反馈并执行控制律。
        snapshot.ts_us = now;
        snapshot.position_mm = 0.0F;
        snapshot.speed_mps = 0.0F;
        snapshot.subsystem = static_cast<std::uint8_t>(km3::Subsystem::Climb);

        // 满时不阻塞：丢弃并计数，由边界线程与健康指标负责暴露。
        g_state_ring.Push(snapshot);

        if (opts.duration_s > 0 &&
            now - start_us >= static_cast<std::uint64_t>(opts.duration_s) * 1000000ULL) {
            break;
        }

        // RT only publishes fixed-size reports; formatting belongs to boundary.
        if (now - last_report_us >= 1000000ULL) {
            last_report_us = now;
            const auto& schedule = timer.Schedule();
            g_report_ring.Push(LoopReport{(now - start_us) / 1000000ULL, schedule.Ticks(),
                                          schedule.Overruns(), schedule.LateTicks(),
                                          schedule.MaxLateUs(), g_state_ring.Dropped()});
        }
        if (sync_worker && sync_worker->WorkerError() != km3::ErrorCode::Ok)
            break;
    }

    // End of cyclic RT work. All waits and formatting below are shutdown work.
    sched_param normal{};
    if (::pthread_setschedparam(::pthread_self(), SCHED_OTHER, &normal) != 0)
        std::_Exit(3);
    // Stopping SYNC does NOT imply a safe motor stop: with 1007h=0 the consumer
    // has no sync window, and stopping SYNC does not automatically raise EMCY.
    // Watchdog/heartbeat provisioning is a separately authorized task.
    if (sync_worker)
        sync_worker->Stop();
    g_running.store(false, std::memory_order_release);
    boundary.join();
    if (sync_worker) {
        PrintSyncStats(*sync_worker);
        const auto bus_stats = sync_device->Stats();
        std::printf(
            "  CAN: tx=%llu rx=%llu tx_errors=%llu rx_errors=%llu bus_off=%llu"
            " netlink=%s errno=%d\n",
            (unsigned long long)bus_stats.tx_frames, (unsigned long long)bus_stats.rx_frames,
            (unsigned long long)bus_stats.tx_errors, (unsigned long long)bus_stats.rx_errors,
            (unsigned long long)bus_stats.bus_off_count,
            km3::ToString(sync_device->LastLinkError()), sync_device->LastSystemError());
        sync_device->Close();
    }

    // ---- 收尾报告 ----
    const auto& sched = timer.Schedule();
    std::printf("\nkm3-rt-controller stopped\n");
    std::printf("  ticks        : %llu\n", (unsigned long long)sched.Ticks());
    std::printf("  overruns     : %llu\n", (unsigned long long)sched.Overruns());
    std::printf("  late ticks   : %llu (阈值 %llu us；并非\"迟到比例\")\n",
                (unsigned long long)sched.LateTicks(), (unsigned long long)sched.LateThresholdUs());
    std::printf("  max late     : %llu us\n", (unsigned long long)sched.MaxLateUs());
    std::printf("  dropped      : state=%llu sample=%llu safety=%llu\n",
                (unsigned long long)g_state_ring.Dropped(),
                (unsigned long long)g_sample_ring.Dropped(),
                (unsigned long long)g_safety_ring.Dropped());

    if (g_state_ring.Dropped() > 0 || g_sample_ring.Dropped() > 0) {
        std::printf("  WARNING: 存在丢弃记录，边界线程可能跟不上实时节奏\n");
    }
    return boundary_runtime_failed.load(std::memory_order_acquire) ||
                   (sync_worker && sync_worker->WorkerError() != km3::ErrorCode::Ok)
               ? 3
               : 0;
}
