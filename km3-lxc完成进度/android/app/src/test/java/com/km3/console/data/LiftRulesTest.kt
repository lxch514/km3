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
    fun distanceLimitFollowsAxis() {
        assertTrue(LiftRules.distanceValid(LiftAxis.BODY_FRONT, 0.0))
        assertTrue(LiftRules.distanceValid(LiftAxis.BODY_FRONT, 0.2))
        assertTrue(LiftRules.distanceValid(LiftAxis.BRUSH, 0.3))
        assertTrue(LiftRules.distanceValid(LiftAxis.STRIP, LiftRules.parseDistance("0.3")))
        assertFalse(LiftRules.distanceValid(LiftAxis.BODY_FRONT, 0.21))
        assertFalse(LiftRules.distanceValid(LiftAxis.BRUSH, LiftRules.parseDistance("0.34")))
        assertFalse(LiftRules.distanceValid(LiftAxis.BRUSH, -0.01))
        assertFalse(LiftRules.distanceValid(LiftAxis.BRUSH, Double.NaN))
        assertFalse(LiftRules.distanceValid(LiftAxis.BRUSH, null))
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
    fun speedInputRangeIsThreeHundredToTwoThousand() {
        assertTrue(LiftRules.speedValid(300.0))
        assertTrue(LiftRules.speedValid(1000.0))
        assertTrue(LiftRules.speedValid(2000.0))
        assertTrue(LiftRules.speedValid(LiftRules.parseSpeed("1500")))
        assertFalse(LiftRules.speedValid(299.9))
        assertFalse(LiftRules.speedValid(2000.1))
        assertFalse(LiftRules.speedValid(0.0))
        assertFalse(LiftRules.speedValid(-10.0))
        assertFalse(LiftRules.speedValid(null))
    }

    // 滑轨吸附到 200 的整数倍，两端放宽到 500 / 2000，默认的 1000 正好落在格子上。
    @Test
    fun sliderSnapsToTwoHundredSteps() {
        assertEquals(500.0, LiftRules.snapSpeed(500.0), 1e-9)
        assertEquals(500.0, LiftRules.snapSpeed(540.0), 1e-9)
        assertEquals(600.0, LiftRules.snapSpeed(660.0), 1e-9)
        assertEquals(1000.0, LiftRules.snapSpeed(1010.0), 1e-9)
        assertEquals(1000.0, LiftRules.snapSpeed(1000.0), 1e-9)
        assertEquals(2000.0, LiftRules.snapSpeed(1950.0), 1e-9)
        assertEquals(2000.0, LiftRules.snapSpeed(2000.0), 1e-9)
        assertEquals(500.0, LiftRules.snapSpeed(0.0), 1e-9)
        assertEquals(2000.0, LiftRules.snapSpeed(5000.0), 1e-9)
    }

    // 同一个转每分，机身与毛刷的毫米每秒不同：机身 4 mm/转，毛刷 113.04/36 = 3.14 mm/转。
    @Test
    fun speedConversionFollowsAxisGearbox() {
        assertEquals(4.0, LiftRules.mmPerMotorRev(LiftAxis.BODY_FRONT), 1e-9)
        assertEquals(4.0, LiftRules.mmPerMotorRev(LiftAxis.BODY_REAR), 1e-9)
        assertEquals(3.14, LiftRules.mmPerMotorRev(LiftAxis.BRUSH), 1e-9)
        assertEquals(3.14, LiftRules.mmPerMotorRev(LiftAxis.STRIP), 1e-9)
        // 1000 rpm 默认速度：机身 66.7 mm/s，毛刷 52.3 mm/s。
        assertEquals(66.67, LiftRules.speedMmS(LiftAxis.BODY_FRONT, 1000.0), 0.01)
        assertEquals(52.33, LiftRules.speedMmS(LiftAxis.BRUSH, 1000.0), 0.01)
        // 反算回转速，来回一致。
        assertEquals(1000.0, LiftRules.rpmFromMmS(LiftAxis.BRUSH, LiftRules.speedMmS(LiftAxis.BRUSH, 1000.0)), 1e-6)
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
