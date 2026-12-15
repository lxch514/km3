# 部署回执：/overview/ 改为「登录后可见」（应用内受保护路由）

本文中的四张 `tmp-overview/e2e-gate-1/2`、`tmp-overview/e2e-register-1/2` PNG 是历史人工回执的本机附加材料，未入库，干净克隆不保证可取得。本次整理未重新部署、线上测试或截图复验；下述次数、结果与镜像 SHA 均为历史记录。

- 执行时间：2026-11-05 22:20–22:40 CST（服务器时钟 14:20–14:40 UTC）
- 执行者：auth-gate（teammate；共享任务 `task-8`）
- 目标机：`root@47.102.210.95`（SSH 密钥，BatchMode）
- 变更面：看板应用 `apps/server` 三处最小改动 + 宿主 `/var/lib/km3-driver-dashboard/data/overview/` 新增 + 入口片段 `km3.conf` 同 inode 回滚 + 看板容器以新镜像重建。
  未碰 km2 任何容器/证书/配置，未重启 rtmp-server（只 reload），未改 `/root/rtmp/nginx.conf`，未改 DNS/证书。

## 1. 应用内门禁（代码）

| 文件 | 变更 |
| --- | --- |
| `apps/server/src/overview.ts` | **新增**（110 行）：`createOverviewRoutes({ root, hasSession })` |
| `apps/server/src/overview.test.ts` | **新增**（152 行）：10 个用例，真实 Better Auth + 真实 SQLite + 临时目录真实文件 |
| `apps/server/src/index.ts` | +13/−1：在 SPA 的 `serveStatic` / `app.get("*")` **之前** `app.route("/", createOverviewRoutes({ root: dirname(databasePath)/overview, hasSession }))` |

行为（`GET /overview/*`）：

1. **路径收敛先于鉴权**：`decodeURIComponent` 还原 `%2f`/`%2e`（Hono 的 `c.req.path` 用 `decodeURI`，保留保留字转义，故必须自己解码），再 `path.resolve(root, 相对路径)` 必须落在 `root + path.sep` 内，否则 **404**；匿名也是 404，且不 stat、不查库 —— 不泄露文件是否存在。
2. **鉴权**：`auth.api.getSession({ headers })` 为 null → `302` 到 `/login?redirect=<encodeURIComponent(path)>`（**相对 Location**，不写死域名）。
3. **探测文件**：`stat`，不存在 / 不是普通文件（目录取 `index.html`）→ **404**，显式返回，不落到公开 SPA 兜底。
4. **输出**：`serveStatic({ root, path })`（自动 Content-Type，支持 HEAD/Range），额外 `X-Robots-Tag: noindex, nofollow` 与 `Cache-Control: no-cache`（沿用旧 nginx 静态托管的 no-cache 语义）。
5. `GET /overview`（无尾斜杠）→ `302 /overview/`。

未改 `/api` 行为、未改 UI、未加依赖。`databasePath = /data/dashboard.sqlite` → 文件根 = `/data/overview`。

## 2. 测试（真实输出摘要）

```
$ vp test --project unit
 ✓ |unit| apps/web/src/lib/hardware-model.test.ts (5 tests)
 ✓ |unit| apps/server/src/env-policy.test.ts (15 tests)
 ✓ |unit| apps/server/src/overview.test.ts (10 tests)
 Test Files  3 passed (3)      Tests  30 passed (30)

$ vp test --project integration
 ✓ upgrade 1 / hardware 27 / bootstrap 12 / security 39 / inventory 8
 Test Files  5 passed (5)      Tests  87 passed (87)

$ vp lint apps/server/src/{overview,index,overview.test}.ts
Found 0 warnings and 0 errors.

$ vp run knip
（无未使用导出/依赖）
```

新增用例覆盖：匿名文件/目录索引/不存在文件 → 302 且 Location 精确；无尾斜杠补斜杠；已登录 → 200 + text/html + noindex + no-cache + 正文；已登录目录索引 → 200；`/overview/..%2f..%2fetc%2fpasswd`、`%2e%2e` 形态、`//etc/passwd` → 匿名与已登录**均 404**；已登录不存在文件 → 404（不回落 SPA）。

**e2e 未能运行**（如实说明）：`vp run test:e2e` 7 个用例全部在 `browserType.launch` 失败 —— `Executable doesn't exist at ~/.cache/ms-playwright/chromium_headless_shell-1248/...`（本机未安装 Playwright 浏览器，下载需联网）。失败发生在打开页面之前，与本改动无关，但本回执**不主张 e2e 通过**。

## 3. 镜像与容器

| 项 | 值 |
| --- | --- |
| 构建 | `vp run build` → `apps/server/dist`（`dist/index.mjs` sha256 `537d297444a7669ff6d912c779153fb14c123429daf7a26c22fdfa7c048f16e0`） |
| 镜像 | `docker buildx build --load --pull=false --network=none --provenance=false --build-context runtime-material=…` |
| 新 image ID | `sha256:2b9b50ab04407a48d03ffefdecd6bebaf1044e67b959ca2ff1e9272c9457aac9`（tag `km3-driver-dashboard:overview-gate-node26`，81,704,186 B） |
| 旧 image ID | `sha256:9a47ef2710af951199f924796c153fb836223191e6747ae402984df10bbb59b6`（悬空镜像，仍在服务器上，可回滚） |
| 包 | `/tmp/km3-driver-dashboard-overview-gate.tar.gz` 81,134,155 B，sha256 `5e3cbacef492fefd0b8f5483c8e4c01fa659370e035e0aa6eb0ddf623b9e045a`（远端落地后复验一致） |
| 远端 load | `Loaded image ID: sha256:2b9b50ab04407a48d03ffefdecd6bebaf1044e67b959ca2ff1e9272c9457aac9`（按 ID save 故 load 后为 untagged，ID 与本机一致） |
| 本机隔离冒烟 | `--user 10001:10001 --read-only --cap-drop ALL --security-opt no-new-privileges:true --tmpfs /tmp … --network none`：health `200 {"identity":"km3-driver-dashboard","status":"ok"}`，匿名 `/overview/` → `302 /login?redirect=%2Foverview%2F`，UID 10001，`/data` 0700 |
| 旧容器 | `ed8fb25d8a3bded5a3fe9ac70cbcd05ca915d166c9e04da469756600566d6cab` |
| 新容器 | `a112b06b66d71ca5bb4220d60f180d3323f4d0cbab01e502c873561f196bd11e`（healthy） |
| 重建方式 | 既有 release 目录的 compose：`cd /opt/km3-driver-dashboard/releases/0ee1967 && KM3_IMAGE=<新ID> docker compose --env-file /dev/null up -d`（保留 compose labels，含 `project.environment_file=/dev/null`） |

重建前后 `docker inspect` 逐字段 diff（排除 Id/Image/Hostname/State/NetworkSettings/compose config-hash），**只有** `Config.Image`、`com.docker.compose.image`、`config-hash`、`ImageManifestDescriptor.*` 变化；以下全部保持不变：

```
USER=10001:10001 READONLY=true CAPDROP=["ALL"] SECOPT=["no-new-privileges:true"]
PIDS=128 MEM=536870912 CPUS=500000000 INIT=true PORTS={} STOP_TIMEOUT=30
RESTART=unless-stopped NET=km3-private(aliases: km3-driver-dashboard, app)
TMPFS={"/tmp":"rw,noexec,nosuid,size=32m,mode=0700,uid=10001,gid=10001"}
LOG={"Type":"json-file","Config":{"max-file":"3","max-size":"10m"}}
MOUNTS=[{"/var/lib/km3-driver-dashboard/data" -> "/data", RW=true}]
ENVKEYS=[BETTER_AUTH_SECRET,BETTER_AUTH_URL,DATABASE_URL,DEPLOYMENT_MODE,HOST,LD_LIBRARY_PATH,NODE_ENV,PATH,PORT]
HEALTHCHECK/CMD 与重建前逐字节一致
```

补充：容器内 `node -e 'fs.statSync("/data/overview/km3-overview.html")'` 以 UID 10001 通过（size=854743），证明静态文件可被运行用户读取。

## 4. 静态文件（宿主 bind mount，不入镜像）

`/var/lib/km3-driver-dashboard/data/overview/` — 目录 755 root:root，文件 644 root:root：

| 文件 | 字节 | sha256（上传后 = 仓库源文件） |
| --- | ---: | --- |
| `index.html` | 1301 | `8ceaba184a5b689cea6f437bac669fc453fccf64f4b2a2e4ba8e6b597a85ab45` |
| `km3-overview.html` | 854743 | `3cff634be0de33440f6cc078be0c37eaf82b6c79addc8c3e156e18d53de538ba` |
| `km3-device-layer.html` | 879423 | `3bc08a562a68df0c1b58af8c934883cd3f5b1511b500855705d16b1025b1d531` |
| `robots.txt` | 35 | `ef69ae27a8726182b3e88e6bd404420f94bc365de1ddc658f6cdbf34fbb78c46` |

`index.html`/`robots.txt` 已按「以仓库为准」补进仓库 `docs/架构设计/system-overview/`，与线上旧版**逐字节一致**（同样式落地页）。两个架构图 HTML 直接取自仓库同名源文件。

## 5. 入口 Nginx 回滚（去掉 /overview/ 静态块）

| 项 | 值 |
| --- | --- |
| 改前 | `8342094ad50f4b698264948ef68f46ffd4694488066b76f9c71c9da12b90ca68`（2345 B，含 11 行 /overview 静态块） |
| 改后 | `6668f959807b0318856bb820f1cd16650eaf095c3332e9c7ede8e8e948532306`（1929 B = 备份） |
| 写法 | `cat km3.conf.bak-20261105-212605 > km3.conf`，**同 inode 788341**（未 mv，容器仍读同一文件） |
| 校验 | `docker exec rtmp-server nginx -t` → `test is successful`（T_EXIT=0）后才 `nginx -s reload` → `RELOAD_EXIT=0` |
| 主配置 | `/root/rtmp/nginx.conf` sha256 `ffd920eb8e466ff5e5f11ee671660e8441f5a665571fef21319d13015d491f6f` **未变** |
| 未重启 | rtmp-server `Up 6 weeks`、km2 四个容器 `Up 7 weeks / 3 months` 全未动 |

旧静态目录 `/root/rtmp/certs/overview/`（4 个文件）**保留未删**，供回滚。

反代链路：`proxy-common.conf` 未改动（`Host km3.robot.klnzz.com`、`X-Forwarded-Host`、`X-Forwarded-Proto https`、`X-Forwarded-For $remote_addr`、`X-Real-IP`、`Forwarded ""`）。重定向是相对 Location，不依赖这些头；且 `X-Forwarded-For` 不被 Better Auth 信任（`ipAddress.ipAddressHeaders=["x-km3-auth-client"]`，Nginx 不设置），无副作用。

## 6. 验收（真实输出，本机执行，2026-11-05 22:30 CST）

```
=== 1) 匿名 HEAD https://km3.robot.klnzz.com/overview/ ===
HTTP/1.1 302 Found
location: /login?redirect=%2Foverview%2F

=== 2) 匿名 HEAD /overview/km3-overview.html ===
HTTP/1.1 302 Found
location: /login?redirect=%2Foverview%2Fkm3-overview.html

=== 2b) 匿名 /overview（无斜杠）===
HTTP/1.1 302 Found          location: /overview/
=== 2c) 匿名 /overview/robots.txt ===
status=302 redirect=https://km3.robot.klnzz.com/login?redirect=%2Foverview%2Frobots.txt

=== 3) /login ===
status=200 type=text/html; charset=utf-8 size=660

=== 4) / 与 /api/health ===
root status=200 type=text/html; charset=utf-8
{"identity":"km3-driver-dashboard","status":"ok"}
SPA asset /assets/index-C7vbqt3c.js -> 200 text/javascript

=== 5) 容器 ===
HEALTH=healthy USER=10001:10001 READONLY=true CAPDROP=["ALL"] SECOPT=["no-new-privileges:true"]
PIDS=128 MEM=536870912 CPUS=500000000 INIT=true PORTS={} RESTART=unless-stopped IMAGE=sha256:2b9b50ab...

=== 6) km2 四域回归 ===
dev.robot.klnzz.com      200
staging.robot.klnzz.com  200
prod.robot.klnzz.com     200
admin.robot.klnzz.com    302
km3 TLS: CN=km3.robot.klnzz.com notAfter=Feb 2 06:10:50 2027 GMT（未变）

=== 7) 目录穿越 ===
/overview/..%2f..%2fetc%2fpasswd          -> 400   (Nginx 直接拒绝：编码斜杠/上跳)
/overview/%2e%2e%2f%2e%2e%2fetc%2fpasswd  -> 400
/overview/../etc/passwd（原始 ..）        -> 200   （见下：返回的是公开 SPA 壳，不是文件）
/overview/../../../../etc/passwd          -> 400
/overview/%2e%2e%2f..%2f..%2fetc%2fpasswd -> 400
/data/dashboard.sqlite                    -> 404

=== 8) 跟随重定向 ===
follow /overview/ -> final=https://km3.robot.klnzz.com/login?redirect=%2Foverview%2F status=200
```

**关于第 7 项的如实说明**：入口 Nginx 在 URL 规范化阶段就把 `%2f`/`%2e` 形态的穿越拒为 **400**（比 404 更早拒绝，请求到不了应用）；应用层自身的穿越拦截为 **404**（证据见第 2 节单测与第 7 节本机复现）。`/overview/../etc/passwd` 这类「原始两点」会被 Nginx/Node 的 URL 规范化改写成 `/etc/passwd`，因此走的是公开 SPA 兜底：实测 200、**660 字节、sha256 与 `/login` 的 SPA 壳完全相同、正文无 `root:`** —— 即返回的是看板 SPA 外壳，不是任何骨架文件，更不是 `/etc/passwd`（旧静态托管时代同样如此，因为该路径本就不在 `/overview/` 前缀下）。

## 7. 「登录后可见」的正向路径：本机实测 + 用户生产复核

生产上没有账号口令，**我没有在线上做登录后的正向验证**，不做任何声称。改为在本机用**同一份构建产物**（`apps/server/dist`，与镜像内 `/app/dist/index.mjs` sha256 完全一致：`537d2974…`）起临时实例，真实 Better Auth 登录后实测：

```
DATABASE_URL=/tmp/ov-gate-test/data/dashboard.sqlite PORT=4699 HOST=127.0.0.1 \
DEPLOYMENT_MODE=native NODE_ENV=development BETTER_AUTH_SECRET=<随机48> node apps/server/dist/index.mjs
（账号用 dist/create-account.mjs 建，浏览器侧 curl 登录拿 cookie，cookie 全程不打印）

=== 匿名 ===
/overview/km3-overview.html -> 302 location: /login?redirect=%2Foverview%2Fkm3-overview.html
/overview/                  -> 302 location: /login?redirect=%2Foverview%2F
/overview                   -> 302 location: /overview/
/overview/..%2f..%2fetc%2fpasswd -> 404

=== 已登录（sign-in status=200，cookie jar 内确有 session_token）===
/overview/km3-overview.html -> 200 size=854743 type=text/html; charset=utf-8
                               cache-control: no-cache / x-robots-tag: noindex, nofollow
                               body 与仓库源文件逐字节一致
/overview/                  -> 200 size=1301  （index.html，逐字节一致）
/overview/km3-device-layer.html -> 200 size=879423
/overview/robots.txt        -> 200 text/plain; charset=utf-8

=== 已登录的负向 ===
/overview/not-there.html    -> 404   （不回落公开 SPA）
/overview/..%2f..%2fetc%2fpasswd -> 404
```

**用户可以这样在生产复核（一次性、只读，不影响任何人）**：

1. 浏览器打开 https://km3.robot.klnzz.com/overview/ → 应跳到 `/login?redirect=%2Foverview%2F`；登录成功后应自动回到落地页，两个链接都能打开（页面带主题切换/导出等交互）。
2. 或命令行（把 `<你的邮箱>` 换成实际值，密码只在本机存 cookie，不落 shell history 用 `-H @-` 也行）：
   ```sh
   curl -sS -c /tmp/km3.jar -o /dev/null -w '%{http_code}\n' \
     -X POST https://km3.robot.klnzz.com/api/auth/sign-in/email \
     -H 'Content-Type: application/json' -H 'Origin: https://km3.robot.klnzz.com' \
     --data '{"email":"<你的邮箱>","password":"<你的密码>"}'
   curl -sSI -b /tmp/km3.jar https://km3.robot.klnzz.com/overview/   # 期望 200
   rm -f /tmp/km3.jar
   ```
3. 反向自检：不要登录、在无痕窗口访问 `/overview/km3-overview.html`，应为 302 到登录页。

## 8. 回滚（已演练到「可一键执行」的程度，未执行）

```sh
# 应用：用旧 image ID 按同样参数重建（compose，保留全部安全参数）
cd /opt/km3-driver-dashboard/releases/0ee1967
KM3_IMAGE=sha256:9a47ef2710af951199f924796c153fb836223191e6747ae402984df10bbb59b6 \
  docker compose --env-file /dev/null up -d --force-recreate
# 入口（仅当要恢复「公开静态托管」时）：重新加回 11 行静态块
#   —— 现在的 km3.conf 就是备份内容，反向恢复需重放 task-7 的静态块片段（见 export/deploy-receipt.md 第 2 节），
#      同 inode 写入后 nginx -t → nginx -s reload；旧静态文件仍在 /root/rtmp/certs/overview/
# 文件：/var/lib/km3-driver-dashboard/data/overview/ 可保留（回滚后不再被引用）
```

## 9. 偏差与观察

1. 容器被重建了两次：第一次 `docker compose up -d` 生效后，发现 compose 元数据标签 `com.docker.compose.project.environment_file` 丢失（首次部署用了 `--env-file /dev/null`），为与旧容器**逐项一致**又用 `--env-file /dev/null --force-recreate` 重建了一次。两次都在同一维护窗口内，最终容器 `a112b06b…` healthy。中间态容器 ID `4b7157f7…` 已不存在。
2. 构建产物与源码一致：因 knip 会把「未被外部使用的导出」判为无用，`resolveInsideRoot` 最终为模块内私有；完成后重新 `vp run build`，`dist/index.mjs` sha256 与镜像内 `/app/dist/index.mjs` **完全一致**（`537d2974…`），即线上镜像对应当前源码，无需二次重建。
3. e2e 未运行（缺 Playwright 浏览器二进制，需联网下载），见第 2 节。
4. 本地仓库改动未 `git commit`（`git status` 里 tools/driver-dashboard 下其他 M 项是本次之前就存在的改动，不是我改的）。
5. 服务器临时文件：`/root/km3-dashboard-container-before.json`、`/root/km3-dashboard-container-after.json`（容器参数取证）、`/tmp/km3-driver-dashboard-overview-gate.tar.gz`（镜像包）、`/tmp/*.sh`（本次脚本）。可按需清理，不影响运行。
6. 本机临时验证库/进程已删除（`/tmp/ov-gate-test` 已 rm，:4699 无残留进程）。

---

# 第二轮（同日 22:35–22:50）：修「登录后回跳落到 SPA 客户端路由」

## 10. 发现的真问题（Lead 用真浏览器 E2E 复现）

匿名访问 `/overview/` → 302 `/login?redirect=%2Foverview%2F` → 填账号点登录 → URL 变成 `/overview`（尾斜杠丢失）、标题是看板 SPA、`svg` 数 0：`apps/web/src/routes/login.tsx` 登录成功后走的是 TanStack 客户端导航 `router.navigate({ href: redirect })`，`/overview/` 不是 SPA 路由，于是只渲染外壳，**根本没向服务端要那份 HTML**。

## 11. 修复（web 侧最小改动，2 个文件 + 1 个测试）

| 文件 | 变更 |
| --- | --- |
| `apps/web/src/lib/redirect-target.ts` | **新增**：`isClientRoute(target, spaPaths)` —— 解析 target 的 pathname（忽略 query/hash、容忍尾斜杠），与 SPA 路由表逐项比对；解析失败即判为「非 SPA」 |
| `apps/web/src/lib/redirect-target.test.ts` | **新增**：11 用例（`/hardware`、`/hardware/`、`/login`、`/setup?token=…`、`/hardware#detail`、`/` 属 SPA；`/overview`、`/overview/`、`/overview/km3-overview.html`、`/overview/robots.txt`、`/api/health` 必须整页跳转） |
| `apps/web/src/routes/login.tsx` | 登录成功后：`isClientRoute(target, Object.keys(router.routesByPath))` 为假 → `window.location.assign(target)`（整页跳转，服务端会再 302 补斜杠），否则保持原 `router.navigate`。原 `sameOriginPath` 同源校验未放宽 |

判断依据是**运行时路由表** `router.routesByPath`（TanStack 公开属性），不是硬编码路径，所以以后加 SPA 路由无需改这里；`/overview` 与 `/overview/` 都会走整页跳转。

已知残留（未改，留作后续）：`beforeLoad` 里「已登录用户访问 `/login?redirect=…`」仍用 `redirect({ href })`，若目标是非 SPA 路径（如浏览器后退回到该 URL）仍会客户端渲染外壳；那里拿不到 router 实例，需要把路由表放进 router context 才能用同一判据（本次按要求只改登录成功路径）。

## 12. 测试与真浏览器 E2E

```
$ vp test --project unit      -> 4 files, 41 tests passed（新增 redirect-target 11 + overview 10 + env-policy 15 + web 5）
$ vp test --project integration -> 5 files, 87 tests passed
$ vp lint <改动文件>            -> 0 warnings 0 errors
```

真浏览器（Playwright chromium headless + Lead 的临时实例 :4699 + 临时账号，本次实测）：

```
[1] 匿名 /overview/ -> http://127.0.0.1:4699/login?redirect=%2Foverview%2F
[2] 登录后落地页 URL: http://127.0.0.1:4699/overview/          <-- 修复点：保留尾斜杠、整页加载
    落地页标题: km3 架构图
    落地页链接数: 2
[3] 点击「系统总体架构」后 URL: http://127.0.0.1:4699/overview/km3-overview.html
    标题: km3 墙面/绳索作业机器人 — 系统总体架构
    svg 数: 2
    画布/节点数: 142
[4] 已登录抓 /overview/km3-device-layer.html: {"status":200,"type":"text/html; charset=utf-8","size":865370}
[5] 已有会话时再抓 /overview/km3-overview.html: 200
```

截图证据：`tmp-overview/e2e-gate-1-landing.png`（登录后落地页）、`tmp-overview/e2e-gate-2-overview.png`（点进后完整渲染的架构图，含图例/工具栏/全部节点）。
（Lead 原脚本里 `/overview/device-layer/km3-device-layer.html` 返回 404 是因为线上布局是扁平的 `/overview/km3-device-layer.html`，旧 nginx 静态托管时同样扁平；正确路径实测 200，见 [4]。）

## 13. 第二轮的镜像/容器（取代第 3 节的 ID）

| 项 | 值 |
| --- | --- |
| 新 image ID | `sha256:def293fd7992eb9c3f6f3a2062e14fb94c0b3589a7be594f6fcc2a22e02299da`（tag `km3-driver-dashboard:overview-gate2-node26`，81,704,278 B） |
| 被替换的 image | `sha256:2b9b50ab04407a48d03ffefdecd6bebaf1044e67b959ca2ff1e9272c9457aac9`（第一轮；容器 `a112b06b…`） |
| 包 | `/tmp/km3-driver-dashboard-overview-gate2.tar.gz` 81,133,559 B，sha256 `b49a3d00f259a4fd1e5d6022f0a5e2c8ecaba78b640f694fc814b9a19eb9f9b2`（远端复验一致） |
| 远端 load | `Loaded image ID: sha256:def293fd…`（ID 与本机一致）；镜像内 `/app/dist/index.mjs` = `537d2974…`（服务端未变）、`/app/dist/public/index.html` = `a4efd29e…`（web 变更） |
| 新容器 | `d06bf004fd9292cee2d4bd229d637e69ef0fbad51203c7afc75513e357aa4450`，healthy |
| 参数（同一 compose，仅 image 变） | USER 10001:10001、READONLY true、CAPDROP ALL、no-new-privileges、PIDS 128、MEM 512m、CPUS 0.5、INIT、无端口发布、STOP_TIMEOUT 30、restart unless-stopped、net km3-private(aliases)、tmpfs、json-file 10m×3、bind /var/lib/km3-driver-dashboard/data→/data、env 键集合不变、healthcheck 不变、compose label `project.environment_file=/dev/null` 保留 |
| 部署后自证 | 容器内 `/app/dist/public/assets/login-BWrvWmMk.js` 含 `routesByPath`（即新逻辑已上线） |

## 14. 第二轮线上验收（2026-11-05 22:48 CST）

```
=== 匿名 /overview/ ===                 HTTP/1.1 302  location: /login?redirect=%2Foverview%2F
=== 匿名 /overview/km3-overview.html === HTTP/1.1 302  location: /login?redirect=%2Foverview%2Fkm3-overview.html
=== /login ===                          200 text/html 660B
=== / ===                               200
=== /api/health ===                     {"identity":"km3-driver-dashboard","status":"ok"}
=== 入口 JS /assets/index-DwdZCiyd.js === 200 text/javascript
=== 穿越 /overview/..%2f..%2fetc%2fpasswd -> 400（Nginx 直接拒）
=== 穿越 /overview/../etc/passwd（原始）  -> 200 但返回 SPA 外壳（非文件泄露，见第 6 节）
=== km2: dev 200 / staging 200 / prod 200 / admin 302
=== 容器: HEALTH=healthy USER=10001:10001 READONLY=true CAPDROP=["ALL"] PORTS={} IMAGE=sha256:def293fd…
```

登录后的正向路径仍由**用户自测**（我没有生产账号口令，不声称线上登录已验）：登录后访问 `/overview/` 应看到「km3 架构图」落地页，点两个链接分别打开两张图（本机同构建产物的等价验证见第 12 节）。

---

# 第三轮（2026-11-06 08:38–09:00）：收掉 beforeLoad 残留、e2e 跑通、重发镜像

## 15. 修掉「已登录访问 /login?redirect=/overview/」的残留

第二轮只修了登录成功路径；`beforeLoad` 里已登录用户访问 `/login?redirect=…`（浏览器回退常见）仍是 `redirect({href})` 客户端跳转 → 渲染 SPA 外壳。

**修法（同一个判据，一处登记）**：

| 文件 | 变更 |
| --- | --- |
| `apps/web/src/lib/redirect-target.ts` | 新增 `setClientPaths()`（由路由工厂登记 `Object.keys(router.routesByPath)`）与 `loginTarget(target) → { href, reloadDocument }`：`reloadDocument` 就是「该路径不属于本 SPA 路由表」；未登记任何路由时保守判为需要整页跳转 |
| `apps/web/src/router.tsx` | `createAppRouter` 里 `setClientPaths(Object.keys(router.routesByPath))` 后返回 router（`beforeLoad` 拿不到 router 实例，故用这一处登记） |
| `apps/web/src/routes/login.tsx` | 两处都用同一 `loginTarget`：登录成功 → `reloadDocument` 时 `window.location.assign`，否则 `router.navigate`；`beforeLoad` → `throw redirect(loginTarget(...))`，由 TanStack 的 `reloadDocument` 分支（`router.navigate({reloadDocument:true})`）发出整页跳转，同时阻止登录页渲染（不需要「永不 resolve 的 promise」）。同源校验 `sameOriginPath` 未动 |
| `apps/web/src/lib/redirect-target.test.ts` | 扩到 12 用例：SPA 目标 `reloadDocument=false`、`/overview/` 等 `reloadDocument=true`、路由表为空时保守整页 |

## 16. 测试与真浏览器验证（第三轮）

```
vp test --project unit        -> 4 files, 42 tests passed（redirect-target 12 + overview 10 + env-policy 15 + web 5）
vp lint <改动文件>             -> 0 warnings 0 errors

Playwright（chromium headless + 临时实例 :4699 + 临时账号）：
[0] 匿名 /login?redirect=%2Foverview%2F -> 仍显示登录表单（beforeLoad 不误跳）
[A] 无 redirect 参数登录            -> http://127.0.0.1:4699/hardware（客户端导航，行为未变）
[2] 已登录访问 /login?redirect=%2Foverview%2F
      -> http://127.0.0.1:4699/overview/   标题「km3 架构图」 落地页链接 2 个 登录表单已消失
[3] 点「系统总体架构」 -> /overview/km3-overview.html  标题「km3 墙面/绳索作业机器人 — 系统总体架构」 svg=2
[4] 已登录访问 /login?redirect=%2Fhardware -> /hardware（仍走路由 redirect）
```

## 17. e2e 套件跑通（B 项）

不需要代理下载：`PLAYWRIGHT_CHROMIUM_EXECUTABLE` 指向已有的 `chromium_headless_shell-1208` 即可（playwright 1.64.1 兼容）。**7/7 全过**：

```
✓ 7 [chromium] app.e2e.ts:18  未登录不能读共享台账，页面不开放注册 (2.9s)
✓ 3 [chromium] app.e2e.ts:113 手机独立卡片与全宽详情，无横向溢出 (4.4s)
✓ 2 [chromium] app.e2e.ts:32  真实46用途、PMMP位置不继承旧组状态、有效搜索与证据抽屉 (4.9s)
✓ 6 [chromium] app.e2e.ts:99  新通过必须填写证据，失败不丢输入 (4.9s)
✓ 4 [chromium] setup.e2e.ts:24 首次受控管理员设置 › 无凭证安全提示，双端验证不消费，设置后正常登录 (4.2s)
✓ 1 [chromium] app.e2e.ts:133 接口模块只读不计统计，连接分组与历史归档独立 (5.6s)
✓ 5 [chromium] app.e2e.ts:64  编辑有理由、真实保存和刷新读回，退出结束会话 (6.4s)
7 passed (8.3s)
```

未把 executablePath 写进仓库配置（只用环境变量）。

## 18. 第三轮的镜像/容器（取代第 13 节）

| 项 | 值 |
| --- | --- |
| 新 image ID | `sha256:78d1bdfe000dd165a76cae695bbab1ccd9abd80a77425164ddb6c72cc1992b81`（tag `km3-driver-dashboard:overview-gate3-node26`，81,704,318 B） |
| 被替换 | `sha256:def293fd…`（第二轮，容器 `d06bf004…`）；更早 `2b9b50ab…`、`9a47ef27…` 仍在 |
| 包 | `/tmp/km3-driver-dashboard-overview-gate3.tar.gz` 81,134,644 B sha256 `06e5fbb6284cec93556aab871a22165b3594ce5bf16a66e5df09c30a7d51aba2`（远端复验一致） |
| 镜像内 | `/app/dist/index.mjs` = `537d2974…`（服务端未变）、`/app/dist/public/index.html` = `98e30f5a…`、登录 chunk `login-BT9Mar7F.js` |
| 新容器 | `66b2a6aa3533e0a058a54308f7d69fb95719c4d7756a99be2df5ebc0246edabc`，healthy |
| 参数 | 同一 compose（`--env-file /dev/null`），仅 image 变：UID 10001:10001、read-only、cap-drop ALL、no-new-privileges、pids128、mem512m、cpus0.5、init、无端口发布、stop_timeout 30、restart unless-stopped、net km3-private(aliases)、tmpfs、json-file 10m×3、bind /var/lib/km3-driver-dashboard/data→/data、env 键集合、healthcheck、compose 全部 labels（含 `project.environment_file=/dev/null`）未变 |

## 19. 第三轮线上验收（2026-11-06 08:56 CST）

```
匿名 /overview/                -> 302 location: /login?redirect=%2Foverview%2F
匿名 /overview/km3-overview.html -> 302 location: /login?redirect=%2Foverview%2Fkm3-overview.html
/login                         -> 200 text/html 660B
/                              -> 200
/api/health                    -> {"identity":"km3-driver-dashboard","status":"ok"}
入口 chunk                     -> /assets/index-BMayNOSn.js 200 text/javascript（上一版是 index-DwdZCiyd.js，已换）
登录 chunk                     -> /assets/login-BT9Mar7F.js 200；容器内该文件含
                                  "reloadDocument?window.location.assign(e.href):await t.navigate({href:e.href})"
穿越 /overview/..%2f..%2fetc%2fpasswd -> 400（Nginx 直接拒）
km2: dev 200 / staging 200 / prod 200 / admin 302
容器: HEALTH=healthy USER=10001:10001 READONLY=true CAPDROP=["ALL"] PORTS={} IMAGE=sha256:78d1bdfe…
```

登录后的生产正向路径仍由用户自测（无生产账号口令，不做声称）；等价验证见第 16 节。

---

# 第四轮（2026-11-06 09:36–10:00）：邀请码自助注册（方案 B）

## 20. 实现

**服务端**
| 文件 | 变更 |
| --- | --- |
| `packages/api/src/registration.ts` | **新增**：`isRegistrationOpen`（未配置或 <16 字符=关闭）、`matchesRegistrationCode`（先比长度再 `crypto.timingSafeEqual`，长度不同不抛错）、`clientAddress`（`x-real-ip` 优先，其次 `X-Forwarded-For` 末段，都缺则 `unknown`）、`createAttemptLimiter`（固定窗口、内存 Map、每键 5 次/5 分钟） |
| `packages/api/src/routes/register.ts` | **新增**：`POST /register`（生产 `/api/auth/register`），`createRoute` + `strictObject` 校验；关闭 → 403 `REGISTRATION_CLOSED`；超限 → 429 `REGISTRATION_RATE_LIMITED`；错码 → 403 `REGISTRATION_CODE_INVALID`（常量时间）；成功后走**现有** `provisionAccount`（member 角色、邮箱/名称/密码 12–128 规则复用），同邮箱 → 409 `ACCOUNT_EXISTS`，其他输入问题 → 400 `VALIDATION_ERROR`（文案沿用 provision 的中文规则，不泄露内部细节） |
| `packages/api/src/index.ts` | 在 `/auth/*` 白名单**之前**挂 `.route("/auth", registerRoutes(services))` |
| `packages/api/src/services.ts` | `Services` 增加 `registrationCode?: string` |
| `packages/api/src/hardware.ts` | 增加客户端可安全 import 的 `registerInputSchema` / `registerResponseSchema` |
| `packages/auth/src/provision.ts` | `ProvisionError` 增加 `code`（`ACCOUNT_EXISTS`/`INVALID_INPUT`），不再靠文案判断 |
| `apps/server/src/env.ts` / `app.ts` | 新增可选 `KM3_REGISTRATION_CODE`（空=关闭）并传入 API；未打开 better-auth 的 signUp/disableSignUp |

**前端**
| 文件 | 变更 |
| --- | --- |
| `apps/web/src/routes/register.tsx` | **新增** `/register`（顶层路由，不需要登录）：邀请码/邮箱/姓名/密码/确认密码，沿用 AuthLayout + auth-fields 视觉；本地先校验两次密码一致；成功 → `authClient.signIn.email` 自动登录 → `window.location.assign("/overview/")`（非 SPA 路径整页跳）；已登录访问 → `beforeLoad` 跳 `/hardware` |
| `apps/web/src/lib/register-api.ts` | **新增**：`POST /api/auth/register`，错误直接用服务端 code+message（不重复造词） |
| `apps/web/src/components/auth-form.tsx` | 登录页加一行「有邀请码？注册账号」→ `/register`（用 `<a>`，既有 e2e「页面不开放注册」的 button 断言不受影响） |
| `README.md` / `deploy/container/driver-dashboard.env.example` | 记录 `KM3_REGISTRATION_CODE`（留空示意，真实值只放主机 0600 env） |

## 21. 测试（第四轮）

```
vp test --project unit          -> 5 files, 57 tests passed（新增 registration 15 例）
vp test --project integration   -> 6 files, 94 tests passed（新增 register 8 例：201+真实登录/403 错码/关闭态/过短码/409/弱密码 400/429 限流）
vp run test:e2e                 -> 9 passed（7 既有 + 2 新增：登录页注册入口+错码中文提示、两次密码不一致本地拦截）
vp lint <改动文件>               -> 0 warnings 0 errors；vp run knip 干净
```

## 22. 本机临时实例整链路（生产同一份构建产物，:4699）

```
API 错码 -> 403 {"error":{"code":"REGISTRATION_CODE_INVALID","message":"邀请码不正确，请向管理员确认"}}
[0] 登录页注册入口可见: true
[1] /register 错码提示: 邀请码不正确，请向管理员确认
[2] 正确邀请码注册后 URL: http://127.0.0.1:4699/overview/（标题「km3 架构图」、落地页链接 2 个）
[3] 点进图 -> /overview/km3-overview.html  标题「km3 墙面/绳索作业机器人 — 系统总体架构」 svg=2
[4] 已登录访问 /register -> /hardware
```
截图：`tmp-overview/e2e-register-1-landing.png`、`tmp-overview/e2e-register-2-diagram.png`。

## 23. 第四轮发布

| 项 | 值 |
| --- | --- |
| 邀请码 | 32 字符随机串，**只通过单独通道交给 Lead，不写进仓库/本回执**；存放于主机 `/etc/km3-driver-dashboard/app.env`（root:root 0600） |
| app.env 变更 | 改前 sha256 `295e0b6cd69fa4632adb2d1491d50fbea97867e8f27ed050a204117df5460060`（84 B）→ 改后 `aa4fe0253b01854e4daf041a41fe8b6e8f4051292732a3d8a14fe9533382aa90`（139 B）；只追加一行 `KM3_REGISTRATION_CODE=…`，权限 600 未变，追加前确认过不存在同名键 |
| 新 image ID | `sha256:bcfb9adce0ffddc25045a050cb025136cbec8571d8143abd463d3f454c8750b3`（tag `register-node26`，81,707,069 B） |
| 被替换 | `sha256:78d1bdfe…`（第三轮，容器 `66b2a6aa…`）；更早 `def293fd…`/`2b9b50ab…`/`9a47ef27…` 仍在 |
| 包 | `/tmp/km3-driver-dashboard-register.tar.gz` 81,137,485 B sha256 `7d00a393b4910b9afc5a28af849be70770761ef8b949e3d30a041ca9a17e4777`（远端复验一致） |
| 镜像内 | `/app/dist/index.mjs`=`f0e12b5c…`、`public/index.html`=`65c56aee…`、`assets/register-mv3w8YB6.js` |
| 新容器 | `fc3fbef128ad48b6d8cf18d2767bc3812eb3834ccc4d13d4d9d3d0a6ecb28572`，healthy |
| 参数核对 | 同一 compose（`--env-file /dev/null`）只换 image：UID 10001:10001、read-only、cap-drop ALL、no-new-privileges、pids128、mem512m、cpus0.5、init、PORTS {}、stop_timeout 30、restart unless-stopped、net km3-private(aliases)、tmpfs、json-file 10m×3、bind /data、healthcheck、compose labels 全部未变；env 键新增 `KM3_REGISTRATION_CODE`（容器内长度 32） |

## 24. 第四轮线上验收（2026-11-06 09:55 CST）

```
/register（匿名）        -> 200 text/html（SPA 壳，注册 chunk /assets/register-mv3w8YB6.js 200）
POST /api/auth/register 错码 -> 403 {"error":{"code":"REGISTRATION_CODE_INVALID","message":"邀请码不正确，请向管理员确认"}}
POST 缺 Origin           -> 403（沿用 requireOrigin）
/api/health              -> {"identity":"km3-driver-dashboard","status":"ok"}
/overview/（匿名）        -> 302 location: /login?redirect=%2Foverview%2F
/login                   -> 200；容器内 auth-form chunk 含 `href:`/register``（入口已上线）
km2: dev 200 / staging 200 / prod 200 / admin 302
容器: HEALTH=healthy USER=10001:10001 READONLY=true CAPDROP=["ALL"] PORTS={} IMAGE=sha256:bcfb9adc…
app.env: mode=600 owner=root:root size=139，sha256 aa4fe025…，KM3_REGISTRATION_CODE 键数 1
```

正向注册在生产未执行（会真实建号，按任务要求改在本机临时实例验证，见第 22 节）。

## 25. 回滚

- 关闭自助注册：删除 `/etc/km3-driver-dashboard/app.env` 里的 `KM3_REGISTRATION_CODE` 行 → 按同一 compose 重建容器（`KM3_IMAGE=<当前ID>`）→ `/api/auth/register` 立即 403 `REGISTRATION_CLOSED`，已注册账号不受影响。
- 回退镜像：`KM3_IMAGE=sha256:78d1bdfe… docker compose --env-file /dev/null up -d --force-recreate`。

---

# 第五轮（2026-11-06 10:28–10:45）：清单 revision 3 上线（6 路 USB 摄像头 bus）

## 26. 自检（改动的只有 6 个 camera 的 bus）

基准说明：git HEAD 里 `docs/研发看板/硬件基线.json` 仍是 revision 1（27 项，首版），v2 从未提交，所以**不用 HEAD 做基准**；改用**现网正在运行的上一镜像内烘焙的 revision 2 baseline**（`docker run --user 0 --entrypoint cat <旧image> /app/dist/data/hardware-baseline.json`）做逐字段对比：

```
items: live(r2)=46  now=46
id set equal: true      added: []   removed: []
changed fields (6):
  usb-camera-typec1-port1.bus: "1号typec 集线器-1" -> "typec 扩展坞-1"
  usb-camera-typec1-port2.bus: "1号typec 集线器-2" -> "typec 扩展坞-2"
  usb-camera-typec1-port3.bus: "1号typec 集线器-3" -> "typec 扩展坞-3"
  usb-camera-typec2-port1.bus: "2号typec 集线器-1" -> "USB 扩展坞1-1"
  usb-camera-typec2-port2.bus: "2号typec 集线器-2" -> "USB 扩展坞1-2"
  usb-camera-typec2-port3.bus: "2号typec 集线器-3" -> "USB 扩展坞1-3"
snapshot live(r2): revision=2 sourceSha256=7b7a9743926323d33172cb6bf771bd0d0a5af16f9a562728031c1b9c16766b11
snapshot now(r3):  revision=3 sourceSha256=98ea5978c04ac14e19d0732a6cd916858cae973a5b1303c3e942f9acb08a780d（note 追加 revision 3 说明）
modules（含 USB-RS485 模块参考）: 与 r2 逐字节一致，未动
```

- 两个 baseline 文件 `docs/研发看板/硬件基线.json` 与 `packages/db/data/hardware-baseline.json` **逐字节相同**（sha256 `c3db2e2d6ce339c914749d5b33665cd730b6403d3f1a6b6dc31944a8d16069f1`）。
- `docs/KM3硬件设备清单.csv`：9981 B、权限 **0400**、208 行（行数不变）、sha256 `98ea5978c04ac14e19d0732a6cd916858cae973a5b1303c3e942f9acb08a780d`（与 `sourceSha256` 一致）。

## 27. 发布

| 项 | 值 |
| --- | --- |
| 构建 | `vp run build` → `dist/index.mjs`=`33352198…`（内联新 baseline）、`dist/data/hardware-baseline.json`=`c3db2e2d…` |
| 新 image ID | `sha256:d22cc57dde52b49684eb02f6234b35c6ebe9e663eec7102a45aa1fe15cef0ee5`（tag `inventory-r3`，81,707,472 B） |
| 包 | `/tmp/km3-driver-dashboard-inventory-r3.tar.gz` 81,138,011 B，sha256 `7c831ed06e7f492f29db453eff94b5d9abb02a0dd3186cfd5ccd1975a837a7b7`（远端复验一致） |
| 镜像内自证 | `/app/dist/data/hardware-baseline.json` → revision 3、sourceSha256 `98ea5978…` |
| 旧容器/镜像 | 容器 `fc3fbef1…` / 镜像 `sha256:bcfb9adc…` |
| 新容器 | `b4bbb07d2f50ae2a812dca9a08c606be0f26f8f062247e52d91825b55a5cb0a9`，healthy |
| 参数 | 同一 compose（`--env-file /dev/null`）只换 image：UID 10001:10001、read-only、cap-drop ALL、no-new-privileges、pids128、mem512m、cpus0.5、init、PORTS {}、stop_timeout 30、restart unless-stopped、net km3-private(aliases)、tmpfs、json-file 10m×3、bind /data、healthcheck、compose labels 均未变 |

**reconcile 结果**：容器启动后 `docker logs` 只有监听行，**没有 `Inventory content conflict` 也没有 `downgrade rejected`**，容器 healthy、RESTARTS=0 —— revision 3 > 2 的自动 reconcile 成功写入（若 reconcile 抛错，`seedHardware` 在模块初始化阶段就会让进程退出、healthcheck 不通过）。生产库只读核对（见下）也证实 6 行已更新。

## 28. 验收（2026-11-06 10:43 CST）

**公开检查**
```
/api/health   -> {"identity":"km3-driver-dashboard","status":"ok"}
/overview/    -> 302 location: /login?redirect=%2Foverview%2F
/register     -> 200 text/html
/login        -> 200
POST /api/auth/register 错码 -> 403
km2: dev 200 / staging 200 / prod 200 / admin 302
容器: HEALTH=healthy USER=10001:10001 READONLY=true CAPDROP=["ALL"] PORTS={} IMAGE=sha256:d22cc57d…
```

**生产库只读核对**（`sqlite3 mode=ro`，只取 6 行 camera 的 bus 与 snapshot 元数据，不导出账号/会话）
```
usb-camera-typec1-port1 | bus=typec 扩展坞-1
usb-camera-typec1-port2 | bus=typec 扩展坞-2
usb-camera-typec1-port3 | bus=typec 扩展坞-3
usb-camera-typec2-port1 | bus=USB 扩展坞1-1
usb-camera-typec2-port2 | bus=USB 扩展坞1-2
usb-camera-typec2-port3 | bus=USB 扩展坞1-3
hardware_snapshot(id=baseline).data: revision=3, sourceSha256=98ea5978c04ac14e19d0732a6cd916858cae973a5b1303c3e942f9acb08a780d
```

**本机同一构建产物 + 空库整链路**（等价于首启 reconcile，直接走 API）
```
GET /api/hardware -> 200
6 个 camera 的 bus 均为新值；snapshot.revision=3；snapshot.sourceSha256=98ea5978…；modules 5 项未变
```

**账号侧证据由 Lead 补**：密码不外传，Lead 用 `741469793@qq.com` 自行跑生产 `GET /api/hardware` 并截 `/hardware` 页面摄像头行「总线/接口」，结果追加到本节。

补充：**用同一镜像 + 空数据卷（真实容器、真实 API）**自证首启 seed：
```
docker run --read-only --user 10001:10001 ... <新 image>   # 空 volume /data，network none
启动日志: km3-driver-dashboard listening on loopback port 4631（无 conflict/downgrade）
/api/health -> 200 {"identity":"km3-driver-dashboard","status":"ok"}
（建临时账号 -> 真实登录 -> GET /api/hardware）
6 个 camera 的 bus 全部为新值；snapshot.revision=3；snapshot.sourceSha256=98ea5978…；modules 5 项未变
```

## 29. 回滚

```sh
cd /opt/km3-driver-dashboard/releases/0ee1967
KM3_IMAGE=sha256:bcfb9adce0ffddc25045a050cb025136cbec8571d8143abd463d3f454c8750b3 \
  docker compose --env-file /dev/null up -d --force-recreate   # 回到 revision 2 镜像
```
数据库里已写入的 revision 3 不会自动回退；若需按 revision 2 重建数据，需另行授权（当前 6 行 bus 已是用户要求的新值，无回退必要）。

---

# 第六轮（2026-11-10 14:03–14:12）：清单 revision 4 上线（5 处单元格）

## 30. 自检（只有 5 处业务字段变化）

基准：现网正在运行的 revision 3 镜像内烘焙的 baseline（`docker run --user 0 --entrypoint cat km3-driver-dashboard:inventory-r3 /app/dist/data/hardware-baseline.json`）。

```
items: r3=46  now=46
id set equal: true   added: []   removed: []
changed fields (5):
  suspension-stepper-can2.protocol: "CAN（型号协议待核）" -> "CANopen（清单声明）"
  rs10p-brush-lift-left.model:      "暂定灵足-RS10P" -> "慕纬度-TS5009-36"
  rs10p-brush-lift-right.model:     "暂定灵足-RS10P" -> "慕纬度-TS5009-36"
  rs10p-scraper-lift-left.model:    "暂定灵足-RS10P" -> "慕纬度-TS5009-36"
  rs10p-scraper-lift-right.model:   "暂定灵足-RS10P" -> "慕纬度-TS5009-36"
modules equal: true（5 项，含 USB-RS485 参考未动）
snapshot: revision 3 -> 4；sourceSha256 98ea5978… -> 7a211be955221230346bb502b3296ccc057fdc906702b2932437e59bfdce548e
note 追加：4 项型号、吊点电机协议说明，并注明「摄像头 bus 保持 revision 3 口径，未按新 xlsx 回退」
```

- 两个 baseline 文件逐字节相同：sha256 `960ed2f7cda15becf12393da5511e1bb2ea3f0f8b61e05facb8780ce136b23d1`。
- CSV：9986 B、208 行、权限 **0400**、sha256 `7a211be955221230346bb502b3296ccc057fdc906702b2932437e59bfdce548e`（与 sourceSha256 一致、CRLF 保留）。

## 31. 发布

| 项 | 值 |
| --- | --- |
| 构建 | `vp run build` → `dist/index.mjs`=`e5382b4b…`、`dist/data/hardware-baseline.json`=`960ed2f7…` |
| 新 image ID | `sha256:191232a9193edeb0536037e2307ac9712a625479841aa3e3d0f914f680e1259d`（tag `inventory-r4`，81,707,776 B） |
| 包 | `/tmp/km3-driver-dashboard-inventory-r4.tar.gz` 81,135,725 B，sha256 `7bdb78fbef7bf2e20645baa043144902397b4c2b3e937a5243ff2bcf5dda7128`（远端复验一致） |
| 镜像内自证 | `/app/dist/data/hardware-baseline.json` → revision 4、sha `7a211be9…` |
| 旧容器/镜像 | `b4bbb07d…` / `sha256:d22cc57d…`（revision 3） |
| 新容器 | `ba2bee695cf2657eb8e4a29b17fe58ceef022c793f917e42b46136fc7fd5f45d`，healthy |
| 参数 | 同一 compose（`--env-file /dev/null`）只换 image：UID 10001:10001、read-only、cap-drop ALL、no-new-privileges、pids128、mem512m、cpus0.5、init、PORTS {}、restart unless-stopped、net km3-private、tmpfs、json-file 10m×3、bind /data、healthcheck、compose labels（含 `environment_file=/dev/null`、project）均未变 |

**reconcile 结果**：启动日志只有监听行，**无 `Inventory content conflict`、无 `downgrade rejected`**，healthy、RESTARTS=0 —— revision 4 > 3 的自动 reconcile 成功（若抛错，seed 在模块初始化阶段即退出，healthcheck 不会过）。

## 32. 验收（2026-11-10 14:11 CST）

**生产库只读核对**（`sqlite3 mode=ro`，只取 inventory 字段与 snapshot 元数据，不导出账号/会话）
```
rs10p-brush-lift-left    | model=慕纬度-TS5009-36
rs10p-brush-lift-right   | model=慕纬度-TS5009-36
rs10p-scraper-lift-left  | model=慕纬度-TS5009-36
rs10p-scraper-lift-right | model=慕纬度-TS5009-36
suspension-stepper-can2  | protocol=CANopen（清单声明）
usb-camera-typec1-port1..3 | bus=typec 扩展坞-1..3（revision 3 口径保持）
usb-camera-typec2-port1..3 | bus=USB 扩展坞1-1..3（revision 3 口径保持）
snapshot.revision=4
snapshot.sourceSha256=7a211be955221230346bb502b3296ccc057fdc906702b2932437e59bfdce548e
```

**本机同一镜像 + 空数据卷（真实容器、真实 API）自证首启 seed**
```
启动日志: km3-driver-dashboard listening on loopback port 4631（无 conflict/downgrade）
GET /api/hardware -> 200
  4 个 rs10p-* model=慕纬度-TS5009-36；suspension-stepper-can2 protocol=CANopen（清单声明）
  6 个 camera bus 仍为 revision 3 值；snapshot.revision=4；sourceSha256=7a211be9…；modules=5
```

**公开面**
```
/api/health -> {"identity":"km3-driver-dashboard","status":"ok"}
/overview/  -> 302 location: /login?redirect=%2Foverview%2F
/register   -> 200
/login      -> 200
km2: dev 200 / staging 200 / prod 200 / admin 302
容器: HEALTH=healthy USER=10001:10001 READONLY=true CAPDROP=["ALL"] PORTS={} IMAGE=sha256:191232a9…
```

账号侧证据（`741469793` 的 `GET /api/hardware` 与 `/hardware` 页面截图）由 Lead 独立验收，密码不外传。

## 33. 回滚（未触发）

```sh
cd /opt/km3-driver-dashboard/releases/0ee1967
KM3_IMAGE=sha256:d22cc57dde52b49684eb02f6234b35c6ebe9e663eec7102a45aa1fe15cef0ee5 \
  docker compose --env-file /dev/null up -d --force-recreate   # 回到 revision 3 镜像
```
库里已写入 revision 4，回镜像不会自动回退数据；如需回退数据须另行授权。

---

# 第七轮（2026-11-10 14:04–14:18）：清单 revision 5 上线（仅文字口径）

## 34. 自检（只有 blocker 与 evidence summary 变化）

基准 = 现网正在运行的 revision 4 镜像内烘焙的 baseline（`docker run --user 0 --entrypoint cat km3-driver-dashboard:inventory-r4 …`）。

```
items: r4=46  now=46   id 集合相同   added/removed 皆空
changed fields (10) = 5 × blocker + 5 × evidence 数组
  suspension-stepper-can2.blocker: "吊点改为CAN-2闭环步进且型号未定…" -> "吊点为 CAN-2 闭环步进，型号仍未注明；CANopen 为清单声明，未实测。旧 IM42 代码不适用。"
  4 × rs10p-*.blocker: "RS10P为暂定型号，CANopen只为清单声明…" -> "型号按清单为慕纬度-TS5009-36（清单声明），CANopen 亦为清单声明；旧 YZ 实现/测试不适用。"
  5 × evidence[0].summary: B25–B28 由 "暂定灵足-RS10P" -> "慕纬度-TS5009-36"；E24 由 "未定" -> "CANopen"
facts unchanged: true（bus/model/protocol/implementation/singleTest/multiTest 逐项相同）
modules equal: true（5 项）
snapshot: revision 4 -> 5；sourceSha256 不变 7a211be955221230346bb502b3296ccc057fdc906702b2932437e59bfdce548e（CSV 未改）
note 追加：仅文字口径，不动事实字段
```

- 两个 baseline 逐字节相同：sha256 `58a471479a9ad6ff423e35da6e523724bc2d31b2469f3535c969031f612ce05e`
- CSV：9986 B、权限 0400、sha256 `7a211be9…`（与 sourceSha256 一致，未变）

## 35. 发布

| 项 | 值 |
| --- | --- |
| 新 image ID | `sha256:e7071295ee022f029fef4e159043d2ed710440d0a9cacb54b252e7feb1473210`（tag `inventory-r5`，81,708,106 B） |
| 包 | `/tmp/km3-driver-dashboard-inventory-r5.tar.gz` 81,136,644 B，sha256 `039821b3be7f700d7e36505abc64aff313e537b046bb97be6dbae882d72029a2`（远端复验一致） |
| 镜像内自证 | `dist/data/hardware-baseline.json` → revision 5、sha `7a211be9…` |
| 旧容器/镜像 | `ba2bee69…` / `sha256:191232a9…`（revision 4） |
| 新容器 | `9b38eec2848acc37df43807204e4edbee88c92d7d75490c5570fe4e8195e6c01`，healthy、RESTARTS=0 |
| 参数 | 同一 compose（`--env-file /dev/null`）只换 image：UID 10001:10001、read-only、cap-drop ALL、no-new-privileges、pids128、mem512m、cpus0.5、init、PORTS {}、restart unless-stopped、net km3-private、tmpfs、json-file 10m×3、bind /data、healthcheck、compose labels 均未变 |

**reconcile 结果**：启动日志只有监听行，无 `Inventory content conflict`、无 `downgrade rejected`、无 `Inventory evidence revision is inconsistent`；healthy、RESTARTS=0。

## 36. 验收（2026-11-10 14:16 CST）

**生产库只读核对**
```
rs10p-brush-lift-left/right、rs10p-scraper-lift-left/right:
  model=慕纬度-TS5009-36
  blocker=型号按清单为慕纬度-TS5009-36（清单声明），CANopen 亦为清单声明；旧 YZ 实现/测试不适用。
suspension-stepper-can2:
  protocol=CANopen（清单声明）
  blocker=吊点为 CAN-2 闭环步进，型号仍未注明；CANopen 为清单声明，未实测。旧 IM42 代码不适用。
snapshot.revision=5
snapshot.sourceSha256=7a211be955221230346bb502b3296ccc057fdc906702b2932437e59bfdce548e
```

**evidence 口径（重要）**：`mergeEvidence` 是**保留历史的合并**（旧 id 不变、内容变化时新增 `-source-r{revision}` 条目），所以这 5 个 item 现在各有两条证据：
```
rs10p-brush-lift-left-csv-r2   ← revision 2 的原文证据，summary 仍是 "B25=\"暂定灵足-RS10P\""
rs10p-brush-lift-left-csv-r4   ← 本次修正后的证据，summary 是 "B25=\"慕纬度-TS5009-36\""
（其余 3 个 rs10p 与 suspension 同形：-csv-r2 + -csv-r4，suspension 的 r2 仍是 E24="未定"）
```
即：**基线里旧措辞已清除**（自检 diff 可证），但数据库按审计设计**保留了 revision 2 的历史证据行**；页面证据抽屉会同时列出这两条（带 id 后缀可区分）。若要求历史行也消失，属**数据/审计决策**（迁移或显式删除证据行），不在本次「只改文字」范围，需另行授权。

**公开面**
```
/api/health -> {"identity":"km3-driver-dashboard","status":"ok"}
/overview/  -> 302 location: /login?redirect=%2Foverview%2F
/register   -> 200
km2: dev 200 / staging 200 / prod 200 / admin 302
容器: HEALTH=healthy USER=10001:10001 READONLY=true CAPDROP=["ALL"] PORTS={} IMAGE=sha256:e7071295…
```

账号侧证据（`741469793` 的 `GET /api/hardware`、页面截图）由 Lead 独立验收。

## 37. 回滚（未触发）

```sh
cd /opt/km3-driver-dashboard/releases/0ee1967
KM3_IMAGE=sha256:191232a9193edeb0536037e2307ac9712a625479841aa3e3d0f914f680e1259d \
  docker compose --env-file /dev/null up -d --force-recreate   # 回到 revision 4 镜像
```
库里已写入 revision 5（仅文字与 snapshot 元数据），回镜像不会自动回退。
