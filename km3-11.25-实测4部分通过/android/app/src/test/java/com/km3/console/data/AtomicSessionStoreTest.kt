package com.km3.console.data

import androidx.datastore.preferences.core.PreferenceDataStoreFactory
import kotlinx.coroutines.*
import org.junit.Assert.*
import org.junit.Test
import java.io.File
import java.nio.file.Files

/** Public synthetic storage races. Cipher suspension models TEE work; no Android/network/secrets. */
class AtomicSessionStoreTest {
    private val candidate = StoredSession("PUBLIC-SYNTHETIC-CANDIDATE", Session("synthetic-user", "admin"),
        1800000000000, "https://public-synthetic.invalid/api/v1/")
    private val demoted = candidate.copy(identity = Session("synthetic-user", "viewer"))
    private class Cipher : SecretCipher {
        @Volatile var gateNextEncryption = false
        val entered = CompletableDeferred<Unit>()
        val release = CompletableDeferred<Unit>()
        override suspend fun encrypt(plaintext: ByteArray): ByteArray {
            if (gateNextEncryption) {
                gateNextEncryption = false
                entered.complete(Unit)
                release.await()
            }
            return plaintext.map { (it.toInt() xor 0x5a).toByte() }.toByteArray()
        }
        override suspend fun decrypt(ciphertext: ByteArray) = ciphertext.map { (it.toInt() xor 0x5a).toByte() }.toByteArray()
    }
    private fun case(block: suspend CoroutineScope.(DataStoreLocalStore, Cipher) -> Unit) = runBlocking {
        val dir = Files.createTempDirectory("km3-public-atomic-session-").toFile()
        val storeScope = CoroutineScope(SupervisorJob() + Dispatchers.IO)
        val cipher = Cipher()
        val store = DataStoreLocalStore(PreferenceDataStoreFactory.create(scope = storeScope) {
            File(dir, "synthetic.preferences_pb")
        }, cipher)
        try { store.writeSession(candidate); block(store, cipher) }
        finally {
            cipher.release.complete(Unit)
            storeScope.coroutineContext[Job]!!.cancelAndJoin()
            dir.deleteRecursively()
        }
    }
    @Test fun conditionalRefreshUpdatesOnlyTheExactCurrentCandidate() = case { store, _ ->
        assertTrue(store.replaceSession(candidate, demoted))
        assertEquals(demoted, store.readSession())
        assertFalse(store.replaceSession(candidate, candidate))
        assertEquals(demoted, store.readSession())
    }
    @Test fun logoutCanFinishDuringCipherWorkAndLateRefreshCannotRecreateBundle() = case { store, cipher ->
        cipher.gateNextEncryption = true
        val update = async { store.replaceSession(candidate, demoted) }
        withTimeout(3000) { cipher.entered.await() }
        withTimeout(3000) { store.writeBearer(null) }
        assertNull(store.readSession()); assertNull(store.readBearer())
        cipher.release.complete(Unit)
        assertFalse(withTimeout(3000) { update.await() })
        assertNull(store.readSession()); assertNull(store.readBearer())
    }
    @Test fun replacementLoginCanFinishDuringCipherWorkAndLateRefreshCannotOverwriteIt() = case { store, cipher ->
        cipher.gateNextEncryption = true
        val update = async { store.replaceSession(candidate, demoted) }
        withTimeout(3000) { cipher.entered.await() }
        val replacement = candidate.copy(bearer = "PUBLIC-SYNTHETIC-REPLACEMENT")
        withTimeout(3000) { store.writeSession(replacement) }
        cipher.release.complete(Unit)
        assertFalse(withTimeout(3000) { update.await() })
        assertEquals(replacement, store.readSession()); assertEquals(replacement.bearer, store.readBearer())
    }
}
