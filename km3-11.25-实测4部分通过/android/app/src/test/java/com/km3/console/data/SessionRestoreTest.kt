package com.km3.console.data

import androidx.datastore.preferences.core.PreferenceDataStoreFactory
import androidx.datastore.preferences.core.edit
import androidx.datastore.preferences.core.stringPreferencesKey
import com.km3.console.link.Channel
import com.km3.console.link.ServerLink
import com.km3.console.link.WireJson
import kotlinx.coroutines.*
import okhttp3.*
import okhttp3.MediaType.Companion.toMediaType
import okhttp3.ResponseBody.Companion.toResponseBody
import org.junit.Assert.*
import org.junit.Test
import java.io.File
import java.io.IOException
import java.nio.file.Files
import java.util.concurrent.CopyOnWriteArrayList

/** Real ServerLink + real file-backed DataStore, isolated HTTP interceptor, no Android/network/credentials. */
class SessionRestoreTest {
    private class Fixture {
        val clock = FakeClock()
        val requests = CopyOnWriteArrayList<String>()
        var role = "operator"
        var username = "fixture-user"
        var failurePath: String? = null
        var failureCode: Int? = null
        var ttl: Any? = 3600
        var devices = listOf(DeviceSummary("device-test", "fixture", true))
        val client = OkHttpClient.Builder().addInterceptor { chain ->
            val request = chain.request()
            val path = request.url.encodedPath
            requests += path
            if (path == failurePath && failureCode == null) throw IOException("isolated offline fixture")
            val code = if (path == failurePath) failureCode!! else 200
            val data: Any = when (path) {
                "/api/v1/auth/login" -> mapOf("token" to "fixture-secret-ticket", "token_type" to "Bearer", "expires_in" to ttl)
                "/api/v1/users/me" -> mapOf("username" to username, "role" to role)
                "/api/v1/devices" -> mapOf("devices" to devices.map {
                    mapOf("device_id" to it.id, "name" to it.name, "status" to if (it.online) "online" else "offline")
                })
                else -> emptyMap<String, String>()
            }
            Response.Builder().request(request).protocol(Protocol.HTTP_1_1).code(code).message("isolated fixture")
                .body(WireJson.encode(mapOf("success" to (code == 200), "data" to data,
                    "error" to if (code != 200) mapOf("code" to "EUNAUTHORIZED") else null))
                    .toResponseBody("application/json".toMediaType())).build()
        }.build()
    }
    private class Process(val dir: File, val fixture: Fixture) {
        private val storeScope = CoroutineScope(SupervisorJob() + Dispatchers.IO)
        private val repoScope = CoroutineScope(SupervisorJob() + Dispatchers.Default)
        val preferences = PreferenceDataStoreFactory.create(scope = storeScope) {
            File(dir, "state.preferences_pb")
        }
        val store = DataStoreLocalStore(preferences, object : SecretCipher {
            override suspend fun encrypt(plaintext: ByteArray) = plaintext.map { (it.toInt() xor 0x5a).toByte() }.toByteArray()
            override suspend fun decrypt(ciphertext: ByteArray) = encrypt(ciphertext)
        })
        val direct = FakeTransport(Channel.DIRECT, false)
        val server = ServerLink(store, fixture.client, fixture.clock)
        val signer = FixtureSigner()
        var signerReady = false
        suspend fun readySigner() {
            if (!signerReady) { store.registerNewKey(signer.identity().keyId); signerReady = true }
        }
        val repo = DefaultConsoleRepository(direct, server, store, signer, fixture.clock, repoScope)
        suspend fun close() {
            server.disconnect()
            repoScope.coroutineContext[Job]!!.cancelAndJoin()
            storeScope.coroutineContext[Job]!!.cancelAndJoin()
        }
    }
    private val settings = SiteSettings("https://isolated.invalid", "direct.invalid", 4567, 19000, 3500)
    private suspend fun loggedIn(p: Process) {
        p.store.saveSettings(settings)
        p.repo.initialize()
        val password = "fixture-password".toCharArray()
        p.repo.login("fixture-user", password)
        assertTrue(password.all { it == '\u0000' })
        // Persist selection as a user would, but avoid opening fixture WSS until the restart.
        p.store.selectDevice("device-test")
        assertNotNull(p.store.readSession())
    }
    private fun restartCase(block: suspend (Process, Fixture, suspend () -> Process) -> Unit) = runBlocking {
        val dir = Files.createTempDirectory("km3-session-restore-").toFile()
        val f = Fixture()
        var p = Process(dir, f)
        try { block(p, f) { p.close(); p = Process(dir, f); p } }
        finally { p.close(); dir.deleteRecursively() }
    }
    private suspend fun assertUnauthenticated(p: Process) {
        assertNull(p.repo.state.value.session)
        assertTrue(p.repo.state.value.devices.isEmpty())
        assertTrue(p.repo.state.value.capabilities.isEmpty())
        val offlineDirect = p.store.selectedDevice() != null && !p.store.signedOut()
        assertEquals(if (offlineDirect) 1 else 0, p.direct.connectCalls)
        assertFalse(p.server.connected.value)
        try { p.repo.sendCommand("thruster.set_output"); fail("Unauthenticated ordinary controls must be denied") }
        catch (_: IllegalArgumentException) { }
        if (offlineDirect) {
            p.readySigner(); p.repo.emergencyStop()
            assertEquals("estop", p.direct.sent.last().command.commandType)
            assertTrue(p.direct.connected.value)
        } else assertFalse(p.direct.connected.value)
    }

    @Test fun freshRepositoryAndFreshDataStoreRestoreLiveIdentityDevicesSettingsAndSelection() = restartCase { p, f, restart ->
        loggedIn(p)
        val saved = p.store.readSession()!!
        assertEquals(f.clock.wall + 3600000, saved.expiresAtEpochMs)
        assertEquals("https://isolated.invalid/api/v1/", saved.serverBaseUrl)
        val bytes = File(p.dir, "state.preferences_pb").readBytes().toString(Charsets.ISO_8859_1)
        for (secret in listOf("fixture-secret-ticket", "fixture-user", "fixture-password")) assertFalse(bytes.contains(secret))
        val next = restart()
        f.requests.clear()
        next.repo.initialize()
        assertEquals(Session("fixture-user", "operator"), next.repo.state.value.session)
        assertEquals(f.devices, next.repo.state.value.devices)
        assertEquals(settings, next.repo.state.value.settings)
        assertEquals("device-test", next.repo.state.value.selectedDeviceId)
        assertEquals(1, next.direct.connectCalls)
        assertEquals(listOf("/api/v1/users/me", "/api/v1/devices"), f.requests.filter { !it.endsWith("/ws") })
        next.repo.initialize()
        assertEquals(1, next.direct.connectCalls)
        assertNull(next.repo.state.value.snapshot)
    }
    @Test fun serverDemotionReplacesCachedAdminAndViewerCannotControlOrExport() = restartCase { p, f, restart ->
        f.role = "admin"; loggedIn(p); f.role = "viewer"
        val next = restart(); next.repo.initialize()
        assertEquals(Session("fixture-user", "viewer"), next.repo.state.value.session)
        assertEquals("viewer", next.store.readSession()!!.identity.role)
        try { next.repo.sendCommand("thruster.set_output"); fail() } catch (_: IllegalArgumentException) { }
        next.readySigner(); next.repo.emergencyStop()
        try { next.repo.signForExport("estop", emptyMap(), 1, 15000); fail() } catch (_: IllegalArgumentException) { }
        assertTrue(next.direct.sent.all { it.command.commandType == "estop" })
    }
    @Test fun expiredBundleClearsBeforeAnyAuthenticatedRequest() = restartCase { p, f, restart ->
        loggedIn(p); f.clock.wall += 3600000
        val next = restart(); f.requests.clear(); next.repo.initialize()
        assertUnauthenticated(next)
        assertNull(next.store.readSession()); assertNull(next.store.readBearer())
        assertTrue(f.requests.isEmpty())
    }
    @Test fun revoked401DuringIdentityBootstrapClearsAllRestartMaterial() = restartCase { p, f, restart ->
        loggedIn(p); f.failurePath = "/api/v1/users/me"; f.failureCode = 401
        val next = restart(); next.repo.initialize(); assertUnauthenticated(next)
        assertNull(next.store.readSession()); assertNull(next.store.readBearer())
    }
    @Test fun revoked401DuringDeviceBootstrapNeverPublishesSession() = restartCase { p, f, restart ->
        loggedIn(p); f.failurePath = "/api/v1/devices"; f.failureCode = 401
        val next = restart(); next.repo.initialize(); assertUnauthenticated(next)
        assertNull(next.store.readSession()); assertNull(next.store.readBearer())
    }
    @Test fun transientIdentityNetworkFailurePreservesBundleWithoutAuthenticatedUiOrControl() = restartCase { p, f, restart ->
        loggedIn(p); val saved = p.store.readSession()
        f.failurePath = "/api/v1/users/me"
        var next = restart(); next.repo.initialize(); assertUnauthenticated(next)
        assertEquals(saved, next.store.readSession())
        assertNotNull(next.repo.state.value.notice)
        f.failurePath = null
        next = restart(); next.repo.initialize()
        assertEquals(Session("fixture-user", "operator"), next.repo.state.value.session)
    }
    @Test fun transientDeviceListFailureDoesNotPublishPartiallyBootstrappedIdentity() = restartCase { p, f, restart ->
        loggedIn(p); f.failurePath = "/api/v1/devices"
        val next = restart(); next.repo.initialize(); assertUnauthenticated(next)
        assertNotNull(next.store.readSession())
    }
    @Test fun logoutErasesBearerAndMetadataDurablyEvenWhenServerUnavailable() = restartCase { p, f, restart ->
        loggedIn(p); f.failurePath = "/api/v1/auth/logout"
        try { p.repo.logout(); fail() } catch (_: IOException) { }
        assertNull(p.store.readSession()); assertNull(p.store.readBearer())
        val next = restart(); f.requests.clear(); next.repo.initialize(); assertUnauthenticated(next)
        assertNull(next.store.readSession()); assertTrue(f.requests.isEmpty())
        assertEquals(settings, next.store.settings())
    }
    @Test fun legacyTokenWithoutMetadataMigratesByRequiringFreshLogin() = restartCase { p, f, restart ->
        p.store.saveSettings(settings); p.store.writeBearer("legacy-fixture-token")
        val next = restart(); next.repo.initialize(); assertUnauthenticated(next)
        assertNull(next.store.readBearer()); assertNull(next.store.readSession())
        assertTrue(f.requests.isEmpty())
    }
    @Test fun removedDeviceSelectionIsClearedUsingCurrentAuthorizedList() = restartCase { p, f, restart ->
        loggedIn(p); f.devices = listOf(DeviceSummary("other-authorized-device", "other", false))
        val next = restart(); next.repo.initialize()
        assertEquals(Session("fixture-user", "operator"), next.repo.state.value.session)
        assertEquals(f.devices, next.repo.state.value.devices)
        assertEquals("device-test", next.repo.state.value.selectedDeviceId); assertEquals("device-test", next.store.selectedDevice())
        assertEquals(1, next.direct.connectCalls)
        assertTrue(next.direct.connected.value)
        next.readySigner(); next.repo.emergencyStop()
        assertEquals("estop", next.direct.sent.last().command.commandType)
        try { next.repo.sendCommand("thruster.set_output"); fail() } catch (_: IllegalArgumentException) { }
    }
    @Test fun alteredServerOriginClearsBundleWithoutSendingOldTicket() = restartCase { p, f, restart ->
        loggedIn(p); p.store.saveSettings(settings.copy(serverUrl = "https://other-isolated.invalid"))
        val next = restart(); f.requests.clear(); next.repo.initialize(); assertUnauthenticated(next)
        assertTrue(f.requests.isEmpty()); assertNull(next.store.readSession()); assertNull(next.store.readBearer())
    }
    @Test fun unknownServerRoleOrChangedIdentityCannotRestoreCachedPrivileges() = restartCase { p, f, restart ->
        loggedIn(p); f.role = "unexpected-role"
        var next = restart(); next.repo.initialize(); assertUnauthenticated(next)
        assertNull(next.store.readSession())
        f.role = "operator"; loggedIn(next); f.username = "different-fixture-user"
        next = restart(); next.repo.initialize(); assertUnauthenticated(next)
        assertNull(next.store.readSession()); assertNull(next.store.readBearer())
    }
    @Test fun malformedMissingOrOverflowExpiryRejectsLoginAndClearsAllRestartMaterial() = restartCase { p, f, _ ->
        p.store.saveSettings(settings); p.repo.initialize()
        for (ttl in listOf(null, 0, -1, "3600", Long.MAX_VALUE)) {
            f.ttl = ttl
            try { p.repo.login("fixture-user", "fixture-password".toCharArray()); fail("Invalid expiry must fail") }
            catch (_: IllegalArgumentException) { }
            catch (_: IllegalStateException) { }
            catch (_: ArithmeticException) { }
            assertNull(p.store.readSession()); assertNull(p.store.readBearer()); assertNull(p.repo.state.value.session)
        }
    }
    @Test fun corruptEncryptedSessionRequiresLoginWithoutResettingSettingsOrCounters() = restartCase { p, f, restart ->
        loggedIn(p)
        val key = "a".repeat(64); p.store.registerNewKey(key); assertEquals("1", p.store.allocateSequence(key))
        p.preferences.edit { it[stringPreferencesKey("encrypted_session_v1")] = "invalid-base64" }
        val next = restart(); f.requests.clear(); next.repo.initialize(); assertUnauthenticated(next)
        assertNull(next.store.readSession()); assertNull(next.store.readBearer())
        assertEquals(settings, next.store.settings()); assertEquals("2", next.store.allocateSequence(key))
        assertTrue(f.requests.isEmpty())
    }
    @Test fun savingUnauthenticatedSettingsNeverConnectsDirectAndChangingOriginRevokesOldLogin() = restartCase { p, f, _ ->
        p.repo.initialize(); p.repo.saveSettings(settings)
        assertEquals(0, p.direct.connectCalls)
        loggedIn(p); f.requests.clear()
        p.repo.saveSettings(settings.copy(serverUrl = "https://other-isolated.invalid"))
        assertNull(p.repo.state.value.session); assertNull(p.store.readSession()); assertNull(p.store.readBearer())
        assertTrue(f.requests.isEmpty())
    }
    @Test fun server503DuringBootstrapPreservesBundleAndCanRecoverOnNextRestart() = restartCase { p, f, restart ->
        loggedIn(p); f.failurePath = "/api/v1/users/me"; f.failureCode = 503
        var next = restart(); next.repo.initialize(); assertUnauthenticated(next)
        assertNotNull(next.store.readSession())
        f.failurePath = null; next = restart(); next.repo.initialize()
        assertEquals(Session("fixture-user", "operator"), next.repo.state.value.session)
        next.repo.logout()
        next = restart(); next.repo.initialize(); assertUnauthenticated(next)
        assertNull(next.store.readSession()); assertNull(next.store.readBearer())
    }
}
