# P0-4 实机验收准备（当前 HOLD）

本轮仅完成新的只读板端基线；没有预约计时器、重启 RT、运行拒绝测试或清除工具。等待主会话先执行唯一一次 G30 全局急停，再明确放行板端动作。既有部署回滚 timer 已取消，不能假定它仍保护本轮。

## 已测基线

[p04-baseline.log](p04-baseline.log)，SSH rc=0：RT PID15515，实际 FIFO90/CPU4–7；IPC boot `2201b922-fa4a-41db-93b8-ecb018f7d1e0`，三个新鲜样本 sequence1335/1337/1339 均 mode=estop，stop_request_count=2，driver_submit_count=driver_dispatch_count=0。

锁存 `/data/km3/state/estop-latch.json` 为 latched，reasons=[missing_or_invalid_state]，SHA256 `c2198061ae42b46712c4e10847712f069065b9fd1bf4679553138b4091a1a489`，uid999/gid999/0600，父目录0700。审计文件尚不存在，记录数0。配置 SHA不变，两个实例均软件 mock 且只绑定软件端点，SYNC=false；CAN0/1 DOWN/TX0。clear helper SHA `ac8abf77ee3c9aa0ca448198ef69a43513533df3e9feff8fef22dc8e1dc0a8c7`，root:root0755，全部父链 root 控制且不可组/其他人写。

## 只读公共状态命令

脚本 [p04_public_state.py](p04_public_state.py) 已在本轮基线执行通过。它只订阅本地 PUB，不连接 command socket，不构造 Request，不保存 raw wire；记录公开模式/boot/计数、锁存公开原因及哈希、审计存在/记录数、mock/CAN/SYNC/调度守卫。主会话可在相同步骤前后执行，传入预期模式和所需原因：

```python
import json, shlex, subprocess
from pathlib import Path
stage=Path('/home/zakiu/km3-artifacts/M7/board-field')
ssh=['ssh','-o','BatchMode=yes','-o','StrictHostKeyChecking=yes',
     '-o','UserKnownHostsFile=/home/zakiu/km3/docs/协作开发/主框架/证据/M6/B4-live-prep-015/root-known-hosts-001',
     '-o','ConnectTimeout=10','root@192.168.0.246']
def public(mode='estop', reason=None):
    flags=['python3','-','--mode',mode]
    if reason: flags+=['--require-reason',reason]
    r=subprocess.run(ssh+[shlex.join(flags)],input=(stage/'p04_public_state.py').read_bytes(),capture_output=True,timeout=45)
    print('ARGV',flags,'RC',r.returncode);print(r.stdout.decode());print(r.stderr.decode())
    assert r.returncode==0
    return r.stdout.decode()
def remote(argv):
    r=subprocess.run(ssh+[shlex.join(argv)],capture_output=True,text=True,timeout=60)
    print('ARGV',argv,'RC',r.returncode,'STDOUT',r.stdout,'STDERR',r.stderr)
    return r
```

## 单次 G30 急停的前置判据

由主会话独占 G30 手势。任何板端变更之前，先在同一 RT PID/IPC boot 下通过 `public('estop','signed_estop')` 观察 `signed_estop` 进入锁存原因且 stop_request_count 比基线2增加，driver submit/dispatch 仍0，CAN仍DOWN/TX0。记录实际 delta，不把“已锁存”或 UI 变色当作新的签名急停证据。若无 signed_estop 或无停止请求增加，不重复点击，也不进入重启/清除；保留证据交主会话判断。

用户会话有效性恢复属于已知待办；本测试只依赖当前可用路径 A 和本地已授权签名，不登录、不清 App 数据、不重置任何密钥/信任。

## 放行后先设置本轮自动安全停机

以下都是 **未来 GO 后才执行** 的写操作。只保护新 RT，不恢复旧版本，不清状态，不操作 CAN/网络：在板上 root0700 的 `/data/km3-m7-p04-20261109` 写 `safe-stop.sh`（root0600，内容 `#!/bin/sh\nexec /usr/bin/systemctl stop km3-rt-controller.service\n`，写入并 fsync），确认 current、RT/helper 四哈希、CAN active/exited 且 DOWN/TX0、SYNC=false、软件 mock 不变量后预约：

```python
# safe-stop.sh 必须先写好并 fsync；此处仅为预约命令，不是写文件的替代。
r=remote(['systemd-run','--unit=km3-m7-p04-safe-stop-20261109','--on-active=600s',
          '/bin/sh','/data/km3-m7-p04-20261109/safe-stop.sh'])
assert r.returncode==0
assert remote(['systemctl','is-active','km3-m7-p04-safe-stop-20261109.timer']).stdout.strip()=='active'
assert remote(['systemctl','show','km3-m7-p04-safe-stop-20261109.timer','-p','SubState','--value']).stdout.strip()=='waiting'
```

真正操作前主会话审查上述 guard 内容并授权。guard 到时只停止 RT，新的 Shutdown 会继续锁存；不启动旧 RT、不改 latch/replay JSON。若新 RT 停机失败，记录 partial，不能声称已安全停止。

## 两次仅新 RT 的重启

实际 signed_estop 取证通过并获得主会话板端 GO 后，严格串行：

```python
# 保存 before 输出中的 PID、IPC boot、latch reasons/hash 和 audit record_count。
before=public('estop','signed_estop')
assert remote(['systemctl','restart','km3-rt-controller.service']).returncode==0
first=public('estop','signed_estop')
# 人工/脚本核对 first PID != before PID、first IPC boot != before IPC boot。
# 保持 latched、signed_estop 原因未丢失、FIFO90/CPU4–7、CAN DOWN/TX0、dispatch0。
assert remote(['systemctl','restart','km3-rt-controller.service']).returncode==0
second=public('estop','signed_estop')
# 同样核对 second PID/IPC boot 均为新值，且模式和锁存不变。
```

每次独立取三个新鲜样本，不能只检查文件。不同 IPC boot 的计数不可直接做差；Shutdown/persistent_latch 原因的增加是新锁存实现的预期，不删除旧 signed_estop。禁止 restart CAN、core/video 或旧 RT；core/video PID应保持。

## 非 root 拒绝测试

仍须主会话放行后才运行：

```python
before_denied=public('estop','signed_estop')
r=remote(['runuser','-u','km3','--','/opt/km3/current/km3-clear-estop-latch',
          '--config','/etc/km3/device.json'])
assert r.returncode==2
post_denied=public('estop','signed_estop')
# 逐字核对 latch SHA、audit存在/条数/哈希、RT PID、IPC boot 和 stop计数均未变化。
```

拒绝必须在工具 euid 检查处发生，不能出现 stop/start 或新的审计记录。不能将 rc2 当作 root 清除成功。

## 正式 root 清除仅一次

需要主会话对前述验收成功的确认后执行一次；失败保留输出，不再试第二次清除。

```python
before_clear=public('estop','signed_estop')
r=remote(['/opt/km3/current/km3-clear-estop-latch','--config','/etc/km3/device.json'])
assert r.returncode==0
post_clear=public('mock')
```

工具已审阅的实际流程：整个操作持有 `<latch>.clear.lock`；systemctl stop 等待 Shutdown 持久化；取得 controller lifetime lock，追加 root0600 审计，fsync audit 和目录后原子写 cleared/fsync，再 systemctl start 新 RT。启动读取 cleared 后必须先写 running，最终文件应 state=running、reasons=[]，实际 PUB mode=mock，新 PID和新 IPC boot、FIFO90/CPU4–7、CAN DOWN/TX0，所有普通驱动 dispatch 仍0。

审计 `/data/km3/state/estop-latch.json.audit.jsonl` 必须比 before_clear 恰好多一条，新增记录 `uid=0`、`action=clear_estop_latch`、正 timestamp_us 且在清除调用时间窗内，original_reasons 包含 before_clear 的全部原因及 signed_estop；helper stop/Open 可合法增加 shutdown/persistent_latch，因此检查包含关系，不能误要求“没有新增原因”。读取只输出这些公开字段与新增记录的 SHA，不读取任何私钥或信任文件。

审计 fsync 的顺序由已审代码和单测保证，实机 rc0 路径只有在 audit/目录 fsync 成功后才会执行 clear。现场证据应明确记为“工具 rc0 +审计读回，fsync 成功为实现返回契约”，不冒称做过断电试验或独立 syscall 跟踪。若主会话需要 syscall 实测，须另行先确认工具可用及冻结记录范围，不能临时改清除实现。

## 取消本轮预约与失败处理

只有主会话独立核对最终 mock/审计/CAN/调度后明确 GO，才停止 `km3-m7-p04-safe-stop-20261109.timer`，核对 inactive/rc3（或已释放rc4）及 list-timers 0条，保留 guard 目录。失败时保持锁存或安全停机，保留已排队 guard、原始输出和最后成功步骤；不 JSON清除、不恢复旧版本、不更改 trust/replay/cloud 配置。SSH失联按原任务十分钟停止板端操作规则处理。

**本文件是预案，尚未执行任何上述 P04 变更。**
