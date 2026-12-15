/**
 * @file HookFeedbackTest.kt
 * @brief 吊点浮层读数：姿态弧度换度、步数取原始计数、缺项一律留空。
 * @hardware 无，JVM 单测
 * @note 构造最小设备快照驱动，不依赖 Android。
 */
package com.km3.console.data

import com.km3.console.link.Channel
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import kotlin.math.PI

class HookFeedbackTest {

    private fun state(
        targetId: String,
        measured: Map<String, String>,
        validFields: Set<String>,
        validity: String? = "VALIDITY_VALID",
    ): TargetState = TargetState(
        targetId = targetId,
        bootId = "boot-1",
        sequence = "1",
        sampleMonotonicUs = "1000",
        receivedMonotonicUs = "2000",
        validity = validity,
        maxAgeMs = 1000,
        errorCode = null,
        manufacturerError = null,
        target = emptyMap(),
        measured = measured,
        validFields = validFields,
        quality = null,
        clockDomain = "BOOT_MONOTONIC",
    )

    private fun capability(targetId: String, kind: String, commands: Set<String>,
                           available: Boolean = true, reason: String = "runtime"): TargetCapability =
        TargetCapability(targetId, kind, commands, emptyList(), "feedback_reached", available, reason)

    private fun snapshot(
        targets: List<TargetCapability>,
        states: List<TargetState>,
    ): DeviceSnapshot = DeviceSnapshot(
        deviceId = "device-test",
        bootId = "boot-1",
        sequence = "1",
        reportedAt = null,
        receivedAtMonotonicMs = 0L,
        capabilities = emptySet(),
        values = emptyMap(),
        channel = Channel.DIRECT,
        targets = targets,
        targetStates = states,
    )

    private val imuCapability = capability("imu.hook", HookTargets.KIND_IMU, emptySet())
    private val suspensionCapability = capability(
        "hook.main", HookTargets.KIND_SUSPENSION, setOf(HookTargets.MOVE, HookTargets.STOP),
    )

    @Test
    fun attitudeIsConvertedFromRadiansToDegrees() {
        val imu = state(
            "imu.hook",
            measured = mapOf(
                "attitude_roll_rad" to (PI / 2).toString(),
                "attitude_pitch_rad" to (PI / 6).toString(),
                "attitude_yaw_rad" to "0.0",
            ),
            validFields = setOf("measured.attitude_roll_rad", "measured.attitude_pitch_rad", "measured.attitude_yaw_rad"),
        )
        val telemetry = HookFeedback.read(snapshot(listOf(imuCapability), listOf(imu)))
        assertEquals(30.0, telemetry.attitude.pitchDeg!!, 1e-6)
        assertEquals(90.0, telemetry.attitude.rollDeg!!, 1e-6)
        assertEquals(0.0, telemetry.attitude.yawDeg!!, 1e-6)
        assertTrue(telemetry.imuOnline)
        assertEquals("", telemetry.note)
    }

    @Test
    fun staleSampleLeavesAnglesEmpty() {
        val imu = state(
            "imu.hook",
            measured = mapOf("attitude_pitch_rad" to "0.1"),
            validFields = setOf("measured.attitude_pitch_rad"),
            validity = "VALIDITY_STALE",
        )
        val telemetry = HookFeedback.read(snapshot(listOf(imuCapability), listOf(imu)))
        assertNull(telemetry.attitude.pitchDeg)
        assertFalse(telemetry.imuOnline)
        assertEquals("姿态无有效数据", telemetry.note)
    }

    @Test
    fun missingImuSaysNotConnected() {
        val telemetry = HookFeedback.read(snapshot(emptyList(), emptyList()))
        assertFalse(telemetry.imuOnline)
        assertFalse(telemetry.suspensionOnline)
        assertNull(telemetry.positionSteps)
        assertEquals("陀螺仪未接入", telemetry.note)
    }

    @Test
    fun offlineImuKeepsDeviceReason() {
        val capability = capability("imu.hook", HookTargets.KIND_IMU, emptySet(), available = false, reason = "驱动未接入")
        val telemetry = HookFeedback.read(snapshot(listOf(capability), emptyList()))
        assertEquals("驱动未接入", telemetry.note)
        assertFalse(telemetry.imuOnline)
    }

    @Test
    fun positionUsesRawCountsAndNeverGuesses() {
        val ok = state("hook.main", measured = mapOf("position_counts" to "-1234"), validFields = setOf("measured.position_counts"))
        val read = HookFeedback.read(snapshot(listOf(suspensionCapability), listOf(ok)))
        assertEquals(-1234, read.positionSteps)
        assertTrue(read.suspensionOnline)

        // 字段没在有效字段表里就不认，不用 0 顶替。
        val unmarked = state("hook.main", measured = mapOf("position_counts" to "7"), validFields = emptySet())
        assertNull(HookFeedback.read(snapshot(listOf(suspensionCapability), listOf(unmarked))).positionSteps)
    }
}
