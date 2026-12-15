# P0-4 正式清除实测（已完成取消 guard）

主会话审阅两次 RT 重启和非root拒绝后，明确 GO 正式 root 清除一次。

- [p04-root-clear-once.log](p04-root-clear-once.log)：guard active/waiting、当前新 RT/helper哈希、root不可变父链、mock/SYNC/CAN守卫及PID核对完成后，仅调用一次 `/opt/km3/current/km3-clear-estop-latch --config /etc/km3/device.json`。工具rc0，SSH rc0，没有重试。调用时间窗1794228034711624..1794228034792921微秒。
- 审计从0→1，记录 uid0、action clear_estop_latch，timestamp_us=1794228034767764在时间窗内；original_reasons完整保留 missing_or_invalid_state/signed_estop/shutdown/persistent_latch。文件root0600，SHA256 ca6c4eedebf6479e3bc6e44b122a6fbd04ea55138761c3dcf5fab4bd25504787。
- [p04-after-root-clear-public.log](p04-after-root-clear-public.log)：独立新SSH rc0，三个新鲜PUB样本seq57/59/61均MOCK，new RT PID15986，IPC boot930cbb50-2916-4ffe-95a3-fd679f2be9fc。latch为running/reasons[]，uid999/gid999/0600；停止、submit、dispatch计数均0；实际FIFO90/CPU4–7、SYNC=false、仅软件mock、CAN0/1 DOWN/TX0，helper及父链保持root不可变。
- [p04-after-root-clear-services-timer.log](p04-after-root-clear-services-timer.log)：四服务active/enabled，CAN单元exited；core15516/video15517未变。guard仍排队，读取时约5分钟剩余。
- [p04-root-clear-summary.json](p04-root-clear-summary.json) 为关键结果。审计fsync成功是已审实现rc0返回契约，本次实机另有审计读回证据；没有独立syscall跟踪或断电实验，不冒称做过。

没有手写latch/replay、没有重装或改信任/网络/配置、没有额外签名急停或第三次RT测试重启。工具内部为正式审计清除执行的一次stop/start与两次测试restart分别计数。

主会话独立fresh SSH确认MOCK、FIFO90/CPU4–7、running/reasons[]及单条审计，另确认G30路径A/FRESH0，随后明确GO取消P04 guard。[p04-cancel-safe-stop-timer.log](p04-cancel-safe-stop-timer.log)：stop rc0，is-active inactive/rc3（预期），list-timers 0条/rc0，SSH rc0。取消后RT仍PID15986 active/running，latch为running/reasons[]，audit仍1条且SHA不变；guard和部署回滚备份保留，没有新增清除或RT重启。
