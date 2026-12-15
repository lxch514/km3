# 027 本机签名自检公开观察：仅本地包

当前状态为 `CLOSED_SUPERSEDED_STATIC_CONFIG_LOCAL_FIXTURES_ONLY`。没有实际执行入口，没有批准 gate、once marker、实际输出目录；不调用 ADB、SSH、网络、签名或 App 生命周期。`--execute` 是非法参数。

用户新批准的静态网段变更已使旧空 host/port、路径 B 的 final004 期待失效。final004 保持 CLOSED。本包不为它构造 post-upgrade root proof，不修改005、004或任何业务源码。

## 可复用部分

`observer.self_check(root, nodes)` 直接观察设置页的 `本机签名自检` / `已通过`。`未通过` 抛出保留 false 状态的明确错误，`未知` 保留 null；不从 full key 存在、源码、旧005回执推导 true。只允许同一设置正文中依次完整可见的六个 Text：

`硬件保护级别` → `TRUSTED_ENVIRONMENT` → `本机签名自检` → 自检值 → `签名策略` → `已授权本机无证明链例外`。

三个 label 唯一、几何顺序不重叠，六个节点均在 viewport 内且不接触裁剪边界。无关位置的“已通过”不能满足。所有包的密码语义首先检查，然后拒绝 foreign 包，再解析字段。事实缺失且区域尚未滚到可见时返回 None；完整边界已出现但缺 label，或已出现 label 却缺边界/值，立即失败。

模块仅从固定SHA的冻结005加载 parser/字段/key/导航/正文边界代码。源码映射来自当前 eligible78，`local_check` 只验证明确绑定文件与78输入，不遍历 harness。它不调用005旧 local_guard/apksigner/consumed operator。

## 离线适配器边界

`Observer` 必须显式注入 fake transport 和 source checker；没有默认 subprocess transport。它用于验证 UI-first、元数据读操作闭集、一次性导航/滚动许可、密码/foreign/unknown/metadata/source/hold/expiry fail-close、100ADB/4nav/12scroll预算、前后PID/安装对/UID/policy一致性。无 install/start/back/edit/save/export/selftest/sign/control/rollback/SSH分支。原始 XML、dumpsys 和命令输出只存在于内存，固定公开事实与命令阶段/argv/rc/时间可写入注入的本地 receipt sink。

这个适配器明确保持旧状态 fixture：PID22709、main2d356、test844、UID10140、固定安装路径、原policy、完整key、八项旧设置、路径B/fresh0–2。它**不适用于后续静态网段实际验收**。`plan.json` 的 `future_static_scope` 记录预计新 host `192.168.144.10`、port `8888`，所选通道为 null，不接受任意A/B。该节只是待根会话明确通道并冻结的新任务输入，不是读取通过条件。

以下旧绑定将失效或须重新测量：

- 冻结005 `SETTINGS`：`settings-host=''`、`settings-port=''`。
- 冻结005 `header`：只接受 `路径 B · 中转`；若新范围改为A，必须新精确source-bound reader。
- final004 `upgraded_public`：direct_host/direct_port空值和pathB的精确schema。
- 026板端 probe 的原config SHA，以及任何因core listener配置生效而变化的进程代际或ELF绑定。
- App PID/安装对/8settings、板端OS/RT epoch、VPS pending/freshness均必须按新scope新测，不能重盖旧回执时间。

未来实际观察需要根会话单独确定新exact settings/channel与运行代际，重新审查新入口、fresh≤360s gate、hold/shared-lock/O_EXCL单次消费与原始公开证据策略。该实际入口、gate和SSH未在本包实现。不得自行用旧B条件运行，也不得把厂商DeviceAssistant拉回KM3。

## 本地验证

```sh
python3 -B -m unittest discover -s docs/协作开发/主框架/证据/M6/independent/G30-postupgrade-public-027 -p test_observer.py -v
python3 -B docs/协作开发/主框架/证据/M6/independent/G30-postupgrade-public-027/observer.py
```

测试使用合成XML和fake transport；不能证明真实G30 accessibility导出形状。六节点完整可见条件可能在真实滚动裁剪时保守拒绝；不得为通过而猜字段。当前仅交付本地审查包。
