/**
 * @file RcDecoder.kt
 * @brief 把遥控原始通道数组解析成连续值、毛刷状态、摇杆持续状态与一次性事件。
 * @hardware H30、G30 遥控器，Android
 * @note 纯 Kotlin 实现，不引用 Android，可直接在 JVM 单测里驱动。
 */
package com.km3.console.rc

import com.km3.console.data.BrushDirection
import com.km3.console.data.LiftAxis
import com.km3.console.data.LiftStick
import kotlin.math.abs
import kotlin.math.roundToInt

/** 一次采样的解析结果；raw 是原始数组副本，便于现场核对下标。 */
data class RcFrame(
    val throttle: Int?,
    val climberRpm: Int?,
    val climberRunning: Boolean,
    val brush: BrushDirection,
    val events: List<RcEvent>,
    val raw: IntArray,
    val liftSticks: Map<LiftAxis, LiftStick>,
)

/** 遥控动作事件，只在档位稳定变化或摇杆离中时产生一次。 */
sealed interface RcEvent {
    data object ToggleVideo : RcEvent
    data object ClimberUp : RcEvent
    data object ClimberDown : RcEvent
    data class BrushChanged(val direction: BrushDirection) : RcEvent
    data class LiftJog(val axis: LiftAxis, val front: Boolean, val extend: Boolean) : RcEvent
}

/** 开关的稳定档。 */
private enum class RcLevel { LOW, MID, HIGH }

/** 带回去抖与回差的档位跟踪，首帧只建基线。 */
private class RcLevelTracker {

    var stable: RcLevel? = null
        private set

    private var candidate: RcLevel? = null
    private var candidateCount = 0

    // 输入一帧，返回更新后的稳定档。
    fun update(raw: Int?): RcLevel? {
        if (raw == null) return stable
        val current = stable
        if (current == null) {
            stable = levelOf(raw)
            candidate = null
            candidateCount = 0
            return stable
        }
        val observed = classify(raw) ?: return current
        if (observed == current) {
            candidate = null
            candidateCount = 0
            return current
        }
        if (observed == candidate) {
            candidateCount++
        } else {
            candidate = observed
            candidateCount = 1
        }
        if (candidateCount < RcChannels.STABLE_SAMPLES) return current
        stable = observed
        candidate = null
        candidateCount = 0
        return observed
    }
}

// 判档：中间带按上一次稳定档处理，交给跟踪器做回差。
private fun classify(raw: Int): RcLevel? = when {
    raw >= RcChannels.HIGH_LEVEL -> RcLevel.HIGH
    raw <= RcChannels.LOW_LEVEL -> RcLevel.LOW
    raw in RcChannels.MID_LOW..RcChannels.MID_HIGH -> RcLevel.MID
    else -> null
}

// 首帧落在过渡带时按最近的档位取基线。
private fun levelOf(raw: Int): RcLevel {
    val low = abs(raw - RcChannels.SWITCH_LOW)
    val mid = abs(raw - RcChannels.NEUTRAL)
    val high = abs(raw - RcChannels.SWITCH_HIGH)
    return when {
        low <= mid && low <= high -> RcLevel.LOW
        high <= mid -> RcLevel.HIGH
        else -> RcLevel.MID
    }
}

// 稳定档换算成毛刷方向。
private fun RcLevel?.brushDirection(): BrushDirection = when (this) {
    RcLevel.HIGH -> BrushDirection.FORWARD
    RcLevel.MID -> BrushDirection.STOPPED
    RcLevel.LOW -> BrushDirection.REVERSE
    null -> BrushDirection.UNKNOWN
}

// 旋钮读数按 50 取整，转起来一格 50，界面上的数不会一直跳。
private fun stepKnob(value: Int): Int =
    (Math.round(value.toFloat() / RcChannels.KNOB_STEP) * RcChannels.KNOB_STEP)

/** 一次采样解析器，内部记住各通道的稳定档与摇杆状态。 */
class RcDecoder {

    private val brushTracker = RcLevelTracker()
    private val videoTracker = RcLevelTracker()
    private val climberUpTracker = RcLevelTracker()
    private val climberDownTracker = RcLevelTracker()

    /** 四路抬降摇杆是否已离开中位。 */
    private val liftEngaged = BooleanArray(RcChannels.CHANNEL_COUNT)

    private var baselineReady = false

    // 停止键（L2）按过之后，毛刷方向在回中位之前一律报停止：设备侧输出已经断开了，
    // 界面不能还照着开关档位显示“在转”。回到中位才解闩，与“先回中再起步”的吸合规则一致。
    private var brushStopLatched = false

    // 解析一帧；首帧只建基线，不产生事件。
    fun decode(channels: IntArray): RcFrame {
        val events = mutableListOf<RcEvent>()

        val brushBefore = brushTracker.stable
        val brushAfter = brushTracker.update(valueOf(channels, RcChannels.CH_BRUSH))
        // 停止键按下就闩住“停止”，档位回中再解闩；档位本身不动，吸合逻辑仍按原始通道判断。
        if ((valueOf(channels, RcChannels.CH_STOP) ?: 0) >= RcChannels.HIGH_LEVEL) brushStopLatched = true
        if (brushAfter == RcLevel.MID) brushStopLatched = false
        val brushDirection = if (brushStopLatched) BrushDirection.STOPPED else brushAfter.brushDirection()
        if (brushBefore != null && brushAfter != null && brushAfter != brushBefore) {
            events += RcEvent.BrushChanged(brushDirection)
        }

        val videoBefore = videoTracker.stable
        val videoAfter = videoTracker.update(valueOf(channels, RcChannels.CH_VIDEO))
        // 中档只锁存，长按与松手都不翻转画面。
        if (videoBefore != null && videoAfter != null && videoAfter != videoBefore && videoAfter != RcLevel.MID) {
            events += RcEvent.ToggleVideo
        }

        val upBefore = climberUpTracker.stable
        val upAfter = climberUpTracker.update(valueOf(channels, RcChannels.CH_CLIMBER_UP))
        if (upBefore != RcLevel.HIGH && upAfter == RcLevel.HIGH) {
            events += RcEvent.ClimberUp
        }

        val downBefore = climberDownTracker.stable
        val downAfter = climberDownTracker.update(valueOf(channels, RcChannels.CH_CLIMBER_DOWN))
        if (downBefore != RcLevel.HIGH && downAfter == RcLevel.HIGH) {
            events += RcEvent.ClimberDown
        }

        decodeLift(channels, RcChannels.CH_BODY_FRONT, LiftAxis.BODY_FRONT, true, events)
        decodeLift(channels, RcChannels.CH_BODY_REAR, LiftAxis.BODY_REAR, false, events)
        decodeLift(channels, RcChannels.CH_STRIP_FRONT, LiftAxis.STRIP, true, events)
        decodeLift(channels, RcChannels.CH_BRUSH_LIFT, LiftAxis.BRUSH, false, events)

        if (!baselineReady) {
            baselineReady = true
            events.clear()
        }

        val throttle = knobRatio(valueOf(channels, RcChannels.CH_THROTTLE))
            ?.let { stepKnob((RcChannels.THROTTLE_MAX * it).roundToInt()).coerceIn(0, RcChannels.THROTTLE_MAX) }
        val rpm = knobRatio(valueOf(channels, RcChannels.CH_CLIMBER_SPEED))
            ?.let {
                val span = RcChannels.CLIMBER_RPM_MAX - RcChannels.CLIMBER_RPM_MIN
                stepKnob((RcChannels.CLIMBER_RPM_MIN + span * it).roundToInt())
                    .coerceIn(RcChannels.CLIMBER_RPM_MIN, RcChannels.CLIMBER_RPM_MAX)
            }

        return RcFrame(
            throttle = throttle,
            climberRpm = rpm,
            climberRunning = upAfter == RcLevel.HIGH || downAfter == RcLevel.HIGH,
            brush = brushDirection,
            events = events,
            raw = channels.copyOf(),
            liftSticks = mapOf(
                LiftAxis.BODY_FRONT to stickOf(channels, RcChannels.CH_BODY_FRONT),
                LiftAxis.BODY_REAR to stickOf(channels, RcChannels.CH_BODY_REAR),
                LiftAxis.STRIP to stickOf(channels, RcChannels.CH_STRIP_FRONT),
                LiftAxis.BRUSH to stickOf(channels, RcChannels.CH_BRUSH_LIFT),
            ),
        )
    }

    // 摇杆离中判方向，回中或取不到值按待机。
    private fun stickOf(channels: IntArray, channelNo: Int): LiftStick {
        val raw = valueOf(channels, channelNo) ?: return LiftStick.IDLE
        if (abs(raw - RcChannels.NEUTRAL) <= RcChannels.DEAD_ZONE) return LiftStick.IDLE
        return if (raw > RcChannels.NEUTRAL) LiftStick.EXTEND else LiftStick.RETRACT
    }

    // 摇杆离中出一次事件，回中复位。
    private fun decodeLift(
        channels: IntArray,
        channelNo: Int,
        axis: LiftAxis,
        front: Boolean,
        events: MutableList<RcEvent>,
    ) {
        val raw = valueOf(channels, channelNo)
        val slot = RcChannels.index(channelNo)
        if (raw == null || slot !in liftEngaged.indices) {
            if (slot in liftEngaged.indices) liftEngaged[slot] = false
            return
        }
        val engaged = abs(raw - RcChannels.NEUTRAL) > RcChannels.DEAD_ZONE
        if (!engaged) {
            liftEngaged[slot] = false
            return
        }
        if (!liftEngaged[slot]) {
            liftEngaged[slot] = true
            events += RcEvent.LiftJog(axis, front, raw > RcChannels.NEUTRAL)
        }
    }

    // 取通道值，越界视为无效。
    private fun valueOf(channels: IntArray, channelNo: Int): Int? {
        val index = RcChannels.index(channelNo)
        return if (index in channels.indices) channels[index] else null
    }

    // 旋钮换算成 0..1，超范围整路判无效。
    private fun knobRatio(raw: Int?): Double? {
        if (raw == null || raw < RcChannels.KNOB_MIN || raw > RcChannels.KNOB_MAX) return null
        return (raw - RcChannels.KNOB_LOW).toDouble() / RcChannels.KNOB_SPAN
    }
}
