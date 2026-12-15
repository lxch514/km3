package com.km3.console.data

import androidx.room.*
import com.km3.console.link.Channel
import com.km3.console.router.CommandRouter
import java.io.*
import java.util.Base64

/** Append-only evidence, including ACK and RESULT even when one UI frame sees both. */
@Entity(tableName = "command_history", primaryKeys = ["commandId", "ordinal"])
data class CommandHistoryRow(val commandId: String, val ordinal: Int, val deviceId: String,
    val channel: String, val phase: String, val arrivalMonotonicMs: Long, val message: String?,
    val ackAccepted: Boolean?, val errorCode: String?, val executionState: String?,
    val completionBasis: String?, val rawPayload: String?,
    val resultSuccess: Boolean? = null, val rawMessage: String? = null, val resultData: String? = null,
    val reportedAt: String? = null, val receivedAtMonotonicMs: Long? = null)
@Dao interface CommandHistoryDao {
    @Insert(onConflict = OnConflictStrategy.IGNORE)
    suspend fun append(rows: List<CommandHistoryRow>)
    @Query("SELECT * FROM command_history ORDER BY commandId, ordinal")
    suspend fun readAll(): List<CommandHistoryRow>

    /** 只取最近若干条命令：历史表可以很大，全量读回内存会在启动时吃出几十上百 MB。 */
    @Query("SELECT * FROM command_history WHERE commandId IN " +
        "(SELECT commandId FROM command_history GROUP BY commandId ORDER BY MAX(rowid) DESC LIMIT :limit) " +
        "ORDER BY commandId, ordinal")
    suspend fun readRecent(limit: Int): List<CommandHistoryRow>
}
@Database(entities = [CommandHistoryRow::class], version = 1, exportSchema = false)
abstract class CommandHistoryDatabase : RoomDatabase() { abstract fun history(): CommandHistoryDao }

/** Length-prefixed UTF-8, no Java object deserialization or lossy map conversion. */
internal object HistoryCodec {
    private fun encodeMap(map: Map<String, String>): String {
        val bytes = ByteArrayOutputStream()
        DataOutputStream(bytes).use { out ->
            out.writeInt(map.size)
            map.toSortedMap().forEach { (key, value) -> listOf(key, value).forEach {
                val text = it.toByteArray(Charsets.UTF_8); out.writeInt(text.size); out.write(text)
            } }
        }
        return Base64.getEncoder().encodeToString(bytes.toByteArray())
    }
    private fun decodeMap(value: String): Map<String, String> = DataInputStream(ByteArrayInputStream(Base64.getDecoder().decode(value))).use { input ->
        val count = input.readInt(); require(count in 0..100000)
        fun text(): String { val n = input.readInt(); require(n in 0..16_777_216 && n <= input.available()); return ByteArray(n).also { input.readFully(it) }.toString(Charsets.UTF_8) }
        val result = linkedMapOf<String, String>()
        repeat(count) { val key = text(); require(key !in result); result[key] = text() }
        require(input.available() == 0); result
    }
    fun rows(records: List<CommandRecord>): List<CommandHistoryRow> = records.flatMap { record ->
        record.timeline.mapIndexed { index, step -> CommandHistoryRow(record.commandId, index, record.deviceId,
            record.channel.name, step.phase.name, step.atMonotonicMs, step.message, step.ack?.accepted,
            step.ack?.errorCode ?: step.result?.errorCode, step.result?.executionState,
            step.result?.completionBasis, step.result?.rawPayload ?: step.ack?.rawPayload,
            step.result?.success, step.result?.message ?: step.ack?.message, step.result?.let { encodeMap(it.data) },
            step.result?.reportedAt ?: step.ack?.reportedAt, step.result?.receivedAtMonotonicMs ?: step.ack?.receivedAtMonotonicMs) }
    }
    fun restore(rows: List<CommandHistoryRow>, now: Long): List<CommandRecord> = rows.groupBy { it.commandId }.map { (id, unsorted) ->
        val ordered = unsorted.sortedBy { it.ordinal }; val first = ordered.first()
        require(ordered.map { it.ordinal } == ordered.indices.toList()) { "命令历史序号损坏" }
        require(ordered.all { it.deviceId == first.deviceId && it.channel == first.channel }) { "命令历史身份损坏" }
        var steps = ordered.map { row -> CommandStep(CommandPhase.valueOf(row.phase), row.arrivalMonotonicMs, row.message,
            row.ackAccepted?.let { LinkEvent.Ack(id, it, row.errorCode, row.rawMessage, row.reportedAt, row.receivedAtMonotonicMs, row.rawPayload) },
            row.resultSuccess?.let { LinkEvent.Result(id, it, row.executionState, row.completionBasis, row.rawMessage,
                row.resultData?.let(::decodeMap) ?: emptyMap(), row.rawPayload, row.errorCode, row.reportedAt, row.receivedAtMonotonicMs) }) }
        if (steps.last().phase in setOf(CommandPhase.PENDING, CommandPhase.SENT, CommandPhase.ACKED))
            steps = steps + CommandStep(CommandPhase.UNKNOWN, now, CommandRouter.UNKNOWN_MESSAGE)
        CommandRecord(id, first.deviceId, Channel.valueOf(first.channel), steps)
    }
}
