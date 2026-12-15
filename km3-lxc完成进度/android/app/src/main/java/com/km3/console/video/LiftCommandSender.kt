/**
 * @file LiftCommandSender.kt
 * @brief 遥控抬降命令的发送层：取统一单例仓库，过闸门后逐条下发，失败原因如实记录。
 * @hardware H30、G30 遥控器，Android
 * @note 发 lift.set_position、motion.stop 与 lift.set_enabled；不做重试，不做增量位置流。
 */
package com.km3.console.video

import android.content.Context
import android.util.Log
import com.km3.console.data.AppUiState
import com.km3.console.data.ConsoleRepository
import com.km3.console.data.Freshness
import com.km3.console.data.LiftAxis
import com.km3.console.data.LiftCommand
import com.km3.console.data.LiftTargets
import com.km3.console.data.TargetCapability
import dagger.hilt.EntryPoint
import dagger.hilt.InstallIn
import dagger.hilt.android.EntryPointAccessors
import dagger.hilt.components.SingletonComponent
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.flow.StateFlow
import java.util.Locale

/** 从 Hilt 取唯一仓库的入口，不新建 Repository，也不用 ViewModel。 */
@EntryPoint
@InstallIn(SingletonComponent::class)
interface LiftEntryPoint {

    /** 应用级单例仓库。 */
    fun repository(): ConsoleRepository
}

/** 抬降命令发送器，随页面创建，状态流直接给界面读。 */
class LiftCommandSender(context: Context) {

    private val repository = EntryPointAccessors
        .fromApplication(context.applicationContext, LiftEntryPoint::class.java)
        .repository()

    /** 仓库状态，界面据此拿快照、能力与新鲜度。 */
    val state: StateFlow<AppUiState> = repository.state

    // 仓库初始化，内部已幂等。
    suspend fun initialize() {
        repository.initialize()
    }

    // 过闸门后逐条下发；一条失败不影响同组另一条。返回 null 表示都发出去了，否则是失败原因。
    suspend fun send(axis: LiftAxis, commands: List<LiftCommand>, targets: List<TargetCapability>): String? {
        if (commands.isEmpty()) return null
        val current = state.value
        val blocked = blockedReason(current, targets)
        if (blocked != null) {
            Log.i(TAG, "抬降命令未发送：$blocked")
            return blocked
        }
        var sent = 0
        var failure: String? = null
        for (command in commands) {
            try {
                when (command) {
                    is LiftCommand.Move -> repository.sendCommand(
                        type = "lift.set_position",
                        params = moveParams(command),
                        timeoutMs = current.settings.commandTimeoutMs,
                    )
                    is LiftCommand.Stop -> repository.sendCommand(
                        type = "motion.stop",
                        params = mapOf("target_id" to command.targetId),
                        timeoutMs = current.settings.commandTimeoutMs,
                    )
                    is LiftCommand.SetEnabled -> repository.sendCommand(
                        type = "lift.set_enabled",
                        params = mapOf(
                            "target_id" to command.targetId,
                            "enabled" to command.enabled.toString(),
                        ),
                        timeoutMs = current.settings.commandTimeoutMs,
                    )
                }
                sent += 1
            } catch (cancelled: CancellationException) {
                throw cancelled
            } catch (error: Exception) {
                // 只记第一条原因，异常消息本身就是中文拒绝原因。
                if (failure == null) failure = error.message ?: error.javaClass.simpleName
            }
        }
        if (failure != null) Log.w(TAG, "抬降命令失败（$axis）：$failure（已发送 $sent/${commands.size}）")
        return failure
    }

    /**
     * 一组关节的使能/失能：逐条下发，一条失败不影响同组另一条。
     * 闸门只看设备是否声明了 lift.set_enabled 且状态新鲜，不看行程是否可用。
     */
    suspend fun sendPower(axis: LiftAxis, targets: List<TargetCapability>, enabled: Boolean): String? {
        val current = state.value
        val blocked = powerBlockedReason(current, targets)
        if (blocked != null) {
            Log.i(TAG, "抬降使能命令未发送：$blocked")
            return blocked
        }
        val commands = targets.map { LiftCommand.SetEnabled(it.targetId, enabled) }
        var sent = 0
        var failure: String? = null
        for (command in commands) {
            try {
                repository.sendCommand(
                    type = "lift.set_enabled",
                    params = mapOf(
                        "target_id" to command.targetId,
                        "enabled" to command.enabled.toString(),
                    ),
                    timeoutMs = current.settings.commandTimeoutMs,
                )
                sent += 1
            } catch (cancelled: CancellationException) {
                throw cancelled
            } catch (error: Exception) {
                // 只记第一条原因，异常消息本身就是中文拒绝原因。
                if (failure == null) failure = error.message ?: error.javaClass.simpleName
            }
        }
        if (failure != null) Log.w(TAG, "抬降使能命令失败（$axis）：$failure（已发送 $sent/${commands.size}）")
        return failure
    }

    // 使能闸门：与位置命令分开判定，缺能力就整组不发。
    private fun powerBlockedReason(current: AppUiState, targets: List<TargetCapability>): String? = when {
        current.selectedDeviceId == null -> "未选择设备，使能命令未发送"
        current.freshness != Freshness.FRESH -> "设备状态不是新鲜状态（${current.freshness}），使能命令未发送"
        "lift.set_enabled" !in current.capabilities -> "设备未声明关节使能能力，使能命令未发送"
        !LiftTargets.powerable(targets) -> "目标缺少使能能力，使能命令未发送（fail-closed）"
        else -> null
    }

    // 位置命令的三个必填参数外加可选速度；速度为 0 就不带这个键，让设备沿用实例配置。
    private fun moveParams(command: LiftCommand.Move): Map<String, String> {
        val params = mutableMapOf(
            "target_id" to command.targetId,
            "position" to String.format(Locale.US, "%.3f", command.positionMm),
            "unit" to command.unit,
        )
        if (command.speedMmS > 0.0) {
            params["speed"] = String.format(Locale.US, "%.3f", command.speedMmS)
        }
        return params
    }

    // 发送前闸门：缺一条就整组不发，返回中文原因；界面用它解释为什么不动。
    fun blockedReasonFor(targets: List<TargetCapability>): String? = blockedReason(state.value, targets)

    // 闸门的具体判定，传进来的状态与发送时同一份。
    private fun blockedReason(current: AppUiState, targets: List<TargetCapability>): String? = when {
        current.selectedDeviceId == null -> "未选择设备，抬降命令未发送"
        current.freshness != Freshness.FRESH -> "设备状态不是新鲜状态（${current.freshness}），抬降命令未发送"
        "lift.set_position" !in current.capabilities -> "设备未声明抬降位置能力，抬降命令未发送"
        "motion.stop" !in current.capabilities -> "设备未声明停止能力，抬降命令未发送（fail-closed）"
        !LiftTargets.movable(targets) -> "目标缺少停止能力或不可用，抬降命令未发送（fail-closed）"
        else -> null
    }

    private companion object {
        private const val TAG = "Km3LiftCmd"
    }
}
