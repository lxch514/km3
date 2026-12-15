/**
 * @file LiftSettingsStore.kt
 * @brief 四组抬降的本次行程、速度与毛刷刮条的读零基准，按设备存在本机。
 * @hardware H30、G30 遥控器，Android
 * @note 键里带设备标识，换设备不串值；速度按界面单位给默认值，行程不设置时长推顶到端点。
 */
package com.km3.console.data

import android.content.Context

/** 未写入的数值哨兵，读到 NaN 视为没有这一项。 */
private const val VALUE_UNSET = Float.NaN

/**
 * 一组抬降的本地设定。
 *
 * @param stepM 本次运行要走的增量行程，米；为空表示不设置，长推摇杆一直走到端点
 * @param speedRpm 抬降速度，转每分
 */
data class LiftSetting(val stepM: Double?, val speedRpm: Double)

/** 用 SharedPreferences 存抬降设定与读零基准，与辅助线一样不引入额外依赖。 */
class LiftSettingsStore(context: Context) {

    private val preferences =
        context.applicationContext.getSharedPreferences("km3-lift-settings", Context.MODE_PRIVATE)

    // 键里带设备标识长度，避免设备名与分组名拼出歧义。
    private fun key(deviceId: String, axis: LiftAxis, field: String) =
        "${deviceId.length}:$deviceId:${axis.name}:$field"

    // 读四组设定：速度每次打开都回到默认值，行程按本组上限裁剪，非正数视为不设置。
    fun load(deviceId: String): Map<LiftAxis, LiftSetting> = LiftAxis.values().associateWith { axis ->
        val step = preferences.getFloat(key(deviceId, axis, "step"), VALUE_UNSET).toDouble()
        LiftSetting(
            stepM = if (step <= 0.0 || step.isNaN()) {
                null
            } else {
                step.coerceAtMost(LiftRules.distanceMax(axis))
            },
            // 速度只能现场按键调，不沿用上次的值，免得上电就按旧速度动作。
            speedRpm = LiftRules.rpmFromDisplay(axis, LiftRules.speedDisplayDefault(axis)),
        )
    }

    // 写四组设定，不设置的距离写负数。
    fun save(deviceId: String, settings: Map<LiftAxis, LiftSetting>) {
        val editor = preferences.edit()
        settings.forEach { (axis, setting) ->
            editor.putFloat(key(deviceId, axis, "step"), setting.stepM?.toFloat() ?: VALUE_UNSET)
            editor.putFloat(key(deviceId, axis, "speed"), setting.speedRpm.toFloat())
        }
        editor.apply()
    }

    // 读四组的读零基准，没记过的组不在表里。
    fun loadZeros(deviceId: String): Map<LiftAxis, LiftZero> = LiftAxis.values().mapNotNull { axis ->
        val height = preferences.getFloat(key(deviceId, axis, "zero_height"), VALUE_UNSET)
        val turns = preferences.getFloat(key(deviceId, axis, "zero_turns"), VALUE_UNSET)
        if (height.isNaN() && turns.isNaN()) {
            null
        } else {
            axis to LiftZero(
                heightM = if (height.isNaN()) null else height.toDouble(),
                turns = if (turns.isNaN()) null else turns.toDouble(),
            )
        }
    }.toMap()

    // 写一根轴的读零基准，传空表示撤销，回到设备原始读数。
    fun saveZero(deviceId: String, axis: LiftAxis, zero: LiftZero?) {
        val editor = preferences.edit()
        if (zero == null) {
            editor.remove(key(deviceId, axis, "zero_height"))
            editor.remove(key(deviceId, axis, "zero_turns"))
        } else {
            editor.putFloat(key(deviceId, axis, "zero_height"), zero.heightM?.toFloat() ?: VALUE_UNSET)
            editor.putFloat(key(deviceId, axis, "zero_turns"), zero.turns?.toFloat() ?: VALUE_UNSET)
        }
        editor.apply()
    }
}
