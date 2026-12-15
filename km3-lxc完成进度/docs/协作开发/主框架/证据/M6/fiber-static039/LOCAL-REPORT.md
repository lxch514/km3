# fiber-static039 本地复制准备

主工具从冻结 033 逐字节复制，复制前核验 SHA256：`5436876a7a9a2dab128d6b4ffbba55f2a805664959c48797f5f4b46e4bd75d8e`；复制后字节相等断言通过，SHA 不变，未改逻辑。测试文件也逐字节相同，SHA256：`ca10beac31c1de40c6939a3b6b7f5c5c53cfda9dfea15866511f9cf1d3444359`。

spec 仅一处 scope 从 `fiber-static033-main` 改为 `fiber-static039-main`，其余字段不变；新 SHA256：`01d2ee33cc3966d919a19dc15f08db7bf86773d3317becdc826aa8946760036a`。`clone-source.diff` 与 `clone-tests.diff` 为空，`clone-spec.diff` 保留该唯一变化。

按主会话要求只运行一次本地默认 plan 核对与一次原 39 项测试：

```text
python3 -B tools/testing/fiber-static039/fiber_static.py plan --spec tools/testing/fiber-static039/board-spec.snapshot.json
EXIT_CODE: 0
status: LOCAL_PLAN_ONLY
network_calls: 0

python3 -B -m unittest discover -s tools/testing/fiber-static039 -p test_*.py -v
EXIT_CODE: 0
Ran 39 tests in 0.101s
OK
```

原始输出为 `local-plan.json`、`local-plan-command.log`、`local-tests-once.log`。不增加逻辑或新 guards，不重跑旧失败 scope。029/033/036 全部原始内容保留。036 是停止的未完成草稿，绝不能执行。

本阶段无 SSH、ADB、网络访问、部署、CAN up/down、真实帧、apply 或业务改动；没有新的设备状态事实。用户授权的 CAN DOWN 操作由独立 038 执行，尚需其 PUBLIC 当前回执；039 后续需要主会话审核和全新 VPS proof，不复用过期 034/031 证据。

清理状态：本地 sleep 测试子进程与临时目录已回收，pycache 不存在，无编译产物；新源码/spec/README及证据有意保留。无需远端清理。
