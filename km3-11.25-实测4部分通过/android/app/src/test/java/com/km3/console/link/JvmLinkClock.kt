package com.km3.console.link

import com.km3.console.security.ConsoleClock

internal object JvmLinkClock : ConsoleClock {
    override fun monotonicMs() = System.nanoTime() / 1_000_000
    override fun wallTimeMs() = System.currentTimeMillis()
}
