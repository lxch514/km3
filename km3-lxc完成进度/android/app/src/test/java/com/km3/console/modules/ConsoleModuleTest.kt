package com.km3.console.modules

import androidx.compose.runtime.Composable
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

class ConsoleModuleTest {
    private class FixtureModule(
        override val id: String,
        override val route: String,
        override val requiredCapabilities: Set<String> = emptySet(),
    ) : ConsoleModule {
        override val title = "测试模块"
        @Composable override fun Content() = Unit
    }

    // mock.thruster is a test fixture, not a device capability identifier.
    private val capability = "mock.thruster"
    private val basic = FixtureModule("basic", "basic")
    private val requiring = FixtureModule("control", "control", setOf(capability, "mock.extra"))

    @Test fun selectsModulesWhenAllRequirementsArePresent() {
        assertEquals(listOf(basic, requiring), selectConsoleModules(setOf(requiring, basic), setOf(capability, "mock.extra")))
    }

    @Test fun unknownOrEmptyCapabilitiesOnlyShowUnconditionalModules() {
        assertEquals(listOf(basic), selectConsoleModules(setOf(basic, requiring), emptySet()))
    }

    @Test fun partialCapabilitiesDoNotSatisfyRequirements() {
        assertEquals(listOf(basic), selectConsoleModules(setOf(basic, requiring), setOf(capability)))
    }

    @Test fun duplicateIdIsRejectedEvenForUnavailableModules() {
        val duplicate = FixtureModule("basic", "other", setOf(capability))
        val error = runCatching { selectConsoleModules(setOf(basic, duplicate), emptySet()) }.exceptionOrNull()
        assertTrue(error is IllegalArgumentException)
        assertTrue(error!!.message!!.contains("Duplicate ConsoleModule id: basic"))
    }

    @Test fun duplicateRouteIsRejectedEvenForUnavailableModules() {
        val duplicate = FixtureModule("other", "basic", setOf(capability))
        val error = runCatching { selectConsoleModules(setOf(basic, duplicate), emptySet()) }.exceptionOrNull()
        assertTrue(error is IllegalArgumentException)
        assertTrue(error!!.message!!.contains("Duplicate ConsoleModule route: basic"))
    }
}
