package com.km3.console.link

import com.km3.console.data.SiteSettings
import km3.protocol.Km3
import kotlinx.coroutines.*
import kotlinx.coroutines.flow.first
import org.junit.Assert.*
import org.junit.Test
import java.io.ByteArrayOutputStream
import java.io.PipedInputStream
import java.io.PipedOutputStream
import java.io.OutputStream
import java.io.IOException
import java.util.concurrent.CountDownLatch
import java.util.concurrent.atomic.AtomicInteger

class DeviceLinkTest {
    private class Fixture : DirectConnection {
        override val input = PipedInputStream(65536)
        val deviceWrites = PipedOutputStream(input)
        override val output = ByteArrayOutputStream()
        var closed = false
        override fun close() { closed = true; deviceWrites.close(); input.close() }
        fun send(m: Km3.Message) { deviceWrites.write(FrameCodec.encode(m.typeValue, 1, m.toByteArray())); deviceWrites.flush() }
    }
    @Test fun identityStatusRequiredBeforeReadyAndDisconnectClosesIo() = runBlocking {
        val fixture = Fixture()
        val attempts = AtomicInteger()
        val link = DeviceLink(EthernetConnector { host, port, _ ->
            assertEquals("fixture.invalid", host); assertEquals(12345, port); attempts.incrementAndGet(); fixture
        }, { 4242L })
        try {
            link.connect("offline-fixture-001", SiteSettings(directHost = "fixture.invalid", directPort = 12345))
            withTimeout(3000) { while (fixture.output.size() == 0) delay(5) }
            assertFalse(link.connected.value)
            fixture.send(LinkProtocol.heartbeat(1))
            delay(20)
            assertFalse(link.connected.value)
            val statusEvent = async(start = CoroutineStart.UNDISPATCHED) { link.events.first { it is com.km3.console.data.LinkEvent.Status } }
            fixture.send(Km3.Message.newBuilder().setType(Km3.MessageType.STATUS_REPORT).setStatus(LinkProtocolTest().status()).build())
            withTimeout(3000) { while (!link.connected.value) delay(5) }
            assertEquals(4242L, (withTimeout(3000) { statusEvent.await() } as com.km3.console.data.LinkEvent.Status).snapshot.receivedAtMonotonicMs)
            link.send(LinkProtocolTest().signed(true))
            assertEquals(1, attempts.get())
        } finally { link.disconnect() }
        assertFalse(link.connected.value)
        assertTrue(fixture.closed)
        val wire = fixture.output.toByteArray().inputStream()
        assertEquals(FrameType.HEARTBEAT, FrameCodec.read(wire)!!.type)
        assertEquals(FrameType.ESTOP, FrameCodec.read(wire)!!.type)
    }
    @Test fun malformedFrameClosesSessionAndNoCommandIsResent() = runBlocking {
        val fixture = Fixture()
        val link = DeviceLink(EthernetConnector { _, _, _ -> fixture })
        try {
            link.connect("offline-fixture-001", SiteSettings(directHost = "fixture.invalid", directPort = 12345))
            withTimeout(3000) { while (fixture.output.size() == 0) delay(5) }
            val bytes = FrameCodec.encode(FrameType.HEARTBEAT, 0, LinkProtocol.heartbeat(1).toByteArray())
            bytes[8] = (bytes[8].toInt() xor 1).toByte()
            fixture.deviceWrites.write(bytes); fixture.deviceWrites.flush()
            withTimeout(3000) { while (!fixture.closed) delay(5) }
            assertFalse(link.connected.value)
        } finally { link.disconnect() }
    }
    @Test fun heartbeatTimeoutClosesBlockedReadWithinConfiguredBudget() = runBlocking {
        val fixture = Fixture()
        val link = DeviceLink(EthernetConnector { _, _, _ -> fixture })
        try {
            link.connect("offline-fixture-001", SiteSettings(directHost = "fixture.invalid", directPort = 12345,
                heartbeatIntervalMs = 20, heartbeatTimeoutMs = 80))
            withTimeout(3000) { while (!fixture.closed) delay(5) }
            assertFalse(link.connected.value)
        } finally { link.disconnect() }
    }
    @Test fun blockedWriteHasFiniteBudgetClosesStreamAndNeverReplaysQueuedFrames() = runBlocking {
        val pipeInput = PipedInputStream(65536)
        val deviceWrites = PipedOutputStream(pipeInput)
        val stalled = CountDownLatch(1)
        val released = CountDownLatch(1)
        val writes = AtomicInteger()
        val first = object : DirectConnection {
            override val input = pipeInput
            override val output = object : OutputStream() {
                override fun write(value: Int) = error("bulk write expected")
                override fun write(bytes: ByteArray, off: Int, length: Int) {
                    if (writes.incrementAndGet() == 1) return // initial heartbeat
                    stalled.countDown()
                    released.await()
                    throw IOException("fixture socket closed")
                }
            }
            override fun close() { released.countDown(); deviceWrites.close(); pipeInput.close() }
        }
        val second = Fixture()
        val attempts = AtomicInteger()
        val link = DeviceLink(EthernetConnector { _, _, _ -> if (attempts.incrementAndGet() == 1) first else second })
        try {
            link.connect("offline-fixture-001", SiteSettings(directHost = "fixture.invalid", directPort = 12345,
                connectTimeoutMs = 100, heartbeatIntervalMs = 500, heartbeatTimeoutMs = 2000))
            withTimeout(3000) { while (writes.get() == 0) delay(5) }
            val status = Km3.Message.newBuilder().setType(Km3.MessageType.STATUS_REPORT).setStatus(LinkProtocolTest().status()).build()
            deviceWrites.write(FrameCodec.encode(status.typeValue, 1, status.toByteArray())); deviceWrites.flush()
            withTimeout(3000) { while (!link.connected.value) delay(5) }
            link.send(LinkProtocolTest().signed())
            withTimeout(3000) { while (stalled.count != 0L) delay(5) }
            val urgent = async { runCatching { link.send(LinkProtocolTest().signed(true)) } }
            assertTrue(withTimeout(3000) { urgent.await() }.isFailure)
            assertEquals(0L, released.count)
            withTimeout(3000) { while (second.output.size() == 0) delay(5) }
            second.send(status)
            withTimeout(3000) { while (!link.connected.value) delay(5) }
            val frames = second.output.toByteArray().inputStream()
            assertEquals(FrameType.HEARTBEAT, FrameCodec.read(frames)!!.type)
            assertNull(FrameCodec.read(frames))
        } finally { link.disconnect() }
    }
    @Test fun emergencyLatencyEndsOnlyAfterActualStreamFlushAndRecordsFailuresSeparately() = runBlocking {
        var now = 100L
        val trace = com.km3.console.diagnostics.EmergencyStopTrace({ now }, sink = { throw IllegalStateException("diagnostic sink failed") })
        val fixture = Fixture()
        val flushEntered = CompletableDeferred<Unit>()
        val releaseFlush = CountDownLatch(1)
        var flushes = 0
        var failFlush = false
        val observed = object : DirectConnection {
            override val input = fixture.input
            override val output = object : OutputStream() {
                override fun write(value: Int) { fixture.output.write(value) }
                override fun write(bytes: ByteArray, off: Int, length: Int) { fixture.output.write(bytes, off, length) }
                override fun flush() {
                    if (++flushes > 1) {
                        flushEntered.complete(Unit)
                        releaseFlush.await()
                        if (failFlush) throw IOException("flush fixture")
                        now = 900
                    }
                }
            }
            override fun close() { releaseFlush.countDown(); fixture.close() }
        }
        val link = DeviceLink(EthernetConnector { _, _, _ -> observed }, { 1000L }, trace)
        try {
            val stop = LinkProtocolTest().signed(true)
            val token = trace.begin(50); trace.bind(token, stop.command.commandId, stop.command.deviceId)
            link.connect(stop.command.deviceId, SiteSettings(directHost = "fixture.invalid", directPort = 12345))
            withTimeout(3000) { while (fixture.output.size() == 0) delay(5) }
            fixture.send(Km3.Message.newBuilder().setType(Km3.MessageType.STATUS_REPORT).setStatus(LinkProtocolTest().status()).build())
            withTimeout(3000) { while (!link.connected.value) delay(5) }
            val pending = async { link.send(stop) }
            withTimeout(3000) { flushEntered.await() }
            assertTrue(trace.snapshot().isEmpty()) // Router SENT/write() entry are not the endpoint.
            releaseFlush.countDown(); withTimeout(3000) { pending.await() }
            assertEquals(850L, trace.snapshot().single().elapsedNanos)
            assertEquals("write_flush_success", trace.snapshot().single().result)
            failFlush = true
            assertTrue(runCatching { link.send(stop) }.isFailure)
            assertNull(trace.snapshot().last().elapsedNanos)
            assertEquals("write_failed", trace.snapshot().last().result)
            assertFalse(link.connected.value)
        } finally { link.disconnect() }
    }

}
