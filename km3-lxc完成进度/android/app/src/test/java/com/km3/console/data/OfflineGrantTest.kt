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
class OfflineGrantTest {
    private fun status() = LinkEvent.Status(DeviceSnapshot("device-test", "boot", "1", null, 1000,
        setOf("thruster.set_output"), emptyMap(), Channel.DIRECT, validity = "VALIDITY_VALID", maxAgeMs = 3000,
        clockDomain = "device-monotonic", sampleMonotonicUs = "1000000", receivedMonotonicUs = "1000000"))
    private suspend fun assertGrantDeniedButStopWorks(repo: DefaultConsoleRepository, direct: FakeTransport, store: MemoryLocalStore) {
        assertEquals("device-test", store.selected)
        assertEquals("device-test", repo.state.value.selectedDeviceId)
        assertEquals(Freshness.FRESH, repo.state.value.freshness)
        assertTrue(direct.connected.value); assertEquals(1, direct.connectCalls)
        assertTrue(canEmergencyStop(repo.state.value)); assertFalse(ordinaryControlAllowed(repo.state.value))
        try { repo.sendCommand("thruster.set_output"); fail("Missing current grant must deny ordinary control") }
        catch (rejected: IllegalArgumentException) { assertEquals("当前服务器授权列表不包含所选设备", rejected.message) }
        repo.emergencyStop()
        assertEquals("estop", direct.sent.last().command.commandType)
    }
    @Test fun coldBootMissingDeviceInLiveServerListKeepsLocalDirectStatusAndStop() = runTest {
        val direct = FakeTransport(Channel.DIRECT); val store = MemoryLocalStore()
        val server = object : FakeGateway() {
            override suspend fun restoreSession() = Session("operator", "operator")
        }.apply { deviceList = listOf(DeviceSummary("other-device", "other", true)) }
        val signer = FixtureSigner(); store.registerNewKey(signer.identity().keyId)
        val repo = DefaultConsoleRepository(direct, server, store, signer, FakeClock(), backgroundScope)
        repo.initialize(); runCurrent(); direct.events.emit(status()); runCurrent()
        assertNotNull(repo.state.value.session)
        assertGrantDeniedButStopWorks(repo, direct, store)
    }
    @Test fun automaticRecoveryEmptyGrantListKeepsExistingDirectSnapshotAndStop() = runTest {
        val direct = FakeTransport(Channel.DIRECT); val store = MemoryLocalStore().apply { ticket = "candidate" }
        var reachable = false
        val server = object : FakeGateway() {
            override suspend fun restoreSession(): Session {
                if (!reachable) throw java.io.IOException("offline")
                return Session("operator", "operator")
            }
        }.apply { deviceList = emptyList() }
        val signer = FixtureSigner(); store.registerNewKey(signer.identity().keyId)
        val repo = DefaultConsoleRepository(direct, server, store, signer, FakeClock(), backgroundScope)
        repo.initialize(); runCurrent(); direct.events.emit(status()); runCurrent()
        val oldStatus = repo.state.value.snapshot
        reachable = true; advanceTimeBy(1000); runCurrent()
        assertNotNull(repo.state.value.session); assertSame(oldStatus, repo.state.value.snapshot)
        assertGrantDeniedButStopWorks(repo, direct, store)
    }
    @Test fun refreshRemovedServerGrantKeepsDirectAndStatusButDeniesPreviouslyValidOrdinaryControl() = runTest {
        val direct = FakeTransport(Channel.DIRECT); val server = FakeGateway(); val store = MemoryLocalStore()
        val signer = FixtureSigner(); store.registerNewKey(signer.identity().keyId)
        val repo = DefaultConsoleRepository(direct, server, store, signer, FakeClock(), backgroundScope)
        repo.initialize(); repo.login("operator", charArrayOf('p')); runCurrent()
        direct.events.emit(status()); runCurrent()
        repo.sendCommand("thruster.set_output")
        assertEquals(1, direct.sent.size)
        val oldStatus = repo.state.value.snapshot
        server.deviceList = emptyList(); repo.refreshDevices(); runCurrent()
        assertSame(oldStatus, repo.state.value.snapshot)
        assertGrantDeniedButStopWorks(repo, direct, store)
    }
    @Test fun grantRemovedDuringSigningIsRecheckedBeforeOrdinaryDispatch() = runTest {
        val direct = FakeTransport(Channel.DIRECT); val server = FakeGateway(); val store = MemoryLocalStore()
        val fixture = FixtureSigner(); val gate = CompletableDeferred<Unit>()
        val signer = object : CommandSigner by fixture {
            override suspend fun sign(canonical: ByteArray): ByteArray { gate.await(); return fixture.sign(canonical) }
        }
        store.registerNewKey(signer.identity().keyId)
        val repo = DefaultConsoleRepository(direct, server, store, signer, FakeClock(), backgroundScope)
        repo.initialize(); repo.login("operator", charArrayOf('p')); runCurrent()
        direct.events.emit(status()); runCurrent()
        val pending = launch { repo.sendCommand("thruster.set_output") }; runCurrent()
        server.deviceList = emptyList(); repo.refreshDevices(); runCurrent()
        gate.complete(Unit); pending.join(); runCurrent()
        assertTrue(direct.sent.isEmpty())
        assertEquals(CommandPhase.FAILED, repo.state.value.commands.single().latest.phase)
        assertTrue(direct.connected.value); assertEquals("device-test", store.selected)
    }
}
