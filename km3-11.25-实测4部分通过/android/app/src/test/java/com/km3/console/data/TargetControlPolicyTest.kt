package com.km3.console.data

import org.junit.Assert.*
import org.junit.Test

class TargetControlPolicyTest {
    private val lift = TargetCapability("lift", "unrecognized-model", setOf("lift.set_position"),
        listOf(ControlRange("position", -20.0, 40.0, "mm"), ControlRange("position", -180.0, 180.0, "deg")),
        "feedback_reached", true, "fixture", positionUnits = setOf("mm", "deg"))
    private val relay = TargetCapability("relay", "unrecognized-model", setOf("relay.set_channel"), emptyList(),
        "write_ack", true, "fixture", channels = listOf(4, 19, 255))
    @Test fun unitsRequireBothAdvertisementAndOwnRange() {
        assertEquals(setOf("mm", "deg"), TargetControlPolicy.positionRanges(lift).keys)
        assertEquals(setOf("mm"), TargetControlPolicy.positionRanges(lift.copy(positionUnits = setOf("mm"))).keys)
        assertEquals(setOf("mm"), TargetControlPolicy.positionRanges(lift.copy(ranges = lift.ranges.take(1))).keys)
        assertTrue(TargetControlPolicy.positionRanges(lift.copy(positionUnits = emptySet())).isEmpty())
        assertTrue(TargetControlPolicy.positionRanges(lift.copy(commands = emptySet())).isEmpty())
    }
    @Test fun degreeCannotPassForMillimetreOnlyInstance() {
        val mm = lift.copy(positionUnits = setOf("mm"))
        TargetControlPolicy.validate(mm, "lift.set_position", mapOf("position" to "-10", "unit" to "mm"))
        assertThrows(IllegalStateException::class.java) {
            TargetControlPolicy.validate(mm, "lift.set_position", mapOf("position" to "10", "unit" to "deg"))
        }
    }
    @Test fun positionMustBeFiniteAndInItsOwnRange() {
        for (position in listOf("NaN", "Infinity", "41", "-21")) assertThrows(IllegalArgumentException::class.java) {
            TargetControlPolicy.validate(lift, "lift.set_position", mapOf("position" to position, "unit" to "mm"))
        }
        TargetControlPolicy.validate(lift, "lift.set_position", mapOf("position" to "179", "unit" to "deg"))
    }
    @Test fun invalidOrAmbiguousRangesDoNotEnableLift() {
        for (ranges in listOf(listOf(ControlRange("position", 20.0, 10.0, "mm")),
            listOf(ControlRange("position", Double.NaN, 10.0, "mm")), lift.ranges.take(1) + lift.ranges.take(1))) {
            assertTrue(TargetControlPolicy.visibleCommands(lift.copy(ranges = ranges)).isEmpty())
        }
    }
    @Test fun relayListsOnlyConfiguredChannelsAndHidesWhenAbsent() {
        assertEquals(listOf(4, 19, 255), TargetControlPolicy.relayChannels(relay))
        assertTrue("relay.set_channel" in TargetControlPolicy.visibleCommands(relay))
        assertTrue(TargetControlPolicy.visibleCommands(relay.copy(channels = emptyList())).isEmpty())
        assertTrue(TargetControlPolicy.visibleCommands(relay.copy(channels = listOf(0, 4))).isEmpty())
        assertTrue(TargetControlPolicy.visibleCommands(relay.copy(channels = listOf(4, 4))).isEmpty())
    }
    @Test fun relayRejectsUnconfiguredChannelAtDispatch() {
        TargetControlPolicy.validate(relay, "relay.set_channel", mapOf("channel" to "19"))
        for (channel in listOf("1", "0", "256", "4.0")) assertThrows(IllegalArgumentException::class.java) {
            TargetControlPolicy.validate(relay, "relay.set_channel", mapOf("channel" to channel))
        }
    }
    @Test fun brushCompatibilityRequiresConfiguredChannelAndNeverGuessesOne() {
        val brush = relay.copy(commands = setOf("brush.set_enabled"), deprecatedBrushChannel = 19)
        TargetControlPolicy.validate(brush, "brush.set_enabled", emptyMap())
        for (target in listOf(brush.copy(deprecatedBrushChannel = null), brush.copy(deprecatedBrushChannel = 1)))
            assertThrows(IllegalArgumentException::class.java) { TargetControlPolicy.validate(target, "brush.set_enabled", emptyMap()) }
    }
}
