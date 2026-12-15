package com.km3.console.router

import com.km3.console.data.*
import com.km3.console.link.Channel
import kotlinx.coroutines.*
import kotlinx.coroutines.test.*
import org.junit.Assert.*
import org.junit.Test

@OptIn(ExperimentalCoroutinesApi::class)
class EstopClearRouterTest {
    private suspend fun clear(id: String) = fixtureCommand(id).let { it.copy(command = it.command.copy(commandType = "estop.clear")) }
    @Test fun directOnlyEvenWhenCalledWithRelayAuthorityAndNoFallbackAfterLoss() = runTest {
        val direct = FakeTransport(Channel.DIRECT); val relay = FakeGateway(true)
        val router = CommandRouter(direct, relay, FakeClock(), backgroundScope); runCurrent()
        router.send(clear("relay-denied")); assertEquals(CommandPhase.FAILED, router.records.value.single().latest.phase)
        direct.connected.value = true; runCurrent(); router.send(clear("a-only"))
        direct.connected.value = false; runCurrent(); direct.connected.value = true; runCurrent()
        advanceTimeBy(15000); runCurrent()
        assertEquals(1, direct.sent.size); assertTrue(relay.sent.isEmpty())
        assertEquals(CommandPhase.UNKNOWN, router.records.value.last().latest.phase)
    }
    @Test fun clearWaitsForOrdinaryQueueAndRejectsEpochChangeBeforeWrite() = runTest {
        val direct = FakeTransport(Channel.DIRECT, true); val gate = CompletableDeferred<Unit>(); direct.firstWriteGate = gate
        val relay = FakeGateway(true); val router = CommandRouter(direct, relay, FakeClock(), backgroundScope)
        runCurrent(); val first = launch { router.send(fixtureCommand("normal")) }; runCurrent()
        val permit = router.directDispatchEpoch(); val queued = launch { router.send(clear("clear"), permit) }; runCurrent()
        assertEquals(listOf("normal"), direct.sent.map { it.command.commandId })
        direct.connected.value = false; runCurrent(); gate.complete(Unit); first.join(); queued.join()
        assertEquals(listOf("normal"), direct.sent.map { it.command.commandId }); assertTrue(relay.sent.isEmpty())
        assertEquals(CommandPhase.FAILED, router.records.value.last().latest.phase)
    }
    @Test fun journalFailureAndCancellationNeverWriteOrRetryClear() = runTest {
        val direct = FakeTransport(Channel.DIRECT, true); val relay = FakeGateway(true)
        val failed = CommandRouter(direct, relay, FakeClock(), backgroundScope, journal = { error("synthetic history failure") })
        runCurrent(); failed.send(clear("history-failure"))
        assertEquals(CommandPhase.FAILED, failed.records.value.single().latest.phase)
        val gate = CompletableDeferred<Unit>()
        val cancelled = CommandRouter(direct, relay, FakeClock(), backgroundScope, journal = { gate.await() })
        runCurrent(); val send = launch { cancelled.send(clear("cancel")) }; runCurrent(); send.cancelAndJoin()
        direct.connected.value = false; runCurrent(); direct.connected.value = true; runCurrent()
        assertTrue(direct.sent.isEmpty()); assertTrue(relay.sent.isEmpty())
        assertEquals(CommandPhase.UNKNOWN, cancelled.records.value.single().latest.phase)
    }
    @Test fun clearCannotUseEstopPriorityBypass() = runTest {
        val direct = FakeTransport(Channel.DIRECT, true); val router = CommandRouter(direct, FakeGateway(), FakeClock(), backgroundScope)
        runCurrent(); val c = clear("p1")
        try { router.send(c.copy(command = c.command.copy(priority = 1))); fail() } catch (_: IllegalArgumentException) { }
        assertTrue(direct.sent.isEmpty())
    }
}
