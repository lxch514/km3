package com.km3.console.link

import com.km3.console.data.*
import com.km3.console.security.CommandSecurity
import km3.protocol.Km3
import kotlinx.coroutines.*
import org.junit.Assert.*
import org.junit.Test
import java.io.ByteArrayOutputStream
import java.io.OutputStream
import java.io.PipedInputStream
import java.io.PipedOutputStream
import java.security.KeyPairGenerator
import java.security.Signature
import java.security.spec.ECGenParameterSpec
import java.util.Base64
import java.util.UUID
import java.util.concurrent.atomic.AtomicInteger

/** Runs unchanged against source78 (red) and combined staged candidate (green).
 * Real DeviceLink/FrameCodec/LinkProtocol/CommandSecurity/generated protobuf; fake streams only.
 * C++ guard is transcribed as a scalar equality assertion, not claimed to execute native Core.
 */
class DirectFrameSequenceTest {
    private val device = "frame-v2-local-fixture"
    private class Fixture : DirectConnection {
        override val input = PipedInputStream(65536)
        private val toApp = PipedOutputStream(input)
        private val bytes = ByteArrayOutputStream()
        private val activeWrites = AtomicInteger()
        val overlappingWrites = AtomicInteger()
        override val output = object : OutputStream() {
            override fun write(value: Int) = error("bulk frame write expected")
            override fun write(data: ByteArray, offset: Int, length: Int) {
                if (activeWrites.incrementAndGet() != 1) overlappingWrites.incrementAndGet()
                try { Thread.sleep(1); bytes.write(data,offset,length) }
                finally { activeWrites.decrementAndGet() }
            }
        }
        fun frames(): List<FrameCodec.Frame> {
            val stream=bytes.toByteArray().inputStream();val result=mutableListOf<FrameCodec.Frame>()
            while (true) result += FrameCodec.read(stream) ?: break
            return result
        }
        fun report(device: String) {
            val status=Km3.StatusReport.newBuilder().setDeviceId(device).setSchemaVersion(2)
                .setBootId("00000000-0000-4000-8000-000000000002").setSampleSeq(1)
                .setCapabilities(Km3.Capabilities.newBuilder().setProtocolVersion("1.0").setDictionaryVersion(1)).build()
            val message=Km3.Message.newBuilder().setType(Km3.MessageType.STATUS_REPORT).setStatus(status).build()
            toApp.write(FrameCodec.encode(message.typeValue,0,message.toByteArray()));toApp.flush()
        }
        override fun close() { runCatching { toApp.close() };runCatching { input.close() } }
    }
    private fun settings(interval: Long = 100) = SiteSettings(directHost="fixture.invalid",directPort=12345,
        heartbeatIntervalMs=interval,heartbeatTimeoutMs=interval+5000)
    private suspend fun waitFrames(f: Fixture, n: Int) = withTimeout(5000) {
        while (f.frames().size<n) delay(2)
        f.frames()
    }
    private fun coreSequenceGuard(frame: FrameCodec.Frame) {
        val message=Km3.Message.parseFrom(frame.payload)
        assertEquals("C++ ReadBody guard: Message.seq_num must equal frame.seq_num; type=${frame.type}",frame.seqNum,message.seqNum)
        assertEquals(frame.type,message.typeValue)
    }
    private data class SignedFixture(val signed: SignedCommand,val canonical: ByteArray,val spki: ByteArray)
    private fun signed(estop: Boolean, index: Int = 0): SignedFixture {
        val generator=KeyPairGenerator.getInstance("EC");generator.initialize(ECGenParameterSpec("secp256r1"))
        val keys=generator.generateKeyPair();val keyId=CommandSecurity.keyId(keys.public.encoded)
        val c=CommandSecurity.Command(device,"019c0000-0000-7000-8000-${(index+1).toString().padStart(12,'0')}",
            if(estop) "estop" else "thruster.set_output",if(estop) emptyMap() else mapOf("percent" to "0.2500","enabled" to "true"),
            if(estop) 1 else 3,15000,"2026-11-06T08:00:00.123456+08:00","18446744073709551615",keyId)
        val canonical=CommandSecurity.canonicalCommand(c).toByteArray(Charsets.UTF_8)
        val signer=Signature.getInstance("SHA256withECDSA");signer.initSign(keys.private);signer.update(canonical)
        val signature=Base64.getEncoder().encodeToString(signer.sign())
        val payload=String(canonical,Charsets.UTF_8).dropLast(1)+",\"sig\":\"$signature\",\"sig_alg\":\"${CommandSecurity.SIGNATURE_ALGORITHM}\"}"
        val envelope="{\"type\":\"${if(estop) "estop" else "command"}\",\"id\":\"${UUID.randomUUID()}\",\"ts\":\"${c.ts}\",\"payload\":$payload}"
        return SignedFixture(SignedCommand(c,signature,envelope),canonical,keys.public.encoded)
    }
    private fun signedPayloadUnchanged(source: SignedFixture, frame: FrameCodec.Frame) {
        val before=LinkProtocol.commandMessage(source.signed)
        val after=Km3.Message.parseFrom(frame.payload)
        val expected=if(before.hasEstop()) before.estop.command else before.command
        val actual=if(after.hasEstop()) after.estop.command else after.command
        assertArrayEquals("inner signed Command protobuf must be byte-identical",expected.toByteArray(),actual.toByteArray())
        assertEquals(source.signed.sig,actual.signature);assertEquals(source.signed.command.keyId,actual.keyId)
        assertEquals("18446744073709551615",actual.commandSeq.toULong().toString())
        assertArrayEquals(source.canonical,CommandSecurity.canonicalCommand(source.signed.command).toByteArray(Charsets.UTF_8))
        assertTrue(CommandSecurity.verifyP256(source.spki,source.canonical,Base64.getDecoder().decode(actual.signature)))
        assertArrayEquals("only outer Message.seq_num may change",before.toBuilder().clearSeqNum().build().toByteArray(),
            after.toBuilder().clearSeqNum().build().toByteArray())
    }
    @Test fun secondHeartbeatMatchesHeaderAndKeepsIndependentInnerHeartbeatCounter() = runBlocking {
        val f=Fixture();val link=DeviceLink(EthernetConnector { _,_,_->f })
        try {
            link.connect(device,settings());val frames=waitFrames(f,2)
            assertEquals(0,frames[0].seqNum);assertEquals(1,frames[1].seqNum)
            frames.take(2).forEach(::coreSequenceGuard)
            assertEquals(0,Km3.Message.parseFrom(frames[0].payload).heartbeat.sequence)
            assertEquals(1,Km3.Message.parseFrom(frames[1].payload).heartbeat.sequence)
        } finally { link.disconnect() }
    }
    @Test fun explicitReconnectFirstHeartbeatUsesContinuingTransportSequence() = runBlocking {
        val fixtures=listOf(Fixture(),Fixture());val attempts=AtomicInteger()
        val link=DeviceLink(EthernetConnector { _,_,_->fixtures[attempts.getAndIncrement()] })
        try {
            link.connect(device,settings());waitFrames(fixtures[0],2);link.disconnect()
            val previous=fixtures[0].frames().last().seqNum
            link.connect(device,settings(60000));val resumed=waitFrames(fixtures[1],1).first()
            assertEquals((previous+1) and 0xffff,resumed.seqNum);assertTrue(resumed.seqNum>0)
            coreSequenceGuard(resumed);assertEquals(0,Km3.Message.parseFrom(resumed.payload).heartbeat.sequence)
        } finally { link.disconnect() }
    }
    @Test fun automaticReconnectKeepsSequenceWithoutResettingOrResendingOldFrames() = runBlocking {
        val fixtures=listOf(Fixture(),Fixture());val attempts=AtomicInteger()
        val link=DeviceLink(EthernetConnector { _,_,_->fixtures[attempts.getAndIncrement().coerceAtMost(1)] })
        try {
            link.connect(device,settings(60000));waitFrames(fixtures[0],1);fixtures[0].close()
            val next=waitFrames(fixtures[1],1).first()
            assertEquals(1,next.seqNum);coreSequenceGuard(next)
            assertEquals(1,fixtures[1].frames().size)
        } finally { link.disconnect() }
    }
    @Test fun sixteenBitWraparoundUpdatesBothHeaderAndOuterMessage() = runBlocking {
        val f=Fixture();val link=DeviceLink(EthernetConnector { _,_,_->f })
        // Narrow test seam: existing private counter is set before any writer coroutine starts.
        DeviceLink::class.java.getDeclaredField("frameSequence").apply { isAccessible=true }.setInt(link,65535)
        try {
            link.connect(device,settings());val frames=waitFrames(f,2)
            assertEquals(65535,frames[0].seqNum);assertEquals(0,frames[1].seqNum)
            frames.take(2).forEach(::coreSequenceGuard)
        } finally { link.disconnect() }
    }
    @Test fun commandAndEstopPreserveCanonicalSignatureKeyIdAndCommandSequence() = runBlocking {
        val f=Fixture();val link=DeviceLink(EthernetConnector { _,_,_->f })
        try {
            link.connect(device,settings(60000));waitFrames(f,1);f.report(device)
            withTimeout(5000) { while(!link.connected.value) delay(2) }
            val ordinary=signed(false);val urgent=signed(true,1)
            link.send(ordinary.signed);waitFrames(f,2);link.send(urgent.signed)
            val frames=waitFrames(f,3)
            assertEquals(FrameType.COMMAND,frames[1].type);assertEquals(FrameType.ESTOP,frames[2].type)
            signedPayloadUnchanged(ordinary,frames[1]);signedPayloadUnchanged(urgent,frames[2])
            frames.forEach(::coreSequenceGuard)
        } finally { link.disconnect() }
    }
    @Test fun simultaneousOrdinaryAndUrgentWritesHaveOneAtomicWireSequenceOrder() = runBlocking {
        val f=Fixture();val link=DeviceLink(EthernetConnector { _,_,_->f })
        try {
            link.connect(device,settings(60000));waitFrames(f,1);f.report(device)
            withTimeout(5000) { while(!link.connected.value) delay(2) }
            val fixtures=(0 until 24).map { signed(it%2==0,it) }
            coroutineScope { fixtures.forEach { source -> launch(Dispatchers.Default) { link.send(source.signed) } } }
            val frames=waitFrames(f,25)
            assertEquals(0,f.overlappingWrites.get());assertEquals(25,frames.size)
            assertEquals((0..24).toList(),frames.map { it.seqNum })
            val byId=fixtures.associateBy { it.signed.command.commandId }
            frames.drop(1).forEach { frame ->
                val m=Km3.Message.parseFrom(frame.payload)
                val c=if(m.hasEstop()) m.estop.command else m.command
                signedPayloadUnchanged(byId.getValue(c.commandId),frame)
            }
            frames.forEach(::coreSequenceGuard)
        } finally { link.disconnect() }
    }
}
