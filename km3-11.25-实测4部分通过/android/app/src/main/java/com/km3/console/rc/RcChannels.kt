/**
 * @file RcChannels.kt
 * @brief 遥控通道号、数组下标换算与档位标定常量。
 * @hardware H30、G30 遥控器，Android
 * @note SDK 通道数组下标等于通道号减一，数组按 16 路取用。
 */
package com.km3.console.rc

/** 通道号与标定值集中在此，改动标定只改这里。 */
object RcChannels {

    /** SDK 通道数组长度。 */
    const val CHANNEL_COUNT = 16

    /** 毛刷三档，反转/停止/正转。 */
    const val CH_BRUSH = 6

    /** 六路图传开关。 */
    const val CH_VIDEO = 7

    /** 停止键，本版只记录不接管。 */
    const val CH_STOP = 8

    /** 爬绳器上升。 */
    const val CH_CLIMBER_UP = 9

    /** 爬绳器下降。 */
    const val CH_CLIMBER_DOWN = 10

    /** 左 AUX1 旋钮，推进器油门。 */
    const val CH_THROTTLE = 11

    /** 右 AUX2 旋钮，爬绳器速度。 */
    const val CH_CLIMBER_SPEED = 12

    /** 左小摇杆左右，机身前伸缩。 */
    const val CH_BODY_FRONT = 13

    /** 左小摇杆上下，前刮条伸缩。 */
    const val CH_STRIP_FRONT = 14

    /** 右小摇杆左右，后机身伸缩。 */
    const val CH_BODY_REAR = 15

    /** 右小摇杆上下，后毛刷抬降。 */
    const val CH_BRUSH_LIFT = 16

    /** 判高的下限。 */
    const val HIGH_LEVEL = 1800

    /** 判低的上限。 */
    const val LOW_LEVEL = 1200

    /** 中位区间下沿。 */
    const val MID_LOW = 1300

    /** 中位区间上沿。 */
    const val MID_HIGH = 1700

    /** 同档连续帧数达到该值才算稳定档。 */
    const val STABLE_SAMPLES = 2

    /** 开关与摇杆的机械中位。 */
    const val NEUTRAL = 1500

    /** 开关低档实测值。 */
    const val SWITCH_LOW = 1050

    /** 开关高档实测值。 */
    const val SWITCH_HIGH = 1950

    /** 摇杆中位死区，两侧各 120。 */
    const val DEAD_ZONE = 120

    /** 旋钮有效下限。 */
    const val KNOB_MIN = 1040

    /** 旋钮有效上限。 */
    const val KNOB_MAX = 1960

    /** 旋钮行程起点。 */
    const val KNOB_LOW = 1050

    /** 旋钮行程长度。 */
    const val KNOB_SPAN = 900

    /** 油门满量程。 */
    const val THROTTLE_MAX = 8000

    /** 爬绳器最低转速。 */
    const val CLIMBER_RPM_MIN = 500

    /** 爬绳器最高转速。 */
    const val CLIMBER_RPM_MAX = 3000

    /** 两个调速旋钮读数的取整步长：转起来一步 50，现场好读数也好对值。 */
    const val KNOB_STEP = 50

    // 通道号换算成数组下标。
    fun index(channel: Int): Int = channel - 1
}
