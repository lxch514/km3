/**
 * @file ModuleResetOverlay.kt
 * @brief 按下 L2 全停之后盖住页面，提示复位模块并再按一次 L2 恢复控制。
 * @hardware H30、G30 遥控器，Android
 * @note 弹窗没有关闭按钮，只能靠"模块复位 + 再按一次 L2"解除；盖住期间底下的画面与按钮都不响应触摸。
 */
package com.km3.console.video

import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.interaction.MutableInteractionSource
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.remember
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp

/** 盖住页面的遮罩色。 */
private val ScrimColor = Color(0xB3000000)

/** 弹窗底色，比浮层更实，保证文字在画面上读得清。 */
private val DialogBackground = Color(0xF20E1116)

/** 弹窗边框色。 */
private val DialogAccent = Color(0xFFFFC400)

/** 提示文字色。 */
private val DialogText = Color(0xFFFFFFFF)

/** 弹窗圆角。 */
private val DialogCorner = 10.dp

/** 弹窗留白，横向比纵向宽一些，单行文字看着不挤。 */
private val DialogPaddingH = 36.dp
private val DialogPaddingV = 26.dp

/**
 * 复位弹窗：一行提示，模块复位到位后再按一次 L2 由发送侧解除。
 *
 * @param modifier 覆盖范围，调用方传满屏
 */
@Composable
fun ModuleResetOverlay(modifier: Modifier = Modifier) {
    // 遮罩吞掉所有触摸：复位没完成之前不许操作底下的相机格子、浮层与顶栏按钮。
    Box(
        modifier = modifier.fillMaxSize().background(ScrimColor).clickable(
            interactionSource = remember { MutableInteractionSource() },
            indication = null,
            onClick = {},
        ),
        contentAlignment = Alignment.Center,
    ) {
        Box(
            modifier = Modifier
                .clip(RoundedCornerShape(DialogCorner))
                .background(DialogBackground)
                .border(2.dp, DialogAccent, RoundedCornerShape(DialogCorner))
                .padding(horizontal = DialogPaddingH, vertical = DialogPaddingV),
            contentAlignment = Alignment.Center,
        ) {
            Text(
                "请复位所有模块，并再次按下L2",
                color = DialogText,
                fontSize = 22.sp,
                fontWeight = FontWeight.Bold,
                maxLines = 1,
            )
        }
    }
}
