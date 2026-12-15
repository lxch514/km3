/**
 * @file LiftRig.kt
 * @brief 抬降四组各两台镜像电机的节点、CAN 标识、设备 target 与方向约定。
 * @hardware H30、G30 遥控器，Android
 * @note 一台抬降组必须两台电机同时动作；target 现为占位，现场按设备 runtime_id 对齐。
 * @note 前后机身另有 P65MAX-S 关节组，只承担使能与失能，不参与位置命令。
 */
package com.km3.console.data

/** 一台电机的物理位置：所在控制节点与 CAN 标识。 */
data class LiftMotorRef(val nodeId: Int, val canId: String)

/** 抬降机械与命令的固定映射，改这里就是改整车接线。 */
object LiftRig {

    /**
     * 伸出对应的位置符号，全工程唯一翻转点。
     * 现按统一标准实现：node1、node4 为负时伸出；现场实测方向相反就把这里改成 -1。
     */
    const val EXTEND_SIGN: Int = 1

    /** 四组各两台镜像电机，同组必须同时动作。 */
    val MOTORS: Map<LiftAxis, List<LiftMotorRef>> = mapOf(
        LiftAxis.BODY_FRONT to listOf(
            LiftMotorRef(nodeId = 1, canId = "0x06"),
            LiftMotorRef(nodeId = 2, canId = "0x07"),
        ),
        LiftAxis.BODY_REAR to listOf(
            LiftMotorRef(nodeId = 3, canId = "0x08"),
            LiftMotorRef(nodeId = 4, canId = "0x09"),
        ),
        LiftAxis.STRIP to listOf(
            LiftMotorRef(nodeId = 1, canId = "0x141"),
            LiftMotorRef(nodeId = 2, canId = "0x142"),
        ),
        LiftAxis.BRUSH to listOf(
            LiftMotorRef(nodeId = 3, canId = "0x143"),
            LiftMotorRef(nodeId = 4, canId = "0x144"),
        ),
    )

    /**
     * 四组的设备 target_id，必须是设备 device.json 里该实例的 runtime_id。
     * 当前为占位：现场按设备 runtime_id 对齐；未匹配上时按未接入处理，一条命令都不发。
     */
    val TARGET_IDS: Map<LiftAxis, List<String>> = mapOf(
        LiftAxis.BODY_FRONT to listOf("lift.front_left", "lift.front_right"),
        LiftAxis.BODY_REAR to listOf("lift.rear_left", "lift.rear_right"),
        LiftAxis.STRIP to listOf("lift.strip_left", "lift.strip_right"),
        LiftAxis.BRUSH to listOf("lift.brush_left", "lift.brush_right"),
    )

    /**
     * 前后机身各自的关节使能组，对应 P65MAX-S 的 CAN FD 关节号 1..4。
     * 与位置命令是两套实例：机身位置仍走 PMP4010 推杆，使能/失能只作用于关节。
     */
    val POWER_TARGET_IDS: Map<LiftAxis, List<String>> = mapOf(
        LiftAxis.BODY_FRONT to listOf("lift.joint_front_left", "lift.joint_front_right"),
        LiftAxis.BODY_REAR to listOf("lift.joint_rear_left", "lift.joint_rear_right"),
    )

    /** 位置命令使用的单位；PMP4010 只有毫米，真实单位仍以设备能力为准。 */
    @Suppress("UNUSED_PARAMETER")
    fun unitOf(axis: LiftAxis): String = "mm"

    /**
     * 外部编码器每输出转的计数值，必须与设备 device.json 的
     * encoder_counts_per_output_rev 一致，改一处就要改两处。
     */
    const val ENCODER_COUNTS_PER_REV = 131072.0

    /** 只有毛刷与刮条的抬降电机装了外部编码器，机身两组没有圈数。 */
    fun hasEncoder(axis: LiftAxis): Boolean = axis == LiftAxis.BRUSH || axis == LiftAxis.STRIP
}
