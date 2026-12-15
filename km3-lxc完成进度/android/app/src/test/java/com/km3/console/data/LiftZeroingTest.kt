/**
 * @file LiftZeroingTest.kt
 * @brief 读零基准的折算：有零点按零点折算，没零点按原始值，没读数留空。
 * @hardware 无，JVM 单测
 * @note 只测纯函数，不依赖设备与 Android。
 */
package com.km3.console.data

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test

class LiftZeroingTest {

    @Test
    fun noZeroKeepsRawReadings() {
        assertEquals(0.12, LiftZeroing.heightM(0.12, null) ?: -1.0, 1e-9)
        assertEquals(3.5, LiftZeroing.turns(3.5, null) ?: -1.0, 1e-9)
    }

    @Test
    fun zeroSubtractsFromDistance() {
        val zero = LiftZero(heightM = 0.05, turns = 12.25)
        assertEquals(0.0, LiftZeroing.heightM(0.05, zero) ?: -1.0, 1e-9)
        // 走过 50 mm 就显示 50 mm，与设定值的增量语义一致。
        assertEquals(0.05, LiftZeroing.heightM(0.10, zero) ?: -1.0, 1e-9)
    }

    @Test
    fun zeroSubtractsFromTurns() {
        val zero = LiftZero(heightM = 0.05, turns = 12.25)
        assertEquals(0.0, LiftZeroing.turns(12.25, zero) ?: -1.0, 1e-9)
        assertEquals(1.0, LiftZeroing.turns(13.25, zero) ?: -1.0, 1e-9)
    }

    // 只记了其中一项时，另一项仍按原始值读。
    @Test
    fun partialZeroOnlyShiftsRecordedField() {
        val zero = LiftZero(heightM = 0.05, turns = null)
        assertEquals(0.0, LiftZeroing.heightM(0.05, zero) ?: -1.0, 1e-9)
        assertEquals(7.5, LiftZeroing.turns(7.5, zero) ?: -1.0, 1e-9)
    }

    @Test
    fun missingReadingStaysEmpty() {
        assertNull(LiftZeroing.heightM(null, LiftZero(heightM = 0.05, turns = 1.0)))
        assertNull(LiftZeroing.turns(null, LiftZero(heightM = 0.05, turns = 1.0)))
    }
}
