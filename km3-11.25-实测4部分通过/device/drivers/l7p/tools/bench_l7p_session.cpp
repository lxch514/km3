/**
 * @file    bench_l7p_session.cpp
 * @brief   L7P 台架会话实现：菜单、只读门禁、运动门禁与退出前停止
 *
 * @hardware
 *   型号：雷赛 L7P 系列交流伺服
 *   ID  ：0x02（站号，P05.31）
 *   波特率：9600
 *   通信协议：Modbus RTU (8N1)
 *
 * @note
 *   - 只读模式（缺任一开关）不会调用 RequestStop，也不会放行强制失能，因此不产生 FC06 写帧。
 *   - 运动命令仍要经过驱动预检与反馈确认，台架不替代驱动做判定。
 *   - 驱动拿不到停止确认时只打印警告并提示断电，退出路径不做直连写。
 *   - 运动票据以"执行未确认"收场时自动补发一次停止，避免伺服留在使能状态。
 */

#include "bench_l7p_session.hpp"

#include <poll.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iostream>

#include "km3/error_code.hpp"
#include "l7p_registers.hpp"

namespace km3::drivers::l7p::bench {
namespace {

std::uint64_t NowUs() {
    using namespace std::chrono;
    return static_cast<std::uint64_t>(
        duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count());
}

// 抱闸探针的保持上限：伺服锁定在 0 速，抱闸若未释放就是长时间堵转，不能给太大。
constexpr unsigned kProbeMaxSeconds = 120;

const char* PhaseName(driver::Phase phase) {
    using driver::Phase;
    switch (phase) {
    case Phase::Accepted: return "已受理";
    case Phase::Sent: return "已发送";
    case Phase::Confirmed: return "已确认";
    case Phase::Failed: return "已失败";
    case Phase::Unknown: return "执行未确认";
    default: return "未知";
    }
}

const char* ValidityName(driver::Validity validity) {
    using driver::Validity;
    switch (validity) {
    case Validity::Valid: return "有效";
    case Validity::Stale: return "过期";
    case Validity::Missing: return "无样本";
    case Validity::Fault: return "故障";
    case Validity::Unsupported: return "不支持";
    default: return "未知";
    }
}

bool ReadNumber(const std::string& text, double& out) {
    errno = 0;
    char* end = nullptr;
    const double value = std::strtod(text.c_str(), &end);
    if (errno != 0 || end != text.c_str() + text.size() || text.empty()) return false;
    out = value;
    return true;
}

// P0B.35 是高字在前的 32 位有符号数，单位 0.1 rpm。
std::int32_t JoinSignedWords(const std::uint16_t* words) {
    const std::uint32_t bits =
        (static_cast<std::uint32_t>(words[0]) << 16U) | static_cast<std::uint32_t>(words[1]);
    return static_cast<std::int32_t>(bits);
}

const char* BitName(bool set) {
    return set ? "有效" : "无效";
}

// 真正能被受理的上限：max_rpm 与「最大爬升速度换算出的 rpm」取小者。
// 只提示 max_rpm 会让操作者输一个必然被驱动以 EInvalidRequest 拒绝的数。
double SpeedLimitRpm(const L7pConfig& config) {
    const double by_speed =
        config.limits.max_climb_speed_mps * 60.0 / config.metres_per_motor_revolution;
    const double by_rpm = static_cast<double>(config.max_rpm);
    return by_speed < by_rpm ? by_speed : by_rpm;
}

}  // namespace

Session::Session(ClimbDriver& driver, IRs485Device& serial, const L7pConfig& config,
                 SessionOptions options, std::istream& in, std::ostream& out,
                 const volatile std::sig_atomic_t& quit_flag)
    : driver_(driver),
      serial_(serial),
      config_(config),
      options_(options),
      in_(in),
      out_(out),
      quit_(quit_flag),
      interactive_(&in == &std::cin) {}

void Session::PrintMenu() {
    out_ << "\n===== L7P 爬绳器台架"
         << (MotionAllowed() ? "" : "（只读：缺 --allow-motion 或 --stop-policy-approved）") << " =====\n"
         << "  1) 快照与状态位\n"
         << "  2) 只读巡检（直连读关键寄存器）\n"
         << "  3) 向上运行\n"
         << "  4) 向下运行\n"
         << "  5) 停止\n"
         << "  6) 强制失能（直连写，绕过驱动；停不下来时用）\n"
         << "  7) 抱闸探针（只使能不下转速，保持秒数自定；诊断 DO3）\n"
         << "  0) 退出\n"
         << "选择: ";
    out_.flush();
}

void Session::PumpEvents() {
    for (int i = 0; i < 4; ++i) {
        auto event = driver_.PollResult();
        if (!event.ok()) {
            // ENotFound 表示本次只推进了一笔总线事务、没有事件产生，属空闲采样的常态。
            // 一次完整样本要读 4 个块，所以必须继续轮转，不能当成故障退出。
            if (event.code() == ErrorCode::ENotFound) continue;
            break;
        }
        const auto& value = event.value();
        out_ << "票据 " << value.ticket << " " << PhaseName(value.phase);
        if (value.error != ErrorCode::Ok)
            out_ << "（错误码 " << static_cast<int>(value.error) << " "
                 << ToString(value.error) << "）";
        out_ << "\n";
        // 运动票据以"执行未确认"收场时，伺服可能还使能着；这里走合法停止通道补一次，
        // 不再用直连写（直连写没过离线回归，串口 poison 后也写不出去）。
        if (MotionAllowed() && value.phase == driver::Phase::Unknown &&
            value.ticket != stop_ticket_ && !auto_stop_issued_) {
            auto_stop_issued_ = true;
            out_ << "  未确认，自动补发一次停止请求\n";
            auto stop = driver_.RequestStop(
                {config_.instance_id, driver::StopReason::Shutdown, NowUs() + options_.deadline_us});
            if (stop.ok())
                stop_ticket_ = stop.value();
            else
                out_ << "  ★ 停止请求被拒（错误码 " << static_cast<int>(stop.code()) << " "
                     << ToString(stop.code()) << "），请立即断电\n";
        }
    }
}

Session::ReadResult Session::ReadLine(std::string& line) {
    if (interactive_) {
        pollfd input{0, POLLIN, 0};
        if (poll(&input, 1, 0) <= 0) {
            usleep(2000);
            return ReadResult::NoInput;
        }
    }
    if (!std::getline(in_, line)) return ReadResult::Eof;
    while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
    return ReadResult::Line;
}

bool Session::SubmitRpm(double magnitude_rpm, bool up) {
    if (!MotionAllowed()) {
        out_ << "拒绝：运动未放开，需要 --allow-motion 与 --stop-policy-approved\n";
        return false;
    }
    const double limit = SpeedLimitRpm(config_);
    if (magnitude_rpm < 1 || magnitude_rpm > limit) {
        out_ << "转速需在 1.." << static_cast<long>(limit) << " rpm 之间（受 max_climb_speed_mps="
             << config_.limits.max_climb_speed_mps << " m/s 与每转 "
             << config_.metres_per_motor_revolution << " m 换算限制）\n";
        return false;
    }
    driver::DriverCommand command{};
    command.instance_id = config_.instance_id;
    command.operation = driver::Operation::Climb;
    command.deadline_mono_us = NowUs() + options_.deadline_us;
    command.payload.kind = driver::PayloadKind::Climb;
    command.payload.value =
        static_cast<float>(magnitude_rpm * config_.metres_per_motor_revolution / 60.0);
    command.payload.direction = up ? driver::Direction::Up : driver::Direction::Down;
    command.payload.enabled = false;
    command.payload.channel = 0;
    auto ticket = driver_.Submit(command);
    if (ticket.ok()) {
        commanded_ = true;
        auto_stop_issued_ = false;
        out_ << "已受理票据 " << ticket.value() << "：" << (up ? "向上" : "向下") << " "
             << static_cast<long>(magnitude_rpm) << " rpm\n";
        return true;
    }
    out_ << "被拒（错误码 " << static_cast<int>(ticket.code()) << " "
         << ToString(ticket.code()) << "）\n";
    return false;
}

void Session::HandleSpeed(const std::string& line) {
    expecting_speed_ = false;
    // 0 / q 一律当取消：0 不是合法转速，输入它的人多半是想退出这次输入。
    if (line == "0" || line == "q" || line == "quit") {
        out_ << "已取消，未下发任何命令\n";
        PrintMenu();
        return;
    }
    double rpm = 0;
    if (!ReadNumber(line, rpm) || !std::isfinite(rpm)) {
        out_ << "转速格式不对，已取消，未下发任何命令\n";
        PrintMenu();
        return;
    }
    if (!SubmitRpm(std::fabs(rpm), speed_up_)) PrintMenu();
}

void Session::StopFromMenu() {
    // 只读模式没有运动授权，也不得发停止写帧。
    if (!MotionAllowed()) {
        out_ << "拒绝：只读模式不发停止写帧；需要 --allow-motion 与 --stop-policy-approved\n";
        return;
    }
    auto ticket = driver_.RequestStop(
        {config_.instance_id, driver::StopReason::Shutdown, NowUs() + options_.deadline_us});
    if (ticket.ok()) {
        stop_ticket_ = ticket.value();
        out_ << "停止已受理票据 " << ticket.value() << "\n";
    } else
        out_ << "停止被拒（错误码 " << static_cast<int>(ticket.code()) << " "
             << ToString(ticket.code()) << "）\n  可按 6 强制失能\n";
}

void Session::HandleProbeSeconds(const std::string& line) {
    expecting_probe_seconds_ = false;
    if (line == "0" || line == "q" || line == "quit") {
        out_ << "已取消，未使能\n";
        PrintMenu();
        return;
    }
    double seconds = 0;
    if (!ReadNumber(line, seconds) || !std::isfinite(seconds)) {
        out_ << "秒数格式不对，已取消，未使能\n";
        PrintMenu();
        return;
    }
    if (seconds < 1 || seconds > kProbeMaxSeconds) {
        out_ << "保持秒数需在 1.." << kProbeMaxSeconds << " 之间，已取消，未使能\n";
        PrintMenu();
        return;
    }
    BrakeProbe(static_cast<unsigned>(seconds));
    PrintMenu();
}

void Session::HandleMenu(const std::string& line) {
    if (line == "1") {
        const auto diag = driver_.Diagnostics();
        driver::DriverSnapshot snapshot{};
        const auto read = driver_.ReadSnapshot(config_.instance_id, snapshot);
        const bool read_ok = read.ok();
        const double measured_rpm =
            read_ok ? static_cast<double>(snapshot.measured.speed_mps) * 60.0 /
                          config_.metres_per_motor_revolution
                    : 0.0;
        const double target_rpm =
            read_ok ? static_cast<double>(snapshot.target.speed_mps) * 60.0 /
                          config_.metres_per_motor_revolution
                    : 0.0;
        out_ << "快照: ";
        if (!read_ok)
            out_ << "读取失败（错误码 " << static_cast<int>(read.code()) << " "
                 << ToString(read.code()) << "）";
        else
            out_ << ValidityName(snapshot.validity);
        out_ << " 实际=" << static_cast<long>(measured_rpm) << " rpm 目标="
             << static_cast<long>(target_rpm) << " rpm 使能="
             << (read_ok && snapshot.measured.enabled ? "是" : "否")
             << " 序号=" << (read_ok ? snapshot.sample_seq : 0ULL) << " 报警=0x"
             << std::hex << diag.alarm << std::dec;
        // 样本自身的失效原因（通信失败、过期、报警）也带码，别只看"有效/无效"。
        if (read_ok && snapshot.error != ErrorCode::Ok)
            out_ << " 样本错误=" << static_cast<int>(snapshot.error) << " "
                 << ToString(snapshot.error);
        out_ << "\n";
        out_ << "原始位: 状态=0x" << std::hex << diag.state << " 物理输入=0x"
             << (diag.physical_inputs & 0xFFU) << " 物理输出=0x"
             << (diag.physical_outputs & 0xFFU) << " 虚拟输入=0x" << (diag.virtual_io & 0xFFU)
             << std::dec << " 电机实测=" << (static_cast<double>(diag.speed_tenths_rpm) / 10.0)
             << " rpm\n";
    } else if (line == "2") {
        DumpRegisters();
    } else if (line == "6") {
        if (!MotionAllowed()) {
            out_ << "拒绝：只读模式不发写帧；需要 --allow-motion 与 --stop-policy-approved\n";
        } else {
            ForceDisable("手动强制失能");
        }
    } else if (line == "7") {
        if (!MotionAllowed()) {
            out_ << "拒绝：只读模式不发写帧；需要 --allow-motion 与 --stop-policy-approved\n";
        } else {
            expecting_probe_seconds_ = true;
            out_ << "输入保持秒数 (1.." << kProbeMaxSeconds
                 << "，回车取消；伺服锁定在 0 速，太长会发热): ";
            out_.flush();
            return;  // 这一行是提示，不重印菜单
        }
    } else if (line == "3" || line == "4") {
        speed_up_ = line == "3";
        if (!MotionAllowed()) {
            out_ << "拒绝：运动未放开，需要 --allow-motion 与 --stop-policy-approved\n";
        } else {
            expecting_speed_ = true;
            out_ << "输入目标转速 (rpm，1.." << static_cast<long>(SpeedLimitRpm(config_))
                 << "，回车取消): ";
            out_.flush();
            return;  // 这一行是提示，不重印菜单
        }
    } else if (line == "5") {
        StopFromMenu();
    } else if (line == "0" || line == "q" || line == "quit") {
        exit_requested_ = true;
    } else {
        out_ << "没有这个选项：" << line << "\n";
    }
    if (!exit_requested_) PrintMenu();
}

void Session::DumpRegisters() {
    std::uint16_t run[3]{};
    std::uint16_t io[2]{};
    std::uint16_t speed[2]{};
    std::uint16_t virtual_io = 0;
    std::uint16_t target = 0;
    std::uint16_t ramp_up = 0;
    std::uint16_t ramp_down = 0;
    std::uint16_t stop_mode = 0;
    const auto read = [&](std::uint16_t address, std::uint16_t count,
                          std::uint16_t* out) -> bool {
        auto result = serial_.ModbusRead(config_.slave, ModbusFunction::ReadHoldingRegisters,
                                         address, count);
        if (!result.ok()) {
            out_ << "  读 0x" << std::hex << address << std::dec << " 失败（错误码 "
                 << static_cast<int>(result.code()) << " " << ToString(result.code()) << "）\n";
            return false;
        }
        for (std::uint16_t i = 0; i < count; ++i) out[i] = result.value().registers[i];
        return true;
    };
    const bool read_ok = read(reg::kAlarm, reg::kStateBlockCount, run) &&
                         read(reg::kPhysicalInputs, reg::kIoBlockCount, io) &&
                         read(reg::kFilteredSpeed, reg::kSpeedBlockCount, speed) &&
                         read(reg::kVirtualIo, 1, &virtual_io) &&
                         read(reg::kTargetRpm, 1, &target) &&
                         read(reg::kAccel, 1, &ramp_up) &&
                         read(reg::kDecel, 1, &ramp_down) &&
                         read(reg::kStopMode, 1, &stop_mode);
    if (!read_ok) {
        out_ << "  巡检中断：上面的错误码是链路问题，先查接线与电源\n";
        return;
    }
    const auto bit = static_cast<std::uint16_t>(1U << config_.servo_on_di_index);
    out_ << "  报警码 P0B.03=0x" << std::hex << run[0] << "  不旋转原因 P0B.04=0x" << run[1]
         << std::dec << "\n";
    out_ << "  状态 P0B.05=0x" << std::hex << run[2] << std::dec << "（"
         << ((run[2] & reg::kReady) ? "RDY " : "") << ((run[2] & reg::kRun) ? "RUN " : "")
         << ((run[2] & reg::kFault) ? "ERR" : "") << "）\n";
    out_ << "  输入电平 P0B.17=0x" << std::hex << io[0] << std::dec << "  SRV-ON(DI"
         << (config_.servo_on_di_index + 1) << ")=" << BitName((io[0] & bit) != 0) << "\n";
    out_ << "  输出电平 P0B.18=0x" << std::hex << io[1] << std::dec << "  BRK-OFF(DO3)="
         << BitName((io[1] & reg::kBrakeReleased) != 0) << "\n";
    out_ << "  虚拟输入 P00.26=0x" << std::hex << virtual_io << std::dec << "  SRV-ON(DI"
         << (config_.servo_on_di_index + 1) << ")=" << BitName((virtual_io & bit) != 0) << "\n";
    out_ << "  目标转速 P03.04=" << static_cast<std::int16_t>(target) << " rpm  实测转速 P0B.35="
         << (static_cast<double>(JoinSignedWords(speed)) / 10.0) << " rpm\n";
    out_ << "  加速 P03.12=" << ramp_up << "  减速 P03.13=" << ramp_down
         << "  ms/1000rpm  断使能停止模式 P05.06=" << stop_mode << "\n";
}

bool Session::ForceDisable(const char* reason) {
    out_ << "强制失能（" << reason << "）：直连串口写，不经驱动内部客户端\n";
    const auto write = [&](std::uint16_t address, std::uint16_t value) -> bool {
        auto result = serial_.ModbusWrite(config_.slave, ModbusFunction::WriteSingleRegister,
                                          address, {value});
        if (!result.ok()) {
            out_ << "  写 0x" << std::hex << address << std::dec << " 失败（错误码 "
                 << static_cast<int>(result.code()) << " " << ToString(result.code()) << "）\n";
            return false;
        }
        return true;
    };
    const auto read = [&](std::uint16_t address, std::uint16_t count,
                          std::uint16_t* out) -> bool {
        auto result = serial_.ModbusRead(config_.slave, ModbusFunction::ReadHoldingRegisters,
                                         address, count);
        if (!result.ok()) return false;
        for (std::uint16_t i = 0; i < count; ++i) out[i] = result.value().registers[i];
        return true;
    };
    // 先清目标速度：让伺服按自身减速时间降到零，再断使能不会带速冲击抱闸。
    const bool zero_ok = write(reg::kTargetRpm, 0);
    usleep(400000);
    std::uint16_t virtual_io = 0;
    bool disable_ok = false;
    if (read(reg::kVirtualIo, 1, &virtual_io)) {
        const auto cleared = static_cast<std::uint16_t>(
            virtual_io & ~(1U << config_.servo_on_di_index));
        disable_ok = write(reg::kVirtualIo, cleared);
    } else {
        // 读不到掩码就不写：清零会连带清掉别的虚拟输入位，不能拿它当兜底。
        out_ << "  读不到虚拟输入掩码，未清 SRV-ON 位（避免连带清掉其它虚拟输入）\n"
             << "  ★ 伺服可能仍处于使能状态，请立即断电确认\n";
        return false;
    }
    usleep(400000);
    std::uint16_t run[3]{};
    std::uint16_t io[2]{};
    std::uint16_t speed[2]{};
    if (!read(reg::kAlarm, reg::kStateBlockCount, run) ||
        !read(reg::kPhysicalInputs, reg::kIoBlockCount, io) ||
        !read(reg::kFilteredSpeed, reg::kSpeedBlockCount, speed)) {
        out_ << "  写已发出但读回失败，无法确认伺服状态\n"
             << "  ★ 伺服可能仍处于使能状态，请立即断电确认\n";
        return false;
    }
    const double rpm = static_cast<double>(JoinSignedWords(speed)) / 10.0;
    const bool stopped = std::abs(rpm) <= config_.stopped_tolerance_rpm &&
                         !(run[2] & reg::kRun) && !(io[1] & reg::kBrakeReleased);
    out_ << "  读回：速度 " << rpm << " rpm  状态=0x" << std::hex << run[2] << " 输出=0x"
         << io[1] << std::dec << "  报警=0x" << std::hex << run[0] << std::dec << "\n";
    if (!zero_ok || !disable_ok) out_ << "  有写入未被应答，见上面的错误码\n";
    if (stopped) {
        out_ << "  读回条件满足：速度近零、RUN 落下、DO3 已释放\n"
             << "  注意：DO3 只是驱动器输出寄存器状态，不证明机械抱闸已咬住\n";
    } else {
        out_ << "  ★ 仍未确认停住，请立即断电，不要靠本程序退出去停\n";
    }
    return stopped;
}

bool Session::BrakeProbe(unsigned hold_seconds) {
    out_ << "抱闸探针（诊断）：只置 SRV-ON 位、不下转速，保持 " << hold_seconds
         << " 秒后自动撤使能\n"
         << "  它只回答一个问题：伺服使能后 DO3(BRK-OFF) 有没有从无效变成有效\n\n"
         << "  ★ 看到\"使能中，现在量电压\"那行起，在倒计时内量这三处：\n"
         << "    1) 继电器 13-14（线圈）：约 24V = 线圈已得电\n"
         << "    2) 电机 BRK1-BRK2（等于 8 对 24V-）：约 24V = 抱闸已释放\n"
         << "    3) CN1 的 DO3+(5脚) 对 DO3-(3脚)：量到 0V 是正常的，别当故障\n"
         << "  ⚠ 跨 12-8 量会读到 24V，那是触点断开时电压表经抱闸线圈成回路，\n"
         << "    不代表吸合。判吸合只能看 13-14 有电压、8 对 24V- 有电压。\n"
         << "  ⚠ DO3 是无源光耦输出，只当开关用；线圈必须串在 24V 回路里才会得电。\n";
    const auto write = [&](std::uint16_t address, std::uint16_t value) -> bool {
        auto result = serial_.ModbusWrite(config_.slave, ModbusFunction::WriteSingleRegister,
                                          address, {value});
        if (!result.ok()) {
            out_ << "  写 0x" << std::hex << address << std::dec << " 失败（错误码 "
                 << static_cast<int>(result.code()) << " " << ToString(result.code()) << "）\n";
            return false;
        }
        return true;
    };
    const auto read = [&](std::uint16_t address, std::uint16_t count,
                          std::uint16_t* out) -> bool {
        auto result = serial_.ModbusRead(config_.slave, ModbusFunction::ReadHoldingRegisters,
                                         address, count);
        if (!result.ok()) return false;
        for (std::uint16_t i = 0; i < count; ++i) out[i] = result.value().registers[i];
        return true;
    };
    const auto bit = static_cast<std::uint16_t>(1U << config_.servo_on_di_index);
    std::uint16_t virtual_io = 0;
    std::uint16_t io[2]{};
    if (!read(reg::kVirtualIo, 1, &virtual_io) ||
        !read(reg::kPhysicalInputs, reg::kIoBlockCount, io)) {
        out_ << "  读虚拟输入或输出电平失败，探针中止，未使能\n";
        return false;
    }
    const bool brake_before = (io[1] & reg::kBrakeReleased) != 0;
    out_ << "  使能前：P0B.18=0x" << std::hex << io[1] << std::dec
         << "  BRK-OFF(DO3)=" << BitName(brake_before) << "\n";
    // 先把目标清零，避免上一轮遗留目标在使能瞬间被带起来。
    if (!write(reg::kTargetRpm, 0)) {
        out_ << "  目标清零失败，探针中止，未使能\n";
        return false;
    }
    if (!write(reg::kVirtualIo, static_cast<std::uint16_t>(virtual_io | bit))) {
        out_ << "  写 SRV-ON 位失败，未使能\n";
        return false;
    }
    // DO3 要等伺服进使能态才动作，立刻读会读到"还没释放"，白等一个错误的结论。
    usleep(300000);
    std::uint16_t run[3]{};
    std::uint16_t after[2]{};
    const bool read_state = read(reg::kAlarm, reg::kStateBlockCount, run);
    const bool read_io = read(reg::kPhysicalInputs, reg::kIoBlockCount, after);
    if (read_state && read_io)
        out_ << "  使能后：状态 P0B.05=0x" << std::hex << run[2] << std::dec << "（"
             << ((run[2] & reg::kReady) ? "RDY " : "") << ((run[2] & reg::kRun) ? "RUN " : "")
             << ((run[2] & reg::kFault) ? "ERR" : "") << "）"
             << "  输出 P0B.18=0x" << std::hex << after[1] << std::dec
             << "  BRK-OFF(DO3)=" << BitName((after[1] & reg::kBrakeReleased) != 0)
             << "  报警=0x" << std::hex << run[0] << std::dec << "\n";
    out_ << "  使能中，现在量电压；倒计时结束会自动撤使能\n";
    out_.flush();
    for (unsigned left = hold_seconds; left > 0; --left) {
        if (left == hold_seconds || left % 5U == 0U || left <= 3U) {
            out_ << "  保持中，剩余 " << left << " 秒\n";
            out_.flush();
        }
        usleep(1000000);
    }
    // 保持末尾再读一次：确认整个窗口内 DO3 没有掉，而不是只在开头动了一下。
    const bool tail_ok = read(reg::kPhysicalInputs, reg::kIoBlockCount, after);
    // 无论读回是否成功，都要先把使能撤掉，不能把伺服留在通电状态。
    const bool restored = write(reg::kVirtualIo, virtual_io);
    const bool readback = read_state && read_io && tail_ok;
    if (!readback) {
        out_ << "  使能后读回失败；已按原掩码撤使能（"
             << (restored ? "写入被应答" : "写入未被应答，请断电确认") << "）\n";
        return false;
    }
    const bool brake_after = (after[1] & reg::kBrakeReleased) != 0;
    out_ << "  保持结束：输出 P0B.18=0x" << std::hex << after[1] << std::dec
         << "  BRK-OFF(DO3)=" << BitName(brake_after) << "\n";
    out_ << "  已撤使能（"
         << (restored ? "写入被应答" : "写入未被应答，请立即断电确认") << "）\n";
    if (brake_after && !brake_before) {
        out_ << "  判定：DO3 会随使能动作 → 伺服侧正常，驱动无问题\n"
             << "  若抱闸仍不释放，按顺序查：\n"
             << "    ① 13-14 有没有 24V：没有就是线圈没串进 24V 回路\n"
             << "       应为 24V+ → 13(A1)、14(A2) → CN1 5脚(DO3+)、CN1 3脚 → 24V-\n"
             << "    ② 12-8 触点通不通：13-14 有电压但 BRK 没电 = 触点或底座坏\n"
             << "    ③ 都正常 = 抱闸机械侧（气隙、摩擦片、整流块）\n";
        return true;
    }
    if (!brake_after) {
        out_ << "  判定：使能后 DO3 仍为无效 → 伺服没有输出 BRK-OFF\n"
             << "  查三处：P04.12 功能码是否=3、P0B.05 是否有 ERR、DO3 的电气接法是否少了一路 24V\n";
        return false;
    }
    out_ << "  判定：使能前 DO3 就已经有效，本次无法区分时序，请先断电再复测\n";
    return false;
}

void Session::StopOnExit() {
    // 只读或本次没下发过运动命令：退出路径不产生任何写帧。
    if (!MotionAllowed() || !commanded_) return;
    auto stop = driver_.RequestStop(
        {config_.instance_id, driver::StopReason::Shutdown, NowUs() + options_.deadline_us});
    if (stop.ok()) stop_ticket_ = stop.value();
    bool confirmed = false;
    for (int i = 0; i < 400; ++i) {
        auto event = driver_.PollResult();
        if (event.ok()) {
            const auto& value = event.value();
            out_ << "票据 " << value.ticket << " " << PhaseName(value.phase);
            if (value.error != ErrorCode::Ok)
                out_ << "（错误码 " << static_cast<int>(value.error) << " "
                     << ToString(value.error) << "）";
            out_ << "\n";
            if (value.phase == driver::Phase::Confirmed) {
                confirmed = true;
                break;
            }
            if (value.phase == driver::Phase::Unknown || value.phase == driver::Phase::Failed)
                break;
        }
        usleep(2000);
    }
    // 退出路径只做提示，不做直连写：直连写没经过离线回归，且串口 poison 后同样写不出去，
    // 不能拿它当已验证的故障安全措施。停机兜底由操作者按菜单 6 显式执行。
    if (!confirmed) {
        out_ << "  ★ 停止未确认：伺服可能仍处于使能状态\n"
             << "  ★ 请断电确认；下次退出前先按 5 停止，仍未确认再按 6 强制失能\n";
    }
}

int Session::Run() {
    PrintMenu();
    std::string line;
    while (!quit_ && !exit_requested_) {
        PumpEvents();
        const auto result = ReadLine(line);
        if (result == ReadResult::Eof) break;
        if (result == ReadResult::NoInput) continue;
        if (line.empty()) {
            // 等转速时按回车就是取消：不能只重印菜单了事，
            // 否则下一行（比如按 1 想看快照）会被当成转速提交，电机就动了。
            if (expecting_speed_) {
                expecting_speed_ = false;
                out_ << "已取消，未下发任何命令\n";
            } else if (expecting_probe_seconds_) {
                expecting_probe_seconds_ = false;
                out_ << "已取消，未使能\n";
            }
            PrintMenu();
            continue;
        }
        if (expecting_speed_)
            HandleSpeed(line);
        else if (expecting_probe_seconds_)
            HandleProbeSeconds(line);
        else
            HandleMenu(line);
        line.clear();
    }
    StopOnExit();
    out_ << "台架退出\n";
    return 0;
}

}  // namespace km3::drivers::l7p::bench
