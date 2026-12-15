/**
 * @file HookFeedback.kt
 * @brief 吊点浮层读数：陀螺仪三轴姿态、吊点当前步数与两侧在线状态。
 * @hardware H30、G30 遥控器，Android；陀螺仪 WTGAHRS02A（0x65，Modbus RTU 9600 8N1），吊点 IM57EC20（CANopen 0x16）
 * @note 设备侧姿态以弧度上报，这里只换单位；坐标系与安装方向不在本层解释。
 */
package com.km3.console.data

import kotlin.math.PI

/** 吊点浮层一屏所需的全部读数；没有有效采样时对应项为 null，界面留空不补零。 */
data class HookTelemetry(
    val attitude: Attitude = Attitude(),
    val positionSteps: Int? = null,
    val suspensionOnline: Boolean = false,
    val imuOnline: Boolean = false,
    /** 姿态不可用的原因；可用时为空串。 */
    val note: String = "",
)

/** 陀螺仪姿态与吊点步数的解析，命令与设定不在这里合并。 */
object HookFeedback {

    private const val RAD_TO_DEG = 180.0 / PI
    private const val VALIDITY_VALID = "VALIDITY_VALID"

    // 读一份状态：先按类别找目标，再取该目标的实测字段，缺一项就留空。
    fun read(snapshot: DeviceSnapshot?): HookTelemetry {
        if (snapshot == null) return HookTelemetry()
        val imu = HookTargets.imu(snapshot.targets)
        val suspension = HookTargets.suspension(snapshot.targets)
        val imuState = imu?.let { target -> snapshot.targetStates.firstOrNull { it.targetId == target.targetId } }
        val suspensionState = suspension?.let { target ->
            snapshot.targetStates.firstOrNull { it.targetId == target.targetId }
        }
        val attitude = attitudeOf(imuState)
        val steps = measuredText(suspensionState, "position_counts")?.toIntOrNull()
        val anyAngle = attitude.pitchDeg != null || attitude.rollDeg != null || attitude.yawDeg != null
        return HookTelemetry(
            attitude = attitude,
            positionSteps = steps,
            suspensionOnline = suspension?.available == true,
            imuOnline = imu != null && imu.available && anyAngle,
            note = when {
                imu == null -> "陀螺仪未接入"
                !imu.available -> imu.reason.ifBlank { "陀螺仪未接入" }
                !anyAngle -> "姿态无有效数据"
                else -> ""
            },
        )
    }

    // 三轴姿态：设备按 roll、pitch、yaw 顺序各报一个弧度值，缺哪轴哪轴为空。
    private fun attitudeOf(state: TargetState?): Attitude {
        val roll = radians(state, "attitude_roll_rad")
        val pitch = radians(state, "attitude_pitch_rad")
        val yaw = radians(state, "attitude_yaw_rad")
        // 现场若发现安装方向使俯仰落在 roll 上，只改这三行的取值。
        return Attitude(
            pitchDeg = pitch,
            rollDeg = roll,
            yawDeg = yaw,
        )
    }

    // 取一项实测弧度并换算成度；字段未声明有效或整体状态无效都返回 null。
    private fun radians(state: TargetState?, field: String): Double? =
        measuredText(state, field)?.toDoubleOrNull()?.takeIf { it.isFinite() }?.let { it * RAD_TO_DEG }

    // 取一项实测原始文本，要求整体有效且该字段在有效字段表里。
    private fun measuredText(state: TargetState?, field: String): String? {
        if (state == null) return null
        if (state.validity != VALIDITY_VALID) return null
        if ("measured.$field" !in state.validFields) return null
        return state.measured[field]
    }
}
