# M7 eth1 地址清理实测结果

2026-11-09 主会话核对 P0-4 完成及其 guard 已取消后，明确授权一次现场操作。实际只执行一次，无重试。所有现场命令、rc、输出和时钟见本目录 `actual-*.json` 及 [完整日志](actual-orchestration.log)。

- [公开预检](actual-preflight.json)：rc=0，serial/boot 一致；原始 exact 双地址；SSH 返回路径 eth0；CAN0/1 DOWN/TX0；SYNC=false，仅两个软件 mock；本次目录不存在，timer not-found/inactive。
- [安全安装](actual-install.json)：rc=0，root0700 新目录和 root0700 新文件，O_EXCL/O_NOFOLLOW，文件与目录 fsync；脚本 SHA256 `de36662db0b55d135fef24b425f3507ae02b9fd590cfea8bf1ad0be6d28d8f11` 与审查版本一致。
- [执行修改](actual-apply.json)：rc=0。timer 20 秒 / AccuracySec=1 秒，active + waiting 先于 NM 修改；`nmcli --wait 2 connection modify c9dc9dbe-39e4-5e50-b8bf-b083708c7b32 ipv4.addresses 192.168.144.10/24` rc=0，然后 `nmcli --wait 2 device reapply eth1` rc=0，没有 down/up。guard 前开始计时，applied 事件 elapsed=0.112303663 秒。
- [即时 G30 只读观察](actual-g30-inspect.json)：rc=0，耗时 2.418649150 秒，唯一动作 `inspect --execute`；COMPLETED/PUBLIC_APP，path_a=true，FRESH，age_seconds=0。输出为 helper 已脱敏的 JSON；未收集、保存或计算 UI XML 的哈希。脱敏 stdout SHA256 为 `e31fa80f271cd711dc75bc118ad5dc64b56b914dca087185da1a121283adce24`。observed_epoch 在 helper 返回时立即记录。
- [条件确认](actual-commit.json)：rc=0，板端 guard elapsed=3.057133376 秒；以实际 post-apply App 观察和脱敏日志 SHA 提交，板端独立复查 eth0 SSH、对端 `.144.11:45406`、profile 与运行时仅 `.144.10/24`、timer active 后，才停止本次 timer（rc=0）。小于18秒成功窗口，也满足用户30秒路径A恢复要求；没有触发回滚。连接端口始终为45406，观察结果支持原连接持续存在。
- [32秒后独立 SSH 复核](actual-postverify.json)：rc=0，phase=committed，timer inactive/dead，rollback service inactive/dead，systemctl list-jobs 为空；profile 和运行时均只有 `.144.10/24`，gateway/DNS 仍为空；peer `.144.11:45406` 仍 established，SSH 返回路径 eth0。实际本地总耗时 32.595853990 秒，包含主动等待超过回滚窗口。
- [窗口后 G30 补核](actual-afterwindow-g30.json)：获准的额外一次只读 inspect，rc=0，COMPLETED/PUBLIC_APP，路径 A，FRESH，age_seconds=0。UI 同时显示 session_ui=OFFLINE/offline_notice=true，属实记录；本项只验路径 A，无服务器或会话操作。

本次未修改 WiFi、eth0、默认路由、G30 网络、CAN、服务配置、信任或应用；未进行控制动作。自动回滚实机分支因成功确认而未触发；其失败分支只在本地 mock 10/10 中验证。没有以 mock 结果代替现场回滚耗时。

保留物：板端 `/run/km3-m7-network-cleanup/` 内 root0700 脚本、root-only 状态与事件日志留作复核；timer/service 均 inactive，无 queued jobs。未主动删除这些证据。外部产物及执行脚本保留在 `/home/zakiu/km3-artifacts/M7/network-cleanup/`；本地 __pycache__ 已清理。未碰其他工作者目录。

修订记录 2026-11-09：记录一次授权现场操作及窗口后复核。
