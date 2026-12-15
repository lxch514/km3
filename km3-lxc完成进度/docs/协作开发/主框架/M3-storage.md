# M3 存储、迁移与配置

日期：2026-11-06。存储子域源码及真实 PostgreSQL16.15 测试已完成；完整服务器与三端联调仍由主会话统一验收。未部署、未访问远端或真实设备、未创建生产用户、未使用 sudo、未 commit/push、未读取 harness。

## 接口与运行边界

`server/include/km3/server/storage.hpp` 是应用层唯一 SQL 接口。`Store` 包含用户/会话、非可信用户公钥副本、设备/Ed25519 公钥、显式设备 scope、原始命令/attempt/结果及按 source 查询 attempt、审计、可写 readiness 与分区维护。网络层不拼 SQL；所有 Store 调用是阻塞操作，只在应用工作线程执行。

`DatabasePool` 针对本机 libpqxx **6.4.5** 实现。一个 move-only lease 独占一条连接和其中的事务，归还后才能被另一线程复用；池等待、连接建立、statement/lock/idle-in-transaction 均有配置预算。断连接后销毁该连接，下次租用重建；**不自动重放可能已提交的写事务**。`StorageError` 提供错误分类和脱敏诊断，迁移失败带文件名和 SQLSTATE，不输出连接密码或业务参数。

角色能力仍由既有 `HasPermission` 判断。`Store::HasDeviceAccess(user,device,scope)` 只查显式 `view/control/estop` 归属；superadmin 访问全部设备的组合规则由应用实现。没有按环境猜测授权。首管理员创建由 `CreateUser(..., first_admin_only=true)` 的 advisory lock 串行化，发现任何既有用户即拒绝；密码哈希要求 Argon2id 前缀，真正哈希由应用层生成。会话接口接收 token 的 SHA256 值，不持久化明文 Bearer。

## 迁移与分区

0001_init.sql 字节保持不变。执行器对编号文件计算原始字节 SHA256，`schema_migrations` 保存版本、文件名和校验和；已应用迁移缺失、改名、篡改均拒绝。session advisory lock 串行迁移，每文件正文与版本账本在同一 `pqxx::work` 中提交。

旧 0001 自带 BEGIN/COMMIT。执行前词法扫描只去掉完整的文件外层事务对，拒绝其他顶层事务控制；字符串、quoted identifiers、嵌套注释和 dollar-quoted 函数体中的 BEGIN 不当作事务标记。文件名、dollar tag 与 SQL 控制词采用明确 ASCII 词法判定，避免 std::regex 并发构造的 locale 缓存访问。连接强制 `standard_conforming_strings=on`，与扫描器对普通字符串/E 字符串的规则一致。

0002 仅添加框架支持：用户不可信公钥、scope 授权、设备状态/能力、原始 signed_envelope TEXT、attempt 表、真实 RESULT 接收标记和 readiness 表。旧日志/OTA/历史/工时 schema 保留，本阶段没有实现对应业务。

`EnsurePartitions(now_ms,months_ahead)` 按 UTC 创建当前月及后续月份；标识符经 quote_name、边界经 quote；advisory lock 防止并发建表竞争。覆盖 2026-12 与跨年；应用定时调用，跨月不要求重启。`partition_maintenance_interval_ms` 默认 3600000（1 小时），可配范围 1000..86400000。

## 命令持久语义

- `signed_envelope` TEXT 是完整原始 4 字段 envelope 的权威，`command_data` JSONB 只是查询副本。重发直接取 TEXT，不重建 sig/key_id/ts/seq/params/priority。
- `timeout_at_ms` 由应用依据原签名 ts+timeout_ms 计算后传入，SQL 不按入队时间延长。command_id 冲突区分同请求重复与 payload/user/device/type/deadline 不同；不覆盖原记录。
- P1 允许 pending/failed 记录以便派发后去重与结果关联，不计普通队列预算，永不进入 `PendingCommands` 自动重发列表。应用负责先发后记和极速回执暂存。P2 离线立即失败由应用决定；P3–P5 可排队。
- 一次实际发送以 `(command_id, source)` 幂等记录 attempt；source 由应用给每个连接生成随机 UUID，进程重启不复用。不同连接补发仍有独立 number/source。补发或旧回执迟到导致的 ACKfalse 不把原执行可能性改成确定失败，保留临时 Unknown 结果及 attempt 错误。
- P1 落库发生在实际发送之后；`MarkSent` 使用真实发送墙钟。若超时扫描已把尚未落 attempt 的 P1 标为 failed，只有真实发送早于原截止时间时才能补记：保留 failed/ECOMMAND_TIMEOUT，但执行态改为 unknown，早到真实 RESULT 随后可以纠正。普通命令不通过该分支恢复。应用负责暂存/可靠排空回执，Store 的 source 幂等避免写成功但响应丢失时制造假发送。
- `ExpireCommands` 是库驱动单次批更新：未派发为 failed/unconfirmed；可能已发送为 unknown/unconfirmed，外层持久 status=failed。应用每秒调用。error_code 为既有 `ECOMMAND_TIMEOUT`。
- 真正 RESULT 原数据保留，success=false 持久 status=failed，即使 data.execution_state=unknown。`result_received_at` 区分服务器临时 Unknown 与真实 RESULT：迟到真实结果可纠正临时超时，但真实结果一旦保存不被重复覆盖；成功清除旧 timeout/error，失败取实际错误。
- 审计拒绝 password/ticket/token/private/authorization 等敏感字段，应用仍需只传公开审计内容；密码、会话票据与私钥不得放入 detail。

## 配置迁移

原 JSON 结构 server/database.postgres/storage/limits 保留，未知字段和非法数值拒绝。旧 server.tls.enabled=true 明确报错，需改 false（TLS 由 nginx 终止），不静默忽略。默认监听 127.0.0.1；拒绝 0.0.0.0/::，仅 loopback 测试允许 port=0。正式网桥地址和未占用端口由 M5 填写。

应用数据目录默认 `/var/lib/km3-server`；数据库密码仅 password_env 引用环境或走 Unix peer，不落 JSON。`migrations_path` 默认是仓库执行路径 `server/migrations`，安装配置必须改成服务器实际绝对目录。原保留期和 firmware 配置解析保留为后续业务的保留字段，不据此声明已实现日志/OTA；M3 不启动这些服务。

## 验证与失败保留

原始 argv、cwd、rc、显式 sanitizer 环境与完整输出见 [storage 证据](证据/M3/storage/)。v2 的原清单与日志保留；最终 13 个代码/配置/SQL 输入在三配置测试前后按 SHA256 复核，见 source-candidate-v3-verified.json。0001 仍与原 HEAD 字节一致。

| 最终检查 | 结果 | 原始输出 |
| --- | --- | --- |
| native，修补同版 pqxx 静态库 | 12 cases / 105 checks，0 failure，rc=0 | pg-patched-native-009-03.log |
| ASan+UBSan，pqxx 同样全插桩 | 12 cases / 105 checks，0 failure，rc=0 | pg-patched-asan-008-06.log |
| TSan，pqxx 同样全插桩，TSan12 runtime，setarch -R | 12 cases / 105 checks，0 failure，rc=0 | pg-patched-tsan12-009-03.log |
| 离线迁移/容量与配置，三配置 | 22+21=43 checks，0 failure，rc=0 | offline-v3-* 日志 |
| 修补库独立断连 BEGIN 后置复现 | broken_connection + recovery=42，rc=0，无 LSan | pg-patched-asan-008-03.log |
| TSan12 故意数据竞争正对照 | 实报 data race，预期 rc=66 | tsan12-positive-03.log |

ASan 使用 `detect_leaks=1:halt_on_error=1:abort_on_error=1`，UBSan 使用 `halt_on_error=1`；TSan 使用 `halt_on_error=1:exitcode=66`。未设置 suppression，未跳过断线或并发场景。ldd 证明最终 native/ASan/TSan 都未动态加载系统 libpqxx；TSan 仅加载 libtsan.so.2，未混入 libtsan.so.0。

实际 fixture 覆盖：并发迁移、幂等重跑、单文件失败全回滚、checksum drift、未来月份真实写入、首管理员一次性/任意既有用户拒绝、会话吊销、scope/公钥、原文去重和并发 command_id、P1 排除队列、前后两类超时、迟到成功/失败与真实结果不覆盖、P1 延迟持久化与扫描竞争、同 source 并发幂等、FindAttempt 回查、statement_timeout 实际取消、连接独占并发/池耗尽/不可用 Unix socket、终止本 fixture 单条 backend 后重新建连。

过程失败没有改写为首轮成功：

1. 原生 PG 首两轮 rc=1。首条命令 INSERT 的 status 列与 CASE 对 `$8` 推导 varchar/text 冲突（SQLSTATE 42P08），明确 `$8::varchar` 后修复；随后 native 第三轮 99 checks，再增加并发/source 回归后最终 105 checks。
2. 原系统 libpqxx6.4.5 在断连 BEGIN 的异常路径泄漏 2264 bytes，ASan 两轮均 SIGABRT（subprocess rc=-6）。完整 unwind 指向 `make_result` 的原始 PGresult 尚未托管时 `encoding_id()` 抛出；[官方 6.4.5 源码](https://raw.githubusercontent.com/jtv/libpqxx/6.4.5/src/connection_base.cxx) 可核对。专门依赖负责人提供同版最小 RAII 修补与静态三配置产物，来源/补丁/构建证据见 [pqxx-compat](证据/M3/pqxx-compat/)。存储侧独立最小前后验证与完整 PG ASan 已通过。**生产构建与 M5 必须沿用此修补库，不能退回原系统 6.4.5。**
3. 首次 PG TSan 在并发 std::regex 构造的 ctype 缓存访问报 race、rc=66；迁移改为 ASCII 判定后继续覆盖并发迁移。
4. GCC11 TSan 随后在池压力阶段报 condition_variable double-lock、rc=66。独立纯标准库 CV 压力程序复现相同栈；nm 显示该 runtime 没有 pthread_cond_clockwait 拦截，而 libstdc++ 的 steady wait 会调用它。显式链接已安装 GCC12 runtime 后，同一 CV 反例 rc=0；故意非原子读写仍报 race、预期 rc=66。没有改生产池等待算法或关闭检测。最终全插桩 pqxx TSan 使用同一 runtime，通过完整 105 checks。

`test_storage_postgres` 只使用 `km3_framework_test`，每轮随机创建 `km3_m3_storage_<pid>_<time>` schema，记录 owner 并清理自身 schema。正常完成均自清；TSan halt 的两轮按原 owner JSON 核实测试库/当前 owner 后精准补清，单独 cleanup argv/rc/log 保留。最终查询该前缀无残留。没有创建生产账号、删除其他 schema 或重启 PostgreSQL 集群。

CMake 由网络负责人用 `KM3_TEST_POSTGRES=ON` 显式注册；默认不把未注册用例算通过。手动执行需要 `KM3_TEST_PG_ENABLE=1`，可配 `KM3_TEST_PG_HOST`（默认 Unix socket）、`KM3_TEST_PG_PORT`、`KM3_TEST_PG_USER`、`KM3_TEST_PG_PASSWORD` 与 `KM3_STORAGE_OWNER_RECORD`；DB 名硬限 km3_framework_test。测试密码哈希只是独立测试 schema fixture。

最终二进制、修补库前缀与原始失败材料保留供主会话复核；源清单记录其 SHA256。初始无用对象与旧重复二进制已清理。连接断线注入只终止本进程创建的单条 backend，不能替代生产故障、实际服务器进程或三端验收；未部署、未 sudo、未访问远端/硬件或 harness、未 commit/push。
