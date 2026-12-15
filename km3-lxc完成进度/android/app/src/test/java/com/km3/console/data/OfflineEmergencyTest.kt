package com.km3.console.data

import com.km3.console.link.Channel
import com.km3.console.security.CommandSigner
import com.km3.console.ui.canEmergencyStop
import com.km3.console.ui.ordinaryControlAllowed
import kotlinx.coroutines.*
import kotlinx.coroutines.test.*
import org.junit.Assert.*
import org.junit.Test

@OptIn(ExperimentalCoroutinesApi::class)
class OfflineEmergencyTest {
    private suspend fun assertStopOnly(repo: DefaultConsoleRepository, direct: FakeTransport) {
        assertNull(repo.state.value.session)
        assertTrue(direct.connected.value)
        assertTrue(direct.connectCalls > 0)
        assertTrue(canEmergencyStop(repo.state.value))
        assertFalse(ordinaryControlAllowed(repo.state.value))
        try { repo.sendCommand("thruster.set_output"); fail("Ordinary controls require a live session") }
        catch (_: IllegalArgumentException) { }
        repo.emergencyStop()
        assertEquals("estop", direct.sent.last().command.commandType)
    }
    @Test fun noSessionStartupConnectsBeforeSuspendedServerBootstrapAndAllowsOnlyStop() = runTest {
        val direct = FakeTransport(Channel.DIRECT)
        val gate = CompletableDeferred<Unit>()
        val server = object : FakeGateway() {
            override suspend fun restoreSession(): Session? { gate.await(); return null }
        }
        val signer = FixtureSigner(); val store = MemoryLocalStore(); store.registerNewKey(signer.identity().keyId)
        val repo = DefaultConsoleRepository(direct, server, store, signer, FakeClock(), backgroundScope)
        assertFalse(direct.connected.value)
        val start = launch { repo.initialize() }; runCurrent()
        assertStopOnly(repo, direct)
        gate.complete(Unit); start.join(); runCurrent()
        assertStopOnly(repo, direct)
    }
    @Test fun running401And4001KeepDirectAndStopWhileRevokingOrdinarySession() = runTest {
        // Both REST 401 and WS 4001 normalize to SessionExpired in ServerLink.
        for (sourceCode in listOf("401", "4001")) {
            val direct = FakeTransport(Channel.DIRECT); val server = FakeGateway()
            val signer = FixtureSigner(); val store = MemoryLocalStore(); store.registerNewKey(signer.identity().keyId)
            val repo = DefaultConsoleRepository(direct, server, store, signer, FakeClock(), backgroundScope)
            repo.initialize(); repo.login("operator", charArrayOf('p')); runCurrent()
            store.ticket = "fixture-$sourceCode"
            server.events.emit(LinkEvent.SessionExpired); runCurrent()
            assertNull(store.ticket)
            assertStopOnly(repo, direct)
            assertEquals(1, direct.connectCalls)
            assertEquals("device-test", store.selected)
        }
    }
    @Test fun unreachableServerAndFailedLoginSettingsNeverTearDownDirectOrSelection() = runTest {
        val direct = FakeTransport(Channel.DIRECT)
        val server = object : FakeGateway() {
            override suspend fun restoreSession(): Session? = throw java.io.IOException("offline fixture")
            override suspend fun login(username: String, password: CharArray): Session = throw java.io.IOException("offline fixture")
            override suspend fun listDevices(): List<DeviceSummary> = throw java.io.IOException("offline fixture")
        }
        val signer = FixtureSigner(); val store = MemoryLocalStore(); store.registerNewKey(signer.identity().keyId)
        val repo = DefaultConsoleRepository(direct, server, store, signer, FakeClock(), backgroundScope)
        repo.initialize(); runCurrent(); assertStopOnly(repo, direct)
        repo.saveSettings(store.site)
        try { repo.login("operator", charArrayOf('p')); fail() } catch (_: java.io.IOException) { }
        try { repo.refreshDevices(); fail() } catch (_: java.io.IOException) { }
        runCurrent(); assertStopOnly(repo, direct)
        assertEquals(1, direct.connectCalls); assertEquals("device-test", store.selected)
        assertEquals(DefaultConsoleRepository.OFFLINE_NOTICE, repo.state.value.notice)
    }
    @Test fun sessionRevocationWhileSigningStillSendsSameDeviceStopButOrdinaryStaysDenied() = runTest {
        val direct = FakeTransport(Channel.DIRECT); val server = FakeGateway()
        val fixture = FixtureSigner(); val gate = CompletableDeferred<Unit>(); var signs = 0
        val signer = object : CommandSigner by fixture {
            override suspend fun sign(canonical: ByteArray): ByteArray { signs++; gate.await(); return fixture.sign(canonical) }
        }
        val store = MemoryLocalStore(); store.registerNewKey(fixture.identity().keyId)
        val repo = DefaultConsoleRepository(direct, server, store, signer, FakeClock(), backgroundScope)
        repo.initialize(); repo.login("operator", charArrayOf('p')); runCurrent()
        val stop = launch { repo.emergencyStop() }; runCurrent()
        server.events.emit(LinkEvent.SessionExpired); runCurrent()
        gate.complete(Unit); stop.join(); runCurrent()
        assertEquals(1, signs); assertEquals(1, direct.sent.size)
        assertTrue(canEmergencyStop(repo.state.value)); assertFalse(ordinaryControlAllowed(repo.state.value))
    }
    @Test fun activeLogoutStaysDisconnectedOnRestartWithoutErasingRememberedSelection() = runTest {
        val store = MemoryLocalStore(); val direct = FakeTransport(Channel.DIRECT); val server = FakeGateway()
        val signer = FixtureSigner(); val repo = DefaultConsoleRepository(direct, server, store, signer, FakeClock(), backgroundScope)
        repo.initialize(); repo.logout(); runCurrent()
        assertTrue(store.localSignedOut); assertFalse(direct.connected.value)
        assertEquals("device-test", store.selected)
        val nextDirect = FakeTransport(Channel.DIRECT)
        val next = DefaultConsoleRepository(nextDirect, FakeGateway(), store, signer, FakeClock(), backgroundScope)
        next.initialize(); runCurrent()
        assertFalse(nextDirect.connected.value); assertEquals(0, nextDirect.connectCalls)
        next.login("operator", charArrayOf('p')); runCurrent()
        assertFalse(store.localSignedOut); assertTrue(nextDirect.connected.value)
    }
}
