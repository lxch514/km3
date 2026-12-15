package com.km3.console.data

import androidx.datastore.preferences.core.PreferenceDataStoreFactory
import androidx.datastore.preferences.core.edit
import androidx.datastore.preferences.core.stringPreferencesKey
import kotlinx.coroutines.*
import kotlinx.coroutines.test.runTest
import org.junit.Assert.*
import org.junit.Test
import java.io.File
import java.nio.file.Files

/** Test cipher intentionally has no application binding; only verifies storage plumbing. */
class LocalStoreTest {
    private val cipher = object : SecretCipher {
        override suspend fun encrypt(plaintext: ByteArray) = plaintext.map { (it.toInt() xor 0x5a).toByte() }.toByteArray()
        override suspend fun decrypt(ciphertext: ByteArray) = encrypt(ciphertext)
    }
    @Test fun persistedCounterSettingsSelectionAndEncryptedBearerSurviveRestart() = runTest {
        val dir = Files.createTempDirectory("km3-store-test").toFile()
        val file = File(dir, "state.preferences_pb")
        var scope = CoroutineScope(SupervisorJob() + Dispatchers.IO)
        var prefs = PreferenceDataStoreFactory.create(scope = scope) { file }
        var store = DataStoreLocalStore(prefs, cipher)
        val key = "a".repeat(64)
        try {
            store.registerNewKey(key)
            coroutineScope { (1..32).map { async { store.allocateSequence(key) } }.awaitAll().let {
                assertEquals((1..32).map(Int::toString).toSet(), it.toSet())
            } }
            val settings = SiteSettings("https://example.invalid", "configured.invalid", 4312, 17000, 4000)
            assertFalse(store.signedOut()); store.setSignedOut(true)
            store.saveSettings(settings); store.selectDevice("selected-from-list"); store.writeBearer("secret-ticket-test")
            assertFalse(file.readBytes().toString(Charsets.ISO_8859_1).contains("secret-ticket-test"))
            scope.coroutineContext[Job]!!.cancelAndJoin()
            scope = CoroutineScope(SupervisorJob() + Dispatchers.IO)
            prefs = PreferenceDataStoreFactory.create(scope = scope) { file }
            store = DataStoreLocalStore(prefs, cipher)
            assertTrue(store.signedOut())
            assertEquals("33", store.allocateSequence(key))
            assertEquals(settings, store.settings()); assertEquals("selected-from-list", store.selectedDevice())
            assertEquals("secret-ticket-test", store.readBearer())
            store.writeBearer(null); assertNull(store.readBearer())
        } finally { scope.coroutineContext[Job]!!.cancelAndJoin(); dir.deleteRecursively() }
    }
    @Test fun uint64MaxMissingAndCorruptCountersFailClosed() = runTest {
        val dir = Files.createTempDirectory("km3-counter-test").toFile()
        val scope = CoroutineScope(SupervisorJob() + Dispatchers.IO)
        val prefs = PreferenceDataStoreFactory.create(scope = scope) { File(dir, "state.preferences_pb") }
        val store = DataStoreLocalStore(prefs, cipher); val key = "b".repeat(64)
        suspend fun mustFail() { try { store.allocateSequence(key); fail("must fail closed") } catch (_: IllegalArgumentException) { } catch (_: IllegalStateException) { } }
        try {
            mustFail()
            prefs.edit { it[stringPreferencesKey("command_sequence_$key")] = "18446744073709551614" }
            assertEquals("18446744073709551615", store.allocateSequence(key)); mustFail()
            for (bad in listOf("-1", "01", "NaN", "18446744073709551616", "")) {
                prefs.edit { it[stringPreferencesKey("command_sequence_$key")] = bad }; mustFail()
            }
            val other = "c".repeat(64); store.registerNewKey(other); assertEquals("1", store.allocateSequence(other))
        } finally { scope.coroutineContext[Job]!!.cancelAndJoin(); dir.deleteRecursively() }
    }
    @Test fun unreadableDataStoreIsNotReset() = runTest {
        val dir = Files.createTempDirectory("km3-corrupt-test").toFile()
        val file = File(dir, "state.preferences_pb"); file.writeBytes(byteArrayOf(0xff.toByte(), 0xff.toByte(), 0xff.toByte()))
        val scope = CoroutineScope(SupervisorJob() + Dispatchers.IO)
        val store = DataStoreLocalStore(PreferenceDataStoreFactory.create(scope = scope) { file }, cipher)
        try {
            try { store.allocateSequence("a".repeat(64)); fail() } catch (_: androidx.datastore.core.CorruptionException) { }
            assertArrayEquals(byteArrayOf(0xff.toByte(), 0xff.toByte(), 0xff.toByte()), file.readBytes())
        } finally { scope.coroutineContext[Job]!!.cancelAndJoin(); dir.deleteRecursively() }
    }
}
