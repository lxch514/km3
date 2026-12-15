# M3 本机 PostgreSQL 16 测试准备

最新进展（2026-11-06 05:39 UTC）：用户已执行本机安装并回复“已安装”。主会话独立确认 PostgreSQL `160015`、`16/main` online、`listen_addresses=localhost`，测试库 owner/user 为普通角色 `zakiu`、所有管理特权为 false。实际 APT 动作与原计划一致，原始输出见 [安装后独立取证](证据/M3/independent/pg-install/summary.json)。以下保留安装前审查快照；真实业务集成测试另行记录，不由安装结果推断。

本入口面向 Ubuntu 22.04 jammy amd64 本机，安装 PostgreSQL 16 server/client，并使用 Unix socket peer 身份建立普通测试角色及专用数据库 `km3_framework_test`。已有 libpq/libpqxx 开发库不能代替数据库服务。当前只完成只读预检、官方元数据认证和隔离 APT 模拟；尚未安装、启动数据库或执行真实数据库集成测试。默认预检不需要 sudo：

```bash
cd /home/zakiu/km3
./tools/testing/install_pg16_test.sh
./tools/testing/install_pg16_test.sh --help
```

当前已核实的最小事务（2026-11-06）：

| 包 | 当前版本 | 安装目标 |
| --- | --- | --- |
| `libpq5:amd64`、`libpq5:arm64`、`libpq-dev:amd64` | `14.24-0ubuntu0.22.04.1` | 三者同步升级至 `16.15-1.pgdg22.04+2` |
| `postgresql-16`、`postgresql-client-16` | 未安装 | 新装 `16.15-1.pgdg22.04+2` |
| `postgresql-common`、`postgresql-client-common` | 未安装 | 新装 `293.pgdg22.04+1` |
| `libjson-perl` | 未安装 | 新装 Ubuntu `4.04000-1` |

隔离模拟退出码 0，原始汇总为 `3 upgraded, 5 newly installed, 0 to remove and 79 not upgraded.`；完整原始输出见 [apt-simulation-16-full.log](证据/ARCHIVE-INDEX.md#entry-48d1386741859501ee3a)，精确命令和隔离配置见 [isolated-apt-command.txt](证据/ARCHIVE-INDEX.md#entry-98e1f9a3bf0c84858438)。模拟读取实际 dpkg 已安装状态，复制已有 APT 索引到 `/tmp`，下载并认证 PGDG 元数据；未运行系统 APT update，未下载或解压任何 `.deb`。`libpqxx-6.4` 和 `libpqxx-dev` 保留原版本，两个架构的 libpq 与开发包均保留。

PGDG `main` 组件当前默认提供 libpq 18.6；配套的 **16** 组件提供 libpq 16.15。脚本启用 `main 16`、`amd64 arm64`，无需跳到 libpq 18。PGDG 全源优先级设为 1；仅 PG16 server/client/common 的 `main` 包以及 libpq5/libpq-dev 的 `16` 组件设为 500，避免此源推动其他已安装包升级以及未来 libpq 自动跳到 18。当前候选优先级见 [apt-policy-16.txt](证据/ARCHIVE-INDEX.md#entry-48f275e2103f17d7d89f)。

这仍是**系统级客户端库由 14 升到 16**，会影响本机及 arm64 交叉链接所用的 libpq 和开发头文件。PGDG 官方说明 libpq 对旧版本兼容，但隔离 APT 模拟只证明包依赖可解，不能代替现有 libpqxx 应用与交叉编译产物的 ABI/运行验证。安装后需要重新配置/构建并执行本项目真实数据库测试；未执行的门禁不能写成通过。

用户查看事务后，由需要成为测试数据库所有者的本机用户亲自执行：

```bash
cd /home/zakiu/km3
sudo ./tools/testing/install_pg16_test.sh --apply
```

脚本执行时从 APT 认证后的当前 PGDG 元数据读取精确版本，要求 server/client、两个架构 libpq5 和 libpq-dev 的 **16.x 完整版本相同**，common/client-common 也必须同版；上述表格是本次审查的快照，不是在代码里固化未来未经核实的包版本。每次执行重新保存完整模拟并校验：不允许删除、降级或升级三个 libpq 包以外的已安装包，依赖变动超出边界即停止。实际安装将模拟中的全部新装/升级包固定到其精确版本，并使用 APT `Pre-Install-Pkgs` VERSION 3 钩子，在 dpkg 前重新检查实际包名、架构、版本和动作；偏离清单即拒绝。完整运行、模拟、清单及实际包动作保存在脚本打印的 `/var/tmp/km3-pg16-setup.*/`，失败也保留；实际包动作日志不记录可能包含代理秘密的 APT 配置区。钩子协议依据 [Ubuntu jammy apt.conf(5)](https://manpages.ubuntu.com/manpages/jammy/man5/apt.conf.5.html) 的 `Pre-Install-Pkgs` 说明。

脚本遇到既有 PostgreSQL 目录、配置、服务器包、5432 端口、Unix socket 或无关 PGDG 源即停止。PGDG 密钥只授予专用源；以官方指纹 `B97B0AFCAA1A47F044F244A07FCC7D46ACCC4CF8` 校验下载结果。网络失败后允许安全重试：已有 KM3 专用 key/source/pin 必须是 root 所有、0644、非符号链接的普通文件且内容完全匹配；仅精确匹配上一版 KM3 `amd64/main` 源时允许迁移为本次 `amd64 arm64/main 16` 源。其他差异停止。若包安装已经部分执行，残留 PostgreSQL 目录或配置会触发人工检查，不自动回滚或接管。

安装阶段只接受新装的默认 `16/main`，检查端口 5432 和 `listen_addresses=localhost`，必要时启动新集群。随后建立与实际 `SUDO_USER` 同名的普通登录角色和其所有的 `km3_framework_test` 数据库；角色不得具有超级用户、建库、建角色、复制、绕过 RLS 或角色成员权限。已有对象须先校验，不重设密码；不配置应用管理员、不执行迁移。

成功输出的无密码 DSN 形式为 `host=/var/run/postgresql port=5432 dbname=km3_framework_test user=zakiu`（以实际 sudo 用户为准）。用户安装完成后，可按同一普通用户验证：

```bash
psql 'host=/var/run/postgresql port=5432 dbname=km3_framework_test user=zakiu' -X -v ON_ERROR_STOP=1 -c 'SELECT version(), current_user, current_database();'
psql 'host=/var/run/postgresql port=5432 dbname=km3_framework_test user=zakiu' -X -v ON_ERROR_STOP=1 -c 'CREATE TEMP TABLE km3_probe (n int); INSERT INTO km3_probe VALUES (1); SELECT * FROM km3_probe;'
```

官方依据：[Ubuntu 安装页](https://www.postgresql.org/download/linux/ubuntu/)说明支持 jammy、amd64/arm64 及专用源密钥；[PGDG APT 文档](https://wiki.postgresql.org/wiki/Apt)说明指定大版本包；[APT FAQ](https://wiki.postgresql.org/wiki/Apt/FAQ)说明按大版本选择 libpq 组件与 pinning。签名 InRelease、密钥及索引 SHA256 记录见 [sources.txt](证据/ARCHIVE-INDEX.md#entry-5e2fb612bdc35f1d376e) 和 [dependencies.txt](证据/ARCHIVE-INDEX.md#entry-2d45b89b43c3f49a83e5)。旧版 main-only 的阻塞判断、404、早期误用 `--apply` 的失败记录均保留在证据中；最新 `bash -n`、help、默认只读预检均退出 0，见 [checks.log](证据/ARCHIVE-INDEX.md#entry-3cc0849f176c3761e1d5)。真实安装及 APT 钩子尚未执行，仍须用户执行上述 sudo 命令。
