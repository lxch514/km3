/**
 * @file    bus_issuer_registry.hpp
 * @brief   按逻辑总线名托管唯一的周期发射点，供各实例在整机路径上共用
 *
 * @hardware
 *   型号：好盈 HW-UAVCAN ESC，协议手册 B04.1.12；RawCommand=20100 为广播帧
 *   端口：由调用方注入的 ICanDevice，本模块只按逻辑总线名索引
 *
 * @note
 *   - 一条总线只能有一个下发点，否则又回到"两侧各发一帧、永远差一帧"的老问题；
 *     同一名字第二次取到的是同一个对象，引用计数在归还时递减。
 *   - 存储是编译期固定的槽位，创建走 placement new：拿得到、拿不到都不分配内存，
 *     可以在驱动 Tick 里调用而不破坏"固定预算、不得分配"的约定。
 *   - 本模块不建线程、不 sleep、不发帧；推进仍由调用方的周期点（Pump）驱动。
 */
#pragma once

#include "bus_issuer.hpp"

namespace km3::drivers::x6_plus::runtime {

/**
 * 取该逻辑总线的发射点：第一次调用创建并返回，之后返回同一个对象并递增引用。
 * 创建失败（总线槽位用尽、名字过长）返回 nullptr，调用方须退回直发路径。
 */
BusIssuer* AcquireIssuer(const char* bus_name, ICanDevice* can, const BusIssuer::Config& config);

/** 归还发射点；最后一个引用释放时析构，并把总线共享状态还回去 */
void ReleaseIssuer(BusIssuer* issuer);

/** 当前托管的发射点数量；仅供诊断与测试 */
std::size_t IssuerCount() noexcept;

}  // namespace km3::drivers::x6_plus::runtime
