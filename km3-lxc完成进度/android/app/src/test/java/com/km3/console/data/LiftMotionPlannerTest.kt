/**
 * @file LiftMotionPlannerTest.kt
 * @brief 本次增量行程、到点锁存与无反馈估算行程的规划测试。
 * @hardware 无，JVM 单测
 * @note 用注入的假时钟推进时间，保证估算与判定的确定性。
 */
package com.km3.console.data

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

class LiftMotionPlannerTest {

    private var clock = 0L

    private fun planner(): LiftMotionPlanner = LiftMotionPlanner { clock }

    private fun setting(stepM: Double?, speedRpm: Double = 30.0): LiftSetting =
        LiftSetting(stepM, speedRpm)

    @Test
    fun zeroSpeedHoldsWithNoSpeed() {
        val planner = planner()
        val motion = planner.update(
            LiftAxis.BODY_FRONT,
            LiftStick.EXTEND,
            setting(stepM = null, speedRpm = 0.0),
            feedbackDistance = 0.0,
        )
        assertEquals(LiftDirection.HOLD, motion.direction)
        assertEquals(LiftStopReason.NO_SPEED, motion.reason)
    }

    @Test
    fun releasedStickHoldsImmediately() {
        val planner = planner()
        val motion = planner.update(
            LiftAxis.BODY_FRONT,
            LiftStick.IDLE,
            setting(stepM = 0.05),
            feedbackDistance = 0.1,
        )
        assertEquals(LiftDirection.HOLD, motion.direction)
        assertEquals(LiftStopReason.STICK_RELEASED, motion.reason)
    }

    // 不设本次增量时长推不受行程限位，一直走，松手才停。
    @Test
    fun unsetStepKeepsRunningWithoutTarget() {
        val planner = planner()
        val motion = planner.update(
            LiftAxis.BRUSH,
            LiftStick.EXTEND,
            setting(stepM = null),
            feedbackDistance = 0.05,
        )
        assertEquals(LiftDirection.EXTEND, motion.direction)
        assertEquals(LiftStopReason.NONE, motion.reason)
        assertEquals(null, motion.targetM)
    }

    @Test
    fun unsetStepRetracts() {
        val planner = planner()
        val motion = planner.update(
            LiftAxis.STRIP,
            LiftStick.RETRACT,
            setting(stepM = null),
            feedbackDistance = 0.2,
        )
        assertEquals(LiftDirection.RETRACT, motion.direction)
        assertEquals(LiftStopReason.NONE, motion.reason)
        assertEquals(null, motion.targetM)
    }

    // 抬降距离是增量：终点 = 当时行程 + 本次设定，而不是设定本身。
    @Test
    fun extendAddsOneStepToCurrentPosition() {
        val planner = planner()
        val motion = planner.update(
            LiftAxis.BODY_FRONT,
            LiftStick.EXTEND,
            setting(stepM = 0.05),
            feedbackDistance = 0.1,
        )
        assertEquals(LiftDirection.EXTEND, motion.direction)
        assertEquals(LiftStopReason.NONE, motion.reason)
        assertEquals(0.15, motion.targetM ?: -1.0, 1e-9)
    }

    @Test
    fun retractSubtractsOneStepFromCurrentPosition() {
        val planner = planner()
        val motion = planner.update(
            LiftAxis.STRIP,
            LiftStick.RETRACT,
            setting(stepM = 0.05),
            feedbackDistance = 0.2,
        )
        assertEquals(LiftDirection.RETRACT, motion.direction)
        assertEquals(0.15, motion.targetM ?: -1.0, 1e-9)
    }

    // 松手再推就是新的一次运行，同一个设定再走一遍。
    @Test
    fun secondPushRepeatsTheSameIncrement() {
        val planner = planner()
        val axis = LiftAxis.BRUSH
        val setting = setting(stepM = 0.05)

        val first = planner.update(axis, LiftStick.EXTEND, setting, feedbackDistance = 0.1)
        assertEquals(0.15, first.targetM ?: -1.0, 1e-9)

        clock += 100
        val arrived = planner.update(axis, LiftStick.EXTEND, setting, feedbackDistance = 0.15)
        assertEquals(LiftStopReason.REACHED_SETPOINT, arrived.reason)

        // 松手清掉本轮终点。
        clock += 100
        planner.update(axis, LiftStick.IDLE, setting, feedbackDistance = 0.15)

        clock += 100
        val second = planner.update(axis, LiftStick.EXTEND, setting, feedbackDistance = 0.15)
        assertEquals(LiftDirection.EXTEND, second.direction)
        assertEquals(0.20, second.targetM ?: -1.0, 1e-9)
    }

    @Test
    fun extendStopsAtTargetAndLatchesUntilRelease() {
        val planner = planner()
        val axis = LiftAxis.BODY_REAR
        val setting = setting(stepM = 0.1)

        val first = planner.update(axis, LiftStick.EXTEND, setting, feedbackDistance = 0.1)
        assertEquals(LiftDirection.EXTEND, first.direction)

        clock += 100
        val arrived = planner.update(axis, LiftStick.EXTEND, setting, feedbackDistance = 0.2)
        assertEquals(LiftDirection.HOLD, arrived.direction)
        assertEquals(LiftStopReason.REACHED_SETPOINT, arrived.reason)

        // 设定被改小但还没松手，仍保持停住。
        clock += 100
        val afterChange = planner.update(axis, LiftStick.EXTEND, setting(stepM = 0.01), 0.2)
        assertEquals(LiftDirection.HOLD, afterChange.direction)
    }

    // 增量本身不超过全行程：机身 200 mm，给 900 mm 也只走 200 mm。
    @Test
    fun incrementIsCappedByFullStroke() {
        val planner = planner()
        val motion = planner.update(
            LiftAxis.BODY_FRONT,
            LiftStick.EXTEND,
            setting(stepM = 0.9),
            feedbackDistance = 0.05,
        )
        assertEquals(0.25, motion.targetM ?: -1.0, 1e-9)
    }

    @Test
    fun zeroIncrementHasNoEffect() {
        val planner = planner()
        val motion = planner.update(
            LiftAxis.BRUSH,
            LiftStick.EXTEND,
            setting(stepM = 0.0),
            feedbackDistance = 0.5,
        )
        assertEquals(LiftDirection.HOLD, motion.direction)
        assertEquals(LiftStopReason.NO_EFFECT, motion.reason)
    }

    @Test
    fun estimateReachesTargetWithoutFeedback() {
        val planner = planner()
        val axis = LiftAxis.BODY_FRONT
        val setting = setting(stepM = 0.02)

        var motion = planner.update(axis, LiftStick.EXTEND, setting, feedbackDistance = null)
        var steps = 0
        while (motion.reason != LiftStopReason.REACHED_SETPOINT && steps < 1000) {
            clock += 100
            motion = planner.update(axis, LiftStick.EXTEND, setting, feedbackDistance = null)
            steps++
        }
        assertEquals(LiftStopReason.REACHED_SETPOINT, motion.reason)
        assertEquals(LiftDirection.HOLD, motion.direction)
        assertTrue((planner.estimatedDistance(axis) ?: 0.0) >= 0.019)
    }

    @Test
    fun resetClearsEstimate() {
        val planner = planner()
        val axis = LiftAxis.BODY_FRONT
        planner.update(axis, LiftStick.EXTEND, setting(stepM = 0.01), feedbackDistance = null)
        clock += 100
        planner.update(axis, LiftStick.EXTEND, setting(stepM = 0.01), feedbackDistance = null)
        planner.reset(axis)
        assertEquals(0.0, planner.estimatedDistance(axis) ?: -1.0, 1e-9)
    }
}
