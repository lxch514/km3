package com.km3.console.acceptance

import android.os.ParcelFileDescriptor
import android.os.SystemClock
import android.graphics.Rect
import android.view.View
import androidx.compose.runtime.SideEffect
import androidx.compose.ui.platform.LocalView
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.semantics.SemanticsProperties
import androidx.compose.ui.test.*
import androidx.compose.ui.test.junit4.createComposeRule
import androidx.test.filters.SdkSuppress
import androidx.test.platform.app.InstrumentationRegistry
import com.km3.console.data.AppUiState
import com.km3.console.data.SiteSettings
import com.km3.console.ui.ConsoleActions
import com.km3.console.ui.ConsoleApp
import com.km3.console.ui.UiFeedback
import com.km3.console.ui.theme.Km3Theme
import org.junit.Assert.assertEquals
import org.junit.Rule
import org.junit.Test
import kotlin.math.ceil
import kotlin.math.floor

/**
 * Public sentinels only. Uses the production login UI in an isolated Compose fixture:
 * no ViewModel, Hilt, network, Keystore, real credentials or real login/control actions.
 * Run this exact class only; unrelated acceptance classes may probe physical hardware.
 */
@SdkSuppress(minSdkVersion = 31)
class LoginInputExactnessTest {
    @get:Rule val compose = createComposeRule()

    private var loginCalls = 0
    private var onPublicLogin: ((String, CharArray, SiteSettings) -> Unit)? = null
    private val actions = object : ConsoleActions {
        override fun login(username: String, password: CharArray, settings: SiteSettings) {
            loginCalls++
            try {
                checkNotNull(onPublicLogin) { "Public input fixture must never submit login here" }(username, password, settings)
            } finally { password.fill('\u0000') }
        }
        override fun logout() { error("Unexpected action") }
        override fun refresh() { error("Unexpected action") }
        override fun select(device: String) { error("Unexpected action") }
        override fun save(settings: SiteSettings) { error("Unexpected action") }
        override fun prepareKey() { error("Unexpected action") }
        override fun send(type: String, params: Map<String, String>) { error("Unexpected action") }
        override fun estop() { error("Unexpected action") }
        override fun unlockDebug() { error("Unexpected action") }
        override fun signOnly(type: String, params: Map<String, String>, untrusted: Boolean) { error("Unexpected action") }
        override fun exportIdentity() { error("Unexpected action") }
    }

    @Test fun serverPreservesLowercaseUrlAndMixedPublicCharactersThroughSystemInput() {
        checkSystemInput("server", "https://api.km3.robot.klnzz.com/Aa09?x=%s&y=+._-:@=,;!# []{}()'\"\\\$`<>|*^~ ")
    }

    @Test fun accountPreservesMixedCaseSpacesAndPunctuationThroughSystemInput() {
        checkSystemInput("username", "aAzZ09 %s  ._-+@:/?=&!#[]{}()'\"\\\$`<>|*^~,; ")
    }

    @Test fun passwordPreservesEveryPrintableAsciiCharacterThroughSystemInput() {
        // Includes leading lowercase, uppercase, repeated spaces and literal %s.
        // This known public sentinel is not an account password.
        val sentinel = "aAzZ09 %s  " + (32..126).map(Int::toChar).joinToString("")
        val fixtureUser = "public-fixture"
        val fixtureServer = "https://isolated.invalid"
        lateinit var composeView: View
        onPublicLogin = { username, password, settings ->
            assertEquals("Fixture account unchanged", fixtureUser, username)
            assertEquals("Public password sentinel unchanged", sentinel, String(password))
            assertEquals("Isolated server unchanged", fixtureServer, settings.serverUrl)
        }
        compose.setContent { Km3Theme {
            val view = LocalView.current
            SideEffect { composeView = view }
            ConsoleApp(AppUiState(settings = SiteSettings(serverUrl = fixtureServer)), UiFeedback(), emptySet(), actions)
        } }
        assertOnlyPasswordIsMasked()
        focusEmpty("username")
        injectPublic(fixtureUser)
        assertEditableText("username", fixtureUser)
        dismissIme()

        // Match terminal preparation: finish password scrolling/focus before
        // measuring the hidden-IME button, then reopen without scrolling again.
        focusEmpty("password")
        dismissIme()
        assertExclusiveFocus("password")
        assertEditableText("password", "")

        // Retain the hidden-IME button's screen coordinates before entering the
        // public password. No real MainActivity, account or server is involved.
        val bounds = retainedLoginBounds(composeView)

        compose.onNodeWithTag("password").performClick()
        assertExclusiveFocus("password")
        assertEditableText("password", "")
        awaitIme(shown = true)
        injectPublic(sentinel)
        // Compose1.6.1 exposes transformed EditableText. Keep password masking;
        // the exact original characters are checked only by fakeActions above.
        assertEditableText("password", "\u2022".repeat(sentinel.length))
        assertExclusiveFocus("password")
        awaitIme(shown = true)
        runPublicScript("input keyevent KEYCODE_BACK\nsleep 0.8\ninput tap ${bounds.centerX()} ${bounds.centerY()}\n")
        compose.waitForIdle()
        compose.runOnIdle { assertEquals("Exactly one isolated login callback", 1, loginCalls) }
        assertEditableText("password", "")
        awaitIme(shown = false)
    }

    private fun checkSystemInput(tag: String, sentinel: String) {
        compose.setContent { Km3Theme { ConsoleApp(AppUiState(), UiFeedback(), emptySet(), actions) } }
        assertOnlyPasswordIsMasked()
        val field = compose.onNodeWithTag(tag)
        focusEmpty(tag)
        injectPublic(sentinel)
        compose.waitForIdle()
        field.assertIsFocused()
        assertEditableText(tag, sentinel)
        awaitIme(shown = true)
        dismissIme()
        assertEditableText(tag, sentinel)
        compose.runOnIdle { assertEquals("No login submitted", 0, loginCalls) }
    }

    private fun focusEmpty(tag: String) {
        compose.onNodeWithTag(tag).performScrollTo().performClick()
        assertExclusiveFocus(tag)
        assertEditableText(tag, "")
        awaitIme(shown = true)
    }

    private fun assertOnlyPasswordIsMasked() {
        compose.onNodeWithTag("username").assert(SemanticsMatcher.keyNotDefined(SemanticsProperties.Password))
        compose.onNodeWithTag("password").assert(SemanticsMatcher.keyIsDefined(SemanticsProperties.Password))
        compose.onAllNodes(SemanticsMatcher.keyIsDefined(SemanticsProperties.Password)).assertCountEquals(1)
    }

    private fun retainedLoginBounds(view: View): Rect {
        compose.onAllNodesWithTag("login").assertCountEquals(1)
        val login = compose.onNodeWithTag("login")
            .assert(SemanticsMatcher.expectValue(SemanticsProperties.Role, Role.Button))
            .assertIsNotEnabled().assertIsDisplayed()
        compose.waitForIdle()
        val rootBounds = login.fetchSemanticsNode().boundsInRoot
        check(rootBounds.width > 0 && rootBounds.height > 0 &&
            listOf(rootBounds.left, rootBounds.top, rootBounds.right, rootBounds.bottom).all(Float::isFinite)) {
            "Login button root bounds are empty or invalid"
        }
        val origin = IntArray(2)
        val visible = Rect()
        compose.runOnIdle {
            check(view.isAttachedToWindow && view.isShown && view.width > 0 && view.height > 0) {
                "Fixture Compose view is detached, hidden or empty"
            }
            check(view.getGlobalVisibleRect(visible) && !visible.isEmpty) { "Fixture view has no visible screen bounds" }
            view.getLocationOnScreen(origin)
        }
        val bounds = Rect(floor(rootBounds.left + origin[0]).toInt(), floor(rootBounds.top + origin[1]).toInt(),
            ceil(rootBounds.right + origin[0]).toInt(), ceil(rootBounds.bottom + origin[1]).toInt())
        check(!bounds.isEmpty && visible.contains(bounds)) { "Login screen bounds are outside the visible Compose view" }
        compose.waitForIdle()
        assertEquals("Login root bounds stable after IME dismissal", rootBounds, login.fetchSemanticsNode().boundsInRoot)
        compose.runOnIdle {
            val currentOrigin = IntArray(2)
            val currentVisible = Rect()
            view.getLocationOnScreen(currentOrigin)
            check(view.isAttachedToWindow && view.isShown && currentOrigin.contentEquals(origin) &&
                view.getGlobalVisibleRect(currentVisible) && currentVisible == visible) {
                "Fixture screen origin/visibility changed before retaining login coordinates"
            }
        }
        return bounds
    }

    private fun assertExclusiveFocus(tag: String) {
        listOf("server", "username", "password").forEach {
            if (it == tag) compose.onNodeWithTag(it).assertIsFocused()
            else compose.onNodeWithTag(it).assertIsNotFocused()
        }
    }

    private fun injectPublic(sentinel: String) {
        // Same Android shell route as the terminal helper, not performTextInput or
        // direct InputConnection.commitText: the active vendor IME sees key events.
        val script = buildString {
            sentinel.forEach { ch ->
                if (ch == ' ') append("input keyevent KEYCODE_SPACE\n")
                else append("input text '").append(ch.toString().replace("'", "'\\''")).append("'\n")
            }
        }
        runPublicScript(script)
    }

    private fun runPublicScript(body: String) {
        val script = "set -eu\nset +x\n" + body + "printf 'PUBLIC_INPUT_COMPLETE\\n'\n"
        val automation = InstrumentationRegistry.getInstrumentation().uiAutomation
        val pipes = automation.executeShellCommandRw("sh -s")
        ParcelFileDescriptor.AutoCloseOutputStream(pipes[1]).use { it.write(script.toByteArray(Charsets.US_ASCII)) }
        val output = ParcelFileDescriptor.AutoCloseInputStream(pipes[0]).bufferedReader().use { it.readText() }
        assertEquals("System input script completed", "PUBLIC_INPUT_COMPLETE", output.trim())
    }

    private fun dismissIme() {
        // The human terminal flow dismisses the known shown keyboard before its
        // one submit tap. Verify public input also survives that boundary.
        shell("input keyevent KEYCODE_BACK")
        SystemClock.sleep(800)
        awaitIme(shown = false)
    }

    private fun assertEditableText(tag: String, expected: String) {
        compose.onNodeWithTag(tag).assert(SemanticsMatcher("EditableText.text exactly equals public sentinel") {
            // IME spans/annotations are metadata; compare every original character.
            it.config[SemanticsProperties.EditableText].text == expected
        })
    }

    private fun shell(command: String): String = ParcelFileDescriptor.AutoCloseInputStream(
        InstrumentationRegistry.getInstrumentation().uiAutomation.executeShellCommand(command)
    ).bufferedReader().use { it.readText() }

    private fun awaitIme(shown: Boolean) {
        val end = SystemClock.elapsedRealtime() + 5_000
        do {
            val metadata = shell("dumpsys input_method")
            // Use manager/decor visibility; mIsInputViewShown can be stale after BACK.
            val inputShown = Regex("\\bmInputShown=(true|false)\\b").findAll(metadata).map { it.groupValues[1] }.toList()
            val decorVisible = Regex("\\bmDecorViewVisible=(true|false)\\b").findAll(metadata).map { it.groupValues[1] }.toList()
            if (inputShown == listOf(shown.toString()) && decorVisible == listOf(shown.toString())) return
            SystemClock.sleep(100)
        } while (SystemClock.elapsedRealtime() < end)
        error("IME manager/decor visibility did not agree with expected shown=$shown")
    }
}
