# system-overview —— km3 系统总体架构图

**线上入口：https://km3.robot.klnzz.com/overview/**（**需要登录看板**：未登录会 302 到 `/login?redirect=…`，登录后才能看；回执见 export/deploy-receipt-gate.md，旧的公开静态托管回执见 export/deploy-receipt.md）

**回到原版 archify 体系**：内容写在 `candidate.json`，用 archify 渲染成带完整交互的单文件 HTML。改内容只改 JSON，样式/交互由渲染器保证一致。

## 目录

| 路径 | 是什么 |
| --- | --- |
| `candidate.json` | **唯一内容源**（组件 / 边界 / 连线 / 侧栏卡片），改这里 |
| `km3-overview.html` | **交付物**：archify 渲染产物，单文件、离线、双击即开 |
| `device-layer/candidate.json` + `device-layer/km3-device-layer.html` | 第二张图：设备层 46 项逐项明细（同渲染器、同交互） |
| `index.html` + `robots.txt` | 线上 `/overview/` 的落地页与 robots（源文件，随 HTML 一起上传） |
| `export/` | 截图（贴文档/汇报用）+ 部署回执 |

## 查看器自带的能力（原版一致）

- 主题切换（浅/深，`T`）
- 视觉风格：经典 / 信号流 / 蓝图 / 编辑（`S` 循环）
- 动效开关（动态/静态）
- 演示模式（`F`）
- 导出：PNG / JPEG / WebP / SVG / WebM（`E`）
- 节点查找、路径追踪、语义护照、节点索引

## 改内容（唯一正确姿势）

1. 改 `candidate.json`：`components`（节点，pos/size 有最小 8px 间距要求）、`boundaries`（分组框）、`connections`（连线）、`cards`（右侧说明卡片）。
2. 校验：`node ~/.claude/skills/archify/bin/archify.mjs validate architecture candidate.json --json` → 必须 `ok: true`（会查重叠、间距、投影字号 ≥6px）。
3. 渲染：`node ~/.claude/skills/archify/bin/archify.mjs render architecture candidate.json km3-overview.html`
4. 用浏览器打开 `km3-overview.html` 复查。

**不要手改 `km3-overview.html`**——它是产物，下次渲染会被整体覆盖。

## 更新线上（改完内容之后）

线上文件不在镜像里，而在宿主 bind mount 里；应用按请求从磁盘读，**换文件不需要重启容器**：

```sh
# 1) 本地：改 candidate.json → validate → render（见上一节）
# 2) 上传（覆盖同名文件即可，保持 644 / 目录 755 root:root）
scp km3-overview.html index.html robots.txt \
  root@47.102.210.95:/var/lib/km3-driver-dashboard/data/overview/
scp device-layer/km3-device-layer.html \
  root@47.102.210.95:/var/lib/km3-driver-dashboard/data/overview/
# 3) 校验落地哈希与本地一致
ssh root@47.102.210.95 'sha256sum /var/lib/km3-driver-dashboard/data/overview/*'
sha256sum km3-overview.html device-layer/km3-device-layer.html
```

- 访问控制由看板应用负责（`apps/server/src/overview.ts`：先查 Better Auth 会话，无会话 302 到 `/login`），入口 Nginx 只做 `location /` 反代，不再有 `/overview/` 静态块。
- 响应头固定带 `X-Robots-Tag: noindex, nofollow` 与 `Cache-Control: no-cache`，所以浏览器刷新即取到新文件、且不会被搜索引擎收录。
- 不要把 HTML 放进镜像、也不要放回 `/root/rtmp/certs/overview/`（那是旧的公开静态托管路径，仅作回滚保留）。

## 数据从哪来

| 图上内容 | 来源 |
| --- | --- |
| 46 项硬件（名称/型号/总线/位置/实现状态） | `docs/研发看板/硬件基线.json`（revision=5） |
| 5 个接口模块 + 19 项配电箱/结构 | `docs/KM3硬件设备清单.csv` |
| 三端拓扑、四条路径、三进程 | `docs/架构设计/系统总体架构.md` |
| 实测值（按实测基线文档的测量时点取值） | `docs/架构设计/实测基线.md` |

## 历史

- 2026-10-16 首版（archify 3.1.0，17 组件）的原始 candidate 存在 [history/candidate-v1-original.json](history/candidate-v1-original.json)，用于对比改了什么。
- 2026-11-05 试用 drawio 单源方案，观感与交互不如原版，已回退；drawio 产物与生成脚本在 `tmp-overview/`（临时，可删）。