/**
 * @file ConsoleTopBar.kt
 * @brief 顶栏：左侧机器状态，右侧五个按钮：全局信息、实时数据、实时状态、抬降、吊点调整。
 * @hardware H30、G30 遥控器，Android
 * @note 按钮只占顶栏高度，触摸区就是整条顶栏，五个按钮字号统一。
 */
package com.km3.console.ui.overlay

import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.km3.console.data.MachineStatus

/** 顶栏底色。 */
private val BarBackground = Color(0xCC0E1116)

/** 按钮底色。 */
private val ButtonBackground = Color(0xFF4A57C8)

/** 顶栏高度。 */
private val BarHeight = 40.dp

/** 按钮高度，只留可见框，上下余量并入触摸区。 */
private val ButtonHeight = 30.dp

/** 按钮之间的水平间距。 */
private val ButtonGap = 6.dp

/** 按钮固定宽度，五个按钮完全一致。 */
private val ButtonWidth = 68.dp

/** 顶栏右侧内边距。 */
private val BarEndPadding = 8.dp

/** 顶栏左侧内边距。 */
private val BarStartPadding = 10.dp

/** 状态圆点直径。 */
private val StatusDotSize = 6.dp

/** 状态圆点与文字之间的间距。 */
private val StatusGap = 6.dp

/** 五个按钮的统一字号。 */
private val ButtonFontSize = 11.sp

// 各工作状态对应的圆点颜色。
private fun statusColor(status: MachineStatus): Color = when (status) {
    MachineStatus.RUNNING -> Color(0xFF4CAF50)
    MachineStatus.STOPPED -> Color(0xFFFF7043)
    MachineStatus.EMERGENCY_STOP -> Color(0xFFE53935)
    MachineStatus.POWERED_OFF -> Color(0xFF9AA0A6)
    MachineStatus.MODULES_PENDING -> Color(0xFFFFB300)
}

/**
 * 顶栏：左侧机器工作状态，右侧五个按钮，全局按钮文案随四个浮层的显示状态变化。
 *
 * @param status 当前机器工作状态
 * @param visible 当前显示的浮层集合
 * @param onTogglePanel 单个浮层开关
 * @param onToggleAll 四个浮层的整体开关
 */
@Composable
fun ConsoleTopBar(
    status: MachineStatus,
    visible: Set<PanelKind>,
    onTogglePanel: (PanelKind) -> Unit,
    onToggleAll: () -> Unit,
    modifier: Modifier = Modifier,
) {
    Row(
        modifier = modifier.fillMaxWidth().height(BarHeight).background(BarBackground)
            .padding(start = BarStartPadding, end = BarEndPadding),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        Row(verticalAlignment = Alignment.CenterVertically) {
            Box(Modifier.size(StatusDotSize).background(statusColor(status), CircleShape))
            Spacer(Modifier.width(StatusGap))
            Text(
                status.label,
                color = Color.White,
                fontSize = 12.sp,
                fontWeight = FontWeight.Bold,
                maxLines = 1,
                softWrap = false,
            )
        }
        Spacer(Modifier.weight(1f))
        Row(
            horizontalArrangement = Arrangement.spacedBy(ButtonGap),
            verticalAlignment = Alignment.CenterVertically,
        ) {
            TopBarButton(globalPanelLabel(visible), onToggleAll)
            PanelKind.values().forEach { kind ->
                TopBarButton(kind.title, { onTogglePanel(kind) })
            }
        }
    }
}

// 一个顶栏按钮：可见框固定等宽，触摸区撑满顶栏高度，文字统一字号不换行。
@Composable
private fun TopBarButton(label: String, onClick: () -> Unit) {
    Box(
        modifier = Modifier.width(ButtonWidth).fillMaxHeight()
            .clickable(onClick = onClick),
        contentAlignment = Alignment.Center,
    ) {
        Box(
            modifier = Modifier.fillMaxWidth().height(ButtonHeight)
                .clip(RoundedCornerShape(5.dp))
                .background(ButtonBackground),
            contentAlignment = Alignment.Center,
        ) {
            Text(
                label,
                color = Color.White,
                fontSize = ButtonFontSize,
                maxLines = 1,
                softWrap = false,
                overflow = TextOverflow.Clip,
            )
        }
    }
}
