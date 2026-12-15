package com.km3.console.acceptance

import android.os.Build
import android.os.Bundle
import android.os.Process
import android.security.keystore.KeyGenParameterSpec
import android.security.keystore.KeyInfo
import android.security.keystore.KeyProperties
import androidx.test.platform.app.InstrumentationRegistry
import com.km3.console.security.CommandSecurity
import java.security.KeyFactory
import java.security.KeyPairGenerator
import java.security.KeyStore
import java.security.PrivateKey
import java.security.SecureRandom
import java.security.Signature
import java.security.spec.ECGenParameterSpec
import java.util.Base64
import java.util.UUID
import org.json.JSONObject
import org.junit.Assume.assumeTrue
import org.junit.Test

/** Separately authorized diagnostic. A successful result never satisfies M5 attestation. */
class TemporaryP256NoAttestationProbeTest {
    @Test fun temporaryP256WithoutAttestationChallenge() {
        val args = InstrumentationRegistry.getArguments()
        assumeTrue("需显式 km3_temp_no_attestation_probe=1", args.getString("km3_temp_no_attestation_probe") == "1")
        val instrumentation = InstrumentationRegistry.getInstrumentation()
        val context = instrumentation.targetContext.applicationContext
        val alias = "km3-diag-noattest-${UUID.randomUUID()}"
        val protectedAliases = linkedMapOf(
            "PRIMARY_COMMAND_DO_NOT_TOUCH" to "km3-command-v1",
            "DEBUG_UNTRUSTED_DO_NOT_TOUCH" to "km3-debug-untrusted-v1",
            "SESSION_AES_DO_NOT_TOUCH" to "km3-session-v1",
        )
        val report = JSONObject().put("schema", "km3-g30-temporary-p256-noattestation-v1")
            .put("ok", false).put("package", context.packageName)
            .put("process_uid", Process.myUid()).put("target_uid", context.applicationInfo.uid)
            .put("temporary_alias", alias)
            .put("aliases_label", JSONObject().put("this_key", "TEMPORARY_DIAGNOSTIC_NOT_TRUSTED_PRIMARY")
                .put("protected_aliases", publicFields(protectedAliases)))
            .put("attestation_challenge_requested", false)
            .put("fulfills_original_attestation_requirement", false)
            .put("certificate_chain_is_attestation_proof", false)
        var store: KeyStore? = null
        var ownsAlias = false
        var before: Map<String, Boolean>? = null
        var failure: Throwable? = null
        try {
            check(context.packageName == "com.km3.console") { "目标不是 KM3 App" }
            check(Process.myUid() == context.applicationInfo.uid) { "必须在目标 App UID 内运行" }
            val expectedUid = args.getString("km3_expected_target_uid")?.toIntOrNull()
                ?: error("需显式预期目标 UID")
            check(Process.myUid() == expectedUid) { "目标 UID 与现场核对值不符" }
            if (Build.VERSION.SDK_INT < 31) error("需 API31 以上精确检查 KeyInfo")
            val ks = KeyStore.getInstance("AndroidKeyStore").apply { load(null) }
            store = ks
            before = protectedAliases.mapValues { (_, value) -> ks.containsAlias(value) }
            report.put("protected_alias_presence_before", publicFields(before))
            check(alias.startsWith("km3-diag-noattest-") && !ks.containsAlias(alias)) { "临时别名必须全新且属于本次探测" }
            ownsAlias = true
            report.put("temporary_alias_absent_before", true)
            KeyPairGenerator.getInstance(KeyProperties.KEY_ALGORITHM_EC, "AndroidKeyStore").apply {
                initialize(KeyGenParameterSpec.Builder(alias, KeyProperties.PURPOSE_SIGN or KeyProperties.PURPOSE_VERIFY)
                    .setAlgorithmParameterSpec(ECGenParameterSpec("secp256r1"))
                    .setDigests(KeyProperties.DIGEST_SHA256)
                    // Deliberately NO setAttestationChallenge, StrongBox request, or fallback.
                    .build())
            }.generateKeyPair()
            report.put("key_generated", true)
            val key = ks.getKey(alias, null) as? PrivateKey ?: error("临时私钥缺失")
            val info = KeyFactory.getInstance(key.algorithm, "AndroidKeyStore").getKeySpec(key, KeyInfo::class.java)
            report.put("security_level_code", info.securityLevel).put("key_size_bits", info.keySize)
            check(info.securityLevel == KeyProperties.SECURITY_LEVEL_TRUSTED_ENVIRONMENT) { "临时密钥不在 TRUSTED_ENVIRONMENT，停止" }
            check(info.keySize == 256) { "临时密钥不是 P-256 大小" }
            check(key.encoded == null) { "临时私钥必须不可导出" }
            report.put("security_level", "TRUSTED_ENVIRONMENT").put("private_key_nonexportable", true)
            val certificate = ks.getCertificate(alias) ?: error("临时公钥证书缺失")
            val spki = certificate.publicKey.encoded
            val proof = ByteArray(32).also { SecureRandom().nextBytes(it) }
            val signature = Signature.getInstance("SHA256withECDSA").run {
                initSign(key); update(proof); sign()
            }
            check(CommandSecurity.verifyP256(spki, proof, signature)) { "临时 P-256 签名验签失败" }
            report.put("signature_verified", true).put("signature_algorithm", "ECDSA_P256_SHA256_DER")
                .put("key_id", CommandSecurity.keyId(spki)).put("spki_base64", Base64.getEncoder().encodeToString(spki))
                .put("proof_base64", Base64.getEncoder().encodeToString(proof))
                .put("signature_base64", Base64.getEncoder().encodeToString(signature))
                .put("certificate_chain_length", ks.getCertificateChain(alias)?.size ?: 0)
        } catch (caught: Throwable) {
            failure = caught
        } finally {
            try {
                if (ownsAlias) {
                    check(alias.startsWith("km3-diag-noattest-")) { "拒绝清理非本次临时别名" }
                    val ks = checkNotNull(store)
                    ks.deleteEntry(alias)
                    check(!ks.containsAlias(alias)) { "临时别名清理失败" }
                    report.put("temporary_alias_removed", true)
                }
            } catch (cleanup: Throwable) {
                report.put("cleanup_failure_class", cleanup.javaClass.name)
                    .put("cleanup_failure_message", cleanup.message ?: "无诊断信息")
                if (failure == null) failure = cleanup else failure!!.addSuppressed(cleanup)
            }
            try {
                val ks = store
                if (ks != null && before != null) {
                    val after = protectedAliases.mapValues { (_, value) -> ks.containsAlias(value) }
                    report.put("protected_alias_presence_after", publicFields(after))
                    check(before == after) { "正式/辅助/AES别名存在状态改变，停止" }
                    report.put("protected_alias_presence_unchanged", true)
                }
            } catch (integrity: Throwable) {
                if (failure == null) failure = integrity else failure!!.addSuppressed(integrity)
            }
        }
        report.put("ok", failure == null)
        failure?.let {
            report.put("mandatory_stop", 8).put("failure_class", it.javaClass.name)
                .put("failure_message", it.message ?: "无诊断信息")
                .put("failure_stack", it.stackTraceToString())
        }
        instrumentation.sendStatus(0, Bundle().apply { putString("km3_temp_public_evidence", report.toString()) })
        failure?.let { throw AssertionError("临时无证明P-256探测失败；停止，原M5证明要求仍未满足", it) }
    }

    private fun publicFields(values: Map<String, *>): JSONObject = JSONObject().apply {
        values.forEach { (label, value) -> put(label, value) }
    }
}
