# P0 板端部署结果

已按主会话 GO 部署冻结包 `54e0f08a94483aad9a56438b6f11409de37688ea9de0bbba553eae6e25fba4d3`，版本 `m7-p0-20261109`。没有重建或换包。

- [live-preflight.log](live-preflight.log)：新的只读身份/current/configSHA/replay存在/CAN DOWN TX0/eth0路由检查，SSH rc=0。
- [live-prepare-rollback.log](live-prepare-rollback.log)：先在板上 root0700 目录写已审回滚，1200秒 systemd-run rc=0，timer active/waiting 均 rc=0，才开始升级。
- [live-deploy.log](live-deploy.log)：现有远端升级事务 `--data-source /mnt/ssd --apply --activate --preserve-can-state`，SSH rc=0，phase=完成。完整输出保留；[live-result-summary.json](live-result-summary.json) 只保留关键字段和实际三业务 unit 操作，全部子命令 rc=0；没有任何 CAN 单元变更或 replay 初始化调用。
- [live-postverify.log](live-postverify.log)：独立新 SSH rc=0。四单元 active/enabled，CAN 单元 exited，四 ELF 和三进程实际 `/proc/PID/exe` 哈希匹配冻结清单。47 个 release 路径均 root:root、不可组/其他人写，目录0755，clear helper0755；现场配置 SHA未变，SYNC=false。
- RT PID15515 实测 SCHED_FIFO、priority90、CPU4–7；boundary/ZMQ线程为普通调度、CPU0–3。CAN0/1 均 DOWN、TX0，CAN 单元 SHA不变。logs 为 uid999/gid999/0700，四日志业务属主且非组/其他人可写；部分日志被新 writer 以更严格0600创建，符合守卫。
- 首启锁存文件 `/data/km3/state/estop-latch.json` 为 uid999/gid999/0600，state=latched，reason=`missing_or_invalid_state`。没有 seed、初始化或清除。三个被动本地 PUB 新鲜样本实际 mode=estop，sequence415/417/419，同 IPC boot `2201b922-fa4a-41db-93b8-ecb018f7d1e0`；driver submit/dispatch 均0、stop请求2。该订阅不开 command socket，也不发送 Request，原始 wire 不保存。
- 主会话独立新 SSH 验收后发出条件 GO；本任务补齐 mode/helper检查后才取消部署 timer：[live-cancel-deploy-timer.log](live-cancel-deploy-timer.log)，stop rc=0，is-active inactive/rc3（预期），list-timers 0条/rc0；SSH rc=0。回滚目录和 SHA核对后的脚本保留在板上，没有排队预约。

当前仍为 ESTOP，这是首启持久锁存的预期状态，不是最终 MOCK 交付。没有执行 root清除、两次RT测试重启、G30/服务器操作、网络调整或CAN日志维护。P0-1/P0-4完整三端验收和最终审计清除仍由主会话继续。没有 commit/push，未改其他源码。
