/**
 * @file VideoScreen.kt
 * @brief 显示六路视频、顶栏、四个信息浮层，管理播放会话及机位辅助线。
 * @hardware H30、G30 遥控器，Android 硬解，RTSP/RTP over TCP
 * @note 播放会话归页面持有。支持续期的设备在成功送帧时延长原会话。
 */
package com.km3.console.video

import android.content.Context
import android.os.SystemClock
import android.util.Log
import android.view.LayoutInflater
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.gestures.awaitEachGesture
import androidx.compose.foundation.gestures.awaitFirstDown
import androidx.compose.foundation.gestures.awaitTouchSlopOrCancellation
import androidx.compose.foundation.gestures.drag
import androidx.compose.foundation.interaction.MutableInteractionSource
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateMapOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Rect
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.layout.layout
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.platform.LocalLifecycleOwner
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.Constraints
import androidx.compose.ui.unit.IntSize
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.compose.ui.viewinterop.AndroidView
import androidx.lifecycle.Lifecycle
import androidx.lifecycle.LifecycleEventObserver
import androidx.media3.common.MediaItem
import androidx.media3.common.PlaybackException
import androidx.media3.common.Player
import androidx.media3.exoplayer.DefaultLoadControl
import androidx.media3.exoplayer.ExoPlayer
import androidx.media3.exoplayer.rtsp.RtspMediaSource
import androidx.media3.ui.AspectRatioFrameLayout
import androidx.media3.ui.PlayerView
import com.km3.console.R
import com.km3.console.data.BrushFeedback
import com.km3.console.data.BrushStatus
import com.km3.console.data.ConsoleSnapshot
import com.km3.console.data.HookAssist
import com.km3.console.data.HookAssistPlan
import com.km3.console.data.HookFeedback
import com.km3.console.data.HookManualDir
import com.km3.console.data.HookRules
import com.km3.console.data.HookTargets
import com.km3.console.data.HookTelemetry
import com.km3.console.data.LiftAxis
import com.km3.console.data.LiftAxisGate
import com.km3.console.data.LiftCommand
import com.km3.console.data.LiftDirection
import com.km3.console.data.LiftFeedback
import com.km3.console.data.LiftMotion
import com.km3.console.data.LiftRig
import com.km3.console.data.LiftRules
import com.km3.console.data.LiftSetting
import com.km3.console.data.LiftSettingsStore
import com.km3.console.data.LiftStopReason
import com.km3.console.data.LiftTargets
import com.km3.console.data.MachineStatus
import com.km3.console.data.TargetCapability
import com.km3.console.data.TargetControlPolicy
import com.km3.console.data.UnavailableStateSource
import com.km3.console.data.machineStatusOf
import com.km3.console.rc.RcEvent
import com.km3.console.rc.RcFrame
import com.km3.console.rc.RcLinkState
import com.km3.console.rc.RcSource
import com.km3.console.ui.overlay.ConsoleTopBar
import com.km3.console.ui.overlay.FloatingPanel
import com.km3.console.ui.overlay.HookPanel
import com.km3.console.ui.overlay.LiftPanel
import com.km3.console.ui.overlay.OverlayState
import com.km3.console.ui.overlay.PANEL_MARGIN_DP
import com.km3.console.ui.overlay.PANEL_WIDTH_HOOK
import com.km3.console.ui.overlay.PANEL_WIDTH_LIFT
import com.km3.console.ui.overlay.PANEL_WIDTH_STATUS
import com.km3.console.ui.overlay.PANEL_WIDTH_TELEMETRY
import com.km3.console.ui.overlay.PanelKind
import com.km3.console.ui.overlay.RealtimeDataPanel
import com.km3.console.ui.overlay.RealtimeStatusPanel
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.NonCancellable
import kotlinx.coroutines.channels.Channel
import kotlinx.coroutines.currentCoroutineContext
import kotlinx.coroutines.delay
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import java.util.concurrent.atomic.AtomicLong
import kotlin.math.abs
import kotlin.math.roundToInt

private val Background = Color(0xFF101214)
private val TileBackground = Color(0xFF1B1F24)
private val HintColor = Color(0xFF9AA0A6)

/** 横线、竖线均按黄、红排列。 */
private val LineColors = listOf(Color(0xFFFFC400), Color(0xFFEF5350))
private val LineLabels = listOf("横1", "横2", "竖1", "竖2")

private fun lineColor(index: Int) = LineColors[index % LineColors.size]

/** 六格之间的间距。 */
private val kTileGap = 4.dp

/** 画面填满格子：16:9 源在约 1.15 比例的格子里只裁左右各约 18%，纵向不裁，横线的纵向位置不变。 */
private val TILE_RESIZE_MODE = AspectRatioFrameLayout.RESIZE_MODE_ZOOM

private data class Connected(
    val host: String,
    val port: Int,
    val deviceId: String,
    val catalog: CameraCatalog,
)

/** 一次抬降下发请求：轴、这一拍的命令与该组当时解析到的目标能力。 */
private data class LiftRequest(
    val axis: LiftAxis,
    val commands: List<LiftCommand>,
    val targets: List<TargetCapability>,
)

/** 一次关节使能/失能请求：轴、该组的关节目标与要切到的状态。 */
private data class LiftPowerRequest(
    val axis: LiftAxis,
    val targets: List<TargetCapability>,
    val enabled: Boolean,
)

private enum class TilePhase(val text: String, val color: Color) {
    Standby("待连接", Color(0xFF9AA0A6)),
    Opening("连接中", Color(0xFFFFC400)),
    Playing("播放中", Color(0xFF66BB6A)),
    Failed("失败", Color(0xFFEF5350)),
    Unavailable("不可用", Color(0xFF9AA0A6)),
}

private const val kMaxValidForMs = 24L * 60 * 60 * 1000
private const val kVideoPollMs = 250L
private const val kFirstFrameMs = 6_000L
private const val kFrameGapMs = 3_000L

/** 遥控帧超过该间隔没来，就按松手处理并停机。 */
private const val LIFT_FRAME_TIMEOUT_MS = 800L

/** 吊点辅助等一步到位的最长时间，超时就只等不发，避免把第二条位置命令压上去。 */
private const val HOOK_ARRIVAL_TIMEOUT_MS = 3_000L

/** 吊点辅助查反馈的间隔。 */
private const val HOOK_POLL_MS = 100L

/** 吊点手动按住时两拍之间的间隔；等到位本身已经占了主要时间。 */
private const val HOOK_MANUAL_INTERVAL_MS = 150L

/** 未连上设备时的六个空位，只显示机位名与「待连接」。 */
private val PlaceholderCameras: List<CameraEntry> = (1..6).map { index ->
    CameraEntry(
        cameraId = "camera$index",
        label = "camera$index",
        position = "",
        state = CameraState.Unknown,
        errorCode = "",
        maxSessions = 0,
        profiles = emptyList(),
    )
}

/** 相机被占用时设备把错误标成可重试；按 1s、2s、之后 5s 退避，别把会话端点打满。 */
private fun retryDelayMs(attempt: Int): Long = when {
    attempt <= 1 -> 1_000L
    attempt == 2 -> 2_000L
    else -> 5_000L
}

/** 页面对外入口，T08 直接挂这个 Composable 即可。 */
@Composable
fun VideoScreen(modifier: Modifier = Modifier) {
    val context = LocalContext.current
    val settings = remember { VideoSettings(context) }
    val alignmentStore = remember { AlignmentStore(context) }
    val overlay = remember { OverlayState(LiftSettingsStore(context), settings.deviceId) }
    val snapshot by UnavailableStateSource.state.collectAsState()
    // 抬降另走统一仓库：命令发送、目标能力与实测反馈都取自同一份状态。
    val sender = remember { LiftCommandSender(context) }
    // 遥控驱动的爬绳器、推进器、毛刷另走一条发送链，和抬降共用同一个仓库与授权闸门。
    val rcSender = remember { RcControlSender(context) }
    // 吊点只走姿态辅助这一条通路：命令与反馈都取自同一个仓库，不另建发送通道。
    val hookSender = remember { HookCommandSender(context) }
    LaunchedEffect(Unit) {
        try {
            sender.initialize()
        } catch (cancelled: CancellationException) {
            throw cancelled
        } catch (error: Exception) {
            Log.w("Km3Video", "抬降仓库初始化失败：${error.message ?: error.javaClass.simpleName}")
        }
    }
    val appState by sender.state.collectAsState()
    // L2 全停之后的停止态：顶栏显示"停止"，同时弹窗提示复位。
    val stopped by rcSender.stopped.collectAsState()
    // 顶栏整机状态按设备上报的目标能力算：只要还有模块可用就是正常运行，全部不可用才是待接入。
    val machineStatus = machineStatusOf(appState.snapshot, appState.channel)
    // 停止态期间顶栏一律显示"停止"，恢复控制才回到设备上报的状态。
    val topStatus = if (stopped) MachineStatus.STOPPED else machineStatus
    // 遥控回调在页面作用域外执行，取最新状态要用它，不能直接读组合时的值。
    val latestAppState = rememberUpdatedState(appState)
    // 停止态的闸门同样要在回调里取最新值。
    val latestStopped = rememberUpdatedState(stopped)
    // L2 全停之后不允许任何自动动作：吊点辅助与手动都随停止态一起收手。
    LaunchedEffect(stopped) {
        if (stopped) {
            overlay.enableAssist(false)
            overlay.stopManual()
        }
    }
    // 抬降面板只换实测那一段，其余面板仍用原快照。
    val liftSnapshot = snapshot.copy(lift = LiftFeedback.channels(appState.snapshot, LiftRig.TARGET_IDS))
    // 毛刷状态换成继电器逐路回读：遥控档位只表示意图，回读短暂缺失时沿用上一次方向。
    val brushFeedback = remember { BrushFeedback() }
    val brushSnapshot = snapshot.copy(
        brush = BrushStatus(brushFeedback.direction(appState.snapshot?.targetStates.orEmpty())),
    )
    // 吊点浮层读数：姿态角、当前步数与两侧在线状态，没有有效数据就留空。
    val hook = HookFeedback.read(appState.snapshot)
    // 每根轴一个发送闸门，页面销毁即丢，下次进页面重新发一条绝对位置。
    val liftGates = remember { LiftAxis.values().associateWith { LiftAxisGate() } }
    val scope = rememberCoroutineScope()
    // 抬降每根轴一条队列：一根轴等回执不影响其他轴，轴内仍然先进先出，停止命令不会被后到的手势超车。
    val liftQueues = remember { LiftAxis.values().associateWith { Channel<LiftRequest>(Channel.UNLIMITED) } }
    // 使能/失能只保留最新意图：连按以最后一次为准，不需要排队等回执。
    val liftPowerQueue = remember { Channel<LiftPowerRequest>(Channel.CONFLATED) }
    // 每组的发送失败原因，留在组名后面给操作员看，下一次成功发送才清掉。
    val liftFailures = remember { mutableStateMapOf<LiftAxis, String>() }
    liftQueues.forEach { (axis, queue) ->
        LaunchedEffect(axis) {
            for (request in queue) {
                val failure = sender.send(request.axis, request.commands, request.targets)
                if (failure == null) liftFailures.remove(request.axis) else liftFailures[request.axis] = failure
            }
        }
    }
    DisposableEffect(Unit) {
        onDispose {
            liftQueues.values.forEach { it.close() }
            liftPowerQueue.close()
        }
    }
    LaunchedEffect(Unit) {
        for (request in liftPowerQueue) {
            val failure = sender.sendPower(request.axis, request.targets, request.enabled)
            if (failure == null) liftFailures.remove(request.axis) else liftFailures[request.axis] = failure
        }
    }
    // 按键回调挂在页面作用域外，取最新状态要用 rememberUpdatedState 的那个值。
    LaunchedEffect(Unit) {
        overlay.liftPowerListener = { axis, enabled ->
            val control = latestAppState.value
            val powerTargets = LiftTargets.resolvePower(axis, control.snapshot?.targets.orEmpty())
            val names = powerTargets.joinToString(",") { it.targetId }
            Log.i("Km3Video", "抬降${if (enabled) "使能" else "失能"}请求：$axis，目标 $names")
            liftPowerQueue.trySend(LiftPowerRequest(axis, powerTargets, enabled))
        }
    }
    // 爬绳器、推进器、毛刷各一对"最新意图"通道：动作与停止分开，停止独立成路、不排在动作后面。
    val climbQueue = remember { Channel<RcRequest>(Channel.CONFLATED) }
    val climbStopQueue = remember { Channel<RcRequest>(Channel.CONFLATED) }
    val thrusterQueue = remember { Channel<RcRequest>(Channel.CONFLATED) }
    val thrusterStopQueue = remember { Channel<RcRequest>(Channel.CONFLATED) }
    val brushQueue = remember { Channel<RcRequest>(Channel.CONFLATED) }
    val brushStopQueue = remember { Channel<RcRequest>(Channel.CONFLATED) }
    LaunchedEffect(Unit) {
        for (request in climbQueue) rcSender.send(request)
    }
    LaunchedEffect(Unit) {
        for (request in climbStopQueue) rcSender.send(request)
    }
    LaunchedEffect(Unit) {
        for (request in thrusterQueue) rcSender.send(request)
    }
    LaunchedEffect(Unit) {
        for (request in thrusterStopQueue) rcSender.send(request)
    }
    LaunchedEffect(Unit) {
        for (request in brushQueue) rcSender.send(request)
    }
    LaunchedEffect(Unit) {
        for (request in brushStopQueue) rcSender.send(request)
    }
    DisposableEffect(Unit) {
        onDispose {
            climbQueue.close(); climbStopQueue.close()
            thrusterQueue.close(); thrusterStopQueue.close()
            brushQueue.close(); brushStopQueue.close()
        }
    }

    // 把一拍动作按模块与种类分到各自的通道，同目标只保留最新一条。
    fun dispatchRc(plan: List<RcRequest>) {
        for (request in plan) when (request) {
            RcRequest.StopClimber -> climbStopQueue.trySend(request)
            RcRequest.StopThruster -> thrusterStopQueue.trySend(request)
            RcRequest.StopBrush -> brushStopQueue.trySend(request)
            is RcRequest.Climb -> climbQueue.trySend(request)
            is RcRequest.Thruster -> thrusterQueue.trySend(request)
            is RcRequest.Brush -> brushQueue.trySend(request)
        }
    }
    val lifecycle = LocalLifecycleOwner.current.lifecycle
    var foreground by remember(lifecycle) {
        mutableStateOf(lifecycle.currentState.isAtLeast(Lifecycle.State.STARTED))
    }

    var addressInput by remember { mutableStateOf(settings.address) }
    var connected by remember { mutableStateOf<Connected?>(null) }
    var status by remember { mutableStateOf("未连接") }
    var detail by remember { mutableStateOf("") }
    var expandedId by remember { mutableStateOf<String?>(null) }
    var videoOn by remember { mutableStateOf(true) }
    // 代次每次开关图传都自增，回来的协程据此判断是否已经过期。
    var generation by remember { mutableStateOf(0) }
    var rcFrame by remember { mutableStateOf<RcFrame?>(null) }

    val rcSource = remember { RcSource(context) }
    // 最近一帧遥控帧的到达时刻，用来判摇杆帧是否断了。
    val lastFrameMs = remember { AtomicLong(0L) }

    // 会话按 camera_id 挂在页面层：格子放大到全屏只是换一个宿主视图，
    // 不会重新申请会话，也就不会因为单相机只许一条会话而抢不到、黑屏一下。
    val sessions = remember(connected) { HashMap<String, TileSession>() }
    DisposableEffect(lifecycle, connected) {
        val observer = LifecycleEventObserver { _, _ ->
            foreground = lifecycle.currentState.isAtLeast(Lifecycle.State.STARTED)
            if (!foreground) {
                sessions.values.forEach { it.close() }
                expandedId = null
                connected = null
                // 退到后台先停掉遥控驱动的各路动作，不等下一拍超时；吊点辅助与手动同样不留在后台跑。
                overlay.enableAssist(false)
                overlay.stopManual()
                dispatchRc(rcSender.failsafe(SystemClock.elapsedRealtime()))
            }
        }
        lifecycle.addObserver(observer)
        onDispose {
            lifecycle.removeObserver(observer)
            sessions.values.forEach { it.close() }
        }
    }
    fun sessionFor(camera: CameraEntry): TileSession {
        val current = connected ?: error("未连接")
        return sessions.getOrPut(camera.cameraId) {
            TileSession(
                host = current.host,
                port = current.port,
                deviceId = current.deviceId,
                cameraId = camera.cameraId,
                alignmentStore = alignmentStore,
                scope = scope,
                generationOf = { generation },
            )
        }
    }

    DisposableEffect(Unit) {
        rcSource.start { frame ->
            val frameNowMs = SystemClock.elapsedRealtime()
            lastFrameMs.set(frameNowMs)
            rcFrame = frame
            overlay.onRemoteFrame(frame)
            // 本帧的爬绳器、推进器、毛刷动作与抬降同源，各走各的队列。
            dispatchRc(rcSender.plan(frame, frameNowMs))
            val control = latestAppState.value
            // 每帧按真实实测重算四组反馈，没有反馈时该组为 null，交给规划器按估算走。
            val feedback = LiftFeedback.channels(control.snapshot, LiftRig.TARGET_IDS).associateBy { it.axis }
            frame.liftSticks.forEach { (axis, stick) ->
                // 停止态期间四组抬降一样不动：只发停止，不接受摇杆手势。
                if (latestStopped.value) {
                    val holdTargets = LiftTargets.resolve(axis, control.snapshot?.targets.orEmpty())
                    val stop = liftGates.getValue(axis).disengage(holdTargets.map { it.targetId })
                    if (stop.isNotEmpty()) liftQueues.getValue(axis).trySend(LiftRequest(axis, stop, holdTargets))
                    return@forEach
                }
                val channel = feedback[axis]
                // 每帧把四轴摇杆状态交给规划器；「抬降距离」是本次增量，终点由它按当时行程算出。
                val motion = overlay.planLift(axis, stick, channel?.currentHeight)
                val setting = overlay.liftSetting(axis)
                val targets = LiftTargets.resolve(axis, control.snapshot?.targets.orEmpty())
                val bounds = targets.firstOrNull()?.let { LiftTargets.logicalRange(it) }
                // 闸门只把本轮终点换算成设备原始位置，换算与夹限都在它里面做。
                val commands = liftGates.getValue(axis).plan(
                    motion = motion,
                    axis = axis,
                    logicalMinMm = bounds?.start ?: 0.0,
                    logicalMaxMm = bounds?.endInclusive ?: 0.0,
                    targets = targets.map { it.targetId },
                    unit = LiftRig.unitOf(axis),
                )
                if (commands.isNotEmpty()) liftQueues.getValue(axis).trySend(LiftRequest(axis, commands, targets))
                // 不动的时候要说清原因：没有目标算未接入，其余取发送闸门与行程判定。
                val gateReason = if (targets.isEmpty()) "未接入" else sender.blockedReasonFor(targets)
                val blocked = gateReason
                    ?: if (bounds == null && setting.stepM == null) "行程未知" else null
                // 意图文案按本拍运动结果去重后写入，旧占位文案不再覆盖它。
                val intent = liftIntentText(axis, motion, setting, blocked, liftFailures[axis])
                if (overlay.liftIntentOf(axis) != intent) overlay.noteLiftIntent(axis, intent)
            }
            frame.events.forEach { event ->
                when (event) {
                    RcEvent.ToggleVideo -> videoOn = !videoOn
                    else -> Unit
                }
            }
        }
        onDispose { rcSource.stop() }
    }

    val linkState by rcSource.linkState
    // 断链、退到后台或摇杆帧停了，都不能等摇杆回正才停，这里把还在动的组停掉。
    LaunchedEffect(Unit) {
        while (true) {
            delay(LIFT_FRAME_TIMEOUT_MS / 2)
            val since = lastFrameMs.get()
            val stale = since == 0L || SystemClock.elapsedRealtime() - since > LIFT_FRAME_TIMEOUT_MS
            if (foreground && linkState == RcLinkState.READY && !stale) continue
            // 同一条超时判据也管爬绳器、推进器、毛刷：帧断了、链路掉了就不能让它们继续动。
            dispatchRc(rcSender.failsafe(SystemClock.elapsedRealtime()))
            LiftAxis.values().forEach { axis ->
                val targets = LiftTargets.resolve(axis, latestAppState.value.snapshot?.targets.orEmpty())
                val stop = liftGates.getValue(axis).disengage(targets.map { it.targetId })
                if (stop.isNotEmpty()) liftQueues.getValue(axis).trySend(LiftRequest(axis, stop, targets))
            }
        }
    }

    // 吊点姿态辅助：遥控上不设按键，只有浮层「开启辅助」这一条通路。
    // 每拍按最新反馈重算绝对步数，等这一拍到位再看下一拍；缺条件就停手并写明原因。
    // 判据用实测俯仰角（同 KM2 手动辅助），不参与「姿态归零」的显示零点——
    // 归零只让浮层三个角度读数归零，不能把它当成辅助的目标姿态，否则先归零就等于
    // 告诉系统「现在就是水平的」，实测再大的倾角也会被判进死区，吊点永远不动。
    LaunchedEffect(overlay.assistEnabled, foreground) {
        if (!overlay.assistEnabled) return@LaunchedEffect
        if (!foreground) {
            // 退到后台不留自动动作。
            overlay.enableAssist(false)
            return@LaunchedEffect
        }
        var moved = false
        var blockedRounds = 0
        var linkRounds = 0
        // 连续几拍下发后位置一动不动：说明命令到了设备但吊点没动（未使能、抱闸没松、
        // 机械到头、反馈不动）。这时绝不能继续每拍重发同一个目标假装在调。
        var stallRounds = 0

        // 等这一拍真的到位：设备同一时刻只允许一条在途位置命令，不能连发。
        // 等待期间同样盯链路，断链要立刻收手，不能等这个超时走完。
        suspend fun awaitArrival(targetSteps: Int): Boolean {
            val deadline = SystemClock.elapsedRealtime() + HOOK_ARRIVAL_TIMEOUT_MS
            while (currentCoroutineContext().isActive && SystemClock.elapsedRealtime() < deadline) {
                if (HookAssist.settled(HookFeedback.read(latestAppState.value.snapshot).positionSteps, targetSteps)) {
                    return true
                }
                val frameAge = lastFrameMs.get()
                if (linkState != RcLinkState.READY || frameAge == 0L ||
                    SystemClock.elapsedRealtime() - frameAge > LIFT_FRAME_TIMEOUT_MS) {
                    return false
                }
                delay(HOOK_POLL_MS)
            }
            return false
        }

        try {
            while (isActive) {
                // 遥控链路断了就不许再动：操作员此刻没有别的办法把它停下来。
                // 断满六拍（约三秒）直接关辅助并请求停止，不能只挂一句「辅助暂停」留个空转循环。
                val since = lastFrameMs.get()
                val stale = since == 0L || SystemClock.elapsedRealtime() - since > LIFT_FRAME_TIMEOUT_MS
                if (linkState != RcLinkState.READY || stale) {
                    if (++linkRounds >= 6) {
                        overlay.noteAssist("辅助已停：遥控链路断开")
                        overlay.enableAssist(false)
                        break
                    }
                    overlay.noteAssist("辅助暂停：遥控链路断开")
                    delay(HookAssist.DEFAULT_INTERVAL_MS)
                    continue
                }
                linkRounds = 0
                val control = latestAppState.value
                val telemetry = HookFeedback.read(control.snapshot)
                val target = HookTargets.suspension(control.snapshot?.targets.orEmpty())
                val range = target?.let { TargetControlPolicy.suspensionRange(it) }
                // 判据是实测俯仰角，不是「归零后的显示值」。
                val pitch = telemetry.attitude.pitchDeg?.takeIf { it.isFinite() }
                when (val plan = HookAssist.plan(pitch, telemetry.positionSteps, range)) {
                    is HookAssistPlan.Move -> {
                        val before = telemetry.positionSteps
                        val failure = hookSender.move(target, plan.steps)
                        if (failure != null) {
                            // 闸门没过就只等不发；连续六拍（约三秒）都发不出去才关掉辅助。
                            val rounds = ++blockedRounds
                            overlay.noteAssist(if (rounds >= 6) "辅助已停：$failure" else "辅助暂停：$failure")
                            if (rounds >= 6) {
                                overlay.enableAssist(false)
                                break
                            }
                        } else {
                            blockedRounds = 0
                            moved = true
                            val angle = (pitch ?: 0.0).let { (it * 10).roundToInt() / 10.0 }
                            val way = if (plan.awayFromWall) "离开" else "靠近"
                            if (awaitArrival(plan.steps)) {
                                stallRounds = 0
                                overlay.noteAssist("辅助：俯仰 $angle°，$way 墙面 ${plan.delta} 步")
                            } else {
                                // 下发成功但位置一点没变：三拍之后停手，别让操作员以为在调。
                                val nowSteps = HookFeedback.read(latestAppState.value.snapshot).positionSteps
                                val stalled = before != null && nowSteps != null && nowSteps == before
                                if (stalled && ++stallRounds >= 3) {
                                    overlay.noteAssist("辅助已停：吊点无位移，请检查吊点使能与机械")
                                    overlay.enableAssist(false)
                                    break
                                }
                                overlay.noteAssist(
                                    if (stalled) "辅助：吊点未动作（第 $stallRounds 拍），目标 ${plan.steps} 步"
                                    else "辅助：等待吊点到位（目标 ${plan.steps} 步）",
                                )
                            }
                        }
                    }
                    is HookAssistPlan.Hold -> {
                        blockedRounds = 0
                        overlay.noteAssist("辅助：${plan.reason}")
                    }
                    is HookAssistPlan.Blocked -> {
                        // 连续三拍缺条件就关掉辅助，原因留在浮层上。
                        val rounds = ++blockedRounds
                        overlay.noteAssist(if (rounds >= 3) "辅助已停：${plan.reason}" else "辅助暂停：${plan.reason}")
                        if (rounds >= 3) {
                            overlay.enableAssist(false)
                            break
                        }
                    }
                }
                delay(HookAssist.DEFAULT_INTERVAL_MS)
            }
        } finally {
            // 关辅助、退后台、离开页面都要把吊点停下来，不等下一拍。
            if (moved) withContext(NonCancellable) {
                hookSender.stop(HookTargets.suspension(latestAppState.value.snapshot?.targets.orEmpty()))
            }
        }
    }

    // 吊点手动「离开/靠近」：按输入的距离与速度分段下发绝对步数，等每段到位再走下一段；
    // 没填距离就一直走到按「停止」，填了距离到位自动停；断链、缺条件、到端点也立刻收手。
    LaunchedEffect(overlay.manualDir, foreground, overlay.hookDistanceMm, overlay.hookSpeedPulsesS) {
        val dir = overlay.manualDir ?: return@LaunchedEffect
        if (!foreground) {
            overlay.stopManual()
            return@LaunchedEffect
        }
        var moved = false
        var stallRounds = 0
        val speed = HookRules.effectiveSpeed(overlay.hookSpeedPulsesS)
        val chunk = HookRules.chunkCounts(speed)
        // 填了距离就换算成总脉冲，没填就是不限距离的一路点动。
        var remaining = overlay.hookDistanceMm?.let { HookRules.countsFromMm(it) }

        // 等这一拍真的到位：设备同一时刻只允许一条在途位置命令，不能连发。
        suspend fun awaitArrival(targetSteps: Int, before: Int?): Boolean {
            val deadline = SystemClock.elapsedRealtime() + HOOK_ARRIVAL_TIMEOUT_MS
            while (currentCoroutineContext().isActive && SystemClock.elapsedRealtime() < deadline) {
                val now = HookFeedback.read(latestAppState.value.snapshot).positionSteps
                if (HookAssist.settled(now, targetSteps)) return true
                if (before != null && now != null && now != before && !HookAssist.settled(now, before)) {
                    // 位置在动但还没到目标，继续等。
                }
                val frameAge = lastFrameMs.get()
                if (linkState != RcLinkState.READY || frameAge == 0L ||
                    SystemClock.elapsedRealtime() - frameAge > LIFT_FRAME_TIMEOUT_MS) {
                    return false
                }
                delay(HOOK_POLL_MS)
            }
            return false
        }

        try {
            while (isActive && overlay.manualDir == dir) {
                val since = lastFrameMs.get()
                val stale = since == 0L || SystemClock.elapsedRealtime() - since > LIFT_FRAME_TIMEOUT_MS
                if (linkState != RcLinkState.READY || stale) {
                    overlay.noteAssist("手动已停：遥控链路断开")
                    overlay.stopManual()
                    break
                }
                val control = latestAppState.value
                val telemetry = HookFeedback.read(control.snapshot)
                val target = HookTargets.suspension(control.snapshot?.targets.orEmpty())
                val range = target?.let { TargetControlPolicy.suspensionRange(it) }
                val current = telemetry.positionSteps
                if (range == null || current == null) {
                    overlay.noteAssist("手动已停：${if (range == null) "设备未发布吊点行程" else "无吊点位置反馈"}")
                    overlay.stopManual()
                    break
                }
                val sign = HookRules.AWAY_SIGN * if (dir == HookManualDir.AWAY) 1 else -1
                val wanted = remaining?.let { minOf(it, chunk) } ?: chunk
                val rawTarget = current.toLong() + sign.toLong() * wanted.toLong()
                val bounded = rawTarget.coerceIn(range.first.toLong(), range.last.toLong()).toInt()
                val delta = bounded - current
                if (delta == 0) {
                    overlay.noteAssist("手动已停：已到行程端点")
                    overlay.stopManual()
                    break
                }
                val failure = hookSender.move(target, bounded)
                if (failure != null) {
                    overlay.noteAssist("手动已停：$failure")
                    overlay.stopManual()
                    break
                }
                moved = true
                val arrived = awaitArrival(bounded, current)
                if (!arrived) {
                    val nowSteps = HookFeedback.read(latestAppState.value.snapshot).positionSteps
                    val stalled = nowSteps != null && nowSteps == current
                    if (stalled && ++stallRounds >= 3) {
                        overlay.noteAssist("手动已停：吊点无位移，请检查使能与机械")
                        overlay.stopManual()
                        break
                    }
                    overlay.noteAssist(
                        if (stalled) "手动：吊点未动作（第 $stallRounds 拍），目标 $bounded 步"
                        else "手动：等待吊点到位（目标 $bounded 步）",
                    )
                } else {
                    stallRounds = 0
                    val way = if (dir == HookManualDir.AWAY) "离开" else "靠近"
                    overlay.noteAssist("手动：${way}墙面 ${kotlin.math.abs(delta)} 步")
                }
                val total = remaining
                if (total != null) {
                    val left = total - kotlin.math.abs(delta)
                    remaining = if (left <= 0) {
                        overlay.stopManual()
                        break
                    } else {
                        left
                    }
                }
                delay(HOOK_MANUAL_INTERVAL_MS)
            }
        } finally {
            // 按停止、到位、切后台、离开页面都要把吊点停下来，不等下一拍。
            if (moved) withContext(NonCancellable) {
                hookSender.stop(HookTargets.suspension(latestAppState.value.snapshot?.targets.orEmpty()))
            }
        }
    }

    // 试连一次：读目录成功就把六路挂上。返回 false 由调用方决定是否退避重试。
    suspend fun connectOnce(address: String, device: String): Boolean {
        val target = parseAddress(address)
        if (target == null) {
            status = "地址格式不对"
            detail = "地址要写成 IP:端口"
            return false
        }
        if (device.isBlank()) {
            status = "缺少设备 ID"
            detail = ""
            return false
        }
        status = "读取目录…"
        detail = ""
        val client = VideoClient(target.first, target.second)
        val result = withContext(Dispatchers.IO) { client.fetchCatalog(device.trim()) }
        if (!foreground) return false
        return when (result) {
            is VideoResult.Ok -> {
                settings.address = address
                settings.deviceId = device
                expandedId = null
                connected = Connected(target.first, target.second, device.trim(), result.value)
                status = "已连接：${result.value.cameras.size} 路"
                detail = ""
                true
            }
            is VideoResult.Failed -> {
                connected = null
                status = "设备拒绝"
                detail = result.failure.display
                false
            }
            is VideoResult.Broken -> {
                connected = null
                status = "连不上"
                detail = result.transport.display
                false
            }
        }
    }

    // 进页面就拿本机保存的地址自动连，连不上按 1s→2s→5s 退避重试。
    var autoConnect by remember { mutableStateOf(true) }
    var connectAttempt by remember { mutableStateOf(0) }
    LaunchedEffect(autoConnect, connectAttempt, foreground) {
        if (!autoConnect || !foreground) return@LaunchedEffect
        var attempt = 0
        while (autoConnect && foreground && connected == null) {
            if (addressInput.isBlank() || settings.deviceId.isBlank()) {
                status = "未连接"
                detail = ""
                return@LaunchedEffect
            }
            if (connectOnce(addressInput, settings.deviceId)) break
            val reason = detail.substringBefore("（第").ifBlank { "连不上" }
            attempt += 1
            detail = "$reason（第 $attempt 次，${retryDelayMs(attempt) / 1000} 秒后重试）"
            delay(retryDelayMs(attempt))
        }
    }

    val current = connected

    // 图传开关：关流立刻停掉全部会话并让代次前进，开流按当前目录逐路重挂。
    LaunchedEffect(videoOn, current) {
        generation += 1
        val activeGeneration = generation
        sessions.values.forEach { it.close() }
        if (!videoOn || current == null) return@LaunchedEffect
        current.catalog.cameras.forEach { camera ->
            sessionFor(camera).start(context, camera, activeGeneration)
        }
    }

    val cameras = current?.catalog?.cameras?.take(6)?.takeIf { it.isNotEmpty() } ?: PlaceholderCameras

    Column(modifier.fillMaxSize().background(Background)) {
        ConsoleTopBar(
            status = topStatus,
            visible = overlay.visible,
            onTogglePanel = overlay::toggle,
            onToggleAll = overlay::toggleAll,
        )
        Box(Modifier.fillMaxWidth().weight(1f)) {
            val expandedCamera = cameras.firstOrNull { it.cameraId == expandedId }
            if (!videoOn) {
                // 关图传时整块画面清空，只留中间一行提示。
                Box(Modifier.fillMaxSize().background(Background), contentAlignment = Alignment.Center) {
                    Text("待连接图传画面", color = HintColor, fontSize = 16.sp)
                }
            } else if (expandedCamera != null) {
                CameraTile(
                    session = current?.let { sessionFor(expandedCamera) },
                    camera = expandedCamera,
                    expanded = true,
                    onToggleExpand = { expandedId = null },
                    modifier = Modifier.fillMaxSize(),
                )
            } else {
                CameraGrid(
                    cameras = cameras,
                    sessionOf = { camera -> current?.let { sessionFor(camera) } },
                    onExpand = { camera -> expandedId = camera.cameraId },
                )
            }

            if (current == null) {
                AddressBar(
                    address = addressInput,
                    onAddressChange = { addressInput = it },
                    status = status,
                    detail = detail,
                    onConnect = {
                        expandedId = null
                        connected = null
                        autoConnect = true
                        connectAttempt += 1
                    },
                    modifier = Modifier.align(Alignment.Center),
                )
            }

            PanelLayer(
                overlay = overlay,
                snapshot = brushSnapshot,
                liftSnapshot = liftSnapshot,
                hook = hook,
                frame = rcFrame,
            )

            // 复位弹窗盖在最上层：模块复位并再按一次 L2 之前，底下的格子与浮层都不接受触摸。
            if (stopped) ModuleResetOverlay()
        }
    }
}

/** 六格三列两行等分，间距 4dp，铺到页面底边。 */
@Composable
private fun CameraGrid(
    cameras: List<CameraEntry>,
    sessionOf: (CameraEntry) -> TileSession?,
    onExpand: (CameraEntry) -> Unit,
) {
    Column(Modifier.fillMaxSize(), verticalArrangement = Arrangement.spacedBy(kTileGap)) {
        val rows = cameras.chunked(3)
        repeat(2) { rowIndex ->
            val rowCameras = rows.getOrElse(rowIndex) { emptyList() }
            Row(
                Modifier.fillMaxWidth().weight(1f),
                horizontalArrangement = Arrangement.spacedBy(kTileGap),
            ) {
                repeat(3) { columnIndex ->
                    val camera = rowCameras.getOrNull(columnIndex)
                    Box(Modifier.weight(1f).fillMaxHeight()) {
                        if (camera == null) {
                            Box(Modifier.fillMaxSize().background(TileBackground))
                        } else {
                            CameraTile(
                                session = sessionOf(camera),
                                camera = camera,
                                expanded = false,
                                onToggleExpand = { onExpand(camera) },
                                modifier = Modifier.fillMaxSize(),
                            )
                        }
                    }
                }
            }
        }
    }
}

/** 未连接时唯一保留的一行：地址输入、连接按钮与状态文字。 */
@Composable
private fun AddressBar(
    address: String,
    onAddressChange: (String) -> Unit,
    status: String,
    detail: String,
    onConnect: () -> Unit,
    modifier: Modifier = Modifier,
) {
    Column(
        modifier
            .width(560.dp)
            .clip(RoundedCornerShape(6.dp))
            .background(Color(0xCC101214))
            .padding(8.dp),
        verticalArrangement = Arrangement.spacedBy(4.dp),
    ) {
        Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
            OutlinedTextField(
                value = address,
                onValueChange = onAddressChange,
                label = { Text("设备地址 IP:端口") },
                singleLine = true,
                modifier = Modifier.width(280.dp),
            )
            Spacer(Modifier.width(8.dp))
            Box(
                modifier = Modifier.height(48.dp)
                    .clip(RoundedCornerShape(6.dp))
                    .background(Color(0xFF4A57C8))
                    .clickable(onClick = onConnect)
                    .padding(horizontal = 16.dp),
                contentAlignment = Alignment.Center,
            ) {
                Text("连接", color = Color.White, fontSize = 13.sp)
            }
            Spacer(Modifier.width(8.dp))
            // 状态文字吃掉剩余宽度并单行省略，卡片宽度不再被长错误文字撑破。
            Text(
                status,
                color = Color(0xFFE8EAED),
                fontSize = 12.sp,
                maxLines = 1,
                overflow = TextOverflow.Ellipsis,
                modifier = Modifier.weight(1f),
            )
        }
        if (detail.isNotBlank()) {
            Text(
                detail,
                color = HintColor,
                fontSize = 10.sp,
                maxLines = 1,
                overflow = TextOverflow.Ellipsis,
                modifier = Modifier.fillMaxWidth(),
            )
        }
    }
}

/** 四个浮层的编排：可见的才放出来，位置与尺寸都记账在 OverlayState 里。 */
@Composable
private fun PanelLayer(
    overlay: OverlayState,
    snapshot: ConsoleSnapshot,
    liftSnapshot: ConsoleSnapshot,
    hook: HookTelemetry,
    frame: RcFrame?,
) {
    BoxWithConstraints(Modifier.fillMaxSize()) {
        val container = IntSize(constraints.maxWidth, constraints.maxHeight)
        val marginPx = with(LocalDensity.current) { PANEL_MARGIN_DP.dp.toPx() }
        // 抬降与吊点调整之间的间距固定 4dp，比页面边距更紧。
        val liftGapPx = with(LocalDensity.current) { 4.dp.toPx() }
        if (PanelKind.TELEMETRY in overlay.visible) {
            FloatingPanel(
                title = PanelKind.TELEMETRY.title,
                onHide = { overlay.hide(PanelKind.TELEMETRY) },
                offset = overlay.offsetFor(PanelKind.TELEMETRY, container, marginPx, liftGapPx),
                onOffsetChange = { overlay.moveTo(PanelKind.TELEMETRY, it) },
                modifier = Modifier.width(PANEL_WIDTH_TELEMETRY),
                onMeasured = { overlay.measured(PanelKind.TELEMETRY, it) },
            ) { RealtimeDataPanel(snapshot) }
        }
        if (PanelKind.STATUS in overlay.visible) {
            FloatingPanel(
                title = PanelKind.STATUS.title,
                onHide = { overlay.hide(PanelKind.STATUS) },
                offset = overlay.offsetFor(PanelKind.STATUS, container, marginPx, liftGapPx),
                onOffsetChange = { overlay.moveTo(PanelKind.STATUS, it) },
                modifier = Modifier.width(PANEL_WIDTH_STATUS),
                onMeasured = { overlay.measured(PanelKind.STATUS, it) },
            ) { RealtimeStatusPanel(snapshot, frame) }
        }
        if (PanelKind.LIFT in overlay.visible) {
            // 抬降面板的保险上限：从自己的锚点往下一直到页面底边，底部不再留边距。
            val liftMaxHeight = with(LocalDensity.current) {
                val top = overlay.offsetFor(PanelKind.LIFT, container, marginPx, liftGapPx).y
                (container.height - top).coerceAtLeast(0f).toDp()
            }
            FloatingPanel(
                title = PanelKind.LIFT.title,
                onHide = { overlay.hide(PanelKind.LIFT) },
                offset = overlay.offsetFor(PanelKind.LIFT, container, marginPx, liftGapPx),
                onOffsetChange = { overlay.moveTo(PanelKind.LIFT, it) },
                maxHeight = liftMaxHeight,
                modifier = Modifier.width(PANEL_WIDTH_LIFT),
                onMeasured = { overlay.measured(PanelKind.LIFT, it) },
            ) { LiftPanel(overlay, liftSnapshot) }
        }
        if (PanelKind.HOOK in overlay.visible) {
            FloatingPanel(
                title = PanelKind.HOOK.title,
                onHide = { overlay.hide(PanelKind.HOOK) },
                offset = overlay.offsetFor(PanelKind.HOOK, container, marginPx, liftGapPx),
                onOffsetChange = { overlay.moveTo(PanelKind.HOOK, it) },
                modifier = Modifier.width(PANEL_WIDTH_HOOK),
                onMeasured = { overlay.measured(PanelKind.HOOK, it) },
            ) { HookPanel(hook, overlay) }
        }
    }
}

// 遥控抬降意图文案，按本拍规划结果写成一句中文；发不出去时把原因跟在后面。
private fun liftIntentText(
    axis: LiftAxis,
    motion: LiftMotion,
    setting: LiftSetting,
    blocked: String?,
    failure: String?,
): String {
    val name = when (axis) {
        LiftAxis.BODY_FRONT -> "前机身"
        LiftAxis.BODY_REAR -> "后机身"
        LiftAxis.BRUSH -> "毛刷"
        LiftAxis.STRIP -> "刮条"
    }
    // 上一次真的发失败时，先把失败原因顶在前面。
    if (failure != null) return "遥控：$failure"
    val text = when {
        motion.reason == LiftStopReason.REACHED_SETPOINT -> "遥控：到点停止"
        motion.reason == LiftStopReason.NO_EFFECT -> "遥控：已到行程端点，不动"
        motion.reason == LiftStopReason.NO_SPEED -> "遥控：速度未设"
        motion.direction == LiftDirection.EXTEND ->
            "遥控：${name}伸出 ${LiftRules.displayFromRpm(axis, setting.speedRpm).roundToInt()} ${LiftRules.displaySpeedUnit(axis)}"
        motion.direction == LiftDirection.RETRACT ->
            "遥控：${name}缩回 ${LiftRules.displayFromRpm(axis, setting.speedRpm).roundToInt()} ${LiftRules.displaySpeedUnit(axis)}"
        else -> "遥控：待机"
    }
    // 待机不需要解释；其余把发不出去的原因跟在后面，别让操作员以为已经在动。
    return if (blocked == null || text == "遥控：待机") text else "$text（$blocked）"
}

/**
 * 一路摄像头的会话与播放状态。放在页面层持有，格子与全屏视图共用同一份，
 * 换宿主视图时播放器不重建、会话不重申请。
 */
private class TileSession(
    private val host: String,
    private val port: Int,
    private val deviceId: String,
    private val cameraId: String,
    private val alignmentStore: AlignmentStore,
    private val scope: CoroutineScope,
    private val generationOf: () -> Int,
) {
    var phase by mutableStateOf(TilePhase.Standby)
        private set
    var detail by mutableStateOf("")
        private set
    var player by mutableStateOf<ExoPlayer?>(null)
        private set
    var alignment by mutableStateOf(alignmentStore.load(deviceId, cameraId))
        private set
    /** 实际生效的档位：连接时的目录可能还没下发档位，等设备就绪后这里才有值。 */
    var profileState by mutableStateOf<CameraProfile?>(null)
        private set

    private var job: Job? = null
    private var saveJob: Job? = null
    private var started = false
    private var viewingSinceMs: Long? = null
    private var alignmentDirty = false

    fun setViewing(viewing: Boolean) {
        viewingSinceMs = if (viewing) SystemClock.elapsedRealtime() else null
    }

    fun setLine(index: Int, line: AlignmentLine) {
        val next = alignment.withLine(index, line)
        if (next == alignment) return
        alignment = next
        alignmentDirty = true
        saveJob?.cancel()
        saveJob = scope.launch {
            delay(250)
            saveJob = null
            flushAlignment()
        }
    }

    fun rotateClockwise() {
        alignment = alignment.copy(clockwiseTurns = (alignment.clockwiseTurns + 1) % 4)
        alignmentDirty = true
        flushAlignment()
    }

    /** 松手、切全屏、离开页面时立即提交保存。 */
    fun flushAlignment() {
        if (!alignmentDirty) return
        saveJob?.cancel()
        saveJob = null
        alignmentStore.save(deviceId, cameraId, alignment)
        alignmentDirty = false
    }

    /** 带代次启动；代次变了的旧协程会在每一轮自行退出。 */
    fun start(context: Context, camera: CameraEntry, generation: Int) {
        if (started) return
        started = true
        job = scope.launch { run(context, camera, generation) }
    }

    /** 停流并清掉冻结画面，六格回到待连接。 */
    fun close() {
        job?.cancel()
        job = null
        player?.release()
        player = null
        started = false
        viewingSinceMs = null
        phase = TilePhase.Standby
        detail = ""
        profileState = null
        flushAlignment()
    }

    private suspend fun run(context: Context, camera: CameraEntry, generation: Int) {
        val client = VideoClient(host, port)
        var profile = camera.profiles.firstOrNull()
        var attempt = 0
        while (currentCoroutineContext().isActive && generationOf() == generation) {
            if (profile == null) {
                phase = TilePhase.Opening
                detail = "等待相机就绪…"
                val catalog = withContext(Dispatchers.IO) { client.fetchCatalog(deviceId) }
                if (generationOf() != generation) return
                when (catalog) {
                    is VideoResult.Ok -> {
                        val entry = catalog.value.cameras.firstOrNull { it.cameraId == cameraId }
                        profile = entry?.profiles?.firstOrNull()
                        if (profile == null && entry != null && entry.errorCode.isNotBlank()) {
                            detail = "设备状态：${entry.errorCode}"
                        }
                    }
                    is VideoResult.Failed -> {
                        detail = catalog.failure.display
                        if (!catalog.failure.retryable && catalog.failure.httpStatus in 400..499) {
                            phase = TilePhase.Unavailable
                            return
                        }
                    }
                    is VideoResult.Broken -> detail = catalog.transport.display
                }
            }
            if (profile != null && !playSession(context, client, profile, generation)) return
            profile = null
            attempt = minOf(attempt + 1, 3)
            delay(retryDelayMs(attempt))
        }
    }

    // 持有会话直到媒体中断、租期结束、图传关闭或页面退出。
    private suspend fun playSession(
        context: Context,
        client: VideoClient,
        profile: CameraProfile,
        generation: Int,
    ): Boolean {
        phase = TilePhase.Opening
        detail = "申请会话…"
        var acquiredId: String? = null
        var playback: ExoPlayer? = null
        try {
            val opened = withContext(Dispatchers.IO) {
                client.openSession(deviceId, cameraId, profile.profileId).also {
                    if (it is VideoResult.Ok) acquiredId = it.value.sessionId
                }
            }
            // 关流后才回来的会话不再开播放器，直接释放。
            if (generationOf() != generation) return false
            val session = when (opened) {
                is VideoResult.Ok -> opened.value
                is VideoResult.Failed -> {
                    phase = if (opened.failure.retryable) TilePhase.Opening else TilePhase.Unavailable
                    detail = opened.failure.display
                    return opened.failure.retryable || opened.failure.httpStatus >= 500
                }
                is VideoResult.Broken -> {
                    phase = TilePhase.Opening
                    detail = opened.transport.display
                    return true
                }
            }
            if (session.deviceId != deviceId || session.cameraId != cameraId ||
                session.sessionId.isBlank() || !session.streamUri.startsWith("rtsp://") ||
                session.validForMs !in 1..kMaxValidForMs
            ) {
                phase = TilePhase.Failed
                detail = "设备返回的会话无效"
                return false
            }
            val deadline = SystemClock.elapsedRealtime() + session.validForMs
            profileState = session.profile ?: profile
            detail = "等待首帧…"

            val loadControl = DefaultLoadControl.Builder()
                .setBufferDurationsMs(150, 350, 70, 120)
                .setPrioritizeTimeOverSizeThresholds(true)
                .build()
            val exo = ExoPlayer.Builder(context).setLoadControl(loadControl).build()
            playback = exo
            player = exo
            val lastVideoFrameMs = AtomicLong(0)
            var mediaError: String? = null
            var renderedFirstFrame = false
            exo.setVideoFrameMetadataListener { _, _, _, _ ->
                lastVideoFrameMs.set(SystemClock.elapsedRealtime())
            }
            exo.addListener(object : Player.Listener {
                override fun onRenderedFirstFrame() {
                    if (generationOf() != generation) return
                    if (!renderedFirstFrame) Log.i("Km3Video", "机位 $cameraId 已显示首帧")
                    renderedFirstFrame = true
                    lastVideoFrameMs.set(SystemClock.elapsedRealtime())
                    phase = TilePhase.Playing
                    detail = ""
                }

                override fun onPlayerError(error: PlaybackException) {
                    mediaError = "播放中断（${error.errorCodeName}）"
                }

                override fun onPlaybackStateChanged(state: Int) {
                    if (state == Player.STATE_ENDED) mediaError = "视频流已结束"
                }
            })
            val source = RtspMediaSource.Factory()
                .setForceUseRtpTcp(true)
                .createMediaSource(MediaItem.fromUri(session.streamUri))
            exo.setMediaSource(source)
            exo.prepare()
            exo.playWhenReady = true

            val playbackStarted = SystemClock.elapsedRealtime()
            while (currentCoroutineContext().isActive && generationOf() == generation) {
                val now = SystemClock.elapsedRealtime()
                val visibleAt = viewingSinceMs
                val allowedGap = if (renderedFirstFrame) kFrameGapMs else kFirstFrameMs
                val frameReason = if (visibleAt != null &&
                    now - maxOf(visibleAt, playbackStarted, lastVideoFrameMs.get()) >= allowedGap
                ) {
                    if (renderedFirstFrame) "画面停止更新" else "首帧超时"
                } else {
                    null
                }
                val reason = mediaError ?: frameReason
                val rollingLease = session.renewsWhilePlaying && renderedFirstFrame
                if (reason != null || (!rollingLease && now >= deadline)) {
                    val reconnectReason = reason ?: "会话已到期"
                    val bufferedMs = (exo.bufferedPosition - exo.currentPosition).coerceAtLeast(0)
                    val frameGapMs = now - maxOf(playbackStarted, lastVideoFrameMs.get())
                    val leaseDetail = if (rollingLease) "播放中续期"
                                      else "租期剩余 ${(deadline - now).coerceAtLeast(0)}ms"
                    Log.w(
                        "Km3Video",
                        "机位 $cameraId 重连：$reconnectReason，媒体时间线缓冲跨度 ${bufferedMs}ms，" +
                            "帧间隔 ${frameGapMs}ms，$leaseDetail",
                    )
                    phase = TilePhase.Opening
                    detail = "$reconnectReason，正在重连…"
                    return true
                }
                delay(kVideoPollMs)
            }
            return false
        } finally {
            if (playback != null && player === playback) {
                player = null
                playback.release()
            }
            acquiredId?.takeIf { it.isNotBlank() }?.let { id ->
                withContext(NonCancellable + Dispatchers.IO) { client.releaseSession(deviceId, id) }
            }
        }
    }
}

@Composable
private fun CameraTile(
    session: TileSession?,
    camera: CameraEntry,
    expanded: Boolean,
    onToggleExpand: () -> Unit,
    modifier: Modifier = Modifier,
) {
    DisposableEffect(session) {
        session?.setViewing(true)
        onDispose {
            session?.setViewing(false)
            session?.flushAlignment()
        }
    }
    val phase = session?.phase ?: TilePhase.Standby
    val player = session?.player
    val alignment = session?.alignment ?: CameraAlignment.Default
    val rotation = if (session == null) 0 else (180 + alignment.clockwiseTurns * 90) % 360
    val sideways = rotation % 180 != 0
    // 四分之一圈时完整显示竖幅画面，避免填满横屏而裁掉大部分图像。
    val resizeMode = if (sideways) AspectRatioFrameLayout.RESIZE_MODE_FIT else TILE_RESIZE_MODE
    val detailText = session?.detail.orEmpty()
    // 连上那一刻目录可能还没下发档位，等设备就绪后用会话里实际协商到的那一档。
    val profile = session?.profileState ?: camera.profiles.firstOrNull()
    // 全屏画面占满整屏，点一下闪一层涟漪很难看，这里去掉点击反馈。
    val tapSource = remember { MutableInteractionSource() }

    Box(
        modifier
            .clip(RoundedCornerShape(if (expanded) 0.dp else 6.dp))
            .background(TileBackground)
            // 单击整格就能放大到全屏，全屏再单击退回六格；拖动辅助线时位移超过点击阈值，
            // 不会把拖动判成单击。
            .clickable(interactionSource = tapSource, indication = null, onClick = onToggleExpand),
    ) {
        AndroidView(
            factory = { viewContext ->
                (LayoutInflater.from(viewContext).inflate(R.layout.video_player_view, null) as PlayerView)
                    .also { view ->
                        view.useController = false
                        view.setShutterBackgroundColor(android.graphics.Color.BLACK)
                    }
            },
            update = { view ->
                view.player = player
                view.resizeMode = resizeMode
            },
            onRelease = { view -> view.player = null },
            modifier = Modifier.fillMaxSize().layout { measurable, constraints ->
                val width = constraints.maxWidth
                val height = constraints.maxHeight
                val playerConstraints = if (sideways) Constraints.fixed(height, width) else constraints
                val view = measurable.measure(playerConstraints)
                layout(width, height) {
                    view.placeWithLayer((width - view.width) / 2, (height - view.height) / 2) {
                        rotationZ = rotation.toFloat()
                    }
                }
            },
        )

        if (session != null) {
            AlignmentOverlay(
                alignment = alignment,
                draggable = expanded,
                profile = profile,
                sideways = sideways,
                onChange = { index, line -> session.setLine(index, line) },
                onCommit = { session.flushAlignment() },
                modifier = Modifier.fillMaxSize(),
            )
        }

        Row(
            modifier = Modifier.align(Alignment.TopStart)
                .background(Color(0xAA000000))
                .padding(horizontal = 6.dp, vertical = 2.dp),
            verticalAlignment = Alignment.CenterVertically,
        ) {
            Text(camera.label, color = Color.White, fontSize = if (expanded) 16.sp else 12.sp)
            Spacer(Modifier.width(6.dp))
            Text(phase.text, color = phase.color, fontSize = if (expanded) 14.sp else 11.sp)
        }

        // 线开关和旋转只在全屏出现。
        if (expanded && session != null) {
            Row(
                modifier = Modifier.align(Alignment.TopEnd).padding(4.dp),
                verticalAlignment = Alignment.CenterVertically,
            ) {
                alignment.lines.forEachIndexed { index, line ->
                    Box(
                        modifier = Modifier.padding(start = 4.dp)
                            .background(
                                if (line.visible) lineColor(index).copy(alpha = 0.85f) else Color(0x66000000),
                                RoundedCornerShape(3.dp),
                            )
                            .clickable {
                                session.setLine(index, line.copy(visible = !line.visible))
                                session.flushAlignment()
                            }
                            .padding(horizontal = 8.dp, vertical = 3.dp),
                    ) {
                        Text(
                            LineLabels[index],
                            color = if (line.visible) Color.Black else Color.White,
                            fontSize = 13.sp,
                        )
                    }
                }
                Text(
                    "旋转90°",
                    color = Color.White,
                    fontSize = 13.sp,
                    modifier = Modifier.padding(start = 4.dp)
                        .background(Color(0xAA000000), RoundedCornerShape(3.dp))
                        .clickable(onClick = session::rotateClockwise)
                        .padding(horizontal = 8.dp, vertical = 3.dp),
                )
            }
        }

        val stats = profile?.let { "${it.width}×${it.height} · ${it.fps}fps · ${bitrateText(it.bitrateKbps)}" }
            .orEmpty()
        if (detailText.isNotBlank()) {
            Text(
                detailText,
                color = Color(0xFFFFCDD2),
                fontSize = if (expanded) 12.sp else 10.sp,
                fontFamily = FontFamily.Monospace,
                modifier = Modifier.align(Alignment.BottomCenter)
                    .fillMaxWidth()
                    .background(Color(0xAA000000))
                    .padding(horizontal = 6.dp, vertical = 2.dp),
            )
        } else if (stats.isNotBlank()) {
            // 六格里没有按钮，只留一行传输参数：分辨率、帧率、编码码率。
            Text(
                stats,
                color = Color(0xFFB0B6BC),
                fontSize = if (expanded) 12.sp else 10.sp,
                fontFamily = FontFamily.Monospace,
                modifier = Modifier.align(Alignment.BottomStart)
                    .background(Color(0x99000000))
                    .padding(horizontal = 6.dp, vertical = 2.dp),
            )
        }
    }
}

/** 码率按 Mbps 显示，低于 1 Mbps 时用 kbps，避免出现 0.2Mbps 这种不好读的字。 */
private fun bitrateText(kbps: Int): String =
    if (kbps >= 1000) String.format(java.util.Locale.US, "%.1fMbps", kbps / 1000.0) else "${kbps}kbps"

@Composable
private fun AlignmentOverlay(
    alignment: CameraAlignment,
    draggable: Boolean,
    profile: CameraProfile?,
    sideways: Boolean,
    onChange: (Int, AlignmentLine) -> Unit,
    onCommit: () -> Unit,
    modifier: Modifier = Modifier,
) {
    BoxWithConstraints(modifier) {
        val widthPx = constraints.maxWidth.toFloat()
        val heightPx = constraints.maxHeight.toFloat()
        if (profile == null || profile.width <= 0 || profile.height <= 0 || widthPx <= 0f || heightPx <= 0f) {
            return@BoxWithConstraints
        }
        val image = if (sideways) {
            val scale = minOf(widthPx / profile.height, heightPx / profile.width)
            val halfWidth = profile.height * scale / 2
            val halfHeight = profile.width * scale / 2
            Rect(
                widthPx / 2 - halfWidth, heightPx / 2 - halfHeight,
                widthPx / 2 + halfWidth, heightPx / 2 + halfHeight,
            )
        } else {
            Rect(0f, 0f, widthPx, heightPx)
        }
        val latestAlignment by rememberUpdatedState(alignment)
        val latestChange by rememberUpdatedState(onChange)
        val latestCommit by rememberUpdatedState(onCommit)
        val gestures = if (draggable) {
            Modifier.pointerInput(image) {
                val hitSlop = 14.dp.toPx()
                awaitEachGesture {
                    val down = awaitFirstDown()
                    val lines = latestAlignment.lines
                    fun nearest(horizontal: Boolean): Int? {
                        val ratio = if (horizontal) (down.position.y - image.top) / image.height
                                    else (down.position.x - image.left) / image.width
                        val span = if (horizontal) image.height else image.width
                        val indices = if (horizontal) 0..1 else 2..3
                        return indices.filter { lines[it].visible }
                            .minByOrNull { abs(lines[it].ratio - ratio) }
                            ?.takeIf { abs(lines[it].ratio - ratio) * span <= hitSlop }
                    }
                    val touch = down.position
                    val horizontal = nearest(true).takeIf { touch.x in image.left..image.right }
                    val vertical = nearest(false).takeIf { touch.y in image.top..image.bottom }
                    if (horizontal == null && vertical == null) return@awaitEachGesture

                    // 经过交点时由拖动方向决定调哪条线，点按仍交给画面处理。
                    var selected: Int? = null
                    val slop = awaitTouchSlopOrCancellation(down.id) { change, movement ->
                        selected = if (abs(movement.y) >= abs(movement.x)) horizontal else vertical
                        if (selected != null) change.consume()
                    } ?: return@awaitEachGesture
                    val index = selected ?: return@awaitEachGesture
                    val isHorizontal = index < 2
                    val line = lines[index]
                    var ratio = line.ratio
                    fun move(delta: Offset) {
                        val ratioDelta = if (isHorizontal) delta.y / image.height else delta.x / image.width
                        ratio = (ratio + ratioDelta).coerceIn(0.02f, 0.98f)
                        latestChange(index, line.copy(ratio = ratio))
                    }
                    try {
                        move(slop.position - touch)
                        drag(slop.id) { change ->
                            move(change.position - change.previousPosition)
                            change.consume()
                        }
                    } finally {
                        latestCommit()
                    }
                }
            }
        } else Modifier

        Canvas(Modifier.fillMaxSize().then(gestures)) {
            alignment.lines.forEachIndexed { index, line ->
                if (!line.visible) return@forEachIndexed
                val start: Offset
                val end: Offset
                if (index < 2) {
                    val y = image.top + image.height * line.ratio
                    start = Offset(image.left, y)
                    end = Offset(image.right, y)
                } else {
                    val x = image.left + image.width * line.ratio
                    start = Offset(x, image.top)
                    end = Offset(x, image.bottom)
                }
                drawLine(lineColor(index), start, end, strokeWidth = 1.5.dp.toPx())
            }
        }
    }
}

private fun parseAddress(text: String): Pair<String, Int>? {
    val trimmed = text.trim().removePrefix("http://").removePrefix("tcp://").removeSuffix("/")
    val colon = trimmed.lastIndexOf(':')
    if (colon <= 0) return null
    val host = trimmed.substring(0, colon)
    val port = trimmed.substring(colon + 1).toIntOrNull() ?: return null
    if (host.isBlank() || port !in 1..65535) return null
    return host to port
}
