/**
 * @file RcControlSender.kt
 * @brief 遥控到设备的命令下发：爬绳器上升/下降、推进器油门与毛刷正反转，按设备声明的范围与通道换算。
 * @hardware H30、G30 遥控器，Android
 * @note 只在设备新鲜、目标可用时下发；遥杆帧断、断链或退后台一律先停机，一条目标失败不影响另一条。
 */
package com.km3.console.video

import android.content.Context
import android.os.SystemClock
import android.util.Log
import com.km3.console.data.AppUiState
import com.km3.console.data.BrushFeedback
import com.km3.console.data.ConsoleRepository
import com.km3.console.data.Freshness
import com.km3.console.data.TargetCapability
import com.km3.console.rc.RcChannels
import com.km3.console.rc.RcFrame
import dagger.hilt.EntryPoint
import dagger.hilt.InstallIn
import dagger.hilt.android.EntryPointAccessors
import dagger.hilt.components.SingletonComponent
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.async
import kotlinx.coroutines.awaitAll
import kotlinx.coroutines.coroutineScope
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import java.util.Locale
import kotlin.math.abs
import kotlin.math.roundToInt

/** 从 Hilt 取唯一仓库的入口，不新建 Repository。 */
@EntryPoint
@InstallIn(SingletonComponent::class)
interface RcControlEntryPoint {

    /** 应用级单例仓库。 */
    fun repository(): ConsoleRepository
}

/** 遥控要下发的一条命令。 */
sealed interface RcRequest {

    /** 爬绳器按方向走，速度已按设备声明的 speed_mps 范围换算成米每秒。 */
    data class Climb(val direction: String, val speedMps: Double) : RcRequest

    /** 推进器油门，已按设备声明的 output_percent 范围换算成百分比。 */
    data class Thruster(val percent: Double) : RcRequest

    /** 毛刷按方向转：正转吸合通道3，反转吸合通道4，设备端负责先断另一路。 */
    data class Brush(val forward: Boolean) : RcRequest

    /** 爬绳器停。 */
    data object StopClimber : RcRequest

    /** 推进器回零。 */
    data object StopThruster : RcRequest

    /** 毛刷停：十路输出全断。 */
    data object StopBrush : RcRequest
}

/**
 * 遥控命令发送器：把摇杆与旋钮的读数换成设备契约里的命令。
 *
 * @note 旋钮比例乘上设备声明的范围，不在界面里另做物理换算；判断只在本线程做，发送在队列里做。
 */
class RcControlSender(context: Context) {

    private val repository = EntryPointAccessors
        .fromApplication(context.applicationContext, RcControlEntryPoint::class.java)
        .repository()

    /** 仓库状态，发送前用它取快照、能力与新鲜度。 */
    val state: StateFlow<AppUiState> = repository.state

    // 上一次真正下发的爬绳器状态。
    private var climbDirection: String? = null
    private var climbSpeed = 0.0
    private var climbSentAtMs = 0L

    // 停爬绳器时要用最后一次方向，单独留一份不被清空。
    private var climbLastDirection = CLIMB_UP

    // 最后一条速度命令成功下发的时刻，用来判断还有没有在途的速度命令会把停止盖掉。
    private var climbLastOnAtMs = 0L

    // 停止压停窗口：停止发出到确认成功之间不接受起步，并按周期补发，直到停被确认。
    private var climbStopUntilMs = 0L
    private var climbStopSentAtMs = 0L
    private var climbStopAcked = false
    private var climbStopSlowWarned = false

    // 两根自锁档的去抖采样：按压途中的中间值与单帧回落都不当作松手。
    private val climbUpSwitch = LockingSwitch()
    private val climbDownSwitch = LockingSwitch()

    // 上一次下发的油门整数百分比，初值 -1 表示还没发过。
    private var throttlePercent = -1
    private var throttleSentAtMs = 0L

    // 上一次真正下发的毛刷方向，null 表示当前意图是停。
    private var brushForward: Boolean? = null
    private var brushSentAtMs = 0L

    // 毛刷档位去抖：原始通道缺失或落在过渡带时先保持原意图，同一档连续若干帧才采纳。
    // 单帧丢数/过冲若被当成“回中”，就会出现吸合—断开—再吸合。
    private var brushLevel: BrushLevel? = null
    private var brushPendingLevel: BrushLevel? = null
    private var brushPendingSamples = 0

    // 连续认不出档位的帧数；超过宽限就按回中处理，绝不因为读不清让毛刷一直转。
    private var brushUnknownSamples = 0

    // 上电、重连、退后台之后先见到一次中位才允许吸合，避免开关本来就停在高档时凭空启动毛刷。
    private var brushArmed = false

    // 回中位后的快补窗口：停止只发一次会被“回中之前最后一条 ON”盖掉——ON 与停走两条独立队列，
    // 到达设备的先后不保证；窗口内按 BRUSH_STOP_REPEAT_MS 快补，窗口过后降为 BRUSH_STOP_RETRY_MS。
    private var brushStopUntilMs = 0L
    private var brushStopSentAtMs = 0L

    // 还有没有未确认的停止意图。置位后一直补发，直到回读证明十路全断。
    private var brushStopWanted = false

    // 停是否已被回读确认（十路全断）。命令发出去只代表受理，超时、离线、执行失败都不算停住。
    private var brushStopAcked = false
    private var brushLastOnAtMs = 0L

    // 毛刷十路回读的解析：停止判据只认它给出的新鲜位图，不看命令回执。
    private val brushFeedback = BrushFeedback()

    // 上一条记进日志的动作文案，避免保活重发把日志刷满。
    private var lastLogged = ""

    // 现场状态行的上次记录时刻与内容。
    private var statusLoggedAtMs = 0L
    private var lastStatus = ""

    // 停止键与复位的两态闸门。
    private val latch = ModuleStopLatch()

    private val mutableStopped = MutableStateFlow(false)

    /** 按 L2 全停之后的停止态：模块全部停住，界面显示"停止"与复位弹窗，复位后再按一次 L2 才恢复。 */
    val stopped: StateFlow<Boolean> = mutableStopped.asStateFlow()

    /** 按一帧遥控读数算出要下发的命令；没有要发的就是空表。 */
    @Synchronized
    fun plan(frame: RcFrame, nowMs: Long): List<RcRequest> {
        val current = state.value
        noteStatus(frame, current, nowMs)
        // 每帧先按新鲜回读结算一次“停是否真的成立”，后面的补发判定都靠这个结论。
        noteBrushReadback(current, nowMs)
        // 每帧先读一次毛刷档位与两个自锁档：复位判定与动作规划用同一帧结论。
        val brushLevel = stableBrushLevel(frame)
        val climbUp = climbUpSwitch.update(frame.raw.getOrNull(RcChannels.index(RcChannels.CH_CLIMBER_UP)))
        val climbDown = climbDownSwitch.update(frame.raw.getOrNull(RcChannels.index(RcChannels.CH_CLIMBER_DOWN)))
        if (!controllable(current)) return emptyList()
        // 三处按键的本帧读数：再按一次 L2 时用它判断模块是否已经复位。
        val conditions = ModuleResetConditions(
            throttle = frame.throttle,
            climbUp = climbUp,
            climbDown = climbDown,
            brushNeutral = brushLevel == BrushLevel.NEUTRAL,
        )
        val stopPressed = pressed(frame, RcChannels.CH_STOP)
        // 闸门：按一次全停并弹窗，复位之后再按一次才恢复；没复位就一直拦着。
        when (latch.update(stopPressed, conditions)) {
            StopLatchAction.ENTERED -> {
                // 每次进入停止态都重新发一次停止：本地方向变量可能早就被清空，
                // 拿它当“已经停了”会漏掉物理上仍然吸合的那一路。
                beginBrushStop(nowMs)
                Log.i(TAG, "L2 全停，进入停止态，复位后再按一下 L2 恢复")
            }
            StopLatchAction.REFUSED -> Log.i(TAG, "L2 恢复被拦下，等人工复位：" + conditions.describe())
            StopLatchAction.RESUMED -> Log.i(TAG, "三处已复位，恢复控制")
            StopLatchAction.NONE -> Unit
        }
        mutableStopped.value = latch.stopped
        // 停止态期间只发停止：档位、旋钮、摇杆一律不采纳。
        if (latch.stopped) return holdingStops(nowMs)
        val requests = mutableListOf<RcRequest>()
        requests += planClimb(current, climbUp, climbDown, frame, nowMs)
        requests += planThruster(frame, current, nowMs)
        requests += planBrush(current, brushLevel, nowMs)
        return requests
    }

    // 每两秒记一行现场状态：不动的时候靠它区分是旋钮没读到、闸门没过、还是目标不可用。
    private fun noteStatus(frame: RcFrame, current: AppUiState, nowMs: Long) {
        if (nowMs - statusLoggedAtMs < STATUS_LOG_INTERVAL_MS) return
        statusLoggedAtMs = nowMs
        val text = "状态 设备=${current.selectedDeviceId ?: "无"} 新鲜度=${current.freshness}" +
            " 爬绳目标=${climbTargets(current).size} 推进目标=${thrusterTargets(current).size}" +
            " 毛刷目标=${brushTargets(current).size}" +
            " 油门=${frame.throttle ?: -1} 转速=${frame.climberRpm ?: -1}" +
            " 上升=${pressed(frame, RcChannels.CH_CLIMBER_UP)} 下降=${pressed(frame, RcChannels.CH_CLIMBER_DOWN)}" +
            " 毛刷=${frame.raw.getOrNull(RcChannels.index(RcChannels.CH_BRUSH)) ?: -1}" +
            " 停止键=${pressed(frame, RcChannels.CH_STOP)}"
        if (text != lastStatus) {
            lastStatus = text
            Log.i(TAG, text)
        }
    }

    /** 遥杆帧断了、断链或退到后台时，把还在动的一路路停掉；只发一次。 */
    @Synchronized
    fun failsafe(nowMs: Long): List<RcRequest> = stopAll(nowMs)

    // 把各路一起退回停止，只有真的在动才发，重复调用不会连发。
    private fun stopAll(nowMs: Long): List<RcRequest> {
        // 停止意图落下后必须重新经过一次中位才能再吸合，断线重连也不会顺着旧高档继续转。
        brushArmed = false
        val requests = mutableListOf<RcRequest>()
        if (climbDirection != null) {
            climbDirection = null
            climbSpeed = 0.0
            climbSentAtMs = nowMs
            beginClimbStop(nowMs)
            requests += RcRequest.StopClimber
        }
        if (throttlePercent > 0) {
            throttlePercent = 0
            throttleSentAtMs = nowMs
            requests += RcRequest.StopThruster
        }
        if (brushForward != null) {
            brushSentAtMs = nowMs
            beginBrushStop(nowMs)
            brushStopSentAtMs = nowMs
            requests += RcRequest.StopBrush
        }
        return requests
    }

    // 停止与复位等待期间只发停止：先补齐全停，再按压停窗口补发爬绳器与毛刷的停。
    private fun holdingStops(nowMs: Long): List<RcRequest> {
        val requests = stopAll(nowMs).toMutableList()
        if (climbDirection == null && !climbStopSettled(nowMs)) requests += repeatClimbStop(nowMs)
        if (needBrushStopRepeat(nowMs)) {
            brushStopSentAtMs = nowMs
            requests += RcRequest.StopBrush
        }
        return requests
    }

    // 毛刷停还要不要补发：只要还有未确认的停止意图、回读也还没证明十路全断，就继续发。
    // 发送超时、离线、执行失败都不算停住，也不因窗口到期而放弃；只把节奏从快补降到慢补。
    private fun needBrushStopRepeat(nowMs: Long): Boolean {
        if (!brushStopWanted || brushStopAcked) return false
        val interval = if (nowMs < brushStopUntilMs) BRUSH_STOP_REPEAT_MS else BRUSH_STOP_RETRY_MS
        return nowMs - brushStopSentAtMs >= interval
    }

    // 记下一次停止意图：清掉方向意图并进入快补窗口，回读确认之后才算停住。
    private fun beginBrushStop(nowMs: Long) {
        brushForward = null
        brushStopWanted = true
        brushStopUntilMs = nowMs + BRUSH_STOP_HOLD_MS
        brushStopSentAtMs = 0L
        brushStopAcked = false
    }

    // 按新鲜回读结算停止：只有十路全断才算停住，命令受理与否都不参与判定。
    // 还可能有一条 ON 在途时先不认，避免“读到全断—在途 ON 才落地—再也没人补发”。
    @Synchronized
    private fun noteBrushReadback(current: AppUiState, nowMs: Long) {
        if (!brushStopWanted || brushStopAcked) return
        if (current.freshness != Freshness.FRESH) return
        if (nowMs - brushLastOnAtMs < RC_COMMAND_TIMEOUT_MS) return
        if (brushFeedback.allOff(current.snapshot?.targetStates.orEmpty()) == true) brushStopAcked = true
    }

    /** 一个模块的各个目标并行下发，目标之间互不等待；返回第一条失败原因，全部成功返回 null。 */
    suspend fun send(request: RcRequest): String? {
        val current = state.value
        // 遥控命令按 1 秒保活，等回执不能按界面的 15 秒算，否则一条没回就把后面的意图全压住。
        val timeoutMs = current.settings.commandTimeoutMs.coerceAtMost(RC_COMMAND_TIMEOUT_MS)
        val targets = when (request) {
            is RcRequest.Climb -> climbTargets(current)
            is RcRequest.Thruster -> thrusterTargets(current)
            is RcRequest.Brush -> brushTargets(current)
            RcRequest.StopClimber -> climbTargets(current)
            RcRequest.StopThruster -> thrusterTargets(current)
            RcRequest.StopBrush -> brushTargets(current)
        }
        if (targets.isEmpty()) return null
        // 并行而不是排队：左推进器等回执慢，右推进器与爬绳器照样能立刻收到新值。
        val failures = coroutineScope {
            targets.map { target -> async { sendOne(target, request, timeoutMs) } }.awaitAll()
        }.filterNotNull()
        val failure = failures.firstOrNull()
        if (failure != null) Log.w(TAG, "遥控命令失败：$failure（${failures.size}/${targets.size} 个目标）")
        else noteSent(request)
        noteBrushSend(request, failure == null)
        noteClimbSend(request, failure == null)
        return failure
    }

    // 发给单个目标；异常自己吞掉并返回原因，不影响同组其他目标。
    private suspend fun sendOne(target: TargetCapability, request: RcRequest, timeoutMs: Long): String? =
        when (request) {
            is RcRequest.Climb -> runCommand(
                target.targetId,
                "climb.set_velocity",
                mapOf(
                    "speed_mps" to number(request.speedMps),
                    "direction" to request.direction,
                ),
                timeoutMs,
            )

            is RcRequest.Thruster -> runCommand(
                target.targetId,
                "thruster.set_output",
                mapOf("output_percent" to number(request.percent)),
                timeoutMs,
            )

            // 只发一次方向组命令：3 联动 3＋5，4 联动 4＋6，设备端负责先断后合。
            is RcRequest.Brush -> {
                val channel = if (request.forward) RcChannels.BRUSH_FORWARD_CHANNEL
                else RcChannels.BRUSH_REVERSE_CHANNEL
                runCommand(
                    target.targetId,
                    "relay.set_channel",
                    mapOf("channel" to channel.toString(), "enabled" to "true"),
                    timeoutMs,
                )
            }

            // 声明了停止能力就用 motion.stop，否则用零速走原命令，两种设备都停得住。
            RcRequest.StopClimber -> if ("motion.stop" in target.commands) {
                runCommand(target.targetId, "motion.stop", emptyMap(), timeoutMs)
            } else {
                runCommand(
                    target.targetId,
                    "climb.set_velocity",
                    mapOf(
                        "speed_mps" to number(0.0),
                        "direction" to climbLastDirection,
                    ),
                    timeoutMs,
                )
            }

            RcRequest.StopThruster -> runCommand(
                target.targetId,
                "thruster.set_output",
                mapOf("output_percent" to number(0.0)),
                timeoutMs,
            )

            RcRequest.StopBrush -> stopBrushOf(target, timeoutMs)
        }

    // 毛刷停：优先走实例停止入口，否则依次断开正反转两组，任何一组失败都要报出来。
    private suspend fun stopBrushOf(target: TargetCapability, timeoutMs: Long): String? {
        if ("motion.stop" in target.commands) {
            return runCommand(target.targetId, "motion.stop", emptyMap(), timeoutMs)
        }
        var failure: String? = null
        for (channel in listOf(RcChannels.BRUSH_FORWARD_CHANNEL, RcChannels.BRUSH_REVERSE_CHANNEL)) {
            val result = runCommand(
                target.targetId,
                "relay.set_channel",
                mapOf("channel" to channel.toString(), "enabled" to "false"),
                timeoutMs,
            )
            if (failure == null) failure = result
        }
        return failure
    }

    // 发一条命令；异常自己吞掉并返回原因，调用方拼装各自的参数。
    private suspend fun runCommand(
        targetId: String,
        type: String,
        params: Map<String, String>,
        timeoutMs: Long,
    ): String? = try {
        repository.sendCommand(
            type = type,
            params = mapOf("target_id" to targetId) + params,
            timeoutMs = timeoutMs,
        )
        null
    } catch (cancelled: CancellationException) {
        throw cancelled
    } catch (error: Exception) {
        error.message ?: error.javaClass.simpleName
    }

    // 只有动作真的变了才记一条，保活重发不刷日志，现场回看时一行一个动作。
    private fun noteSent(request: RcRequest) {
        val text = when (request) {
            is RcRequest.Climb -> "爬绳器 ${request.direction} ${number(request.speedMps)} m/s"
            is RcRequest.Thruster -> "推进器 ${number(request.percent)}%"
            is RcRequest.Brush -> if (request.forward) "毛刷正转" else "毛刷反转"
            RcRequest.StopClimber -> "爬绳器停"
            RcRequest.StopThruster -> "推进器回零"
            RcRequest.StopBrush -> "毛刷停"
        }
        if (text == lastLogged) return
        lastLogged = text
        Log.i(TAG, text)
    }

    // 设备新鲜、已选设备才允许下发。
    private fun controllable(current: AppUiState): Boolean =
        current.selectedDeviceId != null && current.freshness == Freshness.FRESH

    // 爬绳器：R1/R2 是自锁档，按下即起步、同向再按一次回中即停；运行中只改速度，换向必须先停。
    private fun planClimb(
        current: AppUiState,
        up: Boolean,
        down: Boolean,
        frame: RcFrame,
        nowMs: Long,
    ): List<RcRequest> {
        val targets = climbTargets(current)
        if (targets.isEmpty()) return emptyList()

        // 停止还没被确认：窗口内只补发停止，不起步也不调速，免得在途的速度命令把停盖掉。
        if (climbDirection == null && !climbStopSettled(nowMs)) return repeatClimbStop(nowMs)

        // 未运行：只有单键吸合才算起步，两键同按不动作。
        if (climbDirection == null) {
            val start = when {
                up && !down -> CLIMB_UP
                down && !up -> CLIMB_DOWN
                else -> return emptyList()
            }
            val speed = climbSpeedFor(targets.first(), frame.climberRpm)
            if (speed <= 0.0) return emptyList()
            climbDirection = start
            climbLastDirection = start
            climbSpeed = speed
            climbSentAtMs = nowMs
            return listOf(RcRequest.Climb(start, speed))
        }

        // 已运行：只有本方向档回中才是停；另一方向档一律不理，必须先停再起步。
        val direction = climbDirection ?: return emptyList()
        val held = if (direction == CLIMB_UP) up else down
        if (!held) {
            climbDirection = null
            climbSpeed = 0.0
            climbSentAtMs = nowMs
            beginClimbStop(nowMs)
            return listOf(RcRequest.StopClimber)
        }

        // 运行中调速：直接按新转速继续走，不重走停车流程；设备侧同向只改写目标。
        val speed = climbSpeedFor(targets.first(), frame.climberRpm)
        if (speed <= 0.0) return emptyList()
        val changed = abs(speed - climbSpeed) >= climbStepOf(targets.first())
        val refresh = nowMs - climbSentAtMs >= CLIMB_REFRESH_MS
        if (!changed && !refresh) return emptyList()
        climbSpeed = speed
        climbSentAtMs = nowMs
        return listOf(RcRequest.Climb(direction, speed))
    }

    // 记下停止起点，进入压停窗口。
    private fun beginClimbStop(nowMs: Long) {
        climbStopUntilMs = nowMs + CLIMB_STOP_HOLD_MS
        climbStopSentAtMs = nowMs
        climbStopAcked = false
        climbStopSlowWarned = false
    }

    // 停止是否落定：发送成功且不可能还有在途的速度命令。窗口到期不等于停住，不在这里放行。
    private fun climbStopSettled(nowMs: Long): Boolean {
        if (climbStopUntilMs == 0L) return true
        return climbStopAcked && nowMs - climbLastOnAtMs >= RC_COMMAND_TIMEOUT_MS
    }

    // 补发停止：快补窗口过后仍未确认就降为慢补，确认之前不放弃、也不放行起步。
    private fun repeatClimbStop(nowMs: Long): List<RcRequest> {
        if (nowMs >= climbStopUntilMs && !climbStopSlowWarned) {
            climbStopSlowWarned = true
            Log.w(TAG, "爬绳器停止超过 ${CLIMB_STOP_HOLD_MS}ms 未确认：继续拦截起步并降频补停")
        }
        val interval = if (nowMs < climbStopUntilMs) CLIMB_STOP_REPEAT_MS else CLIMB_STOP_RETRY_MS
        if (nowMs - climbStopSentAtMs < interval) return emptyList()
        climbStopSentAtMs = nowMs
        climbStopAcked = false
        return listOf(RcRequest.StopClimber)
    }

    // 推进器：旋钮比例换算成油门百分比，整数变了就重发，没变也按周期保活。
    private fun planThruster(frame: RcFrame, current: AppUiState, nowMs: Long): List<RcRequest> {
        val targets = thrusterTargets(current)
        if (targets.isEmpty()) return emptyList()
        val throttle = frame.throttle ?: return emptyList()
        val range = targets.first().ranges.firstOrNull { it.parameter == "output_percent" }
        val minPercent = range?.minValue?.takeIf { it.isFinite() } ?: 0.0
        val maxPercent = range?.maxValue?.takeIf { it.isFinite() } ?: RcChannels.THROTTLE_MAX.toDouble()
        val ratio = knobRatio(throttle, 0, RcChannels.THROTTLE_MAX)
        val percent = minPercent + (maxPercent - minPercent) * ratio
        val rounded = percent.roundToInt()
        // 值没变也要按保活周期重发：设备侧按链路租约判超时，停发就等于让设备自己停机。
        if (rounded == throttlePercent && nowMs - throttleSentAtMs < THROTTLE_REFRESH_MS) return emptyList()
        if (nowMs - throttleSentAtMs < THROTTLE_MIN_GAP_MS) return emptyList()
        throttlePercent = rounded
        throttleSentAtMs = nowMs
        return listOf(RcRequest.Thruster(percent))
    }

    // 毛刷：CH6 三档，上正转、中停、下反转；档位先过去抖再采纳，读不到或落在过渡带时沿用原判定。
    private fun planBrush(current: AppUiState, level: BrushLevel?, nowMs: Long): List<RcRequest> {
        val targets = brushTargets(current)
        if (targets.isEmpty()) return emptyList()
        // 档位还没有稳定结论时什么都不发：既不当回中，也不按旧档继续吸合。
        if (level == null) return emptyList()
        // 回到中位才算一次合法起步条件，这期间还必须把在转的方向停掉。
        if (level == BrushLevel.NEUTRAL) {
            brushArmed = true
            if (brushForward != null) {
                brushSentAtMs = nowMs
                beginBrushStop(nowMs)
                brushStopSentAtMs = nowMs
                return listOf(RcRequest.StopBrush)
            }
            // 回读没证明十路全断就继续补发；确认之后才彻底安静。
            if (needBrushStopRepeat(nowMs)) {
                brushStopSentAtMs = nowMs
                return listOf(RcRequest.StopBrush)
            }
            return emptyList()
        }
        val forward = level == BrushLevel.FORWARD
        // 没经过中位不吸合：遥控器一开机就停在高档、或断线刚恢复时都不直接启动毛刷。
        if (!brushArmed) return emptyList()
        val changed = forward != brushForward
        val refresh = nowMs - brushSentAtMs >= BRUSH_REFRESH_MS
        if (!changed && !refresh) return emptyList()
        brushForward = forward
        brushSentAtMs = nowMs
        // 新的吸合意图作废上一次的停止：否则补发会追着这条 ON 一直发下去。
        brushStopWanted = false
        brushStopUntilMs = 0L
        brushStopSentAtMs = 0L
        brushStopAcked = false
        return listOf(RcRequest.Brush(forward))
    }

    // 记下毛刷命令的发送结果：只记吸合时刻，用来挡住“读到全断之后才落地的在途 ON”。
    // 停止成败不看发送返回——受理、回执、超时、离线都不等于回读证明，交由 noteBrushReadback 判定。
    @Synchronized
    private fun noteBrushSend(request: RcRequest, ok: Boolean) {
        when (request) {
            is RcRequest.Brush -> brushLastOnAtMs = SystemClock.elapsedRealtime()
            RcRequest.StopBrush -> if (!ok) Log.w(TAG, "毛刷停止下发未成功，继续补发直到回读确认")
            else -> Unit
        }
    }

    // 记下爬绳器命令的发送结果：补发与"还有没有在途速度命令"都靠这两个事实判断。
    @Synchronized
    private fun noteClimbSend(request: RcRequest, ok: Boolean) {
        when (request) {
            is RcRequest.Climb -> climbLastOnAtMs = SystemClock.elapsedRealtime()
            RcRequest.StopClimber -> climbStopAcked = ok
            else -> Unit
        }
    }

    // 档位去抖：同一档连续若干帧才采纳。读不到值或落在过渡带时先沿用上一次的判定，
    // 单帧丢数若被当成回中，就会出现“吸合通道4—马上断开—又重新吸合”的反复动作。
    private fun stableBrushLevel(frame: RcFrame): BrushLevel? {
        val raw = frame.raw.getOrNull(RcChannels.index(RcChannels.CH_BRUSH))
        val observed = when {
            // 低于有效下限说明这一路没读到，按“不知道”处理，不能当低档（反转）。
            raw == null || raw < RcChannels.BRUSH_RAW_MIN -> null
            raw >= RcChannels.HIGH_LEVEL -> BrushLevel.FORWARD
            raw <= RcChannels.LOW_LEVEL -> BrushLevel.REVERSE
            raw in RcChannels.MID_LOW..RcChannels.MID_HIGH -> BrushLevel.NEUTRAL
            else -> null
        }
        if (observed == null) {
            // 认不出来只宽限几帧：一直认不出就不能继续按“在转”走，那是会转毛刷的方向。
            if (++brushUnknownSamples <= BRUSH_UNKNOWN_HOLD_SAMPLES) return brushLevel
            brushLevel = BrushLevel.NEUTRAL
            brushPendingLevel = null
            brushPendingSamples = 0
            return BrushLevel.NEUTRAL
        }
        brushUnknownSamples = 0
        if (observed == brushLevel) {
            brushPendingLevel = null
            brushPendingSamples = 0
            return brushLevel
        }
        if (observed == brushPendingLevel) {
            ++brushPendingSamples
        } else {
            brushPendingLevel = observed
            brushPendingSamples = 1
        }
        if (brushPendingSamples < BRUSH_STABLE_SAMPLES) return brushLevel
        brushLevel = observed
        brushPendingLevel = null
        brushPendingSamples = 0
        return observed
    }

    // 爬绳速度：旋钮读数就是目标转速，满 3000 rpm 对应设备声明的最大爬速，不自己换算卷筒周长。
    private fun climbSpeedFor(target: TargetCapability, rpm: Int?): Double {
        val range = target.ranges.firstOrNull { it.parameter == "speed_mps" } ?: return 0.0
        if (!range.minValue.isFinite() || !range.maxValue.isFinite()) return 0.0
        // 旋钮最低位是 500 rpm，按下方向开关就该按这个转速走，不能算成全速的 0 而当作不动。
        val ratio = (rpm ?: 0).toDouble() / RcChannels.CLIMBER_RPM_MAX
        return (range.maxValue * ratio.coerceIn(0.0, 1.0)).coerceIn(range.minValue, range.maxValue)
    }

    // 速度重发门限：满量程的百分之一，够灵敏又不会每帧都发。
    private fun climbStepOf(target: TargetCapability): Double {
        val range = target.ranges.firstOrNull { it.parameter == "speed_mps" } ?: return 0.0
        val span = (range.maxValue - range.minValue).takeIf { it.isFinite() && it > 0.0 } ?: return 0.0
        return span / 100.0
    }

    // 声明了爬绳速度命令且可用的目标；设备整体没声明这条能力就整路不发。
    private fun climbTargets(current: AppUiState): List<TargetCapability> =
        if ("climb.set_velocity" !in current.capabilities) emptyList()
        else current.snapshot?.targets.orEmpty().filter { it.available && "climb.set_velocity" in it.commands }

    // 声明了油门命令且可用的目标，左右两个各发一条。
    private fun thrusterTargets(current: AppUiState): List<TargetCapability> =
        if ("thruster.set_output" !in current.capabilities) emptyList()
        else current.snapshot?.targets.orEmpty().filter { it.available && "thruster.set_output" in it.commands }

    // 正反转组的两个命令入口都须由设备声明，配对通道只由设备端联动。
    private fun brushTargets(current: AppUiState): List<TargetCapability> =
        if ("relay.set_channel" !in current.capabilities) emptyList()
        else current.snapshot?.targets.orEmpty().filter {
            it.available && "relay.set_channel" in it.commands &&
                RcChannels.BRUSH_FORWARD_CHANNEL in it.channels &&
                RcChannels.BRUSH_REVERSE_CHANNEL in it.channels
        }

    private companion object {
        private const val TAG = "Km3RcCmd"
        private const val CLIMB_UP = "up"
        private const val CLIMB_DOWN = "down"

        /** 爬绳器保活重发周期，毫秒。 */
        private const val CLIMB_REFRESH_MS = 1000L

        /** 爬绳器停止后继续压停的窗口，毫秒；要盖住一条速度命令的最长在途时间。 */
        private const val CLIMB_STOP_HOLD_MS = 1600L

        /** 压停窗口内补发停止的间隔，毫秒。 */
        private const val CLIMB_STOP_REPEAT_MS = 400L

        /** 快补窗口过后仍未确认时的慢补间隔，毫秒；确认前不放弃。 */
        private const val CLIMB_STOP_RETRY_MS = 1000L

        /** 油门保活重发周期，毫秒；要明显短于设备侧的直连链路租约。 */
        private const val THROTTLE_REFRESH_MS = 1000L

        /** 油门两次下发的最小间隔，毫秒。 */
        private const val THROTTLE_MIN_GAP_MS = 120L

        /** 毛刷保活重发周期，毫秒；要明显短于设备侧 3 秒的继电器命令租约。 */
        private const val BRUSH_REFRESH_MS = 1000L

        /** 同一档位连续采到这么多帧才采纳，单帧抖动不改判。 */
        private const val BRUSH_STABLE_SAMPLES = 2

        /** 认不出档位时最多沿用原判定这么多帧（约 0.5 秒），超过按回中处理。 */
        private const val BRUSH_UNKNOWN_HOLD_SAMPLES = 5

        /** 回中位后继续压停的窗口，毫秒；要盖住“回中前最后一条 ON 迟到”的最坏情况。 */
        private const val BRUSH_STOP_HOLD_MS = 2000L

        /** 压停窗口内补发停的间隔，毫秒。 */
        private const val BRUSH_STOP_REPEAT_MS = 500L

        /** 快补窗口过后仍未回读确认时，继续补发的间隔，毫秒；确认前不放弃。 */
        private const val BRUSH_STOP_RETRY_MS = 1000L

        /** 遥控命令等回执的上限，毫秒；必须明显短于保活周期，否则一条没回就压住后面的意图。 */
        private const val RC_COMMAND_TIMEOUT_MS = 1200L

        /** 现场状态行的记录周期，毫秒。 */
        private const val STATUS_LOG_INTERVAL_MS = 2000L
    }
}

/** 毛刷三档的稳定档，与 CH6 的实测值对应。 */
private enum class BrushLevel { FORWARD, NEUTRAL, REVERSE }

/**
 * 爬绳器自锁档的三位置采样：高位是吸合、低位是释放，
 * 按压途中的中间值（实测 1500）与丢帧按“保持”处理，避免长按被判成松手。
 */
private class LockingSwitch {

    private var held = false
    private var candidate: Boolean? = null
    private var samples = 0

    // 输入一帧原始值，返回去抖后的吸合状态。
    fun update(raw: Int?): Boolean {
        val observed = when {
            raw == null -> return held
            raw >= RcChannels.HIGH_LEVEL -> true
            raw <= RcChannels.LOW_LEVEL -> false
            else -> return held
        }
        if (observed == held) {
            candidate = null
            samples = 0
            return held
        }
        if (observed == candidate) samples++ else {
            candidate = observed
            samples = 1
        }
        if (samples < RcChannels.STABLE_SAMPLES) return held
        held = observed
        candidate = null
        samples = 0
        return held
    }
}

// 开关按下判定：实测高档 1950，高档门限 1800。
private fun pressed(frame: RcFrame, channel: Int): Boolean =
    frame.raw.getOrNull(RcChannels.index(channel))?.let { it >= RcChannels.HIGH_LEVEL } == true

// 把实测值折算成 0..1 的比例，落在量程外一律夹住。
private fun knobRatio(value: Int?, min: Int, max: Int): Double {
    if (value == null || max <= min) return 0.0
    return ((value - min).toDouble() / (max - min)).coerceIn(0.0, 1.0)
}

// 命令参数一律写成带小数的文本，设备按数字解析。
private fun number(value: Double): String = String.format(Locale.US, "%.3f", value)
