/**
 * @file OverlayPanels.kt
 * @brief 四个浮层的内容：实时数据、实时状态、抬降、吊点调整。
 * @hardware H30、G30 遥控器，Android
 * @note 没有数据的位置一律留空，不填 0，也不显示孤立单位；四框字号统一，字段不截断。
 */
package com.km3.console.ui.overlay

import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.LocalMinimumInteractiveComponentEnforcement
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Slider
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.km3.console.data.Attitude
import com.km3.console.data.BrushDirection
import com.km3.console.data.ConsoleSnapshot
import com.km3.console.data.LiftAxis
import com.km3.console.data.LiftRules
import com.km3.console.data.SensorField
import com.km3.console.rc.RcFrame
import java.util.Locale
import kotlin.math.roundToInt

/** 数值文字颜色。 */
private val ValueColor = Color.White

/** 标签与提示文字颜色。 */
private val LabelColor = Color(0xFFD2D8DE)

/** 按钮底色。 */
private val ActionBackground = Color(0xFF4A57C8)

/** 小卡片底色。 */
private val CellBackground = Color(0x26FFFFFF)

/** 抬降每组外框的底色。 */
private val GroupBackground = Color(0x33FFFFFF)

/** 抬降每组外框的边线色，深色面板上靠它划出边界。 */
private val GroupBorder = Color(0x26FFFFFF)

/** 按钮禁用时的底色。 */
private val ActionDisabledBackground = Color(0xFF3A3F45)

/** 抬降组名与设定行的标签宽度。 */
private val SettingLabelWidth = 44.dp

/** 抬降设定行右侧数值框宽度。 */
private val SettingValueWidth = 54.dp

/** 实测行里「当前速度」「当前距离」的固定宽度，四组按同一列对齐。 */
private val ReadValueWidth = 94.dp

/** 抬降设定行高度，滑轨按整行高度铺开。 */
private val SettingRowHeight = 21.dp

/** 吊点按钮高度，比顶栏按钮略高，手指按得到。 */
private val ActionHeight = 26.dp

/** 抬降四组的中文名。 */
private fun axisLabel(axis: LiftAxis): String = when (axis) {
    LiftAxis.BODY_FRONT -> "前机身"
    LiftAxis.BODY_REAR -> "后机身"
    LiftAxis.BRUSH -> "毛刷"
    LiftAxis.STRIP -> "刮条"
}

/** 毛刷方向的中文名，未知即未接入。 */
private fun brushLabel(direction: BrushDirection): String = when (direction) {
    BrushDirection.FORWARD -> "正转"
    BrushDirection.REVERSE -> "反转"
    BrushDirection.STOPPED -> "停止"
    BrushDirection.UNKNOWN -> "未接入"
}

/** 八项传感器的两行四列布局。 */
@Composable
fun RealtimeDataPanel(snapshot: ConsoleSnapshot) {
    val fields = snapshot.sensors
    Column(verticalArrangement = Arrangement.spacedBy(4.dp)) {
        fields.chunked(4).forEach { rowFields ->
            Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(4.dp)) {
                rowFields.forEach { field ->
                    SensorCell(field, Modifier.weight(1f))
                }
                repeat(4 - rowFields.size) { Spacer(Modifier.weight(1f)) }
            }
        }
    }
}

// 一项传感器：小卡片，名称一行，数值一行。
@Composable
private fun SensorCell(field: SensorField, modifier: Modifier = Modifier) {
    Column(
        modifier.clip(RoundedCornerShape(3.dp))
            .background(CellBackground)
            .padding(horizontal = 4.dp, vertical = 3.dp),
    ) {
        Text(field.name, color = Color.White, fontSize = PanelLabelSize, maxLines = 1)
        Text(fieldValueText(field), color = Color.White, fontSize = PanelValueSize, maxLines = 1)
    }
}

// 有值才拼数值与单位，没有值就是空串。
private fun fieldValueText(field: SensorField): String {
    val value = field.value ?: return ""
    val unit = field.unit.orEmpty()
    return if (unit.isBlank()) value else "$value $unit"
}

/**
 * 毛刷状态、爬绳器速度与推进器速度：三项各占一个框，后两项只显示旋钮当前值。
 *
 * @param snapshot 设备遥测快照，毛刷方向优先取它
 * @param frame 最近一帧遥控读数，设备没有反馈时用它显示旋钮当前值
 */
@Composable
fun RealtimeStatusPanel(snapshot: ConsoleSnapshot, frame: RcFrame?) {
    val brush = snapshot.brush.direction.takeIf { it != BrushDirection.UNKNOWN }
        ?: frame?.brush
        ?: BrushDirection.UNKNOWN
    Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(4.dp)) {
        StatusCell("毛刷状态", brushLabel(brush), Modifier.weight(1f))
        // 爬绳器转速只有旋钮一个来源，界面只显示当前旋到的值，不给加减与输入。
        StatusCell("爬绳器速度", frame?.climberRpm?.let { "$it RPM" }.orEmpty(), Modifier.weight(1f))
        // 推进器油门按契约不跟上任何单位后缀。
        StatusCell("推进器速度", frame?.throttle?.toString().orEmpty(), Modifier.weight(1f))
    }
}

// 一项状态：小卡片，名称在上、数值在下，都居中。
@Composable
private fun StatusCell(name: String, value: String, modifier: Modifier = Modifier) {
    Column(
        modifier.clip(RoundedCornerShape(3.dp))
            .background(CellBackground)
            .padding(horizontal = 4.dp, vertical = 3.dp),
        horizontalAlignment = Alignment.CenterHorizontally,
    ) {
        Text(name, color = Color.White, fontSize = PanelLabelSize, maxLines = 1)
        Text(value, color = Color.White, fontSize = PanelValueSize, maxLines = 1)
    }
}

/** 抬降四组：距离与速度可设，速度只在本机记录。 */
@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun LiftPanel(overlay: OverlayState, snapshot: ConsoleSnapshot) {
    var editing by remember { mutableStateOf<LiftEdit?>(null) }
    // 滑轨只占行高的可视部分，触摸区仍按整行铺开，四组才能一屏放下。
    CompositionLocalProvider(LocalMinimumInteractiveComponentEnforcement provides false) {
        Column(
            modifier = Modifier.fillMaxWidth(),
            verticalArrangement = Arrangement.spacedBy(1.dp),
        ) {
            LiftAxis.values().forEach { axis ->
                val setting = overlay.liftSetting(axis)
                val feedback = snapshot.lift.firstOrNull { it.axis == axis }
                val distanceMax = LiftRules.distanceMax(axis)
                // 每组一个圆角框，组内四行不留额外间距。
                Column(
                    modifier = Modifier.fillMaxWidth()
                        .clip(RoundedCornerShape(4.dp))
                        .background(GroupBackground)
                        .border(1.dp, GroupBorder, RoundedCornerShape(4.dp))
                        .padding(horizontal = 6.dp, vertical = 1.dp),
                    verticalArrangement = Arrangement.spacedBy(0.dp),
                ) {
                    // 组名与遥控意图同一行：待机不写提示，只有真要动或发不出去时才写原因。
                    val intent = overlay.liftIntentOf(axis).takeIf { it != LIFT_INTENT_IDLE }
                    Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
                        Text(axisLabel(axis), color = Color.White, fontSize = PanelLabelSize, maxLines = 1)
                        if (intent != null) {
                            Spacer(Modifier.width(4.dp))
                            Text(
                                text = intent,
                                color = Color(0xFF9AA0A6),
                                fontSize = PanelLabelSize,
                                maxLines = 1,
                                overflow = TextOverflow.Ellipsis,
                                textAlign = TextAlign.End,
                                modifier = Modifier.weight(1f),
                            )
                        }
                    }
                    // 实测行：速度、距离固定宽度对齐；毛刷与刮条再跟一项编码器圈数。
                    Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
                        ReadValue(
                            label = "当前速度",
                            value = feedback?.currentSpeed?.let { "${it.roundToInt()} RPM" }.orEmpty(),
                            modifier = Modifier.width(ReadValueWidth),
                        )
                        ReadValue(
                            label = "当前距离",
                            value = feedback?.currentHeight?.let { millimeters(it) }.orEmpty(),
                            modifier = Modifier.width(ReadValueWidth),
                        )
                        if (axis == LiftAxis.BRUSH || axis == LiftAxis.STRIP) {
                            ReadValue(
                                label = "当前圈数",
                                value = turnsText(feedback?.currentTurns),
                                // 右侧留出余量，真实圈数写进去也不会顶到框边。
                                modifier = Modifier.weight(1f).padding(end = 6.dp),
                            )
                        }
                    }
                    SettingRow(
                        label = "抬降距离",
                        text = distanceText(setting.distanceM),
                        value = (setting.distanceM ?: 0.0).toFloat(),
                        range = 0f..distanceMax.toFloat(),
                        steps = ((distanceMax / LiftRules.DISTANCE_STEP).roundToInt() - 1).coerceAtLeast(1),
                        // 拖回 0 即取消设置，与数值框的「不设置」同一含义。
                        onChange = {
                            if (it <= 0.001f) {
                                overlay.setLiftDistance(axis, null)
                            } else {
                                overlay.setLiftDistance(axis, it.toDouble())
                            }
                        },
                        onFinish = { overlay.saveLift() },
                        onEdit = { editing = LiftEdit(axis, LiftEditKind.DISTANCE) },
                    )
                    SettingRow(
                        label = "抬降速度",
                        text = setting.speedRpm.roundToInt().toString() + " RPM",
                        value = setting.speedRpm.toFloat(),
                        range = 0f..LiftRules.SPEED_MAX.toFloat(),
                        steps = ((LiftRules.SPEED_MAX / LiftRules.SPEED_STEP).roundToInt() - 1).coerceAtLeast(1),
                        onChange = { overlay.setLiftSpeed(axis, it.toDouble()) },
                        onFinish = { overlay.saveLift() },
                        onEdit = { editing = LiftEdit(axis, LiftEditKind.SPEED) },
                    )
                }
            }
        }
    }

    val edit = editing
    if (edit != null) {
        val axis = edit.axis
        val setting = overlay.liftSetting(axis)
        val distanceMax = LiftRules.distanceMax(axis)
        if (edit.kind == LiftEditKind.DISTANCE) {
            NumberDialog(
                title = "${axisLabel(axis)}抬降距离",
                unit = "mm",
                initial = ((setting.distanceM ?: 0.0) * 1000.0).roundToInt().toString(),
                min = 0.0,
                max = distanceMax * 1000.0,
                parse = { it.trim().toDoubleOrNull() },
                onDismiss = { editing = null },
                onConfirm = {
                    // 输入按毫米收，落设定时换算成米；0 表示不设置。
                    overlay.setLiftDistance(axis, if (it <= 0.0) null else it / 1000.0)
                    overlay.saveLift()
                    editing = null
                },
            )
        } else {
            NumberDialog(
                title = "${axisLabel(axis)}抬降速度",
                unit = "RPM",
                initial = setting.speedRpm.roundToInt().toString(),
                min = 0.0,
                max = LiftRules.SPEED_MAX,
                parse = LiftRules::parseSpeed,
                onDismiss = { editing = null },
                onConfirm = {
                    overlay.setLiftSpeed(axis, it)
                    overlay.saveLift()
                    editing = null
                },
            )
        }
    }
}

/** 正在编辑哪一组抬降的哪一项。 */
private data class LiftEdit(val axis: LiftAxis, val kind: LiftEditKind)

/** 可编辑项。 */
private enum class LiftEditKind { DISTANCE, SPEED }

// 一组只读数值：标签固定、数值可为空，宽度由调用方分配。
@Composable
private fun ReadValue(
    label: String,
    value: String,
    modifier: Modifier = Modifier,
) {
    Row(modifier, verticalAlignment = Alignment.CenterVertically) {
        Text("$label：", color = Color.White, fontSize = PanelLabelSize, lineHeight = 12.sp, maxLines = 1)
        Text(value, color = Color.White, fontSize = PanelValueSize, lineHeight = 12.sp, maxLines = 1)
    }
}

// 一项设定：标签、滑轨、可点数值。
@Composable
private fun SettingRow(
    label: String,
    text: String,
    value: Float,
    range: ClosedFloatingPointRange<Float>,
    steps: Int,
    onChange: (Float) -> Unit,
    onFinish: () -> Unit,
    onEdit: () -> Unit,
) {
    Row(
        Modifier.fillMaxWidth().height(SettingRowHeight),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        Text(label, color = Color.White, fontSize = PanelLabelSize, maxLines = 1,
            modifier = Modifier.width(SettingLabelWidth))
        Slider(
            value = value.coerceIn(range.start, range.endInclusive),
            onValueChange = onChange,
            onValueChangeFinished = onFinish,
            valueRange = range,
            steps = steps,
            modifier = Modifier.weight(1f).height(SettingRowHeight),
        )
        Text(
            text,
            color = ValueColor,
            fontSize = PanelValueSize,
            maxLines = 1,
            textAlign = TextAlign.Center,
            modifier = Modifier.width(SettingValueWidth)
                .clip(RoundedCornerShape(3.dp))
                .background(Color(0x33000000))
                .clickable(onClick = onEdit)
                .padding(horizontal = 2.dp, vertical = 2.dp),
        )
    }
}

// 点数值弹出的数字输入框，越界与非法输入都不许提交。
@Composable
private fun NumberDialog(
    title: String,
    unit: String,
    initial: String,
    min: Double,
    max: Double,
    parse: (String) -> Double?,
    onDismiss: () -> Unit,
    onConfirm: (Double) -> Unit,
) {
    var text by remember(initial) { mutableStateOf(initial) }
    val parsed = parse(text)
    val valid = parsed != null && parsed in min..max
    AlertDialog(
        onDismissRequest = onDismiss,
        title = { Text(title) },
        text = {
            Column(verticalArrangement = Arrangement.spacedBy(6.dp)) {
                OutlinedTextField(
                    value = text,
                    onValueChange = { text = it },
                    singleLine = true,
                    label = { Text(if (unit.isBlank()) "数值" else "数值（$unit）") },
                    keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Decimal),
                )
                Text(
                    rangeHint(min, max, unit),
                    color = LabelColor,
                    fontSize = PanelLabelSize,
                )
                if (parsed != null && !valid) {
                    Text("超出范围，未提交", color = Color(0xFFEF5350), fontSize = PanelLabelSize)
                }
            }
        },
        confirmButton = {
            TextButton(onClick = { if (valid) onConfirm(parsed!!) }, enabled = valid) { Text("确定") }
        },
        dismissButton = { TextButton(onClick = onDismiss) { Text("取消") } },
    )
}

// 允许范围提示，只写范围与单位。
private fun rangeHint(min: Double, max: Double, unit: String): String {
    val rangeText = "范围 ${rangeBound(min)}–${rangeBound(max)}"
    return if (unit.isBlank()) rangeText else "$rangeText $unit"
}

// 整数按整数写，小数按两位写。
private fun rangeBound(value: Double): String =
    if (value % 1.0 == 0.0) value.roundToInt().toString() else String.format(Locale.US, "%.2f", value)

/** 吊点三个角度、姿态归零与辅助开关。 */
@Composable
fun HookPanel(attitude: Attitude, overlay: OverlayState) {
    val reference = overlay.hookReference
    Column(verticalArrangement = Arrangement.spacedBy(4.dp)) {
        Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(4.dp)) {
            AngleCell("俯仰角", relativeAngle(attitude.pitchDeg, reference?.pitchDeg, false), Modifier.weight(1f))
            AngleCell("横滚角", relativeAngle(attitude.rollDeg, reference?.rollDeg, false), Modifier.weight(1f))
            AngleCell("航向角", relativeAngle(attitude.yawDeg, reference?.yawDeg, true), Modifier.weight(1f))
        }
        Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(4.dp)) {
            ActionButton("姿态归零", hasAnyAngle(attitude), { overlay.setHookReference(attitude) }, Modifier.weight(1f))
            ActionButton("开启辅助", true, { overlay.toggleAssist() }, Modifier.weight(1f))
        }
    }
}

// 一个角度：小卡片，名称在上、数值在下，都居中。
@Composable
private fun AngleCell(name: String, value: Double?, modifier: Modifier = Modifier) {
    Column(
        modifier.clip(RoundedCornerShape(3.dp))
            .background(CellBackground)
            .padding(vertical = 2.dp),
        horizontalAlignment = Alignment.CenterHorizontally,
    ) {
        Text(name, color = Color.White, fontSize = PanelLabelSize, maxLines = 1)
        Text(
            value?.let { String.format(Locale.US, "%.1f°", it) }.orEmpty(),
            color = Color.White,
            fontSize = PanelValueSize,
            maxLines = 1,
        )
    }
}

// 浮层里的按钮，只占一行高度。
@Composable
private fun ActionButton(
    label: String,
    enabled: Boolean,
    onClick: () -> Unit,
    modifier: Modifier = Modifier,
) {
    Box(
        modifier = modifier.height(ActionHeight)
            .clip(RoundedCornerShape(4.dp))
            .background(if (enabled) ActionBackground else ActionDisabledBackground)
            .clickable(enabled = enabled, onClick = onClick),
        contentAlignment = Alignment.Center,
    ) {
        Text(label, color = if (enabled) Color.White else LabelColor, fontSize = PanelValueSize, maxLines = 1)
    }
}

// 米换算成毫米，按整数显示。
private fun millimeters(meters: Double): String = "${(meters * 1000.0).roundToInt()} mm"

// 编码器圈数保留一位小数，没有反馈就留空。
private fun turnsText(turns: Double?): String =
    turns?.let { String.format(Locale.US, "%.1f", it) }.orEmpty()

// 没设距离显示「—」，设了才写毫米。
private fun distanceText(value: Double?): String = if (value == null) "—" else millimeters(value)

/** 实时数据浮层宽度。 */
val PANEL_WIDTH_TELEMETRY = 310.dp

/** 实时状态浮层宽度，三个框等分。 */
val PANEL_WIDTH_STATUS = 250.dp

/** 抬降浮层宽度。 */
val PANEL_WIDTH_LIFT = 310.dp

/** 吊点调整浮层宽度，三个角度框等分。 */
val PANEL_WIDTH_HOOK = 240.dp
