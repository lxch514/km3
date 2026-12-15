/**
 * @file VideoActivity.kt
 * @brief 调试构建中的独立六路视频入口，打开即沉浸式占满整屏。
 * @hardware H30、G30 遥控器，Android
 * @note 隐藏系统栏，六格铺到屏幕底边。
 */
package com.km3.console.video

import android.os.Bundle
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.ui.Modifier
import androidx.core.view.WindowCompat
import androidx.core.view.WindowInsetsCompat
import androidx.core.view.WindowInsetsControllerCompat
import com.km3.console.ui.theme.Km3Theme

class VideoActivity : ComponentActivity() {

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        // 内容铺到系统栏下面，并把状态栏与导航栏收起来。
        WindowCompat.setDecorFitsSystemWindows(window, false)
        hideSystemBars()
        setContent {
            Km3Theme {
                VideoScreen(Modifier.fillMaxSize())
            }
        }
    }

    // 弹过输入框或从后台回来时重新收起来，六格才能一直铺到底边。
    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        if (hasFocus) hideSystemBars()
    }

    private fun hideSystemBars() {
        WindowInsetsControllerCompat(window, window.decorView).apply {
            hide(WindowInsetsCompat.Type.systemBars())
            systemBarsBehavior = WindowInsetsControllerCompat.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
        }
    }
}
