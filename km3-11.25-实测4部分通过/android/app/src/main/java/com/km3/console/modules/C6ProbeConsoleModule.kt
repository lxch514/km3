package com.km3.console.modules

import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedCard
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.unit.dp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import com.km3.console.data.ConsoleRepository
import com.km3.console.data.TargetState
import com.km3.console.ui.freshnessLabel
import dagger.Binds
import dagger.Module
import dagger.hilt.InstallIn
import dagger.hilt.components.SingletonComponent
import dagger.multibindings.IntoSet
import javax.inject.Inject

/** Software probe destination discovered through the existing module set and device capability. */
class C6ProbeConsoleModule @Inject constructor(private val repository: ConsoleRepository) : ConsoleModule {
    override val id = "c6-probe"
    override val title = "C6 模拟探针"
    override val requiredCapabilities = setOf("c6_probe")
    override val route = "module/c6-probe"

    @Composable override fun Content() {
        val state by repository.state.collectAsStateWithLifecycle()
        val snapshot = state.snapshot
        val targets = snapshot?.targets.orEmpty().filter { it.kind == "c6_probe" }
        Column(verticalArrangement = Arrangement.spacedBy(12.dp), modifier = Modifier.fillMaxSize().verticalScroll(rememberScrollState()).padding(16.dp).testTag("c6-probe-page")) {
            Text(title, style = MaterialTheme.typography.titleLarge)
            Text("模拟数据 · 页面出现只表示设备声明了此能力。")
            Text("设备状态：${freshnessLabel(state.freshness)}")
            if (targets.isEmpty()) Text("当前设备未声明 C6 探针")
            targets.forEach { capability ->
                val sample = snapshot?.targetStates?.firstOrNull { it.targetId == capability.targetId }
                OutlinedCard(Modifier.fillMaxWidth()) {
                    Column(Modifier.padding(16.dp), verticalArrangement = Arrangement.spacedBy(4.dp)) {
                        Text("目标：${capability.targetId}", modifier = Modifier.testTag("c6-probe-target"))
                        Text("能力：${capability.kind}")
                        // Public reason carries the source (mock) on a normal runtime report;
                        // stop_unknown replaces it, so never invent a source in that case.
                        Text("上报来源 / 原因：${capability.reason.ifBlank { "未知" }}")
                        Text("能力可用：${if (capability.available) "是" else "否"}", modifier = Modifier.testTag("c6-probe-availability"))
                        Text("目标样本：${probeSampleFreshness(sample, snapshot?.sampleMonotonicUs)}")
                        Text("有效性：${sample?.validity ?: "未知"}")
                        Text("启动标识：${sample?.bootId ?: "未知"}")
                        Text("样本序号：${sample?.sequence ?: "未知"}", modifier = Modifier.testTag("c6-probe-sequence"))
                        Text("采样时间：${sample?.sampleMonotonicUs ?: "未知"} µs")
                        Text("新鲜度阈值：${sample?.maxAgeMs?.toString() ?: "未知"} ms")
                        Text("确认依据：${capability.feedback}")
                        if (sample == null) Text("尚无目标样本")
                        else {
                            probeValues("目标", "target", sample.target, sample)
                            probeValues("模拟反馈", "measured", sample.measured, sample)
                        }
                    }
                }
            }
        }
    }
}

/** Compare only timestamps in the same device monotonic domain. App arrival freshness is shown separately. */
internal fun probeSampleFreshness(sample: TargetState?, reportTime: String?): String {
    if (sample?.validity != "VALIDITY_VALID" || sample.clockDomain != "device_monotonic") return "未知或无效"
    val now = reportTime?.toULongOrNull() ?: return "未知"
    val sampled = sample.sampleMonotonicUs?.toULongOrNull() ?: return "未知"
    val limit = sample.maxAgeMs?.takeIf { it > 0 }?.toULong() ?: return "未知"
    if (sampled == 0uL || now < sampled) return "未知"
    val ageUs = now - sampled
    val age = ageUs / 1000uL
    val fresh = age < limit || (age == limit && ageUs % 1000uL == 0uL)
    return if (fresh) "新鲜（上报时 ${age} ms）" else "陈旧（上报时 ${age} ms）"
}

@Composable
private fun probeValues(label: String, prefix: String, values: Map<String, String>, sample: TargetState) {
    if (values.isEmpty()) Text("$label：暂无")
    values.toSortedMap().forEach { (key, value) ->
        Text("$label · $key：${if ("$prefix.$key" in sample.validFields) value else "未知（无有效标记）"}")
    }
}

@Module
@InstallIn(SingletonComponent::class)
abstract class C6ProbeConsoleBindings {
    @Binds @IntoSet
    abstract fun probe(module: C6ProbeConsoleModule): ConsoleModule
}
