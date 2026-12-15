/**
 * @file    x6_plus_config.hpp
 * @brief   推进风扇驱动的集中配置：帧周期、油门斜率、上限、确认容差与新鲜度阈值
 *
 * @hardware
 *   型号：好盈无刷动力系统 ESC，协议手册 B04.1.12
 *   总线：经典 CAN 2.0B，29bit 扩展帧；位速率由 HAL 按配置打开，驱动不决定
 *
 * @note
 *   - 驱动与周期发射模块只从本文件取常数，不在各处另写一份，避免台架与整机口径漂移。
 *   - 标注"待核定"的项是驱动侧单方结论，整机接入前须由框架侧书面确认；
 *     确认后只改本文件，不改调用点。
 *   - 本文件只放编译期常量，不持有任何运行状态。
 */
#pragma once

#include <cstddef>
#include <cstdint>

#include "x6_plus_protocol.hpp"

namespace km3::drivers::x6_plus {

/* ==== 帧与定时 ==== */

/** RawCommand 的周期：手册 P19 的 2.5ms/400Hz。周期给大了 ESC 判油门丢失，表现为一顿一顿 */
inline constexpr std::uint32_t kRawCommandPeriodUs = 2500;
/** 本端（控制器）在 HW-UAVCAN 上的 source node id；沿用旧示例，**待核定**，错值表现为发得出去但不响应 */
inline constexpr std::uint8_t kControllerSourceNodeId = 0x64;

/* ==== 油门整形 ==== */

/**
 * 默认缓起斜率：每 100ms 变 50 原始油门，即 500/s。
 * 0→5000 约 10 秒，满量程 8191 约 16.4 秒。档位口径与简易机示例一致（50/100ms）。
 */
inline constexpr std::uint32_t kDefaultUpRawPerSecond = 500;
/** 默认缓停斜率：同上，上下行同斜率 */
inline constexpr std::uint32_t kDefaultDownRawPerSecond = 500;

/* ==== 确认与新鲜度 ==== */

/** 反馈确认容差：满量程的 1%，覆盖 ESC 内部单位换算取整 */
inline constexpr std::uint16_t kReachedToleranceRaw =
    static_cast<std::uint16_t>(kThrottleMax / 100);
/**
 * 空闲 PWM 噪声门限：不发油门时电调回传的 PWM 计数不为零（实测两路 42~51 计数，
 * 约 0.5%~0.6% 满量程）。整机停稳判据要求实测油门严格为零，这点漂移会让"已停稳"
 * 永远不成立；实测值不超过满量程 1% 就按零上报。
 */
inline constexpr std::uint16_t kFeedbackPwmNoiseRaw =
    static_cast<std::uint16_t>(kThrottleMax / 100);
/** 遥测新鲜度上限的缺省值；实例配置里的 max_age_ms 优先 */
inline constexpr std::uint32_t kTelemetryMaxAgeMs = 500;
/** 周期发射连续这么多帧都没发出去，就把在等的票据如实判为失败，不让它悬着（8 帧约 20ms） */
inline constexpr std::uint32_t kMaxDroppedFramesBeforeFail = 8;

/* ==== 上电与停止的帧序 ==== */

/** 使能前先发多少帧零油门：ESC 必须在零油门下收到 Ready，才不会带着旧油门起飞 */
inline constexpr std::uint32_t kZeroFramesBeforeReady = 3;
/** 使能后再补多少帧零油门，让 ESC 稳定停在待机态 */
inline constexpr std::uint32_t kZeroFramesAfterReady = 3;
/** 失能（含退出/急停）前保持多少帧零油门 */
inline constexpr std::uint32_t kZeroFramesBeforeDisable = 3;
/**
 * 是否已获准由本驱动发 Ready 使能（显式上电策略）。
 * 已获准：上电后由整机 Tick 补一次使能序，之后停在零油门待命。
 */
inline constexpr bool kReadyEnableApproved = true;
/** 是否已获准在急停/退出时发 Ready 失能；广播失能会把同一总线上两台风扇一起停掉 */
inline constexpr bool kDisableApproved = false;

/* ==== 遥测故障判定 ==== */

/** 帧间隔低于此值即视为"过快"：正常 10Hz、合法最高 250Hz 都不会命中，只有固件卡死连发才命中 */
inline constexpr std::uint64_t kFastFrameUs = 2000;
/** 连续过快帧达到该数量（约 100ms）且载荷完全不变，才判为卡死 */
inline constexpr std::uint32_t kFastStreakLimit = 50;

/* ==== 整组就绪门与故障停机 ==== */

/**
 * 生产实例是否要求"整组就绪"才开放非零命令：两路都绑定，且两路都收到过新鲜遥测。
 * 只在整机路径（Tick 接管总线）生效；台架与离线用例走直发，不受这条约束。
 */
inline constexpr bool kRequireGroupReadyForMotion = true;

/**
 * 是否允许驱动自己判故障并停整组（失转 / 单侧遥测掉线）。
 * 停是安全方向，故缺省启用；真要关掉须由负责人书面决定后改这一位。
 */
inline constexpr bool kGroupFaultStopEnabled = true;

/** 判失转的最小油门：低于它不算"该转没转"（约 5% 满量程） */
inline constexpr std::uint16_t kStallMinRaw = 410;
/** 转速低于该值视为"没转起来"；电调 0 转速回报时留一点噪声余量 */
inline constexpr std::uint16_t kStallRpmThreshold = 60;
/**
 * 每次给油的启动宽限：从"下发值刚过零"到这段时间结束，一律不判失转。
 * 转子起转、油门还在斜坡上、电调刚收到使能都在这段里；第一次与第 N 次完全一致，
 * 不能因为"这台曾经转过"就跳过宽限。
 * 按缓起斜率取：默认 500/s 下 12 秒，覆盖的油门距离约 6000 原始（满量程的七成），
 * 与 4000/s 时代 1.5 秒覆盖的距离相同；宽限只推迟判定，不放过电调自报的堵转/油门丢失。
 */
inline constexpr std::uint64_t kStartGraceUs = 12000000;
/**
 * 失转要连续保持这么久才动作。按 MSG1 10Hz 算约 6 帧：
 * 太短会被启动瞬间（油门刚到、转子还没起转）误判，太长则停机不及时。启动宽限结束后才计时。
 */
inline constexpr std::uint64_t kStallConfirmUs = 600000;
/**
 * 回零待命的确认时间：整组下发值到零并保持这么久，普通停车与失转锁存自动回到待命，
 * 允许下一次给油重新起步。急停（HardStop）与掉线不走这条，只能显式复位。
 */
inline constexpr std::uint64_t kStandbyConfirmUs = 300000;

/**
 * 单侧遥测掉线判据：整组有非零目标时，本路连续这么久没有任何遥测就判该路掉线。
 * 取 1s 是为了跨过 MSG1 的 10Hz 上报与偶发丢帧，又不至于让另一台带着偏转推力转太久。
 */
inline constexpr std::uint64_t kAxisOfflineUs = 1000000;

/* ==== 总线资源 ==== */

/** 可同时托管的逻辑总线数量 */
inline constexpr std::size_t kBusSlotCount = 4;
/** 总线自旋锁的尝试上限：只在非实时线程使用，取不到即失败，不无限等待 */
inline constexpr int kLockSpins = 200000;

}  // namespace km3::drivers::x6_plus
