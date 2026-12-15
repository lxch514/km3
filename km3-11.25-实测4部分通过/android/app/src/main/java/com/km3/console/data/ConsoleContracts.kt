package com.km3.console.data

import com.km3.console.link.Channel
import com.km3.console.security.CommandSecurity
import kotlinx.coroutines.flow.Flow
import kotlinx.coroutines.flow.StateFlow

/** Only operator supplied site values are persisted. No physical site defaults. */
data class SiteSettings(val serverUrl: String = "", val directHost: String = "", val directPort: Int? = null,
                        val commandTimeoutMs: Long = 15000, val staleAfterMs: Long = 3000,
                        val heartbeatIntervalMs: Long = 5000, val heartbeatTimeoutMs: Long = 30000,
                        val connectTimeoutMs: Long = 5000)
data class Session(val username: String, val role: String)
/** Encrypted local restart material; identity is never trusted without a fresh server bootstrap. */
data class StoredSession(val bearer: String, val identity: Session, val expiresAtEpochMs: Long,
                         val serverBaseUrl: String)
data class DeviceSummary(val id: String, val name: String, val online: Boolean)
data class PublicIdentity(val keyId: String, val spkiBase64: String, val attestationChainBase64: List<String>,
                          val securityLevel: String? = null, val selfVerified: Boolean = false,
                          val attestationChallengeBase64: String? = null,
                          val signingPolicy: String = "STRICT_ATTESTATION",
                          val attestationStatus: String = "CHAIN_PRESENT_UNVERIFIED",
                          val deviceBindingSha256: String? = null, val deviceBuildFingerprint: String? = null)

/** Exact signed fields and exact JSON envelope reused by both transport adapters. */
data class SignedCommand(
    val command: CommandSecurity.Command,
    val sig: String,
    val envelopeJson: String,
    val sigAlg: String = CommandSecurity.SIGNATURE_ALGORITHM,
) {
    val canonicalJson: String get() = CommandSecurity.canonicalCommand(command)
}

data class DeviceSnapshot(
    val deviceId: String,
    val bootId: String?,
    val sequence: String?,
    val reportedAt: String?,
    val receivedAtMonotonicMs: Long,
    val capabilities: Set<String>,
    val values: Map<String, String>,
    val channel: Channel,
    val rawPayload: String? = null,
    val validity: String? = null,
    val maxAgeMs: Long? = null,
    val clockDomain: String? = null,
    val sampleMonotonicUs: String? = null,
    val targets: List<TargetCapability> = emptyList(),
    val targetStates: List<TargetState> = emptyList(),
    val receivedMonotonicUs: String? = null,
    val estopLatched: Boolean = false,
    val estopStateKnown: Boolean = false,
    val estopReasons: List<String> = emptyList(),
    val estopClearSupported: Boolean = false,
    val estopClearBlockers: List<String> = emptyList(),
)

/** Immutable operator confirmation scope. A newer sample may retain these same latch facts. */
data class EstopClearConfirmation(val deviceId: String, val bootId: String,
    val reasons: List<String>, val dispatchEpoch: Long, val latchRevision: Long = 0)

enum class Freshness { FRESH, STALE, OFFLINE, UNKNOWN }
sealed interface LinkEvent {
    data class Ack(val commandId: String, val accepted: Boolean, val errorCode: String? = null,
                   val message: String? = null, val reportedAt: String? = null,
                   val receivedAtMonotonicMs: Long? = null, val rawPayload: String? = null) : LinkEvent
    data class Result(val commandId: String, val success: Boolean, val executionState: String? = null,
                      val completionBasis: String? = null, val message: String? = null,
                      val data: Map<String, String> = emptyMap(), val rawPayload: String? = null,
                      val errorCode: String? = null, val reportedAt: String? = null,
                      val receivedAtMonotonicMs: Long? = null) : LinkEvent
    data class ServerState(val commandId: String, val status: String, val result: Result? = null,
                           val errorCode: String? = null, val reportedAt: String? = null,
                           val receivedAtMonotonicMs: Long? = null) : LinkEvent
    data class Failure(val code: String, val message: String, val commandId: String? = null) : LinkEvent
    data class Status(val snapshot: DeviceSnapshot) : LinkEvent
    data object ServerUnavailable : LinkEvent
    data object SessionExpired : LinkEvent
}

/** send never changes timestamps, IDs, sequence, signature or signed parameters. */
interface CommandTransport {
    val channel: Channel
    val connected: StateFlow<Boolean>
    val events: Flow<LinkEvent>
    suspend fun connect(deviceId: String, settings: SiteSettings)
    suspend fun disconnect()
    suspend fun send(command: SignedCommand)
}
interface ServerGateway : CommandTransport {
    suspend fun login(username: String, password: CharArray): Session
    /** Default keeps older adapters source compatible and denies implicit restoration. */
    suspend fun restoreSession(): Session? = null
    suspend fun logout()
    suspend fun listDevices(): List<DeviceSummary>
    /** Server copy is untrusted. This never provisions device authorization. */
    suspend fun publishPublicKey(identity: PublicIdentity)
    /** Generic read extension for camera/config/module contracts without Repository edits. */
    suspend fun query(deviceId: String, resource: String): String
}

enum class CommandPhase { PENDING, SENT, ACKED, CONFIRMED, FAILED, UNKNOWN }
data class CommandStep(val phase: CommandPhase, val atMonotonicMs: Long,
                       val message: String? = null, val ack: LinkEvent.Ack? = null,
                       val result: LinkEvent.Result? = null)
data class CommandRecord(val commandId: String, val deviceId: String, val channel: Channel,
                         val timeline: List<CommandStep>) {
    val latest: CommandStep get() = timeline.last()
}
data class AppUiState(
    val session: Session? = null,
    val devices: List<DeviceSummary> = emptyList(),
    val selectedDeviceId: String? = null,
    val channel: Channel = Channel.OFFLINE,
    val snapshot: DeviceSnapshot? = null,
    val freshness: Freshness = Freshness.UNKNOWN,
    val capabilities: Set<String> = emptySet(),
    val commands: List<CommandRecord> = emptyList(),
    val settings: SiteSettings = SiteSettings(),
    val publicIdentity: PublicIdentity? = null,
    val notice: String? = null,
    val estopLatchRevision: Long = 0,
    /** 台架本地授权已生效：没有服务器会话时由它补上操作员这一关。 */
    val benchAuthorized: Boolean = false,
)
interface ConsoleRepository {
    val state: StateFlow<AppUiState>
    suspend fun initialize()
    suspend fun login(username: String, password: CharArray)
    suspend fun logout()
    suspend fun refreshDevices()
    suspend fun selectDevice(deviceId: String)
    suspend fun saveSettings(settings: SiteSettings)
    suspend fun sendCommand(type: String, params: Map<String, String> = emptyMap(), priority: Int = 3,
                            timeoutMs: Long = 15000): String
    suspend fun emergencyStop(): String
    suspend fun emergencyStop(startedAtNanos: Long?): String = emergencyStop()
    suspend fun prepareEstopClear(): EstopClearConfirmation = error("设备未支持解除急停锁存")
    suspend fun clearEstop(confirmation: EstopClearConfirmation): String = error("设备未支持解除急停锁存")
    suspend fun query(resource: String): String
    suspend fun prepareSigningKey(challenge: ByteArray): PublicIdentity
    /** Signing only; never sends to a transport. Restricted to a debug/admin UI by composition. */
    suspend fun signForExport(type: String, params: Map<String, String>, priority: Int, timeoutMs: Long,
                              useUntrustedKey: Boolean = false): SignedCommand
}

interface TicketStore {
    suspend fun readBearer(): String?
    suspend fun writeBearer(value: String?)
    suspend fun readSession(): StoredSession? = null
    /** Production stores must atomically persist the complete encrypted bundle. */
    suspend fun writeSession(value: StoredSession) { writeBearer(value.bearer) }
    /** Refresh only the exact candidate that was validated; never recreate a removed/replaced one.
     * Adapters without atomic compare-and-replace support deny restoration by default. */
    suspend fun replaceSession(expected: StoredSession, value: StoredSession): Boolean = false
}

data class ControlRange(val parameter: String, val minValue: Double, val maxValue: Double, val unit: String,
                        val minText: String? = null, val maxText: String? = null)
data class TargetCapability(val targetId: String, val kind: String, val commands: Set<String>,
                            val ranges: List<ControlRange>, val feedback: String,
                            val available: Boolean, val reason: String,
                            val channels: List<Int> = emptyList(),
                            val positionUnits: Set<String> = emptySet(),
                            val deprecatedBrushChannel: Int? = null)
data class TargetState(val targetId: String, val bootId: String?, val sequence: String?,
                       val sampleMonotonicUs: String?, val receivedMonotonicUs: String?,
                       val validity: String?, val maxAgeMs: Long?, val errorCode: String?,
                       val manufacturerError: String?, val target: Map<String, String>,
                       val measured: Map<String, String>, val validFields: Set<String>,
                       val quality: Int?, val clockDomain: String?,
                       val timestampSource: String = "TS_UNKNOWN",
                       val captureUncertaintyUs: Long = 0,
                       val pressureReference: String = "PRESSURE_UNKNOWN")
