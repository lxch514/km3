# device — 设备端（TL3588）

C++17，原生部署（systemd），交叉编译到 aarch64。
架构见 `docs/架构设计/设备端程序架构.md`，实时纪律见 `docs/架构设计/开发规范.md §1.4`。

## 构建

```sh
# 本机（跑单元测试）
cmake -S device -B build-host -DCMAKE_BUILD_TYPE=Debug
cmake --build build-host -j && ctest --test-dir build-host --output-on-failure

# 注意：build-host 仅用于设备端本机测试；服务器端用 build-server（见 server/README.md），
# 不要共用同一目录，否则第二份 CMake 缓存会覆盖第一份。

# 交叉编译到设备（工具链路径必须是绝对路径）
cmake -S device -B build-arm64 \
      -DCMAKE_TOOLCHAIN_FILE="$PWD/device/cmake/aarch64-linux-gnu.cmake" \
      -DCMAKE_BUILD_TYPE=Release -DKM3_SANITIZER=none
cmake --build build-arm64 -j
```

`-DKM3_SANITIZER=` 可选 `address`（ASan+UBSan）、`thread`（TSan）、`none`。
两者互斥，必须二选一。

## 结构

| 路径 | 内容 |
| --- | --- |
| `include/km3/spsc_ring.hpp` | 实时/非实时边界的无锁环形缓冲（**核心原语**） |
| `include/km3/rt_types.hpp` | 可进环形缓冲的定长 POD 记录 |
| `src/apps/rt-controller` | 实时控制进程（绑 CPU4-7，SCHED_FIFO） |
| `src/apps/core` | 网络 / 配置 / 日志 / OTA / 采集（绑 CPU0-3） |
| `src/apps/video` | 视频采集与编码（独立，因会背压） |
| `proto/km3.proto` | 与前端共用的协议定义 |
| `deploy/systemd/` | 四个 systemd 单元 |
| `deploy/70-km3-serial.rules` | 串口权限，按设备身份授予 |
| `config/device.json` | 配置模板 |

## 实时路径规则（违反即失去实时保证）

RT 线程内禁止：动态分配、加锁、文件 IO、日志格式化、网络收发、序列化、相对睡眠。
跨边界只走预分配无锁环形缓冲；满时丢弃并计数，**不得静默丢弃**。

## 硬件事实（详见 `docs/架构设计/实测基线.md`）

- CPU0–3 是 A55，**CPU4–7 是 A76**；实时绑大核。
- 主板 CAN 仅 CAN 2.0B，**不支持 CAN FD**；CANfd 设备须走 USB 转 CAN。
- 旧板历史记录为根分区仅剩 4.2 GiB；新板容量以 `docs/架构设计/实测基线.md` 为准。日志/缓存/录像必须落 `/data`。
- 摄像头、USB-RS485、USB-CAN 模块**当前均未接入**。

## 状态

历史骨架阶段记录：HAL、总线驱动、网络层当时待实现。现已实现软件 mock 主框架并部署 P0；真实执行器尚未验收。

## 配置与安全状态

下列键在 `device/config/device.json` 的相应对象下配置；字节上限按原始字节计。

| 配置键 | 默认值 | 有效范围／说明 |
| --- | --- | --- |
| `security.estop_latch_file` | 空字符串，解析为 `data_root/state/estop-latch.json` | 必须为 `data_root` 下的绝对路径，实际父目录权限 0700 |
| `security.replay_max_records` | 1024 | 6–65536 条 |
| `security.replay_max_bytes` | 1048576 | 4096–16777216 字节 |
| `security.replay_expiry_skew_ms` | 30000 | 0–3600000 毫秒 |
| `storage.log_max_bytes` | 1048576 | 4096–16777216 字节 |
| `storage.log_archive_max_bytes` | 67108864 | 每个受管日志的归档上限，`log_max_bytes`–1073741824 字节 |
| `storage.log_retention_days` | 30 | 1–3650 天 |

普通日志归档按期限和配额清理；安全日志归档保留，达到配额需操作员导出维护。配额耗尽时普通命令 fail-closed，停止命令仍可执行。以下 P1 配置已在冻结源码中实现并经针对性测试，尚未部署，当前板端仍以 P0 实际配置为准。预置配置必须提供 `direct_cidr` 以确定监听 IP，并单独提供 `listen_port`；运行时对应键为 `network.listen_address` 和 `network.listen_port`。急停锁存和恢复操作见 [运维清单](../docs/部署/主框架运维与正式部署清单.md)。

### P1 冻结源码配置（部署后生效）

| 配置键 | 默认值 | 边界与行为 |
| --- | --- | --- |
| `command.timeout_max_ms` | 60000 | 1–4294967295 毫秒；普通命令上限 |
| `command.future_skew_ms` | 30000 | 0–4294967295 毫秒；普通命令未来时间偏差上限 |
| `network.direct_allowed_peers` | 缺省或空列表 | 最多 64 个互不重复、规范形式的 IPv4 字面量；空列表拒绝所有直连，允许用于未激活模板 |
| `network.direct_takeover_idle_ms` | `heartbeat_timeout_ms` | 从 `heartbeat_interval_ms` 到 `heartbeat_timeout_ms`，含两端 |

激活 P1 前须在板端站点配置合并 `192.168.144.11` 并准备受保护回滚；不能将模板空白名单直接激活。现有活跃对端保持连接，只有空闲时允许白名单对端接管；旧普通命令结果为 Unknown，不自动重发，来源代际隔离延迟响应。设备端有效签名的停止类命令仍绕过新增时间上限；服务器现有停止命令的认证、会话及 TTL 限制不变。签名格式及接口不变。

P1 私钥每次挑战在 IO 工作线程中从 root 控制、所有祖先及末项均不跟随符号链接的路径重新读取签名并立即清零；末项须为 root 所有的单链接普通文件，权限 0600 或 0640。不会重新生成密钥或改变信任。RT unit 使用 `--require-realtime`；未配置 CPU/优先级时默认 CPU 4–7、FIFO 90 并明确记录默认值。上述为源码行为，部署后重新部署导致锁存时须核查现场并由 root 维护清除，确认返回 mock。

## 修订记录 2026-11-09

补充 P0 和冻结 P1 配置默认值、边界与部署前提；标明旧板容量和骨架状态为历史记录。
