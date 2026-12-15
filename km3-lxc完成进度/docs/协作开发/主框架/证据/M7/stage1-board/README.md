# M7 §二 a：板端 WiFi

2026-11-09，仅修改连接 UUID `31f54358-1f02-4bd6-b2fb-e15a6f5ed4bf`。

- 原始命令、stdin、输出与 rc：[before.log](before.log)、[wifi-change.log](wifi-change.log)、[after-and-cancel.log](after-and-cancel.log)。三次 SSH 总 rc 均为 0。
- 修改前：autoconnect=yes、wlan0 connected；IPv4/IPv6 默认路由均同时存在 eth0 和 wlan0。
- 修改前板上创建 `/data/km3-m7-wifi-20261109/rollback.sh`（0700），恢复原 autoconnect=yes 与原 UUID 的 wlan0 激活状态。`systemd-run --on-active=300s` 预约成功，确认 timer active/waiting 后才修改网络。
- `nmcli connection modify <UUID> connection.autoconnect no`、`nmcli connection down <UUID>` 均 rc=0。
- 独立新 SSH 会话确认到开发机的回程为 eth0，wlan0 为 30 (disconnected)，IPv4/IPv6 默认路由仅 eth0；CAN0/1 DOWN，TX packets=0。
- 完成复核后停止 timer，rc=0；`is-active` 输出 inactive、rc=3 是预期，`list-timers` 为 0。回滚脚本保留在板上，不存在排队中的回滚。
- 路径 A：core 仍监听 192.168.144.10:8888，192.168.144.11 路由仍经 eth1。改动前后 `ss` 均无已建立的 8888 peer，因此没有 App 状态新鲜的实测证据。未修改 eth1、G30 或业务服务。
- before.log 曾查询不存在的 km3-device-agent 单元；after-and-cancel.log 已枚举真实单元：km3-can、km3-core、km3-rt-controller、km3-video 均 active。
- 未执行 §二 d；未读取或转移任何私钥、密码或 NM profile；未发 CAN 帧、NMT，未修改 SYNC 或硬件映射。

## §二 d：非敏感迁移、DHCP 移除；eth1 地址调整待办

- G30 只读密码控件检查：[g30-baseline.log](g30-baseline.log)、[g30-before-d.log](g30-before-d.log)。两次 XML 均发现敏感控件；在内存中检查全部包，未保存或哈希 XML，未继续 FG/IME/PID/接口读取，无任何交互。
- 目录及归档在板上就地检查：[d-readonly-inventory.log](d-readonly-inventory.log)、[d-archive-classification.log](d-archive-classification.log)。`/data/km3-maintenance/networkmanager-20261106T024958Z/configuration-before.tar.gz` 的 WiFi profile 存在凭据标记，依 §六红线留原路径，未转移；因此 maintenance 根目录仍保留，这是明确待办。
- 20 个非敏感普通单链接文件逐一迁移至 `/home/zakiu/km3-artifacts/board-20261109/`；[d-transfer-manifest.json](d-transfer-manifest.json) 记录板端读出前与开发机读回后的 SHA256，全一致。日志不包含文件正文。
- [d-cleanup-change.log](d-cleanup-change.log)：操作前板上写 `/data/km3-m7-d-cleanup-20261109/rollback.py`，备份 DHCP unit、配置和空租约及权限/owner，预约 300 秒回滚，确认 timer active/waiting 后移走已校验文件，删除空残留目录，执行 `systemctl disable --now km3-dhcp.service`、删除 unit/config/lease dir、`daemon-reload`，相关命令均 rc=0。
- [d-cleanup-verify.log](d-cleanup-verify.log)：新 SSH 验证 eth0 回程正常，DHCP not-found/inactive，相关路径及 fiber-acceptance 不存在；秘密原包 SHA256 未变。四服务 active，CAN0/1 DOWN、TX0，wlan0 disconnected。随后取消回滚 timer，stop rc=0，is-active inactive rc=3（预期），list-timers 0。
- 开发机副本确认后删除板端临时 residual 副本；保留 `/data/km3-m7-d-cleanup-20261109/` 的 DHCP 快照和恢复脚本，未排队执行。原清理文件只保留开发机副本。
- eth1 配置仍为 `192.168.10.1/24, 192.168.144.10/24`，未改地址、未 reapply、未 down/up。路径 A 在此前已无 peer 且 G30 敏感 UI，不能证明 30 秒内恢复；依父会话保守指令暂缓 d(3)，等 P0-1 升级后恢复可观察 A 基线再做。监听及 eth1 路由正常不能替代 App 状态新鲜验收。
- 置备工具修改：`tools/provision_board_remote.py` 只生成静态 NM profile，`direct_cidr` 为必填配置，不生成 DHCP unit/config、不运行 dnsmasq、不查询 dnsmasq 用户、不创建 DHCP 租约目录；`tools/provision_board.py` 同步入口说明。保留既有回滚助手对旧 DHCP 状态的恢复能力，不把恢复功能当作新部署步骤。
- [provision-tests.log](provision-tests.log)：定向 unittest 16/16，rc=0。新增不同配置地址/缺失必填地址、隔离文件系统 dry-run 测试；原 DHCP 安装期望更新为无 DHCP 的静态配置期望，保留地址校验、CAN、信任、升级失败和遗留 DHCP 回滚覆盖。未在真实板上执行新的置备工具（四服务运行中，工具停机守卫保持）。
