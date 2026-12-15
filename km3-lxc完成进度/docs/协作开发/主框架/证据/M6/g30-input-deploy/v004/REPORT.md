# G30 input004 精确升级准备

状态：**主会话独立审查后批准的单次004 apply-001已完成，process rc=0；所有本任务ADB已停止。** App未启动，无UI、instrumentation或密码操作。仅写本 `v004/**`，所有先前计划、依赖、003回执保持不变；生产源码、runner、plan及冻结产物未因部署改变。

## 已执行升级

主会话复核73个输入/源码副本、新包哈希/证书、旧003包对、原4条本地证书dry-run及下表精确计划后，批准独占窗口，实际执行：

```sh
python3 -B docs/协作开发/主框架/证据/M6/g30-input-deploy/v004/deploy.py \
  --mode apply --attempt apply-001 --exclusive-adb-window \
  --approve-runner-sha256 9285a3b06c24aa09b88e1e2a41bf0855345764d83b8c058e38da3948b363a4b7 \
  --approve-plan-sha256 9b5b7d5c9a73d6df3c39df168c073c36c23892b0f8a3feb826914e8528add53d
# process rc=0
# UPGRADED_EXACT_PAIR_UID_POLICY_VERIFIED_APP_NOT_STARTED
# rollback=NOT_NEEDED；54/54 commands rc=0（4 local cert + 50 ADB）。
```

原003主包/测试包精确guard通过；唯一写操作为004 main `install -r`、test `install -r -t`，两条均rc=0、stdout为 `Performing Streamed Install` / `Success`。没有重试或回退。安装后重新查询pm路径并计算SHA：

| 包 | 新安装路径 | 实测SHA-256 |
| --- | --- | --- |
| com.km3.console | `/data/app/~~QviffncdK2_DAzabqT0-Rg==/com.km3.console-u1wtadUc86sOQOQHiRrqTA==/base.apk` | `2aa11e9fe0921b8dca03ee4769cef1a4318e199367be2418fd2e940d52e86afa` |
| com.km3.console.test | `/data/app/~~EbiluWnt8DLyzCoZk-SbSQ==/com.km3.console.test--VWSR9Er6uGTb4qmEHfPNg==/base.apk` | `e2d279ec4d64671e3fc987a82c2d3fc9bbef0600618f082a2ef6bbf2ede36026` |

前后六属性一致，shell UID=2000、App UID=10140。策略仅执行stat/sha元数据检查：`10140:600:regular file`，SHA `3e4b699e50b4feb9bab72aebdc9119340d131d8756f2efa8dc222c8725af26a6`。未清数据、卸载、读取私有内容/数据库/token或操作密钥/签名/序号/信任/网络/硬件。

原始 [apply-001/receipt.json](apply-001/receipt.json) SHA `a3d9754b54ebbc8127f3f38f57c4376869595c95e884d39867cf9f9bc9cd572b`；派生 [summary.json](apply-001/summary.json) SHA `f0178631a49e7b404fa901994bcaf85a7410443d99f3bacf9e1c0e9baeecb22c`。完整argv、rc、UTC、stdout/stderr保留。新路径和metadata已直接交给输入验证任务并同步主会话，ADB窗口已交回主会话，后续live004须绑定本目录独立依赖并单独获准。

没有远程staging/pull文件需要清理，旧003精确回退对与所有receipt保留。本部署任务未执行App启动、现场输入测试或真实登录；下方保留本地准备记录。

## 本地准备记录

| 对象 | SHA-256 |
| --- | --- |
| deploy.py（字节复用已审查执行器） | `9285a3b06c24aa09b88e1e2a41bf0855345764d83b8c058e38da3948b363a4b7` |
| plan.json | `9b5b7d5c9a73d6df3c39df168c073c36c23892b0f8a3feb826914e8528add53d` |
| input004 app-debug.apk | `2aa11e9fe0921b8dca03ee4769cef1a4318e199367be2418fd2e940d52e86afa` |
| input004 app-debug-androidTest.apk | `e2d279ec4d64671e3fc987a82c2d3fc9bbef0600618f082a2ef6bbf2ede36026` |
| input004 source-manifest.json（73 inputs） | `d3d53baf176aaa8422d4d2a7164bfd30f331833358bbb885c45d8fa3032201d0` |

新候选目录 `/tmp/km3-mainframework-release-artifacts/m5-g30-input-options-004`。精确回退绑定**当前安装的003**目录 `m5-g30-input-options-003`，主包 `0e7e0e6821e7d4140e6d8fd254ff89099f2cc822420a2a4cb3e208b8007e4323`，测试包 `0c3215cb1ccba31a49d7fe3f2bc47e3ea9dc2e6492424a449cb79ca3d9d9325c`；不会回退到更旧的002或session版本。

实际执行的本地命令：

```sh
cd /tmp/km3-mainframework-release-artifacts/m5-g30-input-options-004
sha256sum -c SHA256SUMS
# rc=0；new-frozen-checksum.log/json

cd /home/zakiu/km3
python3 -B docs/协作开发/主框架/证据/M6/g30-input-deploy/v004/deploy.py --mode dry-run
# rc=0；LOCAL_DRY_RUN_VERIFIED_NO_ADB
```

dry-run 核对当前73个源码输入、四个本地APK exact SHA及证书；receipt只有4条本地apksigner命令，没有ADB。证书 SHA `9e76304b1179aefc9f81ad46dc8e4be1e7d05bab93c01b4312f5597f8605612b` 一致，原策略 SHA `3e4b699e50b4feb9bab72aebdc9119340d131d8756f2efa8dc222c8725af26a6` 保持。完整命令清单与原始rc见 [dry-run-001/receipt.json](dry-run-001/receipt.json)。执行器原7项故障模拟适用于字节相同代码，本次无可选测试或重复运行。

授权后的唯一远程写操作仍为main `install -r`、test `install -r -t`。每次替换前身份/UID检查，安装后重新 `pm path` 和APK SHA、六属性、shell UID=2000/App UID=10140、原策略stat/hash检查；失败后仅身份仍匹配时自动精确回退003双包。没有App启动、instrumentation/UI、密码、私有内容/数据库/token读取、密钥/信任/签名/序号/网络/硬件操作。

004的本地构建、源码和既往失败测试由输入任务维护；本部署任务未编辑源码，也不声称004已通过现场IME测试。后续live-v004必须使用本目录独立guard依赖和单独批准的测试计划，不能覆盖旧live001/003依赖。当前没有远程清理事项。
