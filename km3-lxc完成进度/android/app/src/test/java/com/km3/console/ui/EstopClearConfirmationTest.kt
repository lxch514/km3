package com.km3.console.ui

import com.km3.console.data.*
import com.km3.console.link.Channel
import io.mockk.*
import kotlinx.coroutines.*
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.test.*
import org.junit.Assert.*
import org.junit.Test

@OptIn(ExperimentalCoroutinesApi::class)
class EstopClearConfirmationTest {
    @Test fun promptIsCapturedCancelNeverSendsAndDoubleConfirmSendsOnlyOnce() = runTest {
        Dispatchers.setMain(StandardTestDispatcher(testScheduler))
        try {
            val captured = EstopClearConfirmation("device-test", "boot", listOf("shutdown"), 3)
            val snapshot = DeviceSnapshot("device-test", "boot", "1", null, 1, emptySet(), emptyMap(), Channel.DIRECT,
                estopLatched = true, estopStateKnown = true, estopReasons = listOf("shutdown"), estopClearSupported = true)
            val state = MutableStateFlow(AppUiState(selectedDeviceId = "device-test", snapshot = snapshot,
                channel = Channel.DIRECT, freshness = Freshness.FRESH))
            val repository = mockk<ConsoleRepository>(relaxed = true)
            every { repository.state } returns state
            coEvery { repository.prepareEstopClear() } returns captured
            coEvery { repository.clearEstop(any()) } returns "clear-id"
            val model = ConsoleViewModel(repository, MemoryLocalStore(), emptySet()); runCurrent()
            model.requestEstopClear(); runCurrent()
            assertEquals(captured, model.feedback.value.estopClearConfirmation)
            state.value = state.value.copy(selectedDeviceId = "other", snapshot = snapshot.copy(estopReasons = listOf("other")))
            assertEquals(captured, model.feedback.value.estopClearConfirmation) // Never rebind dialog to live selection.
            model.cancelEstopClear(); model.confirmEstopClear(); runCurrent()
            assertNull(model.feedback.value.estopClearConfirmation)
            coVerify(exactly = 0) { repository.clearEstop(any()) }
            state.value = state.value.copy(selectedDeviceId = "device-test", snapshot = snapshot)
            model.requestEstopClear(); runCurrent(); model.confirmEstopClear(); model.confirmEstopClear(); runCurrent()
            coVerify(exactly = 1) { repository.clearEstop(captured) }
            assertNull(model.feedback.value.estopClearConfirmation)
        } finally { Dispatchers.resetMain() }
    }
    @Test fun failedConfirmationSurfacesUnconfirmedMessageWithoutRetry() = runTest {
        Dispatchers.setMain(StandardTestDispatcher(testScheduler))
        try {
            val captured = EstopClearConfirmation("device-test", "boot", listOf("shutdown"), 3)
            val snapshot = DeviceSnapshot("device-test", "boot", "1", null, 1, emptySet(), emptyMap(), Channel.DIRECT,
                estopLatched = true, estopStateKnown = true, estopClearSupported = true)
            val repository = mockk<ConsoleRepository>(relaxed = true)
            every { repository.state } returns MutableStateFlow(AppUiState(selectedDeviceId = "device-test", snapshot = snapshot,
                channel = Channel.DIRECT, freshness = Freshness.FRESH))
            coEvery { repository.prepareEstopClear() } returns captured
            coEvery { repository.clearEstop(captured) } throws IllegalArgumentException("changed latch")
            val model = ConsoleViewModel(repository, MemoryLocalStore(), emptySet()); runCurrent()
            model.requestEstopClear(); runCurrent(); model.confirmEstopClear(); runCurrent()
            assertEquals("解除急停锁存未取得确认，请查看命令记录并确认设备状态", model.feedback.value.message)
            assertNull(model.feedback.value.estopClearConfirmation)
            model.confirmEstopClear(); runCurrent(); coVerify(exactly = 1) { repository.clearEstop(any()) }
        } finally { Dispatchers.resetMain() }
    }
}
