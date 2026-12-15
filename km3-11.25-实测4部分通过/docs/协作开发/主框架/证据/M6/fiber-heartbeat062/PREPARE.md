# 062 本地待审准备

远端执行次数为 0；尚未采集，没有线上心跳结论。所有写入仅在本任务两个新目录。未读取/遍历 harness，未使用 sudo，未提交或推送。

## 固定动作

审核后入口：`python3 -B tools/testing/fiber-heartbeat062/driver.py --execute`。
默认不带参数只校验工具、已固定源文件和 known_hosts 哈希，输出 `network_calls: 0`。执行入口只进行一次 SSH，目标和隔离选项完全复用 048 的板端运输配置，不能接受自由参数。SSH 本地总预算 15 秒，stdout 上限 128 KiB，stderr 上限 8 KiB，不重试。当前准备阶段没有执行此入口。

远端在既定 serial / OS boot / core PID / starttime ticks / unit monotonic / core ELF / config SHA 完整匹配后，启动 `tcpdump -i any -p -n -U -s 65535 -c 64 -w - 'ip and src host 192.168.144.11 and dst host 192.168.144.10 and tcp dst port 8888'`。没有主动 TCP、ping、请求网络、配置/服务改动或控制发送。只在内存解析，最多 8 秒、64 个所选包、8 个源端口流；发现两个完整合法心跳即终止。远端整体闹钟 12 秒，正常及异常路径均清理 tcpdump 子进程。采集后重复完整身份校验，失败时抑制全部心跳摘要。

F1 按已验证源文件的大端 10 字节头和 CRC16-CCITT-FALSE 解析；只导出 header/type=HEARTBEAT 且 Message.type=HEARTBEAT、heartbeat oneof 存在的固定字段。proto3 `Message.seq_num` 未出现时为 0。非心跳、不认识的字段/oneof、CRC 错误、重复已知字段、非法字段线型/长度/UTF-8 仅计固定数目；不输出字段值。捕获 UTC 是整体起止时间，不导出逐包时间、源端口、IP ID、TCP 序号或签名/命令数据。

仅从捕获到的 SYN 锚点解释 TCP 字节流。支持有序分段、粘包、整段重传与 32-bit 序号回绕；缺 SYN、中途捕获、缺包、乱序、部分重叠、IP 分片、截断或超过 32 KiB 单帧/64 KiB 流缓冲，不猜测缺失序号。未取得两个完整合法心跳时为 `INSUFFICIENT_NO_CONCLUSION`。没有 SYN 的单包即使看似完整也不解码，避免误判边界。

PCAP/原始 payload 不写文件、不哈希；tcpdump stderr 直接丢弃。SSH stdout/stderr 只存在受限内存，不保存、不哈希。仅通过本地精确字段白名单后的 JSON、固定 argv、起止/返回码、脚本与源文件 SHA 可落盘。实际证据只允许新建 `actual001/`，已有该目录时拒绝重试。

## 本地证据与边界

- `python3 -B tools/testing/fiber-heartbeat062/test_capture.py -v`：exit 0，14 tests / OK；原始测试输出见 `local-tests.txt`。PCAP fixtures 在内存生成，不留原始 PCAP。
- `python3 -B tools/testing/fiber-heartbeat062/driver.py`：exit 0，LOCAL_CHECK_PASS / network_calls 0，见 `local-default-check.json`。
- 测试包括不同头序号/缺省 outer 0、显式 0、相等序号、CRC 标准向量/坏 CRC、命令及未知字段不输出、畸形 protobuf/UTF-8/长度、3 种 PCAP 链路、字节级 PCAP 分片、TCP 分段/粘包、重传/新流、截断/缺 SYN/缺包/重叠、最多两条、身份不符时禁止 Popen、输出白名单、默认完整性校验禁止 Popen。
- Android 三文件及 proto 哈希与 source78 manifest 相等。该 manifest SHA 为 `270f4f8eedb33fe6f0867f356866fc9670cd4b9556b0820216fc1e97d4ab7320`。
- 实际源路径是 `android/.../link/FrameCodec.kt`、`device/src/middleware/frame.cpp`、`device/proto/km3.proto`；请求中 protocol/common 的备选路径不存在。确切哈希见两份 manifest。
- 即使取得两个序号不相等的线包，也只证明该方向该流发生了帧头与 outer seq 不一致；不能单凭此证明板端关闭原因。当前 live ELF 与源构建溯源未完整绑定，仍独立待查。
- 没有新增构建、远端文件或后台任务；无待清理临时产物。
