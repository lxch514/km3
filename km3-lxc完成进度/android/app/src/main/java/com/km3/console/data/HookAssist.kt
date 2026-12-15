/**
 * @file HookAssist.kt
 * @brief 吊点姿态辅助：按相对俯仰角算出下一步的绝对步数目标，只算不发。
 * @hardware H30、G30 遥控器，Android；吊点 IM57EC20 按绝对原始步数定位
 * @note 与 KM2 手动辅助同一套判据：俯仰角越死区才动，正角离开墙面、负角靠近墙面，固定间隔一步。
 */
package com.km3.console.data

import kotlin.math.abs
import kotlin.math.max
import kotlin.math.roundToInt

/** 辅助判据参数，间隔同时是两次下发的节拍。 */
data class HookAssistSetting(
    val deadbandDeg: Double = HookAssist.DEFAULT_DEADBAND_DEG,
    val intervalMs: Long = HookAssist.DEFAULT_INTERVAL_MS,
)

/** 一拍辅助的结论：动一步、保持、或条件不足不能动。 */
sealed interface HookAssistPlan {

    /** 动一步：steps 是绝对目标，delta 是相对当前反馈的增量。 */
    data class Move(val steps: Int, val awayFromWall: Boolean, val delta: Int) : HookAssistPlan

    /** 条件齐全但这一拍不需要动。 */
    data class Hold(val reason: String) : HookAssistPlan

    /** 缺少必要条件，辅助不能继续。 */
    data class Blocked(val reason: String) : HookAssistPlan
}

/** 手动方向：离开墙面走步数负方向，靠近墙面反之，与现场吊点测试程序一致。 */
enum class HookManualDir { AWAY, NEAR }

/** 吊点手动距离与速度的换算规则，与 im57ec20_step_test 的现场标定一致。 */
object HookRules {

    /** 驱动每转 10000 脉冲、吊点每转 2 mm，所以每毫米 5000 脉冲。 */
    const val COUNTS_PER_MM: Double = 5000.0

    /** 默认速度取驱动配置里的轮廓速度，单位脉冲每秒。 */
    const val DEFAULT_SPEED_PULSES_S: Double = 50000.0

    /** 离开墙面的原始计数方向，现场标定为负。 */
    const val AWAY_SIGN: Int = -1

    /** 手动按距离或速度走时分段的节拍，毫秒。 */
    const val PACING_INTERVAL_MS: Long = 100L

    /** 一次下发的最少脉冲数，避免速度过小时发 0 步。 */
    const val MIN_CHUNK_COUNTS: Int = 1

    // 毫米换算成原始脉冲，按现场标定的每毫米计数取整。
    fun countsFromMm(mm: Double): Int =
        (mm * COUNTS_PER_MM).roundToInt()

    // 一个节拍内的脉冲数；速度只影响节拍Chunk，实际轮廓速度仍由驱动配置决定。
    fun chunkCounts(speedPulsesS: Double): Int {
        val value = speedPulsesS * PACING_INTERVAL_MS / 1000.0
        return maxOf(MIN_CHUNK_COUNTS, value.roundToInt())
    }

    // 有效速度：没填时用驱动默认，非正数按默认处理。
    fun effectiveSpeed(speedPulsesS: Double?): Double =
        if (speedPulsesS != null && speedPulsesS.isFinite() && speedPulsesS > 0.0) {
            speedPulsesS
        } else {
            DEFAULT_SPEED_PULSES_S
        }
}

/** 一拍手动的结论：走一步，或条件不足不能走。 */
sealed interface HookManualPlan {

    /** 动一步：steps 是绝对目标，delta 是相对当前反馈的增量。 */
    data class Move(val steps: Int, val delta: Int) : HookManualPlan

    /** 缺行程、缺反馈或已到端点，手动不能继续。 */
    data class Blocked(val reason: String) : HookManualPlan
}

/** 吊点姿态辅助的纯计算部分，便于在 JVM 单测里逐条核对。 */
object HookAssist {

    /** 俯仰角死区，与 KM2 手动辅助一致。 */
    const val DEFAULT_DEADBAND_DEG: Double = 0.3

    /** 两次下发之间的节拍，毫秒。 */
    const val DEFAULT_INTERVAL_MS: Long = 500

    /** 步数正方向是否等于「离开墙面」；现场升降方向相反就把这里改成 -1。 */
    const val AWAY_SIGN: Int = 1

    /** 每步占全行程的份数：行程越长步长越大，短行程设备也不会一步跳到头。 */
    private const val STEP_DIVISOR = 200

    /** 每步下限与上限份数，上限防止长行程设备一步迈过死区。 */
    private const val STEP_MIN = 1
    private const val STEP_CAP_DIVISOR = 20

    /** 判定到位的容差，单位原始步数。 */
    const val SETTLE_COUNTS = 1

    // 一步的步数：全行程的 1/200，夹在 1 与全行程 1/20 之间。
    fun stepCounts(range: IntRange): Int {
        val span = range.last.toLong() - range.first.toLong()
        if (span <= 0L) return STEP_MIN
        val step = (span / STEP_DIVISOR).toInt()
        val cap = (span / STEP_CAP_DIVISOR).toInt()
        return step.coerceIn(STEP_MIN, maxOf(STEP_MIN, cap))
    }

    // 算这一拍该怎么走：角度在死区内保持，超出就按方向走一步并夹在行程内。
    fun plan(
        pitchDeg: Double?,
        currentSteps: Int?,
        range: IntRange?,
        setting: HookAssistSetting = HookAssistSetting(),
    ): HookAssistPlan {
        if (pitchDeg == null || !pitchDeg.isFinite()) return HookAssistPlan.Blocked("无姿态数据")
        val over = pitchDeg > setting.deadbandDeg
        val under = pitchDeg < -setting.deadbandDeg
        if (!over && !under) return HookAssistPlan.Hold("俯仰角在死区内")
        if (range == null) return HookAssistPlan.Blocked("设备未发布吊点行程")
        if (currentSteps == null) return HookAssistPlan.Blocked("无吊点位置反馈")
        val delta = stepCounts(range)
        val target = currentSteps.toLong() + AWAY_SIGN.toLong() * (if (over) delta.toLong() else -delta.toLong())
        val steps = target.coerceIn(range.first.toLong(), range.last.toLong()).toInt()
        if (steps == currentSteps) return HookAssistPlan.Hold("已到行程端点")
        return HookAssistPlan.Move(steps = steps, awayFromWall = over, delta = steps - currentSteps)
    }

    // 反馈是否已经到位：差值不超过一个容差步。
    fun settled(currentSteps: Int?, targetSteps: Int): Boolean =
        currentSteps != null && abs(currentSteps - targetSteps) <= SETTLE_COUNTS

    /** 手动单次步长占全行程的份数：比辅助粗一档，先把机器摆正，再由辅助细调。 */
    private const val MANUAL_STEP_DIVISOR = 50

    // 手动一步的步数：全行程的 1/50，同样夹在 1 与全行程 1/20 之间，长行程也不会一步迈到墙里。
    fun manualStepCounts(range: IntRange): Int {
        val span = range.last.toLong() - range.first.toLong()
        if (span <= 0L) return STEP_MIN
        val step = (span / MANUAL_STEP_DIVISOR).toInt()
        val cap = (span / STEP_CAP_DIVISOR).toInt()
        return step.coerceIn(STEP_MIN, maxOf(STEP_MIN, cap))
    }

    // 手动按一拍走一步：按方向取绝对目标并夹在行程内，端点上不再重发同一个目标。
    fun manual(currentSteps: Int?, range: IntRange?, dir: HookManualDir): HookManualPlan {
        if (range == null) return HookManualPlan.Blocked("设备未发布吊点行程")
        if (currentSteps == null) return HookManualPlan.Blocked("无吊点位置反馈")
        val sign = if (dir == HookManualDir.AWAY) 1L else -1L
        val delta = manualStepCounts(range).toLong() * AWAY_SIGN * sign
        val target = (currentSteps.toLong() + delta).coerceIn(range.first.toLong(), range.last.toLong())
        if (target == currentSteps.toLong()) return HookManualPlan.Blocked("已到行程端点")
        return HookManualPlan.Move(steps = target.toInt(), delta = (target - currentSteps).toInt())
    }
}
