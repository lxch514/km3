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
            "brush.set_enabled" -> require(target.deprecatedBrushChannel?.let { it in target.channels } == true) {
                "目标未配置兼容毛刷通道"
            }
        }
    }
}
