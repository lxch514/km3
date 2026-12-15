/**
 * @file ConsoleState.kt
 * @brief 控制台遥测与抬降数据模型、状态源接口与抬降设定校核。
 * @hardware H30、G30 遥控器，Android
 * @note 设备侧未接入的字段一律为 null，界面据此留空，不伪造数值。
 */
package com.km3.console.data

import com.km3.console.link.Channel
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlin.math.roundToInt

/** 毛刷方向，UNKNOWN 表示无设备反馈。 */
enum class BrushDirection { FORWARD, REVERSE, STOPPED, UNKNOWN }

/** 毛刷状态，本批只来自设备反馈。 */
data class BrushStatus(val direction: BrushDirection = BrushDirection.UNKNOWN)

/** 爬绳器反馈；null 表示无有效采样，界面显示空白而不是 0。 */
data class ClimberStatus(val rpm: Int? = null)

/** 推进器油门反馈；null 表示无有效采样。 */
data class ThrusterStatus(val throttle: Int? = null)

/** 传感器之一。value 为 null 时界面只显示名称。 */
data class SensorField(val name: String, val value: String? = null, val unit: String? = null)

/** 姿态角，单位度；null 表示无有效数据。 */
data class Attitude(val pitchDeg: Double? = null, val rollDeg: Double? = null, val yawDeg: Double? = null)

/** 整机工作状态，未接入设备时一律按待接入处理。 */
enum class MachineStatus(val label: String) {
    RUNNING("正常运行"),

    /** L2 全停之后等待人工复位；复位完成前不允许任何遥控动作。 */
    STOPPED("停止"),
    EMERGENCY_STOP("急停"),
    POWERED_OFF("机器未上电"),
    MODULES_PENDING("待接入模块"),
}

/** 抬降四组，声明顺序即显示顺序。 */
enum class LiftAxis { BODY_FRONT, BODY_REAR, BRUSH, STRIP }

/** 抬降设定与反馈。setpoint 是操作员设定，feedback 是设备实测，两者不许混用。 */
data class LiftChannel(
    val axis: LiftAxis,
    val distanceM: Double,
    val speedRpm: Double,
    val currentSpeed: Double? = null,
    val currentHeight: Double? = null,
    /** 编码器圈数，未接入时恒为 null，界面显示占位不编数。 */
    val currentTurns: Double? = null,
)

/** 一组完整快照，缺省值即"未接入"状态。 */
data class ConsoleSnapshot(
    val brush: BrushStatus = BrushStatus(),
    val climber: ClimberStatus = ClimberStatus(),
    val thruster: ThrusterStatus = ThrusterStatus(),
    val sensors: List<SensorField> = ConsoleStateDefaults.SENSORS,
    val attitude: Attitude = Attitude(),
    val lift: List<LiftChannel> = ConsoleStateDefaults.LIFT,
    val machineStatus: MachineStatus = MachineStatus.MODULES_PENDING,
)

/** 固定顺序与缺省设定值，界面按此顺序摆放。 */
object ConsoleStateDefaults {

    /** 七项传感器名称，顺序固定。 */
    val SENSOR_NAMES: List<String> = listOf(
        "机身前距离",
        "机身后距离",
        "压力",
        "控制端温度",
        "控制端湿度",
        "电源端温度",
        "电源端湿度",
    )

    /** 七项传感器，初始值全部为空。 */
    val SENSORS: List<SensorField> = SENSOR_NAMES.map { SensorField(name = it) }

    /** 四组抬降，设定值从零起，顺序为前机身、后机身、毛刷、刮条。 */
    val LIFT: List<LiftChannel> = listOf(
        LiftChannel(axis = LiftAxis.BODY_FRONT, distanceM = 0.0, speedRpm = 0.0),
        LiftChannel(axis = LiftAxis.BODY_REAR, distanceM = 0.0, speedRpm = 0.0),
        LiftChannel(axis = LiftAxis.BRUSH, distanceM = 0.0, speedRpm = 0.0),
        LiftChannel(axis = LiftAxis.STRIP, distanceM = 0.0, speedRpm = 0.0),
    )
}

/** 设备状态源，T08 接入前只有空实现。 */
interface ConsoleStateSource {
    val state: StateFlow<ConsoleSnapshot>
}

/** 未接入设备时的状态源，永远返回空值快照。 */
object UnavailableStateSource : ConsoleStateSource {

    private val snapshot = MutableStateFlow(ConsoleSnapshot())

    override val state: StateFlow<ConsoleSnapshot> = snapshot.asStateFlow()
}

/** 抬降设定的解析与越界判定。 */
object LiftRules {

    /** 两个机身的抬降行程上限，米；即 200 mm。 */
    const val DISTANCE_MAX_BODY = 0.2

    /** 毛刷与刮条的抬降行程上限，米；即 300 mm。 */
    const val DISTANCE_MAX_BRUSH = 0.3

    /** 距离步长，米；即 10 mm。 */
    const val DISTANCE_STEP = 0.01

    /** 抬降速度滑轨下限，转每分。 */
    const val SPEED_MIN = 500.0

    /** 抬降速度上限，转每分。 */
    const val SPEED_MAX = 2000.0

    /** 抬降速度滑轨步长，转每分。 */
    const val SPEED_STEP = 200.0

    /** 直接输入速度的下限，转每分；比滑轨下限再低一档，方便现场细调。 */
    const val SPEED_INPUT_MIN = 300.0

    /** 默认抬降速度，转每分；每次打开上位机都回到这个值。 */
    const val DEFAULT_SPEED_RPM = 1000.0

    /** 机身两组 PMP4010 每转行程，毫米；减速比 1，丝杠 4 mm 一圈。 */
    const val MM_PER_REV_BODY = 4.0

    /** 毛刷与刮条 TS5009-36B 每转行程，毫米；输出转 113.04 mm 除以减速比 36。 */
    const val MM_PER_REV_TS5009 = 3.14

    /** 毛刷与刮条输出轴每圈位移，毫米；界面「抬降圈数」按这个换算。 */
    const val MM_PER_OUTPUT_REV_TS5009 = 113.04

    /** 毛刷与刮条电机每转对应的输出轴角度，度。 */
    const val DEG_PER_MOTOR_REV_TS5009 = 360.0 * MM_PER_REV_TS5009 / MM_PER_OUTPUT_REV_TS5009

    /** 前后机身界面速度默认值，毫米每秒。 */
    const val DISPLAY_SPEED_DEFAULT_BODY = 5.0

    /** 毛刷与刮条界面速度默认值，度每秒。 */
    const val DISPLAY_SPEED_DEFAULT_ROTARY = 100.0

    /** 前后机身界面速度上限，毫米每秒。 */
    const val DISPLAY_SPEED_MAX_BODY = 70.0

    /** 毛刷与刮条界面速度上限，度每秒。 */
    const val DISPLAY_SPEED_MAX_ROTARY = 250.0

    /** 前后机身滑轨速度步长，毫米每秒。 */
    const val DISPLAY_SPEED_STEP_BODY = 5.0

    /** 毛刷与刮条滑轨速度步长，度每秒。 */
    const val DISPLAY_SPEED_STEP_ROTARY = 20.0

    /** 毛刷与刮条抬降圈数上限。 */
    const val TURNS_MAX = 3.0

    /** 毛刷与刮条抬降圈数步长。 */
    const val TURNS_STEP = 0.1

    // 转每分换算成毫米每秒：先按本组每转行程换成毫米，再除以 60。
    fun speedMmS(axis: LiftAxis, rpm: Double): Double = rpm * mmPerMotorRev(axis) / 60.0

    // 毫米每秒反算成转每分，实测速度显示用。
    fun rpmFromMmS(axis: LiftAxis, mmPerSecond: Double): Double = mmPerSecond / mmPerMotorRev(axis) * 60.0

    // 一根轴的每转行程：机身 4 mm，毛刷与刮条 3.14 mm。
    fun mmPerMotorRev(axis: LiftAxis): Double = when (axis) {
        LiftAxis.BODY_FRONT, LiftAxis.BODY_REAR -> MM_PER_REV_BODY
        LiftAxis.BRUSH, LiftAxis.STRIP -> MM_PER_REV_TS5009
    }

    // 滑轨取值吸附到 200 的整数倍，两端放宽到 500 / 2000；最左端单独留 500 这一档。
    fun snapSpeed(value: Double): Double {
        if (value < SPEED_MIN + SPEED_STEP / 2.0) return SPEED_MIN
        val snapped = (value / SPEED_STEP).roundToInt() * SPEED_STEP
        return snapped.coerceIn(SPEED_MIN, SPEED_MAX)
    }

    // 一根轴的行程上限：两个机身 200 mm，毛刷与刮条 3 圈输出轴。
    fun distanceMax(axis: LiftAxis): Double = when (axis) {
        LiftAxis.BODY_FRONT, LiftAxis.BODY_REAR -> DISTANCE_MAX_BODY
        LiftAxis.BRUSH, LiftAxis.STRIP -> TURNS_MAX * MM_PER_OUTPUT_REV_TS5009 / 1000.0
    }

    // 界面速度单位：机身毫米每秒，毛刷与刮条度每秒。
    fun displaySpeedUnit(axis: LiftAxis): String = when (axis) {
        LiftAxis.BODY_FRONT, LiftAxis.BODY_REAR -> "mm/s"
        LiftAxis.BRUSH, LiftAxis.STRIP -> "°/s"
    }

    // 界面速度默认值。
    fun speedDisplayDefault(axis: LiftAxis): Double = when (axis) {
        LiftAxis.BODY_FRONT, LiftAxis.BODY_REAR -> DISPLAY_SPEED_DEFAULT_BODY
        LiftAxis.BRUSH, LiftAxis.STRIP -> DISPLAY_SPEED_DEFAULT_ROTARY
    }

    // 界面速度上限。
    fun speedDisplayMax(axis: LiftAxis): Double = when (axis) {
        LiftAxis.BODY_FRONT, LiftAxis.BODY_REAR -> DISPLAY_SPEED_MAX_BODY
        LiftAxis.BRUSH, LiftAxis.STRIP -> DISPLAY_SPEED_MAX_ROTARY
    }

    // 界面速度滑轨步长。
    fun speedDisplayStep(axis: LiftAxis): Double = when (axis) {
        LiftAxis.BODY_FRONT, LiftAxis.BODY_REAR -> DISPLAY_SPEED_STEP_BODY
        LiftAxis.BRUSH, LiftAxis.STRIP -> DISPLAY_SPEED_STEP_ROTARY
    }

    // 转每分换算成界面值，机身是毫米每秒，毛刷与刮条是度每秒。
    fun displayFromRpm(axis: LiftAxis, rpm: Double): Double = when (axis) {
        LiftAxis.BODY_FRONT, LiftAxis.BODY_REAR -> speedMmS(axis, rpm)
        LiftAxis.BRUSH, LiftAxis.STRIP -> rpm * DEG_PER_MOTOR_REV_TS5009 / 60.0
    }

    // 界面值反算成转每分，下发仍沿用设备原来的 RPM 语义。
    fun rpmFromDisplay(axis: LiftAxis, value: Double): Double = when (axis) {
        LiftAxis.BODY_FRONT, LiftAxis.BODY_REAR -> value / mmPerMotorRev(axis) * 60.0
        LiftAxis.BRUSH, LiftAxis.STRIP -> value * 60.0 / DEG_PER_MOTOR_REV_TS5009
    }

    // 内部速度允许的 RPM 范围，上下限与界面显示值一一对应。
    fun rpmRange(axis: LiftAxis): ClosedFloatingPointRange<Double> =
        0.0..rpmFromDisplay(axis, speedDisplayMax(axis))

    // 滑轨速度吸附到本组的步长，末档保留上限值。
    fun snapDisplaySpeed(axis: LiftAxis, value: Double): Double {
        val step = speedDisplayStep(axis)
        val max = speedDisplayMax(axis)
        if (value >= max - step / 2.0) return max
        return ((value / step).roundToInt() * step).toDouble().coerceIn(0.0, max)
    }

    // 抬降距离的显示单位：机身毫米，毛刷与刮条圈数。
    fun displayDistanceUnit(axis: LiftAxis): String = when (axis) {
        LiftAxis.BODY_FRONT, LiftAxis.BODY_REAR -> "mm"
        LiftAxis.BRUSH, LiftAxis.STRIP -> "圈"
    }

    // 抬降距离的显示上限。
    fun displayDistanceMax(axis: LiftAxis): Double = when (axis) {
        LiftAxis.BODY_FRONT, LiftAxis.BODY_REAR -> DISTANCE_MAX_BODY * 1000.0
        LiftAxis.BRUSH, LiftAxis.STRIP -> TURNS_MAX
    }

    // 抬降距离的显示步长。
    fun displayDistanceStep(axis: LiftAxis): Double = when (axis) {
        LiftAxis.BODY_FRONT, LiftAxis.BODY_REAR -> DISTANCE_STEP * 1000.0
        LiftAxis.BRUSH, LiftAxis.STRIP -> TURNS_STEP
    }

    // 内部米换算成界面显示值，机身是毫米，毛刷与刮条是圈数。
    fun displayDistance(axis: LiftAxis, stepM: Double?): Double? = stepM?.let { value ->
        when (axis) {
            LiftAxis.BODY_FRONT, LiftAxis.BODY_REAR -> value * 1000.0
            LiftAxis.BRUSH, LiftAxis.STRIP -> value * 1000.0 / MM_PER_OUTPUT_REV_TS5009
        }
    }

    // 界面显示值换算回内部米，空表示不设置。
    fun stepMFromDisplay(axis: LiftAxis, value: Double?): Double? = value?.let { number ->
        if (number <= 0.0) {
            null
        } else when (axis) {
            LiftAxis.BODY_FRONT, LiftAxis.BODY_REAR -> number / 1000.0
            LiftAxis.BRUSH, LiftAxis.STRIP -> number * MM_PER_OUTPUT_REV_TS5009 / 1000.0
        }
    }

    // 解析距离输入，语法非法返回 null。
    fun parseDistance(text: String): Double? = parseValue(text)

    // 解析速度输入，语法非法返回 null。
    fun parseSpeed(text: String): Double? = parseValue(text)

    // 距离是否在该轴允许范围内。
    fun distanceValid(axis: LiftAxis, value: Double?): Boolean =
        value != null && value.isFinite() && value in 0.0..distanceMax(axis)

    // 速度是否允许直接输入：300 到 2000 转每分。
    fun speedValid(value: Double?): Boolean =
        value != null && value.isFinite() && value in SPEED_INPUT_MIN..SPEED_MAX

    // 去空白后按数字解析，空串与非法字符一律为 null。
    private fun parseValue(text: String): Double? {
        val trimmed = text.trim()
        if (trimmed.isEmpty()) return null
        val value = trimmed.toDoubleOrNull() ?: return null
        return if (value.isFinite()) value else null
    }
}

/**
 * 整机工作状态：由设备上报的目标能力算出来，不再用写死的占位值。
 * 急停优先；没有一个目标可用才算待接入，单个模块坏死不影响其余模块运行。
 */
fun machineStatusOf(snapshot: DeviceSnapshot?, channel: Channel): MachineStatus = when {
    snapshot == null || channel == Channel.OFFLINE -> MachineStatus.POWERED_OFF
    snapshot.estopLatched -> MachineStatus.EMERGENCY_STOP
    snapshot.targets.any { it.available } -> MachineStatus.RUNNING
    else -> MachineStatus.MODULES_PENDING
}
