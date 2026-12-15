# M7 eth1 地址清理：执行说明与历史准备记录

范围：仅 NM UUID `c9dc9dbe-39e4-5e50-b8bf-b083708c7b32` 的 `ipv4.addresses`，
由 `192.168.10.1/24, 192.168.144.10/24` 改成 `192.168.144.10/24`，随后 `nmcli device reapply eth1`。
不执行 down/up；不改 WiFi、eth0、G30 网络、默认路由、网关、DNS、CAN、配置、信任或应用。

执行前提：主会话明确 P0-4 完成，其独立 600 秒 guard 已取消，并明确本操作 GO。
本目录准备和本地 mock 不构成现场授权，也不构成 30 秒实测验收。

## 文件及预检

外置源文件：`/home/zakiu/km3-artifacts/M7/network-cleanup/network_guard.py`。
仓库本目录有同内容文本副本、测试、原始测试输出和 SHA256SUMS。

2026-11-09T12:41:10Z 只读 SSH rc=0：

```text
serial=f0f4bb9470d87104
boot=cc2ae7fd-f426-4b7c-9c2a-5648bfd8cec3
connection.id=km3-direct
connection.uuid=c9dc9dbe-39e4-5e50-b8bf-b083708c7b32
ipv4.method=manual
ipv4.addresses=192.168.10.1/24, 192.168.144.10/24
ipv4.gateway=<empty>
ipv4.dns=<empty>
eth1 inet 192.168.10.1/24
eth1 inet 192.168.144.10/24
ESTABLISHED 192.168.144.10:8888 192.168.144.11:45406
```

只用指定 PUBLIC NM 字段，不读取、复制完整 profile 或密码。

## 执行入口（仅主会话 GO 后）

以下固定 SSH 选项每次均须保留：

```bash
ssh -o BatchMode=yes -o StrictHostKeyChecking=yes \
  -o UserKnownHostsFile=/home/zakiu/km3/docs/协作开发/主框架/证据/M6/B4-live-prep-015/root-known-hosts-001 \
  -o ConnectTimeout=5 root@192.168.0.246 'COMMAND'
```

1. 以 SSH stdin 安装已核对 SHA 的单文件至 `/run/km3-m7-network-cleanup/network_guard.py`。
   目录 root:root 0700、文件 root:root 0700，安装命令为
   `umask 077; install -d -m 700 /run/km3-m7-network-cleanup; cat > /run/km3-m7-network-cleanup/network_guard.py; chmod 700 /run/km3-m7-network-cleanup/network_guard.py`。
   远端 `sha256sum` 与本目录 SHA256SUMS 比对；只读确认 `systemctl is-active km3-m7-eth1-rollback.timer` 为 inactive，且此前无本工具 state.json。若冲突，不删旧状态或旧 timer。
2. 主会话先安排 G30 只读助手持续观察，确认能快速提取 **本次 apply 完成之后** 的 App 路径 A、FRESH 观察及原始日志 SHA256。不得按急停、发控制或改 G30 网络。
3. SSH 执行 `/run/km3-m7-network-cleanup/network_guard.py apply`，完整保留 stdout/stderr、rc 和宿主 monotonic 起止时间。
   脚本重新核对 serial/boot/profile/eth0 SSH；在修改前预约 `systemd-run --unit=km3-m7-eth1-rollback --on-active=20s --timer-property=AccuracySec=1s /run/km3-m7-network-cleanup/network_guard.py rollback`，必须观测 timer active + waiting。
4. apply 后马上获取 G30 原始观察，构造 stdin JSON，记录观测时钟为 **实际读取该观察之时** 的 `time.time()`，不得以提交时钟冒充观测时钟：

   ```json
   {"fresh":true,"path":"A","observed_epoch":<actual-observation-epoch>,"raw_sha256":"<64hex-raw-log-hash>"}
   ```

   SSH stdin 执行 `/run/km3-m7-network-cleanup/network_guard.py commit`。脚本要求证明在 apply 后且不超过 4 秒；再次确认本 SSH 走 eth0、板端已建立 `.144.11` peer、profile 和运行时仅 `.144.10/24`、timer 仍 active，且总 elapsed <18 秒，再取消本工具 timer。只接受主会话确认的真实观察；脚本不解析 G30 UI，也不能独立鉴别伪造 JSON。
5. 若未能及时获得 App 证明，**不取消 timer**。20 秒自动恢复原始 exact addresses，再 reapply eth1；SSH 可用时也可立即执行 `rollback`。`status` 与 events.jsonl 给出 phase 和 monotonic elapsed。任何 rollback 后保留原始 IP 列表，不擅自继续尝试。
6. 读取 `status`、events.jsonl、timer/service 状态及公开 NM 地址、运行时地址、peer；独立 G30 再观察 A/FRESH。成功时 elapsed 必须按原始日志实测说明。回滚时确认实际完成 elapsed <=30 秒；超过或失败即报告未满足，而非宣称保证。

NM 每次同时有 `--wait 2` 和 subprocess 3 秒 timeout。20 秒 timer + 1 秒精度 + 两个最长 3 秒调用理论预算 27 秒，仍受系统调度/执行异常影响，最终以实测为准。计时从脚本预约 timer 前的 monotonic 开始；若过慢不提交，留回滚。commit 与 rollback 用同一 flock，已进入执行的 timer 在 commit 成功后不会恢复旧地址。每个现场尝试只允许创建一次 state.json，自动拒绝复用；如失败，先记录 TODO，再由主会话决定单独审核的新重试（同方法最多 2 次）。

## 本地验证及限制

```bash
python3 /home/zakiu/km3-artifacts/M7/network-cleanup/test_network_guard.py
# rc=0, Ran 10 tests, OK
```

覆盖：成功 round trip + late timer no-op、timer inactive/not-waiting 禁止 NM 写入、modify/reapply 失败即时回滚、陈旧证明和18秒过窗保留 timer、无证明自动回滚、禁止重复尝试、NM 写操作只涉及地址和 reapply。
测试通过 mock 的 NM/systemd/时钟执行，没有板端写入；未实测 timer 调度、真实 NM 延迟或现场 30 秒边界。正式脚本 SHA 以本目录 SHA256SUMS 为准。

修订记录 2026-11-09：首次准备；20 秒 guard /18 秒确认窗口已获主会话确认。

现场已于主会话 GO 后执行一次，结果与完整原始命令见 [RESULT.md](RESULT.md)。上文准备阶段状态不代表当前状态。
