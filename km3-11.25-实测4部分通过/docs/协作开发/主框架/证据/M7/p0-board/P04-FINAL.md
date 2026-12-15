# P0-4 实机验收交接（软件mock、CAN关闭）

本子任务的P0-4流程已完成，所有正向命令与SSH包装器rc=0；非root负例rc=2符合预期。原始命令、返回码和选定公开数据均保留。

1. 主会话唯一一次G30全局急停后，[p04-signed-estop-proof.log](p04-signed-estop-proof.log) 证明同RT/IPC boot停止请求2→4、signed_estop持久化、submit/dispatch0、三个新鲜ESTOP样本。
2. 严格两次且仅新RT测试重启：PID15515→15722→15779，均新IPC boot、新鲜ESTOP，signed_estop原因保留；FIFO90/CPU4–7、CAN DOWN/TX0、SYNC=false。[P04-PHASE1-RESULT.md](P04-PHASE1-RESULT.md) 包含逐步raw链接。
3. 唯一一次非root清除拒绝rc2；latch SHA/内容、audit、RT PID/boot、停止计数均不变。
4. 主会话再次GO后，正式root清除严格一次，无重试。工具内部执行一次stop/start，这与上述两次测试restart分开计数。审计0→1、uid0、时间在调用窗内、原原因完整保留；新RT PID15986/newboot，三个新鲜MOCK样本，running/reasons[]、submit/dispatch/stop0。core15516/video15517未变，四服务active/enabled。详见 [P04-ROOT-CLEAR-RESULT.md](P04-ROOT-CLEAR-RESULT.md)。
5. 主会话独立fresh SSH及G30路径A/FRESH0确认后明确GO，才取消 `km3-m7-p04-safe-stop-20261109.timer`。stop0，inactive/rc3预期，list0timers/rc0，SSH0。[p04-cancel-safe-stop-timer.log](p04-cancel-safe-stop-timer.log) 还确认RT15986仍active/running、latch running/reasons[]、audit仍1条/原SHA。

保留 `/data/km3-m7-p04-20261109` guard、root0600审计，以及 `/data/km3-m7-p0-rollback-m7-p0-20261109` 部署备份；两种本任务timer均已取消，没有活动远程操作。没有额外签名急停、第三次测试restart、第二次root清除、CAN/core/video/网络变更、JSON清除、手动replay/trust/cloud配置操作或旧版本回退。

没有做真实执行器、断电或实机进程crash实验。审计fsync成功依据已审实现rc0返回契约及现场审计读回，不冒称独立syscall跟踪。

**不能据此报告整体P0所有实机场景通过。** 主会话已确认P0-1有效会话恢复仍待办：用户会话在服务器停启测试之前已过期，现场不允许代登录或修复。eth1双地址清理待后续独立网络任务，本子任务未操作。
