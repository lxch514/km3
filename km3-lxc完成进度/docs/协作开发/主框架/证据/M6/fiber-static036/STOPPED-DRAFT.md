# 036 已停止的本地草稿

主会话收到用户明确授权“你可以把can口down了，没有接其他设备”后，于本轮发出停止 036 方案扩张的指令。所有已经写入的 036 草稿原样保留；未执行设备调用、dry-run、部署或 apply，不可作为可运行交付使用。

停止前首次本地测试尝试为 47 个方法，rc1，共4个 error（两个原 ELF 测试方法被新增 CAN 测试类插入位置纳入，缺少 `process` fixture；inode 方法有3个子夹具错误，starttime 方法1个错误）。未降低生产守卫；停止后没有修复或重试。本地工具回执中的关键原始错误：

```text
ERROR: test_inode_change_before_open_during_read_or_after_read_rejected (test_fiber_static.CanBaselineTests) (mode='before-open')
AttributeError: 'CanBaselineTests' object has no attribute 'process'
ERROR: test_inode_change_before_open_during_read_or_after_read_rejected (test_fiber_static.CanBaselineTests) (mode='during-read')
AttributeError: 'CanBaselineTests' object has no attribute 'process'
ERROR: test_inode_change_before_open_during_read_or_after_read_rejected (test_fiber_static.CanBaselineTests) (mode='after-read')
AttributeError: 'CanBaselineTests' object has no attribute 'process'
ERROR: test_starttime_change_during_measurement_rejected (test_fiber_static.CanBaselineTests)
AttributeError: 'CanBaselineTests' object has no attribute 'process'
Ran 47 tests in 0.127s
FAILED (errors=4)
```

后续转为独立 039：直接复制冻结 033 逻辑，保留原 all-DOWN 检查；设备 CAN 置 DOWN 由独立 038 操作，036 不参与。
