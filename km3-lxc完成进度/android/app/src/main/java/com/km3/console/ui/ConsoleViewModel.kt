package com.km3.console.ui

import androidx.lifecycle.ViewModel
import androidx.lifecycle.viewModelScope
import com.km3.console.BuildConfig
import com.km3.console.diagnostics.AppStatusTrace
import com.km3.console.diagnostics.StatusTrace
import com.km3.console.data.EstopClearConfirmation
import com.km3.console.data.ConsoleRepository
import com.km3.console.data.LocalStore
import com.km3.console.data.SiteSettings
import com.km3.console.modules.ConsoleModule
import dagger.hilt.android.lifecycle.HiltViewModel
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.launch
import java.security.SecureRandom
import javax.inject.Inject

data class UiFeedback(val busy: Boolean = false, val message: String? = null,
                      val exportText: String? = null, val debugEnabled: Boolean = false,
                      val statusTraceText: String? = null, val estopClearConfirmation: EstopClearConfirmation? = null)

@HiltViewModel
class ConsoleViewModel @Inject constructor(
    private val repository: ConsoleRepository,
    private val store: LocalStore,
    val modules: Set<@JvmSuppressWildcards ConsoleModule>,
) : ViewModel() {
    val state = repository.state
    private val mutableFeedback = MutableStateFlow(UiFeedback())
    val feedback = mutableFeedback.asStateFlow()

    // 启动不走 busy 闸门：初始化一慢，界面就会一直显示不确定进度条，白白烧掉一个核。
    init { viewModelScope.launch { runCatching { repository.initialize() }; enableDebug(store.debugEnabled()) } }

    /** Ordinary actions have a UI admission guard; ESTOP has its own immediate launch. */
    private fun run(failureMessage: String = "操作未完成，请检查连接、权限或配置", action: suspend () -> Unit) {
        if (mutableFeedback.value.busy) return
        mutableFeedback.value = mutableFeedback.value.copy(busy = true, message = null)
        viewModelScope.launch {
            try { action() }
            catch (cancelled: CancellationException) { throw cancelled }
            catch (_: Exception) {
                mutableFeedback.value = mutableFeedback.value.copy(message = failureMessage)
            } finally { mutableFeedback.value = mutableFeedback.value.copy(busy = false) }
        }
    }

    fun login(username: String, password: CharArray, settings: SiteSettings) {
        if (mutableFeedback.value.busy) { password.fill('\u0000'); return }
        run {
            try { repository.saveSettings(settings); repository.login(username, password) }
            finally { password.fill('\u0000') }
        }
    }
    fun logout() = run { repository.logout() }
    fun refresh() = run { repository.refreshDevices() }
    fun select(device: String) = run { repository.selectDevice(device) }
    fun save(settings: SiteSettings) = run {
        repository.saveSettings(settings)
        mutableFeedback.value = mutableFeedback.value.copy(message = "连接设置已保存")
    }
    fun prepareKey() = run("硬件签名密钥不可用，请检查 TEE、证明要求及管理员本机策略") {
        val challenge = ByteArray(32).also(SecureRandom()::nextBytes)
        repository.prepareSigningKey(challenge)
        mutableFeedback.value = mutableFeedback.value.copy(message = "签名密钥已就绪，请人工核对公开指纹并预置授权")
    }
    fun send(type: String, params: Map<String, String>) = run {
        check(ordinaryControlAllowed(state.value))
        repository.sendCommand(type, params, timeoutMs = state.value.settings.commandTimeoutMs)
    }
    fun estop(startedAtNanos: Long? = null) {
        viewModelScope.launch {
            try { repository.emergencyStop(startedAtNanos) }
            catch (cancelled: CancellationException) { throw cancelled }
            catch (_: Exception) {
                mutableFeedback.value = mutableFeedback.value.copy(message = "急停未取得确认，请确认设备状态")
            }
        }
    }
    fun requestEstopClear() = run("无法准备解除急停锁存，请检查路径 A 和设备状态") {
        check(canClearEstop(state.value))
        val confirmation = repository.prepareEstopClear()
        mutableFeedback.value = mutableFeedback.value.copy(estopClearConfirmation = confirmation)
    }
    fun cancelEstopClear() {
        mutableFeedback.value = mutableFeedback.value.copy(estopClearConfirmation = null)
    }
    fun confirmEstopClear() {
        if (mutableFeedback.value.busy) return
        val confirmation = mutableFeedback.value.estopClearConfirmation ?: return
        cancelEstopClear() // One deliberate confirmation authorizes at most one newly signed command.
        run("解除急停锁存未取得确认，请查看命令记录并确认设备状态") {
            repository.clearEstop(confirmation)
        }
    }
    private fun enableDebug(enabled: Boolean) {
        mutableFeedback.value = mutableFeedback.value.copy(debugEnabled = BuildConfig.DEBUG && enabled)
    }
    fun unlockDebug() = run {
        check(BuildConfig.DEBUG && state.value.session?.role in setOf("admin", "superadmin"))
        store.setDebugEnabled(true); enableDebug(true)
    }
    fun signOnly(type: String, params: Map<String, String>, untrusted: Boolean = false) = run {
        check(BuildConfig.DEBUG && state.value.session?.role in setOf("admin", "superadmin"))
        check(mutableFeedback.value.debugEnabled)
        val signed = repository.signForExport(type, params, 3, state.value.settings.commandTimeoutMs, useUntrustedKey = untrusted)
        mutableFeedback.value = mutableFeedback.value.copy(exportText = signed.envelopeJson,
            message = "公开签名 envelope 已生成，尚未发送")
    }
    private fun traceAllowed() = StatusTrace.exportAllowed(BuildConfig.DEBUG,
        mutableFeedback.value.debugEnabled, state.value.session?.role)

    private fun traceAccessOrReject(): Boolean {
        if (traceAllowed()) return true
        mutableFeedback.value = mutableFeedback.value.copy(statusTraceText = null,
            message = "当前无权使用状态观测，请检查登录、管理员权限及诊断开关")
        return false
    }
    private fun traceRun(action: () -> Unit) {
        // Reject before the busy guard, and recheck after coroutine scheduling.
        if (!traceAccessOrReject()) return
        run { if (traceAccessOrReject()) action() }
    }
    fun beginStatusTrace() = traceRun {
        val started = runCatching { AppStatusTrace.process.begin() }.getOrDefault(false)
        mutableFeedback.value = mutableFeedback.value.copy(statusTraceText = null,
            message = if (started) "路径 A 状态观测已开始，请切换到状态页" else "观测窗口未开始，已有窗口请先结束")
    }
    fun endStatusTrace() = traceRun {
        val ended = runCatching { AppStatusTrace.process.end() }.getOrDefault(false)
        mutableFeedback.value = mutableFeedback.value.copy(
            message = if (ended) "状态观测窗口已结束，可显示公开追踪" else "没有活动观测窗口")
    }
    fun exportStatusTrace() = traceRun {
        val text = runCatching { AppStatusTrace.process.publicJson() }.getOrNull()
        if (!traceAccessOrReject()) return@traceRun
        mutableFeedback.value = mutableFeedback.value.copy(statusTraceText = text,
            message = if (text == null) "暂无可显示的观测窗口" else "公开追踪仅在本页显示；Compose 提交不代表屏幕帧显示")
    }

    fun exportIdentity() = run {
        val key = checkNotNull(state.value.publicIdentity)
        // Public metadata only. No ticket, password, private key or sequence-store export.
        val json = org.json.JSONObject().put("key_id", key.keyId).put("spki_der_base64", key.spkiBase64)
            .put("attestation_chain_base64", org.json.JSONArray(key.attestationChainBase64))
            .put("security_level", key.securityLevel).put("self_verified", key.selfVerified)
            .put("attestation_challenge_base64", key.attestationChallengeBase64 ?: org.json.JSONObject.NULL)
            .put("signing_policy", key.signingPolicy).put("attestation_status", key.attestationStatus)
            .put("device_binding_sha256", key.deviceBindingSha256 ?: org.json.JSONObject.NULL)
            .put("device_build_fingerprint", key.deviceBuildFingerprint ?: org.json.JSONObject.NULL)
            .put("certificate_chain_is_attestation_proof", false)
        mutableFeedback.value = mutableFeedback.value.copy(exportText = json.toString(2))
    }
}
