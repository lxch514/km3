package com.km3.console.video

import android.content.Context
import android.content.SharedPreferences
import io.mockk.every
import io.mockk.mockk
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Test

class CameraViewSettingsTest {
    private val values = mutableMapOf<String, Any>()
    private val editor = mockk<SharedPreferences.Editor>(relaxed = true)
    private val preferences = mockk<SharedPreferences>()
    private val context = mockk<Context>()

    init {
        every { context.applicationContext } returns context
        every { context.getSharedPreferences("km3-video-alignment", Context.MODE_PRIVATE) } returns preferences
        every { preferences.getString(any(), null) } answers { values[firstArg<String>()] as String? }
        every { preferences.getInt(any(), 0) } answers { values[firstArg<String>()] as Int? ?: 0 }
        every { preferences.edit() } returns editor
        every { editor.putString(any(), any()) } answers {
            values[firstArg<String>()] = secondArg<String>()
            editor
        }
        every { editor.putInt(any(), any()) } answers {
            values[firstArg<String>()] = secondArg<Int>()
            editor
        }
    }

    @Test
    fun currentTwoLineSettingsKeepTheirDisplayedPositionAndVisibility() {
        values["3:km3:camera1"] = "0.8,0;0.15,1"
        val alignment = AlignmentStore(context).load("km3", "camera1")
        assertEquals(0.2f, alignment.lines[0].ratio, 0.0001f)
        assertFalse(alignment.lines[0].visible)
        assertEquals(0.85f, alignment.lines[1].ratio, 0.0001f)
        assertEquals(CameraAlignment.Default.lines.drop(2), alignment.lines.drop(2))
        assertEquals(0, alignment.clockwiseTurns)
    }

    @Test
    fun earlierScreenCoordinatesAndFixedRotationArePreserved() {
        values["camera1"] = "0.2,0;0.85,1"
        values["rotate:3:km3:camera1"] = false
        val alignment = AlignmentStore(context).load("km3", "camera1")
        assertEquals(0.2f, alignment.lines[0].ratio, 0.0001f)
        assertFalse(alignment.lines[0].visible)
        assertEquals(0, alignment.clockwiseTurns)
    }

    @Test
    fun fourLinesAndRotationReloadForOnlyTheEditedCamera() {
        val edited = CameraAlignment.Default
            .withLine(2, AlignmentLine(ratio = 0.1f, visible = false))
            .copy(clockwiseTurns = 3)
        AlignmentStore(context).save("km3", "camera1", edited)
        val reopened = AlignmentStore(context)
        assertEquals(edited, reopened.load("km3", "camera1"))
        assertEquals(CameraAlignment.Default, reopened.load("km3", "camera2"))
        assertEquals(CameraAlignment.Default, reopened.load("other", "camera1"))
    }
}
