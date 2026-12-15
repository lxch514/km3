package com.km3.console.acceptance

import android.net.ConnectivityManager
import android.net.LinkProperties
import android.net.Network
import android.net.NetworkCapabilities
import android.net.NetworkRequest
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.HandlerThread
import android.os.Process
import android.os.SystemClock
import android.provider.Settings
import androidx.test.platform.app.InstrumentationRegistry
import org.json.JSONArray
import org.json.JSONObject
import org.junit.Assume.assumeTrue
import org.junit.Test
import java.net.Inet4Address
import java.net.InetAddress
import java.net.InetSocketAddress
import java.net.Socket
import java.security.MessageDigest
import java.util.concurrent.atomic.AtomicBoolean

class StaticEthernetLinkProbeTest {
    private fun ipv4(text: String): Inet4Address {
        val parts = text.split('.')
        require(parts.size == 4 && parts.all { it.matches(Regex("0|[1-9][0-9]{0,2}")) && it.toInt() <= 255 })
        return InetAddress.getByAddress(parts.map { it.toInt().toByte() }.toByteArray()) as Inet4Address
    }

    @Test
    fun staticEthernetLinkProbe(): Unit {
        val args = InstrumentationRegistry.getArguments()
        assumeTrue("Explicit diagnostic opt-in required", args.getString("km3_static_link_probe") == "1")
        val instrumentation = InstrumentationRegistry.getInstrumentation()
        val context = instrumentation.targetContext
        val lock = Any()
        val closed = AtomicBoolean(false)
        val events = mutableListOf<JSONObject>()
        var dropped = 0
        var selected: Network? = null
        var ethernet = false
        var verified = false
        var available = false
        var lost = false
        var mismatch = false
        var unavailable = false
        var requestCount = 0
        var attempts = 0
        var connected = false
        var bound = false
        var unregistered = false
        var stopped = false
        var socketClosed = true
        var registered = false
        var started = SystemClock.elapsedRealtime()
        var expectedInterface = ""
        var expectedAddress = ""
        var prefix = 0
        var boardHost = ""
        var boardPort = 0
        var hash: String? = null
        var outcome: String? = null
        var fatal: String? = null
        var manager: ConnectivityManager? = null
        var thread: HandlerThread? = null
        var socket: Socket? = null
        fun record(type: String, details: JSONObject = JSONObject()) {
            synchronized(lock) {
                if (closed.get()) return
                if (events.size >= 30) { dropped++; return }
                events.add(details.put("type", type).put("elapsed_ms", SystemClock.elapsedRealtime() - started))
            }
        }
        fun accept(network: Network): Boolean {
            if (selected == null) selected = network
            if (selected != network) { mismatch = true; return false }
            return true
        }
        val callback = object : ConnectivityManager.NetworkCallback() {
            override fun onAvailable(network: Network) {
                synchronized(lock) { if (!closed.get() && accept(network)) available = true }
                record("available")
            }
            override fun onCapabilitiesChanged(network: Network, capabilities: NetworkCapabilities) {
                synchronized(lock) {
                    if (!closed.get() && accept(network)) ethernet = capabilities.hasTransport(NetworkCapabilities.TRANSPORT_ETHERNET)
                }
                record("capabilities", JSONObject().put("ethernet", capabilities.hasTransport(NetworkCapabilities.TRANSPORT_ETHERNET)))
            }
            override fun onLinkPropertiesChanged(network: Network, properties: LinkProperties) {
                val addresses = JSONArray()
                properties.linkAddresses.forEach { addresses.put(JSONObject().put("address", it.address.hostAddress).put("prefix", it.prefixLength)) }
                val routes = JSONArray()
                properties.routes.forEach { routes.put(JSONObject().put("destination", it.destination.toString())
                    .put("gateway", it.gateway?.hostAddress ?: JSONObject.NULL).put("default", it.isDefaultRoute)) }
                val dns = JSONArray()
                properties.dnsServers.forEach { dns.put(it.hostAddress) }
                synchronized(lock) {
                    if (!closed.get() && accept(network)) {
                        if (properties.interfaceName != expectedInterface) mismatch = true
                        val v4 = properties.linkAddresses.filter { it.address is Inet4Address }
                        verified = properties.interfaceName == expectedInterface && v4.size == 1 &&
                            v4[0].address.hostAddress == expectedAddress && v4[0].prefixLength == prefix &&
                            properties.dnsServers.isEmpty() && properties.routes.none { it.hasGateway() || it.isDefaultRoute }
                    }
                }
                record("link_properties", JSONObject().put("interface", properties.interfaceName ?: JSONObject.NULL)
                    .put("addresses", addresses).put("routes", routes).put("dns", dns))
            }
            override fun onLost(network: Network) {
                synchronized(lock) { if (!closed.get() && accept(network)) lost = true }
                record("lost")
            }
            override fun onUnavailable() {
                synchronized(lock) { if (!closed.get()) unavailable = true }
                record("unavailable")
            }
        }
        try {
            val expectedUid = requireNotNull(args.getString("expected_uid")).toInt()
            val expectedHash = requireNotNull(args.getString("expected_app_id_sha256"))
            val expectedBuild = requireNotNull(args.getString("expected_build"))
            expectedInterface = requireNotNull(args.getString("expected_interface"))
            expectedAddress = requireNotNull(args.getString("expected_static_address"))
            prefix = requireNotNull(args.getString("expected_prefix24")).toInt()
            boardHost = requireNotNull(args.getString("board_host"))
            boardPort = requireNotNull(args.getString("board_port")).toInt()
            val waitMs = requireNotNull(args.getString("wait_ms")).toInt()
            val client = ipv4(expectedAddress)
            val board = ipv4(boardHost)
            require(expectedInterface.matches(Regex("[A-Za-z0-9_.-]{1,15}")) && prefix == 24 && boardPort in 1..65535 && waitMs in 1..25000)
            require(client.address.take(3) == board.address.take(3) && client != board)
            require(expectedUid > 0 && expectedHash.matches(Regex("[0-9a-f]{64}")) && expectedBuild.isNotBlank())
            check(context.packageName == "com.km3.console" && context.applicationInfo.uid == expectedUid && Process.myUid() == expectedUid)
            check(Build.FINGERPRINT == expectedBuild)
            val id = requireNotNull(Settings.Secure.getString(context.contentResolver, Settings.Secure.ANDROID_ID))
            hash = MessageDigest.getInstance("SHA-256").digest(id.toByteArray(Charsets.UTF_8))
                .joinToString("") { "%02x".format(it.toInt() and 0xff) }
            check(hash == expectedHash)
            manager = requireNotNull(context.getSystemService(ConnectivityManager::class.java))
            thread = HandlerThread("km3-static-link-probe").also { it.start() }
            val request = NetworkRequest.Builder().addTransportType(NetworkCapabilities.TRANSPORT_ETHERNET)
                .removeCapability(NetworkCapabilities.NET_CAPABILITY_INTERNET).build()
            started = SystemClock.elapsedRealtime()
            requestCount = 1
            manager.requestNetwork(request, callback, Handler(thread.looper), waitMs)
            registered = true
            val deadline = started + waitMs
            while (true) {
                val state = synchronized(lock) { Triple(available && ethernet && verified, mismatch || lost || unavailable, selected) }
                if (state.second || state.first || SystemClock.elapsedRealtime() >= deadline) break
                Thread.sleep(minOf(50L, (deadline - SystemClock.elapsedRealtime()).coerceAtLeast(1)))
            }
            val target = synchronized(lock) {
                when {
                    mismatch -> { outcome = "network_or_interface_mismatch"; null }
                    lost -> { outcome = "network_lost"; null }
                    unavailable -> { outcome = "network_unavailable"; null }
                    available && ethernet && verified -> selected
                    else -> { outcome = "link_not_ready"; null }
                }
            }
            if (target != null) {
                socket = target.socketFactory.createSocket()
                socketClosed = false
                bound = true
                if (synchronized(lock) { lost || mismatch }) outcome = "network_changed"
                else {
                    attempts = 1
                    try {
                        socket.connect(InetSocketAddress(board, boardPort), 3000)
                        connected = true
                    } catch (e: java.io.IOException) { outcome = "tcp_${e.javaClass.simpleName}" }
                }
            }
        } catch (t: Throwable) {
            fatal = "${t.javaClass.simpleName}"
        } finally {
            try { socket?.close(); socketClosed = socket?.isClosed ?: true }
            catch (t: Throwable) { socketClosed = false; fatal = "socket_cleanup_${t.javaClass.simpleName}" }
            if (registered) {
                try { manager!!.unregisterNetworkCallback(callback); unregistered = true }
                catch (t: Throwable) { fatal = "callback_cleanup_${t.javaClass.simpleName}" }
            }
            closed.set(true)
            if (thread != null) {
                try { thread.quitSafely(); thread.join(2000); stopped = !thread.isAlive }
                catch (t: Throwable) { fatal = "thread_cleanup_${t.javaClass.simpleName}" }
                if (!stopped) fatal = "thread_cleanup_timeout"
            }
            synchronized(lock) {
                if (lost) outcome = "network_lost"
                if (mismatch) outcome = "network_or_interface_mismatch"
                if (connected && (!ethernet || !verified) && outcome == null) outcome = "link_changed"
                if (outcome == null && !connected && fatal == null) outcome = "tcp_not_connected"
                val complete = fatal == null && registered && unregistered && stopped && socketClosed
                val report = JSONObject().put("schema", "km3-static-ethernet-link-v1")
                    .put("package", context.packageName).put("process_uid", Process.myUid()).put("target_uid", context.applicationInfo.uid)
                    .put("app_id_sha256", hash ?: JSONObject.NULL).put("build_fingerprint", Build.FINGERPRINT).put("api", Build.VERSION.SDK_INT)
                    .put("expected_interface", expectedInterface).put("client_ip", expectedAddress).put("client_prefix", prefix)
                    .put("board_ip", boardHost).put("board_port", boardPort).put("request_count", requestCount)
                    .put("callback_events", JSONArray(events)).put("events_dropped", dropped).put("network_available", available)
                    .put("expected_link_properties_verified", verified).put("tcp_connect_attempts", attempts).put("tcp_connected", connected)
                    .put("tcp_network_bound", bound).put("application_bytes_sent", 0).put("application_bytes_read", 0)
                    .put("keys_accessed", false).put("configuration_written", false).put("control_commands_sent", 0)
                    .put("own_callback_unregistered", unregistered).put("handler_thread_stopped", stopped).put("socket_closed", socketClosed)
                    .put("elapsed_ms", SystemClock.elapsedRealtime() - started).put("diagnostic_complete", complete)
                    .put("outcome_success", complete && connected && outcome == null)
                    .put("outcome_error_type", outcome ?: JSONObject.NULL).put("fatal_error_type", fatal ?: JSONObject.NULL)
                    .put("fulfills_m5_acceptance", false)
                instrumentation.sendStatus(0, Bundle().apply { putString("km3_static_link_public", report.toString()) })
            }
        }
        if (fatal != null) throw AssertionError("Static link probe failed: $fatal")
    }
}
