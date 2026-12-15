package com.km3.console.security

import com.km3.console.data.PublicIdentity
import java.security.SecureRandom
import java.util.Base64
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock

/** Android adapters supply observations; JVM tests exercise enforcement, not hardware provenance. */
internal data class SigningKeyFacts(val spki: ByteArray, val certificates: List<ByteArray>,
                                    val securityLevel: Int, val keySize: Int, val nonExportable: Boolean,
                                    val algorithm: String, val originGenerated: Boolean)
internal interface HardwareSigningKey {
    val facts: SigningKeyFacts
    fun sign(bytes: ByteArray): ByteArray
}
internal interface HardwareSigningBackend {
    fun exists(): Boolean
    fun generate(attestationChallenge: ByteArray?)
    fun load(): HardwareSigningKey
    fun deleteNewFailedKey()
}

/** Sole production enrollment/identity/sign strategy. Never retries key generation or repairs counters. */
internal class PolicyEnforcedSigner(private val sequences: CommandSequenceStore,
                                    private val backend: HardwareSigningBackend,
                                    policy: SigningPolicyProvider,
                                    private val enrollment: Mutex = Mutex()) : CommandSigner {
    private val policy = SigningPolicyLease(policy)
    override suspend fun prepare(challenge: ByteArray): PublicIdentity = enrollment.withLock {
        require(challenge.size in 16..128) { "证明挑战需 16 至 128 字节" }
        val lease = policy.current()
        if (backend.exists()) return@withLock identity(lease)
        var attemptedGeneration = false
        try {
            policy.check(lease)
            attemptedGeneration = true
            backend.generate(if (lease.mode == SigningPolicyMode.STRICT_ATTESTATION) challenge.copyOf() else null)
            val identity = identity(lease)
            policy.check(lease)
            sequences.registerNewKey(identity.keyId)
            policy.check(lease)
            identity.copy(attestationChallengeBase64 = if (lease.mode == SigningPolicyMode.STRICT_ATTESTATION)
                Base64.getEncoder().encodeToString(challenge) else null)
        } catch (failure: Exception) {
            // Only reached after confirming no alias existed. Preserve any already committed counter.
            if (attemptedGeneration) {
                try { backend.deleteNewFailedKey() } catch (cleanup: Exception) { failure.addSuppressed(cleanup) }
            }
            throw failure
        }
    }
    override suspend fun identity(): PublicIdentity = identity(policy.current())
    private fun identity(lease: SigningPolicySnapshot): PublicIdentity {
        val key = checkedKey(lease)
        val proof = ByteArray(32).also(SecureRandom()::nextBytes)
        checkedSign(key, proof, lease)
        val facts = key.facts
        return PublicIdentity(CommandSecurity.keyId(facts.spki), Base64.getEncoder().encodeToString(facts.spki),
            facts.certificates.map { Base64.getEncoder().encodeToString(it) }, "TRUSTED_ENVIRONMENT", true,
            signingPolicy = lease.mode.name,
            attestationStatus = if (lease.mode == SigningPolicyMode.STRICT_ATTESTATION)
                "CHAIN_PRESENT_UNVERIFIED" else "DEVICE_BOUND_WAIVER_NO_ATTESTATION_PROOF",
            deviceBindingSha256 = lease.androidIdSha256, deviceBuildFingerprint = lease.buildFingerprint)
    }
    override suspend fun sign(canonical: ByteArray): ByteArray {
        val lease = policy.current()
        return checkedSign(checkedKey(lease), canonical, lease)
    }
    private fun checkedKey(lease: SigningPolicySnapshot): HardwareSigningKey {
        policy.check(lease)
        val key = backend.load()
        val facts = key.facts
        check(facts.securityLevel == 1) { "签名密钥不在精确 TRUSTED_ENVIRONMENT" }
        check(facts.keySize == 256 && facts.algorithm == "EC") { "签名密钥必须为 EC P-256" }
        check(facts.originGenerated) { "签名密钥必须由 Android Keystore 生成" }
        check(facts.nonExportable) { "私钥必须不可导出" }
        check(facts.certificates.isNotEmpty() && facts.certificates.all { it.isNotEmpty() } && facts.spki.isNotEmpty()) {
            "公钥证书缺失"
        }
        CommandSecurity.p256Key(facts.spki) // exact named P-256 SPKI, checked before any private-key operation
        if (lease.mode == SigningPolicyMode.STRICT_ATTESTATION) {
            check(facts.certificates.size >= 2) { "密钥证明链缺失" }
        }
        return key
    }
    private fun checkedSign(key: HardwareSigningKey, bytes: ByteArray, lease: SigningPolicySnapshot): ByteArray {
        policy.check(lease)
        val signature = key.sign(bytes)
        check(CommandSecurity.verifyP256(key.facts.spki, bytes, signature)) { "TEE P-256 签名自检失败" }
        policy.check(lease)
        return signature
    }
}
