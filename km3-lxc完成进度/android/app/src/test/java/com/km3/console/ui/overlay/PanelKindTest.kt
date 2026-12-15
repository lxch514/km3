/**
 * @file PanelKindTest.kt
 * @brief 全局信息按钮的文案与整体切换逻辑。
 * @hardware 无，纯 JVM 单测
 * @note 只验证纯函数，不启动界面。
 */
package com.km3.console.ui.overlay

import org.junit.Assert.assertEquals
import org.junit.Test

class PanelKindTest {

    private val all = PanelKind.values().toSet()

    @Test
    fun labelIsShowWhenNothingVisible() {
        assertEquals("显示信息", globalPanelLabel(emptySet()))
    }

    @Test
    fun labelIsShowWhenPartlyVisible() {
        assertEquals("显示信息", globalPanelLabel(setOf(PanelKind.STATUS)))
    }

    @Test
    fun labelIsHideWhenAllVisible() {
        assertEquals("隐藏信息", globalPanelLabel(all))
    }

    @Test
    fun allHiddenTogglesToAllVisible() {
        assertEquals(all, nextPanelVisibility(emptySet()))
    }

    @Test
    fun allVisibleTogglesToAllHidden() {
        assertEquals(emptySet<PanelKind>(), nextPanelVisibility(all))
    }

    @Test
    fun partlyVisibleCompletesAll() {
        assertEquals(all, nextPanelVisibility(setOf(PanelKind.LIFT, PanelKind.HOOK)))
    }
}
