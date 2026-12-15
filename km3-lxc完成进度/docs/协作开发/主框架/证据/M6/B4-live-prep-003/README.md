# 003 本地修正状态：CLOSED

本目录从不可修改的 `../B4-live-prep-002` 源码、文档、测试和默认 CLOSED plan 派生，未复制 gate、known_hosts、消费标记或现场输出。002 的 `operator-prepare-ui-001` 真实退出码仍为1：board通过、VPS只读SQL rc0后，Python3.10不能解析 PostgreSQL 的五位小数 `2026-11-09T01:32:47.24027+08:00`；UI调用0、无设置修改，无须恢复。本目录实际调用0。

本次运行语义只修改 `preflight_probe.py` 的只读元数据时间解析；其余可执行差异只有002→003阶段/schema/module别名。严格匹配 aware ISO时间及 `Z`/`±HH:MM`、0至6位小数，校验日历/偏移，将小数补至6位再交给Python3.10，按整数微秒保存同一瞬间。签名协议 `public_protocol.py` 原字节不变；新鲜度、TTL、5秒capture、独占锁、原有安全判断和正向1/1/2、四负向0均不变。

`test_new.py` 保留24项；`test_metadata.py` 新增8项，包含真实失败JSON来源/hash、真实Python3.10错误复现、注入remote源码编译、实际vps_probe及validate_vps假I/O验证。失败probe没有保存selected JSON，回归明确使用相同错误时间及固定SQL schema重建非秘密fixture，不冒充现场原始selection。

精确字节与AST差异见 [../B4-server-rewrite-005/metadata-correction-lineage.json](../B4-server-rewrite-005/metadata-correction-lineage.json)，本目录原文件hash见 `original-inputs.json`，最终命令/退出码见 `validation-local.txt`。新的outer gate必须绑定本目录新hash；本次不签发任何实际gate。operator默认baseline ELF仍保留原参考值，实际outer必须由Root明确绑定当前受审ELF，不能把默认旧RT参考当现场身份。

以下为继承的003接口说明；更早验证/失败日志保留于原002，不在新目录重盖时间或复制为新证据。

# B4-live-prep-003：接口说明

所有实际 ADB、UI 输入、Keystore 签名、SSH、TCP/总线、服务、服务器、数据库操作仍为 **CLOSED**。本目录没有有效 gate、site receipt、公开新签名包或已消费执行标记。默认命令只读本地源码并输出将来 argv/hash：

```sh
python3 -B docs/协作开发/主框架/证据/M6/B4-live-prep-003/orchestrator.py local-plan
python3 -B docs/协作开发/主框架/证据/M6/B4-live-prep-003/test_new.py
```

## 先确认的旧工具错误

旧 `B4-trusted-negative-001/public_protocol.py` 将正向 completion_basis 写死 `write_ack`。新目录派生副本改成固定 `feedback_reached`，不修改旧目录或生产源码。

依据是 `device/src/drivers/driver_host.cpp:309,327,329`：SoftwareDriver::Apply 对百分比值不做零/非零分支，设置 target 后始终按实例 `config.completion_basis` 产生 Confirmed；反馈配置时 measured=target。`device/src/middleware/runtime_pipeline.cpp:197` 原样输出这个 basis。历史公开配置 receipt `device-negative-local/live-run-001/before-board.json` 的配置 SHA `054564…20503` 和两个实例都为 feedback_reached；正式 output=1 的 `independent/formal-bc-positive-003/root-command-acceptance.json` 实际 RESULT 是 feedback_reached；`independent/C6-current006/post-rollback-server001.stdout` 的公开 output=0 有效样本和 capability.feedback 也一致。后两个 receipt 是历史证据，不是本工具执行时的新现场状态。

因此同一固定配置下，output=0 应为 `confirmed/feedback_reached/thruster.left`。新板端 bridge 还增加两实例 completion_basis 必须为 feedback_reached 的守卫；现场不同就停，不把 write_ack 作为另一可接受结果。

## 四个现场阶段（全部尚未授权）

Root 先完整审核本目录六个 `source_sha256` 文件与本说明，再制作外部 gate。原 orchestrator 不签发独立授权 gate；新增 operator 只能按 Root outer 预审算法派生 inner gate（见 OPERATOR.md）。每个阶段使用同一个既有 `hold` 和 `phase.lock`；必须原 C6/其他操作者释放 ADB，Root 独立确认软件现场和 noPending。输出目录须为本目录一个**不存在**的直接子目录。没有 connect/start-server/root/install/am/instrument/剪贴板/share/private-data 读取入口。

1. `geometry`：最多一组当前 foreground/XML，只存 root 明确 allowlist 中的公开文本与几何。扫描所有包的 password 标记，密码/登录页立即停，raw XML 永不保存。未知文本停止且不输出其值；不为未知页面自扩 allowlist。这个阶段只确认**当前**屏幕，不要求预先取得未来页面。
2. `prepare-ui`：一个 gate 授权固定源码标签状态机，**不需要逐个页面/七次 About 再 roundtrip**。动态解析唯一标签和 enabled clickable ancestor，只允许 nav 行或内容区；内容滚动固定 x600/y430–820，必须先证明它处于公开 scrollable 视口内。收集八项设置，只有 command timeout 从15000改30000；保存后最多30秒被动等新鲜路径B恢复，再切状态→设置复开收集八项，严格等于原值仅 timeout 改动。最多七次 About（已解锁则0），进入原 DEBUG，确认正式 key checkbox 未勾选，仅把唯一 thruster 输入从空填字符串0。输出 `settings-receipt.json` 和 `sign-geometry.json`。没有 sign/send。
3. `execute-once`：Root 对已完成的八字段 receipt、当前签名 geometry、fresh site、fresh independent public guard 做一个**最多60秒**的完整算法 gate。全局 O_EXCL+fsync `execute-consumed.json` 在 sign 之前消费；换 gate/output 也不能重试。仅点一次原 `签名但不发送`。签名前绑定唯一DEBUG内容scrollbody；签后最多两次 XML 捕获且总计5秒内，第1次看不到新完整JSON时只允许一次固定内容swipe(600,820→600,430,200ms)，再最后捕获，必须一个完整公开 command Text 节点；双验签/严格字段/JCS 后立即构造旧固定五场景 packet 和完整 stdin，用预审算法计算 exact packet hash，**没有签名后的人工 hash 审核 roundtrip**。主机 SSH 前和板端原入口均剩余≥24秒，默认15秒明确拒绝。一次 strict SSH，不重连、不重签、不重跑。
4. `restore-ui`：Root 在实验终止且独立确认 noPending 后给另一个 fresh site/public guard 和最多300秒的恢复 gate。只将 timeout30000→15000，save→被动恢复fresh→状态→设置复开，八项必须等于最初 before。未知/密码/字段变化/重连超时不发补救输入，停交 Root。输出 `restoration.json`。实验 bridge 成功只报 `RESTORE_15000_PENDING`，没有此阶段的真实证据不算清理完成。

prepare/restore gate 最多300秒；每步检查 gate 时限/hold/锁/foreground/password/header。fresh site 与 noPending guard 在阶段开始及 Save 前必须≤60秒（恢复 Edit 前也检查），不能把旧 epoch、PID6891/1207 或任何 historical receipt 固化为未来授权。source/installed APK/UID/PID22806/policy stat+SHA 在阶段前后核对；policy 只 stat/hash，绝不读取内容。独立 Root guard 负责当前 config/trust/core/RT/IPC、两软件mock、SYNC=false、无硬件fds、CAN零发送、noPending、C6退出和独占操作者。工具不会读取授权用户私有文件，也不自行生成这些断言。

保存 timeout 会走原 saveSettings 的 disconnect/reconfigure 路径，即使 server origin 不变。被动等待期间仅接受源码定义的路径B/离线通道与新鲜/陈旧/未知/离线年龄文案；无输入、无登录、无切路径。新鲜≤2秒路径B恢复前，任何进一步输入和签名都保持禁止。

## 精确将来 argv

下面是接口说明，**没有调用**。`<...>` 均须 Root 另行提供，不能直接复制当有效授权。gate 的 SHA 是整个文件字节 SHA；各 inputs_sha256 也是文件原字节 SHA。

```sh
python3 -B docs/协作开发/主框架/证据/M6/B4-live-prep-003/orchestrator.py geometry --gate <root-geometry-gate.json> --gate-sha256 <sha256> --output docs/协作开发/主框架/证据/M6/B4-live-prep-003/geometry-001
python3 -B docs/协作开发/主框架/证据/M6/B4-live-prep-003/orchestrator.py prepare-ui --gate <root-prep-gate.json> --gate-sha256 <sha256> --site-receipt <fresh-site.json> --root-guard <fresh-root-public-guard.json> --output docs/协作开发/主框架/证据/M6/B4-live-prep-003/prepared-001
python3 -B docs/协作开发/主框架/证据/M6/B4-live-prep-003/orchestrator.py execute-once --gate <root-execute-gate.json> --gate-sha256 <sha256> --geometry docs/协作开发/主框架/证据/M6/B4-live-prep-003/prepared-001/sign-geometry.json --settings-receipt docs/协作开发/主框架/证据/M6/B4-live-prep-003/prepared-001/settings-receipt.json --site-receipt <fresh-site.json> --root-guard <fresh-root-public-guard.json> --output docs/协作开发/主框架/证据/M6/B4-live-prep-003/executed-001
python3 -B docs/协作开发/主框架/证据/M6/B4-live-prep-003/orchestrator.py restore-ui --gate <root-restore-gate.json> --gate-sha256 <sha256> --settings-receipt docs/协作开发/主框架/证据/M6/B4-live-prep-003/prepared-001/settings-receipt.json --site-receipt <fresh-after-experiment-site.json> --root-guard <fresh-after-experiment-pending0-guard.json> --output docs/协作开发/主框架/证据/M6/B4-live-prep-003/restored-001
```

唯一 SSH argv 是：

```json
["ssh","-T","-o","BatchMode=yes","-o","StrictHostKeyChecking=yes","-o","ConnectTimeout=5","-o","ServerAliveInterval=5","-o","ServerAliveCountMax=2","root@192.168.0.246","python3 -I -"]
```

SSH 的 stdin 仅由固定 protocol+bridge 源码和严格验证的公开 packet Python literal 构成，最大120秒。raw stdout/stderr、rc、timeout、partial evidence 都保存；超时 cleanup 为 unknown，Root 只能独立只读核对，不能删除消费标记重跑。主机保存包后预算不足也停止，保留同一标记，不偷偷放宽TTL。

## Gate 与公开 receipt schema

`gate` 必须恰有这些字段，类型/精确值由 `gate_check` 检查：

```json
{"schema":"km3-b4-live-prep-003-root-gate-v1","approved":false,"phase":"execute-once","source_sha256":{"orchestrator.py":"<hash>","public_ui.py":"<hash>","runner.py":"<hash>","public_protocol.py":"<hash>","board_bridge.py":"<hash>","plan.json":"<hash>"},"inputs_sha256":{"geometry":"<raw-file-hash>","site_receipt":"<raw-file-hash>","root_guard":"<raw-file-hash>","settings_receipt":"<raw-file-hash>"},"not_before_utc":"<fixed-UTC>","expires_utc":"<fixed-UTC>","exclusive_adb_window":true,"max_sign_taps":1,"max_ssh_invocations":1,"max_experiments":1,"payload":{"algorithm":"SIGN_ONLY_THEN_STRICT_VERIFY_FIXED_BRIDGE_SSH_ONCE","geometry_sha256":"<same-geometry-hash>"}}
```

示例 approved=false，永远不是授权。除 execute 外 max_sign_taps/max_ssh_invocations 必须0/0。geometry payload 恰为 `{"allow_texts":["<已审核公开字面值>"]}`；prepare payload 恰为 `{"algorithm":"FIXED_SOURCE_LABEL_PUBLIC_PREPARATION_V1","max_scrolls":32,"max_nav_taps":4,"max_about_taps":7}`；restore payload 相同键但 algorithm=`FIXED_SOURCE_LABEL_PUBLIC_RESTORATION_V1`、max_scrolls≤24、max_nav_taps≤4、max_about_taps=0。未知布局或预算耗尽停止；Root可收窄预算，不能临场扩张。

site receipt 恰为旧工具十一公开字段：`receipt_utc, serial, boot_id, ipc_boot_id, config_sha256, trust_sha256, core_pid, core_elf_sha256, rt_pid, rt_elf_sha256`。PID/epoch 来自当前 Root 只读核对。guard 恰为 `schema="km3-b4-root-public-guard-v1", receipt_utc, site_sha256` 和以下全为true的字段：`no_pending,can_tx_zero,hardware_fds_none,two_software_mocks,sync_disabled,formal_key_trusted,exclusive_actors,c6_closed`。它们是 Root 已测事实的公开摘要，工具不把文件当作密码学授权或自动现场检查。

设置 receipt 恰为 `schema="km3-b4-public-settings-v1", receipt_utc, before, after, public_ui_only=true, saved_and_reopened=true`。before/after 是上述八个 settings-* 字符串字段，只有 timeout15000→30000，其他严格相同，receipt≤15分钟。HTTPS只接受无credentials/query/path的公开origin；所有数值/host值按窄结构allowlist。sign geometry 恰有 `command="thruster.set_output", target_id="thruster.left", value_bounds=[x1,y1,x2,y2], sign_bounds=[x1,y1,x2,y2], export_scroll_bounds=[x1,y1,x2,y2]`；实际执行还复核 command/input/sign相邻次序、唯一命令、正式checkbox、零输入和按钮enabled，caller不能提供任意ADB argv。

## 导出给独立公开包 consumer 的接口

`orchestrator.capture_public_once(adapter, geometry, spki, site, approval_sha, record, now=time.time_ns, authorize=..., prior_envelope_raw=None)` 返回严格 packet，零SSH。**caller必须先完成自己的完整root gate及不可重用消费标记**；这不是另一个CLI签名授权入口。B4 CLI只允许自己一次签名。Root另审 wrapper 可为独立VPS场景生成**另一份**新包再立即调用其 consumer；不可把本B4已派发/重放包复用到VPS场景。独立003 wrapper的gate可另行精确绑定旧B4公开包文件SHA，再把旧bytes通过prior_envelope_raw传入；它只用于识别旧UI文本，新导出仍必须不同UUID、sequence更大、新ts和双验签。未知旧包拒绝，B4 CLI不开放prior参数。

record回调 `(filename, bytes)` 接收 `public-envelope.json`（原完整 Text 节点UTF8，不重建ts）、`public-spki.der`、`public-verification.json`（两个独立验签=true，source/SPKI/canonical SHA、command_id/command_seq、签名前host时刻）、`packet.json`。唯一SPKI key_id 为 `0221f9798d83445e8e26f71c112641d6fc1ff35f14c04872866eade5084a76e9`。public receipt不是TEE新验收，仅绑定此前正式TEE/人工预置的同一公钥和实际导出签名。

## 保留的 B4 闸门与限制

五场景仍为 valid-zero、逐字节exact-replay、非法DER、仅字符串0→0.0模拟改写、原包自然过期；拒绝码仍为 ECOMMAND_REJECTED / EUNAUTHORIZED / EUNAUTHORIZED / ECOMMAND_TIMEOUT。每场景3+3行，共30行，observer路径/SHA、字段来源、epoch/sequence/clock/counter、CRC/响应顺序/UUID、authority close证据、TTL24s/3.5s/3s全部保留。负向submit/dispatch/stop必须0，唯一正向必须submit/dispatch各1、两个已批准mock的watchdog stop恰2且after3稳定；此后负向全部0。不安装observer、不重传，不绕过原算法。TCP模拟不是光纤；没有真实CAN/RS485/NMT帧。实际VPS数据库改写由独立另审工作负责；此目录不触碰B5、nonce、服务器、数据库或服务修复。

原24项delta fixture的历史日志保留于 `../B4-live-prep-002`；本目录重跑24项结果及新增元数据回归见 `validation-local.txt`。这些fixture只使用内存临时key、假UI/SSH/SQL，均不是现场验收。实际 a11y字段与标签关联、键盘package/scroll viewport、完整JSON是否一个Text节点、签名到板端≥24s和现场拒绝/计数都未测。若这些条件不成立，本方案拒绝执行，需新证据重新审源码，不能偷偷放宽或靠手工多轮赶TTL。

运行时 resolved model/effort 和 last_token_usage.input_tokens 未暴露，均为 unknown。只使用授权新目录；无生产修改、无旧工具修改、无commit、无部署、无设备文件或临时私钥残留。

Root viewport复核后的最小补丁与未验收边界见 [REVIEW-FOLLOWUP.md](REVIEW-FOLLOWUP.md)。

Root 后续要求的持久 before8 与“实测只读预检→同进程派生inner gate”入口见 [OPERATOR.md](OPERATOR.md)。新 operator 与 probe 默认均 CLOSED。

正向watchdog停止验收已按原安全合同修正：见 [WATCHDOG-CORRECTION.md](WATCHDOG-CORRECTION.md)。原正向stop0期望已撤回；全部负向stop0守卫保留。
