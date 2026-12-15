# G30 厂家资料与示例

2026-11-06（上海客户端），用户告知遥控器 G30 已接上，光纤接在 `eth1`。
板端 eth1 已实测有载波并协商 100Mb/s，百兆为设计值；RTSP、RCSDK 和端到端 TCP 功能仍待验证。

## ADB 连接

2026-11-06（上海），用户提供遥控器 ADB 地址 `192.168.0.199:1234`。
本机首次连接显示 `unauthorized`，定向 `get-state` 失败；用户确认允许授权后，
复用原连接检查，`adb devices -l` 和定向 `get-state` 均显示 `device`，定向
`shell id` 成功。系统报告型号 `Lahaina for arm64`、厂家 `QUALCOMM`，该通用
平台信息不能独立确认 G30 型号；设备用途和型号由用户提供。系统报告 Android 14、
API 34，ABI 为 `arm64-v8a,armeabi-v7a,armeabi`，并发现 `com.skydroid.rcservice`
等云卓相关包。

```sh
adb connect 192.168.0.199:1234
adb devices -l
adb -s 192.168.0.199:1234 get-state
adb -s 192.168.0.199:1234 shell getprop ro.product.model
```

这是 ADB 地址和端口，业务通信及视频端口尚未确认。本次未构建或安装
SDK/APP，也未验证遥控和图传功能。

## 厂家示例

四个快照本体不入库，表中的项目快照链接在仓库根目录运行
`python3 -I tools/fetch_third_party.py --apply` 拉取后才可用；不加 `--apply` 仅预览。

| 示例 | 角色 | 厂家来源 | 项目快照 |
| --- | --- | --- | --- |
| RCSDK | 遥控器按键、摇杆、通道及厂商通信示例；上游更新记录称 v1.8.0 支持 G30 | [rcsdk-demo](https://gitee.com/skydroid/rcsdk-demo) | [rcsdk-demo](../../../third_party/skydroid/rcsdk-demo/README.md) |
| FPV Player | 视频播放示例；上游更新记录提及 G30 光纤与无线切换 | [fpv-player-demo](https://gitee.com/skydroid/fpv-player-demo) | [fpv-player-demo](../../../third_party/skydroid/fpv-player-demo/README.md) |
| G11 | G11 HAL SDK 参考 | [g11](https://gitee.com/quanzhou-yunzhuo/g11) | [g11](../../../third_party/skydroid/g11/README.md) |
| SkydroidDemo | H16/H30 历史与机型参考 | [SkydroidDemo](https://gitee.com/skydroid/SkydroidDemo) | [SkydroidDemo](../../../third_party/skydroid/SkydroidDemo/README.md) |

建议先阅读 RCSDK 和 FPV Player 的上游 README 与示例，再按需参考 G11、H16/H30。
具体功能、文件与机型支持以上游 README 和源码为准，不能据此认定所有示例可在 G30 直接运行。
项目按固定提交拉取上游快照；提交版本、依赖、许可证文件及校验信息见
[第三方来源索引](../../../third_party/skydroid/README.md)及其 [sources.json](../../../third_party/skydroid/sources.json)。
示例尚未接入 Android 业务，也未进行构建或实机验证。项目接口协作入口见
[上位机与视频接口规范](../../协作开发/上位机与视频接口规范.md)。


## 修订记录 2026-11-06

依据现场只读探测，G30 为 Android 14 / API 34，`lshal` 列出 HIDL Keymaster 4.0/4.1，`first_api_level=30`，未发现 KeyMint。命令签名默认要求 Keystore 内 TEE 生成的 P-256 密钥及证明链。原带挑战生成失败；一次授权的临时无挑战探测中 KeyInfo 报告 TEE、私钥不可导出，签名通过，临时 alias 已删除，单条证书不是证明链。2026-11-06 用户批准仅本台物理 G30 的无证明链例外；实现和正式密钥实机验收待完成，详见 [决策记录](../../协作开发/主框架/M5-G30-设备限定证明例外-决策记录.md)。

## 修订记录 2026-11-09

云卓光纤采用静态网段 `192.168.144.0/24`，G30 为 `192.168.144.11/24`；STATIC144 板端 eth1 仅 `192.168.144.10/24`，闲置 DHCP 已移除。路径 A 由设备监听、G30 主动连接。需向云卓确认板端 .10 与天空端、相机默认地址（例如 .108）的地址规划是否冲突。此次 G30 使用同证书 DEBUG 包并保留原 Keystore 密钥；正式 release 的迁移要求见 [运维清单](../../部署/主框架运维与正式部署清单.md)。
