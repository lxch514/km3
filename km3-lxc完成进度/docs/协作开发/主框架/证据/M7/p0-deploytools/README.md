# M7 P0 本地部署工具支持

仅修改 `tools/deploy_board.py`、`tools/deploy_board_remote.py`、`tools/tests/test_deploy_board.py`。未连接 SSH/ADB，未部署、交叉构建、操作真实 systemd/CAN、修改设备源码或持久状态。

## 可审查差异与归属

- 三个原文件完整 `.before` 副本与 [before-sha256.json](before-sha256.json) 在本目录；[changes.diff](changes.diff) 为实测完整前后差异，[after-sha256.json](after-sha256.json) 记录最终源码 SHA256。
- 三个文件属于父会话认定的 M0 混合文件；本次保留历史代码和测试，不提交整个文件，后续提交清单须列出部署依赖与人工拆分待办。没有 commit/push。
- CLI 新选项 `--preserve-can-state` 必须与 `--activate` 同用，check/apply 均透传。默认仍只读；未指定新模式时保留原四服务正常升级/回滚流程。

## 行为

- 显式模式要求全部 CAN DOWN、TX0，km3-can active/exited；对 km3-can 不备份、替换、启用、禁用、停止、启动或重启。在旧业务停止、切换前、新业务启动后比对 CAN/服务状态。km3-rt-controller 的既有 Wants 依赖要求 CAN 始终保持已激活；现场仍需父会话检查并控制并发操作。
- 日志目录改为 km3 用户/组、0700。现有日志正文不改，目录/文件原 uid/gid/mode 在修改前写入 journal 的 `log_metadata_before`，失败按原 inode 精确恢复。没有 wholesale chmod data_root，也没有改状态目录或文件。
- `km3-clear-estop-latch` 纳入必需构建目标、包、manifest、AArch64/执行模式校验；整个新 release 的所有代码、可执行程序、共享库、Python 脚本及目录从创建起始终由管理员所有，目录0755，文件使用包内声明且不可组/其他人写的模式；没有任何短暂业务属主阶段。父目录必须由管理员控制且不可组/其他人写（板上管理员 euid=0）。兼容既有 M6 release 尚无该 helper；不会假设旧 RT 支持锁存。
- M7 模式失败后恢复旧 current/单元/日志元数据和服务原启用状态，但抑制所有旧 RT/core/video 的重新启动，避免间接拉起忽略持久锁存的旧 RT。正常停机成功后这些业务保持停止，故报告 `rollback_safe_stop` 和 `partial`；若 stop 本身失败，必须依 `rollback_observed` 核对，绝不声称已停止。CAN 不在恢复动作内。
- replay/latch 及新版本运行时写入的锁存永不回退、删除或自动清除。现有缺失 replay 初始化策略未改，P1 再处理；本次已存在 state 的测试确保没有初始化调用。

## 父会话外部自动回滚

自动预约由父会话在真实部署前执行，本地工具本身未预约计时器。外部回滚应停止三个业务服务，使用 journal 的 `previous`、`backup`、`backup_metadata`、`log_metadata_before` 恢复旧链接/单元/元数据，再 daemon-reload，保留旧 RT/core/video 停止，不启动或重启 CAN，不恢复或清除 replay/latch。不得把旧 binary 的 MOCK 启动当作保留锁存。

## 验证

- [tests-final.log](tests-final.log)：`python3 -m unittest discover -s tools/tests -p test_deploy_board.py -v`，51/51，rc=0（原45；新增6）。新增覆盖旧 release 升级、CAN 不变/非法状态拒绝、root helper 元数据/缺失和模式拒绝、日志权限回滚、启动后新锁存保留、stop 失败 partial、不重启旧 RT，以及只读 CLI 透传。
- [provision-regression.log](provision-regression.log)：`python3 -m unittest discover -s tools/tests -p test_board_provision.py -v`，16/16，rc=0。未改该测试文件。
- [tests-initial.log](tests-initial.log) 保留首轮失败 rc=1：本机 umask 使新目录带组写，新增 root helper 父目录守卫拒绝；工具现在显式创建 0755，fixture 的模拟 /opt 显式 0755。随后 [tests-retry.log](tests-retry.log) 45/45 rc=0，[tests-preserve-can.log](tests-preserve-can.log) 50/50 rc=0。
- 历史断言保留，原 logs=0750 的断言按本轮授权改为0700；未减少测试或关闭守卫。单元测试的临时 board 文件系统自动清理，证据和 before 副本有意保留。

仍待父会话独立审查、完整矩阵、arm64 交叉构建、预约回滚、部署和实机验收；本报告不声称已验证这些步骤。


## 独立审查后的 root 入口修复

- 根因：初稿曾先把 stage 内文件 chown 业务用户，再把清除工具收回 root，存在短暂业务可写窗口。现已完全删除业务 payload chown；数据和日志的业务属主不变，旧 release 不做任何权限迁移。
- 包校验额外拒绝任何代码/共享库/脚本的 group/other write 模式。root 清除程序的传递依赖和父目录同样保持不可由业务用户修改。
- [tests-immutable-release.log](tests-immutable-release.log)：最新部署测试54/54，rc=0（保留51项，新增3项）。安全 spy 以独立 uid999 代表业务账号，拦截每次chown并检查全部release，证明没有先业务后root的阶段；恶意可写库/脚本包拒绝；缺失CAN日志在任何服务start前已准备为业务账号0640/private0700目录，真实 `--maintain-log-only` 执行通过，同时禁止CAN计划、接口检查及任何子进程。
- [provision-immutable-regression.log](provision-immutable-regression.log) 记录最终置备回归。
- `after-sha256.json` 和 `changes.diff` 已按本次最终源刷新，`.before` 仍为任务开始时实测副本。没有删除原51个测试或断言，没有现场操作。
