# B4 server rewrite006 — LOCAL ONLY / CLOSED

006从不可修改的005精选源码/默认关闭文档/测试派生，PREP改为B4-live-prep-004；OLD始终为原B4-server-rewrite-003。差异只有006阶段/schema/audit/once/module命名、004依赖及previous_004_complete_and_watchdog_settled等前置引用。005的运行、consumer、collector、SQL及严格PostgreSQL元数据解析算法均未改；不复制gate、known_hosts、provenance授权、attempt输出或消费标记。

004的设置修正和脱敏实测回归见../B4-live-prep-004/README.md；006不修改设置，仅使用004重新准备且保存/重开的八项settings receipt和minimal sign geometry。执行前必须有成功004新公开签名及watchdog settled；要求不同UUID7、更高seq和更新ts，已知旧包只有精确hash显式绑定时允许可见，不能作为新包使用。sign-only/capture API由PREP004提供；5秒capture、24秒capture remaining、23秒consumer remaining、outer≤360秒/site60秒/gate90秒/preflight20秒不变。

保留native Ed验证、DB精确output_percent字符串0→0.0改写、单次transaction和core cycle、原core恢复上限1、零App sends/bridge/额外IPC命令、RT epoch/ELF/source77/FD/CAN守卫、每次SQL前MemAvailable≥307200KiB，以及六个passive样本的submit/dispatch/stop三计数delta0。期待native ACK false/EUNAUTHORIZED且无RESULT，行、audit与once均保留。已有005的失败与所有旧状态不重置。

```sh
python3.10 -B docs/协作开发/主框架/证据/M6/B4-server-rewrite-006/local_operator.py
python3.10 -B docs/协作开发/主框架/证据/M6/B4-server-rewrite-006/closed_contract.py
python3.10 -B docs/协作开发/主框架/证据/M6/B4-server-rewrite-006/correction_lineage.py
python3.10 -B docs/协作开发/主框架/证据/M6/B4-server-rewrite-006/lineage.py
python3.10 -B docs/协作开发/主框架/证据/M6/B4-server-rewrite-006/source77.py
python3.10 -B docs/协作开发/主框架/证据/M6/B4-server-rewrite-006/test_local.py
python3.10 -B docs/协作开发/主框架/证据/M6/B4-server-rewrite-006/test_operator.py
python3.10 -B docs/协作开发/主框架/证据/M6/B4-server-rewrite-006/test_metadata.py
```

14+11+11项继承测试保留所有断言，仅更新命名/依赖。两份lineage同时检查字节和AST：correction_lineage将005→006限于绑定变化；lineage通过hash固定的原005显式白名单再转006，证明原server003→006的全部允许差异。三个PostgreSQL元数据parser在003/004/005/006之间逐字节相同。签名协议public_input保持原server003字节。

contract.CLOSED.json批准为false且全部未来值未知，不构成授权。Root必须另行提供绝对canonical、无symlink、≤2MiB的七项精确输入：既有可信known_hosts、004 geometry/settings、原source/runtime/restoration proof、006 schema root provenance；可选prior_envelope须精确hash。路径只允许006、004或M6/independent。工具不做keyscan/TOFU/信任写入，不派发新的独立授权。

source-freeze.json含30项运行绑定，包含004源码8项、原server003工具3项、当前与冻结Android77两项摘要及原生产源码；validation-local.json保留命令/rc和零真实调用证明。无ADB/SSH/network/SQL/签名/控制/服务动作，未创建actual gate/once/row/audit；无现场恢复。当前Android77、APKs/policy及隔离App修复均未变更。
