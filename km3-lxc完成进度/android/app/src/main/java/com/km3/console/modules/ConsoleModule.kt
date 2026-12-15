package com.km3.console.modules

import androidx.compose.runtime.Composable

/** A registered console destination. IDs and routes must remain stable and unique. */
interface ConsoleModule {
    val id: String
    val title: String
    val requiredCapabilities: Set<String>
    val route: String

    @Composable
    fun Content()
}

/** Select destinations supported by the device's currently known capabilities. */
fun selectConsoleModules(
    modules: Set<ConsoleModule>,
    capabilities: Set<String>,
): List<ConsoleModule> {
    val ids = mutableSetOf<String>()
    val routes = mutableSetOf<String>()
    modules.forEach { module ->
        require(ids.add(module.id)) { "Duplicate ConsoleModule id: ${module.id}" }
        require(routes.add(module.route)) { "Duplicate ConsoleModule route: ${module.route}" }
    }
    return modules.filter { capabilities.containsAll(it.requiredCapabilities) }.sortedBy { it.id }
}
