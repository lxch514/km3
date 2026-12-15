# P0-1 Android：代理 5xx 与登出迟到写回（本地修复）

结论：本地复现并修复了一个与正式 App 离线冷启动失败相符的原因；**尚未部署/实机复验**。现场只记录到服务停止及恢复时的 HTTP 503 和公开 UI，未采集 App 收到的正文，不能声称已证明那一次正式 App 收到了 HTML/空正文。

## 原因与最小修复

- `ServerLink.kt:196-212` 原来对 HTTP >=500 只发出 `ServerUnavailable`，随后仍按严格 JSON 解析正文。停止上游服务时，代理可能返回 HTML 或空正文；解析会抛出 `IllegalArgumentException`/`IllegalStateException`。
- `ServerLink.kt:144-151` 将这两类异常当作无效身份，执行 `tickets.writeBearer(null)`；`LocalStore.kt:113-118` 会同时删除加密会话包。`DefaultConsoleRepository.kt:124-134` 的恢复任务读取不到候选票据后退出，因此服务恢复也没有后续身份验证。
- 修复一：HTTP >=500 在解析正文前发出原有 `ServerUnavailable` 并抛出 `ServerFailure(EHTTP_<status>)`（IOException）。不读取或信任这类正文。原有 1/2/4/8/16/30 秒有界退避重新验证 `/users/me` 与 `/devices`；没有修改恢复间隔、协议、鉴权、角色、设备授权列表、状态新鲜度或普通控制门槛。
- 修复二：真实文件 DataStore 复现了 initialize 等待 `/users/me` 时执行 logout，随后迟到身份响应无条件写回已删除会话包的竞争。Repository 代次检查原本可以阻止 UI 发布，却不能撤销 ServerLink 先前的持久化写入。`ServerLink.kt:152-153` 改用 `TicketStore.replaceSession`；`LocalStore.kt:99-111` 在事务外解密/加密，在 DataStore 原子 edit 内比较原密文并替换。登出或新登录改变存储后，旧恢复返回 null，不再创建或覆盖会话包。没有在网络或 TEE 工作期间持有该事务；不支持原子替换的旧适配器默认拒绝恢复。
- 401 分支仍在 5xx 分支之前，4001 WebSocket 清票逻辑保持原样；无效身份/角色、到期、改服务器源、主动登出处理均保持原样。

## 与正式 M7 APK 的源码关联

`source-linkage-before.json` 逐项比较 M7 `source-final-SHA256SUMS.txt` 中 10 个主 Kotlin 文件，全部与修复前源码一致，包括 ServerLink、Repository 和 LocalStore。M7 `log-sink-scope-audit.json` 把该最终源码清单关联到正式 APK SHA256 `4cc3f14edde6dacfec25f2a652aa4927df561625151de4a529e70548381aadea`。本地固定 M7 APK 再算 hash 仍为该值。此关联依据已有构建清单与源码 hash，不是对 G30 私有数据或网络流量的读取。

## 回归方法与原始结果

新增 `ProxySessionRecoveryTest.kt`，3 个用例分别输入 HTML502、HTML503、空503，第 4 个用例控制 initialize/logout 的迟到身份响应。用例使用真实文件 DataStore、真实 ServerLink 和 Repository，先落盘**公开合成**会话；代理用例还关闭/重建进程对象。HTTP 与 WebSocket 由隔离夹具提供，不访问任何网络，不使用真实票据/密码/私钥。伪加密仅验证持久化管线，不声称验证 Android Keystore 本体。

断服阶段断言：无会话/授权列表、普通控制被拒、A 保持连接、急停入口可用且合成急停经 A 发出、会话包与候选票据保持原值。代理恢复后，同一 Repository 在后台重试中恢复实时身份、设备列表和中转，A 无重连，没有调用登录。

原始命令均在 `/home/zakiu/km3` 运行：

```text
JAVA_HOME=/usr/lib/jvm/java-17-openjdk-amd64 android/gradlew -p android --offline --no-daemon --max-workers=2 :app:testDebugUnitTest --tests com.km3.console.data.ProxySessionRecoveryTest
```

- `proxy-regression-red.log`：rc1，测试夹具导入错误，未运行回归；已保留。
- `proxy-regression-red002.log`：rc1，3/3 失败于夹具跨进程错误地新建签名身份导致计数缺失；已保留。改为保留同一合成签名身份，模拟 Android Keystore 跨进程身份一致性，未改生产代码。
- `proxy-regression-red003.log`/`.xml`：rc1，3 tests / 3 failures / 0 errors；三个用例均在“应保留 StoredSession，实际 null”断言处失败。这是生产缺陷的有效红灯证据。
- `proxy-regression-green001.log`/`.xml`：应用最小 5xx 分类修复后 rc0，3 tests / 0 failures / 0 errors。
- `logout-race-red001.log`/`.xml`：在代理修复已通过的基础上增加真实存储竞争回归，rc1，1 test / 1 failure / 0 errors；明确失败于“迟到身份响应不得恢复已登出票据”断言。
- `session-race-green001.log` 与两个对应 XML：原子条件写回修复后运行 ProxySessionRecoveryTest 和 AtomicSessionStoreTest，rc0，7 tests / 0 failures / 0 errors。三个原子存储测试分别验证正常身份降权刷新、加密暂停期间登出完成后拒绝重建、加密暂停期间新会话写入后拒绝覆盖。后两者同时证明没有在加密等待期间持有 DataStore edit。

```text
JAVA_HOME=/usr/lib/jvm/java-17-openjdk-amd64 android/gradlew -p android --offline --no-daemon --max-workers=2 :app:testDebugUnitTest :app:assembleDebug
rc=0
BUILD SUCCESSFUL in 17s
unit tests=174 failures=0 errors=0 skipped=1
```

最终结果为 `full-offline002.log`、`verification-summary.json` 和关键套件 XML；7 个新增测试。原有 167 个用例（含 1 个既有跳过）全部保留；现有测试文件与 HEAD 字节一致，未删除或放宽任何既有断言。旧的 `SessionRecoveryTest` 验证单任务及最大 30 秒退避和登出代次；`SessionRestoreTest` 保留无效角色/用户变化/401/到期等拒绝路径；`ServerLinkTest` 保留 401、4001、传输异常与 JSON503 覆盖。新增用例使用合成路径 A，不是以太网或真实急停验收。原 170 测试代理修复中间态的 `full-offline001.log`、`PROXY-INTERMEDIATE-REPORT.md`、`proxy-intermediate-verification-summary.json` 与 APK 均保留，不能误当作最终 174 测试产物。

## 产物、边界与清理

```text
/home/julie/km3-artifacts/M8/session-fix/km3-console-session-fix-final-debug.apk
SHA256=bf0926b6220a6c04e476a2dc4e76052fedae8c72ccb7c47bb67647c62d778fc4
/home/julie/Android/Sdk/build-tools/34.0.0/apksigner verify --print-certs <上述 APK>
rc=0
Signer #1 certificate SHA-256 digest: 9e76304b1179aefc9f81ad46dc8e4be1e7d05bab93c01b4312f5597f8605612b
```

与要求的 DEBUG 证书相同。M7 固定 APK 未覆盖。没有 ADB、SSH、现场停启、安装、网络改动、私有 prefs/token/logcat 读取，没有 stage/commit 或公共协议修改。测试临时 DataStore 目录由 `finally` 删除，夹具协程与 HTTP 线程池关闭；构建缓存、交付 APK 与失败/成功日志有意保留。

最没把握之处：本地复现证明缺陷存在且修复有效，现场那次具体 HTTP 正文未知，仍须安装后执行一次有有效缓存候选票据的同场景验收。旧 APK 可能已删除本地候选票据，服务端票据元数据仍有效并不证明 App 本地还保留它。若本地票据已被旧实现删除，本补丁不能从服务端凭空取回，实测前仍需用户自行登录建立新的候选会话。

迟到写回问题是通过本地合成并发场景独立复现的第二个缺陷，没有把它冒充为本次现场未登出场景的失败原因。当前覆盖的是恢复响应对会话包的原子更新；不声称已穷尽所有登录/登出、HTTP 错误、系统取消与持久化的并发排列。
