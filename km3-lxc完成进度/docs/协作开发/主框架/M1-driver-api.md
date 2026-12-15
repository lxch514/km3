# M1 驱动 API v1 冻结

状态：2026-11-06，头文件与离线契约测试已实现，DriverHost、总线 owner 和型号生产实现属于 M2。本文件冻结 `device/include/km3/driver_api.hpp` 的 `km3::driver` 命名空间，依据《驱动接口规范》§3.1–3.2 与用户 F7/F8；不代表真实硬件可控。

## 公共边界

```cpp
Result<CommandTicket> IDriver::Submit(const DriverCommand& command);
Result<CommandTicket> IDriver::RequestStop(const StopRequest& request);
Status IDriver::ReadSnapshot(InstanceId instance_id, DriverSnapshot& out) const;
Result<ResultEvent> IDriver::PollResult();
```

四个入口全部由同一个非实时 owner 串行调用。它们没有跨线程可并发保证，也不标为实时安全；不在 1kHz 线程里轮询总线。ReadSnapshot 复制数据，跨线程再复制进预分配 SPSC；不得裸读内部对象。每个物理端点唯一 owner/HAL，CAN 接收分发和过滤并集、RS485 整个事务串行由 M2 实现。

`InstanceId=uint16_t`，0 保留，由配置分配，稳定于该进程内，不等于从站地址。网络 runtime id 的规则为 `[a-z0-9_.]+`、1..23 ASCII 字节，校验器拒绝超长、内嵌 NUL 或非法字符，不做截断；基线长用途 id 必须显式映射。

`CommandTicket=uint64_t`，非零、本次进程唯一，由 owner 成功受理时生成。命令结构不携带 ticket；拒绝返回错误，不生成已受理票据。core 管理网络 command_id→ticket→instance/boot 关联。计数溢出时须拒绝，不能复用尚在进程中的票据。Submit 成功仅表示命令通过 owner 校验并被有界队列接受；队列满应返回 EDeviceBusy，不覆盖未执行命令。

ReadSnapshot 找不到实例返回 ENotFound，不能返回另一个实例的数据；已知实例尚无样本时可以返回包含身份/boot 的 Missing 快照，sample_seq=0、时间和有效位均为0。PollResult 无事件返回 ENotFound；结果通道满不得静默丢终态，M2 须实现有界反压/显式故障策略。现有 SpscRing 的满计数行为不能单独充当可靠结果通道。

## 定长命令与校验

`DriverCommand` 包含 instance_id、Operation、deadline_mono_us、DriverPayload，不包含字符串、map、指针或网络鉴权信息。payload 是定长显式 tag 与字段，没有 union 活跃成员歧义：

| Operation | payload.kind | 使用字段 | 最小检查 |
| --- | --- | --- | --- |
| SetThrusterPercent / SetSuctionOutput / SetAirKnifeOutput | Percent | value，单位 % | finite，0..配置上限，上限本身0..100；不钳制 |
| Climb | Climb | value，单位 m/s；direction | finite 非负，≤配置上限；Up=0/Down=1 |
| SetSuctionEnabled / SetAirKnifeEnabled | Enabled | enabled | bool；不能把 bool 隐式转成 percent |
| StopClimb | None | 无 | 所有非选中载荷字段为零 |

Direction 的零值 Up 同时作为无方向载荷的保留零值；非 Climb 操作不解释它为运动方向。对于不用的 value/direction/enabled 字段要求零，拒绝混合载荷。实例0、未知枚举或 tag、NaN/Inf、负值、越界均拒绝。deadline=0 或 deadline≤当前单调时间返回 ECommandTimeout，其余非法请求返回 EInvalidRequest。未相关限值不参与该命令的校验；开关与停止不会因另一种输出能力的量程未知被阻断。

`ValidateCommand` 仅做结构、配置限值和截止时间校验，不证明实例存在、支持该能力、身份已核对、联锁满足或队列有空间。M2 owner 必须在受理及实际发送前完成相应检查，且不因重连自动恢复旧动作。可选 percent 操作在型号不支持时必须拒绝；本轮网络开关命令不默认开放 percent。停止不定义为掉电/泄压，吸盘保持策略不在这个头文件里猜测。

## P1 / 看门狗独立停止挂点

新增定长POD `StopRequest{instance_id, StopReason, deadline_mono_us}`；StopReason为Emergency/Watchdog/Shutdown。RequestStop由唯一非RT owner调用，先锁存每实例预分配停止请求，再取消该实例尚未发送的普通动作，并按该实例已批准停止策略调度；不依赖普通命令队列容量，普通queue满不能让停止返回EDeviceBusy。停止请求不进入普通FIFO，不等待取消事件成功入队才触发停止；结果通道必须预留必要容量或用预分配逐票据终态存储，不能因普通结果积压压住安全动作。头文件只冻结契约，M2实现存储/调度。

成功返回非零停止ticket，结果仍通过PollResult提供。重复且仍pending的停止请求可共享同一停止ticket；这是同一个停止动作的幂等合并，不分配第二动作。host/core必须保存ticket→多个原command_id的关联，并对每个请求各自扇出ACK/RESULT。每条网络请求仍独立验签、授权、防重放/过期校验，不能因正在停止或合并而免验；看门狗内部请求与已验签网络请求在owner端再汇入同一停止槽。

取消只适用于尚未发送的普通动作，原ticket各自产生Failed/ECommandRejected。已发送动作不能声明“未执行”；按已有确认依据跟踪，无法确认则Unknown。停止ticket的Accepted只表示优先锁存，Sent只表示发送，Confirm仍须WriteAck或FeedbackReached；确认预算过期且执行未确认必须Unknown/ECommandTimeout，不能伪Confirmed或假称机械已停。

deadline是停止确认预算，零值/非法实例或原因拒绝；已经过期的非零预算不能成为省略安全停止的理由。owner仍锁存并尽快执行已批准策略，随后如实报告未知确认。没有已批准停止策略时明确返回ECommandRejected，未知实例ENotFound，不默认给吸盘断电/泄压、不给未知硬件发送猜测帧。停止锁存后不能继续执行被取消的普通动作；恢复动作由明确恢复流程另行准入，重连不自动恢复。

专用入口不抢占正在进行的物理事务，也不声称硬件停止时延已测得。owner仍须约束单次总线事务预算，在事务边界优先处理停止。离线fixture仅覆盖普通队列满、优先stop锁存、未发取消、pending票据合并、无策略拒绝和确认Unknown；不替代M2总线owner实现或物理停止验收。

## 快照与结果

DriverSnapshot 保存 instance_id、16字节 BootId、sample_seq、sample_mono_us、received_mono_us、Validity、ErrorCode、可选原始厂家码/quality、max_age_ms，以及分开的 target/measured 和各自字段位图。BootId 每次源进程启动改变，16原始字节按从左至右网络序映射为小写标准 UUID 字符串；全零无效。不同 boot 的时间/序号不可比较。有效样本序号由 owner 递增，断线重连不得把旧 boot 的样本或结果接到新命令上。

值字段为 percent、speed_mps、position_mm、current_a、temperature_c、enabled；快照速度可有方向符号，命令仍用非负速度+Direction。字段位图只表达字段有来源，不证明样本整体可用于控制；没位的默认数值不作反馈。target 不能填入 measured 冒充实测。未知位图、标记存在的非有限值或非法百分比拒绝。厂家码与 quality 有独立存在标记，quality 不能替代 Validity。

Validity=Unknown/Valid/Stale/Missing/Fault/Unsupported。Valid 必须有样本序号、非零采样时间、received≥sample、至少一个 target/measured 字段且 error=Ok。无样本(seq=0)必须无时间和有效字段。Stale/Fault 可保留最后好值及其原始时间，但不可用于实时裁决。`IsSnapshotFresh` 额外要求 Valid、配置 max_age_ms≠0、now≥received、now−sample≤max_age_ms；0 阈值表示未知，不能视为无限新鲜。所有时间属于同一 boot 的设备单调域，不能拿客户端墙钟作差。

ResultEvent 包含非零 ticket、instance_id、BootId、phase、completion_basis、ErrorCode、可选厂家码、非零 event_mono_us。五阶段语义：

| phase | 错误/依据 | 可声明的结果 |
| --- | --- | --- |
| Accepted | Ok / Unconfirmed | 仅受理 |
| Sent | Ok / Unconfirmed | 仅发送；继续等证据 |
| Confirmed | Ok / WriteAck 或 FeedbackReached | 只声明对应确认条件；写ACK不等于运行/停止 |
| Failed | 非Ok / Unconfirmed | 有明确失败依据；不推断机械静止 |
| Unknown | 非Ok / Unconfirmed | 可能已执行，仅结果未知；不自动重放 |

纯校验器拒绝自相矛盾的 phase/错误/依据组合，不实现历史状态机。owner 须防止阶段回退、重复终态、boot串接；Sent到截止但无法确认时进入Unknown并带ECommandTimeout。应用层结果 `data.execution_state` 与 `data.completion_basis` 映射见 [Protobuf 契约](M1-proto-contract.md)。

## 静态链接与实现责任

`StaticDriverRegistration` 显式表包含 api_version、model、create 和配对 destroy；最终程序显式传 `StaticDriverRegistry` 给 host。没有 dlopen、全局构造自动注册或链接副作用。最终显式表必须由各驱动目录内的静态注册描述自动聚合，例如M2由CMake生成表；“显式传表”不表示人工维护rt/core中央白名单。C6接入证明要求新增mock时只改新驱动目录与instances[]配置，不改core/server/Repository或rt中央数组。本轮仅冻结兼容该聚合方式的表契约，自动聚合属于M2。DriverInstanceConfig 的配置指针只在非RT factory 调用期间有效，不属于可入SPSC的消息。DriverFactoryContext 仅前置声明，M2 定义并提供端点唯一 owner/HAL 的借用能力，不能让每个型号自行打开同一端点。create 返回对象的寿命由host管理，通过同一registration的destroy释放；析构不隐式发运动、复位、泄压或掉电指令。未知型号、重复型号、接口版本不匹配须由M2拒绝。

DriverCommand/StopRequest/DriverPayload/BootId/DriverValues/DriverSnapshot/ResultEvent 有 trivial + standard-layout 静态断言，均定长、无拥有型容器。POD是本进程编译器下复制契约，不是网络裸内存ABI：不能发送含padding的struct字节，IPC仍序列化proto。Result/虚接口/注册工厂配置只在非RT使用，不作SPSC元素。

## 验证证据与限制

独立直接构建：protoc 3.12.4，g++ C++17 + `-Wall -Wextra -Wpedantic -Werror`。初次 API 测试10例/126断言，0失败，命令退出码0；覆盖SPSC复制/满计数、身份长度、有限数/量程/tag、方向、截止、快照缺失/时间/陈旧/质量、五phase和显式静态注册。原始命令/完整输出/退出码见 [验证日志](证据/ARCHIVE-INDEX.md#entry-e4cdc563bd817d57f5b1)，重跑入口 [verify.py](证据/ARCHIVE-INDEX.md#entry-54f83d38445e95d2ea15)。后续独立审查修正/复测以补充记录为准。

没有实现 DriverHost、真实HAL、型号准入、可靠结果队列、网络鉴权或生产静态注册；没有修改真实PMP源码、放宽OD守卫、发帧或远端动作。接口目标由独立 CMake owner 接入，并负责避免新增INTERFACE目标自动激活未经核准的生产PMP默认构建。

## 复审修订与复测

按主会话批准补入独立RequestStop，并明确C6目录描述自动聚合、停止ticket扇出、先锁存不等取消结果、未发与已发区分及无策略拒绝。二次直接构建API为12例/154断言，proto为7例/301断言，均0失败、退出码0；初次日志未覆盖，复测原始记录见证据目录 `verification-recheck-*.log`。CMake owner另有一次并发生成旧proto头导致的TSan构建失败，保留其原始日志并重新生成；本地直接protoc构建没有此失败，不混称为TSan运行通过。
