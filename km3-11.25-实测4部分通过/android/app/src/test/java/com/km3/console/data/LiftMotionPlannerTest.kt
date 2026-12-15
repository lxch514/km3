/**
 * @file LiftMotionPlannerTest.kt
 * @brief 长推限位、到达锁存与无反馈估算行程的规划测试。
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

    private fun setting(distanceM: Double?, speedRpm: Double = 30.0): LiftSetting =
        LiftSetting(distanceM, speedRpm)

    @Test
    fun zeroSpeedHoldsWithNoSpeed() {
        val planner = planner()
        val motion = planner.update(
            LiftAxis.BODY_FRONT,
            LiftStick.EXTEND,
            setting(distanceM = null, speedRpm = 0.0),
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
            setting(distanceM = 0.3),
            feedbackDistance = 0.1,
        )
        assertEquals(LiftDirection.HOLD, motion.direction)
        assertEquals(LiftStopReason.STICK_RELEASED, motion.reason)
    }

    @Test
    fun unsetDistanceExtendsWithConfiguredSpeed() {
        val planner = planner()
        val motion = planner.update(
            LiftAxis.BODY_FRONT,
            LiftStick.EXTEND,
            setting(distanceM = null),
            feedbackDistance = 0.2,
        )
        assertEquals(LiftDirection.EXTEND, motion.direction)
        assertEquals(30.0, motion.speedRpm, 1e-9)
        assertEquals(LiftStopReason.NONE, motion.reason)
    }

    @Test
    fun unsetDistanceRetracts() {
        val planner = planner()
        val motion = planner.update(
            LiftAxis.STRIP,
            LiftStick.RETRACT,
            setting(distanceM = null),
            feedbackDistance = 0.2,
        )
        assertEquals(LiftDirection.RETRACT, motion.direction)
        assertEquals(LiftStopReason.NONE, motion.reason)
    }

    @Test
    fun extendStopsAtTargetAndReportsReached() {
        val planner = planner()
        val axis = LiftAxis.BODY_REAR
        val setting = setting(distanceM = 0.3)

        val first = planner.update(axis, LiftStick.EXTEND, setting, feedbackDistance = 0.1)
        assertEquals(LiftDirection.EXTEND, first.direction)

        clock += 100
        val arrived = planner.update(axis, LiftStick.EXTEND, setting, feedbackDistance = 0.3)
        assertEquals(LiftDirection.HOLD, arrived.direction)
        assertEquals(LiftStopReason.REACHED_SETPOINT, arrived.reason)

        // 设定被清空但还没松手，仍保持停住。
        clock += 100
        val afterClear = planner.update(axis, LiftStick.EXTEND, setting(distanceM = null), 0.3)
        assertEquals(LiftDirection.HOLD, afterClear.direction)
    }

    @Test
    fun extendHasNoEffectWhenTargetIsBelowCurrent() {
        val planner = planner()
        val motion = planner.update(
            LiftAxis.BRUSH,
            LiftStick.EXTEND,
            setting(distanceM = 0.1),
            feedbackDistance = 0.5,
        )
        assertEquals(LiftDirection.HOLD, motion.direction)
        assertEquals(LiftStopReason.NO_EFFECT, motion.reason)
    }

    @Test
    fun retractStopsAtTargetBelowCurrent() {
        val planner = planner()
        val axis = LiftAxis.BRUSH
        val setting = setting(distanceM = 0.1)

        val first = planner.update(axis, LiftStick.RETRACT, setting, feedbackDistance = 0.5)
        assertEquals(LiftDirection.RETRACT, first.direction)

        clock += 100
        val arrived = planner.update(axis, LiftStick.RETRACT, setting, feedbackDistance = 0.1)
        assertEquals(LiftDirection.HOLD, arrived.direction)
        assertEquals(LiftStopReason.REACHED_SETPOINT, arrived.reason)
    }

    @Test
    fun estimateReachesTargetWithoutFeedback() {
        val planner = planner()
        val axis = LiftAxis.BODY_FRONT
        val setting = setting(distanceM = 0.02)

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
        planner.update(axis, LiftStick.EXTEND, setting(distanceM = null), feedbackDistance = null)
        clock += 100
        planner.update(axis, LiftStick.EXTEND, setting(distanceM = null), feedbackDistance = null)
        planner.reset(axis)
        assertEquals(0.0, planner.estimatedDistance(axis) ?: -1.0, 1e-9)
    }
}
