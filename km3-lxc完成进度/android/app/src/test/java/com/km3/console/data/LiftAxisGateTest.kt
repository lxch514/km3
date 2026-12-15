/**
 * @file LiftAxisGateTest.kt
 * @brief 抬降发送闸门：一次长推只发一条绝对位置、松手/到点发停止、缺能力不动。
 * @hardware 无，JVM 单测
 * @note 直接喂规划结果驱动闸门，不依赖 Android 与遥控器；速度按本组每转行程换算。
 */
package com.km3.console.data

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

class LiftAxisGateTest {

    private fun moveOf(
        positionMm: Double,
        targetId: String = "lift.front_left",
        axis: LiftAxis = LiftAxis.BODY_FRONT,
        rpm: Double = 30.0,
    ): LiftCommand = LiftCommand.Move(targetId, positionMm, "mm", LiftRules.speedMmS(axis, rpm))

    private fun stopOf(targetId: String = "lift.front_left"): LiftCommand = LiftCommand.Stop(targetId)

    // 规划结果：targetM 是本轮终点，米；为空表示不设增量、走到设备端点。
    private fun motion(
        direction: LiftDirection,
        reason: LiftStopReason,
        speedRpm: Double = 30.0,
        targetM: Double? = null,
    ): LiftMotion = LiftMotion(direction, speedRpm, reason, targetM)

    // 机身两组，行程 0..250 mm。
    private fun LiftAxisGate.planBody(
        motion: LiftMotion,
        targets: List<String>,
        sign: Int = LiftRig.EXTEND_SIGN,
    ): List<LiftCommand> = plan(
        motion = motion,
        axis = LiftAxis.BODY_FRONT,
        logicalMinMm = 0.0,
        logicalMaxMm = 250.0,
        targets = targets,
        unit = "mm",
        sign = sign,
    )

    @Test
    fun oneAbsolutePerPushToTheRunTarget() {
        val gate = LiftAxisGate()
        val targets = listOf("lift.front_left", "lift.front_right")
        val first = gate.planBody(motion(LiftDirection.EXTEND, LiftStopReason.NONE, targetM = 0.05), targets)
        assertEquals(listOf(moveOf(50.0), moveOf(50.0, "lift.front_right")), first)

        // 同一轮长推的第二帧不再重复下发。
        assertTrue(
            gate.planBody(motion(LiftDirection.EXTEND, LiftStopReason.NONE, targetM = 0.05), targets).isEmpty(),
        )
    }

    // 终点越出设备行程时按设备行程夹住，不能把越界目标发出去。
    @Test
    fun runTargetIsClampedIntoDeviceRange() {
        val gate = LiftAxisGate()
        val commands = gate.planBody(
            motion(LiftDirection.EXTEND, LiftStopReason.NONE, targetM = 0.4),
            listOf("lift.front_left"),
        )
        assertEquals(listOf(moveOf(250.0)), commands)
    }

    @Test
    fun releaseSendsStopOnce() {
        val gate = LiftAxisGate()
        val targets = listOf("lift.front_left", "lift.front_right")
        gate.planBody(motion(LiftDirection.EXTEND, LiftStopReason.NONE, targetM = 0.05), targets)
        val stopped = gate.planBody(
            motion(LiftDirection.HOLD, LiftStopReason.STICK_RELEASED, speedRpm = 0.0, targetM = 0.05),
            targets,
        )
        assertEquals(listOf(stopOf(), stopOf("lift.front_right")), stopped)
        assertTrue(
            gate.planBody(
                motion(LiftDirection.HOLD, LiftStopReason.STICK_RELEASED, speedRpm = 0.0, targetM = 0.05),
                targets,
            ).isEmpty(),
        )
    }

    @Test
    fun reachedSetpointOnlyStopsAndHoldsWhileStickStillPushed() {
        val gate = LiftAxisGate()
        val targets = listOf("lift.front_left", "lift.front_right")
        gate.planBody(motion(LiftDirection.EXTEND, LiftStopReason.NONE, targetM = 0.03), targets)
        val arrived = gate.planBody(
            motion(LiftDirection.HOLD, LiftStopReason.REACHED_SETPOINT, speedRpm = 0.0, targetM = 0.03),
            targets,
        )
        assertEquals(listOf(stopOf(), stopOf("lift.front_right")), arrived)

        // 到达后仍按着不放，规划器已锁存，闸门也不再发位置命令。
        assertTrue(
            gate.planBody(
                motion(LiftDirection.HOLD, LiftStopReason.REACHED_SETPOINT, speedRpm = 0.0, targetM = 0.03),
                targets,
            ).isEmpty(),
        )
    }

    // 不设本次增量时按该方向的设备端点发一条绝对位置，松手再停。
    @Test
    fun unsetStepRunsToDeviceEndpoint() {
        val gate = LiftAxisGate()
        val targets = listOf("lift.front_left")
        assertEquals(
            listOf(moveOf(250.0)),
            gate.planBody(motion(LiftDirection.EXTEND, LiftStopReason.NONE, targetM = null), targets),
        )
        gate.disengage(targets)
        assertEquals(
            listOf(moveOf(0.0)),
            gate.planBody(motion(LiftDirection.RETRACT, LiftStopReason.NONE, targetM = null), targets),
        )
    }

    // 既不设增量又不知道设备端点，一条位置命令都不发。
    @Test
    fun unsetStepWithoutBoundsSendsNothing() {
        val gate = LiftAxisGate()
        assertTrue(
            gate.plan(
                motion = motion(LiftDirection.EXTEND, LiftStopReason.NONE, targetM = null),
                axis = LiftAxis.BODY_FRONT,
                logicalMinMm = 0.0,
                logicalMaxMm = 0.0,
                targets = listOf("lift.front_left"),
                unit = "mm",
            ).isEmpty(),
        )
    }

    @Test
    fun noEffectWithoutEngageSendsNothing() {
        val gate = LiftAxisGate()
        assertTrue(
            gate.planBody(
                motion(LiftDirection.HOLD, LiftStopReason.NO_EFFECT, speedRpm = 0.0, targetM = 0.05),
                listOf("lift.front_left", "lift.front_right"),
            ).isEmpty(),
        )
    }

    @Test
    fun zeroSpeedNeverMovesAndStopsWhenEngaged() {
        val gate = LiftAxisGate()
        val targets = listOf("lift.front_left")
        assertTrue(
            gate.planBody(
                motion(LiftDirection.HOLD, LiftStopReason.NO_SPEED, speedRpm = 0.0, targetM = null),
                targets,
            ).isEmpty(),
        )
        gate.planBody(motion(LiftDirection.EXTEND, LiftStopReason.NONE, targetM = 0.01), targets)
        assertEquals(
            listOf(stopOf()),
            gate.planBody(
                motion(LiftDirection.EXTEND, LiftStopReason.NONE, speedRpm = 0.0, targetM = 0.01),
                targets,
            ),
        )
    }

    @Test
    fun reversedSignFlipsTargetPosition() {
        val gate = LiftAxisGate()
        val commands = gate.planBody(
            motion(LiftDirection.EXTEND, LiftStopReason.NONE, targetM = 0.05),
            listOf("lift.front_left", "lift.front_right"),
            sign = -1,
        )
        assertEquals(listOf(moveOf(-50.0), moveOf(-50.0, "lift.front_right")), commands)
    }

    // 同一个转每分，机身与毛刷的毫米每秒不同，命令里带的就是本组实际速度。
    @Test
    fun commandedSpeedFollowsAxisGearbox() {
        val body = LiftAxisGate().plan(
            motion = motion(LiftDirection.EXTEND, LiftStopReason.NONE, speedRpm = 2000.0, targetM = 0.05),
            axis = LiftAxis.BODY_FRONT,
            logicalMinMm = -250.0,
            logicalMaxMm = 250.0,
            targets = listOf("lift.front_left"),
            unit = "mm",
        ).single() as LiftCommand.Move
        val brush = LiftAxisGate().plan(
            motion = motion(LiftDirection.EXTEND, LiftStopReason.NONE, speedRpm = 2000.0, targetM = 0.05),
            axis = LiftAxis.BRUSH,
            logicalMinMm = -300.0,
            logicalMaxMm = 300.0,
            targets = listOf("lift.brush_left"),
            unit = "mm",
        ).single() as LiftCommand.Move
        // 2000 rpm：机身每转 4 mm → 133.3 mm/s；毛刷每转 3.14 mm → 104.7 mm/s。
        assertEquals(133.33, body.speedMmS, 0.01)
        assertEquals(104.67, brush.speedMmS, 0.01)
    }

    @Test
    fun emptyTargetsNeverSendAnything() {
        val gate = LiftAxisGate()
        assertTrue(
            gate.planBody(motion(LiftDirection.EXTEND, LiftStopReason.NONE, targetM = 0.05), emptyList()).isEmpty(),
        )
    }
}
