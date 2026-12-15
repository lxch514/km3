/**
 * @file VideoClient.kt
 * @brief 通过 TCP 查询相机目录并管理视频会话。
 * @hardware H30、G30 遥控器，受控局域网，HTTP/1.1
 * @note 在非界面线程执行，沿用应用既有网络策略。
 */
package com.km3.console.video

import android.os.SystemClock
import java.io.ByteArrayOutputStream
import java.io.IOException
import java.net.InetSocketAddress
import java.net.Socket

/** 目录/会话请求的结果。设备错误与本端传输失败分开，排查时才能分辨是谁的问题。 */
sealed class VideoResult<out T> {
    data class Ok<T>(val value: T) : VideoResult<T>()
    data class Failed(val failure: VideoFailure) : VideoResult<Nothing>()
    data class Broken(val transport: VideoTransportFailure) : VideoResult<Nothing>()
}

/**
 * 一台设备的视频接口客户端。所有调用都是阻塞的，必须放在 IO 线程。
 *
 * @param host 设备地址，由界面填写，不写死在代码里
 * @param port 会话端点端口，来自设备配置
 */
class VideoClient(
    private val host: String,
    private val port: Int,
    private val timeoutMs: Int = 5000,
) {

    fun fetchCatalog(deviceId: String): VideoResult<CameraCatalog> {
        val path = "/api/v1/devices/$deviceId/cameras"
        return when (val response = execute("GET", path, null)) {
            is VideoResult.Ok -> runCatching { VideoJson.parseCatalog(response.value.body) }
                .fold(
                    onSuccess = { VideoResult.Ok(it) },
                    onFailure = { VideoResult.Broken(VideoTransportFailure("目录解析失败：${it.message}")) },
                )
            is VideoResult.Failed -> response
            is VideoResult.Broken -> response
        }
    }

    fun openSession(deviceId: String, cameraId: String, profileId: String): VideoResult<VideoSession> {
        val path = "/api/v1/devices/$deviceId/video-sessions"
        val body = """{"camera_id":"$cameraId","profile_id":"$profileId"}"""
        return when (val response = execute("POST", path, body)) {
            is VideoResult.Ok -> runCatching { VideoJson.parseSession(response.value.body) }
                .fold(
                    onSuccess = { VideoResult.Ok(it) },
                    onFailure = { VideoResult.Broken(VideoTransportFailure("会话解析失败：${it.message}")) },
                )
            is VideoResult.Failed -> response
            is VideoResult.Broken -> response
        }
    }

    /** 释放会话。设备端是幂等的，重复释放不算错误。 */
    fun releaseSession(deviceId: String, sessionId: String): VideoResult<Unit> {
        val path = "/api/v1/devices/$deviceId/video-sessions/$sessionId"
        return when (val response = execute("DELETE", path, null)) {
            is VideoResult.Ok -> VideoResult.Ok(Unit)
            is VideoResult.Failed -> response
            is VideoResult.Broken -> response
        }
    }

    private data class RawResponse(val status: Int, val body: String)

    private fun execute(method: String, path: String, body: String?): VideoResult<RawResponse> {
        val socket = Socket()
        val deadline = SystemClock.elapsedRealtime() + timeoutMs
        return try {
            socket.connect(InetSocketAddress(host, port), timeoutMs)
            val payload = body?.toByteArray(Charsets.UTF_8)
            val head = buildString {
                append("$method $path HTTP/1.1\r\n")
                append("Host: $host:$port\r\n")
                append("Connection: close\r\n")
                append("Accept: application/json\r\n")
                if (payload != null) {
                    append("Content-Type: application/json\r\n")
                    append("Content-Length: ${payload.size}\r\n")
                }
                append("\r\n")
            }
            val output = socket.getOutputStream()
            output.write(head.toByteArray(Charsets.UTF_8))
            if (payload != null) output.write(payload)
            output.flush()

            val raw = readResponse(socket, deadline)
            val split = indexOfHeaderEnd(raw)
            if (split < 0) {
                return VideoResult.Broken(VideoTransportFailure("响应缺少头部结束符"))
            }
            val header = String(raw, 0, split, Charsets.ISO_8859_1)
            val text = String(raw, split + 4, raw.size - split - 4, Charsets.UTF_8)
            val status = header.lineSequence().firstOrNull()
                ?.split(' ')
                ?.getOrNull(1)
                ?.toIntOrNull()
                ?: return VideoResult.Broken(VideoTransportFailure("响应状态行不合法"))
            if (status in 200..299) {
                VideoResult.Ok(RawResponse(status, text))
            } else {
                VideoResult.Failed(VideoJson.parseFailure(text, status))
            }
        } catch (error: IOException) {
            VideoResult.Broken(VideoTransportFailure(error.message ?: error.javaClass.simpleName))
        } finally {
            runCatching { socket.close() }
        }
    }

    // 按总时限和总字节数读取响应。
    private fun readResponse(socket: Socket, deadline: Long): ByteArray {
        val input = socket.getInputStream()
        val output = ByteArrayOutputStream()
        val chunk = ByteArray(4096)
        while (true) {
            val remaining = deadline - SystemClock.elapsedRealtime()
            if (remaining <= 0) throw IOException("响应超时")
            socket.soTimeout = remaining.toInt()
            val count = input.read(chunk)
            if (count < 0) return output.toByteArray()
            if (count > kMaxResponseBytes - output.size()) throw IOException("响应过大")
            output.write(chunk, 0, count)
        }
    }

    private fun indexOfHeaderEnd(bytes: ByteArray): Int {
        for (index in 0..bytes.size - 4) {
            if (bytes[index] == '\r'.code.toByte() && bytes[index + 1] == '\n'.code.toByte() &&
                bytes[index + 2] == '\r'.code.toByte() && bytes[index + 3] == '\n'.code.toByte()
            ) {
                return index
            }
        }
        return -1
    }
}

private const val kMaxResponseBytes = 64 * 1024
