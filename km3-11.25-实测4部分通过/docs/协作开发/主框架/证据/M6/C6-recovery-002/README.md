# C6 recovery 002 / exact binding 007

007 phase2已由root停止，不能计为通过。按新fresh gate，restore007于2026-11-08 14:01:03.196802Z至14:01:04.660369Z单次执行rc0、stderr 0B。回执`restore007-001.*`。原RT PID7281/starttime4655704连续两次精确匹配原release路径及原ELF，NRestarts0；原始config bytes/current literal最终断言及protected/nonRT/CAN0守卫通过。最后事件`original-runtime-restored-await-phase3-evidence`，online acceptance仍PENDING。没有额外SSH预检、ADB、重试或清理；旧release/stage/backup及所有历史证据保留。

007已于2026-11-08 13:23:27.685910Z至13:23:29.920515Z按root新gate单次激活，rc0、stderr 0B。原始回执`activate007-001.*`。ldd、validate-only、仅RT stop/start均rc0；RT7133/starttime4430227连续两次精确匹配007实际路径及候选ELF，NRestarts0；core5803/video2221/CAN active-exited与protected/CAN守卫保持。此次未观察到wrong-path过渡。最后事件`candidate-running-await-phase2-evidence`，`online_acceptance=PENDING`。候选保持运行，未restore，epoch交root采集。

本目录是007修正与精确绑定的可审阅包。完成一次strict SSH只读采集后，root独立审阅并明确授权仅上传四文件；上传于2026-11-08 13:18:01.296725Z至13:18:01.920135Z执行一次，rc0，结果`INCOMING_FOUR_FILES_VERIFIED_NO_ACTIVATION`，stderr 0B。原始回执见`upload007-001.{command.json,stdout,stderr}`。初始包未授权执行；之后root另行明确授权并完成下述一次集成激活，observer仍未执行。前述只读采集为12:55:52.610690Z至12:55:53.215766Z，rc0，见`board-preflight007-001.*`。

006已确认发生的事实：首轮active/running后，旧`Site.process()`以`unexpected executable path`拒绝；该轮没有实际exe诊断。systemd Type=simple的fork→exec窗口只是原因假设。本目录真实主机进程测试说明这类窗口能够被观察和正确等待，不能证明006当时实际遇到该窗口。006激活失败并完成原运行态回滚，不能计作phase2通过。

`board_backend.py`仅改`Ops.health`及默认007计划文件名。健康检查在8秒观察deadline内逐轮执行原protected/nonRT/CAN守卫；精确匹配current解析出的RT路径、已批准ELF hash、active/running，同一PID/starttime连续两次才接受。路径未精确匹配的诊断只公开路径SHA256；精确预期路径可公开。先未读到进程身份可以重试；一旦读到身份，PID/starttime替换、进程消失或NRestarts非零即拒绝。实际单次systemctl调用仍使用原timeout，8秒不是将正在等待的systemctl强行中断的硬实时保证。

`Site.process()`、stop对未知ELF的拒绝、FileTransaction与receiver执行算法均保持原逻辑。永久wrong path/ELF不会被接受；健康失败进入既有rollback。若真实进程永久处于未知ELF，原stop保护可能拒绝停止，仍须root调查，不能宣称该异常必然完整自动恢复。本地完整rollback用例验证已知candidate进程在健康检查失败后按既有事务恢复原config/current/RT，并记录`original-runtime-restored-await-phase3-evidence`。

`prepare.py`唯一差异是本目录比binding006浅一级，工作区定位`parents[7]`改为`parents[6]`。此变更仅修复本地默认冻结源校验路径，不改变事务算法。差异见四个`*.py.diff`。旧C6-runtime-001及binding006的已存在证据按`preserved006-pins.json`逐字节复核；旧板端四文件没有写入或删除。

只读receipt确认serial/OSboot精确匹配；config SHA为`054564a1c8e6799457e0039ce7c950d4cb37dcb6f35573aaa53476dd90120503`，current为`releases/m5-framework-20261106`；RT PID6891/starttime4219120/原ELF27461df8…；core5803/video2221/CAN active-exited保持原身份；9个protected文件、44个原release树条目、四unit生效属性/传播/limits、deploy lock metadata以及CAN0/1 TX0均有记录。55个路径metadata、46个allowlisted文件hash及服务身份在同一有限区间内复核稳定；这不是之后时刻稳定性的证明。

最终本地验证：

- `python3 -B docs/协作开发/主框架/证据/M6/C6-recovery-002/run_local_checks.py suite --epoch final001`：rc0，60 tests，包含27 backend、13 shared、9 receiver、11 health。新增health含真实主机延迟exec和退出、wrong path脱敏、永久wrong ELF、PID/starttime/NRestarts、protected/nonRT/CAN和失败rollback。
- 同脚本`bindings --epoch final001`：rc0，6 tests；`wrapper --epoch final001`：rc0，3 checks。
- 同脚本`defaults --epoch final001`：5项均rc0；本地prepare核对235 checksum、195 regular/182 public、76+1 Android inputs、1 symlink，当前源drift=[]；backend activate/restore及uploader默认只打印关闭的计划；build重建与最终plan逐字节相同。

每项确切argv、起止UTC、rc、duration和源SHA见`*-final001-*.command.json`，原始stdout/stderr同前缀。早期health/receiver测试各一项测试断言错误及修复后的结果均保留。`freeze007.json`给出最终文件SHA与验证/待办清单。运行模型/effort及input usage未暴露，均记录unknown。

最终四文件packet是`incoming-upload007.packet.json`，target `/opt/km3/.c6-runtime001-input-007`。新clone为`/opt/km3/releases/c6-runtime001-20261108-007`，public stage为`/opt/km3/.c6-runtime001-20261108-007`，private backup为`/data/km3/c6-runtime001-20261108-007`。只读预检时这些新路径均不存在。冻结006 RT保持`3d2d5d3767b2bafeac540ecbda2d2a593f504e00b7f3b76603c4402a32c465cf`，没有重建。带`pre-pathfix`的本地旧packet只作过程证据，任何最终pin/gate均不引用它。

upload/activate/restore模板分别绑定新source/plan/packet，reference/UTC为空且prerequisite为false，均不是授权。activate wrapper使用新`activate007-001.gate.json`的O_EXCL一次性路径；target已存在、旧packet、缺gate或源漂移均拒绝。不重试、不清旧stage、不新增stage/resume入口。

下一步由root独立采集恢复后的metadata/runtime epoch及phase3在线/UI证据。新增`restore007_wrapper.py`及`restore007-wrapper.local-plan.json`仅为本地恢复准备；restore wrapper的3项隔离检查rc0，尚待root独立审阅与实际phase2后fresh restore gate。真实phase2/3 UI尚未运行。临时本地主机进程已terminate/reap，测试fixture已清理；所有板端旧stage与证据保留；没有commit/push。
