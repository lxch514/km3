# M6 B→C 正式 App 命令验收 003

2026-11-08 正式 App 经路径 B 发出一条 `thruster.set_output`，目标 `thruster.left`，`output_percent` 为字符串 `"1"`，唯一命令 ID `01a1bb0d-9a9f-72a4-b72c-6ce15fe3bd93`。用户已核对完整正式 TEE key `0221f9798d83445e8e26f71c112641d6fc1ff35f14c04872866eade5084a76e9` 并批准授信；实际完成信任预置及仅 core 重启，core PID 5803。此前用户本人登录 007、重启后设备页恢复及管理员 zakiu 的 v3 恢复已完成，见[登录及指纹记录](M6-G30-登录恢复与指纹确认-007.md)与[验收矩阵](验收矩阵.md)。

原执行实际发送一次，56 条命令回执；20 秒视口内看到第 6 步 ACK，未看到 RESULT，执行 `shell_rc=1`，且一次 `ui-memory` 的 uiautomator rc=124。此失败及停止结果保留，不重发。[原始交接](证据/M6/formal-bc-positive-003/execute-once-001/handoff-result.json)、[原时间线](证据/M6/formal-bc-positive-003/execute-once-001/timeline-summary.json)。随后只读续验 29 条命令全 rc0，一次滚动后同一 UUID 的第 7 步显示 RESULT，`execution_state=confirmed`、`completion_basis=feedback_reached`；新发送 0。[只读续验](证据/M6/formal-bc-positive-003/readonly-timeline-001/result.json)。续验结果不改变原执行 rc1。

VPS 只读关联显示命令数 1、attempt 1 且 accepted，状态 completed、pending 0，结果 success/EOK，同一目标和上述确认字段；ACK 与 RESULT 分别为 20:06:33.479913 和 20:06:33.498697（+08:00）。OpenSSL 对实际 G30 公钥和实际签名验证 rc0、`Verified OK`；九字段规范化范围及命令见[root 独立验收](证据/M6/independent/formal-bc-positive-003/root-command-acceptance.json)，[服务器原始结果](证据/M6/independent/formal-bc-positive-003/command-result001.stdout)。

同 RT boot 的 IPC 前后各 3 个样本，边界 submit 0→1、dispatch 0→1、stop 0→2；两次 stop 请求的原因不能唯一判定。[计数对照](证据/ARCHIVE-INDEX.md#entry-7236d3f0d03b5b67753e)。板端前后快照未见配置、信任、服务 ELF 等变化，can0/can1 TX packets、bytes、errors、dropped 均为 0；这些结果不构成物理驱动动作验收。

当前主 APK SHA256 `f3059b38b6586faf774d127492bfe43981ecf1d8da1f3cd9f34ff80b80c9a37a`，测试 APK `844c38e047f468a8e84e0f7cd4ef91089e32283d7a98e9f962e563a13db252e4`；6 套 JVM 45 项 rc0，升级后五次新鲜 header 观察详见[接收时间修正](M6-G30-接收时间显示修正.md)，不把旧包仪器测试视作新包测试。

该正向实例不完成完整 B4：篡改、重放、过期和真实 VPS 改写尚未验收；旧未签名与未授权负向证据保留。B5 原 nonce 脚本 rc1 和 provider 自动审查拒绝修正均保留，见[B5 记录](M6-B5-nonce重放验证.md)。C6 006 冻结为 195 源码、182 公共项、235 checksum，phase1 已完成，006 首次激活失败并回滚；007 激活成功但 phase2 因目标样本未知停止、原 phase3 保持关闭，原 RT 已恢复，完整接入待验。[最新诊断](M6-C6-007-真机显隐与时间诊断.md)。光纤 A 及物理拔插/回切按用户决定暂缓；三路径急停总体待验，B/C 急停未被用户明确暂缓，不以 B→C 正向命令替代。D7 七项本地 rc 为 0/0/0/0/1/0/0，OD 失败为既存；[本地机检](M6-最终本地七项机检.md)和[旧站只读回归](M6-旧站与服务器只读回归.md)仅覆盖其列出的 HTTP、证书、选定进程及容器字段，不代表完整业务验收。

C6 最新现场记录：phase1 rc0/pass，两 mock available、C6 absent，[回执](证据/M6/C6-public-ui-001/phase1/receipt.json) SHA256 `b8dffb12e181169bd18b5acf6ff3e588e8749834eaf709cdd99c8399c11c7510`；87 次 ADB 全 rc0、1 次导航、8 次滚动、0 条业务命令。[上传回执](证据/M6/C6-runtime-001/binding006/upload006-001.receipt.json)四文件 rc0，上传阶段未执行 ELF；[首次激活](证据/M6/C6-runtime-001/binding006/activate006-001.result.json) rc1，ldd 与 validate-config-only rc0，候选健康检查 unexpected executable path 后自动回滚。实际失败 exe 未记录，pre-exec 竞态仅为推测；健康检查修正正在本地准备。root [独立验收](证据/M6/independent/C6-current006/root-rollback-acceptance.json)及[板端](证据/ARCHIVE-INDEX.md#entry-54144b6768cdde41bdf2)、[服务器](证据/ARCHIVE-INDEX.md#entry-f45d936bcbbcaaa75320)只读输出确认原 config/current/RT ELF 恢复，RT 6891、core 5803、video 2221，CAN TX 全0、trust 不变、journal flags 全 false；VPS 新 RT boot `7a161e01…` online、pending 0。phase2/3 未完成，短暂候选运行不计为通过。

D7 [root 独立复核](证据/ARCHIVE-INDEX.md#entry-477928cb07a1876935d5)复核 17 项哈希、7 项 HTTP 及 3 unit/6 container 实际字段一致，范围仍限已列字段。

C6 后续 007 的实际激活、phase2 停止、时间诊断与原 RT 恢复见[独立记录](M6-C6-007-真机显隐与时间诊断.md)；原 006 失败记录保留。B4 工具 002/003 仅本地准备、实际执行 0。
