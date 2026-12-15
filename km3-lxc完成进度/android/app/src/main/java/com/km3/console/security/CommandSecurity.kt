package com.km3.console.security

import java.security.AlgorithmParameters
import java.security.KeyFactory
import java.security.MessageDigest
import java.security.Signature
import java.security.interfaces.ECPublicKey
import java.security.spec.ECGenParameterSpec
import java.security.spec.ECParameterSpec
import java.security.spec.X509EncodedKeySpec
import java.util.Base64

/** Non-RT pure protocol helper. RFC8785 only for the complete nine-field command schema. */
object CommandSecurity {
    const val SIGNATURE_ALGORITHM = "ECDSA_P256_SHA256_DER"
    data class Command(
        val deviceId: String,
        val commandId: String,
        val commandType: String,
        val params: Map<String, String>,
        val priority: Int,
        val timeoutMs: Long,
        val ts: String,
        val commandSeq: String,
        val keyId: String,
    )
    private val types = setOf("climb.set_velocity", "motion.stop", "suspension.set_position",
        "thruster.set_output", "lift.set_position", "brush.set_enabled", "suction.set_enabled",
        "airknife.set_enabled", "relay.set_channel", "lift.set_enabled", "estop", "estop.clear",
        "config.update", "device.reboot")
    private val fields = setOf("device_id", "command_id", "command_type", "params", "priority",
        "timeout_ms", "ts", "command_seq", "key_id")

    fun parseCommand(json: String): Command {
        val root = StrictJson.parse(json) as? Map<*, *> ?: error("object required")
        require(root.keys == fields) { "exactly nine signing fields required" }
        fun string(key: String) = root[key] as? String ?: error("string required: $key")
        fun integer(key: String, max: Long): Long {
            val number = root[key] as? StrictJson.Number ?: error("number required")
            val decoded = number.token.toDouble()
            require(decoded.isFinite() && decoded >= 1.0 && decoded <= max.toDouble() && decoded % 1.0 == 0.0)
            return decoded.toLong()
        }
        val params = root["params"] as? Map<*, *> ?: error("params object required")
        val command = Command(string("device_id"), string("command_id"), string("command_type"),
            params.entries.associate { (it.key as? String ?: error("string key")) to
                (it.value as? String ?: error("string params value")) },
            integer("priority", 5).toInt(), integer("timeout_ms", 4294967295L),
            string("ts"), string("command_seq"), string("key_id"))
        validate(command)
        return command
    }
    private fun validate(c: Command) {
        require(c.deviceId.isNotEmpty() && c.commandId.isNotEmpty() && c.commandType in types)
        require(c.priority in 1..5 && c.timeoutMs in 1..4294967295L && validTimestamp(c.ts))
        require(c.commandSeq.matches(Regex("[1-9][0-9]{0,19}")))
        require(c.commandSeq.length < 20 || c.commandSeq <= "18446744073709551615")
        require(c.keyId.matches(Regex("[0-9a-f]{64}")))
        listOf(c.deviceId, c.commandId, c.commandType, c.ts, c.commandSeq, c.keyId).forEach {
            StrictJson.validateUnicode(it)
        }
        c.params.forEach { (k, v) -> StrictJson.validateUnicode(k); StrictJson.validateUnicode(v) }
        // Params remain signed strings. Never rewrite the deprecated brush alias before signing.
        when (c.commandType) {
            "lift.set_position" -> {
                require("position_steps" !in c.params) { "position_steps 已停用，改用 position + unit" }
                // 速度可选：带了就多一个 speed 键，没带仍是三键。
                require(c.params.keys == setOf("target_id", "position", "unit") ||
                    c.params.keys == setOf("target_id", "position", "unit", "speed")) {
                    "抬降需要 target_id + position + unit，速度可选"
                }
                require(!c.params.getValue("target_id").isBlank())
                require(c.params.getValue("position").toDoubleOrNull()?.isFinite() == true) { "position 必须是有限数值" }
                require(c.params["unit"] in setOf("mm", "deg")) { "unit 只能是 mm 或 deg" }
                c.params["speed"]?.let {
                    require(c.params["unit"] == "mm") { "speed 只对毫米轴有效" }
                    require(it.toDoubleOrNull()?.let { v -> v.isFinite() && v > 0.0 } == true) {
                        "speed 必须是正的有限数值"
                    }
                }
            }
            // 吊点绝对步数：键集固定为两项，整数串，签名前不改写任何参数。
            "suspension.set_position" -> {
                require(c.params.keys == setOf("target_id", "position_steps")) {
                    "吊点需要 target_id + position_steps"
                }
                require(!c.params.getValue("target_id").isBlank())
                val steps = c.params.getValue("position_steps")
                require(steps.matches(Regex("-?[0-9]{1,10}"))) { "position_steps 必须是十进制整数步" }
                require(steps.toIntOrNull() != null) { "position_steps 超出 32 位整数" }
            }
            "relay.set_channel" -> {
                require(c.params.keys == setOf("target_id", "channel", "enabled"))
                require(!c.params.getValue("target_id").isBlank())
                val channel = c.params.getValue("channel")
                require(channel.matches(Regex("[0-9]+")) && channel.toIntOrNull() in 1..255) { "channel 必须是 1..255 的整数" }
                require(c.params["enabled"] in setOf("true", "false")) { "enabled 必须是 true 或 false" }
            }
            // Deprecated compatibility alias: board adapter resolves its configured brush channel.
            "brush.set_enabled" -> {
                require(c.params.keys == setOf("target_id", "enabled"))
                require(!c.params.getValue("target_id").isBlank())
                require(c.params["enabled"] in setOf("true", "false"))
            }
            // 关节使能/失能：只带目标与布尔，没有数值参数可校验。
            "lift.set_enabled" -> {
                require(c.params.keys == setOf("target_id", "enabled"))
                require(!c.params.getValue("target_id").isBlank())
                require(c.params["enabled"] in setOf("true", "false")) { "enabled 必须是 true 或 false" }
            }
        }
    }
    /** All numeric values in this schema are exact positive uint32, emitted as decimal integers. */
    fun canonicalCommand(c: Command): String {
        validate(c)
        val params = c.params.toSortedMap().entries.joinToString(",", "{", "}") {
            quote(it.key) + ":" + quote(it.value)
        }
        return "{\"command_id\":" + quote(c.commandId) +
            ",\"command_seq\":" + quote(c.commandSeq) + ",\"command_type\":" + quote(c.commandType) +
            ",\"device_id\":" + quote(c.deviceId) + ",\"key_id\":" + quote(c.keyId) +
            ",\"params\":" + params + ",\"priority\":" + c.priority +
            ",\"timeout_ms\":" + c.timeoutMs + ",\"ts\":" + quote(c.ts) + "}"
    }
    fun canonicalCommandJson(json: String): String = canonicalCommand(parseCommand(json))
    private fun quote(value: String): String = buildString {
        append('"')
        for (ch in value) when (ch) {
            '"' -> append("\\\"")
            '\\' -> append("\\\\")
            '\b' -> append("\\b")
            '\t' -> append("\\t")
            '\n' -> append("\\n")
            '\u000c' -> append("\\f")
            '\r' -> append("\\r")
            else -> if (ch < ' ') append("\\u" + ch.code.toString(16).padStart(4, '0')) else append(ch)
        }
        append('"')
    }
    fun validTimestamp(ts: String): Boolean {
        val match = Regex("([0-9]{4})-([0-9]{2})-([0-9]{2})[Tt]([0-9]{2}):([0-9]{2}):" +
            "([0-9]{2})(?:\\.[0-9]+)?([Zz]|[+-][0-9]{2}:[0-9]{2})").matchEntire(ts) ?: return false
        val year = match.groupValues[1].toInt()
        val month = match.groupValues[2].toInt()
        val day = match.groupValues[3].toInt()
        val leap = year % 4 == 0 && (year % 100 != 0 || year % 400 == 0)
        val days = intArrayOf(0,31,28,31,30,31,30,31,31,30,31,30,31)
        if (month !in 1..12 || day !in 1..(days[month] + if (month == 2 && leap) 1 else 0) ||
            match.groupValues[4].toInt() !in 0..23 || match.groupValues[5].toInt() !in 0..59 ||
            match.groupValues[6].toInt() !in 0..60) return false
        val zone = match.groupValues[7]
        return zone.length == 1 || (zone.substring(1,3).toInt() in 0..23 && zone.substring(4).toInt() in 0..59)
    }
    fun decodeBase64(value: String): ByteArray {
        val bytes = Base64.getDecoder().decode(value)
        require(Base64.getEncoder().encodeToString(bytes) == value) { "canonical standard base64 required" }
        return bytes
    }
    internal fun p256Key(spki: ByteArray): ECPublicKey {
        // AlgorithmIdentifier must use the named P-256 OID, never explicit EC parameters.
        val namedAlgorithm = byteArrayOf(0x30,0x13,0x06,0x07,0x2a,0x86.toByte(),0x48,
            0xce.toByte(),0x3d,0x02,0x01,0x06,0x08,0x2a,0x86.toByte(),0x48,0xce.toByte(),
            0x3d,0x03,0x01,0x07)
        require(spki.size >= 23 && spki.copyOfRange(2, 23).contentEquals(namedAlgorithm))
        val key = KeyFactory.getInstance("EC").generatePublic(X509EncodedKeySpec(spki)) as ECPublicKey
        require(key.encoded.contentEquals(spki)) { "complete canonical SPKI DER required" }
        val parameters = AlgorithmParameters.getInstance("EC").apply {
            init(ECGenParameterSpec("secp256r1"))
        }.getParameterSpec(ECParameterSpec::class.java)
        require(key.params.curve == parameters.curve && key.params.generator == parameters.generator &&
            key.params.order == parameters.order && key.params.cofactor == parameters.cofactor)
        return key
    }
    fun keyId(spki: ByteArray): String {
        p256Key(spki)
        return MessageDigest.getInstance("SHA-256").digest(spki).joinToString("") { "%02x".format(it) }
    }
    private fun validDerSignature(sig: ByteArray): Boolean {
        if (sig.size !in 8..72 || sig[0] != 0x30.toByte() || (sig[1].toInt() and 255) != sig.size - 2) return false
        var pos = 2
        repeat(2) {
            if (pos + 2 > sig.size || sig[pos++].toInt() != 2) return false
            val n = sig[pos++].toInt() and 255
            if (n !in 1..33 || pos + n > sig.size || sig[pos].toInt() < 0 ||
                (n > 1 && sig[pos].toInt() == 0 && sig[pos + 1].toInt() >= 0)) return false
            pos += n
        }
        return pos == sig.size
    }
    fun verifyP256(spki: ByteArray, message: ByteArray, signature: ByteArray): Boolean = try {
        require(validDerSignature(signature))
        val verifier = Signature.getInstance("SHA256withECDSA")
        verifier.initVerify(p256Key(spki)); verifier.update(message); verifier.verify(signature)
    } catch (_: Exception) { false }
    fun verifyCommand(c: Command, sig: String, authorizedKeys: Map<String, ByteArray>): Boolean = try {
        val canonical = canonicalCommand(c)
        val key = authorizedKeys[c.keyId] ?: error("unauthorized")
        require(keyId(key) == c.keyId)
        verifyP256(key, canonical.toByteArray(Charsets.UTF_8), decodeBase64(sig))
    } catch (_: Exception) { false }
    fun authenticationInput(deviceId: String, nonce: ByteArray, ts: String): ByteArray {
        require(deviceId.isNotEmpty() && '\u0000' !in deviceId && nonce.size == 32 && validTimestamp(ts))
        StrictJson.validateUnicode(deviceId)
        return "km3-auth-v1\u0000".toByteArray(Charsets.UTF_8) + deviceId.toByteArray(Charsets.UTF_8) +
            byteArrayOf(0) + nonce + byteArrayOf(0) + ts.toByteArray(Charsets.UTF_8)
    }
    /** Uses the installed JCA provider; Ed25519 provider availability is an integration concern. */
    fun verifyEd25519(publicKey: ByteArray, message: ByteArray, signature: ByteArray): Boolean = try {
        require(publicKey.size == 32 && signature.size == 64)
        val prefix = byteArrayOf(0x30,0x2a,0x30,0x05,0x06,0x03,0x2b,0x65,0x70,0x03,0x21,0x00)
        val key = KeyFactory.getInstance("Ed25519").generatePublic(X509EncodedKeySpec(prefix + publicKey))
        Signature.getInstance("Ed25519").run { initVerify(key); update(message); verify(signature) }
    } catch (_: Exception) { false }
}

/** Minimal strict JSON parser, shared by the command parser and JVM vector consumer. */
internal object StrictJson {
    data class Number(val token: String)
    fun validateUnicode(text: String) {
        var i = 0
        while (i < text.length) {
            val c = text[i++]
            if (c.isHighSurrogate()) require(i < text.length && text[i++].isLowSurrogate())
            else require(!c.isLowSurrogate())
        }
    }
    fun parse(text: String): Any? {
        validateUnicode(text)
        return Parser(text).run { val result = value(); whitespace(); require(pos == text.length); result }
    }
    private class Parser(val text: String) {
        var pos = 0
        fun whitespace() { while (pos < text.length && text[pos] in " \t\r\n") pos++ }
        fun take(c: Char) { whitespace(); require(pos < text.length && text[pos++] == c) }
        fun value(): Any? {
            whitespace(); require(pos < text.length)
            return when (text[pos]) {
                '"' -> string()
                '{' -> {
                    take('{'); val map = linkedMapOf<String, Any?>(); whitespace()
                    if (pos < text.length && text[pos] == '}') { pos++; map } else {
                        while (true) {
                            val key = string(); require(!map.containsKey(key)) { "duplicate key" }
                            take(':'); map[key] = value(); whitespace()
                            if (pos < text.length && text[pos] == '}') { pos++; break }
                            take(',')
                        }; map
                    }
                }
                '[' -> {
                    take('['); val list = mutableListOf<Any?>(); whitespace()
                    if (pos < text.length && text[pos] == ']') { pos++; list } else {
                        while (true) {
                            list.add(value()); whitespace()
                            if (pos < text.length && text[pos] == ']') { pos++; break }; take(',')
                        }; list
                    }
                }
                't' -> literal("true", true)
                'f' -> literal("false", false)
                'n' -> literal("null", null)
                else -> {
                    val m = Regex("-?(?:0|[1-9][0-9]*)(?:\\.[0-9]+)?(?:[eE][+-]?[0-9]+)?")
                        .find(text, pos) ?: error("invalid value")
                    require(m.range.first == pos); pos = m.range.last + 1; Number(m.value)
                }
            }
        }
        private fun literal(token: String, result: Any?): Any? {
            require(text.startsWith(token, pos)); pos += token.length; return result
        }
        private fun string(): String {
            take('"')
            val result = StringBuilder()
            while (pos < text.length) {
                val c = text[pos++]
                if (c == '"') return result.toString().also { validateUnicode(it) }
                require(c >= ' ')
                if (c != '\\') result.append(c) else {
                    require(pos < text.length)
                    when (val escaped = text[pos++]) {
                        '"', '\\', '/' -> result.append(escaped)
                        'b' -> result.append('\b')
                        'f' -> result.append('\u000c')
                        'n' -> result.append('\n')
                        'r' -> result.append('\r')
                        't' -> result.append('\t')
                        'u' -> {
                            require(pos + 4 <= text.length)
                            val hex = text.substring(pos, pos + 4)
                            require(hex.all { it in "0123456789abcdefABCDEF" })
                            result.append(hex.toInt(16).toChar()); pos += 4
                        }
                        else -> error("invalid escape")
                    }
                }
            }
            error("unterminated string")
        }
    }
}
