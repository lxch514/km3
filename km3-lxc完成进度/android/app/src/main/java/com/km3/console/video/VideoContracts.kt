/**
 * @file VideoContracts.kt
 * @brief 定义并解析相机目录、画质和媒体会话的网络字段。
 * @hardware H30、G30 遥控器，HTTP/1.1
 * @note 未识别的相机状态按未知处理。
 */
package com.km3.console.video

import org.json.JSONArray
import org.json.JSONObject

/** 相机可用性。取值与设备端 CameraCapability.state 一一对应。 */
enum class CameraState {
    Available,
    Offline,
    Busy,
    Fault,
    Unsupported,

    /** 设备返回了本端还不认识的状态：按不可用处理，不猜。 */
    Unknown;

    val playable: Boolean get() = this == Available

    companion object {
        fun parse(text: String): CameraState = when (text.trim().lowercase()) {
            "available" -> Available
            "offline" -> Offline
            "busy" -> Busy
            "fault" -> Fault
            "unsupported" -> Unsupported
            else -> Unknown
        }
    }
}

/** 一档可申请的画质。transport 是实际承载方式，不是承诺的协议族。 */
data class CameraProfile(
    val profileId: String,
    val width: Int,
    val height: Int,
    val fps: Int,
    val bitrateKbps: Int,
    val codec: String,
    val transport: String,
)

/** 一路相机的目录条目。cameraId 是业务身份，不是 /dev/videoN。 */
data class CameraEntry(
    val cameraId: String,
    val label: String,
    val position: String,
    val state: CameraState,
    val errorCode: String,
    val maxSessions: Int,
    val profiles: List<CameraProfile>,
)

/** 目录快照。validForMs 到期后必须重新获取，不能把旧目录当成仍然有效。 */
data class CameraCatalog(
    val deviceId: String,
    val bootId: String,
    val schemaVersion: Int,
    val generatedAt: String,
    val validForMs: Long,
    val maxTotalSessions: Int,
    val cameras: List<CameraEntry>,
)

/** 会话申请结果。streamUri 只是地址，能不能播要看是否收到首帧。 */
data class VideoSession(
    val deviceId: String,
    val cameraId: String,
    val sessionId: String,
    val state: String,
    val transport: String,
    val streamUri: String,
    val validForMs: Long,
    val expiresAt: String,
    val profile: CameraProfile?,
    val renewsWhilePlaying: Boolean = false,
)

/** 设备明确的失败：错误码与是否可重试都来自设备，不在客户端编造。 */
data class VideoFailure(
    val code: String,
    val retryable: Boolean,
    val message: String,
    val httpStatus: Int,
) {
    val display: String get() = if (message.isBlank()) code else "$code：$message"
}

/** 本端失败（连不上、响应不合法），与设备返回的错误分开，便于诊断。 */
data class VideoTransportFailure(val message: String) {
    val display: String get() = "本地传输失败：$message"
}

internal object VideoJson {

    fun parseCatalog(text: String): CameraCatalog {
        val root = JSONObject(text)
        val cameras = mutableListOf<CameraEntry>()
        val array: JSONArray = root.optJSONArray("cameras") ?: JSONArray()
        for (index in 0 until array.length()) {
            val item = array.optJSONObject(index) ?: continue
            cameras += parseCamera(item)
        }
        return CameraCatalog(
            deviceId = root.optString("device_id"),
            bootId = root.optString("boot_id"),
            schemaVersion = root.optInt("schema_version", 0),
            generatedAt = root.optString("generated_at"),
            validForMs = root.optLong("valid_for_ms", 0L),
            maxTotalSessions = root.optInt("max_total_sessions", 0),
            cameras = cameras,
        )
    }

    private fun parseCamera(item: JSONObject): CameraEntry {
        val profiles = mutableListOf<CameraProfile>()
        val array = item.optJSONArray("profiles") ?: JSONArray()
        for (index in 0 until array.length()) {
            val profile = array.optJSONObject(index) ?: continue
            profiles += CameraProfile(
                profileId = profile.optString("profile_id"),
                width = profile.optInt("width"),
                height = profile.optInt("height"),
                fps = profile.optInt("fps"),
                bitrateKbps = profile.optInt("bitrate_kbps"),
                codec = profile.optString("codec"),
                transport = profile.optString("transport"),
            )
        }
        return CameraEntry(
            cameraId = item.optString("camera_id"),
            label = item.optString("label"),
            position = item.optString("position"),
            state = CameraState.parse(item.optString("state")),
            errorCode = item.optString("error_code"),
            maxSessions = item.optInt("max_sessions", 0),
            profiles = profiles,
        )
    }

    fun parseSession(text: String): VideoSession {
        val root = JSONObject(text)
        val profileObject = root.optJSONObject("effective_profile")
        return VideoSession(
            deviceId = root.optString("device_id"),
            cameraId = root.optString("camera_id"),
            sessionId = root.optString("session_id"),
            state = root.optString("state"),
            transport = root.optString("transport"),
            streamUri = root.optString("stream_uri"),
            validForMs = root.optLong("valid_for_ms", 0L),
            expiresAt = root.optString("expires_at"),
            renewsWhilePlaying = root.optBoolean("renews_while_playing", false),
            profile = profileObject?.let {
                CameraProfile(
                    profileId = it.optString("profile_id"),
                    width = it.optInt("width"),
                    height = it.optInt("height"),
                    fps = it.optInt("fps"),
                    bitrateKbps = it.optInt("bitrate_kbps"),
                    codec = it.optString("codec"),
                    transport = it.optString("transport"),
                )
            },
        )
    }

    fun parseFailure(text: String, httpStatus: Int): VideoFailure {
        val root = runCatching { JSONObject(text) }.getOrNull()
        return VideoFailure(
            code = root?.optString("error_code").orEmpty().ifBlank { "EUNKNOWN" },
            retryable = root?.optBoolean("retryable", false) ?: false,
            message = root?.optString("message").orEmpty(),
            httpStatus = httpStatus,
        )
    }
}
