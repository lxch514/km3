package com.km3.console.router

import com.km3.console.data.*
import com.km3.console.link.Channel
import com.km3.console.link.LinkProtocol
import kotlinx.coroutines.ExperimentalCoroutinesApi
import kotlinx.coroutines.test.*
import org.junit.Assert.*
import org.junit.Test

/** Server JSON fixtures reproduce source contracts, not a capture of the field WebSocket frames. */
@OptIn(ExperimentalCoroutinesApi::class)
class CommandRouterServerStateTest {
    private val placeholder = """"success":false,"message":"emergency dispatched; confirmation pending","data":{"execution_state":"unknown","completion_basis":"unconfirmed"}"""
    private val confirmed = """"success":true,"message":"到位","data":{"execution_state":"confirmed","completion_basis":"feedback_reached"}"""
    private fun state(id: String, status: String, resultFields: String? = placeholder): LinkEvent.ServerState {
        val result = resultFields?.let { ",\"result\":{\"command_id\":\"$id\",$it}" } ?: ""
        val raw = """{"type":"command_state","ts":"2026-11-08T17:29:49.840Z","payload":{"command_id":"$id","status":"$status"$result}}"""
        return LinkProtocol.relay(raw, "device-test", 1000).single() as LinkEvent.ServerState
    }

    @Test fun emergencyPendingPlaceholderThenAckedThenCompletedPreservesAckAndSendsExactlyOnce() = runTest {
        val direct = FakeTransport(Channel.DIRECT, false); val relay = FakeGateway(true)
        val router = CommandRouter(direct, relay, FakeClock(), backgroundScope)
        runCurrent()
        val stop = fixtureCommand("estop-placeholder", 1)
        router.send(stop)
        relay.events.emit(state("estop-placeholder", "pending")); runCurrent()
        assertEquals(CommandPhase.PENDING, router.records.value.single().latest.phase)
        assertTrue(router.records.value.single().timeline.none { it.result != null || it.phase == CommandPhase.UNKNOWN })
        relay.events.emit(state("estop-placeholder", "acked")); runCurrent()
        val ack = router.records.value.single().latest
        assertEquals(CommandPhase.ACKED, ack.phase)
        assertTrue(ack.ack!!.accepted)
        assertEquals("2026-11-08T17:29:49.840Z", ack.ack!!.reportedAt)
        assertEquals(1000L, ack.ack!!.receivedAtMonotonicMs)
        assertNull(ack.result)
        relay.events.emit(state("estop-placeholder", "completed", confirmed)); runCurrent()
        val record = router.records.value.single()
        assertEquals(listOf(CommandPhase.PENDING, CommandPhase.SENT, CommandPhase.PENDING,
            CommandPhase.ACKED, CommandPhase.CONFIRMED), record.timeline.map { it.phase })
        assertEquals("feedback_reached", record.latest.result!!.completionBasis)
        assertEquals(1, relay.sent.size); assertSame(stop, relay.sent.single()); assertTrue(direct.sent.isEmpty())
    }

    @Test fun everyNonterminalStatusIgnoresBothUnknownAndConfirmedEmbeddedResults() = runTest {
        val relay = FakeGateway(true)
        val router = CommandRouter(FakeTransport(Channel.DIRECT, false), relay, FakeClock(), backgroundScope)
        runCurrent()
        for (status in listOf("pending", "queued", "sent", "acked")) {
            for ((index, fields) in listOf(placeholder, confirmed).withIndex()) {
                val id = "$status-$index"
                router.send(fixtureCommand(id, 1))
                relay.events.emit(state(id, status, fields)); runCurrent()
                val record = router.records.value.last()
                val expected = when (status) { "pending", "queued" -> CommandPhase.PENDING
                    "sent" -> CommandPhase.SENT; else -> CommandPhase.ACKED }
                assertEquals(id, expected, record.latest.phase)
                assertTrue(id, record.timeline.none { it.result != null || it.phase == CommandPhase.UNKNOWN || it.phase == CommandPhase.CONFIRMED })
                assertEquals(status == "acked", record.latest.ack != null)
            }
        }
        assertEquals(8, relay.sent.size)
    }

    @Test fun completedBeforeLatePendingAckedAndDuplicateResultsCannotRegressAcrossEitherLink() = runTest {
        for (source in listOf(Channel.DIRECT, Channel.RELAY)) {
            val direct = FakeTransport(Channel.DIRECT, source == Channel.DIRECT); val relay = FakeGateway(true)
            val router = CommandRouter(direct, relay, FakeClock(), backgroundScope)
            runCurrent()
            val id = "out-of-order-$source"
            router.send(fixtureCommand(id, 1))
            val result = state(id, "completed", confirmed).result!!
            router.accept(source, if (source == Channel.DIRECT) result else state(id, "completed", confirmed))
            val completed = router.records.value.single()
            assertEquals(CommandPhase.CONFIRMED, completed.latest.phase)
            for (incoming in listOf(Channel.DIRECT, Channel.RELAY)) {
                for (status in listOf("pending", "queued", "sent", "acked", "failed", "timeout", "cancelled", "completed")) {
                    router.accept(incoming, state(id, status))
                }
                router.accept(incoming, result)
                router.accept(incoming, LinkEvent.Ack(id, false, "EREPLAY_DETECTED"))
            }
            advanceTimeBy(15000); runCurrent()
            assertEquals(completed, router.records.value.single())
            assertEquals(1, direct.sent.size + relay.sent.size)
        }
    }

    @Test fun wrongLinkCannotSupplyAckOrResultForRelayCommand() = runTest {
        val direct = FakeTransport(Channel.DIRECT, false); val relay = FakeGateway(true)
        val router = CommandRouter(direct, relay, FakeClock(), backgroundScope)
        runCurrent(); router.send(fixtureCommand("wrong-link", 1))
        val sent = router.records.value.single()
        router.accept(Channel.DIRECT, state("wrong-link", "acked"))
        router.accept(Channel.DIRECT, state("wrong-link", "completed", confirmed))
        assertEquals(sent, router.records.value.single())
        router.accept(Channel.RELAY, state("wrong-link", "completed", confirmed))
        assertEquals(CommandPhase.CONFIRMED, router.records.value.single().latest.phase)
    }

    @Test fun trueTerminalUnknownRetainsRawResultAndCanLaterResolve() = runTest {
        val relay = FakeGateway(true)
        val router = CommandRouter(FakeTransport(Channel.DIRECT, false), relay, FakeClock(), backgroundScope)
        runCurrent(); router.send(fixtureCommand("terminal-unknown", 1))
        // The server stores success=false as failed even when device execution remains unknown.
        val unknown = state("terminal-unknown", "failed")
        router.accept(Channel.RELAY, unknown)
        assertEquals(CommandPhase.UNKNOWN, router.records.value.single().latest.phase)
        assertEquals(unknown.result, router.records.value.single().latest.result)
        assertEquals("unconfirmed", router.records.value.single().latest.result!!.completionBasis)
        router.accept(Channel.RELAY, state("terminal-unknown", "acked"))
        assertEquals(CommandPhase.UNKNOWN, router.records.value.single().latest.phase)
        assertEquals(listOf(true), router.records.value.single().timeline.mapNotNull { it.ack?.accepted })
        router.accept(Channel.RELAY, state("terminal-unknown", "completed", confirmed))
        assertEquals(CommandPhase.CONFIRMED, router.records.value.single().latest.phase)
        assertEquals(1, relay.sent.size)
    }

    @Test fun terminalInvalidCompletionBasisRemainsUnknownUntilValidConfirmation() = runTest {
        val relay = FakeGateway(true)
        val router = CommandRouter(FakeTransport(Channel.DIRECT, false), relay, FakeClock(), backgroundScope)
        runCurrent(); router.send(fixtureCommand("invalid-basis", 1))
        val invalid = listOf(
            """"success":true,"data":{"execution_state":"confirmed","completion_basis":"unconfirmed"}""",
            """"success":true,"data":{"execution_state":"confirmed","completion_basis":"other"}""",
            """"success":true,"data":{"execution_state":"confirmed"}""",
            """"success":false,"data":{"execution_state":"confirmed","completion_basis":"feedback_reached"}""",
            """"success":true,"data":{"execution_state":"failed","completion_basis":"write_ack"}"""
        )
        for (fields in invalid) {
            val event = state("invalid-basis", "completed", fields)
            router.accept(Channel.RELAY, event)
            assertEquals(CommandPhase.UNKNOWN, router.records.value.single().latest.phase)
            assertEquals(event.result, router.records.value.single().latest.result)
        }
        router.accept(Channel.RELAY, state("invalid-basis", "completed", confirmed))
        assertEquals(CommandPhase.CONFIRMED, router.records.value.single().latest.phase)
    }

    @Test fun terminalFailedExecutionAndRejectedStatusesRemainTerminal() = runTest {
        val relay = FakeGateway(true)
        val router = CommandRouter(FakeTransport(Channel.DIRECT, false), relay, FakeClock(), backgroundScope)
        runCurrent()
        for (status in listOf("completed", "failed", "timeout", "cancelled")) {
            val id = "failed-result-$status"
            router.send(fixtureCommand(id, 1))
            val failed = state(id, status, """"success":false,"data":{"execution_state":"failed","completion_basis":"unconfirmed"}""")
            router.accept(Channel.RELAY, failed)
            assertEquals(CommandPhase.FAILED, router.records.value.last().latest.phase)
            assertEquals(failed.result, router.records.value.last().latest.result)
            val terminal = router.records.value.last()
            router.accept(Channel.RELAY, state(id, "completed", confirmed))
            router.accept(Channel.RELAY, state(id, "acked"))
            assertEquals(terminal, router.records.value.last())
        }
        for (status in listOf("failed", "cancelled")) {
            val id = "rejected-$status"
            router.send(fixtureCommand(id, 1))
            router.accept(Channel.RELAY, state(id, status, null).copy(errorCode = "EPERMISSION"))
            val rejected = router.records.value.last()
            assertEquals(CommandPhase.FAILED, rejected.latest.phase)
            assertEquals("EPERMISSION", rejected.latest.message)
            router.accept(Channel.RELAY, state(id, "completed", confirmed))
            assertEquals(rejected, router.records.value.last())
        }
    }

    @Test fun unrecognizedServerStatusCannotPromoteEmbeddedResult() = runTest {
        val relay = FakeGateway(true)
        val router = CommandRouter(FakeTransport(Channel.DIRECT, false), relay, FakeClock(), backgroundScope)
        runCurrent(); router.send(fixtureCommand("invalid-status", 1))
        // LinkProtocol rejects unknown wire statuses; preserve fail-closed behavior at the router boundary too.
        router.accept(Channel.RELAY, state("invalid-status", "completed", confirmed).copy(status = "future-status"))
        assertEquals(CommandPhase.UNKNOWN, router.records.value.single().latest.phase)
        assertNull(router.records.value.single().latest.result)
    }

    @Test fun disconnectKeepsUnknownThroughLatePlaceholderAndAckThenLateConfirmedResolvesWithoutRetry() = runTest {
        val direct = FakeTransport(Channel.DIRECT, false); val relay = FakeGateway(true)
        val router = CommandRouter(direct, relay, FakeClock(), backgroundScope)
        runCurrent(); router.send(fixtureCommand("disconnected", 1))
        relay.connected.value = false; runCurrent()
        assertEquals(CommandPhase.FAILED, router.records.value.single().latest.phase)
        router.accept(Channel.RELAY, state("disconnected", "pending"))
        assertEquals(CommandPhase.FAILED, router.records.value.single().latest.phase)
        router.accept(Channel.RELAY, state("disconnected", "acked"))
        assertEquals(CommandPhase.UNKNOWN, router.records.value.single().latest.phase)
        assertEquals(listOf(true), router.records.value.single().timeline.mapNotNull { it.ack?.accepted })
        direct.connected.value = true; runCurrent()
        router.accept(Channel.RELAY, state("disconnected", "completed", confirmed))
        assertEquals(CommandPhase.CONFIRMED, router.records.value.single().latest.phase)
        assertEquals(1, relay.sent.size); assertTrue(direct.sent.isEmpty())
    }

    @Test fun nonterminalPlaceholderDoesNotBypassFifteenSecondTimeoutOrResolveLateAck() = runTest {
        val relay = FakeGateway(true)
        val router = CommandRouter(FakeTransport(Channel.DIRECT, false), relay, FakeClock(), backgroundScope)
        runCurrent(); router.send(fixtureCommand("placeholder-timeout", 1)); runCurrent()
        router.accept(Channel.RELAY, state("placeholder-timeout", "pending"))
        advanceTimeBy(14999); runCurrent()
        assertEquals(CommandPhase.PENDING, router.records.value.single().latest.phase)
        advanceTimeBy(1); runCurrent()
        assertEquals(CommandPhase.UNKNOWN, router.records.value.single().latest.phase)
        router.accept(Channel.RELAY, state("placeholder-timeout", "acked"))
        assertEquals(CommandPhase.UNKNOWN, router.records.value.single().latest.phase)
        assertNotNull(router.records.value.single().timeline.single { it.ack != null }.ack)
        router.accept(Channel.RELAY, state("placeholder-timeout", "completed", confirmed))
        assertEquals(CommandPhase.CONFIRMED, router.records.value.single().latest.phase)
        assertEquals(1, relay.sent.size)
    }
}
