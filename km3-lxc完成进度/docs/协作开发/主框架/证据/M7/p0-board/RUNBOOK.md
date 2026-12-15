# P0 板端部署预案（HOLD，尚未执行）

本目录只完成只读预检、开发机脚本准备和本地模拟。**未向板上写任何文件、未预约 timer、未构建或部署、未操作 ADB/服务器。** 只有主会话完整矩阵放行后才能执行下列写操作。保留脚本内容供主会话独立审查；外部暂存目录为 `/home/zakiu/km3-artifacts/M7/board-field/`，脚本与 SHA256 见 [staging-sha256.json](staging-sha256.json)。

## 已读事实

[readonly-preflight.log](readonly-preflight.log) 的 SSH 和所有读取命令 rc=0（2026-11-09 12:06 UTC）：

- SBC3588，serial `f0f4bb9470d87104`，boot `cc2ae7fd-f426-4b7c-9c2a-5648bfd8cec3`，回程 SSH 为 eth0。
- `/mnt/ssd` 为 `/dev/nvme0n1p1` ext4 rw，`/data` 为同盘 `[/km3-data]` bind rw；部署工具的 `--data-source` 用 `/mnt/ssd`。
- current 为 `releases/rt-report-time-baseline-008-20261108`。四单元 enabled/active，CAN 单元 exited；CAN0/1 DOWN、TX packets=0。wlan0 无 IPv4，默认路由仅 eth0。eth1 双地址保留。
- core 仍监听 192.168.144.10:8888；无 A peer，这是修改前既有情况，不能据此声称 App 新鲜。
- 公开配置 SHA256 `5f616957c0230bcfbf4b3ada3838bea1e0beed417c68b1c46ab52ecbdafd7b7a`。SYNC=false，data_root=/data/km3，replay_state_file=/data/km3/state/replay.json，RT CPU4–7/FIFO目标90，边界CPU0–3；仅 mock 实例。
- estop_latch_file 未配置，派生路径 `/data/km3/state/estop-latch.json` 不存在。**不 seed、不初始化、不清除锁存。** 主会话核对新 `EstopLatch::Open` 对缺失/无效文件会先 StopAll、再持久化 `missing_or_invalid_state` 并以 ESTOP 启动；首启必须实测确认这一点，不能假设为 MOCK。
- /data/km3 为 km3:km3 0750；state 已 km3:km3 0700；replay 已0600。保持这些现场值。logs 目前 root:km3 0750，由已审查部署事务迁移为 km3:km3 0700，并预创建所有四单元日志为 km3:km3 0640；无需 wholesale chmod data_root。
- /opt、/opt/km3、/opt/km3/releases 都 root:root 0755，满足不可变 release 的父链要求。

只采集白名单公开字段和状态路径元数据；不读取私钥、密码、WiFi profile 或信任文件。

## 已冻结本地包（无需重建或重新打包）

最终构建目录为 `/home/zakiu/km3/build-arm64`，采用主会话已核验的 `p0-device/arm64-final-SHA256SUMS`。`build-board-deploy-arm64` 中的旧文件不可使用；[local-build-inventory.json](local-build-inventory.json) 仅记录最初发现的过期目录。

已通过现有 `package(build_arm64, 'm7-p0-20261109', source_identity(), ...)` 打包，并用 `unpack` 独立核对，rc=0；四 ELF 打包前后、根清单、包内 manifest 完全一致，源码身份前后相同。没有重新配置或重建四 ELF，已有速度库和别名链完整，也没有构建速度库。详见 [package-summary.json](package-summary.json)。

- 包：`/home/zakiu/km3-artifacts/M7/board-field/package.tar.gz`，2258356 bytes。
- 包 SHA256：`54e0f08a94483aad9a56438b6f11409de37688ea9de0bbba553eae6e25fba4d3`。
- 源码身份 SHA256：`c2d64768004c09683a9c5394bb37acb8fda79201293d1d1ef09e2c446651e343`。
- core：`5e04ab2531886fefd0ad3b3080af958e166927c7eb8272ccea3f257fa7fb4a51`。
- RT：`6c404ba46fe6821dd343d16d0adb2cd5b4d562ddff0a71a70b23d92491c9ab01`。
- video：`701aae44014b7bf8a32bee9bbbe39b919e289d7a16f4b67c3d5044b5f5735222`。
- clear：`ac8abf77ee3c9aa0ca448198ef69a43513533df3e9feff8fef22dc8e1dc0a8c7`。

部署前再次核对这些值；如果源码或包改变，停止并交主会话审查，不能自动换包。主会话尚未对现场写操作 GO，因此以下命令仍是待执行预案。

## 严格 SSH 与只读工具检查

后续 Python 片段共享以下连接变量；不会读取私钥内容或更改 known-hosts：

```python
import json, shlex, subprocess
from pathlib import Path
stage = Path('/home/zakiu/km3-artifacts/M7/board-field')
version = 'm7-p0-20261109'
serial = 'f0f4bb9470d87104'
boot = 'cc2ae7fd-f426-4b7c-9c2a-5648bfd8cec3'
ssh = ['ssh', '-o', 'BatchMode=yes', '-o', 'StrictHostKeyChecking=yes',
       '-o', 'UserKnownHostsFile=/home/zakiu/km3/docs/协作开发/主框架/证据/M6/B4-live-prep-015/root-known-hosts-001',
       '-o', 'ConnectTimeout=10', 'root@192.168.0.246']
remote_source = Path('/home/zakiu/km3/tools/deploy_board_remote.py').read_text()
def call_remote(flags, data=b''):
    argv = ssh + [shlex.join(['python3', '-c', remote_source, *flags])]
    result = subprocess.run(argv, input=data, capture_output=True, timeout=600)
    print('ARGV', argv[:len(ssh)], 'REMOTE_FLAGS', flags, 'RC', result.returncode)
    print(result.stdout.decode()); print(result.stderr.decode())
    assert result.returncode == 0
    return json.loads(result.stdout)
status = call_remote(['--data-source', '/mnt/ssd', '--activate', '--preserve-can-state'])
assert status['ready'] and status['serial'] == serial and status['boot_id'] == boot
```

若身份、旧 current、配置 SHA、CAN DOWN/TX0 或 CAN active/exited 任一变动，停止部署并重新只读取证；不得通过跳过守卫继续。

## 预约回滚（主会话 GO 后的第一个准备写操作）

审查 [prepare_rollback.py](prepare_rollback.py) 和 [rollback.py](rollback.py)。prepare 脚本内嵌的 rollback 内容与单独文件一致；仅在板上 root0700 新目录备份三个目标 unit、uid/gid/mode/hash、原启用状态、current 和日志 inode/权限。config 只核对 SHA，不改或转移；不读取 replay/latch 内容，不碰 CAN unit、网络或信任。

```python
prepare_flags = ['--version', version, '--expected-serial', serial, '--expected-boot-id', boot,
                 '--expected-current', 'releases/rt-report-time-baseline-008-20261108',
                 '--expected-config-sha256', '5f616957c0230bcfbf4b3ada3838bea1e0beed417c68b1c46ab52ecbdafd7b7a',
                 '--timeout-seconds', '1200']
result = subprocess.run(ssh + [shlex.join(['python3', '-', *prepare_flags])],
                        input=(stage / 'prepare_rollback.py').read_bytes(), capture_output=True, timeout=120)
print('PREPARE_RC', result.returncode); print(result.stdout.decode()); print(result.stderr.decode())
assert result.returncode == 0
```

必须从原始输出确认 `systemd-run` rc=0、timer `active` 和 SubState `waiting`，不能只相信本地脚本返回。timer 名为 `km3-m7-p0-rollback-m7-p0-20261109.timer`，板端目录为 `/data/km3-m7-p0-rollback-m7-p0-20261109`（版本名变化时同步变化）。prepare 失败时不能部署；它不会停止服务或更改 current。

## 安装冻结包

仅当已复核包 SHA 与源码冻结清单匹配、回滚 timer 已排队确认后：

```python
import hashlib
blob = (stage / 'package.tar.gz').read_bytes()
package_sha = hashlib.sha256(blob).hexdigest()
assert package_sha == '54e0f08a94483aad9a56438b6f11409de37688ea9de0bbba553eae6e25fba4d3'
import sys
sys.path.insert(0, '/home/zakiu/km3/tools')
from deploy_board import source_identity
assert source_identity()['source_sha256'] == 'c2d64768004c09683a9c5394bb37acb8fda79201293d1d1ef09e2c446651e343'
result = call_remote(['--data-source', '/mnt/ssd', '--apply', '--activate', '--preserve-can-state',
                      '--package-sha256', package_sha, '--device-id', '',
                      '--expected-serial', serial, '--expected-boot-id', boot], blob)
assert result['exit_code'] == 0 and result['preserve_can_state'] is True
```

既有事务仅停止/替换/启用/启动 RT/core/video；已 active/exited 的 CAN unit 不变。新 release 全部代码和依赖 root 所有、目录0755、文件不可组/其他人写。日志准备先于 unit start；不直接调用 setup_can 正常模式。不覆盖设备配置、映射、信任、state 或网络。

## 首启和验收检查

主会话用独立新 SSH 会话核对：新 current 与四 ELF SHA 完全匹配；三业务服务 active/enabled，CAN unit 仍 active/exited；CAN0/1 DOWN/TX0，SYNC=false；日志 owner/mode 与准备不变量一致；RT 线程 FIFO90、CPU4–7；锁存文件须存在，公开字段 state=latched、reason 含 missing_or_invalid_state，软件模式为 ESTOP。**未观察到首启持久锁存就不得继续普通命令或清除。**

不手动初始化 replay/latch，不通过重启旧 RT 清除，不改站点值。新二进制默认派生 `/data/km3/state/estop-latch.json`；无需修改现场配置，若未来确需显式配置也只能以现场 data_root 派生并保留已有值，属于另一次受保护变更。

日志维护如需验收，只能在新 release 已验证不可变、logs 私有并且四日志已正确属主后调用 `python3 /opt/km3/current/setup_can.py --config /etc/km3/device.json --maintain-log-only`；该模式只做文件维护，不做 CAN 配置，绝不能遗漏 `--maintain-log-only`。该调用也属于 GO 后操作，本轮准备未执行。

P0-1/P0-4 的 App/服务器场景、签名急停、两次 RT 重启、最后使用 `/opt/km3/current/km3-clear-estop-latch --config /etc/km3/device.json` 的正式 root 审计清除由主会话另行协调；本子任务不执行 ADB、服务器动作或清除。App 异常仍按任务红线处理，不清数据/重装。

## 回滚行为与取消预约

自动 timer 或主会话手动执行同一板上 `rollback.py <板上目录>`：先停止三个业务并核验 inactive/failed；若 stop 失败则报告 partial，保留当前 payload，不冒险换回旧 RT。确认停止后，原子恢复三 unit、原 current、日志原 inode 的权限和启用状态，daemon-reload；**永不 start/restart 旧 RT/core/video，永不操作 CAN 或恢复/删除 state。** 日志已旋转导致 inode 改变时保留内容、记录 partial。遗留 RT 不支持持久锁存，因此安全停机比“旧版本恢复 MOCK”优先。

仅主会话确认部署本身实机检查成功后取消计时器，并保留所有 raw rc/输出：

```python
timer = 'km3-m7-p0-rollback-' + version + '.timer'
for flags in [['systemctl', 'stop', timer], ['systemctl', 'is-active', timer],
              ['systemctl', 'list-timers', '--all', '--no-pager', timer]]:
    r = subprocess.run(ssh + [shlex.join(flags)], capture_output=True, text=True, timeout=45)
    print('ARGV', flags, 'RC', r.returncode, 'STDOUT', r.stdout, 'STDERR', r.stderr)
    # stop应rc0；is-active应inactive/rc3(或已释放rc4)，list-timers应0条。
```

未确认成功时不取消。SSH 失联保留预约并按任务十分钟规则停板端操作；不触碰 G30 网络或询问现场用户。rollback 后三业务安全停止是有意状态，不能当作最终“四服务 active”交付；待下一次新版本成功和正式审计清除完成。

## 本地脚本校验与限制

[local-rollback-check.log](local-rollback-check.log)：`python3 /home/zakiu/km3-artifacts/M7/board-field/check_rollback_locally.py` rc=0，两个隔离文件系统/子进程模拟：正常 safe-stop 恢复及 stop-failure 不换 payload。证明恢复旧 unit/current/日志权限、永不启动旧业务/CAN、保持新 replay/latch；模拟只在临时目录，root 身份守卫在此按本机属主仿真，不构成真实 root/板端验收。临时目录已自动清理。脚本语法 compile 通过，**尚未在真实板端运行、未验证真实 timer 调度或部署回滚**。
