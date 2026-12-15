/**
 * @file LiftAxisGateTest.kt
 * @brief 抬降发送闸门：长推只发一条绝对位置、松手/到点发停止、缺能力不动。
 * @hardware 无，JVM 单测
 * @note 直接喂规划结果驱动闸门，不依赖 Android 与遥控器。
 */
package com.km3.console.data

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

class LiftAxisGateTest {

    private fun moveOf(positionMm: Double, targetId: String = "lift.front_left"): LiftCommand =
        LiftCommand.Move(targetId, positionMm, "mm")

    private fun stopOf(targetId: String = "lift.front_left"): LiftCommand = LiftCommand.Stop(targetId)

    private fun motion(direction: LiftDirection, reason: LiftStopReason, speedRpm: Double = 30.0): LiftMotion =
        LiftMotion(direction, speedRpm, reason)

    private fun setting(distanceM: Double?, speedRpm: Double = 30.0): LiftSetting =
        LiftSetting(distanceM, speedRpm)

    @Test
    fun unsetDistanceSendsOneAbsolutePerAxisAndOnlyOnce() {
        val gate = LiftAxisGate()
        val targets = listOf("lift.front_left", "lift.front_right")
        val first = gate.plan(
            motion = motion(LiftDirection.EXTEND, LiftStopReason.NONE),
            setting = setting(distanceM = null),
            rawCurrentMm = 0.0,
            logicalMinMm = 0.0,
            logicalMaxMm = 250.0,
            targets = targets,
            unit = "mm",
        )
        assertEquals(listOf(moveOf(250.0), moveOf(250.0, "lift.front_right")), first)

        // 同一轮长推的第二帧不再重复下发。
        val second = gate.plan(
            motion = motion(LiftDirection.EXTEND, LiftStopReason.NONE),
            setting = setting(distanceM = null),
            rawCurrentMm = 0.0,
            logicalMinMm = 0.0,
            logicalMaxMm = 250.0,
            targets = targets,
            unit = "mm",
        )
        assertTrue(second.isEmpty())
    }

    @Test
    fun releaseSendsStopOnce() {
        val gate = LiftAxisGate()
        val targets = listOf("lift.front_left", "lift.front_right")
        gate.plan(
            motion = motion(LiftDirection.EXTEND, LiftStopReason.NONE),
            setting = setting(distanceM = null),
            rawCurrentMm = 0.0,
            logicalMinMm = 0.0,
            logicalMaxMm = 250.0,
            targets = targets,
            unit = "mm",
        )
        val stopped = gate.plan(
            motion = motion(LiftDirection.HOLD, LiftStopReason.STICK_RELEASED, speedRpm = 0.0),
            setting = setting(distanceM = null),
            rawCurrentMm = 30.0,
            logicalMinMm = 0.0,
            logicalMaxMm = 250.0,
            targets = targets,
            unit = "mm",
        )
        assertEquals(listOf(stopOf(), stopOf("lift.front_right")), stopped)
        assertTrue(
            gate.plan(
                motion = motion(LiftDirection.HOLD, LiftStopReason.STICK_RELEASED, speedRpm = 0.0),
                setting = setting(distanceM = null),
                rawCurrentMm = 30.0,
                logicalMinMm = 0.0,
                logicalMaxMm = 250.0,
                targets = targets,
                unit = "mm",
            ).isEmpty(),
        )
    }

    @Test
    fun reachedSetpointOnlyStopsAndHoldsWhileStickStillPushed() {
        val gate = LiftAxisGate()
        val targets = listOf("lift.front_left", "lift.front_right")
        gate.plan(
            motion = motion(LiftDirection.EXTEND, LiftStopReason.NONE),
            setting = setting(distanceM = 0.03),
            rawCurrentMm = 0.0,
            logicalMinMm = 0.0,
            logicalMaxMm = 250.0,
            targets = targets,
            unit = "mm",
        )
        val arrived = gate.plan(
            motion = motion(LiftDirection.HOLD, LiftStopReason.REACHED_SETPOINT, speedRpm = 0.0),
            setting = setting(distanceM = 0.03),
            rawCurrentMm = 30.0,
            logicalMinMm = 0.0,
            logicalMaxMm = 250.0,
            targets = targets,
            unit = "mm",
        )
        assertEquals(listOf(stopOf(), stopOf("lift.front_right")), arrived)

        // 到达后仍按着不放，规划器已锁存，闸门也不再发位置命令。
        assertTrue(
            gate.plan(
                motion = motion(LiftDirection.HOLD, LiftStopReason.REACHED_SETPOINT, speedRpm = 0.0),
                setting = setting(distanceM = null),
                rawCurrentMm = 30.0,
                logicalMinMm = 0.0,
                logicalMaxMm = 250.0,
                targets = targets,
                unit = "mm",
            ).isEmpty(),
        )
    }

    @Test
    fun noEffectWithoutEngageSendsNothing() {
        val gate = LiftAxisGate()
        val commands = gate.plan(
            motion = motion(LiftDirection.HOLD, LiftStopReason.NO_EFFECT, speedRpm = 0.0),
            setting = setting(distanceM = 0.1),
            rawCurrentMm = 50.0,
            logicalMinMm = 0.0,
            logicalMaxMm = 250.0,
            targets = listOf("lift.front_left", "lift.front_right"),
            unit = "mm",
        )
        assertTrue(commands.isEmpty())
    }

    @Test
    fun zeroSpeedNeverMovesAndStopsWhenEngaged() {
        val gate = LiftAxisGate()
        val targets = listOf("lift.front_left")
        assertTrue(
            gate.plan(
                motion = motion(LiftDirection.HOLD, LiftStopReason.NO_SPEED, speedRpm = 0.0),
                setting = setting(distanceM = null, speedRpm = 0.0),
                rawCurrentMm = 0.0,
                logicalMinMm = 0.0,
                logicalMaxMm = 250.0,
                targets = targets,
                unit = "mm",
            ).isEmpty(),
        )
        gate.plan(
            motion = motion(LiftDirection.EXTEND, LiftStopReason.NONE),
            setting = setting(distanceM = null),
            rawCurrentMm = 0.0,
            logicalMinMm = 0.0,
            logicalMaxMm = 250.0,
            targets = targets,
            unit = "mm",
        )
        val stopped = gate.plan(
            motion = motion(LiftDirection.EXTEND, LiftStopReason.NONE),
            setting = setting(distanceM = null, speedRpm = 0.0),
            rawCurrentMm = 10.0,
            logicalMinMm = 0.0,
            logicalMaxMm = 250.0,
            targets = targets,
            unit = "mm",
        )
        assertEquals(listOf(stopOf()), stopped)
    }

    @Test
    fun reversedSignFlipsTargetPosition() {
        val gate = LiftAxisGate()
        val commands = gate.plan(
            motion = motion(LiftDirection.EXTEND, LiftStopReason.NONE),
            setting = setting(distanceM = null),
            rawCurrentMm = 0.0,
            logicalMinMm = 0.0,
            logicalMaxMm = 250.0,
            targets = listOf("lift.front_left", "lift.front_right"),
            unit = "mm",
            sign = -1,
        )
        assertEquals(listOf(moveOf(-250.0), moveOf(-250.0, "lift.front_right")), commands)
    }

    @Test
    fun emptyTargetsNeverSendAnything() {
        val gate = LiftAxisGate()
        assertTrue(
            gate.plan(
                motion = motion(LiftDirection.EXTEND, LiftStopReason.NONE),
                setting = setting(distanceM = null),
                rawCurrentMm = 0.0,
                logicalMinMm = 0.0,
                logicalMaxMm = 250.0,
                targets = emptyList(),
                unit = "mm",
            ).isEmpty(),
        )
    }
}
