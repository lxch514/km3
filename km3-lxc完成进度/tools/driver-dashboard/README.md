# km3 硬件研发看板

这是独立的主机侧研发应用：React SPA + TanStack Router/Query、Hono OpenAPI、Drizzle SQLite、Better Auth、Base UI/shadcn、Vite+、pnpm、Vitest/Playwright。它不替换既有 Vue 管理端、C++ 服务器或 Android 控制台，不连接机器人、不下发运动命令。

最新 CSV 清单 v2 追踪 **46 个驱动进度对象（16 直连＋30 未直连）**，另有 **5 个只读接口模块参考**；模块不含实现/测试字段、不参与进度统计，其余19条仅保留在完整源CSV。数量与单位不混加。实现、单机验证、多机验证是三个独立状态；文献/代码证据不等同实机通过。旧27用途升级时8个稳定id保留人工状态、38个新用途保守新增、19个缺席旧用途只归档不删除，账号/会话/人工审计保持；fresh空库不虚构旧归档。数据持久化在同一份服务端 SQLite，多个浏览器会话读取同一份台账，不用 localStorage 冒充同步。

## 工具链与本机隔离安装

[工程任务](package.json) 精确要求 Node **26.13.0**、pnpm **12.16.1**；不要直接使用宿主 Node 24 运行本工程。使用 [Vite+ 官方环境管理](https://viteplus.dev/guide/env)，不改选栈，不手改 [生成记录](vibestart.jsonc)。

若本机没有全局 `vp`，可在**此工程根目录**安装到 ignored 的局部目录，不改用户 shell 配置或旧工程：

```sh
(
  set -euo pipefail
  export VP_HOME="$PWD/.vite-plus"
  export HOME="$PWD/.vp-home"
  export XDG_CONFIG_HOME="$HOME/.config"
  export XDG_DATA_HOME="$HOME/.local/share"
  export XDG_CACHE_HOME="$HOME/.cache"
  export XDG_STATE_HOME="$HOME/.local/state"
  export CI=true VP_NODE_MANAGER=yes VP_VERSION=1.4.0
  curl -fsSL https://vite.plus | bash
)
export VP_HOME="$PWD/.vite-plus"
. "$VP_HOME/env"
export VP_GIT_HOOKS=0
vp env exec node --version       # 应为 v26.13.0
vp env doctor
vp install --frozen-lockfile
```

本次实测 vp 绝对路径为 `/home/zakiu/km3/tools/driver-dashboard/.vite-plus/bin/vp`，受管 Node 在 `.vite-plus/js_runtime/node/26.13.0/bin/node`。换目录位置后不要复用旧绝对路径。局部目录不会随源码交付，新 clone 要重新安装。宿主 nvm 不必删除；只在本工程 shell 激活正确 PATH，GUI 启动的进程需显式传入相同环境。

安装脚本会从官方发布下载二进制和依赖；仅在获准联网安装的环境执行。若已有可信用户级 Vite+，也可使用其 `vp env` 管理同一精确版本。不要用换成另一框架/运行时规避要求。

### 生成状态不是测试通过

原 `vibestart-cli@0.2.0` 创建命令写入并安装了工程，但最终返回 **exit 1 / ok:false**：catalog 的 `ultracite:^8.1.0` 漂移到 `8.1.1`，启用 Vite+1.4.0 内置 oxlint1.89.0 尚不支持的规则。已精确 pin 官方兼容 **Ultracite 8.1.0**，未删 lint 规则；后续冻结锁安装与 root 配置 check 均真实通过。原 JSON、精确初始树及修复事实见 [生成记录](GENERATION.md)。业务全量验收另由 Lead/QA 记录，不以生成器历史 verification 替代。

[prepare 任务](package.json) 使用 `vp config --no-hooks --no-agent`，防止嵌套工程安装改动父仓库 hooks 或指令文件。不要改回默认 `vp config`；不要在仓库根运行本工程 formatter。

## 本地配置与启动

真实服务端配置放在 ignored 的 `apps/server/.env`。生成器已创建随机认证 secret；不得覆盖现有真实密钥、打印文件内容或贴入聊天。新 clone 按下表建本地配置，`BETTER_AUTH_SECRET` 使用密码管理器或安全随机生成器生成至少 32 字符。

| 服务端变量         | 本地安全示例                       | 说明                                                   |
| ------------------ | ---------------------------------- | ------------------------------------------------------ |
| NODE_ENV           | development                        | 生产必须 production，并使用 HTTPS 浏览器 origin。      |
| HOST               | 127.0.0.1                          | 仅允许 loopback；可选 ::1，需同步代理配置。            |
| PORT               | 4631                               | 新应用独立端口，不使用旧工程 8080。                    |
| DATABASE_URL       | ./data/km3-driver-dashboard.sqlite | 相对服务端应用目录；生产用绝对独立状态路径。           |
| BETTER_AUTH_URL    | http://127.0.0.1:4630              | 浏览器面对的 origin，必须精确匹配，不是 API 上游端口。 |
| BETTER_AUTH_SECRET | 留空示意，必须安全生成             | 无默认口令/固定生产密钥；空值会拒绝启动。              |
| KM3_REGISTRATION_CODE | 留空示意，至少 16 字符          | 邀请码自助注册（`/register`）的开关与凭证；未设置或短于 16 字符即关闭，真实值只放主机 0600 env，不进仓库。 |

Web 默认在 `127.0.0.1:4630` 严格端口启动；[Web 配置](apps/web/vite.config.ts) 读取 `SERVER_URL`，默认 `http://127.0.0.1:4631`。需要覆盖时仅在 ignored 的本地 web 环境中配置这个非秘密上游地址。前端不接收数据库或认证秘密。改浏览器端口须同时调整服务端认证 origin 和 Web 配置，不能任意放宽 Origin/CORS。

```sh
vp run dev
```

第一次启动且数据库没有账户时，会自动生成 24 小时有效的一次性初始化链接，保存在数据库文件旁的 `.setup-url` 文件（当前用户 `0600`）。使用该专用链接打开 `/setup`，设置账号（邮箱）、显示名称和密码，即成为首位管理员；成功后正常登录进入台账，初始化入口永久关闭，旧链接失效。验证或打开链接不会消耗，只有成功创建才消费。URL 使用 `#token=…` 片段，进入页面后立即清除，不把 Token 放进服务器查询日志或浏览器持久存储。重启未初始化服务会轮换凭证，请使用新链接。已有 CLI 账户不覆盖，也不会重新开放首启。

如需后续受控添加协作者，仍可使用 CLI；它不会把新账户提升为管理员：

```sh
IFS= read -r -s -p "输入新账号口令：" KM3_NEW_PASSWORD; printf "\n"
printf "%s\n" "$KM3_NEW_PASSWORD" | vp run account:create --email member@example.invalid --name 协作者 --password-stdin
unset KM3_NEW_PASSWORD
```

账号命令从 stdin 接收口令；推荐从受控秘密管理器通过 stdin 注入。直接操作终端时须使用 shell 的安全无回显读取后再通过 stdin 传入，不能假定普通终端 stdin 自带口令隐藏。不要把口令写到命令行、脚本常量、shell history 或 Git；也不要将口令或凭据日志上传。自助注册默认关闭；只有运维在主机 env 配置了至少 16 字符的 `KM3_REGISTRATION_CODE` 时，`/register` 才接受邀请码建号（成员角色，仍受 12–128 字符密码与邮箱规则约束，同邮箱重复注册返回 409，按来源 IP 五分钟内最多 5 次）。CLI 拒绝直接终端口令输入和口令命令行参数；也可由受控进程注入 `KM3_ACCOUNT_PASSWORD` 环境变量（二者只选其一），不要把变量真实值写进示例或持久配置。

浏览器打开 `http://127.0.0.1:4630`；后端仅 loopback:4631。健康地址 `GET /api/health` 无需登录，但必须核对响应 `identity="km3-driver-dashboard"` 和 `status="ok"`，避免误连旧服务。其他台账接口必须认证。

## 任务与验收

| 命令                                                            | 范围                                                                                        |
| --------------------------------------------------------------- | ------------------------------------------------------------------------------------------- |
| `vp check`                                                      | 只检查格式、lint 和类型；修复时限定各自写域，不全工程 `--fix`。                             |
| `vp run knip`                                                   | 检查未使用源文件、导出与依赖。                                                              |
| `vp test`                                                       | Vitest 单元及真实 SQLite/API 集成。                                                         |
| `vp run test:unit` / `vp run test:api`                          | 仅 unit / integration 项目。                                                                |
| `vp run test:e2e`                                               | owner 维护的 Playwright 真实同源栈测试；默认 Web3200/API3201，可用 E2E_TEST_PORT 指定起点。 |
| `vp run build`                                                  | 先 Web、再 Server 打包，防止复制过期 Web 构建。                                             |
| `vp run qa:acceptance`                                          | QA 独立验收入口；先由 owner/Lead 完成 build，再运行构建产物，随机测试凭据不落日志。         |
| `vp run ready`                                                  | check + knip + Vitest + 端到端 + 完整构建。                                                 |
| `vp run start`                                                  | 启动已构建服务端（生产 origin/证书另行配置）。                                              |
| `vp run db:generate` / `vp run db:migrate` / `vp run db:studio` | 迁移生成/应用/本地数据库查看；Studio 不对外开放。                                           |

首次浏览器测试需要 Chromium。为保持本机写入隔离，在工程根设置 `export PLAYWRIGHT_BROWSERS_PATH="$PWD/.vp-home/playwright"` 后执行 `vp exec playwright install chromium`（不加 `--with-deps`，不自动安装系统包），后续测试进程继承同一个变量。QA 还接受 `PLAYWRIGHT_CHROMIUM_EXECUTABLE` 指定已核验可执行文件。浏览器下载不等于测试通过；不通过时保留真实失败，不改弱断言或绕过认证。

主验收需覆盖登录/未登录、46进度/5只读模块与独立CSV事实、存量v1升级保账号/人工字段/审计、归档只读与清单系统历史、详情证据、有效及无效保存、重载持久化、两个会话同步、过期 version 409、失败保留草稿和桌面1440×900/手机390×844无横溢出。本轮不承诺设备实测、远端、TLS 证书或生产认证集成已通过。

## 代码与接口挂点

- [服务端应用](apps/server/src/app.ts) / [服务端环境](apps/server/src/env.ts)：同源 `/api/auth`、共享 db/auth，生产 SPA 静态服务。
- [API](packages/api/src/index.ts)：Zod/OpenAPI schema、认证边界、统一错误；新增研发契约不变更既有机器人 `/api/v1`。
- [数据库](packages/db/package.json) / [认证](packages/auth/package.json)：幂等真实种子、SQLite 版本 CAS 与审计同事务、安全账号 CLI。
- [Web](apps/web/package.json) / [UI](packages/ui/package.json)：TanStack 文件路由、中文矩阵/手机卡片、Base UI 成熟 Dialog、lucide 图标；不增加第二套 UI 体系。
- [根配置](vite.config.ts)：共享 lint/test 项目；[共享依赖](pnpm-workspace.yaml) 与 [锁](pnpm-lock.yaml) 由唯一安装 owner 更新。

## 已核实的构建产物与隔离冒烟

以下是首次发布的27项基线构建历史，不是最新清单v2验收结论；最新46进度/5模块必须对新包重新进行数据升级、资源及双端验收，不能拿旧镜像结果代替。

2026-11-04 的真实 build 在 Web 清除旧模板路由后退出码 0，但后续 HTTP 资源检查发现两次 copy 配置缺陷：先是 public/dist 多一层，改为单层 wildcard 后又未递归复制 assets，JS/CSS 请求退回 HTML 而造成白屏。**build 退出码 0 和首页 HTML200 均不足以验收。** 下列是必须核验的交付布局，最终还须断言所有 HTML 引用的模块与 CSS 实际 HTTP MIME 正确，不能只检查文件名。Server 产物不能只拿一个入口；必须保留整个目录：

```text
apps/server/dist/
├── index.mjs
├── migrate.mjs
├── create-account.mjs
├── *.mjs                    # 打包拆出的共同/动态模块，随入口一同保留
├── migrations/
│   ├── 20261104040914_init/{migration.sql,snapshot.json}
│   └── 20261104041650_tidy_speed/{migration.sql,snapshot.json}
├── data/hardware-baseline.json
└── public/
    ├── index.html            # 不是 public/dist/index.html
    └── assets/               # 与本轮 Web 构建完全相同的资源
```

以 Node 26.13.0 将整个 Server dist 复制到独立临时目录，使用随机 loopback 端口、随机 secret/口令和临时 SQLite；没有读取本地环境文件。模块解析 hook 拒绝裸外部包与任何 node_modules 路径。**本次 SQLite 路径**的迁移/幂等种子、stdin 账号 CLI、完整性检查、精确健康身份、匿名401、真实认证登录及27用途读回通过，子进程与临时数据已回收；早期仅测 HTML200 的部分不能算浏览器成功，补测 JS/CSS MIME 后如实报错并退回修复。改为显式 index.html 与 assets 目录复制后，资源级冒烟退出码 0：3 个 HTML 引用 JS 返回 200/text/javascript（254422、599、147805 字节），CSS 返回 200/text/css（64277 字节），不再退回 HTML；精确健康与 SQLite/认证检查再次通过。最终浏览器结果由 Lead/QA 独立确认。这不是 TLS/系统服务或其他数据库驱动的生产验证；最后业务变动后仍需重新构建和 Lead 全量验收。

生产打包中迁移 CLI 从对应的 `migrations/` 读取；种子 JSON 已内嵌 bundle，`data/` 同时保留作追溯。服务启动、迁移及建账号工作目录为 Server 应用目录，入口分别是 `dist/index.mjs`、`dist/migrate.mjs`、`dist/create-account.mjs`。生产由受控服务环境提供变量，不把真实配置打入产物。

## 交付与后续部署

源码交付不包含依赖、SQLite/备份、会话、真实环境或本地 Vite+ HOME/runtime/cache；[忽略规则](.gitignore) 已覆盖。用户已授权独立Docker生产部署，CLI已合法记录该选择；[Dockerfile](Dockerfile)只COPY已验证完整server dist与受信固定Node/libatomic运行时，不能在云机安装依赖/编译全源码。[Compose](docker-compose.yml)使用固定已加载image、非root10001、read-only、无host ports、独立internal私网与0700数据目录；首次管理员仍由一次性Token设置，不CLI预建。精确复现命令、镜像provenance/归档哈希、分阶段远端闸门见[容器部署说明](deploy/container/README.md)。本地镜像build/smoke/save/load已验证，不代表远端HTTPS/证书/服务上线；远端由Lead另派唯一deployment agent执行及独立验收。本agent未SSH、未二次提交或推送。