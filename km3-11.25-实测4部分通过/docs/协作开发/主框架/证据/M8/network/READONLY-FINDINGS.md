# M8 网络只读取证与恢复方案评审材料

状态：旧密码备份已删除；**尚未恢复 4G，尚未改网络或工具源码**。网络写操作待主会话评审与 GO。

## 实际执行与身份

`delete-exact-backup.receipt.json` 记录严格主机密钥 SSH 的原始 argv 和 `ssh_rc=0`；`delete-exact-backup.stdout` 记录 `deletion_rc=0`、`target_absent=true`。只删除 `/data/km3-maintenance/networkmanager-20261106T024958Z`，仅元数据统计为 1 文件、0 子目录、0 符号链接。删除前确认规范路径、root 控制且无链接的父目录、目标和子树不是挂载点；未读、复制或计算备份文件内容。两个 deployment-m7-p0/p1-20261109 目录的 inode/权限未变。M7 其他回滚路径未触碰。

实测板端时间 `2026-11-10T09:24:35+08:00`；serial `f0f4bb9470d87104`；boot `cc2ae7fd-f426-4b7c-9c2a-5648bfd8cec3`；当前 `releases/m7-p1-20261109`；配置 SHA256 `44aaeaa2d7c7f3728cb2d93d18ce4f888dcaace73a0ebebfc89da4360f1f50c6`。内核 `6.1.141-rt36-ge46357c08ad5-dirty`。私钥和信任文件均未打开、计算摘要或修改。

## usb0 的实际硬件与现状

- NM 1.36.6，ModemManager 1.20.0，均 active/running。
- USB `2c7c:6005`，描述符 manufacturer/product 为 Android；MM 明确读到 Quectel `EC200A`，修订 `EC200ACNHAR01A13M16`，不是架构文档表中的 EM05/EC25。本文只报告差异，不修改硬件映射。
- `usb0` 绑定 `cdc_ether`，`ttyUSB2` 绑定 `option1`；两者属于同一物理 USB 模组 `/usb5/5-1/5-1.3`。MM modem 0 的 ports 为 `ttyUSB1 (at)`, `ttyUSB2 (at)`, `usb0 (net)`，主口 ttyUSB2，LTE registered/home，power on。
- `usb0` 内核 ifindex 9，UP/LOWER_UP、carrier=1、无 IPv4。NM `device show usb0` rc=10、Device not found；NM 用 ttyUSB2 暴露 gsm disconnected，NM-managed yes，IpInterface 为空。
- udev 没有 `NM_UNMANAGED`、`ID_MM_DEVICE_IGNORE`、`ID_MM_PORT_IGNORE`；有 `ID_MM_CANDIDATE=1`。`/run/NetworkManager/devices/9` 是 0 字节。
- `/usr/lib/NetworkManager/conf.d/10-globally-managed-devices.conf` 有 generic unmanaged rule，但 `/run/NetworkManager/conf.d/10-globally-managed-devices.conf` 为同名空文件遮蔽它；不能把供应商通用规则当作本故障原因。`/etc` NM 配置无 usb0 unmanaged rule。
- 当前 eth0 `192.168.0.246/23`，主默认路由 `via 192.168.1.1 dev eth0 metric 100`；eth1 仅 `192.168.144.10/24`，直连路由 metric 101。四 KM3 服务 active；CAN0/1 DOWN、TX0。

## 谁配过地址，以及为何 usb0 从 NM 列表消失

`readonly-network-selected.json` 保留设备过滤的 NM 时间线，`readonly-network-extra.jsonl` 保留过滤的 MM 时间线和固定公开字段。

1. 11-05 15:24:58，NM 自动创建 Wired connection 4，UUID `2d03e5d0-c0ea-317a-889a-993e8f92ac0c`，开始 dhcp4。
2. 15:25:03，NM 收到新 DHCP 租约，address=`192.168.43.100`，usb0 activated。`/var/lib/NetworkManager/internal-2d03e5d0-c0ea-317a-889a-993e8f92ac0c-usb0.lease` 仍有该 ADDRESS；没有 dhclient 进程。
3. 15:25:19，MM 用 quectel 插件创建 4-port modem；同一秒 NM usb0 `activated -> unmanaged (reason removed)`、取消 DHCP/清空租约，并新增 ttyUSB2 Broadband device。11-08 09:05:27 获得同一地址、09:05:44 再次发生完全相同移交；11-05 08:38 也有相同记录。
4. 11-05 16:23:01 的 NM/MM 停止在该问题之后。11-06 NM 恢复时短暂接管 external usb0 状态，也不能保证下次启动保持正常。故不能归因为“11-06 NM 重启单纯清掉了配置”。

**确定的结论**：原地址至少在上述时刻由 NM 内置 DHCP 客户端获得；MM 将 usb0 net 口关联到 modem 后，NM 主动删除其独立以太网设备对象，gsm 又未连接，DHCP 无管理者。当前 journal 和租约没有完整保留当时网关/metric；`192.168.43.1 / metric 101` 为用户提供且主会话已核对的前序事实，不能声称此次从租约重新恢复了这两项。是否曾在 15:25:19 到 16:23 间另有外部管理者保留该地址，现有过滤 journal 尚不能独立证明。

对应版本官方源码直接支持这个机制：NM `nm-manager.c:add_device()` 会移除被新 WWAN modem 所拥有的 Ethernet 子设备；`nm-modem-broadband.c:owns_port()` 查 MM port list。不是仅凭时间相邻猜测。

- [NM 1.36.6 manager](https://github.com/NetworkManager/NetworkManager/blob/1.36.6/src/core/nm-manager.c)
- [NM 1.36.6 modem](https://github.com/NetworkManager/NetworkManager/blob/1.36.6/src/core/devices/wwan/nm-modem-broadband.c)
- [MM 1.20.0 device detection](https://github.com/linux-mobile-broadband/ModemManager/blob/1.20.0/src/mm-base-manager.c)
- [MM udev tag reference](https://www.freedesktop.org/software/ModemManager/api/latest/ModemManager-Common-udev-tags.html)

## 恢复选项与尚需裁决的边界

普通 `nmcli connection add ethernet ifname usb0` 或 device managed yes 不解决 WWAN 所有权；全局重启 NM/MM 不应使用。原生 GSM profile 会涉及模组拨号、APN/运营商配置，而现有证据仅证明 ECM/router DHCP 工作过，本轮不猜 APN、不写 SIM、不发 AT 命令。

`ID_MM_PORT_IGNORE` 或 `ID_MM_DEVICE_IGNORE` 持久化可以阻止将来 probe，但单独增加标签和 change 不保证释放已经被接管的端口。MM 1.20 的 `device_added()` 在过滤后发现端口已经存在即返回。`--report-kernel-event` 在当前 auto-udev 模式会直接报 unsupported；不作为恢复方法。`--inhibit-device` 确实可针对单模组，但会 disable modem，且进程结束就取消；不作为留下后台进程的临时修补。

已排除候选 A：新增自有 udhcpc service 会替换原 NM 管理架构，主会话要求继续恢复原 NM 内置 DHCP，故没有实现此替代方案。

当前评审方案 B：将 usb0 切回 NM Ethernet 管理。精确 per-net-port `ID_MM_CANDIDATE=0` + `PORT_IGNORE=1` 最终赋值，在预装高 metric 备用 profile 后仅重绑 cdc_ether control/data 功能。官方源码、精确 sysfs、冻结脚本和隔离 mock 已补齐；详见 [NM-RESTORE-PLAN.md](NM-RESTORE-PLAN.md)。尚未现场执行，不把离线 mock 写成现场恢复通过。

必须先在板上准备精确文件回滚和状态记录、生成 root 控制的回滚脚本；`systemd-run --unit km3-m8-network-rollback-<run> --on-active=600s ...` 成功并确认 `.timer ActiveState=active/SubState=waiting` 和足够的单调时钟 deadline 后才可首次网络写入。成功后独立 SSH 核对 eth0/default/SSH 回程保持、eth1 单地址、CAN DOWN/TX0，再以禁代理/TLS1.3/interface usb0 的 curl 得 200，确认后取消 timer。失败保留回滚与错误证据，同一做法最多 2 次，不盲重试。

切换实测另一次事务：先确认服务器会话测试已完成并稳定；先验证 180 秒自动 `nmcli device connect eth0` 预约 active/waiting，再 disconnect eth0；源地址/服务器 last_seen 证明必须与自然心跳区分。SSH 10 分钟未恢复即停止现场请求，不能继续试错。

## 工具最小落点（尚未改源码）

- `tools/provision_board.py:15` 当前 spec-file 是字段置备配置；`provision_board_remote.py:108-119` 只生成 direct Ethernet profile，没有备份 uplink。这里追加独立可选 public `backup_uplink` 配置，不合并进 C++ device schema，以免改动业务配置或安全字段。缺省 absent 时完全保持既有行为，不隐式网络写入。
- 建议 public schema：`backup_uplink={backend, iface, main_iface, route_metric, dhcp_timeout_seconds, health_url, usb_match:{vendor,product,driver}, rollback_seconds}`；iface 必须不同于 direct/main，route_metric 必须大于实测主默认路由，URL HTTPS 且无 userinfo/query/password/token，不接受 APN/密码/私钥字段；未知 key 拒绝。现场值来自外部配置，测试用 TEST-NET 和合成 USB IDs。
- 新独立 `tools/board_backup_network.py` / remote helper 负责 dry-run、身份/主链路快照、计划摘要、限定生成文件、timer-before-network、幂等与精确回滚，避免让现有字段置备先停四服务/处理私钥才能恢复网络。
- `tools/provision_board_remote.py:315-337` 既有回滚只在异常分支执行，没有预先 systemd timer；新增网络功能不能复用这个不足。不得为本任务调用其 `device_key()` 或 trust 逻辑。
- `tools/deploy_board.py:34-45` source identity/package 显式纳入新 helper；`tools/deploy_board_remote.py:596-607` 当前保留整个既有配置。默认部署继续保留 network 文件和自有 unit，不偷偷重跑置备或刷新租约；若显式提供 site 配置，请求独立 helper 的只读 drift 验证，apply 仍需独立已审查的 network plan。
- 测试新增：不同站点值、缺省 no-op、非法接口/metric/URL/USB 身份拒绝、非本接口不操作、timer 失败阻断所有网络 mutation、精确回滚与原 absent 文件恢复、超时/部分回滚如实报告、主 eth0/eth1+所有无关 profile 不变、deploy 保留文件/不自动重置、安全状态/私钥/信任不得打开。保留全部现有测试和断言。自有 hook 必须严格允许目标接口与已分配地址/路由，拒绝任意环境注入。

本阶段完成取证与原 NM DHCP 方案冻结；隔离 mock 正常/优化模式各 21 tests rc0（保留所有失败重试记录），没有声称现场恢复通过。下一步主会话评审最终摘要、源码边界、脚本与 mock 后审批现场执行；正式工具源码也仍在 HOLD。
