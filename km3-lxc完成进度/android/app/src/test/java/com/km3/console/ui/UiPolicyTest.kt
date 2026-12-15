package com.km3.console.ui

import com.km3.console.data.*
import com.km3.console.link.Channel
import org.junit.Assert.*
import org.junit.Test

class UiPolicyTest {
    @Test fun receiptAgeUsesRenderTimeAndPreservesUnknownBoundaries() {
        // A snapshot can arrive after the previous one-second tick (1000 ms).
        assertEquals("0 秒前收到", receiptAgeLabel(1100, 1200))
        assertEquals("1 秒前收到", receiptAgeLabel(1100, 2599))
        assertEquals("2 秒前收到", receiptAgeLabel(1100, 3100))
        assertEquals("接收时间未知", receiptAgeLabel(1201, 1200))
        assertEquals("接收时间未知", receiptAgeLabel(0, 1200))
        assertEquals("接收时间未知", receiptAgeLabel(-1, 1200))
        assertEquals("尚无有效状态", receiptAgeLabel(null, 1200))
    }
    private val ready = AppUiState(session = Session("operator", "operator"), selectedDeviceId = "fixture",
        devices = listOf(DeviceSummary("fixture", "fixture", true)),
        channel = Channel.DIRECT, freshness = Freshness.FRESH,
        publicIdentity = PublicIdentity("fingerprint", "", emptyList(), selfVerified = true))

    @Test fun staleOfflineUnknownAndReadOnlyCannotControl() {
        assertTrue(ordinaryControlAllowed(ready))
        assertFalse(ordinaryControlAllowed(ready.copy(devices = emptyList())))
        assertTrue(canEmergencyStop(ready.copy(devices = emptyList())))
        for (freshness in listOf(Freshness.STALE, Freshness.UNKNOWN, Freshness.OFFLINE)) {
            assertFalse(ordinaryControlAllowed(ready.copy(freshness = freshness)))
        }
        assertFalse(ordinaryControlAllowed(ready.copy(channel = Channel.OFFLINE)))
        assertFalse(ordinaryControlAllowed(ready.copy(session = Session("viewer", "viewer"))))
        assertFalse(ordinaryControlAllowed(ready.copy(publicIdentity = null)))
    }
    @Test fun emergencyStopIsIndependentOfFreshnessKeyAndOrdinaryAdmission() {
        assertTrue(canEmergencyStop(ready.copy(freshness = Freshness.STALE, publicIdentity = null)))
        assertFalse(canEmergencyStop(ready.copy(channel = Channel.OFFLINE)))
        assertTrue(canEmergencyStop(ready.copy(session = null)))
        assertFalse(ordinaryControlAllowed(ready.copy(session = null)))
        assertFalse(canEmergencyStop(ready.copy(selectedDeviceId = null)))
        assertTrue(canEmergencyStop(ready.copy(session = Session("viewer", "viewer"))))
    }
    @Test fun unknownAlwaysUsesExactOperatorMessage() {
        assertEquals("结果未知，请确认设备状态", stepLabel(CommandStep(CommandPhase.UNKNOWN, 1)))
        val result = LinkEvent.Result("id", false, "unknown", "unconfirmed")
        assertEquals(UNKNOWN_RESULT, stepLabel(CommandStep(CommandPhase.FAILED, 1, result = result)))
    }
    @Test fun writeAckCannotClaimPhysicalConfirmation() {
        val result = LinkEvent.Result("id", true, "confirmed", "write_ack")
        assertEquals("RESULT · 写入已确认，设备动作未核实", stepLabel(CommandStep(CommandPhase.CONFIRMED, 1, result = result)))
    }
    @Test fun receiptAndResultRemainTwoSeparateTimelineLabels() {
        val timeline = listOf(CommandStep(CommandPhase.ACKED, 1, ack = LinkEvent.Ack("id", true)),
            CommandStep(CommandPhase.CONFIRMED, 1, result = LinkEvent.Result("id", true, "confirmed", "feedback_reached")))
        assertTrue(stepLabel(timeline[0]).startsWith("ACK"))
        assertTrue(stepLabel(timeline[1]).startsWith("RESULT"))
    }
    @Test fun decimalRangeFailsClosedAndPreservesBounds() {
        assertTrue(valueInRange("0.100000000000000001", "0.1", "0.100000000000000002"))
        assertFalse(valueInRange("NaN", "0", "100"))
        assertFalse(valueInRange("10", "100", "0"))
        assertFalse(valueInRange("", "0", "100"))
        assertFalse(valueInRange("101", "0", "100"))
    }
    @Test fun serverMustBeHttpsAndCannotEmbedCredentials() {
        assertTrue(validServer("https://example.invalid"))
        assertFalse(validServer("http://example.invalid"))
        assertFalse(validServer("https://user:secret@example.invalid"))
        assertFalse(validServer("https://example.invalid/#fragment"))
    }
}
