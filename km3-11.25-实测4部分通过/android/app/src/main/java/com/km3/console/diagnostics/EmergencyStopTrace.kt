package com.km3.console.diagnostics

import android.os.SystemClock
import android.util.Log
import com.km3.console.BuildConfig
import java.security.MessageDigest

/** DEBUG-only, process-memory ring. No envelope, key, signature, counter or credential is retained. */
class EmergencyStopTrace(private val nowNanos: () -> Long, private val limit: Int = 32,
                         private val sink: (Attempt) -> Unit = {}) {
    data class Attempt(val commandHash: String?, val device: String?, val channel: String,
        val elapsedNanos: Long?, val result: String) {
        /** Fixed allowlist: user-controlled device text and IDs can never inject log fields. */
        fun publicLogLine(): String {
            val command = commandHash?.takeIf { it.matches(Regex("[0-9a-f]{16}")) } ?: "null"
            val deviceHash = device?.let { shortHash(it) } ?: "null"
            val safeChannel = channel.takeIf { it in setOf("DIRECT", "NONE") } ?: "NONE"
            val safeResult = result.takeIf { it in setOf("write_flush_success", "write_failed", "dispatch_failed") }
                ?: "dispatch_failed"
            val elapsed = elapsedNanos?.takeIf { it >= 0 && safeChannel == "DIRECT" && safeResult == "write_flush_success" }
            return "command_hash=$command device_hash=$deviceHash channel=$safeChannel elapsed_ns=${elapsed ?: "null"} result=$safeResult"
        }
    }
    private data class Pending(val start: Long, var commandHash: String? = null, var device: String? = null)
    private var nextToken = 0L
    private val pending = linkedMapOf<Long, Pending>()
    private val commands = linkedMapOf<String, Long>()
    private val attempts = ArrayDeque<Attempt>()
    @Synchronized fun begin(startedAtNanos: Long): Long {
        val token = ++nextToken
        pending[token] = Pending(startedAtNanos)
        while (pending.size > limit) {
            val oldest = pending.keys.first(); pending.remove(oldest)
            commands.entries.removeAll { it.value == oldest }
        }
        return token
    }
    @Synchronized fun bind(token: Long, commandId: String, device: String) {
        val active = pending[token] ?: return
        active.commandHash = shortHash(commandId)
        active.device = device
        commands[commandId] = token
    }
    @Synchronized fun writeCompleted(commandId: String, success: Boolean) {
        val active = pending[commands[commandId]] ?: return
        val duration = if (success) (nowNanos() - active.start).takeIf { it >= 0 } else null
        add(Attempt(active.commandHash, active.device, "DIRECT", duration,
            if (success && duration != null) "write_flush_success" else "write_failed"))
    }
    @Synchronized fun failed(token: Long) {
        val active = pending[token] ?: return
        add(Attempt(active.commandHash, active.device, "NONE", null, "dispatch_failed"))
    }
    private fun add(attempt: Attempt) {
        attempts.addLast(attempt)
        while (attempts.size > limit) attempts.removeFirst()
        // The endpoint/duration is already captured. Diagnostic output cannot affect a write.
        try { sink(attempt) } catch (_: Exception) { /* best-effort diagnostics only */ }
    }
    companion object {
        private fun shortHash(value: String): String = MessageDigest.getInstance("SHA-256")
            .digest(value.toByteArray(Charsets.UTF_8)).joinToString("") { "%02x".format(it) }.take(16)
    }
    @Synchronized fun snapshot(): List<Attempt> = attempts.toList()
    @Synchronized fun publicText(): String = if (attempts.isEmpty()) "尚无急停写出测量；中转入队不计为写出" else attempts.joinToString("\n") {
        "command_hash=${it.commandHash ?: "unbound"} device=${it.device ?: "unknown"} channel=${it.channel} " +
            "elapsed_ns=${it.elapsedNanos ?: "unmeasured"} result=${it.result}"
    }
}
object AppEmergencyStopTrace {
    const val LOG_TAG = "KM3_ESTOP_TRACE"
    val process = EmergencyStopTrace(SystemClock::elapsedRealtimeNanos, sink = { attempt ->
        if (BuildConfig.DEBUG && attempt.channel == "DIRECT") Log.i(LOG_TAG, attempt.publicLogLine())
    })
}
