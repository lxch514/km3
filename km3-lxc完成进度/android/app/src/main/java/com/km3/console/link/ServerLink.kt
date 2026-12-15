package com.km3.console.link

import com.km3.console.data.*
import com.km3.console.security.AndroidConsoleClock
import com.km3.console.security.ConsoleClock
import kotlinx.coroutines.*
import kotlinx.coroutines.channels.Channel as Queue
import kotlinx.coroutines.flow.*
import okhttp3.*
import okhttp3.HttpUrl.Companion.toHttpUrl
import okhttp3.MediaType.Companion.toMediaType
import okhttp3.RequestBody.Companion.toRequestBody
import java.io.IOException
import java.util.concurrent.TimeUnit
import kotlin.coroutines.resume
import kotlin.coroutines.resumeWithException

/** Native Bearer REST/WSS; the platform's certificate and hostname checks remain intact. */
class ServerLink(
    private val tickets: TicketStore,
    private val client: OkHttpClient = OkHttpClient.Builder().connectTimeout(5, TimeUnit.SECONDS)
        .readTimeout(15, TimeUnit.SECONDS).writeTimeout(5, TimeUnit.SECONDS)
        .callTimeout(20, TimeUnit.SECONDS).retryOnConnectionFailure(false).build(),
    private val clock: ConsoleClock = AndroidConsoleClock(),
) : ServerGateway {
    override val channel = Channel.RELAY
    private val mutableConnected = MutableStateFlow(false)
    override val connected: StateFlow<Boolean> = mutableConnected.asStateFlow()
    private val mutableEvents = MutableSharedFlow<LinkEvent>(extraBufferCapacity = 64)
    override val events: Flow<LinkEvent> = mutableEvents.asSharedFlow()
    private val scope = CoroutineScope(SupervisorJob() + Dispatchers.IO)
    @Volatile private var base: HttpUrl? = null
    @Volatile private var selected = ""
    @Volatile private var normal: Peer? = null
    @Volatile private var urgent: Peer? = null
    private var session: Job? = null
    private class AuthenticationExpired : IOException("登录已失效")
    class ServerFailure(val code: String) : IOException("服务器请求失败：$code")

    override suspend fun connect(deviceId: String, settings: SiteSettings) {
        disconnect()
        base = null
        if (settings.serverUrl.isBlank()) { base = null; return }
        base = validatedBase(settings.serverUrl)
        selected = deviceId
        if (deviceId.isBlank() || tickets.readBearer().isNullOrBlank()) return
        require(settings.heartbeatIntervalMs > 0 && settings.heartbeatTimeoutMs > settings.heartbeatIntervalMs)
        session = scope.launch {
            var backoff = 500L
            while (isActive) {
                try {
                    val bearer = tickets.readBearer() ?: break
                    coroutineScope {
                        val main = Peer(url("frontend", "ws"), bearer)
                        val priority = Peer(url("frontend", "ws"), bearer)
                        normal = main
                        urgent = priority
                        withTimeout(settings.connectTimeoutMs) { main.open.await(); priority.open.await() }
                        check(main.send(LinkProtocol.envelope("subscribe", mapOf("topic" to "device/$deviceId/status"))))
                        mutableConnected.value = true
                        backoff = 500
                        launch { main.receive(deviceId) }
                        launch { priority.receive(deviceId) }
                        launch {
                            var sequence = 0L
                            while (isActive) {
                                delay(settings.heartbeatIntervalMs)
                                val heartbeat = LinkProtocol.envelope("heartbeat", mapOf("sequence" to (sequence++ and 0xffffffffL)))
                                check(main.send(heartbeat) && priority.send(heartbeat)) { "服务器心跳发送失败" }
                            }
                        }
                        launch {
                            while (isActive) {
                                delay(settings.heartbeatIntervalMs.coerceAtMost(1000))
                                check(clock.monotonicMs() - main.lastHeartbeat <= settings.heartbeatTimeoutMs &&
                                    clock.monotonicMs() - priority.lastHeartbeat <= settings.heartbeatTimeoutMs) { "服务器心跳超时" }
                            }
                        }
                        awaitCancellation()
                    }
                } catch (_: TimeoutCancellationException) { mutableEvents.emit(LinkEvent.ServerUnavailable) }
                catch (cancelled: CancellationException) { throw cancelled }
                catch (_: AuthenticationExpired) { expire(); break }
                catch (_: Exception) { mutableEvents.emit(LinkEvent.ServerUnavailable) }
                finally { closePeers() }
                delay(backoff)
                backoff = (backoff * 2).coerceAtMost(10000)
            }
        }
    }
    private fun closePeers() {
        mutableConnected.value = false
        normal?.close(); urgent?.close()
        normal = null; urgent = null
    }
    override suspend fun disconnect() {
        closePeers()
        session?.cancelAndJoin()
        session = null
        selected = ""
    }
    override suspend fun send(command: SignedCommand) {
        check(mutableConnected.value && command.command.deviceId == selected) { "中转不可用或设备不符" }
        LinkProtocol.validateEnvelope(command)
        // Separate authenticated priority socket prevents queued normal WS frames delaying P1.
        val peer = if (command.command.priority == 1) urgent else normal
        check(peer?.send(command.envelopeJson) == true) { "中转发送失败" }
    }
    override suspend fun login(username: String, password: CharArray): Session {
        val issuedAt = clock.wallTimeMs()
        val data = request("POST", listOf("auth", "login"), WireJson.encode(mapOf("username" to username,
            "password" to String(password))), authenticated = false)
        val token = data["token"] as? String ?: error("登录响应缺少票据")
        require(token.isNotBlank() && data["token_type"] == "Bearer")
        tickets.writeBearer(token)
        try {
            val ttl = WireJson.integer(data["expires_in"]) ?: error("登录响应缺少有效期")
            require(ttl > 0)
            val expiresAt = Math.addExact(issuedAt, Math.multiplyExact(ttl, 1000))
            require(expiresAt > clock.wallTimeMs()) { "登录票据已过期" }
            val identity = currentIdentity()
            tickets.writeSession(StoredSession(token, identity, expiresAt, checkNotNull(base).toString()))
            return identity
        } catch (e: Exception) { tickets.writeBearer(null); throw e }
    }
    private suspend fun currentIdentity(): Session {
        val user = request("GET", listOf("users", "me"))
        val identity = Session(user["username"] as? String ?: error("缺少用户名"),
            user["role"] as? String ?: error("缺少角色"))
        require(identity.username.isNotBlank() && identity.role in setOf("viewer", "operator", "admin", "superadmin")) {
            "服务器返回了无效的用户身份"
        }
        return identity
    }
    override suspend fun restoreSession(): Session? {
        val saved = try { tickets.readSession() }
        catch (cancelled: CancellationException) { throw cancelled }
        catch (_: Exception) { tickets.writeBearer(null); return null }
        // A legacy token has neither a trusted expiry nor server binding: require fresh login.
        if (saved == null || saved.expiresAtEpochMs <= clock.wallTimeMs() || saved.serverBaseUrl != base?.toString()) {
            tickets.writeBearer(null)
            return null
        }
        val identity = try {
            currentIdentity().also {
                // Never restore a cached role: /users/me may report a demotion since the last process.
                require(it.username == saved.identity.username) { "会话用户已变化，请重新登录" }
                require(saved.expiresAtEpochMs > clock.wallTimeMs()) { "登录票据已过期" }
            }
        } catch (invalid: IllegalArgumentException) { tickets.writeBearer(null); throw invalid }
        catch (invalid: IllegalStateException) { tickets.writeBearer(null); throw invalid }
        // A logout or replacement login may have completed while /users/me was in flight.
        if (!tickets.replaceSession(saved, saved.copy(identity = identity))) return null
        return identity
    }
    override suspend fun logout() {
        try { if (tickets.readBearer() != null) request("POST", listOf("auth", "logout"), "{}") }
        finally { disconnect(); tickets.writeBearer(null) }
    }
    override suspend fun listDevices(): List<DeviceSummary> = WireJson.array(request("GET", listOf("devices"))["devices"]).map {
        val d = WireJson.objectValue(it)
        DeviceSummary(d["device_id"] as? String ?: error("设备缺少标识"), d["name"] as? String ?: "", d["status"] == "online")
    }
    override suspend fun publishPublicKey(identity: PublicIdentity) {
        request("POST", listOf("users", "me", "keys"), WireJson.encode(mapOf("public_key" to identity.spkiBase64,
            "key_id" to identity.keyId, "attestation" to identity.attestationChainBase64)))
    }
    override suspend fun query(deviceId: String, resource: String): String {
        require(deviceId.isNotBlank())
        val parts = resource.split('/')
        require(parts.isNotEmpty() && parts.all { it.matches(Regex("[a-zA-Z0-9_-]+")) })
        return WireJson.encode(request("GET", listOf("devices", deviceId) + parts))
    }
    private suspend fun expire() {
        closePeers()
        tickets.writeBearer(null)
        mutableEvents.emit(LinkEvent.SessionExpired)
    }
    private fun validatedBase(value: String): HttpUrl {
        val url = value.toHttpUrl()
        require(url.isHttps && url.username.isEmpty() && url.password.isEmpty() && url.query == null && url.fragment == null) {
            "服务器地址必须使用 HTTPS，且不能包含凭据、查询或片段"
        }
        require(url.encodedPath == "/" || url.encodedPath.trimEnd('/') == "/api/v1") { "服务器地址仅支持根路径或 /api/v1" }
        return url.newBuilder().encodedPath("/api/v1/").build()
    }
    private fun url(vararg parts: String) = url(parts.toList())
    private fun url(parts: List<String>): HttpUrl = (base ?: error("请先配置服务器地址")).newBuilder().apply {
        parts.forEach { addPathSegment(it) }
    }.build()
    private suspend fun request(method: String, path: List<String>, body: String? = null,
                                authenticated: Boolean = true): Map<String,Any?> {
        val builder = Request.Builder().url(url(path)).header("Accept", "application/json")
        if (authenticated) builder.header("Authorization", "Bearer " + (tickets.readBearer() ?: throw AuthenticationExpired()))
        builder.method(method, body?.toRequestBody("application/json; charset=utf-8".toMediaType()))
        val response = try { client.newCall(builder.build()).await() }
        catch (cancelled: CancellationException) { throw cancelled }
        catch (failure: IOException) { mutableEvents.emit(LinkEvent.ServerUnavailable); throw failure }
        response.use {
            if (response.code == 401 && authenticated) { expire(); throw AuthenticationExpired() }
            if (response.code >= 500) {
                // A stopped upstream may yield proxy HTML or an empty body, not our JSON envelope.
                // Fail as transport unavailability before parsing: parser exceptions must not reach
                // restoreSession's invalid-identity handling and erase a still-valid candidate ticket.
                mutableEvents.emit(LinkEvent.ServerUnavailable)
                throw ServerFailure("EHTTP_${response.code}")
            }
            val source = response.body?.source() ?: error("服务器响应为空")
            source.request((MAX_MESSAGE + 1).toLong())
            require(source.buffer.size <= MAX_MESSAGE) { "服务器响应过大" }
            val text = source.readUtf8()
            val envelope = WireJson.parse(text)
            if (!response.isSuccessful || envelope["success"] != true) {
                val error = envelope["error"]?.let { WireJson.objectValue(it) }
                throw ServerFailure(error?.get("code") as? String ?: "EHTTP_${response.code}")
            }
            return WireJson.objectValue(envelope["data"])
        }
    }
    @OptIn(ExperimentalCoroutinesApi::class)
    private suspend fun Call.await(): Response = suspendCancellableCoroutine { pending ->
        pending.invokeOnCancellation { cancel() }
        enqueue(object : Callback {
            override fun onFailure(call: Call, e: IOException) { if (pending.isActive) pending.resumeWithException(e) }
            override fun onResponse(call: Call, response: Response) {
                if (pending.isActive) pending.resume(response) { response.close() } else response.close()
            }
        })
    }
    private inner class Peer(url: HttpUrl, bearer: String) {
        val open = CompletableDeferred<Unit>()
        val inbound = Queue<String>(64)
        @Volatile var lastHeartbeat = clock.monotonicMs()
        private val socket = client.newWebSocket(Request.Builder().url(url).header("Authorization", "Bearer $bearer").build(),
            object : WebSocketListener() {
                override fun onOpen(webSocket: WebSocket, response: Response) { open.complete(Unit) }
                override fun onMessage(webSocket: WebSocket, text: String) {
                    if (text.toByteArray(Charsets.UTF_8).size > MAX_MESSAGE || !inbound.trySend(text).isSuccess) {
                        inbound.close(IOException("服务器入站队列已满")); webSocket.cancel()
                    }
                }
                override fun onMessage(webSocket: WebSocket, bytes: okio.ByteString) {
                    inbound.close(IOException("服务器发送了非 JSON 消息")); webSocket.cancel()
                }
                override fun onFailure(webSocket: WebSocket, t: Throwable, response: Response?) {
                    val error = if (response?.code == 401) AuthenticationExpired() else IOException("服务器连接失败")
                    open.completeExceptionally(error); inbound.close(error); response?.close()
                }
                override fun onClosing(webSocket: WebSocket, code: Int, reason: String) {
                    webSocket.close(code, null)
                    inbound.close(if (code == 4001) AuthenticationExpired() else IOException("服务器连接已关闭：$code"))
                }
                override fun onClosed(webSocket: WebSocket, code: Int, reason: String) {
                    inbound.close(if (code == 4001) AuthenticationExpired() else IOException("服务器连接已关闭：$code"))
                }
            })
        fun send(text: String): Boolean = text.length <= MAX_MESSAGE && socket.queueSize() + text.toByteArray().size <= MAX_OUTGOING && socket.send(text)
        fun close() { socket.cancel(); inbound.cancel(); open.cancel() }
        suspend fun receive(device: String) {
            for (text in inbound) {
                val parsed = WireJson.parse(text)
                val decoded = LinkProtocol.relay(text, device, clock.monotonicMs())
                if (parsed["type"] == "heartbeat") lastHeartbeat = clock.monotonicMs()
                decoded.forEach { mutableEvents.emit(it) }
            }
            error("服务器连接已关闭")
        }
    }
    companion object {
        private const val MAX_MESSAGE = 8 * 1024 * 1024
        private const val MAX_OUTGOING = 256 * 1024L
    }
}
