# 062 一次被动采集结果

按 root 有条件 GO，仅将 `capture.py` 的 `'-i', 'any'` 改成 `'-i', 'eth1'`，同步两份 manifest 的 capture SHA；其他解析器、身份校验、边界、driver、tests 未改。旧文件保存在 `prechange-*`；逐字节逆替换证明与授权哈希见 `interface-fix-proof.json`。

修改后 `python3 -B tools/testing/fiber-heartbeat062/test_capture.py -v` exit 0、14 tests / OK；默认 driver exit 0、LOCAL_CHECK_PASS、network_calls 0。证据为 `eth1-tests.txt`、`eth1-default-check.json`。source78 对应 Android 三文件与 proto 哈希仍匹配原 manifest。

执行 `python3 -B tools/testing/fiber-heartbeat062/driver.py --execute` **一次**，exit 0，没有重试或额外 SSH。

- SSH UTC：2026-11-09 05:08:56.761062 → 05:08:58.284848。
- 远端 UTC：2026-11-09 05:08:57.130769 → 05:08:58.247497。
- 方向：192.168.144.11 → 192.168.144.10 TCP/8888。
- pre_identity = true；post_identity = true；status = TWO_VALID_HEARTBEATS。

| 流出现序号 | 流内帧次序 | frame_header_seq | outer_seq_num | crc_valid | seq_equal |
| --- | --- | --- | --- | --- | --- |
| 1 | 1 | 2411 | 0 | true | false |
| 2 | 1 | 2412 | 0 | true | false |

所选包数 8；bad_crc、discarded、flow_limit、malformed、unanchored、unsupported 均为 0；incomplete 为 1。`incomplete` 的实现包括未消耗的 PCAP 残余或不完整流；达到两条上限即停止，不能据该计数推断额外帧值。两条导出行各自都经过完整帧长度、CRC 与严格 protobuf 验证。

这证明本次固定方向的两个 TCP 流中出现了帧头序号与 outer Message.seq_num 不一致。没有独立识别发送进程、App 安装身份，也未捕获反向关闭事件，不能单凭本次结果归因服务器断连。core 源/构建溯源的其他证据由主会话单独评估。

capture.py SHA256：`e5bf13e6de52745d0c5821ea48f74b7eaf3fd2ba4c3cb721f136ef3cc9a6b97d`。
实际发送脚本 SHA256（含末尾 remote_main 调用）：`6e49045e1defa365456533d1508d0cf491fa0a5fef9756f351292a2b84aea73e`。

原始结果与运输回执：`actual001/sanitized.json`、`actual001/receipt.json`。stdout 773 字节、stderr 0 字节，未保存或哈希原始 PCAP/payload/stdout/stderr；仅固定白名单 JSON 与回执落盘。脚本已终止并 wait 自己的 tcpdump 子进程后完成 post_identity，没有改动服务或其他进程；没有远端写文件、本地临时产物或待清理后台任务。
