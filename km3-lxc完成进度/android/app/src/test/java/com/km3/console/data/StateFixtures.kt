package com.km3.console.data

import com.km3.console.link.Channel
import com.km3.console.security.*
import kotlinx.coroutines.CompletableDeferred
import kotlinx.coroutines.flow.MutableSharedFlow
import kotlinx.coroutines.flow.MutableStateFlow
import java.security.KeyPairGenerator
import java.security.Signature
import java.security.spec.ECGenParameterSpec
import java.util.Base64

class FakeClock(var now: Long = 1000, var wall: Long = 1780000000000) : ConsoleClock {
    override fun monotonicMs() = now
    override fun wallTimeMs() = wall
}
/** JVM fixture only. Never available to the application or Keystore fallback. */
class FixtureSigner : CommandSigner {
    private val pair = KeyPairGenerator.getInstance("EC").run { initialize(ECGenParameterSpec("secp256r1")); generateKeyPair() }
    override suspend fun identity() = PublicIdentity(CommandSecurity.keyId(pair.public.encoded),
        Base64.getEncoder().encodeToString(pair.public.encoded), emptyList())
    override suspend fun prepare(challenge: ByteArray) = identity()
    override suspend fun sign(canonical: ByteArray): ByteArray = Signature.getInstance("SHA256withECDSA").run {
        initSign(pair.private); update(canonical); sign()
    }
}
open class FakeTransport(override val channel: Channel, online: Boolean = false) : CommandTransport {
    override val connected = MutableStateFlow(online)
    override val events = MutableSharedFlow<LinkEvent>(extraBufferCapacity = 100)
    val sent = mutableListOf<SignedCommand>()
    var firstWriteGate: CompletableDeferred<Unit>? = null
    var connectCalls = 0
    override suspend fun connect(deviceId: String, settings: SiteSettings) {
        connectCalls++
        connected.value = deviceId.isNotBlank() && (channel == Channel.RELAY ||
            (settings.directHost.isNotBlank() && settings.directPort != null))
    }
    override suspend fun disconnect() { connected.value = false }
    override suspend fun send(command: SignedCommand) {
        sent.add(command)
        if (sent.size == 1) firstWriteGate?.await()
    }
}
open class FakeGateway(online: Boolean = false) : FakeTransport(Channel.RELAY, online), ServerGateway {
    var role = "admin"
    var deviceList = listOf(DeviceSummary("device-test", "模拟设备", true), DeviceSummary("device-other", "另一设备", true))
    override suspend fun login(username: String, password: CharArray) = Session(username, role)
    override suspend fun logout() = Unit
    override suspend fun listDevices() = deviceList
    override suspend fun publishPublicKey(identity: PublicIdentity) = Unit
    override suspend fun query(deviceId: String, resource: String) = "$deviceId:$resource"
}
class MemoryLocalStore : LocalStore {
    var site = SiteSettings(serverUrl = "https://example.invalid", directHost = "direct.invalid", directPort = 4567)
    var selected: String? = "device-test"
    var ticket: String? = null
    var localSignedOut = false
    override suspend fun signedOut() = localSignedOut
    override suspend fun setSignedOut(value: Boolean) { localSignedOut = value }
    val counts = mutableMapOf<String, java.math.BigInteger>()
    override suspend fun settings() = site
    override suspend fun saveSettings(value: SiteSettings) { site = value }
    override suspend fun selectedDevice() = selected
    override suspend fun selectDevice(id: String?) { selected = id }
    override suspend fun debugEnabled() = false
    override suspend fun setDebugEnabled(value: Boolean) = Unit
    override suspend fun readBearer() = ticket
    override suspend fun writeBearer(value: String?) { ticket = value }
    override suspend fun registerNewKey(keyId: String) { check(keyId !in counts); counts[keyId] = java.math.BigInteger.ZERO }
    override suspend fun allocateSequence(keyId: String): String {
        val next = (counts[keyId] ?: error("missing key")).add(java.math.BigInteger.ONE)
        counts[keyId] = next; return next.toString()
    }
}
suspend fun fixtureCommand(id: String, priority: Int = 3): SignedCommand {
    val signer = FixtureSigner()
    val c = CommandSecurity.Command("device-test", id, if (priority == 1) "estop" else "thruster.set_output",
        emptyMap(), priority, 15000, "2026-11-06T00:00:00Z", "1", signer.identity().keyId)
    return SignedCommand(c, Base64.getEncoder().encodeToString(signer.sign(CommandSecurity.canonicalCommand(c).toByteArray())), "exact-envelope-$id")
}
