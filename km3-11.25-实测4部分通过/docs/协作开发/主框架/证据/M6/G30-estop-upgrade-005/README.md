# G30 急停显示修正：主 APK 升级本地候选 005

状态：**CLOSED_LOCAL_ONLY**（仅本地、待 root 独立复核）。本轮只修本地工具及离线测试；没有实际 ADB、SSH、网络、安装、App 启动、硬件操作或私钥/凭据读取。005 尚未获得 root 独立验收或 fresh gate，不能据此执行升级。004 明确存在停止条件缺口，继续保持 `LOCAL_CANDIDATE_NOT_EXECUTION_ELIGIBLE`。

005 从已冻结 004 克隆，保留 004 全部布局、字段可见范围、四层关联、匿名边缘片段、双提示/进度条、共同祖先与正文内滑动规则。`plan.json` 追加绑定 004 的 runner/plan/tests/README/closed-gate/freeze；004 对 003、独立评审和 010 最终 UI 源码的绑定原样保留。`source-freeze.json` 记录旧 001–004 全部文件字节数、SHA256 和符号链接；`validation.json` 记录结束时逐项比较结果。旧目录和 Android 业务源码全程只读。

## 锁存边界与顺序

`PasswordStop` 明确表示任意包的密码语义；纯 UI 校验由 `Runner.ui()` 统一包围。任何越过此边界的校验失败都会先设置 `password_stop_latched` 或 `ui_unverified_stop_latched`，调用 receipt save，然后才抛出。未知解析器/校验异常使用固定 `UI_VALIDATION_EXCEPTION`，不保存异常正文。分类依据是明确的执行边界和异常类型，不是错误消息前缀。

每次 `tree()` 的顺序是：

1. 唯一一次 UI dump；先检查全部包的密码语义，非零返回码和中断也锁存。
2. 在内存中解析 XML，确认全部 node 属于 App，验证当前允许页面的静态形状。
3. 正常页面先验证 004 页头/框架，再确认状态正文（无编辑框）或设置正文（含可见字段唯一关联、原值、指纹区关联），并静态解析两个允许的导航目标。未知导航文案也停止。
4. 设置扫描只允许设置页，状态返回只允许状态页；当前步骤页面不符也先锁存。以上全部成立后，才发 foreground dumpsys。前台内容不符、歧义、非零返回码或中断同样锁存；之后零 ADB。

`require_header=False` 保留为旧调用接口兼容参数，不能绕过静态页面检查。只有受控启动后的 `public_accept(allow_entry=True)` 可以接受额外的设备选择页：固定未选择页头、唯一共同 App 框架和正文、仅“设备/设置”导航且设备已选中、唯一指定完整设备 ID/名称/在线卡及启用进入按钮。卡片和按钮在 foreground 前先静态验证，然后保留原有至多一次“进入设备”动作。其他 unknown picker 一律锁存。正常状态/设置页和启动后满足本候选静态契约的 picker 均有离线继续成功测试。新增 picker 的 selected/checked 守卫尚无真实 picker accessibility 测量证明必然导出；真实合法 picker 若未导出选中态，此版本会保守停止。旧真实设置导航曾出现 clickable=false、selected=false 且无 tag，这不能推断 picker 的选中态可用；checked 的真实导出也未测。原 exact-onlinecard 解析主体和至多一次进入动作保留，不声称覆盖所有实际合法 picker。

导航解析与执行分开：`navigation_target()` 和 `device_entry_target()` 只返回坐标、不调用 ADB。`tap()`、`enter_exact_device()`、`scroll()` 的 UI 判定同样由锁存边界覆盖。滑动坐标和预算保持 004 不变。

## 覆盖与恢复条件

锁存覆盖 XML 体积/边界/解析/App 缺失、任意包密码、foreign node/键盘、页头设备/路径/新鲜度、共同框架/正文/提示层、未知正文、设置字段关联/重复/视口外字段/原值/指纹区、导航 frame/label/tag/祖先/selected 冲突及前台失效。所有设备调用共用 `guard()`；锁存后身份、策略、安装路径/哈希、PID、再次 dump、启动、任何安装和回滚都不能继续。测试还通过相同底层调用接口验证 force-stop 被 guard 拦截；工具本身没有 force-stop 动作入口。

以下仍是非 UI 失败，不会一概转成 unknown UI：已知页面内的扫描/动作预算耗尽、普通启动状态失败、设备属性/UID/PID/安装哈希/策略校验失败，以及非 UI 命令返回失败/中断。只有精确一次新主包安装明确返回唯一 `Success` 后才认领安装所有权；不明确安装、失败或超时不认领、不回滚。owned install 的普通故障仍可进入原有条件回滚，但须先通过 hold、gate 年龄、预算及本地源码/证据/APK 检查，随后重新证明合法 UI、设备、UID、新主包、测试包、策略与 PID，紧邻旧包安装再查本地来源，才允许一次旧主包安装、一次启动和完整公共/UID/策略/测试包验收。回滚失败不重试。

本地来源校验通过 `source_guard()` 调用。检测失败时另存 `local_inputs_unverified_stop_latched`；它不是 UI 错误，也不能触发进一步回滚读取。回滚开始前先检查来源，防止源漂移在身份读取之后才被发现。hold、过期 gate、锁竞争及单次永久标记的原有停止机制保持。

固定边界均未扩大：78 eligible 输入、历史 77 输入、APK 字节/四份公开证书、完整公开指纹、Router/参数、同 UID/策略/测试包、至多一次新主包和一次条件旧主包安装、180 条 ADB、9 次导航、40 次正文滑动、360 秒 gate、普通命令 25 秒和安装 90 秒。仅作公开证书核验；不访问 keystore 或私钥。XML/dumpsys 及未知内容仅存在进程内存，不保存原文、未知文本、截图或其摘要；receipt 只含固定错误码、命令参数/返回码/时间和通过校验的公开事实。

## 本地复核与证据

```bash
python3 docs/协作开发/主框架/证据/M6/G30-estop-upgrade-005/test_upgrade.py
python3 -m unittest discover -s docs/协作开发/主框架/证据/M6/G30-estop-upgrade-005 -p test_upgrade.py -v
python3 docs/协作开发/主框架/证据/M6/G30-estop-upgrade-005/upgrade.py
```

97 项 unittest 包含继承的 86 项与新增 11 项。`inherited-test-preservation.json` 对照全部旧测试，证明 152 个原有 assertion 调用 AST 原样保留；旧“header 错误可回滚”触发与 005 强制锁存冲突，因此两份回滚 fixture 改用非 UI 的 `START_STATUS` 失败，保留原成功/失败/次数断言。header 故障改由新增表格证明锁存。新增表格覆盖 36 类 unknown UI × 安装前后、7 类 picker 歧义、直接导航/滑动/卡片错误、正常页面继续、流程当前步骤页面不符时在 foreground 前停止、持久化锁存、未知内容/摘要不写回执、普通故障仅一次完整回滚，以及 hold/expiry/source drift 后零后续调用。

`validation.json` 给出准确命令、rc、原始日志与哈希。环境无 pytest，记录 `python3 -m pytest` 的缺模块失败，不安装依赖。完整 unittest 两种入口均运行；不把缺失 pytest 写成成功。保留两次开发期失败原始日志：首次 86 项中的两份旧回滚触发已不适用；新增 picker fixture 的首轮错误把不可点击叶标签禁用，而不是实际按钮，修正为禁用实际按钮后验证拒绝。没有删除或弱化断言。

默认 `upgrade.py` 只运行本地来源/APK公开证书检查，输出 `LOCAL_ONLY_NO_ADB`、78/77 输入、四份公开证书、remote_calls 0。没有 gate 的 `--execute` 在任何设备调用前拒绝。`--check-integrated` 另校验当前工程 78 输入，必须待 root 集成后由 root 独立复核；默认 local-only 成功不等于当前工程或硬件已验收。

## root gate 接口

沿用 `km3-g30-main-upgrade-root-gate-v1` 和 `install-main-once-and-conditional-rollback-once`。005 runner/plan 的精确 SHA256 见 `freeze.json`；旧版本 gate 不能复用。root 必须独立接受 005、安全缺口修正、B4 旧源码验收、生产最小修复集成、超时恢复 15000 与无待处理命令的 fresh prerequisite proof，以及独占 ADB 窗口，才可以另行签发 360 秒 fresh gate。proof 位于 M6/independent，精确绑定 runner、plan、78 输入、新主包和公开证书哈希。`root-gate-CLOSED.example.json` 仍是 issued_epoch 0、先决条件 false 的不可执行模板。

真实状态页/导航的后续根诊断仍未完成；005 的 status_body 谓词沿用 004，不根据未经判定的实际失败推测改动。后续若修改页面谓词，必须另版本重新冻结和验收。

不签发 gate，不执行部署。本地模型和 stub 证据不代表设备、B4、安装、恢复、业务或硬件的实际验收。
