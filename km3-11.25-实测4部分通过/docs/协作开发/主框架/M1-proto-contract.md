# M1 Protobuf 与跨路径命令契约 v1

冻结时间：2026-11-06。唯一 schema 为 `device/proto/km3.proto`，Android继续使用该文件的原有符号链接。本轮保留所有已有字段号/类型、已有枚举值和10字节金帧，新增字段不被旧消费者理解不等于旧消费者可安全控制；连接建立后仍须协商协议/字典版本。结构可编解码不代表生产路由/鉴权/硬件实现已接通。

## 帧与封装

路径A：`Length(4)|Type(2)|SeqNum(2)|CRC16(2)|Payload(N)`，网络字节序，头部10字节，payload序列化完整 `km3.protocol.Message`。frame header不是FrameHeader消息的protobuf裸串；外层类型须与Message.type及其oneof分支一致，M2路由器不一致即拒绝。保留金向量：

```text
0000000A00010001A3D1
0000000A010300028B66
0000000D0100000381D1DEADBE
```

以上空ESTOP仅为codec向量；生产ESTOP必须有完整签名命令。旧Message字段1..4、payload10..26不变，新增`estop=27`；`Estop.command=1`。新CommandType：`CMD_SET_SUCTION=7`、`CMD_SET_AIR_KNIFE=8`、`CMD_ESTOP=9`；旧0..6/10/30保持。

普通命令：Message.type=COMMAND、payload.command存在、command.type≠CMD_ESTOP、priority=2..5。急停：Message.type=ESTOP、payload.estop.command存在、command.type=CMD_ESTOP、priority=1，保留全部签名字段。急停旁路普通队列及本地运动控制权仲裁，不旁路验签、授权、重放和过期检查。反例：空Estop、仅消息类型没有command、普通COMMAND分支夹带CMD_ESTOP、priority不匹配均由M2拒绝；proto3自身允许缺字段，生成代码不充当准入器。

## 签名字段与精确 JSON 字符

Command原字段1..8不变；`signature=8`的注释改为ECDSA P-256/SHA-256/DER标准base64，JSON业务层名称为`sig`。新增：

| 字段 | 号 | proto类型 | JSON业务/签名类型 |
| --- | --- | --- | --- |
| command_seq | 9 | uint64 | 十进制字符串，范围1..18446744073709551615，无正号/前导零/空格 |
| key_id | 10 | string | SPKI DER SHA-256，小写64位hex |
| sig_alg | 11 | string | 精确字面 `ECDSA_P256_SHA256_DER` |
| ts | 12 | string | 原始RFC3339 UTF-8字符串，不能归一化后再验签 |

`ts_us=7`保留墙钟微秒兼容值，不属于canonical签名字段，不能拿它重建/覆盖原ts。不同等价时区/小数表示的ts字节不同，必须原样转发。同理不能把params里的数字字符串解析再格式化。JSON外层消息ts与Command.ts是不同层级；不能替换内层已签ts。

canonical是RFC8785/JCS的以下9个且仅此9个键，排序示意：

```json
{"command_id":"019c0000-0000-7000-8000-000000000001","command_seq":"1","command_type":"climb.set_velocity","device_id":"offline-fixture-001","key_id":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa","params":{"direction":"up","speed_mps":"0.25","target_id":"climb.main"},"priority":2,"timeout_ms":1000,"ts":"2026-11-06T08:00:00.123456+08:00"}
```

priority/timeout_ms为JSON整数数值；params所有值为字符串；command_seq是字符串，不能转换为Double或以JSON数值传递，防止超过2^53失真。`sig`/`sig_alg`不在这9个键内，但验证入口必须先检查sig_alg等于固定字面，不能算法降级。signature是base64包装DER，不是64字节P1363(r||s)。key_id用于本地预置可信公钥查找，服务器存储副本不产生设备信任。

Protobuf官方JSON工具默认输出camelCase(如commandSeq)与`type`枚举；它只用于protobuf往返，不是业务canonical JSON。A/B/C适配器必须显式按上述snake_case键与下表业务字典映射，不对序列化后的proto JSON直接签名。

| CommandType | 数字 | JSON command_type |
| --- | --- | --- |
| CMD_CLIMB | 1 | climb.set_velocity |
| CMD_STOP | 2 | motion.stop |
| CMD_SET_POSITION | 3 | suspension.set_position |
| CMD_SET_THRUSTER | 4 | thruster.set_output |
| CMD_SET_LIFT | 5 | lift.set_position |
| CMD_SET_BRUSH | 6 | brush.set_enabled |
| CMD_SET_SUCTION | 7 | suction.set_enabled |
| CMD_SET_AIR_KNIFE | 8 | airknife.set_enabled |
| CMD_ESTOP | 9 | estop |
| CMD_CONFIG_UPDATE | 10 | config.update |
| CMD_REBOOT | 30 | device.reboot |

名称大小写与点/下划线精确，未知枚举和别名拒绝，不给CMD_UNKNOWN分配可执行业务名。ESTOP无目标param时params为空对象；其余params键与合法范围仍按协作字典及已协商能力校验，不把schema存在解释为支持真实硬件。签名与设备认证入口见 `common/include/km3/security.hpp`：Command、ParseSigningJson/CanonicalizeCommand/CanonicalizeSigningJson；固定算法常量kSignatureAlgorithm。JSON封装适配见 `common/include/km3/json_protocol.hpp`：SignedCommand、ParseCommandEnvelope/EncodeCommandEnvelope。它们由独立common安全任务提供，本文/本测试仅冻结字段与结构，不伪造加密验签结论。

## 结果：单一来源与 Unknown

CommandResult原字段不变，不新增顶层重复execution_state来源。`data`保留以下业务键：

- target_id：实例runtime id；全局ESTOP可以省略。
- execution_state：confirmed / failed / unknown。
- completion_basis：write_ack / feedback_reached / unconfirmed。

Confirmed要求success=true、basis为write_ack或feedback_reached。write_ack仅表示协议写入被确认，不等于物理运行/停止。Failed/Unknown都要求success=false、basis=unconfirmed，分别表达明确失败和执行结果未知。Accepted是ACK、Sent是进度，不生成伪成功RESULT。缺状态、未知键值或矛盾组合由M2/JSON适配器拒绝或按明确兼容策略归Unknown，不自行编造确认。服务器对success=false记命令状态failed，但完整保留data.execution_state=unknown，客户端优先显示Unknown，不自动重放运动。

## 能力、状态与新鲜度

StatusReport新增boot_id11、sample_seq12、sample_mono_us13、received_mono_us14、schema_version15、Capabilities16、targets17、validity18、max_age_ms19、clock_domain20、valid_fields21。原字段1..10仍保持位置mm/速度m/s等原单位，新增valid_fields决定哪些旧聚合值有来源；不列出的默认零不作实测。

Capabilities包含字符串protocol_version（主.次版本，例如1.0/1.1，遵循权威§12）、uint32 dictionary_version、targets、sensors、cameras与max_total_video_sessions。TargetCapability声明target_id/kind、支持命令、配置范围/单位、确认能力、available/reason；SensorCapability声明sensor_id/kind/unit/period/max_age/per_sample_time/available/reason；CameraCapability声明稳定camera_id、名称/位置/state、profiles、max_sessions/error，profile参数均来自配置/能力，不默认存在相机或可六路播放。0容量/周期/阈值表示未核定，不能解释为无限。

TargetState分开target/measured两个string map，并由`valid_fields`标注`target.<field>`或`measured.<field>`；缺实测时measured为空，不能从目标填充。数值字符串遵循工程单位转换与精确计数约定；现版DriverValues映射为percent/speed_mps/position_mm/current_a/temperature_c/enabled，工程量保持其标签单位。启用其他型号字段时按schema版本扩展，不能默默复用旧字段。

ScalarSample保留原sensor_id/value/quality/unit字段1..4，新增boot_id5、sample_seq6、sample_mono_us7、received_mono_us8、validity9、error_code10、has_value11、max_age_ms12、raw_count13、has_quality14、clock_domain15、source16。raw_count为空表示无计数；有值为规范有符号十进制整数，不经float/Double。has_value=false不能展示value默认0；has_quality=false不能以quality默认0认定实际质量。SensorData保留schema_version15和旧字段1..7，新增boot_id16、sample_seq17、clock_domain18、received_mono_us19、validity20、max_age_ms21、valid_fields22；其旧ts_us在新schema版本下只表示源批次单调时间，不复制成每通道实际采样时间。

SampleValidity冻结为UNKNOWN0/VALID1/STALE2/MISSING3/FAULT4/UNSUPPORTED5。设备单调时间标识为`device_monotonic`，须结合源进程boot UUID；同boot同源序号递增，不同boot不可比较。boot采用小写标准UUID字符串，对应API16字节从左至右网络序。服务/客户端收到时可另记其本地单调时间，但不覆盖源received时间，不用两个时钟域相减。源样本时间缺失或映射未知时，新鲜度未知；错误不刷新最后好值时间，重启清旧有效性；同源乱序不得覆盖新样本。quality不替代validity，陈旧可显示最后好值+陈旧标记，不能参与安全裁决。可追溯source为mock时必须明确标模拟。

## 离线验证与未覆盖项

protoc3.12.4成功生成C++与descriptor；g++ C++17 Werror编译通过。初次schema测试7例/298断言，0失败，所有命令退出码0，覆盖所有原字段号、签名扩展号/类型、最大uint64 JSON往返、原ts字节、完整Message/ESTOP oneof、三个10字节金向量、Unknown结果保留、能力及缺失样本。原始完整命令/输出见 [验证日志](证据/ARCHIVE-INDEX.md#entry-e4cdc563bd817d57f5b1)，入口 [verify.py](证据/ARCHIVE-INDEX.md#entry-54f83d38445e95d2ea15)。后续审查修正/复测以补充记录为准。

这不是运行时消息校验器；proto3允许业务缺字段，不声称非法ESTOP已在生产被拒绝。未接入JSON签名适配/网络/设备owner、未生成提交pb.cc、未改Android/CMake或生产PMP、未运行硬件。结构fixture的`AQID`仅用于保持signature字节，不是有效DER签名；common安全向量才验证真实加密。

## 复审修订与复测

独立审查发现protocol_version整数不能表达权威主/次版本，已在冻结前改为string并增加1.0与1.1往返断言。复测proto为7例/301断言，API补停止挂点后12例/154断言，均0失败、退出码0；初次日志保留，补充记录见证据目录 `verification-recheck-*.log`。CMake owner同步生成/编译期间曾遇旧生成头与新test并发导致的构建失败，原日志由其保留，待其冻结源码后重跑；不以本直接编译结果冒充完整CMake/ASan/TSan验收。
