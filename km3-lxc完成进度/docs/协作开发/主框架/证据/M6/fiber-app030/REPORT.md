# 030 本地审查交付

只写新 `tools/testing/fiber-app030/` 与本证据目录。未执行 ADB、SSH、网络或任何设备命令；未发布实际 gate；未修改旧工具/证据、业务源码、harness；未 commit/push、sudo、打包、B5 retry。所有设备交互测试使用进程内 synthetic XML/metadata 与 fake process。

`actual.py` 已接闭集 transport 与新 root gate，而默认入口只读本地冻结材料。`fiber_app.py` 复用独立加载的冻结005纯 parser/几何函数，从不实例化旧 Runner 或调用旧 entry；新 path A/B header 与目标设置只存在新模块实例，不改旧文件。005 plan 的 policy SHA 确认为 `3e4b699e50b4feb9bab72aebdc9119340d131d8756f2efa8dc222c8725af26a6`，长度64。005 receipt after pair/path/PID仅列为历史事实，actual会重新逐项核对。

初版 37 项 unittest rc0；root review 指出字段查找方向与 Save 后过早要求 A 两个问题，本次修复后 48 项 unittest（包括整段 fake transport 回放）rc0。默认 actual.py rc0；不存在 gate 时 rc2且无设备操作。原始命令、退出码在 checks.json，完整 unittest 输出在 tests.stderr。封版 hash 在 freeze.json。

初版37项覆盖：全8字段/完整公开key、只改hostport/六项不变、字段tag与祖先标签冲突、空密码/foreign/未知XML latch及后续全部操作禁止、已知pinyin metadata唯一性、同focused字段source关系与容器包含、IME password/foreign/unknown focus拒绝、BACK≤2、重复edit/save与预算、Launcher唯一component/task72 pre-UI reorder、其他component/task停止、任何UI观察或latch后禁止entry、路径A三次新鲜sequence递增及停滞/陈旧/路径B拒绝、不可观察sequence保留UNKNOWN、不推断1Hz。完整回放核对两次固定text、两次BACK、一次Save、四次nav、重开全8核对与最终状态页。

root最新明确的 PRE_UI entry只允许 normalized `com.android.launcher3/com.android.launcher3.uioverrides.QuickstepLauncher` 和 existing MainActivity恰好一个/task72。历史metadata取自028 root-metadata003（024报告，root记录，并非root独立replay），actual当下须重新测量，不依赖历史当前性。

当前缺项：root独立源码审查；board029实际成功receipt与新profile/config/corePID/epoch；source78当前一致；新鲜mock/CAN/no-hardware-fd/VPS pending0 proof经root原validator接受；root一次新scope gate。actual UI host/port accessibility、A成功连接与1Hz均未测。源码 status 页只暴露boot/sequence，1Hz没有ts证据，固定 one_hz_verified=false；selfVerified保留UNKNOWN。若源关联真实不可见、任一未知/foreign/password出现或A不通，立即停止，保留已安全保存设置，无自动rollback或device cleanup。

本轮没有产生临时设备文件、锁或used marker，也没有其他需设备清理的状态；保留的本地文件全部为交付源码、fixture测试、审查说明与日志。

## root review 修正复验

seek不再固定向下滑动。冻结八项source顺序与当前已关联且完全可见字段确定方向，目标在索引范围后→up、前→down；没有字段但完整公开key证明处于identity底部→down；缺失中间字段、未知位置、可见字段顺序不符或重复同一可观察位置→停止。新增 portbelowviewport 正例证实只发一个 up 后可见 port；负例把port夹在可见host/timeout中间，立即停止且没有滑动。

单Save后改为只读wait_path_a，最多10秒/10轮，轮次启动间隔至少1秒。容许同设备完整normalframe+新鲜B过渡，首次测得A才采集后续三次fresh状态。每个等待中的transport timeout被剩余10秒窗口限制。新鲜B直到超时会保存固定failure_code=PATH_A_WAIT_TIMEOUT，并锁住后续操作；不重复Save/requestNetwork/配置/rollback。password/foreign/未知UI仍立即停止，不等到超时。新增fake clock/transport用例证实B持续4秒后A、10轮B超时、途中空密码在第二份XML立刻停且没有下一次foreground读、未知通道立即停、单次transport被10秒余量截断。所有raw仍只在内存。

本轮新的11项用例加原37项，总48项，完整原始日志与命令退出码位于review-fix-tests.stderr及review-fix-checks.json。用户已报告光纤和收发器连接，本工具未新增硬件探测，也不把该报告当成A连通测量。
