package com.km3.console.link

import android.content.Context
import android.net.ConnectivityManager
import android.net.Network
import android.net.NetworkCapabilities
import android.net.NetworkRequest
import com.km3.console.BuildConfig
import com.km3.console.diagnostics.EmergencyStopTrace
import com.km3.console.diagnostics.AppEmergencyStopTrace
import com.km3.console.diagnostics.AppStatusTrace
import com.km3.console.data.*
import com.km3.console.security.AndroidConsoleClock
import com.km3.console.security.ConsoleClock
import kotlinx.coroutines.*
import kotlinx.coroutines.channels.Channel as Queue
import kotlinx.coroutines.flow.*
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import java.io.InputStream
import java.io.OutputStream
import java.net.InetSocketAddress
import java.net.Socket
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicReference
import kotlin.coroutines.resume
import kotlin.coroutines.resumeWithException

internal interface DirectConnection : AutoCloseable {
    val input: InputStream
    val output: OutputStream
}
internal fun interface EthernetConnector {
    suspend fun open(host: String, port: Int, timeoutMs: Int): DirectConnection
}

/** 优先使用以太网网络；台架上没有以太网网络时按默认路由直连，不绑定、不切换进程路由。 */
internal class AndroidEthernetConnector(context: Context) : EthernetConnector {
    private val manager = context.getSystemService(ConnectivityManager::class.java)
    override suspend fun open(host: String, port: Int, timeoutMs: Int): DirectConnection {
        var socket: Socket? = null
        val selectedNetwork = AtomicReference<Network?>(null)
        val released = AtomicBoolean(false)
        lateinit var callback: ConnectivityManager.NetworkCallback
        fun release() {
            socket?.runCatching { close() }
            if (released.compareAndSet(false, true)) runCatching { manager.unregisterNetworkCallback(callback) }
        }
        // 图传链路是独立网卡，系统不会把它登记成以太网网络：此时按默认路由直连，
        // 目标地址仍由系统路由表选定。以太网只在探到网络时用，探测本身不超过 1.5 秒。
        suspend fun openDefaultRoute(): DirectConnection = withContext(Dispatchers.IO) {
            val active = Socket()
            socket = active
            active.tcpNoDelay = true
            active.connect(InetSocketAddress(host, port), timeoutMs)
            object : DirectConnection {
                override val input = active.getInputStream()
                override val output = active.getOutputStream()
                override fun close() = release()
            }
        }
        try {
            val network = suspendCancellableCoroutine<Network> { pending ->
                callback = object : ConnectivityManager.NetworkCallback() {
                    override fun onAvailable(network: Network) {
                        if (pending.isActive && selectedNetwork.compareAndSet(null, network)) pending.resume(network)
                    }
                    override fun onLost(network: Network) { if (selectedNetwork.get() == network) release() }
                    override fun onUnavailable() {
                        if (pending.isActive) pending.resumeWithException(IllegalStateException("以太网不可用"))
                        release()
                    }
                }
                pending.invokeOnCancellation { release() }
                val request = NetworkRequest.Builder().addTransportType(NetworkCapabilities.TRANSPORT_ETHERNET)
                    .removeCapability(NetworkCapabilities.NET_CAPABILITY_INTERNET).build()
                manager.requestNetwork(request, callback, minOf(timeoutMs, 1500))
            }
            return withContext(Dispatchers.IO) {
                check(!released.get()) { "以太网已断开" }
                val active = network.socketFactory.createSocket()
                socket = active
                if (released.get()) { active.close(); error("以太网已断开") }
                active.tcpNoDelay = true
                active.connect(InetSocketAddress(host, port), timeoutMs)
                currentCoroutineContext().ensureActive()
                object : DirectConnection {
                    override val input = active.getInputStream()
                    override val output = active.getOutputStream()
                    override fun close() = release()
                }
            }
        } catch (cancelled: CancellationException) {
            release(); throw cancelled
        } catch (_: Throwable) {
            release()
            return openDefaultRoute()
        }
    }
}

class DeviceLink internal constructor(private val connector: EthernetConnector,
                                     private val monotonicMs: () -> Long = { System.nanoTime() / 1_000_000 },
                                     private val emergencyTrace: EmergencyStopTrace = AppEmergencyStopTrace.process) : CommandTransport {
    constructor(context: Context, clock: ConsoleClock = AndroidConsoleClock()) :
        this(AndroidEthernetConnector(context.applicationContext), clock::monotonicMs)
    override val channel = Channel.DIRECT
    private val mutableConnected = MutableStateFlow(false)
    override val connected: StateFlow<Boolean> = mutableConnected.asStateFlow()
    private val mutableEvents = MutableSharedFlow<LinkEvent>(extraBufferCapacity = 64)
    override val events: Flow<LinkEvent> = mutableEvents.asSharedFlow()
    private val scope = CoroutineScope(SupervisorJob() + Dispatchers.IO)
    private var session: Job? = null
    @Volatile private var connection: DirectConnection? = null
    @Volatile private var selected = ""
    @Volatile private var lastHeartbeat = 0L
    @Volatile private var writeBudgetMs = 5000L
    private val writeLock = Mutex()
    private var frameSequence = 0
    private var ordinary = Queue<Km3Frame>(32)
    private data class Km3Frame(val type: Int, val payload: ByteArray, val destination: DirectConnection? = null, val emergencyId: String? = null)

    override suspend fun connect(deviceId: String, settings: SiteSettings) {
        disconnect()
        if (deviceId.isBlank() || settings.directHost.isBlank() || settings.directPort == null) return
        require(settings.directPort in 1..65535)
        require(settings.heartbeatIntervalMs > 0 && settings.heartbeatTimeoutMs > settings.heartbeatIntervalMs)
        require(settings.connectTimeoutMs in 1..Int.MAX_VALUE.toLong())
        selected = deviceId
        writeBudgetMs = settings.connectTimeoutMs
        ordinary = Queue(32)
        session = scope.launch {
            var backoff = 500L
            while (isActive) {
                var traceGeneration: Long? = null
                try {
                    val opened = connector.open(settings.directHost, settings.directPort, settings.connectTimeoutMs.toInt())
                    connection = opened
                    if (BuildConfig.DEBUG) traceGeneration = runCatching { AppStatusTrace.process.connectionOpened() }.getOrNull()
                    lastHeartbeat = monotonicMs()
                    coroutineScope {
                        // A valid protobuf heartbeat is written before publishing a usable channel.
                        write(LinkProtocol.heartbeat(0).let { Km3Frame(it.typeValue, it.toByteArray()) })
                        backoff = 500
                        val reader = launch {
                            while (isActive) {
                                val frame = FrameCodec.read(opened.input) ?: error("直连已关闭")
                                val traceReadMs = if (BuildConfig.DEBUG) runCatching { AppStatusTrace.process.now() }.getOrNull() else null
                                val events = LinkProtocol.decode(frame, deviceId, monotonicMs())
                                if (BuildConfig.DEBUG) runCatching {
                                    events.filterIsInstance<LinkEvent.Status>().forEach { event ->
                                        val s = event.snapshot
                                        AppStatusTrace.process.decoded(s.bootId, s.sequence, s.receivedAtMonotonicMs, traceReadMs, traceGeneration)
                                    }
                                }
                                if (frame.type == FrameType.HEARTBEAT) lastHeartbeat = monotonicMs()
                                if (events.any { it is LinkEvent.Status }) mutableConnected.value = true
                                events.forEach { mutableEvents.emit(it) }
                            }
                        }
                        launch {
                            var sequence = 1
                            while (isActive) {
                                delay(settings.heartbeatIntervalMs)
                                val hb = LinkProtocol.heartbeat(sequence++)
                                write(Km3Frame(hb.typeValue, hb.toByteArray()))
                            }
                        }
                        launch {
                            while (isActive) {
                                delay(settings.heartbeatIntervalMs.coerceAtMost(1000))
                                if (monotonicMs() - lastHeartbeat > settings.heartbeatTimeoutMs) {
                                    opened.close() // Unblocks read/write before coroutine cancellation.
                                    error("直连心跳超时")
                                }
                            }
                        }
                        launch { for (frame in ordinary) if (frame.destination === opened) write(frame) }
                        reader.join()
                    }
                } catch (cancelled: CancellationException) { throw cancelled }
                catch (_: Exception) { /* Bounded reconnect; commands are never retried. */ }
                finally {
                    if (BuildConfig.DEBUG) runCatching { AppStatusTrace.process.connectionClosed(traceGeneration) }
                    mutableConnected.value = false
                    connection?.runCatching { close() }
                    connection = null
                    while (ordinary.tryReceive().isSuccess) { /* discard unsent from old authority */ }
                }
                delay(backoff)
                backoff = (backoff * 2).coerceAtMost(10000)
            }
        }
    }
    override suspend fun disconnect() {
        mutableConnected.value = false
        connection?.runCatching { close() }
        connection = null
        ordinary.close()
        session?.cancelAndJoin()
        session = null
        selected = ""
    }
    override suspend fun send(command: SignedCommand) {
        check(mutableConnected.value && command.command.deviceId == selected) { "直连不可用或设备不符" }
        val message = LinkProtocol.commandMessage(command)
        val frame = Km3Frame(message.typeValue, message.toByteArray(), connection,
            command.command.commandId.takeIf { command.command.priority == 1 && command.command.commandType == "estop" })
        if (command.command.priority == 1) write(frame)
        else check(ordinary.trySend(frame).isSuccess) { "直连发送队列已满" }
    }
    private suspend fun write(frame: Km3Frame) = withContext(Dispatchers.IO) {
        writeLock.withLock {
            val opened = connection ?: error("直连已关闭")
            check(frame.destination == null || frame.destination === opened) { "直连会话已切换" }
            // Assign header and outer Message.seq_num together under the existing send mutex.
            // This framing sequence never changes the signed inner Command.command_seq.
            val sequence = frameSequence++ and 0xffff
            val bytes = LinkProtocol.encodeDirectFrame(frame.type, sequence, frame.payload)
            val completed = AtomicBoolean(false)
            // A blocking TCP write has no Java SO_WRITE_TIMEOUT. Closing this exact socket
            // from another dispatcher terminates a stalled write; never continue a partial frame.
            val watchdog = scope.launch(Dispatchers.Default) {
                delay(writeBudgetMs)
                if (completed.compareAndSet(false, true)) {
                    if (connection === opened) mutableConnected.value = false
                    opened.runCatching { close() }
                }
            }
            try {
                opened.output.write(bytes)
                opened.output.flush()
                check(completed.compareAndSet(false, true)) { "直连发送超时" }
                if (BuildConfig.DEBUG) frame.emergencyId?.let { runCatching { emergencyTrace.writeCompleted(it, true) } }
            } catch (failure: Exception) {
                if (connection === opened) mutableConnected.value = false
                opened.runCatching { close() } // A partial frame must never share the next write.
                if (BuildConfig.DEBUG) frame.emergencyId?.let { runCatching { emergencyTrace.writeCompleted(it, false) } }
                throw failure
            } finally { completed.set(true); watchdog.cancel() }
        }
    }
}
