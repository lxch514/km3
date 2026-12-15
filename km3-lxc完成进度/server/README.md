# server — 服务器端（阿里云 VPS）

C++17，**原生部署**（systemd + nginx）。**不用 Docker、不用 Redis/InfluxDB/RabbitMQ**。
架构见 `docs/架构设计/服务器端程序架构.md`。

## 构建

```sh
mkdir -p "$PWD/build-deps/pqxx-none"
bash tools/build_pqxx_compat.sh --build \
  --prefix "$PWD/build-deps/pqxx-none/prefix" --sanitizer none
cmake -S server -B build-server -DCMAKE_BUILD_TYPE=Debug \
  -DKM3_SANITIZER=none -DKM3_PQXX_PREFIX="$PWD/build-deps/pqxx-none/prefix"
cmake --build build-server -j2
ctest --test-dir build-server --output-on-failure
```

`KM3_PQXX_PREFIX` 必须是同 sanitizer 的静态 libpqxx 6.4.5 修补安装；构建器校验
manifest 和 archive SHA256，不回退到系统库。准备脚本默认 dry-run，`--build` 才下载固定
SHA256 的官方源、应用 PGresult 异常安全修补并安装到新的用户目录，不改系统库。
ASan 与 TSan 分别使用独立 prefix 和 `address` / `thread`；ASan 测试设置
`ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1`，TSan 用
`setarch "$(uname -m)" -R ctest --test-dir build-server --output-on-failure`。
本机 GCC 11 的旧 TSan runtime 不支持 `pthread_cond_clockwait` 拦截；保留 GCC 11 编译器，
TSan configure 额外传 `-DCMAKE_EXE_LINKER_FLAGS=-L/usr/lib/gcc/x86_64-linux-gnu/12`，
使用已安装的 GCC 12 `libtsan.so.2`（对应 `libgcc-12-dev`），并用 `ldd` 确认没有混入
`libtsan.so.0`。不关闭 TSan 检测或添加 suppression。

真实 PostgreSQL 测试需用户先执行审查过的本机安装入口，使用 Unix peer 的
`km3_framework_test`；配置时显式加 `-DKM3_TEST_POSTGRES=ON`。测试各建随机 schema 并清理，
默认关闭的 PG 测试不计为通过。若另有已验收的 M2 宿主 mock 二进制目录，配置
`-DKM3_TEST_DEVICE_BUILD_DIR=/absolute/path` 可在实际 server 进程测试中验证 C 路径。
正式运行入口为 `km3-server --config FILE`（也接受 `-config`），迁移可用
`--migrate-only --migrations-dir RELEASE_MIGRATION_DIRECTORY`。

## 结构

| 路径 | 内容 |
| --- | --- |
| `include/km3/server/permission.hpp` | 权限矩阵（四级角色 × 十项能力） |
| `src/permission.cpp` | 矩阵实现，`HasPermission` 是唯一判定入口 |
| `src/main.cpp` | 进程入口，接线应用、存储与运行时（Boost.Asio/Beast HTTP/WebSocket） |
| `migrations/0001_init.sql` | 初始架构；时序数据用 PostgreSQL 分区表 |
| `deploy/systemd/km3-server.service` | systemd 单元（含 `StartLimitBurst` 限流） |
| `config/config.json` | 配置模板 |

## 关键设计

- **数据库**：PostgreSQL 单实例，关系 + 时序（`sensor_data` 按月分区）+ 会话。
- **认证**：设备用 Ed25519 挑战应答；用户用服务端会话票据（非 JWT），可即时吊销。
- **命令**：普通较低优先级命令可离线入队；设备离线时优先级 1/2 的命令记录失败；超时由数据库 `timeout_at` 驱动，
  不给每条命令挂 goroutine。
- **紧急停止**：独立通道，允许插队，**先发后记**。
- **健康检查分级**：`/healthz` 永远 200；`/readyz` 才查数据库。

## 依赖

```sh
sudo apt-get install -y build-essential cmake ninja-build libboost-all-dev \
  libssl-dev libpq-dev libpqxx-dev libsodium-dev libprotobuf-dev \
  protobuf-compiler nlohmann-json3-dev libspdlog-dev libfmt-dev postgresql-16 nginx certbot
```

## 状态

以源码提交 `6187098a` 为基准：进程入口接入 Boost.Asio/Beast HTTP/WebSocket 运行时和应用处理；PostgreSQL 存储实现命令插入、待处理查询、发送/回执/完成及超时状态更新，命令服务包含较低优先级命令离线入队、队列上限与到期处理路径（离线时优先级 1/2 记录失败）。仓库含传输、应用、存储及命令服务测试，真实 PostgreSQL 测试默认关闭并需显式启用。本段依据源码阅读；实际本地测试见 [M36 阶段报告](../docs/协作开发/主框架/M36-终报-2026-11-16.md)，不据此推断当前部署或完整生产验收。
