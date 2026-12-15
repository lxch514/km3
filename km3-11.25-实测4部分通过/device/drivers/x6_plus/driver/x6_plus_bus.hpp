/**
 * @file    x6_plus_bus.hpp
 * @brief   同一逻辑总线上各实例共享的组帧状态与访问入口
 *
 * @note
 *   - RawCommand 是广播帧，多路油门装在同一个负载里，所以组帧状态必须按总线共享：
 *     单侧下发要带上另一侧当前值，否则会把对侧清成零油门。
 *   - `channels` 只在**发送成功之后**更新：发送失败的候选值不得留在这里，
 *     否则它会被对侧的下一次广播顺带带出去，成了"没送达却生效"。
 *   - `periodic` 为真表示这条总线已交给周期发射模块：实例只登记业务目标，
 *     由那一处每周期组一帧、只发一次，两侧才可能落在同一帧里。
 *   - 整组业务目标与停车请求放在这里而不是放在发射点里：同一帧带两侧，目标本来就只有一个，
 *     放在总线上任何一侧的命令都能落到整组，也不必让实例去认"谁是发射点"。
 *   - 组级状态（绑定/就绪位图、停止锁存、故障停机请求）也在这里：两台风扇是一个推进单元，
 *     "整组能不能动"本来就不是单个实例的私有判断。
 *   - 本头只给本驱动内部使用，不对外暴露；实例的创建与销毁入口在 registration 里。
 */
#pragma once

#include <atomic>
#include <cstdint>

#include "x6_plus_protocol.hpp"

namespace km3::drivers::x6_plus {

/** 整组进入停止锁存的原因；只用于诊断与上层展示，不参与判据 */
enum class GroupStopReason : std::uint8_t {
    None = 0,       // 未锁存
    Requested = 1,  // 任一侧调用了 RequestStop（正常停车）
    HardStop = 2,   // 急停 / 通信失效
    Stall = 3,      // 单侧失转：有实质油门而转速长期起不来
    Offline = 4,    // 单侧遥测掉线
};

/** 一条逻辑总线上的组帧状态：各路油门与 transfer id 由该总线上的所有实例共用 */
struct BusFrameState {
    bool used = false;
    char name[32] = {};
    int refs = 0;
    std::atomic_flag guard = ATOMIC_FLAG_INIT;
    /** 最近一次**发送成功**的各路油门；失败过的候选值不进这里 */
    std::uint16_t channels[kChannelCount] = {};
    std::uint8_t transfer_id = 0;
    /** 已交给周期发射模块：实例的 Submit 只登记目标，不再自己发帧 */
    bool periodic = false;
    /** 整组业务目标：这一组推进风扇只认一个数，任一侧下发都写这里 */
    std::uint16_t group_target = 0;
    bool has_group_target = false;
    /** 整组缓降请求：任一侧请求停止即置位，由唯一发射点按"同时到零"折算 */
    bool group_stop_requested = false;
    /** 已绑定实例的通道位图；整组是否齐备按它判断 */
    std::uint8_t bound_mask = 0;
    /** 身份与遥测都就绪的通道位图：由各实例在收到新鲜遥测时置位、超时由周期点清位 */
    std::uint8_t ready_mask = 0;
    /**
     * 组级停止锁存：一旦置位，任何非零油门命令都被拒绝，**不能被另一侧的新命令清掉**。
     * 只有显式的组级复位（驱动 ReleaseGroupStopLatch）能解除，且要求整组已到零。
     */
    bool group_stop_latched = false;
    GroupStopReason stop_reason = GroupStopReason::None;
    /** 整组故障停机请求：任一实例判到失转/掉线就置位，由唯一发射点执行整组缓降 */
    bool group_fault_stop_requested = false;
};

/** 整组由装桨的哪几路组成（CH1、CH2）：本模块只用这两路，CH3/CH4 恒为零 */
inline constexpr std::uint8_t kGroupMask = (1U << 2U) - 1U;

/** 按逻辑总线名取共享状态，首次获取时初始化；名额用尽返回 nullptr */
BusFrameState* AcquireBus(const char* name);
/** 归还共享状态，最后一个引用释放时清零内容 */
void ReleaseBus(BusFrameState* bus);
/** 总线级自旋锁：只保证组帧与一次 Send 的原子性，取不到即失败，不无限等待 */
bool LockBus(BusFrameState& bus) noexcept;
void UnlockBus(BusFrameState& bus) noexcept;
/** 取当前 transfer id 并自增，用于帧尾的传输序号 */
std::uint8_t NextTransferId(BusFrameState& bus) noexcept;
/** 该名字的总线是否已被某个周期发射点接管；没这个名字返回 false */
bool BusIsPeriodic(const char* name);

}  // namespace km3::drivers::x6_plus
