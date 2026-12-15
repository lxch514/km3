/**
 * @file LiftMotion.kt
 * @brief 抬降长推语义与限位规则：按摇杆持续状态给出方向、速度与本轮终点。
 * @hardware H30、G30 遥控器，Android
 * @note 纯 Kotlin 实现，不引用 Android，可直接在 JVM 单测里驱动。
 * @note 「抬降距离」是本次运行的增量：按下摇杆时以当时行程为基准算出终点，松手后重新算。
 */
package com.km3.console.data

/** 估算用的单步时间上限，毫秒；避免暂停后一次跳很远。 */
private const val MAX_STEP_MS = 200L

/** 到位判定容差，米；实测值有量化与累加误差，不能要求与终点精确相等。 */
private const val ARRIVE_TOLERANCE_M = 0.0005

/** 摇杆对某一轴的持续状态。 */
enum class LiftStick { IDLE, EXTEND, RETRACT }

/** 规划出的运动方向。 */
enum class LiftDirection { EXTEND, RETRACT, HOLD }

/** 停止原因，界面与日志用。 */
enum class LiftStopReason { NONE, STICK_RELEASED, REACHED_SETPOINT, NO_EFFECT, NO_SPEED }

/** 一次规划结果；targetM 是本轮终点（逻辑行程，米），为空表示这拍不动。 */
data class LiftMotion(
    val direction: LiftDirection,
    val speedRpm: Double,
    val reason: LiftStopReason,
    val targetM: Double? = null,
)

/** 每根抬降轴的长推限位规划器。 */
class LiftMotionPlanner(private val nowMs: () -> Long = { System.currentTimeMillis() }) {

    /** 单轴状态：估算行程、上次时刻、上次位置、到点锁存与本轮终点。 */
    private class AxisTracker {
        var estimatedM = 0.0
        var lastMs: Long? = null
        var lastCurrent: Double? = null
        var latched = false

        /** 本轮终点，推杆第一拍按当时行程加一次增量算出，松手清掉。 */
        var runTargetM: Double? = null

        // 清掉本轮判定依据，松手与速度缺失时用。
        fun clearRound() {
            lastCurrent = null
            latched = false
            runTargetM = null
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

        // 松手立即停，本轮终点作废，再推杆就是新的一次运行。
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

        // 已到过终点且还没松手，保持停住。
        if (tracker.latched) {
            tracker.lastCurrent = current
            return LiftMotion(
                direction = LiftDirection.HOLD,
                speedRpm = 0.0,
                reason = LiftStopReason.REACHED_SETPOINT,
                targetM = tracker.runTargetM,
            )
        }

        // 不设距离就一直走，终点交给闸门按该方向的设备端点补，松手才停。
        // 设了距离则终点在这一轮第一拍定一次，之后不随实测漂移，否则永远差最后一点。
        val settingTarget = setting.stepM
        val motion = if (settingTarget == null) {
            LiftMotion(
                direction = if (stick == LiftStick.EXTEND) LiftDirection.EXTEND else LiftDirection.RETRACT,
                speedRpm = setting.speedRpm,
                reason = LiftStopReason.NONE,
                targetM = null,
            )
        } else {
            val target = tracker.runTargetM ?: runTarget(axis, stick, current, settingTarget)
            tracker.runTargetM = target
            planToTarget(stick, target, current, setting.speedRpm, tracker)
        }

        // 按本次方向积分估算行程，停住时不推进；上限按本组行程取，机身 200 mm、毛刷与刮条 300 mm。
        if (motion.direction != LiftDirection.HOLD) {
            val step = LiftRules.speedMmS(axis, setting.speedRpm) / 1000.0 * dtSec
            val delta = if (motion.direction == LiftDirection.EXTEND) step else -step
            tracker.estimatedM = (tracker.estimatedM + delta).coerceIn(0.0, LiftRules.distanceMax(axis))
        }
        // 到达终点后锁存到松手，设定被改也不会继续走。
        if (motion.reason == LiftStopReason.REACHED_SETPOINT) tracker.latched = true
        tracker.lastCurrent = current
        return motion
    }

    // 本轮终点：当时行程加上（或减去）一次增量行程，增量本身不超过全行程。
    private fun runTarget(axis: LiftAxis, stick: LiftStick, current: Double, stepM: Double): Double {
        val step = stepM.coerceIn(0.0, LiftRules.distanceMax(axis))
        return current + if (stick == LiftStick.EXTEND) step else -step
    }

    // 判能动能停：离终点还有半个毫米以上才动，越过容差算到达。
    private fun planToTarget(
        stick: LiftStick,
        target: Double,
        current: Double,
        speedRpm: Double,
        tracker: AxisTracker,
    ): LiftMotion {
        val extending = stick == LiftStick.EXTEND
        val outside = if (extending) {
            current < target - ARRIVE_TOLERANCE_M
        } else {
            current > target + ARRIVE_TOLERANCE_M
        }
        if (outside) {
            return LiftMotion(
                direction = if (extending) LiftDirection.EXTEND else LiftDirection.RETRACT,
                speedRpm = speedRpm,
                reason = LiftStopReason.NONE,
                targetM = target,
            )
        }
        // 上一次还在终点外侧、这次到了，才算刚刚到达。
        val previous = tracker.lastCurrent
        val arrived = previous != null && if (extending) {
            previous < target - ARRIVE_TOLERANCE_M
        } else {
            previous > target + ARRIVE_TOLERANCE_M
        }
        return LiftMotion(
            direction = LiftDirection.HOLD,
            speedRpm = 0.0,
            reason = if (arrived) LiftStopReason.REACHED_SETPOINT else LiftStopReason.NO_EFFECT,
            targetM = target,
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
