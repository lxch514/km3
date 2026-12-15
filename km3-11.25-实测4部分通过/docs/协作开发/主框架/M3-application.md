# M3 服务器应用、认证与命令服务

本子任务基于 `0ee1967df6ea3219554bd6bea321878f209b0201` 与既有脏工作树，未提交、部署、访问远端或操作硬件。仅独占应用层四个头、五个实现、四个测试与本报告/证据；storage、config、迁移、transport、main 和 CMake 由各自 owner 交付。本报告不代替 M3 总报告和真机验收。

## 已实现的边界

[application.hpp](../../../server/include/km3/server/application.hpp) 冻结 HTTP/WS 入口和连接回调。业务方法只在 transport worker 上执行；普通连接消息有序，急停独立于普通业务队列。`send(text, urgent)` 只在 transport strand 排队并立即返回 admission，`close` 也仅排队；注册表 mutex 不跨数据库、密码运算或这些回调。设备生命周期另有每设备串行锁，仅串行同设备持久状态更新。`HeartbeatTick` 和 `DeviceHeartbeat` 是无数据库的 IO 路径，合法 HB 不等待普通 worker 或维护数据库工作。

`Tick` 在维护线程重试迁移与启动在线状态重置，成功前 `/healthz` 为 200，其余业务和 `/readyz` 为 503，设备/前端 WS 不进入已认证状态。后续按配置周期续建分区，失败只使 health 中 `partition_maintenance=degraded`，不把可用命令通道摘除。数据库可写检查仍由 `/readyz` 实际探测。

[auth.cpp](../../../server/src/auth.cpp) 用 libsodium Argon2id13 生成/验证密码；随机 256 位票据作为 Bearer，数据库仅存 SHA-256，不使用 JWT。每次业务与订阅推送结合持久 session 的到期/吊销、用户 active 状态、既有 `HasPermission` 矩阵和显式 view/control/estop 设备 scope；superadmin 可访问当前环境全部设备。WS 会话到期/吊销主动 close 4001，scope 为 4002，环境不匹配为 4003。

[cli.cpp](../../../server/src/cli.cpp) 提供 `--create-admin USERNAME EMAIL`、`--register-device DEVICE NAME MODEL ENV`、`--device-public-key DEVICE BASE64RAW32`、`--grant-device USERNAME DEVICE SCOPE` 和 `--migrate-only`。管理员密码仅 stdin，终端关闭回显，错误不回显异常/参数/密码；已有任意用户时，存储首管理员事务拒绝重建。正式首管理员仍须用户在服务器交互创建。公钥登记只处理设备生成的 raw32 Ed25519 公钥，不产生/接触真实私钥；`POST /users/me/keys` 保存的 P-256 SPKI/证明仅为不可信副本，不更改设备信任。

## 设备与命令语义

设备必须按 hello→challenge→auth 完成 F4；32 字节随机 nonce 绑定连接，challenge 原始 ts 保留，验证入口与发布 online 前均检查期限，用后消费。F4 输入/Ed25519 使用 M1 公共库。未知 key、错误签名、nonce/ts 不符、过期与重放记审计；非法/超长 device_id 先拒绝，并使用有界审计 target。替换连接用当前 generation 防止旧 close 把新连接写离线。只有合法 heartbeat 更新心跳预算，服务器发送合法 sequence HB；status 不续命。

设备状态原样保存/推送 payload，保留 boot、最大 uint64 序号、有效性及扩展字段，不构造实测零值。数据库离线写失败时保留待补写记录；API 对存储 online 再核实当前认证连接和 HB，立即显示有效离线。补写复查 generation，新连接不会被旧 close 误伤；原始 state、last_seen 时间不因重试重置。

普通命令持久化原始完整 envelope TEXT 后派发，不能用 JSONB 投影重新生成。业务 command_id 严格 UUIDv7，消息 id 为 UUIDv4。P2 离线即 failed；P3–P5 离线排队；超时基于原签名 ts+timeout，不延寿。重复原 envelope 返回同命令，冲突拒绝，不产生新动作。重连只补发未过期普通未确认命令，保留原 seq/ts/sig/字段及字节。

P1 独立签名 ESTOP：完成有期限的只读认证、scope 和历史去重后，先建内存关联并立即 urgent send；返回 202，不在急停 worker 上做后置数据库写。维护 Tick 负责 ledger、真实发送时刻、审计和早 ACK/RESULT 的逐条补写；失败保留事件，成功后才移除，补写绝不再次发送。即使落库跨过 deadline，真实已发送 attempt 和已收到结果仍能恢复；普通队列满和首个急停持久化阻塞不会挡另一设备急停。P1 不进入普通排队或重连自动补发。

连接 attempt source 为随机 UUID，避免进程重启复用数值连接 ID；按 source 的存储操作幂等。终态 attempt 内存清理后，合法迟到结果按已认证设备和持久 source 恢复关联。已持久且没有待处理事件的急停缓存由 Tick 清除；数据库继续承担历史去重。

RESULT `success=false` 对应 server failed，完整 payload（包括 `data.execution_state=unknown`、`completion_basis=unconfirmed`、message 和扩展字段）保存并推送。重连补发的 ACKfalse 只表示该次未受理，保留 Unknown 与 attempt source，不据此声称原动作未执行。timeout 对已可能发送命令也保留 Unknown。没有真实 RESULT 时，急停的 pending 响应可携带 provisional unknown，数据库 `result_received_at` 仍为空；它不是伪造设备确认。

## 客户端接口

HTTP 统一 `{success,data,error,ts}`；错误是 `{code,message}`，成功的 `error=null`。登录 `data.token` / `token_type` / `expires_in`，列表为 `data.devices`。GET command 的 `data` 与 WS `command_state.payload` 同形：`{command_id,status,result?,error_code?,ts}`，result 是完整设备结果。

WS subscribe/unsubscribe 接受 `{device_id}` 或 `{topic:"device/<id>/status"}`；每次订阅和推送都验设备访问权。状态 data 推送 payload 为 `{topic,device_id,data:<原始status payload>}`。command/estop 为 M1 完整原签名 envelope。普通入口拥塞返回有关联 message_id/command_id 的 `error/ERATE_LIMIT`，不伪造设备 ACKfalse 或 RESULT。

## 证据与剩余验收

所有本子任务正式验证的 argv、rc、完整 stdout/stderr 在 [证据目录](证据/ARCHIVE-INDEX.md#entry-2b0365120697154c0add)。`verify.py` 只执行本机已授权命令并保留独立轮次，不覆盖失败日志。

| 实际执行 | 结果与证据 |
| --- | --- |
| 初轮独立 unit | 8 cases / 41 checks，rc=0，`unit-*-001.*` |
| 真实 PG16 native 调试轮 | 9 cases / 96 checks，rc=0，schema 自清；`postgres-native-001.*` |
| patched libpqxx native 重建 | rc=0；`patched-native-config-001.*`、`patched-native-build-003.*` |
| patched native unit | 3 targets，8 cases / 41 checks，rc=0；`patched-native-units-final.*` |
| patched PG16 集成 | 12 cases / 125 checks，rc=0，schema 自清 removed；`patched-postgres-native-final.*` |

PG fixture 只使用本机 `km3_framework_test`、随机独立 schema、公开离线测试用户/密钥。覆盖 wrong password、吊销/到期、scope、完整 F4 否定审计与慢 DB 使 nonce 在发布前过期、generation、P2/P3/timeout/重复冲突、原 offset/小数 ts+uint64max seq+字符串参数+空白字节转发、failed Unknown、补发拒绝、急停早回执/迟持久化/部分写失败恢复、阻塞持久化不挡另一急停、仅 HB 续命、离线写失败恢复、初始化重试与分区降级、拒绝管理员重建。测试短周期只作用于独立 fixture 的配置，生产默认 HB 5s/30s 未改变。

初期 transport 首轮真实 PG 因存储 InsertCommand SQL 类型歧义产生 503，测试随后空 optional 解引用崩溃；原日志由 transport 保留。本任务把这些断言改为 REQUIRE 先截断依赖，清理经核实 owner/fixture 用户的遗留 schema，原始命令见 `cleanup-initial-pg-crash-001.*`。`native-build-005` 被新增强制 patched libpqxx prefix 闸门拒绝 rc=2，保留原始日志；随后按要求用审核后的同版补丁静态库重建。transport patched 首轮中旧“pending result 必为 null”断言失败，已改验 provisional unknown 且 `result_received_at IS NULL`，仍要求最终真实结果、attempt=1、send=1。

ASan/UBSan、TSan 和真实网络/M2 core 互通由 transport owner 统一验收并保留总报告；本报告不以 native 测试冒充这些证据。正式服务器用户、设备公钥注册、G30 Keystore、部署、真实设备认证与物理执行均未在本子任务运行。安全关键认证/急停仍需人工复审和 M5/M6 实际链路验收。

应用源与测试共 14 文件封存于 `证据/M3/application/source-freeze-v1.json`，最终 native 使用审核后 libpqxx6.4.5 静态库 SHA256 `f70224883cc8605e88a1a611ef67de68d69170168ceb99bfc6455ad764ca2f04`。源码封存后仅追加报告与证据；统一矩阵应先核对文件 hash。
