# M1 Android ConsoleModule 挂点

`ConsoleModule` 定义稳定且唯一的 `id`、中文 `title`、所需能力集合、稳定且唯一的 `route` 和 Compose `Content()`。实现类负责自己的内容；接口不预设网络、控制上下文或 Repository 模型。

模块实现可在自身模块中使用现有 Hilt 的单例组件注册，例如（类名、路由和能力应由具体模块定义）：

```kotlin
class ExampleModule @Inject constructor() : ConsoleModule {
    override val id = "example"
    override val title = "示例"
    override val requiredCapabilities = emptySet<String>()
    override val route = "example"
    @Composable override fun Content() { /* 模块内容 */ }
}

@Module
@InstallIn(SingletonComponent::class)
abstract class ExampleBindings {
    @Binds @IntoSet
    abstract fun bindExample(module: ExampleModule): ConsoleModule
}
```

片段需导入 `javax.inject.Inject`、`dagger.Binds`、`dagger.Module`、`dagger.hilt.InstallIn`、`dagger.hilt.components.SingletonComponent`、`dagger.multibindings.IntoSet`、`androidx.compose.runtime.Composable` 及本接口。应用尚无注册模块时，消费方可用 Hilt `@Multibinds` 声明空集合。

M4 接入时，将 Hilt 注入的 `Set<ConsoleModule>` 与当前设备实际报告的能力传给 `selectConsoleModules`，再由 NavHost 使用返回结果。未知能力传空集合，只有不要求能力的模块可选；切换设备或能力失效时应清除旧能力。选择器先对所有注册项校验重复 id 和 route，冲突抛出带标识的 `IllegalArgumentException`，返回结果按 id 排序。能力字符串须来自未来冻结的设备契约，测试中的 `mock.thruster` 仅是 fixture。

本次只交付接口和纯选择逻辑，导航、示例功能及设备能力上报均未接入或运行。C6 新模块可在自己的实现及 Hilt 绑定中扩展，无需修改 Repository 公共源；实际数据与操作仍需后续契约和实现。

本次单元测试命令、退出码、原始日志与 XML 结果见 [测试证据](证据/M1/console-module/summary.txt)。
