package com.km3.console.ui

import android.graphics.Bitmap
import androidx.compose.material3.Text
import androidx.compose.runtime.*
import androidx.compose.ui.test.*
import androidx.compose.ui.test.junit4.createComposeRule
import androidx.test.platform.app.InstrumentationRegistry
import com.km3.console.data.*
import com.km3.console.link.Channel
import com.km3.console.modules.ConsoleModule
import com.km3.console.ui.theme.Km3Theme
import java.io.File
import org.junit.Assert.assertFalse
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test

/** Rendering fixture only: no Hilt, network, Keystore fallback or physical commands. */
class ConsoleNavigationTest {
    @get:Rule val compose = createComposeRule()
    private val target = TargetCapability("fixture-target", "thruster", setOf("thruster.set_output"),
        listOf(ControlRange("output_percent", 0.0, 40.0, "%")), "write_ack", true, "software")
    private fun ready() = AppUiState(session = Session("test-admin", "admin"),
        devices = listOf(DeviceSummary("fixture-device", "验收设备", true)), selectedDeviceId = "fixture-device",
        channel = Channel.DIRECT, freshness = Freshness.FRESH, capabilities = target.commands,
        publicIdentity = PublicIdentity("test-public-fingerprint", "", emptyList(), selfVerified = true),
        snapshot = DeviceSnapshot("fixture-device", "fixture-boot", "4", null, android.os.SystemClock.elapsedRealtime(),
            target.commands, mapOf("mode" to "mock"), Channel.DIRECT, validity = "VALIDITY_VALID",
            clockDomain = "device_monotonic", targets = listOf(target)))
    private open class NoActions : ConsoleActions {
        override fun login(username: String, password: CharArray, settings: SiteSettings) { password.fill('\u0000') }
        override fun logout() {}
        override fun refresh() {}
        override fun select(device: String) {}
        override fun save(settings: SiteSettings) {}
        override fun prepareKey() {}
        override fun send(type: String, params: Map<String, String>) {}
        override fun estop() {}
        override fun unlockDebug() {}
        override fun signOnly(type: String, params: Map<String, String>, untrusted: Boolean) {}
        override fun exportIdentity() {}
    }
    private fun screenshot(name: String) {
        compose.waitForIdle()
        val instrumentation = InstrumentationRegistry.getInstrumentation()
        val bitmap = instrumentation.uiAutomation.takeScreenshot()
        val dir = File(instrumentation.targetContext.getExternalFilesDir(null), "m4-ui").apply { mkdirs() }
        File(dir, "$name.png").outputStream().use { bitmap.compress(Bitmap.CompressFormat.PNG, 100, it) }
        bitmap.recycle()
    }
    @Test fun clearLatchHasCapturedConfirmationCancelAndAOnlyVisibility() {
        val initial = ready().let { it.copy(session = null, snapshot = it.snapshot!!.copy(estopLatched = true,
            estopStateKnown = true, estopReasons = listOf("shutdown"), estopClearSupported = true)) }
        var state by mutableStateOf(initial)
        var feedback by mutableStateOf(UiFeedback())
        var sends = 0
        val actions = object : NoActions() {
            override fun requestEstopClear() { feedback = feedback.copy(estopClearConfirmation =
                EstopClearConfirmation("fixture-device", "fixture-boot", listOf("shutdown"), 1)) }
            override fun cancelEstopClear() { feedback = feedback.copy(estopClearConfirmation = null) }
            override fun confirmEstopClear() { sends++; cancelEstopClear() }
        }
        compose.setContent { Km3Theme { ConsoleApp(state, feedback, emptySet(), actions) } }
        compose.onNodeWithTag("estop-latched").assertExists()
        compose.onNodeWithTag("estop-clear").performScrollTo().performClick()
        compose.onNodeWithText("确认解除急停锁存").assertExists()
        compose.onNodeWithText("设备 id：fixture-device").assertExists()
        compose.onAllNodesWithText("锁存原因：shutdown").assertCountEquals(2)
        compose.runOnIdle { state = state.copy(selectedDeviceId = "other-device", snapshot = state.snapshot!!.copy(estopReasons = listOf("changed"))) }
        compose.onNodeWithText("设备 id：fixture-device").assertExists()
        compose.onNodeWithText("锁存原因：shutdown").assertExists()
        compose.onNodeWithTag("estop-clear-cancel").performClick()
        compose.runOnIdle { assertEquals(0, sends); state = initial.copy(channel = Channel.RELAY) }
        compose.onNodeWithTag("estop-clear").assertDoesNotExist()
        compose.runOnIdle { state = initial.copy(snapshot = initial.snapshot!!.copy(estopStateKnown = false)) }
        compose.onNodeWithTag("estop-clear").assertDoesNotExist()
        compose.onNodeWithText("急停锁存：未知").assertExists()
        compose.runOnIdle { state = initial }
        compose.onNodeWithTag("estop-clear").performScrollTo().performClick()
        compose.onNodeWithTag("estop-clear-confirm").performClick()
        compose.runOnIdle { assertEquals(1, sends) }
    }
    @Test fun runtimeScreensAndOrderedTimelineRemainVisibleAfterSingleFrame() {
        val ack = CommandStep(CommandPhase.ACKED, 1, ack = LinkEvent.Ack("fixture-command", true))
        val result = CommandStep(CommandPhase.CONFIRMED, 1,
            result = LinkEvent.Result("fixture-command", true, "confirmed", "write_ack"))
        var state by mutableStateOf(ready().copy(commands = listOf(CommandRecord("fixture-command", "fixture-device", Channel.DIRECT, listOf(ack, result)),
            CommandRecord("other-device-command", "other-device", Channel.RELAY, listOf(ack)))))
        var stops = 0
        compose.setContent { Km3Theme { ConsoleApp(state, UiFeedback(debugEnabled = true), emptySet(), object : NoActions() { override fun estop() { stops++ } }) } }
        compose.onNodeWithText("设备状态").assertExists()
        screenshot("status")
        compose.onNodeWithTag("nav-devices").performClick()
        screenshot("devices")
        compose.onNodeWithTag("select-fixture-device").performClick()
        compose.onNodeWithText("设备状态").assertExists()
        compose.onNodeWithTag("nav-control").performClick()
        screenshot("control")
        compose.onNodeWithTag("command-other-device-command").assertDoesNotExist()
        compose.onNodeWithTag("step-fixture-command-0").assertExists()
        compose.onNodeWithTag("step-fixture-command-1").assertExists()
        compose.runOnIdle { state = state.copy(freshness = Freshness.STALE, channel = Channel.RELAY,
            commands = listOf(CommandRecord("fixture-command", "fixture-device", Channel.DIRECT,
                listOf(ack, CommandStep(CommandPhase.UNKNOWN, 2, UNKNOWN_RESULT))))) }
        compose.onNodeWithTag("send-fixture-target-thruster.set_output").assertIsNotEnabled()
        compose.onAllNodesWithText(UNKNOWN_RESULT, substring = true)[0].assertExists()
        screenshot("unknown")
        compose.onNodeWithTag("estop").assertIsEnabled().performClick()
        compose.runOnIdle { assertEquals(1, stops) }
        compose.onNodeWithTag("nav-settings").performClick()
        screenshot("settings")
        compose.onNodeWithText("公开指纹 key_id").performScrollTo()
        screenshot("settings-identity")
        compose.onNodeWithTag("open-debug").performScrollTo().performClick()
        compose.onNodeWithText("诊断工具").assertExists()
        screenshot("debug")
        compose.runOnIdle { state = state.copy(session = null) }
        // Session loss keeps the remembered device's status/ESTOP and exposes explicit login.
        compose.onNodeWithText(DefaultConsoleRepository.OFFLINE_NOTICE).assertExists()
        compose.onNodeWithTag("estop").assertIsEnabled()
        compose.onNodeWithTag("nav-control").assertDoesNotExist()
        compose.runOnIdle { assertFalse(ordinaryControlAllowed(state)) }
        compose.onNodeWithTag("nav-status").performClick()
        compose.onNodeWithText("设备状态").assertExists()
        compose.onNodeWithTag("nav-login").performClick()
        compose.onNodeWithTag("login").assertExists()
        screenshot("login")
    }
    @Test fun firstSelectionAndFirstCapabilitiesKeepAuthenticatedStatusAndDeviceNavigation() {
        var state by mutableStateOf(ready().copy(selectedDeviceId = null, capabilities = emptySet(),
            snapshot = null, freshness = Freshness.UNKNOWN))
        var moduleRenders = 0
        val module = object : ConsoleModule {
            override val id = "first-status"
            override val title = "首帧能力页"
            override val route = "module/first-status"
            override val requiredCapabilities = target.commands
            @Composable override fun Content() { SideEffect { moduleRenders++ }; Text("首帧模块已进入") }
        }
        val actions = object : NoActions() {
            override fun select(device: String) { state = state.copy(selectedDeviceId = device) }
        }
        compose.setContent { Km3Theme { ConsoleApp(state, UiFeedback(), setOf(module), actions) } }
        compose.onNodeWithText("选择设备").assertExists()
        compose.onNodeWithTag("nav-module/first-status").assertDoesNotExist()
        compose.onNodeWithTag("select-fixture-device").performClick()
        compose.onNodeWithText("设备状态").assertExists()
        compose.runOnIdle { state = ready() }
        // This adds a module after navigation to status, the graph-reset regression trigger.
        compose.onNodeWithText("设备状态").assertExists()
        compose.onNodeWithTag("password").assertDoesNotExist()
        compose.onNodeWithTag("nav-module/first-status").assertExists()
        compose.runOnIdle { assertEquals(0, moduleRenders) }
        compose.onNodeWithTag("nav-devices").performClick()
        compose.onNodeWithText("选择设备").assertExists()
        compose.onNodeWithTag("select-fixture-device").performClick()
        compose.onNodeWithText("设备状态").assertExists()
        compose.onNodeWithTag("nav-module/first-status").performClick()
        compose.onNodeWithText("首帧模块已进入").assertExists()
        compose.runOnIdle { assertTrue(moduleRenders > 0) }
    }
    @Test fun capabilityModuleNavigatesAndDisappearsWhenDeviceCapabilitiesExpire() {
        var state by mutableStateOf(ready())
        var moduleRenders = 0
        val module = object : ConsoleModule {
            override val id = "leaf-test"
            override val title = "测试能力页"
            override val route = "module/test"
            override val requiredCapabilities = target.commands
            @Composable override fun Content() {
                // Fails even if an unauthorized render occurs before the redirect effect.
                check(state.session != null && state.selectedDeviceId != null &&
                    state.capabilities.containsAll(requiredCapabilities))
                SideEffect { moduleRenders++ }
                Text("模块已进入")
            }
        }
        compose.setContent { Km3Theme { ConsoleApp(state, UiFeedback(), setOf(module), NoActions()) } }
        compose.onNodeWithTag("nav-module/test").performClick()
        compose.onNodeWithText("模块已进入").assertExists()
        var allowedRenders = 0
        compose.runOnIdle { allowedRenders = moduleRenders; assertTrue(allowedRenders > 0) }
        compose.runOnIdle { state = state.copy(capabilities = emptySet(), snapshot = null, freshness = Freshness.UNKNOWN) }
        compose.onNodeWithText("模块已进入").assertDoesNotExist()
        compose.onNodeWithTag("nav-module/test").assertDoesNotExist()
        compose.onNodeWithText("设备状态").assertExists()
        compose.onNodeWithTag("password").assertDoesNotExist()
        compose.runOnIdle { assertEquals(allowedRenders, moduleRenders) }
        // Restoring capability must neither reopen the module nor reset navigation to login.
        compose.runOnIdle { state = ready() }
        compose.onNodeWithText("设备状态").assertExists()
        compose.onNodeWithTag("nav-module/test").performClick()
        compose.onNodeWithText("模块已进入").assertExists()
        compose.runOnIdle { state = state.copy(session = null) }
        // Ordinary module content disappears immediately; status and signed ESTOP survive.
        compose.onNodeWithText(DefaultConsoleRepository.OFFLINE_NOTICE).assertExists()
        compose.onNodeWithText("设备状态").assertExists()
        compose.onNodeWithTag("estop").assertIsEnabled()
        compose.onNodeWithTag("nav-control").assertDoesNotExist()
        compose.onNodeWithTag("nav-module/test").assertDoesNotExist()
        compose.runOnIdle { assertFalse(ordinaryControlAllowed(state)) }
        compose.onNodeWithTag("nav-login").performClick()
        compose.onNodeWithTag("login").assertExists()
        compose.onNodeWithText("模块已进入").assertDoesNotExist()
    }
    @Test fun validRangeEnablesControlAndStaleStateDisablesItWithoutHidingEstop() {
        var state by mutableStateOf(ready())
        var sent: Map<String, String>? = null
        compose.setContent { Km3Theme { ConsoleApp(state, UiFeedback(), emptySet(), object : NoActions() {
            override fun send(type: String, params: Map<String, String>) { sent = params }
        }) } }
        compose.onNodeWithTag("nav-control").performClick()
        compose.onNodeWithTag("value-fixture-target-thruster.set_output").performScrollTo().performTextInput("10")
        compose.onNodeWithTag("send-fixture-target-thruster.set_output").assertIsEnabled().performClick()
        compose.runOnIdle { assertEquals(mapOf("target_id" to "fixture-target", "output_percent" to "10"), sent) }
        compose.runOnIdle { state = state.copy(freshness = Freshness.STALE) }
        compose.onNodeWithTag("send-fixture-target-thruster.set_output").assertIsNotEnabled()
        compose.onNodeWithTag("estop").assertIsEnabled()
    }
    @Test fun persistedDeviceWithoutSessionKeepsOfflineStatusSettingsAndExplicitLogin() {
        val state = ready().copy(session = null, devices = emptyList())
        var stops = 0
        var sends = 0
        var moduleRenders = 0
        val module = object : ConsoleModule {
            override val id = "offline-test"
            override val title = "离线禁止能力页"
            override val route = "module/offline-test"
            override val requiredCapabilities = target.commands
            @Composable override fun Content() { SideEffect { moduleRenders++ }; Text("不应显示的模块") }
        }
        val actions = object : NoActions() {
            override fun estop() { stops++ }
            override fun send(type: String, params: Map<String, String>) { sends++ }
        }
        compose.setContent { Km3Theme { ConsoleApp(state, UiFeedback(), setOf(module), actions) } }
        compose.onNodeWithText("设备状态").assertExists()
        compose.onNodeWithText(DefaultConsoleRepository.OFFLINE_NOTICE).assertExists()
        compose.onNodeWithTag("nav-control").assertDoesNotExist()
        compose.onNodeWithTag("nav-module/offline-test").assertDoesNotExist()
        compose.onNodeWithText("不应显示的模块").assertDoesNotExist()
        compose.onNodeWithTag("estop").assertIsEnabled().performClick()
        compose.runOnIdle {
            assertFalse(ordinaryControlAllowed(state))
            assertEquals(1, stops); assertEquals(0, sends); assertEquals(0, moduleRenders)
        }
        compose.onNodeWithTag("nav-settings").performClick()
        compose.onNodeWithTag("nav-status").assertExists()
        compose.onNodeWithTag("nav-login").performClick()
        compose.onNodeWithTag("login").assertExists()
        compose.onNodeWithTag("nav-status").performClick()
        compose.onNodeWithText("设备状态").assertExists()
        compose.onNodeWithTag("estop").assertIsEnabled()
    }

}
