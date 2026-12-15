/**
 * @file HookAssistTest.kt
 * @brief 吊点姿态辅助的判定：死区、方向、步长夹取与端点保持。
 * @hardware 无，JVM 单测
 * @note 只驱动纯计算，不涉及发送与界面。
 */
package com.km3.console.data

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

class HookAssistTest {

    private val range = -10000..10000

    @Test
    fun insideDeadbandHoldsStill() {
        for (pitch in listOf(null, 0.0, 0.2, -0.2)) {
            val plan = HookAssist.plan(pitch, 500, range)
            assertTrue("pitch=$pitch", plan is HookAssistPlan.Hold || plan is HookAssistPlan.Blocked)
        }
        assertEquals("俯仰角在死区内", (HookAssist.plan(0.2, 500, range) as HookAssistPlan.Hold).reason)
        assertEquals("无姿态数据", (HookAssist.plan(null, 500, range) as HookAssistPlan.Blocked).reason)
    }

    @Test
    fun positivePitchMovesAwayNegativeTowards() {
        val away = HookAssist.plan(1.2, 500, range) as HookAssistPlan.Move
        assertTrue(away.awayFromWall)
        assertEquals(500 + away.delta, away.steps)
        assertTrue(away.delta > 0)
        val towards = HookAssist.plan(-1.2, 500, range) as HookAssistPlan.Move
        assertTrue(!towards.awayFromWall)
        assertEquals(500 + towards.delta, towards.steps)
        assertTrue(towards.delta < 0)
    }

    @Test
    fun missingFeedbackOrRangeBlocks() {
        assertEquals("无吊点位置反馈", (HookAssist.plan(1.0, null, range) as HookAssistPlan.Blocked).reason)
        assertEquals("设备未发布吊点行程", (HookAssist.plan(1.0, 500, null) as HookAssistPlan.Blocked).reason)
    }

    @Test
    fun targetIsClampedIntoRangeAndStopsAtEnd() {
        val nearEnd = HookAssist.plan(1.0, 9999, -10..10000) as HookAssistPlan.Move
        assertEquals(10000, nearEnd.steps)
        // 已经贴住端点再往同方向走就保持不动，不产生零位移命令。
        val stuck = HookAssist.plan(1.0, 10000, -10..10000)
        assertEquals("已到行程端点", (stuck as HookAssistPlan.Hold).reason)
    }

    @Test
    fun stepIsFractionOfSpanWithinBounds() {
        assertEquals(100, HookAssist.stepCounts(0..20000))
        assertEquals(1, HookAssist.stepCounts(0..10))
        assertEquals(1, HookAssist.stepCounts(0..0))
    }

    @Test
    fun settledUsesOneCountTolerance() {
        assertTrue(HookAssist.settled(1000, 1001))
        assertTrue(HookAssist.settled(1000, 1000))
        assertTrue(!HookAssist.settled(1000, 1002))
        assertTrue(!HookAssist.settled(null, 1000))
    }

    @Test
    fun manualAwayIncreasesStepsNearDecreases() {
        val away = HookAssist.manual(500, range, HookManualDir.AWAY) as HookManualPlan.Move
        assertTrue("离开墙面应该加步数", away.delta > 0)
        assertEquals(500 + away.delta, away.steps)
        val near = HookAssist.manual(500, range, HookManualDir.NEAR) as HookManualPlan.Move
        assertTrue("靠近墙面应该减步数", near.delta < 0)
        assertEquals(500 + near.delta, near.steps)
        // 两个方向对称，按一下走的距离一样。
        assertEquals(away.delta, -near.delta)
    }

    @Test
    fun manualStepIsCoarserThanAssistButCapped() {
        // 同样行程下手动比辅助粗一档，长行程也不会超过全行程 1/20。
        assertEquals(400, HookAssist.manualStepCounts(0..20000))
        assertEquals(100, HookAssist.stepCounts(0..20000))
        assertEquals(1, HookAssist.manualStepCounts(0..10))
        assertEquals(1, HookAssist.manualStepCounts(0..0))
        assertEquals(2, HookAssist.manualStepCounts(0..100))
    }

    @Test
    fun manualClampsIntoRangeAndStopsAtBothEnds() {
        val awayAtTop = HookAssist.manual(10000, range, HookManualDir.AWAY) as HookManualPlan.Blocked
        assertEquals("已到行程端点", awayAtTop.reason)
        val nearAtBottom = HookAssist.manual(-10000, range, HookManualDir.NEAR) as HookManualPlan.Blocked
        assertEquals("已到行程端点", nearAtBottom.reason)
        // 离端点不足一步时夹到端点，不为零位移发命令。
        val clamped = HookAssist.manual(9990, -10000..10000, HookManualDir.AWAY) as HookManualPlan.Move
        assertEquals(10000, clamped.steps)
        assertEquals(10, clamped.delta)
    }

    @Test
    fun manualBlocksWithoutRangeOrFeedback() {
        assertEquals("设备未发布吊点行程", (HookAssist.manual(500, null, HookManualDir.AWAY) as HookManualPlan.Blocked).reason)
        assertEquals("无吊点位置反馈", (HookAssist.manual(null, range, HookManualDir.NEAR) as HookManualPlan.Blocked).reason)
    }
}
