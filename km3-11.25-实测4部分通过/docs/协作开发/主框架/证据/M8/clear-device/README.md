# M8 设备签名解除急停锁存：本地证据

基线 HEAD `d1027211a5aa023da0dc06e8a484209f96610368`。此目录仅含文本证据；构建目录、原始运行器和 ELF 留在 `/home/zakiu/km3-artifacts/M8/clear-device/`。未部署、未 SSH/ADB、未触及真实执行器、CAN/SYNC 或硬件映射；这组本地 mock 证据不代替板端验收。

## 最终命令与退出码

四套配置共同使用 `-DKM3_BUILD_TESTS=ON -DKM3_ENABLE_PROTO=ON -DKM3_DRV_MODEL=pmp4010`，本地主机 `/usr/bin/protoc` 版本为 3.12.4。每个 configure、build、ctest 的精确 argv、cwd、环境、rc、起止时间在同名 JSON；原始输出在同名 LOG。`verification-summary.json` 汇总所有命令，`source-manifest.json` 对每份原件记录路径、字节数和 SHA-256。

```sh
cmake -S device -B /home/zakiu/km3-artifacts/M8/clear-device/build-host -DCMAKE_BUILD_TYPE=Debug -DKM3_SANITIZER=none -DKM3_BUILD_TESTS=ON -DKM3_ENABLE_PROTO=ON -DKM3_DRV_MODEL=pmp4010
cmake -S device -B /home/zakiu/km3-artifacts/M8/clear-device/build-asan -DCMAKE_BUILD_TYPE=Debug -DKM3_SANITIZER=address -DKM3_BUILD_TESTS=ON -DKM3_ENABLE_PROTO=ON -DKM3_DRV_MODEL=pmp4010
cmake -S device -B /home/zakiu/km3-artifacts/M8/clear-device/build-tsan -DCMAKE_BUILD_TYPE=Debug -DKM3_SANITIZER=thread -DKM3_BUILD_TESTS=ON -DKM3_ENABLE_PROTO=ON -DKM3_DRV_MODEL=pmp4010 -DCMAKE_BUILD_RPATH=/tmp/km3-m2-libzmq-4.3.4-tsan-r-build/lib
cmake -S device -B /home/zakiu/km3-artifacts/M8/clear-device/build-arm64 -DCMAKE_BUILD_TYPE=Release -DKM3_SANITIZER=none -DKM3_BUILD_TESTS=ON -DKM3_ENABLE_PROTO=ON -DKM3_DRV_MODEL=pmp4010 -DCMAKE_TOOLCHAIN_FILE=/home/zakiu/km3/device/cmake/aarch64-linux-gnu.cmake
# 对 host / asan / tsan / arm64 各运行；*-build-reviewed.json / .log 均 rc=0
cmake --build /home/zakiu/km3-artifacts/M8/clear-device/build-host -j 4
cmake --build /home/zakiu/km3-artifacts/M8/clear-device/build-asan -j 4
cmake --build /home/zakiu/km3-artifacts/M8/clear-device/build-tsan -j 4
cmake --build /home/zakiu/km3-artifacts/M8/clear-device/build-arm64 -j 4
ctest --test-dir /home/zakiu/km3-artifacts/M8/clear-device/build-host --output-on-failure -V
ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 ctest --test-dir /home/zakiu/km3-artifacts/M8/clear-device/build-asan --output-on-failure -V
LD_LIBRARY_PATH=/tmp/km3-m2-libzmq-4.3.4-tsan-r-build/lib setarch x86_64 -R ctest --test-dir /home/zakiu/km3-artifacts/M8/clear-device/build-tsan --output-on-failure -V
```

| 最终日志 | rc | CTest | 实测耗时 |
| --- | ---: | --- | ---: |
| `host-ctest-reviewed.log` | 0 | 32/32 | 52.18 s |
| `asan-ctest-reviewed.log` | 0 | 32/32 | 70.23 s |
| `tsan-ctest-reviewed.log` | 0 | 32/32 | 74.89 s |
| `arm64-build-reviewed.log` | 0 | 完整交叉编译，未运行 ARM ELF | 见 JSON |

三套消毒器/host 执行中，关键 executable 的断言数一致：core_security 302、core_admission 178、rt_pipeline 13492、estop_latch 119、rt_pipeline_bridge 290、rt_pipeline_discipline 23，失败均为 0。`retained-assertions.json` 记录相对基线删除的既有断言行数为 0。

## 设计落点与覆盖

- `device/proto/km3.proto:54`：普通 COMMAND 的 `CMD_ESTOP_CLEAR=11`；StatusReport 的 22/23/24/25 为 latched/known/reasons/supported，兼容 protoc 3.12，无 optional。
- `device/src/core/security_state.cpp` / `command_processor.cpp`：信任项可选 `capabilities` 字符串数组，缺失无额外能力；保留 root 路径/权限/nlink/schema 校验，只有 `estop.clear` 能力才授权。解除没有停止类 fail-safe 例外。
- `device/src/core/runtime.cpp:518`：在解包/普通派发之前拒绝隧道来源；包括伪装成 ESTOP 的内层 clear。路径 C 和隧道 ACK 均为 ECOMMAND_REJECTED，运维审计分别写 `estop_clear_requires_direct_path_a` / `estop_clear_tunnel_forbidden_requires_path_a` 说明原因，不扩展 ACK schema。
- `device/src/middleware/runtime_pipeline.cpp:409` / `:568`：Host 全部停止确认及独立新鲜零反馈，RT prepare → 非 RT durable intent audit + running → RT commit → 最后 epoch/deadline/readback 复核 → Host 门禁解除；不 Submit、不恢复目标/旧队列。
- `device/include/km3/middleware/rt_bridge.hpp`：RT 全部为有界 POD SPSC。每个新 STOP 递增 epoch；commit 的累计 health 必须先发布，再发布结果。health 满时保留一个 POD 结果并重核新 STOP/过期，不阻塞、不分配。
- `device/src/middleware/estop_latch.cpp:217`：签名审计追加意图，不冒充成功；审计/状态 fsync 完成前不解除。running 崩溃留下 unclean_restart，正常 shutdown 仍重新锁存；root 清除工具保留。
- core 同一 boot 的解除只接受精确 clear 路由、STOP fence 未变、deadline 未过且源 sample_seq 超过最近锁存的成功状态。ACK 与 RESULT 同批到达也依靠源序号；旧 mock、延迟 clear RESULT、新 STOP 或 RT 重启均不开放新锁存。

负向覆盖：未签名、篡改、未知密钥、无 capability、capability/schema 类型错误、过期、墙钟未同步、重放、容量、路径 C/隧道、priority=1/外层 ESTOP、非锁存、write_ack/unknown、任一实例缺失/陈旧/未来/无效/运动反馈。成功覆盖：durable running + 审计、仍停止、无额外 Submit、正常重启 relatch。并发/故障覆盖：prepare 后新 STOP、durable running 后新 STOP/过期、commit health 满、旧排队 setpoint 丢弃、审计 fsync/状态 fsync 失败、文件大小满、symlink/hardlink/权限拒绝且不截断。

实际循环纪律 seam：FIFO 区间和 prepare/commit 的 allocations=0、IO=0、locks=0。最终原始 host 最大迟到 179 us，ASan 3006 us，TSan 65 us；这是本机模拟调度/消毒器观察，**不是板端 PREEMPT_RT 性能验收**。两秒 persistence stall 中实际 mock STOP 的 host 观测为 replay 1755 us、safety journal 6706 us，且均在 stall 解除前执行；其他模式原始数值见 summary。

## 历史失败与修正

保留全部先前命令输出：`host-build-3` 的测试辅助函数在非 void 中用了 void-return REQUIRE，改为 CHECK；`host-ctest` 的新 tunnel fixture 未设置外层 protobuf seq_num，被现有帧守卫关闭，补正确序号后全过；`asan-ctest-final` 的 rt_pipeline 触及原 30s CTest runner 上限。消毒器 runner 改为与既有 TSan 相同的 90s，所有运行时 deadline 和既有断言保持，最终 ASan32/32。独立复核的 commit-result/health 竞态已修复，并由确定性饱和测试证明。manifest 首次被 git 非 ASCII 引号路径绊住，改为 NUL 分隔精确读取，见 `manifest-retry.json`。

## 产物与现场前提

`source-sha256-reviewed.json` 冻结 23 个本任务源码/架构文件，`arm64-sha256.json` 冻结 ARM64 ELF；`arm64-elf.log` 确认 aarch64。供后续主会话核对，未授权本 worker 部署。

| ELF | SHA-256 |
| --- | --- |
| km3-core | bf4145876695cd576ca8416674181ca8cb32ac53e2949ce4d98c2b205548159d |
| km3-rt-controller | 59a9cf9e2707ba73701fa6b972b99aca3e7fd714e18d3a74cdcdd60d42e02f24 |
| km3-clear-estop-latch | c783fa6004343699d80fa6c10c986891cb0d80796e9ba4936859a12b39c605c1 |
| km3-video | c6071af10af0ae57215c926071c6d2f828f7e131c1729cf40b49a30b71e2d205 |

无配置/硬件映射变动；既有 mock 实例已配置 feedback_reached。签名审计路径为 `<estop_latch_file>.signed-audit.jsonl`，默认 `/data/km3/state/estop-latch.json.signed-audit.jsonl`。状态目录须 km3 属主0700，审计须同属主精确0600、普通文件、nlink=1、无符号链接，整个新记录必须在 64 KiB 内，满则 fail-closed。root 历史 `.audit.jsonl` 0600 文件分开保留，km3 不必可写它。现场预检应核对这些元数据和剩余空间；实际授权 key 只可按用户批准的那一项 capability 修改，并保持 SPKI/key_id 和元数据字节/值不变。

尚未由本 worker 证明：真实板端文件属主/磁盘行为、部署回滚、App 两轮解除、CAN TX=0、服务最终状态；由主会话另行验收。离线未同步墙钟时普通运动与解除仍拒绝，本地时间源仍待用户决策。

清理：无 worktree、远程动作或提交。已删除唯一确认属于本次 ASan timeout 的 `/tmp/km3-rt-pipeline-ahPFsr` fixture；其他源文件/历史目录未清理，外部构建与原始日志作为交付有意保留，详见 `cleanup.json`。
