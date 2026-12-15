/**
 * @file LiftFeedback.kt
 * @brief 把设备上报的抬降实测值转成四组界面反馈，无有效数据一律留 null。
 * @hardware H30、G30 遥控器，Android
 * @note 只读 measured.* 且要求 validity 为 VALIDITY_VALID，任何缺项都不补值。
 */
package com.km3.console.data

/** 抬降实测反馈的解析，设定值不在这里合并。 */
object LiftFeedback {

    // 每组取该组第一个有上报的目标，转成一条界面反馈。
    fun channels(
        snapshot: DeviceSnapshot?,
        targets: Map<LiftAxis, List<String>>,
    ): List<LiftChannel> = LiftAxis.values().map { axis ->
        val state = targets[axis].orEmpty().firstNotNullOfOrNull { targetId ->
            snapshot?.targetStates?.firstOrNull { it.targetId == targetId }
        }
        val positionMm = measured(state, "position_mm")
        val speedMps = measured(state, "speed_mps")
        val counts = measured(state, "position_counts")
        LiftChannel(
            axis = axis,
            // 设定值由界面另行合并，这两个字段不是反馈。
            distanceM = 0.0,
            speedRpm = 0.0,
            currentSpeed = speedMps?.let { rpmOf(axis, it) },
            currentHeight = positionMm?.let { LiftRig.EXTEND_SIGN * it / 1000.0 },
            // 圈数只有毛刷与刮条有外部编码器，其余组恒为 null。
            currentTurns = turns(axis, counts),
        )
    }

    // 编码器计数换成输出圈数，没有编码器的组不出值。
    private fun turns(axis: LiftAxis, counts: Double?): Double? =
        if (LiftRig.hasEncoder(axis)) counts?.div(LiftRig.ENCODER_COUNTS_PER_REV) else null

    // 取一项实测值，字段未声明有效或整体状态无效都返回 null。
    private fun measured(state: TargetState?, field: String): Double? {
        if (state == null) return null
        if (state.validity != VALIDITY_VALID) return null
        if ("measured.$field" !in state.validFields) return null
        return state.measured[field]?.toDoubleOrNull()?.takeIf { it.isFinite() }
    }

    // 米每秒换算成电机转速：先换成本组的毫米每秒，再按每转行程折成转每分。
    private fun rpmOf(axis: LiftAxis, metersPerSecond: Double): Double =
        LiftRules.rpmFromMmS(axis, metersPerSecond * 1000.0)

    /** 设备上报的整体有效性标识。 */
    private const val VALIDITY_VALID = "VALIDITY_VALID"
}
