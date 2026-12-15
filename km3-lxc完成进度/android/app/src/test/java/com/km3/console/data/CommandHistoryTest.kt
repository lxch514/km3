package com.km3.console.data

import com.km3.console.link.Channel
import com.km3.console.router.CommandRouter
import kotlinx.coroutines.ExperimentalCoroutinesApi
import kotlinx.coroutines.test.*
import org.junit.Assert.*
import org.junit.Test

@OptIn(ExperimentalCoroutinesApi::class)
class CommandHistoryTest {
    private class MemoryHistory : CommandHistoryDao {
        val saved = linkedMapOf<Pair<String,Int>,CommandHistoryRow>()
        var failWrites = false
        override suspend fun append(rows: List<CommandHistoryRow>) {
            if (failWrites) error("disk unavailable")
            rows.forEach { saved.putIfAbsent(it.commandId to it.ordinal, it) }
        }
        override suspend fun readAll() = saved.values.toList()
        override suspend fun readRecent(limit: Int): List<CommandHistoryRow> {
            val recent = saved.keys.map { it.first }.distinct().takeLast(limit).toSet()
            return saved.values.filter { it.commandId in recent }
        }
    }
    @Test fun restartKeepsFullResultAndAckEvidenceAndMarksUnfinishedUnknown() = runTest {
        val ack = LinkEvent.Ack("confirmed", true, message = "接收", reportedAt = "source-ts", receivedAtMonotonicMs = 12, rawPayload = "raw-ack")
        val result = LinkEvent.Result("confirmed", true, "confirmed", "write_ack", "原始消息\n😀",
            mapOf("a" to "值\u0000换行\n", "" to ""), "raw-result", reportedAt = "result-ts", receivedAtMonotonicMs = 13)
        val confirmed = CommandRecord("confirmed", "device-test", Channel.DIRECT, listOf(
            CommandStep(CommandPhase.ACKED, 12, ack = ack), CommandStep(CommandPhase.CONFIRMED, 13, result = result)))
        val unfinished = CommandRecord("unfinished", "device-test", Channel.RELAY, listOf(CommandStep(CommandPhase.ACKED, 15)))
        val restored = HistoryCodec.restore(HistoryCodec.rows(listOf(confirmed, unfinished)), 1000)
        assertEquals(confirmed, restored.first())
        assertEquals(CommandPhase.UNKNOWN, restored.last().latest.phase)
        assertEquals(CommandRouter.UNKNOWN_MESSAGE, restored.last().latest.message)
        val twice = HistoryCodec.restore(HistoryCodec.rows(restored), 2000)
        assertEquals(restored, twice)
    }
    @Test fun repositoryLoadsHistoryWithoutResendingAndRetainsLateResultResolution() = runTest {
        val history = MemoryHistory()
        history.append(HistoryCodec.rows(listOf(CommandRecord("prior", "device-test", Channel.DIRECT,
            listOf(CommandStep(CommandPhase.SENT, 1))))))
        val direct = FakeTransport(Channel.DIRECT)
        val repo = DefaultConsoleRepository(direct, FakeGateway(), MemoryLocalStore(), FixtureSigner(), FakeClock(), backgroundScope, history)
        runCurrent(); repo.initialize(); runCurrent()
        assertEquals(CommandPhase.UNKNOWN, repo.state.value.commands.single().latest.phase)
        assertTrue(direct.sent.isEmpty())
        direct.events.emit(LinkEvent.Result("prior", true, "confirmed", "feedback_reached")); runCurrent()
        assertEquals(CommandPhase.CONFIRMED, repo.state.value.commands.single().latest.phase)
        assertEquals(3, history.saved.size)
    }
    @Test fun historyWriteFailureIsVisibleAndStopRemainsAvailable() = runTest {
        val history = MemoryHistory(); val direct = FakeTransport(Channel.DIRECT); val server = FakeGateway()
        val signer = FixtureSigner(); val store = MemoryLocalStore(); store.registerNewKey(signer.identity().keyId)
        val repo = DefaultConsoleRepository(direct, server, store, signer, FakeClock(), backgroundScope, history)
        runCurrent(); repo.initialize(); repo.login("admin", charArrayOf('p'))
        history.failWrites = true
        repo.emergencyStop(); runCurrent()
        assertEquals(1, direct.sent.size)
        assertTrue(repo.state.value.notice!!.contains("命令历史保存失败"))
        repo.emergencyStop(); runCurrent()
        assertEquals(2, direct.sent.size)
        assertEquals(2, repo.state.value.commands.size)
    }
}
