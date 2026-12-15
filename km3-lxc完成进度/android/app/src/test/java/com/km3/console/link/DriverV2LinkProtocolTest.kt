package com.km3.console.link

import com.km3.console.data.*
import com.km3.console.security.CommandSecurity
import km3.protocol.Km3
import org.junit.Assert.*
import org.junit.Test

class DriverV2LinkProtocolTest {
    private val device = "offline-fixture-001"
    private fun signed(type: String, params: Map<String, String>): SignedCommand {
        val c = CommandSecurity.Command(device, "019c0000-0000-7000-8000-000000000001", type, params, 3, 1000,
            "2026-11-10T00:00:00Z", "9007199254740993", "a".repeat(64))
        val payload = CommandSecurity.canonicalCommand(c).dropLast(1) +
            ",\"sig\":\"AQID\",\"sig_alg\":\"${CommandSecurity.SIGNATURE_ALGORITHM}\"}"
        return SignedCommand(c, "AQID", "{\"type\":\"command\",\"id\":\"00000000-0000-4000-8000-000000000001\",\"ts\":\"${c.ts}\",\"payload\":$payload}")
    }
    @Test fun relayNumberTwelveAndOriginalSignedParamsSurviveBothTransports() {
        val source = signed("relay.set_channel", mapOf("target_id" to "relay-1", "channel" to "255", "enabled" to "false"))
        val proto = LinkProtocol.commandMessage(source)
        assertEquals(12, proto.command.typeValue)
        assertEquals(Km3.CommandType.CMD_SET_RELAY, proto.command.type)
        assertEquals(source.command.params, proto.command.paramsMap)
        val payload = WireJson.objectValue(WireJson.parse(source.envelopeJson)["payload"])
        assertEquals(source.command, CommandSecurity.parseCommand(WireJson.encode(payload - setOf("sig", "sig_alg"))))
        assertEquals(source.sig, proto.command.signature)
    }
    @Test fun liftAndDeprecatedBrushKeepNamesAndSignedStrings() {
        val cases = listOf(signed("lift.set_position", mapOf("target_id" to "lift", "position" to "-1.2500", "unit" to "deg")),
            signed("brush.set_enabled", mapOf("target_id" to "brush", "enabled" to "true")))
        for (source in cases) {
            val p = LinkProtocol.commandMessage(source).command
            assertEquals(source.command.commandType, LinkProtocol.commandNames[p.typeValue])
            assertEquals(source.command.params, p.paramsMap)
            assertEquals(source.sig, p.signature)
        }
    }
    private fun status(): Km3.StatusReport = LinkProtocolTest().status().toBuilder()
        .setCapabilities(Km3.Capabilities.newBuilder().setProtocolVersion("1.0").setDictionaryVersion(1)
            .addTargets(Km3.TargetCapability.newBuilder().setTargetId("relay").setKind("relay").setAvailable(true)
                .addSupportedCommands(Km3.CommandType.CMD_SET_RELAY).addAllChannels(listOf(4, 19, 255)).setDeprecatedBrushChannel(19))
            .addTargets(Km3.TargetCapability.newBuilder().setTargetId("lift").setKind("lift").setAvailable(true)
                .addSupportedCommands(Km3.CommandType.CMD_SET_LIFT).addPositionUnits("mm").addPositionUnits("deg")
                .addRanges(Km3.ControlRange.newBuilder().setParameter("position").setMinValue("-100").setMaxValue("100").setUnit("mm")))
            .addTargets(Km3.TargetCapability.newBuilder().setTargetId("unconfigured-relay").setKind("relay")
                .addSupportedCommands(Km3.CommandType.CMD_SET_RELAY)))
        .clearTargets().addTargets(Km3.TargetState.newBuilder().setTargetId("sensor").setSampleSeq(-1)
            .setTimestampSource(Km3.TimestampSource.TS_DEVICE).setCaptureUncertaintyUs(-1)
            .setPressureReference(Km3.PressureReference.PRESSURE_DIFFERENTIAL)
            .putAllMeasured(mapOf("pressure_pa" to "-100.25", "humidity_rh" to "100", "voltage_v" to "48.2",
                "attitude_roll_rad" to "-0.1", "attitude_pitch_rad" to "0.2", "attitude_yaw_rad" to "3.14",
                "position_counts" to "-9223372036854775808", "position_deg" to "-179.5"))
            .putTarget("position_counts", "9223372036854775807")
            .addAllValidFields(listOf("measured.pressure_pa", "measured.humidity_rh", "measured.voltage_v",
                "measured.attitude_roll_rad", "measured.attitude_pitch_rad", "measured.attitude_yaw_rad",
                "measured.position_counts", "measured.position_deg", "target.position_counts"))).build()
    @Test fun capabilityAndSensorMetadataRoundTripProtobufAndJsonWithoutPrecisionLoss() {
        val p = status()
        val m = Km3.Message.newBuilder().setType(Km3.MessageType.STATUS_REPORT).setStatus(p).build()
        val a = (LinkProtocol.decode(FrameCodec.Frame(m.typeValue, 0, m.toByteArray()), device, 100).single() as LinkEvent.Status).snapshot
        val b = (LinkProtocol.relay(LinkProtocol.envelope("data", mapOf("device_id" to device,
            "topic" to "device/$device/status", "data" to LinkProtocol.statusObject(p))), device, 100).single() as LinkEvent.Status).snapshot
        assertEquals(a.copy(channel = Channel.RELAY, reportedAt = b.reportedAt), b)
        assertEquals(listOf(4, 19, 255), a.targets[0].channels)
        assertEquals(19, a.targets[0].deprecatedBrushChannel)
        assertEquals(setOf("mm", "deg"), a.targets[1].positionUnits)
        assertNull(a.targets[2].deprecatedBrushChannel)
        assertTrue(a.targets[2].channels.isEmpty())
        assertEquals("TS_DEVICE", a.targetStates.single().timestampSource)
        assertEquals(4294967295L, a.targetStates.single().captureUncertaintyUs)
        assertEquals("PRESSURE_DIFFERENTIAL", a.targetStates.single().pressureReference)
        assertEquals("-9223372036854775808", a.values["sensor.measured.position_counts"])
        assertEquals("9223372036854775807", a.values["sensor.target.position_counts"])
        assertEquals("-0.1", a.values["sensor.measured.attitude_roll_rad"])
        assertEquals("-100.25", a.values["sensor.measured.pressure_pa"])
        assertEquals(8, a.targetStates.single().measured.size)
    }
    @Test fun channelMetadataRejectsZeroOverflowFractionsAndDuplicates() {
        val original = LinkProtocol.statusObject(status())
        val caps = WireJson.objectValue(original["capabilities"])
        val first = WireJson.objectValue(WireJson.array(caps["targets"]).first())
        for (channels in listOf(listOf(0), listOf(256), listOf(1.5), listOf(4, 4))) {
            val p = original + ("capabilities" to caps + ("targets" to listOf(first + ("channels" to channels))))
            assertThrows(IllegalArgumentException::class.java) {
                LinkProtocol.snapshot(WireJson.parse(WireJson.encode(p)), device, Channel.RELAY, null, 1)
            }
        }
    }
    @Test fun legacyCapabilityMetadataStaysAbsentRatherThanGuessing() {
        val original = LinkProtocol.statusObject(status())
        val caps = WireJson.objectValue(original["capabilities"])
        val first = WireJson.objectValue(WireJson.array(caps["targets"]).first()) - setOf("channels", "position_units", "deprecated_brush_channel")
        val p = original + ("capabilities" to caps + ("targets" to listOf(first)))
        val target = LinkProtocol.snapshot(p, device, Channel.RELAY, null, 1).targets.single()
        assertTrue(target.channels.isEmpty()); assertTrue(target.positionUnits.isEmpty()); assertNull(target.deprecatedBrushChannel)
        assertTrue(TargetControlPolicy.visibleCommands(target).isEmpty())
    }
    @Test fun legacyPositionRejectionMessageSurvivesDirectAck() {
        val m = Km3.Message.newBuilder().setType(Km3.MessageType.COMMAND_ACK)
            .setCommandAck(Km3.CommandAck.newBuilder().setCommandId("legacy").setAccepted(false)
                .setErrorCode("EInvalidRequest").setMessage("position_steps 已停用，改用 position + unit")).build()
        val ack = LinkProtocol.decode(FrameCodec.Frame(m.typeValue, 0, m.toByteArray()), device, 1).single() as LinkEvent.Ack
        assertFalse(ack.accepted); assertEquals("EInvalidRequest", ack.errorCode)
        assertTrue(ack.message!!.contains("改用 position + unit"))
    }
    private fun directTarget(target: Km3.TargetState): TargetState {
        val p = Km3.StatusReport.newBuilder().setDeviceId(device).setSchemaVersion(2)
            .setCapabilities(Km3.Capabilities.newBuilder().setProtocolVersion("1.0").setDictionaryVersion(1))
            .addTargets(target).build()
        val m = Km3.Message.newBuilder().setType(Km3.MessageType.STATUS_REPORT).setStatus(p).build()
        return (LinkProtocol.decode(FrameCodec.Frame(m.typeValue, 0, m.toByteArray()), device, 100)
            .single() as LinkEvent.Status).snapshot.targetStates.single()
    }
    /** Handwritten server protobuf JSON, deliberately omitting defaults; never derived from statusObject(). */
    private fun serverTarget(targetJson: String): TargetState {
        val json = """{"device_id":"offline-fixture-001","schema_version":2,
            "capabilities":{"protocol_version":"1.0","dictionary_version":1},
            "targets":[$targetJson]}"""
        return LinkProtocol.snapshot(WireJson.parse(json), device, Channel.RELAY, null, 100).targetStates.single()
    }
    @Test fun legacyMinimalTargetWithOmittedDefaultsAndZeroSequenceMatchesDirect() {
        val a = directTarget(Km3.TargetState.newBuilder().setTargetId("legacy").build())
        val b = serverTarget("""{"target_id":"legacy"}""")
        assertEquals(a, b)
        assertNull(b.sequence)
        assertEquals("VALIDITY_UNKNOWN", b.validity)
        assertEquals(0L, b.maxAgeMs)
        assertEquals("TS_UNKNOWN", b.timestampSource)
        assertEquals(0L, b.captureUncertaintyUs)
        assertEquals("PRESSURE_UNKNOWN", b.pressureReference)
        assertTrue(b.target.isEmpty()); assertTrue(b.measured.isEmpty()); assertTrue(b.validFields.isEmpty())
    }
    @Test fun hostReceiveWithZeroUncertaintyAndNoPressureMatchesActualDefaultOmission() {
        val a = directTarget(Km3.TargetState.newBuilder().setTargetId("voltage").setSampleSeq(1)
            .setTimestampSource(Km3.TimestampSource.TS_HOST_RECEIVE).setValidity(Km3.SampleValidity.VALIDITY_VALID)
            .setMaxAgeMs(500).putMeasured("voltage_v", "48.2").addValidFields("measured.voltage_v").build())
        val b = serverTarget("""{"target_id":"voltage","sample_seq":"1","timestamp_source":"TS_HOST_RECEIVE",
            "validity":"VALIDITY_VALID","max_age_ms":500,"measured":{"voltage_v":"48.2"},
            "valid_fields":["measured.voltage_v"]}""")
        assertEquals(a, b)
        assertEquals("TS_HOST_RECEIVE", b.timestampSource)
        assertEquals(0L, b.captureUncertaintyUs)
        assertEquals("PRESSURE_UNKNOWN", b.pressureReference)
        assertFalse(b.measured.containsKey("pressure_pa"))
    }
    @Test fun knownDeviceTimeAndNonzeroUncertaintyPressureMatchIndependentServerJson() {
        val a = directTarget(Km3.TargetState.newBuilder().setTargetId("pressure").setSampleSeq(2)
            .setTimestampSource(Km3.TimestampSource.TS_DEVICE).setCaptureUncertaintyUs(75)
            .setPressureReference(Km3.PressureReference.PRESSURE_GAUGE)
            .putMeasured("pressure_pa", "-100.25").addValidFields("measured.pressure_pa").build())
        val b = serverTarget("""{"target_id":"pressure","sample_seq":"2","timestamp_source":"TS_DEVICE",
            "capture_uncertainty_us":75,"pressure_reference":"PRESSURE_GAUGE",
            "measured":{"pressure_pa":"-100.25"},"valid_fields":["measured.pressure_pa"]}""")
        assertEquals(a, b)
        assertEquals("TS_DEVICE", b.timestampSource); assertEquals(75L, b.captureUncertaintyUs)
        assertEquals("PRESSURE_GAUGE", b.pressureReference)
    }
    @Test fun explicitZeroAndNullMetadataHaveSameUnknownMeaningAsOmittedDefaults() {
        val omitted = serverTarget("""{"target_id":"legacy"}""")
        val zero = serverTarget("""{"target_id":"legacy","sample_seq":"0","timestamp_source":0,
            "capture_uncertainty_us":0,"pressure_reference":0}""")
        val nulled = serverTarget("""{"target_id":"legacy","timestamp_source":null,
            "capture_uncertainty_us":null,"pressure_reference":null}""")
        assertEquals(omitted, zero); assertEquals(omitted, nulled)
        assertEquals("TS_UNKNOWN", zero.timestampSource)
        assertEquals("PRESSURE_UNKNOWN", zero.pressureReference)
    }
    @Test fun futureEnumNumbersSurviveDirectAndServerJsonWithoutBecomingKnownSources() {
        val a = directTarget(Km3.TargetState.newBuilder().setTargetId("future")
            .setTimestampSourceValue(77).setPressureReferenceValue(91).build())
        val b = serverTarget("""{"target_id":"future","timestamp_source":77,"pressure_reference":91}""")
        assertEquals(a, b)
        assertEquals("77", b.timestampSource); assertEquals("91", b.pressureReference)
        assertNotEquals("TS_HOST_RECEIVE", b.timestampSource)
        val futureNames = serverTarget("""{"target_id":"future","timestamp_source":"TS_FUTURE",
            "pressure_reference":"PRESSURE_FUTURE"}""")
        assertEquals("TS_FUTURE", futureNames.timestampSource)
        assertEquals("PRESSURE_FUTURE", futureNames.pressureReference)
    }

}
