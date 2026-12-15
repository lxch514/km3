# 049 本地准备与验收记录

范围：LOCAL ONLY；新建049工具及本证据目录，ADB/SSH实际调用0，未修改030/045/既有gate/used/failure。未访问harness，未提交或推送，未使用sudo，未执行真实帧/NMT/SYNC。

最终命令：

```sh
PYTHONDONTWRITEBYTECODE=1 python3 -m unittest discover -s tools/testing/fiber-continue049 -p 'test_*.py' -v
```

退出码0，16 tests；最终原始输出 `local-tests002.txt`。完整假流程覆盖045已测host焦点/IME布局→BACK恢复normal→全8与完整key→port焦点与已知IME→保持IME输入8888→PW-first回显→BACK恢复normal→全8→单Save→STATUS只读等待→3fresh递增样本→reopen全8/key→最终freshA。port输入中使用pan/resize非normalframe fixture，输入后隐藏键盘才回normal；不重输host。

拒绝场景包括错误host/port/未知值/source、foreign、password（含输入后出现password，确认XML后不再BACK/Save）、未知IME、foreign foreground、部分字段无进展、预算、裁剪匿名片段、非点击读取字段、保存前非B、等待阶段未知通道/帧/password。等待阶段已知offline/unknown freshness→B/stale→A/fresh使用纯内存时钟和只读transport确认。

默认命令：

```sh
PYTHONDONTWRITEBYTECODE=1 python3 tools/testing/fiber-continue049/continue049.py
```

退出码0，输出 `default-local001.json`，未连接设备。默认import仅加载并核对既有pure模块，不调用旧入口或重用旧scope。

本地失败与修正记录（均为offline fixture，无设备动作）：首次11项中2fail/1error，045 fixture的HEADER误为MATCH且键盘package可见性与045 APP_ONLY不符；第一次修正HEADER后仍1fail/1error；修正initial XML不含IME节点、但IME metadata明确shown后11/11通过。新增阶段等待与安全样例至16/16，输出 `local-tests001.txt`；最后增强port输入期间真实pan布局后16/16，输出 `local-tests002.txt`。早期失败只保存固定原因摘要，无未知原文或原始UI。

固定预算24scroll/300calls/4nav/1port focus/1Save/2已知IME BACK/360s。全局005 phase.lock与新049锁同时独占，hold生效，新049 used独占创建。每次操作核对root gate、owncode、旧依赖pins、78源、freshproof与root issued年龄。Save前重新identity、freshproof与fresh B、fresh UI坐标。错误固定枚举，永久禁止后续设备操作；无cleanup或rollback。

限制：只证明本地工具行为；本次没有板端、G30或VPS实测。实际IME/source几何变化会停止；实际滚动次数和300calls预算尚待一次049新scope证据。UI不含报告timestamp，不宣称1Hz，self_verified UNKNOWN。

清理：无远端文件/进程；仅保留新工具、冻结清单和本地证据，不创建旧scope marker。本地没有设备cleanup动作。
