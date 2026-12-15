package com.km3.console.data

import com.km3.console.BuildConfig
import com.km3.console.diagnostics.AppEmergencyStopTrace
import com.km3.console.diagnostics.AppStatusTrace
import com.km3.console.diagnostics.StatusTrace
import com.km3.console.link.Channel
import com.km3.console.router.CommandRouter
import com.km3.console.security.*
import kotlinx.coroutines.*
import kotlinx.coroutines.flow.*
import java.math.BigInteger

class DefaultConsoleRepository(private val direct: CommandTransport, private val server: ServerGateway,
    private val store: LocalStore, private val signer: CommandSigner, private val clock: ConsoleClock,
    private val scope: CoroutineScope, private val history: CommandHistoryDao? = null,
    private val debugSigner: CommandSigner? = null,
    private val authorization: ControlAuthorizationSource = ServerAuthorizationSource()) : ConsoleRepository {
    // 台架授权只在本机开关，注销即撤销。复合授权里要单独取出来，否则界面读不到是否放行。
    private val bench = (authorization as? LocalBenchAuthorizationSource)
        ?: (authorization as? CompositeAuthorizationSource)?.bench
    private val router = CommandRouter(direct, server, clock, scope, journal = if (history == null) null else { records -> persistHistory(records) })
    private val factory = CommandFactory(signer, store, clock)
    private val mutableState = MutableStateFlow(AppUiState())
    override val state: StateFlow<AppUiState> = mutableState.asStateFlow()
    private val retiredBoots = mutableSetOf<String>()
    private var initialized = false
    private var explicitlySignedOut = false
    private var sessionGeneration = 0L
    private var recoveryJob: Job? = null
    @Volatile private var historyHealthy = true
    init {
        scope.launch { router.records.collect { records ->
            mutableState.update { it.copy(commands = records, notice = records.lastOrNull()?.latest?.message
                ?.takeIf { message -> message == CommandRouter.EMERGENCY_OFFLINE } ?: it.notice) }
        } }
        // Optional history IO never blocks the UI projection or emergency command path.
        scope.launch { router.records.collect { records ->
            try { persistHistory(records) }
            catch (cancelled: CancellationException) { throw cancelled }
            catch (_: Exception) { /* failure is surfaced by persistHistory; keep collecting evidence */ }
        } }
        scope.launch { router.channel.collect { next ->
            mutableState.update { previous ->
                if (previous.channel == next) previous else previous.copy(channel = next,
                    snapshot = null, capabilities = emptySet(),
                    freshness = if (next == Channel.OFFLINE) Freshness.OFFLINE else Freshness.UNKNOWN,
                    notice = if (previous.notice == CommandRouter.EMERGENCY_OFFLINE) previous.notice
                        else if (previous.channel != Channel.OFFLINE) "通道已切换" else previous.notice)
            }
        } }
        listOf(direct, server).forEach { transport -> scope.launch {
            transport.events.collect { event -> when (event) {
                is LinkEvent.Status -> acceptSnapshot(event.snapshot)
                LinkEvent.SessionExpired -> revokeSession()
                LinkEvent.ServerUnavailable -> if (state.value.session != null) serverUnavailable()
                is LinkEvent.Failure -> mutableState.update { it.copy(notice = event.message) }
                else -> Unit
            } }
        } }
        scope.launch { while (isActive) { delay(1000); refreshFreshness() } }
    }
    private suspend fun persistHistory(records: List<CommandRecord>) {
        try { history?.append(HistoryCodec.rows(records)) }
        catch (cancelled: CancellationException) { throw cancelled }
        catch (failure: Exception) {
            historyHealthy = false
            mutableState.update { it.copy(notice = "命令历史保存失败，普通控制已停用；急停仍可用") }
            throw failure
        }
    }
    override suspend fun initialize() {
        if (initialized) return
        val settings = store.settings()
        val selected = store.selectedDevice()
        mutableState.update { it.copy(settings = settings, selectedDeviceId = selected,
            benchAuthorized = bench?.enabled == true) }
        explicitlySignedOut = store.signedOut()
        configureDirect() // Start Ethernet before history, TEE or server bootstrap can suspend.
        if (history != null) {
            try { router.restore(withContext(Dispatchers.IO) {
                HistoryCodec.restore(history.readRecent(HISTORY_RESTORE_LIMIT), clock.monotonicMs())
            }) }
            catch (cancelled: CancellationException) { throw cancelled }
            catch (_: Exception) {
                historyHealthy = false
                mutableState.update { it.copy(notice = "命令历史读取失败，普通控制已停用；急停仍可用") }
            }
        }
        initialized = true
        // Loading a missing/unavailable signing key does not generate or replace one.
        try { val identity = signer.identity(); mutableState.update { it.copy(publicIdentity = identity) } }
        catch (cancelled: CancellationException) { throw cancelled }
        catch (_: Exception) { mutableState.update { it.copy(notice = "签名密钥未就绪，请检查 TEE 诊断") } }
        // A persisted selection authorizes only status and signed ESTOP until live server bootstrap.
        if (explicitlySignedOut) return
        val generation = sessionGeneration
        try { restoreServerSession(generation) }
        catch (cancelled: CancellationException) { throw cancelled }
        catch (_: Exception) {
            if (generation == sessionGeneration) {
                mutableState.update { it.copy(session = null, devices = emptyList(), notice = OFFLINE_NOTICE) }
                router.invalidateOrdinaryInflight()
                server.disconnect()
                startRecovery()
            }
        }
    }
    private fun stopRecovery(): Long {
        sessionGeneration++
        recoveryJob?.cancel(); recoveryJob = null
        return sessionGeneration
    }
    private fun currentGeneration(generation: Long) = generation == sessionGeneration && !explicitlySignedOut
    private suspend fun restoreServerSession(generation: Long): Boolean {
        val settings = state.value.settings
        if (!currentGeneration(generation) || settings.serverUrl.isBlank()) return false
        server.connect("", settings)
        val restored = server.restoreSession() ?: return false
        val devices = server.listDevices() // Network errors never become an empty authorized list.
        if (!currentGeneration(generation)) return false
        applyDevices(devices)
        if (!currentGeneration(generation)) return false
        mutableState.update { it.copy(session = restored, notice = null) }
        configureConnections()
        return true
    }
    private fun startRecovery() {
        if (explicitlySignedOut || recoveryJob?.isActive == true) return
        val generation = sessionGeneration
        recoveryJob = scope.launch {
            var backoff = 1000L
            while (isActive && currentGeneration(generation)) {
                // A candidate ticket is evidence for revalidation only, never cached authorization.
                val candidate = try { store.readBearer() } catch (_: Exception) { null }
                if (candidate.isNullOrBlank()) break
                delay(backoff)
                try {
                    if (!currentGeneration(generation) || restoreServerSession(generation)) break
                    // A null restore means expiry/revocation/corruption: no further attempts.
                    break
                } catch (cancelled: CancellationException) { throw cancelled }
                catch (_: Exception) {
                    if (!currentGeneration(generation)) break
                    mutableState.update { it.copy(session = null, devices = emptyList(), notice = OFFLINE_NOTICE) }
                    server.disconnect()
                }
                backoff = (backoff * 2).coerceAtMost(30000)
            }
        }
    }
    private suspend fun serverUnavailable() {
        stopRecovery()
        mutableState.update { it.copy(session = null, devices = emptyList(), notice = OFFLINE_NOTICE) }
        router.invalidateOrdinaryInflight()
        server.disconnect()
        startRecovery()
    }
    private suspend fun configureConnections() {
        val s = state.value
        if (s.settings.serverUrl.isNotBlank()) server.connect(
            if (s.session == null) "" else s.selectedDeviceId.orEmpty(), s.settings)
        configureDirect()
    }
    private suspend fun configureDirect() {
        val s = state.value
        if (!explicitlySignedOut && !direct.connected.value && s.selectedDeviceId != null &&
            s.settings.directHost.isNotBlank() && s.settings.directPort != null)
            direct.connect(s.selectedDeviceId, s.settings)
    }
    override suspend fun login(username: String, password: CharArray) {
        val generation = stopRecovery()
        mutableState.update { it.copy(session = null, devices = emptyList()) }
        router.invalidateOrdinaryInflight()
        try {
            require(state.value.settings.serverUrl.isNotBlank()) { "请先配置服务器地址" }
            server.connect("", state.value.settings)
            val session = server.login(username, password)
            val devices = server.listDevices()
            require(generation == sessionGeneration) { "登录期间会话已变化" }
            applyDevices(devices)
            require(generation == sessionGeneration) { "登录期间会话已变化" }
            store.setSignedOut(false)
            require(generation == sessionGeneration) { "登录期间会话已变化" }
            explicitlySignedOut = false
            mutableState.update { it.copy(session = session, notice = null) }
            configureConnections()
            state.value.publicIdentity?.let { server.publishPublicKey(it) }
        } catch (cancelled: CancellationException) { throw cancelled }
        catch (failure: Exception) {
            if (generation == sessionGeneration) {
                mutableState.update { it.copy(session = null, devices = emptyList(), notice = OFFLINE_NOTICE) }
                server.disconnect()
                startRecovery()
            }
            throw failure
        } finally { password.fill('\u0000') }
    }
    override suspend fun logout() {
        stopRecovery()
        bench?.revoke()
        // Preserve deliberate logout across restart without erasing the remembered device.
        explicitlySignedOut = true
        mutableState.update { it.copy(session = null, devices = emptyList(), snapshot = null,
            capabilities = emptySet(), freshness = Freshness.OFFLINE, channel = Channel.OFFLINE,
            benchAuthorized = false) }
        router.invalidateInflight()
        try { store.setSignedOut(true); direct.disconnect(); server.logout() }
        finally { try { store.writeBearer(null) } finally { direct.disconnect(); server.disconnect() } }
    }
    private suspend fun revokeSession() {
        stopRecovery()
        mutableState.update { it.copy(session = null, devices = emptyList(), notice = OFFLINE_NOTICE) }
        router.invalidateOrdinaryInflight()
        try { store.writeBearer(null) } finally { server.disconnect() }
    }
    override suspend fun refreshDevices() {
        try { applyDevices(server.listDevices()) }
        catch (cancelled: CancellationException) { throw cancelled }
        catch (failure: Exception) {
            // Keep physical selection/status, withdraw ordinary permission until live revalidation.
            serverUnavailable()
            throw failure
        }
    }
    private fun applyDevices(devices: List<DeviceSummary>) {
        // Server grants govern ordinary control only. Local selection and A survive grant removal.
        mutableState.update { it.copy(devices = devices) }
    }
    override suspend fun selectDevice(deviceId: String) {
        require(state.value.devices.any { it.id == deviceId }) { "设备不在当前授权列表" }
        if (state.value.selectedDeviceId == deviceId) return
        router.invalidateInflight(); direct.disconnect(); server.disconnect()
        store.selectDevice(deviceId)
        synchronized(this) {
            retiredBoots.clear()
            mutableState.update { it.copy(selectedDeviceId = deviceId, snapshot = null,
                capabilities = emptySet(), freshness = Freshness.UNKNOWN) }
        }
        configureConnections()
    }
    override suspend fun saveSettings(settings: SiteSettings) {
        if (settings == state.value.settings) return
        stopRecovery()
        // 改设置不撤台架授权：这是常规操作，撤掉会让遥控在没有服务器时整段失效。
        store.saveSettings(settings)
        val directChanged = settings.directHost != state.value.settings.directHost ||
            settings.directPort != state.value.settings.directPort ||
            settings.heartbeatIntervalMs != state.value.settings.heartbeatIntervalMs ||
            settings.heartbeatTimeoutMs != state.value.settings.heartbeatTimeoutMs ||
            settings.connectTimeoutMs != state.value.settings.connectTimeoutMs
        // A ticket authenticated by one server must never be offered to a different origin.
        if (settings.serverUrl != state.value.settings.serverUrl) revokeSession()
        router.invalidateOrdinaryInflight(); server.disconnect()
        if (directChanged) direct.disconnect()
        synchronized(this) {
            retiredBoots.clear()
            mutableState.update { it.copy(settings = settings, snapshot = null, capabilities = emptySet(), freshness = Freshness.UNKNOWN) }
        }
        configureConnections()
        if (state.value.session == null) startRecovery()
    }
    override suspend fun sendCommand(type: String, params: Map<String, String>, priority: Int, timeoutMs: Long): String {
        require(type != "estop.clear") { "解除急停锁存必须先完成专用二次确认" }
        return sendControlled(type, params, priority, timeoutMs)
    }
    private suspend fun sendControlled(type: String, params: Map<String, String>, priority: Int, timeoutMs: Long, trace: Long? = null): String {
        val current = state.value
        validateControl(type, params, current)
        val dispatchEpoch = router.dispatchEpoch()
        val command = signed(type, params, priority, timeoutMs)
        if (trace != null) AppEmergencyStopTrace.process.bind(trace, command.command.commandId, command.command.deviceId)
        val afterSigning = state.value
        require(current.selectedDeviceId == command.command.deviceId && afterSigning.selectedDeviceId == command.command.deviceId &&
            (type == "estop" || afterSigning.session == current.session)) { "签名期间设备或会话已变化，命令未发送" }
        return router.send(command, dispatchEpoch) {
            val latest = state.value
            require(latest.selectedDeviceId == command.command.deviceId && (type == "estop" || latest.session == current.session)) {
                "等待发送期间设备或会话已变化，命令未发送"
            }
            validateControl(type, params, latest)
        }
    }
    private fun validateControl(type: String, params: Map<String, String>, current: AppUiState) {
        require(!explicitlySignedOut) { "本机已主动登出，请重新登录" }
        if (type != "estop") {
            require(authorization.authorizes(current.selectedDeviceId, current.session?.role, current.devices)) {
                "当前角色无控制权限或设备未在授权列表" }
            check(historyHealthy) { "命令历史不可用，普通控制已停用" }
            require(freshness(current.snapshot, current) == Freshness.FRESH) { "设备状态不是新鲜状态，拒绝发送" }
            require(type in current.capabilities) { "当前设备未声明该命令能力" }
            params["target_id"]?.let { targetId ->
                val target = current.snapshot?.targets?.singleOrNull { it.targetId == targetId && it.available && type in it.commands }
                require(target != null) { "当前目标不可用或未声明该命令能力" }
                TargetControlPolicy.validate(target, type, params)
            }
        }
    }
    override suspend fun emergencyStop() = emergencyStop(null)
    override suspend fun emergencyStop(startedAtNanos: Long?): String {
        val trace = if (BuildConfig.DEBUG && startedAtNanos != null) AppEmergencyStopTrace.process.begin(startedAtNanos) else null
        try { return sendControlled("estop", emptyMap(), 1, state.value.settings.commandTimeoutMs, trace) }
        catch (failure: Exception) {
            if (trace != null) AppEmergencyStopTrace.process.failed(trace)
            throw failure
        }
    }
    /** Independent of server login, but never a STOP bypass: use the ordinary queue/journal/epoch. */
    override suspend fun prepareEstopClear(): EstopClearConfirmation {
        val epoch = router.directDispatchEpoch()
        val current = state.value
        validateEstopClear(current)
        val snapshot = checkNotNull(current.snapshot)
        return EstopClearConfirmation(checkNotNull(current.selectedDeviceId), checkNotNull(snapshot.bootId),
            snapshot.estopReasons.toList(), epoch, current.estopLatchRevision)
    }
    private fun validateEstopClear(current: AppUiState, confirmation: EstopClearConfirmation? = null) {
        require(!explicitlySignedOut) { "本机已主动登出，请重新登录" }
        check(historyHealthy) { "命令历史不可用，解除急停锁存已停用" }
        val snapshot = requireNotNull(current.snapshot) { "锁存状态未知，命令未发送" }
        require(current.channel == Channel.DIRECT && direct.connected.value && snapshot.channel == Channel.DIRECT &&
            snapshot.deviceId == current.selectedDeviceId) { "解除急停锁存仅允许当前设备的路径 A" }
        require(freshness(snapshot, current) == Freshness.FRESH) { "锁存状态不新鲜，命令未发送" }
        require(snapshot.estopStateKnown && snapshot.estopLatched && snapshot.estopClearSupported) {
            "设备锁存状态未知、未锁存或未支持解除"
        }
        require(snapshot.estopClearBlockers.isEmpty()) { "设备报告存在急停解除阻塞，命令未发送" }
        if (confirmation != null) require(current.selectedDeviceId == confirmation.deviceId &&
            snapshot.bootId == confirmation.bootId && snapshot.estopReasons == confirmation.reasons &&
            current.estopLatchRevision == confirmation.latchRevision) {
            "设备或锁存原因已变化，请重新确认"
        }
    }
    override suspend fun clearEstop(confirmation: EstopClearConfirmation): String {
        validateEstopClear(state.value, confirmation)
        require(router.directDispatchEpoch() == confirmation.dispatchEpoch) { "确认期间通道或设备已变化，请重新确认" }
        val command = factory.create(confirmation.deviceId, "estop.clear", emptyMap(), 3,
            state.value.settings.commandTimeoutMs)
        validateEstopClear(state.value, confirmation)
        return router.send(command, confirmation.dispatchEpoch) { validateEstopClear(state.value, confirmation) }
    }
    private suspend fun signed(type: String, params: Map<String, String>, priority: Int, timeoutMs: Long): SignedCommand =
        factory.create(state.value.selectedDeviceId ?: error("请先选择设备"), type, params, priority, timeoutMs)
    override suspend fun signForExport(type: String, params: Map<String, String>, priority: Int, timeoutMs: Long, useUntrustedKey: Boolean): SignedCommand {
        require(state.value.session?.role in setOf("admin", "superadmin")) { "仅管理员可导出签名测试载荷" }
        if (!useUntrustedKey) return signed(type, params, priority, timeoutMs)
        val secondary = debugSigner ?: error("DEBUG 未授权测试密钥未配置")
        secondary.prepare(ByteArray(32).also { java.security.SecureRandom().nextBytes(it) })
        return CommandFactory(secondary, store, clock).create(state.value.selectedDeviceId ?: error("请先选择设备"),
            type, params, priority, timeoutMs)
    }
    override suspend fun query(resource: String): String = server.query(
        state.value.selectedDeviceId ?: error("请先选择设备"), resource)
    override suspend fun prepareSigningKey(challenge: ByteArray): PublicIdentity {
        val identity = signer.prepare(challenge)
        mutableState.update { it.copy(publicIdentity = identity) }
        if (state.value.session != null) server.publishPublicKey(identity)
        return identity
    }
    private fun validSeq(sequence: String?): BigInteger? = sequence?.takeIf {
        it.matches(Regex("[1-9][0-9]{0,19}")) && (it.length < 20 || it <= "18446744073709551615")
    }?.let { BigInteger(it) }
    private fun freshness(snapshot: DeviceSnapshot?, s: AppUiState): Freshness {
        if (s.channel == Channel.OFFLINE) return Freshness.OFFLINE
        if (snapshot == null || snapshot.bootId.isNullOrBlank() || validSeq(snapshot.sequence) == null ||
            snapshot.receivedAtMonotonicMs > clock.monotonicMs()) return Freshness.UNKNOWN
        val validity = snapshot.validity?.lowercase()?.removePrefix("validity_")?.removePrefix("sample_")
        if (validity !in setOf("valid", "fresh", "stale", "offline")) return Freshness.UNKNOWN
        if (validity == "offline") return Freshness.OFFLINE
        val maxAge = snapshot.maxAgeMs?.takeIf { it > 0 }?.coerceAtMost(s.settings.staleAfterMs) ?: return Freshness.UNKNOWN
        if (snapshot.clockDomain.isNullOrBlank()) return Freshness.UNKNOWN
        val sample = validSeq(snapshot.sampleMonotonicUs) ?: return Freshness.UNKNOWN
        val received = validSeq(snapshot.receivedMonotonicUs) ?: return Freshness.UNKNOWN
        if (received < sample) return Freshness.UNKNOWN
        // Only subtract timestamps from the same reported device boot/clock domain.
        // Never compare device monotonic clocks directly with Android elapsedRealtime.
        val sourceAgeUs = received.subtract(sample)
        val arrivalAgeUs = BigInteger.valueOf(clock.monotonicMs() - snapshot.receivedAtMonotonicMs)
            .multiply(BigInteger.valueOf(1000))
        val maxAgeUs = BigInteger.valueOf(maxAge).multiply(BigInteger.valueOf(1000))
        return if (validity == "stale" || sourceAgeUs.add(arrivalAgeUs) > maxAgeUs) Freshness.STALE else Freshness.FRESH
    }
    private fun traceSnapshot(snapshot: DeviceSnapshot, decision: StatusTrace.Repo) {
        if (BuildConfig.DEBUG && snapshot.channel == Channel.DIRECT) runCatching {
            AppStatusTrace.process.repository(snapshot.bootId, snapshot.sequence, snapshot.receivedAtMonotonicMs, decision)
        }
    }
    @Synchronized private fun acceptSnapshot(snapshot: DeviceSnapshot) {
        val s = state.value
        if (snapshot.deviceId != s.selectedDeviceId || snapshot.channel != router.channel.value) {
            traceSnapshot(snapshot, StatusTrace.Repo.DEVICE_OR_CHANNEL); return
        }
        val previous = s.snapshot
        val boot = snapshot.bootId
        if (boot != null && boot in retiredBoots) {
            traceSnapshot(snapshot, StatusTrace.Repo.RETIRED_BOOT); return
        }
        if (previous?.bootId != null && boot != null && previous.bootId != boot) retiredBoots.add(previous.bootId)
        if (previous?.bootId == boot && validSeq(previous?.sequence) != null &&
            validSeq(snapshot.sequence) != null && validSeq(snapshot.sequence)!! <= validSeq(previous?.sequence)!!) {
            traceSnapshot(snapshot, StatusTrace.Repo.NON_INCREASING); return
        }
        val fresh = freshness(snapshot, s)
        var accepted = false
        mutableState.update { current ->
            accepted = current.selectedDeviceId == snapshot.deviceId && current.channel == snapshot.channel
            if (!accepted) current
            else current.copy(snapshot = snapshot, freshness = fresh,
                // Ignore periodic sample sequence changes; any observed latch transition invalidates the dialog.
                estopLatchRevision = current.estopLatchRevision + if (sameLatch(current.snapshot, snapshot)) 0 else 1,
                capabilities = if (fresh == Freshness.UNKNOWN || fresh == Freshness.OFFLINE) emptySet() else snapshot.capabilities.toSet())
        }
        traceSnapshot(snapshot, if (accepted) StatusTrace.Repo.ACCEPTED else StatusTrace.Repo.UPDATE_RACE)
    }
    private fun sameLatch(a: DeviceSnapshot?, b: DeviceSnapshot): Boolean = a != null &&
        a.deviceId == b.deviceId && a.bootId == b.bootId && a.estopStateKnown == b.estopStateKnown &&
        a.estopLatched == b.estopLatched && a.estopClearSupported == b.estopClearSupported && a.estopReasons == b.estopReasons &&
        a.estopClearBlockers == b.estopClearBlockers
    companion object {
        const val OFFLINE_NOTICE = "服务器不可用：仅直连状态、急停与设备授权解除"
        /** 启动只回放最近这些命令：够覆盖未决结果，又不会把整张历史表读进内存。 */
        const val HISTORY_RESTORE_LIMIT = 200
    }
    private fun refreshFreshness() { mutableState.update {
        val fresh = freshness(it.snapshot, it)
        it.copy(freshness = fresh, capabilities = if (fresh == Freshness.UNKNOWN || fresh == Freshness.OFFLINE) emptySet() else it.capabilities)
    } }
}
