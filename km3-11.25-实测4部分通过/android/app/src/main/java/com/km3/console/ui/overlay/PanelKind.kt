/**
 * @file PanelKind.kt
 * @brief 四个信息浮层的枚举与全局显示文案、整体切换的纯逻辑。
 * @hardware H30、G30 遥控器，Android
 * @note 纯 Kotlin，不引用 Android，可直接在 JVM 单测里驱动。
 */
package com.km3.console.ui.overlay

/** 信息浮层种类，标题即顶栏与浮层上显示的中文。 */
enum class PanelKind(val title: String) {
    TELEMETRY("实时数据"),
    STATUS("实时状态"),
    LIFT("抬降"),
    HOOK("吊点调整"),
}

/** 全部浮层。 */
private val ALL_PANELS: Set<PanelKind> = PanelKind.values().toSet()

/** 全局按钮文案：四个都显示时为隐藏，其余情况都是显示。 */
fun globalPanelLabel(visible: Set<PanelKind>): String =
    if (visible.containsAll(ALL_PANELS)) "隐藏信息" else "显示信息"

/** 全局按钮动作：全显示时收起四个，否则补齐四个。 */
fun nextPanelVisibility(visible: Set<PanelKind>): Set<PanelKind> =
    if (visible.containsAll(ALL_PANELS)) emptySet() else ALL_PANELS
