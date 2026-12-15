package com.km3.console.diagnostics

import java.math.BigInteger
import java.util.UUID
import java.util.concurrent.atomic.AtomicLong

/** Public scalar diagnostics only. No dependency on protocol, storage, network, or Android APIs.
 * nanoTime timestamps all belong to ONE Android/JVM process monotonic domain, never device time.
 * All entry points contain collection failures; callers additionally guard singleton initialization.
 * Begin explicitly replaces the previous window; lifetime counters/generation never reset.
 */
class StatusTrace(private val clockMs: () -> Long = { System.nanoTime() / 1_000_000 },
                  private val traceUuid: String = UUID.randomUUID().toString()) {
    enum class Repo { ACCEPTED, DEVICE_OR_CHANNEL, RETIRED_BOOT, NON_INCREASING, UPDATE_RACE }
    private data class Report(val ordinal: Long, val generation: Long, val boot: String?, val seq: String?,
        val arrivalKey: Long, val readMs: Long?, val decodedMs: Long, val status: String,
        val sourceDelta: String?, val repository: Repo? = null, val repositoryMs: Long? = null,
        val composeMs: Long? = null)
    private data class Connection(val generation: Long, val atMs: Long, val open: Boolean)
    private val failures = AtomicLong()
    private val counts = LongArray(16)
    private var baseline = counts.copyOf()
    private var failureBaseline = 0L
    private val reports = ArrayDeque<Report>()
    private val connections = ArrayDeque<Connection>()
    // Finite boot high-water ledger survives reconnects; eviction is counted.
    // Explicit begin starts a new window ledger; lifetime counters/generation still survive.
    private val highWater = linkedMapOf<String, BigInteger>()
    private var lastBoot: String? = null
    private var generation = 0L
    private var windowId = 0L
    private var beginMs: Long? = null
    private var endMs: Long? = null
    private var beginGeneration = 0L
    private var endGeneration: Long? = null
    private var endFailures: Long? = null
    private var active = false
    private var firstDecoded: Long? = null
    private var lastDecoded: Long? = null

    private fun <T> contain(fallback: T, action: () -> T): T = try {
        synchronized(this) { action() }
    } catch (_: Throwable) { failures.incrementAndGet(); fallback }
    fun now(): Long? = contain(null) { clockMs() }
    fun begin(): Boolean = contain(false) {
        if (active) return@contain false
        val now = clockMs()
        windowId++; beginMs = now; endMs = null
        beginGeneration = generation; endGeneration = null; endFailures = null
        reports.clear(); connections.clear(); highWater.clear(); lastBoot = null
        firstDecoded = null; lastDecoded = null
        baseline = counts.copyOf(); failureBaseline = failures.get(); active = true
        true
    }
    fun end(): Boolean = contain(false) {
        if (!active) return@contain false
        endMs = clockMs(); endGeneration = generation; endFailures = failures.get(); active = false; true
    }
    fun connectionOpened(): Long? = contain(null) {
        generation++
        if (active) addConnection(true)
        generation
    }
    fun connectionClosed(connectionGeneration: Long?) { contain(Unit) {
        if (active && connectionGeneration != null) addConnection(false, connectionGeneration)
    } }
    private fun addConnection(open: Boolean, gen: Long = generation) {
        val at = clockMs()
        if (connections.size == CONNECTION_CAPACITY) { connections.removeFirst(); inc(10) }
        connections.addLast(Connection(gen, at, open)); inc(9)
    }
    fun decoded(boot: String?, seq: String?, arrivalKey: Long, readMs: Long?,
                connectionGeneration: Long?) { contain(Unit) {
        if (!active) return@contain
        val now = clockMs()
        val b = uuid(boot); val q = sequence(seq)
        val gen = connectionGeneration ?: 0L
        var sourceDelta: String? = null
        val status = if (b == null || q == null || gen == 0L) { inc(3); "INVALID_ID" } else {
            if (lastBoot != null && lastBoot != b) inc(8)
            lastBoot = b
            val key = b
            val n = BigInteger(q)
            val previous = highWater[key]
            val classification = when {
                previous == null -> "FIRST_IN_BOOT"
                n == previous -> { inc(4); "DUPLICATE" }
                n < previous -> { inc(5); "OUT_OF_ORDER" }
                else -> {
                    // sample_seq belongs to RT sampling, NOT a consecutive STATUS_REPORT counter.
                    // Delta > 1 does not prove report loss; cadence uses App arrival timestamps only.
                    sourceDelta = (n - previous).toString()
                    if (n > previous + BigInteger.ONE) inc(6)
                    inc(7, (n - previous).min(BigInteger.valueOf(Long.MAX_VALUE)).toLong())
                    "ADVANCED"
                }
            }
            if (previous == null || n > previous) {
                if (key !in highWater && highWater.size == SEGMENT_CAPACITY) {
                    highWater.remove(highWater.keys.first()); inc(11)
                }
                highWater[key] = n
            }
            classification
        }
        inc(0)
        if (firstDecoded == null) firstDecoded = now
        lastDecoded = now
        if (reports.size == REPORT_CAPACITY) { reports.removeFirst(); inc(12) }
        reports.addLast(Report(counts[0], gen, b, q, arrivalKey, readMs, now, status, sourceDelta))
    } }
    private fun unambiguousIndex(boot: String?, seq: String?, arrivalKey: Long): Int? {
        val candidates = reports.indices.filter {
            val r = reports[it]
            r.boot == boot && r.seq == seq && r.arrivalKey == arrivalKey
        }
        if (candidates.size > 1) { inc(15); return null }
        if (candidates.isEmpty()) { inc(13); return null }
        return candidates.single()
    }
    fun repository(boot: String?, seq: String?, arrivalKey: Long, decision: Repo) { contain(Unit) {
        if (!active) return@contain
        // Never infer attribution from callback order, acceptance status, or generation recency.
        val index = unambiguousIndex(uuid(boot), sequence(seq), arrivalKey) ?: return@contain
        val r = reports[index]
        if (r.repository != null) { inc(13); return@contain }
        reports[index] = r.copy(repository = decision, repositoryMs = clockMs())
        if (decision == Repo.ACCEPTED) inc(1)
    } }
    /** Called only from a visible Status route SideEffect. This is NOT a display-frame timestamp. */
    fun composeCommitted(boot: String?, seq: String?, arrivalKey: Long) { contain(Unit) {
        if (!active) return@contain
        val index = unambiguousIndex(uuid(boot), sequence(seq), arrivalKey) ?: return@contain
        val r = reports[index]
        // A commit may race the repository hook after its StateFlow update. A unique pending
        // report can be observed; two equal keys are always ambiguous, even if one is accepted.
        if (r.repository != null && r.repository != Repo.ACCEPTED) { inc(13); return@contain }
        if (r.composeMs != null) { inc(14); return@contain }
        reports[index] = r.copy(composeMs = clockMs()); inc(2)
    } }
    private fun inc(i: Int, amount: Long = 1) {
        counts[i] = if (Long.MAX_VALUE - counts[i] < amount) Long.MAX_VALUE else counts[i] + amount
    }
    private data class PublicSnapshot(val start: Long, val end: Long?, val until: Long,
        val beginGeneration: Long, val endGeneration: Long?, val generation: Long,
        val windowId: Long, val active: Boolean, val firstDecoded: Long?, val lastDecoded: Long?,
        val counts: List<Long>, val baseline: List<Long>, val collectionFailures: Long,
        val windowCollectionFailures: Long, val reports: List<Report>, val connections: List<Connection>)

    /** Copy bounded immutable values under the collector lock; format JSON OUTSIDE the lock.
     * This bounds shared-lock work but does not claim zero observer interference.
     */
    fun publicJson(): String? {
        val snapshot = contain<PublicSnapshot?>(null) {
            val start = beginMs ?: return@contain null
            val capturedFailures = failures.get()
            PublicSnapshot(start, endMs, endMs ?: clockMs(), beginGeneration, endGeneration,
                generation, windowId, active, firstDecoded, lastDecoded, counts.toList(),
                baseline.toList(), capturedFailures, (endFailures ?: capturedFailures)-failureBaseline,
                reports.toList(), connections.toList())
        } ?: return null
        return try { formatPublicJson(snapshot) }
        catch (_: Throwable) { failures.incrementAndGet(); null }
    }
    /** Fixed schema; every string is a constant, enum, UUID, or validated uint64 decimal. */
    private fun formatPublicJson(snapshot: PublicSnapshot): String {
        val start = snapshot.start; val endMs = snapshot.end; val until = snapshot.until
        val counts = snapshot.counts; val baseline = snapshot.baseline
        val firstDecoded = snapshot.firstDecoded; val lastDecoded = snapshot.lastDecoded
        val reports = snapshot.reports; val connections = snapshot.connections
        val beginGeneration = snapshot.beginGeneration; val endGeneration = snapshot.endGeneration
        val generation = snapshot.generation; val windowId = snapshot.windowId; val active = snapshot.active
        val elapsed = (until - start).coerceAtLeast(0)
        val delta = counts.indices.map { (counts[it] - baseline[it]).coerceAtLeast(0) }
        val span = if (firstDecoded == null || lastDecoded == null) 0 else lastDecoded!! - firstDecoded!!
        val intervalHz = if (delta[0] > 1 && span > 0) (delta[0] - 1) * 1000.0 / span else null
        fun counterJson(values: List<Long>) = COUNTERS.zip(values).joinToString(",", "{", "}") { (k,v) -> "\"$k\":$v" }
        fun intervalStats(times: List<Long>): String {
            val intervals = times.zipWithNext { a,b -> b-a }
            if (intervals.isEmpty()) return "{\"interval_count\":0,\"min_ms\":null,\"max_ms\":null,\"mean_ms\":null,\"p95_ms\":null}"
            val sorted = intervals.sorted()
            val p95 = sorted[((sorted.size * 95 + 99) / 100) - 1]
            return "{\"interval_count\":${intervals.size},\"min_ms\":${sorted.first()},\"max_ms\":${sorted.last()},\"mean_ms\":${intervals.average()},\"p95_ms\":$p95}"
        }
        val cadence = "{\"retained_frame_read\":${intervalStats(reports.mapNotNull { it.readMs })}," +
            "\"retained_app_decoded\":${intervalStats(reports.map { it.decodedMs })}," +
            "\"retained_repository_accepted\":${intervalStats(reports.filter { it.repository == Repo.ACCEPTED }.mapNotNull { it.repositoryMs })}," +
            "\"retained_status_compose_committed\":${intervalStats(reports.mapNotNull { it.composeMs })}}"
        val rows = reports.joinToString(",", "[", "]") { r ->
            "{\"ordinal\":${r.ordinal},\"connection_generation\":${r.generation}," +
                "\"boot_uuid\":${quoted(r.boot)},\"sample_seq\":${quoted(r.seq)}," +
                "\"frame_read_ms\":${r.readMs},\"app_decoded_ms\":${r.decodedMs}," +
                "\"sequence_status\":\"${r.status}\",\"source_seq_delta\":${quoted(r.sourceDelta)}," +
                "\"repository_status\":${quoted(r.repository?.name)},\"repository_ms\":${r.repositoryMs}," +
                "\"status_compose_commit_ms\":${r.composeMs}}"
        }
        val events = connections.joinToString(",", "[", "]") {
            "{\"connection_generation\":${it.generation},\"at_ms\":${it.atMs},\"event\":\"${if(it.open) "OPEN" else "CLOSE"}\"}"
        }
        return "{\"schema\":\"km3_app_status_trace056_v2\",\"path\":\"A\",\"path_b_measured\":false," +
            "\"trace_uuid\":${quoted(uuid(traceUuid))},\"window_id\":$windowId," +
            "\"clock_domain\":\"android_process_System.nanoTime_ms\",\"ui_observation\":\"resumed_status_route_SideEffect_after_compose_commit_not_display_frame\"," +
            "\"window_begin_connection_generation\":$beginGeneration,\"window_end_connection_generation\":$endGeneration," +
            "\"window_begin_ms\":$start,\"window_end_ms\":$endMs,\"observed_until_ms\":$until," +
            "\"active\":$active,\"elapsed_ms\":$elapsed,\"decoded_interval_hz\":$intervalHz," +
            "\"first_decoded_ms\":$firstDecoded,\"last_decoded_ms\":$lastDecoded," +
            "\"report_capacity\":$REPORT_CAPACITY,\"connection_event_capacity\":$CONNECTION_CAPACITY," +
            "\"boot_history_capacity\":$SEGMENT_CAPACITY,\"current_connection_generation\":$generation," +
            "\"lifetime_counts\":${counterJson(counts.toList())},\"window_counts\":${counterJson(delta)}," +
            "\"counter_saturated\":${counts.any { it == Long.MAX_VALUE }},\"collection_failures\":${snapshot.collectionFailures},\"window_collection_failures\":${snapshot.windowCollectionFailures}," +
            "\"cadence_ms\":$cadence,\"reports\":$rows,\"connection_events\":$events}"
    }
    companion object {
        const val REPORT_CAPACITY = 64
        const val CONNECTION_CAPACITY = 16
        const val SEGMENT_CAPACITY = 8
        private val COUNTERS = listOf("app_decoded", "repository_accepted", "status_compose_committed",
            "invalid_id", "duplicate", "out_of_order", "source_nonunit_steps", "source_seq_advance_total", "boot_changes",
            "connection_events", "connection_events_overwritten", "boot_history_evicted",
            "reports_overwritten", "unmatched_stage_dropped", "compose_repeat_ignored", "attribution_ambiguous_stage_dropped")
        private val UUID_PATTERN = Regex("[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}")
        private val SEQ_PATTERN = Regex("[1-9][0-9]{0,19}")
        private fun uuid(v: String?): String? = v?.takeIf { it.length == 36 && UUID_PATTERN.matches(it) }?.lowercase()
        private fun sequence(v: String?): String? = v?.takeIf {
            it.length in 1..20 && SEQ_PATTERN.matches(it) && (it.length < 20 || it <= "18446744073709551615")
        }
        private fun quoted(v: String?) = if (v == null) "null" else "\"$v\""
        fun exportAllowed(debugBuild: Boolean, debugEnabled: Boolean, role: String?): Boolean =
            debugBuild && debugEnabled && (role == "admin" || role == "superadmin")
    }
}

/** Lazy process singleton. Call sites guard access with BuildConfig.DEBUG inside runCatching. */
object AppStatusTrace { val process by lazy { StatusTrace() } }
