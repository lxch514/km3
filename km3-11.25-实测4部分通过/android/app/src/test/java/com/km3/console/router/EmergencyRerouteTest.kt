package com.km3.console.router

import com.km3.console.data.*
import com.km3.console.link.Channel
import kotlinx.coroutines.*
import kotlinx.coroutines.test.*
import org.junit.Assert.*
import org.junit.Test

@OptIn(ExperimentalCoroutinesApi::class)
class EmergencyRerouteTest {
    @Test fun signingEpochChangeAndImmediatelyBeforeDispatchUseCurrentChannelSameEnvelope() = runTest {
        val direct = FakeTransport(Channel.DIRECT, true); val relay = FakeGateway(true)
        val router = CommandRouter(direct, relay, FakeClock(), backgroundScope)
        runCurrent(); val signingEpoch = router.dispatchEpoch()
        direct.connected.value = false; runCurrent()
        val stop = fixtureCommand("signing-switch", 1)
        router.send(stop, signingEpoch)
        assertSame(stop, relay.sent.single()); assertTrue(direct.sent.isEmpty())
        relay.events.emit(LinkEvent.Result(stop.command.commandId, true, "confirmed", "write_ack")); runCurrent()
        direct.connected.value = true; runCurrent()
        val second = fixtureCommand("dispatch-switch", 1)
        router.send(second, beforeDispatch = { direct.connected.value = false })
        assertSame(second, relay.sent.last()); assertTrue(direct.sent.isEmpty())
        assertEquals(1, router.records.value.count { it.commandId == second.command.commandId })
    }
    @Test fun inflightSwitchRetriesIdenticalSignedObjectAndAcceptsOnlyAttemptedChannels() = runTest {
        val direct = FakeTransport(Channel.DIRECT, true); val relay = FakeGateway(true)
        val gate = CompletableDeferred<Unit>(); direct.firstWriteGate = gate
        val router = CommandRouter(direct, relay, FakeClock(), backgroundScope)
        runCurrent(); val stop = fixtureCommand("uncertain", 1)
        val send = launch { router.send(stop) }; runCurrent()
        relay.events.emit(LinkEvent.Result("uncertain", true, "confirmed", "write_ack")); runCurrent()
        assertEquals(CommandPhase.SENT, router.records.value.single().latest.phase)
        direct.connected.value = false; runCurrent(); gate.complete(Unit); send.join(); runCurrent()
        assertSame(stop, direct.sent.single()); assertSame(stop, relay.sent.single())
        assertEquals(direct.sent.single().envelopeJson, relay.sent.single().envelopeJson)
        direct.events.emit(LinkEvent.Ack("uncertain", true)); runCurrent()
        assertTrue(router.records.value.single().timeline.any { it.ack?.accepted == true })
        relay.events.emit(LinkEvent.Result("uncertain", true, "confirmed", "write_ack")); runCurrent()
        assertEquals(CommandPhase.CONFIRMED, router.records.value.single().latest.phase)
    }
    @Test fun uncertainWriteRetryIsBoundedAndOrdinaryCommandNeverRetries() = runTest {
        val direct = object : FakeTransport(Channel.DIRECT, true) {
            override suspend fun send(command: SignedCommand) { sent += command; throw java.io.IOException("uncertain") }
        }
        val relay = FakeGateway(true); val router = CommandRouter(direct, relay, FakeClock(), backgroundScope)
        runCurrent(); val stop = fixtureCommand("same-id", 1)
        router.send(stop); runCurrent()
        assertEquals(4, direct.sent.size); assertTrue(direct.sent.all { it === stop })
        assertEquals(CommandPhase.UNKNOWN, router.records.value.single().latest.phase)
        direct.connected.value = false; runCurrent(); direct.connected.value = true; runCurrent()
        assertEquals(4, direct.sent.size); assertTrue(relay.sent.isEmpty())
        router.send(fixtureCommand("ordinary")); runCurrent()
        assertEquals(1, direct.sent.count { it.command.commandId == "ordinary" })
        direct.connected.value = false; runCurrent()
        assertTrue(relay.sent.isEmpty())
    }
    @Test fun allUnavailableFailsVisiblyAndDeadlineStopsFurtherRetry() = runTest {
        val direct = FakeTransport(Channel.DIRECT); val relay = FakeGateway()
        val router = CommandRouter(direct, relay, FakeClock(), backgroundScope)
        runCurrent(); router.send(fixtureCommand("offline", 1))
        assertEquals(CommandPhase.FAILED, router.records.value.single().latest.phase)
        assertEquals(CommandRouter.EMERGENCY_OFFLINE, router.records.value.single().latest.message)
        assertTrue(direct.sent.isEmpty()); assertTrue(relay.sent.isEmpty())
        direct.connected.value = true; runCurrent()
        router.send(fixtureCommand("deadline", 1)); runCurrent()
        advanceTimeBy(15000); runCurrent()
        direct.connected.value = false; relay.connected.value = true; runCurrent()
        assertEquals(1, direct.sent.size); assertTrue(relay.sent.isEmpty())
    }
    @Test fun repeatedAcceptedAcksAcrossBothAttemptedChannelsPreserveOneReceiptAndNoRedundantUnknown() = runTest {
        val direct = FakeTransport(Channel.DIRECT, true); val relay = FakeGateway(true)
        val router = CommandRouter(direct, relay, FakeClock(), backgroundScope)
        runCurrent(); router.send(fixtureCommand("ack-dedup", 1))
        direct.connected.value = false; runCurrent()
        assertEquals(1, direct.sent.size); assertEquals(1, relay.sent.size)
        router.accept(Channel.DIRECT, LinkEvent.Ack("ack-dedup", true))
        val afterReceipt = router.records.value.single().timeline
        assertEquals(1, afterReceipt.count { it.ack != null })
        assertEquals(CommandPhase.UNKNOWN, afterReceipt.last().phase)
        val unknownCount = afterReceipt.count { it.phase == CommandPhase.UNKNOWN }
        repeat(2) {
            router.accept(Channel.DIRECT, LinkEvent.Ack("ack-dedup", true))
            router.accept(Channel.RELAY, LinkEvent.Ack("ack-dedup", true))
        }
        assertEquals(afterReceipt, router.records.value.single().timeline)
        assertEquals(unknownCount, router.records.value.single().timeline.count { it.phase == CommandPhase.UNKNOWN })
        router.accept(Channel.RELAY, LinkEvent.Result("ack-dedup", true, "confirmed", "write_ack"))
        router.accept(Channel.DIRECT, LinkEvent.Result("ack-dedup", true, "confirmed", "write_ack"))
        val completed = router.records.value.single().timeline
        assertEquals(1, completed.count { it.ack != null }); assertEquals(1, completed.count { it.result != null })
        assertTrue(completed.indexOfFirst { it.ack != null } < completed.indexOfFirst { it.result != null })
        assertEquals(CommandPhase.CONFIRMED, completed.last().phase)
    }

}
