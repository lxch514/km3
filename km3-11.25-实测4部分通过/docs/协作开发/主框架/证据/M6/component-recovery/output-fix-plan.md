# 四个 KM3 单元程序输出修正：首轮回滚，纠正方案待审

依据：`preflight-001/board.json` 四个 unit 的 StandardOutput=journal / StandardError=inherit；`preflight-002/board-journal-metadata.json` 显示未配置 Storage 覆盖，持久 journal 文件存在于根 overlay `/var/log/journal`。未读取 journal 内容。`setup_can.py` 的源码和只读 `--dry-run` 明确打印每条 argv，`device/src/apps/video/main.cpp:26` 有启动 banner；不能以当前 stdout 可能缓冲为空否认程序输出落盘路径。systemd 自身服务生命周期记录仍由既有 journal 管理，本提案仅重定向 KM3 程序 stdout/stderr。

四个单元 `km3-can / km3-rt-controller / km3-core / km3-video` 分别新增 `/etc/systemd/system/<unit>.service.d/20-data-output.conf`，确切内容（替换下列 `<unit>` 为对应名字）：

```ini
[Unit]
RequiresMountsFor=/data

[Service]
StandardOutput=append:/data/km3/logs/<unit>.log
StandardError=inherit
```

远端写入范围仅四个新 dropin、`/data/km3/logs` 目录 owner，以及新的 `/data/km3/backups/<operation-id>` 子目录内公开 base unit 与权限元数据备份。不得覆盖/截断既有日志。日志目录拟设 root:km3 0750；首轮留下的四日志已经 km3:km3 0640，纠正方案只以 O_RDONLY|O_NOFOLLOW 打开并核对单链接、dev/inode/size/SHA/owner/mode，不对既有日志写入、chown或chmod。已有 backup parent 保留，仍只独占创建新 backup 子目录。当前四个 unit DropInPaths 为空；若发现上述 dropin 已存在或符号链接则停止重新审阅。保留原 M5 版本/备份，不切换 `/opt/km3/current`。

主会话另派的源码所有者将对应 stdout/stderr/RequiresMountsFor 配置纳入 `device/deploy/systemd/` 四个源单元，避免后续部署丢失。不得借此改 RT 调度、进程参数、配置、trust、网络或全局 journald。

操作前精确身份/配置/ELF/trust hash、两软件 mock、SYNC=false、eth0 DHCP、四 unit、VPS 300MiB/旧站点守卫全部重核，备份落 `/data` 并记录 hash。安装 dropin 后仅 `systemctl daemon-reload`，读取四个有效 StandardOutput/StandardError/RequiresMountsFor；这不重建既有进程 fd，随后 A1 的一次板 OS reboot 激活。不要提前重启四服务制造额外测试轮次。把修正后的有效配置、脚本 hash 和新板端快照冻结到新的 preflight 目录，更新 recover.py 对应基线并重新生成 canonical SHA，交主会话审阅后才执行 reboot。

若 daemon-reload 后配置校验失败或读回不符，在尚未 reboot 时删除本轮新建的四个 dropin，恢复原元数据，重新 daemon-reload；不停止服务、不改日志内容。仅本轮新建且空的 dropin 父目录可删除，所有日志与备份保留 `/data` 供复核。若 reboot 后发生故障，停止后续 server 阶段并向主会话提交现场事实；不在失败现场自动删除 dropin或重启任何服务。SSH 失联超过 5 分钟停下找用户，不改网。

首轮 canonical `17eab904...` 已经按主会话授权执行一次：创建专用备份、四空日志、四 dropin并 daemon-reload 后，错误地把 systemd249 的 `StandardOutput=append` 当成路径缺失，触发配置校验失败；内部回滚移除四 dropin并恢复原日志目录 owner，再 daemon-reload，rc1。随后限定只读证明四 dropin/父目录确实不在、有效 journal 已恢复、原 PID/start/ELF 不变，四日志 single-link999:9990640/size0 保留，旧 VPS 守卫不变。失败原始输出与批准的20个输入文件均完整冻结。没有执行第二次安装、reboot 或 restart。

纠正验证保持等价守卫：目标 systemd249 不导出 StandardOutputFile，只导出枚举 append。要求 `StandardOutput=append` 加唯一准确 DropInPaths、dropin 精确 bytes/hash，并解析其中唯一 `StandardOutput=append:/data/km3/logs/<unit>.log`；若系统导出 StandardOutputFile 则同时核对该路径。不能只删除原路径断言。单元配置验证不等于运行 fd 已切换；后续 OS reboot 后必须实际验证三个进程 `/proc/PID/fd/1` 与 fd2 指向对应 `/data/km3/logs/<unit>.log`，才能接受程序输出运行路径。

主会话审阅后的执行器补强：所有使用 assert 承担审批/身份/变更守卫的脚本在第一段先以显式 `if not __debug__: raise RuntimeError('optimized Python forbidden')` 拒绝 Python -O，包含远端回滚模式和只读身份快照。没有使用依赖 Python3.9 的 str.removesuffix，改为已知后缀切片。

主会话收到安装进程 rc0 还不够：必须从完整 stdout 提取唯一 `output-fix-installed-pending-reboot` 成功回执，核对 reviewed SHA、四个准确 dropin SHA、备份 SHA 集合以及原 unit PID/start/有效属性。只有回执确认后，若后续 VPS 快照/300MiB/旧站点/证书/PID 守卫失败，才向同一板发送已纳入 canonical hash 的 `python3 - --rollback` 一次。回滚模式先核对 serial/config/trust、备份路径与所有备份 SHA、manifest 中的原 metadata/PID/属性、当前四 dropin 的准确 SHA、base unit hash 和日志目录身份，再进行任何删除。仅删除四个新 dropin及空父目录、恢复原日志目录 owner/mode、daemon-reload，并验证旧有效属性与 PID/start 未变；四日志与备份内容全部保留。回滚有一次性开始/完成记录，必须收到同 SHA/backup 的成功回执才报告回滚完成，然后停止。

若安装 SSH 超时、rc非0、输出缺失或成功回执不匹配，完成状态未知：不触发主机端回滚或任何重试。若回滚传输失败/回执不明，也停止并保留未知状态，不二次尝试。安装远端自己遇到配置/有效属性失败时仍执行原来的有限内部回滚并报告失败；主机端不会把这种 rc非0 当作已安装成功重复回滚。
