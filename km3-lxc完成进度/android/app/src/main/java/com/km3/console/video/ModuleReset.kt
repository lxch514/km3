/**
 * @file ModuleReset.kt
 * @brief 第二次按 L2 想恢复控制时的复位条件：油门、爬绳器自锁档、毛刷档位都回到停止位才算复位完成。
 * @hardware H30、G30 遥控器，Android
 * @note 纯 Kotlin 数据，不引用 Android，可直接在 JVM 单测里驱动。
 */
package com.km3.console.video

/** 油门低于该值才算回零，与旋钮 50 一档的步长对齐。 */
const val RESET_THROTTLE_MAX = 100

/**
 * 复位判定要求的三类输入读数，一帧一份。
 *
 * @param throttle 左旋钮换算出的油门，0..8000，null 表示这一帧没读到
 * @param climbUp 爬绳器 R1 自锁档是否还压着
 * @param climbDown 爬绳器 R2 自锁档是否还压着
 * @param brushNeutral 毛刷 CH6 是否已回到中位
 */
data class ModuleResetConditions(
    val throttle: Int?,
    val climbUp: Boolean,
    val climbDown: Boolean,
    val brushNeutral: Boolean,
) {

    /** 左旋钮油门回零；读不到旋钮一律算没回零。 */
    val throttleReset: Boolean get() = throttle != null && throttle < RESET_THROTTLE_MAX

    /** 爬绳器两个自锁档都已松开。 */
    val climbReset: Boolean get() = !climbUp && !climbDown

    /** 三项同时成立才解除弹窗、恢复控制。 */
    val satisfied: Boolean get() = throttleReset && climbReset && brushNeutral

    /** 一行读数，留在日志里判断到底还差哪一项。 */
    fun describe(): String =
        "油门=${throttle ?: -1} 上升=$climbUp 下降=$climbDown 毛刷回中=$brushNeutral"
}
