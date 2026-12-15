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
import java.security.MessageDigest
import java.util.concurrent.atomic.AtomicBoolean

class EthernetDemandProbeTest {
    @Test
    fun ethernetDemandProbe(): Unit {
        val args = InstrumentationRegistry.getArguments()
        assumeTrue("Explicit diagnostic opt-in required", args.getString("km3_ethernet_demand_probe") == "1")
        val instrumentation = InstrumentationRegistry.getInstrumentation()
        val context = instrumentation.targetContext
        val lock = Any()
        val closed = AtomicBoolean(false)
        val events = mutableListOf<JSONObject>()
        var dropped = 0
        var requestCount = 0
        var started = 0L
        var elapsed = 0L
        var networkAvailable = false
        var leaseObserved = false
        var unregistered = false
        var threadStopped = false
        var failure: Throwable? = null
        var appIdHash: String? = null
        var manager: ConnectivityManager? = null
        var thread: HandlerThread? = null
        var registered = false
        val expectedInterface = args.getString("expectedInterface") ?: ""
        fun event(type: String, network: Network? = null, details: JSONObject = JSONObject()) {
            synchronized(lock) {
                if (closed.get()) return
                if (events.size >= 50) { dropped++; return }
                details.put("type", type)
                    .put("elapsed_ms", if (started == 0L) 0 else SystemClock.elapsedRealtime() - started)
                if (network != null) details.put("network_handle", network.networkHandle)
                events.add(details)
            }
        }
        val callback = object : ConnectivityManager.NetworkCallback() {
            override fun onAvailable(network: Network) {
                synchronized(lock) { if (!closed.get()) networkAvailable = true }
                event("available", network)
            }
            override fun onLost(network: Network) = event("lost", network)
            override fun onUnavailable() = event("unavailable")
            override fun onBlockedStatusChanged(network: Network, blocked: Boolean) =
                event("blocked_status", network, JSONObject().put("blocked", blocked))
            override fun onCapabilitiesChanged(network: Network, capabilities: NetworkCapabilities) =
                event("capabilities", network, JSONObject()
                    .put("ethernet", capabilities.hasTransport(NetworkCapabilities.TRANSPORT_ETHERNET))
                    .put("internet", capabilities.hasCapability(NetworkCapabilities.NET_CAPABILITY_INTERNET))
                    .put("validated", capabilities.hasCapability(NetworkCapabilities.NET_CAPABILITY_VALIDATED)))
            override fun onLinkPropertiesChanged(network: Network, properties: LinkProperties) {
                val addresses = JSONArray()
                var ipv4 = false
                properties.linkAddresses.forEach {
                    addresses.put(it.toString())
                    if (it.address is Inet4Address && !it.address.isLoopbackAddress && !it.address.isLinkLocalAddress) ipv4 = true
                }
                synchronized(lock) {
                    if (!closed.get() && properties.interfaceName == expectedInterface && ipv4) leaseObserved = true
                }
                val routes = JSONArray()
                properties.routes.forEach { routes.put(it.toString()) }
                val dns = JSONArray()
                properties.dnsServers.forEach { dns.put(it.hostAddress) }
                event("link_properties", network, JSONObject().put("interface", properties.interfaceName)
                    .put("addresses", addresses).put("routes", routes).put("dns", dns))
            }
        }
        try {
            val expectedUid = requireNotNull(args.getString("expectedUID")).toInt()
            val expectedHash = requireNotNull(args.getString("expectedSSAIDhash"))
            val expectedBuild = requireNotNull(args.getString("expectedfullBuild"))
            val hold = requireNotNull(args.getString("boundedholdMs")).toLong()
            require(expectedInterface.isNotBlank() && hold in 1..25000)
            check(context.packageName == "com.km3.console")
            check(expectedUid > 0 && context.applicationInfo.uid == expectedUid && Process.myUid() == expectedUid)
            check(Build.FINGERPRINT == expectedBuild)
            val id = requireNotNull(Settings.Secure.getString(context.contentResolver, Settings.Secure.ANDROID_ID))
            val hash = MessageDigest.getInstance("SHA-256").digest(id.toByteArray(Charsets.UTF_8))
                .joinToString("") { "%02x".format(it.toInt() and 0xff) }
            appIdHash = hash
            check(hash == expectedHash)
            manager = requireNotNull(context.getSystemService(ConnectivityManager::class.java))
            thread = HandlerThread("km3-ethernet-demand-probe").also { it.start() }
            val request = NetworkRequest.Builder().addTransportType(NetworkCapabilities.TRANSPORT_ETHERNET)
                .removeCapability(NetworkCapabilities.NET_CAPABILITY_INTERNET).build()
            started = SystemClock.elapsedRealtime()
            requestCount = 1
            manager.requestNetwork(request, callback, Handler(thread.looper), hold.toInt())
            registered = true
            val deadline = started + hold
            while (true) {
                val remaining = deadline - SystemClock.elapsedRealtime()
                if (remaining <= 0) break
                Thread.sleep(remaining)
            }
        } catch (t: Throwable) {
            failure = t
        } finally {
            if (started != 0L) elapsed = SystemClock.elapsedRealtime() - started
            if (registered) {
                try { manager!!.unregisterNetworkCallback(callback); unregistered = true }
                catch (t: Throwable) { if (failure == null) failure = t else failure!!.addSuppressed(t) }
            }
            closed.set(true)
            if (thread != null) {
                try {
                    thread.quitSafely()
                    thread.join(2000)
                    threadStopped = !thread.isAlive
                    check(threadStopped) { "Callback thread did not stop" }
                } catch (t: Throwable) { if (failure == null) failure = t else failure!!.addSuppressed(t) }
            }
            val report = synchronized(lock) {
                JSONObject().put("schema", "km3-ethernet-demand-probe-v1")
                    .put("package", context.packageName).put("process_uid", Process.myUid())
                    .put("target_uid", context.applicationInfo.uid).put("app_id_sha256", appIdHash ?: JSONObject.NULL)
                    .put("build_fingerprint", Build.FINGERPRINT).put("api", Build.VERSION.SDK_INT)
                    .put("diagnostic_complete", failure == null && registered && unregistered && threadStopped)
                    .put("lease_observed", leaseObserved).put("network_available", networkAvailable)
                    .put("fulfills_m5_ethernet_acceptance", false).put("request_count", requestCount)
                    .put("requested_transport", "ETHERNET").put("internet_capability_required", false)
                    .put("hold_elapsed_ms", elapsed).put("expected_interface", expectedInterface)
                    .put("callback_events", JSONArray(events)).put("events_dropped", dropped)
                    .put("raw_ssaid_exported", false).put("own_callback_unregistered", unregistered)
                    .put("handler_thread_stopped", threadStopped).put("network_configuration_written", false)
                    .put("control_commands_sent", 0).put("keys_accessed", false).put("root_cause_dhcp", false)
                    .put("error_type", failure?.javaClass?.simpleName ?: JSONObject.NULL)
            }
            instrumentation.sendStatus(0, Bundle().apply {
                putString("km3_ethernet_demand_evidence", report.toString())
            })
        }
        failure?.let { throw it }
    }
}
