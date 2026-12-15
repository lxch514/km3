# fiber-static033 独立本地修复

033 从冻结且已 review 的 029 四个文件逐字节复制后修改；复制前验证旧主工具 SHA256 为 `e048e91a9cd31f06b20c6cca44ae6fe544d40ac377dab46fb8c0ca7bc0c51274`。029 的源码、33-test 与唯一 dry-run rc1 证据保持不变。新的现场 spec 仅将 scope 改为 `fiber-static033-main`；其余前置事实不更新、不猜测。

新主工具 SHA256：`5436876a7a9a2dab128d6b4ffbba55f2a805664959c48797f5f4b46e4bd75d8e`（57635 bytes）。新 spec SHA256：`a3a8f0ae62effa4eb87375d780f5b231d63fc2143f1bfa8e9c6dfd3513ad3945`。精确变更见 `clone-source.diff` 与 `clone-spec.diff`。

029 失败来自运行 ELF 的命名部署目录 root-owned 祖先假设不适用；该失败发生在只读检查，未产生计划/变更。033 不 chown 目录，也不放宽任意路径检查：仅使用原 026 已验收的 `/proc/<已核对PID>/exe` 内核入口测实际运行文件，保留 exe_link 精确路径、ELF 固定 SHA、PID/starttime_ticks/unit monotonic/NRestarts 绑定，并在测量前、打开后、读取后再次验证运行 inode、路径与同一代际。程序字节只流式 hash，不执行。返回的 executable_inode 参与审核计划稳定比较。

profile/device/backup 等全部写入守卫未改，observer 的 openat/same-FD/root:999 0550/fixed-SHA、只读 FD 元数据与禁止 FD 内容读取、两个软件 mock、CAN DOWN/TX0/RAW0/BCM0、proof freshness/bool/schema、独占无 commands、事务/回滚/单次 marker 等规则保留。仅增加一个共用 bind_generation 比较函数，以便直接验证错误的 expected PID/start/mono/restarts 拒绝行为；逻辑与原 snapshot 的内联比较完全相同。

本轮没有 SSH/ADB/网络访问、部署、apply 或真实硬件动作；没有修改 Android、旧 029 或任何业务代码。

本地命令与结果：

```text
python3 -B -m unittest discover -s tools/testing/fiber-static033 -p test_*.py -v
EXIT_CODE: 0
Ran 39 tests
OK
```

完整输出见 `local-tests-final.log`。原 33 项全部保留；新增 6 个测试方法覆盖：真实 root 目录系统 sleep 与当前普通用户目录临时同 ELF，经实际子进程的内核 exe 测量得到相同 hash；错误 ELF/path；expected PID/start/mono/restarts；测量中 PID/monotonic/restarts/path/startticks 改变；inode 打开前、读中、读后变化均拒绝。测试只运行系统 sleep，不运行业务设备程序；子进程均 terminate/wait、临时目录清理。新增测试首次执行即 rc0，无失败/重试掩盖。

下一步必须由主会话先 review 新源码/差异/本地证据，再授权新 scope 的全新 VPS proof 与只读 dry-run；旧 031 proof 已过期，033 不读取、复用或改写其时间。当前没有 033 设备事实、plan hash、after hash 或 apply 验收结果，不能由本地测试推出现场成功。

清理：没有远端 artifact；本地临时子进程/目录已回收，无 pycache/编译产物。源码、spec、README、精确 diff 和证据有意保留。
