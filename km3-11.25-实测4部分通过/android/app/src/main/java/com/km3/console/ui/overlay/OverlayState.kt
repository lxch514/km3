/**
 * @file OverlayState.kt
 * @brief 四个信息浮层的可见性、拖动位置、抬降设定与吊点归零参考。
 * @hardware H30、G30 遥控器，Android
 * @note 全部用 Compose 状态保存，位置按页面坐标的像素偏移记账。
 */
package com.km3.console.ui.overlay

import androidx.compose.runtime.Stable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.unit.IntSize
import com.km3.console.data.Attitude
import com.km3.console.data.LiftAxis
import com.km3.console.data.LiftMotion
import com.km3.console.data.LiftMotionPlanner
import com.km3.console.data.LiftRules
import com.km3.console.data.LiftSetting
import com.km3.console.data.LiftSettingsStore
import com.km3.console.data.LiftStick
import com.km3.console.data.LiftStopReason
import com.km3.console.rc.RcChannels
import com.km3.console.rc.RcFrame
import kotlin.math.max

/** 推进器油门设定下限。 */
private const val THROTTLE_MIN = 0

/** 爬绳器转速设定步长。 */
private const val SETTING_STEP = 10

/** 吊点归零时记下的参考姿态，缺项为空表示该轴没有有效角度。 */
data class AttitudeReference(val pitchDeg: Double?, val rollDeg: Double?, val yawDeg: Double?)

/** 浮层的默认停靠角。 */
private enum class Anchor { TOP_START, TOP_END, BOTTOM_START, BOTTOM_END }

// 每种浮层的默认停靠角。
private fun anchorOf(kind: PanelKind): Anchor = when (kind) {
    PanelKind.TELEMETRY -> Anchor.BOTTOM_START
    PanelKind.STATUS -> Anchor.TOP_START
    PanelKind.HOOK -> Anchor.TOP_END
    PanelKind.LIFT -> Anchor.TOP_END
}

/** 浮层与页面边缘的默认间距。 */
const val PANEL_MARGIN_DP = 8

/** 没有遥控意图时的占位文案，界面不显示它。 */
const val LIFT_INTENT_IDLE = "遥控：待机"

/** 是否有任一个有效角度。 */
fun hasAnyAngle(attitude: Attitude): Boolean =
    attitude.pitchDeg != null || attitude.rollDeg != null || attitude.yawDeg != null

/** 相对参考的差值；航向跨 ±180° 时归一到 [-180,180]。 */
fun relativeAngle(value: Double?, reference: Double?, normalize: Boolean): Double? {
    if (value == null) return null
    if (reference == null) return value
    val diff = value - reference
    if (!normalize) return diff
    var wrapped = diff % 360.0
    if (wrapped > 180.0) wrapped -= 360.0
    if (wrapped < -180.0) wrapped += 360.0
    return wrapped
}

/** 页面级浮层状态，四个浮层共用一份。 */
@Stable
class OverlayState(
    private val liftStore: LiftSettingsStore,
    private val deviceId: String,
) {

    /** 当前显示的浮层，默认四个都隐藏。 */
    var visible by mutableStateOf<Set<PanelKind>>(emptySet())
        private set

    /** 用户拖动后的绝对偏移，未拖过的浮层不在表里，按默认锚点算。 */
    private var offsets by mutableStateOf<Map<PanelKind, Offset>>(emptyMap())

    /** 实测到的浮层尺寸，用来算右对齐、下对齐与拖动边界。 */
    private var sizes by mutableStateOf<Map<PanelKind, IntSize>>(emptyMap())

    /** 四组抬降设定，来自本地存储。 */
    var lift by mutableStateOf(liftStore.load(deviceId))
        private set

    /** 吊点归零参考，为空表示没归过零。 */
    var hookReference by mutableStateOf<AttitudeReference?>(null)
        private set

    /** 吊点辅助开关，本批只有本地状态。 */
    var assistEnabled by mutableStateOf(false)
        private set

    /** 最近一次抬降遥控意图，按组保存，没有则为空。 */
    private var liftIntents by mutableStateOf<Map<LiftAxis, String>>(emptyMap())

    /** 四轴长推规划器，构造时创建一份。 */
    private val liftPlanner = LiftMotionPlanner()

    /** 推进器油门设定，0..8000。 */
    var throttleSetting by mutableStateOf(THROTTLE_MIN)
        private set

    /** 爬绳器转速设定，500..3000。 */
    var climberSetting by mutableStateOf(RcChannels.CLIMBER_RPM_MIN)
        private set

    /** 上一次同步进来的遥控旋钮读数，用来判断旋钮是否真的动了。 */
    private var lastThrottle: Int? = null
    private var lastClimberRpm: Int? = null

    // 显示或隐藏单个浮层。
    fun toggle(kind: PanelKind) {
        visible = if (kind in visible) visible - kind else visible + kind
    }

    // 只隐藏一个浮层，右上「—」用。
    fun hide(kind: PanelKind) {
        visible = visible - kind
    }

    // 全局按钮：全显示则全收起，否则补齐。
    fun toggleAll() {
        visible = nextPanelVisibility(visible)
    }

    // 记录用户拖动后的位置。
    fun moveTo(kind: PanelKind, offset: Offset) {
        offsets = offsets + (kind to offset)
    }

    // 记录浮层实测尺寸。
    fun measured(kind: PanelKind, size: IntSize) {
        sizes = sizes + (kind to size)
    }

    // 取浮层实测尺寸，没量过则为零。
    fun measuredSize(kind: PanelKind): IntSize = sizes[kind] ?: IntSize.Zero

    // 取浮层当前应处的像素偏移：拖过的用拖动值，没拖过的按锚点算。
    fun offsetFor(kind: PanelKind, container: IntSize, marginPx: Float, gapPx: Float): Offset {
        val self = sizes[kind] ?: IntSize.Zero
        val base = offsets[kind] ?: anchorOffset(kind, container, self, marginPx, gapPx)
        return clampOffset(base, container, self)
    }

    // 按停靠角算默认位置；抬降排在右上角、吊点调整正下方。
    private fun anchorOffset(
        kind: PanelKind,
        container: IntSize,
        self: IntSize,
        marginPx: Float,
        gapPx: Float,
    ): Offset {
        val right = max(0f, container.width - self.width - marginPx)
        val bottom = max(0f, container.height - self.height - marginPx)
        return when (anchorOf(kind)) {
            // 只有抬降用 gapPx，其余三个锚点仍是纯 marginPx。
            Anchor.TOP_START -> Offset(marginPx, marginPx)
            Anchor.TOP_END -> Offset(
                right,
                if (kind == PanelKind.LIFT) liftAnchorY(marginPx, gapPx) else marginPx,
            )
            Anchor.BOTTOM_START -> Offset(marginPx, bottom)
            Anchor.BOTTOM_END -> Offset(right, bottom)
        }
    }

    // 抬降的默认顶部：吊点调整显示时紧接其下方，间距固定为 gapPx。
    private fun liftAnchorY(marginPx: Float, gapPx: Float): Float {
        if (PanelKind.HOOK !in visible) return marginPx
        val hookHeight = sizes[PanelKind.HOOK]?.height ?: 0
        return marginPx + hookHeight + gapPx
    }

    // 把偏移限制在页面内，保证标题栏与「—」可见。
    private fun clampOffset(value: Offset, container: IntSize, self: IntSize): Offset {
        val maxX = max(0, container.width - self.width).toFloat()
        val maxY = max(0, container.height - self.height).toFloat()
        return Offset(value.x.coerceIn(0f, maxX), value.y.coerceIn(0f, maxY))
    }

    // 取一组抬降设定，缺项按距离不设置、速度 30；越界值按本组上限裁剪。
    fun liftSetting(axis: LiftAxis): LiftSetting {
        val setting = lift[axis] ?: LiftSetting(null, LiftRules.DEFAULT_SPEED_RPM)
        return setting.copy(
            distanceM = setting.distanceM?.coerceIn(0.0, LiftRules.distanceMax(axis)),
            speedRpm = setting.speedRpm.coerceIn(0.0, LiftRules.SPEED_MAX),
        )
    }

    // 改一组的距离设定，传 null 表示不设置，只动内存。
    fun setLiftDistance(axis: LiftAxis, value: Double?) {
        lift = lift + (axis to liftSetting(axis).copy(distanceM = value))
    }

    // 把一组的距离清成不设置。
    fun clearLiftDistance(axis: LiftAxis) {
        setLiftDistance(axis, null)
    }

    // 规划一拍长推运动，到达设定点后把距离自动归零。
    fun planLift(axis: LiftAxis, stick: LiftStick, feedbackDistance: Double?): LiftMotion {
        val motion = liftPlanner.update(axis, stick, liftSetting(axis), feedbackDistance)
        if (motion.reason == LiftStopReason.REACHED_SETPOINT) clearLiftDistance(axis)
        return motion
    }

    // 改一组的速度设定，只动内存。
    fun setLiftSpeed(axis: LiftAxis, value: Double) {
        lift = lift + (axis to liftSetting(axis).copy(speedRpm = value))
    }

    // 落盘四组设定。
    fun saveLift() {
        liftStore.save(deviceId, lift)
    }

    // 把当前有效角度记为归零参考，一个有效角度都没有时不动。
    fun setHookReference(attitude: Attitude) {
        if (!hasAnyAngle(attitude)) return
        hookReference = AttitudeReference(attitude.pitchDeg, attitude.rollDeg, attitude.yawDeg)
    }

    // 切换吊点辅助的本地开关。
    fun toggleAssist() {
        assistEnabled = !assistEnabled
    }

    // 记一条抬降遥控意图，界面每组下方一行。
    fun noteLiftIntent(axis: LiftAxis, text: String) {
        liftIntents = liftIntents + (axis to text)
    }

    // 取一组的遥控意图文本，没有则用待机占位。
    fun liftIntentOf(axis: LiftAxis): String = liftIntents[axis] ?: LIFT_INTENT_IDLE

    // 油门按 10 取整后限幅。
    fun setThrottle(value: Int) {
        throttleSetting = quantize(value, THROTTLE_MIN, RcChannels.THROTTLE_MAX)
    }

    // 油门上一步或下一步。
    fun stepThrottle(delta: Int) {
        setThrottle(throttleSetting + delta)
    }

    // 爬绳器转速按 10 取整后限幅。
    fun setClimber(value: Int) {
        climberSetting = quantize(value, RcChannels.CLIMBER_RPM_MIN, RcChannels.CLIMBER_RPM_MAX)
    }

    // 爬绳器转速上一步或下一步。
    fun stepClimber(delta: Int) {
        setClimber(climberSetting + delta)
    }

    // 旋钮读数变化时才同步设定，避免覆盖面板上调好的值。
    fun onRemoteFrame(frame: RcFrame?) {
        if (frame == null) return
        val throttle = frame.throttle
        if (throttle != null && throttle != lastThrottle) {
            lastThrottle = throttle
            setThrottle(throttle)
        }
        val rpm = frame.climberRpm
        if (rpm != null && rpm != lastClimberRpm) {
            lastClimberRpm = rpm
            setClimber(rpm)
        }
    }

    // 按 10 取整并限幅。
    private fun quantize(value: Int, min: Int, max: Int): Int =
        (Math.round(value.toFloat() / SETTING_STEP) * SETTING_STEP).coerceIn(min, max)
}
