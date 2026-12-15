# 统一工具单次真实只读辅助脚本（待 Root 审核）

文件：`unified_readonly_remote.py`。独立于之前的有限点动验收 helper；本次没有修改此前 helper 或产品代码，也未 SSH、执行硬件、加载 TS DSO、构建或提交。

Root 审核最终脚本 SHA 后，可将源码经 stdin 交给板上 Python，参数只接受精确绝对版本目录与完整40位来源 SHA：

```sh
python3 - /data/km3/hwtools/lift-bench-<SHA前12位> <完整已审SHA> < unified_readonly_remote.py
```

这只是板端调用形式，本地离线检查没有执行该入口。Root 的 SSH 与保护配置、状态文件、服务、can0 前后守卫独立负责。

脚本先验证 SBC3588/aarch64、serial `f0f4bb9470d87104`、boot `44c7e872-7254-494c-af3e-4f8b8bdc6eb1`、stable 指向指定版本、MANIFEST 的来源/架构/API及全部成员哈希/别名，配置固定 SHA `18dcf4b4c6a10f9293be2e07f87639b9a1ec59d656346fa4ef2fa4880d4b7bf1`。要求六表无 can1/any 监听、无活动 bench/helper 或映射的相关 DSO、can1 UP/1Mbps/ERROR-ACTIVE。既有 TX errors90 原样记录，脚本不清零或因历史非零直接拒绝。

只创建一次自己拥有的 `candump -t a -x can1`，在唯一新证据目录 `/data/km3/lift-bench-verification/unified-readonly-<UTC时间>-<PID>` 保存原始 stdout/stderr。通过 PID/argv、存活和原先空表出现唯一 can1 all-filter 的有限监听增量，确认本次抓包已就绪。随后只执行一次 `./run.sh --models ts5009 --readonly --once --json`，不附加动作、不重试，不调用 ABI。15秒超时仅向该 Popen-owned 新进程组 TERM，等3秒后 KILL，再等3秒保留退出状态；finally 只回收自己创建的进程。产品 readonly Close 自身为零控制写，helper 不发送 STOP/抱闸/复位或其他补救动作。

Full 读序列包含每台六查询：9A、9C、8C、92、90、94。核对原生累计 tx/rx12/12、每台六个本次新鲜原始样本、抓包中的12个实际同ID RX与这些样本逐字节匹配。原生最后一调用的 tx_audit 另存并明确仅覆盖该次刷新，不冒充全部12次发送。HAL 关闭本地TX回显，抓包无TX时明确注明无法测量 wire TX时刻；不会伪造 TX。若抓到任何TX，只允许141/143、DLC8、每(id,opcode)最多一次且总数<=12。8C必须为`8C 10 00 00 00 00 00 00`只读查询，`8C 00/01`两种抱闸写均拒绝；其余五命令后7字节必须0。这个区别已核对 Codec::Read(Brake) 协议源码105–109。异常帧只保存并失败，不补动作。

`receipt.json`记录命令、PID/组、时间、实际退出码/超时/TERM/KILL、身份、版本、前后完整can1、结果；其他文件保留原始子进程输出、六接收表、进程占用、抓包审计、RX逐帧匹配及实际最后一次原生审计。脚本结束只打印简短 JSON（证据目录、结果和错误），由 Root 回收证据。

离线命令和结果见 `readonly-offline-receipt.json`：最终10项测试，退出0，两个脚本 AST 解析成功。测试只覆盖假数据/假进程的解析、配置/来源哈希、监听和进程检测、已有错误计数、15秒超时后的专属进程组 TERM/KILL、RX-only可见性、同ID逐字节匹配、部分/过期数据拒绝、意外/重复TX拒绝及8C读许可/两写拒绝。修正8C前的9项通过结果保留为`readonly-offline-pass1.*`；首次8项测试的一处目录枚举顺序断言错误及修复说明保留在`readonly-offline-initial-failure.txt`。所有结果均非实物证据。
