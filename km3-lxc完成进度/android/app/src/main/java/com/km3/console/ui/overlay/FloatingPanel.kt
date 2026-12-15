/**
 * @file FloatingPanel.kt
 * @brief 半透明可拖动浮层容器，只有标题栏能拖，右上「—」只收起自己。
 * @hardware H30、G30 遥控器，Android
 * @note 拖动范围限制在页面可用区内，标题栏与「—」始终可见。
 */
package com.km3.console.ui.overlay

import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.gestures.detectDragGestures
import androidx.compose.foundation.interaction.MutableInteractionSource
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ColumnScope
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.offset
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.layout.onSizeChanged
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.IntOffset
import androidx.compose.ui.unit.IntSize
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import kotlin.math.max
import kotlin.math.roundToInt

/** 浮层底色：压得比较实，底下的机位名与状态行不许透上来盖住面板文字。 */
private val PanelBackground = Color(0xD90E1116)

/** 标题文字颜色。 */
private val PanelTitleColor = Color(0xFFFFC400)

/** 浮层边框。 */
private val PanelBorder = Color(0x33FFFFFF)

/** 标题栏高度。 */
private val PanelTitleHeight = 24.dp

/** 收起按钮的触摸区宽度。 */
private val PanelHideTouchWidth = 32.dp

/** 四个二级菜单统一的标题字号。 */
internal val PanelTitleSize = 12.sp

/** 四个二级菜单统一的标签字号。 */
internal val PanelLabelSize = 10.sp

/** 四个二级菜单统一的数值字号。 */
internal val PanelValueSize = 10.sp

/** 面板内容区的内边距，四框一致。 */
internal val PanelContentPadding = 6.dp

/**
 * 可拖动浮层：背景半透明、1dp 细边、圆角 8dp，内容区留 6dp 内边距。
 *
 * @param offset 相对页面左上角的像素偏移
 * @param onOffsetChange 拖动后回传新偏移
 * @param maxHeight 整块面板的高度上限，为空则按内容自然撑高
 * @param onMeasured 实测尺寸回传，供默认停靠与边界计算
 */
@Composable
fun FloatingPanel(
    title: String,
    onHide: () -> Unit,
    offset: Offset,
    onOffsetChange: (Offset) -> Unit,
    modifier: Modifier = Modifier,
    maxHeight: Dp? = null,
    onMeasured: (IntSize) -> Unit = {},
    content: @Composable ColumnScope.() -> Unit,
) {
    BoxWithConstraints(Modifier.fillMaxSize()) {
        val containerWidth = constraints.maxWidth
        val containerHeight = constraints.maxHeight
        var selfSize by remember { mutableStateOf(IntSize.Zero) }
        val latestOffset by rememberUpdatedState(offset)
        val latestChange by rememberUpdatedState(onOffsetChange)
        val latestHide by rememberUpdatedState(onHide)
        val latestMeasured by rememberUpdatedState(onMeasured)
        val latestSelf by rememberUpdatedState(selfSize)
        val tapSource = remember { MutableInteractionSource() }

        // 把偏移限制在页面内。
        fun clamp(value: Offset, self: IntSize): Offset {
            val maxX = max(0, containerWidth - self.width).toFloat()
            val maxY = max(0, containerHeight - self.height).toFloat()
            return Offset(value.x.coerceIn(0f, maxX), value.y.coerceIn(0f, maxY))
        }

        Column(
            modifier = modifier
                .then(if (maxHeight != null) Modifier.heightIn(max = maxHeight) else Modifier)
                .offset { IntOffset(offset.x.roundToInt(), offset.y.roundToInt()) }
                .onSizeChanged {
                    selfSize = it
                    latestMeasured(it)
                }
                .clip(RoundedCornerShape(8.dp))
                .background(PanelBackground)
                .border(1.dp, PanelBorder, RoundedCornerShape(8.dp))
                // 浮层自己吃掉点击，免得点空白处把视频切成全屏。
                .clickable(interactionSource = tapSource, indication = null) { },
        ) {
            Row(
                modifier = Modifier.fillMaxWidth()
                    .height(PanelTitleHeight)
                    // 标题条压得比内容更实，压住底下的机位名，标题文字才看得清。
                    .background(Color(0xCC000000))
                    .pointerInput(containerWidth, containerHeight) {
                        var start = Offset.Zero
                        var dragged = Offset.Zero
                        detectDragGestures(
                            onDragStart = {
                                start = latestOffset
                                dragged = Offset.Zero
                            },
                        ) { change, dragAmount ->
                            change.consume()
                            dragged += dragAmount
                            latestChange(clamp(start + dragged, latestSelf))
                        }
                    },
                verticalAlignment = Alignment.CenterVertically,
            ) {
                Text(
                    title,
                    color = PanelTitleColor,
                    fontSize = PanelTitleSize,
                    fontWeight = FontWeight.Bold,
                    maxLines = 1,
                    modifier = Modifier.padding(start = 6.dp),
                )
                Spacer(Modifier.weight(1f))
                Box(
                    modifier = Modifier.width(PanelHideTouchWidth).fillMaxHeight()
                        .clickable(interactionSource = tapSource, indication = null) { latestHide() },
                    contentAlignment = Alignment.Center,
                ) {
                    Text("—", color = Color.White, fontSize = PanelTitleSize)
                }
            }
            // 内容超出面板上限时在面板内部纵向滚动，标题栏与「—」始终留在原位。
            Column(
                Modifier.weight(1f, fill = false)
                    .verticalScroll(rememberScrollState())
                    .padding(PanelContentPadding),
            ) { content() }
        }
    }
}
