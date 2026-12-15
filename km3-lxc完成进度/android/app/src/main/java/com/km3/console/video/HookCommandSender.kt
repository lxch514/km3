/**
 * @file HookCommandSender.kt
 * @brief 吊点命令发送层：取统一单例仓库，过闸门后下发绝对步数与停止，失败原因如实记录。
 * @hardware H30、G30 遥控器，Android；吊点 IM57EC20（CANopen 0x16，can1 1 Mbps）
 * @note 发 suspension.set_position 与 motion.stop；不做重试，不造增量语义，不新建停止通路。
 */
package com.km3.console.video

import android.content.Context
import android.util.Log
import com.km3.console.data.AppUiState
import com.km3.console.data.Freshness
import com.km3.console.data.HookCommand
import com.km3.console.data.HookTargets
import com.km3.console.data.TargetCapability
import com.km3.console.data.TargetControlPolicy
import dagger.hilt.android.EntryPointAccessors
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.flow.StateFlow

/** 吊点命令发送器，随页面创建，状态流直接给界面读。 */
class HookCommandSender(context: Context) {

    private val repository = EntryPointAccessors
        .fromApplication(context.applicationContext, LiftEntryPoint::class.java)
        .repository()

    /** 仓库状态，界面据此拿快照、能力与新鲜度。 */
    val state: StateFlow<AppUiState> = repository.state

    // 仓库初始化，内部已幂等。
    suspend fun initialize() {
        repository.initialize()
    }

    // 下发一条绝对步数目标；返回 null 表示已写出，否则是没发出去的原因。
    suspend fun move(target: TargetCapability?, steps: Int): String? {
        val current = state.value
        val blocked = blockedReason(target)
        if (blocked != null) {
            Log.i(TAG, "吊点命令未发送：$blocked")
            return blocked
        }
        val command = HookCommand.Move(checkNotNull(target).targetId, steps)
        return try {
            repository.sendCommand(
                type = HookTargets.MOVE,
                params = mapOf(
                    "target_id" to command.targetId,
                    "position_steps" to command.steps.toString(),
                ),
                timeoutMs = current.settings.commandTimeoutMs,
            )
            null
        } catch (cancelled: CancellationException) {
            throw cancelled
        } catch (error: Exception) {
            Log.w(TAG, "吊点命令失败：${error.message ?: error.javaClass.simpleName}")
            error.message ?: error.javaClass.simpleName
        }
    }

    // 停止吊点：与位置命令同一条独立停止路由，不排队等前一条。
    suspend fun stop(target: TargetCapability?): String? {
        val current = state.value
        val blocked = stopBlockedReason(target)
        if (blocked != null) {
            Log.i(TAG, "吊点停止未发送：$blocked")
            return blocked
        }
        return try {
            repository.sendCommand(
                type = HookTargets.STOP,
                params = mapOf("target_id" to checkNotNull(target).targetId),
                timeoutMs = current.settings.commandTimeoutMs,
            )
            null
        } catch (cancelled: CancellationException) {
            throw cancelled
        } catch (error: Exception) {
            Log.w(TAG, "吊点停止失败：${error.message ?: error.javaClass.simpleName}")
            error.message ?: error.javaClass.simpleName
        }
    }

    // 位置命令的闸门：缺一条就整条不发，原因交给界面显示。
    fun blockedReason(target: TargetCapability?): String? = when {
        target == null -> "未接入吊点"
        state.value.selectedDeviceId == null -> "未选择设备，吊点命令未发送"
        state.value.freshness != Freshness.FRESH -> "设备状态不是新鲜状态（${state.value.freshness}），吊点命令未发送"
        HookTargets.MOVE !in state.value.capabilities -> "设备未声明吊点定位能力，吊点命令未发送"
        HookTargets.STOP !in state.value.capabilities -> "设备未声明停止能力，吊点命令未发送（fail-closed）"
        TargetControlPolicy.suspensionRange(target) == null -> "设备未发布吊点步数范围，吊点命令未发送"
        !HookTargets.movable(target) -> "吊点不可用或缺少命令能力，吊点命令未发送（fail-closed）"
        else -> null
    }

    // 停止的闸门比位置松：只要实例声明了停止并且当前可用，就允许停下。
    private fun stopBlockedReason(target: TargetCapability?): String? = when {
        target == null -> "未接入吊点"
        state.value.selectedDeviceId == null -> "未选择设备，吊点停止未发送"
        HookTargets.STOP !in target.commands -> "吊点未声明停止能力，停止未发送"
        else -> null
    }

    private companion object {
        private const val TAG = "Km3HookCmd"
    }
}
