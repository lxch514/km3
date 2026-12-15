/**
 * @file OverlayState.kt
 * @brief 四个信息浮层的可见性、拖动位置、抬降设定与读零基准、吊点归零参考。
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
import com.km3.console.data.HookManualDir
import com.km3.console.data.HookRules
import com.km3.console.data.LiftAxis
import com.km3.console.data.LiftMotion
import com.km3.console.data.LiftMotionPlanner
import com.km3.console.data.LiftRules
import com.km3.console.data.LiftSetting
import com.km3.console.data.LiftSettingsStore
import com.km3.console.data.LiftStick
import com.km3.console.data.LiftZero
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
    PanelKind.HOOK -> Anchor.TOP_START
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

    /** 当前显示的浮层，默认四个都显示。 */
    var visible by mutableStateOf<Set<PanelKind>>(PanelKind.values().toSet())
        private set

    /** 用户拖动后的绝对偏移，未拖过的浮层不在表里，按默认锚点算。 */
    private var offsets by mutableStateOf<Map<PanelKind, Offset>>(emptyMap())

    /** 实测到的浮层尺寸，用来算右对齐、下对齐与拖动边界。 */
    private var sizes by mutableStateOf<Map<PanelKind, IntSize>>(emptyMap())

    /** 四组抬降设定，来自本地存储。 */
    var lift by mutableStateOf(liftStore.load(deviceId))
        private set

    /** 四组抬降的读零基准，来自本地存储；没记过零点的组不在表里。 */
    var liftZero by mutableStateOf(liftStore.loadZeros(deviceId))
        private set

    /** 前后机身的伺服使能状态，只记界面侧；上电默认未使能，与驱动的 on_position 策略一致。 */
    private var liftPower by mutableStateOf<Map<LiftAxis, Boolean>>(emptyMap())

    /** 使能/失能请求的回调，由页面注入；没有注入时只改界面状态。 */
    var liftPowerListener: ((LiftAxis, Boolean) -> Unit)? = null

    /** 吊点归零参考，为空表示没归过零。 */
    var hookReference by mutableStateOf<AttitudeReference?>(null)
        private set

    /** 吊点辅助开关，开着才允许姿态辅助的发送循环跑。 */
    var assistEnabled by mutableStateOf(false)
        private set

    /** 吊点辅助最近一条状态文案，空串表示还没跑过。 */
    var assistNote by mutableStateOf("")
        private set

    /** 手动方向，按下「离开/靠近」为非空、按「停止」或到位为空；与辅助互斥。 */
    var manualDir by mutableStateOf<HookManualDir?>(null)
        private set

    /** 吊点手动距离，毫米；空表示不限距离，一直走到按停止。 */
    var hookDistanceMm by mutableStateOf<Double?>(null)
        private set

    /** 吊点手动速度，脉冲每秒；初始显示驱动默认速度，清空后仍按默认速度执行。 */
    var hookSpeedPulsesS by mutableStateOf<Double?>(HookRules.DEFAULT_SPEED_PULSES_S)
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

    // 按停靠角算默认位置；抬降独占右上角，吊点调整放到左侧实时状态下方。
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
            // 吊点调整紧接实时状态下方，不再与右侧抬降共用一列。
            Anchor.TOP_START -> Offset(
                marginPx,
                if (kind == PanelKind.HOOK) marginPx + (sizes[PanelKind.STATUS]?.height ?: 0) + gapPx
                else marginPx,
            )
            Anchor.TOP_END -> Offset(right, marginPx)
            Anchor.BOTTOM_START -> Offset(marginPx, bottom)
            Anchor.BOTTOM_END -> Offset(right, bottom)
        }
    }

    // 把偏移限制在页面内，保证标题栏与「—」可见。
    private fun clampOffset(value: Offset, container: IntSize, self: IntSize): Offset {
        val maxX = max(0, container.width - self.width).toFloat()
        val maxY = max(0, container.height - self.height).toFloat()
        return Offset(value.x.coerceIn(0f, maxX), value.y.coerceIn(0f, maxY))
    }

    // 取一组抬降设定，缺项按距离不设置、速度按本组界面默认值；越界值按本组上下限裁剪。
    fun liftSetting(axis: LiftAxis): LiftSetting {
        val defaultSpeed = LiftRules.rpmFromDisplay(axis, LiftRules.speedDisplayDefault(axis))
        val setting = lift[axis] ?: LiftSetting(null, defaultSpeed)
        val speedRange = LiftRules.rpmRange(axis)
        return setting.copy(
            stepM = setting.stepM?.coerceIn(0.0, LiftRules.distanceMax(axis)),
            speedRpm = setting.speedRpm.coerceIn(speedRange.start, speedRange.endInclusive),
        )
    }

    // 改一组的本次增量行程，传空表示不设置，长推摇杆一直到端点，只动内存。
    fun setLiftStep(axis: LiftAxis, value: Double?) {
        lift = lift + (axis to liftSetting(axis).copy(stepM = value))
    }

    // 规划一拍长推运动；本轮终点在推杆第一拍定下，到点后由规划器锁存到松手。
    fun planLift(axis: LiftAxis, stick: LiftStick, feedbackDistance: Double?): LiftMotion =
        liftPlanner.update(axis, stick, liftSetting(axis), feedbackDistance)

    // 改一组的速度设定，只动内存。
    fun setLiftSpeed(axis: LiftAxis, value: Double) {
        lift = lift + (axis to liftSetting(axis).copy(speedRpm = value))
    }

    // 落盘四组设定。
    fun saveLift() {
        liftStore.save(deviceId, lift)
    }

    // 取一根轴的读零基准，没记过为零。
    fun liftZeroOf(axis: LiftAxis): LiftZero? = liftZero[axis]

    /**
     * 首次拿到的有效读数就记成该轴的零点，之后「当前距离」与「当前圈数」都按它折算。
     * 两项各自只记一次：先到的先定，另一项缺着的话在后到的这一拍补进去。
     */
    fun captureLiftZeroOnce(axis: LiftAxis, heightM: Double?, turns: Double?) {
        if (heightM == null && turns == null) return
        val recorded = liftZero[axis]
        if (recorded != null && recorded.heightM != null && recorded.turns != null) return
        val zero = LiftZero(heightM = recorded?.heightM ?: heightM, turns = recorded?.turns ?: turns)
        if (zero == recorded) return
        liftZero = liftZero + (axis to zero)
        liftStore.saveZero(deviceId, axis, zero)
    }

    // 一组抬降当前是否处于使能状态；上电默认未使能。
    fun liftPowered(axis: LiftAxis): Boolean = liftPower[axis] ?: false

    // 切换一组的使能状态，状态没变就不重复请求。
    fun setLiftPower(axis: LiftAxis, enabled: Boolean) {
        if (liftPowered(axis) == enabled) return
        liftPower = liftPower + (axis to enabled)
        liftPowerListener?.invoke(axis, enabled)
    }

    // 把当前有效角度记为归零参考，一个有效角度都没有时不动。
    fun setHookReference(attitude: Attitude) {
        if (!hasAnyAngle(attitude)) return
        hookReference = AttitudeReference(attitude.pitchDeg, attitude.rollDeg, attitude.yawDeg)
    }

    // 开或关吊点辅助：开启时清掉上一条文案并让手动让位，关闭时保留最后一条让操作员看到原因。
    fun enableAssist(enabled: Boolean) {
        if (assistEnabled == enabled) return
        assistEnabled = enabled
        if (enabled) {
            assistNote = ""
            manualDir = null
        }
    }

    // 改吊点手动距离，空白或非法值按不设置处理。
    fun setHookDistance(value: Double?) {
        hookDistanceMm = value?.takeIf { it.isFinite() && it > 0.0 }
    }

    // 改吊点手动速度，空白或非法值按默认速度处理。
    fun setHookSpeed(value: Double?) {
        hookSpeedPulsesS = value?.takeIf { it.isFinite() && it > 0.0 }
    }

    // 按下手动方向：手动与辅助互斥，按手动就把辅助关掉。
    fun startManual(dir: HookManualDir) {
        if (manualDir == dir) return
        manualDir = dir
        assistEnabled = false
        assistNote = ""
    }

    // 按停止、到位或离开页面时清掉手动方向。
    fun stopManual() {
        if (manualDir != null) manualDir = null
    }

    // 切换吊点辅助开关。
    fun toggleAssist() {
        enableAssist(!assistEnabled)
    }

    // 记一条辅助状态，内容没变就不触发重组。
    fun noteAssist(text: String) {
        if (assistNote != text) assistNote = text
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
