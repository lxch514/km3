package com.km3.console.router

import com.km3.console.data.*
import com.km3.console.link.Channel
import kotlinx.coroutines.CompletableDeferred
import kotlinx.coroutines.ExperimentalCoroutinesApi
import kotlinx.coroutines.launch
import kotlinx.coroutines.test.*
import org.junit.Assert.*
import org.junit.Test

@OptIn(ExperimentalCoroutinesApi::class)
class CommandRouterTest {
    @Test fun ackAndResultSameTickPreserveOrderedTimelineAndRawUnknown() = runTest {
        val direct = FakeTransport(Channel.DIRECT, true)
        val relay = FakeGateway(true)
        val router = CommandRouter(direct, relay, FakeClock(), backgroundScope)
        runCurrent()
        router.send(fixtureCommand("one"))
        direct.events.emit(LinkEvent.Ack("one", true))
        direct.events.emit(LinkEvent.Result("one", false, "unknown", "unconfirmed", "原始消息", mapOf("detail" to "事实")))
        runCurrent()
        val record = router.records.value.single()
        assertEquals(listOf(CommandPhase.PENDING, CommandPhase.SENT, CommandPhase.ACKED, CommandPhase.UNKNOWN), record.timeline.map { it.phase })
        assertEquals("原始消息", record.latest.result!!.message)
        assertEquals("unconfirmed", record.latest.result!!.completionBasis)
        assertEquals(CommandRouter.UNKNOWN_MESSAGE, record.latest.message)
        assertEquals(0, relay.sent.size)
    }
    @Test fun switchMarksUnknownNeverResendsAndLateResultResolves() = runTest {
        val direct = FakeTransport(Channel.DIRECT, true)
        val relay = FakeGateway(true)
        val router = CommandRouter(direct, relay, FakeClock(), backgroundScope)
        runCurrent()
        router.send(fixtureCommand("switch"))
        direct.connected.value = false; runCurrent()
        assertEquals(Channel.RELAY, router.channel.value)
        assertEquals(CommandPhase.UNKNOWN, router.records.value.single().latest.phase)
        assertTrue(relay.sent.isEmpty())
        direct.events.emit(LinkEvent.Result("switch", true, "confirmed", "feedback_reached", "到位")); runCurrent()
        assertEquals(CommandPhase.CONFIRMED, router.records.value.single().latest.phase)
        assertEquals(CommandPhase.UNKNOWN, router.records.value.single().timeline[2].phase)
        router.send(fixtureCommand("new"))
        assertEquals(listOf("new"), relay.sent.map { it.command.commandId })
        direct.connected.value = true; runCurrent()
        assertEquals(Channel.DIRECT, router.channel.value)
        assertEquals(CommandPhase.UNKNOWN, router.records.value.last().latest.phase)
    }
    @Test fun resultDeadlineIsFifteenSecondsAndOfflineStopFailsTruthfully() = runTest {
        val direct = FakeTransport(Channel.DIRECT, true)
        val relay = FakeGateway()
        val router = CommandRouter(direct, relay, FakeClock(), backgroundScope)
        runCurrent(); router.send(fixtureCommand("deadline")); runCurrent()
        advanceTimeBy(14999); runCurrent()
        assertEquals(CommandPhase.SENT, router.records.value.single().latest.phase)
        advanceTimeBy(1); runCurrent()
        assertEquals(CommandPhase.UNKNOWN, router.records.value.single().latest.phase)
        direct.connected.value = false; runCurrent()
        router.send(fixtureCommand("stop", 1))
        assertEquals(CommandPhase.FAILED, router.records.value.last().latest.phase)
        assertEquals(1, direct.sent.size); assertTrue(relay.sent.isEmpty())
    }
    @Test fun stopBypassesNormalWriteQueueAndRetainsSignedObject() = runTest {
        val direct = FakeTransport(Channel.DIRECT, true)
        val gate = CompletableDeferred<Unit>(); direct.firstWriteGate = gate
        val router = CommandRouter(direct, FakeGateway(), FakeClock(), backgroundScope)
        runCurrent()
        val first = fixtureCommand("first"); val queued = fixtureCommand("queued"); val stop = fixtureCommand("stop", 1)
        val a = launch { router.send(first) }; runCurrent()
        val b = launch { router.send(queued) }; runCurrent()
        router.send(stop)
        assertEquals(listOf("first", "stop"), direct.sent.map { it.command.commandId })
        assertSame(stop, direct.sent.last())
        gate.complete(Unit); a.join(); b.join()
        assertEquals(listOf("first", "stop", "queued"), direct.sent.map { it.command.commandId })
    }
    @Test fun queuedWriteIsCancelledOnDeviceOrAuthorityChange() = runTest {
        val direct = FakeTransport(Channel.DIRECT, true); val relay = FakeGateway(true)
        val gate = CompletableDeferred<Unit>(); direct.firstWriteGate = gate
        val router = CommandRouter(direct, relay, FakeClock(), backgroundScope)
        runCurrent()
        val a = launch { router.send(fixtureCommand("first")) }; runCurrent()
        val b = launch { router.send(fixtureCommand("queued")) }; runCurrent()
        direct.connected.value = false; runCurrent()
        gate.complete(Unit); a.join(); b.join()
        assertTrue(relay.sent.isEmpty())
        assertEquals(1, direct.sent.size)
        assertEquals(CommandPhase.UNKNOWN, router.records.value.first().latest.phase)
        assertEquals(CommandPhase.FAILED, router.records.value.last().latest.phase)
    }
    @Test fun emergencyStopDoesNotWaitForOptionalHistoryJournal() = runTest {
        val direct = FakeTransport(Channel.DIRECT, true); val gate = CompletableDeferred<Unit>()
        var journalStarted = false
        val router = CommandRouter(direct, FakeGateway(), FakeClock(), backgroundScope, journal = {
            journalStarted = true; gate.await()
        })
        runCurrent()
        val normal = launch { router.send(fixtureCommand("normal")) }; runCurrent()
        assertTrue(journalStarted); assertTrue(direct.sent.isEmpty())
        router.send(fixtureCommand("stop", 1))
        assertEquals(listOf("stop"), direct.sent.map { it.command.commandId })
        gate.complete(Unit); normal.join()
        assertEquals(listOf("stop", "normal"), direct.sent.map { it.command.commandId })
    }
    @Test fun contradictoryResultNeverPromotesToKnownOutcomeAndProperResultCanResolve() = runTest {
        val direct = FakeTransport(Channel.DIRECT, true); val router = CommandRouter(direct, FakeGateway(), FakeClock(), backgroundScope)
        runCurrent(); router.send(fixtureCommand("f6"))
        listOf(LinkEvent.Result("f6", true, "confirmed", "unconfirmed"),
            LinkEvent.Result("f6", true, "confirmed", null), LinkEvent.Result("f6", false, "confirmed", "write_ack"),
            LinkEvent.Result("f6", true, "failed", "write_ack")).forEach { result ->
            direct.events.emit(result); runCurrent()
            assertEquals(CommandPhase.UNKNOWN, router.records.value.single().latest.phase)
            assertEquals(result, router.records.value.single().latest.result)
        }
        direct.events.emit(LinkEvent.Result("f6", true, "confirmed", "write_ack")); runCurrent()
        assertEquals(CommandPhase.CONFIRMED, router.records.value.single().latest.phase)
    }
    @Test fun lateAcceptedAndRejectedAckRemainEvidenceWithoutClearingUnknown() = runTest {
        val direct = FakeTransport(Channel.DIRECT, true); val router = CommandRouter(direct, FakeGateway(), FakeClock(), backgroundScope)
        runCurrent(); router.send(fixtureCommand("late")); runCurrent(); advanceTimeBy(15000); runCurrent()
        direct.events.emit(LinkEvent.Ack("late", true)); runCurrent()
        assertEquals(CommandPhase.UNKNOWN, router.records.value.single().latest.phase)
        direct.events.emit(LinkEvent.Ack("late", false, "EREPLAY_DETECTED")); runCurrent()
        assertEquals(listOf(true, false), router.records.value.single().timeline.mapNotNull { it.ack?.accepted })
        assertEquals(CommandPhase.UNKNOWN, router.records.value.single().latest.phase)
        direct.events.emit(LinkEvent.Result("late", true, "confirmed", "feedback_reached")); runCurrent()
        assertEquals(CommandPhase.CONFIRMED, router.records.value.single().latest.phase)
    }
    @Test fun queueRevalidatesImmediatelyBeforeDispatchAndHistoryPrecedesWrite() = runTest {
        val direct = FakeTransport(Channel.DIRECT, true); val gate = CompletableDeferred<Unit>(); direct.firstWriteGate = gate
        var journaled = false; var allowed = true
        val router = CommandRouter(direct, FakeGateway(), FakeClock(), backgroundScope, journal = { journaled = true })
        runCurrent()
        val first = launch { router.send(fixtureCommand("first"), beforeDispatch = { assertTrue(journaled) }) }; runCurrent()
        val second = launch { router.send(fixtureCommand("second"), beforeDispatch = { require(allowed) { "状态已陈旧" } }) }; runCurrent()
        allowed = false; gate.complete(Unit); first.join(); second.join()
        assertEquals(listOf("first"), direct.sent.map { it.command.commandId })
        assertEquals(CommandPhase.FAILED, router.records.value.last().latest.phase)
    }
    @Test fun preparationPermitCannotCrossSwitchDuringSigning() = runTest {
        val direct = FakeTransport(Channel.DIRECT, true); val relay = FakeGateway(true)
        val router = CommandRouter(direct, relay, FakeClock(), backgroundScope)
        runCurrent(); val epoch = router.dispatchEpoch()
        direct.connected.value = false; runCurrent()
        router.send(fixtureCommand("signed-before-switch"), epoch)
        assertTrue(direct.sent.isEmpty()); assertTrue(relay.sent.isEmpty())
        assertEquals(CommandPhase.FAILED, router.records.value.single().latest.phase)
    }
    @Test fun realRelaySentAckedAndCompletedSameFramePreserveAck() = runTest {
        val direct = FakeTransport(Channel.DIRECT, false); val relay = FakeGateway(true)
        val router = CommandRouter(direct, relay, FakeClock(), backgroundScope)
        runCurrent(); router.send(fixtureCommand("relay-real"))
        val sent = """{"type":"command_state","ts":"2026-11-06T00:00:00Z","payload":{"command_id":"relay-real","status":"sent"}}"""
        val acked = """{"type":"command_state","ts":"2026-11-06T00:00:00Z","payload":{"command_id":"relay-real","status":"acked"}}"""
        val completed = """{"type":"command_state","ts":"2026-11-06T00:00:00Z","payload":{"command_id":"relay-real","status":"completed","result":{"command_id":"relay-real","success":true,"message":"实际结果","data":{"execution_state":"confirmed","completion_basis":"write_ack"}}}}"""
        listOf(sent, acked, completed).forEach { raw ->
            com.km3.console.link.LinkProtocol.relay(raw, "device-test", 1000).forEach { relay.events.emit(it) }
        }
        runCurrent()
        val timeline = router.records.value.single().timeline
        assertEquals(CommandPhase.CONFIRMED, timeline.last().phase)
        val ack = timeline.single { it.phase == CommandPhase.ACKED }.ack!!
        assertTrue(ack.accepted); assertEquals("2026-11-06T00:00:00Z", ack.reportedAt)
        assertEquals("write_ack", timeline.last().result!!.completionBasis)
        assertTrue(timeline.indexOfFirst { it.phase == CommandPhase.ACKED } < timeline.lastIndex)
    }
    @Test fun serverQueuedIsNotAckAndAckRejectionIsTerminal() = runTest {
        val direct = FakeTransport(Channel.DIRECT, false); val relay = FakeGateway(true)
        val router = CommandRouter(direct, relay, FakeClock(), backgroundScope)
        runCurrent(); router.send(fixtureCommand("queued"))
        relay.events.emit(LinkEvent.ServerState("queued", "queued")); runCurrent()
        assertEquals(CommandPhase.PENDING, router.records.value.single().latest.phase)
        assertFalse(router.records.value.single().timeline.any { it.ack != null })
        direct.events.emit(LinkEvent.Ack("queued", true)); runCurrent()
        assertEquals(CommandPhase.PENDING, router.records.value.single().latest.phase)
        relay.events.emit(LinkEvent.Ack("queued", false, "EKEY_REVOKED")); runCurrent()
        relay.events.emit(LinkEvent.Result("queued", true, "confirmed")); runCurrent()
        assertEquals(CommandPhase.FAILED, router.records.value.single().latest.phase)
    }
}
