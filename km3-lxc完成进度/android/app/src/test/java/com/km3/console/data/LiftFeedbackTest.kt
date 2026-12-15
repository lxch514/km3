/**
 * @file LiftFeedbackTest.kt
 * @brief 抬降实测反馈解析：有效字段才出值，缺项与非有效状态一律 null。
 * @hardware 无，JVM 单测
 * @note 构造最小设备快照驱动，不依赖 Android。
 */
package com.km3.console.data

import com.km3.console.link.Channel
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class LiftFeedbackTest {

    private fun targetState(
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
        maxAgeMs = 3000,
        errorCode = null,
        manufacturerError = null,
        target = emptyMap(),
        measured = measured,
        validFields = validFields,
        quality = null,
        clockDomain = "BOOT_MONOTONIC",
    )

    private fun snapshot(states: List<TargetState>): DeviceSnapshot = DeviceSnapshot(
        deviceId = "device-test",
        bootId = "boot-1",
        sequence = "1",
        reportedAt = null,
        receivedAtMonotonicMs = 0L,
        capabilities = emptySet(),
        values = emptyMap(),
        channel = Channel.DIRECT,
        targetStates = states,
    )

    private val targets = mapOf(
        LiftAxis.BODY_FRONT to listOf("lift.front_left", "lift.front_right"),
        LiftAxis.BODY_REAR to listOf("lift.rear_left", "lift.rear_right"),
        LiftAxis.STRIP to listOf("lift.strip_left", "lift.strip_right"),
        LiftAxis.BRUSH to listOf("lift.brush_left", "lift.brush_right"),
    )

    @Test
    fun validMeasurementFillsHeightSpeedButNotTurns() {
        val state = targetState(
            targetId = "lift.front_left",
            measured = mapOf("position_mm" to "120.0", "speed_mps" to "0.002"),
            validFields = setOf("measured.position_mm", "measured.speed_mps"),
        )
        val channels = LiftFeedback.channels(snapshot(listOf(state)), targets)
        val front = channels.single { it.axis == LiftAxis.BODY_FRONT }
        assertEquals(0.12, front.currentHeight!!, 1e-9)
        assertEquals(30.0, front.currentSpeed!!, 1e-6)
        assertNull(front.currentTurns)
        assertTrue(channels.all { it.currentTurns == null })
    }

    @Test
    fun brushTurnsComeFromEncoderCounts() {
        val state = targetState(
            targetId = "lift.brush_left",
            measured = mapOf("position_mm" to "40.0", "position_counts" to "262144"),
            validFields = setOf("measured.position_mm", "measured.position_counts"),
        )
        val channels = LiftFeedback.channels(snapshot(listOf(state)), targets)
        val brush = channels.single { it.axis == LiftAxis.BRUSH }
        assertEquals(2.0, brush.currentTurns!!, 1e-9)
        // 机身组没有编码器，即使上报了计数也不出圈数。
        assertTrue(channels.filter { it.axis != LiftAxis.BRUSH }.all { it.currentTurns == null })
    }

    @Test
    fun missingFieldAndInvalidValidityGiveNull() {
        val missing = targetState(
            targetId = "lift.front_left",
            measured = mapOf("position_mm" to "120.0"),
            validFields = setOf("measured.position_mm"),
        )
        val invalid = targetState(
            targetId = "lift.rear_left",
            measured = mapOf("position_mm" to "80.0", "speed_mps" to "0.002"),
            validFields = setOf("measured.position_mm", "measured.speed_mps"),
            validity = "VALIDITY_STALE",
        )
        val channels = LiftFeedback.channels(snapshot(listOf(missing, invalid)), targets)
        val front = channels.single { it.axis == LiftAxis.BODY_FRONT }
        val rear = channels.single { it.axis == LiftAxis.BODY_REAR }
        assertEquals(0.12, front.currentHeight!!, 1e-9)
        assertNull(front.currentSpeed)
        assertNull(rear.currentHeight)
        assertNull(rear.currentSpeed)
    }

    @Test
    fun noStateOrNoSnapshotGivesAllNull() {
        val empty = LiftFeedback.channels(null, targets)
        assertEquals(4, empty.size)
        assertTrue(empty.all { it.currentSpeed == null && it.currentHeight == null && it.currentTurns == null })
        assertTrue(LiftFeedback.channels(snapshot(emptyList()), targets).all { it.currentHeight == null })
    }
}
