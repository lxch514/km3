# G30 Status 只读诊断准备

默认执行 `python3 diagnose.py` 仅打印 `CLOSED_LOCAL_ONLY`，不调用 ADB。此目录仅为本地准备，实际执行需要主会话另行审查、签发全新 gate 并授权；本次没有执行实际诊断。

期待行为：最多依次执行 XML、PID、前台三个固定只读 ADB 调用，每条超时 10 秒；输入动作 0。先解析 XML 并检查任意包的密码节点、严格 header 和来源框架，失败立即终止，不执行 PID 或前台查询。Status 谓词仅作为输出观察，不是前置条件。之后 PID 必须为 22806，前台必须为指定 MainActivity。输出仅为固定结构、已知枚举、几何、标志和固定文字的匹配结果；原始数据、未知文本和值不写盘、不计算摘要。错误只输出固定枚举。正文坐标的 `contained` 和 `offscreen` 分别表示完全包含和完全不相交；部分相交二者均为 false。

实际运行入口（仅在另行授权后，由主会话提供 gate 文件和其精确 SHA-256）：

```
python3 diagnose.py --execute --gate /absolute/path/to/root-gate.json --gate-sha256 <64-lowercase-hex>
```

Gate 是 UTF-8 JSON，字段必须恰好为下列集合，时间是 Unix 整数秒，生存期不超过 180 秒；`helper_sha256` 使用审查后冻结的本文件 SHA-256：

```json
{
  "schema": "g30-status-diagnostic-gate-v1",
  "issued_unix": 0,
  "expires_unix": 0,
  "helper_sha256": "<reviewed-diagnose-py-sha256>",
  "public_ui_sha256": "74461153c5e1867eb2f2c3b157addcc5f17d956d5e30c4281ec91fbf559dcff4",
  "plan_sha256": "6762f28d2a385d166be539c3363c5a393e35b2224d78ad0fae608bfa76f9dd33",
  "source_sha256": "9723869f5279c2c86ee017af38c6d39eee547eaf3dd17431d23f0ce4bbb5d5e2",
  "expected_pid": "22806",
  "max_adb": 3,
  "max_xml": 1,
  "no_inputs": true,
  "output_child": "actual-<unique-lowercase-name>"
}
```

工具不会生成 gate。每次调用前重复检查 gate 内容与摘要、helper/UI/plan/ConsoleApp 摘要及 hold；独占已有 phase.lock。通过后独占创建 gate 指定的新输出目录及 `once` 标记，已存在目录不可复用，即使运行中途失败也不可重试同一 gate。`result.json` 只在成功创建输出目录后写入。排他锁不证明没有不遵守锁约定的外部行为。密码或框架拒绝的原始原因不落盘，统一固定枚举。

本地模拟：`python3 test_diagnose.py`。模拟替换 subprocess，绝不连接设备；覆盖默认关闭、失效/哈希/hold、单次、密码、框架、PID、部分可见的长状态列表、输出隐私和三次调用上限。
