/**
 * @file LiftZero.kt
 * @brief 抬降四组的读零基准：把当前位置记成零点，之后读数都按这个基准折算。
 * @hardware H30、G30 遥控器，Android
 * @note 零点只影响界面读数，不改设备绝对位置，也不参与限位判定与摇杆规划。
 */
package com.km3.console.data

/** 一根轴的读零基准；距离单位米、圈数单位圈，圈数为空表示该组没有编码器。 */
data class LiftZero(val heightM: Double? = null, val turns: Double? = null)

/** 实测值与零点的折算，纯函数，界面与单测共用。 */
object LiftZeroing {

    // 当前距离减去零点，得到相对读零位置的行程。
    fun heightM(raw: Double?, zero: LiftZero?): Double? = shift(raw, zero?.heightM)

    // 编码器圈数减去零点，得到相对读零位置的圈数。
    fun turns(raw: Double?, zero: LiftZero?): Double? = shift(raw, zero?.turns)

    // 没记零点就按原始值读，没有实测值一律留空。
    private fun shift(raw: Double?, base: Double?): Double? = raw?.let { it - (base ?: 0.0) }
}
