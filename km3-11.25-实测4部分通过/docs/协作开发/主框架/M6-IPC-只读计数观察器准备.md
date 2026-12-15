# M6 IPC 只读计数观察器准备

此工具为后续真实设备 B4 计数取证做准备；当前只有本地模拟 PUB 验证和 ARM64 交叉编译，没有设备运行、部署或 B4 实物结论。源码在 `tools/testing/ipc-state-observer/`，最初构建记录见 `证据/M6/ipc-state-observer-preparation/validation.txt`；校验收紧后的当前源码、构建和测试命令、退出码及哈希见 `证据/M6/ipc-state-observer-preparation/validation-002.txt`。构建使用当前工作树中的 `device/proto/km3.proto` 与 `km3_ipc.proto`，不能假设它们与现场二进制一致，使用前需比对。

观察器只创建一个 ZMQ SUB 连接，不创建命令 socket、不构造或发送应用 Request；SUB 连接本身仍有 ZMTP 订阅握手。必须提供实际状态 socket 的绝对 `ipc:///...` 路径和预期 `device_id`，不得使用 tcp、inproc、通配符、相对路径、`.`/`..` 路径段或含符号链接的路径，目标须为已存在的 Unix socket。路径检查在连接前执行，不是抵御有权并发替换路径的对手的原子防护，应在可信且权限受控的目录使用。工具不读取密钥或信任配置。最多 1 MiB 单帧，接收队列有限；采样 1–10 条，整个接收超时 1–15000 毫秒。每次运行要求有效 STATUS_REPORT、相同设备和合法 UUIDv4 boot_id、schema_version=2、clock_domain=device_monotonic、非零且一致的内外序号、递增序号及不倒退的单调采样时间。收到时间必须不早于采样时间且不晚于观察端单调时钟，采样距观察不得超过本次超时预算；同 boot 三个计数器均不得回退；超时、解析错误、多帧、身份或序号异常均失败，不将超时当作零值。全部样本通过后才输出 NDJSON；数字使用十进制字符串以避免 JSON 大整数精度损失，错误仅输出 stderr。

```sh
cmake -S tools/testing/ipc-state-observer -B /tmp/km3-observer-host -DCMAKE_BUILD_TYPE=Release
cmake --build /tmp/km3-observer-host -j2
python3 tools/testing/ipc-state-observer/test_observer.py /tmp/km3-observer-host/ipc-state-observer
cmake -S tools/testing/ipc-state-observer -B /tmp/km3-observer-arm -DCMAKE_TOOLCHAIN_FILE=/home/zakiu/km3/device/cmake/aarch64-linux-gnu.cmake -DCMAKE_BUILD_TYPE=Release
cmake --build /tmp/km3-observer-arm -j2
```

调用形式（占位符须由操作者根据已确认配置填写，不要直接执行）：

```sh
ipc-state-observer --endpoint 'ipc:///<state-socket>' --device-id '<expected-device-id>' --samples 2 --timeout-ms 10000
```

输出包括 boot_id、device_id、State sequence、status sample_seq 和源采样时间、源消息墙钟、观察端墙钟/单调时钟、submit/dispatch/stop 计数。观察端和源单调时钟仅在同机同启动域内可比较；PUB 可丢帧，序号可以跳跃。计数是进程累计值，前后差只能证明该观察窗口内整体变化，不能单凭此归因到某一请求。校验依赖观察器与发布端处于同一主机的单调时钟域。proto3 标量缺省值与编码的零无法区分：必须事先确认现场发布端与所记录的协议和运行时版本相符，否则零不能证明计数器存在或实际为零。源码树未提供 raw wire 输出，输出为白名单字段；未知 protobuf 字段会被忽略。结果与进程退出码应一并留存。
