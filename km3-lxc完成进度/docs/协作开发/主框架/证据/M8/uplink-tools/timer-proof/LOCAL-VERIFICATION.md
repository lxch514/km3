# M8 置备看门狗：typed timer 与取消竞争，本地验收

本轮仅修改 `tools/board_backup_uplink.py`、两份既有备份上行测试和本目录验证说明。
没有实际 SSH、ADB、busctl、systemd、NM、udev、sysfs 或硬件动作，没有 stage/commit；
各命令在离线 runner 中模拟。其他模块的并行修改未回退。

安全决策来自 typed `busctl`，不使用 systemctl 的人类可读时长：

1. 验证 GetUnit 返回的精确对象路径，以及 timer active/waiting、service inactive/dead、Job 为零。
2. `NextElapseUSecMonotonic` 必须是单个 `t` uint64；`TimersMonotonic` 必须只有一个 `OnActiveUSec`，
   duration 等于请求秒数且 deadline 与前项相同。
3. 与板端当前 `CLOCK_MONOTONIC_ns` 及排队前时间比较，要求实际剩余时长位于请求值减 30 秒到加 1 秒之间；
   同时拒绝在请求值之前出现的 deadline。返回并保留的是系统实际 deadline_ns，取消时不会重新加上完整预算。
4. `ExecStart` 必须恰好是一个未执行过的命令：执行路径 `/usr/bin/python3`，argv 只有该解释器和本次回滚脚本，
   ignore-failure 为 false，时间戳/PID/退出元数据均为零。包含脚本路径的其他命令不能通过。

为保留原测试并便于诊断，仍采集 human NextElapse 显示值；该值不参与判断。
typed proof 失败时只删除本次内部准备标记、停止本次 timer/service 并报错，不进入受管文件写入或恢复。
回调和取消过程共用 root 备份目录内的 flock；回调还必须看到成功证明后写入的 ready 标记，
因此验证前被排队的回调不能修改网络文件。

取消时持有同一把锁，停止 timer 后通过 typed ListUnits/ListJobs 两轮快照检查目标单元与队列，
再复查实际 deadline 和 fired 标记，最后才移除 ready/armed 标记。
timer 停止不能证明已排队的 service job 不会执行：发现 job、运行态、fired、锁竞争、deadline 过期或格式错误均保留标记并拒绝取消。
瞬态单元被 systemd 回收时，只接受正确 typed 列表中的缺席证明；任意 GetUnit/查询失败不被解释成缺席。

新增十项测试覆盖错误类型/零/过去/过远/错误 duration 的 deadline、实际预算不因读取延迟延长、
不精确 argv/已执行元数据拒绝且原文件 inode/mtime 不变、inactive service 但 job 排队、
timer 停止后仍活动、证明过程中 fired、flock 竞争、准备/取消后的回调无副作用、取消中过期、
单元回收与畸形列表的区分。

```text
PYTHONDONTWRITEBYTECODE=1 python3 -B -m unittest discover -s tools/tests -v
Ran 345 tests in 21.276s
OK
exit_code=0

bash tools/check-docs.sh
exit_code=0
bash -n tools/deploy_board.sh
exit_code=0
python3 -B tools/deploy_board.py --help
exit_code=0
python3 -B tools/provision_board.py --help
exit_code=0
git diff --check -- tools/board_backup_uplink.py tools/tests/test_backup_uplink.py tools/tests/test_backup_uplink_v2.py
exit_code=0
```

原始摘录为 `verification.log`，完整 raw log 保留在外部 `/home/zakiu/km3-artifacts/M8/uplink-tools/timer-proof/`。
原 335 个测试方法及其断言 AST 全部保留，仅一个旧 timer 测试的 fake runner 补了 typed 响应；
新增 10 方法、44 处断言。基线记录、方法名与对比结果见 `assertion-preservation.json`。

最终 helper SHA256：`0c14e1aa33d5cbe49fc3ab169218a1044e359c9435ef97caf68ddd1cac69b0bb`。
三份源码哈希列于 `source-sha256.json`。共享 helper 内嵌、manifest SHA 绑定与 isolated Python 验证仍通过；
含 shell 引用的远端命令长度为 deploy 92048、provision 62086 字节，低于 131072 字节。
v2 外部站点 SHA256 `076b204a512809fa7cfb4a012160856ebb6fe1a6fb87dc3fc040bf984fefc275`
和旧站点 `9a6a11…` 均未改变，渲染的路径/字节/UUID 仍与冻结 renderer `75417f…` 完全相同。

临时测试目录已清理，明确证据保留。没有真实 timer/回调/取消竞争验收，也没有声称执行过现场部署。
运行时实际 model/effort 元数据不可用，未宣称已核实解析到的模型或 reasoning effort。
