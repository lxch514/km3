# G30 会话恢复 APK 升级执行准备

状态：主会话完成执行器与计划的独立审查并批准一次 `apply-001` 后，**实际 APK 替换及安装后元数据验收已完成，rc=0；所有 ADB 已停止**。App 未启动，无 UI、密码、capture 或 instrumentation。生产源码、脚本、计划和冻结 APK 保持不变；下面保留先前准备过程和原始实测结果。

## 已执行的升级

主会话批准精确 runner/plan 哈希及独占窗口后，执行：

```sh
python3 -B docs/协作开发/主框架/证据/M6/g30-session-restore/g30-deploy/deploy.py \
  --mode apply --attempt apply-001 --exclusive-adb-window \
  --approve-runner-sha256 9285a3b06c24aa09b88e1e2a41bf0855345764d83b8c058e38da3948b363a4b7 \
  --approve-plan-sha256 6777da8ec70dd131b23755b1da90cb0053937c2a95bd935aa50513e8d4196dbd
# process rc=0
# UPGRADED_EXACT_PAIR_UID_POLICY_VERIFIED_APP_NOT_STARTED
# rollback=NOT_NEEDED；54 commands，全部 rc=0（4 local cert + 50 ADB）。
```

原始 [apply-001/receipt.json](apply-001/receipt.json) 保留每条 argv、UTC、rc、stdout/stderr；[summary.json](apply-001/summary.json) 提供安装后 metadata。两条实际写操作为：

```text
adb -H 127.0.0.1 -P 5037 -s 192.168.0.199:1234 install -r /tmp/km3-mainframework-release-artifacts/m5-g30-session-restore-001/app-debug.apk
rc=0; Performing Streamed Install; Success
adb -H 127.0.0.1 -P 5037 -s 192.168.0.199:1234 install -r -t /tmp/km3-mainframework-release-artifacts/m5-g30-session-restore-001/app-debug-androidTest.apk
rc=0; Performing Streamed Install; Success
```

新查 `pm path` 的实测结果（没有复用旧路径）：

| 包 | 新安装路径 | SHA-256 |
| --- | --- | --- |
| com.km3.console | `/data/app/~~1kU91eYogfXEQ7AvGTKkHw==/com.km3.console-3MdwwVvO3KP-pix7FC2l1A==/base.apk` | `810a00d7015554474562665ad1773e0d6224f3197dcc8c53e7568ab9059bc967` |
| com.km3.console.test | `/data/app/~~ZMLXCavGj7HCzGs2ZUrcIA==/com.km3.console.test-2v2NWCGW3ynftO9PnhtMUQ==/base.apk` | `493bf2748203f40bbce6831e4154a2d8b6932dfa9fb8e74361432d3dabe343c5` |

安装前精确旧包 `2be970…`/`6610ee…` 匹配；前后六个设备属性一致，shell UID=2000，App UID=10140。安装后策略 stat 为 `10140:600:regular file`、SHA-256 为 `3e4b699e50b4feb9bab72aebdc9119340d131d8756f2efa8dc222c8725af26a6`，读取范围仅 stat/sha 元数据。未清数据或改密钥/签名/序号/信任/网络/硬件。

新的路径和哈希、UID、策略元数据已直接交给兄弟登录任务并同步主会话；独占窗口交回主会话。此执行器不再发出 ADB。真实密码登录、force-stop/重启恢复、公钥指纹人工核对和 C6 三阶段仍未执行。本次没有远程 staging/pull 文件或清理事项；旧候选、精确回退包对和全部 receipt 保留。

## 本地准备记录

| 文件 | SHA-256 |
| --- | --- |
| deploy.py | `9285a3b06c24aa09b88e1e2a41bf0855345764d83b8c058e38da3948b363a4b7` |
| plan.json | `6777da8ec70dd131b23755b1da90cb0053937c2a95bd935aa50513e8d4196dbd` |

原始本地命令及结果：

```sh
python3 -B -m unittest discover \
  -s docs/协作开发/主框架/证据/M6/g30-session-restore/g30-deploy \
  -p test_deploy.py -v
# rc=0, Ran 7 tests, OK；ADB 全部为确定性 stub，无远程连接。

python3 -B docs/协作开发/主框架/证据/M6/g30-session-restore/g30-deploy/deploy.py --mode dry-run
# rc=0, LOCAL_DRY_RUN_VERIFIED_NO_ADB
```

dry-run 实际核验 72 个冻结源码输入、新旧共四个本地 APK 的 exact SHA/签名证书，生成完整远程 argv 清单但不执行任何 ADB。见 `dry-run-001/receipt.json`、`dry-run.log`、`stub-tests.log`。七个测试覆盖正常替换与 fresh pm path、旧包哈希变化阻止写入、第一/第二个安装失败的精确回退、安装后策略元数据不符的回退、设备身份变化禁止回退、listener 缺失禁止 ADB、纯 dry-run 零 ADB。

实际执行器固定使用已有 `/home/zakiu/Android/Sdk/platform-tools/adb -H 127.0.0.1 -P 5037 -s 192.168.0.199:1234`。每次 ADB 前被动检查本地既有 listener；六个设备属性来自兄弟任务的公开 `site.json`，但配置内不包含密码。远程 preflight 校验六属性、shell UID=2000、App UID=10140、通过新查 `pm path` 获得的两个 APK exact SHA，以及唯一允许的私有路径 `no_backup/signing-policy.json` 的 stat/sha 元数据。无私有文件内容、数据库、token 读取，也不需要新的公钥 instrumentation。

唯一远程写操作是主包 `install -r` 和测试包 `install -r -t`。每次替换前再次核对设备身份与 UID；结束后重新 `pm path` 和 SHA、UID、策略元数据验证。失败后只有六属性和 shell/App UID 仍正确才自动替换回本地冻结原包对：旧主包来自 `m5-g30-device-bound-001`，旧测试包来自 `m6-c6-003`。所有命令、rc、stdout/stderr 留存 receipt，失败也保留。若身份不明则停止写入并保留现场。

执行器不启动 App，不读 UI，不做 capture，不更改账号、密钥、签名、序号、信任、网络、直接连接设置或硬件。主会话可以另行授权安装验收后的普通启动与登录步骤。兄弟任务在本次窗口开始前明确完成旧 GUI probe、ADB 全部停止、无 hold，后续仍由主会话协调独占窗口。

实际 apply 需要同时给出 `--approve-runner-sha256`、`--approve-plan-sha256` 和 `--exclusive-adb-window`；这只是执行时绑定已审查版本的技术门槛，不能替代主会话授权。`preflight` 只读模式也要求独占窗口标记。每个 attempt 目录一次创建，不覆盖历史 receipt。当前仅留存本目录本地准备产物；没有远程清理事项。
