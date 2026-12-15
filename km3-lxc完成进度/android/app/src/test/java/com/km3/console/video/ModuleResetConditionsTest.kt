/**
 * @file ModuleResetConditionsTest.kt
 * @brief 复位三条件的判定测试：油门门限、两个自锁档、毛刷中位。
 * @hardware 无，JVM 单测
 * @note 只驱动纯数据类，不涉及遥控源与发送队列。
 */
package com.km3.console.video

import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class ModuleResetConditionsTest {

    private fun conditions(
        throttle: Int? = 0,
        climbUp: Boolean = false,
        climbDown: Boolean = false,
        brushNeutral: Boolean = true,
    ) = ModuleResetConditions(throttle, climbUp, climbDown, brushNeutral)

    @Test
    fun allReset_satisfied() {
        assertTrue(conditions().satisfied)
    }

    @Test
    fun throttleAtThreshold_notReset() {
        // 门限本身不算回零，必须严格低于 100。
        assertFalse(conditions(throttle = RESET_THROTTLE_MAX).throttleReset)
        assertTrue(conditions(throttle = RESET_THROTTLE_MAX - 50).throttleReset)
    }

    @Test
    fun throttleMissing_notReset() {
        // 旋钮读不到时按未复位处理，宁可不恢复控制。
        assertFalse(conditions(throttle = null).throttleReset)
        assertFalse(conditions(throttle = null).satisfied)
    }

    @Test
    fun climbSwitchStillLatched_notReset() {
        assertFalse(conditions(climbUp = true).climbReset)
        assertFalse(conditions(climbDown = true).climbReset)
        assertFalse(conditions(climbUp = true).satisfied)
    }

    @Test
    fun brushNotNeutral_notReset() {
        assertFalse(conditions(brushNeutral = false).satisfied)
    }

    @Test
    fun describe_keepsReadingsForLog() {
        // 日志行要能把"还差哪一项"写清楚，读不到油门时写 -1 而不是空。
        assertTrue(conditions(throttle = null, climbUp = true).describe().contains("油门=-1"))
        assertTrue(conditions(throttle = null, climbUp = true).describe().contains("上升=true"))
    }
}
