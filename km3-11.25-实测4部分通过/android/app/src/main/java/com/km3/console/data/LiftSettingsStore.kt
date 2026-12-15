/**
 * @file LiftSettingsStore.kt
 * @brief 四组抬降的距离与速度设定，按设备存在本机。
 * @hardware H30、G30 遥控器，Android
 * @note 键里带设备标识，换设备不串值；距离可不设置，速度缺省 30 RPM。
 */
package com.km3.console.data

import android.content.Context

/** 距离未设置时写入的哨兵值，读到负数一律视为不设置。 */
private const val DISTANCE_UNSET = -1f

/** 一组抬降的本地设定：距离单位米、可空表示不设置，速度单位转每分。 */
data class LiftSetting(val distanceM: Double?, val speedRpm: Double)

/** 用 SharedPreferences 存抬降设定，与辅助线一样不引入额外依赖。 */
class LiftSettingsStore(context: Context) {

    private val preferences =
        context.applicationContext.getSharedPreferences("km3-lift-settings", Context.MODE_PRIVATE)

    // 键里带设备标识长度，避免设备名与分组名拼出歧义。
    private fun key(deviceId: String, axis: LiftAxis, field: String) =
        "${deviceId.length}:$deviceId:${axis.name}:$field"

    // 读四组设定：速度每次打开都回到默认 30 RPM，距离按本组行程裁剪，距离哨兵视为不设置。
    fun load(deviceId: String): Map<LiftAxis, LiftSetting> = LiftAxis.values().associateWith { axis ->
        val distance = preferences.getFloat(key(deviceId, axis, "distance"), DISTANCE_UNSET).toDouble()
        LiftSetting(
            distanceM = if (distance <= 0.0) null else distance.coerceAtMost(LiftRules.distanceMax(axis)),
            // 速度只能现场按键调，不沿用上次的值，免得上电就按旧速度动作。
            speedRpm = LiftRules.DEFAULT_SPEED_RPM,
        )
    }

    // 写四组设定，不设置的距离写哨兵。
    fun save(deviceId: String, settings: Map<LiftAxis, LiftSetting>) {
        val editor = preferences.edit()
        settings.forEach { (axis, setting) ->
            editor.putFloat(key(deviceId, axis, "distance"), setting.distanceM?.toFloat() ?: DISTANCE_UNSET)
            editor.putFloat(key(deviceId, axis, "speed"), setting.speedRpm.toFloat())
        }
        editor.apply()
    }
}
