package com.km3.console.security

import org.junit.Assert.*
import org.junit.Test

class CommandSecurityTest {
    private fun vectors(): Map<*, *> {
        val stream = requireNotNull(javaClass.classLoader!!.getResourceAsStream("security-v1.json"))
        return stream.bufferedReader(Charsets.UTF_8).use { StrictJson.parse(it.readText()) as Map<*, *> }
    }
    private fun hex(text: String): ByteArray = text.chunked(2).map { it.toInt(16).toByte() }.toByteArray()
    @Test fun sharedCanonicalAndP256Vectors() {
        val vectors = vectors()
        val key = vectors["p256"] as Map<*, *>
        val spki = CommandSecurity.decodeBase64(key["spki_der_base64"] as String)
        val keyId = key["key_id"] as String
        assertEquals(keyId, CommandSecurity.keyId(spki))
        for (entry in vectors["invalid_p256_signatures"] as List<*>) {
            val v = entry as Map<*, *>
            val message = ((vectors["commands"] as List<*>)[0] as Map<*, *>)["canonical"] as String
            assertFalse(v["name"] as String, CommandSecurity.verifyP256(spki, message.toByteArray(Charsets.UTF_8),
                CommandSecurity.decodeBase64(v["base64"] as String)))
        }
        for (entry in vectors["commands"] as List<*>) {
            val v = entry as Map<*, *>
            val name = v["name"] as String
            val command = CommandSecurity.parseCommand(v["input"] as String)
            val canonical = CommandSecurity.canonicalCommand(command)
            assertEquals(name, v["canonical"], canonical)
            val sig = v["signature_base64"] as String
            val der = CommandSecurity.decodeBase64(sig)
            assertTrue(name, CommandSecurity.verifyP256(spki, canonical.toByteArray(Charsets.UTF_8), der))
            assertTrue(name, CommandSecurity.verifyCommand(command, sig, mapOf(keyId to spki)))
            assertFalse(name, CommandSecurity.verifyCommand(command, sig, emptyMap()))
            assertFalse(name, CommandSecurity.verifyCommand(command.copy(params = command.params + ("injected" to "changed")), sig, mapOf(keyId to spki)))
            val corrupt = der.copyOf().also { it[it.lastIndex] = (it.last().toInt() xor 1).toByte() }
            assertFalse(name, CommandSecurity.verifyP256(spki, canonical.toByteArray(), corrupt))
            assertFalse(name, CommandSecurity.verifyP256(spki, canonical.toByteArray(), der + byteArrayOf(0)))
        }
    }
    @Test fun sharedInvalidSchemaVectors() {
        for (entry in vectors()["invalid_commands"] as List<*>) {
            val v = entry as Map<*, *>
            var rejected = false
            try { CommandSecurity.canonicalCommandJson(v["input"] as String) } catch (_: Exception) { rejected = true }
            assertTrue(v["name"] as String, rejected)
        }
        for (entry in vectors()["invalid_base64"] as List<*>) {
            var rejected = false
            try { CommandSecurity.decodeBase64(entry as String) } catch (_: Exception) { rejected = true }
            assertTrue("base64 $entry", rejected)
        }
    }
    @Test fun sharedAuthenticationKnownAnswer() {
        val auth = vectors()["auth"] as Map<*, *>
        val nonce = hex(auth["nonce_hex"] as String)
        val input = CommandSecurity.authenticationInput(auth["device_id"] as String, nonce, auth["ts"] as String)
        assertArrayEquals(hex(auth["input_hex"] as String), input)
        val signature = hex(auth["signature_hex"] as String)
        val key = hex(auth["public_key_hex"] as String)
        assertTrue(CommandSecurity.verifyEd25519(key, input, signature))
        assertFalse(CommandSecurity.verifyEd25519(key, input + byteArrayOf(0), signature))
    }
    @Test fun strictPublicKeyAndUnicodeBoundaries() {
        val vectors = vectors()
        val key = vectors["p256"] as Map<*, *>
        for (spki in listOf(CommandSecurity.decodeBase64(key["wrong_curve_spki_base64"] as String),
            CommandSecurity.decodeBase64(key["explicit_parameters_spki_base64"] as String),
            CommandSecurity.decodeBase64(key["spki_der_base64"] as String) + byteArrayOf(0), byteArrayOf(0x30, 0))) {
            var rejected = false
            try { CommandSecurity.keyId(spki) } catch (_: Exception) { rejected = true }
            assertTrue(rejected)
        }
        val command = CommandSecurity.parseCommand(((vectors["commands"] as List<*>)[0] as Map<*, *>)["input"] as String)
        var rejected = false
        try { CommandSecurity.canonicalCommand(command.copy(params = mapOf("bad" to "\ud800"))) }
        catch (_: Exception) { rejected = true }
        assertTrue(rejected)
    }
}
