/**
 * @file HookCommand.kt
 * @brief 吊点命令模型与吊点/陀螺仪目标的解析、可用判定。
 * @hardware H30、G30 遥控器，Android；吊点 IM57EC20（CANopen，can1 1 Mbps）
 * @note 吊点只认绝对原始步数 position_steps，不做增量，也不换算毫米或角度。
 */
package com.km3.console.data

/** 下发给设备的一条吊点命令。 */
sealed interface HookCommand {

    /** 该命令作用的目标。 */
    val targetId: String

    /** 绝对目标步数，取值范围只认设备能力表下发的值。 */
    data class Move(override val targetId: String, val steps: Int) : HookCommand

    /** 吊点停止，走设备独立停止邮箱。 */
    data class Stop(override val targetId: String) : HookCommand
}

/** 吊点与陀螺仪在能力表里的识别方式：只按设备声明的类别认，不猜型号名。 */
object HookTargets {

    /** 吊点类别标识。 */
    const val KIND_SUSPENSION = "suspension"

    /** 陀螺仪类别标识。 */
    const val KIND_IMU = "imu"

    /** 吊点绝对位置命令。 */
    const val MOVE = "suspension.set_position"

    /** 实例停止命令。 */
    const val STOP = "motion.stop"

    // 同类目标出现多个时返回空：宁可不动，也不猜哪一个是吊点。
    fun suspension(targets: List<TargetCapability>): TargetCapability? =
        targets.singleOrNull { it.kind == KIND_SUSPENSION }

    fun imu(targets: List<TargetCapability>): TargetCapability? =
        targets.singleOrNull { it.kind == KIND_IMU }

    // 位置与停止两条能力都在、且当前可用，才允许下发。
    fun movable(target: TargetCapability?): Boolean = target != null && target.available &&
        MOVE in target.commands && STOP in target.commands
}
