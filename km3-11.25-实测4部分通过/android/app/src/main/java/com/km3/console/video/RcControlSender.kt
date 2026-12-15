/**
 * @file RcControlSender.kt
 * @brief 遥控到设备的命令下发：爬绳器上升/下降与推进器油门，按设备声明的范围换算。
 * @hardware H30、G30 遥控器，Android
 * @note 只在设备新鲜、目标可用时下发；遥杆帧断、断链或退后台一律先停机，一条目标失败不影响另一条。
 */
package com.km3.console.video

import android.content.Context
import android.util.Log
import com.km3.console.data.AppUiState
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
import kotlinx.coroutines.flow.StateFlow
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

    /** 爬绳器停。 */
    data object StopClimber : RcRequest

    /** 推进器回零。 */
    data object StopThruster : RcRequest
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

    // 上一次下发的油门整数百分比，初值 -1 表示还没发过。
    private var throttlePercent = -1
    private var throttleSentAtMs = 0L

    // 上一条记进日志的动作文案，避免保活重发把日志刷满。
    private var lastLogged = ""

    // 现场状态行的上次记录时刻与内容。
    private var statusLoggedAtMs = 0L
    private var lastStatus = ""

    /** 按一帧遥控读数算出要下发的命令；没有要发的就是空表。 */
    @Synchronized
    fun plan(frame: RcFrame, nowMs: Long): List<RcRequest> {
        val current = state.value
        noteStatus(frame, current, nowMs)
        if (!controllable(current)) return emptyList()
        // 停止键按住期间一切动作都退回停止，这期间摇杆与旋钮不再被采纳。
        if (pressed(frame, RcChannels.CH_STOP)) return stopAll(nowMs)
        val requests = mutableListOf<RcRequest>()
        requests += planClimb(frame, current, nowMs)
        requests += planThruster(frame, current, nowMs)
        return requests
    }

    // 每两秒记一行现场状态：不动的时候靠它区分是旋钮没读到、闸门没过、还是目标不可用。
    private fun noteStatus(frame: RcFrame, current: AppUiState, nowMs: Long) {
        if (nowMs - statusLoggedAtMs < STATUS_LOG_INTERVAL_MS) return
        statusLoggedAtMs = nowMs
        val text = "状态 设备=${current.selectedDeviceId ?: "无"} 新鲜度=${current.freshness}" +
            " 爬绳目标=${climbTargets(current).size} 推进目标=${thrusterTargets(current).size}" +
            " 油门=${frame.throttle ?: -1} 转速=${frame.climberRpm ?: -1}" +
            " 上升=${pressed(frame, RcChannels.CH_CLIMBER_UP)} 下降=${pressed(frame, RcChannels.CH_CLIMBER_DOWN)}" +
            " 停止键=${pressed(frame, RcChannels.CH_STOP)}"
        if (text != lastStatus) {
            lastStatus = text
            Log.i(TAG, text)
        }
    }

    /** 遥杆帧断了、断链或退到后台时，把还在动的两路停掉；只发一次。 */
    @Synchronized
    fun failsafe(nowMs: Long): List<RcRequest> = stopAll(nowMs)

    // 把两路一起退回停止，只有真的在动才发，重复调用不会连发。
    private fun stopAll(nowMs: Long): List<RcRequest> {
        val requests = mutableListOf<RcRequest>()
        if (climbDirection != null) {
            climbDirection = null
            climbSpeed = 0.0
            climbSentAtMs = nowMs
            requests += RcRequest.StopClimber
        }
        if (throttlePercent > 0) {
            throttlePercent = 0
            throttleSentAtMs = nowMs
            requests += RcRequest.StopThruster
        }
        return requests
    }

    /** 一个模块的各个目标并行下发，目标之间互不等待；返回第一条失败原因，全部成功返回 null。 */
    suspend fun send(request: RcRequest): String? {
        val current = state.value
        // 遥控命令按 1 秒保活，等回执不能按界面的 15 秒算，否则一条没回就把后面的意图全压住。
        val timeoutMs = current.settings.commandTimeoutMs.coerceAtMost(RC_COMMAND_TIMEOUT_MS)
        val targets = when (request) {
            is RcRequest.Climb -> climbTargets(current)
            is RcRequest.Thruster -> thrusterTargets(current)
            RcRequest.StopClimber -> climbTargets(current)
            RcRequest.StopThruster -> thrusterTargets(current)
        }
        if (targets.isEmpty()) return null
        // 并行而不是排队：左推进器等回执慢，右推进器与爬绳器照样能立刻收到新值。
        val failures = coroutineScope {
            targets.map { target -> async { sendOne(target, request, timeoutMs) } }.awaitAll()
        }.filterNotNull()
        val failure = failures.firstOrNull()
        if (failure != null) Log.w(TAG, "遥控命令失败：$failure（${failures.size}/${targets.size} 个目标）")
        else noteSent(request)
        return failure
    }

    // 发给单个目标；异常自己吞掉并返回原因，不影响同组其他目标。
    private suspend fun sendOne(target: TargetCapability, request: RcRequest, timeoutMs: Long): String? =
        try {
            when (request) {
                is RcRequest.Climb -> repository.sendCommand(
                    type = "climb.set_velocity",
                    params = mapOf(
                        "target_id" to target.targetId,
                        "speed_mps" to number(request.speedMps),
                        "direction" to request.direction,
                    ),
                    timeoutMs = timeoutMs,
                )

                is RcRequest.Thruster -> repository.sendCommand(
                    type = "thruster.set_output",
                    params = mapOf(
                        "target_id" to target.targetId,
                        "output_percent" to number(request.percent),
                    ),
                    timeoutMs = timeoutMs,
                )

                // 声明了停止能力就用 motion.stop，否则用零速走原命令，两种设备都停得住。
                RcRequest.StopClimber -> if ("motion.stop" in target.commands) {
                    repository.sendCommand(
                        type = "motion.stop",
                        params = mapOf("target_id" to target.targetId),
                        timeoutMs = timeoutMs,
                    )
                } else {
                    repository.sendCommand(
                        type = "climb.set_velocity",
                        params = mapOf(
                            "target_id" to target.targetId,
                            "speed_mps" to number(0.0),
                            "direction" to climbLastDirection,
                        ),
                        timeoutMs = timeoutMs,
                    )
                }

                RcRequest.StopThruster -> repository.sendCommand(
                    type = "thruster.set_output",
                    params = mapOf(
                        "target_id" to target.targetId,
                        "output_percent" to number(0.0),
                    ),
                    timeoutMs = timeoutMs,
                )
            }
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
            RcRequest.StopClimber -> "爬绳器停"
            RcRequest.StopThruster -> "推进器回零"
        }
        if (text == lastLogged) return
        lastLogged = text
        Log.i(TAG, text)
    }

    // 设备新鲜、已选设备才允许下发。
    private fun controllable(current: AppUiState): Boolean =
        current.selectedDeviceId != null && current.freshness == Freshness.FRESH

    // 爬绳器：两个电平开关按下即走，松开或两键同按即停。
    private fun planClimb(frame: RcFrame, current: AppUiState, nowMs: Long): List<RcRequest> {
        val targets = climbTargets(current)
        if (targets.isEmpty()) return emptyList()
        val up = pressed(frame, RcChannels.CH_CLIMBER_UP)
        val down = pressed(frame, RcChannels.CH_CLIMBER_DOWN)
        val direction = when {
            up && !down -> CLIMB_UP
            down && !up -> CLIMB_DOWN
            else -> null
        }
        val speed = direction?.let { climbSpeedFor(targets.first(), frame.climberRpm) } ?: 0.0
        if (direction == null || speed <= 0.0) {
            if (climbDirection == null) return emptyList()
            climbDirection = null
            climbSpeed = 0.0
            climbSentAtMs = nowMs
            return listOf(RcRequest.StopClimber)
        }
        // 设备不允许运行中反向：先把这一路停住，下一帧再给新方向。
        if (climbDirection != null && climbDirection != direction) {
            climbDirection = null
            climbSpeed = 0.0
            climbSentAtMs = nowMs
            return listOf(RcRequest.StopClimber)
        }
        // 方向变了、速度跳了一档、或者到了保活周期才重发，避免每帧都下发。
        val changed = direction != climbDirection || abs(speed - climbSpeed) >= climbStepOf(targets.first())
        val refresh = nowMs - climbSentAtMs >= CLIMB_REFRESH_MS
        if (!changed && !refresh) return emptyList()
        climbDirection = direction
        climbLastDirection = direction
        climbSpeed = speed
        climbSentAtMs = nowMs
        return listOf(RcRequest.Climb(direction, speed))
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

    private companion object {
        private const val TAG = "Km3RcCmd"
        private const val CLIMB_UP = "up"
        private const val CLIMB_DOWN = "down"

        /** 爬绳器保活重发周期，毫秒。 */
        private const val CLIMB_REFRESH_MS = 1000L

        /** 油门保活重发周期，毫秒；要明显短于设备侧的直连链路租约。 */
        private const val THROTTLE_REFRESH_MS = 1000L

        /** 油门两次下发的最小间隔，毫秒。 */
        private const val THROTTLE_MIN_GAP_MS = 120L

        /** 遥控命令等回执的上限，毫秒；必须明显短于保活周期，否则一条没回就压住后面的意图。 */
        private const val RC_COMMAND_TIMEOUT_MS = 1200L

        /** 现场状态行的记录周期，毫秒。 */
        private const val STATUS_LOG_INTERVAL_MS = 2000L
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
