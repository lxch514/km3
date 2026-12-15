package com.km3.console.link

import com.km3.console.data.*
import io.mockk.every
import io.mockk.mockk
import kotlinx.coroutines.*
import kotlinx.coroutines.flow.first
import okhttp3.*
import okhttp3.MediaType.Companion.toMediaType
import okhttp3.ResponseBody.Companion.toResponseBody
import org.junit.Assert.*
import org.junit.Test
import java.util.concurrent.CopyOnWriteArrayList

class ServerLinkTest {
    private class Tickets(var value: String? = null) : TicketStore {
        override suspend fun readBearer() = value
        override suspend fun writeBearer(value: String?) { this.value = value }
    }
    private data class Received(val path: String, val method: String, val bearer: String?, val body: String?)
    private class HttpFixture {
        val requests = CopyOnWriteArrayList<Received>()
        var unauthorized = false
        var transportFailure = false
        var unavailable = false
        val client = OkHttpClient.Builder().addInterceptor { chain ->
            if (transportFailure) throw java.io.IOException("isolated transport failure")
            val request = chain.request()
            val body = request.body?.let { okio.Buffer().apply { it.writeTo(this) }.readUtf8() }
            requests += Received(request.url.encodedPath, request.method, request.header("Authorization"), body)
            val data: Any = when (request.url.encodedPath) {
                "/api/v1/auth/login" -> mapOf("token" to "offline-ticket", "token_type" to "Bearer", "expires_in" to 3600)
                "/api/v1/users/me" -> mapOf("username" to "offline-user", "role" to "operator")
                "/api/v1/devices" -> mapOf("devices" to listOf(mapOf("device_id" to "offline-fixture-001", "name" to "模拟设备", "status" to "online")))
                else -> mapOf("status" to "ok")
            }
            val code = if (unauthorized) 401 else if (unavailable) 503 else 200
            val envelope = WireJson.encode(mapOf("success" to !unauthorized, "data" to if (unauthorized) null else data,
                "error" to if (unauthorized) mapOf("code" to "EUNAUTHORIZED", "message" to "已失效") else null,
                "ts" to "2026-11-06T00:00:00Z"))
            Response.Builder().request(request).protocol(Protocol.HTTP_1_1).code(code).message("fixture")
                .body(envelope.toResponseBody("application/json".toMediaType())).build()
        }.build()
    }
    @Test fun nativeRestContractUsesBearerAndCorrectUnifiedEnvelope() = runBlocking {
        val fixture = HttpFixture()
        val tickets = Tickets()
        val link = ServerLink(tickets, fixture.client, JvmLinkClock)
        link.connect("", SiteSettings(serverUrl = "https://offline.invalid"))
        val session = link.login("offline-user", "offline-password".toCharArray())
        assertEquals(Session("offline-user", "operator"), session)
        assertEquals("offline-ticket", tickets.value)
        assertEquals(listOf(DeviceSummary("offline-fixture-001", "模拟设备", true)), link.listDevices())
        link.publishPublicKey(PublicIdentity("a".repeat(64), "AQID", listOf("BAUG")))
        link.query("offline-fixture-001", "status")
        assertNull(fixture.requests.first().bearer)
        assertEquals("Bearer offline-ticket", fixture.requests[1].bearer)
        assertEquals("/api/v1/users/me/keys", fixture.requests[3].path)
        val published = WireJson.parse(fixture.requests[3].body!!)
        assertEquals("AQID", published["public_key"])
        assertEquals(listOf("BAUG"), published["attestation"])
        link.logout()
        assertNull(tickets.value)
        assertEquals("/api/v1/auth/logout", fixture.requests.last().path)
    }
    @Test fun http401DeletesTicketAndEmitsSessionExpiration() = runBlocking {
        val fixture = HttpFixture().apply { unauthorized = true }
        val tickets = Tickets("offline-ticket")
        val link = ServerLink(tickets, fixture.client, JvmLinkClock)
        link.connect("", SiteSettings(serverUrl = "https://offline.invalid/api/v1"))
        val event = async(start = CoroutineStart.UNDISPATCHED) { link.events.first() }
        try { link.listDevices(); fail("401 必须拒绝") } catch (_: java.io.IOException) { }
        assertSame(LinkEvent.SessionExpired, withTimeout(3000) { event.await() })
        assertNull(tickets.value)
        link.disconnect()
    }
    @Test fun productionSettingsRejectCleartextAndEmbeddedCredentials() = runBlocking {
        val link = ServerLink(Tickets(), clock = JvmLinkClock)
        for (url in listOf("http://localhost:12345", "https://user:password@offline.invalid", "https://offline.invalid/private", "https://offline.invalid?x=1")) {
            try { link.connect("", SiteSettings(serverUrl = url)); fail("必须拒绝 $url") } catch (_: IllegalArgumentException) { }
        }
    }
    private class WsFixture {
        data class Peer(val socket: WebSocket, val listener: WebSocketListener, val writes: MutableList<String>)
        val peers = CopyOnWriteArrayList<Peer>()
        val client: OkHttpClient = mockk()
        init {
            every { client.newWebSocket(any(), any()) } answers {
                val request = firstArg<Request>()
                assertEquals("https", request.url.scheme)
                assertEquals("/api/v1/frontend/ws", request.url.encodedPath)
                assertEquals("Bearer offline-ticket", request.header("Authorization"))
                val listener = secondArg<WebSocketListener>()
                val writes = CopyOnWriteArrayList<String>()
                val socket = mockk<WebSocket>()
                every { socket.send(any<String>()) } answers { writes += firstArg<String>(); true }
                every { socket.queueSize() } returns 0
                every { socket.cancel() } returns Unit
                every { socket.close(any(), any()) } returns true
                peers += Peer(socket, listener, writes)
                listener.onOpen(socket, Response.Builder().request(request).protocol(Protocol.HTTP_1_1).code(101).message("fixture").build())
                socket
            }
        }
    }
    @Test fun signedEnvelopeUnchangedAndEstopUsesIndependentPrioritySocket() = runBlocking {
        val fixture = WsFixture()
        val tickets = Tickets("offline-ticket")
        val link = ServerLink(tickets, fixture.client, JvmLinkClock)
        try {
            link.connect("offline-fixture-001", SiteSettings(serverUrl = "https://offline.invalid"))
            withTimeout(3000) { while (!link.connected.value) delay(5) }
            assertEquals(2, fixture.peers.size)
            val normal = LinkProtocolTest().signed()
            val estop = LinkProtocolTest().signed(true)
            link.send(normal); link.send(estop)
            assertEquals(normal.envelopeJson, fixture.peers[0].writes.last())
            assertEquals(estop.envelopeJson, fixture.peers[1].writes.single())
            assertEquals("device/offline-fixture-001/status", WireJson.objectValue(WireJson.parse(fixture.peers[0].writes.first())["payload"])["topic"])
        } finally { link.disconnect() }
        assertFalse(link.connected.value)
    }
    @Test fun ws4001ClearsTicketAndNeverReconnectsOrResends() = runBlocking {
        val fixture = WsFixture()
        val tickets = Tickets("offline-ticket")
        val link = ServerLink(tickets, fixture.client, JvmLinkClock)
        try {
            val event = async(start = CoroutineStart.UNDISPATCHED) { link.events.first { it == LinkEvent.SessionExpired } }
            link.connect("offline-fixture-001", SiteSettings(serverUrl = "https://offline.invalid"))
            withTimeout(3000) { while (!link.connected.value) delay(5) }
            val peer = fixture.peers.first()
            peer.listener.onClosing(peer.socket, 4001, "fixture revoked")
            assertSame(LinkEvent.SessionExpired, withTimeout(3000) { event.await() })
            assertNull(tickets.value)
            delay(550)
            assertEquals(2, fixture.peers.size)
            assertFalse(link.connected.value)
        } finally { link.disconnect() }
    }
    @Test fun validCommandStateProducesServerStateWithoutFabricatedDeviceAck() = runBlocking {
        val fixture = WsFixture()
        val arrivalClock = object : com.km3.console.security.ConsoleClock {
            override fun monotonicMs() = 4242L
            override fun wallTimeMs() = 0L
        }
        val link = ServerLink(Tickets("offline-ticket"), fixture.client, arrivalClock)
        try {
            link.connect("offline-fixture-001", SiteSettings(serverUrl = "https://offline.invalid"))
            withTimeout(3000) { while (!link.connected.value) delay(5) }
            val event = async(start = CoroutineStart.UNDISPATCHED) { link.events.first() }
            val peer = fixture.peers.first()
            peer.listener.onMessage(peer.socket, LinkProtocol.envelope("command_state", mapOf(
                "command_id" to "019c0000-0000-7000-8000-000000000001", "status" to "queued")))
            val result = withTimeout(3000) { event.await() }
            assertTrue(result is LinkEvent.ServerState)
            assertEquals("queued", (result as LinkEvent.ServerState).status)
            assertEquals(4242L, result.receivedAtMonotonicMs)
        } finally { link.disconnect() }
    }
    @Test fun reconnectRestoresSubscriptionWithoutResendingCommand() = runBlocking {
        val fixture = WsFixture()
        val link = ServerLink(Tickets("offline-ticket"), fixture.client, JvmLinkClock)
        try {
            link.connect("offline-fixture-001", SiteSettings(serverUrl = "https://offline.invalid"))
            withTimeout(3000) { while (!link.connected.value) delay(5) }
            link.send(LinkProtocolTest().signed())
            val peer = fixture.peers.first()
            peer.listener.onClosing(peer.socket, 1001, "fixture connection lost")
            withTimeout(3000) { while (fixture.peers.size < 4 || !link.connected.value) delay(5) }
            val newWrites = fixture.peers.drop(2).flatMap { it.writes }
            assertTrue(newWrites.any { WireJson.parse(it)["type"] == "subscribe" })
            assertFalse(newWrites.any { WireJson.parse(it)["type"] in setOf("command", "estop") })
        } finally { link.disconnect() }
    }
    @Test fun httpTransportAnd503FailuresWithdrawLiveAuthorizationWithoutErasingCandidateTicket() = runBlocking {
        for (transportFailure in listOf(true, false)) {
            val fixture = HttpFixture().apply { this.transportFailure = transportFailure; unavailable = !transportFailure }
            val tickets = Tickets("offline-ticket")
            val link = ServerLink(tickets, fixture.client, JvmLinkClock)
            link.connect("", SiteSettings(serverUrl = "https://offline.invalid"))
            val event = async(start = CoroutineStart.UNDISPATCHED) { link.events.first() }
            try { link.listDevices(); fail("Unavailable server must fail") } catch (_: java.io.IOException) { }
            assertSame(LinkEvent.ServerUnavailable, withTimeout(3000) { event.await() })
            assertEquals("offline-ticket", tickets.value)
            link.disconnect()
        }
    }

}
