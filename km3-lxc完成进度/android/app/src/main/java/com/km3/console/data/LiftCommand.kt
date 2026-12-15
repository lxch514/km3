/**
 * @file LiftCommand.kt
 * @brief 抬降的命令模型、目标解析与「一次长推只发一条绝对位置、松手发停止」的发送闸门。
 * @hardware H30、G30 遥控器，Android
 * @note 纯 Kotlin，不引用 Android；不做增量位置流，设备同一时刻只允许一条在途位置命令。
 * @note 终点由规划器按本次增量算好；不设增量时走该方向的设备端点，松手即停。
 */
package com.km3.console.data

import kotlin.math.abs

/** 抬降下发给设备的一条命令。 */
sealed interface LiftCommand {

    /** 该命令作用的目标。 */
    val targetId: String

    /** 绝对位置命令，单位由 unit 给出；速度单位毫米每秒，随命令一起下发。 */
    data class Move(
        override val targetId: String,
        val positionMm: Double,
        val unit: String,
        val speedMmS: Double = 0.0,
    ) : LiftCommand

    /** 单轴停止命令，设备按实例配置的速度曲线自行减速。 */
    data class Stop(override val targetId: String) : LiftCommand

    /** 关节使能/失能；失能即断电松轴，没有保持力矩，不能当停止用。 */
    data class SetEnabled(override val targetId: String, val enabled: Boolean) : LiftCommand
}

/** 目标能力的筛选与可动作判定，缺一条就整组不动。 */
object LiftTargets {

    /** 只保留本组声明过、且真的声明了位置命令的目标。 */
    fun resolve(axis: LiftAxis, targets: List<TargetCapability>): List<TargetCapability> {
        val wanted = LiftRig.TARGET_IDS[axis].orEmpty()
        return targets.filter { it.targetId in wanted && "lift.set_position" in it.commands }
    }

    // 每个目标都同时声明位置与停止、且当前可用，才允许动作。
    fun movable(list: List<TargetCapability>): Boolean = list.isNotEmpty() && list.all {
        it.available && "lift.set_position" in it.commands && "motion.stop" in it.commands
    }

    /** 只保留本组声明过、且真的声明了使能能力的目标。 */
    fun resolvePower(axis: LiftAxis, targets: List<TargetCapability>): List<TargetCapability> {
        val wanted = LiftRig.POWER_TARGET_IDS[axis].orEmpty()
        return targets.filter { it.targetId in wanted && "lift.set_enabled" in it.commands }
    }

    // 使能是维护动作：只要求整组都声明了这条能力，不看行程是否可用。
    fun powerable(list: List<TargetCapability>): Boolean =
        list.isNotEmpty() && list.all { "lift.set_enabled" in it.commands }

    // 取该目标的逻辑行程，单位毫米，已按 EXTEND_SIGN 归一到「伸出为正」。
    fun logicalRange(target: TargetCapability): ClosedFloatingPointRange<Double>? {
        val range = TargetControlPolicy.positionRanges(target)["mm"] ?: return null
        val one = LiftRig.EXTEND_SIGN * range.minValue
        val other = LiftRig.EXTEND_SIGN * range.maxValue
        return minOf(one, other)..maxOf(one, other)
    }
}

/** 单轴的发送闸门：决定这一拍要不要发命令，发什么，并记住本轮是否已在途。 */
class LiftAxisGate {

    /** 本轮是否已经下发过位置命令。 */
    private var engaged = false

    /** 每个 target 上一次下发的位置，用来抑制重复命令。 */
    private val lastMm = mutableMapOf<String, Double>()

    // 按规划结果决定这一拍的命令；targets 为空或不该动时返回空表。
    // 逻辑行程上下限只用来把目标夹进设备行程，取不到时按规划值原样下发。
    // 遥控回调与看门狗在不同线程，方法加锁，状态只有一份。
    @Synchronized
    fun plan(
        motion: LiftMotion,
        axis: LiftAxis,
        logicalMinMm: Double,
        logicalMaxMm: Double,
        targets: List<String>,
        unit: String,
        sign: Int = LiftRig.EXTEND_SIGN,
    ): List<LiftCommand> {
        if (targets.isEmpty()) return emptyList()

        // 没速度或已回中/到点：只要之前在动就发停止，并清空本轮状态。
        if (motion.speedRpm <= 0.0 || motion.direction == LiftDirection.HOLD) {
            return disengage(targets)
        }

        // 没设本次增量又取不到行程端点时不敢发绝对位置；已经在动就先停下来。
        val stepTarget = motion.targetM?.let { it * 1000.0 }
        if (stepTarget == null && logicalMaxMm <= logicalMinMm) {
            return disengage(targets)
        }

        // 设了本次增量走算好的终点，没设就一路顶到该方向的机械端点。
        // 端点是按「离零点更远的一头」认的：行程范围写成 0..250 还是 -250..0 都能对上。
        val (retractEnd, extendEnd) = if (abs(logicalMinMm) <= abs(logicalMaxMm)) {
            logicalMinMm to logicalMaxMm
        } else {
            logicalMaxMm to logicalMinMm
        }
        val wanted = stepTarget
            ?: if (motion.direction == LiftDirection.EXTEND) extendEnd else retractEnd
        // 设备行程已知就夹进去，免得把越界目标发出去。
        val bounded = if (logicalMaxMm > logicalMinMm) {
            wanted.coerceIn(logicalMinMm, logicalMaxMm)
        } else {
            wanted
        }
        // 逻辑值还原成设备原始毫米；sign 为 1 时就是原值。
        val rawTarget = sign * bounded

        val moved = targets.any { lastMm[it]?.let { previous -> abs(rawTarget - previous) > RESEND_MM } ?: true }
        if (engaged && !moved) return emptyList()

        engaged = true
        targets.forEach { lastMm[it] = rawTarget }
        // 速度按本组的转每分换算成毫米每秒，设备端按这个值走轮廓速度。
        val speedMmS = LiftRules.speedMmS(axis, motion.speedRpm)
        return targets.map { LiftCommand.Move(it, rawTarget, unit, speedMmS) }
    }

    // 本轮只要发过位置命令就补一条停止；断链、退后台与摇杆回正都走这里。
    @Synchronized
    fun disengage(targets: List<String>): List<LiftCommand> {
        if (!engaged) return emptyList()
        engaged = false
        lastMm.clear()
        return targets.map { LiftCommand.Stop(it) }
    }

    private companion object {
        /** 同一次长推内允许的重复下发阈值，毫米。 */
        const val RESEND_MM = 1.0
    }
}
