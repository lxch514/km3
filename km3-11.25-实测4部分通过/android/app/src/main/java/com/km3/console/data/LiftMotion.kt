/**
 * @file LiftMotion.kt
 * @brief 抬降长推语义与限位规则：按摇杆持续状态给出方向、速度与停止原因。
 * @hardware H30、G30 遥控器，Android
 * @note 纯 Kotlin 实现，不引用 Android，可直接在 JVM 单测里驱动。
 */
package com.km3.console.data

/** 估算用的单步时间上限，毫秒；避免暂停后一次跳很远。 */
private const val MAX_STEP_MS = 200L

/** 摇杆对某一轴的持续状态。 */
enum class LiftStick { IDLE, EXTEND, RETRACT }

/** 规划出的运动方向。 */
enum class LiftDirection { EXTEND, RETRACT, HOLD }

/** 停止原因，界面与日志用。 */
enum class LiftStopReason { NONE, STICK_RELEASED, REACHED_SETPOINT, NO_EFFECT, NO_SPEED }

/** 一次规划结果。 */
data class LiftMotion(val direction: LiftDirection, val speedRpm: Double, val reason: LiftStopReason)

/** 每根抬降轴的长推限位规划器。 */
class LiftMotionPlanner(private val nowMs: () -> Long = { System.currentTimeMillis() }) {

    /** 单轴状态：估算行程、上次时刻、上次位置与到点锁存。 */
    private class AxisTracker {
        var estimatedM = 0.0
        var lastMs: Long? = null
        var lastCurrent: Double? = null
        var latched = false

        // 清掉本轮判定依据，松手与速度缺失时用。
        fun clearRound() {
            lastCurrent = null
            latched = false
        }
    }

    private val trackers = LiftAxis.values().associateWith { AxisTracker() }

    // 按摇杆状态与设定规划这一拍的运动。
    fun update(
        axis: LiftAxis,
        stick: LiftStick,
        setting: LiftSetting,
        feedbackDistance: Double?,
    ): LiftMotion {
        val tracker = trackers.getValue(axis)
        val now = nowMs()
        val dtSec = tracker.lastMs?.let { (now - it).coerceIn(0L, MAX_STEP_MS) / 1000.0 } ?: 0.0
        tracker.lastMs = now

        // 速度没设，原地待机。
        if (setting.speedRpm <= 0.0) {
            tracker.clearRound()
            return LiftMotion(LiftDirection.HOLD, 0.0, LiftStopReason.NO_SPEED)
        }

        // 松手立即停，本轮判定从头开始。
        if (stick == LiftStick.IDLE) {
            tracker.clearRound()
            return LiftMotion(LiftDirection.HOLD, 0.0, LiftStopReason.STICK_RELEASED)
        }

        // 有反馈以反馈为准，同时把估算基准重置到反馈值。
        val current = if (feedbackDistance != null) {
            tracker.estimatedM = feedbackDistance
            feedbackDistance
        } else {
            tracker.estimatedM
        }

        // 已到过设定点且还没松手，保持停住。
        if (tracker.latched) {
            tracker.lastCurrent = current
            return LiftMotion(LiftDirection.HOLD, 0.0, LiftStopReason.REACHED_SETPOINT)
        }

        val target = setting.distanceM
        val motion = if (target == null) {
            LiftMotion(
                direction = if (stick == LiftStick.EXTEND) LiftDirection.EXTEND else LiftDirection.RETRACT,
                speedRpm = setting.speedRpm,
                reason = LiftStopReason.NONE,
            )
        } else {
            planToTarget(stick, target, current, setting.speedRpm, tracker)
        }

        // 按本次方向积分估算行程，停住时不推进；上限按本组行程取，机身 200 mm、毛刷与刮条 300 mm。
        if (motion.direction != LiftDirection.HOLD) {
            val step = setting.speedRpm * LiftRules.DISTANCE_PER_REV_M / 60.0 * dtSec
            val delta = if (motion.direction == LiftDirection.EXTEND) step else -step
            tracker.estimatedM = (tracker.estimatedM + delta).coerceIn(0.0, LiftRules.distanceMax(axis))
        }
        // 到达设定点后锁存到松手，设定被清空也不会继续走。
        if (motion.reason == LiftStopReason.REACHED_SETPOINT) tracker.latched = true
        tracker.lastCurrent = current
        return motion
    }

    // 设了目标时判能动能停：目标外侧才动，刚越过目标算到达。
    private fun planToTarget(
        stick: LiftStick,
        target: Double,
        current: Double,
        speedRpm: Double,
        tracker: AxisTracker,
    ): LiftMotion {
        val extending = stick == LiftStick.EXTEND
        val outside = if (extending) current < target else current > target
        if (outside) {
            return LiftMotion(
                direction = if (extending) LiftDirection.EXTEND else LiftDirection.RETRACT,
                speedRpm = speedRpm,
                reason = LiftStopReason.NONE,
            )
        }
        // 上一次还在目标外侧、这次到了，才算刚刚到达。
        val previous = tracker.lastCurrent
        val arrived = previous != null && if (extending) previous < target else previous > target
        return LiftMotion(
            direction = LiftDirection.HOLD,
            speedRpm = 0.0,
            reason = if (arrived) LiftStopReason.REACHED_SETPOINT else LiftStopReason.NO_EFFECT,
        )
    }

    // 设定被清空或界面归零时复位该轴，估算与标志一起重来。
    fun reset(axis: LiftAxis) {
        val tracker = trackers.getValue(axis)
        tracker.estimatedM = 0.0
        tracker.lastMs = null
        tracker.clearRound()
    }

    // 取该轴当前估算行程，仅供调试与测试。
    fun estimatedDistance(axis: LiftAxis): Double? = trackers.getValue(axis).estimatedM
}
