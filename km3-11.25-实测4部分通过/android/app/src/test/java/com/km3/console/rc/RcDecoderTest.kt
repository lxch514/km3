/**
 * @file RcDecoderTest.kt
 * @brief 档位去抖、旋钮标定、摇杆离中事件的解析测试。
 * @hardware 无，JVM 单测
 * @note 用固定通道数组驱动纯逻辑解码器。
 */
package com.km3.console.rc

import com.km3.console.data.BrushDirection
import com.km3.console.data.LiftAxis
import com.km3.console.data.LiftStick
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class RcDecoderTest {

    private fun channels(vararg values: Pair<Int, Int>): IntArray {
        val array = IntArray(RcChannels.CHANNEL_COUNT) { RcChannels.NEUTRAL }
        for ((channel, value) in values) array[RcChannels.index(channel)] = value
        return array
    }

    @Test
    fun firstFrameOnlyEstablishesBaseline() {
        val decoder = RcDecoder()
        val frame = decoder.decode(channels(RcChannels.CH_VIDEO to RcChannels.SWITCH_HIGH))
        assertTrue(frame.events.isEmpty())
        assertEquals(RcChannels.CHANNEL_COUNT, frame.raw.size)
    }

    @Test
    fun videoSwitchTogglesOncePerThrow() {
        val decoder = RcDecoder()
        decoder.decode(channels(RcChannels.CH_VIDEO to RcChannels.SWITCH_HIGH))
        assertTrue(decoder.decode(channels(RcChannels.CH_VIDEO to RcChannels.SWITCH_LOW)).events.isEmpty())
        val changed = decoder.decode(channels(RcChannels.CH_VIDEO to RcChannels.SWITCH_LOW))
        assertEquals(listOf(RcEvent.ToggleVideo), changed.events)
        assertTrue(decoder.decode(channels(RcChannels.CH_VIDEO to RcChannels.SWITCH_LOW)).events.isEmpty())
    }

    @Test
    fun midLevelLatchesWithoutAction() {
        val decoder = RcDecoder()
        decoder.decode(channels(RcChannels.CH_VIDEO to RcChannels.SWITCH_HIGH))
        repeat(3) {
            assertTrue(decoder.decode(channels(RcChannels.CH_VIDEO to RcChannels.NEUTRAL)).events.isEmpty())
        }
        var toggles = 0
        repeat(3) {
            toggles += decoder.decode(channels(RcChannels.CH_VIDEO to RcChannels.SWITCH_HIGH))
                .events.count { it == RcEvent.ToggleVideo }
        }
        assertEquals(1, toggles)
    }

    @Test
    fun highJitterIsNotAnEvent() {
        val decoder = RcDecoder()
        decoder.decode(channels(RcChannels.CH_VIDEO to 1900))
        for (raw in listOf(1850, 1810, 1900, 1850)) {
            assertTrue(decoder.decode(channels(RcChannels.CH_VIDEO to raw)).events.isEmpty())
        }
    }

    @Test
    fun throttleCoversFullKnobTravel() {
        val decoder = RcDecoder()
        assertEquals(0, decoder.decode(channels(RcChannels.CH_THROTTLE to RcChannels.SWITCH_LOW)).throttle)
        assertEquals(4000, decoder.decode(channels(RcChannels.CH_THROTTLE to RcChannels.NEUTRAL)).throttle)
        assertEquals(8000, decoder.decode(channels(RcChannels.CH_THROTTLE to RcChannels.SWITCH_HIGH)).throttle)
        assertNull(decoder.decode(channels(RcChannels.CH_THROTTLE to 2048)).throttle)
        assertNull(decoder.decode(channels(RcChannels.CH_THROTTLE to 1039)).throttle)
    }

    @Test
    fun climberSpeedCoversFullKnobTravel() {
        val decoder = RcDecoder()
        assertEquals(500, decoder.decode(channels(RcChannels.CH_CLIMBER_SPEED to RcChannels.SWITCH_LOW)).climberRpm)
        assertEquals(1750, decoder.decode(channels(RcChannels.CH_CLIMBER_SPEED to RcChannels.NEUTRAL)).climberRpm)
        assertEquals(3000, decoder.decode(channels(RcChannels.CH_CLIMBER_SPEED to RcChannels.SWITCH_HIGH)).climberRpm)
        assertNull(decoder.decode(channels(RcChannels.CH_CLIMBER_SPEED to 2048)).climberRpm)
    }

    @Test
    fun brushThreePositionsEachChangeOnce() {
        val decoder = RcDecoder()
        assertEquals(BrushDirection.STOPPED, decoder.decode(channels(RcChannels.CH_BRUSH to 1500)).brush)

        decoder.decode(channels(RcChannels.CH_BRUSH to 1950))
        val forward = decoder.decode(channels(RcChannels.CH_BRUSH to 1950))
        assertEquals(listOf(RcEvent.BrushChanged(BrushDirection.FORWARD)), forward.events)
        assertEquals(BrushDirection.FORWARD, forward.brush)

        decoder.decode(channels(RcChannels.CH_BRUSH to 1500))
        val stopped = decoder.decode(channels(RcChannels.CH_BRUSH to 1500))
        assertEquals(listOf(RcEvent.BrushChanged(BrushDirection.STOPPED)), stopped.events)
        assertEquals(BrushDirection.STOPPED, stopped.brush)

        decoder.decode(channels(RcChannels.CH_BRUSH to 1050))
        val reverse = decoder.decode(channels(RcChannels.CH_BRUSH to 1050))
        assertEquals(listOf(RcEvent.BrushChanged(BrushDirection.REVERSE)), reverse.events)
        assertEquals(BrushDirection.REVERSE, reverse.brush)
    }

    @Test
    fun shortArrayDoesNotCrashAndMissingChannelsAreInvalid() {
        val decoder = RcDecoder()
        val frame = decoder.decode(IntArray(4) { RcChannels.NEUTRAL })
        assertTrue(frame.events.isEmpty())
        assertNull(frame.throttle)
        assertNull(frame.climberRpm)
        assertEquals(BrushDirection.UNKNOWN, frame.brush)
        assertEquals(4, frame.raw.size)
    }

    @Test
    fun liftStickEmitsOncePerLeaveAndRearmsOnReturn() {
        val decoder = RcDecoder()
        decoder.decode(channels())
        assertTrue(decoder.decode(channels(RcChannels.CH_BODY_FRONT to 1600)).events.isEmpty())
        val out = decoder.decode(channels(RcChannels.CH_BODY_FRONT to 1950)).events
        assertEquals(listOf(RcEvent.LiftJog(LiftAxis.BODY_FRONT, front = true, extend = true)), out)
        assertTrue(decoder.decode(channels(RcChannels.CH_BODY_FRONT to 1900)).events.isEmpty())
        decoder.decode(channels())
        val back = decoder.decode(channels(RcChannels.CH_BODY_FRONT to 1050)).events
        assertEquals(listOf(RcEvent.LiftJog(LiftAxis.BODY_FRONT, front = true, extend = false)), back)
        val strip = decoder.decode(channels(RcChannels.CH_STRIP_FRONT to 1950)).events
        assertEquals(listOf(RcEvent.LiftJog(LiftAxis.STRIP, front = true, extend = true)), strip)
        val brush = decoder.decode(channels(RcChannels.CH_BRUSH_LIFT to 1950)).events
        assertEquals(listOf(RcEvent.LiftJog(LiftAxis.BRUSH, front = false, extend = true)), brush)
        val rear = decoder.decode(channels(RcChannels.CH_BODY_REAR to 1950)).events
        assertEquals(listOf(RcEvent.LiftJog(LiftAxis.BODY_REAR, front = false, extend = true)), rear)
    }

    @Test
    fun climberRunningTurnsOnAtHighLevel() {
        val decoder = RcDecoder()
        decoder.decode(channels())
        assertFalse(decoder.decode(channels(RcChannels.CH_CLIMBER_UP to RcChannels.SWITCH_HIGH)).climberRunning)
        assertTrue(decoder.decode(channels(RcChannels.CH_CLIMBER_UP to RcChannels.SWITCH_HIGH)).climberRunning)
    }

    @Test
    fun climberRunningClearsBackAtLowLevel() {
        val decoder = RcDecoder()
        decoder.decode(channels(RcChannels.CH_CLIMBER_DOWN to RcChannels.SWITCH_HIGH))
        assertTrue(decoder.decode(channels(RcChannels.CH_CLIMBER_DOWN to RcChannels.SWITCH_HIGH)).climberRunning)
        decoder.decode(channels(RcChannels.CH_CLIMBER_DOWN to RcChannels.SWITCH_LOW))
        assertFalse(decoder.decode(channels(RcChannels.CH_CLIMBER_DOWN to RcChannels.SWITCH_LOW)).climberRunning)
    }

    @Test
    fun liftSticksStayExtendWhileHeld() {
        val decoder = RcDecoder()
        decoder.decode(channels())
        val frame = decoder.decode(
            channels(
                RcChannels.CH_BODY_FRONT to 1950,
                RcChannels.CH_BODY_REAR to 1950,
                RcChannels.CH_STRIP_FRONT to 1950,
                RcChannels.CH_BRUSH_LIFT to 1950,
            ),
        )
        assertEquals(LiftStick.EXTEND, frame.liftSticks[LiftAxis.BODY_FRONT])
        assertEquals(LiftStick.EXTEND, frame.liftSticks[LiftAxis.BODY_REAR])
        assertEquals(LiftStick.EXTEND, frame.liftSticks[LiftAxis.STRIP])
        assertEquals(LiftStick.EXTEND, frame.liftSticks[LiftAxis.BRUSH])
    }

    @Test
    fun liftSticksRetractThenIdleAtCentre() {
        val decoder = RcDecoder()
        decoder.decode(channels())
        val retracted = decoder.decode(
            channels(
                RcChannels.CH_BODY_FRONT to 1050,
                RcChannels.CH_BODY_REAR to 1050,
                RcChannels.CH_STRIP_FRONT to 1050,
                RcChannels.CH_BRUSH_LIFT to 1050,
            ),
        )
        assertEquals(LiftStick.RETRACT, retracted.liftSticks[LiftAxis.BODY_FRONT])
        assertEquals(LiftStick.RETRACT, retracted.liftSticks[LiftAxis.STRIP])
        val centred = decoder.decode(channels())
        assertTrue(centred.liftSticks.values.all { it == LiftStick.IDLE })
        assertEquals(4, centred.liftSticks.size)
    }
}
