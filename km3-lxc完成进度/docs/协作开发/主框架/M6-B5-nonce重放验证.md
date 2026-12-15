# M6 B5 已签名旧挑战跨连接验证

当前交付是本地已编译、已测试的单次候选方案；真实 nonce 否定验收尚未执行。主会话在 UTC 2026-11-08 05:41:24 完成了独立的板端/VPS 只读预检，记录在 [B5-nonce-preflight001](证据/ARCHIVE-INDEX.md#entry-1c03cea2c6f424b17501)。本次子任务没有进行 ADB、SSH、网络连接、真实设备密钥签名、服务操作或物理设备操作。

需要证明的具体性质：服务器曾向连接 A 发出挑战；设备现有 Ed25519 密钥为 A 的 F4 输入生成有效签名；随后连接 B 收到不同 nonce 的新挑战，发送已保存的完整旧认证报文 A，应得到 `EUNAUTHORIZED`、WebSocket close `4001`，并在准确登记设备 ID 下新增 `challenge_mismatch` 审计。A 只收挑战后关闭，从未发送认证，不能据此声称重放了“此前认证成功的报文”。

## 实现和配置

- [device_auth_nonce_probe.cpp](../../../tools/testing/device_auth_nonce_probe.cpp) 是独立签名器，直接调用现有 `common` 的 `AuthenticationInput`、`SignEd25519` 和 `VerifyEd25519`，没有网络或业务命令入口。
- [b5_nonce_replay.py](../../../tools/testing/b5_nonce_replay.py) 默认只输出离线方案；执行需要冻结方案的准确 SHA256 和独占结果目录。
- [site.json](证据/ARCHIVE-INDEX.md#entry-7498052154756a643e34) 保存全部具体站点地址、端口、设备 ID、配置/服务/私钥路径、设备公钥及现场 SHA。源代码没有具体站点值。该配置引用并绑定主会话独立预检的两份公开回执 SHA；执行前仍重新获取现场状态。
- [冻结方案](证据/ARCHIVE-INDEX.md#entry-d0399b17f7dbd6c34dd1) 包含完整 SSH argv、板/VPS Python 查询、上传/签名/清理命令、WSS 序列、配置内容及哈希、源码哈希、[编译输入](证据/ARCHIVE-INDEX.md#entry-ff56ef59624e399c39b2)和 ARM64 产物哈希。

签名器作为 root 的独立短命进程运行；新建目录是 root:root `0700`，程序 `0755`。读取设备私钥前先禁用 core dump；使用逐层 `openat(O_NOFOLLOW)`，验证文件为单链接普通文件、原始 64 字节、`0600`、配置指定 UID。读取前后 `fstat` 比对 inode、设备号、大小、权限、所有者、mtime/ctime。私钥 seed 派生的公钥必须与原始 64 字节后缀一致，且公钥 SHA256 必须等于已审查登记公钥。两个私钥缓冲区使用 `sodium_mlock`，析构 `sodium_munlock` 清零；错误只输出固定文案，成功只输出公开签名和公钥 SHA。

stdin 仅允许 `{device_id,nonce,ts}` 三个字段，限制 2048 字节，拒绝重复字段、额外字段、错误设备、非标准 32 字节 nonce、错误时间戳和过旧/未来时间。签名用途固定为 `km3-auth-v1\0 + device_id + \0 + nonce32 + \0 + ts`。没有创建密钥、导出私钥、读取进程环境、读取服务器密码或登记公钥的步骤。

## 单次执行边界

1. 重新检查板序列号、设备/配置 SHA、登记公钥、板服务/VPS 服务及 ELF/PID、在线心跳新鲜度、设备私钥的元数据、信任/重放状态的公开哈希。VPS 可用内存必须至少 307200 KiB。SQL 使用 PostgreSQL 本地 peer 角色，`BEGIN READ ONLY` 和 3 秒 statement timeout。
2. 在配置指定前缀下创建冻结方案中的唯一新目录、上传准确 ARM64 文件、校验 SHA、设置权限。上传、签名、清理三条命令均在操作前再次核验 root、板序列号及设备配置 SHA。没有原文件覆盖、配置修改或原服务安装步骤。
3. 再次检查板和 VPS 状态。建立 WSS A，仅发送 `hello`，保存公开挑战 A，立即关闭 A。然后只调用一次板端签名器，主机用刚核验的登记公钥验证该签名。
4. 建立 WSS B，仅发送 `hello`，取得不同的 nonce B。B 发送前必须同时满足：从收到 A 挑战起的主机单调时钟不超过 3000 ms；A 的服务器发出时间保守上界不超过 3000 ms；B 建连总时长不超过 2000 ms。服务器默认认证和挑战期限均为 5000 ms，并在执行前精确核对。服务器时间上界以签名前 SELECT 的 `server_epoch` 加“从该查询 SSH 请求开始以来”的主机单调时长估算，将查询往返开销计入保守上界。基础签名器的 30 秒输入时间限制不改变这些发送闸门。
5. 只发送一次完整旧认证 A，发送字节与保存报文字节相同。任何闸门失败都不发送当前 B 的有效认证，不重试，不发送业务命令。记录发送前实际三个时间预算值、报文 SHA256、拒绝响应及 close 码。
6. 前后核验命令/设备/登记公钥计数、全局认证成功数和该设备最新成功认证审计 ID，要求保持一致；板/VPS 的 PID、ELF、配置、受保护状态及 key 元数据保持一致，板仍在线且心跳新鲜。要求只有一条本次设备认证审计，准确匹配登记 ID、`challenge_mismatch` 和执行时间范围。前端人工隐藏 TTY 登录可能同时增加未信任 `user_public_keys` 行，该计数只记录增量，不作为设备会话替换或本次探针改动的证据。
7. 收集失败后状态，即使出现意外消息/超时也不发送新的认证。只按身份及产物 SHA 闸门删除本次上传文件和空的唯一目录；未知上传/清理结果保留现场，不盲目删除。关闭范围仅限本次 A/B 连接。

TLS 固定 1.3，使用系统 CA 和配置中的主机名校验；HTTP 101/Upgrade/Connection/Sec-WebSocket-Accept 都需匹配。客户端帧掩码、ping/pong、close 及长度上限均有检查。意外 `auth_ok` 或任意业务消息的正文被抑制，禁止将会话内容写入证据。以冻结方案 SHA 为键的独占 marker 在首次 SSH 前消费，复制方案或更换结果目录也不能复用同一方案执行。

## 本地验证

ARM64 构建命令（仓库根目录）：

```sh
/usr/bin/aarch64-linux-gnu-g++ -std=c++17 -O2 -Wall -Wextra -Wpedantic -Werror \
  -Wno-error=deprecated-declarations -Icommon/include \
  tools/testing/device_auth_nonce_probe.cpp common/src/security.cpp common/src/error_code.cpp \
  /usr/lib/aarch64-linux-gnu/libsodium.a /usr/lib/aarch64-linux-gnu/libcrypto.so \
  -o /tmp/km3-b5noncecandidate-20261108/device-auth-nonce-probe-arm64
```

[构建回执](证据/ARCHIVE-INDEX.md#entry-d28a9928b49c31680b6d) rc0；[stderr](证据/ARCHIVE-INDEX.md#entry-64ae913a5b0e43458488)保留现有 common P-256 OpenSSL 3 弃用警告，新签名器在 `-Werror` 下无警告。初次绝对 `-I/opt/docsagent/common/include` 被本环境 cc1plus 判为不存在（rc1），随后改用仓库相对 include；随后全量 `-Werror` 被现有 common 弃用警告阻断（rc1），最终仅该类警告不升级为错误，没有修改 common 源码。失败摘要保存在[记录](证据/M6/B5-nonce-replay/local-prep/earlier-build-failures.md)。

[readelf 回执](证据/ARCHIVE-INDEX.md#entry-15a91256b203059104e6) rc0，产物为 AArch64 ELF64 PIE，使用现有静态 libsodium，动态依赖 libcrypto.so.3/libstdc++/libgcc_s/libc。没有在板端执行此产物。

`python3 -B -m unittest tools.tests.test_b5_nonce_replay -v`：[回执](证据/ARCHIVE-INDEX.md#entry-e38c7ae7c5af00168399) rc0，[原始输出](证据/ARCHIVE-INDEX.md#entry-76574653b5f391ed8384)为 `Ran 25 tests in 4.046s`、`OK`。测试使用本机临时生成的密钥，私钥文件只存在临时私有目录并已删除；覆盖有效 F4 签名、公钥/UID 绑定、symlink/hardlink/FIFO/权限/损坏文件、错误信息抑制和用途限制、3 秒 A/2 秒 B 预算、同 nonce 拒绝、旧字节只发送一次、意外成功正文抑制、帧格式、低 VPS 内存配置拒绝、所有写文件命令重复身份检查、冻结方案篡改拒绝、准确审计和会话保护。默认 dry-run 的网络与子进程 API 被测试替换为立即抛错，仍 rc0；缺少批准方案的 `--execute` 也不会触网或启动子进程。

## 冻结指纹与主会话入口

| 对象 | SHA256 |
| --- | --- |
| 方案 | `104b896ee7aba2378e8bbb60fd4b420a5d0c413b440529160559631c46b5d104` |
| 主机脚本 | `40bd81b9bda7d418e5a8f5ee746d9d82d3b1e58b7cd7d4b6c793281f7510400d` |
| 签名器源码 | `e0ecf1a2a682fcb4b47df2b9cccf520137e214c586f1838aab60c5472241e19d` |
| ARM64 产物 | `d8aa6de4835b3c748efb9804b5ee2f302d615583abcc4439e008fe3e74753369` |
| 站点配置 | `e3fbf6aea4fc7b604c9c375f7128f33158d90912403b0faa638404377369252a` |

离线复核入口：

```sh
python3 -B tools/testing/b5_nonce_replay.py \
  --site docs/协作开发/主框架/证据/M6/B5-nonce-replay/site.json \
  --plan docs/协作开发/主框架/证据/M6/B5-nonce-replay/local-prep/plan.json
```

主会话审查上述准确方案后，单次执行入口为：

```sh
python3 -B tools/testing/b5_nonce_replay.py \
  --site docs/协作开发/主框架/证据/M6/B5-nonce-replay/site.json \
  --plan docs/协作开发/主框架/证据/M6/B5-nonce-replay/local-prep/plan.json \
  --execute --approved-plan-sha256 104b896ee7aba2378e8bbb60fd4b420a5d0c413b440529160559631c46b5d104 \
  --output docs/协作开发/主框架/证据/M6/B5-nonce-replay/run-001
```

当前没有真实 nonce 执行回执或消费 marker；保留本地 ARM64 候选与公开证据供主会话审查。没有提交、生产源码变更或 C6 输入变更。真实验证结果应由主会话在执行后另行记录，不能用本地测试替代。


## 实际执行与独立离线核对

冻结计划 `104b896ee7aba2378e8bbb60fd4b420a5d0c413b440529160559631c46b5d104` 已执行一次，不再重试。运行时间 2026-11-08 05:53:39.578–05:53:44.169 UTC；[原始 result.json](证据/M6/B5-nonce-replay/run-001/result.json) 为 **rc=1**，9 项 SSH 回执均 rc=0。原因是末尾 `datetime.fromisoformat` 无法解析 PostgreSQL 的五位小数秒时间戳 `2026-11-08T13:53:42.84711+08:00`；原始失败不改写，不称整段脚本通过。

主会话从保存的公开回执独立重算 F4 签名输入、验证登记 Ed25519 公钥下的签名，并用标准 `datetime.strptime(..., %Y-%m-%dT%H:%M:%S.%f%z)` 独立解析审计时间。审计时间 1794117222.84711 位于前后 SQL 取证窗口 [1794117222.24784, 1794117223.2889] 内，所有原有计数、原因、时间和状态守卫均逐项复核，没有删除断言。

实际取得的限定证据：

- A 的签名有效，旧 A 的 nonce、ts 原样发送到不同 nonce 的新 B；A 从未认证，B 只发一次旧 auth。
- 服务端返回 `EUNAUTHORIZED`、关闭码 4001；对应登记设备新增唯一 `device_auth_failed/challenge_mismatch` 审计 id10。
- A 时间上界 942.471ms、收到 A 后经过 480.207ms、B 建连后经过 82.982ms，均在冻结的 3s/2s 预算内。
- 板端前后快照完全相同，包含 boot/PID/ELF/config/信任与防重放文件/密钥元数据；服务器配置和进程相同，设备及命令表计数未增，成功认证计数保持4、最新成功认证id9，板子后测 online、心跳年龄0.616s。
- 上传的精确 SHA 工具与空的唯一目录已按守卫删除；没有 ADB、服务重启、登记或信任变更、业务命令或物理帧。C6 的193项源码仍匹配。

[root 原始 rc1 审查](证据/ARCHIVE-INDEX.md#entry-3a9b31be14a251bb2a0e)、[root 最终独立公开证据核对](证据/ARCHIVE-INDEX.md#entry-bc2f56524169204d0e5d)。结论仅证明有效的已发出 challenge A 签名不能跨新 challenge B 认证；不声称 A 曾经被接受，更不扩展为全部认证边界通过。

本地时间解析修正子任务被平台自动安全审查以潜在网络安全风险拒绝，修正未完成，未改用其他线路重试；消费过的旧计划、source pins、原始 rc1 和回执保持不变。工具不能作为当前全绿可重用入口交付。实际用户登录、App恢复、完整指纹人工核对及后续M6仍待完成。
