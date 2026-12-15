package com.km3.console.link

import com.km3.console.data.*
import com.km3.console.security.CommandSecurity
import km3.protocol.Km3
import java.time.OffsetDateTime
import java.util.UUID

/** F1/F3/F6 adapter. The complete Message wrapper and signed text are preserved. */
object LinkProtocol {
    val commandNames = mapOf(
        1 to "climb.set_velocity", 2 to "motion.stop", 3 to "suspension.set_position",
        4 to "thruster.set_output", 5 to "lift.set_position", 6 to "brush.set_enabled",
        7 to "suction.set_enabled", 8 to "airknife.set_enabled", 9 to "estop",
        10 to "config.update", 11 to "estop.clear", 12 to "relay.set_channel",
        13 to "lift.set_enabled", 30 to "device.reboot",
    )
    private fun u64(value: Long) = value.toULong().toString()
    private fun timestamp(micros: Long): String? = if (micros == 0L) null else
        java.time.Instant.ofEpochSecond(micros / 1_000_000, (micros % 1_000_000) * 1000).toString()
    fun envelope(type: String, payload: Any?): String = WireJson.encode(mapOf(
        "type" to type, "id" to UUID.randomUUID().toString(), "ts" to java.time.Instant.now().toString(), "payload" to payload))

    fun commandMessage(signed: SignedCommand): Km3.Message {
        val c = signed.command
        // Validate the immutable signed object, and its exact envelope, before either transport sends it.
        validateEnvelope(signed)
        val proto = Km3.Command.newBuilder().setDeviceId(c.deviceId).setCommandId(c.commandId)
            .setTypeValue(commandNames.entries.single { it.value == c.commandType }.key)
            .putAllParams(c.params).setPriority(c.priority).setTimeoutMs(c.timeoutMs.toInt())
            .setTs(c.ts).setCommandSeq(c.commandSeq.toULong().toLong()).setKeyId(c.keyId)
            .setSignature(signed.sig).setSigAlg(signed.sigAlg).build()
        val outer = WireJson.parse(signed.envelopeJson)
        val instant = OffsetDateTime.parse(outer["ts"] as String).toInstant()
        val result = Km3.Message.newBuilder().setId(outer["id"] as String)
            .setTsUs(Math.addExact(Math.multiplyExact(instant.epochSecond, 1_000_000), instant.nano.toLong() / 1000))
        return if (c.commandType == "estop") result.setType(Km3.MessageType.ESTOP)
            .setEstop(Km3.Estop.newBuilder().setCommand(proto)).build()
        else result.setType(Km3.MessageType.COMMAND).setCommand(proto).build()
    }
    fun validateEnvelope(signed: SignedCommand) {
        require(signed.sigAlg == CommandSecurity.SIGNATURE_ALGORITHM)
        CommandSecurity.decodeBase64(signed.sig)
        val outer = WireJson.parse(signed.envelopeJson)
        require(outer.keys == setOf("type", "id", "ts", "payload"))
        require((outer["id"] as? String)?.matches(Regex("[0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}")) == true)
        require(CommandSecurity.validTimestamp(outer["ts"] as? String ?: ""))
        val p = WireJson.objectValue(outer["payload"])
        require(p.keys == setOf("device_id", "command_id", "command_type", "params", "priority", "timeout_ms", "ts", "command_seq", "key_id", "sig", "sig_alg"))
        require(p["sig"] == signed.sig && p["sig_alg"] == signed.sigAlg)
        val fields = p.filterKeys { it != "sig" && it != "sig_alg" }
        require(CommandSecurity.parseCommand(WireJson.encode(fields)) == signed.command)
        val estop = signed.command.commandType == "estop"
        require(outer["type"] == if (estop) "estop" else "command")
        require(if (estop) signed.command.priority == 1 else signed.command.priority in 2..5)
    }

    fun heartbeat(sequence: Int): Km3.Message = Km3.Message.newBuilder().setType(Km3.MessageType.HEARTBEAT)
        .setId(UUID.randomUUID().toString()).setTsUs(System.currentTimeMillis() * 1000)
        .setHeartbeat(Km3.Heartbeat.newBuilder().setSequence(sequence)).build()

    /** A transport envelope sequence is independent of signed Command.command_seq.
     * Called only under DeviceLink's writeLock, after assigning its 16-bit header sequence.
     * Rebuilds only Message.seq_num; the complete inner payload/signature stays immutable.
     */
    internal fun encodeDirectFrame(type: Int, sequence: Int, payload: ByteArray): ByteArray {
        require(sequence in 0..0xffff)
        val message = Km3.Message.parseFrom(payload)
        require(message.typeValue == type) { "帧类型与 Message 不符" }
        val sequenced = message.toBuilder().setSeqNum(sequence).build()
        return FrameCodec.encode(type, sequence, sequenced.toByteArray())
    }

    fun decode(frame: FrameCodec.Frame, deviceId: String, arrivalMs: Long): List<LinkEvent> {
        val m = Km3.Message.parseFrom(frame.payload)
        require(m.typeValue == frame.type && frame.type != FrameType.UNKNOWN) { "帧类型与 Message 不符" }
        val ts = timestamp(m.tsUs)
        return when (frame.type) {
            FrameType.HEARTBEAT -> { require(m.hasHeartbeat()); emptyList() }
            FrameType.COMMAND_ACK -> {
                require(m.hasCommandAck() && m.commandAck.commandId.isNotBlank())
                listOf(LinkEvent.Ack(m.commandAck.commandId, m.commandAck.accepted,
                    m.commandAck.errorCode.ifBlank { null }, message = m.commandAck.message.ifBlank { null }, reportedAt = ts, receivedAtMonotonicMs = arrivalMs))
            }
            FrameType.COMMAND_RESULT -> {
                require(m.hasCommandResult())
                val p = m.commandResult
                listOf(result(mapOf("command_id" to p.commandId, "success" to p.success,
                    "error_code" to p.errorCode, "message" to p.message, "data" to p.dataMap), ts, arrivalMs))
            }
            FrameType.STATUS_REPORT -> {
                require(m.hasStatus() && m.status.deviceId == deviceId) { "设备标识不符" }
                listOf(LinkEvent.Status(snapshot(statusObject(m.status), deviceId, Channel.DIRECT, ts, arrivalMs)))
            }
            FrameType.ERROR -> { require(m.hasError()); listOf(LinkEvent.Failure(m.error.errorCode, m.error.message, m.error.contextMap["command_id"])) }
            else -> error("不支持的入站帧类型")
        }
    }

    internal fun result(p: Map<String, Any?>, ts: String?, arrival: Long): LinkEvent.Result {
        val id = p["command_id"] as? String ?: error("结果缺少命令标识")
        require(id.isNotBlank())
        val data = stringMap(p["data"] ?: emptyMap<String,String>())
        return LinkEvent.Result(id, p["success"] as? Boolean ?: error("结果缺少 success"),
            data["execution_state"], data["completion_basis"], p["message"] as? String, data,
            WireJson.encode(p), (p["error_code"] as? String)?.ifBlank { null }, ts, arrival)
    }
    internal fun relay(text: String, device: String, arrival: Long): List<LinkEvent> {
        val outer = WireJson.parse(text)
        val p = WireJson.objectValue(outer["payload"])
        val ts = outer["ts"] as? String
        return when (outer["type"]) {
            "heartbeat" -> { require(WireJson.integer(p["sequence"]) in 0..4294967295L); emptyList() }
            "data" -> {
                require(p["device_id"] == device && p["topic"] == "device/$device/status")
                listOf(LinkEvent.Status(snapshot(WireJson.objectValue(p["data"]), device, Channel.RELAY, ts, arrival)))
            }
            "command_state" -> {
                val id = p["command_id"] as? String ?: error("命令标识缺失")
                val state = p["status"] as? String ?: error("命令状态缺失")
                require(state in setOf("pending", "queued", "sent", "acked", "completed", "failed", "timeout", "cancelled"))
                val result = p["result"]?.let { result(WireJson.objectValue(it), p["ts"] as? String ?: ts, arrival) }
                require(result == null || result.commandId == id)
                listOf(LinkEvent.ServerState(id, state, result, p["error_code"] as? String,
                    p["ts"] as? String ?: ts, arrival))
            }
            "error" -> listOf(LinkEvent.Failure(p["code"] as? String ?: p["error_code"] as? String ?: "EUNKNOWN",
                p["message"] as? String ?: "服务器拒绝请求", p["command_id"] as? String))
            "subscribed", "unsubscribed" -> emptyList()
            else -> error("不支持的服务器消息")
        }
    }
    private fun stringMap(value: Any?): Map<String,String> = WireJson.objectValue(value).mapValues { it.value as? String ?: error("需要字符串值") }
    private fun texts(value: Any?) = WireJson.array(value).map { it as? String ?: error("需要字符串数组") }.toSet()
    private fun decimal(value: Any?): String? = (value as? String)?.takeIf {
        it.matches(Regex("[1-9][0-9]{0,19}")) && (it.length < 20 || it <= "18446744073709551615")
    }
    private val timestampSources = mapOf(0 to "TS_UNKNOWN", 1 to "TS_DEVICE", 2 to "TS_HOST_RECEIVE")
    private val pressureReferences = mapOf(0 to "PRESSURE_UNKNOWN", 1 to "PRESSURE_GAUGE",
        2 to "PRESSURE_ABSOLUTE", 3 to "PRESSURE_DIFFERENTIAL")
    /** Protobuf JSON omits default scalars; future numeric enum values must remain unknown facts. */
    private fun enumText(value: Any?, names: Map<Int, String>): String {
        if (value == null || value == "") return names.getValue(0)
        if (value is String) return value
        require(value !is Float && value !is Double) { "枚举值必须是整数或名称" }
        val number = requireNotNull(WireJson.integer(value)) { "枚举值必须是整数或名称" }
        require(number in Int.MIN_VALUE.toLong()..Int.MAX_VALUE.toLong())
        return names[number.toInt()] ?: number.toString()
    }
    private fun captureUncertainty(value: Any?): Long {
        if (value == null) return 0
        require(value !is Float && value !is Double) { "采样不确定度必须是 uint32" }
        val number = requireNotNull(if (value is String) value.toLongOrNull() else WireJson.integer(value))
        require(number in 0..4294967295L) { "采样不确定度必须是 uint32" }
        return number
    }
    private fun channelList(value: Any?): List<Int> {
        val channels = WireJson.array(value).map {
            val channel = requireNotNull(WireJson.integer(it)) { "继电器通道必须是整数" }
            require(channel in 1..255) { "继电器通道必须在 1..255" }
            channel.toInt()
        }
        require(channels.distinct().size == channels.size) { "继电器通道不能重复" }
        return channels
    }
    private fun commandName(value: Any?): String? = when (value) {
        is String -> Km3.CommandType.values().firstOrNull { it.name == value }?.number?.let { commandNames[it] }
        else -> WireJson.integer(value)?.toInt()?.let { commandNames[it] }
    }
    internal fun snapshot(p: Map<String,Any?>, expected: String, channel: Channel, ts: String?, arrival: Long): DeviceSnapshot {
        require(p["device_id"] == expected && expected.isNotBlank())
        val caps = p["capabilities"]?.let { WireJson.objectValue(it) } ?: emptyMap()
        require(caps["protocol_version"] == "1.0" && WireJson.integer(caps["dictionary_version"]) == 1L &&
            WireJson.integer(p["schema_version"]) in 1L..2L) { "协议或状态 schema 未受支持" }
        val targets = WireJson.array(caps["targets"]).map { item ->
            val t = WireJson.objectValue(item)
            val ranges = WireJson.array(t["ranges"]).mapNotNull { r ->
                val v = WireJson.objectValue(r)
                val min = (v["min_value"] as? String)?.toDoubleOrNull()
                val max = (v["max_value"] as? String)?.toDoubleOrNull()
                if (min == null || max == null || !min.isFinite() || !max.isFinite() || min > max) null
                else ControlRange(v["parameter"] as? String ?: return@mapNotNull null, min, max, v["unit"] as? String ?: "",
                    minText = v["min_value"] as? String, maxText = v["max_value"] as? String)
            }
            TargetCapability(t["target_id"] as? String ?: error("能力缺少 target_id"), t["kind"] as? String ?: "",
                WireJson.array(t["supported_commands"]).mapNotNull(::commandName).toSet(), ranges,
                t["feedback"] as? String ?: "unconfirmed", t["available"] as? Boolean ?: false, t["reason"] as? String ?: "",
                channelList(t["channels"]), texts(t["position_units"]),
                t["deprecated_brush_channel"]?.let { value -> channelList(listOf(value)).single() })
        }
        val states = WireJson.array(p["targets"]).map { item ->
            val t = WireJson.objectValue(item)
            // Normalize protobuf defaults on both paths, without inventing valid samples or clock sources.
            TargetState(t["target_id"] as? String ?: error("状态缺少 target_id"), (t["boot_id"] as? String)?.ifBlank { null },
                decimal(t["sample_seq"]), decimal(t["sample_mono_us"]), decimal(t["received_mono_us"]),
                (t["validity"] as? String)?.ifBlank { null } ?: "VALIDITY_UNKNOWN", WireJson.integer(t["max_age_ms"]) ?: 0L,
                (t["error_code"] as? String)?.ifBlank { null }, (t["manufacturer_error"] as? String)?.ifBlank { null }, stringMap(t["target"] ?: emptyMap<String,String>()),
                stringMap(t["measured"] ?: emptyMap<String,String>()), texts(t["valid_fields"]),
                if (t["has_quality"] == true) WireJson.integer(t["quality"])?.toInt() ?: 0 else null,
                (t["clock_domain"] as? String)?.ifBlank { null }, enumText(t["timestamp_source"], timestampSources),
                captureUncertainty(t["capture_uncertainty_us"]), enumText(t["pressure_reference"], pressureReferences))
        }
        val values = mutableMapOf<String,String>()
        texts(p["valid_fields"]).forEach { key -> p[key]?.let { values[key] = if (it is String) it else WireJson.encode(it) } }
        states.forEach { state ->
            state.target.forEach { (k,v) -> if ("target.$k" in state.validFields) values["${state.targetId}.target.$k"] = v }
            state.measured.forEach { (k,v) -> if ("measured.$k" in state.validFields) values["${state.targetId}.measured.$k"] = v }
        }
        return DeviceSnapshot(expected, (p["boot_id"] as? String)?.ifBlank { null }, decimal(p["sample_seq"]), ts,
            arrival, targets.flatMap { it.commands + it.kind }.filter { it.isNotBlank() }.toSet(), values, channel,
            WireJson.encode(p), p["validity"] as? String, WireJson.integer(p["max_age_ms"]), p["clock_domain"] as? String,
            decimal(p["sample_mono_us"]), targets, states, receivedMonotonicUs = decimal(p["received_mono_us"]),
            estopLatched = p["estop_latched"] == true, estopStateKnown = p["estop_state_known"] == true,
            estopReasons = WireJson.array(p["estop_reasons"]).map { it as? String ?: error("锁存原因必须是字符串") },
            estopClearSupported = p["estop_clear_supported"] == true,
            estopClearBlockers = if (!p.containsKey("estop_clear_blockers")) emptyList() else
                (p["estop_clear_blockers"] as? List<*> ?: error("解除阻塞必须是字符串数组"))
                    .map { it as? String ?: error("解除阻塞必须是字符串数组") })
    }

    /** Explicit protobuf JSON mapping for javalite: uint64 strings and enum names match M2. */
    internal fun statusObject(p: Km3.StatusReport): Map<String,Any?> = linkedMapOf(
        "estop_latched" to p.estopLatched, "estop_state_known" to p.estopStateKnown,
        "estop_reasons" to p.estopReasonsList, "estop_clear_supported" to p.estopClearSupported,
        "estop_clear_blockers" to p.estopClearBlockersList,
        "device_id" to p.deviceId, "firmware_version" to p.firmwareVersion, "mode" to p.mode,
        "position_mm" to p.positionMm, "speed_mps" to p.speedMps, "voltage_24v" to p.voltage24V,
        "voltage_48v" to p.voltage48V, "battery_percent" to p.batteryPercent, "temperature_c" to p.temperatureC,
        "uptime_s" to p.uptimeS.toUInt().toLong(), "boot_id" to p.bootId, "sample_seq" to u64(p.sampleSeq),
        "sample_mono_us" to u64(p.sampleMonoUs), "received_mono_us" to u64(p.receivedMonoUs),
        "schema_version" to p.schemaVersion.toUInt().toLong(), "validity" to p.validity.name,
        "max_age_ms" to p.maxAgeMs.toUInt().toLong(), "clock_domain" to p.clockDomain, "valid_fields" to p.validFieldsList,
        "targets" to p.targetsList.map { t -> mapOf("target_id" to t.targetId, "boot_id" to t.bootId,
            "sample_seq" to u64(t.sampleSeq), "sample_mono_us" to u64(t.sampleMonoUs), "received_mono_us" to u64(t.receivedMonoUs),
            "validity" to t.validity.name, "max_age_ms" to t.maxAgeMs.toUInt().toLong(), "error_code" to t.errorCode,
            "manufacturer_error" to t.manufacturerError, "target" to t.targetMap, "measured" to t.measuredMap,
            "valid_fields" to t.validFieldsList, "quality" to t.quality, "has_quality" to t.hasQuality, "clock_domain" to t.clockDomain,
            "timestamp_source" to (timestampSources[t.timestampSourceValue] ?: t.timestampSourceValue),
            "capture_uncertainty_us" to t.captureUncertaintyUs.toUInt().toLong(),
            "pressure_reference" to (pressureReferences[t.pressureReferenceValue] ?: t.pressureReferenceValue)) },
        "capabilities" to mapOf("protocol_version" to p.capabilities.protocolVersion,
            "dictionary_version" to p.capabilities.dictionaryVersion.toUInt().toLong(),
            "max_total_video_sessions" to p.capabilities.maxTotalVideoSessions.toUInt().toLong(),
            "targets" to p.capabilities.targetsList.map { t -> mapOf("target_id" to t.targetId, "kind" to t.kind,
                "supported_commands" to t.supportedCommandsList.map { it.name }, "available" to t.available,
                "feedback" to t.feedback, "reason" to t.reason, "channels" to t.channelsList.map { it.toUInt().toLong() },
                "position_units" to t.positionUnitsList,
                "deprecated_brush_channel" to if (t.hasDeprecatedBrushChannel()) t.deprecatedBrushChannel.toUInt().toLong() else null,
                "ranges" to t.rangesList.map { r ->
                    mapOf("parameter" to r.parameter, "min_value" to r.minValue, "max_value" to r.maxValue, "unit" to r.unit) }) },
            "sensors" to p.capabilities.sensorsList.map { s -> mapOf("sensor_id" to s.sensorId, "kind" to s.kind,
                "unit" to s.unit, "period_ms" to s.periodMs.toUInt().toLong(), "max_age_ms" to s.maxAgeMs.toUInt().toLong(),
                "per_sample_time" to s.perSampleTime, "available" to s.available, "reason" to s.reason) },
            "cameras" to p.capabilities.camerasList.map { c -> mapOf("camera_id" to c.cameraId, "label" to c.label,
                "position" to c.position, "state" to c.state, "max_sessions" to c.maxSessions.toUInt().toLong(), "error_code" to c.errorCode,
                "profiles" to c.profilesList.map { f -> mapOf("profile_id" to f.profileId, "width" to f.width.toUInt().toLong(),
                    "height" to f.height.toUInt().toLong(), "fps" to f.fps.toUInt().toLong(), "bitrate_kbps" to f.bitrateKbps.toUInt().toLong(),
                    "codec" to f.codec, "transport" to f.transport) }) }))
}
