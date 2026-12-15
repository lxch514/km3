package com.km3.console.acceptance

import android.os.Build
import android.os.Bundle
import android.os.Process
import android.provider.Settings
import androidx.test.platform.app.InstrumentationRegistry
import java.security.MessageDigest
import org.json.JSONArray
import org.json.JSONObject
import org.junit.Assume.assumeTrue
import org.junit.Test

/** Opt-in, read-only snapshot. No keys, aliases, local stores, Repository or Activity access. */
class DeviceIdentitySnapshotTest {
    @Test fun targetAppScopedDeviceIdentity() {
        val args = InstrumentationRegistry.getArguments()
        assumeTrue("需显式 km3_device_identity_snapshot=1", args.getString("km3_device_identity_snapshot") == "1")
        val expectedUid = args.getString("km3_expected_uid")?.toIntOrNull() ?: error("需显式预期目标 UID")
        val instrumentation = InstrumentationRegistry.getInstrumentation()
        val context = instrumentation.targetContext.applicationContext
        val report = JSONObject().put("schema", "km3-app-device-identity-v1").put("ok", false)
            .put("package", context.packageName).put("process_uid", Process.myUid())
            .put("target_uid", context.applicationInfo.uid)
        try {
            check(context.packageName == "com.km3.console") { "目标包不匹配" }
            check(Process.myUid() == expectedUid && context.applicationInfo.uid == expectedUid) { "目标 UID 不匹配" }
            val androidId = Settings.Secure.getString(context.contentResolver, Settings.Secure.ANDROID_ID)
            check(!androidId.isNullOrBlank()) { "目标 App SSAID 缺失" }
            val hash = MessageDigest.getInstance("SHA-256").digest(androidId.toByteArray(Charsets.UTF_8))
                .joinToString("") { "%02x".format(it.toInt() and 255) }
            report.put("android_id_sha256", hash).put("build_fingerprint", Build.FINGERPRINT)
                .put("manufacturer", Build.MANUFACTURER).put("model", Build.MODEL)
                .put("api", Build.VERSION.SDK_INT).put("supported_abis", JSONArray(Build.SUPPORTED_ABIS.toList()))
                .put("raw_android_id_exported", false).put("ok", true)
        } catch (failure: Exception) {
            report.put("failure_class", failure.javaClass.name).put("failure_message", failure.message?.take(256))
            throw failure
        } finally {
            instrumentation.sendStatus(0, Bundle().apply { putString("km3_public_evidence", report.toString()) })
        }
    }
}
