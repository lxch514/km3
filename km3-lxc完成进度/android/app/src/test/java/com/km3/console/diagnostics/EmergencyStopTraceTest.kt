package com.km3.console.diagnostics

import org.junit.Assert.*
import org.junit.Test

class EmergencyStopTraceTest {
    @Test fun measuredDurationStartsAtClickAndFailedWriteHasNoZeroSuccess() {
        var now = 100L
        val trace = EmergencyStopTrace({ now })
        val token = trace.begin(10)
        now = 200 // Represents time spent in TEE self-check, durable counter and command signing.
        trace.bind(token, "public-command-id", "device-test")
        now = 500
        trace.writeCompleted("public-command-id", true)
        trace.writeCompleted("public-command-id", false)
        assertEquals(490L, trace.snapshot().first().elapsedNanos)
        assertEquals("write_flush_success", trace.snapshot().first().result)
        assertNull(trace.snapshot().last().elapsedNanos)
        assertEquals("write_failed", trace.snapshot().last().result)
        assertFalse(trace.publicText().contains("public-command-id"))
        assertFalse(trace.publicText().contains("signature"))
        assertFalse(trace.publicText().contains("command_seq"))
    }
    @Test fun boundedMemoryEvictsOldCorrelationAndMissingMeasurementRemainsExplicit() {
        val trace = EmergencyStopTrace({ 1000L }, 2)
        assertTrue(trace.publicText().contains("尚无"))
        repeat(4) {
            val token = trace.begin(it.toLong()); trace.bind(token, "id-$it", "device")
            trace.writeCompleted("id-$it", true)
        }
        assertEquals(2, trace.snapshot().size)
        trace.writeCompleted("id-0", true)
        assertEquals(2, trace.snapshot().size)
        val failure = trace.begin(2000)
        trace.failed(failure)
        assertEquals("dispatch_failed", trace.snapshot().last().result)
        assertNull(trace.snapshot().last().elapsedNanos)
        trace.bind(failure, "negative-clock", "device"); trace.writeCompleted("negative-clock", true)
        assertNull(trace.snapshot().last().elapsedNanos)
        assertEquals("write_failed", trace.snapshot().last().result)
    }
    @Test fun fixedPublicSinkIsOneLinePerAttemptAndFailuresNeverEscapeOrExposeRawFields() {
        val lines = mutableListOf<String>()
        val trace = EmergencyStopTrace({ 500L }, sink = {
            lines += it.publicLogLine()
            throw IllegalStateException("private diagnostic exception must not escape")
        })
        val token = trace.begin(10); trace.bind(token, "public-command-id", "device-test")
        trace.writeCompleted("public-command-id", true)
        trace.writeCompleted("public-command-id", false)
        trace.writeCompleted("not-correlated", true)
        assertEquals(2, lines.size); assertEquals(2, trace.snapshot().size)
        assertEquals("command_hash=226eaf8df824916b device_hash=0c71bb2d356a51d1 channel=DIRECT elapsed_ns=490 result=write_flush_success", lines[0])
        assertEquals("command_hash=226eaf8df824916b device_hash=0c71bb2d356a51d1 channel=DIRECT elapsed_ns=null result=write_failed", lines[1])
        val unsafeToken = trace.begin(10)
        trace.bind(unsafeToken, "raw-command-id\ncommand_seq=secret", "raw-device\npassword=secret token=secret sig=secret")
        trace.writeCompleted("raw-command-id\ncommand_seq=secret", true)
        val safe = lines.last()
        assertEquals(setOf("command_hash", "device_hash", "channel", "elapsed_ns", "result"),
            safe.split(" ").map { it.substringBefore('=') }.toSet())
        for (forbidden in listOf("raw-command-id", "raw-device", "password", "token", "sig=", "command_seq", "private diagnostic", "\n", "\r")) {
            assertFalse(safe.contains(forbidden))
        }
        assertEquals("write_flush_success", trace.snapshot().last().result)
        assertEquals(490L, trace.snapshot().last().elapsedNanos)
    }

}
