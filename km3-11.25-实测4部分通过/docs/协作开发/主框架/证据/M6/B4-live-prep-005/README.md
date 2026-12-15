# B4 live preparation005 — LOCAL ONLY / CLOSED

005从004精选源码、公开几何fixture及测试派生。004真实prepare在首次`click('设置', nav=True)`因`clickable parent 设置`停止，尚无tap/scroll/edit/save/sign；timeout仍15000。Root失败复核SHA为`2b92651411c7869e787e630e48cee11c887a64aca0f93d76ce26a4f23b7755f3`。只读观察已确认当时App位于设置，但未保留nav语义，所以“因为选中tab不可点击”仍是假设。旧004/006及其失败、消费标记、授权输入全部保留；005不重置或复用它们。

唯一新增行为在`public_ui.Preparation`的共享nav入口，覆盖prepare、restore以及保存后“状态→设置”重开。源码`android/.../ui/ConsoleApp.kt:94-119`将导航实现为`FilterChip(selected=current==route, testTag=nav-<route>)`；设置正文另有同名`Page("设置")`。新代码优先核对精确`nav-settings`/`nav-status`与已知标签的唯一关联，检查App package、enabled、完整可见bounds、祖先视口和最多四层clickable祖先。新tap只位于原`bounds.bottom<340`导航区；超屏或需要未授权横向滚动则停止。当前源码未设置`testTagsAsResourceId`，实际tag可能不存在。新tap可由固定App前台/新鲜header、唯一已知nav标签、完整可见bounds、enabled及最多四层且仅含该标签的clickable祖先直接绑定，不依赖当前正文分类；因此DEBUG导出向下滚动、顶部notice/title离开视口后仍可返回设置。未知目标、不可点击或冲突标签仍停止。Root早期“无tag需已知正文”的本地草案在任何005实际执行前已被此最终源码绑定规则替代。

若严格Settings正文或Status正文已证明当前页就是目标，记录`verified-current-route-no-action`，不消费nav tap预算；不要求不可用的clickable祖先或可见nav标签。Settings证明使用原唯一ScrollView、原四层字段关联和公开值校验，或源码固定的身份/页脚组合；保存视口允许同一唯一Settings正文中≥1个完整已知字段加唯一完整可见enabled Save按钮共同证明，不能依赖全局“设置”或Save文字。未知、重复、选中冲突、tag/label冲突、重复Settings视口/字段均停止；present tag明确unselected而正文为该页也停止。Settings候选缺失与重复没有被同一异常吞掉。正文标题永不作为nav点击目标。

每次导航决策前记录`known-public-navigation-diagnostic`：只含两个固定route/label/tag、bounds、selected/enabled/clickable/visible已知布尔、App package匹配布尔和最多四层self/ancestor；候选上限16。未知文字、描述、资源ID、字段值及原XML不输出。无action情况下无需依赖不可见chip的点击geometry；一切新tap仍须完整可见。

原Settings `settings_viewport/fields/timeout_target/scan`算法、越界匿名框INCOMPLETE规则和首次编辑前八项持久保存不变。共享replace、正式签名、5秒capture/export、严格signed-Z解析、bridge/watchdog、密码/隐私/新鲜度、全部TTL/滚动/nav/About预算未改。0..6位且带时区的PostgreSQL元数据parser逐字节不变。005默认RT仍为`cd8d63581e65a4f5f2c30ea4e050b75d81b76ec3b86837387e95311d46edaf32`。

本地验证的16条原始命令、stdout/stderr/rc见`validation-local.json`：继承24+8+20+14+11+11=88项测试全部保留；新增30项nav测试，共118项。fixture只补源码ScrollView/Status正文/Settings页脚形状，继承断言未删改。新增测试使用真实navigate/scan/find/click贯通tagless FilterChip与动态部分Save视口的prepare+restore，仅fake数值替换和重连等待；另覆盖导出滚动后正文未知但nav目标完整有效的一次tap，以及未知正文+不可点击/歧义目标零tap。测试还复现旧004错误，覆盖选中/未选中、无clickable、无nav标签、正文同名标题、duplicate/conflict、其他页、未知页、clipped nav、四层上限、零预算、身份/页脚和diagnostic隐私。开发阶段旧预期与新noaction规则不一致的三项失败、随后一项错误文本预期失败记录在`navigation-draft-validation-history.json`；最终全部通过。所有动作均为本地fake，绝非现场验收。

`original-integrity.json`冻结191份既有证据的字节/大小，包括004/006失败和消费标记。007的`correction_lineage.py`证明004→005、006→007逐字节和AST白名单；`lineage.py`保留原server003→005→006→007算法证明。运行绑定八项见`source-freeze.json`。007只消费005独立准备的八项receipt/geometry，另行受审与执行。

```sh
python3.10 -B docs/协作开发/主框架/证据/M6/B4-live-prep-005/validate_local.py
python3.10 -B docs/协作开发/主框架/证据/M6/B4-server-rewrite-007/correction_lineage.py
python3.10 -B docs/协作开发/主框架/证据/M6/B4-server-rewrite-007/lineage.py
```

本交付默认CLOSED，没有实际授权gate、known_hosts、provenance、消费标记、ADB/SSH/网络/SQL/签名/服务动作。Root独立审阅后另制可信输入与授权；本文和本地plan不是授权。App f305、test844、PID22806、source77、policy、core5803/RTcd8/video2221、配置054、trustc04、two mocks及现场计数均未由本工作改动。未运行B5，也未应用隔离App修复。现场导航和后续B4/B4-VPS验收仍待执行，不把源代码修复称为现场成功。
