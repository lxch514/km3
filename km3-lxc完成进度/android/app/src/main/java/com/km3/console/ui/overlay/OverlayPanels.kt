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
import androidx.compose.foundation.gestures.detectTapGestures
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
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.km3.console.data.BrushDirection
import com.km3.console.data.ConsoleSnapshot
import com.km3.console.data.HookManualDir
import com.km3.console.data.HookTelemetry
import com.km3.console.data.LiftAxis
import com.km3.console.data.LiftRules
import com.km3.console.data.LiftZeroing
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

/** 按住期间按钮底色，比常态深一档。 */
private val ActionPressedBackground = Color(0xFF3742A0)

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

/** 吊点距离与速度右侧数值框宽度，与抬降数值框同档。 */
private val HOOK_VALUE_WIDTH = 50.dp

/** 实测行里「当前速度」「当前距离」的固定宽度，四组按同一列对齐。 */
private val ReadValueWidth = 94.dp

/** 抬降设定行高度，滑轨按整行高度铺开。 */
private val SettingRowHeight = 21.dp

/** 吊点按钮高度，比顶栏按钮略高，手指按得到。 */
private val ActionHeight = 26.dp

/** 抬降使能/失能小按钮的尺寸，塞在组名行里，不额外占一行。 */
private val PowerButtonWidth = 34.dp
private val PowerButtonHeight = 18.dp

/** 使能/失能里「当前生效」那个的底色，比禁用色亮，仍看得出是个按钮。 */
private val PowerActiveBackground = Color(0xFF6E747C)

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

/** 传感器的上行三项、下行四项布局。 */
@Composable
fun RealtimeDataPanel(snapshot: ConsoleSnapshot) {
    val fields = snapshot.sensors
    Column(verticalArrangement = Arrangement.spacedBy(4.dp)) {
        SensorRow(fields.take(3))
        SensorRow(fields.drop(3).take(4))
    }
}

/** 传感器一行四个槽位，不足的留空。 */
@Composable
private fun SensorRow(rowFields: List<SensorField>) {
    Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(4.dp)) {
        rowFields.forEach { field ->
            SensorCell(field, Modifier.weight(1f))
        }
        repeat(4 - rowFields.size) { Spacer(Modifier.weight(1f)) }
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
 * @param snapshot 设备遥测快照，毛刷方向只取继电器逐路回读
 * @param frame 最近一帧遥控读数，只用来显示后两项旋钮当前值
 */
@Composable
fun RealtimeStatusPanel(snapshot: ConsoleSnapshot, frame: RcFrame?) {
    // 毛刷方向只认回读：遥控拨到某一档不等于继电器真的吸合，回读不可用就报未接入。
    val brush = snapshot.brush.direction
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

/** 抬降四组：本次行程与速度可设，速度只在本机记录。 */
@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun LiftPanel(overlay: OverlayState, snapshot: ConsoleSnapshot) {
    var editing by remember { mutableStateOf<LiftEdit?>(null) }
    // 首次拿到的有效读数自动记成该组的零点，之后读数都相对它折算；界面不设按钮。
    LaunchedEffect(snapshot.lift) {
        LiftAxis.values().forEach { axis ->
            val channel = snapshot.lift.firstOrNull { it.axis == axis }
            overlay.captureLiftZeroOnce(axis, channel?.currentHeight, channel?.currentTurns)
        }
    }
    // 滑轨只占行高的可视部分，触摸区仍按整行铺开，四组才能一屏放下。
    CompositionLocalProvider(LocalMinimumInteractiveComponentEnforcement provides false) {
        Column(
            modifier = Modifier.fillMaxWidth(),
            verticalArrangement = Arrangement.spacedBy(1.dp),
        ) {
            LiftAxis.values().forEach { axis ->
                val setting = overlay.liftSetting(axis)
                val feedback = snapshot.lift.firstOrNull { it.axis == axis }
                // 四组都有读零基准：机身只有距离，毛刷与刮条另有编码器圈数。
                val zero = overlay.liftZeroOf(axis)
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
                        Text(axisLabel(axis), color = Color.White, fontSize = PanelTitleSize, maxLines = 1)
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
                        } else {
                            // 没有提示就把中间撑开，使能/失能靠到行尾。
                            Spacer(Modifier.weight(1f))
                        }
                        // 前后机身各自带一组使能/失能，灰底那个就是当前生效的状态。
                        if (axis == LiftAxis.BODY_FRONT || axis == LiftAxis.BODY_REAR) {
                            val powered = overlay.liftPowered(axis)
                            Spacer(Modifier.width(5.dp))
                            PowerButton("使能", powered) { overlay.setLiftPower(axis, true) }
                            Spacer(Modifier.width(3.dp))
                            PowerButton("失能", !powered) { overlay.setLiftPower(axis, false) }
                        }
                    }
                    // 实测行：速度、距离固定宽度对齐；毛刷与刮条再跟一项编码器圈数。
                    Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
                        ReadValue(
                            label = "当前速度",
                            value = feedback?.currentSpeed?.let {
                                "${LiftRules.displayFromRpm(axis, it).roundToInt()} ${LiftRules.displaySpeedUnit(axis)}"
                            }.orEmpty(),
                            modifier = Modifier.width(ReadValueWidth),
                        )
                        ReadValue(
                            label = "当前距离",
                            value = LiftZeroing.heightM(feedback?.currentHeight, zero)
                                ?.let { millimeters(it) }.orEmpty(),
                            modifier = Modifier.width(ReadValueWidth),
                        )
                        if (axis == LiftAxis.BRUSH || axis == LiftAxis.STRIP) {
                            ReadValue(
                                label = "当前圈数",
                                value = turnsText(LiftZeroing.turns(feedback?.currentTurns, zero)),
                                // 右侧留出余量，真实圈数写进去也不会顶到框边。
                                modifier = Modifier.weight(1f).padding(end = 6.dp),
                            )
                        }
                    }
                    // 滑轨值就是这一次运行要走的行程，不是要走到哪个位置；拖回 0 即不设置。
                    // 机身按毫米显示，毛刷与刮条按输出轴圈数显示。
                    val distanceDisplay = LiftRules.displayDistance(axis, setting.stepM)
                    val distanceDisplayMax = LiftRules.displayDistanceMax(axis)
                    val distanceStep = LiftRules.displayDistanceStep(axis)
                    SettingRow(
                        label = if (axis == LiftAxis.BRUSH || axis == LiftAxis.STRIP) "抬降圈数" else "抬降距离",
                        text = stepText(distanceDisplay, LiftRules.displayDistanceUnit(axis)),
                        value = (distanceDisplay ?: 0.0).toFloat(),
                        range = 0f..distanceDisplayMax.toFloat(),
                        steps = ((distanceDisplayMax / distanceStep).roundToInt() - 1).coerceAtLeast(1),
                        onChange = {
                            overlay.setLiftStep(axis, LiftRules.stepMFromDisplay(axis, it.toDouble().takeIf { value -> value > 0.001 }))
                        },
                        onFinish = { overlay.saveLift() },
                        onEdit = { editing = LiftEdit(axis, LiftEditKind.DISTANCE) },
                    )
                    val speedDisplay = LiftRules.displayFromRpm(axis, setting.speedRpm)
                    val speedMax = LiftRules.speedDisplayMax(axis)
                    SettingRow(
                        label = "抬降速度",
                        text = speedText(speedDisplay, LiftRules.displaySpeedUnit(axis)),
                        value = speedDisplay.toFloat(),
                        range = 0f..speedMax.toFloat(),
                        steps = ((speedMax / LiftRules.speedDisplayStep(axis)).roundToInt() - 1).coerceAtLeast(1),
                        onChange = {
                            overlay.setLiftSpeed(
                                axis,
                                LiftRules.rpmFromDisplay(axis, LiftRules.snapDisplaySpeed(axis, it.toDouble())),
                            )
                        },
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
        if (edit.kind == LiftEditKind.DISTANCE) {
            val displayUnit = LiftRules.displayDistanceUnit(axis)
            NumberDialog(
                title = "${axisLabel(axis)}本次${if (displayUnit == "圈") "抬降圈数" else "抬降距离"}",
                unit = displayUnit,
                initial = (LiftRules.displayDistance(axis, setting.stepM) ?: 0.0).let {
                    if (displayUnit == "圈") String.format(Locale.US, "%.1f", it) else it.roundToInt().toString()
                },
                min = 0.0,
                max = LiftRules.displayDistanceMax(axis),
                parse = LiftRules::parseSpeed,
                onDismiss = { editing = null },
                onConfirm = {
                    // 按界面单位收，落设定时换算成米；0 表示不设置。
                    overlay.setLiftStep(axis, LiftRules.stepMFromDisplay(axis, it))
                    overlay.saveLift()
                    editing = null
                },
            )
        } else {
            val displayUnit = LiftRules.displaySpeedUnit(axis)
            NumberDialog(
                title = "${axisLabel(axis)}抬降速度",
                unit = displayUnit,
                initial = LiftRules.displayFromRpm(axis, setting.speedRpm).roundToInt().toString(),
                min = 0.0,
                max = LiftRules.speedDisplayMax(axis),
                parse = LiftRules::parseSpeed,
                onDismiss = { editing = null },
                onConfirm = {
                    overlay.setLiftSpeed(axis, LiftRules.rpmFromDisplay(axis, it))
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

/** 吊点三个角度、当前步数、姿态归零与辅助开关。 */
@Composable
fun HookPanel(telemetry: HookTelemetry, overlay: OverlayState) {
    var editingHook by remember { mutableStateOf<HookEdit?>(null) }
    val reference = overlay.hookReference
    val assist = overlay.assistEnabled
    // 三个角度显示的是「相对归零基准」的角度，方便现场读数；
    // 辅助的判据是实测俯仰角（见 VideoScreen 的辅助循环），两者互不影响。
    val pitch = relativeAngle(telemetry.attitude.pitchDeg, reference?.pitchDeg, false)
    // 能开辅助的两个前提：姿态有数、吊点在线；已经开着时永远允许关掉。
    val canAssist = telemetry.imuOnline && telemetry.suspensionOnline
    // 没有辅助文案时，把「为什么用不了」写出来；吊点状态格子已撤，提示行兼作状态说明。
    val status = buildList {
        if (!telemetry.suspensionOnline) add("吊点未接入")
        if (telemetry.note.isNotBlank()) add(telemetry.note)
    }.joinToString("；")
    val hint = overlay.assistNote.ifBlank { status }
    Column(verticalArrangement = Arrangement.spacedBy(4.dp)) {
        Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(4.dp)) {
            AngleCell("俯仰角", pitch, Modifier.weight(1f))
            AngleCell("横滚角", relativeAngle(telemetry.attitude.rollDeg, reference?.rollDeg, false), Modifier.weight(1f))
            AngleCell("航向角", relativeAngle(telemetry.attitude.yawDeg, reference?.yawDeg, true), Modifier.weight(1f))
        }
        Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(4.dp)) {
            // 距离与速度用标签 + 可点数值框，标签常驻；点数值才弹输入框。
            HookValueField(
                label = "距离(mm)",
                text = overlay.hookDistanceMm?.roundToInt()?.toString() ?: "—",
                onClick = { editingHook = HookEdit.DISTANCE },
                modifier = Modifier.weight(1f),
            )
            HookValueField(
                label = "速度(脉冲/秒)",
                text = overlay.hookSpeedPulsesS?.roundToInt()?.toString() ?: "—",
                onClick = { editingHook = HookEdit.SPEED },
                modifier = Modifier.weight(1.2f),
            )
        }
        Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(4.dp)) {
            ActionButton(
                label = "离开",
                enabled = telemetry.suspensionOnline,
                onClick = { overlay.startManual(HookManualDir.AWAY) },
                modifier = Modifier.weight(0.85f),
            )
            ActionButton(
                label = "靠近",
                enabled = telemetry.suspensionOnline,
                onClick = { overlay.startManual(HookManualDir.NEAR) },
                modifier = Modifier.weight(0.85f),
            )
            ActionButton(
                label = "停止",
                enabled = overlay.manualDir != null,
                onClick = { overlay.stopManual() },
                modifier = Modifier.weight(0.85f),
            )
            ActionButton(
                "姿态归零",
                hasAnyAngle(telemetry.attitude),
                {
                    // 只把显示读数归零；辅助按实测俯仰角判断，不受这个基准影响。
                    overlay.setHookReference(telemetry.attitude)
                    overlay.noteAssist("已归零：三轴读数清零，可以开启辅助")
                },
                Modifier.weight(1.15f),
            )
            ActionButton(
                label = if (assist) "关闭辅助" else "开启辅助",
                enabled = assist || canAssist,
                onClick = {
                    // 现场流程是先手动摆正、再归零、最后开辅助；没归零只提示，不直接开。
                    if (!assist && reference == null) {
                        overlay.noteAssist("请先姿态归零，再开启辅助")
                    } else {
                        overlay.enableAssist(!assist)
                    }
                },
                modifier = Modifier.weight(1.15f),
            )
        }
        if (hint.isNotBlank()) {
            Text(hint, color = LabelColor, fontSize = PanelLabelSize, maxLines = 2, overflow = TextOverflow.Ellipsis)
        }
    }

    when (editingHook) {
        HookEdit.DISTANCE -> NumberDialog(
            title = "吊点距离",
            unit = "mm",
            initial = overlay.hookDistanceMm?.roundToInt()?.toString().orEmpty(),
            min = 0.0,
            max = HOOK_DISTANCE_INPUT_MAX,
            parse = LiftRules::parseSpeed,
            onDismiss = { editingHook = null },
            onConfirm = {
                overlay.setHookDistance(it.takeIf { value -> value > 0.0 })
                editingHook = null
            },
        )
        HookEdit.SPEED -> NumberDialog(
            title = "吊点速度",
            unit = "脉冲/秒",
            initial = overlay.hookSpeedPulsesS?.roundToInt()?.toString().orEmpty(),
            min = 0.0,
            max = HOOK_SPEED_INPUT_MAX,
            parse = LiftRules::parseSpeed,
            onDismiss = { editingHook = null },
            onConfirm = {
                overlay.setHookSpeed(it.takeIf { value -> value > 0.0 })
                editingHook = null
            },
        )
        null -> Unit
    }
}

/** 正在编辑的吊点设定项。 */
private enum class HookEdit { DISTANCE, SPEED }

/** 吊点距离输入框上限，毫米。 */
private const val HOOK_DISTANCE_INPUT_MAX = 1000.0

/** 吊点速度输入框上限，脉冲每秒。 */
private const val HOOK_SPEED_INPUT_MAX = 500000.0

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

// 吊点距离与速度：标签常驻，右侧数值框可点，点开和抬降速度一样弹输入框。
@Composable
private fun HookValueField(
    label: String,
    text: String,
    onClick: () -> Unit,
    modifier: Modifier = Modifier,
) {
    Row(
        modifier.height(ActionHeight),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        Text(
            label,
            color = LabelColor,
            fontSize = PanelLabelSize,
            maxLines = 1,
            modifier = Modifier.weight(1f),
        )
        Spacer(Modifier.width(2.dp))
        Box(
            Modifier.width(HOOK_VALUE_WIDTH)
                .height(ActionHeight)
                .clip(RoundedCornerShape(3.dp))
                .background(Color(0x33000000))
                .clickable(onClick = onClick),
            contentAlignment = Alignment.Center,
        ) {
            Text(text, color = ValueColor, fontSize = PanelValueSize, maxLines = 1)
        }
    }
}

// 按住即走、松手即停的按钮：按下与抬起各回一次，判定与下发都在页面层。
@Composable
private fun HoldButton(
    label: String,
    enabled: Boolean,
    onPress: () -> Unit,
    onRelease: () -> Unit,
    modifier: Modifier = Modifier,
) {
    var pressed by remember { mutableStateOf(false) }
    Box(
        modifier = modifier.height(ActionHeight)
            .clip(RoundedCornerShape(4.dp))
            .background(
                when {
                    !enabled -> ActionDisabledBackground
                    pressed -> ActionPressedBackground
                    else -> ActionBackground
                },
            )
            .pointerInput(enabled) {
                if (!enabled) return@pointerInput
                detectTapGestures(
                    onPress = {
                        pressed = true
                        onPress()
                        try {
                            tryAwaitRelease()
                        } finally {
                            pressed = false
                            onRelease()
                        }
                    },
                )
            },
        contentAlignment = Alignment.Center,
    ) {
        Text(label, color = if (enabled) Color.White else LabelColor, fontSize = PanelValueSize, maxLines = 1)
    }
}

// 抬降使能/失能小按钮：当前生效的那个画成灰底，另一个保持蓝底，按一下就换边。
@Composable
private fun PowerButton(label: String, active: Boolean, onClick: () -> Unit) {
    Box(
        modifier = Modifier.width(PowerButtonWidth).height(PowerButtonHeight)
            .clip(RoundedCornerShape(3.dp))
            .background(if (active) PowerActiveBackground else ActionBackground)
            .clickable(onClick = onClick),
        contentAlignment = Alignment.Center,
    ) {
        Text(
            text = label,
            color = Color.White,
            fontSize = PanelLabelSize,
            maxLines = 1,
        )
    }
}

// 米换算成毫米，按整数显示。
private fun millimeters(meters: Double): String = "${(meters * 1000.0).roundToInt()} mm"

// 编码器圈数保留一位小数，没有反馈就留空。
private fun turnsText(turns: Double?): String =
    turns?.let { String.format(Locale.US, "%.1f", it) }.orEmpty()

// 本次增量没设时显示「—」，设了才写当前轴的显示单位。
private fun stepText(value: Double?, unit: String): String = if (value == null) {
    "—"
} else if (unit == "圈") {
    String.format(Locale.US, "%.1f 圈", value)
} else {
    "${value.roundToInt()} $unit"
}

// 速度设定按当前轴的显示单位写，去掉小数让数值框放得下。
private fun speedText(value: Double, unit: String): String = "${value.roundToInt()} $unit"

/** 实时数据浮层宽度。 */
val PANEL_WIDTH_TELEMETRY = 310.dp

/** 实时状态浮层宽度，三个框等分。 */
val PANEL_WIDTH_STATUS = 250.dp

/** 抬降浮层宽度。 */
val PANEL_WIDTH_LIFT = 310.dp

/** 吊点调整浮层宽度，三角度框与按钮按此宽度等分。 */
val PANEL_WIDTH_HOOK = 300.dp
