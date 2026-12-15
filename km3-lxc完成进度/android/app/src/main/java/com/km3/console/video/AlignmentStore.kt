/**
 * @file AlignmentStore.kt
 * @brief 在本机保存每路相机的辅助线和显示角度。
 * @hardware Android 遥控器
 * @note 按设备和机位保存在当前遥控器。
 */
package com.km3.console.video

import android.content.Context

/** 横线位置从上到下，竖线位置从左到右，均为可见画面的比例。 */
data class AlignmentLine(val ratio: Float, val visible: Boolean)

/** 每路固定为横黄、横红、竖黄、竖红。四分之一圈从原来的 180° 方向起算。 */
data class CameraAlignment(val lines: List<AlignmentLine>, val clockwiseTurns: Int = 0) {

    fun withLine(index: Int, line: AlignmentLine): CameraAlignment {
        if (index !in lines.indices) return this
        return copy(lines = lines.toMutableList().also { it[index] = line })
    }

    companion object {
        val Default = CameraAlignment(
            listOf(
                AlignmentLine(ratio = 0.35f, visible = true),
                AlignmentLine(ratio = 0.65f, visible = true),
                AlignmentLine(ratio = 0.35f, visible = true),
                AlignmentLine(ratio = 0.65f, visible = true),
            ),
        )
    }
}

/** 用 SharedPreferences 存，不引入额外依赖，也不碰全局 DataStore。 */
class AlignmentStore(context: Context) {

    private val preferences = context.applicationContext.getSharedPreferences("km3-video-alignment", Context.MODE_PRIVATE)

    private fun key(deviceId: String, cameraId: String) = "${deviceId.length}:$deviceId:$cameraId"

    fun load(deviceId: String, cameraId: String): CameraAlignment {
        val cameraKey = key(deviceId, cameraId)
        val stored = preferences.getString(cameraKey, null)
        val raw = stored ?: if (deviceId == kDefaultDeviceId) preferences.getString(cameraId, null) else null
        val parsed = raw?.split(';')?.mapNotNull { item ->
            val parts = item.split(',')
            if (parts.size != 2) return@mapNotNull null
            val ratio = parts[0].toFloatOrNull() ?: return@mapNotNull null
            if (!ratio.isFinite()) return@mapNotNull null
            AlignmentLine(ratio = ratio.coerceIn(0f, 1f), visible = parts[1] == "1")
        }.orEmpty()
        val lines = when (parsed.size) {
            CameraAlignment.Default.lines.size -> parsed
            2 -> {
                // 旧的机位键按未旋转图像保存，早期单机位键按屏幕保存。
                val horizontal = if (stored == null) parsed else parsed.map { it.copy(ratio = 1f - it.ratio) }
                horizontal + CameraAlignment.Default.lines.drop(2)
            }
            else -> CameraAlignment.Default.lines
        }
        val turns = preferences.getInt("quarter-turns:$cameraKey", 0).mod(4)
        return CameraAlignment(lines, turns)
    }

    fun save(deviceId: String, cameraId: String, alignment: CameraAlignment) {
        val cameraKey = key(deviceId, cameraId)
        val encoded = alignment.lines.joinToString(";") { line ->
            "${line.ratio},${if (line.visible) "1" else "0"}"
        }
        preferences.edit()
            .putString(cameraKey, encoded)
            .putInt("quarter-turns:$cameraKey", alignment.clockwiseTurns)
            .apply()
    }

}

/** 设备地址与设备标识也存本地：代码里不留任何现场 IP。 */
class VideoSettings(context: Context) {

    private val preferences = context.applicationContext.getSharedPreferences("km3-video-settings", Context.MODE_PRIVATE)

    init {
        // 设备 ID 统一简化为 km3，旧版本存过的长名字顺手换掉，省得再手填一次。
        if (preferences.getString("device_id", "").orEmpty() == kLegacyDeviceId) {
            preferences.edit().putString("device_id", kDefaultDeviceId).apply()
        }
    }

    var address: String
        get() = preferences.getString("address", "").orEmpty()
        set(value) = preferences.edit().putString("address", value.trim()).apply()

    var deviceId: String
        get() = preferences.getString("device_id", kDefaultDeviceId).orEmpty()
        set(value) = preferences.edit().putString("device_id", value.trim()).apply()
}

/** 设备 ID 与设备端配置里的 device.id 一致，首次打开就填好。 */
private const val kDefaultDeviceId = "km3"

/** 旧版本用过的自测 ID，读到时迁移成新值。 */
private const val kLegacyDeviceId = "km3-video-selftest"
