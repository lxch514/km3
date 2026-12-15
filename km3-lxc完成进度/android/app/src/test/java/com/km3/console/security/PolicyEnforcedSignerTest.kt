package com.km3.console.security

import com.km3.console.data.DataStoreLocalStore
import com.km3.console.data.SecretCipher
import androidx.datastore.preferences.core.PreferenceDataStoreFactory
import androidx.datastore.preferences.core.edit
import androidx.datastore.preferences.core.stringPreferencesKey
import java.nio.file.Files
import java.security.KeyPairGenerator
import java.security.Signature
import java.security.spec.ECGenParameterSpec
import kotlinx.coroutines.*
import kotlinx.coroutines.flow.first
import kotlinx.coroutines.test.runTest
import org.junit.Assert.*
import org.junit.Test

/** Synthetic JVM keys test actual production strategy; these are never hardware acceptance evidence. */
class PolicyEnforcedSignerTest {
    private class Backend : HardwareSigningBackend {
        private val pair = KeyPairGenerator.getInstance("EC").apply { initialize(ECGenParameterSpec("secp256r1")) }.generateKeyPair()
        var facts = SigningKeyFacts(pair.public.encoded, listOf(byteArrayOf(1)), 1, 256, true, "EC", true)
        var present = false
        var generations = 0
        var deletions = 0
        var signs = 0
        var appliedChallenge: ByteArray? = null
        var generationFailure = false
        var duringGenerate: () -> Unit = {}
        var duringSign: () -> Unit = {}
        override fun exists() = present
        override fun generate(attestationChallenge: ByteArray?) {
            generations++; appliedChallenge = attestationChallenge; present = true; duringGenerate()
            if (generationFailure) error("synthetic generation failure")
        }
        override fun load() = object : HardwareSigningKey {
            override val facts = this@Backend.facts
            override fun sign(bytes: ByteArray): ByteArray {
                signs++; duringSign()
                return Signature.getInstance("SHA256withECDSA").run { initSign(pair.private); update(bytes); sign() }
            }
        }
        override fun deleteNewFailedKey() { deletions++; present = false }
    }
    private class Sequences : CommandSequenceStore {
        val registrations = mutableListOf<String>()
        var registrationFailure = false
        override suspend fun registerNewKey(keyId: String) { registrations += keyId; if (registrationFailure) error("counter failure") }
        override suspend fun allocateSequence(keyId: String): String = error("not used in enrollment")
    }
    private val unit = "a".repeat(64)
    private fun waiver(revision: String = "file-1") = SigningPolicyRules.resolve(
        """{"version":1,"mode":"DEVICE_BOUND_NO_ATTESTATION_V1","android_id_sha256":"$unit","build_fingerprint":"test-build"}""",
        SigningDeviceBinding(unit, "test-build"), revision)
    private val challenge = ByteArray(32) { (it + 1).toByte() }
    private suspend fun reject(action: suspend () -> Unit) {
        try { action(); fail("must reject") } catch (_: IllegalArgumentException) { } catch (_: IllegalStateException) { }
    }
    @Test fun strictRequestsChallengeAndRejectsLeafOnlyWithoutRetry() = runTest {
        val backend = Backend(); val sequences = Sequences()
        val signer = PolicyEnforcedSigner(sequences, backend, StrictSigningPolicy)
        reject { signer.prepare(challenge) }
        assertArrayEquals(challenge, backend.appliedChallenge)
        assertEquals(1, backend.generations); assertEquals(1, backend.deletions)
        assertEquals(0, backend.signs); assertTrue(sequences.registrations.isEmpty())
    }
    @Test fun strictWithChainPreservesChallengeAndOriginalPolicy() = runTest {
        val backend = Backend().apply { facts = facts.copy(certificates = listOf(byteArrayOf(1), byteArrayOf(2))) }
        val sequences = Sequences(); val signer = PolicyEnforcedSigner(sequences, backend, StrictSigningPolicy)
        val identity = signer.prepare(challenge)
        assertEquals("STRICT_ATTESTATION", identity.signingPolicy)
        assertEquals("CHAIN_PRESENT_UNVERIFIED", identity.attestationStatus)
        assertEquals(java.util.Base64.getEncoder().encodeToString(challenge), identity.attestationChallengeBase64)
        assertEquals(1, sequences.registrations.size)
        assertTrue(CommandSecurity.verifyP256(backend.facts.spki, challenge, signer.sign(challenge)))
    }
    @Test fun exactWaiverOmitsChallengeAndHonestlyLabelsCertificateOnly() = runTest {
        val backend = Backend(); val sequences = Sequences()
        val signer = PolicyEnforcedSigner(sequences, backend, SigningPolicyProvider { waiver() })
        val identity = signer.prepare(challenge)
        assertNull(backend.appliedChallenge); assertNull(identity.attestationChallengeBase64)
        assertEquals("DEVICE_BOUND_NO_ATTESTATION_V1", identity.signingPolicy)
        assertEquals("DEVICE_BOUND_WAIVER_NO_ATTESTATION_PROOF", identity.attestationStatus)
        assertEquals(unit, identity.deviceBindingSha256); assertEquals("test-build", identity.deviceBuildFingerprint)
        assertEquals(1, identity.attestationChainBase64.size)
        assertEquals(identity.keyId, signer.prepare(challenge).keyId)
        assertEquals(1, sequences.registrations.size); assertEquals(1, backend.generations)
        assertEquals(0, backend.deletions)
    }
    @Test fun existingAliasNeverRegistersRepairsOrDeletesCounter() = runTest {
        val backend = Backend().apply { present = true }; val sequences = Sequences()
        val signer = PolicyEnforcedSigner(sequences, backend, SigningPolicyProvider { waiver() })
        signer.prepare(challenge); signer.identity(); signer.sign(challenge)
        assertEquals(0, backend.generations); assertTrue(sequences.registrations.isEmpty()); assertEquals(0, backend.deletions)
    }
    @Test fun softwareStrongboxUnknownExportableWrongSizeAlgorithmCurveAndMissingCertificateRejectBeforeSigning() = runTest {
        val wrongCurve = KeyPairGenerator.getInstance("EC").apply { initialize(ECGenParameterSpec("secp384r1")) }.generateKeyPair().public.encoded
        val backend = Backend().apply { present = true }; val initial = backend.facts
        val invalid = listOf(initial.copy(securityLevel = 0), initial.copy(securityLevel = 2), initial.copy(securityLevel = -1),
            initial.copy(originGenerated = false), initial.copy(nonExportable = false), initial.copy(keySize = 384), initial.copy(algorithm = "RSA"),
            initial.copy(spki = wrongCurve), initial.copy(certificates = emptyList()), initial.copy(certificates = listOf(byteArrayOf())))
        for (facts in invalid) {
            backend.facts = facts
            val signer = PolicyEnforcedSigner(Sequences(), backend, SigningPolicyProvider { waiver() })
            reject { signer.prepare(challenge) }; reject { signer.identity() }; reject { signer.sign(challenge) }
        }
        assertEquals(0, backend.signs); assertEquals(0, backend.deletions); assertEquals(0, backend.generations)
    }
    @Test fun existingLeafRejectedByStrictIdentityAndSignWithoutDeletion() = runTest {
        val backend = Backend().apply { present = true }
        val signer = PolicyEnforcedSigner(Sequences(), backend, StrictSigningPolicy)
        reject { signer.prepare(challenge) }; reject { signer.identity() }; reject { signer.sign(challenge) }
        assertEquals(0, backend.signs); assertEquals(0, backend.deletions)
    }
    @Test fun policyRemovedOrReplacedBeforeSignStopsAndLatches() = runTest {
        for (replacement in listOf(StrictSigningPolicy.snapshot(), waiver("replacement-inode"))) {
            val backend = Backend(); var snapshot = waiver()
            val signer = PolicyEnforcedSigner(Sequences(), backend, SigningPolicyProvider { snapshot })
            signer.prepare(challenge); val priorSigns = backend.signs
            snapshot = replacement; reject { signer.sign(challenge) }
            snapshot = waiver(); reject { signer.sign(challenge) }
            assertEquals(priorSigns, backend.signs); assertEquals(0, backend.deletions)
        }
    }
    @Test fun policyChangedDuringSignNeverReturnsSignature() = runTest {
        val backend = Backend(); var snapshot = waiver()
        val signer = PolicyEnforcedSigner(Sequences(), backend, SigningPolicyProvider { snapshot })
        signer.prepare(challenge)
        backend.duringSign = { snapshot = StrictSigningPolicy.snapshot() }
        reject { signer.sign(challenge) }; reject { signer.identity() }
        assertEquals(0, backend.deletions)
    }
    @Test fun policyChangedDuringGenerationDeletesOnlyNewKeyAndNeverRegistersCounter() = runTest {
        val backend = Backend(); val sequences = Sequences(); var snapshot = waiver()
        val signer = PolicyEnforcedSigner(sequences, backend, SigningPolicyProvider { snapshot })
        backend.duringGenerate = { snapshot = StrictSigningPolicy.snapshot() }
        reject { signer.prepare(challenge) }
        assertEquals(1, backend.generations); assertEquals(1, backend.deletions)
        assertEquals(0, backend.signs); assertTrue(sequences.registrations.isEmpty())
    }
    @Test fun generationFailureHasNoImplicitRetryOrChallengeDrop() = runTest {
        val backend = Backend().apply { generationFailure = true }
        val signer = PolicyEnforcedSigner(Sequences(), backend, StrictSigningPolicy)
        reject { signer.prepare(challenge) }
        assertEquals(1, backend.generations); assertArrayEquals(challenge, backend.appliedChallenge)
        assertEquals(1, backend.deletions)
    }
    @Test fun registrationFailureRemovesOnlyNewKeyAndDoesNotResetStore() = runTest {
        val backend = Backend(); val sequences = Sequences().apply { registrationFailure = true }
        val signer = PolicyEnforcedSigner(sequences, backend, SigningPolicyProvider { waiver() })
        reject { signer.prepare(challenge) }
        assertEquals(1, sequences.registrations.size); assertEquals(1, backend.deletions)
    }
    @Test fun malformedOrMismatchedPolicyPreventsEvenGeneration() = runTest {
        val backend = Backend()
        val signer = PolicyEnforcedSigner(Sequences(), backend, SigningPolicyProvider {
            SigningPolicyRules.resolve("{}", SigningDeviceBinding(unit, "test-build"))
        })
        reject { signer.prepare(challenge) }; reject { signer.sign(challenge) }
        assertEquals(0, backend.generations); assertEquals(0, backend.signs); assertEquals(0, backend.deletions)
    }
    @Test fun existingAliasWithRealMissingOrCorruptDataStoreCounterStillFailsClosed() = runTest {
        val dir = Files.createTempDirectory("km3-policy-counter-").toFile()
        val scope = CoroutineScope(SupervisorJob() + Dispatchers.IO)
        val prefs = PreferenceDataStoreFactory.create(scope = scope) { java.io.File(dir, "state.preferences_pb") }
        val store = DataStoreLocalStore(prefs, object : SecretCipher {
            override suspend fun encrypt(plaintext: ByteArray) = error("no session access")
            override suspend fun decrypt(ciphertext: ByteArray) = error("no session access")
        })
        val backend = Backend().apply { present = true }
        val signer = PolicyEnforcedSigner(store, backend, SigningPolicyProvider { waiver() })
        val clock = object : ConsoleClock { override fun monotonicMs() = 0L; override fun wallTimeMs() = 1700000000000L }
        val factory = CommandFactory(signer, store, clock)
        try {
            val identity = signer.prepare(challenge)
            reject { factory.create("fixture", "fixture-no-send", emptyMap(), 3, 1000) }
            prefs.edit { it[stringPreferencesKey("command_sequence_${identity.keyId}")] = "corrupt" }
            reject { factory.create("fixture", "fixture-no-send", emptyMap(), 3, 1000) }
            assertEquals("corrupt", prefs.data.first()[stringPreferencesKey("command_sequence_${identity.keyId}")])
            assertEquals(0, backend.generations); assertEquals(0, backend.deletions)
        } finally { scope.coroutineContext[Job]!!.cancelAndJoin(); dir.deleteRecursively() }
    }
}
