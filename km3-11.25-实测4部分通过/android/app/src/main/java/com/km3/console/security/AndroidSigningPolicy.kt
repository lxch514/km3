package com.km3.console.security

import android.content.Context
import android.os.Build
import android.os.Process
import android.provider.Settings
import android.system.ErrnoException
import android.system.Os
import android.system.OsConstants
import android.system.StructStat
import java.io.File
import java.io.FileInputStream
import java.nio.ByteBuffer
import java.nio.charset.CodingErrorAction

/** Reads only noBackupFilesDir/signing-policy.json, using an owner-only non-symlink descriptor. */
class AndroidSigningPolicyProvider(context: Context) : SigningPolicyProvider {
    private val app = context.applicationContext
    private val file = File(app.noBackupFilesDir, "signing-policy.json")

    override fun snapshot(): SigningPolicySnapshot {
        if (Build.VERSION.SDK_INT < 31) error("需 API 31 以上精确验证 TEE 安全级别")
        check(app.applicationInfo.uid == Process.myUid()) { "签名策略必须由目标 App UID 读取" }
        val descriptor = try {
            Os.open(file.absolutePath, OsConstants.O_RDONLY or OsConstants.O_CLOEXEC or OsConstants.O_NOFOLLOW or
                OsConstants.O_NONBLOCK, 0)
        } catch (failure: ErrnoException) {
            if (failure.errno == OsConstants.ENOENT) return StrictSigningPolicy.snapshot()
            throw IllegalStateException("无法安全读取签名策略", failure)
        }
        val config: String
        val revision: String
        FileInputStream(descriptor).use { input ->
            val before = Os.fstat(descriptor)
            validate(before)
            val bytes = input.readBytesBounded()
            val after = Os.fstat(descriptor)
            validate(after)
            check(stamp(before) == stamp(after) && bytes.size.toLong() == after.st_size) { "签名策略读取期间发生变化" }
            val pathStat = Os.lstat(file.absolutePath)
            validate(pathStat)
            check(stamp(after) == stamp(pathStat)) { "签名策略文件被替换" }
            config = Charsets.UTF_8.newDecoder().onMalformedInput(CodingErrorAction.REPORT)
                .onUnmappableCharacter(CodingErrorAction.REPORT).decode(ByteBuffer.wrap(bytes)).toString()
            revision = stamp(after)
        }
        val androidId = Settings.Secure.getString(app.contentResolver, Settings.Secure.ANDROID_ID)
        val binding = SigningDeviceBinding(androidId?.takeIf { it.isNotBlank() }
            ?.let { SigningPolicyRules.sha256(it.toByteArray(Charsets.UTF_8)) }, Build.FINGERPRINT)
        return SigningPolicyRules.resolve(config, binding, revision)
    }

    private fun validate(stat: StructStat) {
        SigningPolicyRules.requirePrivateFile(OsConstants.S_ISREG(stat.st_mode), stat.st_uid,
            Process.myUid(), stat.st_mode, stat.st_nlink, stat.st_size)
    }
    private fun stamp(stat: StructStat) = listOf(stat.st_dev, stat.st_ino, stat.st_uid.toLong(),
        stat.st_mode.toLong(), stat.st_nlink, stat.st_size, stat.st_mtime, stat.st_ctime).joinToString(":")
    private fun FileInputStream.readBytesBounded(): ByteArray {
        val bytes = ByteArray(8193)
        var count = 0
        while (count < bytes.size) {
            val read = read(bytes, count, bytes.size - count)
            if (read == -1) break
            count += read
        }
        check(count in 1..8192) { "签名策略文件长度错误" }
        return bytes.copyOf(count)
    }
}
