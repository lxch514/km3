package com.km3.console.security

import android.os.Build
import android.os.SystemClock
import android.security.keystore.KeyGenParameterSpec
import android.security.keystore.KeyInfo
import android.security.keystore.KeyProperties
import com.km3.console.data.PublicIdentity
import com.km3.console.data.SecretCipher
import java.security.KeyFactory
import java.security.KeyPairGenerator
import java.security.KeyStore
import java.security.PrivateKey
import java.security.Signature
import java.security.spec.ECGenParameterSpec
import java.util.concurrent.ConcurrentHashMap
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import javax.crypto.Cipher
import javax.crypto.KeyGenerator
import javax.crypto.SecretKey
import javax.crypto.spec.GCMParameterSpec

class AndroidConsoleClock : ConsoleClock {
    override fun monotonicMs() = SystemClock.elapsedRealtime()
    override fun wallTimeMs() = System.currentTimeMillis()
}

/** No software fallback. Construction never generates a key or reads policy. */
class AndroidKeystoreSigner(sequences: CommandSequenceStore,
                            private val alias: String = "km3-command-v1",
                            policyProvider: SigningPolicyProvider = StrictSigningPolicy) : CommandSigner {
    private fun store() = KeyStore.getInstance("AndroidKeyStore").apply { load(null) }
    private val strategy = PolicyEnforcedSigner(sequences, object : HardwareSigningBackend {
        override fun exists() = store().containsAlias(alias)
        override fun generate(attestationChallenge: ByteArray?) {
            val builder = KeyGenParameterSpec.Builder(alias, KeyProperties.PURPOSE_SIGN or KeyProperties.PURPOSE_VERIFY)
                .setAlgorithmParameterSpec(ECGenParameterSpec("secp256r1"))
                .setDigests(KeyProperties.DIGEST_SHA256)
            // Omission is allowed only by the separately validated explicit local unit policy.
            if (attestationChallenge != null) builder.setAttestationChallenge(attestationChallenge)
            KeyPairGenerator.getInstance(KeyProperties.KEY_ALGORITHM_EC, "AndroidKeyStore").apply {
                initialize(builder.build())
            }.generateKeyPair()
        }
        override fun load(): HardwareSigningKey {
            if (Build.VERSION.SDK_INT < 31) error("需 API 31 以上精确验证 TEE 安全级别")
            val ks = store()
            val key = ks.getKey(alias, null) as? PrivateKey ?: error("尚未生成 TEE 签名密钥")
            val info = KeyFactory.getInstance(key.algorithm, "AndroidKeyStore").getKeySpec(key, KeyInfo::class.java)
            val chain = ks.getCertificateChain(alias)?.toList() ?: error("公钥证书缺失")
            val facts = SigningKeyFacts(chain.firstOrNull()?.publicKey?.encoded ?: byteArrayOf(),
                chain.map { it.encoded }, info.securityLevel, info.keySize, key.encoded == null, key.algorithm, info.origin == KeyProperties.ORIGIN_GENERATED)
            return object : HardwareSigningKey {
                override val facts = facts
                override fun sign(bytes: ByteArray): ByteArray = Signature.getInstance("SHA256withECDSA").run {
                    initSign(key); update(bytes); sign()
                }
            }
        }
        override fun deleteNewFailedKey() = store().deleteEntry(alias)
    }, policyProvider, enrollments.getOrPut(alias) { Mutex() })
    private companion object { val enrollments = ConcurrentHashMap<String, Mutex>() }
    override suspend fun prepare(challenge: ByteArray): PublicIdentity = withContext(Dispatchers.IO) { strategy.prepare(challenge) }
    override suspend fun identity(): PublicIdentity = withContext(Dispatchers.IO) { strategy.identity() }
    override suspend fun sign(canonical: ByteArray): ByteArray = withContext(Dispatchers.IO) { strategy.sign(canonical) }

    /** Only an explicitly invoked independent temporary probe, never a formal signing fallback. */
    suspend fun probeEd25519(challenge: ByteArray): KeystoreProbe = withContext(Dispatchers.IO) {
        require(challenge.size in 16..128)
        val probeAlias = "$alias-ed25519-probe"
        val ks = store()
        check(!ks.containsAlias(probeAlias)) { "临时 Ed25519 别名已存在，拒绝修改" }
        try {
            KeyPairGenerator.getInstance("Ed25519", "AndroidKeyStore").apply {
                initialize(KeyGenParameterSpec.Builder(probeAlias, KeyProperties.PURPOSE_SIGN or KeyProperties.PURPOSE_VERIFY)
                    .setDigests(KeyProperties.DIGEST_NONE).setAttestationChallenge(challenge).build())
            }.generateKeyPair()
            KeystoreProbe("Ed25519", true, "生成成功；须人工核对与已定硬件结论的差异")
        } catch (failure: Exception) {
            KeystoreProbe("Ed25519", false, failure.javaClass.simpleName)
        } finally { ks.deleteEntry(probeAlias) }
    }
}
data class KeystoreProbe(val algorithm: String, val supported: Boolean, val detail: String)

/** DataStore sees only versioned AES-GCM ciphertext. AndroidKeystore AES key never leaves device. */
class AndroidSecretCipher(private val alias: String = "km3-session-v1") : SecretCipher {
    @Synchronized private fun key(): SecretKey {
        val store = KeyStore.getInstance("AndroidKeyStore").apply { load(null) }
        return store.getKey(alias, null) as? SecretKey ?: KeyGenerator.getInstance(KeyProperties.KEY_ALGORITHM_AES, "AndroidKeyStore").run {
            init(KeyGenParameterSpec.Builder(alias, KeyProperties.PURPOSE_ENCRYPT or KeyProperties.PURPOSE_DECRYPT)
                .setBlockModes(KeyProperties.BLOCK_MODE_GCM).setEncryptionPaddings(KeyProperties.ENCRYPTION_PADDING_NONE)
                .setRandomizedEncryptionRequired(true).setKeySize(256).build())
            generateKey()
        }
    }
    override suspend fun encrypt(plaintext: ByteArray): ByteArray = withContext(Dispatchers.IO) { Cipher.getInstance("AES/GCM/NoPadding").run {
        init(Cipher.ENCRYPT_MODE, key())
        updateAAD("km3-ticket-v1".toByteArray(Charsets.UTF_8))
        byteArrayOf(1, iv.size.toByte()) + iv + doFinal(plaintext)
    } }
    override suspend fun decrypt(ciphertext: ByteArray): ByteArray = withContext(Dispatchers.IO) {
        require(ciphertext.size >= 30 && ciphertext[0] == 1.toByte()) { "会话密文损坏" }
        val ivSize = ciphertext[1].toInt() and 255
        require(ivSize == 12 && ciphertext.size >= 2 + ivSize + 16)
        Cipher.getInstance("AES/GCM/NoPadding").run {
            init(Cipher.DECRYPT_MODE, key(), GCMParameterSpec(128, ciphertext.copyOfRange(2, 2 + ivSize)))
            updateAAD("km3-ticket-v1".toByteArray(Charsets.UTF_8))
            doFinal(ciphertext.copyOfRange(2 + ivSize, ciphertext.size))
        }
    }
}
