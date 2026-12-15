package com.km3.console.modules

import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import androidx.compose.material3.Text
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import com.km3.console.data.ConsoleRepository
import com.km3.console.ui.ControlScreen
import dagger.Binds
import dagger.Module
import dagger.hilt.InstallIn
import dagger.hilt.components.SingletonComponent
import dagger.multibindings.IntoSet
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.launch
import javax.inject.Inject

/** A leaf module can use the generic control contract without editing Repository or navigation. */
class ExampleConsoleModule @Inject constructor(private val repository: ConsoleRepository) : ConsoleModule {
    override val id = "example-output"
    override val title = "输出演示"
    override val requiredCapabilities = setOf("thruster.set_output")
    override val route = "module/output-example"

    @Composable override fun Content() {
        val state by repository.state.collectAsStateWithLifecycle()
        val scope = rememberCoroutineScope()
        var busy by remember { mutableStateOf(false) }
        var error by remember { mutableStateOf<String?>(null) }
        androidx.compose.foundation.layout.Column {
            error?.let { Text(it) }
            ControlScreen(state, busy, { type, params ->
                if (!busy) {
                    busy = true
                    scope.launch {
                        try { repository.sendCommand(type, params, timeoutMs = state.settings.commandTimeoutMs) }
                        catch (cancelled: CancellationException) { throw cancelled }
                        catch (_: Exception) { error = "命令未完成，请检查状态与连接" }
                        finally { busy = false }
                    }
                }
            }, "thruster.set_output")
        }
    }
}

@Module
@InstallIn(SingletonComponent::class)
abstract class ExampleConsoleBindings {
    @Binds @IntoSet
    abstract fun example(module: ExampleConsoleModule): ConsoleModule
}
