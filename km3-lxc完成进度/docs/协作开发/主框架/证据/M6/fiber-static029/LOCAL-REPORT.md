# fiber-static029 本地工具交付

本轮只写两个获准新目录；未执行 SSH、ADB、VPS访问、部署或真实硬件通信。主工具、隔离测试、现场配置快照与使用说明位于 `tools/testing/fiber-static029/`。旧工具及业务源码未改，无 commit/push，无 sudo。

主工具冻结 SHA256：`e048e91a9cd31f06b20c6cca44ae6fe544d40ac377dab46fb8c0ca7bc0c51274`（55611 bytes）。

配置快照 SHA256：`4705c1461d710e620247bb5ced278012f78149d1f99325804ec346e678dd705c`。它是前置约束，并不表示本轮对设备进行了重新取证。文件 hash/metadata 由只读 worker 的 2026-11-09 02:53:42 UTC 公共结果提供；observer 各层目录 uid/gid/mode 由其 03:07:23 UTC 唯一授权 lstat 提供；进程 ELF/代际来自主会话既有绑定。工具对任何漂移拒绝，不自动替换事实。

实现包含本地 plan、板端只读 dry-run、精确审核计划 gate 的一次 apply、失败尽力回滚，以及成功后的独立 rollback-dry-run/一次 rollback。仅更改 profile 的第二 IPv4 地址与 device.json 的一个 listener 字符串，原字节及 uid/gid/mode 保留；备份位于 apply 才创建的独立 root0700 `/data/km3-fiber-acceptance`。不修改 DHCP、eth0、RT/video、ELF、replay、key、instances、proto、audit 或 commands。

运行期只用单文件 `nmcli connection load` 与指定直连接口 `nmcli device reapply`，无 connection up/NM restart；本地未证明现场 NM 能接受这次 reapply。若拒绝或任何核验失败则恢复原 profile/device 字节与旧 eth1 runtime 地址，只有已尝试 core restart 才再次 restart core；不自动改用其它网络激活方式。成功后的显式恢复绑定原 receipt/backup/plan、当前两文件 after SHA、新 core 代际与 RT/video 不变，并只恢复原配置。

observer 逐层 openat/no-follow，精确校验祖先 metadata；最终 root:999 0550 单链接 regular ELF 用全字节 SHA 与读取长度验证，再保持同 FD 降权执行，避免路径替换。实测 size 进入 receipt。FD 检查只 readlink 三个已绑定进程，不打开/复制/读取 FD 目标；物理设备负夹具验证拒绝，summary 单独记录，hardware_fds_none 是实测结果。

最终本地命令：

```text
python3 -B -m unittest discover -s tools/testing/fiber-static029 -p test_*.py -v
EXIT_CODE: 0
Ran 33 tests
OK
```

完整原始输出见 `local-tests-final.log`。覆盖六个变更边界故障恢复、partial rollback、显式恢复单次 marker、当前文件/新 core/RT/备份漂移拒绝、字段逐字节保留、metadata、过期/未来/bool proof 拒绝、三帧计数、watchdog 实测 delta、管理网络/网关拒绝、默认零子进程网络、本地相对 spec、安全 FD 与 observer inode 替换窗口。

`python3 -B tools/testing/fiber-static029/fiber_static.py plan --spec tools/testing/fiber-static029/board-spec.snapshot.json` rc0，原始 JSON 见 `local-plan.json`，明确 network_calls=0。源码 `compile(...,'exec')` rc0；限定路径 `git diff --check` rc0（新目录未跟踪，该检查不替代代码测试）。

失败与重试保留在 `local-test-history.md`。旧 31-test 成功输出保留为 `local-tests-31.log`，没有把失败改称通过。

下一步由主会话执行：新 scope VPS 只读 pending0 proof → 固定 spec/tool 的板端 dry-run → 独立审核计划 → 精确 SHA/gate apply。具体完整命令在工具 README。proof 的 receipt/selection 都必须在板端核验时 fresh≤120秒；超时重新取得 proof 并重做 dry-run，不绕过新鲜性。任何进入备份阶段的失败 scope 不重试。

尚未验证：现场 reapply、真实备份/重启/恢复、G30新IP到新listener连通、App绑定与三端业务。未主动ARP/ping，不能证明全网无地址冲突；VPS pending0和三帧稳定不能证明core内部queue为空；断电/SIGKILL无法保证自动恢复。core restart可能让mock watchdog计数增加，receipt如实记录delta，不假定跨restart为0。

清理状态：无本轮远端artifact；临时测试目录均由 TemporaryDirectory 清理。新源码、spec、README及本证据目录有意保留；无生成 pycache/编译产物。
