# 生成与工具链事实记录

日期：2026-11-04，Asia/Shanghai。这里只记录脚手架和后续 root 整合事实，不代表业务/浏览器/生产验收。

## 固定创建命令

目标目录执行前不存在；Lead 已预览同命令加 `--dry-run`，`ok:true`、计划 88 文件。实现 agent 没有重新选栈，没有修改 [项目记录](vibestart.jsonc)。实跑命令：

```sh
npx --yes vibestart-cli@0.2.0 create tools/driver-dashboard --mode standard --framework spa --backend hono --api openapi --database sqlite --orm drizzle --auth better-auth --desktop none --mobile none --deployment none --runtime node --testing playwright --package-manager pnpm --addons knip,ultracite --no-git --json
```

CLI 版本实查 `0.2.0`。创建返回退出码 **1**，JSON **ok:false**，没有成功 `steps`/`nextSteps` 字段：

```json
{
  "error": {
    "code": "step-failed",
    "directory": "/home/zakiu/km3/tools/driver-dashboard",
    "exitCode": 1,
    "output": "pass: All 82 files are correctly formatted (376ms, 20 threads)\nerror: Linting could not start\nFailed to parse oxlint configuration file.\n\n  x Rule 'no-unsafe-enum-assignment' not found in plugin 'typescript'\n\nLinting failed before analysis started",
    "run": "vp check",
    "message": "`vp check` failed in /home/zakiu/km3/tools/driver-dashboard (exit code 1)."
  },
  "ok": false
}
```

已经落盘依赖锁、初始迁移和 web 构建产物，创建到达最终 check；无嵌套 Git。计划文件数含 ignored 本地环境文件，不等于安装/setup 后源文件数，不能把计划 88 或历史 verification 说成测试通过。创建后未重跑生成。

## 兼容性修复（task-5）

- 宿主原环境为 Node `24.14.1`，模板精确要求 Node `26.13.0` / pnpm `12.16.1`。本机 `vp` 起初不在 PATH，仅本地 vite-plus 包可用。
- 从 [官方入口](https://vite.plus) 安装 Vite+ `1.4.0`，以工程内 `VP_HOME=.vite-plus`、临时安装 `HOME=.vp-home` 及隔离 XDG 目录管理环境；没有全局换栈。Node 实跑 `v26.13.0`，`vp env doctor` 确认 managed Node，提示宿主已有 nvm 及 GUI PATH 风险。
- Vite+ `1.4.0` 内置 oxlint `1.89.0`；模板 catalog `ultracite:^8.1.0` 漂移到 `8.1.1`，其发布元数据依赖 oxlint `^1.90.0`。经 Lead 同意精确 pin 官方 `ultracite:8.1.0`（其元数据为 oxlint `^1.89.0`），没有删规则或降守卫。
- 统一 `vp install --no-frozen-lockfile` 安装成功：真实输出 `- ultracite 8.1.1 / + ultracite 8.1.0`，pnpm `12.16.1`。后端 zod/export 与 QA root Playwright 依赖已进入锁。
- 后续 `vp install --frozen-lockfile` 退出码 0；`vp check package.json pnpm-workspace.yaml vite.config.ts` 退出码 0：3 文件格式通过、1 TS 文件 lint/type 无警告错误。此结果只是 root 工具链检查，不是全工程全绿。
- 包管理提示若干依赖提供的 agent skills awaiting approval；没有自动批准或加载第三方技能。
- 原模板 prepare 的 `vp config` 在父仓库产生 hook 配置副作用，Lead 已清理；本工程 prepare 改为 `vp config --no-hooks --no-agent`，后续安装再设置 `VP_GIT_HOOKS=0`，不更改父 Git 配置或指令文件。
- 工程内运行时/缓存、依赖、真实环境、SQLite 与 build 产物均忽略，不提交、不交付这些本地内容。

## 初始生成源文件精确快照

移交业务写域前，定向 `git status --short --untracked-files=all -- .` 实测以下 89 个 Git 可见文件（不含 ignored 环境/依赖/构建/运行时）。这是**生成时快照**：后续业务 owner 会替换示例 TODO 等源文件，不将此清单当成最终业务树。

```text
.gitattributes
.gitignore
.vite-hooks/pre-commit
AGENTS.md
README.md
apps/server/package.json
apps/server/src/app.ts
apps/server/src/context.ts
apps/server/src/env.ts
apps/server/src/index.ts
apps/server/src/migrate.ts
apps/server/tsconfig.json
apps/server/vite.config.ts
apps/web/components.json
apps/web/index.html
apps/web/package.json
apps/web/playwright.config.ts
apps/web/src/components/api-status.tsx
apps/web/src/components/auth-form.tsx
apps/web/src/components/header.tsx
apps/web/src/components/loader.tsx
apps/web/src/components/mode-toggle.tsx
apps/web/src/components/user-menu.tsx
apps/web/src/lib/api.ts
apps/web/src/lib/auth.ts
apps/web/src/lib/client.ts
apps/web/src/lib/query-client.ts
apps/web/src/main.tsx
apps/web/src/routeTree.gen.ts
apps/web/src/router.tsx
apps/web/src/routes/__root.tsx
apps/web/src/routes/_authenticated.tsx
apps/web/src/routes/_authenticated/todos.tsx
apps/web/src/routes/index.tsx
apps/web/src/routes/login.tsx
apps/web/tests/e2e/app.e2e.ts
apps/web/tests/e2e/global-setup.ts
apps/web/tests/support/api.ts
apps/web/tests/support/http.ts
apps/web/tests/support/server.ts
apps/web/tsconfig.app.json
apps/web/tsconfig.json
apps/web/tsconfig.node.json
apps/web/vite.config.ts
package.json
packages/api/package.json
packages/api/src/index.ts
packages/api/src/routes/health.ts
packages/api/src/routes/todos.ts
packages/api/src/services.ts
packages/api/tests/integration/todos.test.ts
packages/api/tests/support/api.ts
packages/api/tsconfig.json
packages/auth/package.json
packages/auth/src/index.ts
packages/auth/tsconfig.json
packages/config/package.json
packages/config/typescript/base.json
packages/config/typescript/node.json
packages/config/typescript/react.json
packages/db/drizzle.config.ts
packages/db/package.json
packages/db/src/index.ts
packages/db/src/migrate.ts
packages/db/src/migrations/20261104040914_init/migration.sql
packages/db/src/migrations/20261104040914_init/snapshot.json
packages/db/src/relations.ts
packages/db/src/schema/auth.ts
packages/db/src/schema/todos.ts
packages/db/src/testing.ts
packages/db/tsconfig.json
packages/ui/components.json
packages/ui/package.json
packages/ui/src/components/badge.tsx
packages/ui/src/components/button.tsx
packages/ui/src/components/card.tsx
packages/ui/src/components/checkbox.tsx
packages/ui/src/components/dropdown-menu.tsx
packages/ui/src/components/input.tsx
packages/ui/src/components/label.tsx
packages/ui/src/components/sonner.tsx
packages/ui/src/lib/utils.ts
packages/ui/src/styles/globals.css
packages/ui/tsconfig.json
pnpm-lock.yaml
pnpm-workspace.yaml
tsconfig.json
vibestart.jsonc
vite.config.ts
```

本地 ignored 环境路径只有名字记录，不输出内容：`apps/server/.env`（定向 glob 已核查）。实际环境键与安全配置参考 [主说明](README.md)，所有真实值保持本地 ignored。

## 任务入口与接口挂点

初始 root 任务为 dev/build/ready/prepare/db:generate/db:migrate/db:studio/test:e2e/knip；后续 start/account:create/test:unit/test:api/qa:acceptance 见 [当前根任务](package.json)。

- [API createApi](packages/api/src/index.ts)：挂载独立 `/api` 的 Zod OpenAPI routes，不能借既有机器人 API。
- [服务应用](apps/server/src/app.ts)、[上下文](apps/server/src/context.ts)、[环境](apps/server/src/env.ts)：共享 db/auth 与 Better Auth 入口。
- [数据库包](packages/db/package.json)：schema、迁移、种子和同步事务；账号安全配置归 [认证包](packages/auth/package.json)。
- [Web 工作区](apps/web/package.json) 与 [UI 包](packages/ui/package.json)：TanStack Router/Query、同源代理与 Base UI/shadcn；已有 lucide-react，不增加第二组件体系。

业务移交后生成 agent 不再全工程格式化；业务实现与专项验收由相应 owner/Lead 负责。

## 首轮业务集成构建事实

根 build 已改为先 Web、再 Server，防止 server copy 过期 SPA。首两次真实运行均 exit 1：旧模板 TODO 路由仍 import 已移除的 `api`，报 `MISSING_EXPORT`。前端 owner 负责移除旧路由，不添加旧接口兼容；第一次删除未生效，owner 调查并确认删除后重跑。第三次 build 退出码 0（Web 2535 模块，Server 17 个 JavaScript 文件共 2.67 MB），但实物检查发现 server copy 产生 `public/dist/index.html` 多一层而不是入口预期的 `public/index.html`，后端 owner 修正为内容 glob 后单独 Server pack 退出码 0，实查 public/index.html 存在且 public/dist/index.html 不存在；build 成功不能替代隔离启动和 SPA 请求验收。随后带禁止外部依赖解析 hook 的独立 Node26/SQLite/真实认证/SPA 冒烟退出码 0（细节见 [主说明](README.md)）。后续补测资源时发现 wildcard 未递归复制 assets，HTML 引用 JS/CSS 全部退回 text/html，记录失败后再次退回后端修复。改为显式 index.html 与 assets 目录 copy，单独 pack + 资源 HTTP MIME/SQLite/认证冒烟退出码 0（3 个 JS 为 text/javascript、CSS 为 text/css）；本次还纳入严格 raw pathname 认证白名单安全源。最终完整 ready/浏览器仍由 Lead/QA 独立执行，不能把 build 或早期 HTML-only 结果当成界面成功。
