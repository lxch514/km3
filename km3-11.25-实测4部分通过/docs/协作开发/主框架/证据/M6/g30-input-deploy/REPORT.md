# G30 输入选项修正 APK 部署准备

状态：**主会话独立审查并批准一次 apply-001 后，002 双包替换及安装后元数据核验已完成，process rc=0。所有 ADB 已停止。** App 未启动，没有 UI、instrumentation 或密码操作。001 候选因测试对齐修正被保留且未部署。生产源码、runner、plan 和冻结产物未因部署改变。

## 已执行的升级与安装后核验

主会话复核精确 runner/plan、73 个当前输入及源码副本、新包证书和候选清单后，授权一次独占窗口，实际执行：

```sh
python3 -B docs/协作开发/主框架/证据/M6/g30-input-deploy/deploy.py \
  --mode apply --attempt apply-001 --exclusive-adb-window \
  --approve-runner-sha256 9285a3b06c24aa09b88e1e2a41bf0855345764d83b8c058e38da3948b363a4b7 \
  --approve-plan-sha256 26ae0fc6af4553912e9765f7e3e2d4267d9f2931de50a577effc775b5fad6d64
# process rc=0
# UPGRADED_EXACT_PAIR_UID_POLICY_VERIFIED_APP_NOT_STARTED
# rollback=NOT_NEEDED；54 commands 全部 rc=0（4 local cert + 50 ADB）。
```

原始 [apply-001/receipt.json](apply-001/receipt.json) 的 SHA-256 为 `4ca8d2d69ff6e4f06a3ff2f2b94e92af727231b492032affd5c1449ae61d6027`；[summary.json](apply-001/summary.json) 提供从原始命令输出派生的 metadata。两次唯一写操作是新主包 `install -r` 与新测试包 `install -r -t`，各自 rc=0、stdout 为 `Performing Streamed Install` / `Success`。

安装前当前包对为 `810a…`/`493b…`，精确 guard 通过；安装后重新 `pm path` 得到：

| 包 | 新安装路径 | 实测 SHA-256 |
| --- | --- | --- |
| com.km3.console | `/data/app/~~yNUmAK1yO7zWb9ScDZnDPA==/com.km3.console-KUHTbbtZii0nIfUgUlxCUw==/base.apk` | `716602b26efd8ef197d11a197bfb7c4f826100c1803b3a8644c236d9c1e4063c` |
| com.km3.console.test | `/data/app/~~qwutcNbgKOnpkUDYS0tf-Q==/com.km3.console.test-ZxxW7zV49pdK_WFfH4yjdA==/base.apk` | `9d328fbe35c866fae0bb6c4f5ee474955de5160d5fcb66fee93968349c7c4ca0` |

六个设备属性前后均匹配，shell UID=2000，App UID=10140。策略 `no_backup/signing-policy.json` 仅通过允许的 stat/sha 元数据核验：`10140:600:regular file`，SHA `3e4b699e50b4feb9bab72aebdc9119340d131d8756f2efa8dc222c8725af26a6`。没有私有内容、数据库、token 读取或密钥、签名、序号、信任、网络、硬件更改；没有清数据或卸载。

新安装 metadata 已直接交给 `g30_input_exactness` 并同步主会话，独占窗口已交回主会话，本任务所有 ADB 均停止。后续 exact-class native IME instrumentation、真实登录和冷启动恢复需要主会话另行授权。本次没有远程 staging/pull 文件，全部 receipt 与本地精确回退对保留。

## 本地准备记录

| 文件 | SHA-256 |
| --- | --- |
| deploy.py | `9285a3b06c24aa09b88e1e2a41bf0855345764d83b8c058e38da3948b363a4b7` |
| plan.json | `26ae0fc6af4553912e9765f7e3e2d4267d9f2931de50a577effc775b5fad6d64` |

执行器与先前已审查并实际成功执行的 session-restore 部署执行器**逐字节相同**。原 7 项 fault stub 测试 rc=0；本次不新增或重复测试，不声称本次重新执行了它们。它只允许固定既有 ADB listener/serial 上的两个包替换、身份/UID/策略元数据与 APK hash 核对及身份仍正确时的自动回退；没有 App 启动、UI、instrumentation 或密码操作。

新版本目录 `/tmp/km3-mainframework-release-artifacts/m5-g30-input-options-002`：

| 文件 | SHA-256 |
| --- | --- |
| app-debug.apk | `716602b26efd8ef197d11a197bfb7c4f826100c1803b3a8644c236d9c1e4063c` |
| app-debug-androidTest.apk | `9d328fbe35c866fae0bb6c4f5ee474955de5160d5fcb66fee93968349c7c4ca0` |
| source-manifest.json（73 inputs） | `b6c6882719756ecb7d7618034dd0f479cc7cdf197ceef8a3a12529b4d987e8c9` |

回退精确绑定**当前已部署** `/tmp/km3-mainframework-release-artifacts/m5-g30-session-restore-001` 的主包 `810a00d7015554474562665ad1773e0d6224f3197dcc8c53e7568ab9059bc967` 和测试包 `493bf2748203f40bbce6831e4154a2d8b6932dfa9fb8e74361432d3dabe343c5`；不回退到更早的 2be/6610 对。所有四个本地 APK 的签名证书 SHA-256 为 `9e76304b1179aefc9f81ad46dc8e4be1e7d05bab93c01b4312f5597f8605612b`。策略 SHA-256 为 `3e4b699e50b4feb9bab72aebdc9119340d131d8756f2efa8dc222c8725af26a6`。

实际执行的本地命令：

```sh
cd /tmp/km3-mainframework-release-artifacts/m5-g30-input-options-002
sha256sum -c SHA256SUMS
# rc=0，原始输出 new-frozen-checksum.log

cd /home/zakiu/km3
python3 -B docs/协作开发/主框架/证据/M6/g30-input-deploy/deploy.py --mode dry-run
# rc=0，LOCAL_DRY_RUN_VERIFIED_NO_ADB
```

dry-run 实际核对当前 73 个冻结源码输入及四个 APK 的 exact SHA/cert，receipt 仅有 4 条本地 apksigner 命令，**ADB 调用数为 0**。完整准备命令清单在 [dry-run-001/receipt.json](dry-run-001/receipt.json)。源代码由输入选项任务负责，本部署任务只写本目录；未改生产源码、兄弟文件或旧冻结产物。

上述计划要求的新查 `pm path`、新双包 SHA、App UID、设备属性及策略元数据核验已按原始 receipt 执行。三项 native IME instrumentation 和真实登录不在本次部署授权内，本任务未执行这些操作。
