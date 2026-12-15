# 正式 B/C 正向 002：仅本地准备

本轮 ADB=0、SSH=0，未控制。新独立 proof 校验77输入（76 regular+1 proto symlink）、两根152 regular检查/2 readlink；绑定新pair及真实部署/root状态receipt。旧001 manifest全部原哈希，input004/007与新源码基线未改。纯本地安全fixture12/12，见 `checks-final001/local-checks-result.json`。

`root-review-packet.json` 给出最终SHA与完整拟议preflight argv，尚未执行。`runner.py` 默认local-proof；每个远端action均需root精确 runner/plan/board SHA及exclusive-adb-window。缺gate在创建attempt目录前停止。global hold存在即停，phase.lock互斥；无ADB connect/start-server、安装、App启动/重启或登录能力。

计划阶段：preflight → status（三次同boot、seq推进）→ settings（公开key、自检、direct host/port空，不保存）→ control-fill（唯一thruster.left、显式mock/可用、范围含1、字符串1、enabled）→ execute-once。已选状态页无需重复点击设备；root可用view及限定左右上下滚动检查位置。每个action使用新的attempt名。

execute-once先完成板端守卫与原固定被动SUB观察器前3样本（完整返回），再取新鲜UI并保存send-plan（target/type/params/range/UI bounds/计数窗口）。全局issued.json以O_EXCL+文件fsync+父目录fsync在一次tap前落盘；存在即不得重发，不论成功/失败/timeout/unknown。命令仅thruster.set_output，target_id字符串thruster.left、output_percent字符串1。不使用A/API/命令IPC/伪签名/物理帧。

发送后只关联相对pre-send基线新增的完整UUIDv7，20秒总deadline限制每次观察命令，不把旧历史终态当新结果。后续只读历史保留ACK/RESULT、execution_state/completion_basis。IPC后3样本及final快照比较同RTboot/seq、driver_submit/dispatch正增，stop_request单列；缺终态或正增均如实STOPPED/pending且绝不重发。

密码节点在任何UI持久化前立即停止，不保存该页rawXML/节点/截图。系统dump和rawUI只内存解析；落盘仅白名单KM3公开节点，出现非白名单动态文本时不保存截图。前台精确接受目标App的.MainActivity或完整类名，不接受其它Activity。板端只读脚本精确核对bus.mock与network.sync_enabled=false，不再把所有sync字段当布尔。

严格1Hz pending：UI只证明新鲜/source seq推进；UI age timer和IPC发布频率均不能证明core STATUS_REPORT频率。需root VPS真实STATUS_REPORT源时间/连续seq/观测时间。UI ACK可能由服务器acked映射，真实设备ACK来源需root按command_id关联鉴别设备后的command_attempts。外部业务并发排除/服务器内存证据也由root独立补采。

保留本地失败：local-proof-002曾因顶层捕获SystemExit(0)在成功proof后返回rc1，无远端动作；已收窄为Exception，local-proof-003 rc0，最终fixture12/12。没有远端文件、持久进程或清理事项；本地准备不等于实机验收通过。
