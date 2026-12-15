# run-002 宿主 mock 复核

原始执行命令见同目录 `command-ledger.json` 及 `../HANDOFF-run001.md`；外层命令按 HANDOFF 的 exact command 执行，`outer-rc.txt` 为 2，stdout/stderr 完整保留。runner 原始统计为 27 passed、0 failed、3 pending、177 assertions，见 `summary.json`、`scenarios.json`、`assertions.json`。不得将 rc2 改作 rc0 或把三项 pending 计入进程通过。

启动前脚本六项清单与 integration 的四个 ELF 哈希均匹配；`artifacts.json` 和 `artifacts-final.json` 完全相同。四 ELF SHA256 依次为 core-fixture `096fb6bb4088bbfd6ca5939157721546ab9217331c29f4f54a906a9027dabeb8`、production core `9644853a6d548e66734fedb59b8faa9f12a707a523fc1fff7c9711d5cfd33a7a`、RT `20b2749c532a21ae9e3e49aa2b38a831265143b6514392a4be7e8834c14d1ff4`、video `e65fe4e72343c95837599573c540664f2cbaa71136be22167b68a8c9b1f767f6`。

- 假 core 注入临时 TrustedKeys，真实 localhost TLS1.3/Ed25519 F4 通过，生产 core 对 UID1001 临时授权文件返回 rc2 并报告 root 授权路径守卫；这不是生产 root:km3 正向信任链。
- A seq42 的 ACK 和 RESULT 序号均为42，按该顺序到达；正向 Submit 0→1。七类初始拒绝 Submit 均为 1→1；无签名、篡改 ESTOP 在看门狗不活动窗口中 Submit 3→3、Stop 3→3。此为窗口计数而非逐请求 trace。
- C 本地权威/篡改拒绝各 Submit 3→3，C 正向 ACK→RESULT confirmed，重启后 F4 重新认证和高水位重放拒绝通过。A 500ms watchdog 采样到 0.553s、C 切换后 3s watchdog 采样到 3.914s（均含状态采样预算）。
- 非法 command 30次被拒仍在 30.009s 断开；关闭本次假 C 后 A ACK→RESULT 约0.090s，三次新鲜状态间隔 1.0082/1.0086s。
- 单 pending 配置中首命令实际 Submit 0→1，随后 core pending 存储满时第二条 ACK=false EDEVICE_BUSY，P1 仍通过、普通 Submit 总量不增、Stop 0→6。此为 core 前置容量情况，不证明 Host 接收后拒绝转 RESULT，也不证明 normal64 ring 真满。
- 独立 unconfirmed fixture 返回 Unknown/unconfirmed，独立 ESTOP 的聚合 Unknown 与每实例结果保留。
- 九份 syscall trace 对配置未绑定的物理 marker：open/openat/openat2=0、AF_CAN=0，INET connect/bind 均 loopback；fstat 元数据查询不是 open。

子进程 rc 在 `command-ledger.json`。初始化0，production 信任负例2，core 四次均0，video0，isolated RT0；主 RT3 和 single-pending RT3 的 stderr 分别为 `shutdown retained undelivered IPC: normal=0 stops=0 replies=0 safety=3` 和 `safety=8`。改进的停止顺序仍未排空这两批安全事件，integration owner 确认这是关闭期未获 durable core ACK 的 EBusy，非物理 mock stop 失败；本轮 core 仍存活时也出现，具体未 ACK 原因待排查，不能当正常退出；独立 Unknown 的 RT 实际为0。`cleanup-independent.json` 记录所有 strace 子进程 PID 不存在，两个 listener 45289/46131 connect errno111，两个临时私钥不存在；fixture 目录保留公开配置、journal 和 socket 文件；runner 自报 heartbeat/cloud threads 已退出。

三项 runner pending 的分层候选证据：`device/tests/test_core_security.cpp` 的 TestAdmission 未同步 Clock 和 TestPersistenceAndResults 无效 success/basis；`device/tests/test_rt_pipeline.cpp` 的 `normal64_ring_really_full_still_performs_p1_before_rt_step`。`../../integration/final-v2-none-ctest.log` 报 core_security 134 checks/0 failures、rt_pipeline 1216 checks/0 failures（含该名称）、总27/27。两个测试源 hash 匹配当前 216 项 source manifest `dafd2d25...`。integration owner 确认该日志绑定 v2；HANDOFF 所记 `99670b4a...` 为 v1，v1→v2 改动测试工具代码，两版的三项相关断言未变，四个生产 none ELF hash 相同。故三项分别标记 covered_by_unit；原始 runner 仍为 3 pending，不能算作进程通过。
