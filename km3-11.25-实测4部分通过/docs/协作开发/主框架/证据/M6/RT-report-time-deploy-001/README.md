# Fixed report-time RT baseline / 008

本地精确部署包已准备，实际 APPLY 尚未授权或执行。仅完成一次 root 明确授权的 strict SSH 只读采集，未上传、执行 ELF/ldd/observer、操作服务、修改板端配置/current 或使用 ADB。旧006/007源码、证据、板端目录保留。

此步骤先建立修复 report 时间的非C6 baseline，保持原2个 software mock。未来 C6 leaf 实验需要另行绑定；本包不把公共 runtime 修复混入 C6 leaf 通过证据。

## 精确输入与来源

- Baseline ELF：`/tmp/km3-mainframework-release-artifacts/m6-c6-008/km3-rt-controller-baseline`，963080B，SHA `cd8d63581e65a4f5f2c30ea4e050b75d81b76ec3b86837387e95311d46edaf32`。
- Baseline 103 源：`rt-builds/baseline/build-source-manifest.json`，SHA `fd6acca045c254bffae218760c6ee7daf4cef268156d1b7b41a542fa46f0e9da`；对应 frozen source root `rt-builds/baseline/sources`。全部103独立核对，provenance同时约束baseline ELF/size/103及无C6注册符号。
- Build provenance：`rt-builds/pair-provenance.json`，SHA `860b8e11daff2d5c34cdcd731b119bead6331c320c1aba9b823128edf005459f`。
- Global 195 / public182：source SHA `a3d25e4be08e0cc8c2a7b79610608b12b13301198ff566221e8fa2caa4ef1019`，public SHA `48e654af076141623a60728ff5d1bcc1cc0c38eeb62b3ceb04f966f8b18729cb`。473 checksum SHA `ed7f0c08ada624cb154d634f6d76732a460afe33d3ef68f42626b0c6af895a22`。

Global195不是baseline103的超集：两者80个共有文件字节一致，另外23个既有mock_thruster/mock_climber/PMP4010来源完整列入独立103清单和frozen snapshots，并受473 checksum覆盖。准确清单见`artifact-audit008-002.stdout`或最终audit回执。早期错误的“103必须是195子集”假设导致audit rc1，保留在`artifact-audit008-001.*`；修正为核对两个明确范围的交集及各自完整清单，没有忽略源漂移。补充测试源单列在global freeze的supplementary范围。195不能称为全部RT编译输入的证明。

## 本地实现边界

`release_fs.py`精确提取007已测的identity/tree/clone_release/atomic_link等定义；没有atomic_file、append_instance或FileTransaction。`runtime_ops.py`精确保留Site/ProcessRunner、protect/stop/start和174版本health，仅省略C6 candidate config validator及checkpoint。AST一致性检查覆盖这些定义。

`baseline_update.py`只变更完整新release中的RT+派生manifest，以及受控current link。原`/etc/km3/device.json`全程只读，以原raw bytes和完整identity共同守卫；不创建candidate config，不写配置，也不把配置内容备份到private目录。原release的其他payload字节、权限、owner、mtime、xattrs均严格继承并复核。

原clone函数生成的临时`c6_runtime_001`仅存在未激活的新clone中。原manifest若已有此键则拒绝；clone完成并核对后，移除该临时键、增加真实`rt_report_time_baseline_001`来源，重新核对独立expected tree。新字段明确RT取自fixed baseline103，原其他source/build metadata只描述父release继承部分。原manifest bytes/hash及完整父release保持不变。任何临时manifest都不会成为current。

顺序：source audit → full clone/RT替换/最终manifest核对 → ldd → 使用**原配置**的`--validate-config-only` → root-private0700 current-target/metadata备份与provenance/journal0600 → 仅RT stop → owned atomic current switch → 仅RT start → 原8秒观察deadline、同PID/starttime/精确路径和ELF连续2样本health → config/protected/nonRT/CAN守卫。单次systemctl仍使用继承的有限timeout；8秒不是中断正在等待systemctl的硬实时保证。

stop后的错误按既有保护停止不确定candidate，且只在current inode仍属本次事务时恢复原raw target，再守卫原配置/受保护状态并启动原RT。postrename fsync/readback错误携带预先记录的owned identity；诊断失败不能阻断rollback。若config、nonRT、CAN或current被其他writer改变，保留外部变化，必要时保持RT停止；未知实际ELF的stop拒绝保护同样保留，不能宣称任何外部破坏都能自动完整恢复。

## 精确只读 receipt 与新路径

`board-preflight008-001.command.json`记录2026-11-08 15:03:40.049019Z至15:03:40.645309Z的唯一strict SSH只读采集，rc0，collector SHA `cfbd907d607c64a527306b44bc0840892ca922bb8aba47f682ccbdee733fd1cc`。55 metadata/46 hash、四unit/PID/starttime/ELF、serial/OSboot、CAN0稳定；原RT7281/start4655704/ELF27461df8…；config054564…，current inode36989指向原release；core5803/video2221/CAN active-exited保持，三项新destination均不存在。

`board-plan.baseline008.json`从该实际receipt生成，未替换旧计划PID绕过guard。原始metadata、protected9文件、完整44项release tree、effective unit属性和deploy lock metadata均进入计划。root独立008 artifact review SHA `c89d75f21f99bf7176e4fd9463085e8df78bead2ab47b3d665274b810beb1fd6`被绑定。

新incoming `/opt/km3/.rt-report-time-baseline-input-008`；new release `/opt/km3/releases/rt-report-time-baseline-008-20261108`；private journal `/data/km3/rt-report-time-baseline-008-20261108`。旧006/007路径不复用、不清理。

## 一次合并 APPLY

`apply_local.py`默认只打印关闭的精确计划。`baseline008-apply.packet.json`含固定5个flat文件：baseline ELF、baseline_update.py、release_fs.py、runtime_ops.py、实际plan。`apply_remote.py`复用旧receiver的parse/identity/process/guard/receive算法（只改五文件诊断文案），O_EXCL接收root0700/0600 → 前后原态守卫/五hash复核 → O_EXCL0600一次gate → 原backend authorizer → 单次exec。receiver释放同一deploy lock后，backend重新取得该锁，并在clone/stop前重验原态；root exclusive writer窗口贯穿整个调用。不需要上传后另做root往返，没有自动重试、覆盖或清理。

`apply008-phase-gate.template.json`不是授权：reference、UTC为空，combined许可及六项先决条件全false。真实root gate必须同时绑定plan/backend/packet/remote source/local runner，给出<=600秒有效窗口和fresh pending=0等证据。最终hash见`review-pins008.json`。实际调用日志必须用新的unused prefix；SSH超时只报告状态不确定，不自动重试。

## 验证与尚缺证据

`python3 -B docs/协作开发/主框架/证据/M6/RT-report-time-deploy-001/run_local_checks.py --epoch final002`全部7项rc0：27 local tests、完整source/artifact/473审计、pending及实际plan的backend dry-run、combined local/remote默认dry-run、pending plan-builder。原始argv/UTC/rc/duration/source SHA及stdout/stderr保存在`local-final002-*`。测试使用真实tempfs和fake process boundary；没有执行真实ELF或板端服务。覆盖commit/fsync/readback ownership、持久journal/stdout失败、start/health失败rollback、config/nonRT/CAN漂移、current竞态、receiver五pin/权限/无覆盖、单次intercepted exec与gate复用拒绝，以及真实authorizer对精确008 source/plan的纯本地合成gate核验。

早期wrapper测试因测试进程不是root、mock未覆盖geteuid而失败，修正本地root metadata mock后通过；保留`local-tests002.*`。helper/guard/health AST一致性和config identity/bytes不变均有断言。临时fixture已清理；旧stage/release及新过程证据保留；没有commit/push。模型、effort、实际input usage未暴露，记录unknown，未递归委派。

待root独立审阅source/packet/plan并授权真正的单次合并APPLY。baseline运行后的新epoch、软件2/报文时间关系/在线样本，以及之后C6 phase1/2/3均未由本工具验证；不能计作已通过。
