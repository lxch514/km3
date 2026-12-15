package com.km3.console.security

import com.km3.console.data.PublicIdentity
import com.km3.console.data.SignedCommand
import java.math.BigInteger
import java.security.SecureRandom
import java.time.Instant
import java.util.UUID

interface CommandSigner {
    suspend fun identity(): PublicIdentity
    suspend fun prepare(challenge: ByteArray): PublicIdentity
    suspend fun sign(canonical: ByteArray): ByteArray
}
interface CommandSequenceStore {
    /** Called only after a newly created key has been verified, never to repair a missing counter. */
    suspend fun registerNewKey(keyId: String)
    /** Commit to durable storage before returning. Corrupt/missing/exhausted counters fail closed. */
    suspend fun allocateSequence(keyId: String): String
}
interface ConsoleClock {
    fun monotonicMs(): Long
    fun wallTimeMs(): Long
}

/** RFC9562 UUIDv7: all 48 timestamp bits, monotonic 74-bit tail, including clock rollback. */
class MonotonicUuidV7(private val random: SecureRandom = SecureRandom()) {
    private var lastTimestamp = -1L
    private var tail = BigInteger.ZERO
    @Synchronized fun next(nowMs: Long): String {
        require(nowMs in 0..0xffffffffffffL)
        var timestamp = maxOf(nowMs, lastTimestamp)
        if (timestamp == lastTimestamp) {
            tail = tail.add(BigInteger.ONE)
            if (tail.bitLength() > 74) { timestamp++; tail = BigInteger.ZERO }
        } else tail = BigInteger(74, random)
        require(timestamp <= 0xffffffffffffL)
        lastTimestamp = timestamp
        val upperTail = tail.shiftRight(62).toLong()
        val lowerTail = tail.and(BigInteger.ONE.shiftLeft(62).subtract(BigInteger.ONE)).toLong()
        return UUID((timestamp shl 16) or 0x7000L or upperTail, Long.MIN_VALUE or lowerTail).toString()
    }
}

class CommandFactory(private val signer: CommandSigner, private val sequences: CommandSequenceStore,
                     private val clock: ConsoleClock, private val uuids: MonotonicUuidV7 = MonotonicUuidV7()) {
    suspend fun create(deviceId: String, type: String, params: Map<String, String>, priority: Int,
                       timeoutMs: Long): SignedCommand {
        val identity = signer.identity()
        val seq = sequences.allocateSequence(identity.keyId)
        val timestamp = Instant.ofEpochMilli(clock.wallTimeMs()).toString()
        val command = CommandSecurity.Command(deviceId, uuids.next(clock.wallTimeMs()), type,
            params.toMap(), priority, timeoutMs, timestamp, seq, identity.keyId)
        val canonical = CommandSecurity.canonicalCommand(command)
        val signature = signer.sign(canonical.toByteArray(Charsets.UTF_8))
        val encoded = java.util.Base64.getEncoder().encodeToString(signature)
        val spki = CommandSecurity.decodeBase64(identity.spkiBase64)
        check(CommandSecurity.keyId(spki) == command.keyId && CommandSecurity.verifyP256(spki,
            canonical.toByteArray(Charsets.UTF_8), signature)) { "签名自检失败" }
        val payload = canonical.dropLast(1) + ",\"sig\":\"$encoded\",\"sig_alg\":\"${CommandSecurity.SIGNATURE_ALGORITHM}\"}"
        val wireType = if (type == "estop") "estop" else "command"
        val envelope = "{\"type\":\"$wireType\",\"id\":\"${UUID.randomUUID()}\",\"ts\":\"$timestamp\",\"payload\":$payload}"
        return SignedCommand(command, encoded, envelope)
    }
}
