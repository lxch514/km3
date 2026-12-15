# 本地检查历史

以下为本轮工具回执的摘要，失败片段按原样保留；不是实机结果。

1. 初始 23 unittest：rc0，`Ran 23 tests ... OK`。
2. 加强超时/证明与watchdog处理后 25 unittest：rc0，`Ran 25 tests ... OK`。
3. README 相对路径本地 plan 首跑 rc2：

```text
{"status": "CLOSED", "error": "ValueError: 须规范绝对路径"}
```

主工具将本地 CLI 路径先 `abspath` 再执行原有拒绝软链检查；同一 README 命令复跑 rc0，增加相对 spec 单测。

4. 增加恢复与 observer 测试后首次 31-test 回执 rc1，30项通过、1项错误；隔离 fixture 使用宿主普通 uid，未模拟板端 root 所有的 lock inode，生产检查正确拒绝。原始失败片段：

```text
ERROR: test_explicit_restore_once_and_no_reapplication_of_new_configuration (test_fiber_static.RecoveryTests)
Traceback (most recent call last):
  File "/home/zakiu/km3/tools/testing/fiber-static029/test_fiber_static.py", line 505, in test_explicit_restore_once_and_no_reapplication_of_new_configuration
    result = f.recovery_remote(board, envelope, s, 'd' * 64)
  File "/home/zakiu/km3/tools/testing/fiber-static029/fiber_static.py", line 737, in recovery_remote
    need(stat.S_ISREG(info.st_mode) and info.st_uid == 0 and info.st_nlink == 1, '恢复 lock 不安全')
  File "/home/zakiu/km3/tools/testing/fiber-static029/fiber_static.py", line 44, in need
    raise ValueError(message)
ValueError: 恢复 lock 不安全

Ran 31 tests in 0.055s
FAILED (errors=1)
```

仅修正单测中 root-owned inode 的元数据模型，未放宽生产检查；复跑 rc0，`Ran 31 tests ... OK`，完整成功输出另保留 `local-tests-31.log`。

5. 增加 hardware FD 正/负夹具后最终 33-test：rc0；完整输出 `local-tests-final.log`。
