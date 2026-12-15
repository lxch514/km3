package com.km3.console.security

import org.junit.Assert.*
import org.junit.Test

class DriverV2CommandSecurityTest {
    private fun command(type: String, params: Map<String, String>) = CommandSecurity.Command(
        "fixture", "019c0000-0000-7000-8000-000000000001", type, params, 3, 1000,
        "2026-11-10T00:00:00Z", "1", "a".repeat(64))
    private val lift = mapOf("target_id" to "lift-1", "position" to "-1.2500", "unit" to "mm")
    private val relay = mapOf("target_id" to "relay-1", "channel" to "255", "enabled" to "true")
    private fun reject(type: String, params: Map<String, String>) {
        assertThrows(IllegalArgumentException::class.java) { CommandSecurity.canonicalCommand(command(type, params)) }
    }
    @Test fun liftSupportsBothUnitsAndPreservesSignedDecimalText() {
        for (unit in listOf("mm", "deg")) {
            val c = command("lift.set_position", lift + ("unit" to unit))
            assertEquals(c, CommandSecurity.parseCommand(CommandSecurity.canonicalCommand(c)))
            assertTrue(CommandSecurity.canonicalCommand(c).contains("\"position\":\"-1.2500\""))
        }
    }
    @Test fun liftRequiresExactKeysAndExplicitUnit() {
        reject("lift.set_position", lift - "unit")
        reject("lift.set_position", lift - "target_id")
        reject("lift.set_position", lift + ("enabled" to "true"))
        reject("lift.set_position", lift + ("target_id" to ""))
    }
    @Test fun liftRejectsOldPositionStepsWithMigrationMessageOnlyForLift() {
        val old = mapOf("target_id" to "lift-1", "position_steps" to "10")
        val failure = assertThrows(IllegalArgumentException::class.java) {
            CommandSecurity.canonicalCommand(command("lift.set_position", old))
        }
        assertTrue(failure.message!!.contains("改用 position + unit"))
        val suspension = command("suspension.set_position", old)
        assertEquals(suspension, CommandSecurity.parseCommand(CommandSecurity.canonicalCommand(suspension)))
    }
    @Test fun liftRejectsIllegalUnits() {
        for (unit in listOf("", "MM", "degrees", "rad", "mm ")) reject("lift.set_position", lift + ("unit" to unit))
    }
    @Test fun liftRejectsNonFiniteAndMalformedPositions() {
        for (value in listOf("NaN", "Infinity", "-Infinity", "1e999", "true", ""))
            reject("lift.set_position", lift + ("position" to value))
    }
    @Test fun relayPreservesBoundaryChannelsAndStrictBooleans() {
        for (channel in listOf("1", "255")) for (enabled in listOf("true", "false")) {
            val c = command("relay.set_channel", relay + mapOf("channel" to channel, "enabled" to enabled))
            assertEquals(c, CommandSecurity.parseCommand(CommandSecurity.canonicalCommand(c)))
        }
    }
    @Test fun relayRejectsOutOfRangeAndNonIntegerChannels() {
        for (channel in listOf("0", "256", "-1", "1.0", "1e0", "", "99999999999999999999"))
            reject("relay.set_channel", relay + ("channel" to channel))
    }
    @Test fun relayRejectsExtraMissingAndBooleanSpellings() {
        reject("relay.set_channel", relay - "channel")
        reject("relay.set_channel", relay + ("other" to "1"))
        reject("relay.set_channel", relay + ("target_id" to ""))
        for (enabled in listOf("True", "FALSE", "1", "0", ""))
            reject("relay.set_channel", relay + ("enabled" to enabled))
    }
    @Test fun deprecatedBrushKeepsCanonicalNameAndPayload() {
        val c = command("brush.set_enabled", mapOf("target_id" to "brush-1", "enabled" to "true"))
        val text = CommandSecurity.canonicalCommand(c)
        assertTrue(text.contains("\"command_type\":\"brush.set_enabled\""))
        assertTrue(text.contains("\"params\":{\"enabled\":\"true\",\"target_id\":\"brush-1\"}"))
        assertFalse(text.contains("channel"))
        assertEquals(c, CommandSecurity.parseCommand(text))
    }
    @Test fun deprecatedBrushRejectsExtraKeysAndNonBooleanValues() {
        val params = mapOf("target_id" to "brush-1", "enabled" to "true")
        reject("brush.set_enabled", params + ("channel" to "1"))
        reject("brush.set_enabled", params - "target_id")
        reject("brush.set_enabled", params + ("enabled" to "yes"))
    }
}
