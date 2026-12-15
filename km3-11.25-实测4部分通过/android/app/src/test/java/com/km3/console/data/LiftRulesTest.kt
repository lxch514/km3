/**
 * @file LiftRulesTest.kt
 * @brief 抬降距离与速度输入的解析及越界判定测试。
 * @hardware 无，JVM 单测
 * @note 范围与步长取自任务书的演示区间。
 */
package com.km3.console.data

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class LiftRulesTest {

    @Test
    fun distanceTextParsesToNumber() {
        assertEquals(0.5, LiftRules.parseDistance("0.5")!!, 1e-9)
        assertEquals(0.25, LiftRules.parseDistance(" 0.25 ")!!, 1e-9)
        assertEquals(0.0, LiftRules.parseDistance("0")!!, 1e-9)
        assertNull(LiftRules.parseDistance("abc"))
        assertNull(LiftRules.parseDistance(""))
        assertNull(LiftRules.parseDistance("   "))
        assertNull(LiftRules.parseDistance("NaN"))
    }

    @Test
    fun distanceRangeIsHalfMetre() {
        assertTrue(LiftRules.distanceValid(0.0))
        assertTrue(LiftRules.distanceValid(0.5))
        assertTrue(LiftRules.distanceValid(LiftRules.parseDistance("0.5")))
        assertFalse(LiftRules.distanceValid(0.51))
        assertFalse(LiftRules.distanceValid(LiftRules.parseDistance("0.51")))
        assertFalse(LiftRules.distanceValid(-0.01))
        assertFalse(LiftRules.distanceValid(Double.NaN))
        assertFalse(LiftRules.distanceValid(null))
    }

    @Test
    fun speedTextParsesToNumber() {
        assertEquals(1200.0, LiftRules.parseSpeed("1200")!!, 1e-9)
        assertEquals(10.0, LiftRules.parseSpeed(" 10 ")!!, 1e-9)
        assertNull(LiftRules.parseSpeed("abc"))
        assertNull(LiftRules.parseSpeed(""))
        assertNull(LiftRules.parseSpeed("Infinity"))
    }

    @Test
    fun speedRangeIsThreeHundredRpm() {
        assertTrue(LiftRules.speedValid(0.0))
        assertTrue(LiftRules.speedValid(300.0))
        assertTrue(LiftRules.speedValid(LiftRules.parseSpeed("290")))
        assertFalse(LiftRules.speedValid(300.1))
        assertFalse(LiftRules.speedValid(LiftRules.parseSpeed("301")))
        assertFalse(LiftRules.speedValid(-10.0))
        assertFalse(LiftRules.speedValid(null))
    }

    @Test
    fun unavailableSourceKeepsEveryFieldEmpty() {
        val snapshot = UnavailableStateSource.state.value
        assertEquals(8, snapshot.sensors.size)
        assertTrue(snapshot.sensors.all { it.value == null && it.unit == null })
        assertEquals("机身前距离", snapshot.sensors.first().name)
        assertNull(snapshot.climber.rpm)
        assertNull(snapshot.thruster.throttle)
        assertEquals(BrushDirection.UNKNOWN, snapshot.brush.direction)
        assertNull(snapshot.attitude.pitchDeg)
        assertEquals(4, snapshot.lift.size)
        assertNull(snapshot.lift.first().currentHeight)
    }
}
