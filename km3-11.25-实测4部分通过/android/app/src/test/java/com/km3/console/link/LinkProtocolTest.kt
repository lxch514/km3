package com.km3.console.link

import com.km3.console.data.*
import com.km3.console.security.CommandSecurity
import km3.protocol.Km3
import org.junit.Assert.*
import org.junit.Test

class LinkProtocolTest {
    private val device = "offline-fixture-001"
    private val commandId = "019c0000-0000-7000-8000-000000000001"
    private val offsetTs = "2026-11-06T08:00:00.123456+08:00"
    internal fun signed(estop: Boolean = false): SignedCommand {
        val c = CommandSecurity.Command(device, commandId, if (estop) "estop" else "thruster.set_output",
            if (estop) emptyMap() else mapOf("percent" to "0.2500", "enabled" to "true"),
            if (estop) 1 else 3, 4294967295L, offsetTs, "18446744073709551615", "a".repeat(64))
        val payload = c.let { CommandSecurity.canonicalCommand(it).dropLast(1) +
            ",\"sig\":\"AQID\",\"sig_alg\":\"${CommandSecurity.SIGNATURE_ALGORITHM}\"}" }
        return SignedCommand(c, "AQID", "{\"type\":\"${if (estop) "estop" else "command"}\",\"id\":\"00000000-0000-4000-8000-000000000001\",\"ts\":\"$offsetTs\",\"payload\":$payload}")
    }
    @Test fun signedFieldsSurviveMaximumUnsignedSequenceAndOriginalTimestamp() {
        val source = signed()
        val m = LinkProtocol.commandMessage(source)
        assertEquals(Km3.MessageType.COMMAND, m.type)
        assertEquals("18446744073709551615", m.command.commandSeq.toULong().toString())
        assertEquals(-1, m.command.timeoutMs)
        assertEquals(offsetTs, m.command.ts)
        assertEquals(source.sig, m.command.signature)
        assertEquals(source.command.params, m.command.paramsMap)
        assertEquals("00000000-0000-4000-8000-000000000001", m.id)
        val encoded = FrameCodec.encode(m.typeValue, 0xffff, m.toByteArray())
        val round = Km3.Message.parseFrom(FrameCodec.read(encoded.inputStream())!!.payload)
        assertEquals(m, round)
    }
    @Test fun estopCarriesFullSignedCommandAndPriorityOne() {
        val source = signed(true)
        val m = LinkProtocol.commandMessage(source)
        assertEquals(Km3.MessageType.ESTOP, m.type)
        assertTrue(m.hasEstop())
        assertEquals(Km3.CommandType.CMD_ESTOP, m.estop.command.type)
        assertEquals(1, m.estop.command.priority)
        assertEquals(source.sig, m.estop.command.signature)
        assertEquals(source.command.keyId, m.estop.command.keyId)
    }
    @Test fun modifiedEnvelopeDoesNotReachTransport() {
        val source = signed()
        assertThrows(IllegalArgumentException::class.java) {
            LinkProtocol.commandMessage(source.copy(envelopeJson = source.envelopeJson.replace("0.2500", "0.25")))
        }
    }
    @Test fun ackFalseAndFullResultRemainDistinct() {
        val ack = Km3.Message.newBuilder().setType(Km3.MessageType.COMMAND_ACK).setTsUs(1000000)
            .setCommandAck(Km3.CommandAck.newBuilder().setCommandId(commandId).setAccepted(false).setErrorCode("EREPLAY")).build()
        val a = LinkProtocol.decode(FrameCodec.Frame(ack.typeValue, 1, ack.toByteArray()), device, 123).single() as LinkEvent.Ack
        assertFalse(a.accepted)
        assertEquals("EREPLAY", a.errorCode)
        assertEquals(123L, a.receivedAtMonotonicMs)
        val result = Km3.Message.newBuilder().setType(Km3.MessageType.COMMAND_RESULT).setTsUs(2000000)
            .setCommandResult(Km3.CommandResult.newBuilder().setCommandId(commandId).setSuccess(false)
                .setErrorCode("ETIMEOUT").setMessage("执行结果未知")
                .putAllData(mapOf("execution_state" to "unknown", "completion_basis" to "unconfirmed", "vendor_detail" to "kept"))).build()
        val r = LinkProtocol.decode(FrameCodec.Frame(result.typeValue, 2, result.toByteArray()), device, 456).single() as LinkEvent.Result
        assertEquals("unknown", r.executionState)
        assertEquals("unconfirmed", r.completionBasis)
        assertEquals("kept", r.data["vendor_detail"])
        assertEquals("ETIMEOUT", r.errorCode)
        assertEquals("1970-01-01T00:00:02Z", r.reportedAt)
    }
    @Test fun mismatchedTypeAndOneofAreRejected() {
        val hb = LinkProtocol.heartbeat(1)
        assertThrows(IllegalArgumentException::class.java) {
            LinkProtocol.decode(FrameCodec.Frame(FrameType.STATUS_REPORT, 0, hb.toByteArray()), device, 0)
        }
        assertThrows(IllegalArgumentException::class.java) {
            LinkProtocol.decode(FrameCodec.Frame(FrameType.HEARTBEAT, 0,
                Km3.Message.newBuilder().setType(Km3.MessageType.HEARTBEAT).build().toByteArray()), device, 0)
        }
    }
    internal fun status(): Km3.StatusReport = Km3.StatusReport.newBuilder().setDeviceId(device).setSchemaVersion(2)
        .setBootId("00000000-0000-4000-8000-000000000002").setSampleSeq(-1).setSampleMonoUs(9007199254740993)
        .setClockDomain("device_monotonic").setValidity(Km3.SampleValidity.VALIDITY_VALID).setMaxAgeMs(3000)
        .setCapabilities(Km3.Capabilities.newBuilder().setProtocolVersion("1.0").setDictionaryVersion(1)
            .addTargets(Km3.TargetCapability.newBuilder().setTargetId("fixture.thruster").setKind("thruster").setAvailable(true)
                .setFeedback("write_ack").setReason("software mock").addSupportedCommands(Km3.CommandType.CMD_SET_THRUSTER)
                .addRanges(Km3.ControlRange.newBuilder().setParameter("percent").setMinValue("-100").setMaxValue("100").setUnit("%"))))
        .addTargets(Km3.TargetState.newBuilder().setTargetId("fixture.thruster").setSampleSeq(-1)
            .putTarget("percent", "20").addValidFields("target.percent").setHasQuality(false)).build()
    @Test fun aAndM2JsonStatusShareFullCapabilitiesWithoutDefaultMeasurements() {
        val p = status()
        val m = Km3.Message.newBuilder().setType(Km3.MessageType.STATUS_REPORT).setStatus(p).build()
        val a = (LinkProtocol.decode(FrameCodec.Frame(m.typeValue, 0, m.toByteArray()), device, 100).single() as LinkEvent.Status).snapshot
        val jsonPayload = WireJson.encode(LinkProtocol.statusObject(p))
        val b = LinkProtocol.relay(LinkProtocol.envelope("data", mapOf("device_id" to device,
            "topic" to "device/$device/status", "data" to WireJson.parse(jsonPayload))), device, 100).single() as LinkEvent.Status
        assertEquals(a.copy(channel = Channel.RELAY, reportedAt = b.snapshot.reportedAt), b.snapshot)
        assertEquals("18446744073709551615", a.sequence)
        assertEquals("9007199254740993", a.sampleMonotonicUs)
        assertEquals("VALIDITY_VALID", a.validity)
        assertFalse(a.values.containsKey("position_mm"))
        assertTrue(a.targetStates.single().measured.isEmpty())
        assertNull(a.targetStates.single().quality)
        assertEquals(setOf("thruster.set_output"), a.targets.single().commands)
        assertEquals(-100.0, a.targets.single().ranges.single().minValue, 0.0)
        assertTrue(a.rawPayload!!.contains("CMD_SET_THRUSTER"))
        assertEquals("20", a.values["fixture.thruster.target.percent"])
    }
    @Test fun latchStatusRoundTripsAndLegacyStatusIsUnknownUnsupported() {
        val legacy = LinkProtocol.snapshot(LinkProtocol.statusObject(status()), device, Channel.DIRECT, null, 100)
        assertFalse(legacy.estopStateKnown); assertFalse(legacy.estopClearSupported)
        val p = status().toBuilder().setEstopLatched(true).setEstopStateKnown(true)
            .addAllEstopReasons(listOf("shutdown", "unclean_restart")).setEstopClearSupported(true).build()
        val m = Km3.Message.newBuilder().setType(Km3.MessageType.STATUS_REPORT).setStatus(p).build()
        val decoded = (LinkProtocol.decode(FrameCodec.Frame(m.typeValue, 0, m.toByteArray()), device, 100).single() as LinkEvent.Status).snapshot
        assertTrue(decoded.estopLatched); assertTrue(decoded.estopStateKnown); assertTrue(decoded.estopClearSupported)
        assertEquals(listOf("shutdown", "unclean_restart"), decoded.estopReasons)
        val b = LinkProtocol.snapshot(WireJson.parse(WireJson.encode(LinkProtocol.statusObject(p))), device, Channel.RELAY, null, 100)
        assertEquals(decoded.copy(channel = Channel.RELAY), b)
        val missing = LinkProtocol.statusObject(p) - setOf("estop_latched", "estop_state_known", "estop_reasons", "estop_clear_supported")
        val old = LinkProtocol.snapshot(missing, device, Channel.DIRECT, null, 100)
        assertFalse(old.estopStateKnown); assertFalse(old.estopClearSupported); assertTrue(old.estopReasons.isEmpty())
    }
    @Test fun clearBlockersRoundTripAndOmittedFieldRemainsCompatible() {
        val p = status().toBuilder().setEstopLatched(true).setEstopStateKnown(true).setEstopClearSupported(true)
            .addEstopClearBlockers("升降:一号:no_stop_predicate").build()
        val message = Km3.Message.newBuilder().setType(Km3.MessageType.STATUS_REPORT).setStatus(p).build()
        val direct = (LinkProtocol.decode(FrameCodec.Frame(message.typeValue, 0, message.toByteArray()), device, 100).single() as LinkEvent.Status).snapshot
        val relay = LinkProtocol.snapshot(WireJson.parse(WireJson.encode(LinkProtocol.statusObject(p))), device, Channel.RELAY, null, 100)
        assertEquals(listOf("升降:一号:no_stop_predicate"), direct.estopClearBlockers)
        assertEquals(direct.copy(channel = Channel.RELAY), relay)
        val omitted = LinkProtocol.snapshot(LinkProtocol.statusObject(p) - "estop_clear_blockers", device, Channel.DIRECT, null, 100)
        assertTrue(omitted.estopClearBlockers.isEmpty())
        assertTrue(com.km3.console.ui.canClearEstop(AppUiState(selectedDeviceId = device, channel = Channel.DIRECT,
            snapshot = omitted, freshness = Freshness.FRESH)))
        assertTrue(LinkProtocol.snapshot(LinkProtocol.statusObject(status()), device, Channel.DIRECT, null, 100).estopClearBlockers.isEmpty())
        for (bad in listOf(null, "wrong", listOf("ok", 42))) {
            assertThrows(IllegalStateException::class.java) {
                LinkProtocol.snapshot(LinkProtocol.statusObject(p) + ("estop_clear_blockers" to bad), device, Channel.RELAY, null, 100)
            }
        }
    }
    @Test fun identityAndUnknownSchemaCannotBecomeUsable() {
        val p = LinkProtocol.statusObject(status())
        assertThrows(IllegalArgumentException::class.java) { LinkProtocol.snapshot(p, "other", Channel.DIRECT, null, 0) }
        assertThrows(IllegalArgumentException::class.java) { LinkProtocol.snapshot(p + ("schema_version" to 99), device, Channel.DIRECT, null, 0) }
    }
    @Test fun serverQueueNeverFabricatesAckAndUnknownResultPreservesError() {
        val queued = LinkProtocol.relay(LinkProtocol.envelope("command_state", mapOf("command_id" to commandId,
            "status" to "queued", "ts" to offsetTs)), device, 5).single()
        assertTrue(queued is LinkEvent.ServerState)
        assertEquals("queued", (queued as LinkEvent.ServerState).status)
        val data = mapOf("execution_state" to "unknown", "completion_basis" to "unconfirmed", "extra" to "原样")
        val result = LinkProtocol.relay(LinkProtocol.envelope("command_state", mapOf("command_id" to commandId,
            "status" to "failed", "error_code" to "ETIMEOUT", "ts" to offsetTs,
            "result" to mapOf("command_id" to commandId, "success" to false, "data" to data))), device, 8).single() as LinkEvent.ServerState
        assertEquals(offsetTs, result.reportedAt)
        assertEquals("unknown", result.result!!.executionState)
        assertEquals(data, result.result!!.data)
        assertEquals("ETIMEOUT", result.errorCode)
    }
    @Test fun serverSentAckedCompletedSequenceRetainsActualStatusAndResult() {
        val events = listOf("sent", "acked", "completed").mapIndexed { index, status ->
            val payload = mutableMapOf<String,Any?>("command_id" to commandId, "status" to status, "ts" to offsetTs)
            if (status == "completed") payload["result"] = mapOf("command_id" to commandId, "success" to true,
                "data" to mapOf("execution_state" to "confirmed", "completion_basis" to "write_ack", "target_id" to "fixture.thruster"))
            LinkProtocol.relay(LinkProtocol.envelope("command_state", payload), device, index.toLong()).single() as LinkEvent.ServerState
        }
        assertEquals(listOf("sent", "acked", "completed"), events.map { it.status })
        assertTrue(events.all { it.reportedAt == offsetTs })
        assertNull(events[0].result)
        assertNull(events[1].result)
        assertEquals("confirmed", events[2].result!!.executionState)
        assertEquals("write_ack", events[2].result!!.completionBasis)
    }
    @Test fun strictJsonRejectsDuplicateKeysAndKeepsExactUnsignedStrings() {
        assertThrows(IllegalArgumentException::class.java) { WireJson.parse("{\"x\":1,\"x\":2}") }
        val text = "{\"sample_seq\":\"18446744073709551615\",\"counter\":9007199254740993}"
        assertEquals(text, WireJson.encode(WireJson.parse(text)))
    }
    @Test fun truncatedFramesAndInvalidEncoderBoundsAreRejected() {
        assertNull(FrameCodec.read(byteArrayOf().inputStream()))
        assertThrows(IllegalStateException::class.java) { FrameCodec.read(byteArrayOf(0, 0).inputStream()) }
        val frame = FrameCodec.encode(FrameType.HEARTBEAT, 0, byteArrayOf(1,2,3))
        assertThrows(IllegalStateException::class.java) { FrameCodec.read(frame.copyOf(10).inputStream()) }
        assertThrows(IllegalArgumentException::class.java) { FrameCodec.encode(65536, 0, byteArrayOf()) }
        assertThrows(IllegalArgumentException::class.java) { FrameCodec.encode(1, -1, byteArrayOf()) }
    }
}
