# M8 签名解除现场证据（两轮完成并收尾）

本目录仅索引安全文本与外部证据；大产物保存在 `/home/zakiu/km3-artifacts/M8/clear-field/`。主会话已冻结并批准具体执行方案；板端、服务器与同证书 App 已更新，部署 root 清除仅一次，现有密钥的单项 capability 授权已完成。两轮 App 解除及同卡回执严格归属复核均已完成；原取消入口因低于 600 秒余量拒绝，之后使用主会话独立复核的完成事务取消入口一次成功。最终回滚计时器、回调及相关任务均不存在，三端健康保持。

计划与来源校验见外部 `RUNBOOK.md`、`review-sha256.json`，本目录 `artifact-index.json` 记录 SHA256 和体积。运行输入固定在提交 `a48fe73bdc41f96bc51c74daf480d9bd927ea29c`；设备源码身份 `5b74b0b25ebbc980b75f443a54bed5fff1863141314c8d6f1bf303b7731f7780`。

## 本次实际执行进度

原始命令、开始/结束 epoch、rc、stdin SHA 与输出 SHA 保存在外部 `live-01` 起的 `.json/.log` 收据，汇总见 `live-command-ledger.json`。原始失败和只读断言修正保留于 `live-validation-adjustments.json`，没有对完成未知的操作盲重试。

- 精确 1800 秒回滚先预约，再部署；初始 typed deadline `187190009627`、剩余 `1799954069us`，回调精确 argv、执行元数据全零、inactive/dead/Job0。部署期间观察到 deadline 变为 `187208775904`，未手动延长或重启计时器，变化原因未确定；后续按当前实际 deadline 与余量核验。原信任备份仅留原板 root0700 目录、文件 root0600。
- 板端现有部署工具 `--apply --activate --preserve-can-state` rc0；实际包 SHA `78eb24716744a306b25901dd0083f31121a2d51182dcc0dbd9a30aaed587f82a`。四个发布 ELF 及三个运行进程 ELF 与冻结值一致，四服务 active/enabled，RT FIFO90/CPU4–7；CAN0/1 DOWN、TX0、SYNCfalse、原配置与私钥元数据、103/700 路由保持。
- 部署 root 清除一次 rc0，root 审计 2→3。授权仅原密钥前缀 `0221f9` 增加 capability；key_id、SPKI 文本和 DER 字节完全一致，属主/权限/nlink 保持，只有 core 重启；新信任 SHA `1a07789bf95fbff8b2cf4c89c355ca72d4608870da696be6e4cc9355999ad1ed`。
- 服务器仅使用 canonical deploy_server.sh；rc0，实际 process1568995 与发布 ELF SHA 均为 `263e09b0642270da12e00dd6214b18c5a16c120b11cd65a13005a61f422c1d1b`，readyz200、C fresh；独立事后 MemAvailable1473812kB，五站点200/200/200/302/200及 KM2/容器/nginx快照与事前完全一致。
- App 安装 helper 返回 `INSTALL_COMPLETION_UNKNOWN_NO_RETRY`；未重装。独立读取已安装公开 APK 确认精确候选 SHA 与证书；安装后进程不存在，仅启动 MainActivity 一次，恢复 PUBLIC_APP/status/A-FRESH/sessionPRESENT。严格解析器未保存原安装 stdout，不能声称已确认其具体文本。
- 第一轮：App 急停、请求解除、确认各一次，确认设备 id 与 RT 原因 `signed_estop` 精确匹配；签名审计新增一条，公开 UUIDv7 `01a1c3c2-0bcd-7a70-8ad8-8f1a8981f7ba`，key 前缀 `0221f9`。路径 C 存储的 RT/core 状态新鲜、known/mock/未锁存/当前原因空，两个实例 VALID 的实测 output_percent/speed_mps 均0。持久文件为 running，并保留原原因作为历史；不把历史原因误当当前锁存。内部 driver Submit/dispatch 计数未测量，不能声称0。
- 原 helper 因控制页普通空数值 EditText 拦截；RAM 只读诊断确认 password0、敏感标记0、外包覆盖0，原始 XML/输入值未导出。主会话复核并批准独立只读 inspector SHA `668481a96295acea4efe62419d2d73e19b7e678ee51c6dbebc3d29eacfab6d7c`（12 项本地边界测试 rc0）以及严格状态导航包装器 SHA `c81aa151c2704a3e3f6810aa674065e72ea3959c7b43634ca9e9e0a3d6eaf26c`；原 M7 与动作 helper 未改。第一轮 exact-card rc0：同卡 ACK已受理与 RESULT confirmed/feedback_reached 均真，其他 UUID 为假。
- 唯一一次测试 RT 重启 rc0：PID24337→24701，RT boot `ac22460e-62e5-4f7d-b402-437e72ca3ba0`→`a519ba04-15ab-4a8f-878b-1d1e53eced9d`；重新锁存原因 `shutdown`、`persistent_latch`。第二轮请求/确认各一次 rc0，新增 UUIDv7 `01a1c3ce-2171-736d-bf59-8dc433b51ecb`，签名审计累计2、root仍3。第二张 exact-card ACK/RESULT 均真；新 boot 的 RT/core C样本 age0.578076s、known/mock/未锁存/当前原因空、两项 VALID 实测0。最终 App 返回 PUBLIC/status/A-FRESH0/sessionPRESENT/未锁存。
- 最后 timer-proof rc0 时余量667.512128s。主会话独立复核后给出取消 GO，实际唯一 `disarm` 调用在 epoch1794286519.4 返回 rc1：`rollback deadline margin insufficient`；没有停止计时器、没有降低守卫、没有重启或延长预约，也没有盲重试。事后只读 epoch1794286555：余量560.740637s、armedtrue/disarmedfalse/firedfalse/writerfalse，回调 exact unused/inactive/dead/Job0，业务仍 active。该次原入口未完成取消；后续经审核的专用取消结果如下，保留原失败。

## 收尾实测

主会话独立复核三端版本、第一轮与第二轮状态后，批准独立的完成事务取消工具 SHA `9fc0507157cedfabdc39cc1da30e8ce3e3d91de28eda57e7ecba06f472239854`，并独立运行 `python3 -B -m unittest -v test_completed_cancel.py`，11 项/0.044s、rc0（主会话执行，原始输出见 `completed-cancel-root-independent-tests.log`）。原事务工具 SHA 仍为 `afe423dbe7665c82ac47015bede5b5e2b2b5cb1b5be761ef637ed0d183aafffe`，新部署/授权写者的 600 秒守卫未改；专用工具仅对已完成且独立接受的事务使用 ≥120 秒的短取消预算，仍核对原 source/identity、同一 root flock、armed/notfired/no writer、精确 typed 1800 秒/同一 deadline、回调未执行 Job0，并两次检查 owned units/jobs。它不延长或重启预约，不改信任、载荷或业务持久状态。

实际唯一取消命令（原板 root0700 文件；源与备份未导出）：

```text
/usr/bin/python3 /data/km3-m8-clear-rollback-m8-clear-20261110/completed_cancel.py --execute-completed-cancel --expected-deadline-us 187208775904
rc=0; before remaining_us=251008884
{"disarmed":true,"owned_timer_and_callback_inactive_or_absent":true,"owned_jobs_absent":true,"persistent_state_touched":false,"expected_deadline_us":187208775904}
```

完整原始 typed ListUnits/Jobs 大输出保留外部 `live-55-completed-cancel-root-go.log`（本目录仅 selected JSON + SHA 引用）。随后独立只读 `live-56` rc0：armed=false、disarmed=true、fired=false、writer=false；两次 typed ListUnits 均无 owned rows，ListJobs 均0，owned timer列表0。源、origin stages、备份及独占动作标记保留，无现场后台工作会话或活动写者。

最终 `live-57` 至 `live-61` 均 rc0：板端 core24401/RT24701/video24198，四服务 active/enabled，FIFO90/CPU4–7、实际发布及进程 ELF、配置/信任/私钥元数据均匹配；CAN0/1 DOWN/TX0、SYNCfalse；eth0/usb0 原连接 UUID 与 103/700 路由保持。服务器实际 SHA `263e09…`、PID1568995、readyz200、设备在线 age0.810997s、MemAvailable1453876kB，五站点及 KM2/容器/nginx快照与事前完全一致。最终 G30 实际安装 APK 精确 `4723a8911ed2c0498e3d9987c454c9cd71c74e2b8a23f5902afc2649946e8799`、同证书 `9e76304b1179aefc9f81ad46dc8e4be1e7d05bab93c01b4312f5597f8605612b`、主进程27582、PUBLIC/status/A-FRESH0/sessionPRESENT/未锁存。

最终 RT/core 路径 C 的固定设备 READ ONLY `devices.state_json` 样本 age0.116343s、boot `a519ba04-15ab-4a8f-878b-1d1e53eced9d`、mode mock、estop_state_known=true、当前未锁存/原因空；两个目标均 VALID，target 与 measured 的 output_percent/speed_mps 都为0。protobuf JSON 的缺省 false/空数组在原状态中会省略；只有 state_known=true 且当前 App 明示未锁存时，按冻结契约解释该缺省，未把未知状态当解除。磁盘 running 仍保留上一轮原原因，属于持久历史。内部 Submit/dispatch 计数及独立 stopped 布尔字段未测量，不能声称其为0/false；这里的现场直接证据是新鲜零输出和 CAN TX0，本地负向测试另证未停止实例会拒绝解除。

| 轮次 | 新审计 command_id | key 前缀 | 同卡 ACK / RESULT | command_id SHA256 |
| --- | --- | --- | --- | --- |
| 1 | `01a1c3c2-0bcd-7a70-8ad8-8f1a8981f7ba` | `0221f9` | 已受理 / confirmed、feedback_reached | `ce496e3ee4659f79d331d37ab25971fd488d826c3baeaea00b6c25278b5e7db2` |
| 2 | `01a1c3ce-2171-736d-bf59-8dc433b51ecb` | `0221f9` | 已受理 / confirmed、feedback_reached | `80b7066ac875d11f6f07b311ba33b48b982a3b40427695dfcfe9611cff8476e9` |

签名审计最终2条、km3:km3/0600/nlink1，文件 SHA `c7a78f9cdb5da9b8275787651a1cee0e4bd9ce3c587724073fbe34c0400ec434`；root审计最终3条、root:root/0600/nlink1，SHA `2e86018fa4feed8ee57ebe43d24e088d4fca2e71182750496f34ed9b5f942b0b`。解除意图、当前状态和同卡最终反馈三者分别保全。

边界：没有真实执行器发帧、NMT、硬件映射或网络改动；本次只核对 4G 备份路由保持，先前可选自动切换失败仍是 TODO，不能宣称自动故障转移通过。没有再跑已接受的 P0-1 服务器停机测试、部署或普通控制。源码最终仍为 `a48fe73bdc41f96bc51c74daf480d9bd927ea29c`，source identity 与原冻结清单一致；执行者未提交。

## 本地验证原始命令与结果

```text
cmake -S /home/zakiu/km3/server -B /home/zakiu/km3-artifacts/M8/clear-field/server-release -DCMAKE_BUILD_TYPE=Release -DKM3_SANITIZER=none -DKM3_BUILD_TESTS=ON -DKM3_TEST_POSTGRES=ON -DKM3_PQXX_PREFIX=/tmp/km3-m3-pqxx-native/prefix -DKM3_TEST_DEVICE_BUILD_DIR=/tmp/km3-mainframework-m2-host
rc=0
cmake --build /home/zakiu/km3-artifacts/M8/clear-field/server-release --parallel 2
rc=0
ctest --test-dir /home/zakiu/km3-artifacts/M8/clear-field/server-release --output-on-failure -V
rc=0; 12/12 CTest; 752 checks, 0 failures; process test 51 checks
python3 /home/zakiu/km3-artifacts/M8/clear-field/test_board_transaction.py
rc=0; 24 tests + 7 adversarial timer subcases
python3 /home/zakiu/km3-artifacts/M8/clear-field/test_g30_clear_field.py
rc=0; 17 tests
```

服务器与 common 的 53 个输入文件在构建前后 SHA 相同。原始输出及 argv/rc 分别在外部 `server-{configure,build,ctest}.{log,json}`。Release ELF SHA 为 `263e09b0642270da12e00dd6214b18c5a16c120b11cd65a13005a61f422c1d1b`；本机 file/ldd 确认为 x86-64，无 sanitizer 或共享 libpqxx 依赖。部署工具还会重新配置，最终现场 SHA 必须按实际产物记录。

设备调用现有 `deploy_board.build/package` 本地重建 Release/none/testsOFF，四个 ELF 与设备负责人最终冻结值一致；详见外部 `device-tool-build/build-{1,2}.log` 和 `device-package-manifest.json`。未运行设备程序。第一轮事务模拟缺少 `/data`，第二轮模拟目录 mode775 被守卫正确拒绝，原输出保留为 `board-mock-tests-attempt001/002.log`；补齐可信临时 fixture 后通过；没有修改真实状态或删减断言。

## 部署前只读预检（历史基线）

板端身份、boot、M7 current 与配置 SHA 保持原值；四服务 active/enabled，只有软件 mock，CAN0/1 DOWN、TX0、SYNCfalse。锁存 running、原因空；root 审计2条、签名审计尚不存在。原信任仅1把密钥，前缀 `0221f9`，没有 capability；文件 root:999/0640/nlink1。私钥仅读取元数据，没有打开、散列或复制内容。eth0 主路由 metric103，usb0 备份 metric700/.43.100，未更改网络。

VPS M7 process1556355、readyz200，数据库只读查询设备 online，样本年龄0.998秒。G30 当前 PUBLIC_APP、路径A FRESH/0秒、sessionPRESENT；读取的公开安装 APK SHA `bf0926b6220a6c04e476a2dc4e76052fedae8c72ccb7c47bb67647c62d778fc4` 与候选 `4723a8911ed2c0498e3d9987c454c9cd71c74e2b8a23f5902afc2649946e8799` 使用同一证书 `9e76304b1179aefc9f81ad46dc8e4be1e7d05bab93c01b4312f5597f8605612b`。UI 原文只在 RAM 分类，未导出 XML、日志或私有数据。

## 独立回滚与接受边界

事务预备在原板 root0700 目录保存原信任 root0600，先预约1800秒回滚，再允许停止部署。计时器要求精确原始 D-Bus 类型、时长、deadline、剩余余量、回调路径/argv及未执行 Job0；只读文本“waiting”不足以通过。失败回滚先在共享锁内登记 fired 并使用 pidfd 冻结/终止精确登记的部署或授权进程及后代，再停止业务服务；原进程缺失/复用或终止不可证实则保留明确 STOP，不冒称已经隔离写入。只有原信任或本次唯一候选 SHA 才可恢复；先恢复原信任再恢复 M7 载荷，旧业务服务保持停止。latch、replay 高水位、所有审计与私钥不被恢复或清空。此边界是安全停止，不承诺旧服务自动健康启动。

App 一次急停、两次解除均需预先消耗独占标记。解除成功需新增审计的 command_id 对应同一张 UI 卡内 ACK受理与 confirmed/feedback_reached RESULT，并结合 RT新鲜 mock/未锁存/实例停止和 CAN0；旧命令记录或 durable_clear_intent 本身不算成功。本地模拟测试与上述两轮软件 mock 现场证据分别记录；不能扩展为真实执行器验收。
