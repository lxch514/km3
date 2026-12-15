# 正式 B→C 软件急停 003：默认关闭

仅准备 **一次真实 App 页首“急停 / ESTOP”点击**。本目录没有执行授权、设备结果或可复用的发送额度。正向 `formal-bc-positive-003` 的 1% 命令已完成，绝不重发。A 光纤路径由用户延期；本包只涉及 B→C 和两个软件 mock，不代表全路径验收。

入口：`python3 -B docs/协作开发/主框架/证据/M6/formal-bc-estop-003/runner.py`。默认只校验本地来源，调用设备数为零。实际操作必须由 root 审阅最终源码与 SHA 后，在本目录新建独立 gate，显式设置 `approved:true` 并给出短有效期、已有 public known_hosts 文件哈希、C6 恢复后确切 RT PID 和 IPC boot UUID。`root-gate.example.json` 始终 `approved:false`，不授予权限。

```sh
python3 -B docs/协作开发/主框架/证据/M6/formal-bc-estop-003/runner.py \
  --execute --gate /home/zakiu/km3/docs/协作开发/主框架/证据/M6/formal-bc-estop-003/root-gate.json \
  --gate-sha256 ROOT_REVIEWED_GATE_SHA256 \
  --known-hosts ROOT_APPROVED_EXISTING_PUBLIC_KNOWN_HOSTS_FILE \
  --attempt execute-once-003
```

gate 是本轮主会话的授权输入，runner 不签发 gate，也不根据超时自行刷新授权。外层有效期最多 360 秒；板/VPS 的新鲜实测结果在同一进程内固定派生，最早 preflight receipt 到唯一点击最多 30 秒，不需要夹入模型往返。所有实际调用前重新检查 gate、source/input SHA 和共享 hold，整个实验持有原 `g30-remote-login/phase.lock`。`external_actors_closed` 是 root 的协调承诺，不声称探测了所有外部操作者。

流程固定为：

1. 本地绑定 positive003 的 Android 77 输入/current+frozen 152 个 regular hashes、两处 proto symlink、安装 pair/policy/PID；与 `C6-public-ui-002/plan.json` 交叉核对 identity/pair/policy/锁。历史公开设置证明绑定正式指纹、自检通过及空 direct host/port，明确不是新测量。
2. 实际阶段先持久化 `consumed.json`，任何失败都不重开本实验。现有 ADB listener-only；精确 `-H127.0.0.1 -P5037 -s192.168.0.199:1234`。身份、UID10140、PID22806、安装 APK 路径/SHA、approved policy stat/SHA、锁屏与前台守卫。仅从已选状态页导航一次到控制页，或直接接受控制页。没有启动、安装、重启、登录、输入、保存设置或准备密钥动作。
3. 一次固定只读板 SSH：原配置 `054564...`、信任 `c04b...`、精确两个带 approved stop policy 的软件实例、SYNC false、core5803/video2221、动态但由 root 指定的 restored RT PID/epoch、RT `cd8d...` 及 `/opt/km3/releases/rt-report-time-baseline-008-20261108/km3-rt-controller`。只读 FD symlink metadata（不读取 FD 内容）排除物理设备；CAN0/1 四项 TX 全0、global CAN_RAW/BCM socket0/absent；安装 observer SHA88945... 被动 SUB3。此处不建立 command IPC。
4. 一次固定只读 VPS SSH：主机、配置、native `km3-server.service` PID1274335/ELF9d55.../start identity，内存≥300MiB、全局 pending0、同 IPC boot 的 online/fresh≤3秒/VALIDITY_VALID、两个可用 mock capability；记录 DB row highwater。没有 SQL 写入或服务操作。
5. 新鲜路径 B 页首只接受源码文字 `急停\nESTOP` 或 XML 属性空白规范化后的 `急停 ESTOP`，解析唯一 enabled clickable ancestor、唯一 Button semantic child、标签包含关系及 y≤216 header 范围；没有预设点击坐标。未知公开文本、重复/禁用/错页/模态停止。用本次实际 bounds 保存 send-plan，O_EXCL + 文件/父目录 fsync `issued.json` 后只点击一次。marker 在 ADB 调用前落盘，失败或超时也一律视为可能发送。
6. 最多20秒只读 UI 历史观察，新 UUIDv7 必须在点击时间窗，记录 ACK/RESULT，不把服务器投影 ACK 当原始设备 ACK。完整原始 XML/foreground 输出只在内存；仅 allowlist 公共节点落盘；默认无截图。任何 package 出现 password node 立即封闭此对象后续所有 ADB，包括身份检查；不自动 dismiss、重试或再次发送。
7. 再一次固定只读板 SSH/observer3 和一次固定 VPS correlation SQL（每次 VPS runtime 检查均先要求内存≥300MiB，内存样本独立保存，不参与稳定进程 identity 比较）；只按测得整数 highwater 选择新记录，投影公开业务字段与 command_attempts，不读取 envelope/signature/口令/session/private data。UI 新 ID 必须与唯一新 DB 行严格匹配：estop/P1/params{}/正式 key/DER 算法、attempt1、UUIDv4 authenticated device connection source、accepted 原始 ACK、confirmed/feedback_reached RESULT。正常终态后再验 App identity/pair/policy；密码/未知 UI 错误后不追加 ADB。

计数必须保留同 RT epoch 的累计原值。名义期望是 `driver_submit_count Δ0`、`driver_dispatch_count Δ0`、`stop_request_count Δ2`，不是三项全零。before-last 到 after-first 边界和原3+3行均保留。额外停止或业务派发均判定隔离验收失败；源码中 watchdog epoch 也能 StopAll，但本工具不会猜测额外请求来源。UI 不可见、SQL持久化晚到、超时或任何 unknown 均留下局部证据且禁止重发；后续被动取证必须另由 root 定界。

源码依据（全部在 plan.dependencies 中精确 pin）：

| 环节 | 当前源码及语义 |
| --- | --- |
| 页首按钮与权限 | `ConsoleApp.kt:161`；`UiPolicy.kt:23` 仅选择设备及控制角色。此次验收额外要求 B/fresh。 |
| 正式签名 | `ConsoleViewModel.kt:69` → `DefaultConsoleRepository.kt:197` emergencyStop，params空/P1；`Signing.kt:47` 先持久分配序号，正式 signer identity/sign/自验。 |
| 密钥 | `AndroidKeystore.kt:32` 正式 alias `km3-command-v1`；`PolicyEnforcedSigner.kt:69` load/check 已有 TEE nonexportable P256 key；本流程无 prepare/export/keygen。 |
| 优先通道 | `CommandRouter.kt:128` P1 bypass normalWrites；`ServerLink.kt:105` 使用单独 urgent WS。Router 对 unknown 不重发。 |
| 板端准入 | `command_processor.cpp:322` 验签/重放/TTL，estop参数空且P1；接受 ACK 和可靠转交。 |
| 停止与结果 | `runtime_pipeline.cpp:259,360,450`：每个 approved capability一次 RequestStop，紧急锁存；汇总两个票据终态。`driver_host.cpp:309,349` 软件 stop将目标归零，feedback_reached mock产生Confirmed。 |
| 计数 | `runtime_pipeline.cpp:435,527` 普通submit与dispatched独立，StopAll计数是请求数；`Tick:648` watchdog可额外StopAll。 |
| 原始设备 ACK | `application.cpp:643` 每 device connection source为UUIDv4；`PersistEmergency:300` 关联先到ACK/RESULT；`storage.cpp:385,419` 记录accepted与RESULT。 |

成功急停会锁存 emergency；本工具不清除锁存、不恢复控制、不重启服务。只有软件 mock 的归零及反馈确认可被本次结果支持，不能据此证明实体制动或电机停止。没有远端文件、安装或常驻进程需要清理；本地临时夹具在测试后删除，证据保留在本目录。

本地35个 synthetic fixture通过，包含低内存必须阻止任何 correlation SQL/subprocess；完整 raw argv/rc/output见 `local-validation.json` 与相邻 stdout/stderr 文件。

本地校验命令：

```sh
python3 -B docs/协作开发/主框架/证据/M6/formal-bc-estop-003/test_runner.py
python3 -B docs/协作开发/主框架/证据/M6/formal-bc-estop-003/runner.py
git diff --check -- docs/协作开发/主框架/证据/M6/formal-bc-estop-003
```

固定 SQL 尚未在数据库执行，也没有本地 PostgreSQL grammar parser；源 schema/column 对照和 readonly/integer derivation fixture不能代替实际 SQL/设备验收。当前正式急停、G30 UI、板/VPS preflight和计数窗口均待 root exact gate。

## 002 前点击停止与本次限定修正

002 在点击前以 `UNKNOWN_PUBLIC_UI_TEXT_BEFORE_CLICK` 停止：21 次 ADB、2 次只读 SSH，急停点击 0，issued false，计数器增量 0。板端和 VPS 检查（包括 NTP）已通过。该次未保存被省略的文本字节，无法证明它就是本次加入的字面量。当前绑定的 `ExampleConsoleModule.kt` 定义模块标题 `输出演示` 和能力 `thruster.set_output`；`ConsoleApp.kt` 将支持的模块标题加入导航。003 只允许这个精确字面量，其他未知文本和密码节点仍拒绝；是否匹配须由未来实际采集确认。
