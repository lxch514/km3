/**
 * @file BrushFeedback.kt
 * @brief 把继电器逐路回读位图转成毛刷方向，回读短暂缺失时沿用上一次方向。
 * @hardware ZS-DI0-R-10A-10-R-485 继电器板，通道3＋5 吸合＝正转、通道4＋6 吸合＝反转
 * @note 只读 measured.output_bitmap 且要求 validity 为 VALIDITY_VALID；只有持续拿不到回读才报未接入。
 *       方向入口允许短时缺口沿用上一次；停止入口 allOff 只认新鲜回读，不做缺口兜底。
 */
package com.km3.console.data

import android.os.SystemClock
import com.km3.console.rc.RcChannels

/**
 * 毛刷实测反馈的解析，遥控档位不在这里合并。
 *
 * @param holdMs 回读不可用时沿用上一次方向的时长，用来抹掉换向过程中的瞬时缺口
 */
class BrushFeedback(private val holdMs: Long = DEFAULT_HOLD_MS) {

    private var lastDirection = BrushDirection.UNKNOWN
    private var lastKnownAtMs = 0L

    // 方向只认继电器回读：读到就更新；读不到先沿用上一次，超过 holdMs 才回落“未接入”。
    fun direction(targets: List<TargetState>, nowMs: Long = SystemClock.elapsedRealtime()): BrushDirection {
        val state = targets.firstOrNull { it.targetId == BRUSH_TARGET_ID }
        // 明确故障不能被短时缺失兜底掩盖，立即清掉上一次方向。
        if (state?.validity == VALIDITY_FAULT) return settle(BrushDirection.UNKNOWN, nowMs)
        val bitmap = state?.let { measuredBitmap(it) }
        if (state?.validity == VALIDITY_VALID &&
            "measured.$OUTPUT_BITMAP" in state.validFields && bitmap == null) {
            return settle(BrushDirection.UNKNOWN, nowMs)
        }
        if (bitmap == null) {
            // 换向过程的一两个样本缺口不该把状态翻成“未接入”，持续拿不到才是继电器没接上。
            if (lastKnownAtMs != 0L && nowMs - lastKnownAtMs <= holdMs) return lastDirection
            return settle(BrushDirection.UNKNOWN, nowMs)
        }
        val brushOutputs = bitmap and RcChannels.BRUSH_OUTPUT_MASK
        val direction = when {
            // 停止必须有十路全部断开的证据；半组或交叉吸合一律未确认。
            bitmap == 0 -> BrushDirection.STOPPED
            brushOutputs == RcChannels.BRUSH_FORWARD_MASK -> BrushDirection.FORWARD
            brushOutputs == RcChannels.BRUSH_REVERSE_MASK -> BrushDirection.REVERSE
            else -> BrushDirection.UNKNOWN
        }
        return settle(direction, nowMs)
    }

    // 记下本次结论与时刻，供下一次缺口兜底。
    private fun settle(direction: BrushDirection, nowMs: Long): BrushDirection {
        lastDirection = direction
        lastKnownAtMs = nowMs
        return direction
    }

    /**
     * 十路全断的新鲜回读证据，给停止判据用：不回落到上一次方向。
     *
     * @return true 回读确认十路全断；false 回读里还有输出；null 没有可用回读，不能当已停
     */
    fun allOff(targets: List<TargetState>): Boolean? {
        val state = targets.firstOrNull { it.targetId == BRUSH_TARGET_ID } ?: return null
        val bitmap = measuredBitmap(state) ?: return null
        return bitmap == 0
    }

    // 只认有效的十路位图，负数或越界不作为方向证据。
    private fun measuredBitmap(state: TargetState): Int? {
        if (state.validity != VALIDITY_VALID) return null
        if ("measured.$OUTPUT_BITMAP" !in state.validFields) return null
        return state.measured[OUTPUT_BITMAP]?.toIntOrNull()?.takeIf { it in 0..1023 }
    }

    private companion object {
        /** 位图键名，与设备端下发的 measured.output_bitmap 一致。 */
        const val OUTPUT_BITMAP = "output_bitmap"

        /** 毛刷实例的运行标识，与 device.json 的 runtime_id 一致。 */
        const val BRUSH_TARGET_ID = "brush.main"

        /** 设备上报的整体有效性标识。 */
        const val VALIDITY_VALID = "VALIDITY_VALID"
        const val VALIDITY_FAULT = "VALIDITY_FAULT"

        /** 缺口兜底时长：换向过程只有几百毫秒，继电器掉线要能在一秒多内显示“未接入”。 */
        const val DEFAULT_HOLD_MS = 1500L
    }
}
