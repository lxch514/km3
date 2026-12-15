package com.km3.console.security

import java.security.MessageDigest

/** Local administrative policy only; never obtained from the network or a UI checkbox. */
enum class SigningPolicyMode { STRICT_ATTESTATION, DEVICE_BOUND_NO_ATTESTATION_V1 }

data class SigningDeviceBinding(val androidIdSha256: String?, val buildFingerprint: String)

data class SigningPolicySnapshot(val mode: SigningPolicyMode, val revision: String,
                                 val androidIdSha256: String? = null, val buildFingerprint: String? = null)

fun interface SigningPolicyProvider { fun snapshot(): SigningPolicySnapshot }

object StrictSigningPolicy : SigningPolicyProvider {
    override fun snapshot() = SigningPolicySnapshot(SigningPolicyMode.STRICT_ATTESTATION, "strict-absent")
}

/** Pure parsing and exact unit/build binding, shared with the Android file adapter and JVM tests. */
object SigningPolicyRules {
    fun sha256(bytes: ByteArray): String = MessageDigest.getInstance("SHA-256").digest(bytes)
        .joinToString("") { "%02x".format(it.toInt() and 255) }

    internal fun requirePrivateFile(regular: Boolean, ownerUid: Int, expectedUid: Int,
                                    mode: Int, links: Long, size: Long) {
        check(regular && ownerUid == expectedUid && (mode and 4095) == 384 && links == 1L && size in 1L..8192L) {
            "签名策略须为目标 App 所有的 0600 单链接常规文件"
        }
    }

    fun resolve(config: String?, binding: SigningDeviceBinding, revision: String = "absent"): SigningPolicySnapshot {
        if (config == null) return SigningPolicySnapshot(SigningPolicyMode.STRICT_ATTESTATION, revision)
        require(config.toByteArray(Charsets.UTF_8).size in 1..8192) { "签名策略文件长度错误" }
        val obj = StrictJson.parse(config) as? Map<*, *> ?: error("签名策略必须为对象")
        require(obj.keys == setOf("version", "mode", "android_id_sha256", "build_fingerprint")) { "签名策略字段错误" }
        require((obj["version"] as? StrictJson.Number)?.token == "1") { "签名策略版本错误" }
        require(obj["mode"] == SigningPolicyMode.DEVICE_BOUND_NO_ATTESTATION_V1.name) { "签名策略模式错误" }
        val unit = obj["android_id_sha256"] as? String ?: error("缺少本机绑定")
        val build = obj["build_fingerprint"] as? String ?: error("缺少系统版本绑定")
        require(unit.matches(Regex("[0-9a-f]{64}")) && build.isNotBlank() && build.length <= 2048) { "签名策略绑定无效" }
        require(binding.androidIdSha256?.matches(Regex("[0-9a-f]{64}")) == true) { "目标 App SSAID 缺失" }
        require(unit == binding.androidIdSha256 && build == binding.buildFingerprint) { "签名策略与本机或系统版本不匹配" }
        return SigningPolicySnapshot(SigningPolicyMode.DEVICE_BOUND_NO_ATTESTATION_V1,
            revision + ":" + sha256(config.toByteArray(Charsets.UTF_8)), unit, build)
    }
}

/** Pins exact first observation. Any observed change/error permanently stops this signer instance. */
internal class SigningPolicyLease(private val provider: SigningPolicyProvider) {
    private var pinned: SigningPolicySnapshot? = null
    private var invalidated = false
    @Synchronized fun current(): SigningPolicySnapshot {
        check(!invalidated) { "签名策略已失效，需管理员核对并重启应用" }
        try {
            val next = provider.snapshot()
            val previous = pinned
            check(previous == null || previous == next) { "签名策略发生变化，停止签名" }
            pinned = next
            return next
        } catch (failure: Exception) {
            invalidated = true
            throw failure
        }
    }
    fun check(expected: SigningPolicySnapshot) { check(current() == expected) { "签名策略发生变化" } }
}
