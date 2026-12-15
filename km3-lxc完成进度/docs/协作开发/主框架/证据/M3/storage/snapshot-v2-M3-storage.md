# M3 存储、迁移与配置

日期：2026-11-06。源码已实现并完成离线 native、ASan/UBSan、TSan 检查；真实 PostgreSQL16 尚未安装，本报告不宣称 SQL 集成验收完成。未部署、未访问远端或真实设备、未创建生产用户、未使用 sudo、未 commit/push、未读取 harness。

## 接口与运行边界

`server/include/km3/server/storage.hpp` 是应用层唯一 SQL 接口。`Store` 包含用户/会话、非可信用户公钥副本、设备/Ed25519 公钥、显式设备 scope、原始命令/attempt/结果、审计、可写 readiness 与分区维护。网络层不拼 SQL；所有 Store 调用是阻塞操作，只在应用工作线程执行。

`DatabasePool` 针对本机 libpqxx **6.4.5** 实现。一个 move-only lease 独占一条连接和其中的事务，归还后才能被另一线程复用；池等待、连接建立、statement/lock/idle-in-transaction 均有配置预算。断连接后销毁该连接，下次租用重建；**不自动重放可能已提交的写事务**。`StorageError` 提供错误分类和脱敏诊断，迁移失败带文件名和 SQLSTATE，不输出连接密码或业务参数。

角色能力仍由既有 `HasPermission` 判断。`Store::HasDeviceAccess(user,device,scope)` 只查显式 `view/control/estop` 归属；superadmin 访问全部设备的组合规则由应用实现。没有按环境猜测授权。首管理员创建由 `CreateUser(..., first_admin_only=true)` 的 advisory lock 串行化，发现任何既有用户即拒绝；密码哈希要求 Argon2id 前缀，真正哈希由应用层生成。会话接口接收 token 的 SHA256 值，不持久化明文 Bearer。

## 迁移与分区

0001_init.sql 字节保持不变。执行器对编号文件计算原始字节 SHA256，`schema_migrations` 保存版本、文件名和校验和；已应用迁移缺失、改名、篡改均拒绝。session advisory lock 串行迁移，每文件正文与版本账本在同一 `pqxx::work` 中提交。

旧 0001 自带 BEGIN/COMMIT。执行前词法扫描只去掉完整的文件外层事务对，拒绝其他顶层事务控制；字符串、quoted identifiers、嵌套注释和 dollar-quoted 函数体中的 BEGIN 不当作事务标记。连接强制 `standard_conforming_strings=on`，与扫描器对普通字符串/E 字符串的规则一致。

0002 仅添加框架支持：用户不可信公钥、scope 授权、设备状态/能力、原始 signed_envelope TEXT、attempt 表、真实 RESULT 接收标记和 readiness 表。旧日志/OTA/历史/工时 schema 保留，本阶段没有实现对应业务。

`EnsurePartitions(now_ms,months_ahead)` 按 UTC 创建当前月及后续月份；标识符经 quote_name、边界经 quote；advisory lock 防止并发建表竞争。覆盖 2026-12 与跨年；应用定时调用，跨月不要求重启。

## 命令持久语义

- `signed_envelope` TEXT 是完整原始 4 字段 envelope 的权威，`command_data` JSONB 只是查询副本。重发直接取 TEXT，不重建 sig/key_id/ts/seq/params/priority。
- `timeout_at_ms` 由应用依据原签名 ts+timeout_ms 计算后传入，SQL 不按入队时间延长。command_id 冲突区分同请求重复与 payload/user/device/type/deadline 不同；不覆盖原记录。
- P1 允许 pending/failed 记录以便派发后去重与结果关联，不计普通队列预算，永不进入 `PendingCommands` 自动重发列表。应用负责先发后记和极速回执暂存。P2 离线立即失败由应用决定；P3–P5 可排队。
- 每次发送生成独立 attempt number/source。补发或旧回执迟到导致的 ACKfalse 不把原执行可能性改成确定失败，保留临时 Unknown 结果及 attempt 错误。
- `ExpireCommands` 是库驱动单次批更新：未派发为 failed/unconfirmed；可能已发送为 unknown/unconfirmed，外层持久 status=failed。应用每秒调用。error_code 为既有 `ECOMMAND_TIMEOUT`。
- 真正 RESULT 原数据保留，success=false 持久 status=failed，即使 data.execution_state=unknown。`result_received_at` 区分服务器临时 Unknown 与真实 RESULT：迟到真实结果可纠正临时超时，但真实结果一旦保存不被重复覆盖；成功清除旧 timeout/error，失败取实际错误。
- 审计拒绝 password/ticket/token/private/authorization 等敏感字段，应用仍需只传公开审计内容；密码、会话票据与私钥不得放入 detail。

## 配置迁移

原 JSON 结构 server/database.postgres/storage/limits 保留，未知字段和非法数值拒绝。旧 server.tls.enabled=true 明确报错，需改 false（TLS 由 nginx 终止），不静默忽略。默认监听 127.0.0.1；拒绝 0.0.0.0/::，仅 loopback 测试允许 port=0。正式网桥地址和未占用端口由 M5 填写。

应用数据目录默认 `/var/lib/km3-server`；数据库密码仅 password_env 引用环境或走 Unix peer，不落 JSON。`migrations_path` 默认是仓库执行路径 `server/migrations`，安装配置必须改成服务器实际绝对目录。原保留期和 firmware 配置解析保留为后续业务的保留字段，不据此声明已实现日志/OTA；M3 不启动这些服务。

## 已执行与待执行

原始 argv、cwd、rc 和完整输出见 [storage 证据](证据/M3/storage/)。最终冻结轮 native：storage 22 checks、config 17 checks，均 0 failure、rc=0；ASan+UBSan 与 TSan（`setarch x86_64 -R`）相同 39 checks，均 rc=0。真实 PG fixture 的原生编译 rc=0，**尚未连接 PostgreSQL，不能计作集成通过**。

`test_storage_postgres` 仅使用 `km3_framework_test`，每轮创建 `km3_m3_storage_<pid>_<time>` 随机 schema 并清理自己 schema，不操作其他 DB/schema。CMake 由网络负责人通过 `KM3_TEST_POSTGRES=ON` 显式启用；默认未注册真实 PG 用例，不冒充通过。执行参数：

```sh
KM3_TEST_PG_ENABLE=1 KM3_TEST_PG_HOST=/var/run/postgresql \
KM3_TEST_PG_USER="$USER" /tmp/km3-storage-postgres
```

可选 `KM3_TEST_PG_PORT`、`KM3_TEST_PG_PASSWORD`、`KM3_STORAGE_OWNER_RECORD`，后者记录 schema owner/清理状态。测试哈希是独立测试 DB fixture，不是生产账号。

待实际运行的 fixture 覆盖：并发迁移、幂等重跑、单文件失败全回滚、checksum drift、未来月份真实写入、首管理员一次性/任意既有用户拒绝、会话吊销、scope/公钥、原文去重和并发 command_id、P1 排除队列、前后两类超时、迟到成功/失败与真实结果不覆盖、statement_timeout 实际取消、连接独占并发/池耗尽/不可用 Unix socket、终止本 fixture 单条 backend 后重新建连。该断线注入不重启 PostgreSQL 集群或宿主机，不等同于生产故障验收。

初次裸编译曾有三处 misleading-indentation warning，格式化后已消除；初次输出在会话工具记录，后续编译/重跑均单独留档。PG、完整服务器进程与三端联调仍需主会话统一验收，当前交付不构成 M3 完成判据。
