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

/** 毛刷方向，UNKNOWN 表示无设备反馈。 */
enum class BrushDirection { FORWARD, REVERSE, STOPPED, UNKNOWN }

/** 毛刷状态，本批只来自设备反馈。 */
data class BrushStatus(val direction: BrushDirection = BrushDirection.UNKNOWN)

/** 爬绳器反馈；null 表示无有效采样，界面显示空白而不是 0。 */
data class ClimberStatus(val rpm: Int? = null)

/** 推进器油门反馈；null 表示无有效采样。 */
data class ThrusterStatus(val throttle: Int? = null)

/** 八项传感器之一。value 为 null 时界面只显示名称。 */
data class SensorField(val name: String, val value: String? = null, val unit: String? = null)

/** 姿态角，单位度；null 表示无有效数据。 */
data class Attitude(val pitchDeg: Double? = null, val rollDeg: Double? = null, val yawDeg: Double? = null)

/** 整机工作状态，未接入设备时一律按待接入处理。 */
enum class MachineStatus(val label: String) {
    RUNNING("正常运行"),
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

    /** 八项传感器名称，顺序固定。 */
    val SENSOR_NAMES: List<String> = listOf(
        "机身前距离",
        "机身后距离",
        "气压",
        "液压",
        "温度",
        "湿度",
        "24V电源温度",
        "48V电源温度",
    )

    /** 八项传感器，初始值全部为空。 */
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

    /** 抬降速度上限，转每分。 */
    const val SPEED_MAX = 70.0

    /** 速度步长，转每分。 */
    const val SPEED_STEP = 5.0

    /** 默认抬降速度，转每分；每次打开上位机都回到这个值。 */
    const val DEFAULT_SPEED_RPM = 30.0

    /** 每转行程，米；无位置反馈时用它估算行程，占位值，需按实际丝杠导程标定。 */
    const val DISTANCE_PER_REV_M = 0.004

    // 一根轴的行程上限：两个机身 200 mm，毛刷与刮条 300 mm。
    fun distanceMax(axis: LiftAxis): Double = when (axis) {
        LiftAxis.BODY_FRONT, LiftAxis.BODY_REAR -> DISTANCE_MAX_BODY
        LiftAxis.BRUSH, LiftAxis.STRIP -> DISTANCE_MAX_BRUSH
    }

    // 解析距离输入，语法非法返回 null。
    fun parseDistance(text: String): Double? = parseValue(text)

    // 解析速度输入，语法非法返回 null。
    fun parseSpeed(text: String): Double? = parseValue(text)

    // 距离是否在该轴允许范围内。
    fun distanceValid(axis: LiftAxis, value: Double?): Boolean =
        value != null && value.isFinite() && value in 0.0..distanceMax(axis)

    // 速度是否在允许范围内。
    fun speedValid(value: Double?): Boolean = value != null && value.isFinite() && value in 0.0..SPEED_MAX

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
