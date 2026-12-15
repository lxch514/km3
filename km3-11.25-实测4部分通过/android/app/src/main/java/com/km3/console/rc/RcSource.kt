/**
 * @file RcSource.kt
 * @brief 遥控 SDK 的初始化、通道轮询与连接状态。
 * @hardware H30、G30 遥控器，Android
 * @note SDK 调用全部兜底，异常只记状态与日志，不影响视频与界面。
 */
package com.km3.console.rc

import android.content.Context
import android.util.Log
import androidx.compose.runtime.State
import androidx.compose.runtime.mutableStateOf
import com.skydroid.rcsdk.KeyManager
import com.skydroid.rcsdk.RCSDKManager
import com.skydroid.rcsdk.SDKManagerCallBack
import com.skydroid.rcsdk.common.callback.CompletionCallbackWith
import com.skydroid.rcsdk.common.error.SkyException
import com.skydroid.rcsdk.key.RemoteControllerKey
import com.skydroid.rcsdk.utils.RCSDKUtils
import java.util.concurrent.Executors
import java.util.concurrent.ScheduledExecutorService
import java.util.concurrent.TimeUnit

/** 遥控链路状态。 */
enum class RcLinkState { DISCONNECTED, CONNECTING, READY, FAILED }

/** 遥控输入源：连上后串行轮询通道数组并交给解码器。 */
class RcSource(context: Context) {

    private val appContext = context.applicationContext
    private val linkStateState = mutableStateOf(RcLinkState.DISCONNECTED)

    /** 当前链路状态，可在组合中读取并触发重组。 */
    val linkState: State<RcLinkState> = linkStateState

    /** 当前链路状态取值，供非界面代码使用。 */
    val state: RcLinkState
        get() = linkStateState.value

    private val decoder = RcDecoder()
    private val decodeLock = Any()

    @Volatile
    private var frameSink: ((RcFrame) -> Unit)? = null

    @Volatile
    private var poller: ScheduledExecutorService? = null

    @Volatile
    private var lastChannels: List<Int>? = null

    @Volatile
    private var consecutiveFailures = 0

    // 建立连接并开始接收帧。
    fun start(onFrame: (RcFrame) -> Unit) {
        frameSink = onFrame
        if (poller != null) return
        lastChannels = null
        linkStateState.value = RcLinkState.CONNECTING
        runCatching {
            RCSDKManager.initSDK(appContext, callback)
            RCSDKManager.setMainThreadCallBack(true)
            RCSDKManager.connectToRC()
        }.onFailure {
            linkStateState.value = RcLinkState.FAILED
            Log.w(TAG, "遥控 SDK 初始化失败：${it.message}")
        }
    }

    // 停止轮询并断开遥控。
    fun stop() {
        frameSink = null
        stopPolling()
        runCatching { RCSDKManager.disconnectRC() }
            .onFailure { Log.w(TAG, "断开遥控失败：${it.message}") }
        lastChannels = null
        linkStateState.value = RcLinkState.DISCONNECTED
    }

    private val callback = object : SDKManagerCallBack {
        override fun onRcConnected() {
            linkStateState.value = RcLinkState.READY
            Log.i(TAG, "遥控已连接：${deviceName()}")
            startPolling()
        }

        override fun onRcConnectFail(e: SkyException?) {
            linkStateState.value = RcLinkState.FAILED
            Log.w(TAG, "遥控连接失败：${e?.message}")
            stopPolling()
        }

        override fun onRcDisconnect() {
            linkStateState.value = RcLinkState.DISCONNECTED
            Log.w(TAG, "遥控已断开")
            stopPolling()
        }
    }

    // 启动串行轮询：同一时刻只有一个通道读取在飞。
    private fun startPolling() {
        if (poller != null) return
        val executor = Executors.newSingleThreadScheduledExecutor { runnable ->
            Thread(runnable, "km3-rc-poll").apply { isDaemon = true }
        }
        poller = executor
        consecutiveFailures = 0
        runCatching {
            executor.schedule({ poll(executor) }, 0L, TimeUnit.MILLISECONDS)
        }.onFailure {
            Log.w(TAG, "启动通道轮询失败：${it.message}")
            stopPolling()
        }
    }

    private fun stopPolling() {
        val executor = poller ?: return
        poller = null
        consecutiveFailures = 0
        runCatching { executor.shutdownNow() }
            .onFailure { Log.w(TAG, "停止通道轮询失败：${it.message}") }
    }

    // 投递下一次轮询，轮询已停止或换人时不再续投。
    private fun scheduleNext(executor: ScheduledExecutorService) {
        if (poller !== executor) return
        runCatching {
            executor.schedule({ poll(executor) }, POLL_INTERVAL_MS, TimeUnit.MILLISECONDS)
        }.onFailure {
            Log.w(TAG, "续投通道轮询失败：${it.message}")
        }
    }

    // 取一次通道数组，回调里再续投下一次。
    private fun poll(executor: ScheduledExecutorService) {
        if (poller !== executor) return
        runCatching {
            KeyManager.get(RemoteControllerKey.KeyChannels, object : CompletionCallbackWith<IntArray> {
                override fun onSuccess(value: IntArray) {
                    if (poller !== executor) return
                    noteSuccess()
                    dispatch(value)
                    scheduleNext(executor)
                }

                override fun onFailure(e: SkyException?) {
                    if (poller !== executor) return
                    noteFailure(e?.message)
                    scheduleNext(executor)
                }
            })
        }.onFailure {
            if (poller !== executor) return
            noteFailure(it.message)
            scheduleNext(executor)
        }
    }

    // 记一次读取失败，日志只在首次与跨段计数时打。
    private fun noteFailure(message: String?) {
        consecutiveFailures += 1
        val count = consecutiveFailures
        when {
            count == 1 -> Log.w(TAG, "读取通道失败：${message ?: "Timeout"}")
            count == FIRST_REPORT -> Log.w(TAG, "遥控通道连续失败 $count 次，仍在重试")
            count > FIRST_REPORT && (count - FIRST_REPORT) % REPORT_STEP == 0 ->
                Log.w(TAG, "遥控通道连续失败 $count 次，仍在重试")
        }
    }

    // 记一次读取成功，失败后首次恢复打一条并清零。
    private fun noteSuccess() {
        val count = consecutiveFailures
        if (count == 0) return
        consecutiveFailures = 0
        Log.i(TAG, "遥控通道恢复，累计失败 $count 次")
    }

    // 解码一帧并回调；回调异常不外抛。
    private fun dispatch(channels: IntArray) {
        val sink = frameSink ?: return
        logChannels(channels)
        val frame = try {
            synchronized(decodeLock) { decoder.decode(channels) }
        } catch (e: RuntimeException) {
            Log.w(TAG, "通道解码异常：${e.message}")
            return
        }
        runCatching { sink(frame) }
            .onFailure { Log.w(TAG, "帧回调用异常：${it.message}") }
    }

    // 原始通道有变化时记一条，便于现场核对下标。
    private fun logChannels(channels: IntArray) {
        val current = channels.toList()
        if (current == lastChannels) return
        lastChannels = current
        Log.i(TAG, "原始通道 ${current.size} 路：$current")
    }

    private fun deviceName(): String =
        runCatching { RCSDKUtils.getDeviceType().toString() }.getOrDefault("未知")

    private companion object {
        private const val TAG = "Km3Rc"
        private const val POLL_INTERVAL_MS = 99L
        private const val FIRST_REPORT = 10
        private const val REPORT_STEP = 50
    }
}
