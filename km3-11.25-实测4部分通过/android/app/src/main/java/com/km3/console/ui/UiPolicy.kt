package com.km3.console.ui

import com.km3.console.data.AppUiState
import com.km3.console.data.CommandPhase
import com.km3.console.data.CommandStep
import com.km3.console.data.Freshness
import com.km3.console.link.Channel
import java.math.BigDecimal

const val UNKNOWN_RESULT = "结果未知，请确认设备状态"

fun receiptAgeLabel(receivedAtMs: Long?, nowMs: Long): String = when {
    receivedAtMs == null -> "尚无有效状态"
    receivedAtMs <= 0 || receivedAtMs > nowMs -> "接收时间未知"
    else -> "${(nowMs - receivedAtMs) / 1000} 秒前收到"
}

/** 服务器会话按角色与授权名单放行；没有会话时由台架本地授权放行，设备端校验不变。 */
fun ordinaryControlAllowed(state: AppUiState): Boolean =
    (state.session?.role in setOf("operator", "admin", "superadmin") ||
        (state.benchAuthorized && state.session == null)) &&
    state.selectedDeviceId != null &&
    (state.session == null || state.devices.any { it.id == state.selectedDeviceId }) &&
    state.channel != Channel.OFFLINE && state.freshness == Freshness.FRESH &&
    state.publicIdentity?.selfVerified == true

fun canEmergencyStop(state: AppUiState): Boolean = state.selectedDeviceId != null &&
    state.channel != Channel.OFFLINE

/** Feature support is not permission: trusted key capability is checked by the device. */
fun canShowEstopClear(state: AppUiState): Boolean {
    val snapshot = state.snapshot ?: return false
    return state.selectedDeviceId == snapshot.deviceId && state.channel == Channel.DIRECT &&
        snapshot.channel == Channel.DIRECT && state.freshness == Freshness.FRESH &&
        snapshot.estopStateKnown && snapshot.estopLatched && snapshot.estopClearSupported
}

fun canClearEstop(state: AppUiState): Boolean = canShowEstopClear(state) &&
    state.snapshot?.estopClearBlockers?.isEmpty() == true
    
fun estopClearBlockerLabel(blocker: String): String =
    if (blocker.endsWith(":no_stop_predicate"))
        "实例 ${blocker.removeSuffix(":no_stop_predicate")} 未定义停止判据，无法解除整机急停锁存"
    else "设备报告解除阻塞：$blocker"

fun estopReasonsLabel(reasons: List<String>): String = reasons.takeIf { it.isNotEmpty() }
    ?.joinToString("、") ?: "设备未提供原因"                    

fun freshnessLabel(value: Freshness): String = when (value) {
    Freshness.FRESH -> "新鲜"
    Freshness.STALE -> "陈旧"
    Freshness.OFFLINE -> "离线"
    Freshness.UNKNOWN -> "未知"
}

fun channelLabel(value: Channel): String = when (value) {
    Channel.DIRECT -> "路径 A · 直连"
    Channel.RELAY -> "路径 B · 中转"
    Channel.OFFLINE -> "离线 · 无命令通道"
}

fun stepLabel(step: CommandStep): String {
    if (step.phase == CommandPhase.UNKNOWN || step.result?.executionState == "unknown") return UNKNOWN_RESULT
    step.ack?.let { return if (it.accepted) "ACK · 已受理" else "ACK · 拒绝受理" }
    step.result?.let { result ->
        return when {
            !result.success || step.phase == CommandPhase.FAILED -> "RESULT · 执行失败"
            result.completionBasis == "write_ack" -> "RESULT · 写入已确认，设备动作未核实"
            result.executionState == "confirmed" && result.completionBasis == "feedback_reached" ->
                "RESULT · 反馈达到（按上报来源）"
            else -> "RESULT · 确认依据不足"
        }
    }
    return when (step.phase) {
        CommandPhase.PENDING -> "等待签名与派发"
        CommandPhase.SENT -> "已发出 · 等待 ACK"
        CommandPhase.ACKED -> "ACK · 已受理"
        CommandPhase.CONFIRMED -> "结果已返回 · 查看确认依据"
        CommandPhase.FAILED -> "失败"
        CommandPhase.UNKNOWN -> UNKNOWN_RESULT
    }
}

/** Decimal comparisons preserve range text; absent or malformed limits fail closed. */
fun valueInRange(value: String, minimum: String, maximum: String): Boolean = runCatching {
    val parsed = BigDecimal(value) 
    val min = BigDecimal(minimum)
    val max = BigDecimal(maximum)
    min <= max && parsed >= min && parsed <= max
}.getOrDefault(false)
