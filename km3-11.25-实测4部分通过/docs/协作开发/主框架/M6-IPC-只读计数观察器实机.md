# M6 IPC 只读计数观察器实机取证

当前状态：主会话审阅后，已按冻结计划完成恰好一次上传和一次真实状态端点的被动 SUB 采样，观察器收到 3 条有效样本并 rc=0。此结果证明本次冻结观察器对当前发布端的被动兼容性；零计数仅为基线，B4、field 14 正向变化和实物验收仍未成立。

## 授权后实际执行结果

主会话审阅记录为 `independent/bc-ui/root-ipc-live-plan-review-001.json`，批准绑定 `plan-001.json` SHA256 `8005328ef2121cfb91bfedbfbd8816aadd8f9df9ec6fe90561f7ecc9d83bca9d`、冻结 staging 脚本及 ARM64 文件。`execution-001.started.json` 记录一次执行边界；没有重传或重跑观察器。每一步完整 SSH argv、stdin SHA256/大小、时间、rc 与原始输出分别保存在 `before-001`、`stage-001`、`post-upload-hash-001`、`ldd-001`、`runtime-001`、`after-001` 的 receipt/stdout/stderr 文件中；这六步实际远端 rc 均为 0。

上传后 SHA256 匹配冻结值，ldd 完整解析且无 `not found`。`runtime-001.stdout.ndjson` 保留 3 条原始样本；实际命令为：

```sh
timeout --signal=TERM --kill-after=2s 8s runuser -u km3 -- /data/km3/acceptance/ipc-observer-20261108T0045Z-88945bb1/ipc-state-observer --endpoint ipc:///data/km3/ipc/state.sock --device-id km3-test-17362708709642891524 --samples 3 --timeout-ms 5000
```

| 样本 | sequence / sample_seq | sample→observed 单调时间差 | submit / dispatch / stop |
| --- | --- | --- | --- |
| 1 | 2117 / 2117 | 299 µs | 0 / 0 / 0 |
| 2 | 2119 / 2119 | 206 µs | 0 / 0 / 0 |
| 3 | 2121 / 2121 | 195 µs | 0 / 0 / 0 |

源采样窗口 2001761 µs；device_id 相同，状态 boot UUID 为 `7f964b4d-1a6e-4f2c-ba39-d0b1efefa4e6`，三条一致。该值是发布端的运行纪元，不等同于 OS boot UUID `cc2ae7fd-f426-4b7c-9c2a-5648bfd8cec3`；两者分别保留，不强行视作同一标识。冻结观察器 rc=0 表明其 schema=2、clock_domain、UUID、身份、序列、单调新鲜度与非倒退计数检查实际通过。序列允许跳跃；PUB 样本不保证连续送达。

前后实际 JSON 对比表明 OS boot、配置哈希、状态端点、UID/GID、四个单元及 PID/启动单调时间/运行 ELF、信任 SHA/keys=0、can0/can1 四个 TX 字段均相同。socket inode/owner/mode 与 IPC 父目录也不变。暂存产生预期变化：`/data/km3/acceptance` 新增 root:km3 0750，唯一子目录与 binary 按计划创建；`/data/km3` nlink 从 7 变 8，磁盘使用相应增加。仅引用这些实际读取的字段，不据此保证所有系统状态完全不变。

保留两次本地包装层检查失败：首次全量 JSON 相等断言因运行中磁盘使用增加 24 KiB 而 rc=1，在任何暂存前停止；改为核对授权要求的安全字段并单独核对余量后，使用仍在 180 秒内的同一次 before 快照继续未使用的上传授权。第二次在上传、运行和 after 全部完成后，全量 endpoint_metadata 相等断言因上述预期 nlink 变化 rc=1；没有重试板端动作。原始 `before-after-comparison-001.json` 和 `runtime-validation-001.json` 保留 false 标记，`adjudication-001.json` 提供后续纯本地逐字段核对，确认无额外差异。`pre-stage-drift-001.json`、`after-drift-001.json` 与 `validation-001.txt` 保留错误及解释，不覆盖成“全流程 rc=0”。

已按授权保留已知 SHA256 的观察器供后续负向场景使用，位置为 `/data/km3/acceptance/ipc-observer-20261108T0045Z-88945bb1/ipc-state-observer`，root:km3 0550；没有启动持久服务或写板端运行输出。无需立即回滚；需要移除时只删除 SHA256 匹配的本次 binary 和空的本次目录，保留本地原始 NDJSON 与其他证据。没有进一步板端操作。

## 上传前只读证据

证据目录为 `证据/M6/ipc-observer-live/`。`readonly-001.receipt.json` 保存 SSH argv、输入脚本 SHA256/字节数与退出码；`readonly-001.stdout.json` 是原始板端 JSON，stderr 为空，SSH rc=0。输入脚本 `board_readonly.py` 仅输出白名单元数据，没有读取密钥、环境或命令端点。配置文件整体只在内存解析与计算 SHA256，不回显内容；信任文件只保留 SHA256 和 key_count。

- 序列号 `f0f4bb9470d87104`；boot_id `cc2ae7fd-f426-4b7c-9c2a-5648bfd8cec3`；device_id `km3-test-17362708709642891524`；配置 SHA256 `054564a1c8e6799457e0039ce7c950d4cb37dcb6f35573aaa53476dd90120503`。
- 从实际配置仅提取状态端点 `ipc:///data/km3/ipc/state.sock`。所有路径分量均无符号链接；socket 为 UID/GID 999、0600，`ipc` 目录为同一账户、0700，现有 km3 UID/GID 均为 999。
- `/data` 为 ext4 挂载，来自 `/dev/nvme0n1p1[/km3-data]`，可用 232438200 KiB。`/data/km3` 为 km3:km3 0750；`/data/km3/acceptance` 不存在。
- 四个 km3 单元 active/enabled，RT/core/video PID 为 1207/2220/2221，NRestarts 均为 0；实际运行 ELF 与主会话冻结的三个哈希一致；输出 fd 1/2 指向 `/data/km3/logs/`。
- 信任文件 SHA256 `5cff4fb016c787cc89814c735ca9bd93eba3882a8c25af9040122eabf1f9b93d`，keys=0。can0/can1 的 sysfs TX packets/bytes/errors/dropped 均为 0。这只是本次快照，不是观察窗口的前后差证明。
- `ldconfig -p` 可见 AArch64 `libprotobuf.so.23`、`libzmq.so.5`、`libstdc++.so.6`、`libgcc_s.so.1`、`libc.so.6`。本地 readelf 动态依赖记录在计划中；上传并验证哈希后仍需用 ldd 检查可信 ELF 的完整解析结果，此处为上传前结果；授权后的 ldd 和实际协议验证见上文。

## 审阅时冻结的具体步骤（现已执行一次）

本地运行 `python3 docs/协作开发/主框架/证据/M6/ipc-observer-live/plan.py` 只打印计划，不调用 SSH、不创建板端文件；`plan-001.json` 为本次实际生成结果，包含每一步完整 argv、输入文件 SHA256/大小和固定目标路径。脚本会核对观察器 ARM64 SHA256 及主会话 review receipt 中五个源码/协议文件 SHA256。ARM64 文件为 `/tmp/km3-observer-arm/ipc-state-observer`，716768 字节，SHA256 `88945bb1fa5c0287fa7fe0ca6288aa1a94f4d64ffc41326ac2598512fa64178a`。

以下是当时提交审阅的固定步骤；主会话随后授权恰好一次上传和一次被动采样，结果见上文，不能据此自动重跑。

1. 重新通过同一只读脚本保存 `before` 快照，核对身份、boot、配置、运行 ELF、信任、PID/启动单调时间和 TX 元数据。若发生漂移先停止。
2. 执行计划中的 stage argv：SSH 远端 `python3 -c <stage_binary.py完整源码>`，subprocess 的 stdin 直接传本地 artifact 原始字节，超时 30 秒。只记录 argv、stdin SHA256、大小和返回码，不将二进制或 base64 回显到记录。远端脚本先在内存核对输入大小/哈希、身份、配置、boot，再通过 O_NOFOLLOW 目录 fd 与独占创建操作暂存。新父目录 `/data/km3/acceptance` 为 root:km3 0750；唯一新子目录 `/data/km3/acceptance/ipc-observer-20261108T0045Z-88945bb1` 为 root:km3 0750；新二进制为 root:km3 0550，拒绝覆盖已有子目录和文件。脚本核对输入哈希及已落盘文件哈希/权限/nlink。仅创建这些新文件，无备份需求。
3. 单独 `sha256sum` 复核上传目标。确认与冻结哈希一致后，再执行计划中的 `ldd <目标>`；依赖解析失败即停止，不安装库或修改环境。
4. 执行计划中的 `timeout --signal=TERM --kill-after=2s 8s runuser -u km3 -- <目标> --endpoint ipc:///data/km3/ipc/state.sock --device-id km3-test-17362708709642891524 --samples 3 --timeout-ms 5000`，SSH 外层 subprocess 超时 20 秒。原始 stdout NDJSON、stderr、argv、目标哈希及 rc 保存至本地证据目录。观察器不向命令端点发送 Request；SUB 协议仍会有订阅握手。无需在板端写运行 stdout 文件。
5. 保存 `after` 快照并逐字段比较前后进程/启动时间/ELF、配置、信任和 CAN sysfs TX；验证三条样本、同 boot/schema/device、递增序列和单调时间、计数不倒退。错误或超时保留原始证据，不将无输出解释为零。确认无服务或配置变化不能单凭观察器 rc=0 推断，须引用实际快照比较。

目录描述符防止暂存时跟随符号链接，但 `/data/km3` 属于 km3，km3 能重命名其下的 `acceptance`。后续 ldd/runuser 使用固定路径，权限核对并不构成抵御并发路径替换的原子防护；计划依赖该账户与现有服务可信、期间不替换路径。不得通过修改其目录权限或服务来消除此限制。

回滚只针对本次已知目录和匹配冻结 SHA256 的二进制：先核对每级类型/owner/mode、binary nlink=1 和 SHA256，再删除该文件及空的唯一子目录。若父目录由本次创建且仍为空，才可 rmdir 父目录；存在未知文件或哈希不匹配则停止。脚本故障时不自动删除，保留原始错误以供检查。不得删除 `/data` 既有证据、日志或其他程序；已经保存的 NDJSON 必须保留。授权后新增 binary 与目录按要求保留；本地 Python 语法检查缓存已移除。

## 结论边界

主会话已完成观察器源代码审阅与 20 个实际本地 IPC fixture，见准备报告与 `independent/bc-ui/root-ipc-observer-review-002.json`；本阶段没有重复或扩充这些用例。本地计划的语法及哈希检查 rc=0，详细记录在 `validation-001.txt`；一次本地父路径索引错误已修正并保留记录，未触发板端操作。

本次三条真实样本通过，只能证明这次冻结程序在此 boot 与状态端点的实际被动兼容性及观察窗口计数。proto3 非 optional 标量无法区分未编码字段与编码零，零 submit/dispatch/stop 不能证明发布端实际发送了 field 14，更不能代替 B4 的授权正向命令与前后零增量取证；field 14 的正向变化证据仍需后续获准的命令场景。当前任务不操作 G30、信任、CAN/RS485/NMT/SYNC、服务、网络或时钟。墙钟 NTP 是否同步不影响同机 monotonic 采样有效性，但墙钟来源仍应原样记录，不能宣称时钟已就绪。
