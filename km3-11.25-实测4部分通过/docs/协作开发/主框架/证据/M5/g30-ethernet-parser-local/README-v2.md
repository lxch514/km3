# 本地以太网文本解析验证 v2

本轮仅主机操作，未执行远程计划、adb 或网络操作。采集的实际无 IPv4 样本仍停止 #7；这不是 DHCP 实机验收。驱动要求所有目标 IPv4 的地址和前缀在 ip 与目标 LinkAddresses 两份快照中完全一致，每个 IPv4 必须属于指定池且前缀网络等于指定池，排除板地址和链路本地地址；无效 token 拒绝。目标接口的 `0.0.0.0/0`、`::/0` 同样判为默认路由。IPv6 LinkAddresses 必须可解析，但不参与 IPv4 比较。

v1 驱动 SHA-256 `908e5db749d3e5c30c4915504f3cf5e043fd09011c88ef95e7f65954d0d9b830`；v2 `b34cc9eb0df47adf238ba8e72b28bae37a95e4540139f8e8b7d9e1c25f229d28`；v2 测试 `b70b18cc40a84e220b0c6ac4a80f0bb02fdad9d61fd5db5cd934cc2e589bdde5`。

- `python3 tools/tests/test_g30_ethernet_text.py`：rc 0，4 项通过，含部分重叠、池外地址、垃圾 token、IPv4/IPv6 零前缀、前缀不符等拒绝子案例；输出 new-tests-v2.log。
- `python3 docs/协作开发/主框架/证据/M5/g30-ethernet-parser-local/run-existing-guards.py`：rc 0，63 项通过；输出 existing-tests-adapted-v2.log。
- `git diff --check -- tools/testing/g30_acceptance.py tools/tests/test_g30_ethernet_text.py`：rc 0。新文件未被 git diff 检查，其语法由测试执行验证。

原始旧测试桩只为 `ip -j` 返回 `[]`，故新命令触发该桩的 Unexpected mock command 断言；v1 的原样失败日志原封保留。适配器只覆盖旧 Guards.command：将两个新的 `ip` 请求分别返回无 IPv4 的接口文本和有效路由文本，其他请求交给原方法；不捕获异常、不替换测试断言或测试方法。其 SHA-256 为 `9921d376512e22d941d3bac210e2c84b0166687656f2b401f2f3527fae12925a`。该适配仅用于本地兼容输入，不能代表设备证据。
