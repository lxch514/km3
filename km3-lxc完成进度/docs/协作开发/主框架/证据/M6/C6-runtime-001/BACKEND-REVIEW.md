# C6-runtime-001：005绑定backend最终待审包

执行gate关闭。当前唯一允许的现场操作已完成为strict SSH只读metadata；未上传、未stage、未运行RT ELF（包括validate）、未stop/start、未改current/config/trust/unit，未用ADB/VPS。以下source/plan与receipt均在本目录。

## 固定审查对象

| 文件 | SHA-256 |
| --- | --- |
| [board_backend.py](board_backend.py) | `cc77c62bd69557eea0944ccfdc0280de400903df5df4658ad30347c78ee79629` |
| [prepare.py](prepare.py) | `8e33f772e9dfa885ea1d8717e71e316f553fe99d5b7b3e225590b867a468cb99` |
| [test_backend.py](test_backend.py) | `fe3fa1f4818955e5d192a6b42b1014cece0d02a49021674d1b69a0f818b5cff1` |
| [board-plan.draft.json](board-plan.draft.json) | `759b9e47763f0ea138280edfbebcfb1b5aac128f08b91bf21d5c32c43c301c1d` |
| [板端现场原始receipt](board-site-004.stdout) | `df2cfb5fa73148c2c19327553969a09ac816df883304827914fb2b1e9c69875e` |
| [有效unit/依赖原始receipt](board-units-002.stdout) | `da0022fbe74b444aca7778d4d16194e171b99b969f81351aea65afcee8475241` |

[现场摘要](site-receipt.actual.json)汇总允许公开的事实；原始命令argv/UTC/rc/stdout/stderr在`board-site-004.*`与`board-units-002.*`。collector sourceSHA分别为`3f24f8d7e8d57cb2531737ae2eeaae671829cf2c0128672f4f1d7e0824eb2643`与`2e5ec768db5a1290eb2350e66911dd0f170fbb592dd93d6036e925c5690ff12a`。旧source/plan完整副本和SHA已保存在[history-before005](history-before005)及[before-baseline005.json](before-baseline005.json)。004冻结目录未改。

## 005精确来源

默认`python3 -B prepare.py`已切到冻结005：195 regular=182 public+13 C6；1显式symlink；229项checksum恰覆盖全部regular（不把symlink假作普通文件）。同时核对原Android输入77项（76regular+1symlink）、工作树195regular和symlink字面/解析目标，最新rc=0且drift=[]。[原始结果](frozen005-dryrun-001.stdout)。

- 主APK：`63a89647ad58ac7203a059237228882f1f4a9fb264bf3c3880a8d59f6fd48cda`；测试APK：`844c38e047f468a8e84e0f7cd4ef91089e32283d7a98e9f962e563a13db252e4`。
- 005source清单：`32e1b436515ee1e42159883603922018c1739e0e9dd92dd445e2d64da4c72490`；public清单：`2ce4f5a266f80fcfd7cb8b3f1da07a6c23f854f18f668e1e84b80d2777381cf7`；source-symlinks：`d20cc8612a467d5d4da3fdafda01933d872535ef6a9d048f50c98da4fc9e8566`。
- RT与追加patch继承004/003不变；派生release manifest的C6来源字段现在引用005实际sourceSHA。
- 导航4/4与正式登录状态恢复属于main独立证据`independent/postselect-navigation-001/root-live-review.json`；其原总runner rc=1（前台短类名判断）明确保留，不能说整个runner通过。005来源独立核对是`independent/C6-current005/root-frozen-artifact-review.json`。本worker未运行App或复验这些现场行为。
- draft baseline状态为`ROOT_REVIEWED_005_PHASE_GATE_CLOSED`，没有设置backend要求的`MAIN_APPROVED_EXACT_BASELINE`，也没有提供任何phase批准。main完成backend/root审核及正式B/C结果后，再决定精确phase1/2/3 gate。

## 实测现场稳定性与RT-only边界

现场身份serial `f0f4bb9470d87104`、OSboot `cc2ae7fd-f426-4b7c-9c2a-5648bfd8cec3`、device `km3-test-17362708709642891524`。真实RT ExecStart为`/opt/km3/current/km3-rt-controller --config /etc/km3/device.json --require-config`，User/Group km3(999)，Restart on-failure/1s，TimeoutStop90s，无启停钩子。

RT与业务服务BindsTo/PartOf/BoundBy/ConsistsOf/PropagatesStopTo/StopPropagatedFrom均空；core仅After=RT。RT Wants=km3-can，故每次start前必须确认CAN仍active/exited且PID0，避免间接拉起。backend每个边界重复审核有效依赖、8个unit/dropin文件、公用trust、非RT PID+starttime+ELF及CAN TX。只允许`systemctl stop/start km3-rt-controller.service`，没有其他服务生命周期、enable、daemon-reload或reset-failed动作。

最新读取窗口为`2026-11-08T10:47:53.178683+00:00`至`2026-11-08T10:47:53.327303+00:00`。每个read_plain先后lstat核对mtime_ns、ctime_ns、inode、size、uid/gid/mode/xattrs；窗口末又对55个路径metadata、46个允许文件内容SHA完整重核，四服务PID/启动时间/ELF、OSboot、CAN TX均稳定。该结果只证明此有界读取窗口一致，不是联合原子快照或之后持续不变。执行前backend仍重新检查；config/current所有writer必须遵守共同独占锁和维护窗口。

## 完整release、精确配置与路径

| 项目 | expected before | planned after | rollback |
| --- | --- | --- | --- |
| current字面 | `releases/m5-framework-20261106` | `releases/c6-runtime001-20261108-005` | 原始字面，保留owner/group/mtime/xattrs |
| 原release | `/opt/km3/releases/m5-framework-20261106`，35 payload+manifest，44树项 | 原树不改；完整复制到`/opt/km3/releases/c6-runtime001-20261108-005` | 不覆盖/删除原树 |
| RT | SHA`27461df8b4c35e4a6ee75bea400fc8e14585f5e6c0e02b87f13e2ab6af9a045a`，963080bytes | SHA`3d2d5d3767b2bafeac540ecbda2d2a593f504e00b7f3b76603c4402a32c465cf`，963728bytes | 原current指向后确认原RT ELF |
| manifest | SHA`ed40808a55289c283add72ce89ef8f7523bec8cb15fe2c94dc741e33981bd5d0` | SHA`fb203367aff1d4337770f8a7d9307651199a6ade72e88a78574d301ff1682e0d`，36327bytes | 原manifest一直保留在原release |
| 实际config | `/etc/km3/device.json`，4246bytes，SHA`054564a1c8e6799457e0039ce7c950d4cb37dcb6f35573aaa53476dd90120503`，root:km3 0640 | 原JSON完整对象恰加固定实例；4626bytes，SHA`a812b8363940074888a697b7aeddadab1266f06c748db4a63ca16e1b1af08c28` | 使用板端原始备份字节恢复原SHA/metadata；绝不使用release内模板 |
| public stage | 拟建且现场不存在 | `/opt/km3/.c6-runtime001-20261108-005`，root:km3 0750；candidate-device.json root:km3 0640 | 保留待main审查，不扩大自动清理 |
| 私密backup | 拟建且现场不存在 | `/data/km3/c6-runtime001-20261108-005` root:root 0700；original-config.bin 0600；journal.json与commands.jsonl 0600 | 只在此处保存原始config，未下载/公开config全文 |
| incoming | 拟建且现场不存在 | `/opt/km3/.c6-runtime001-input-005`，main单独批准上传后root:root 0700，放精确RT+两源码+plan+gate | 当前未创建/上传；清理由main后续明确授权 |
| trust | `/etc/km3/authorized_users.json`，SHA`c04b2266d5160f46c63151dfa713ea36d36efa6bc0bd5ea1f9d1f4885254c00b`，1公钥 | 全程只读guard | 绝不回退/重写新信任 |

候选config SHA在板上只用内存复制实际配置、追加固定实例并序列化得到，没有写文件、没有输出原文。完整new_tree每个文件/目录metadata与expected SHA已固化在draft，除RT与派生manifest之外逐项相同。原release设备模板device.json也按原样复制，不导入实际config。复制拒绝缺项、链接/硬链接/特殊文件/跨fs、敏感路径或并发枚举变化，在读payload前先分类。

## 具体命令与phase gate

`python3 -B board_backend.py`默认只打印本地draft计划，rc=0且没有SSH/远端写入。脚本本身没有SSH/upload能力。

main若后续决定执行，需先另发准确incoming上传gate。然后在板上调用已批准的backend，分别使用activate与restore两个phase，提供exact backend sourceSHA、final planSHA、phase-gate文件SHA和不超过10分钟的UTC有效窗口；[phase模板](phase-gate.template.json)当前全为false/null，不构成批准。main改变draft baseline批准状态后必须重算planSHA，不能复用本页draftSHA冒充最终批准。

activate先做全部只读guard，再完整复制/私密原字节备份；对可信候选执行`ldd`及`runuser --user km3 --group km3 -- <newRT> --config <candidate> --require-config --validate-config-only`，这些真实ELF命令当前均未运行。通过后仅stop RT，确认PID退出，按单独提交点切config和current，再仅start RT并确认稳定PID/候选ELF/NRestarts0。自动rollback的原RT恢复也须在phase gate中明确批准。

restore在main审完phase2在线证据后另获精确gate，仅接受完整成功phase2私密journal。先确认config/current仍属于本事务和新增对象恰匹配，再仅stop RT，先恢复原current，再恢复原config字节，最后仅start RT及原ELF。名义路径总两次RT重启；失败回退可能额外RT启停，仍仅软件mock内部Stop。

phase1/2/3在线要求继续按[三阶段方案](PLAN.md)执行：原两target在线新鲜，无c6；新RT boot更新、c6_probe/mock/available/VALIDITY_VALID、新鲜且seq/采样推进、有效模拟反馈和C6页出现；恢复后两原target持续在线而c6 target/导航消失。绝不发送C6控制命令，不能用掉线或密码页作阴性。

## 审查缺口修复与实际backend验证

[actual-backend-tests-007](actual-backend-tests-007.stderr) 27/27 rc=0；共享文件事务[shared-file-tests-010](shared-file-tests-010.stderr)13/13 rc=0；默认backend [dryrun-003](backend-default-dryrun-003.command.json) rc=0。原始stdout保留实际临时文件事务、命令runner每argv/rc以及预期失败，旧检查/旧SHA均保留。

- rename前冻结临时inode完整identity；rename成功后fsync或identity读取失败携CommittedMutation回传，先登记owned/changed再回退；恢复自身同样只认自身inode，不盲重复rename。
- activation-error journal写入失败不跳过rollback；回退诊断与命令日志为尽力写；持续stdout BrokenPipe不影响命令确认、文件恢复或RT恢复。
- 实际Backend/Ops路径故障注入包括forward/restore的config/link目录fsync与postrename身份读取、journal目录fsync与持续文件fsync、持续stdout BrokenPipe、stop传播、依赖缺失、并发config/current/trust与敏感新路径。
- 所有测试只用隔离临时文件系统+模拟进程runner。没有把fake service、fake ldd或fake validator作为板端执行证据。所有临时fixture已清理，无常驻进程，保留本目录证据；不commit/push。

运行时model/effort/input_tokens均unknown；父派工resume时43K是估计，非当前实测usage。等待main独立root审核与正式业务结果后给具体在线gate。
