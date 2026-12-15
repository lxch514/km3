package com.km3.console.data

/** Device capability facts only: model names and absent metadata never supply defaults. */
object TargetControlPolicy {
    val formCommands = setOf("thruster.set_output", "climb.set_velocity", "lift.set_position", "relay.set_channel")

    fun positionRanges(target: TargetCapability): Map<String, ControlRange> = listOf("mm", "deg")
        .filter { "lift.set_position" in target.commands && it in target.positionUnits }
        .mapNotNull { unit ->
            // More than one range for one unit is ambiguous; fail closed.
            target.ranges.filter { it.parameter == "position" && it.unit == unit }.singleOrNull()
                ?.takeIf { it.minValue.isFinite() && it.maxValue.isFinite() && it.minValue <= it.maxValue }
                ?.let { unit to it }
        }.toMap()

    fun relayChannels(target: TargetCapability): List<Int> = target.channels.takeIf {
        "relay.set_channel" in target.commands && it.all { channel -> channel in 1..255 } &&
            it.distinct().size == it.size
    }.orEmpty()

    /** 吊点可用行程，单位原始步数；设备没声明或声明得含糊就返回 null，界面据此不动。 */
    fun suspensionRange(target: TargetCapability): IntRange? {
        if ("suspension.set_position" !in target.commands) return null
        // 同一参数同一单位出现多条视为含糊，宁可不动。
        val range = target.ranges.filter { it.parameter == "position_steps" && it.unit == "steps" }
            .singleOrNull() ?: return null
        if (!range.minValue.isFinite() || !range.maxValue.isFinite()) return null
        if (range.minValue > range.maxValue) return null
        val low = integral(range.minValue) ?: return null
        val high = integral(range.maxValue) ?: return null
        if (low < Int.MIN_VALUE || high > Int.MAX_VALUE) return null
        return low.toInt()..high.toInt()
    }

    // 原始步数只接受整数；带小数的范围说明这一路不是步数语义。
    private fun integral(value: Double): Long? =
        value.toLong().takeIf { it.toDouble() == value }

    fun visibleCommands(target: TargetCapability): Set<String> = target.commands.intersect(formCommands)
        .filter { when (it) {
            "relay.set_channel" -> relayChannels(target).isNotEmpty()
            "lift.set_position" -> positionRanges(target).isNotEmpty()
            else -> true
        } }.toSet()

    /** Rechecked at dispatch, so a form opened before a capability change cannot bypass it. */
    fun validate(target: TargetCapability, type: String, params: Map<String, String>) {
        when (type) {
            "lift.set_position" -> {
                val range = positionRanges(target)[params["unit"]] ?: error("目标未声明此位置单位或范围")
                val position = params["position"]?.toDoubleOrNull()
                require(position != null && position.isFinite() && position >= range.minValue && position <= range.maxValue) {
                    "位置超出目标声明范围"
                }
            }
            "relay.set_channel" -> require(params["channel"]?.toIntOrNull() in relayChannels(target)) {
                "目标未配置此继电器通道"
            }
            "suspension.set_position" -> {
                val range = suspensionRange(target) ?: error("目标未声明吊点步数范围")
                val text = params["position_steps"].orEmpty()
                require(text.matches(Regex("-?[0-9]{1,10}"))) { "吊点目标必须是整数步" }
                val steps = text.toIntOrNull() ?: error("吊点目标超出 32 位整数")
                require(steps in range) { "吊点目标超出设备声明范围" }
            }
            "brush.set_enabled" -> require(target.deprecatedBrushChannel?.let { it in target.channels } == true) {
                "目标未配置兼容毛刷通道"
            }
        }
    }
}
