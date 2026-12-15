/**
 * @file ModuleStopLatch.kt
 * @brief L2 的两级闸门：按下（1950）全停并弹窗，再按一下回到 1050 才恢复控制。
 * @hardware H30、G30 遥控器，Android
 * @note L2 是双位按键：平时 1050、按下 1950，没有上升/下降之外的状态；中间值 1500 是按压途中的过渡。
 */
package com.km3.console.video

/** 一帧里闸门给出的结论。 */
enum class StopLatchAction {

    /** 没有变化，按当前输入正常规划。 */
    NONE,

    /** 按下 L2 进入停止态，弹窗提示人工复位。 */
    ENTERED,

    /** 再按一下 L2，但还有模块在运行位，仍旧拦下不发。 */
    REFUSED,

    /** 再按一下 L2 且三处按键都已复位，恢复控制。 */
    RESUMED,
}

/**
 * L2 全停与人工复位的两态闸门。
 *
 * @note 按下与弹回各是一次动作：按下全停，弹回才谈恢复，所以不会"松手就接着跑"。
 */
class ModuleStopLatch {

    /** 是否处于 L2 全停之后的停止态，界面据此显示"停止"与复位弹窗。 */
    var stopped: Boolean = false
        private set

    // 停止键上一帧是否在下压位（1950）。
    private var pressedLast = false

    /**
     * 输入本帧停止键与三处按键读数，返回本帧结论。
     *
     * @param stopPressed 本帧停止键是否在下压位
     * @param conditions 本帧油门、两个自锁档与毛刷档位的读数
     */
    fun update(stopPressed: Boolean, conditions: ModuleResetConditions): StopLatchAction {
        val previous = pressedLast
        pressedLast = stopPressed
        // 档位没变就没有动作：按住不放、中途 1500 的过渡值都不算一次按键。
        if (stopPressed == previous) return StopLatchAction.NONE
        // 按下：全停并进入停止态，弹窗提示复位。
        if (stopPressed) {
            if (stopped) return StopLatchAction.NONE
            stopped = true
            return StopLatchAction.ENTERED
        }
        // 再按一下弹回：三处按键都已复位才恢复控制，否则一直停在停止态、弹窗不消失。
        if (!stopped) return StopLatchAction.NONE
        if (conditions.satisfied) {
            stopped = false
            return StopLatchAction.RESUMED
        }
        return StopLatchAction.REFUSED
    }
}

