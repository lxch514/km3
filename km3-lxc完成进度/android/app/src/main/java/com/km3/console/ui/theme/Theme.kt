package com.km3.console.ui.theme

import androidx.compose.foundation.isSystemInDarkTheme
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.darkColorScheme
import androidx.compose.material3.lightColorScheme
import androidx.compose.runtime.Composable
import androidx.compose.ui.unit.dp

/** Material 3 roles shared by all console destinations. No per-screen palette. */
object ConsoleSpace {
    val gap = 12.dp
    val page = 16.dp
    val touch = 48.dp
    val wideBreakpoint = 840.dp
}

@Composable
fun Km3Theme(content: @Composable () -> Unit) {
    MaterialTheme(colorScheme = if (isSystemInDarkTheme()) darkColorScheme() else lightColorScheme(),
        content = content)
}
