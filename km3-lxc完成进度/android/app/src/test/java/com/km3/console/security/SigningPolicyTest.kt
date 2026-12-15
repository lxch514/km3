package com.km3.console.security

import org.junit.Assert.*
import org.junit.Test

class SigningPolicyTest {
    private val hash = SigningPolicyRules.sha256("synthetic-app-ssaid".toByteArray())
    private val binding = SigningDeviceBinding(hash, "synthetic/exact/build:34/test")
    private fun config(unit: String = hash, build: String = binding.buildFingerprint) =
        """{"version":1,"mode":"DEVICE_BOUND_NO_ATTESTATION_V1","android_id_sha256":"$unit","build_fingerprint":"$build"}"""
    private fun reject(action: () -> Unit) {
        try { action(); fail("must fail closed") } catch (_: IllegalArgumentException) { } catch (_: IllegalStateException) { }
    }
    @Test fun onlyExactOwnerOnlyRegularSingleLinkBoundedFilesAccepted() {
        SigningPolicyRules.requirePrivateFile(true, 10001, 10001, 32768 + 384, 1L, 100L)
        for (mode in listOf(0, 256, 420, 438, 448, 384 + 512, 384 + 1024, 384 + 2048)) {
            reject { SigningPolicyRules.requirePrivateFile(true, 10001, 10001, 32768 + mode, 1L, 100L) }
        }
        reject { SigningPolicyRules.requirePrivateFile(false, 10001, 10001, 384, 1L, 100L) }
        reject { SigningPolicyRules.requirePrivateFile(true, 10002, 10001, 384, 1L, 100L) }
        reject { SigningPolicyRules.requirePrivateFile(true, 10001, 10001, 384, 2L, 100L) }
        reject { SigningPolicyRules.requirePrivateFile(true, 10001, 10001, 384, 1L, 0L) }
        reject { SigningPolicyRules.requirePrivateFile(true, 10001, 10001, 384, 1L, 8193L) }
    }
    @Test fun missingPolicyKeepsStrictWithoutRequiringAnIdentifier() {
        assertEquals(SigningPolicyMode.STRICT_ATTESTATION,
            SigningPolicyRules.resolve(null, SigningDeviceBinding(null, "")).mode)
    }
    @Test fun exactUnitAndBuildEnableOnlyExplicitWaiver() {
        val policy = SigningPolicyRules.resolve(config(), binding, "inode-1")
        assertEquals(SigningPolicyMode.DEVICE_BOUND_NO_ATTESTATION_V1, policy.mode)
        assertEquals(hash, policy.androidIdSha256)
        assertEquals(binding.buildFingerprint, policy.buildFingerprint)
        assertNotEquals(policy, SigningPolicyRules.resolve(config(), binding, "inode-2"))
    }
    @Test fun wrongUnitBuildOrMissingAppIdentifierReject() {
        reject { SigningPolicyRules.resolve(config("0".repeat(64)), binding) }
        reject { SigningPolicyRules.resolve(config(build = "different-build"), binding) }
        reject { SigningPolicyRules.resolve(config(), binding.copy(androidIdSha256 = null)) }
        reject { SigningPolicyRules.resolve(config(), binding.copy(androidIdSha256 = "")) }
        reject { SigningPolicyRules.resolve(config(), binding.copy(androidIdSha256 = "not-a-hash")) }
    }
    @Test fun malformedPartialGlobalAndAmbiguousConfigurationsReject() {
        val invalid = listOf("", " ", "null", "[]", "{}", "{" , config().dropLast(1),
            config().replace("\"version\":1", "\"version\":\"1\""),
            config().replace("\"version\":1", "\"version\":1.0"),
            config().replace("\"version\":1", "\"version\":1,\"version\":1"),
            config().replace("DEVICE_BOUND_NO_ATTESTATION_V1", "ALLOW_ALL"),
            config().replace(hash, "*"), config().replace(hash, hash.uppercase()),
            config().replace(binding.buildFingerprint, ""),
            config().dropLast(1) + ",\"allow_software\":true}",
            "{\"version\":1,\"mode\":\"DEVICE_BOUND_NO_ATTESTATION_V1\"}",
            config() + " trailing", " ".repeat(8193))
        invalid.forEach { reject { SigningPolicyRules.resolve(it, binding) } }
    }
    @Test fun observedMutationIsLatchedEvenIfPolicyRestored() {
        var value = SigningPolicyRules.resolve(config(), binding, "inode-1")
        val guard = SigningPolicyLease(SigningPolicyProvider { value })
        val first = guard.current()
        guard.check(first)
        value = SigningPolicyRules.resolve(config(), binding, "inode-2")
        reject { guard.check(first) }
        value = first
        reject { guard.check(first) }
    }
    @Test fun observedReadErrorIsLatchedAndNeverBecomesStrictFallback() {
        var error = false
        val guard = SigningPolicyLease(SigningPolicyProvider {
            if (error) error("invalid file") else SigningPolicyRules.resolve(config(), binding)
        })
        guard.current(); error = true; reject { guard.current() }
        error = false; reject { guard.current() }
    }
}
