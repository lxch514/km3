/**
 * @file AlignmentStore.kt
 * @brief 每路相机的两条辅助线的位置与显隐，存在本机。
 * @hardware Android 遥控器
 * @note 按设备和机位保存在当前遥控器。
 */
package com.km3.console.video

import android.content.Context
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext

/** 一条辅助线：位置是画面高度的比例（0 顶部，1 底部）。 */
data class AlignmentLine(val ratio: Float, val visible: Boolean)

/** 一路相机的辅助线集合，目前固定两条。 */
data class CameraAlignment(val lines: List<AlignmentLine>) {

    fun withLine(index: Int, line: AlignmentLine): CameraAlignment {
        if (index !in lines.indices) return this
        return CameraAlignment(lines.toMutableList().also { it[index] = line })
    }

    companion object {
        val Default = CameraAlignment(
            listOf(
                AlignmentLine(ratio = 0.65f, visible = true),
                AlignmentLine(ratio = 0.35f, visible = true),
            ),
        )
    }
}

/** 用 SharedPreferences 存，不引入额外依赖，也不碰全局 DataStore。 */
class AlignmentStore(context: Context) {

    private val preferences = context.applicationContext.getSharedPreferences("km3-video-alignment", Context.MODE_PRIVATE)

    private fun key(deviceId: String, cameraId: String) = "${deviceId.length}:$deviceId:$cameraId"

    fun load(deviceId: String, cameraId: String): CameraAlignment {
        val stored = preferences.getString(key(deviceId, cameraId), null)
        val raw = stored ?: if (deviceId == kDefaultDeviceId) preferences.getString(cameraId, null) else null
        if (raw == null) return CameraAlignment.Default
        val parsed = raw.split(';').mapNotNull { item ->
            val parts = item.split(',')
            if (parts.size != 2) return@mapNotNull null
            val ratio = parts[0].toFloatOrNull() ?: return@mapNotNull null
            if (!ratio.isFinite()) return@mapNotNull null
            val imageRatio = if (stored == null) 1f - ratio else ratio
            AlignmentLine(ratio = imageRatio.coerceIn(0f, 1f), visible = parts[1] == "1")
        }
        return if (parsed.size == CameraAlignment.Default.lines.size) {
            CameraAlignment(parsed)
        } else {
            CameraAlignment.Default
        }
    }

    // 保存机位辅助线。
    suspend fun save(deviceId: String, cameraId: String, alignment: CameraAlignment) {
        withContext(Dispatchers.IO) { saveNow(deviceId, cameraId, alignment) }
    }

    fun saveNow(deviceId: String, cameraId: String, alignment: CameraAlignment) {
        val encoded = alignment.lines.joinToString(";") { line ->
            "${line.ratio},${if (line.visible) "1" else "0"}"
        }
        preferences.edit().putString(key(deviceId, cameraId), encoded).commit()
    }

    // 旋转已固定 180°，显示路径不再读这两个方法；旧键与旧值原样留着，避免动到别人的数据。
    // 保留方法是为了不破坏已装遥控器上可能存在的调用方，新代码不要再接回来。
    fun rotation(deviceId: String, cameraId: String): Boolean =
        preferences.getBoolean("rotate:" + key(deviceId, cameraId), true)

    fun saveRotation(deviceId: String, cameraId: String, upsideDown: Boolean) {
        preferences.edit().putBoolean("rotate:" + key(deviceId, cameraId), upsideDown).apply()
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
