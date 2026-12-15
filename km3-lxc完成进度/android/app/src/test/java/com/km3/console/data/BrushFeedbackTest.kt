package com.km3.console.data

import org.junit.Assert.assertEquals
import org.junit.Test

class BrushFeedbackTest {
    private fun state(bitmap: String, validity: String = "VALIDITY_VALID") = TargetState(
        targetId = "brush.main", bootId = "boot", sequence = "1",
        sampleMonotonicUs = "1000", receivedMonotonicUs = "2000", validity = validity,
        maxAgeMs = 500, errorCode = null, manufacturerError = null, target = emptyMap(),
        measured = mapOf("output_bitmap" to bitmap),
        validFields = setOf("measured.output_bitmap"), quality = null, clockDomain = "BOOT_MONOTONIC",
    )

    @Test
    fun onlyCompleteDirectionGroupsAreAccepted() {
        // 独立枚举通道3～6的全部组合，不从生产掩码反推预期。
        for (pattern in 0..15) {
            val expected = when (pattern) {
                0 -> BrushDirection.STOPPED
                5 -> BrushDirection.FORWARD
                10 -> BrushDirection.REVERSE
                else -> BrushDirection.UNKNOWN
            }
            assertEquals("pattern=$pattern", expected,
                BrushFeedback().direction(listOf(state((pattern shl 2).toString())), 100))
        }
    }

    @Test
    fun stopRequiresAllTenOutputsOff() {
        for (channel in listOf(1, 2, 7, 8, 9, 10)) {
            assertEquals(BrushDirection.UNKNOWN, BrushFeedback().direction(
                listOf(state((1 shl (channel - 1)).toString())), 100))
        }
    }

    @Test
    fun explicitFaultClearsRememberedDirectionImmediately() {
        val feedback = BrushFeedback()
        assertEquals(BrushDirection.FORWARD, feedback.direction(listOf(state("20")), 100))
        assertEquals(BrushDirection.UNKNOWN,
            feedback.direction(listOf(state("60", "VALIDITY_FAULT")), 110))
        assertEquals(BrushDirection.UNKNOWN, feedback.direction(emptyList(), 120))
    }

    @Test
    fun partialGroupClearsRememberedDirectionImmediately() {
        val feedback = BrushFeedback()
        feedback.direction(listOf(state("40")), 100)
        assertEquals(BrushDirection.UNKNOWN, feedback.direction(listOf(state("8")), 110))
        assertEquals(BrushDirection.UNKNOWN, feedback.direction(emptyList(), 120))
    }

    @Test
    fun missingFeedbackIsHeldOnlyForTheConfiguredWindow() {
        val feedback = BrushFeedback(holdMs = 100)
        feedback.direction(listOf(state("20")), 100)
        assertEquals(BrushDirection.FORWARD, feedback.direction(emptyList(), 150))
        assertEquals(BrushDirection.FORWARD, feedback.direction(
            listOf(state("0", "VALIDITY_STALE")), 180))
        assertEquals(BrushDirection.UNKNOWN, feedback.direction(emptyList(), 201))
    }

    @Test
    fun malformedDeclaredBitmapIsNotHeldAsAnOldDirection() {
        for (bad in listOf("-1", "1024", "invalid", "")) {
            val feedback = BrushFeedback()
            feedback.direction(listOf(state("20")), 100)
            assertEquals(bad, BrushDirection.UNKNOWN,
                feedback.direction(listOf(state(bad)), 110))
        }
    }
}
