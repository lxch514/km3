package com.km3.console.router

import com.km3.console.data.*
import com.km3.console.link.Channel
import com.km3.console.security.ConsoleClock
import kotlinx.coroutines.*
import kotlinx.coroutines.flow.*
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock

/** Ordinary work is never resent. P1 ESTOP reuses its signed envelope across bounded attempts. */
class CommandRouter(private val direct: CommandTransport, private val relay: CommandTransport,
                    private val clock: ConsoleClock, private val scope: CoroutineScope,
                    private val resultTimeoutMs: Long = 15000,
                    private val journal: (suspend (List<CommandRecord>) -> Unit)? = null) {
    private data class Inflight(val channels: MutableSet<Channel>, var provisional: Boolean = false,
        var done: Boolean = false, var emergency: SignedCommand? = null,
        var beforeDispatch: (() -> Unit)? = null, var attempts: Int = 0,
        var writing: Boolean = false, var retryOpen: Boolean = true,
        var lastAttemptEpoch: Long = -1, var acceptedAck: Boolean = false, val directOnly: Boolean = false)
    private val guard = Mutex()
    private val normalWrites = Mutex()
    private var connectionEpoch = 0L
    private var directEpoch = 0L
    private val inflight = mutableMapOf<String, Inflight>()
    private val mutableRecords = MutableStateFlow<List<CommandRecord>>(emptyList())
    val records: StateFlow<List<CommandRecord>> = mutableRecords.asStateFlow()
    private val mutableChannel = MutableStateFlow(authority())
    val channel: StateFlow<Channel> = mutableChannel.asStateFlow()
    private val mutableEvents = MutableSharedFlow<Pair<String, CommandStep>>(extraBufferCapacity = 256)
    val events: SharedFlow<Pair<String, CommandStep>> = mutableEvents.asSharedFlow()
    init {
        require(resultTimeoutMs > 0)
        scope.launch { combine(direct.connected, relay.connected) { a, b ->
            if (a) Channel.DIRECT else if (b) Channel.RELAY else Channel.OFFLINE
        }.collect { next -> guard.withLock { changeAuthority(next) } } }
        listOf(direct, relay).forEach { transport -> scope.launch {
            transport.events.collect { event -> accept(transport.channel, event) }
        } }
    }
    private fun authority() = if (direct.connected.value) Channel.DIRECT else if (relay.connected.value) Channel.RELAY else Channel.OFFLINE
    private fun append(id: String, step: CommandStep) {
        mutableRecords.value = mutableRecords.value.map { if (it.commandId == id) it.copy(timeline = it.timeline + step) else it }
        mutableEvents.tryEmit(id to step)
        prune()
    }
    // 历史表和在途表只增不减是长期运行的隐患：append 每次都要全量拷贝一遍历史，
    // 落库又把整张表重算一次，摇杆连点几百下之后界面和落库都会明显变慢。
    // 这里只保留最近 MAX_RECORDS 条命令；已到终态（确认/失败）的命令从在途表摘掉，
    // 结果未知的必须留着等迟到证据，否则现场再也看不到后续 ACK。
    private fun prune() {
        val list = mutableRecords.value
        if (list.size > MAX_RECORDS) {
            val keep = list.takeLast(MAX_RECORDS)
            val ids = keep.mapTo(HashSet()) { it.commandId }
            mutableRecords.value = keep
            // 窗口外但还在途的命令不能摘，否则它的 ACK/RESULT 就再也对不上了。
            inflight.keys.toList().forEach { key ->
                val active = inflight[key] ?: return@forEach
                if (key !in ids && active.done) inflight.remove(key)
            }
        }
        val terminal = mutableRecords.value.mapNotNullTo(HashSet()) { record ->
            when (record.latest.phase) {
                CommandPhase.CONFIRMED, CommandPhase.FAILED -> record.commandId
                else -> null
            }
        }
        if (terminal.isEmpty()) return
        inflight.entries.removeAll { (key, active) ->
            key in terminal && active.done && !active.provisional && active.emergency == null
        }
    }
    private fun unknown(id: String, active: Inflight) {
        if (!active.done && (!active.provisional || mutableRecords.value.lastOrNull { it.commandId == id }?.latest?.phase == CommandPhase.SENT)) {
            active.provisional = true
            append(id, CommandStep(CommandPhase.UNKNOWN, clock.monotonicMs(), UNKNOWN_MESSAGE))
        }
    }
    private fun changeAuthority(next: Channel) {
        if (next != mutableChannel.value) {
            connectionEpoch++
            directEpoch++
            // 先取键快照再遍历：unknown() 会走 append()->prune() 摘掉在途表项，
            // 直接在 forEach 里删会抛 ConcurrentModificationException。
            inflight.keys.toList().forEach { id -> inflight[id]?.let { unknown(id, it) } }
            mutableChannel.value = next
            inflight.filterValues { it.emergency != null && !it.done && it.retryOpen }.keys.toList().forEach { id ->
                scope.launch { attemptEmergency(id) }
            }
        }
    }
    suspend fun invalidateInflight() = guard.withLock {
        connectionEpoch++
        directEpoch++
        inflight.keys.toList().forEach { id -> inflight[id]?.let { unknown(id, it) } }
    }
    suspend fun invalidateOrdinaryInflight() = guard.withLock {
        connectionEpoch++
        inflight.keys.toList().forEach { id ->
            inflight[id]?.let { if (it.emergency == null && !it.directOnly) unknown(id, it) }
        }
    }
    suspend fun restore(records: List<CommandRecord>) = guard.withLock {
        check(mutableRecords.value.isEmpty()) { "只能在发送前恢复命令历史" }
        mutableRecords.value = records
        records.forEach { record -> inflight[record.commandId] = Inflight(mutableSetOf(record.channel),
            provisional = record.latest.phase == CommandPhase.UNKNOWN,
            done = record.latest.phase in setOf(CommandPhase.CONFIRMED, CommandPhase.FAILED)) }
    }
    /** Ordinary preparation permits cannot cross an authority change. ESTOP uses the current channel. */
    suspend fun dispatchEpoch(): Long = guard.withLock { changeAuthority(authority()); connectionEpoch }
    /** Server-session revocation cannot invalidate a device-authorized A-only preparation. */
    suspend fun directDispatchEpoch(): Long = guard.withLock { changeAuthority(authority()); directEpoch }
    suspend fun send(command: SignedCommand, expectedEpoch: Long? = null, beforeDispatch: (() -> Unit)? = null): String {
        val id = command.command.commandId
        val directOnly = command.command.commandType == "estop.clear"
        require(!directOnly || (command.command.priority in 2..5 && command.command.params.isEmpty())) {
            "解除急停锁存必须使用普通命令优先级和空参数"
        }
        val requestEpoch = expectedEpoch ?: if (directOnly) directDispatchEpoch() else dispatchEpoch()
        if (command.command.priority == 1 && command.command.commandType == "estop") {
            guard.withLock {
                changeAuthority(authority())
                check(mutableRecords.value.none { it.commandId == id }) { "禁止重发同一命令" }
                mutableRecords.value = mutableRecords.value + CommandRecord(id, command.command.deviceId, mutableChannel.value,
                    listOf(CommandStep(CommandPhase.PENDING, clock.monotonicMs())))
                inflight[id] = Inflight(mutableSetOf(), emergency = command, beforeDispatch = beforeDispatch)
            }
            scope.launch {
                delay(resultTimeoutMs)
                guard.withLock { inflight[id]?.let { it.retryOpen = false; unknown(id, it); it.emergency = null; it.beforeDispatch = null } }
            }
            attemptEmergency(id)
            return id
        }
        suspend fun dispatch() {
            val transport = guard.withLock {
                changeAuthority(authority())
                check(mutableRecords.value.none { it.commandId == id }) { "禁止重发同一命令" }
                val channel = mutableChannel.value
                mutableRecords.value = mutableRecords.value + CommandRecord(id, command.command.deviceId, channel,
                    listOf(CommandStep(CommandPhase.PENDING, clock.monotonicMs())))
                if (requestEpoch != if (directOnly) directEpoch else connectionEpoch) {
                    append(id, CommandStep(CommandPhase.FAILED, clock.monotonicMs(), "排队期间通道或设备已变化，命令未发送"))
                    null
                } else if (directOnly && channel != Channel.DIRECT) {
                    append(id, CommandStep(CommandPhase.FAILED, clock.monotonicMs(), "解除急停锁存仅允许路径 A，命令未发送"))
                    null
                } else if (channel == Channel.OFFLINE) {
                    append(id, CommandStep(CommandPhase.FAILED, clock.monotonicMs(), "设备离线，命令未发送"))
                    null
                } else {
                    inflight[id] = Inflight(mutableSetOf(channel), directOnly = directOnly)
                    append(id, CommandStep(CommandPhase.SENT, clock.monotonicMs()))
                    if (channel == Channel.DIRECT) direct else relay
                }
            } ?: return
            try { if (command.command.priority != 1) journal?.invoke(records.value) }
            catch (cancelled: CancellationException) {
                guard.withLock { inflight[id]?.let { unknown(id, it) } }; throw cancelled
            }
            catch (_: Exception) {
                if (command.command.priority != 1) {
                    guard.withLock { inflight[id]?.let { it.done = true; append(id, CommandStep(CommandPhase.FAILED,
                        clock.monotonicMs(), "命令历史保存失败，命令未发送")) } }
                    return
                }
                // Emergency stop remains available even if the optional history database fails.
            }
            val mayWrite = guard.withLock {
                changeAuthority(authority())
                if (requestEpoch != if (directOnly) directEpoch else connectionEpoch) false
                else try { beforeDispatch?.invoke(); true }
                catch (rejected: IllegalArgumentException) {
                    inflight[id]?.done = true
                    append(id, CommandStep(CommandPhase.FAILED, clock.monotonicMs(), rejected.message)); false
                }
                catch (rejected: IllegalStateException) {
                    inflight[id]?.done = true
                    append(id, CommandStep(CommandPhase.FAILED, clock.monotonicMs(), rejected.message)); false
                }
            }
            if (!mayWrite) return
            scope.launch {
                delay(resultTimeoutMs)
                guard.withLock { inflight[id]?.let { unknown(id, it) } }
            }
            try { transport.send(command) }
            catch (cancelled: CancellationException) {
                guard.withLock { inflight[id]?.let { unknown(id, it) } }; throw cancelled
            } catch (_: Exception) { guard.withLock { inflight[id]?.let { unknown(id, it) } } }
        }
        if (command.command.priority == 1) dispatch() else normalWrites.withLock { dispatch() }
        return id
    }
    /** At most four writes per tap, bounded by the result deadline; no timer polling/re-signing. */
    private suspend fun attemptEmergency(id: String, uncertainRetry: Boolean = false) {
        val attempt = guard.withLock {
            changeAuthority(authority())
            val active = inflight[id] ?: return
            if (active.done || active.writing || !active.retryOpen) return
            if (active.attempts >= MAX_EMERGENCY_ATTEMPTS) { unknown(id, active); active.retryOpen = false; return }
            try { active.beforeDispatch?.invoke() }
            catch (rejected: IllegalArgumentException) {
                active.done = true
                append(id, CommandStep(CommandPhase.FAILED, clock.monotonicMs(), rejected.message)); return
            }
            catch (rejected: IllegalStateException) {
                active.done = true
                append(id, CommandStep(CommandPhase.FAILED, clock.monotonicMs(), rejected.message)); return
            }
            // Re-read after the guard: authorization callbacks/test hooks can change adapter state.
            changeAuthority(authority())
            val next = mutableChannel.value
            if (next == Channel.OFFLINE) {
                active.done = active.channels.isEmpty()
                active.provisional = true
                active.retryOpen = false
                append(id, CommandStep(CommandPhase.FAILED, clock.monotonicMs(), EMERGENCY_OFFLINE)); return
            }
            if (!uncertainRetry && active.lastAttemptEpoch == connectionEpoch) return
            active.lastAttemptEpoch = connectionEpoch
            active.attempts++
            active.writing = true
            active.channels.add(next) // Only attempted adapters may contribute ACK/RESULT evidence.
            append(id, CommandStep(CommandPhase.SENT, clock.monotonicMs()))
            Triple(if (next == Channel.DIRECT) direct else relay, checkNotNull(active.emergency), connectionEpoch)
        }
        var uncertain = false
        try { attempt.first.send(attempt.second) }
        catch (cancelled: CancellationException) {
            guard.withLock { inflight[id]?.let { it.writing = false; unknown(id, it) } }; throw cancelled
        }
        catch (_: Exception) { uncertain = true }
        val retry = guard.withLock {
            changeAuthority(authority())
            val active = inflight[id] ?: return
            active.writing = false
            if (uncertain) unknown(id, active)
            !active.done && active.retryOpen && (uncertain || attempt.third != connectionEpoch)
        }
        // Uncertain writes may retry on the current channel; every path shares the four-write cap.
        if (retry) attemptEmergency(id, uncertainRetry = uncertain)
    }
    suspend fun accept(source: Channel, event: LinkEvent) = guard.withLock {
        when (event) {
            is LinkEvent.Ack -> ack(source, event)
            is LinkEvent.Result -> result(source, event)
            is LinkEvent.ServerState -> {
                // Nonterminal snapshots may carry a placeholder result; status remains authoritative.
                if (event.status == "acked") ack(source, LinkEvent.Ack(event.commandId, true,
                    reportedAt = event.reportedAt, receivedAtMonotonicMs = event.receivedAtMonotonicMs))
                else if (event.status in setOf("completed", "failed", "timeout", "cancelled") && event.result != null)
                    result(source, event.result)
                else inflight[event.commandId]?.let { active ->
                    if (source in active.channels && !active.done && !active.provisional) {
                        val phase = when (event.status) { "pending", "queued" -> CommandPhase.PENDING
                            "sent" -> CommandPhase.SENT; "acked" -> CommandPhase.ACKED; "failed", "expired", "cancelled" -> CommandPhase.FAILED
                            else -> CommandPhase.UNKNOWN }
                        if (phase == CommandPhase.UNKNOWN) unknown(event.commandId, active)
                        else {
                            active.done = phase == CommandPhase.FAILED
                            append(event.commandId, CommandStep(phase, clock.monotonicMs(), event.errorCode ?: event.status))
                        }
                    }
                }
            }
            is LinkEvent.Failure -> event.commandId?.let { id -> inflight[id]?.let {
                if (source in it.channels && !it.done) unknown(id, it)
            } }
            LinkEvent.SessionExpired -> inflight.keys.toList().forEach { id ->
                inflight[id]?.let { if (Channel.RELAY in it.channels) unknown(id, it) }
            }
            LinkEvent.ServerUnavailable, is LinkEvent.Status -> Unit
        }
    }
    private fun ack(source: Channel, event: LinkEvent.Ack) {
        val active = inflight[event.commandId] ?: return
        if (source !in active.channels || active.done) return
        if (event.accepted && active.acceptedAck) return
        if (event.accepted) active.acceptedAck = true
        val wasUnknown = active.provisional
        if (!wasUnknown) active.done = !event.accepted
        append(event.commandId, CommandStep(if (event.accepted) CommandPhase.ACKED else CommandPhase.FAILED,
            clock.monotonicMs(), event.message ?: event.errorCode, ack = event))
        // A late ACK is evidence of receipt, not proof of the original execution outcome.
        if (wasUnknown) append(event.commandId, CommandStep(CommandPhase.UNKNOWN, clock.monotonicMs(), UNKNOWN_MESSAGE))
    }
    private fun result(source: Channel, event: LinkEvent.Result) {
        val active = inflight[event.commandId] ?: return
        if (source !in active.channels || active.done) return
        val phase = when (event.executionState) {
            "failed" -> if (!event.success) CommandPhase.FAILED else CommandPhase.UNKNOWN
            "confirmed" -> if (event.success && (event.completionBasis == "feedback_reached" ||
                (!active.directOnly && event.completionBasis == "write_ack")))
                CommandPhase.CONFIRMED else CommandPhase.UNKNOWN
            else -> CommandPhase.UNKNOWN
        }
        active.provisional = phase == CommandPhase.UNKNOWN
        active.done = phase != CommandPhase.UNKNOWN
        if (active.done) { active.emergency = null; active.beforeDispatch = null; active.retryOpen = false }
        append(event.commandId, CommandStep(phase, clock.monotonicMs(),
            if (phase == CommandPhase.UNKNOWN) UNKNOWN_MESSAGE else event.message, result = event))
    }
    companion object {
        private const val MAX_EMERGENCY_ATTEMPTS = 4
        /** 内存里保留的命令条数；落库仍是全量证据，不受这个上限影响。 */
        private const val MAX_RECORDS = 200
        const val EMERGENCY_OFFLINE = "急停发送失败：所有命令通道不可用，请立即确认设备状态"
        const val UNKNOWN_MESSAGE = "结果未知，请确认设备状态" }
}
