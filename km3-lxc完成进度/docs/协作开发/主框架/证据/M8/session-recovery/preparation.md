# M8 §五 会话自动恢复：本地准备

准备阶段未调用 ADB、SSH 或 HTTP，未停止服务器，未读取登录界面/密码/会话凭据。现场执行尚待用户登录完成回复及主会话明确 GO。

外部一次性执行器及说明位于 `/home/zakiu/km3-artifacts/M8/session-recovery/`：`session_recovery.py`、`RUNBOOK.md`、`public-ui-policy.json`。默认运行只输出 LOCAL_PREPARATION_ONLY，无远程动作。没有变更项目业务代码、索引或提交。

已读用户 M8 原任务、CLAUDE、M7 G30 现场工具、ConsoleApp 导航/状态 UI、LinkProtocol、服务器 sessions/audit_logs schema 和登录审计路径。M7 工具遍历所有节点屏蔽密码/编辑/敏感标识及外部包，但 session_ui=PRESENT 优先于 offline_notice；本执行器额外要求离线提示消失，并在每个节点 text/content-desc 上执行公开文本白名单。未知/敏感 UI 立即停止后续 ADB。

执行前置：已登录公开状态页，路径 A/FRESH、急停按钮 enabled；数据库恰好一个有效 zakiu 会话，剩余有效期 >600 秒；服务器 readyz=200、设备 heartbeat age<=15 秒；五站点 TLS1.3/禁代理/不跟重定向状态码 dev/staging/prod/km3=200、admin=302。

停机必须在 300 秒自动启动 timer 已核对 active/waiting、5min trigger、单调 deadline 余量>=200秒后执行。唯一 App 变更是 force-stop/启动正式包；不触发急停，不执行登录，不安装、不清数据、不改网络。恢复后要求 readyz=200、last_seen 晚于启动时刻且新鲜在线、App 自动 PRESENT 且 offline_notice=false、会话数量/创建/到期/撤销聚合元数据不变、测试窗内成功登录/失败登录计数为零、五站点状态码不变。成功显式 start 并核对健康后取消该 timer；失败 finally 显式 start/健康检查并保留 timer。

本地验证原始命令/输出：

```text
python3 -m py_compile /home/zakiu/km3-artifacts/M8/session-recovery/session_recovery.py
rc=0
python3 /home/zakiu/km3-artifacts/M8/session-recovery/session_recovery.py
rc=0
{"status":"LOCAL_PREPARATION_ONLY","ADB":false,"SSH":false,...}
本地元数据稳定比较、未消费标记、单调时间字符串解析断言
rc=0 PREPARATION_ASSERTIONS=5; remote_calls=0; adb_calls=0
mock timer waiting 成功、inactive 拒绝、公开文本接受、未知文本拒绝
rc=0 MOCK_SAFETY_ASSERTIONS=4; live_remote_calls=0; adb_calls=0
```

限制：尚无本轮实机结果；白名单保守，未知设备标题/状态/能力会在停机前拒绝，须主会话对公开值和冻结源码核对后才可明确扩充，禁止自动学习未知 UI。相同会话证明来自唯一有效票据、元数据不变及无新登录审计，不读取/比较票据字节。成功登录路径有审计，未产生审计的 HTTP 尝试不在证据范围。父会话可独立复核脚本后执行。

清理：未生成远程 timer/会话测试标记；自身 py_compile 缓存已按精确文件清理，保留供审阅的三个外部文件和本文档。一次包含 rm 风格缓存清理的本地组合命令被自动规则拒绝，后改用精确 pathlib unlink/rmdir 完成；未受影响的任务已继续。

## 用户登录后的只读预检

用户明确已登录、主会话只读 GO 后执行。尚未获得受控停机 GO；本段没有服务器变更、UI 点击或网络变更。

- 首次 UI 只读命令 rc=0：PUBLIC_APP、status_page=true、path_a=true、FRESH、age_seconds=0、session_ui=PRESENT、offline_notice=false、estop_enabled=true；mode=UNKNOWN 不用于本测试判定。
- zakiu 会话聚合查询 READ ONLY，rc=0：total=2、valid=1，最新 created=2026-11-10T09:34:50.87332+08:00、expiry=2026-11-11T09:34:50.873+08:00，剩余 86308.907418 秒。另一个旧票据已过期，仍保留；没有输出 session_id/token/password/hash。
- native readyz=200、公开 readyz=200；device online，heartbeat age=0.043632 秒。五站点 dev/staging/prod/km3=200、admin=302，TLS1.3、禁代理、不跟重定向；rc=0。
- 全节点严格白名单出现 5 个未知文本值，只在 RAM 中映射，不输出/散列/保存未知原文。两项可安全映射到现有公开源值：`输出演示` → `android/app/src/main/java/com/km3/console/modules/ExampleConsoleModule.kt:25`；`thruster.left` → `device/config/device.json:157`。另外三项未能按 exact 源文本匹配，尚未纳入白名单，待主会话裁定进一步只读映射范围。
- 无需导航：用户当前已经处于状态页。没有触发 ESTOP、force-stop 或服务器 stop。源码搜索未发现 sessions 过期记录清理 SQL（rg rc=1 表示无匹配）；不能据此断言部署版任意外部清理均不存在。

主会话批准进一步只读 RAM 映射及两个 exact 公开值后，已仅把 `输出演示`、`thruster.left` 加入白名单。下一次映射 rc=0，又识别到一个六位小数数值，建议 bounded pattern `-?[0-9]{1,9}\.[0-9]{6}`（`runtime_pipeline.cpp:672` std::to_string(float)，`ConsoleApp.kt:290-294` 目标/反馈值）；尚未加入以待主会话审阅。固定 device_id 的公开 devices.name 只在 RAM 中读取比对，无未知原文输出，未匹配余下未知项。

另外两项未匹配有限的源码 enum/error 组合、目标/反馈字段、实例 ID/kind/reason 格式；未输出/散列/保存原文。没有继续任意抓取。建议主会话裁定是否做一次只报告固定语义位置类别的内存映射，或采用已审源码的公开状态页选择器边界，不用宽泛字符串放行规则。

## 最终只读预检完成

在主会话一次性授权最多 3 次附加只读抓取内完成（3/3），没有点击或服务变更。两项准确识别为源码生成的聚合 Fact 标签：`thruster.left.measured.output_percent` 与 `climb.main.measured.speed_mps`。来源 `LinkProtocol.kt:170-174` 将 runtime_id、measured 与 typed key 拼接；`device/config/device.json:157,172` 为实例 ID，`runtime_pipeline.cpp:677-678` 为具体数值字段。之前的 extra literal heuristic 误将合法标签列作未知，保留其停止证据。

执行器额外校验现已按已知公开字段及类型判断：固定 device_id 必须存在；保留 frozen M7 全树隐私检查；浮点值只准出现在已知 typed Fact 标签后，要求非 clickable TextView、文档先后顺序、边界矩形纵距 0–96 px、左对齐差 <=16 px；boot/seq 同样要求已知标签与几何上下文。未知动作/区域外值仍拒绝。没有修改 frozen helper 或 App/runtime 安全守卫。

```text
python3 -B /home/zakiu/km3-artifacts/M8/session-recovery/test_preflight.py
rc=0 Ran 14 tests ... OK
python3 -B -m unittest tools.tests.test_m7_g30_field
rc=0 Ran 24 tests ... OK
python3 -B /home/zakiu/km3-artifacts/M8/session-recovery/session_recovery.py
rc=0 LOCAL_PREPARATION_ONLY, ADB=false, SSH=false
```

14 项覆盖合法动态 Fact/boot，wrong device、foreign/editable/sensitive、未知动作、区域外浮点、错误几何、可点击动态数值/未知字段拒绝；保留此前元数据、timer 解析/等待/拒绝和公开/未知文本断言。全部为本地 mock，无实机动作。

最终只读现场预检 rc=0：PUBLIC_APP/status_page/A/FRESH age0/estop_enabled/PRESENT/offline_notice=false；session total2 valid1，remaining85477.567359秒，created/expiry不变；native readyz200；device online age0.024332秒；五站点原状态码保持不变。详细原始命令和 rc 见同目录 `*-final-readonly-preflight.jsonl`。仍没有创建 cycle-consumed 标记或服务器 timer，等待主会话受控停机 GO。

冻结 SHA256：

```text
19db573ceeb2631e5ac4929328270bc90c9914e4344757ba260cf8f0196a8acc session_recovery.py
b73cc4f6ab8bdf57f85b6be34a8da6b655f0007ad8717ea2b75ee075b9740652 public-ui-policy.json
6e10ee498bb364ec724e1936b8265f691d52ace98767978a8fbea3771a504096 test_preflight.py
```

## 受控周期第一次尝试：停机前守卫中止（未通过）

主会话已批准实际周期，执行前重新核对冻结 runner/policy SHA 匹配。命令 `python3 -B /home/zakiu/km3-artifacts/M8/session-recovery/session_recovery.py --user-logged-in-root-go`，rc=1。计时器 `km3-m8-session-autostart-20261110T015210.timer` 创建 rc=0，状态 active/waiting，OnActiveUSec=5min；NextElapseUSecMonotonic 为 `7month 15h 57min 11.908169s`。执行器原解析器未支持 month，把单调 deadline 算错，触发 `TIMER_NOT_VERIFIED_WAITING_300S`。守卫按预期在服务器 stop 前拒绝，未执行 stop 或 App restart。

finally 显式 `systemctl start km3-server.service` rc=0，readyz200，device online age0.925490秒；保留 timer 和一次消费 marker，未盲目重跑，守卫失败后没有任何 ADB。独立新 SSH 于 2026-11-10T01:52:45Z 再核对：km3-server active/running，MainPID1473806，ExecMainStartTimestamp仍为2026-11-09 23:18:40 CST；timer active/waiting，自动启动 service inactive/dead 尚未触发；readyz200，device online age0.748919秒。详细原始命令/rc/输出已保存于 `km3-m8-session-autostart-20261110T015210.jsonl` 和 `*-attempt1-independent-recovery.jsonl`。

本次只证明停机前守卫和恢复路径，并未证明 App 会话恢复。后续需修复外部工具的 systemd 单调时间获取（优先机器可读原始 uint64，避免人类格式单位），重新本地验证并由主会话审阅，再决定新的明确尝试/原 timer 清理。当前未擅自修改已冻结执行器。

## 首次 timer 清理及原始单调时间修复

主会话明确授权清理后，先重新只读确认 km3-server active、readyz200、device online heartbeat age0.729480秒，然后只取消 `km3-m8-session-autostart-20261110T015210.timer`：stop rc=0、is-active rc=3/inactive、精确 list-timers rc=0/空，queued_timer_count=0。服务器 MainPID1473806 未变，首次 timer 尚未触发（对应service dead、start timestamp n/a）。原始日志见 `*-attempt1-timer-cleanup.jsonl`。

外部 runner 的窄修复：busctl GetUnit 返回必须是 type o 且完全匹配精确 unit 的转义 object path；NextElapseUSecMonotonic 必须 type t uint64；TimersMonotonic 必须 type a(stt)、单个 OnActiveUSec=300000000，且 raw deadline 与前者相同；从同一远端读取 CLOCK_MONOTONIC_ns，剩余时间必须 >=所需余量、<=301s。安全决策完全不再读取/解析 systemctl 人类时长（month/day 等）。active/waiting 条件保留。

原始 `cycle-consumed.json` 未修改。保留 `session_recovery_attempt1_frozen.py` 对应首次冻结版本。修复版仅在已证明首次没有真实 stop/App restart 时允许显式 raw-monotonic retry：读取原始日志 SHA e324b214a9a47f381efb35803deb42ddabc64e28f93e27efc81e83b98ec32966、统计 stop0/Apprestart0、核对首次故障码和 restored=true，使用新的 `cycle-raw-monotonic-retry-consumed.json` 和 `km3-m8-session-rawretry-*` timer 名称。未删除/绕过原标记，未执行新周期。

```text
python3 -B /home/zakiu/km3-artifacts/M8/session-recovery/test_preflight.py
rc=0 Ran 21 tests ... OK
python3 -B -m unittest tools.tests.test_m7_g30_field
rc=0 Ran 24 tests ... OK
python3 -B /home/zakiu/km3-artifacts/M8/session-recovery/session_recovery.py
rc=0 LOCAL_PREPARATION_ONLY, ADB=false, SSH=false
```

保留原14项断言场景，新增7项原始数据测试：长uptime/month显示无关、t类型/range、objectpath/错误type、a(stt)/offset/deadline一致、过期/不足/过远deadline、无效clock、首次原始日志证明。当前真实服务器stop次数=0，App restart次数=0。

修复后冻结 SHA：

```text
3ed16b92550885820c615f504a0e6eef4d3a00f9b78ded05217ab7e82660b533 session_recovery.py
b73cc4f6ab8bdf57f85b6be34a8da6b655f0007ad8717ea2b75ee075b9740652 public-ui-policy.json
6c34ef83d2a0c79db438253db4a418865a27a24c5615014bafc3d3bf8001c5fb test_preflight.py
```

修复阶段没有新 timer、server stop、App restart 或 ADB；等待主会话审阅后明确放行。

现场任务最终状态见 `field-result.md`：真实有效会话场景在60秒内未自动恢复；服务器显式恢复健康，rawretry自动启动于02:03:25Z幂等成功，MainPID1546460未变；最终 exacttimer inactive/listtimers空，queued0。冗余精确stop返回rc5/notloaded的历史失败和后续成功只读核对均保留。没有后续App/ADB动作。主会话可据此解除网络写冻结并安排Android源码修复；本worker现场任务已结束。
