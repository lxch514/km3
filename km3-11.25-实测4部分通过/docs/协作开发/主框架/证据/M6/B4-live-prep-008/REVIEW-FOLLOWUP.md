> 当前005：默认CLOSED；继承以下固定接口和安全/预算合同，唯一新行为是共享导航的源码绑定与已验证当前页noaction。旧阶段号及历史测试数只作历史说明。当前118项本地fake和8项运行冻结见README.md、validation-local.json、source-freeze.json；无005实际授权或现场执行。


# Root review follow-up：below-fold capture 与独立第二份公开导出

当前所有实际调用仍 **CLOSED**，没有连接正在由 C6 使用的 ADB，也没有签名/SSH。此次只改本目录 `public_ui.py`、`orchestrator.py`、fixture/说明/证据索引；原 protocol/bridge/runner/plan 没有改动。

Root 找到的真实源码风险成立：`ConsoleApp.kt:468–486` 先渲染 thruster 和 climb 的 DynamicCommand，再渲染 PublicExport。原两个无滚动 XML 捕获不能证明能见到下面的 JSON。没有既有实机只读证据证明 accessibility 会输出完整离屏 Text，因此没有采用这种假设。

最小修正是给 `sign-geometry.json` 增加 `export_scroll_bounds`。prepare 阶段和签名前都必须找到唯一含 DEBUG 原描述、唯一 thruster 命令和签名按钮的 scrollable **内容体**，且固定点 `(600,820)` 与 `(600,430)` 均处于其矩形内，不能把水平导航作为内容体。签后第一份 XML 若已经包含新完整包则不滚动；否则只允许一次固定 `shell input swipe 600 820 600 430 200`，再捕获最后一份 XML。滚动前还检查同一个 DEBUG 内容体、严格fresh路径B、无password/系统键盘；签名notice允许内容体从上方收窄，但当前体必须完全处于已审矩形内，两个固定点仍在体内。没有任意坐标、额外tap、share、剪贴板、额外签名或第三次捕获。

从签名tap返回开始的**总5秒**预算不变，最多2份 XML / 1次内容swipe；真实 PublicUI.tree 现在把 foreground 与 XML 两个 ADB 调用也放在同一个剩余预算内。捕获或swipe耗尽预算立即停，零SSH。严格双验签及主机/板端≥24秒、每连接3.5秒/每send3秒、30行和拒绝码都没有变化。公开验签 receipt 新记录批准/实际scroll bounds、固定swipe argv、次数与5秒上限；不保存XML。

新增内存 fixture 通过**实际 PublicUI.tree/parse/tap 和 export_swipe**，仅替换其 ADB边界call：模拟 DEBUG 含两个命令，sign后JSON完全不在XML中，唯一固定swipe之后才出现完整JSON。检查 one sign / one swipe / two post-sign XML / one SSH；另一fixture把swipe时间推过5秒，确认 one sign / one swipe / 零SSH且不再捕获。它们证明代码分支与预算，不能证明真实机型上一次390像素滚动就能露出完整Text。

真实未确认项仍包括：当前DEBUG body精确bounds、签名notice后的body变化、一次固定swipe是否足够、完整JSON是否能作为单Text节点返回、两次XML+swipe能否在5秒内完成并留≥24秒。必须在签名前的公开geometry审核中确认可支持的布局；拿不到这些条件就报告不可执行，不改TTL、加滚动、加捕获或再签一次。本补丁解决已知“完全不滚动”代码缺口，未宣称现场导出已成功。

旧导出处理的源码事实：ConsoleViewModel 没有 clearExport；`exportText` 只在初始化为null，在 signOnly 和 exportIdentity 中被覆盖，普通导航/save/refresh 不清除它。现有“导出公开身份与证明状态”按钮调用 exportIdentity，只把 state.publicIdentity 编码成公开JSON，不签名、不发命令、不登出；它可以覆盖旧command，但额外导航/公开identity完整验证尚未审，本补丁不自动执行这个路径。

独立003采用 Root 建议的更小可选接口：`capture_public_once(..., prior_envelope_raw=None)`。003的**另审gate必须精确绑定这个旧公开文件SHA**，authorize回调负责验证；工具先校验其formal公开签名/零值目标，再允许ready看到无command，或仅看到该已知旧command的精确字节SHA。签名后若首份XML仍是旧SHA，不把它当成新包；可用同一个唯一内容swipe后再读最后一次。新包必须 ts≥tap前host时刻、不同 command_id、command_seq严格更大，并通过原两种验签。旧包不用于发送，新包才交003 consumer。B4 CLI不接受这个可选参数，自己的第一次仍拒绝可见旧command。未知旧包、重复UUID或未递增seq全部停止。没有生产代码修改或虚构clear操作。

最终 `local-tests-011.stderr.txt`：15 tests，rc=0；既有失败005保留。源码SHA、旧工具未改检查和本地零真实调用说明更新到 local-plan / validation / SHA256SUMS。
