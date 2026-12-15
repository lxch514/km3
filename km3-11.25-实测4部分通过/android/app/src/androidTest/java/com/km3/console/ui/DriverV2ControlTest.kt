package com.km3.console.ui

import androidx.compose.foundation.layout.Column
import androidx.compose.runtime.*
import androidx.compose.ui.test.*
import androidx.compose.ui.test.junit4.createComposeRule
import com.km3.console.data.*
import com.km3.console.ui.theme.Km3Theme
import org.junit.Assert.assertEquals
import org.junit.Rule
import org.junit.Test

/** Pure rendering fixtures. No Repository, transport, actuator or Keystore access. */
class DriverV2ControlTest {
    @get:Rule val compose = createComposeRule()
    private val lift = TargetCapability("lift", "arbitrary-model", setOf("lift.set_position"),
        listOf(ControlRange("position", -20.0, 40.0, "mm"), ControlRange("position", -180.0, 180.0, "deg")),
        "feedback_reached", true, "fixture", positionUnits = setOf("mm"))
    private val relay = TargetCapability("relay", "arbitrary-model", setOf("relay.set_channel"), emptyList(),
        "write_ack", true, "fixture", channels = listOf(4, 19))

    @Test fun millimetreOnlyDisablesDegreesAndSendsExplicitUnit() {
        var allowed by mutableStateOf(true)
        var sent: Map<String, String>? = null
        compose.setContent { Km3Theme { Column {
            DynamicCommand(lift, "lift.set_position", allowed, { _, params -> sent = params })
        } } }
        compose.onNodeWithTag("unit-lift").performClick()
        compose.onNodeWithTag("unit-lift-deg").assertIsNotEnabled()
        compose.onNodeWithTag("unit-lift-mm").assertIsEnabled().performClick()
        compose.onNodeWithTag("value-lift-lift.set_position").performTextInput("-10")
        compose.onNodeWithTag("send-lift-lift.set_position").assertIsEnabled().performClick()
        compose.runOnIdle { assertEquals(mapOf("target_id" to "lift", "position" to "-10", "unit" to "mm"), sent); allowed = false }
        compose.onNodeWithTag("send-lift-lift.set_position").assertIsNotEnabled()
    }
    @Test fun degreesUseTheirOwnRangeAndResetInputAfterUnitChange() {
        var sent: Map<String, String>? = null
        compose.setContent { Km3Theme { Column {
            DynamicCommand(lift.copy(positionUnits = setOf("mm", "deg")), "lift.set_position", true, { _, params -> sent = params })
        } } }
        compose.onNodeWithTag("value-lift-lift.set_position").performTextInput("10")
        compose.onNodeWithTag("unit-lift").performClick()
        compose.onNodeWithTag("unit-lift-deg").assertIsEnabled().performClick()
        compose.onNodeWithTag("send-lift-lift.set_position").assertIsNotEnabled()
        compose.onNodeWithTag("value-lift-lift.set_position").performTextInput("179")
        compose.onNodeWithTag("send-lift-lift.set_position").assertIsEnabled().performClick()
        compose.runOnIdle { assertEquals(mapOf("target_id" to "lift", "position" to "179", "unit" to "deg"), sent) }
    }
    @Test fun relayShowsOnlyConfiguredChannelsAndDisappearsWithoutThem() {
        var target by mutableStateOf(relay)
        var sent: Map<String, String>? = null
        compose.setContent { Km3Theme { Column {
            DynamicCommand(target, "relay.set_channel", true, { _, params -> sent = params })
        } } }
        compose.onNodeWithTag("channel-relay").performClick()
        compose.onNodeWithTag("channel-relay-4").assertExists()
        compose.onNodeWithTag("channel-relay-19").assertExists().performClick()
        compose.onNodeWithTag("channel-relay").performClick()
        compose.onNodeWithTag("channel-relay-1").assertDoesNotExist()
        compose.onNodeWithTag("channel-relay-19").performClick()
        compose.onNodeWithTag("enabled-relay").performClick()
        compose.onNodeWithTag("send-relay-relay.set_channel").performClick()
        compose.runOnIdle { assertEquals(mapOf("target_id" to "relay", "channel" to "19", "enabled" to "true"), sent)
            target = relay.copy(channels = emptyList()) }
        compose.onNodeWithTag("channel-relay").assertDoesNotExist()
        compose.onNodeWithTag("send-relay-relay.set_channel").assertDoesNotExist()
    }
    @Test fun unitWithoutOwnRangeDoesNotRenderLiftControl() {
        compose.setContent { Km3Theme { Column {
            DynamicCommand(lift.copy(ranges = emptyList()), "lift.set_position", true, { _, _ -> error("must not send") })
        } } }
        compose.onNodeWithTag("unit-lift").assertDoesNotExist()
        compose.onNodeWithTag("send-lift-lift.set_position").assertDoesNotExist()
    }
}
