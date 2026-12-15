> 当前更新：已按main后续只读SSH gate完成现场metadata采集，并交付005绑定的实际backend；全部上传/RT运行/配置和服务修改gate仍关闭。当前审查对象、精确SHA、site receipt、执行与回滚细节见 [BACKEND-REVIEW.md](BACKEND-REVIEW.md)。下面保留最初004纯本地准备阶段的历史说明；其中004漂移与未绑定backend状态不代表当前005准备状态。

# C6-runtime-001：本地三阶段事务准备（等待现场 gate）

本目录只做本地准备，未连接 SSH/ADB、未上传、未 stage、未启动设备 ELF、未调用真实 systemctl。
`prepare.py` 默认只读取本地冻结输入并输出核对结果，没有执行、SSH 或 stage 参数；`OfflineTransaction` 只能运行在本测试专用临时目录。这里没有可直接对真板执行的 backend。
必须先由 main 单独开放现场只读 gate，再填完整 [现场 receipt 模板](site-receipt.template.json)、冻结精确现场计划，由 main 审核后另发执行 gate。当前现场选设备后再次出现密码框，B/C 发送为 0；有效服务器 session 本身不能证明设备页/会话路由可用。这是三阶段在线观察的前置问题，不能用离线界面作 C6 阴性证据。

## 固定输入与版本边界

- 当前只读候选是 `/tmp/km3-mainframework-release-artifacts/m6-c6-004`，其 RT 继承 003，SHA `3d2d5d3767b2bafeac540ecbda2d2a593f504e00b7f3b76603c4402a32c465cf`。
- 主 APK SHA `2aa11e9fe0921b8dca03ee4769cef1a4318e199367be2418fd2e940d52e86afa`；测试 APK SHA `e2d279ec4d64671e3fc987a82c2d3fc9bbef0600618f082a2ef6bbf2ede36026`。已装 App 保留数据/Keystore/计数器，本方案没有重新安装、清数据、重新注册或信任写入步骤。
- 固定 patch SHA `9a60a22b96df5e70add174bce1f1703789d28f6476140443da5bb6b37f65ec8d`；唯一 `add /instances/-`。实例 ID 3、runtime `c6.probe`、inventory `m6.c6.probe`、model `mock_c6_probe`、bus `m5-software`、address 3、max_percent 60、max_climb_speed_mps 0、stop_policy_approved=true、max_age_ms 1000、completion_basis `feedback_reached`。
- 004 冻结 193 source=180 公共+13 C6。历史174公共中169未变、5个Android公共source已随input004变化。旧文档174未变的结论属于其历史轮次，不能用来描述当前历史差异。
- 默认 dryrun 同时逐项检查工作树与193项冻结source。存在漂移则输出精确路径/前后SHA并 rc=2，拒绝把工作树当004当前运行基线；不修改004，不自行冻结005。
- 父任务给定的板身份、旧 RT/core/trust SHA 和 PID 只放在 receipt 的 `expected_prior_facts_require_refresh`，不是本 worker 的现场实测。运行时 model/effort/input_tokens 全部 unknown；父派工给定 fresh 输入估计12K不是实测。

最终 [dryrun-003](frozen-dryrun-003.stdout) 的冻结包221条checksum全部一致，但工作树相对004漂移如下，命令因此正确返回rc=2。此前dryrun-002的193项仍一致；这两份记录属于不同时间点。本 worker没有回退或覆盖并行修改。main决定是否新冻结005前，004只作为不可变历史输入，不能宣称它对应新工作树与随后App运行链。

| 工作树路径 | 004 SHA | 最后本地检查SHA |
| --- | --- | --- |
| `android/app/src/androidTest/java/com/km3/console/ui/ConsoleNavigationTest.kt` | `212aabdef6e35f051d9e301c6746e304fdb890f1d7daf6145c2c47e1117d0c5d` | `82aff7f2f367122d0fe72e3b012f5be7ff6778130280091a644ae3b951eec30f` |
| `android/app/src/main/java/com/km3/console/ui/ConsoleApp.kt` | `e1369da21329c40b80a50aa390ceed264b13a6c50aecb02f695df6d0892b8918` | `1c14664e046ff7f9186a7e0d018ad13bf4ace138f82c6a6906478248407f679c` |

## 源码上的校验/停止/boot依据

均使用冻结004副本，不用工作树自动替代。精确SHA、摘录和行号见 [source-review.json](source-review.json)。

- `device/src/apps/rt-controller/main.cpp:305-369` 只加载/校验配置、建立内存桥、发布内存参数；`--validate-config-only` 在366-369返回。`SocketCanDevice::Open` 从386才发生，Boundary线程从405才创建。校验命令绝不带 `--enable-sync`。
- `LoadConfigFile` 只用ifstream读取指定配置。ValidateDriverConfig会对绝对端点路径做 `weakly_canonical` 文件系统元数据查询；这不等于打开总线。RtBridge构造仅初始化内存SafetyMonitor。故可审结论是**此校验路径不打开总线、不创建控制线程、不发送帧**，不是“完全不触碰任何文件系统元数据”。
- `RuntimePipeline::Shutdown` 调 `StopAll(StopReason::Shutdown)`。RT停止会对每个已配置实例执行内部Stop；必须先证实所有实例都是SoftwareDriver且无在途控制，因此只能称“软件mock内部停止”，不能称“零内部动作”。
- 旧通用core `ConsumeState`在`SetStatus`接受后复制整个报告；`PublishStatus`复制全部status。`SetStatus`在新boot被接收时退休旧boot，拒绝退休boot回流。同boot序号必须增长。此为源码分析，不是当前旧core ELF转发C6的现场证明。

## 只读 gate 开放后的最小现场字段

当前不运行本节命令。main先取得读门，再对明确目标使用已有strict SSH通道。不要读取私钥、密码、token、`/proc/*/environ`或递归dump `/etc/km3`。配置原始字节只能进入私密备份；公开记录只输出允许字段与SHA。

1. 读取 `/proc/device-tree/serial-number`（无此文件才用 `/sys/firmware/devicetree/base/serial-number`）、`/proc/sys/kernel/random/boot_id`、`uname -m`。必须与receipt批准身份完全一致。
2. 对四个服务做 `systemctl show <unit> --no-pager --property=...`。字段至少包括 `Id,LoadState,ActiveState,SubState,UnitFileState,MainPID,FragmentPath,DropInPaths,ExecStart,ExecStartPre,ExecStartPost,ExecStop,ExecStopPost,User,Group,WorkingDirectory,RootDirectory,Restart,RestartUSec,TimeoutStopUSec,KillMode,Requires,Wants,Requisite,BindsTo,PartOf,ConsistsOf,BoundBy,Before,After,OnFailure,OnSuccess,FailureAction,SuccessAction,StartLimitAction,PropagatesStopTo,StopPropagatedFrom,Triggers,TriggeredBy,RequiresMountsFor,ReadWritePaths,InaccessiblePaths,ProtectSystem`。保存实际fragment/dropin的hash与metadata，审核有效启动/停止钩子，不读取Environment的值。systemd版本不支持的传播字段需用实际unit语义补足，不能把空输出当自动安全。
3. `systemctl list-dependencies --all --reverse km3-rt-controller.service` 及正向依赖；递归审核传播依赖。RT stop/start如会传播到非RT，或ExecStop钩子会调用硬件/其他服务，则拒绝当前方案。`Wants=km3-can`意味着start可能拉起该服务：只有其仍active/exited且整个执行期间状态未变才可继续。
4. 记录实际`current`原始readlink字符串及lstat、解析后的唯一release目录、release完整文件枚举/sha/uid/gid/mode/mtime_ns/xattrs与manifest schema；记录所有必要动态库/metadata。现场有符号链接、硬链接、特殊文件、嵌套挂载、签名manifest或未枚举文件时，现有本地clone严格拒绝，回main补足准确适配，不现场猜测。
5. 实际ExecStart中的config路径、原始SHA、lstat（dev/ino）、uid/gid/mode/xattrs；JSON严拒重复key/NaN。实际顶层`bus.mock`中必须唯一`m5-software / software:m5 / software`；instances恰有原1/thruster.left/mock_thruster与2/climb.main/mock_climber，均绑定同software总线；`network.sync_enabled is False`，绝不拿`sync_period_us`作bool。其余physical映射保持原样但无实例绑定。
6. 只读确定**公用信任文件**的实际配置路径、SHA、metadata和公钥条目数；不读取device私钥。非RT core/video/can的PID+`/proc/PID/stat` starttime、`/proc/PID/exe` readlink+SHA，防PID复用；RT同样记录。can是oneshot PID0 active/exited时按unit状态记录，不打开不存在的PID0文件。
7. 两原targets均在线、VALIDITY_VALID、新鲜；无pending命令、控制intent、未确认Stop/Shutdown或非终态票据。确认同App/设备页/session正常，记录report/targets的boot/seq/采样域。系统空闲与配置/current独占写者维护窗口须明确；已有部署lock协议需核对，不能默认新建一个lock能约束其他写者。
8. 读取can0/can1 `statistics/tx_packets`，前后都要求保持0；不执行`ip link`写操作，不启动任何CAN工具。该计数仅证明接口TX观察值，没有替代软件驱动/打开端点检查。

## 精确现场执行计划（待补现场值，当前不可直接运行）

只允许main审定的一个完整新release。不得调用现有`deploy_board_remote.py --activate`或`deploy_device.sh`，不改其白名单，不换units，不daemon-reload、不enable、不重启core/video/can/server。

执行gate至少固定：receipt SHA、unit/依赖审核SHA、config原SHA与metadata、旧current原字符串与release树SHA、候选RT SHA、新release唯一绝对路径、stage/backup绝对路径与ownership、验证命令argv、操作超时、stage2/3证据要求、最终还原策略及独占窗口。

| 顺序 | 精确动作 | 失败处理/继续条件 |
| --- | --- | --- |
| P0 | 所有read-only事实刷新，取得共同独占锁和写者冻结窗口，核对OS boot未变，记录每步receipt/journal | 任一变化则未stop前停止，不部署 |
| P1 | 独占创建备份目录root:root0700；原config按原始字节保存0600并保存metadata；禁止放在公开证据目录 | SHA/owner/mode验证，备份不覆盖旧文件 |
| P2 | 在release同fs创建root:km3 0750公共stage；candidate root:km3 0640。完整复制旧release所有文件/metadata至新唯一目录，只替换RT；派生manifest更新version、RT项与来源说明，旧release不改 | 其余文件/metadata逐项相同；manifest不是业务payload，但必需更新；禁止只放一个RT导致current缺core/video/库 |
| P3 | 核实RT ELF AArch64+冻结SHA，再对可信ELF执行有超时的`ldd`，依赖全部找到；用真实RT用户/组运行`<newRT> --config <candidate> --require-config --validate-config-only`，不加enable-sync | 依赖和校验rc=0、stdout包含no threads or hardware opened；不把未知ELF交给ldd；此步先于RT停止 |
| P4 | 刷新config/current/旧树/新树/trust/unit/nonRT-PID+starttime+ELF/空闲/mock/SYNC/TX；确认同fs和磁盘空间 | 任何不同都不stop |
| T1 | journal持久化before-stop；`systemctl stop <实际RT unit>`，确认inactive且MainPID0和原PID确已结束，记录内部mock Stop事实 | stop失败可能已停止，必须现场确定，不能按非零rc推断原进程仍在 |
| T2 | config前置身份+SHA+metadata核对；同目录创建candidate临时文件，保留原uid/gid/mode/xattrs，fsync后原子rename替换并fsync目录；记录已完成阶段及写入后identity | config/current不是联合原子；未切current时RT保持停止 |
| T3 | 再核protected事实/config为本次candidate；同目录创建新link，以原子rename把current切到新完整release，fsync父目录；记录本次link identity | 只能替换事先核对的current；新link目标严格在批准release根内 |
| T4 | 核对全部事实；`systemctl start <实际RT unit>`，有界等待新PID、预期RT ELF、active、无重启循环 | start失败可能已运行，回退前先确认/停止本次RT；不自动`reset-failed`扩大操作 |
| T5 | 在同App中取得第②阶段新鲜数据；核core/video PID+starttime+ELF及trust/unit不变、can状态/TX未变 | App/core旧缓存必须被新RT boot且递增seq替代。只看到导航不算完成 |
| T6 | main推荐采用最终原RT策略：只在现config仍完整等于原JSON+精确C6且字节SHA为本次candidate、current仍本次link时，stop RT；先恢复旧current，再按原始备份字节恢复config，保留原metadata；仅start RT | 两次替换各自日志/guard；restore全过程RT停止；非RT完全保留 |
| T7 | 第③阶段新boot/两既有targets持续新鲜，无c6 target/导航，原config原始SHA恢复、运行RT原ELF及current原字符串恢复 | 不得用掉线、密码框、targets全空、stale或旧缓存作为消失证明 |

真实文件操作应复用/审查本目录文件守卫，现场backend仍待实际路径/身份/服务语义绑定；本地模型的FakeRT不能作为真实`systemctl`/ldd/validator/运行健康性验收。

## 三阶段证据规则

| 阶段 | 冻结状态 | 必须共同成立的在线事实 |
| --- | --- | --- |
| ① | 原RT+原config、同一已装APK | 设备页正常；两原targets新鲜有效、同boot序号/采样递增；无c6.probe与c6_probe；导航无C6。留至少两个不同序号的原始状态+界面截图/层级 |
| ② | 候选RT+唯一追加实例、同APK | 新RT boot不同于①；同boot至少连续两次序号严格增长/采样时间推进；c6.probe/kind=c6_probe/reason=mock/available=true；VALIDITY_VALID；device_monotonic域、报告与target均新鲜；有效字段含目标和模拟反馈；页面真实显示boot/seq/采样/有效值且出现C6导航 |
| ③ | 推荐同时恢复原RT/current+原始config | boot再次更新；两原targets新鲜有效并递增，c6 target与导航消失；如果停留C6页面，则观察导航自动回状态；config原始SHA、current和运行RT ELF均恢复 |

**不发送任何C6控制命令。** SoftwareDriver默认的有效模拟反馈就是可用的观察值；不为造非零数据发送37.25%等命令。页面没有发送按钮。导航根据requiredCapabilities动态出现只证明声明，必须单独取得available/validity/新鲜/数据证据。新boot可从1开始，不得跨boot要求seq连续；core新boot接受后的旧boot不得回流。

每阶段记录实际命令/rc、原始只读状态、时间与截图。时间采用设备monotonic域比较target与report；App到达新鲜度单独验证，不能拿Android wall clock减设备monotonic。target阈值1000ms，现有core状态间隔1000ms，观察必须以实际新鲜报告采样，不能恰在阈值外将离线假阴性当移除。

## 回滚与并发边界

本地模型已验证阶段性逆向恢复：未stop失败不变运行态；stop已发生但未写配置时核对原状态后仅start RT；只改config则仅恢复本次config；current也已切则先恢复本次current再恢复本次config。若已尝试start，新RT运行态可能不确定，先仅stop RT并确认，再恢复路径。回退后运行ELF/boot/两原targets仍需现场验收。

每次反向恢复都要求当前文件/链接仍等于本事务记录的写入后identity+SHA+metadata。发现他人合法config/current变化时，不覆写该路径，其他仍归本事务所有的更改可独立反向恢复；不猜改信任/units，不在未知配置下start RT，交main审查。trust/unit/非RT身份变化也必须停止后续启动并保留现场，不能回滚他人信任变更。

POSIX的“检查后rename”不提供不受约束写者之间的原子compare-and-swap；程序内二次检查不能消除最后检查与rename之间的竞态。因此现场必须有共同独占锁+明确无其他writer窗口。`OfflineTransaction`的日志是失败诊断模型，不具备kill/power-loss恢复能力；真实backend必须把before/after阶段、备份引用和写入后identity持久化，崩溃后先只读取证核对，禁止盲重放。

推荐第③阶段同时恢复原RT/current和原始config：全程只有两次RT重启，且结束版本一致。如果main选择第③阶段先保留候选RT、只移除配置，则完整证明③以后仍需第3次RT重启恢复原current，另验新boot及原ELF；不得声称“恢复原发布版本”而仍运行候选RT。

## 本地验证与清理

原始命令/rc/stdout/stderr保存在本目录，不重跑全工程旧检查。`python3 -B prepare.py`默认只读；`python3 -B test_local.py`使用真实临时文件系统、注入FakeRT操作，不运行设备ELF或真实服务。结果与代码SHA见 [verification.json](verification.json)。第一次校验/测试均rc=0；后续修改后重新跑的记录独立保留。一次探索性读取把源码目录`rt-control`误写为`rt_control`，rc=2；保留 [原始错误](exploratory-path-read-001.stderr)，随后读正确冻结路径并核对source SHA，没有修改输入。

局部失败注入覆盖：校验失败不stop；stop返回失败、config写后、current切后、start错误、health错误各边界还原；并发config在stop后/本次写后保留；并发current保留且本次config还原；并发trust保留并阻断重启；candidate的core被改则stop前拒绝；typed JSON差异、实例冲突、重复key/NaN、缺文件、符号链接逃逸、硬链接、目标release已存在均拒绝。成功路径核对原config字节/metadata与原link，以及原release整个树未变。

临时测试目录由TemporaryDirectory清理；没有远程会话或常驻子进程。保留本目录准备文档/代码/原始日志，未改既有生产源码、工具、公共Repository/core/server、旧证据或冻结候选，未访问harness，未commit/push。
