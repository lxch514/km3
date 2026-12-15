package com.km3.console.ui

import android.content.Intent
import android.os.SystemClock
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.foundation.text.selection.SelectionContainer
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.ui.ExperimentalComposeUiApi
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.semantics.testTagsAsResourceId
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.input.KeyboardCapitalization
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.text.input.PasswordVisualTransformation
import androidx.compose.ui.unit.dp
import androidx.hilt.navigation.compose.hiltViewModel
import androidx.lifecycle.Lifecycle
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import androidx.navigation.compose.*
import com.km3.console.BuildConfig
import com.km3.console.data.*
import com.km3.console.diagnostics.AppEmergencyStopTrace
import com.km3.console.diagnostics.AppStatusTrace
import com.km3.console.link.Channel
import com.km3.console.rc.RcChannels
import com.km3.console.modules.ConsoleModule
import com.km3.console.modules.selectConsoleModules
import com.km3.console.ui.theme.ConsoleSpace
import com.km3.console.video.VideoActivity
import kotlinx.coroutines.delay

/** UI actions are explicit so instrumentation can exercise real navigation without live transports. */
interface ConsoleActions {
    fun login(username: String, password: CharArray, settings: SiteSettings)
    fun logout()
    fun refresh()
    fun select(device: String)
    fun save(settings: SiteSettings)
    fun prepareKey()
    fun send(type: String, params: Map<String, String>)
    fun estop()
    fun timedEstop(startedAtNanos: Long) { estop() }
    fun requestEstopClear() {}
    fun cancelEstopClear() {}
    fun confirmEstopClear() {}
    fun unlockDebug()
    fun signOnly(type: String, params: Map<String, String>, untrusted: Boolean = false)
    fun exportIdentity()
    fun beginStatusTrace() {}
    fun endStatusTrace() {}
    fun exportStatusTrace() {}
}

@Composable
fun ConsoleRoute(viewModel: ConsoleViewModel = hiltViewModel()) {
    val state by viewModel.state.collectAsStateWithLifecycle()
    val feedback by viewModel.feedback.collectAsStateWithLifecycle()
    val actions = remember(viewModel) {
        object : ConsoleActions {
            override fun login(username: String, password: CharArray, settings: SiteSettings) = viewModel.login(username, password, settings)
            override fun logout() = viewModel.logout()
            override fun refresh() = viewModel.refresh()
            override fun select(device: String) = viewModel.select(device)
            override fun save(settings: SiteSettings) = viewModel.save(settings)
            override fun prepareKey() = viewModel.prepareKey()
            override fun send(type: String, params: Map<String, String>) = viewModel.send(type, params)
            override fun estop() = viewModel.estop()
            override fun timedEstop(startedAtNanos: Long) = viewModel.estop(startedAtNanos)
            override fun requestEstopClear() = viewModel.requestEstopClear()
            override fun cancelEstopClear() = viewModel.cancelEstopClear()
            override fun confirmEstopClear() = viewModel.confirmEstopClear()
            override fun unlockDebug() = viewModel.unlockDebug()
            override fun signOnly(type: String, params: Map<String, String>, untrusted: Boolean) = viewModel.signOnly(type, params, untrusted)
            override fun exportIdentity() = viewModel.exportIdentity()
            override fun beginStatusTrace() = viewModel.beginStatusTrace()
            override fun endStatusTrace() = viewModel.endStatusTrace()
            override fun exportStatusTrace() = viewModel.exportStatusTrace()
        }
    }
    ConsoleApp(state, feedback, viewModel.modules, actions)
}

@OptIn(ExperimentalComposeUiApi::class)
@Composable
fun ConsoleApp(state: AppUiState, feedback: UiFeedback, modules: Set<ConsoleModule>, actions: ConsoleActions) {
    val navigation = rememberNavController()
    val entry by navigation.currentBackStackEntryAsState()
    val current = entry?.destination?.route
    val supported = remember(modules, state.capabilities) { selectConsoleModules(modules, state.capabilities) }
    val allowedModuleRoutes = supported.map { it.route }.toSet()
    val allModuleRoutes = modules.map { it.route }.toSet()
    // A retained destination must observe permission changes before a redirect effect runs.
    val renderableModuleRoutes = rememberUpdatedState(
        if (state.session != null && state.selectedDeviceId != null) allowedModuleRoutes else emptySet())
    val debugAllowed = BuildConfig.DEBUG && feedback.debugEnabled && state.session?.role in setOf("admin", "superadmin")
    fun go(route: String) { navigation.navigate(route) { launchSingleTop = true } }
    LaunchedEffect(state.session, state.selectedDeviceId, allowedModuleRoutes, debugAllowed) {
        val destination = when {
            state.session == null && state.selectedDeviceId == null -> "login"
            // 没有会话时也允许停在控制页：台架本地授权就在这一页上生效。
            state.session == null && (current == null || current == "devices" || current in allModuleRoutes) -> "status"
            // 首帧没有当前路由时也落在控制页，避免先闪一下状态页再切回去。
            (current == "devices" && state.selectedDeviceId != null) || current == "login" || current == null ->
                if (state.selectedDeviceId == null) "devices" else "control"
            state.selectedDeviceId == null && (current == "status" || current == "control" || current in allModuleRoutes) -> "devices"
            current in allModuleRoutes && current !in allowedModuleRoutes -> "status"
            current == "debug" && !debugAllowed -> "settings"
            else -> null
        }
        destination?.let { navigation.navigate(it) { popUpTo(navigation.graph.id) { inclusive = true }; launchSingleTop = true } }
    }
    feedback.estopClearConfirmation?.let { confirmation ->
        AlertDialog(onDismissRequest = actions::cancelEstopClear,
            title = { Text("确认解除急停锁存") },
            text = { Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
                Text("设备 id：${confirmation.deviceId}", fontFamily = FontFamily.Monospace,
                    modifier = Modifier.semantics { testTagsAsResourceId = true }.testTag("estop-clear-device"))
                Text("锁存原因：${estopReasonsLabel(confirmation.reasons)}",
                    modifier = Modifier.semantics { testTagsAsResourceId = true }.testTag("estop-clear-reasons"))
                Text("解除后保持停止，不会自动恢复先前动作。设备将核验当前签名密钥的解除权限。")
            } },
            confirmButton = { TextButton(onClick = actions::confirmEstopClear, enabled = !feedback.busy,
                modifier = Modifier.semantics { testTagsAsResourceId = true }.testTag("estop-clear-confirm")) { Text("确认解除") } },
            dismissButton = { TextButton(onClick = actions::cancelEstopClear,
                modifier = Modifier.semantics { testTagsAsResourceId = true }.testTag("estop-clear-cancel")) { Text("取消") } })
    }
    Surface(Modifier.fillMaxSize()) {
        Column {
            ConsoleHeader(state) { actions.timedEstop(SystemClock.elapsedRealtimeNanos()) }
            if (state.session != null || state.selectedDeviceId != null) {
                Row(Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()).padding(horizontal = ConsoleSpace.page),
                    horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    val destinations = buildList {
                        if (state.session != null) add("devices" to "设备") else add("login" to "登录")
                        if (state.selectedDeviceId != null) {
                            add("status" to "状态")
                            // 没有服务器会话时由台架本地授权放行，控制页照常出现。
                            if (state.session != null || state.benchAuthorized) add("control" to "控制")
                        }
                        if (state.session != null) addAll(supported.map { it.route to it.title })
                        add("settings" to "设置")
                    }
                    destinations.forEach { (route, title) ->
                        FilterChip(selected = current == route, onClick = { go(route) }, label = { Text(title) },
                            modifier = Modifier.heightIn(min = ConsoleSpace.touch).testTag("nav-$route"))
                    }
                }
            }
            // Link/session notices must remain visible beside an earlier local operation message.
            listOfNotNull(if (state.session == null) DefaultConsoleRepository.OFFLINE_NOTICE else null, state.notice, feedback.message).distinct().forEach {
                Surface(color = if (it.startsWith("急停")) MaterialTheme.colorScheme.errorContainer
                    else MaterialTheme.colorScheme.secondaryContainer, modifier = Modifier.fillMaxWidth()) {
                    Text(it, Modifier.padding(horizontal = ConsoleSpace.page, vertical = 8.dp))
                }
            }
            if (feedback.busy) LinearProgressIndicator(Modifier.fillMaxWidth().testTag("busy"))
            // 开机落在控制页：现场要的是直接上手，状态页留给需要排查时切过去。
            NavHost(navigation, startDestination = "control", modifier = Modifier.weight(1f)) {
                composable("login") { LoginScreen(state, feedback.busy, actions) }
                composable("devices") { DevicesScreen(state, feedback.busy, actions) { go("status") } }
                composable("status") { statusEntry ->
                    val statusLifecycle by statusEntry.lifecycle.currentStateFlow.collectAsStateWithLifecycle()
                    StatusScreen(state, traceVisible = current == "status" && statusLifecycle == Lifecycle.State.RESUMED,
                        clearBusy = feedback.busy, requestClear = actions::requestEstopClear)
                }
                composable("control") { ControlScreen(state, feedback.busy, actions::send) }
                composable("settings") { SettingsScreen(state, feedback, actions) { go("debug") } }
                composable("debug") {
                    if (debugAllowed) DebugScreen(state, feedback, actions)
                }
                // Keep the graph stable: adding a capability must not reset it to the login start.
                // Chips remain capability-filtered; retained routes render only while authorized.
                modules.sortedBy { it.id }.forEach { module -> composable(module.route) {
                    if (module.route in renderableModuleRoutes.value) module.Content()
                } }
            }
        }
    }
}

@Composable
private fun ConsoleHeader(state: AppUiState, estop: () -> Unit) {
    var now by remember { mutableLongStateOf(SystemClock.elapsedRealtime()) }
    LaunchedEffect(Unit) { while (true) { now = SystemClock.elapsedRealtime(); delay(1000) } }
    val age = remember(state.snapshot, now) {
        receiptAgeLabel(state.snapshot?.receivedAtMonotonicMs, SystemClock.elapsedRealtime())
    }
    Surface(tonalElevation = 2.dp) {
        Row(Modifier.fillMaxWidth().padding(horizontal = ConsoleSpace.page, vertical = 8.dp),
            verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(ConsoleSpace.gap)) {
            Column(Modifier.weight(1f)) {
                Text(state.devices.find { it.id == state.selectedDeviceId }?.name ?: "km3 控制台",
                    style = MaterialTheme.typography.titleMedium)
                Text(state.selectedDeviceId ?: "请选择设备", style = MaterialTheme.typography.bodySmall,
                    fontFamily = FontFamily.Monospace)
                Row(horizontalArrangement = Arrangement.spacedBy(ConsoleSpace.gap)) {
                    Text(channelLabel(state.channel), style = MaterialTheme.typography.labelLarge)
                    Text("${freshnessLabel(state.freshness)} · $age", style = MaterialTheme.typography.labelLarge,
                        color = if (state.freshness == Freshness.FRESH) MaterialTheme.colorScheme.primary else MaterialTheme.colorScheme.error,
                        modifier = Modifier.testTag("freshness"))
                }
            }
            if (state.selectedDeviceId != null) {
                // 六路视频与遥控接管页面，登录并选好设备后在应用内拉起。
                val context = LocalContext.current
                OutlinedButton(
                    onClick = { context.startActivity(Intent(context, VideoActivity::class.java)) },
                    modifier = Modifier.heightIn(min = 56.dp).testTag("open-video"),
                ) {
                    Text("六路\n视频")
                }
                Button(onClick = estop, enabled = canEmergencyStop(state),
                    colors = ButtonDefaults.buttonColors(containerColor = MaterialTheme.colorScheme.error),
                    modifier = Modifier.heightIn(min = 56.dp).testTag("estop")) {
                    Text("急停\nESTOP")
                }
            }
        }
    }
}

@Composable
fun Page(title: String, description: String? = null, content: @Composable ColumnScope.() -> Unit) {
    Column(Modifier.fillMaxSize().verticalScroll(rememberScrollState()).padding(ConsoleSpace.page),
        verticalArrangement = Arrangement.spacedBy(ConsoleSpace.gap)) {
        Text(title, style = MaterialTheme.typography.titleLarge)
        description?.let { Text(it, style = MaterialTheme.typography.bodyMedium, color = MaterialTheme.colorScheme.onSurfaceVariant) }
        content()
    }
}

@Composable
fun Fact(label: String, value: String?) {
    Column(Modifier.fillMaxWidth().padding(vertical = 4.dp)) {
        Text(label, style = MaterialTheme.typography.labelMedium, color = MaterialTheme.colorScheme.onSurfaceVariant)
        // 这里不再套 SelectionContainer：状态页每条事实都套一个，重组一次就重建一遍选区，代价远大于复制这点便利。
        Text(value?.takeIf(String::isNotBlank) ?: "未知", style = MaterialTheme.typography.bodyMedium)
    }
}

@Composable
private fun LoginScreen(state: AppUiState, busy: Boolean, actions: ConsoleActions) {
    var server by rememberSaveable(state.settings.serverUrl) { mutableStateOf(state.settings.serverUrl) }
    var username by rememberSaveable { mutableStateOf("") }
    // Password never enters SavedStateHandle/rememberSaveable or an exported diagnostic.
    var password by remember { mutableStateOf("") }
    Page("登录", "连接服务器后，选择当前账号可管理的设备。") {
        Column(Modifier.widthIn(max = 560.dp), verticalArrangement = Arrangement.spacedBy(ConsoleSpace.gap)) {
            // Login values must reach the server exactly as entered, without IME correction.
            TextField(server, { server = it }, "服务器地址（HTTPS）", "server",
                keyboardOptions = KeyboardOptions(capitalization = KeyboardCapitalization.None,
                    autoCorrect = false, keyboardType = KeyboardType.Uri))
            TextField(username, { username = it }, "账号", "username",
                keyboardOptions = KeyboardOptions(capitalization = KeyboardCapitalization.None,
                    autoCorrect = false, keyboardType = KeyboardType.Password))
            OutlinedTextField(password, { password = it }, label = { Text("密码") },
                visualTransformation = PasswordVisualTransformation(), singleLine = true,
                keyboardOptions = KeyboardOptions(capitalization = KeyboardCapitalization.None,
                    autoCorrect = false, keyboardType = KeyboardType.Password),
                modifier = Modifier.fillMaxWidth().testTag("password"))
            Button(onClick = {
                val secret = password.toCharArray(); password = ""
                actions.login(username.trim(), secret, state.settings.copy(serverUrl = server.trim()))
            }, enabled = !busy && username.isNotBlank() && password.isNotEmpty() && validServer(server),
                modifier = Modifier.heightIn(min = ConsoleSpace.touch).testTag("login")) { Text("登录并获取设备") }
        }
    }
}

internal fun validServer(value: String): Boolean = runCatching {
    java.net.URI(value.trim()).let { it.scheme == "https" && !it.host.isNullOrBlank() && it.userInfo == null && it.fragment == null }
}.getOrDefault(false)

@Composable
private fun DevicesScreen(state: AppUiState, busy: Boolean, actions: ConsoleActions, openSelected: () -> Unit) {
    Page("选择设备", "在线信息来自服务器；进入后以当前通道的状态新鲜度为准。") {
        OutlinedButton(onClick = actions::refresh, enabled = !busy, modifier = Modifier.heightIn(min = ConsoleSpace.touch)) { Text("刷新设备") }
        if (state.devices.isEmpty()) Text("暂无可管理设备，请刷新或检查账号权限。")
        state.devices.forEach { device ->
            OutlinedCard(Modifier.fillMaxWidth()) {
                Row(Modifier.fillMaxWidth().padding(ConsoleSpace.page), verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.spacedBy(ConsoleSpace.gap)) {
                    Column(Modifier.weight(1f)) {
                        Text(device.name, style = MaterialTheme.typography.titleMedium)
                        Text(device.id, fontFamily = FontFamily.Monospace, style = MaterialTheme.typography.bodySmall)
                        Text(if (device.online) "服务器：在线" else "服务器：离线")
                    }
                    Button(onClick = { if (state.selectedDeviceId == device.id) openSelected() else actions.select(device.id) }, enabled = !busy && device.online,
                        modifier = Modifier.heightIn(min = ConsoleSpace.touch).testTag("select-${device.id}")) { Text("进入设备") }
                }
            }
        }
    }
}

@OptIn(ExperimentalComposeUiApi::class)
@Composable
fun StatusScreen(state: AppUiState, traceVisible: Boolean = false, clearBusy: Boolean = false,
                 requestClear: () -> Unit = {}) {
    // This runs after a successful composition of this route, not after a display frame.
    SideEffect {
        val s = state.snapshot
        if (BuildConfig.DEBUG && traceVisible && state.session != null && s?.channel == Channel.DIRECT) runCatching {
            AppStatusTrace.process.composeCommitted(s.bootId, s.sequence, s.receivedAtMonotonicMs)
        }
    }
    Page("设备状态", "显示设备原始报告的有效值；缺失、陈旧和未知均保留来源。") {
        val snapshot = state.snapshot
        if (snapshot?.estopStateKnown == true && snapshot.estopLatched) {
            Surface(color = MaterialTheme.colorScheme.errorContainer, modifier = Modifier.fillMaxWidth()) {
                Column(Modifier.padding(ConsoleSpace.page), verticalArrangement = Arrangement.spacedBy(8.dp)) {
                    Text("急停锁存中", style = MaterialTheme.typography.headlineSmall,
                        modifier = Modifier.semantics { testTagsAsResourceId = true }.testTag("estop-latched"))
                    Text("锁存原因：${estopReasonsLabel(snapshot.estopReasons)}")
                    Text("状态：${freshnessLabel(state.freshness)} · ${channelLabel(snapshot.channel)}")
                    snapshot.estopClearBlockers.forEach { Text(estopClearBlockerLabel(it)) }
                    if (canShowEstopClear(state)) Button(onClick = requestClear, enabled = !clearBusy && canClearEstop(state),
                        modifier = Modifier.heightIn(min = ConsoleSpace.touch).semantics { testTagsAsResourceId = true }.testTag("estop-clear")) {
                        Text("解除急停锁存")
                    }
                }
            }
        } else Text(if (snapshot?.estopStateKnown == true) "急停锁存：未锁存" else "急停锁存：未知")
        if (snapshot == null) Text("尚未收到所选设备的状态，普通控制暂不可用。")
        else {
            Fact("状态有效性 / 时钟域", "${snapshot.validity ?: "未知"} / ${snapshot.clockDomain ?: "未知"}")
            Fact("启动标识 / 样本序号", "${snapshot.bootId ?: "未知"} / ${snapshot.sequence ?: "未知"}")
            snapshot.values.forEach { (name, value) -> Fact(name, value) }
            snapshot.targetStates.forEach { target ->
                OutlinedCard(Modifier.fillMaxWidth()) {
                    Column(Modifier.padding(ConsoleSpace.page)) {
                        Text(target.targetId, style = MaterialTheme.typography.titleMedium)
                        Fact("有效性 / 错误码", "${target.validity ?: "未知"} / ${target.errorCode ?: "未知"}")
                        if (target.measured.isEmpty()) Text("尚无实测反馈")
                        target.target.forEach { (key, value) ->
                            Fact("目标 · $key", if ("target.$key" in target.validFields) value else "未知（无有效标记）")
                        }
                        target.measured.forEach { (key, value) ->
                            Fact("反馈 · $key", if ("measured.$key" in target.validFields) value else "未知（无有效标记）")
                        }
                    }
                }
            }
        }
        if (state.commands.any { it.deviceId == state.selectedDeviceId }) {
            Text("命令记录", style = MaterialTheme.typography.titleMedium)
            CommandTimeline(state.commands.filter { it.deviceId == state.selectedDeviceId })
        }
        Text("设备声明能力", style = MaterialTheme.typography.titleMedium)
        if (snapshot?.targets.isNullOrEmpty()) Text("暂无已知目标能力")
        snapshot?.targets?.forEach { target -> CapabilityFacts(target) }
    }
}

@Composable
private fun CapabilityFacts(target: TargetCapability) {
    OutlinedCard(Modifier.fillMaxWidth()) {
        Column(Modifier.padding(ConsoleSpace.page), verticalArrangement = Arrangement.spacedBy(4.dp)) {
            Text("${target.targetId} · ${target.kind}", style = MaterialTheme.typography.titleMedium)
            Text(if (target.available) "可用 · ${target.reason}" else "不可用 · ${target.reason}")
            Text(target.commands.sorted().joinToString(" · "), fontFamily = FontFamily.Monospace)
            target.ranges.forEach { range -> Text("${range.parameter}: ${range.minText ?: range.minValue}–${range.maxText ?: range.maxValue} ${range.unit}") }
            Text("确认依据：${target.feedback.ifBlank { "未知" }}", style = MaterialTheme.typography.bodySmall)
        }
    }
}

@Composable
fun ControlScreen(state: AppUiState, busy: Boolean, send: (String, Map<String, String>) -> Unit,
                  requiredCommand: String? = null) {
    BoxWithConstraints(Modifier.fillMaxSize()) {
        if (maxWidth >= ConsoleSpace.wideBreakpoint) {
            Row(Modifier.fillMaxSize()) {
                Box(Modifier.weight(1f)) { ControlForm(state, busy, send, requiredCommand) }
                Box(Modifier.weight(1f)) { Page("命令记录", "ACK 与 RESULT 按收到顺序保留。") { CommandTimeline(state.commands.filter { it.deviceId == state.selectedDeviceId }) } }
            }
        } else {
            ControlForm(state, busy, send, requiredCommand, includeTimeline = true)
        }
    }
}

@Composable
private fun ControlForm(state: AppUiState, busy: Boolean, send: (String, Map<String, String>) -> Unit,
                        requiredCommand: String?, includeTimeline: Boolean = false) {
    Page("控制", "从设备声明的目标和范围选择演示命令。急停始终位于页首，不占用普通命令队列。") {
        if (!ordinaryControlAllowed(state)) Text(when {
            state.publicIdentity?.selfVerified != true -> "请先在设置中准备硬件签名密钥并核对授权指纹。"
            state.freshness != Freshness.FRESH -> "状态${freshnessLabel(state.freshness)}，普通控制已禁用。"
            else -> "当前账号或通道不可执行普通控制。"
        }, color = MaterialTheme.colorScheme.error, modifier = Modifier.testTag("control-disabled-reason"))
        val targets = state.snapshot?.targets.orEmpty().filter { target ->
            TargetControlPolicy.visibleCommands(target).any { (requiredCommand == null || it == requiredCommand) }
        }
        if (targets.isEmpty()) Text("设备尚未声明可演示的目标能力与参数范围。")
        targets.forEach { target ->
            OutlinedCard(Modifier.fillMaxWidth()) {
                Column(Modifier.padding(ConsoleSpace.page), verticalArrangement = Arrangement.spacedBy(ConsoleSpace.gap)) {
                    Text(target.targetId, style = MaterialTheme.typography.titleMedium)
                    Text("${target.kind} · ${target.reason} · ${if (target.available) "可用" else "不可用"}")
                    TargetControlPolicy.visibleCommands(target).filter { (requiredCommand == null || it == requiredCommand) }
                        .sorted().forEach { command ->
                            key(state.selectedDeviceId) { DynamicCommand(target, command, ordinaryControlAllowed(state) && !busy, send) }
                        }
                }
            }
        }
        if (includeTimeline) {
            HorizontalDivider()
            Text("命令记录", style = MaterialTheme.typography.titleMedium)
            CommandTimeline(state.commands.filter { it.deviceId == state.selectedDeviceId })
        }
    }
}

@Composable
fun DynamicCommand(target: TargetCapability, command: String, allowed: Boolean,
                   send: (String, Map<String, String>) -> Unit, signingOnly: Boolean = false) {
    if (command !in TargetControlPolicy.visibleCommands(target)) return
    if (command == "lift.set_position") {
        LiftPositionCommand(target, allowed && (signingOnly || target.available), send, signingOnly)
        return
    }
    if (command == "relay.set_channel") {
        RelayChannelCommand(target, allowed && (signingOnly || target.available), send, signingOnly)
        return
    }
    val parameter = if (command == "thruster.set_output") "output_percent" else "speed_mps"
    val range = target.ranges.find { it.parameter == parameter }
    var value by rememberSaveable(target.targetId, command) { mutableStateOf("") }
    var direction by rememberSaveable(target.targetId, command) { mutableStateOf("up") }
    Text(command, fontFamily = FontFamily.Monospace, style = MaterialTheme.typography.labelLarge)
    if (range == null || !range.minValue.isFinite() || !range.maxValue.isFinite()) {
        Text("参数范围未知，无法构造此命令。")
        return
    }
    val minText = range.minText ?: range.minValue.toString()
    val maxText = range.maxText ?: range.maxValue.toString()
    Text("允许范围 $minText–$maxText ${range.unit}")
    TextField(value, { value = it }, parameter, "value-${target.targetId}-$command", numeric = true)
    if (command == "climb.set_velocity") Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
        FilterChip(direction == "up", { direction = "up" }, label = { Text("向上") }, modifier = Modifier.heightIn(min = ConsoleSpace.touch))
        FilterChip(direction == "down", { direction = "down" }, label = { Text("向下") }, modifier = Modifier.heightIn(min = ConsoleSpace.touch))
    }
    val valid = valueInRange(value, minText, maxText) &&
        (command != "thruster.set_output" || valueInRange(value, "0", "100")) &&
        value.toBigDecimalOrNull()?.signum()?.let { it >= 0 } == true
    Button(onClick = {
        val params = mutableMapOf("target_id" to target.targetId, parameter to value)
        if (command == "climb.set_velocity") params["direction"] = direction
        send(command, params)
    }, enabled = allowed && (signingOnly || target.available) && valid,
        modifier = Modifier.heightIn(min = ConsoleSpace.touch).testTag("send-${target.targetId}-$command")) {
        Text(if (signingOnly) "签名但不发送" else "发送演示命令")
    }
}

@Composable
private fun ControlDropdown(label: String, selected: String, options: List<Pair<String, String>>,
                            enabledOptions: Set<String>, tag: String, select: (String) -> Unit) {
    var expanded by remember { mutableStateOf(false) }
    Box {
        OutlinedButton(onClick = { expanded = true }, modifier = Modifier.heightIn(min = ConsoleSpace.touch).testTag(tag)) {
            Text("$label：${options.firstOrNull { it.first == selected }?.second ?: "请选择"}")
        }
        DropdownMenu(expanded = expanded, onDismissRequest = { expanded = false }) {
            options.forEach { (value, text) ->
                DropdownMenuItem(text = { Text(text) }, enabled = value in enabledOptions,
                    modifier = Modifier.testTag("$tag-$value"),
                    onClick = { select(value); expanded = false })
            }
        }
    }
}

@Composable
private fun LiftPositionCommand(target: TargetCapability, allowed: Boolean,
                                send: (String, Map<String, String>) -> Unit, signingOnly: Boolean) {
    val command = "lift.set_position"
    val ranges = TargetControlPolicy.positionRanges(target)
    var unit by rememberSaveable(target.targetId, ranges) { mutableStateOf(ranges.keys.firstOrNull().orEmpty()) }
    var position by rememberSaveable(target.targetId, unit) { mutableStateOf("") }
    val range = ranges[unit] ?: return
    Text(command, fontFamily = FontFamily.Monospace, style = MaterialTheme.typography.labelLarge)
    ControlDropdown("单位", unit, listOf("mm" to "mm", "deg" to "度"), ranges.keys,
        "unit-${target.targetId}") { unit = it }
    val minText = range.minText ?: range.minValue.toString()
    val maxText = range.maxText ?: range.maxValue.toString()
    Text("允许范围 $minText–$maxText ${if (unit == "deg") "度" else "mm"}")
    TextField(position, { position = it }, "目标位置", "value-${target.targetId}-$command", numeric = true)
    Button(onClick = { send(command, mapOf("target_id" to target.targetId, "position" to position, "unit" to unit)) },
        enabled = allowed && position.toDoubleOrNull()?.isFinite() == true && valueInRange(position, minText, maxText),
        modifier = Modifier.heightIn(min = ConsoleSpace.touch).testTag("send-${target.targetId}-$command")) {
        Text(if (signingOnly) "签名但不发送" else "发送位置命令")
    }
}

@Composable
private fun RelayChannelCommand(target: TargetCapability, allowed: Boolean,
                                send: (String, Map<String, String>) -> Unit, signingOnly: Boolean) {
    val command = "relay.set_channel"
    val channels = TargetControlPolicy.relayChannels(target)
    if (channels.isEmpty()) return
    var channel by rememberSaveable(target.targetId, channels) { mutableStateOf(channels.first().toString()) }
    var enabled by rememberSaveable(target.targetId) { mutableStateOf(false) }
    Text(command, fontFamily = FontFamily.Monospace, style = MaterialTheme.typography.labelLarge)
    val brush = target.targetId == "brush.main"
    val channelLabels = channels.map {
        val label = if (brush) when (it) {
            RcChannels.BRUSH_FORWARD_CHANNEL -> "正转组（3＋5）"
            RcChannels.BRUSH_REVERSE_CHANNEL -> "反转组（4＋6）"
            else -> "通道 $it"
        } else "通道 $it"
        it.toString() to label
    }
    ControlDropdown(if (brush) "方向组" else "通道", channel, channelLabels,
        channels.map { it.toString() }.toSet(), "channel-${target.targetId}") { channel = it }
    Row(verticalAlignment = Alignment.CenterVertically) {
        Text(if (brush) "吸合整组" else "开启")
        Switch(enabled, { enabled = it }, modifier = Modifier.testTag("enabled-${target.targetId}"))
    }
    Button(onClick = { send(command, mapOf("target_id" to target.targetId, "channel" to channel, "enabled" to enabled.toString())) },
        enabled = allowed && channel.toIntOrNull() in channels,
        modifier = Modifier.heightIn(min = ConsoleSpace.touch).testTag("send-${target.targetId}-$command")) {
        Text(if (signingOnly) "签名但不发送" else "发送通道命令")
    }
}

@Composable
fun CommandTimeline(records: List<CommandRecord>) {
    if (records.isEmpty()) Text("暂无命令记录")
    records.asReversed().forEach { record ->
        OutlinedCard(Modifier.fillMaxWidth().testTag("command-${record.commandId}")) {
            Column(Modifier.padding(ConsoleSpace.page), verticalArrangement = Arrangement.spacedBy(8.dp)) {
                Text(record.commandId, fontFamily = FontFamily.Monospace, style = MaterialTheme.typography.labelMedium)
                Text("${record.deviceId} · ${channelLabel(record.channel)}", style = MaterialTheme.typography.bodySmall)
                record.timeline.forEachIndexed { index, step ->
                    Column(Modifier.testTag("step-${record.commandId}-$index")) {
                        Text("${index + 1}. ${stepLabel(step)}", color = if (step.phase in setOf(CommandPhase.UNKNOWN, CommandPhase.FAILED))
                            MaterialTheme.colorScheme.error else MaterialTheme.colorScheme.onSurface)
                        step.message?.let { Text(it, style = MaterialTheme.typography.bodySmall) }
                        step.ack?.errorCode?.let { Text(it, fontFamily = FontFamily.Monospace) }
                        step.ack?.message?.let { Text(it) }
                        step.result?.let { result ->
                            Text("execution_state=${result.executionState ?: "未知"} · completion_basis=${result.completionBasis ?: "未知"}",
                                style = MaterialTheme.typography.bodySmall)
                            result.message?.let { Text(it) }
                            result.errorCode?.let { Text(it, fontFamily = FontFamily.Monospace) }
                        }
                    }
                }
            }
        }
    }
}

@Composable
fun TextField(value: String, change: (String) -> Unit, label: String, tag: String = label, numeric: Boolean = false,
    keyboardOptions: KeyboardOptions = KeyboardOptions(keyboardType = if (numeric) KeyboardType.Decimal else KeyboardType.Text)) {
    OutlinedTextField(value, change, label = { Text(label) }, singleLine = true,
        keyboardOptions = keyboardOptions,
        modifier = Modifier.fillMaxWidth().heightIn(min = ConsoleSpace.touch).testTag(tag))
}

@Composable
private fun SettingsScreen(state: AppUiState, feedback: UiFeedback, actions: ConsoleActions, debug: () -> Unit) {
    var server by rememberSaveable(state.settings) { mutableStateOf(state.settings.serverUrl) }
    var host by rememberSaveable(state.settings) { mutableStateOf(state.settings.directHost) }
    var port by rememberSaveable(state.settings) { mutableStateOf(state.settings.directPort?.toString() ?: "") }
    var timeout by rememberSaveable(state.settings) { mutableStateOf(state.settings.commandTimeoutMs.toString()) }
    var stale by rememberSaveable(state.settings) { mutableStateOf(state.settings.staleAfterMs.toString()) }
    var heartbeat by rememberSaveable(state.settings) { mutableStateOf(state.settings.heartbeatIntervalMs.toString()) }
    var heartbeatTimeout by rememberSaveable(state.settings) { mutableStateOf(state.settings.heartbeatTimeoutMs.toString()) }
    var connectTimeout by rememberSaveable(state.settings) { mutableStateOf(state.settings.connectTimeoutMs.toString()) }
    var taps by remember { mutableIntStateOf(0) }
    Page("设置") {
        Column(Modifier.widthIn(max = 640.dp), verticalArrangement = Arrangement.spacedBy(ConsoleSpace.gap)) {
            Text("连接", style = MaterialTheme.typography.titleMedium)
            TextField(server, { server = it }, "服务器地址（HTTPS）", "settings-server")
            TextField(host, { host = it }, "设备直连主机", "settings-host")
            TextField(port, { port = it }, "设备直连端口", "settings-port", true)
            TextField(timeout, { timeout = it }, "命令超时（毫秒）", "settings-timeout", true)
            TextField(stale, { stale = it }, "状态陈旧阈值（毫秒）", "settings-stale", true)
            TextField(heartbeat, { heartbeat = it }, "心跳间隔（毫秒）", "settings-heartbeat", true)
            TextField(heartbeatTimeout, { heartbeatTimeout = it }, "心跳超时（毫秒）", "settings-heartbeat-timeout", true)
            TextField(connectTimeout, { connectTimeout = it }, "连接超时（毫秒）", "settings-connect-timeout", true)
            val valid = validServer(server) && (port.isBlank() || port.toIntOrNull() in 1..65535) &&
                timeout.toLongOrNull()?.let { it in 1..4294967295L } == true && stale.toLongOrNull()?.let { it in 1..600000 } == true &&
                heartbeat.toLongOrNull()?.let { it in 1..60000 } == true &&
                heartbeatTimeout.toLongOrNull()?.let { it <= 600000 && it > (heartbeat.toLongOrNull() ?: Long.MAX_VALUE) } == true &&
                connectTimeout.toLongOrNull()?.let { it in 1..120000 } == true
            Button(onClick = { actions.save(state.settings.copy(serverUrl = server.trim(), directHost = host.trim(), directPort = port.toIntOrNull(),
                    commandTimeoutMs = timeout.toLong(), staleAfterMs = stale.toLong(), heartbeatIntervalMs = heartbeat.toLong(),
                    heartbeatTimeoutMs = heartbeatTimeout.toLong(), connectTimeoutMs = connectTimeout.toLong())) },
                enabled = valid && !feedback.busy, modifier = Modifier.heightIn(min = ConsoleSpace.touch)) { Text("保存连接设置") }
            HorizontalDivider()
            Text("签名身份", style = MaterialTheme.typography.titleMedium)
            Fact("算法", "ECDSA P-256 / SHA-256 / DER")
            Fact("公开指纹 key_id", state.publicIdentity?.keyId)
            Fact("硬件保护级别", state.publicIdentity?.securityLevel)
            Fact("本机签名自检", state.publicIdentity?.let { if (it.selfVerified) "已通过" else "未通过" })
            Fact("签名策略", state.publicIdentity?.let { if (it.signingPolicy == "DEVICE_BOUND_NO_ATTESTATION_V1")
                "已授权本机无证明链例外" else "严格证明链要求" })
            Fact("证书与证明", state.publicIdentity?.let { if (it.signingPolicy == "DEVICE_BOUND_NO_ATTESTATION_V1")
                "${it.attestationChainBase64.size} 张证书；仅公钥证书，不构成硬件证明" else
                "${it.attestationChainBase64.size} 张证书；证明链尚须独立验证" })
            Text("公钥须人工核对指纹后经 SSH 预置到设备。服务器副本不构成设备授权。")
            Button(onClick = actions::prepareKey, enabled = !feedback.busy && state.publicIdentity == null,
                modifier = Modifier.heightIn(min = ConsoleSpace.touch)) { Text("准备硬件签名密钥") }
            OutlinedButton(onClick = actions::exportIdentity, enabled = state.publicIdentity != null && !feedback.busy,
                modifier = Modifier.heightIn(min = ConsoleSpace.touch)) { Text("导出公开身份与证明状态") }
            feedback.exportText?.let { PublicExport(it) }
            HorizontalDivider()
            TextButton(onClick = {
                taps++
                if (taps >= 7 && BuildConfig.DEBUG && state.session?.role in setOf("admin", "superadmin")) actions.unlockDebug()
            }, modifier = Modifier.heightIn(min = ConsoleSpace.touch).testTag("about")) { Text("关于 · km3 ${BuildConfig.VERSION_NAME}") }
            if (BuildConfig.DEBUG && feedback.debugEnabled && state.session?.role in setOf("admin", "superadmin")) {
                OutlinedButton(onClick = debug, modifier = Modifier.heightIn(min = ConsoleSpace.touch).testTag("open-debug")) { Text("诊断工具") }
            }
            TextButton(onClick = actions::logout, enabled = !feedback.busy, modifier = Modifier.heightIn(min = ConsoleSpace.touch)) { Text("退出登录") }
        }
    }
}

@OptIn(ExperimentalComposeUiApi::class)
@Composable
private fun DebugScreen(state: AppUiState, feedback: UiFeedback, actions: ConsoleActions) {
    var untrusted by remember { mutableStateOf(false) }
    Page("诊断工具", "仅生成公开测试 envelope。签名序号会持久递增，不向任何通道发送。") {
        var emergencyTrace by remember { mutableStateOf(AppEmergencyStopTrace.process.publicText()) }
        Text("急停按下到路径 A 写出", style = MaterialTheme.typography.titleMedium)
        Text("从按钮回调开始，包含两次 TEE 签名、序号持久化与调度，直到 OutputStream.write + flush 成功；不表示设备已停止。仅保留最近 32 次公开测量。")
        OutlinedButton(onClick = { emergencyTrace = AppEmergencyStopTrace.process.publicText() },
            modifier = Modifier.heightIn(min = ConsoleSpace.touch).testTag("estop-trace-refresh")) { Text("刷新急停测量") }
        Text(emergencyTrace, fontFamily = FontFamily.Monospace,
            modifier = Modifier.semantics { testTagsAsResourceId = true }.testTag("estop-trace-public"))
        HorizontalDivider()
        Text("路径 A 状态刷新观测", style = MaterialTheme.typography.titleMedium)
        Text("开始后切换到状态页采集，返回此页结束。仅记录公开启动标识、序号与 App 单调时间；B 不计量。Compose 提交观测不等于屏幕帧显示。")
        Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            OutlinedButton(onClick = actions::beginStatusTrace, enabled = !feedback.busy,
                modifier = Modifier.heightIn(min = ConsoleSpace.touch).semantics { testTagsAsResourceId = true }.testTag("status-trace-begin")) { Text("开始观测") }
            OutlinedButton(onClick = actions::endStatusTrace, enabled = !feedback.busy,
                modifier = Modifier.heightIn(min = ConsoleSpace.touch).semantics { testTagsAsResourceId = true }.testTag("status-trace-end")) { Text("结束观测") }
            OutlinedButton(onClick = actions::exportStatusTrace, enabled = !feedback.busy,
                modifier = Modifier.heightIn(min = ConsoleSpace.touch).semantics { testTagsAsResourceId = true }.testTag("status-trace-export")) { Text("显示公开追踪") }
        }
        feedback.statusTraceText?.let { text ->
            // Inline only: deliberately separate from PublicExport and its external share action.
            Text("KM3_STATUS_TRACE056_BEGIN\n$text\nKM3_STATUS_TRACE056_END",
                fontFamily = FontFamily.Monospace, style = MaterialTheme.typography.bodySmall,
                modifier = Modifier.semantics { testTagsAsResourceId = true }.testTag("status-trace-public-json"))
        }
        HorizontalDivider()
        Fact("当前通道", channelLabel(state.channel))
        Fact("设备 / 状态", "${state.selectedDeviceId ?: "未知"} / ${freshnessLabel(state.freshness)}")
        Fact("协议能力", state.capabilities.sorted().joinToString())
        Row(verticalAlignment = Alignment.CenterVertically) {
            Checkbox(untrusted, { untrusted = it })
            Text("未预置测试密钥（禁止预置）")
        }
        state.snapshot?.targets.orEmpty().forEach { target ->
            target.commands.filter { it in setOf("thruster.set_output", "climb.set_velocity") }.forEach { command ->
                key(state.selectedDeviceId) { DynamicCommand(target, command, !feedback.busy && state.publicIdentity?.selfVerified == true, { type, params -> actions.signOnly(type, params, untrusted) }, true) }
            }
        }
        feedback.exportText?.let { PublicExport(it) }
        HorizontalDivider()
        Text("状态原始 payload", style = MaterialTheme.typography.titleMedium)
        SelectionContainer { Text(state.snapshot?.rawPayload ?: "暂无状态", fontFamily = FontFamily.Monospace) }
    }
}

@Composable
private fun PublicExport(value: String) {
    val context = LocalContext.current
    OutlinedButton(onClick = {
        context.startActivity(Intent.createChooser(Intent(Intent.ACTION_SEND).apply {
            type = "application/json"; putExtra(Intent.EXTRA_TEXT, value)
        }, "导出公开数据"))
    }, modifier = Modifier.heightIn(min = ConsoleSpace.touch)) { Text("分享公开数据") }
    SelectionContainer { Text(value, fontFamily = FontFamily.Monospace, style = MaterialTheme.typography.bodySmall) }
}
