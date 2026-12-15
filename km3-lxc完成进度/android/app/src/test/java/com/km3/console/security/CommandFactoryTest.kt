package com.km3.console.security

import com.km3.console.data.*
import kotlinx.coroutines.test.runTest
import org.junit.Assert.*
import org.junit.Test
import java.util.UUID

class CommandFactoryTest {
    @Test fun uuidV7Preserves48BitTimestampAndIsMonotonicOnRollback() {
        val generator = MonotonicUuidV7()
        val now = 0x123456abcdefL
        val first = UUID.fromString(generator.next(now))
        val second = UUID.fromString(generator.next(now))
        val rollback = UUID.fromString(generator.next(now - 1000))
        assertEquals(now, first.mostSignificantBits ushr 16)
        assertEquals(7, first.version()); assertEquals(2, first.variant())
        assertTrue(first.toString() < second.toString()); assertTrue(second.toString() < rollback.toString())
    }
    @Test fun factoryDurablyAllocatesBeforeSigningAndPreservesSignedFields() = runTest {
        val fixture = FixtureSigner(); val storage = MemoryLocalStore()
        storage.registerNewKey(fixture.identity().keyId)
        storage.counts[fixture.identity().keyId] = java.math.BigInteger("9007199254740992")
        var observed: String? = null
        val checked = object : CommandSigner by fixture {
            override suspend fun sign(canonical: ByteArray): ByteArray {
                observed = storage.counts[fixture.identity().keyId].toString()
                return fixture.sign(canonical)
            }
        }
        val factory = CommandFactory(checked, storage, FakeClock())
        val params = mutableMapOf("target_id" to "mock-one", "output_percent" to "12.5")
        val signed = factory.create("device-test", "thruster.set_output", params, 3, 15000)
        params["output_percent"] = "99"
        assertEquals("9007199254740993", observed)
        assertEquals(observed, signed.command.commandSeq)
        assertEquals("12.5", signed.command.params["output_percent"])
        assertTrue(signed.envelopeJson.contains("\"command_seq\":\"9007199254740993\""))
        assertTrue(signed.envelopeJson.contains("\"ts\":\"${signed.command.ts}\""))
        assertTrue(CommandSecurity.verifyCommand(signed.command, signed.sig,
            mapOf(fixture.identity().keyId to CommandSecurity.decodeBase64(fixture.identity().spkiBase64))))
    }
    @Test fun failedSigningConsumesSequenceAndHasNoFallback() = runTest {
        val fixture = FixtureSigner(); val storage = MemoryLocalStore(); val key = fixture.identity().keyId
        storage.registerNewKey(key)
        val broken = object : CommandSigner by fixture {
            override suspend fun sign(canonical: ByteArray): ByteArray = error("unavailable TEE")
        }
        try { CommandFactory(broken, storage, FakeClock()).create("d", "estop", emptyMap(), 1, 15000); fail() }
        catch (_: IllegalStateException) { }
        assertEquals("1", storage.counts[key].toString())
    }
}
