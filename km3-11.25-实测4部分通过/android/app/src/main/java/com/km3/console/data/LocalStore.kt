package com.km3.console.data

import androidx.datastore.core.DataStore
import androidx.datastore.preferences.core.Preferences
import androidx.datastore.preferences.core.edit
import androidx.datastore.preferences.core.intPreferencesKey
import androidx.datastore.preferences.core.stringPreferencesKey
import com.km3.console.security.CommandSequenceStore
import kotlinx.coroutines.flow.first
import java.math.BigInteger
import java.io.ByteArrayInputStream
import java.io.ByteArrayOutputStream
import java.io.DataInputStream
import java.io.DataOutputStream

interface SecretCipher {
    suspend fun encrypt(plaintext: ByteArray): ByteArray
    suspend fun decrypt(ciphertext: ByteArray): ByteArray
}
interface LocalStore : TicketStore, CommandSequenceStore {
    suspend fun settings(): SiteSettings
    suspend fun saveSettings(value: SiteSettings)
    suspend fun selectedDevice(): String?
    suspend fun selectDevice(id: String?)
    suspend fun signedOut(): Boolean = false
    suspend fun setSignedOut(value: Boolean) {}
    suspend fun debugEnabled(): Boolean
    suspend fun setDebugEnabled(value: Boolean)
}

/** DataStore serializes edit transactions and completes only after atomic durable write.
 * No corruption handler/default-on-error: unreadable counters must never restart at one.
 */
class DataStoreLocalStore(private val store: DataStore<Preferences>, private val cipher: SecretCipher) : LocalStore {
    private val server = stringPreferencesKey("server_url")
    private val host = stringPreferencesKey("direct_host")
    private val port = intPreferencesKey("direct_port")
    private val timeout = stringPreferencesKey("command_timeout_ms")
    private val stale = stringPreferencesKey("stale_after_ms")
    private val heartbeatInterval = stringPreferencesKey("heartbeat_interval_ms")
    private val heartbeatTimeout = stringPreferencesKey("heartbeat_timeout_ms")
    private val connectTimeout = stringPreferencesKey("connect_timeout_ms")
    private val selected = stringPreferencesKey("selected_device")
    private val bearer = stringPreferencesKey("encrypted_bearer_v1")
    private val session = stringPreferencesKey("encrypted_session_v1")
    private val signedOut = stringPreferencesKey("explicit_local_signed_out")
    private val debug = stringPreferencesKey("debug_enabled")
    override suspend fun settings(): SiteSettings = store.data.first().let { SiteSettings(it[server] ?: "", it[host] ?: "", it[port],
        it[timeout]?.toLong() ?: 15000, it[stale]?.toLong() ?: 3000,
        it[heartbeatInterval]?.toLong() ?: 5000, it[heartbeatTimeout]?.toLong() ?: 30000,
        it[connectTimeout]?.toLong() ?: 5000) }
    override suspend fun saveSettings(value: SiteSettings) {
        require(value.heartbeatIntervalMs in 1..60000 && value.heartbeatTimeoutMs > value.heartbeatIntervalMs &&
            value.heartbeatTimeoutMs <= 600000 && value.connectTimeoutMs in 1..120000)
        require(value.commandTimeoutMs in 1..4294967295L && value.staleAfterMs in 1..600000)
        require(value.directPort == null || value.directPort in 1..65535)
        require(value.serverUrl.isBlank() || java.net.URI(value.serverUrl).let {
            it.scheme == "https" && !it.host.isNullOrEmpty() && it.userInfo == null && it.fragment == null
        }) { "服务器地址必须使用 HTTPS" }
        store.edit { p ->
            p[server] = value.serverUrl; p[host] = value.directHost
            p[timeout] = value.commandTimeoutMs.toString(); p[stale] = value.staleAfterMs.toString()
            p[heartbeatInterval] = value.heartbeatIntervalMs.toString()
            p[heartbeatTimeout] = value.heartbeatTimeoutMs.toString(); p[connectTimeout] = value.connectTimeoutMs.toString()
            if (value.directPort == null) p.remove(port) else p[port] = value.directPort
        }
    }
    override suspend fun selectedDevice() = store.data.first()[selected]
    override suspend fun selectDevice(id: String?) { store.edit { if (id == null) it.remove(selected) else it[selected] = id } }
    override suspend fun signedOut() = store.data.first()[signedOut] == "true"
    override suspend fun setSignedOut(value: Boolean) { store.edit { it[signedOut] = value.toString() } }
    override suspend fun debugEnabled() = store.data.first()[debug] == "true"
    override suspend fun setDebugEnabled(value: Boolean) { store.edit { it[debug] = value.toString() } }
    private suspend fun decrypt(value: String) = cipher.decrypt(java.util.Base64.getDecoder().decode(value))
    private suspend fun encrypt(value: ByteArray) = java.util.Base64.getEncoder().encodeToString(cipher.encrypt(value))
    private suspend fun decodeSession(value: String): StoredSession = DataInputStream(ByteArrayInputStream(decrypt(value))).use {
        require(it.readInt() == 1) { "不支持的会话存储版本" }
        val result = StoredSession(it.readUTF(), Session(it.readUTF(), it.readUTF()), it.readLong(), it.readUTF())
        require(it.available() == 0 && result.bearer.isNotBlank() && result.identity.username.isNotBlank() &&
            result.identity.role.isNotBlank() && result.expiresAtEpochMs > 0 && result.serverBaseUrl.isNotBlank())
        result
    }
    override suspend fun readSession(): StoredSession? = store.data.first()[session]?.let { decodeSession(it) }
    override suspend fun readBearer(): String? = store.data.first().let { prefs ->
        prefs[session]?.let { decodeSession(it).bearer }
            ?: prefs[bearer]?.let { decrypt(it).toString(Charsets.UTF_8) }
    }
    private suspend fun encodeSession(value: StoredSession): String {
        val bytes = ByteArrayOutputStream().apply { DataOutputStream(this).use {
            it.writeInt(1); it.writeUTF(value.bearer); it.writeUTF(value.identity.username)
            it.writeUTF(value.identity.role); it.writeLong(value.expiresAtEpochMs); it.writeUTF(value.serverBaseUrl)
        } }.toByteArray()
        return encrypt(bytes)
    }
    override suspend fun writeSession(value: StoredSession) {
        val encrypted = encodeSession(value)
        store.edit { it[session] = encrypted; it.remove(bearer) }
    }
    override suspend fun replaceSession(expected: StoredSession, value: StoredSession): Boolean {
        val original = store.data.first()[session] ?: return false
        if (decodeSession(original) != expected) return false
        // Keystore work stays outside the serialized edit. A logout/new login may finish while it
        // suspends; the atomic ciphertext comparison then refuses to resurrect/overwrite its result.
        val encrypted = encodeSession(value)
        var replaced = false
        store.edit {
            if (it[session] == original) {
                it[session] = encrypted; it.remove(bearer); replaced = true
            }
        }
        return replaced
    }
    override suspend fun writeBearer(value: String?) {
        val encrypted = value?.let { encrypt(it.toByteArray(Charsets.UTF_8)) }
        store.edit {
            it.remove(session)
            if (encrypted == null) it.remove(bearer) else it[bearer] = encrypted
        }
    }
    private fun counterKey(keyId: String): Preferences.Key<String> {
        require(keyId.matches(Regex("[0-9a-f]{64}")))
        return stringPreferencesKey("command_sequence_$keyId")
    }
    override suspend fun registerNewKey(keyId: String) {
        val key = counterKey(keyId)
        store.edit { require(it[key] == null) { "密钥序号已存在" }; it[key] = "0" }
    }
    override suspend fun allocateSequence(keyId: String): String {
        val key = counterKey(keyId)
        var result: String? = null
        store.edit { prefs ->
            val current = prefs[key] ?: error("密钥序号缺失，拒绝发送；请轮换密钥")
            require(current.matches(Regex("0|[1-9][0-9]{0,19}"))) { "密钥序号损坏" }
            val number = BigInteger(current)
            require(number < UINT64_MAX) { "密钥序号已耗尽，请轮换密钥" }
            result = number.add(BigInteger.ONE).toString()
            prefs[key] = result!!
        }
        return checkNotNull(result)
    }
    companion object { private val UINT64_MAX = BigInteger("18446744073709551615") }
}
