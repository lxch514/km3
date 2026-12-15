/**
 * @file ModuleStopLatchTest.kt
 * @brief L2 闸门的判定测试：按下 1950 全停并弹窗，再按一下回到 1050 才恢复。
 * @hardware 无，JVM 单测
 * @note 只驱动纯 Kotlin 闸门，不涉及遥控源、发送队列与界面。
 */
package com.km3.console.video

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class ModuleStopLatchTest {

    private fun reset() = ModuleResetConditions(0, false, false, true)

    private fun running() = ModuleResetConditions(1200, false, false, true)

    @Test
    fun press_stopsAndShowsDialog() {
        val latch = ModuleStopLatch()
        assertEquals(StopLatchAction.ENTERED, latch.update(true, reset()))
        assertTrue(latch.stopped)
    }

    @Test
    fun holdingKey_doesNotRepeat() {
        val latch = ModuleStopLatch()
        latch.update(true, reset())
        // 按住不放（现场实测能按住十几秒）不算第二次按键。
        repeat(5) { assertEquals(StopLatchAction.NONE, latch.update(true, reset())) }
        assertTrue(latch.stopped)
    }

    @Test
    fun secondPress_afterReset_resumes() {
        val latch = ModuleStopLatch()
        latch.update(true, running())
        // L2 平时停在 1050：再按一下就是回到 1050，恢复控制。
        assertEquals(StopLatchAction.RESUMED, latch.update(false, reset()))
        assertFalse(latch.stopped)
    }

    @Test
    fun secondPress_notReset_refusedAndKeepsStopped() {
        val latch = ModuleStopLatch()
        latch.update(true, running())
        assertEquals(StopLatchAction.REFUSED, latch.update(false, running()))
        assertTrue(latch.stopped)
    }

    @Test
    fun refused_thenResetAndPressAgain_resumes() {
        val latch = ModuleStopLatch()
        latch.update(true, running())
        assertEquals(StopLatchAction.REFUSED, latch.update(false, running()))
        // 复位过程中不会自己恢复。
        assertEquals(StopLatchAction.NONE, latch.update(false, reset()))
        assertTrue(latch.stopped)
        // 复位完成后再按一下 L2 才恢复。
        latch.update(true, reset())
        assertEquals(StopLatchAction.RESUMED, latch.update(false, reset()))
        assertFalse(latch.stopped)
    }

    @Test
    fun secondPress_throttleMissing_refused() {
        val latch = ModuleStopLatch()
        latch.update(true, running())
        assertEquals(StopLatchAction.REFUSED, latch.update(false, ModuleResetConditions(null, false, false, true)))
        assertTrue(latch.stopped)
    }

    @Test
    fun secondPress_climbSwitchStillHeld_refused() {
        val latch = ModuleStopLatch()
        latch.update(true, running())
        assertEquals(StopLatchAction.REFUSED, latch.update(false, ModuleResetConditions(0, true, false, true)))
        latch.update(true, running())
        assertEquals(StopLatchAction.REFUSED, latch.update(false, ModuleResetConditions(0, false, true, true)))
        assertTrue(latch.stopped)
    }

    @Test
    fun secondPress_brushNotNeutral_refused() {
        val latch = ModuleStopLatch()
        latch.update(true, running())
        assertEquals(StopLatchAction.REFUSED, latch.update(false, ModuleResetConditions(0, false, false, false)))
        assertTrue(latch.stopped)
    }

    @Test
    fun afterResume_pressAgain_stopsAgain() {
        val latch = ModuleStopLatch()
        latch.update(true, running())
        latch.update(false, reset())
        assertFalse(latch.stopped)
        // 恢复之后可以再次按下全停，形成完整循环。
        assertEquals(StopLatchAction.ENTERED, latch.update(true, reset()))
        assertTrue(latch.stopped)
    }
}
