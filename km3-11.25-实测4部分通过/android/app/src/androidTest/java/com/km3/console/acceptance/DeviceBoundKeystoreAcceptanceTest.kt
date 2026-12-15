package com.km3.console.acceptance

import android.os.Build
import android.os.Bundle
import android.os.Process
import android.security.keystore.KeyInfo
import android.security.keystore.KeyProperties
import androidx.test.platform.app.InstrumentationRegistry
import com.km3.console.security.CommandSecurity
import com.km3.console.security.SigningPolicyMode
import com.km3.console.ui.ConsoleComposition
import java.math.BigInteger
import java.security.KeyFactory
import java.security.KeyStore
import java.security.PrivateKey
import java.security.SecureRandom
import java.util.Base64
import kotlinx.coroutines.runBlocking
import org.json.JSONArray
import org.json.JSONObject
import org.junit.Assume.assumeTrue
import org.junit.Test

/** Explicit authorized unit waiver acceptance. No Repository, Activity, network or trust provisioning. */
class DeviceBoundKeystoreAcceptanceTest {
    @Test fun formalDeviceBoundTeeKeyAndDurableSequence(): Unit = runBlocking {
        val args = InstrumentationRegistry.getArguments()
        assumeTrue("需显式 km3_device_bound_keystore_acceptance=1",
            args.getString("km3_device_bound_keystore_acceptance") == "1")
        val expectedUid = args.getString("km3_expected_uid")?.toIntOrNull() ?: error("需显式预期目标 UID")
        val instrumentation = InstrumentationRegistry.getInstrumentation()
        val context = instrumentation.targetContext.applicationContext
        val report = JSONObject().put("schema", "km3-g30-device-bound-keystore-v1").put("ok", false)
            .put("package", context.packageName).put("process_uid", Process.myUid())
            .put("target_uid", context.applicationInfo.uid).put("primary_alias", "km3-command-v1")
            .put("attestation_challenge_requested", false).put("certificate_chain_is_attestation_proof", false)
            .put("fulfills_original_attestation_requirement", false).put("authorized_users_updated", false)
        try {
            check(context.packageName == "com.km3.console") { "目标包不匹配" }
            check(Process.myUid() == expectedUid && context.applicationInfo.uid == expectedUid) { "目标 UID 不匹配" }
            if (Build.VERSION.SDK_INT < 31) error("需 API 31 以上精确验证 TEE 安全级别")
            val policy = ConsoleComposition.signingPolicy(context).snapshot()
            check(policy.mode == SigningPolicyMode.DEVICE_BOUND_NO_ATTESTATION_V1) { "本机无证明链例外未配置" }
            report.put("signing_policy", policy.mode.name).put("device_binding_sha256", policy.androidIdSha256)
                .put("device_build_fingerprint", policy.buildFingerprint)
            val ks = KeyStore.getInstance("AndroidKeyStore").apply { load(null) }
            report.put("primary_existed", ks.containsAlias("km3-command-v1"))
            // Reuse the production delegate to avoid competing DataStores for the same file.
            val store = ConsoleComposition.localStore(context)
            val signer = ConsoleComposition.commandSigner(context, store)
            val challenge = ByteArray(32).also(SecureRandom()::nextBytes)
            val identity = signer.prepare(challenge)
            check(identity.signingPolicy == policy.mode.name && identity.attestationChallengeBase64 == null)
            check(identity.attestationStatus == "DEVICE_BOUND_WAIVER_NO_ATTESTATION_PROOF")
            check(identity.selfVerified && identity.securityLevel == "TRUSTED_ENVIRONMENT")
            check(identity.attestationChainBase64.isNotEmpty()) { "公钥证书缺失" }
            val key = ks.getKey("km3-command-v1", null) as? PrivateKey ?: error("正式私钥缺失")
            val info = KeyFactory.getInstance(key.algorithm, "AndroidKeyStore").getKeySpec(key, KeyInfo::class.java)
            check(info.securityLevel == KeyProperties.SECURITY_LEVEL_TRUSTED_ENVIRONMENT && info.keySize == 256)
            check(info.origin == KeyProperties.ORIGIN_GENERATED) { "正式密钥必须由 Android Keystore 生成" }
            check(key.encoded == null) { "私钥必须不可导出" }
            val proof = ByteArray(32).also(SecureRandom()::nextBytes)
            val signature = signer.sign(proof)
            val spki = Base64.getDecoder().decode(identity.spkiBase64)
            check(CommandSecurity.keyId(spki) == identity.keyId && CommandSecurity.verifyP256(spki, proof, signature))
            report.put("key_id", identity.keyId).put("spki_base64", identity.spkiBase64)
                .put("security_level", identity.securityLevel).put("security_level_code", info.securityLevel)
                .put("key_origin_code", info.origin).put("origin_generated", true)
                .put("key_size", info.keySize).put("private_key_nonexportable", true)
                .put("self_verified", identity.selfVerified).put("attestation_status", identity.attestationStatus)
                .put("attestation_chain_base64", JSONArray(identity.attestationChainBase64))
                .put("certificate_chain_length", identity.attestationChainBase64.size)
                .put("attestation_challenge_base64", JSONObject.NULL)
                .put("signature_algorithm", "ECDSA_P256_SHA256_DER")
                .put("proof_base64", Base64.getEncoder().encodeToString(proof))
                .put("signature_base64", Base64.getEncoder().encodeToString(signature)).put("signature_verified", true)
            val first = BigInteger(store.allocateSequence(identity.keyId))
            check(signer.prepare(ByteArray(32).also(SecureRandom()::nextBytes)).keyId == identity.keyId)
            val second = BigInteger(store.allocateSequence(identity.keyId))
            check(second == first.add(BigInteger.ONE)) { "持久序号未严格递增" }
            check(signer.identity().keyId == identity.keyId)
            report.put("durable_sequences_consumed", 2).put("sequence_strictly_incremented", true)
                .put("primary_retained", ks.containsAlias("km3-command-v1"))
            check(ks.containsAlias("km3-command-v1"))
            report.put("ok", true)
        } catch (failure: Exception) {
            report.put("mandatory_stop", 8).put("failure_class", failure.javaClass.name)
                .put("failure_message", failure.message?.take(512) ?: "无诊断信息")
            throw AssertionError("本机例外正式密钥验收失败，停止后续操作；参见公开 km3_public_evidence", failure)
        } finally {
            instrumentation.sendStatus(0, Bundle().apply { putString("km3_public_evidence", report.toString()) })
        }
    }
}
