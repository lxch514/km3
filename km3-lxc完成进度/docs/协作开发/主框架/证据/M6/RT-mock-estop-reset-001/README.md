# RT 软件 ESTOP 锁存复位：本地准备，默认关闭

只准备一次 `systemctl restart km3-rt-controller.service`，用于原 ELF `cd8d6358…` 的软件 ESTOP 锁存复位。当前没有运行 SSH、ADB、SQL 或生命周期操作，没有签发 root gate、创建 known_hosts、actual 输出或远程文件。本包不升级 RT，不修改源码、配置、信任、unit 或 release 链接。

默认入口（外部调用 0）：

```sh
python3 -B docs/协作开发/主框架/证据/M6/RT-mock-estop-reset-001/runner.py
```

root 独立审阅源码和 `source-freeze.json` 后，必须自行提供本目录下的新 gate、已有 M6 public known_hosts 和新的 attempt 名。实际入口为：

```sh
python3 -B docs/协作开发/主框架/证据/M6/RT-mock-estop-reset-001/runner.py \
  --execute --gate /home/zakiu/km3/docs/协作开发/主框架/证据/M6/RT-mock-estop-reset-001/ROOT_GATE.json \
  --gate-sha256 ROOT_REVIEWED_RAW_SHA256 \
  --known-hosts /home/zakiu/km3/docs/协作开发/主框架/证据/M6/B4-live-prep-012/root-known-hosts-001 \
  --attempt ROOT_NEW_ATTEMPT
```

gate 是严格 JSON，精确七个字段：`schema`=`km3-rt-mock-estop-reset-root-gate-v1`、`approved`=`true`、`source_sha256`（默认入口输出的完整 sources map）、`inputs_sha256`（只有 `known_hosts` 的原始文件 SHA256）、`not_before_utc`、`expires_utc`（带时区 UTC，窗口最多360秒）、`constraints`（默认入口完整 constraints map，值和类型一致）。runner 不创建或刷新授权。

执行顺序：

1. 持有既有 `g30-remote-login/phase.lock`；检查 hold、短 gate、source/input SHA；以 O_EXCL 创建 `consumed.json`。即使前检失败，也不能删除 marker 重试。
2. 一次固定只读板 SSH：复用 B4-live-prep-011/preflight_probe.py 原字节（SHA `1d488daa28dffd4419f1b87d3a670f83156a2f4c3efc10fd99209bdb8cd8f975`）的 board probe。固定 serial、OS boot、RT8255/epoch33683396、core5803/video2221 的 PID/start/ELF；原配置/信任、精确两个软件 mock、SYNC false、NTP、CAN0/1 四项 TX0 和全局 CAN_RAW/BCM0；只读三进程 FD symlink metadata 排除物理设备；安装 observer 原 SHA 被动取3样本，稳定计数0/0/2。补验原 protected9 和配置元数据、RT sole drop-in、已加载的 ExecStart 和实际 proc argv 同原始固定 SHA unit 中的 argv、current release、FIFO90/CPU4–7 与普通线程 CPU0–3。
3. 一次固定只读 VPS SSH：固定 native PID1274335/start/ELF9d55/confige4a，前后内存≥307200KiB；READ ONLY SQL 只投影公共元数据，显式 `state_json->>'mode'`，命令总数2、全局 pending0、online/fresh≤3秒/同 RT epoch/VALIDITY_VALID/精确两个 available mock capability。**必须实测 mode=`estop`；其他值立即停止，没有 mutation。** 不选取完整 state JSON、签名、密钥、密码或 session。
4. 所有外部调用前重查 gate/source/input/hold。最早实测 receipt 到 restart ≤30秒。保存公共 identity backup，O_EXCL 创建 `restart-issued.json` 后，第二次板 SSH 重新测量原 unit/argv、进程/FD、配置/信任/current/CAN 和 gate 时间，再仅调用一次 RT restart。最多10秒只读等待新 active PID，之后复用同一原 observer3和完整板预检：新 PID/start/epoch、同 ELF/FIFO/affinity/unit/release/config/trust/CAN、core/video/CAN identity不变，稳定计数0/0/0。
5. 第二次 VPS 只读 SQL 必须反映新 epoch，mode仅 `mock` 或 `stopped`，其余前置条件及 native identity、总命令数2仍一致。无其他服务、容器、core/video/CAN、VPS 生命周期操作。

固定预算：板 SSH最多2、VPS SSH最多2、observer最多2、RT restart最多1。SSH StrictHostKeyChecking/BatchMode/ConnectionAttempts=1，固定两台 root 地址。所有命令 argv、渲染脚本 SHA、UTC、rc、stdout/stderr（有界）保存在唯一 attempt。总SSH rc不确定/超时视为可能执行，保留 consumed/issued 和日志，立即停止；没有自动重试、恢复或启动循环。`external_actors_closed` 是 root 的协调承诺，不声称自动探测所有操作者。共享 hold 在本地调用前后复查，不声称已进入的远程调用可被本地 hold原子撤回。

备份仅为公共预检 identity record：程序没有改远程文件，因此不复制配置、密钥或 ELF。重启失败后同一已知 ELF 的再重启/恢复，需要 root 另行分析和新授权；本工具不保证失败后自动恢复可用，也不能恢复旧 PID/IPC epoch或旧进程计数。

`runtime_pipeline.cpp` SHA `37148a24…` 的 State.mode 优先序为 `StopUnknown()` → `estop` → `stopped` → `mock`；StopUnknown() 覆盖 stop_unknown 与 safety_overflow 两个锁存。因此，同一固定来源及 ELF 下，前置 `estop`、后置 `mock/stopped` 排除了这两个锁存状态。**累计 overflow 计数仍未测量，不报告为0。** 已安装 observer 只测三个指定计数，没有上传或重建 observer。

本包完成不代表真实重启、B4 正向零值命令或物理验收通过。A 光纤路径仍延期；真实执行器帧额度始终0。
