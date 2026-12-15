package com.km3.console.data

import com.km3.console.link.Channel
import kotlinx.coroutines.ExperimentalCoroutinesApi
import kotlinx.coroutines.CompletableDeferred
import kotlinx.coroutines.launch
import com.km3.console.security.CommandSigner
import kotlinx.coroutines.test.*
import org.junit.Assert.*
import org.junit.Test

@OptIn(ExperimentalCoroutinesApi::class)
class RepositoryTest {
    @Test fun freshnessSequenceBootSwitchAndDeviceSelectionPreserveFacts() = runTest {
        val clock = FakeClock(); val direct = FakeTransport(Channel.DIRECT); val server = FakeGateway()
        val repo = DefaultConsoleRepository(direct, server, MemoryLocalStore(), FixtureSigner(), clock, backgroundScope)
        runCurrent(); repo.initialize(); runCurrent()
        fun snapshot(boot: String?, seq: String?, values: Map<String,String> = mapOf("measured.speed" to "12")) =
            DeviceSnapshot("device-test", boot, seq, null, clock.now, setOf("thruster", "thruster.set_output"), values, Channel.DIRECT, validity = "VALIDITY_VALID", maxAgeMs = 3000, clockDomain = "device-monotonic",
                sampleMonotonicUs = "1000000", receivedMonotonicUs = "1000000")
        direct.events.emit(LinkEvent.Status(snapshot("boot-one", "2"))); runCurrent()
        assertEquals(Freshness.FRESH, repo.state.value.freshness)
        direct.events.emit(LinkEvent.Status(snapshot("boot-one", "1", mapOf("measured.speed" to "0")))); runCurrent()
        assertEquals("12", repo.state.value.snapshot!!.values["measured.speed"])
        clock.now += 3001; advanceTimeBy(1000); runCurrent()
        assertEquals(Freshness.STALE, repo.state.value.freshness)
        direct.events.emit(LinkEvent.Status(snapshot("boot-two", "1", emptyMap()))); runCurrent()
        assertEquals(Freshness.FRESH, repo.state.value.freshness)
        assertTrue(repo.state.value.snapshot!!.values.isEmpty())
        direct.events.emit(LinkEvent.Status(snapshot("boot-one", "3"))); runCurrent()
        assertEquals("boot-two", repo.state.value.snapshot!!.bootId)
        repo.refreshDevices(); repo.selectDevice("device-other"); runCurrent()
        assertNull(repo.state.value.snapshot); assertTrue(repo.state.value.capabilities.isEmpty())
        direct.events.emit(LinkEvent.Status(snapshot("boot-two", "2"))); runCurrent()
        assertNull(repo.state.value.snapshot)
    }
    @Test fun missingMetadataIsUnknownAndRelayNeverOverridesDirectStatus() = runTest {
        val clock = FakeClock(); val direct = FakeTransport(Channel.DIRECT); val server = FakeGateway(true)
        val repo = DefaultConsoleRepository(direct, server, MemoryLocalStore(), FixtureSigner(), clock, backgroundScope)
        runCurrent(); repo.initialize(); runCurrent()
        server.events.emit(LinkEvent.Status(DeviceSnapshot("device-test", "relay", "1", null,
            clock.now, setOf("wrong"), emptyMap(), Channel.RELAY))); runCurrent()
        assertNull(repo.state.value.snapshot)
        direct.events.emit(LinkEvent.Status(DeviceSnapshot("device-test", null, null, null,
            clock.now, setOf("unsafe-default"), emptyMap(), Channel.DIRECT))); runCurrent()
        assertEquals(Freshness.UNKNOWN, repo.state.value.freshness)
        assertTrue(repo.state.value.capabilities.isEmpty())
        direct.connected.value = false; server.connected.value = false; runCurrent()
        assertEquals(Freshness.OFFLINE, repo.state.value.freshness)
    }
    @Test fun unknownSequenceMaxAgeAndAlreadyOldSourceCannotBecomeFresh() = runTest {
        val clock = FakeClock(); val direct = FakeTransport(Channel.DIRECT); val server = FakeGateway()
        val repo = DefaultConsoleRepository(direct, server, MemoryLocalStore(), FixtureSigner(), clock, backgroundScope)
        runCurrent(); repo.initialize(); runCurrent()
        fun report(boot: String, seq: String?, maxAge: Long?, sample: String? = "1000000", received: String? = "1000000") =
            DeviceSnapshot("device-test", boot, seq, null, clock.now, setOf("thruster.set_output"), emptyMap(), Channel.DIRECT,
                validity = "VALIDITY_VALID", maxAgeMs = maxAge, clockDomain = "device-monotonic",
                sampleMonotonicUs = sample, receivedMonotonicUs = received)
        listOf(report("boot0", "0", 3000), report("boot1", "1", 0), report("boot2", "1", null),
            report("boot3", "1", 3000, null), report("boot4", "1", 3000, received = null),
            report("boot5", "1", 3000, "2000000", "1000000")).forEach { snapshot ->
            direct.events.emit(LinkEvent.Status(snapshot)); runCurrent()
            assertEquals(Freshness.UNKNOWN, repo.state.value.freshness)
            assertTrue(repo.state.value.capabilities.isEmpty())
        }
        direct.events.emit(LinkEvent.Status(report("boot6", "1", 3000, "9007199254740993", "9007199258741993")))
        runCurrent(); assertEquals(Freshness.STALE, repo.state.value.freshness)
        direct.events.emit(LinkEvent.Status(report("boot7", "1", 3000, "18446744073709551000", "18446744073709551615")))
        runCurrent(); assertEquals(Freshness.FRESH, repo.state.value.freshness)
        clock.now += 3000; advanceTimeBy(1000); runCurrent()
        assertEquals(Freshness.STALE, repo.state.value.freshness)
    }
    @Test fun publicControlChecksRolesFreshnessAndCapabilitiesWithStopException() = runTest {
        val clock = FakeClock(); val direct = FakeTransport(Channel.DIRECT); val server = FakeGateway()
        val signer = FixtureSigner(); val store = MemoryLocalStore(); store.registerNewKey(signer.identity().keyId)
        val repo = DefaultConsoleRepository(direct, server, store, signer, clock, backgroundScope)
        runCurrent(); repo.initialize(); server.role = "viewer"; repo.login("viewer", charArrayOf('p'))
        try { repo.sendCommand("thruster.set_output", emptyMap(), 3, 15000); fail() } catch (_: IllegalArgumentException) { }
        repo.emergencyStop()
        assertTrue(direct.sent.all { it.command.commandType == "estop" })
        server.role = "operator"; repo.login("operator", charArrayOf('p'))
        try { repo.sendCommand("thruster.set_output", emptyMap(), 3, 15000); fail() } catch (_: IllegalArgumentException) { }
        repo.emergencyStop(); assertEquals("estop", direct.sent.last().command.commandType)
        direct.events.emit(LinkEvent.Status(DeviceSnapshot("device-test", "boot", "1", null,
            clock.now, setOf("thruster.set_output"), emptyMap(), Channel.DIRECT, validity = "VALIDITY_VALID",
            maxAgeMs = 3000, clockDomain = "device-monotonic", sampleMonotonicUs = "1000000", receivedMonotonicUs = "1000000",
            targets = listOf(TargetCapability("mock-one", "thruster", setOf("thruster.set_output"), emptyList(), "write_ack", true, "")))))
        runCurrent()
        try { repo.sendCommand("climb.set_velocity", emptyMap(), 3, 15000); fail() } catch (_: IllegalArgumentException) { }
        try { repo.sendCommand("thruster.set_output", mapOf("target_id" to "missing"), 3, 15000); fail() } catch (_: IllegalArgumentException) { }
        repo.sendCommand("thruster.set_output", mapOf("target_id" to "mock-one", "output_percent" to "10"), 3, 15000)
        assertEquals(3, direct.sent.size)
        clock.now += 3001
        try { repo.sendCommand("thruster.set_output", mapOf("target_id" to "mock-one"), 3, 15000); fail() } catch (_: IllegalArgumentException) { }
        repo.emergencyStop(); assertEquals(4, direct.sent.size)
    }
    @Test fun statusAgingDuringSigningPreventsOrdinaryDispatch() = runTest {
        val clock = FakeClock(); val direct = FakeTransport(Channel.DIRECT); val server = FakeGateway()
        val fixture = FixtureSigner(); val gate = CompletableDeferred<Unit>(); val store = MemoryLocalStore()
        store.registerNewKey(fixture.identity().keyId)
        val signer = object : CommandSigner by fixture {
            override suspend fun sign(canonical: ByteArray): ByteArray { gate.await(); return fixture.sign(canonical) }
        }
        val repo = DefaultConsoleRepository(direct, server, store, signer, clock, backgroundScope)
        runCurrent(); repo.initialize(); repo.login("operator", charArrayOf('p')); runCurrent()
        direct.events.emit(LinkEvent.Status(DeviceSnapshot("device-test", "boot", "1", null,
            clock.now, setOf("thruster.set_output"), emptyMap(), Channel.DIRECT, validity = "VALIDITY_VALID",
            maxAgeMs = 3000, clockDomain = "device-monotonic", sampleMonotonicUs = "1000000", receivedMonotonicUs = "1000000")))
        runCurrent()
        val pending = launch { repo.sendCommand("thruster.set_output", emptyMap(), 3, 15000) }; runCurrent()
        clock.now += 3001; gate.complete(Unit); pending.join(); runCurrent()
        assertTrue(direct.sent.isEmpty()); assertEquals(CommandPhase.FAILED, repo.state.value.commands.single().latest.phase)
    }
    @Test fun revocationClearsBearerCapabilitiesAndInflightWhileExportNeverDispatches() = runTest {
        val clock = FakeClock(); val direct = FakeTransport(Channel.DIRECT); val server = FakeGateway()
        val signer = FixtureSigner(); val debugSigner = FixtureSigner(); val store = MemoryLocalStore()
        store.registerNewKey(signer.identity().keyId); store.registerNewKey(debugSigner.identity().keyId)
        val repo = DefaultConsoleRepository(direct, server, store, signer, clock, backgroundScope, debugSigner = debugSigner)
        runCurrent(); repo.initialize()
        val password = "temporary".toCharArray(); repo.login("tester", password)
        assertTrue(password.all { it == '\u0000' })
        repo.signForExport("estop", emptyMap(), 1, 15000)
        assertTrue(direct.sent.isEmpty()); assertTrue(server.sent.isEmpty())
        val unknownKey = repo.signForExport("estop", emptyMap(), 1, 15000, true)
        assertEquals(debugSigner.identity().keyId, unknownKey.command.keyId)
        assertEquals(signer.identity().keyId, repo.state.value.publicIdentity!!.keyId)
        assertTrue(direct.sent.isEmpty()); assertTrue(server.sent.isEmpty())
        repo.emergencyStop(); runCurrent()
        store.ticket = "revoked"
        server.events.emit(LinkEvent.SessionExpired); runCurrent()
        assertNull(store.ticket); assertNull(repo.state.value.session)
        assertTrue(repo.state.value.capabilities.isEmpty())
        assertEquals(CommandPhase.SENT, repo.state.value.commands.single().latest.phase)
    }
}
