# 离线用例

`test_driver.cpp` 用本进程创建的 PTY 驱动真实 `SerialRs485Device` 与共享 Modbus 标准层，不碰真实串口、不发 CAN、不连网络。对端 `Simulator` 支持五个开关：无应答、忽略吸合、忽略断开、两路粘连、坏 CRC。

```sh
cmake --build <build> --target test_zs_di0_r_10a_10_r_485 -j4
ctest --test-dir <build> -R '^zs_di0_r_10a_10_r_485$' --output-on-failure
```

最近一次：19 个用例、551 条检查、0 失败。

| 用例 | 覆盖的行为 |
| --- | --- |
| `config_rejects_inconsistent_channels_and_missing_keys` | 缺键、正反映射相同、越界一律拒绝 |
| `forward_engages_only_forward_channel` | 正转只吸合通道3，读回确认后才报完成 |
| `reverse_after_forward_breaks_then_waits_then_engages` | 换向必须先断、回读、等待，再吸合另一路 |
| `stop_opens_every_channel_and_confirms_by_readback` | 整组停止以十路回读全 0 为准 |
| `other_channels_are_rejected_without_any_frame` | 其他八路的吸合请求零发帧 |
| `interlock_fault_blocks_engagement_until_both_off_read_back` | 3、4 同吸即锁存故障并拒绝吸合，只靠回读两路全断恢复 |
| `both_on_read_is_opened_at_once_without_waiting_for_a_ticket` | 空闲时读到 3、4 同吸，立刻把两路都断开，不等下一次回读也不等票据 |
| `write_echo_without_readback_change_reports_unknown` | 回显成功但读回未变按 `Unknown`，不报已到位 |
| `silent_slave_session_is_rebuilt_then_probed_slowly` | 从站无应答时重建会话并降频探测，不刷总线 |
| `idle_polling_is_read_only` | 空闲巡检只读，不发写帧 |
| `repeated_forward_stop_forward_never_leaks_tickets` | 正→停→正 100 轮，票据不泄漏 |
| `repeated_reverse_stop_reverse_never_leaks_tickets` | 反→停→反 100 轮，票据不泄漏 |
| `stuck_contact_stop_does_not_claim_stopped` | 触点粘连时停止不报已停 |
| `reverse_after_stop_waits_the_reversal_gap` | 正→停→反 跨票据换向也要等满换向间隔，不因上一张停止票已断开就直接吸合 |
| `same_direction_restart_after_stop_is_not_delayed` | 正→停→正 不套换向间隔，重启手感不变 |
| `expired_stop_opens_the_brush_channel_first_and_finishes_afterwards` | 逾期停止先写通道3／4，票据按 `Unknown` 收尾后未写完的 OFF 转空闲补断并做完 |
| `stop_on_an_already_open_relay_does_not_arm_a_cleanup` | 本来就全断的继电器停止后不留补断，不产生多余写帧 |
| `snapshot_publishes_per_channel_readback_bitmap` | 快照只在本轮回读成功时声明逐路位图，正转/反转/停止分别对应 0x04/0x08/0x00 |
| `stop_keeps_trying_until_its_budget_when_the_read_fails` | 回读失败不休掉停止票据，继续试到预算用尽再盲写十路全断 |

这些用例证明行为、顺序与故障传播，不证明电气、机械或整机验收。
