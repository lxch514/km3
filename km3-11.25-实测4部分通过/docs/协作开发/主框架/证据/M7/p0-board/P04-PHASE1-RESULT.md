# P0-4 第一阶段实测

仅在主会话实际单次 G30 急停并审阅 signed_estop 证据后执行。没有 root 清除，没有第三次测试重启，没有 CAN/core/video/网络操作。

- [p04-guard-prepare.log](p04-guard-prepare.log)：板上 root0700 目录，safe-stop.sh root0600，写入与目录 fsync 后预约600秒只停止新RT的timer；systemd-run/is-active/waiting均rc0。
- [p04-first-restart-command.log](p04-first-restart-command.log)、[p04-first-restart-public.log](p04-first-restart-public.log)：第一次且仅新RT重启rc0。PID15515→15722，IPC boot 2201b922-fa4a-41db-93b8-ecb018f7d1e0→5c571e6d-c03e-4f8a-bd35-623f3951bb8d。
- [p04-second-restart-command.log](p04-second-restart-command.log)、[p04-second-restart-public.log](p04-second-restart-public.log)：第二次且仅新RT重启rc0。PID15722→15779，IPC boot→b67f6112-e750-4bb9-b4a7-568fbb2f7986。
- 每次三个新鲜PUB样本均ESTOP，锁存保留 signed_estop，追加 shutdown/persistent_latch；submit/dispatch0，新IPC boot各自停止计数2。跨boot不做计数差。FIFO90/CPU4–7，CAN DOWN/TX0，SYNC=false，只有软件mock。core PID15516、video PID15517在两次重启前后均保持。
- [p04-nonroot-denial.log](p04-nonroot-denial.log)：唯一一次 `runuser -u km3 -- /opt/km3/current/km3-clear-estop-latch --config /etc/km3/device.json` 实测rc2，负例符合预期；SSH包装器rc0。前后观察见 [p04-before-nonroot-public.log](p04-before-nonroot-public.log)、[p04-after-nonroot-public.log](p04-after-nonroot-public.log)。PID/IPC boot、latch全部字段和SHA、audit不存在/0记录、停止计数2均未变化。
- [p04-restarts-summary.json](p04-restarts-summary.json)、[p04-nonroot-summary.json](p04-nonroot-summary.json) 为精简对比。锁存当前SHA为 be440baec85d959e65b47a43e6128dd5d5a4910fa257e0d6a898bf9adf3e9f3e。
- 所有远程包装器SSH rc0。原始每个子命令rc均保留；唯一非零为预期的非root rc2。

截至本阶段，ROOT清除及timer取消均HOLD，等待主会话独立审查。timer仍排队，其状态见 [p04-phase1-timer.log](p04-phase1-timer.log)；到时只停止当前新RT并持久锁存，不恢复旧版本、不清除状态。
