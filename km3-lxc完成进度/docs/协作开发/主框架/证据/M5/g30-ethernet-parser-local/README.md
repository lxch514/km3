# 本地以太网文本解析验证

仅主机测试；未连接设备、运行 adb、改变网络或执行远程计划。该修复不代表 DHCP 通过。设备仍需实际取得 IPv4；解析要求目标接口 UP/LOWER_UP、目标 DHCP 配置、目标链路属性 DNS 为空、无目标默认路由或网关、池内非板地址 IPv4 在 ip 与链路属性中一致；无法证明或快照不一致均停止 #7。

驱动修改前 SHA-256：`1293cdbb0ad50d543ce460d432e920a92c2d2d07ca8a876fbdbef82fb78fd52f`；修改后：`908e5db749d3e5c30c4915504f3cf5e043fd09011c88ef95e7f65954d0d9b830`。新测试 SHA-256：`4caaeefdeea682c7801d95a749b50fabadc21d8a98afb6c51aa8f88900a20616`。

- `python3 tools/tests/test_g30_ethernet_text.py`：rc 0，4 项通过（含多个拒绝子案例），见 new-tests.log。
- `python3 docs/协作开发/主框架/证据/M5/g30-formal-testfix-preparation/verify_testfix_retry_locally.py`：rc 1，63 项中 1 项失败；旧桩不识别新纯文本命令，完整输出保存在 existing-tests.log。
- `python3 docs/协作开发/主框架/证据/M5/g30-ethernet-parser-local/run-existing-guards.py`：rc 0，63 项通过；仅在运行时适配旧桩的 ip 文本输入，原断言不变，见 existing-tests-adapted.log。
- `git diff --check -- tools/testing/g30_acceptance.py tools/tests/test_g30_ethernet_text.py`：rc 0；新文件未被 git diff 检查，测试运行已解析其语法。

远程计划 **未执行**：未来仅在明确授权和前置阶段成立后，按生成的 dry-run 审核实际参数执行；本地结果不能代替设备 DHCP 验收。
