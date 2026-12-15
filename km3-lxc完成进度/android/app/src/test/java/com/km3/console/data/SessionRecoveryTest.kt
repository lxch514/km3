package com.km3.console.data

import com.km3.console.link.Channel
import com.km3.console.ui.canEmergencyStop
import com.km3.console.ui.ordinaryControlAllowed
import kotlinx.coroutines.*
import kotlinx.coroutines.test.*
import org.junit.Assert.*
import org.junit.Test

@OptIn(ExperimentalCoroutinesApi::class)
class SessionRecoveryTest {
    @Test fun unreachableCandidateRestoresSessionAndRelayWithoutRestartOrLogin() = runTest {
        val direct = FakeTransport(Channel.DIRECT); val store = MemoryLocalStore().apply { ticket = "candidate" }
        var reachable = false; var requests = 0
        val server = object : FakeGateway() {
            override suspend fun restoreSession(): Session {
                requests++
                if (!reachable) throw java.io.IOException("offline")
                return Session("operator", "operator")
            }
        }
        val signer = FixtureSigner(); store.registerNewKey(signer.identity().keyId)
        val repo = DefaultConsoleRepository(direct, server, store, signer, FakeClock(), backgroundScope)
        repo.initialize(); runCurrent()
        assertEquals(1, requests); assertNull(repo.state.value.session)
        assertTrue(canEmergencyStop(repo.state.value)); assertFalse(ordinaryControlAllowed(repo.state.value))
        try { repo.sendCommand("thruster.set_output"); fail() } catch (_: IllegalArgumentException) { }
        repo.emergencyStop(); assertEquals(1, direct.sent.size)
        advanceTimeBy(1000); runCurrent(); assertEquals(2, requests)
        reachable = true; advanceTimeBy(2000); runCurrent()
        assertEquals(Session("operator", "operator"), repo.state.value.session)
        assertTrue(server.connected.value); assertTrue(direct.connected.value)
        assertEquals(1, direct.connectCalls)
        assertEquals("candidate", store.ticket)
    }
    @Test fun networkFailureAfterLiveSessionWithdrawsOrdinaryRoleUntilRevalidated() = runTest {
        val direct = FakeTransport(Channel.DIRECT); val store = MemoryLocalStore().apply { ticket = "candidate" }
        var reachable = true
        val server = object : FakeGateway() {
            override suspend fun restoreSession(): Session {
                if (!reachable) throw java.io.IOException("offline")
                return Session("operator", "operator")
            }
        }
        val signer = FixtureSigner(); store.registerNewKey(signer.identity().keyId)
        val repo = DefaultConsoleRepository(direct, server, store, signer, FakeClock(), backgroundScope)
        repo.initialize(); runCurrent(); assertNotNull(repo.state.value.session)
        reachable = false
        server.events.emit(LinkEvent.ServerUnavailable); runCurrent()
        assertNull(repo.state.value.session); assertFalse(ordinaryControlAllowed(repo.state.value))
        assertTrue(direct.connected.value); assertTrue(canEmergencyStop(repo.state.value))
        assertEquals("candidate", store.ticket)
        try { repo.sendCommand("thruster.set_output"); fail() } catch (_: IllegalArgumentException) { }
        repo.emergencyStop(); assertEquals(1, direct.sent.size)
        reachable = true; advanceTimeBy(1000); runCurrent()
        assertNotNull(repo.state.value.session); assertTrue(server.connected.value)
        assertEquals(1, direct.connectCalls)
    }
    @Test fun logoutDuringUncooperativeRecoveryCannotPublishLateRoleOrReopenDirect() = runTest {
        val direct = FakeTransport(Channel.DIRECT); val store = MemoryLocalStore().apply { ticket = "candidate" }
        var requests = 0; val gate = CompletableDeferred<Unit>()
        val server = object : FakeGateway() {
            override suspend fun restoreSession(): Session {
                if (++requests == 1) throw java.io.IOException("initial offline")
                withContext(NonCancellable) { gate.await() }
                return Session("operator", "operator")
            }
        }
        val repo = DefaultConsoleRepository(direct, server, store, FixtureSigner(), FakeClock(), backgroundScope)
        repo.initialize(); runCurrent(); advanceTimeBy(1000); runCurrent()
        assertEquals(2, requests)
        repo.logout(); runCurrent(); gate.complete(Unit); runCurrent()
        assertNull(repo.state.value.session); assertFalse(direct.connected.value); assertFalse(server.connected.value)
        assertTrue(store.localSignedOut); assertNull(store.ticket)
        advanceTimeBy(60000); runCurrent(); assertEquals(2, requests)
        repo.login("operator", charArrayOf('p')); runCurrent()
        assertNotNull(repo.state.value.session); assertFalse(store.localSignedOut); assertTrue(direct.connected.value)
    }
    @Test fun revokedCandidateStopsRecoveryAndBackoffIsSingleAndCapped() = runTest {
        val direct = FakeTransport(Channel.DIRECT); val store = MemoryLocalStore().apply { ticket = "candidate" }
        var requests = 0; var revoked = false
        val server = object : FakeGateway() {
            override suspend fun restoreSession(): Session? {
                requests++
                if (revoked) { store.writeBearer(null); events.emit(LinkEvent.SessionExpired); return null }
                throw java.io.IOException("offline")
            }
        }
        val repo = DefaultConsoleRepository(direct, server, store, FixtureSigner(), FakeClock(), backgroundScope)
        repo.initialize(); runCurrent()
        // 1 initial + attempts at 1,3,7,15,31,61 seconds, with no polling or concurrent jobs.
        advanceTimeBy(61000); runCurrent(); assertEquals(7, requests)
        revoked = true; advanceTimeBy(30000); runCurrent()
        assertEquals(8, requests); assertNull(store.ticket); assertNull(repo.state.value.session)
        advanceTimeBy(300000); runCurrent(); assertEquals(8, requests)
        assertTrue(direct.connected.value); assertEquals(1, direct.connectCalls)
    }
}
