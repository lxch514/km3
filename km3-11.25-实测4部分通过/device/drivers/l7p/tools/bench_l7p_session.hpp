/**
 * @file    bench_l7p_session.hpp
 * @brief   L7P 台架会话：菜单循环、只读与运动门禁、退出前停止
 *
 * @hardware
 *   型号：雷赛 L7P 系列交流伺服
 *   ID  ：0x02（站号，P05.31）
 *   波特率：9600
 *   通信协议：Modbus RTU (8N1)
 *
 * @note
 *   - 运动与停止只调用驱动公开入口；直连写只出现在"强制失能"这一个显式菜单项里。
 *   - 运动要同时满足 --allow-motion 与 --stop-policy-approved 两个显式开关。
 *   - 只读模式下不产生任何 RequestStop，也不给强制失能放行，所以不会有 FC06 写帧。
 *   - 退出路径不做直连写，只提示；停机兜底要操作者显式按菜单 6。
 *   - 运动票据以"执行未确认"收场时，自动补发一次停止请求（走 RequestStop，不走直连写）。
 *   - 菜单 7 是抱闸探针：只置使能位不下转速，保持秒数由操作者输入，用来区分
 *     "伺服没输出 DO3"与"继电器/线圈问题"。
 *   - 会话逻辑独立于 main，便于用 PTY 做"只读零写"回归测试。
 */

#pragma once

#include <csignal>
#include <cstdint>
#include <iosfwd>
#include <string>

#include "l7p_config.hpp"
#include "l7p_driver.hpp"

namespace km3::drivers::l7p::bench {

// 台架开关：两个都给，运动才真正放开。
struct SessionOptions {
    bool motion_enabled = false;        // --allow-motion
    bool stop_policy_approved = false;  // --stop-policy-approved
    std::uint64_t deadline_us = 5000000;
};

class Session {
public:
    Session(ClimbDriver& driver, IRs485Device& serial, const L7pConfig& config,
            SessionOptions options, std::istream& in, std::ostream& out,
            const volatile std::sig_atomic_t& quit_flag);

    // 跑会话直到菜单退出或 EOF，返回进程退出码。
    int Run();

    // 运动是否放开：两个开关缺一不可。
    bool MotionAllowed() const noexcept {
        return options_.motion_enabled && options_.stop_policy_approved;
    }

private:
    enum class ReadResult { NoInput, Eof, Line };

    void PrintMenu();
    void PumpEvents();
    ReadResult ReadLine(std::string& line);
    void HandleMenu(const std::string& line);
    void HandleSpeed(const std::string& line);
    // 抱闸探针的保持秒数输入；0 或回车取消。
    void HandleProbeSeconds(const std::string& line);
    // 受理成功返回 true；被拒返回 false，由调用方重印菜单。
    bool SubmitRpm(double magnitude_rpm, bool up);
    void StopFromMenu();
    void StopOnExit();
    // 直连读关键寄存器：不经过驱动内部客户端，故障后仍能看清伺服原始状态。
    void DumpRegisters();
    // 直连写做安全停机：清目标速度再清 SRV-ON 虚拟位，确认停住返回 true。
    bool ForceDisable(const char* reason);
    // 抱闸探针：只置使能位、保持指定秒数、不下转速，随即撤使能。
    bool BrakeProbe(unsigned hold_seconds);

    ClimbDriver& driver_;
    IRs485Device& serial_;
    const L7pConfig& config_;
    const SessionOptions options_;
    std::istream& in_;
    std::ostream& out_;
    const volatile std::sig_atomic_t& quit_;
    const bool interactive_;  // 标准输入才做非阻塞等待，测试用流直接读

    bool expecting_speed_ = false;
    bool expecting_probe_seconds_ = false;
    bool speed_up_ = true;
    bool exit_requested_ = false;
    bool commanded_ = false;  // 本次会话是否真的下发过运动命令
    driver::CommandTicket stop_ticket_ = 0;
    bool auto_stop_issued_ = false;  // 一次失败只自动补发一次停止
};

}  // namespace km3::drivers::l7p::bench
