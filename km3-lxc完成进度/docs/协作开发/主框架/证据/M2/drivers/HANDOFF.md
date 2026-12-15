# M2 drivers 子域 checkpoint / fresh owner handoff

2026-11-06。旧worker到上下文guard交接；源码已freeze，不继续扩改。实际last_token_usage.input_tokens、resolved model/effort均unknown，保守可见上下文约190K为估计非实测；requested laborer/gpt-6.1-sol/medium。不要把该估计当计费tier运行证据。

## 已验证交付

- M2-driver-host.md记录API/配置冻结、行为与限制。
- source-freeze.json封存39个本子域文件；不包含其它owner的CMake文件。
- verify-20261106T034539337990Z.log为最后直接验证：config31tests/196checks、host9tests/293checks、PTY8tests/65checks，全部rc0。
- hal-regression.log：原HAL102checks、rc0。
- scaffold-20261106T034740859098Z.log：--mock的dryrun/apply/拒覆盖(expectedrc1)/中央CMake和canopen_nodes hash不变/不写手册/生成源Werror编译/两个闸门，各结果符合预期。
- 首次verify-20261106T034135679358Z.log保留两条Werror失败；后续日志保留，不覆盖。
- 限定改动git diff --check rc0，见final-diff-check.log。

这不是统一构建/ASan/TSan/cross/真机验收。没有物理CAN/串口打开；注入MockCanDevice只在内存收帧且SentFrames为空；所有串口I/O均PTY。没有后台进程遗留。/tmp/km3-m2-*编译和fixture刻意保留供核对。

## 必修：独立review刚发现的CAN过滤并集缺陷

m1_review报告：driver_host.cpp Start阶段把实例过滤简单拼接，而Tick按空filters=匹配全部分发。如果同owner一个带接收回调的实例为空过滤（应接收全部），另一个有限过滤，HAL只安装有限集合，会提前截断前者数据。现有双实例测试都是有限过滤，没覆盖这个混合条件。

fresh owner应先核对各HAL的“全接收”表示（尤其SocketCAN的零长度filter与Mock空vector语义未必相同），再在有receive_can且缺/空过滤的实例存在时明确配置全接收；其余保留真正并集。补同端点“空过滤+有限过滤”的回归，验证有限集合外的帧仍交给全接收实例、有限实例不误收。不要只为Mock通过而引入物理HAL语义差异。没有在旧worker交接后悄悄修源；root已收到review。

## 必补：旧硬件模板的新API适配

已完成软件子模板 device/drivers/_template/mock/ 和 new-driver.sh --mock。**未完成旧硬件模板迁移**：

- device/drivers/_template/driver/<代号>_driver.hpp
- device/drivers/_template/driver/<代号>_driver.cpp
- device/drivers/_template/tests/test_<代号>.cpp
- 相关CONTRACT.md/README.md（非CMake范围）

需要fresh小任务补M1 IDriver Submit/ReadSnapshot/PollResult/RequestStop的failclosed适配，保持原类/断言兼容、未核OD的编译#error不降低。原硬件CLI节点/手册流程保留；本轮不得运行旧--apply去改现场映射。模板CMake由fresh构建owner独占协调。不能把--mock新模板完成写成所有模板已迁移。

## 集成协作

原m0_baseline已checkpoint，CMake/IPC新owner由root指派；其handoff在证据/M2/ipc-rt/HANDOFF.md。原worker已接两个HAL新cpp、DriverHost源、两个mock和模板CMake与registry helper，但未完成M2统一编译，不据此宣称ready。

core owner m1_security只消费配置；fake_clients owner m2_fake_clients已收到schema与Stats字段。共同字段以config.hpp/driver_host.hpp和M2报告为准。DriverHost Start允许注入HAL工厂，默认nullptr；本轮生产registry只有software_only=true描述。新CMake聚合不得把真实PMP引入默认生产路径。

fake客户端的queue-full方案：drivers.queue_capacity=1,max_pending=1 + unconfirmed长deadline，可实际占住host票据资源，下一有效命令EBusy而RequestStop仍可受理。这证明host资源满，不是IPC normal64 ring满；不得混淆两种验收。

## 其它复核关注点

SerialRs485Device在超时/不可信响应后永久poison（Close/Open仍拒绝），仅外部确认peer清空/重启后新建对象；不能用flush+重开作为迟到同地址响应已消失的证明。真实kernel-RS485/TEMT行为未验收，PTY不证明物理发送完成。

Host所有入口依赖唯一非RT线程纪律。型号事件按instance/boot检查并保留终态；Close要求排空结果。生产caller必须处理Close返回EDeviceBusy，不可直接丢弃host对象冒充已交付终态。停止不抢占正在进行的物理事务、不证明停止时延。

没有改harness、真实PMP、外部proto或common security，没有sudo/远端/真实帧/commit/push。保留所有其它owner改动。下一owner应先确认39项hash与工作区状态，修上面具体缺陷后重封存，再由统一owner串行跑none/ASan/TSan/cross，保留原始失败和重试。
