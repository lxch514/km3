# B4 015 局部证据复核

结论：仅接受已完成的 3/5 项本地设备 TCP 证据；不是完整 B4、真实服务器改写证明或新的 native 验收。原执行退出码 1、停止且未重试，原始证据未改写。最终 CAN 和 unit 状态未测量，不能推断。

`verify.py` 仅读取已有文件，调用原 `public_protocol.py` 的公钥数学验签、帧和响应解析以及桥接模板的纯校验函数；不会调用桥接 `run`。另用 `cryptography` 验原始签名；比较原始信封、公钥、规范化字节、源冻结哈希以及五个逐字节派生数据包。它以原 `runner.py` 验证逻辑为基础，限定三个完整 case 并额外校验第七个观察窗口。响应长度、CRC、序号和命令 ID、ACK 错误、正例 ACK→RESULT、连接关闭及 authority online→offline 均依原守卫检查。

7 次观察共 21 行：每次原进程记录 rc=0、3 行，IPC epoch 和设备匹配，序列严格递增、单调时钟和新鲜度、计数连续；末尾三行对应第四项连接前的观察。正例 submit/dispatch/stop 差值 1/1/2，两负例均 0/0/0。正例按原守卫等候 1,500,000 μs，首个后样本相对 RESULT 为 1,954,031 μs；三个后样本计数已稳定。

SSH 前记录剩余 24.491841 秒；每项前后各收集三个新样本，第七窗口也耗时。首尾样本单调时间相差 21.014 秒。原桥接代码在第四次连接前检查至少 3.5 秒剩余 TTL，原始 stdout/stderr 记录该检查失败；按代码路径和三条 case 记录，第四、第五次未发送。证据不包含该检查瞬间的精确剩余时间，不将其说成签名已经过期。

复现（只做本机离线计算）：

```sh
python3 -B docs/协作开发/主框架/证据/M6/independent/B4-partial015-review001/verify.py > /tmp/b4-partial015-report.json
python3 -B docs/协作开发/主框架/证据/M6/independent/B4-partial015-review001/test_review.py
```

两条命令本次均退出 0，结果见 `report.json`、`test-output.txt`。五项局部变异分别验证 CRC、末尾观察序列、看门狗等候、负例计数和末尾观察缺失会被拒绝。`report.json` 保存输入和冻结源文件的 SHA-256；预检原始 stdout/stderr 在此仅绑定哈希，未将其当成最终状态验证。没有复制 XML、密码字段或策略原始字节。
