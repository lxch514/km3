# G30 input003 精确升级准备

状态：**主会话独立审查后批准的单次 apply-001 已完成，process rc=0。所有本任务 ADB 已停止。** App 未启动，没有 UI、instrumentation 或密码操作。仅写 `g30-input-deploy/v003/**`，旧根目录执行器、计划、依赖和回执均保留不变。

## 已执行升级

主会话验证73个当前输入/副本、候选checksum、证书以及下表精确runner/plan后，批准一次独占窗口，实际执行：

```sh
python3 -B docs/协作开发/主框架/证据/M6/g30-input-deploy/v003/deploy.py \
  --mode apply --attempt apply-001 --exclusive-adb-window \
  --approve-runner-sha256 9285a3b06c24aa09b88e1e2a41bf0855345764d83b8c058e38da3948b363a4b7 \
  --approve-plan-sha256 7ee06808aed9ffeb2eb4e57973bbd41a14e48138ec76933e331a54fbe1584e3e
# process rc=0
# UPGRADED_EXACT_PAIR_UID_POLICY_VERIFIED_APP_NOT_STARTED
# rollback=NOT_NEEDED；54/54 commands rc=0（4 local cert + 50 ADB）。
```

两次唯一写操作是003主包 `install -r`、003测试包 `install -r -t`，均 rc=0 / `Performing Streamed Install` / `Success`。旧002双包精确前置检查通过，安装后重新 `pm path` 后实测：

| 包 | 新安装路径 | SHA-256 |
| --- | --- | --- |
| com.km3.console | `/data/app/~~_lLYmlKw1I7iYV-0Nfy8zA==/com.km3.console-uNyaATbYCntx5L8m8FrOJg==/base.apk` | `0e7e0e6821e7d4140e6d8fd254ff89099f2cc822420a2a4cb3e208b8007e4323` |
| com.km3.console.test | `/data/app/~~h2JhXb00Y1m55DfK4X3yMg==/com.km3.console.test-qqT4bqqt1muJBcsqLdb4Fg==/base.apk` | `0c3215cb1ccba31a49d7fe3f2bc47e3ea9dc2e6492424a449cb79ca3d9d9325c` |

前后六个设备属性均匹配，shell UID=2000、App UID=10140；策略仅进行stat/sha检查，结果 `10140:600:regular file`，SHA `3e4b699e50b4feb9bab72aebdc9119340d131d8756f2efa8dc222c8725af26a6`。没有清数据、私有内容/数据库/token读取、密钥/信任/签名/序号/网络/硬件操作。

原始 [apply-001/receipt.json](apply-001/receipt.json) SHA `92c560adc9937b34266bf56df37c3f40c824dae99d3849ea54a37fe4bc59aa8f`；派生 [summary.json](apply-001/summary.json) SHA `b17621fefc7f2bb7deedc87c57cf7eaace70b1ae6d1418a2f4069dcb2aa2e697`。新安装metadata已发给输入验证任务并同步主会话，独占窗口已交回主会话。后续live-v003须绑定本目录plan/runner和本次summary，另行获准后执行。

没有远程 staging/pull 文件需要清理，全部receipt及本地精确002回退包对保留。生产源码、runner、plan和冻结APK未因部署改变；下面保留本地准备记录。

## 本地准备记录

| 对象 | SHA-256 |
| --- | --- |
| 本目录 deploy.py（与已审查执行器字节相同） | `9285a3b06c24aa09b88e1e2a41bf0855345764d83b8c058e38da3948b363a4b7` |
| 本目录 plan.json | `7ee06808aed9ffeb2eb4e57973bbd41a14e48138ec76933e331a54fbe1584e3e` |
| input003 app-debug.apk | `0e7e0e6821e7d4140e6d8fd254ff89099f2cc822420a2a4cb3e208b8007e4323` |
| input003 app-debug-androidTest.apk | `0c3215cb1ccba31a49d7fe3f2bc47e3ea9dc2e6492424a449cb79ca3d9d9325c` |
| input003 source-manifest.json（73 inputs） | `4928f09a80c0b353034f02fe4e791f0a775636ebeddc6935386599aa9fdc8657` |

新目录 `/tmp/km3-mainframework-release-artifacts/m5-g30-input-options-003`。精确回退目录是**当前已安装的** `m5-g30-input-options-002`，主包 SHA `716602b26efd8ef197d11a197bfb7c4f826100c1803b3a8644c236d9c1e4063c`、测试包 SHA `9d328fbe35c866fae0bb6c4f5ee474955de5160d5fcb66fee93968349c7c4ca0`。

实际本地命令：

```sh
cd /tmp/km3-mainframework-release-artifacts/m5-g30-input-options-003
sha256sum -c SHA256SUMS
# rc=0，原始输出 new-frozen-checksum.log

cd /home/zakiu/km3
python3 -B docs/协作开发/主框架/证据/M6/g30-input-deploy/v003/deploy.py --mode dry-run
# rc=0，LOCAL_DRY_RUN_VERIFIED_NO_ADB
```

dry-run 核对当前 73 个源码输入与冻结清单、四个本地 APK exact SHA 和同一证书 `9e76304b1179aefc9f81ad46dc8e4be1e7d05bab93c01b4312f5597f8605612b`；receipt 仅有四条本地 apksigner 命令，无 ADB。见 [dry-run-001/receipt.json](dry-run-001/receipt.json)。原 7 项故障模拟仍适用于字节相同执行器，本次未重复或新增可选测试。

批准后的写入边界保持原样：固定既有 ADB listener/serial、六属性、shell UID=2000/App UID=10140、现有策略 stat `10140:600:regular file` 和 SHA `3e4b699e50b4feb9bab72aebdc9119340d131d8756f2efa8dc222c8725af26a6`，只执行 main `install -r` 和 test `install -r -t`，随后新查 `pm path`/hash，失败时在身份仍验证通过的前提下回退当前002包对。无 App 启动、UI、instrumentation、密码、私有内容、密钥/信任/序号/网络/硬件操作。

输入任务的先前002现场失败、003编译失败和最终004构建证据由其原目录及冻结 provenance 保留；本计划不覆盖这些历史，也不声称003已经通过 native IME 现场测试。源码修正由输入任务负责，本任务没有源码修改。后续 live-v003 必须绑定本目录新的 plan/runner，不能覆盖原 live001 的依赖。
