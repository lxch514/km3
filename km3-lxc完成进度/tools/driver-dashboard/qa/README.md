# 独立黑盒交付验收

## 实际重跑命令

在工程根目录，由工程 owner / Lead 先完成依赖安装及完整构建；QA脚本不安装依赖、不构建、不修改业务文件。

```sh
export VP_HOME="$PWD/.vite-plus"
export PATH="$VP_HOME/bin:$VP_HOME/fallback-bin:$PATH"
vp run build
vp run qa:acceptance --screenshots
```

在已有最新构建产物的同一环境下，实际单条重跑命令是 `vp run qa:acceptance --screenshots`。不需要截图则去掉 `--screenshots`。

前置：Node 26（项目 Vite+ 管理）、已安装项目 Playwright Chromium。不要安装系统包；浏览器不可用时返回非零，不跳过、不假通过。如需复用现有受控 Chromium，设置 `PLAYWRIGHT_CHROMIUM_EXECUTABLE` 为其绝对路径。不提供密码参数、默认账号、外部DB或服务URL。

### 本机实际运行

本机 Playwright 1.64.1 期望的 Chromium revision 1248 尚未下载成功；本轮使用已有受控 revision 1208 兼容验证，不冒充同版本浏览器认证。实际一条命令（已先配置上面的 Vite+ 环境）：

```sh
PLAYWRIGHT_CHROMIUM_EXECUTABLE=/home/zakiu/.cache/ms-playwright/chromium_headless_shell-1208/chrome-headless-shell-linux64/chrome-headless-shell vp run qa:acceptance --screenshots
```

新环境应由依赖 owner 安装与项目匹配的 Playwright 浏览器；不要为了照抄本机路径安装系统包。脚本始终使用临时独立浏览器上下文和 `--use-mock-keychain --password-store=basic`，不读取日常浏览器 profile。

## 测试边界

- 使用发布构建的 Hono 服务及 React 静态资源，同源 HTTP loopback 随机端口；`NODE_ENV=test` 仅允许本地 HTTP，不绕过 Better Auth。
- 独立 `mkdtemp` SQLite；真实迁移、真实46条进度播种及5项只读模块参考；经发布账号 CLI 以 stdin 创建两组随机账号，浏览器真实填表登录。同账号第二上下文、不同账号和匿名上下文分别隔离 Cookie。
- 不加载开发环境文件，不继承调用者数据库/认证环境，不输出随机口令、secret、会话或密码散列，不保存 storageState/trace。
- 独立 oracle 来自用户原始附件的逐格阅读及原字节副本 [KM3硬件设备清单.csv](../../../docs/KM3硬件设备清单.csv)，固定 SHA-256 `7b7a9743926323d33172cb6bf771bd0d0a5af16f9a562728031c1b9c16766b11`、10008字节、208行/26列。按CSV规则解析引号/转义，不按逗号拆格；13..28及32..61行共46条进度，5..9行仅5模块参考，65..83的19行只保源、不进产品。源表变化必须人工复核，不能从应用种子重写期待值。
- 500 是唯一故障注入的 HTTP 响应；登录、列表、保存、并发409、审计与持久化均是真实服务。
- fresh v2只有46现行/0归档，这是正确结果。另一个极小临时栈使用独立Git HEAD v1 fixture（固定SHA-256），先在新schema插旧27条事实，再由真实built CLI/服务同步成46现行/19归档，验证旧PMP组证据、系统清单历史和归档410/无编辑入口。此分支验证数据同步/UI，不代替后端integration对旧v1 SQL additive migration、账号/人工审计保留的专项测试。
- 首先拍摄未变更基线，之后仅在临时DB写验收标记，不会修改正式数据或伪造硬件通过结论。
- 子进程组、Chromium和临时DB在 `finally` 清理；非零退出就是失败。

## 机器可读输出

每个 check 输出一行 JSON；最终生成 [summary.json](artifacts/summary.json)，`status=passed` 且退出码0才表示全部检查通过。该输出目录由本地 [.gitignore](.gitignore) 忽略。必要的9张图在 [shots](artifacts/shots/)：桌面1440×900与手机390×844的主台账、新PMMP位置详情、未保存编辑表单、模块参考各一张；另有独立v1 fixture栈旧PMP组归档只读一张。新清单主图在临时变更前拍摄，不把旧组partial当新位置状态。

覆盖：匿名API/公开注册/Origin拒绝；真实登录；46条进度/direct16/indirect30与46/1/0/46统计；5模块无状态/负责人/编辑且不入进度，其他19只保CSV；摄像头空型号/数量不猜；新PMMP四位置 `not_started/not_tested/not_tested` 不继承旧组；旧PMP组归档 `partial/partial/not_tested` 及历史成功/后续失败/人工反馈/OD/多机未验分层；搜索空结果、重置及筛选；有效UI保存/审计/刷新读回；跨账号/同账号第二上下文共享；服务重启与幂等种子；新passed无证据拒绝；同旧version两写仅一次成功另409；UI409保草稿、先显式读取最新再确认重试；500保输入且显式重试；抽屉Tab/Esc/返回焦点；双端主台账/详情/编辑无页面级横溢出；退出账号不影响别的会话。

未测：硬件、SSH、云机、生产HTTPS/证书、部署。截图不是这些测试的替代。

## 只检查QA源码

```sh
vp exec tsc -p qa/tsconfig.json --noEmit
vp check qa
```

源码刚修改时，应先由构建owner重新构建，再验收；不能拿旧dist结果给新源码背书。Lead必须在首轮之后独立执行同一验收命令。
