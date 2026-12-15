# M8 NM 原生 DHCP：最终一次重试评审包

本包仅做本地修订与 mock 验证。现场 HOLD，先由主会话独立审查和完整只读 preflight；本工作者未连接板子、服务器或 G30，未执行网络/硬件操作。历史 v1/v2 输入、冻结 manifest 和现场结果均保留不变。四个公开源文件及 patch 在本目录；实际 site.json 仅在外部 `/home/zakiu/km3-artifacts/M8/network/final-plan/site.json`，repo 只有摘要。

本次仍采用同一种 NM Ethernet / net-only CDC 方案。用户原文“同一种做法最多重试2次”由主会话明确解释为首次执行加最多两次重试：001 为首次、002 为 retry1，最终 `20261110-03` 是唯一剩余 retry2（第三次执行），失败即停止，不再重试。旧 v2 报告的两次执行上限是当时主会话自行采用的更严格上限；保留该历史记录，不声称换方法重置预算。此前实际 driver rebind 次数为 0。

## 精确修订

`udev_rules_dir` 仅允许 `/etc/udev/rules.d` 或 `/usr/lib/udev/rules.d`。纯 renderer 在字段缺省时保留 v2 的 `/etc` 行为，旧 schema 和旧测试继续成立；最终控制器入口要求显式提供该字段。实际最终 site 与 v2 相比仅新增 `/usr/lib/udev/rules.d` 和 run_id `20261110-03`。profile 内容、稳定 UUID、rule 内容均与 v2 逐字节一致，仅 rule 目标改为 `/usr/lib/udev/rules.d/99-km3-backup-uplink.rules`；本目录 manifest 只记录这些内容的 SHA。

对 profile、选定 rule 和两者 sibling temp 的全部祖先目录一起检查：root:root、目录类型、非 group/other writable、无符号链接、canonical parent；文件系统必须可写，目标及 temp 原先不存在（含断链符号链接也拒绝）。完整检查同时进入 `preflight()` 和 `orchestrate()` 的首步，位于 `stage_rollback()`、timer 和任何文件发布之前；每次 `write_generated()` 仍保留独立的路径/祖先/目标/temp/只读检查与 O_EXCL、O_NOFOLLOW、不覆盖硬链接发布。于是第二个目标目录不安全会在第一个 profile 发布前拒绝。

选择 `/usr/lib` 时，以下三个同名高优先级 rule/mask 必须不存在；只检查存在性，不读取或修改已有内容，包括断链符号链接也拒绝：

- `/etc/udev/rules.d/99-km3-backup-uplink.rules`
- `/run/udev/rules.d/99-km3-backup-uplink.rules`
- `/usr/local/lib/udev/rules.d/99-km3-backup-uplink.rules`

规则目录及同名遮蔽语义依据主会话核对的 [systemd v249 官方 udev 文档](https://github.com/systemd/systemd/blob/v249/man/udev.xml#L43-L64)。原 `/etc/udev/rules.d` 的 UID1001/GID1001/mode0775 不会被 chown/chmod，也不会改任何已有规则内容。主会话此前只读证明 `/usr` 至选定 rules.d 为 root:root0755、选定目标和 `/etc`/`/run` 同名路径 absent；最终只读 preflight 还必须补查 `/usr/local` 同名路径，不能把此前证据当作已覆盖。

rollback 用 site 重新 render，要求 installed_files、UUID 与该输出完全一致，original_files 只能是两目标原先 absent；任何自定义 manifest 路径、替换内容、任意目录均在命令前拒绝。删除前仍校验 root 所有、无 group/other write、regular file、nlink1或2、父目录与精确内容；别人修改的内容保留并报告 partial。精确自有 temp 原先 absent，崩溃后可不完整，因此校验元数据后只清理该固定 temp 名称。只删除本 profile UUID/文件和所选 rule；不全局 reload NM connections。原物理身份、AT、主链路/SSH、有限超时与幂等处理保留。

## 原有执行顺序与边界

原 v2 的三串口 AT 物理匹配、USB control/data 布局、主/直连接口地址、主 UUID/默认路由/SSH 回程、MM registered/on、四服务 active、CAN DOWN/TX0、SYNC false 等守卫及 CDC driver 操作保持。实际配置目标为 NM 管理 usb0、原生 DHCP、backup metric700、DNS priority200、绑定 usb0 的 healthz200。没有 APN、PPP、自建 DHCP daemon、全局 NM/MM restart、USB 父设备/option 写入或 eth0/eth1 connect/disconnect。

完整只读预检成功后，创建并验证 600s timer active/waiting，再用 busctl 原始单调 deadline 要求首次改网前剩余至少570s；未达要求不得发布文件、reload、udev test、profile load 或 unbind/bind。发布两个文件后才 reload/test，精确 load 新 profile 后才对同一个 CDC control token unbind/bind（仅关联 control/data），随后原 `nmcli --wait 50 connection up`。成功后 timer 仍等待，由主会话独立新 SSH 验收后取消。任何最终失败不自动重试；按既有受保护 rollback/现场恢复边界处理。

上游 Linux v6.1 源码仍不是板上供应商 dirty 构建的精确源码，机制与来源边界没有变化。mock 没有证明真实 udev/NM/MM 次序、DHCP、healthz200、4G DNS 或可选断 eth0 切换；这些仍是现场待验收项。

## 本地证据

在外部 final-plan 目录实际执行：

```text
python3 -m unittest -v test_nm_restore_design.py
exit 0; Ran 44 tests; OK
python3 -O -m unittest -v test_nm_restore_design.py
exit 0; Ran 44 tests; OK
python3 freeze_local.py
exit 0; immutable_inputs_verified=true; old_methods=30; new_methods=14; assertion_calls=113
```

原始成功日志保存在本目录 `mock-final-normal.log`、`mock-final-optimized.log`。`assertion-audit.json` 证明旧30个 test method AST 全部不变（其中原v1的21个继续保留），新增14个测试方法；运行时代码没有可被 -O 删除的 assert 语句。新增覆盖 rule路径与内容/UUID不变、目录/注入拒绝、所有父目录预检顺序、UID1001目录阻断profile发布、祖先UID/GID/mode/symlink、只读FS、三处同名遮蔽/断链mask、目标/temp占用、write_generated重复守卫、600s timer的570/569s边界、usr路径回滚/崩溃temp/幂等/foreign保护、manifest路径/内容/original/site注入。

首次本地运行 `local-normal-attempt001.log` rc1/30tests/5failures（只在外部保留）：新增严格元数据检查暴露旧 rollback fixture 的宿主默认0664文件；仅修改 fixture helper 明确模拟实际生成0600及root GID0，未改旧测试方法或放宽任何生产守卫。修复后中间30/43测试和最终44测试均通过。假文件系统用 TemporaryDirectory 真实文件/目录，绝对路径映射到隔离根；UID/GID由 lstat stub 显式模拟root，可注入1001或不安全mode。没有 sudo/chown，也不访问宿主生产路径或 systemd。

`frozen-final-review-manifest.json` 记录四个文件、实际外部site与renderer摘要、v2不可变输入核验及精确delta；`v2-to-final.patch` 不含实际site。没有提交或修改正式工具源码。没有创建现场stage、timer、进程；外部失败日志和冻结产物有意保留，其余本地缓存已清理。
