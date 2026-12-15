# 会话 UI 事件日志

`SessionLog(directory, metadata, queue_size=1024, max_bytes=10485760, max_files=5)` 使用后台守护线程写 `ui-events.jsonl` 和 `ui-session.json`；原生 CAN、SDK、data、operations 和 `session.json` 的路径不变。`metadata` 是 JSON 字典，建议提供 `source_sha`、`config_sha`、`abi`、`mock`、`members`（型号及 ID）、`units`、`paths`、`multi`、`working_set`；缺少的标准字段记为 `unknown`，调用方应以已知事实填写，不猜测。元数据单独保存，轮转不会使其丢失。

`record(event, **fields)` 线程安全，只序列化并尝试非阻塞入队，不做磁盘 IO；返回 True 表示入队，不表示已写入。值必须是有限 JSON 值，不能使用 NaN、Infinity、任意对象或覆盖保留字段；无效或过大的事件被拒绝并计入错误和丢弃。每条记录包含 schema、UTC 时间、单调纳秒、session_id、递增 event_seq。调用方记录动作申请（型号、ID/组、值、速度、边界、ticket、确认、baseline）、准入 rc、原生完成序号/结果/阶段、审阅失败原因及快照、停止/取消/设零/退出/资源未知；状态仅在有意义变化时记录，不按 30ms 重复采样。原始 CAN 使用原生日志。

队列满、关闭后记录、序列化错误及写盘错误都可通过 `status()` 的 `dropped`、`errors`、`last_error` 检查；`accepted` 为入队数，`written` 为成功写数，`failed` 为入队后写失败数，`pending` 为尚未处理数，另有 `closed` 和 `worker_alive`。UI 应展示错误或丢弃数量。`close(timeout=1.0)` 最多等待指定秒数并返回状态；超时后后台仍可继续刷写，进程退出可能丢失 pending，调用方应在后台关闭并报告未完成。日志失败不触发任何控制动作。

每个文件上限与文件数可配置，轮转保留当前文件及 `.1` 等旧文件，最旧的由新的覆盖；单条超过上限会被拒绝。此限制只管理 UI 事件文件，不管理原生文件。查看摘要：

```sh
PYTHONPATH=tools python3 -m lift_bench.log_summary /path/to/session
```

摘要只读，报告源码/配置、成员、机械零与结果、拒绝/未知、发送时间差和日志路径，坏行、半条记录及缺失文件会计数；不会删除或归档日志。记录缺失不代表操作未发生。


## M26 设备报错与连接事件

`working_set_open_requested`仅表示申请创建，`session_owner_created`仅表示通信owner句柄已建立，
其`connection_state=connecting`、`feedback_ready=false`不代表USB或电机已连通。
`connection_state_changed`依实际online/fresh与通信隔离发布connecting/partial/ready/failed，
包含原始cached_errors；USB/CAN不可用不重开、不自动重试。

`member_state_changed`保留设备Fault、warning、active_alarm、motion_blocked、transport_quarantined、
statusword、error_register、last_device_error与fault_bits。A的last_device_error是实际603F历史，
不能用历史值非零替代活动错误判断；B故障位保留mask，已知位名只按厂家表解释。

单机`manual_clear_submitted/progress/finished`、多机action5沿用`action_submitted/finished`与
`action_terminal_receipt`，以RESET动作专属baseline/completion/result追踪本次操作。
清错A保持失能、B会发送一次FC恢复并重新使能；只有实际成功才确认本台host提示。
结果未知或不新鲜时不冒充清错成功，不自动ACK/重试。所有其他台与组选保持独立。

元数据`abi.fault_status=1`与session.json的`fault_status_abi_version=1`标记64字节缓存契约；
缓存查询无控制入队或CAN读写。用户给定承托/静止默认前提只改变界面措辞，不改写设备测量。


## M29 原生位置与稳定表格

`abi.native_position=1`、`native_position_abi_version=1`及`b_motion_mode=native_position`标记新客户端契约；`b_arrival_timeout_ms`是有限到位观察预算，不是ETA。B事件的`speed_unit=not_applicable_native_position`明确旧ABI兼容槽位不表示限速；A仍为mm/s。原始反馈单位B `deg / deg/s`继续表示位置和反馈实速。

Kp/Kd与拒绝原因来自独立原生位置cache；主屏不把Python配置输入或设计示例当作有效参数。单台拒绝保留输入和具体型号/ID，最终目标预测扭矩超限不拆步、不重试。组`R`沿既有一次票据准入，每台`motion_targets`和`receipts`保留各自终态；执行异常先消费权限，原生owner保留供停止/退出。

M29本地验证命令、退出码、原始屏幕与Fake/原生mock边界记录于`/home/zakiu/km3-artifacts/M29/ui/`；这些证据不表示真实硬件运动、掉电保持或现场验收。

## Rust 独立入口迁移

`km3-lift-tui` 保留 schema 1 的 `ui-events.jsonl`、`ui-session.json`、
`session.json` 与 `ui-close-status.json`。`record` 只非阻塞入队，后台单写线程负责
磁盘 IO；队列有界（128项），事件文件仍为10 MiB、最多5份。设置文件继续使用
schema 1、型号/ID键及原子替换，只有写入完成回执才能确认落盘。
停止与退出可继续处理，不在原生命令 owner 内等待 fsync；退出在原生资源关闭后
排空设置及日志队列。磁盘失败在状态和界面中显示，不触发重试或控制动作。

绑定成功后重新发布 `session_metadata`，并记录 `working_set_opened`。
`session.json` 保留 `settings`、`members`（`0`为A、`1`为B，各行保留实际ID）、
`units`、`source_sha`、`abi`、`baseconfig_sha`、`config_sha` 和 `paths`；
`actual_config` 保存本次绑定的配置及可取得的原生缓存，未知缓存保持未知。
基础配置和实际配置的 SHA256 使用键排序的紧凑 JSON；原始包 `MANIFEST.json`
的哈希按原始字节计算。源码检出不冒充某个提交，源码 SHA 为 `unknown`；完整包
从相邻冻结 MANIFEST 读取源码 SHA 与包清单哈希。绑定 owner 仅记录
`connection_state=connecting, feedback_ready=false`，不表示设备反馈已就绪。

Rust 使用 `member_submitted` / `member_terminal`、`review_submitted`、
`execute_intent` / `execute_admission` / `execution_terminal`、
`acquisition_terminal`、`native_resources_closed` 等事件名，保留 ticket、ID、
completion、rc 等字段。提交及准入事件同时保留 `admission_rc`，终态事件同时
保留 `result`，使既有只读 `log_summary.py` 可识别拒绝与结果。
`result` 仍保存用户最近结果文案；这些事件不代替原始 CAN/SDK 日志。
Python 汇总器是可选的离线兼容读取工具，Rust 交互入口及 USB 预检不依赖 Python。
