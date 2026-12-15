# M3 HTTP / WebSocket 传输与进程集成

源码已冻结，本 worker 的统一宿主矩阵已完成；root 独立验收与后续实机验收另计。基线 HEAD 为 `0ee1967df6ea3219554bd6bea321878f209b0201`，保留原脏树，无 commit/push、SSH、ADB、部署或真实执行器操作。

传输层负责 Asio/Beast socket、HTTP 序列化、Upgrade、连接生命周期与容量；业务、认证、权限、SQL 全部调用 application/storage owner 的接口。正式入口 `km3-server --config FILE`（兼容 `-config`）长期运行，配置显式监听地址；不接受 wildcard，不抢 80/443，本机测试只使用 `127.0.0.1:0`。公网 TLS 由 M5 nginx 终止，进程内部为 HTTP/WS；无关闭认证的生产参数。

`/healthz` 与配置前缀下的 `/healthz` 直接返回 200，不等待数据库队列。`/readyz` 与前缀别名交给 Application，首次迁移/设备在线状态复位成功之前为 503，维护 worker 重试初始化；数据库恢复或修复迁移 checksum 后可自动变为就绪。分区维护单独降级，不摘除控制通道。所有数据库与 Argon2 工作都在 worker，IO strand 只执行严格解析、短内存操作与 socket 回调。

每个 socket 的 HTTP/WS 读写、关闭、出站队列都在独立 strand；每次只有一个 async_write，buffer 持有到完成。每个连接的普通业务在 worker strand 上有序执行；急停与维护各有独立 worker。普通出站限制 64 帧及两倍 max_request_bytes，急停独立保留 8 帧及八倍预算；原子 admission 只维护计数，实际队列仍只在 socket strand。Send 返回 false 明确通知业务层，不能丢弃已经承诺发送的普通命令。入站普通消息每连接最多 32 个、全局另有容量/字节限制；普通容量满时返回业务格式的过载消息并继续读取，后续合法心跳和急停仍可进入独立路径。

合法应用 heartbeat 有独立纯内存入口，每秒心跳调度也不经过数据库维护队列；普通 WS frame、status 或错误消息不能续租。认证、5s/30s 心跳语义与 4001/4002/4003 关闭原因由 domain owner 判定，transport 执行关闭。SIGTERM 停止接受连接，发送 WS 1001 并关闭 socket；完成晚到的 Upgrade worker 后仍执行 domain Close。正常排空约 1.2 秒，额外 worker 排空上限 10 秒，极端卡死时固定诊断并退出 4，不能无限悬挂。

main 只解析配置/迁移目录并接线，CLI 业务由 RunCli 实现：`--migrate-only`、`--create-admin USERNAME EMAIL`、`--register-device DEVICE NAME MODEL ENV`、`--device-public-key DEVICE BASE64RAW32`、`--grant-device USERNAME DEVICE SCOPE`。口令由 stdin 输入；设备私钥不由 server 生成、读取或记录。正式管理员仍须用户在服务器交互输入，本机测试仅创建隔离数据库 fixture 用户。

libpqxx 系统包的 PGresult 异常安全缺陷由独立兼容库 owner 修复。server CMake 强制显式 `KM3_PQXX_PREFIX`，校验 6.4.5、patch_id、sanitizer 与静态 archive SHA256，不回退到系统 pqxx。CI 仅 server job 增加固定源兼容库准备、匹配 prefix、-j2 和严格 sanitizer 入口，其余 job 保留；server README 的构建段同步更新。本机 GCC 11 的旧 TSan runtime 缺 pthread_cond_clockwait 拦截，最终 TSan 保留 GCC 11 编译与 -fsanitize=thread，显式链接现有 GCC 12 libtsan.so.2，并使用 setarch -R；没有 suppression 或关闭检测。

## 实际进程证据

`tools/testing/fake_device.py` 是独立 localhost fixture；设备 Ed25519 私钥仅在该 fixture 内存里。验收 runner 为 `tools/testing/verify_server_framework.py`，真实运行 km3-server、原生 PostgreSQL 16.15、随机 schema、stdin 管理员 fixture、HTTP 与 WS。公共证据不记录登录口令或 Bearer 票据；保留 CLI argv/rc、redacted HTTP、原始 envelope hash、状态断言与二进制 hash。

另外使用 M2 已验收的 `km3-core-fixture`、`km3-rt-controller`、`km3-video`，经独立 localhost TLS1.3 termination proxy 连入真实 M3 server。M2 只绑定 software mock 总线，无真实端点；只为宿主 fixture 临时创建 0600 密钥文件，目录在退出时精确清理。真实 core 完成 F4、STATUS_REPORT、P-256 命令验签→ACK→RT confirmed/feedback_reached RESULT，以及 failed/unknown/unconfirmed 全链路；不以自洽 fake device 代替该互操作证明。

预冻结真实进程轮次为 50 个断言、rc0，完整输出在 [pg-patched-native-process-retry-2.log](证据/ARCHIVE-INDEX.md#entry-43afe9d1d57a33d24072)。最终 runner 新增口令未进入证据的断言，最终数量以冻结矩阵日志为准，不能把预冻结结果当最终源验收。

## 失败与修复记录

- 首轮 transport 单测 27 checks/1 failure：Boost 1.74 客户端握手失败后不会赋值 response 输出参数；测试改为原始 HTTP Upgrade，实际读取 401，未放宽认证断言。[原始失败](证据/ARCHIVE-INDEX.md#entry-0e43751a3568f1ea6300)。
- 第一次完整编译发现 Work 接口把 thread_pool 当 const execution context，修正函数参数后重建；[失败日志](证据/ARCHIVE-INDEX.md#entry-e5824ca9d325cd570444)与后续 retry 全部保留。
- 第一次正式进程测试受外部代理环境影响，localhost health 请求得到代理错误；runner 改用不读取代理环境的直连 HTTPConnection。[失败日志](证据/ARCHIVE-INDEX.md#entry-d4342bc72cb6f0392869)。当时尚未发送任何登录信息。
- 第一轮真实 PG 命令入库触发 SQLSTATE 42P08，storage owner 修正 CASE 参数类型；application fixture 随后补 REQUIRE，避免 null 后续访问掩盖原失败。[完整失败](证据/ARCHIVE-INDEX.md#entry-bca75011e86d91f57f0a)，[当轮隔离进程证据](证据/ARCHIVE-INDEX.md#entry-54fb46b40a68e6f08c18)。
- 第一次 patched 完整轮次保留了 application 对 provisional Unknown 结果的旧 null 断言，以及本 runner 的 M2 fixture device_id 不符合末段数字规则。分别由 owner 修正契约断言与 runner fixture ID，没有修改 M2 生产源或降低守卫。[完整日志](证据/ARCHIVE-INDEX.md#entry-a9fde9b130c8263338b6)。

## 冻结与待验收

统一输入 manifest 为 [source-freeze-v1.json](证据/ARCHIVE-INDEX.md#entry-f36acfd94bdc8ebf2db2)，包含 57 个源码/配置/向量/构建输入、三个静态 pqxx prefix 的 manifest/headers hash 及三个实际执行 M2 二进制 hash。manifest SHA256 为 `71e0da30b62ec39a9ceeb52f7606f5373e482bce15c6dbf90cf521fb6de86ec7`。最终结果见 [final-summary.json](证据/M3/transport/final-summary.json)，57 个冻结输入无 drift。原有 permissions/security 两个 CTest 保留，新增 transport、config/storage、application/auth/commands 与真实进程/PG 测试后共 12 个；每种配置实际执行 581 个断言，无 PG skip。

| 配置 | configure/build/test rc | CTest | 断言 | 完整日志 |
| --- | --- | --- | --- | --- |
| none | 0/0/0 | 12/12 | 581 | [native](证据/ARCHIVE-INDEX.md#entry-fdbbde3e0f39781d9db5) |
| ASan+UBSan | 0/0/0 | 12/12 | 581 | [address](证据/ARCHIVE-INDEX.md#entry-4459752f4a1de1db6a3c) |
| TSan runtime2 + setarch-R | 0/0/0 | 12/12 | 581 | [thread](证据/ARCHIVE-INDEX.md#entry-cc42bb2136b20c067534) |

每种配置均包含 storage 真 PG 105 checks、application 真 PG 125 checks、实际进程真 PG/M2 互操作 51 checks，以及缺 DB 进程检查 5 checks。ASan 设置 `detect_leaks=1:halt_on_error=1` 与 `UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1`；TSan 设置 `halt_on_error=1:exitcode=66`，原始 argv/env/rc 存在各 `final-*-*.command.json`。没有 ASan/UBSan/LSan/TSan 诊断。

复跑目录为 `/tmp/km3-m3-transport-final-none`、`/tmp/km3-m3-transport-final-address`、`/tmp/km3-m3-transport-final-thread`；完整 configure 命令保存在证据，同样可用报告对应 prefix 从新目录构建。三个 `km3-server` SHA256 分别是：

- none：`6a73d0997210040bc4a6d275c33c5f53eced7159d76be86cb25822a011f52193`
- address：`d2fd7facf9cc543fd7e055ab8217416364f86e15fa9ef3aedfe6a4f780fc2220`
- thread：`747db6cfe643a39e7d5d3cc7c75f61ed394df8f3e50f06c54c1d5c38ddc6a238`

三个 ldd 日志均无 `libpqxx.so`，TSan 只含 `libtsan.so.2`。所有进程 fixture 的 cleanup 收据均 complete，真实 PG 单元日志也明确自己 schema removed。

四闸门已逐条保留 argv/rc/log：drivers0、deps0（16/16，无未知项）、manual-citations0。docs 首轮1仅因 compat 脚本未进 tools 索引，root 最小补齐工具表后重跑0（[日志](证据/ARCHIVE-INDEX.md#entry-0c95fa73a2a05681ffc9)）；原失败保留。三个生成器逐条为 OD1（既存源 hash drift，不改生成物）、canopen0、pmp4010-access0。

所有进程 fixture 只删除自己创建的随机 schema 和精确临时目录。最终 build/pqxx prefixes 暂时保留给 root 独立复跑；预冻结 build 不能替代最后 freeze 的构建。真实服务器/nginx/TLS、真实板子与 G30、现场动作与重启验收均不属于本轮宿主证据，仍留 M5/M6。

容量守卫与故障重试已在宿主验证；未做长时多客户端吞吐/真实 nginx 网络抖动验证，这一处仍最需现场与长测证据。CI YAML 仅做本地解析核对，未声称 GitHub Actions 云端执行。

CMake 额外负例已实测：缺 prefix、sanitizer 不匹配、archive 被修改均配置失败 rc1；对应 `guard-*.command.json`/日志保留，隔离配置 fixture 已清理。只删除了本 worker 旧独立 `.o`/单测二进制；保留最后与预冻结 build 供复核，详见 [cleanup.json](证据/ARCHIVE-INDEX.md#entry-7a01b3f154ffe0d68b3c)。
