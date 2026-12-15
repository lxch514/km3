# 本地交付记录

范围：仅新 `RT-mock-estop-reset-001` 目录和临时目录写入；所有其他提供的文件只读。交付 `runner.py`、`remote_steps.py`、`test_runner.py`、README、来源冻结及本地验证原始输出。没有实际 SSH/ADB/SQL/生命周期调用，没有 root gate/known_hosts/actual proof，没有 sudo、commit 或 push。

边界事件：准备初始曾错误执行 `find .. -name AGENTS.md`，遍历了兄弟目录的文件名元数据，输出包含 `../deepseek-harness` 内两个 AGENTS.md 路径。没有打开或写入 harness 文件内容；已立即向 root 报告。之后所有读取限定到提供的精确项目路径，没有再次广泛扫描。

开发验证首轮：`python3 -B docs/协作开发/主框架/证据/M6/RT-mock-estop-reset-001/test_runner.py` rc=1，11 tests / 1 failure；失败是静态禁止子串 `adb` 误匹配到 SHA 中的字符。已将它改为命令 token 检查，未放松任何执行条件。最终原始命令、rc、stdout/stderr见 `validation-local.json` 及对应日志。

来源：原 B4 preflight 字节未改；restored008 root acceptance及原板 stdout 哈希与 parent提供值一致。原 protected9、固定 procstart、线程布局均从此原证据读取；配置额外保留同样的公共 stat metadata。mode证明仅说明相关锁存状态未置位，不测量累计 overflow。无硬件或远程验收结论。

路由：任务为 laborer，角色映射 GPT-6.1 Sol；此子线程未收到可核验的 resolved runtime model/effort 或 last_token_usage.input_tokens。parent包的最后 input usage 为 unknown，保守估计42000，来源为 parent handoff，非实际 usage。未递归委派。

清理：测试夹具仅存在 /tmp TemporaryDirectory，退出时清理；没有删除或更改其他阶段文件。正式 consumed/issued/attempt 均未创建。仅保留审阅所需新源码、说明和本地验证日志。
