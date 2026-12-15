package com.km3.console.data

import androidx.datastore.preferences.core.PreferenceDataStoreFactory
import com.km3.console.link.Channel
import com.km3.console.link.ServerLink
import com.km3.console.link.WireJson
import com.km3.console.ui.canEmergencyStop
import com.km3.console.ui.ordinaryControlAllowed
import io.mockk.every
import io.mockk.mockk
import kotlinx.coroutines.*
import kotlinx.coroutines.flow.first
import okhttp3.*
import okhttp3.MediaType.Companion.toMediaType
import okhttp3.ResponseBody.Companion.toResponseBody
import org.junit.Assert.*
import org.junit.Test
import java.io.File
import java.nio.file.Files
import java.util.concurrent.CopyOnWriteArrayList
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit

/** Synthetic public fixtures only: real file DataStore + ServerLink, no network/Android/private data. */
class ProxySessionRecoveryTest {
    private class Fixture {
        val clock = FakeClock()
        val signer = FixtureSigner() // Models the same persistent Android Keystore identity across processes.
        val requests = CopyOnWriteArrayList<String>()
        @Volatile var failure: Pair<Int, String>? = null
        @Volatile var identityGate: CountDownLatch? = null
        val identityEntered = CompletableDeferred<Unit>()
        val http = OkHttpClient.Builder().addInterceptor { chain ->
            val request = chain.request()
            val path = request.url.encodedPath
            requests += path
            if (path == "/api/v1/users/me") identityGate?.let {
                identityEntered.complete(Unit)
                check(it.await(5, TimeUnit.SECONDS)) { "Public synthetic identity gate timed out" }
            }
            val outage = failure.takeIf { path == "/api/v1/users/me" }
            val data: Any = when (path) {
                "/api/v1/users/me" -> mapOf("username" to "public-synthetic-user", "role" to "operator")
                "/api/v1/devices" -> mapOf("devices" to listOf(mapOf("device_id" to "device-test",
                    "name" to "公开合成设备", "status" to "online")))
                else -> emptyMap<String, String>()
            }
            val body = outage?.second ?: WireJson.encode(mapOf("success" to true, "data" to data))
            Response.Builder().request(request).protocol(Protocol.HTTP_1_1)
                .code(outage?.first ?: 200).message("public synthetic fixture")
                .body(body.toResponseBody("text/plain".toMediaType())).build()
        }.build()
        // Keep the relay healthy after REST revalidation; do not contact an actual WS endpoint.
        val client: OkHttpClient = mockk()
        init {
            every { client.newCall(any()) } answers { http.newCall(firstArg()) }
            every { client.newWebSocket(any(), any()) } answers {
                val request = firstArg<Request>()
                val listener = secondArg<WebSocketListener>()
                val socket: WebSocket = mockk()
                every { socket.send(any<String>()) } returns true
                every { socket.queueSize() } returns 0
                every { socket.cancel() } returns Unit
                listener.onOpen(socket, Response.Builder().request(request).protocol(Protocol.HTTP_1_1)
                    .code(101).message("public synthetic relay").build())
                socket
            }
        }
    }
    private class Process(dir: File, fixture: Fixture) {
        private val storeScope = CoroutineScope(SupervisorJob() + Dispatchers.IO)
        private val repoScope = CoroutineScope(SupervisorJob() + Dispatchers.Default)
        val store = DataStoreLocalStore(PreferenceDataStoreFactory.create(scope = storeScope) {
            File(dir, "synthetic.preferences_pb")
        }, object : SecretCipher {
            // Test-only reversible cipher verifies persistence plumbing, not cryptographic strength.
            override suspend fun encrypt(plaintext: ByteArray) = plaintext.map { (it.toInt() xor 0x5a).toByte() }.toByteArray()
            override suspend fun decrypt(ciphertext: ByteArray) = encrypt(ciphertext)
        })
        val direct = FakeTransport(Channel.DIRECT, false)
        val server = ServerLink(store, fixture.client, fixture.clock)
        val signer = fixture.signer
        val repo = DefaultConsoleRepository(direct, server, store, signer, fixture.clock, repoScope)
        suspend fun close() {
            repoScope.coroutineContext[Job]!!.cancelAndJoin()
            server.disconnect()
            storeScope.coroutineContext[Job]!!.cancelAndJoin()
        }
    }
    private fun proxyRecoveryCase(code: Int, body: String) = runBlocking {
        val dir = Files.createTempDirectory("km3-public-proxy-session-").toFile()
        val fixture = Fixture()
        var p = Process(dir, fixture)
        try {
            val saved = StoredSession("PUBLIC-SYNTHETIC-NOT-A-CREDENTIAL", Session("public-synthetic-user", "operator"),
                fixture.clock.wall + 86400000, "https://public-synthetic.invalid/api/v1/")
            p.store.saveSettings(SiteSettings("https://public-synthetic.invalid", "direct.invalid", 4567))
            p.store.selectDevice("device-test")
            p.store.registerNewKey(p.signer.identity().keyId)
            p.store.writeSession(saved)
            // A fresh process/store must load the encrypted candidate while the proxy is unavailable.
            p.close(); p = Process(dir, fixture)
            fixture.failure = code to body
            p.repo.initialize()
            assertNull(p.repo.state.value.session)
            assertTrue(p.repo.state.value.devices.isEmpty())
            assertFalse(ordinaryControlAllowed(p.repo.state.value))
            assertTrue(p.direct.connected.value)
            assertTrue(canEmergencyStop(p.repo.state.value))
            try { p.repo.sendCommand("thruster.set_output"); fail("Offline ordinary control must remain denied") }
            catch (_: IllegalArgumentException) { }
            p.repo.emergencyStop()
            assertEquals("estop", p.direct.sent.single().command.commandType)
            assertEquals("Proxy $code must not erase restart material", saved, p.store.readSession())
            assertEquals(saved.bearer, p.store.readBearer())
            val attemptsBeforeRecovery = fixture.requests.count { it == "/api/v1/users/me" }
            assertEquals(1, attemptsBeforeRecovery)
            fixture.failure = null
            // The same repository must recover on its bounded retry, without login or another restart.
            withTimeout(5000) { p.repo.state.first { it.session != null } }
            withTimeout(3000) { while (!p.server.connected.value) delay(5) }
            assertEquals(saved.identity, p.repo.state.value.session)
            assertEquals(listOf(DeviceSummary("device-test", "公开合成设备", true)), p.repo.state.value.devices)
            assertEquals(saved, p.store.readSession())
            assertTrue(p.direct.connected.value)
            assertEquals(1, p.direct.connectCalls)
            assertTrue(fixture.requests.count { it == "/api/v1/users/me" } > attemptsBeforeRecovery)
            assertFalse(fixture.requests.any { it.contains("/auth/login") })
        } finally {
            p.close()
            fixture.http.dispatcher.executorService.shutdown()
            fixture.http.connectionPool.evictAll()
            dir.deleteRecursively()
        }
    }
    @Test fun html502DuringColdStartKeepsCandidateAndRecoversWithoutLogin() =
        proxyRecoveryCase(502, "<html><body>502 Bad Gateway</body></html>")
    @Test fun html503DuringColdStartKeepsCandidateAndRecoversWithoutLogin() =
        proxyRecoveryCase(503, "<html><body>503 Service Unavailable</body></html>")
    @Test fun empty503DuringColdStartKeepsCandidateAndRecoversWithoutLogin() = proxyRecoveryCase(503, "")

    @Test fun logoutWhileInitialIdentityResponseIsPendingCannotResurrectDurableSession() = runBlocking {
        val dir = Files.createTempDirectory("km3-public-logout-race-").toFile()
        val fixture = Fixture()
        var p = Process(dir, fixture)
        val gate = CountDownLatch(1)
        try {
            p.store.saveSettings(SiteSettings("https://public-synthetic.invalid", "direct.invalid", 4567))
            p.store.selectDevice("device-test")
            p.store.writeSession(StoredSession("PUBLIC-SYNTHETIC-NOT-A-CREDENTIAL",
                Session("public-synthetic-user", "operator"), fixture.clock.wall + 86400000,
                "https://public-synthetic.invalid/api/v1/"))
            fixture.identityGate = gate
            val initialRestore = async(Dispatchers.Default) { p.repo.initialize() }
            withTimeout(3000) { fixture.identityEntered.await() }
            p.repo.logout()
            assertNull(p.store.readBearer()); assertNull(p.store.readSession())
            assertTrue(p.store.signedOut())
            gate.countDown()
            withTimeout(3000) { initialRestore.await() }
            assertNull("A late identity response must not resurrect a logged-out ticket", p.store.readSession())
            assertNull(p.store.readBearer()); assertNull(p.repo.state.value.session)
            assertTrue(p.repo.state.value.devices.isEmpty())
            assertFalse(p.direct.connected.value); assertFalse(p.server.connected.value)
            p.close(); p = Process(dir, fixture)
            fixture.requests.clear(); p.repo.initialize()
            assertNull(p.store.readSession()); assertNull(p.store.readBearer())
            assertNull(p.repo.state.value.session); assertTrue(p.store.signedOut())
            assertFalse(p.direct.connected.value); assertTrue(fixture.requests.isEmpty())
        } finally {
            gate.countDown()
            p.close()
            fixture.http.dispatcher.executorService.shutdown()
            fixture.http.connectionPool.evictAll()
            dir.deleteRecursively()
        }
    }
}
