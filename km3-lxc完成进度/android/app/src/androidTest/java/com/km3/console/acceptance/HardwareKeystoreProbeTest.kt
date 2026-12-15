package com.km3.console.acceptance

import android.os.Bundle
import android.os.Process
import androidx.test.platform.app.InstrumentationRegistry
import com.km3.console.security.AndroidKeystoreSigner
import com.km3.console.security.CommandSecurity
import com.km3.console.ui.ConsoleComposition
import java.math.BigInteger
import java.security.KeyStore
import java.security.PrivateKey
import java.security.SecureRandom
import java.security.cert.X509Certificate
import java.util.Base64
import java.util.UUID
import kotlinx.coroutines.runBlocking
import org.json.JSONArray
import org.json.JSONObject
import org.junit.Assume.assumeTrue
import org.junit.Test

/** Explicit M5 acceptance only. Never launches an Activity, Repository, or ViewModel. */
class HardwareKeystoreProbeTest {
    @Test fun primaryP256TeeAttestationAndTemporaryEd25519Probe() = runBlocking {
        val args = InstrumentationRegistry.getArguments()
        assumeTrue("需显式 km3_hardware_acceptance=1", args.getString("km3_hardware_acceptance") == "1")
        val instrumentation = InstrumentationRegistry.getInstrumentation()
        val context = instrumentation.targetContext.applicationContext
        val report = JSONObject().put("schema", "km3-g30-keystore-acceptance-v1")
            .put("ok", false).put("package", context.packageName)
            .put("process_uid", Process.myUid()).put("target_uid", context.applicationInfo.uid)
            .put("primary_alias", "km3-command-v1")
        fun publish() = instrumentation.sendStatus(0, Bundle().apply {
            putString("km3_public_evidence", report.toString())
        })
        try {
            check(context.packageName == "com.km3.console") { "目标不是 KM3 App" }
            check(Process.myUid() == context.applicationInfo.uid) { "探测必须运行在目标 App UID" }
            val ks = KeyStore.getInstance("AndroidKeyStore").apply { load(null) }
            val existed = ks.containsAlias("km3-command-v1")
            report.put("primary_existed", existed)
            // The production provider reuses its Context.preferencesDataStore delegate cache.
            // Creating another DataStore for the same file would be unsafe; never do that here.
            val store = ConsoleComposition.localStore(context)
            val signer = AndroidKeystoreSigner(store)
            val challenge = ByteArray(32).also { SecureRandom().nextBytes(it) }
            report.put("requested_challenge_base64", Base64.getEncoder().encodeToString(challenge))
            val identity = signer.prepare(challenge)
            report.put("key_id", identity.keyId).put("spki_base64", identity.spkiBase64)
                .put("security_level", identity.securityLevel).put("self_verified", identity.selfVerified)
                .put("attestation_chain_base64", JSONArray(identity.attestationChainBase64))
            check(identity.securityLevel == "TRUSTED_ENVIRONMENT") { "必须为 TRUSTED_ENVIRONMENT" }
            check(identity.selfVerified) { "正式 signer 签名自检失败" }
            check(identity.attestationChainBase64.size >= 2) { "密钥证明链缺失" }
            val key = ks.getKey("km3-command-v1", null) as? PrivateKey ?: error("正式私钥缺失")
            // Only inspect nullness; never serialize, print or persist a private key.
            check(key.encoded == null) { "私钥必须不可导出" }
            report.put("private_key_nonexportable", true)
            val cert = ks.getCertificate("km3-command-v1") as X509Certificate
            val actualChallenge = attestationChallenge(cert)
            report.put("attested_challenge_base64", Base64.getEncoder().encodeToString(actualChallenge))
                .put("requested_challenge_applied", !existed)
            if (!existed) check(actualChallenge.contentEquals(challenge)) { "新密钥证明挑战不匹配" }
            val proof = ByteArray(32).also { SecureRandom().nextBytes(it) }
            val signature = signer.sign(proof)
            check(CommandSecurity.verifyP256(Base64.getDecoder().decode(identity.spkiBase64), proof, signature)) {
                "G30 P-256 签名验签失败"
            }
            report.put("signature_algorithm", "ECDSA_P256_SHA256_DER")
                .put("proof_base64", Base64.getEncoder().encodeToString(proof))
                .put("signature_base64", Base64.getEncoder().encodeToString(signature))
                .put("signature_verified", true)
            // Consume two durable sequence numbers, never reset or repair an existing counter.
            val first = BigInteger(store.allocateSequence(identity.keyId))
            check(signer.prepare(ByteArray(32).also { SecureRandom().nextBytes(it) }).keyId == identity.keyId)
            val second = BigInteger(store.allocateSequence(identity.keyId))
            check(second == first.add(BigInteger.ONE)) { "正式持久序号未严格递增" }
            report.put("durable_sequences_consumed", 2).put("sequence_strictly_incremented", true)
            // probeEd25519 owns/deletes ONLY <random temporary alias>-ed25519-probe.
            val temporary = "km3-m5-probe-${UUID.randomUUID()}"
            val ed = AndroidKeystoreSigner(store, temporary).probeEd25519(challenge)
            report.put("ed25519", JSONObject().put("supported", ed.supported).put("detail", ed.detail)
                .put("temporary_alias_removed", !ks.containsAlias("$temporary-ed25519-probe")))
            check(!ks.containsAlias("$temporary-ed25519-probe")) { "临时 Ed25519 别名未清理" }
            report.put("primary_retained", ks.containsAlias("km3-command-v1")).put("ok", true)
            publish()
        } catch (failure: Exception) {
            report.put("mandatory_stop", 8).put("failure_class", failure.javaClass.name)
                .put("failure_message", failure.message?.take(512) ?: "无诊断信息")
            publish()
            throw AssertionError("G30 硬件密钥验收失败，停止后续 G30 操作；参见公开 km3_public_evidence", failure)
        }
    }

    /** Decode only the public Android key-attestation challenge, with strict DER bounds. */
    private fun attestationChallenge(cert: X509Certificate): ByteArray {
        val extension = cert.getExtensionValue("1.3.6.1.4.1.11129.2.1.17") ?: error("Android 密钥证明扩展缺失")
        val wrapped = Der(extension).read(0x04)
        val sequence = Der(Der(wrapped).read(0x30))
        sequence.read(0x02) // attestationVersion
        sequence.read(0x0a) // attestationSecurityLevel
        sequence.read(0x02) // keymasterVersion
        sequence.read(0x0a) // keymasterSecurityLevel
        return sequence.read(0x04)
    }

    private class Der(private val bytes: ByteArray) {
        private var offset = 0
        private fun byte(): Int {
            check(offset < bytes.size) { "证明 DER 越界" }
            return bytes[offset++].toInt() and 255
        }
        fun read(tag: Int): ByteArray {
            check(byte() == tag) { "证明 DER 类型错误" }
            val initial = byte()
            var length = initial
            if (initial >= 128) {
                val count = initial and 127
                check(count in 1..4) { "证明 DER 长度错误" }
                length = 0
                repeat(count) { length = Math.addExact(Math.multiplyExact(length, 256), byte()) }
            }
            check(length >= 0 && length <= bytes.size - offset) { "证明 DER 内容越界" }
            return bytes.copyOfRange(offset, offset + length).also { offset += length }
        }
    }
}
