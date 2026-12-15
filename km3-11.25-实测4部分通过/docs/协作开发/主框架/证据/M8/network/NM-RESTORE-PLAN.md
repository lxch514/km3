# 原 NM DHCP 管理恢复方案：冻结评审稿

未在板上执行。正式工具源码尚未修改。主会话须核对 `frozen-review-manifest.json` 和脚本后 GO；服务器停启/部署与本事务互斥。实际 site.json 仅保存在外部 `/home/zakiu/km3-artifacts/M8/network/site.json`，不入库；repo 证据只有它的摘要和渲染出的目标文件公开证据。

## 方法与精确范围

恢复原来的 NM 内置 DHCP 管理；不增加 udhcpc/dhclient daemon，不猜 APN、不写 SIM、不发 AT 命令。`site.json` 独立提供现场值；代码没有固定现场接口、USB ID、地址或 URL。

先创建并验证 **600 秒**自动回滚 timer（ActiveState/SubState 及 busctl 原始单调时钟 deadline；首次改网前剩余至少 570 秒），然后发布 root 只写的两个新文件：

- `/etc/NetworkManager/system-connections/km3-backup-uplink.nmconnection`：DHCP auto，route-metric 700 > 当前 eth0 100，dns-priority 200（正值，eth0 的默认优先级更先；eth0 断开时仍可用 DHCP DNS），ignore-auto-dns=false；IPv6 disabled 仅作用于新 profile；autoconnect-priority 100 在 usb0 初次 ADDED 时优先于默认自动有线连接。
- `/etc/udev/rules.d/99-km3-backup-uplink.rules`：仅 `SUBSYSTEM=net/KERNEL=usb0`、驱动 cdc_ether、`ID_PATH=platform-xhci-hcd.4.auto-usb-0:1.3:1.0`、interface num00、USB 2c7c:6005 同时匹配时，以 udev 249 支持的 `:=` 最终赋值 `ID_MM_CANDIDATE=0` 及 `ID_MM_PORT_IGNORE=1`。不会匹配 tty/其他 USB/eth0/eth1。

**关键区别**：仅 PORT_IGNORE 不够。MM 1.20 会把它纳入 ignored ports，而 NM 1.36.6 的 owns_port 只看名字、不看类型；重启时仍可能接管。CANDIDATE=0 在 MM 首个入口就排除这个 net 口。现有 modem 在 remove 后可能仍导出旧 usb0 名字，这是旧对象快照；该 net 口不会再加入新 modem，不能以旧 ports 名字仍存在就单独判定恢复失败。成功必须看实际 NM Ethernet 对象/当前活动 UUID、DHCP 地址、备用默认路由和接口绑定 healthz。

精确加载新 profile（`nmcli connection load <该文件>`）必须在网络重新枚举 **之前**，防止选择默认 metric 的自动 profile。重载 udev 规则并运行 `udevadm test` 都在 timer active/waiting 之后；只导出 CANDIDATE/PORT_IGNORE 两个测试结果，不导出原始 udev 环境和诊断。

仅向 `/sys/bus/usb/drivers/cdc_ether/unbind` 写控制 interface token `5-1.3:1.0`。实际 sysfs 证明控制口 class02/06 和数据口 `5-1.3:1.1` class0a 均属 cdc_ether；Linux 6.1 上游 `usbnet_disconnect` unregister netdev，`usbnet_cdc_unbind` 只释放对应 control/data 伙伴。三个 option 串口 `1.2/1.3/1.4` 和复合 USB 父设备都不解绑。之后只把同一个 token 写回同驱动 bind。不会写 `/sys/bus/usb/drivers/usb/{bind,unbind}`、USB authorized、端口供电或 option driver。

版本边界：所查 kernel 源码为上游 v6.1，**不是**板上 `6.1.141-rt36-...-dirty` 的精确供应商构建源码；真实 control/data 驱动布局已只读核对。脚本用严格 sysfs 布局前置检查约束差异，仍需这一次有限现场验收，不能称已实测解绑安全。

## 有序执行与验收

1. 严格 pinned SSH 核对 serial、boot、当前 cfg SHA、eth0 主连接 UUID/地址/默认路由/当前 SSH 回程、eth1 单地址、四服务 active、SYNC false、CAN DOWN/TX0、精确 USB/AT/MM registered 状态；两目标文件及自身临时文件必须均原先 absent。创建独立 root0700 stage，仅放公开脚本/site 和 onboard 生成的回滚 manifest。
2. `systemd-run --unit=km3-m8-network-rollback-20261110-01 --on-active=600s --timer-property=AccuracySec=1s /usr/bin/python3 /data/km3-maintenance/m8-network-20261110-01/nm_restore_rollback.py /data/km3-maintenance/m8-network-20261110-01`，随后 systemctl show timer 必须 active/waiting；任一失败不发布 network 文件、不 reload、不 test、不解绑。
3. 按上述顺序发布/测试规则、加载备用 profile、再 net-only unbind/bind；重新枚举后 `nmcli --wait 50 connection up <固定UUID> ifname usb0`。udev test 不是“纯只读”保证，其 builtins 可能有副作用，故和 reload 一样必须在预约并确认后才执行。
4. 再核对 eth0 UUID/地址/主默认路由/SSH 回程均不变，eth1 不变，AT 设备/driver 不变，MM 注册/power 状态不变，四服务、SYNC 与 CAN 守卫保持。
5. 核对 NM 活动 UUID 是新 profile，usb0 IPv4 与 metric700 默认路由存在；仅执行 `curl --silent --show-error --fail --noproxy '*' --tlsv1.3 --interface usb0 --max-time 15 --output /dev/null --write-out '%{http_code}\n' https://api.km3.robot.klnzz.com/api/v1/healthz`，要求 200。显式禁用代理，避免环境代理破坏接口直达证据。
6. 脚本成功也 **不取消 timer**。主会话用独立新 SSH 做上述关键复核并看 timer 余量后取消该 timer。失败不自动重试；可立即执行同一受保护 rollback 脚本，或等待预约。超过 10 分钟 SSH 无法恢复则停止一切板上操作并请求用户现场恢复。

## 回滚与断电窗口

回滚 manifest 仅含这两个**新文件**的预期公开内容、原先 absent 状态、保护接口/路由快照、精确 ECM token 与公开现场匹配值；没有复制/读取现有 NM WiFi profile、私钥或信任文件。

任何 device disconnect 前均先验证当前 sysfs/control/USB 父设备/VIDPID/interface class，以及所有三个既有 option 串口（含 ttyUSB0 诊断口），防止接口名被复用误操作。如果崩溃发生在 unbind/bind 之间，先在高 metric profile 尚存在时重绑同一控制口；若缺失新 profile，报告 partial，禁止无计划猜恢复。然后仅 disconnect usb0 阻止默认 profile 自动激活；在内容相符门槛后用 `nmcli connection delete uuid <本事务UUID>` 移除该 profile，删除两个生成文件和原先 absent 的精确自有临时文件，再仅 reload udev 规则。**不全局 reload NM connections**。若被其他人改过则保留并报告 partial。回滚再次运行仍可成功。

回滚的运行态等价范围是：eth0 主默认/SSH、eth1 地址、AT/MM 和安全状态保持；usb0 恢复无 IPv4/无默认路由。net ifindex 自然会变化，NM 可保留一个 disconnected 的 Ethernet 对象；不追求原 NM 列表完全相同。无重启、无全局服务重启、无 eth0/eth1 connect/disconnect。回滚会核对主默认、主 UUID、两保护接口地址与 SSH 回程，并如实报告 partial；不会为恢复这些值擅改主链路。

写新文件采用 sibling temp -> fsync -> 不覆盖既有目的文件的硬链接发布 -> 删除临时文件 -> 目录 fsync。timer manifest、三个冻结脚本、site 文件与 staging 目录均 fsync。原 absent 和精确 temp 路径均在首次 mutation 前检查。冻结脚本本身和 site 必须在 root 控制且不可 group/other write 的 stage 中，执行前核对文件摘要。

## 本地验证

原始命令：`python3 -m unittest -v test_nm_restore_design.py`，最终 `mock-attempt008.log` rc0，21 tests OK；`python3 -O -m unittest -v test_nm_restore_design.py` 同样 rc0/21，运行态守卫不依赖可被优化删除的 assert。覆盖 site 值/注入与非法参数、timer 失败/余量不足阻断、规则测试失败阻断、profile 必须先于 net unbind、主链路/CAN/SYNC 守卫失败阻断、bind 失败、精确文件回滚、中途 unbind 回滚、他人修改保护、主路由漂移 partial、幂等、崩溃临时文件清理、USB 身份漂移在任何 disconnect 前阻断、回滚命令超时仍继续尝试其他独立清理。全部是隔离 mock，没有连接设备或宿主 systemd。

attempt001 rc1：boot UUID regex 漏连字符；attempt002 rc1：FakeIO 的 None 故障匹配和把 receipt write 错算作 sysfs write；attempt003 rc1：模拟临时文件误用 group writable 默认权限，与真实 0600 不符；attempt004 rc0/17；新增 CAN/SYNC 守卫后 attempt005 rc0/18。失败原始日志保留。

剩余未证明：真实 vendor kernel 与用户态 udev/NM/MM 事件次序、实际 DHCP/4G 连通、备用 DNS 在断 eth0 后的真实行为，均须现场事务实测。没有用 mock 替代硬件验收。可选切换事务另用 **180 秒** `nmcli device connect eth0` guard，与本次 600 秒回滚严格分开。
