> 当前005：默认CLOSED；继承以下固定接口和安全/预算合同，唯一新行为是共享导航的源码绑定与已验证当前页noaction。旧阶段号及历史测试数只作历史说明。当前118项本地fake和8项运行冻结见README.md、validation-local.json、source-freeze.json；无005实际授权或现场执行。


# 本地 operator：先实测预检，再派生已预审 inner gate

默认 **CLOSED**。本次只准备源码和内存假端 fixture，没有真实 board/VPS 预检、ADB、UI、Keystore、服务、数据库或网络调用。没有制作实际 approved outer gate 或任何真实 once marker。

```sh
python3 -B docs/协作开发/主框架/证据/M6/B4-live-prep-007/local_operator.py prepare-ui
python3 -B docs/协作开发/主框架/证据/M6/B4-live-prep-007/preflight_probe.py
```

两个默认入口都只输出本地状态。operator 的 source_sha256 包括原六个运行文件与新增 `local_operator.py` / `preflight_probe.py`，共八个。probe standalone 不包含 PROBE_TASK 时不读取现场路径、不执行子进程。

Root 审核完整八文件、约束和以下固定算法后，另制最多360秒的 outer gate。它授权的是**整段固定派生算法**；工具不签发 outer gate。运行时持有既有 phase.lock，先消费 `operator-consumed-<phase>.json`（O_EXCL/fsync，失败也不删）；使用固定 strict known-host SSH 各一次 board / VPS 只读探针；验证实际返回事实后，以最早实测UTC生成 fresh site/root guard，再派生所有输入字节SHA绑定的 inner gate，立即同进程调用原 orchestrator.phase，继承同一文件描述符保持锁。这消除了“生成fresh files→worker模型turn→CLI”的TTL消耗，没有签名后的人工roundtrip。

原 inner 60秒 site/guard 新鲜度检查没有放宽。board probe结果≤20秒、VPS≤10秒，observer wall≤10秒；派生 site 的 receipt_utc 使用两个**实际探针UTC中较早者**，不是给旧事实重新盖当前时间。GUI期间超过原60秒仍停止，不私自补探针或延长守卫。prepare/restore inner签名与bridge预算仍0/0，execute-once仍1/1；外层两次readonlySSH是独立、明确的预检scope，不计入或挤掉bridge计数。

## 固定测量范围

board host 固定 `root@192.168.0.246`。只读：serial、当前OS boot、config/trust SHA、exact2 software mock和feedback_reached/SYNC=false；4个既有unit的 selected systemctl show 字段；三个KM3进程的PID、unit start monotonic、/proc stat start ticks与ELF hash；三进程fd目录的 **symlink元数据**，拒绝除标准无硬件设备和/dev/shm以外的/dev端点，不读/dup任何FD内容；NTP同步；can0/can1的tx_packets/bytes/errors/dropped前后均0；/proc/net/protocols中CAN_RAW/CAN_BCM若存在则全局socket数0；只调用已经安装并核验SHA `88945…4178a` 的被动observer一次，3行、5秒参数、8秒外层。observer前后再次核对unit/PID/start/ELF、CAN、OS boot/config/trust，不能把重启前后的epoch拼接。

无恒定PID或RT epoch。Root outer gate精确绑定core/RT/video ELF（可选原baseline，或Root已明确审核的新future ELF）。当前004默认RT参考为 `cd8d63581e65a4f5f2c30ea4e050b75d81b76ec3b86837387e95311d46edaf32`（旧27461仅属历史baseline），当前PID仅为实测值，不把7281或历史1207/6891作为永恒身份。config固定054564…20503、trust固定c04b22…00b。

VPS host固定 `root@47.102.210.95`，hostname固定 `iZuf6blyuuekyivahbj131Z`，config SHA固定e4a9ce…fe49，可用内存≥307200KiB。唯一psql事务是 `BEGIN READ ONLY` + 3秒statement_timeout，只SELECT全局pending计数和一个固定device的已知公开字段（online/last_seen年龄、epoch、validity与五个能力字段），不查账号、session、token或credentials；不返回任意完整state JSON。要求pending0、online且age≤3秒，与board observer同epoch，只有thruster.left和climb.main两个mock/feedback_reached capability，无C6。没有SQL注入入口、UPDATE、服务生命周期操作或认证重连。

`formal_key_trusted` 的依据是**实测**trust SHA=c04与outer明确绑定的既有Root人工授权；不冒充新的人工指纹核对。`c6_closed` 的依据是实际exact2实例/能力无C6。`exclusive_actors` 是 **程序性授权**：Root outer明确协调其他操作者关闭，加operator持phase.lock；不是探针声称观察了所有外部agent。该区别写入 derivation-basis.json。

探针源码依据已读 `independent/C6-current006/post-rollback-source001.py` 与 `c6-state-source001.py` 的只读模式；没有复用其历史boot/PID常量或journal路径。源码SHA在reviewed-input索引；实际输出每次单独保留源码、stdin SHA、UTC、rc、timeout与raw stdout/stderr。partial failure立即停止、零UI，不伪造fresh receipts。

## Root outer schema

必须恰有：`schema="km3-b4-local-operator-root-gate-v1", approved=true, phase, source_sha256, inputs_sha256, elf_sha256, not_before_utc, expires_utc, constraints, payload, max_experiments=1`。UTC子集与原工具相同，窗口≤360秒；源码hash恰为默认入口输出八项。工具没有生成该授权文件的命令。

inputs_sha256恰绑定：prepare只有known_hosts；restore有known_hosts、settings_receipt；execute有known_hosts、settings_receipt、geometry。proof文件和known_hosts必须位于本目录内、非symlink、≤262144字节，路径不能带空白或逗号；output必须为本目录不存在的直接子目录。known_hosts须由Root提供既有可信host key副本，不扫描、不学习、不接受新主机key。

elf_sha256恰为core_elf_sha256/rt_elf_sha256/video_elf_sha256三个精确小写SHA。原baseline示例由默认local输出给出，不默认为未来RT身份。constraints必须逐类型逐值等于默认输出：external_actors_closed=true、formal_trust_previous_root_approval=true、software_mocks_only=true、sync_disabled=true、physical_frames=0、lifecycle_operations=0、database_writes=0、max_board_preflight_ssh=1、max_vps_preflight_ssh=1、max_observer_invocations=1、max_ui_phase_invocations=1、min_vps_memory_kib=307200、max_pending=0、outer_authorizes_fixed_derivation_only=true。没有通用布尔覆盖或任意argv字段。

payload沿用原固定prepare/restore语义算法和滚动/nav/About上限。execute payload只允许 `{"algorithm":"SIGN_ONLY_THEN_STRICT_VERIFY_FIXED_BRIDGE_SSH_ONCE"}`；geometry_sha256由实际受审proof文件派生，不接受caller提供的替代hash。

将来准确调用（**未执行**）：

```sh
python3 -B docs/协作开发/主框架/证据/M6/B4-live-prep-007/local_operator.py prepare-ui --outer-gate docs/协作开发/主框架/证据/M6/B4-live-prep-007/<root-outer.json> --outer-gate-sha256 <exact-sha> --known-hosts docs/协作开发/主框架/证据/M6/B4-live-prep-007/<root-known-hosts> --output docs/协作开发/主框架/证据/M6/B4-live-prep-007/operator-prep-001 --execute
```

restore把phase换为restore-ui并加 `--settings-receipt <本目录内prepared/settings-receipt.json或失败准备的settings-before.json>`；execute换execute-once并加 `--settings-receipt <本目录内完成receipt> --geometry <本目录内sign-geometry.json>`。所有实际入口都须新的Root outer审核，本文不是授权。

固定SSH参数：`ssh -F /dev/null -T -o BatchMode=yes -o StrictHostKeyChecking=yes -o UserKnownHostsFile=<root-pin> -o GlobalKnownHostsFile=/dev/null -o ConnectTimeout=3 -o ConnectionAttempts=1 -o ControlMaster=no -o ControlPath=none -o ServerAliveInterval=3 -o ServerAliveCountMax=1 <固定host> timeout 45s python3 -I -`。主机每probe50秒上限，无重连或重试。stdin只含固定probe源码和受审ELF/实测epoch公开literal。

## 首次编辑前的持久原值

prepare已在首次numeric edit前调用persist_settings_before，用O_EXCL+文件fsync+目录fsync写 `settings-before.json`。它只有 schema=`km3-b4-public-settings-before-v1`、receipt_utc、八项before、public_ui_only=true、saved_and_reopened=false；**没有after字段**。后续Save/重连/布局失败仍保留；只有实际save+复开核对成功才另写settings-receipt.json。

restore可把这个before-only artifact作为Root外层精确绑定的原值参考，不受“15分钟签名前准备receipt”时限影响；它不是fresh site或已保存证明。restore仍须当前fresh noPending预检，并实际扫描确认当前八项恰为原before仅timeout30000，才会恢复15000并save/reopen逐项证明。若当前并非预期30000或其他字段变化，则停，绝不因为有before文件就声称清理完成。

内存fixture验证原21项（原15 + 保存后失败原8持久 + operator默认/过期零调用、source pin拒绝、实测异常拒绝、partial失败零UI、精确派生/同进程唯一inner）。fixture只在本新目录创建临时测试文件并自动清理；假探针/假outer不保留成真实授权。实机预检、SQL语法在目标数据库的实际运行、GUI几何和签名/bridge时间仍待Root批准后实测，不把这些本地fixture称为现场验收。

最新修正增加实测network watchdog/status policy与两实例stop批准来源，positive settled stop恰2、negative仍0，最终24项fixture；详见 WATCHDOG-CORRECTION.md。原21历史日志保留。
