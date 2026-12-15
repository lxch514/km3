# B4 server rewrite007 — LOCAL ONLY / CLOSED

007从006精选源码、测试和默认关闭schema派生，PREP改为`B4-live-prep-005`；OLD始终为原`B4-server-rewrite-003`。差异只有阶段/schema/audit/once/module名称、005依赖和previous005公开签名引用；历史约束键`previous_004_complete_and_watchdog_settled`保留不变。consumer/collector/SQL/恢复/时限算法没有新增改变。旧006/004失败、gate、hosts、provenance和消费标记不复制、不删除、不复用。

005的唯一行为修复及当前页noaction、精确nav-tag和脱敏诊断规则见`../B4-live-prep-005/README.md`。007不编辑设置，必须消费005独立准备并保存/重开的全部八项settings receipt和minimal sign geometry。正式单次B4五场景bridge与VPS改写分开授权；007要求成功005新公开签名及watchdog settled，UUID7不同、seq更高且ts更新。可见旧公开包只能在精确hash绑定时允许，不作为新包使用。根信任、正式密钥、签名与capture方式均不变。

继承`output_percent`精确字符串0→0.0改写、单次transaction/core cycle、原core至多一次恢复；native ACK false/EUNAUTHORIZED、无RESULT、零额外IPC submit/dispatch/stop delta；RT epoch/ELF/source77/FD/CAN、每次SQL前MemAvailable≥307200KiB、六个被动计数样本；capture剩余≥24秒、consumer≥23秒、outer≤360秒/site60秒/gate90秒/preflight20秒全部保留。PostgreSQL元数据0..6精度parser逐字节不变；严格signed-Z解析及原server003 `public_input.py`逐字节不变。

本地16条命令全部rc0；继承88+新增30=118项测试通过，所有动作是本地fake。`validation-local.json`保留完整argv/stdout/stderr/rc。`correction_lineage.py`独立比较004→005/006→007字节和AST，冻结191份旧证据；`lineage.py`基于hash固定的005/006显式白名单证明原server003→007算法边界。运行绑定30项见`source-freeze.json`，包含005八项、原server003三项和source77两项摘要。

```sh
python3.10 -B docs/协作开发/主框架/证据/M6/B4-server-rewrite-007/local_operator.py
python3.10 -B docs/协作开发/主框架/证据/M6/B4-server-rewrite-007/closed_contract.py
python3.10 -B docs/协作开发/主框架/证据/M6/B4-server-rewrite-007/correction_lineage.py
python3.10 -B docs/协作开发/主框架/证据/M6/B4-server-rewrite-007/lineage.py
python3.10 -B docs/协作开发/主框架/证据/M6/B4-server-rewrite-007/source77.py
```

`contract.CLOSED.json`批准为false，未测未来值保留未知占位，不构成授权。Root审阅后另行提供绝对canonical、无symlink、≤2MiB的七项精确输入：既有可信known_hosts、005 geometry/settings、原source/runtime/restoration proof、007 schema provenance；可选prior_envelope必须精确hash。路径只允许007、005或M6/independent。工具不做keyscan/TOFU，也不重盖历史运行proof时间。

本地交付无实际ADB/SSH/network/SQL/签名/服务动作，无actual gate/hosts/provenance/once/row/audit，无现场恢复。当前Android source77/APKs/policy及设备版本不变；未修B5 blocked nonce helper，未应用隔离App改动。现场B4与VPS验收尚待执行。
