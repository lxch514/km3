package com.km3.console.link

import com.km3.console.data.*
import com.km3.console.security.CommandSecurity
import kotlinx.coroutines.*
import kotlinx.coroutines.flow.collect
import okhttp3.OkHttpClient
import org.junit.Assert.*
import org.junit.Assume.assumeTrue
import org.junit.Test
import java.io.File
import java.security.KeyPairGenerator
import java.security.KeyStore
import java.security.MessageDigest
import java.security.Signature
import java.security.cert.CertificateFactory
import java.security.spec.ECGenParameterSpec
import java.time.Instant
import java.util.Base64
import java.util.UUID
import java.util.concurrent.CopyOnWriteArrayList
import javax.net.ssl.SSLContext
import javax.net.ssl.TrustManagerFactory
import javax.net.ssl.X509TrustManager

/** Actual localhost TLS/WSS/M3/PG16 interop. Keys are disposable host fixtures, never G30/TEE. */
class AndroidLinksIntegrationTest {
    @Test fun realM3HttpsWssLifecycle() = runBlocking {
        val path = System.getenv("KM3_ANDROID_LINK_FIXTURE")
        assumeTrue("Run tools/testing/verify_android_links.py for real localhost interop", path != null)
        val cfg = WireJson.parse(File(path!!).readText())
        val directory = File(cfg["directory"] as String)
        val ca = File(cfg["ca"] as String).inputStream().use { CertificateFactory.getInstance("X.509").generateCertificate(it) }
        val store = KeyStore.getInstance(KeyStore.getDefaultType()).apply { load(null); setCertificateEntry("fixture-ca", ca) }
        val trust = TrustManagerFactory.getInstance(TrustManagerFactory.getDefaultAlgorithm()).apply { init(store) }.trustManagers
            .filterIsInstance<X509TrustManager>().single()
        val ssl = SSLContext.getInstance("TLSv1.3").apply { init(null, arrayOf(trust), null) }
        // Test injection trusts exactly this temporary CA; default hostname verifier is retained.
        val client = OkHttpClient.Builder().sslSocketFactory(ssl.socketFactory, trust).build()
        val tickets = object : TicketStore {
            var value: String? = null
            override suspend fun readBearer() = value
            override suspend fun writeBearer(value: String?) { this.value = value }
        }
        val link = ServerLink(tickets, client, JvmLinkClock)
        val events = CopyOnWriteArrayList<LinkEvent>()
        val collector = launch(Dispatchers.Default) { link.events.collect { events += it } }
        val device = cfg["device_id"] as String
        val settings = SiteSettings(serverUrl = cfg["url"] as String, heartbeatIntervalMs = 1000, heartbeatTimeoutMs = 10000)
        val pair = KeyPairGenerator.getInstance("EC").apply { initialize(ECGenParameterSpec("secp256r1")) }.generateKeyPair()
        val keyId = MessageDigest.getInstance("SHA-256").digest(pair.public.encoded).joinToString("") { "%02x".format(it.toInt() and 255) }
        val spki = Base64.getEncoder().encodeToString(pair.public.encoded)
        File(directory, "signing-public.json").writeText(WireJson.encode(mapOf("spki" to spki)))
        var sequence = 9007199254740993UL
        fun signed(estop: Boolean = false, wait: Boolean = false): SignedCommand {
            val now = Instant.now()
            val time = now.toString()
            val rand = UUID.randomUUID()
            val id = UUID((now.toEpochMilli() shl 16) or 0x7000L or (rand.mostSignificantBits and 0xfff),
                (rand.leastSignificantBits and 0x3fffffffffffffffL) or Long.MIN_VALUE).toString()
            val c = CommandSecurity.Command(device, id, if (estop) "estop" else "thruster.set_output",
                if (estop) emptyMap() else mapOf("target_id" to "fixture.thruster", "output_percent" to "1.0") +
                    if (wait) mapOf("fixture_wait" to "true") else emptyMap(), if (estop) 1 else 3, 15000,
                time, (sequence++).toString(), keyId)
            val canonical = CommandSecurity.canonicalCommand(c)
            val sig = Base64.getEncoder().encodeToString(Signature.getInstance("SHA256withECDSA").run {
                initSign(pair.private); update(canonical.toByteArray(Charsets.UTF_8)); sign()
            })
            val payload = canonical.dropLast(1) + ",\"sig\":\"$sig\",\"sig_alg\":\"${CommandSecurity.SIGNATURE_ALGORITHM}\"}"
            return SignedCommand(c, sig, "{\"type\":\"${if (estop) "estop" else "command"}\",\"id\":\"${UUID.randomUUID()}\",\"ts\":\"$time\",\"payload\":$payload}")
        }
        suspend fun awaitState(command: SignedCommand, status: String): LinkEvent.ServerState = withTimeout(10000) {
            while (true) {
                events.filterIsInstance<LinkEvent.ServerState>().firstOrNull { it.commandId == command.command.commandId && it.status == status }?.let { return@withTimeout it }
                delay(10)
            }
            @Suppress("UNREACHABLE_CODE") error("unreachable")
        }
        try {
            link.connect("", settings)
            assertEquals("m4_fixture", link.login(cfg["username"] as String, (cfg["password"] as String).toCharArray()).username)
            assertTrue(link.listDevices().any { it.id == device && it.online })
            link.publishPublicKey(PublicIdentity(keyId, spki, emptyList()))
            link.connect(device, settings)
            withTimeout(10000) { while (!link.connected.value) delay(10) }
            withTimeout(10000) { while (events.none { it is LinkEvent.Status }) delay(10) }
            val snapshot = events.filterIsInstance<LinkEvent.Status>().last().snapshot
            assertEquals("VALIDITY_VALID", snapshot.validity)
            assertTrue(snapshot.sequence!!.toULong() > 9007199254740992UL)
            assertEquals("thruster.set_output", snapshot.targets.single().commands.first { it == "thruster.set_output" })
            val normal = signed()
            link.send(normal)
            awaitState(normal, "acked")
            val result = awaitState(normal, "completed").result!!
            assertEquals("confirmed", result.executionState)
            assertEquals("write_ack", result.completionBasis)
            assertEquals("host-only", result.data["fixture"])
            assertTrue(events.indexOfFirst { it is LinkEvent.ServerState && it.commandId == normal.command.commandId && it.status == "acked" } <
                events.indexOfFirst { it is LinkEvent.ServerState && it.commandId == normal.command.commandId && it.status == "completed" })
            val estop = signed(estop = true)
            link.send(estop)
            assertEquals("confirmed", awaitState(estop, "completed").result!!.executionState)
            val inflight = signed(wait = true)
            link.send(inflight)
            awaitState(inflight, "acked")
            val seenStatus = events.filterIsInstance<LinkEvent.Status>().size
            File(directory, "drop-frontends").createNewFile()
            withTimeout(10000) { while (!File(directory, "frontends-dropped").exists()) delay(5) }
            withTimeout(10000) { while (!link.connected.value || events.filterIsInstance<LinkEvent.Status>().size <= seenStatus) delay(10) }
            delay(600)
            File(directory, "revoke-session").createNewFile()
            withTimeout(10000) { while (events.none { it == LinkEvent.SessionExpired }) delay(10) }
            assertNull(tickets.value)
            assertFalse(link.connected.value)
            println("Real localhost M3 HTTPS/WSS: login/list/key/status/ACK->RESULT/P1/reconnect-no-resend/4001 passed; host fixture signer only")
        } finally {
            link.disconnect(); collector.cancelAndJoin(); client.dispatcher.executorService.shutdown(); client.connectionPool.evictAll()
        }
    }
}
