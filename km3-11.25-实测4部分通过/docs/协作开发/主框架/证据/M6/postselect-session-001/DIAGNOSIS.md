# 选设备后空登录页：修前诊断记录 001

以下保留修前只读分析；授权扩围后的最终变更与验证见 REPORT.md。

该阶段只读结论：存在一条与现象吻合的导航图重建路径，尚未通过真实 Compose 运行复现，因此不能宣布真机根因，也不能宣布 WS 认证失效。

## 最小证据链

1. `ConsoleApp.kt` 的 `NavHost` 起点固定为 `login`；仅 `supported` 能力模块动态注册 destination。
2. `ExampleConsoleModule` 需要 `thruster.set_output`。选设备前能力为空，设备首个有效状态带入该能力后，图中新增 `module/output-example`。
3. 本机缓存 Navigation 2.7.7 字节码（本目录 `NavHost.javap.txt`）证明 NavHost 以 builder 作为 remember key；builder 捕获 supported 等状态变化时重建 graph。
4. `NavGraph.javap.txt` 的 equals 明确比较 nodes.size；新增 route 使图不等。
5. `NavController-setGraph.javap.txt` 中 setGraph 对不等图先 inclusive pop 原 graph，再 onGraphCreated，从 startDestination 进入。
6. `ConsoleApp.kt` 的 LaunchedEffect key 是 session、selectedDeviceId、allowedModuleRoutes、debugAllowed，不包含 current route。能力变更时 current 若仍是 status，逻辑给 destination=null；图重建随后 current=login 不会再次触发纠偏。因此可能留下“有效 session + 空登录页 + 无失效 notice”。

以上第 1–5 为源码/本地依赖实证，第 6 的完整 Compose 时序仍需公开渲染 fixture。不能把推导写为实机量测。

## 会话路径核对

- `selectDevice` 仅 invalidate/disconnect、持久化选择、清快照/能力、重新连接；无直接 writeBearer(null)。
- ServerLink expire 触发为已鉴权 REST 401、WebSocket 握手 401 或关闭 4001；普通关闭、重连、订阅权限 4002/环境 4003 不主动清票据。
- `runtime.cpp` Upgrade 对 Authorization 按值捕获；FrontendOpen/FrontendMessage 再 Authenticate，当前未见该段字符串寿命错误。
- 现场只读证据由主会话负责；有效服务端 session 不证明 App 本地票据仍在，但也不能据空登录页推断服务端 session 过期。
- Android 登录页“账号”输入也使用 KeyboardType.Password，故单个 password=true 标记只表明敏感输入节点，不是认证失败诊断。

## 修复边界与待办

没有修改生产源码。初始授权文件不含 ConsoleApp 与导航测试，已向主会话报告。

不能简单将 current 加入 effect key 后保持其余条件：已选设备时点击设备页会被 `(current == devices && selected != null)` 自动弹回 status，妨碍换设备。

候选最小方案是稳定注册全部已安装模块的 route，仍仅展示 supported 芯片，并在模块 destination 内按 allowed 判定是否渲染；能力失去时继续由现有 effect 转 status。该候选须主会话授权并以公开导航 fixture 验证，不能移除能力/认证保护。

## 操作与清理

仅本地读取公开源码、已缓存依赖字节码，保存本目录诊断证据。没有 ADB/SSH/真实网络、账号/私有存储/票据/密码读取，没有安装部署、设备动作、commit/push 或 harness 访问。没有启动持久进程。未生成运行时临时服务，当前无清理事项。
