package com.km3.console.data

import com.km3.console.link.Channel
import com.km3.console.link.LinkProtocol
import com.km3.console.security.CommandSigner
import com.km3.console.security.CommandSecurity
import com.km3.console.ui.*
import kotlinx.coroutines.*
import kotlinx.coroutines.test.*
import km3.protocol.Km3
import org.junit.Assert.*
import org.junit.Test

@OptIn(ExperimentalCoroutinesApi::class)
class EstopClearTest {
    private class Fixture(scope: CoroutineScope, signerOverride: ((FixtureSigner) -> CommandSigner)? = null) {
        val direct = FakeTransport(Channel.DIRECT)
        val server = FakeGateway()
        val store = MemoryLocalStore()
        val clock = FakeClock()
        val signer = FixtureSigner()
        val repo = DefaultConsoleRepository(direct, server, store, signerOverride?.invoke(signer) ?: signer, clock, scope)
        suspend fun initialize() { store.registerNewKey(signer.identity().keyId); repo.initialize() }
        fun report(seq: String = "1", reasons: List<String> = listOf("shutdown"), boot: String = "boot") =
            DeviceSnapshot("device-test", boot, seq, null, clock.now, emptySet(), emptyMap(), Channel.DIRECT,
                validity = "VALIDITY_VALID", maxAgeMs = 3000, clockDomain = "device-monotonic",
                sampleMonotonicUs = "1000000", receivedMonotonicUs = "1000000", estopLatched = true,
                estopStateKnown = true, estopReasons = reasons, estopClearSupported = true)
    }
    @Test fun visibilityRequiresCurrentFreshDirectKnownLatchAndRuntimeSupportWithoutServerSession() {
        val snapshot = Fixture(backgroundScopeForPolicy()).report()
        val state = AppUiState(selectedDeviceId = "device-test", channel = Channel.DIRECT,
            snapshot = snapshot, freshness = Freshness.FRESH)
        assertTrue(canClearEstop(state))
        assertFalse(canClearEstop(state.copy(selectedDeviceId = "other")))
        assertFalse(canClearEstop(state.copy(channel = Channel.RELAY)))
        assertFalse(canClearEstop(state.copy(snapshot = snapshot.copy(channel = Channel.RELAY))))
        for (freshness in listOf(Freshness.STALE, Freshness.UNKNOWN, Freshness.OFFLINE))
            assertFalse(canClearEstop(state.copy(freshness = freshness)))
        assertFalse(canClearEstop(state.copy(snapshot = snapshot.copy(estopStateKnown = false))))
        assertFalse(canClearEstop(state.copy(snapshot = snapshot.copy(estopLatched = false))))
        assertFalse(canClearEstop(state.copy(snapshot = snapshot.copy(estopClearSupported = false))))
        assertEquals("shutdown、unclean_restart", estopReasonsLabel(listOf("shutdown", "unclean_restart")))
    }
    @Test fun blockerDisablesClearAndPreservesRuntimeIdInReason() {
        val snapshot = Fixture(backgroundScopeForPolicy()).report()
        val state = AppUiState(selectedDeviceId = "device-test", channel = Channel.DIRECT,
            snapshot = snapshot, freshness = Freshness.FRESH)
        assertTrue(snapshot.estopClearBlockers.isEmpty())
        assertTrue(canClearEstop(state))
        val blocked = state.copy(snapshot = snapshot.copy(estopClearBlockers = listOf("升降:一号:no_stop_predicate")))
        assertTrue(canShowEstopClear(blocked))
        assertFalse(canClearEstop(blocked))
        assertEquals("实例 升降:一号 未定义停止判据，无法解除整机急停锁存",
            estopClearBlockerLabel(blocked.snapshot!!.estopClearBlockers.single()))
        assertEquals("设备报告解除阻塞：x:future_reason", estopClearBlockerLabel("x:future_reason"))
        assertFalse(canShowEstopClear(blocked.copy(channel = Channel.RELAY)))
    }
    @Test fun blockerDuringConfirmationRejectsPrepareAndDispatchEvenAfterDisappearing() = runTest {
        val f = Fixture(backgroundScope); runCurrent(); f.initialize(); runCurrent()
        f.direct.events.emit(LinkEvent.Status(f.report())); runCurrent()
        val confirmation = f.repo.prepareEstopClear()
        f.direct.events.emit(LinkEvent.Status(f.report("2").copy(estopClearBlockers = listOf("lift:no_stop_predicate")))); runCurrent()
        expectRejected { f.repo.prepareEstopClear() }
        expectRejected { f.repo.clearEstop(confirmation) }
        f.direct.events.emit(LinkEvent.Status(f.report("3"))); runCurrent()
        expectRejected { f.repo.clearEstop(confirmation) }
        assertTrue(f.direct.sent.isEmpty()); assertTrue(f.server.sent.isEmpty())
        f.repo.clearEstop(f.repo.prepareEstopClear())
        assertEquals(1, f.direct.sent.size)
    }
    // No work is launched by the policy fixture: cancelled scope prevents repository collectors.
    private fun backgroundScopeForPolicy() = CoroutineScope(Job().apply { cancel() })

    @Test fun offlineSessionClearUsesSignedOrdinaryCommandAndConfirmedFeedbackOnly() = runTest {
        val f = Fixture(backgroundScope); runCurrent(); f.initialize(); runCurrent()
        f.direct.events.emit(LinkEvent.Status(f.report())); runCurrent()
        assertNull(f.repo.state.value.session)
        assertTrue(f.repo.state.value.devices.isEmpty())
        val confirmation = f.repo.prepareEstopClear()
        assertEquals("device-test", confirmation.deviceId); assertEquals(listOf("shutdown"), confirmation.reasons)
        val id = f.repo.clearEstop(confirmation); runCurrent()
        val signed = f.direct.sent.single()
        assertEquals("estop.clear", signed.command.commandType); assertEquals(3, signed.command.priority)
        assertTrue(signed.command.params.isEmpty()); assertTrue(f.server.sent.isEmpty())
        assertTrue(CommandSecurity.verifyCommand(signed.command, signed.sig,
            mapOf(f.signer.identity().keyId to CommandSecurity.decodeBase64(f.signer.identity().spkiBase64))))
        val wire = LinkProtocol.commandMessage(signed)
        assertEquals(Km3.MessageType.COMMAND, wire.type); assertFalse(wire.hasEstop())
        assertEquals(11, wire.command.typeValue); assertTrue(signed.envelopeJson.contains("\"type\":\"command\""))
        f.direct.events.emit(LinkEvent.Ack(id, true)); runCurrent()
        assertEquals(CommandPhase.ACKED, f.repo.state.value.commands.single().latest.phase)
        f.direct.events.emit(LinkEvent.Result(id, true, "confirmed", "feedback_reached", "解除后保持停止")); runCurrent()
        val latest = f.repo.state.value.commands.single().latest
        assertEquals(CommandPhase.CONFIRMED, latest.phase); assertTrue(stepLabel(latest).contains("反馈达到"))
        assertEquals(1, f.direct.sent.size) // No prior movement is resumed.
    }
    @Test fun confirmationRejectsChangedDeviceBootReasonsStateAndStaleTime() = runTest {
        val f = Fixture(backgroundScope); runCurrent(); f.initialize(); runCurrent()
        f.direct.events.emit(LinkEvent.Status(f.report())); runCurrent()
        val confirmation = f.repo.prepareEstopClear()
        f.direct.events.emit(LinkEvent.Status(f.report("2", listOf("unclean_restart")))); runCurrent()
        expectRejected { f.repo.clearEstop(confirmation) }
        f.direct.events.emit(LinkEvent.Status(f.report("3"))); runCurrent()
        val second = f.repo.prepareEstopClear()
        f.direct.events.emit(LinkEvent.Status(f.report("1", boot = "restarted"))); runCurrent()
        expectRejected { f.repo.clearEstop(second) }
        val third = f.repo.prepareEstopClear()
        f.direct.events.emit(LinkEvent.Status(f.report("2", boot = "restarted").copy(estopLatched = false))); runCurrent()
        expectRejected { f.repo.clearEstop(third) }
        f.direct.events.emit(LinkEvent.Status(f.report("3", boot = "restarted"))); runCurrent()
        val fourth = f.repo.prepareEstopClear(); f.clock.now += 3001
        expectRejected { f.repo.clearEstop(fourth) }
        assertTrue(f.direct.sent.isEmpty()); assertTrue(f.server.sent.isEmpty())
    }
    @Test fun changedDeviceAndDeliberateLogoutInvalidateConfirmation() = runTest {
        val f = Fixture(backgroundScope); runCurrent(); f.initialize(); runCurrent()
        f.direct.events.emit(LinkEvent.Status(f.report())); runCurrent()
        val confirmation = f.repo.prepareEstopClear()
        f.repo.login("operator", charArrayOf('x')); runCurrent()
        f.repo.selectDevice("device-other"); runCurrent()
        expectRejected { f.repo.clearEstop(confirmation) }
        f.repo.logout(); expectRejected { f.repo.clearEstop(confirmation) }
        assertTrue(f.direct.sent.isEmpty()); assertTrue(f.server.sent.isEmpty())
    }
    @Test fun pathRoundTripDuringConfirmationCannotBeReusedEvenWithIdenticalLatch() = runTest {
        val f = Fixture(backgroundScope); runCurrent(); f.initialize(); runCurrent()
        f.direct.events.emit(LinkEvent.Status(f.report())); runCurrent()
        val confirmation = f.repo.prepareEstopClear()
        f.direct.connected.value = false; f.server.connected.value = true; runCurrent()
        expectRejected { f.repo.clearEstop(confirmation) }
        f.direct.connected.value = true; runCurrent()
        f.direct.events.emit(LinkEvent.Status(f.report("2"))); runCurrent()
        expectRejected { f.repo.clearEstop(confirmation) }
        assertTrue(f.direct.sent.isEmpty()); assertTrue(f.server.sent.isEmpty())
    }
    @Test fun disconnectDuringSigningFailsWithoutRelayFallbackOrRetry() = runTest {
        val entered = CompletableDeferred<Unit>(); val gate = CompletableDeferred<Unit>()
        val f = Fixture(backgroundScope) { delegate -> object : CommandSigner by delegate {
            override suspend fun sign(canonical: ByteArray): ByteArray {
                entered.complete(Unit); gate.await(); return delegate.sign(canonical)
            }
        } }
        runCurrent(); f.initialize(); runCurrent(); f.server.connected.value = true
        f.direct.events.emit(LinkEvent.Status(f.report())); runCurrent()
        val confirmation = f.repo.prepareEstopClear()
        val sending = async { runCatching { f.repo.clearEstop(confirmation) } }; entered.await()
        f.direct.connected.value = false; runCurrent(); gate.complete(Unit)
        assertTrue(sending.await().isFailure)
        f.direct.connected.value = true; runCurrent(); advanceTimeBy(15000); runCurrent()
        assertTrue(f.direct.sent.isEmpty()); assertTrue(f.server.sent.isEmpty())
    }
    @Test fun serverSessionLossDoesNotInvalidateCurrentAConfirmation() = runTest {
        val f = Fixture(backgroundScope); runCurrent(); f.initialize(); f.repo.login("operator", charArrayOf('x')); runCurrent()
        f.direct.events.emit(LinkEvent.Status(f.report())); runCurrent()
        val confirmation = f.repo.prepareEstopClear()
        f.server.events.emit(LinkEvent.SessionExpired); runCurrent()
        assertNull(f.repo.state.value.session)
        f.repo.clearEstop(confirmation); assertEquals(1, f.direct.sent.size); assertTrue(f.server.sent.isEmpty())
    }
    @Test fun rejectionFailureUnknownAndLateEvidenceStayTruthfulWithoutAutomaticResend() = runTest {
        val f = Fixture(backgroundScope); runCurrent(); f.initialize(); runCurrent()
        f.direct.events.emit(LinkEvent.Status(f.report())); runCurrent()
        var id = f.repo.clearEstop(f.repo.prepareEstopClear()); runCurrent()
        f.direct.events.emit(LinkEvent.Ack(id, false, "ECOMMAND_REJECTED", "缺少 estop.clear 能力")); runCurrent()
        assertEquals(CommandPhase.FAILED, f.repo.state.value.commands.last().latest.phase)
        assertEquals("ACK · 拒绝受理", stepLabel(f.repo.state.value.commands.last().latest))
        id = f.repo.clearEstop(f.repo.prepareEstopClear()); runCurrent()
        f.direct.events.emit(LinkEvent.Result(id, false, "failed", "unconfirmed", "持久化失败")); runCurrent()
        assertEquals("RESULT · 执行失败", stepLabel(f.repo.state.value.commands.last().latest))
        id = f.repo.clearEstop(f.repo.prepareEstopClear()); runCurrent(); advanceTimeBy(15000); runCurrent()
        assertEquals(UNKNOWN_RESULT, stepLabel(f.repo.state.value.commands.last().latest))
        f.direct.connected.value = false; f.server.connected.value = true; runCurrent()
        f.direct.connected.value = true; runCurrent()
        assertEquals(3, f.direct.sent.size); assertTrue(f.server.sent.isEmpty())
        f.direct.events.emit(LinkEvent.Result(id, true, "confirmed", "feedback_reached")); runCurrent()
        assertEquals(CommandPhase.CONFIRMED, f.repo.state.value.commands.last().latest.phase)
    }
    @Test fun periodicUnchangedReportsKeepConfirmationButObservedRelatchInvalidatesIt() = runTest {
        val f = Fixture(backgroundScope); runCurrent(); f.initialize(); runCurrent()
        f.direct.events.emit(LinkEvent.Status(f.report())); runCurrent()
        val confirmation = f.repo.prepareEstopClear()
        f.direct.events.emit(LinkEvent.Status(f.report("2"))); runCurrent()
        f.repo.clearEstop(confirmation); assertEquals(1, f.direct.sent.size)
        val old = f.repo.prepareEstopClear()
        f.direct.events.emit(LinkEvent.Status(f.report("3").copy(estopLatched = false))); runCurrent()
        f.direct.events.emit(LinkEvent.Status(f.report("4"))); runCurrent()
        expectRejected { f.repo.clearEstop(old) }
        assertEquals(1, f.direct.sent.size)
    }
    @Test fun clearWriteAckCannotClaimLatchWasReleased() = runTest {
        val f = Fixture(backgroundScope); runCurrent(); f.initialize(); runCurrent()
        f.direct.events.emit(LinkEvent.Status(f.report())); runCurrent()
        val id = f.repo.clearEstop(f.repo.prepareEstopClear()); runCurrent()
        f.direct.events.emit(LinkEvent.Result(id, true, "confirmed", "write_ack")); runCurrent()
        assertEquals(CommandPhase.UNKNOWN, f.repo.state.value.commands.single().latest.phase)
        assertEquals(UNKNOWN_RESULT, stepLabel(f.repo.state.value.commands.single().latest))
        assertTrue(f.repo.state.value.snapshot!!.estopLatched)
        f.direct.events.emit(LinkEvent.Result(id, true, "confirmed", "feedback_reached")); runCurrent()
        assertEquals(CommandPhase.CONFIRMED, f.repo.state.value.commands.single().latest.phase)
        assertTrue(f.repo.state.value.snapshot!!.estopLatched) // Await actual next status; no optimistic unlatch.
    }
    @Test fun genericApiCannotBypassConfirmationAndUnknownSupportCannotPrepare() = runTest {
        val f = Fixture(backgroundScope); runCurrent(); f.initialize(); runCurrent()
        f.direct.events.emit(LinkEvent.Status(f.report())); runCurrent()
        expectRejected { f.repo.sendCommand("estop.clear") }
        f.direct.events.emit(LinkEvent.Status(f.report("2").copy(estopStateKnown = false))); runCurrent()
        expectRejected { f.repo.prepareEstopClear() }
        assertTrue(f.direct.sent.isEmpty())
    }
    private suspend fun expectRejected(action: suspend () -> Any?) {
        try { action(); fail("Expected clear to fail closed") } catch (_: IllegalArgumentException) { }
    }
}
