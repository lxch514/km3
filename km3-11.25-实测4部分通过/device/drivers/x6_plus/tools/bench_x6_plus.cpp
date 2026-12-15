/**
 * @file    bench_x6_plus.cpp
 * @brief   推进风扇 ESC 单模块台架：不经过注册表与 Host，把驱动本体直接跑到真实 CAN 上
 *
 * @hardware
 *   型号：好盈 X6 Plus 无刷动力系统 ESC，协议手册 B04.1.12
 *   端口：命令行给物理接口名，驱动侧只认逻辑总线名
 *
 * @note
 *   - 本台架不置链路（不做 ip link set）、不改任何配置、不写文件；接口须由人先置好。
 *   - 只用驱动公开入口：注册的 create / receive_can / destroy，以及 IDriver 的
 *     Submit / RequestStop / ReadSnapshot / PollResult，与整机走同一条代码路径，
 *     因此命令仍受 ValidateCommand 约束；命令行收协议原始油门值，由驱动自己折算。
 *   - **两台风扇是一个整组，不由台架分别驱动**：本台架先按逻辑总线建唯一的
 *     `runtime::BusIssuer`（与整机 Tick 挂的是同一个类型），把每个实例绑上去，之后
 *     目标、整形、组帧、发送、停车全部由它一处完成。效果是：只剩一个业务目标
 *     （任一侧命令都作用于整组）、一帧同时带走两侧、两路按同一条斜率走、同时到零。
 *     台架因此没有任何"只给某一侧"的入口——这是模块要求，不是实现取舍。
 *   - 默认只读：不给油门，也**一帧都不发**。必须先用 arm 授权，每条发送都会回显实例/通道/量。
 *     不发 Ready、不发 ThrottleSelect / Set ID / 改速率，不做自动复位、不重试。
 *   - 油门是"保持"语义：给一次就一直按该值转，直到新命令或 stop。ESC 需要周期性重发，
 *     台架按 400Hz（2.5ms，手册 P19 的 CAN 油门周期）重发；零油门也算目标
 *     （arm 后先 raw 0 即进入待机保持态）。周期可用 `--period-us` 改。
 *     只有显式给出秒数才会到时归零，没给就一直保持。
 *   - 退出前整组缓停归零，再对每个实例发一次停止（请求被拒也不阻塞退出）。
 */
#include <poll.h>
#include <sched.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <memory>
#include <string>
#include <vector>

#include "../runtime/bus_issuer.hpp"
#include "km3/config.hpp"
#include "km3/driver_api.hpp"
#include "km3/driver_host.hpp"
#include "km3/hal/socketcan_device.hpp"
#include "x6_plus_driver.hpp"
#include "x6_plus_protocol.hpp"
#include "x6_plus_registration.hpp"

namespace {

using km3::drivers::x6_plus::kMsgStatus1;
using km3::drivers::x6_plus::kMsgStatus2;
using km3::drivers::x6_plus::kMsgStatus3;
using km3::drivers::x6_plus::kThrottleMax;
using km3::drivers::x6_plus::PropulsionFanDriver;
using km3::drivers::x6_plus::RawToPercent;

/** 重发周期：手册 P19 写 CAN 油门周期 2.5ms（400Hz）。实测 50Hz 时 ESC 判成油门丢失，
 *  表现为给油后一顿一顿（给一帧转一下、下一帧还没到就归零），故默认按手册取 400Hz。 */
constexpr std::uint64_t kDefaultPeriodUs = 2500;

/** 缓起缓停的默认斜率：每 500ms 变多少原始油门
 *
 *  手册没有给加减速指标，简易机也没有现成的油门斜坡（它的风机是"目标缓存 + 20ms 周期输出"，
 *  命令下去就是阶跃）。现场按螺旋桨手感逐轮定档，现取"每 100ms 变 100"，即约 1000/s：
 *  0 到 5000 约 5 秒、5000 回到 0 也约 5 秒，满量程约 8.2 秒。上下行同斜率。
 *  "每 100ms 变 100"只是参数的写法：斜率仍是 1000/s，与按 500ms/500 折算出来的完全一样，
 *  总时间不变。下发值由时间算出（每 2.5ms 一帧连续推进），不是每 100ms 跳一格。
 *  算法在 ../ramp/throttle_ramp.hpp，整机周期重发时复用同一份。
 */
constexpr std::uint32_t kDefaultRampUpMs = 100;
constexpr std::uint16_t kDefaultRampUpStep = 100;
constexpr std::uint32_t kDefaultRampDownMs = 100;
constexpr std::uint16_t kDefaultRampDownStep = 100;

/** 遥测新鲜度窗口的默认值
 *
 *  电调默认 10Hz 上报，500ms 覆盖两个周期。上报被调慢（或只报 MSG2）时，这个窗口会让快照
 *  一直显示「过期」——那是**上报太慢**，不是链路坏，用 `--max-age-ms` 按真实上报率放大。
 */
constexpr std::uint32_t kDefaultMaxAgeMs = 500;

/** 判链路降级至少要连续失败这么多帧（400Hz 下约 100ms）：把队列瞬时满与真断链分开 */
constexpr std::uint64_t kStallMinFrames = 40;

/** 按源节点统计上报帧
 *
 *  只靠驱动快照分不清三件事：电调根本没在报、报了但缺帧（例如只剩 MSG2，没有 MSG1 就没有
 *  转速与状态位）、报了但解不出来。这里直接按 (消息类型, 源节点) 点数，一眼看出电调在报
 *  什么、多快；健康形态是 MSG1/MSG2/MSG3 各 10Hz。
 */
struct FrameTally {
    std::uint64_t status1 = 0;
    std::uint64_t status2 = 0;
    std::uint64_t status3 = 0;
};

/** 调用方这一层的安全兜底阈值
 *
 *  这三类都是"驱动不会管、电调也不会自己处理"的事，只能在周期重发这一层拦：
 *  - 链路降级：多久**一帧都没成功下发**才判（不是"连续被拒多少帧"）。sendto 的 ENOBUFS
 *    只是发送队列瞬时满，下一帧往往就出去了，按帧数判会把这种拥塞误判成断链、几秒就把油门停掉。
 *    ESC 那边 0.25 s 就判油门丢失自己停，所以这里取它的两倍作为判据。
 *  - 温度/电流：这台动力套**没有温度保护动作**（>110℃ 只闪灯），过流也要连续 6 次才关输出，
 *    软件不拦就是烧。
 *  - 故障位：单台报 Fault 时若继续让另一台转，就是"一台停一台转"的危险态。
 *  0 一律表示关闭该项。温流只在该节点最近还在报 MSG2 时才采信（alive_ms）。
 */
struct SafetyLimits {
    std::uint64_t stall_ms = 500;  // 连续这么久一帧都没成功下发才判链路降级（ESC 丢帧门限的两倍）
    float temp_limit_c = 105.0F;    // 电调上报温度上限，110℃ 是电调自己的报警点
    float current_limit_a = 35.0F;  // 母线电流上限，持续额定 25A、瞬时 80A
    std::uint64_t fault_hold_ms = 2000;  // 故障位连续存在这么久才动作，滤掉瞬时毛刺
    std::uint64_t alive_ms = 3000;  // 温流多久没更新就不再采信（按实测 MSG2 帧率给）
};

/** 单调微秒时钟，驱动用它判断样本新鲜度 */
std::uint64_t NowUs() {
    using namespace std::chrono;
    return static_cast<std::uint64_t>(
        duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count());
}

/** 一个实例：配置 + 驱动指针 + 这个实例自己的遥测判定状态 */
struct Axis {
    std::unique_ptr<km3::DriverInstance> config;
    km3::driver::IDriver* driver = nullptr;
    /** 最近一次拿到有效遥测的时刻，以及是否曾经有过：看门狗只管"本来有、后来没了" */
    std::uint64_t last_valid_us = 0;
    bool ever_valid = false;
    /** 故障位从什么时候开始连续存在，用来滤掉瞬时毛刺 */
    std::uint64_t fault_since_us = 0;
    /** 已经提示过"拿不到温流"，避免每秒刷一行 */
    bool warned_no_temp = false;
    /** 本实例在 RawCommand 里的通道下标（0 对应 CH1） */
    std::uint8_t channel() const {
        return static_cast<const PropulsionFanDriver*>(driver)->ChannelIndex();
    }
};

/** 整组的业务与链路状态
 *
 *  一条总线只有一份帧流，所以目标、保持时限与"发得出去吗"都是整组一份，
 *  不再按实例各存一套——按实例各存一套正是"一台停了另一台还在转"的来源。
 */
struct GroupState {
    /** 是否持有目标：与数值分开，这样"零油门保持"也照样按周期重发 */
    bool holding = false;
    /** 整组当前命令值；两路永远听这一个数 */
    std::uint16_t command_raw = 0;
    /** 0 表示一直保持；非 0 是显式要求的归零时刻 */
    std::uint64_t held_until_us = 0;
    /** 当前这条命令的截止时刻：同一目标的周期重发沿用它，换目标才换新的 */
    std::uint64_t command_deadline_us = 0;
    /** 上一次 Submit 的目标；用来区分"同一命令重发"与"新授权命令" */
    std::uint16_t last_submitted_raw = 0;
    bool has_submitted = false;
    /** 上一秒窗口的结果：整组一帧算一次，不分实例 */
    std::uint64_t sent_in_window = 0;
    std::uint64_t rejected_in_window = 0;
    std::uint64_t rate_hz = 0;
    /** 下一次允许打印失败原因的时刻：一直失败时每秒最多一行，免得刷屏 */
    std::uint64_t next_reject_print_us = 0;
    /** 连续没发出去的帧数，成功一帧就清零：判链路降级要它配合时长，缺一不可 */
    std::uint64_t consecutive_rejects = 0;
    /** 这一串连续失败是从什么时候开始的；成功一帧就清零 */
    std::uint64_t first_fail_us = 0;
    /** 最近一次成功下发的时刻，以及历史上最长的一次"断发"间隔 */
    std::uint64_t last_sent_us = 0;
    std::uint64_t max_gap_us = 0;
};

/** 每次进程启动生成的非零启动标识，与整机一致 */
km3::driver::BootId MakeBootId() {
    km3::driver::BootId boot{};
    for (std::size_t i = 0; i < sizeof(boot.bytes); ++i) {
        boot.bytes[i] = static_cast<std::uint8_t>(i + 1U);
    }
    return boot;
}

const char* ValidityText(km3::driver::Validity validity) {
    switch (validity) {
    case km3::driver::Validity::Valid:
        return "有效";
    case km3::driver::Validity::Stale:
        return "过期";
    case km3::driver::Validity::Missing:
        return "无遥测(离线/未上电)";
    case km3::driver::Validity::Fault:
        return "故障";
    case km3::driver::Validity::Unsupported:
        return "不支持";
    case km3::driver::Validity::Unknown:
        break;
    }
    return "未知";
}

/** 某个字段组有没有有效位：没有就说明"没有样本"，而不是"数值是 0"
 *
 *  v2 的 ValidateSnapshot 规定没有遥测时不得带 target 字段，快照里目标的计数会留 0。
 *  直接把它打成 0 会被读成"油门没设上"，所以无效就打成 --。
 */
bool HasField(std::uint32_t fields, km3::driver::ValueField field) {
    return (fields & km3::driver::FieldMask(field)) != 0;
}

/** 无效字段组打 --，有效才打数值 */
void FormatCounts(bool valid, std::int64_t value, char* out, std::size_t size) {
    if (valid) {
        std::snprintf(out, size, "%lld", static_cast<long long>(value));
    } else {
        std::snprintf(out, size, "--");
    }
}

void PrintSnapshot(const Axis& axis, const km3::drivers::x6_plus::runtime::BusIssuer& issuer,
                   const GroupState& group, std::uint64_t now_us) {
    km3::driver::DriverSnapshot snapshot{};
    const auto status = axis.driver->ReadSnapshot(axis.config->instance_id, snapshot);
    if (!status.ok()) {
        std::printf("  [实例 %u] 读快照失败\n", static_cast<unsigned>(axis.config->instance_id));
        return;
    }
    const auto* fan = static_cast<const PropulsionFanDriver*>(axis.driver);
    const std::uint8_t channel = fan->ChannelIndex();
    char target_text[24] = {};
    char measured_text[24] = {};
    FormatCounts(HasField(snapshot.target_fields, km3::driver::ValueField::PositionCounts),
                 snapshot.target.position_counts, target_text, sizeof target_text);
    FormatCounts(HasField(snapshot.measured_fields, km3::driver::ValueField::PositionCounts),
                 snapshot.measured.position_counts, measured_text, sizeof measured_text);
    // 断发 = 距上一次成功下发多久。重发周期 2.5ms 时正常是 0~3ms，
    // 上百毫秒就说明帧真的没送出去（`拒=` 只说明这一帧被拒，不等于油门断了）。
    const std::uint64_t gap_us =
        (group.last_sent_us != 0 && now_us > group.last_sent_us) ? now_us - group.last_sent_us : 0;
    std::printf(
        "  [实例 %u] 地址 %u %s fresh=%d 命令raw=%u 当前raw=%u 目标raw=%s "
        "实测raw=%s(%5.1f%%) "
        "电流=%.1fA 温度=%.0fC 他帧=%u 冻结=%d 实发=%llu/s 拒=%llu 断发=%llums 最长=%llums\n",
        static_cast<unsigned>(axis.config->instance_id), axis.config->address,
        ValidityText(snapshot.validity), km3::driver::IsSnapshotFresh(snapshot, now_us) ? 1 : 0,
        static_cast<unsigned>(issuer.CommandRaw(channel)),
        static_cast<unsigned>(issuer.WireRaw(channel)), target_text, measured_text,
        static_cast<double>(snapshot.measured.percent),
        static_cast<double>(snapshot.measured.current_a),
        static_cast<double>(snapshot.measured.temperature_c), fan->RejectedFrames(),
        fan->IsTelemetryFrozen() ? 1 : 0,
        static_cast<unsigned long long>(group.rate_hz),
        static_cast<unsigned long long>(group.rejected_in_window),
        static_cast<unsigned long long>(gap_us / 1000ULL),
        static_cast<unsigned long long>(group.max_gap_us / 1000ULL));
}

/** 取空结果环：不取会让驱动压到上限后一直返回 EDeviceBusy
 *
 *  缓起缓停期间每个周期都是新目标、都会压事件，成功事件逐条打印会刷屏，
 *  所以只打非 Ok 的（失败/异常）——成功路径由每秒快照体现。
 */
void DrainResults(Axis& axis) {
    for (;;) {
        auto event = axis.driver->PollResult();
        if (!event.ok()) {
            return;
        }
        if (event.value().error == km3::ErrorCode::Ok) {
            continue;
        }
        std::printf("  [实例 %u] 票据 %llu 阶段 %u 依据 %u 错误 %u\n",
                    static_cast<unsigned>(axis.config->instance_id),
                    static_cast<unsigned long long>(event.value().ticket),
                    static_cast<unsigned>(event.value().phase),
                    static_cast<unsigned>(event.value().completion_basis),
                    static_cast<unsigned>(event.value().error));
    }
}

/** 回显这一帧究竟打到哪个实例、哪个通道、什么量：发送动作必须看得见打给谁 */
void PrintCommand(const Axis& axis, std::uint16_t raw) {
    std::printf("  -> 实例 %u 地址 %u 通道 CH%u 节点 0x%02X  原始油门 %u（%.1f%%）\n",
                static_cast<unsigned>(axis.config->instance_id), axis.config->address,
                static_cast<unsigned>(axis.config->address >> 8U),
                static_cast<unsigned>(axis.config->address & 0x7FU), static_cast<unsigned>(raw),
                static_cast<double>(RawToPercent(raw)));
}

/** 打印这次被拒的真实原因：错误码 + 底层 errno
 *
 *  "被拒"两个字分不出是结果环满（EDeviceBusy 且没有系统错误）还是真发不出去
 *  （errno 为 ENOBUFS / EAGAIN / ENETDOWN），现场排线只能靠这一行。
 */
void PrintReject(const Axis& axis, const char* what, km3::ErrorCode code, int system_error) {
    std::printf("  实例 %u %s -> 被拒绝（错误码 %u，系统 errno %d：%s）\n",
                static_cast<unsigned>(axis.config->instance_id), what, static_cast<unsigned>(code),
                system_error,
                system_error != 0 ? std::strerror(system_error) : "无系统错误（结果环满或总线忙）");
}

/** 把整组目标交给驱动
 *
 *  两侧各下发一次：整组目标登记在总线共享状态上（写两次是同一个值），
 *  每一侧因此都有自己的票据与结果事件，驱动的生命周期与整机完全一致。
 *  同一目标的周期重发沿用同一个截止时刻——驱动用它认"保持"，一变就是新命令。
 */
void SubmitGroup(const km3::SocketCanDevice& can, std::vector<Axis>& axes, GroupState& group,
                 std::uint16_t raw, std::uint64_t now_us) {
    if (!group.has_submitted || raw != group.last_submitted_raw) {
        group.command_deadline_us = now_us + 200000;
        group.last_submitted_raw = raw;
        group.has_submitted = true;
    }
    km3::driver::DriverCommand command{};
    command.operation = km3::driver::Operation::SetThrusterPercent;
    command.deadline_mono_us = group.command_deadline_us;
    command.payload = {km3::driver::PayloadKind::Percent, RawToPercent(raw),
                       km3::driver::Direction::Up, false, 0, 0};
    for (auto& axis : axes) {
        command.instance_id = axis.config->instance_id;
        const auto ticket = axis.driver->Submit(command);
        if (ticket.ok()) {
            continue;
        }
        char what[32] = {};
        std::snprintf(what, sizeof what, "下发整组 raw %u", static_cast<unsigned>(raw));
        if (now_us >= group.next_reject_print_us) {
            group.next_reject_print_us = now_us + 1000000;
            PrintReject(axis, what, ticket.code(), can.LastSystemError());
        }
    }
}

/** 推进一个周期：到点则组一帧带走两侧，并按结果更新整组链路统计
 *
 *  节拍由发射点自己按 period_us 卡，调用方比周期问得更勤也不会多发；
 *  没到点返回 due=false，一帧不发。
 */
void PumpGroup(km3::drivers::x6_plus::runtime::BusIssuer& issuer, GroupState& group,
               std::uint64_t now_us) {
    const auto report = issuer.Pump(now_us);
    if (!report.due) {
        return;
    }
    if (report.sent) {
        ++group.sent_in_window;
        group.consecutive_rejects = 0;
        group.first_fail_us = 0;
        // 记录"多久没成功发出去一帧"：重发周期 2.5ms 时正常间隔就是几毫秒，
        // 只有真的送不到才会拉长。这个量比"被拒次数"更能说明油门有没有断。
        if (group.last_sent_us != 0 && now_us > group.last_sent_us) {
            const std::uint64_t gap = now_us - group.last_sent_us;
            if (gap > group.max_gap_us) {
                group.max_gap_us = gap;
            }
        }
        group.last_sent_us = now_us;
        return;
    }
    ++group.rejected_in_window;
    if (group.consecutive_rejects == 0) {
        group.first_fail_us = now_us;
    }
    ++group.consecutive_rejects;
}

/** 整组缓降到零，再一起在零位按住
 *
 *  只登记停车请求，缓降由发射点按"自己起点 / 峰值起点"折算下行斜率完成，
 *  两路因此同一刻到零。逐轴串行停机是错的：先处理的那台降完，另一台还在转。
 *  结束时把整组命令状态清干净：停车之后再来同一个目标是一条**新命令**，
 *  沿用旧截止时刻会被驱动当成过期命令拒掉。
 */
void RampDownGroup(km3::drivers::x6_plus::runtime::BusIssuer& issuer, std::vector<Axis>& axes,
                   GroupState& group, std::uint64_t period_us, std::uint64_t hold_us) {
    // 本来就在零位、也没有在保持：没有"该停没停"的问题，一帧都不发。
    // 只读模式（从没 arm 过）走的就是这一条，退出时不会往总线上打扰。
    if (!group.holding && issuer.AllStopped()) {
        group.has_submitted = false;
        return;
    }
    for (auto& axis : axes) {
        // 先把上一段留下的事件清掉，缓停的第一步不能被它顶掉
        DrainResults(axis);
    }
    for (auto& axis : axes) {
        const km3::driver::StopRequest request{axis.config->instance_id,
                                               km3::driver::StopReason::Shutdown,
                                               NowUs() + 200000};
        // 请求被拒不阻塞退出：已经到零的情况下没有"该停没停"的风险
        (void)axis.driver->RequestStop(request);
    }
    // 同主循环：睡不到一个整周期，交给发射点的节拍门决定何时真的发帧，
    // 否则循环开销会把缓停段的帧率压到 400/s 以下。
    const std::uint64_t wait_us = std::min<std::uint64_t>(period_us, 1000);
    struct timespec gap {
        static_cast<time_t>(wait_us / 1000000ULL),
            static_cast<long>((wait_us % 1000000ULL) * 1000ULL)
    };
    // 上限按最坏情况给足：8191 按 100/s 也要 82 秒，卡住就退出而不是死等
    const std::uint64_t frames_before = issuer.FramesSent();
    std::uint64_t guard = 0;
    while (!issuer.AllStopped() && guard < 200000) {
        issuer.Pump(NowUs());
        for (auto& axis : axes) {
            DrainResults(axis);
        }
        nanosleep(&gap, nullptr);
        ++guard;
    }
    if (!issuer.AllStopped()) {
        std::printf("  警告：整组缓停在上限内没有到零，两路可能仍停在非零油门，请立即断油\n");
    }
    if (issuer.FramesSent() == frames_before) {
        // 一帧都没出去就"报停"是假象：ESC 那边还停在上次收到的油门值上
        std::printf("  警告：缓停期间一帧都没发出去（总线无应答？），"
                    "两台 ESC 可能仍停在上次收到的油门值上，请立即断油\n");
    }
    // 零位段：把零油门按住，不让 ESC 靠超时去猜
    const std::uint64_t deadline = NowUs() + hold_us;
    while (NowUs() < deadline) {
        issuer.Pump(NowUs());
        for (auto& axis : axes) {
            DrainResults(axis);
        }
        nanosleep(&gap, nullptr);
    }
    group.holding = false;
    group.held_until_us = 0;
    group.command_raw = 0;
    group.has_submitted = false;
}

/** Ctrl-C / SIGTERM 也要走归零路径：只靠 ESC 超时保护在高油门下不可接受 */
volatile std::sig_atomic_t g_stop_signal = 0;

extern "C" void OnStopSignal(int) {
    g_stop_signal = 1;
}

void Usage(const char* prog) {
    std::printf(
        "用法: %s --iface <接口名> [--bitrate <bps>] [--period-us <us>] "
        "--address <addr> [--address <addr> ...]\n"
        "  addr = (油门通道号 << 8) | ESC 节点号，例如左 257 右 514\n"
        "  period-us 为油门重发周期，默认 %llu（400Hz，手册 P19 的 CAN 油门周期）；\n"
        "  给大了 ESC 会判成油门丢失，表现是给油后一顿一顿。\n"
        "  缓起缓停（含义是「每 N 毫秒变化多少原始油门」，两个方向分开设）：\n"
        "    --ramp-up-ms %u --ramp-up-step %u      默认每 %u ms 变 %u（约 1000/s，5000 约 5 秒）\n"
        "    --ramp-down-ms %u --ramp-down-step %u  默认每 %u ms 变 %u（同上，5000 到零约 5 秒）\n"
        "  多个 --address 指的是同一组推进风扇的左右两个电调：台架把它们当一个整组驱动，\n"
        "  只有一个目标，一帧同时带走两侧，两路同一刻到零；没有「只给某一侧」的命令。\n"
        "  链路须由人先置好（1 Mbit/s、loopback off）；台架不置链路、不写配置、不发使能帧。\n"
        "  就绪后在标准输入逐行下命令（默认只读，不给油门）：\n"
        "    arm [秒]                        授权油门发送；不给秒数则一直有效，直到 stop 或 quit\n"
        "    raw <0..%u> [保持秒数]          整组按这个原始油门转动；不给秒数则一直转\n"
        "                                    raw 0 = 零油门保持（使能后的待机态），不需授权\n"
        "    stop                            按缓停斜率降到零（安全方向，不需要授权）\n"
        "    snap                            打印一次快照\n"
        "    quit                            缓停归零并退出\n"
        "  --watchdog-us <us> 遥测看门狗：默认**关闭**。给了值才启用，语义是「本来有遥测、\n"
        "                     之后连续这么久没有」，触发时所有实例一起缓停。单向/不稳的链路\n"
        "                     会误触发（收到一帧点亮、随后又断），现场无人值守时不要开。\n"
        "  --max-age-ms <ms>  遥测新鲜度窗口，默认 %u。电调上报慢于这个窗口时快照会一直显示\n"
        "                     「过期」——那是上报太慢，不是链路坏（要调高上报率用 Set/Get Freq\n"
        "                     214，写 Flash）。\n"
        "  --rt-priority <1..99> 切 SCHED_FIFO（需 root），默认 0 不改。板子上有重负载时普通\n"
        "                     优先级会被挂起几百毫秒，电调先判油门丢失，看起来像链路不稳；\n"
        "                     要长时间连续跑就加这个，例如 --rt-priority 50。\n"
        "  安全兜底（动作一律是「整组缓停 + 解除授权」，从不停单台；任一项给 0 即关闭该项）：\n"
        "    --stall-ms <ms>         连续失败持续这么久、且失败次数够多（默认 %llu 帧）才判\n"
        "                            链路降级，默认 %llu。按时间+次数双条件是故意的：只看时间\n"
        "                            会被进程卡顿骗到，只看次数会被 ENOBUFS（队列瞬时满）骗到\n"
        "    --temp-limit-c <℃>     电调上报温度上限，默认 %.0f（电调自己 110℃ 才报警且不降功率）\n"
        "    --current-limit-a <A>   母线电流上限，默认 %.0f（持续额定 25A / 瞬时 80A）\n"
        "    --fault-hold-ms <ms>    故障位连续存在多久才动作，默认 %llu\n"
        "    --alive-ms <ms>         该节点多久没报 MSG2 就不再采信其温度/电流，默认 %llu\n"
        "    --no-safety             一次关掉上面五项（只用于离线复现，现场别用）\n"
        "  每秒还打一行「本秒收帧」，按源节点统计 MSG1/MSG2/MSG3，用来区分「电调根本没在报」、\n"
        "  「报了但缺帧」「解码不出」。健康形态是三条各 10Hz；只剩 MSG2 说明链路在丢帧。\n"
        "  Ctrl-C / SIGTERM 也会先缓停归零再退出，不会把油门留在总线上。\n",
        prog, static_cast<unsigned long long>(kDefaultPeriodUs),
        static_cast<unsigned>(kDefaultRampUpMs), static_cast<unsigned>(kDefaultRampUpStep),
        static_cast<unsigned>(kDefaultRampUpMs), static_cast<unsigned>(kDefaultRampUpStep),
        static_cast<unsigned>(kDefaultRampDownMs), static_cast<unsigned>(kDefaultRampDownStep),
        static_cast<unsigned>(kDefaultRampDownMs), static_cast<unsigned>(kDefaultRampDownStep),
        static_cast<unsigned>(kThrottleMax), static_cast<unsigned>(kDefaultMaxAgeMs),
        static_cast<unsigned long long>(kStallMinFrames),
        static_cast<unsigned long long>(SafetyLimits{}.stall_ms),
        static_cast<double>(SafetyLimits{}.temp_limit_c),
        static_cast<double>(SafetyLimits{}.current_limit_a),
        static_cast<unsigned long long>(SafetyLimits{}.fault_hold_ms),
        static_cast<unsigned long long>(SafetyLimits{}.alive_ms));
}

}  // namespace

int main(int argc, char** argv) {
    std::string iface;
    std::uint32_t bitrate = 1000000;
    std::uint64_t period_us = kDefaultPeriodUs;
    std::uint64_t watchdog_us = 0;
    unsigned rt_priority = 0;
    std::uint32_t max_age_ms = kDefaultMaxAgeMs;
    std::uint32_t ramp_up_ms = kDefaultRampUpMs;
    std::uint32_t ramp_up_step = kDefaultRampUpStep;
    std::uint32_t ramp_down_ms = kDefaultRampDownMs;
    std::uint32_t ramp_down_step = kDefaultRampDownStep;
    SafetyLimits safety;
    std::vector<std::uint32_t> addresses;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--iface") == 0 && i + 1 < argc) {
            iface = argv[++i];
        } else if (std::strcmp(argv[i], "--bitrate") == 0 && i + 1 < argc) {
            bitrate = static_cast<std::uint32_t>(std::strtoul(argv[++i], nullptr, 10));
        } else if (std::strcmp(argv[i], "--period-us") == 0 && i + 1 < argc) {
            period_us = std::strtoull(argv[++i], nullptr, 10);
        } else if (std::strcmp(argv[i], "--watchdog-us") == 0 && i + 1 < argc) {
            watchdog_us = std::strtoull(argv[++i], nullptr, 10);
        } else if (std::strcmp(argv[i], "--no-watchdog") == 0) {
            watchdog_us = 0;
        } else if (std::strcmp(argv[i], "--max-age-ms") == 0 && i + 1 < argc) {
            max_age_ms = static_cast<std::uint32_t>(std::strtoul(argv[++i], nullptr, 10));
        } else if (std::strcmp(argv[i], "--stall-ms") == 0 && i + 1 < argc) {
            safety.stall_ms = std::strtoull(argv[++i], nullptr, 10);
        } else if (std::strcmp(argv[i], "--temp-limit-c") == 0 && i + 1 < argc) {
            safety.temp_limit_c = std::strtof(argv[++i], nullptr);
        } else if (std::strcmp(argv[i], "--current-limit-a") == 0 && i + 1 < argc) {
            safety.current_limit_a = std::strtof(argv[++i], nullptr);
        } else if (std::strcmp(argv[i], "--fault-hold-ms") == 0 && i + 1 < argc) {
            safety.fault_hold_ms = std::strtoull(argv[++i], nullptr, 10);
        } else if (std::strcmp(argv[i], "--alive-ms") == 0 && i + 1 < argc) {
            safety.alive_ms = std::strtoull(argv[++i], nullptr, 10);
        } else if (std::strcmp(argv[i], "--no-safety") == 0) {
            safety = SafetyLimits{0, 0.0F, 0.0F, 0, 0};
        } else if (std::strcmp(argv[i], "--rt-priority") == 0 && i + 1 < argc) {
            rt_priority = static_cast<unsigned>(std::strtoul(argv[++i], nullptr, 10));
        } else if (std::strcmp(argv[i], "--ramp-up-ms") == 0 && i + 1 < argc) {
            ramp_up_ms = static_cast<std::uint32_t>(std::strtoul(argv[++i], nullptr, 10));
        } else if (std::strcmp(argv[i], "--ramp-up-step") == 0 && i + 1 < argc) {
            ramp_up_step = static_cast<std::uint32_t>(std::strtoul(argv[++i], nullptr, 10));
        } else if (std::strcmp(argv[i], "--ramp-down-ms") == 0 && i + 1 < argc) {
            ramp_down_ms = static_cast<std::uint32_t>(std::strtoul(argv[++i], nullptr, 10));
        } else if (std::strcmp(argv[i], "--ramp-down-step") == 0 && i + 1 < argc) {
            ramp_down_step = static_cast<std::uint32_t>(std::strtoul(argv[++i], nullptr, 10));
        } else if (std::strcmp(argv[i], "--address") == 0 && i + 1 < argc) {
            addresses.push_back(static_cast<std::uint32_t>(std::strtoul(argv[++i], nullptr, 10)));
        } else {
            Usage(argv[0]);
            return 2;
        }
    }
    if (iface.empty() || addresses.empty() || period_us == 0 || ramp_up_ms == 0 ||
        ramp_down_ms == 0 || max_age_ms == 0) {
        Usage(argv[0]);
        return 2;
    }
    // 400Hz 重发要求进程按时醒来。板子上跑重负载时普通优先级会被挂起几百毫秒，
    // 电调那边先判油门丢失，看起来就像"链路不稳"。要长期跑就给个实时优先级。
    if (rt_priority != 0) {
        struct sched_param param {};
        param.sched_priority = static_cast<int>(rt_priority > 99U ? 99U : rt_priority);
        if (sched_setscheduler(0, SCHED_FIFO, &param) != 0) {
            std::printf("  警告：切实时优先级失败（errno %d：%s），仍用普通优先级\n", errno,
                        std::strerror(errno));
        } else {
            std::printf("  已切到 SCHED_FIFO 优先级 %d：避免被板子上的重负载挂起\n",
                        param.sched_priority);
        }
    }
    // 把"每 N 毫秒变多少"折算成"每秒变多少"，斜坡按时间推进。
    const std::uint64_t up_per_s = 1000ULL * ramp_up_step / ramp_up_ms;
    const std::uint64_t down_per_s = 1000ULL * ramp_down_step / ramp_down_ms;

    km3::BusEndpoint endpoint;
    endpoint.logical = "bench";
    endpoint.device = iface;
    endpoint.baudrate = bitrate;
    endpoint.protocol = "raw";
    km3::SocketCanDevice can(endpoint);
    const auto opened = can.Open();
    if (!opened.ok()) {
        std::fprintf(stderr, "打开 %s 失败（接口名或权限问题，台架不置链路）\n", iface.c_str());
        return 2;
    }

    const auto registration = km3::drivers::x6_plus::Registration();
    const auto boot = MakeBootId();
    std::uint64_t now_us = NowUs();
    std::vector<Axis> axes;
    for (std::size_t i = 0; i < addresses.size(); ++i) {
        Axis axis;
        axis.config = std::make_unique<km3::DriverInstance>();
        axis.config->instance_id = static_cast<km3::driver::InstanceId>(i + 1);
        axis.config->runtime_id = "bench";
        axis.config->inventory_id = "bench";
        axis.config->model = registration.factory.model;
        axis.config->bus = endpoint.logical;
        axis.config->address = addresses[i];
        axis.config->limits.max_percent = 100.0F;
        axis.config->limits.max_climb_speed_mps = 0.0F;
        axis.config->limits_present = true;
        axis.config->stop_policy_approved = true;
        axis.config->max_age_ms = max_age_ms;
        axis.config->completion_basis = km3::driver::CompletionBasis::WriteAck;

        const km3::driver::DriverInstanceConfig view{
            axis.config->instance_id, axis.config->runtime_id.c_str(), axis.config->model.c_str(),
            axis.config->bus.c_str(), axis.config->address};
        km3::driver::DriverFactoryContext context{axis.config.get(), boot, &can, nullptr, &now_us};
        auto created = registration.factory.create(view, context);
        if (!created.ok()) {
            std::fprintf(stderr, "创建实例 %u 失败（地址 %u）：检查通道号 1..4 与节点号\n",
                         static_cast<unsigned>(axis.config->instance_id), axis.config->address);
            return 3;
        }
        axis.driver = created.value();
        axes.push_back(std::move(axis));
    }

    std::vector<km3::CanFilter> filters;
    for (const auto& axis : axes) {
        for (const auto& filter : registration.can_filters(*axis.driver)) {
            filters.push_back(filter);
        }
    }
    can.SetFilters(filters);

    // 整组的唯一下发点：与整机 Tick 挂的是同一个类型、同一份实现。
    // 建在这里（而不是让驱动自己 Tick）是因为台架就是这条总线的 owner，
    // 两条路径不会同时发帧。绑定之后驱动的 Submit/RequestStop 只登记整组目标。
    km3::drivers::x6_plus::runtime::BusIssuer::Config issuer_config{};
    issuer_config.source_node_id = km3::drivers::x6_plus::kControllerSourceNodeId;
    issuer_config.period_us = static_cast<std::uint32_t>(period_us);
    for (std::size_t i = 0; i < km3::drivers::x6_plus::kChannelCount; ++i) {
        issuer_config.axes[i].max_raw = kThrottleMax;
        issuer_config.axes[i].up_per_s = static_cast<std::uint32_t>(up_per_s);
        issuer_config.axes[i].down_per_s = static_cast<std::uint32_t>(down_per_s);
    }
    km3::drivers::x6_plus::runtime::BusIssuer issuer(endpoint.logical.c_str(), &can,
                                                     issuer_config);
    if (!issuer.Attached()) {
        std::fprintf(stderr, "建总线发射点失败（槽位用尽？）：台架无法按整组同步下发\n");
        return 3;
    }
    for (auto& axis : axes) {
        const auto bound = issuer.Bind(*static_cast<PropulsionFanDriver*>(axis.driver));
        if (!bound.ok()) {
            std::fprintf(stderr, "实例 %u 绑定到总线发射点失败（通道重复？）\n",
                         static_cast<unsigned>(axis.config->instance_id));
            return 3;
        }
    }
    GroupState group;

    std::printf(
        "台架就绪：%s @ %u，%zu 个实例，重发周期 %llu us（%llu Hz），"
        "遥测看门狗 %llu ms，新鲜度窗口 %u ms；\n"
        "  缓起 %u/%u ms（约 %llu/s）、缓停 %u/%u ms（约 %llu/s）；"
        "**当前只读，不会给油门，也一帧不发**。\n"
        "  整组同步：%zu 个通道听同一个目标、由同一条帧带走、按同一斜率同时到零；\n"
        "  没有「只给某一侧」的命令。\n"
        "命令 arm [秒] 授权 | raw <0..%u> [秒] | stop | snap | quit\n"
        "  快照里的「他帧」是非本实例的帧（对侧节点/别人的上报），不是总线丢包；\n"
        "  「拒」是 Submit 被拒（结果环满或总线忙）。上报慢于新鲜度窗口时快照会一直「过期」。\n",
        iface.c_str(), bitrate, axes.size(), static_cast<unsigned long long>(period_us),
        static_cast<unsigned long long>(1000000ULL / period_us),
        static_cast<unsigned long long>(watchdog_us / 1000ULL), static_cast<unsigned>(max_age_ms),
        static_cast<unsigned>(ramp_up_step), static_cast<unsigned>(ramp_up_ms),
        static_cast<unsigned long long>(1000ULL * ramp_up_step / ramp_up_ms),
        static_cast<unsigned>(ramp_down_step), static_cast<unsigned>(ramp_down_ms),
        static_cast<unsigned long long>(1000ULL * ramp_down_step / ramp_down_ms), axes.size(),
        static_cast<unsigned>(kThrottleMax));
    std::printf("  安全兜底：一帧都发不出去超过 %llu ms / 温度 %.0f℃ / 电流 %.0fA /"
                " 故障位持续 %llu ms / 温流 %llu ms 没更新，"
                "任一触发就整组缓停并解除授权（0 表示该项关闭，--no-safety 全关）。\n",
                static_cast<unsigned long long>(safety.stall_ms),
                static_cast<double>(safety.temp_limit_c),
                static_cast<double>(safety.current_limit_a),
                static_cast<unsigned long long>(safety.fault_hold_ms),
                static_cast<unsigned long long>(safety.alive_ms));

    // Ctrl-C / SIGTERM 都走归零路径：高油门下只靠 ESC 超时保护不可接受。
    std::signal(SIGINT, OnStopSignal);
    std::signal(SIGTERM, OnStopSignal);

    // 授权状态：armed 为假表示只读；armed_until_us 为 0 表示授权不自动到期。
    bool armed = false;
    std::uint64_t armed_until_us = 0;
    bool running = true;
    std::uint64_t next_print_us = NowUs() + 1000000;
    // 按源节点统计上报帧，见 FrameTally 的说明；下标就是节点号
    std::array<FrameTally, 128> tally{};
    // 每个节点最近一次 MSG2 的时刻。温度/电流只在这之后 alive_ms 内采信：
    // 快照的采样时刻是"各字段里最旧的一条"，MSG1 极稀时会把它整体拉成过期，
    // 用它判温流是否还新鲜会永远判不过。
    std::array<std::uint64_t, 128> node_status2_us{};
    std::uint64_t other_frames = 0;
    // 上一轮循环的时钟与"挂起提示"的限频时刻：进程被调度挂起时要能说明白，
    // 否则一段"自己没跑"的空洞会被当成链路断了。
    std::uint64_t prev_loop_us = 0;
    std::uint64_t next_hang_print_us = 0;
    std::uint64_t max_loop_gap_us = 0;
    // 安全兜底：动作永远是"整组缓停 + 解除授权"，绝不停单台
    bool trip_latched = false;
    auto TripAll = [&](const char* reason) {
        if (!(group.holding && group.command_raw != 0)) {
            return;  // 本来就在零油门，不存在"该停没停"的问题，也不打印刷屏
        }
        std::printf("  安全兜底：%s；整组一起缓停归零并解除授权。\n"
                    "  查清原因后重新 arm 才会再给油门（本台架不做单台停机）。\n"
                    "  查链路：ip -d -s link show <接口> 看 can state 与 error-warn / "
                    "error-pass / bus-off 的增量（累计值本身没意义）；\n"
                    "  发不出去时内核报 errno 105/11/100（队列满/暂不可用/接口down），"
                    "那是结果不是原因。\n",
                    reason);
        RampDownGroup(issuer, axes, group, period_us, 300000);
        armed = false;
        armed_until_us = 0;
        trip_latched = true;
        group.consecutive_rejects = 0;
        group.first_fail_us = 0;
        for (auto& axis : axes) {
            axis.fault_since_us = 0;
        }
    };
    while (running) {
        if (g_stop_signal != 0) {
            std::printf("\n  收到退出信号，先归零再退出\n");
            break;
        }
        for (int drained = 0; drained < 64; ++drained) {
            auto frame = can.Receive(0);
            if (!frame.ok()) {
                break;
            }
            // 先点数再交给驱动：驱动只认本实例的帧，"电调报了但我们解不出"必须在这里看得见
            const km3::CanFrame& wire = frame.value();
            if (wire.extended) {
                const std::uint16_t type = static_cast<std::uint16_t>((wire.id >> 8U) & 0xFFFFU);
                const std::uint8_t node = static_cast<std::uint8_t>(wire.id & 0x7FU);
                if (type == kMsgStatus1) {
                    ++tally[node].status1;
                } else if (type == kMsgStatus2) {
                    ++tally[node].status2;
                    if (node < node_status2_us.size()) {
                        node_status2_us[node] = NowUs();
                    }
                } else if (type == kMsgStatus3) {
                    ++tally[node].status3;
                } else {
                    ++other_frames;
                }
            } else {
                // 11bit 标准帧不该出现在这条总线上；出现就计数，不当噪声吞掉
                ++other_frames;
            }
            if (wire.fd) {
                continue;
            }
            for (auto& axis : axes) {
                registration.receive_can(*axis.driver, wire);
            }
        }

        // 等到最早的到点时刻：重发周期或 5ms，取小者。用 ppoll 才有微秒级精度，
        // 旧的 poll(20ms) 把重发拖到 25-50Hz，正是"给油后一顿一顿"的来源。
        now_us = NowUs();
        // 进程被调度挂起时这一轮与上一轮会差出几百毫秒：那不是链路断了，是我们自己没跑。
        // 台架判链路降级必须能区分这两种，否则一卡就把油门停掉。
        // 只有"本该每 2.5ms 发一帧"时这个间隔才有意义：缓停与零位保持本来就是同步阻塞的
        // （缓停 500ms + 零位 300ms ≈ 805ms），把那段算成"被挂起"会把真正的链路问题淹掉。
        bool any_holding = group.holding;
        if (any_holding && prev_loop_us != 0 && now_us > prev_loop_us) {
            const std::uint64_t loop_gap = now_us - prev_loop_us;
            if (loop_gap > max_loop_gap_us) {
                max_loop_gap_us = loop_gap;
            }
            if (loop_gap >= 50000ULL && now_us >= next_hang_print_us) {
                next_hang_print_us = now_us + 5000000ULL;
                std::printf("  提示：本进程被调度挂起约 %llu ms（不是链路问题，"
                            "这段时间的断发不计入链路判据；板子上跑重负载时会偶发）\n",
                            static_cast<unsigned long long>(loop_gap / 1000ULL));
            }
        }
        prev_loop_us = now_us;
        // 必须比周期问得更勤：节拍由发射点按 period_us 卡，没到点 Pump 返回 due=false 不发帧，
        // 所以问勤一点不会多发。反过来"正好按周期醒一次"是错的——循环自身还有几十微秒开销，
        // 每一轮都必然晚到一点，4~13 帧/秒就这么丢在开销里（实测 387/s）。按 1ms 醒交给节拍门，
        // 实测回到 400/s。
        const std::uint64_t wait_us =
            group.holding ? std::min<std::uint64_t>(period_us, 1000) : 5000;
        struct pollfd input {
            0, POLLIN, 0
        };
        struct timespec timeout {
            static_cast<time_t>(wait_us / 1000000ULL),
                static_cast<long>((wait_us % 1000000ULL) * 1000ULL)
        };
        if (ppoll(&input, 1, &timeout, nullptr) > 0 && (input.revents & POLLIN) != 0) {
            char line[128] = {};
            if (std::fgets(line, sizeof line, stdin) == nullptr) {
                running = false;
                break;
            }
            now_us = NowUs();
            const bool in_window = armed && (armed_until_us == 0 || now_us < armed_until_us);
            if (std::strncmp(line, "arm", 3) == 0) {
                unsigned seconds = 0;
                armed = true;
                // 重新授权即重新起算：安全兜底的闩锁与连续失败计数都清掉
                trip_latched = false;
                group.consecutive_rejects = 0;
                group.first_fail_us = 0;
                // 断发计时从授权这一刻起算：授权后一帧都发不出去也要能判出来
                group.last_sent_us = now_us;
                group.max_gap_us = 0;
                for (auto& axis : axes) {
                    axis.fault_since_us = 0;
                    axis.warned_no_temp = false;
                }
                if (std::sscanf(line + 3, "%u", &seconds) == 1 && seconds != 0) {
                    armed_until_us = now_us + static_cast<std::uint64_t>(seconds) * 1000000ULL;
                    std::printf("  已授权 %u 秒：到期自动归零并回到只读\n", seconds);
                } else {
                    // 不给秒数：授权一直有效，油门保持到新命令或 stop 为止。
                    armed_until_us = 0;
                    std::printf("  已授权：一直有效，直到 stop 或 quit\n");
                }
            } else if (std::strncmp(line, "raw ", 4) == 0) {
                unsigned raw_value = 0;
                unsigned hold_seconds = 0;
                const int parsed = std::sscanf(line + 4, "%u %u", &raw_value, &hold_seconds);
                if (parsed < 1) {
                    std::printf("  用法：raw <0..%u> [保持秒数]\n",
                                static_cast<unsigned>(kThrottleMax));
                } else if (raw_value > kThrottleMax) {
                    std::printf("  原始油门须在 0..%u\n", static_cast<unsigned>(kThrottleMax));
                } else if (raw_value != 0 && !in_window) {
                    // 默认只读：没有显式授权就一帧油门都不发。零油门是安全方向，不拦。
                    std::printf("  未授权，未发帧。先输入 arm 再用 raw\n");
                } else {
                    // 整组只有一个目标：这一条命令同时作用于两侧，台架没有"只给某一侧"的入口
                    const std::uint32_t from = issuer.WireRaw(0);
                    group.holding = true;
                    group.command_raw = static_cast<std::uint16_t>(raw_value);
                    group.held_until_us =
                        hold_seconds == 0
                            ? 0
                            : now_us + static_cast<std::uint64_t>(hold_seconds) * 1000000ULL;
                    // 断发计时从这条命令起算，否则"arm 之后隔了半分钟才给油"会被算成断发
                    group.last_sent_us = now_us;
                    SubmitGroup(can, axes, group, group.command_raw, now_us);
                    for (const auto& axis : axes) {
                        PrintCommand(axis, group.command_raw);
                    }
                    // 命令值立即生效，但真正发出去的值要按斜率爬过去，这里先把要爬多久说清楚
                    const std::uint32_t gap =
                        from > raw_value ? from - raw_value : raw_value - from;
                    const std::uint64_t per_s = raw_value >= from
                                                    ? 1000ULL * ramp_up_step / ramp_up_ms
                                                    : 1000ULL * ramp_down_step / ramp_down_ms;
                    std::printf(
                        "  缓%s：当前 raw %u -> 整组命令 raw %u，约 %llu ms 到位\n",
                        raw_value >= from ? "起" : "停", static_cast<unsigned>(from), raw_value,
                        static_cast<unsigned long long>(per_s != 0 ? gap * 1000ULL / per_s : 0ULL));
                    if (hold_seconds == 0) {
                        std::printf("  整组按 raw %u 一直保持%s，直到新命令或 stop\n", raw_value,
                                    raw_value == 0 ? "（零油门待机）" : "");
                    } else {
                        std::printf("  整组按 raw %u 保持 %u 秒，到时自动缓停\n", raw_value,
                                    hold_seconds);
                    }
                }
            } else if (std::strncmp(line, "stop", 4) == 0) {
                // 归零是安全方向，不需要授权。整组一起按下降斜率缓停到零，不停单台。
                for (const auto& axis : axes) {
                    const std::uint16_t wire = issuer.WireRaw(axis.channel());
                    if (wire != 0) {
                        std::printf("  通道 CH%u 缓停：raw %u -> 0（两路一起）\n",
                                    static_cast<unsigned>(axis.channel() + 1U),
                                    static_cast<unsigned>(wire));
                    }
                }
                RampDownGroup(issuer, axes, group, period_us, 300000);
            } else if (std::strncmp(line, "snap", 4) == 0) {
                for (const auto& axis : axes) {
                    PrintSnapshot(axis, issuer, group, now_us);
                }
            } else if (std::strncmp(line, "quit", 4) == 0) {
                running = false;
            } else {
                std::printf("  命令：arm [秒] | raw <0..%u> [秒] | stop | snap | quit%s\n",
                            static_cast<unsigned>(kThrottleMax),
                            in_window ? "（已授权）" : "（只读）");
            }
        }

        now_us = NowUs();
        // 只有显式给了秒数的授权才到期：到点归零并回到只读，避免"授权过了油门还挂着"。
        if (armed_until_us != 0 && now_us >= armed_until_us) {
            armed = false;
            armed_until_us = 0;
            if (group.holding && group.command_raw != 0) {
                // 要停就整组一起停：只停一台、让另一台自己跑，是最危险的状态
                RampDownGroup(issuer, axes, group, period_us, 300000);
                std::printf("  授权到期，整组已缓停归零\n");
            }
            std::printf("  授权已到期，回到只读\n");
        }
        // 保持到时限：整组共用一个目标与一个时限，到点就整组一起缓停，不留一台在转。
        if (group.holding && group.held_until_us != 0 && now_us >= group.held_until_us) {
            RampDownGroup(issuer, axes, group, period_us, 300000);
            std::printf("  保持到时限，整组已缓停归零\n");
        }
        // 只读时不发帧：没 arm 过就一帧都不打扰总线。持有目标时按发射点的节拍推进。
        if (group.holding) {
            PumpGroup(issuer, group, now_us);
        }
        for (auto& axis : axes) {
            DrainResults(axis);
        }
        // 链路降级要两个条件同时成立：连续被拒的次数够多（说明真的在尝试、真的发不出去）
        // 且这一串失败持续够久。只看时间会被"进程被挂起"骗到——那一秒我们根本没发帧；
        // 只看被拒帧数又会被 ENOBUFS（队列瞬时满）骗到。两个都要，才判"油门送不到"。
        if (safety.stall_ms != 0 && !trip_latched && group.holding &&
            group.first_fail_us != 0) {
            if (group.consecutive_rejects >= kStallMinFrames &&
                now_us - group.first_fail_us >= safety.stall_ms * 1000ULL) {
                // 把"连续多少帧、持续多久、最近一次断发多久、底层 errno"一次说清：
                // 只有这几项能区分"队列瞬时满"、"总线无应答"与"进程没在跑"。
                char reason[240] = {};
                const std::uint64_t gap_us =
                    (group.last_sent_us != 0 && now_us > group.last_sent_us)
                        ? now_us - group.last_sent_us
                        : 0;
                const int system_error = can.LastSystemError();
                std::snprintf(reason, sizeof reason,
                              "整组连续 %llu 帧下发失败、已持续 %llu ms，"
                              "距上一帧成功下发 %llu ms（errno %d：%s）——"
                              "总线无应答或持续出错，油门已无法保证送到",
                              static_cast<unsigned long long>(group.consecutive_rejects),
                              static_cast<unsigned long long>(
                                  (now_us - group.first_fail_us) / 1000ULL),
                              static_cast<unsigned long long>(gap_us / 1000ULL), system_error,
                              system_error != 0 ? std::strerror(system_error) : "无系统错误");
                TripAll(reason);
            }
        }

        if (now_us >= next_print_us) {
            const char* slow_reason = nullptr;
            // 一帧带走两侧，所以"实发/被拒"是整组一份，两条快照行显示的是同一组数
            group.rate_hz = group.sent_in_window;
            for (auto& axis : axes) {
                PrintSnapshot(axis, issuer, group, now_us);
                // 看门狗默认关闭。启用时只认"本来有遥测、后来没了"，这里只负责刷新时刻
                km3::driver::DriverSnapshot probe{};
                const bool read_ok =
                    axis.driver->ReadSnapshot(axis.config->instance_id, probe).ok();
                if (read_ok && probe.validity == km3::driver::Validity::Valid) {
                    axis.last_valid_us = now_us;
                    axis.ever_valid = true;
                }
                // 温度/电流既不挂在 Valid 上，也不挂在整份快照的"新鲜度"上：快照的采样时刻
                // 取各字段里最旧的一条，MSG1 极稀（实测这台电调根本不发）时会把整份快照拉成
                // 过期，用它判就永远判不过。这里直接看本节点 MSG2 还在不在来。
                const std::size_t node = static_cast<std::size_t>(axis.config->address & 0x7FU);
                const bool alive = safety.alive_ms != 0 && node < node_status2_us.size() &&
                                   node_status2_us[node] != 0 &&
                                   now_us - node_status2_us[node] <= safety.alive_ms * 1000ULL;
                if (read_ok && alive) {
                    if (safety.temp_limit_c > 0.0F &&
                        HasField(probe.measured_fields, km3::driver::ValueField::TemperatureC) &&
                        probe.measured.temperature_c >= safety.temp_limit_c) {
                        slow_reason = "电调上报温度超过上限";
                    }
                    if (safety.current_limit_a > 0.0F &&
                        HasField(probe.measured_fields, km3::driver::ValueField::CurrentA) &&
                        probe.measured.current_a >= safety.current_limit_a) {
                        slow_reason = "母线电流超过上限";
                    }
                }
                // 温流拿不到时必须说出来：静默不判等于没有这道兜底
                const bool temp_check_on =
                    safety.temp_limit_c > 0.0F || safety.current_limit_a > 0.0F;
                if (temp_check_on && !alive && group.holding && group.command_raw != 0 &&
                    !axis.warned_no_temp) {
                    std::printf("  提示：实例 %u 的节点 %zu 已经 %llu ms 没收到 MSG2，"
                                "温度/电流兜底对它不生效\n",
                                static_cast<unsigned>(axis.config->instance_id), node,
                                static_cast<unsigned long long>(safety.alive_ms));
                    axis.warned_no_temp = true;
                }
                if (read_ok && probe.validity == km3::driver::Validity::Fault) {
                    if (axis.fault_since_us == 0) {
                        axis.fault_since_us = now_us;
                    }
                    if (safety.fault_hold_ms != 0 &&
                        now_us - axis.fault_since_us >= safety.fault_hold_ms * 1000ULL) {
                        slow_reason = "电调持续报故障位（Status 有异常位）";
                    }
                } else {
                    axis.fault_since_us = 0;
                }
            }
            // 被拒是"油门没保持住"最容易被误判成驱动的问题，这里把底层 errno 一并露出
            if (group.rejected_in_window != 0) {
                const int system_error = can.LastSystemError();
                std::printf("  整组本秒被拒 %llu 帧，最近系统 errno %d：%s\n",
                            static_cast<unsigned long long>(group.rejected_in_window),
                            system_error,
                            system_error != 0 ? std::strerror(system_error) : "无系统错误");
            }
            group.sent_in_window = 0;
            group.rejected_in_window = 0;
            if (slow_reason != nullptr) {
                TripAll(slow_reason);
            }
            // 电调在报什么、多快：上报慢于 max-age 时上面的快照会一直「过期」，这里给出原因
            std::printf("  本秒收帧：");
            bool any_report = false;
            for (std::size_t node = 1; node < tally.size(); ++node) {
                const FrameTally& item = tally[node];
                if (item.status1 == 0 && item.status2 == 0 && item.status3 == 0) {
                    continue;
                }
                any_report = true;
                std::printf("节点%zu MSG1=%llu MSG2=%llu MSG3=%llu  ", node,
                            static_cast<unsigned long long>(item.status1),
                            static_cast<unsigned long long>(item.status2),
                            static_cast<unsigned long long>(item.status3));
            }
            if (other_frames != 0) {
                std::printf("其它帧=%llu  ", static_cast<unsigned long long>(other_frames));
            }
            if (!any_report && other_frames == 0) {
                std::printf("一帧都没收到（查电调供电、CAN-H/CAN-L、120Ω 终端、接口对不对）");
            }
            std::printf("\n");
            tally.fill(FrameTally{});
            other_frames = 0;
            // 进程本身卡了多久：这一段里的"断发"不是链路问题，必须和链路故障分开看
            if (max_loop_gap_us >= 20000ULL) {
                std::printf("  本窗口进程最长卡顿 %llu ms（卡顿期间的断发不算链路故障）\n",
                            static_cast<unsigned long long>(max_loop_gap_us / 1000ULL));
            }
            max_loop_gap_us = 0;
            // 全部轴收集完再统一动作：遍历中停机只会停掉一台，另一台继续转更危险
            if (watchdog_us != 0) {
                bool trip = false;
                for (const auto& axis : axes) {
                    if (axis.ever_valid && group.holding && group.command_raw != 0 &&
                        now_us - axis.last_valid_us > watchdog_us) {
                        trip = true;
                    }
                }
                if (trip) {
                    std::printf("  遥测断流超过看门狗时限，整组一起缓停归零（不再盲发油门）\n");
                    RampDownGroup(issuer, axes, group, period_us, 300000);
                    armed = false;
                    armed_until_us = 0;
                }
            }
            next_print_us = now_us + 1000000;
        }
    }

    // 退出前不是"发一帧零油门就走"：ESC 的丢失超时太长，高油门下不能靠它兜底，
    // 而且直接阶跃归零等于硬停机，所以整组一起按缓停斜率降下来。
    RampDownGroup(issuer, axes, group, period_us, 600000);
    for (auto& axis : axes) {
        registration.factory.destroy(axis.driver);
        axis.driver = nullptr;
    }
    can.Close();
    return 0;
}
