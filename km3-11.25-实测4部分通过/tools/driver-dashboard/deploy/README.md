# km3 研发看板部署准备（未上线）

本目录只有供人工评审的配置模板和清单，不含发布/SSH脚本。本轮没有连接云机、板子，没有安装系统服务，也没有配置域名、证书、nginx或防火墙。不能把以下准备项写成生产验收通过。

## 人工确认闸门

- 用户另行确认本应用专用域名及证书；模板中的 `KM3_DASHBOARD_DOMAIN.invalid` 必须全部替换，不能借用 km2 域名、证书或数据。
- 仅启用 TLS 1.3；证书必须包含确认域名、证书链完整且未过期；核对私钥匹配。未配置证书占位路径时 `nginx -t` 应失败。不得用 `curl -k` 冒充 TLS 验证。
- 新建非登录系统账号/组 `km3-driver-dashboard`，服务不以 root 运行；二进制和应用发布目录由管理员拥有、服务账号只读。不要将仓库内局部运行时或个人 HOME 直接搬到生产。
- 单独安装并核验 Node 26.13.0 到 `/opt/km3-driver-dashboard/node/bin/node`；保留当前已知工作版本及其校验值。
- 发布版本目录为 `/opt/km3-driver-dashboard/releases/<release-id>`，`/opt/km3-driver-dashboard/current` 只指向一个已验收版本。将完整 Server 构建放在 `apps/server/dist/`：包含 index/migrate/create-account 三个入口、全部分块 mjs、migrations/、data/hardware-baseline.json、public/index.html 和 public/assets/。Web 已复制进 public（不能多一层 public/dist）。运行从 `apps/server` 工作目录；不能只复制入口文件。实际布局与隔离冒烟结果见 [主说明](../README.md)。
- 配置独立保存 `/etc/km3-driver-dashboard/driver-dashboard.env`，参考 [安全环境示例](driver-dashboard.env.example)，权限 `0640 root:km3-driver-dashboard`；独立状态目录 `/var/lib/km3-driver-dashboard`，服务账号拥有、权限 `0700`。真实秘密不得进入 Git、镜像日志或聊天。
- 在受控环境首次运行迁移/幂等播种和安全账号 CLI，确认数据库已存在，随后才启动服务。模板的 `ExecStartPre` 会拒绝无数据库启动。账号口令走 stdin 或秘密管理器，不作命令行参数。
- 人工检查 [systemd 模板](km3-driver-dashboard.service.template) 与 [nginx 模板](nginx.conf.template)，替换后先做配置语法校验，不能原样安装。

## 网络与认证边界

应用仅监听 `HOST=127.0.0.1`、`PORT=4631`，不直接公开到外网。nginx 通过同一个 HTTPS origin 反代所有 SPA 与 `/api` 请求；`BETTER_AUTH_URL` 是浏览器面对的 HTTPS origin，不是 loopback 上游地址。保留认证/Origin/CSRF 校验与生产 Secure Cookie，不放开 CORS、公开注册或免登录后门。

模板固定覆盖 Host/X-Forwarded-Host，并用 `$remote_addr` 覆盖 X-Forwarded-For 而不是追加互联网头；清除 Forwarded。应用仍默认**不信任**转发头。若有 CDN/外部负载均衡，必须单独评审受信代理 IP 范围、TLS 终止位置与客户端 IP 速率限制，不能简单信任所有 XFF。模板未配置 real_ip。

访问日志与错误日志不得包含请求体、Cookie、Authorization、账号口令或环境值。只允许看板编辑，不提供命令执行、文件上传、硬件动作、原始仓库文件服务。

## 人工验收清单

1. 检查本机只在 loopback:4631 监听，HTTPS 使用已确认域名，HTTP 跳转到同一 HTTPS origin。
2. loopback 与 HTTPS 的 `GET /api/health` 均必须返回 `identity="km3-driver-dashboard"`、`status="ok"`；只看 200 不够，防止误连旧服务。健康接口不返回环境/路径。
3. 未认证访问硬件接口是 401；公开注册被拒绝；管理员通过安全 CLI 初始化后可登录，Cookie/Origin 限定本应用。
4. 按项目验收脚本验证 27 用途、编辑审计、刷新持久化、两个会话读回同一数据、过期 version 409 且草稿保留；PC/手机不横溢。不得以设备/历史模板验证替代。
5. 重启服务后状态和审计不丢失；通过结论需要证据；备份恢复在隔离目录实际演练。
6. 配置语法、TLS 信任、服务账号文件权限、日志脱敏、容量/备份保留策略通过后，才由人类确认上线。

## SQLite 一致备份

本应用一份 SQLite 供所有会话共享。在线运行时**不要直接复制主数据库文件**：WAL 中可能有尚未 checkpoint 的提交，分开复制 db/wal/shm 也可能得到不一致集合。

人工选择其一并记录备份时间、应用版本、迁移版本、文件校验值和恢复验证结果：

- 在线一致快照：使用 SQLite 官方 backup API / `sqlite3` 的 `.backup`（系统工具需另行安装并核验）；对目标备份执行 `PRAGMA integrity_check`，预期仅 `ok`。不要在工具缺失时换成普通 `cp`。
- 停机快照：停止服务并确认所有数据库连接已关闭、无后台写入，再按 SQLite 文档完成 checkpoint/关闭；在停机窗口内保存完整状态集合，验证备份后再恢复服务。

数据库和备份包含账号散列、会话、硬件台账与审计，应放在独立、最小权限且必要时加密的位置。制定容量、保留周期、离机存储和恢复责任人；不要将备份放进版本库或 web 静态目录。

## 升级与回滚

1. 升级前保存通过完整性检查的备份和当前应用发布目录/配置版本，确认新版本在该快照上的迁移成功；运行用户只写状态目录。
2. 停写维护窗口内应用迁移并切换 `current`，健康身份、认证和真实读写验收全部通过再解除维护。
3. 仅当已证明新 schema 向后兼容才允许只回滚二进制。否则停止服务，保留失败状态副本，恢复与旧版配对的数据库快照和应用/配置；不对生产库随意逆向执行迁移 SQL。
4. 恢复快照会丢失备份后的编辑和审计，必须由人类明确接受恢复点，必要时先导出差异并做受控恢复；不得静默覆盖多人数据。
5. 恢复后重新做 SQLite 完整性、身份、登录、27 项台账与一次审计写入的验证，记录结果。
