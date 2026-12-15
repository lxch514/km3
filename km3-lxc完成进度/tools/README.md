# tools — 主机侧脚本

| 脚本 | 用途 |
| --- | --- |
| `check-deps.sh` | 校验 `install-deps.sh` 所列依赖与两个 CMake 工程的 `find_package` 一致（CI 调用） |
| `check-docs.sh` | 校验文档引用、仓库内路径引用、目录树、CAN 写法歧义（CI 调用） |
| `check-drivers.sh` | 硬件驱动解耦断言：五件套齐全、链接白名单、驱动互引、能否从 `device/CMakeLists.txt` 到达（CI 调用） |
| `check-manual-citations.sh` | 手册溯源闸门：引用目标须真实存在、`od.json` 每条目带 `status`/`cite`、源码里的索引字面量同行须带引用（CI 调用） |
| `install-deps.sh` | 安装 C++ 工具链与库（需 sudo；分组安装，单组失败不影响其余） |
| `build_pqxx_compat.sh` | 默认 dry-run；对固定的官方 6.4.5 源码应用 RAII 补丁，只在用户指定的 prefix 构建静态库，不修改系统包 |
| `build_tsan_zmq.sh` | 默认只读预览；`--build --prefix <新绝对路径>` 构建插桩 libzmq 4.3.4；可选 `--archive <源码包>`、`--jobs N` |
| `fetch_third_party.py` | 默认只读预览（或 `--dry-run`）；`--apply` 拉取固定快照，`--snapshot NAME` 可重复指定，`--destination-root PATH` 指定外部目标，`--index-root PATH` 指定索引 |
| `android-setup.sh` | 打印 Android SDK / JDK 安装命令（需先装 JDK 17） |
| `deploy_board.sh` | 面向用户的设备一键部署入口：默认只读检查，`--apply` 重建当前源码、置备并原子切换版本，保持服务状态 |
| `deploy_board.py` | 一键部署的主机侧 Python 标准库实现；显式 `--activate` 才替换单元并启用启动，失败回滚；默认保留服务状态 |
| `deploy_board_remote.py` | 由一键入口经 SSH 传入的板端校验与事务实现；不单独调用 |
| `provision_board.py` | 主框架字段迁移、板端密钥与配置指定的静态直连置备；可显式从外部站点 JSON 置备持久备份上行；默认只读，apply 必须匹配审查计划 hash |
| `provision_board_remote.py` | 板端置备实现，经 SSH 传入；设备私钥只在板上生成、保管，不导出 |
| `board_backup_uplink.py` | 外部站点配置 v1/v2 严格校验、备份上行 NM/udev 精确渲染与升级保留证明；v2 显式选择受信规则目录并拒绝同名遮蔽，随 SSH 源码内嵌传送，置备前验证独立自动回滚 |
| `provision_user_key.py` | SSH 增补 G30 P-256 SPKI 公钥；默认只读，人工确认完整指纹及原信任表 hash 才 apply |
| `provision_device.sh` | 设备端置备：用户/目录/数据盘挂载/udev/单元（默认 dry-run，需 `--apply`） |
| `deploy_device.sh` | 设备端部署：版本目录 + 符号链接原子切换 + 失败回滚 |
| `deploy_server.sh` | 原生服务器发布：默认只读 dry-run，Release/none、静态修补 pqxx、版本内迁移、`/readyz` 和数据库/服务回滚 |
| `provision_server.sh` | 原生服务器置备：默认只读 dry-run，审查后的 PGDG16 离线包、资源预算、普通角色和最小权限 systemd |
| `server_deploy.py` | 服务器部署主机入口：显式 `--apply` 才构建、生成 manifest 并上传受控发布包 |
| `server_deploy_remote.py` | 服务器专属只读检查、PG16 置备与版本切换事务；只由审查后的部署入口调用 |
| `server_ingress.py` | 精确 API 域名 vhost、同 inode Nginx 配置事务及复用经验证的官方 ACME 工具；默认只打印计划 |
| `server_acme_renew.py` | API 专属证书续期：稳定维护路径、并发锁、30天窗口、只清本次 Certbot 容器，换证后实际 API 门禁失败只回滚 API 证书 |
| `install_server_renewal.py` | 安装 API 专属 root 维护 helper 与错峰持久 timer；默认只读计划，显式 apply 才安装并执行现证未到期检查 |
| `deploy_web.sh` | 管理端部署：静态产物 rsync 到版本目录 + 符号链接切换（无服务重启） |
| `deploy_hwtools.sh` | 硬件驱动工具源码交付：tar 经 ssh 送到 `/opt/km3/hwtools/<版本>/` + 符号链接原子切换 + 失败回滚（**需 root**，默认 dry-run） |
| `sign-firmware.py` | **离线**固件签名（Ed25519），产出 manifest.json |

**本表只索引 `tools/` 直下一层的脚本。** 子目录里的脚本有各自的入口，不列在这里：
`tools/hwdriver/` 是驱动骨架与对象字典生成器（入口见 `device/drivers/_template/README.md`），
`tools/hwtui/` 是板载 TUI 的公共库（被各型号驱动的 `tools/<型号>.py` 复用）。
把它们混进本表会让"tools/ 下有哪些**主机侧**脚本"这件事不可读——
这张表的读者是要在主机上跑脚本的人，而子目录里的东西是给人抄的库。

这条边界是**机检**的：`check-docs.sh` 第 5 项只 `os.listdir("tools")` 一层，
不递归，因此子目录脚本未列入本表不会让 CI 变红；反过来，顶层脚本漏列必红。
两处的口径必须一致，改任何一处都要同时改另一处。

普通用户请先使用 `./tools/deploy_board.sh` 检查，确认停机窗口后使用
`./tools/deploy_board.sh --apply` 安装。默认目标为 `root@192.168.0.246:22`，
首次创建业务用户、复用已挂载 SSD、校验配置并安装单元；**不启动、不 enable 服务，
不设置 CAN**。升级保留现有配置和单元。使用说明、失败恢复及当前功能边界见
[设备一键部署](../docs/部署/设备一键部署.md)。只需 Python 3 标准库和已有 SSH 认证；
真正安装时主机还需 CMake、AArch64 交叉编译器及项目所需头文件。

以下是历史分拆脚本的职责说明；它们的启动行为不同于新入口，**不要与新入口串联运行**。

**历史分工**：`provision_device.sh` 负责"这台机器具备运行条件"（用户、目录、挂载、单元、udev），
只需在机器首次上线或重装后执行一次；`deploy_device.sh` 负责"把新版本放上去"，
每次发布都跑。两者不可互相替代——部署脚本会 `systemctl restart`，
而单元文件由置备脚本安装，所以**新机器必须先置备再部署**。

旧部署脚本均支持 `--dry-run`（`deploy_hwtools.sh` 默认即 dry-run，需 `--apply`）。
`deploy_hwtools.sh` 是其中唯一的例外——它**需要 root**：目标是 `/opt/km3/hwtools/`，
而 `/opt` 属 root 且 `km3` 用户 `CapEff=0`，所以它经 `ssh root@<主机>` 执行。
但它投的是**源码**：不装服务、不重启进程、不进 `SERVICES_CORE`，
也不改 `device/deploy/binaries.txt` 那份枚举（见 `硬件驱动开发路径.md` 末节）。签名工具的私钥**不得进入生产路径**；
服务器只分发固件，不持私钥（见 `OTA升级方案.md §六`）。

管理端是静态站点，因此 `deploy_web.sh` **不重启任何服务**，回滚即切回上一个
版本目录。它要求 nginx 已按 `管理端Web程序架构.md` §八 配置：
静态根指向 `current`、SPA 回退到 `index.html`、`index.html` 不缓存、
`/api/` 反代到本机服务端（**同源是 Cookie 会话与实时通道的前提**）。


驱动接口 v2 的 `instances[].model_options` 配置按型号分别包含 lift、pressure 或 relay：抬降的 reduction_ratio/direction 与 mm、deg 各自的 range_min/range_max/tolerance；压力的 reference/scale/范围；继电器的 channels 与可选 brush_channel。不得在工具里另写现场默认值。键、范围与拒绝规则见 [配置说明](../device/config/README.md) 和 [唯一冻结文档](../docs/协作开发/驱动接口冻结-v2-2026-11-10.md)。现有三个生成器的 OD／PMP4010 守卫保持，接口升级不是手册核对或实体准入。
