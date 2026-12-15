# M6 zakiu 密码恢复入口

**v3 已执行成功并消费，请勿再次重置。** 用户本人隐藏输入两次新密码；native COMMITTED 与 launcher COMMITTED_SERVICE_RESTORED 均已独立读取核对，匹配恢复审计恰好1条、无回滚审计，zakiu 仍 active/superadmin。原服务 active/running PID1274335，ELF/unit/config SHA 未变；healthz/readyz 均 TLS1.3/200，板子 online、状态年龄约0.27秒，命令数仍0。agent未读取密码、散列、票据或私密备份，也未新增远端变更。[独立实际核对](证据/ARCHIVE-INDEX.md#entry-58a0dc8cf33e6b32258e)。G30登录尚待新密码的独立单次终端操作。

以下保留已消费的 v3 单次计划记录，针对 VPS `47.102.210.95` 上的 KM3 账号 `zakiu`（id 1，active/superadmin）。用户已执行过同一账号恢复的 v2 计划，无需再次确认同一授权；v3 已由用户本人运行并完成，不能再次执行。

运行后将替换该账号密码并撤销其会话，为避免并发登录而短暂停止并恢复 `km3-server.service`。旧、新密码散列只保存在 VPS 私密备份中，不传回开发机。新密码仅由用户在远端 TTY 无回显输入两次，两次共享 60 秒；不要将密码发到聊天，也不要放入命令或日志。后续 G30 远程输入工具支持 1 至 128 个可打印 ASCII 字符，可选择此范围以便后续登录；这不是正式密码策略变更。

冻结计划为 `/tmp/km3-admin-password-reset-frozen-plan-20261108-v3/plan.json`，SHA256 `c7ee6bb403824ab48963747ce51190949b5723e87dffab5c4b70bb3c3f561f37`，attempt `806340e845f2a63418bf425fe459bf8d`。该计划已消费：

v3 单次重置已完成，该命令已消费，不再提供可重复执行的入口。

`COMMITTED_SERVICE_RESTORED` 表示事务已提交且服务恢复检查成立，后续仍须实际验收 API 和 G30 登录。`REFUSED_OR_ABORTED_SERVICE_RESTORED` 表示操作拒绝或中止且服务恢复。任何 `UNKNOWN` 表示结果或恢复未确认：保留现场，不重跑、不删除 claim。私密 backup 或 claim 的存在不能证明事务提交。

公开回执前缀为 `/opt/km3-server/operator-password-recovery/806340e845f2a63418bf425fe459bf8d/`，只核对其中 `launcher-receipt.json`、`state/receipt.json` 和可能出现的 `recovery-receipt.json`；不读取 backup 或整个目录。回滚必须另行生成并审核计划。

v3 修复中间祖先目录的遍历方式为 `O_PATH`，最终 0700 state 目录仍以 `O_RDONLY` 打开，不改目录权限；launcher 使用一次多属性快照和维护停止、启动身份的有界双样本确认，保留精确 unit、ELF、config SHA 守卫，并增加固定公开 stage/code 诊断。计划绑定 hostname `iZuf6blyuuekyivahbj131Z`、数据库 `km3`/oid 16385/`public`、运行用户 `km3`/uid 998 及目标服务。二进制 SHA256 `ecca02505c921ebc73f2867a56ad2286fc7e921e1cc97891fc407d55ae45f26b`，构建输入 manifest SHA256 `3ce9f00c008aea03a4307342f22aa42d755c8a31e43b1faaca500df2e63c9182`。

实现者与主会话各自完成 26/26 项本地测试，均 rc0；主会话独立测试耗时 19.570 秒，14 个本轮隔离 PG schema 无残留。真实本地 PG、公开 PTY 和 0111 祖先权限回归已覆盖；SSH 与 systemd 生命周期使用 fake，不能代替远端验收。[独立审核](证据/ARCHIVE-INDEX.md#entry-57776f1d642baabccfd2)、[测试输出](证据/ARCHIVE-INDEX.md#entry-cc3218995a473564c581)、[命令及退出码](证据/ARCHIVE-INDEX.md#entry-f83ec989a4f8ea961727)、[哈希核对](证据/ARCHIVE-INDEX.md#entry-44b37dcec58575fcd1dd)、[schema 清理](证据/ARCHIVE-INDEX.md#entry-d332ea12c6e382805674)。

历史 v2 在提示密码前拒绝，未创建 operation.claim、backup 或 state/receipt，对应审计为 0，密码未变。服务在失败同秒 17:16:13（Asia/Shanghai）已由 finally 启动，110 秒独立恢复任务于 17:18:02 确认恢复；原 finally 的哪项确认失败尚未唯一证明。[现场失败及恢复](证据/ARCHIVE-INDEX.md#entry-8fd505bb42650f76bce6)。G30 登录、指纹人工核对及授信、B/C、C6、延期光纤和最终回归均待验。
