# B4 live preparation004 — LOCAL ONLY / CLOSED

003真实prepare在八项原值持久保存后停止：一个无法关联的输入框越过内容视口上沿，导致全局fields拒绝，即使已知timeout目标完整可见也无法继续。已审阅的一次只读几何证据保留于 `../B4-settings-readonly-001/observe-once-001`；root审阅SHA为 `6cf902a9dc1fc7aff175d152a42d04fb20238b18325cb3f76cf8e585df2372c3`。004没有实际运行，不复制或重置003消费标记、gate、known_hosts和输出。

唯一行为修正位于public_ui.py设置路径。`Preparation.settings_viewport(root,nodes)`要求唯一、源码语义和几何一致的android.widget.ScrollView，拒绝键盘/外部UI及视口子树外输入框。`fields`仍在四层self/ancestor中识别八个固定标签或tag；任何冲突、重复已知字段、完整位于视口中的未知框均停止。只有零关联且实际越界、仍与视口相交的框记为INCOMPLETE/nonactionable；仅记录bounds/viewport，不关联身份、不保留其值或未知描述/资源ID。仅触边不构成越界证据。完全不相交的框停止。

`timeout_target(root,nodes)`只返回唯一已知并完全包含于同一视口中的timeout；已知但越界则返回None，由既有find在原预算内继续滚动，绝不编辑该框。prepare和restore都使用此helper。所有八项原公开值仍须先经原校验、跨扫描稳定性检查并持久保存，之后才可进行15000→30000编辑；保存/重开必须全部八项精确匹配、另外七项不变，恢复必须重新测量prepared八项并保存/重开原八项。共享replace（包括DEBUG空值→0）、capture/sign/export、密码/新鲜度判断、协议/bridge/watchdog均未改。

本地operator默认RT参考现显式固定为cd8d63581e65a4f5f2c30ea4e050b75d81b76ec3b86837387e95311d46edaf32。正式outer仍须由root独立审阅并绑定精确core/RT/video、输入和本目录8个源码hash。共享phase.lock/hold、15分钟settings时效、outer≤360秒、inner prepare/restore≤300秒、sign/SSH≤60秒、原5秒capture/24秒remaining及所有预算不变。Python3.10 PostgreSQL元数据修复从003继承，签名时间解析不变。命名/模块别名更新到004。

```sh
python3.10 -B docs/协作开发/主框架/证据/M6/B4-live-prep-004/local_operator.py
python3.10 -B docs/协作开发/主框架/证据/M6/B4-live-prep-004/orchestrator.py local-plan
python3.10 -B docs/协作开发/主框架/证据/M6/B4-live-prep-004/test_new.py
python3.10 -B docs/协作开发/主框架/证据/M6/B4-live-prep-004/test_metadata.py
python3.10 -B docs/协作开发/主框架/证据/M6/B4-live-prep-004/test_settings.py
```

继承24+8项断言均保留；仅将两个旧设置fixture补成真实ScrollView层级。新增20项测试使用脱敏实测geometry，覆盖旧拒绝复现、内部未知/触边、标签冲突/重复、clipped target、唯一视口/IME/foreign、八项未齐不编辑、持久保存失败不编辑、跨扫描稳定、保存/恢复其他七项精确匹配。测试中所有UI动作都是本地fake。首次测试的fixture构造错误与修复记录保留，不冒充现场运行。

`settings-geometry-fixture.json`只有审阅后的几何、已知标签key和合法公开值；匿名身份/值和原XML未重建。`original-integrity.json`冻结99份旧003/005/原server003/observer证据源码及标记；所有hash/大小重新检查。`../B4-server-rewrite-006/correction_lineage.py`给出003→004/005→006逐字节和AST白名单；`lineage.py`保留原server003→006算法白名单。最终本地命令、rc及测试总数见validation-local.json，运行源码8项见source-freeze.json。

本交付无有效gate、known_hosts、root provenance、新App签名、实际设备/服务器动作或恢复需求。Root另行制作精确可信输入和新gate；不运行B5，不修改当前Android77/APK/policy，不应用隔离副本中的App修复。
