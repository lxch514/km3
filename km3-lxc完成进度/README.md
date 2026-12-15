# km3

墙面/绳索作业机器人系统。四类客户端协同：

| 端 | 硬件 | 技术栈 | 角色 |
| --- | --- | --- | --- |
| 设备端 | TL3588（RK3588，8GB/64GB eMMC，Ubuntu 22.04 + PREEMPT_RT） | C++17，原生部署 | 被控机器人 |
| 上位机端 | 云卓 G30 | Android 原生（Kotlin） | 操作控制台 |
| 服务器端 | 阿里云 VPS | C++，原生部署 | 后端能力 |
| 管理端 | 浏览器 | TypeScript + Vue 3，静态托管 | 后台：总览、日志、用户、固件下发 |

## 仓库结构

```
km3/
├── docs/架构设计/           设计权威（单一事实来源），9 份文档
├── docs/                    需求、硬件清单、主板技术资料
├── common/                  C++ 共享层：错误码、Result（设备端与服务器端共用）
├── device/                  设备端 C++ 工程（交叉编译 aarch64）
│   ├── include/km3/         spsc_ring.hpp（实时边界）、rt_types.hpp
│   ├── proto/km3.proto      与前端共用的协议定义
│   ├── src/apps/            rt-controller / core / video
│   ├── src/{hal,rt-control,middleware,services}/
│   ├── tests/               单元测试（零依赖骨架 + 将来可换 GTest）
│   ├── deploy/              systemd 单元、udev 规则
│   └── config/device.json   配置模板
├── server/                  服务器端 C++ 工程（原生部署）
│   ├── include/km3/server/  permission.hpp（权限矩阵）
│   ├── migrations/          编号 SQL（PostgreSQL 分区表）
│   ├── deploy/systemd/      km3-server.service
│   └── config/config.json
├── android/                 上位机 Android 工程（Kotlin + Compose）
├── admin-web/               管理页面 Web 工程（TypeScript + Vue 3）
├── tools/                   安装、部署、固件签名脚本
├── .github/workflows/       CI（双消毒器矩阵 + 文档引用检查）
└── harness/                 用户独自维护，agent 不介入
```

## 文档

设计权威在 `docs/架构设计/`：

- `系统总体架构.md` — 分层、网络拓扑、技术选型
- `设备端程序架构.md` — 实时控制、进程划分、硬件归属
- `服务器端程序架构.md` — 服务、数据模型、API
- `前端程序架构.md` — Android 应用架构
- `通信协议规范.md` — 三端之间的协议
- `管理端Web程序架构.md` — 管理页面（Web）技术栈、工程结构、认证与边界
- `开发规范.md` — 编码规范、Git 流程、测试与 CI
- `README.md` — 架构摘要与实施计划

- [机械结构参考](docs/机械模型/README.md) — 正立简化模型、模块坐标索引与内网浏览入口
- [协作开发入口](docs/协作开发/README.md) — 任务分工、接口、联调与交接
- [G30 厂商 SDK 示例索引](docs/硬件手册/G30/README.md) — 遥控器与视频资料入口

## 快速开始与构建

以下命令在仓库根目录执行，示例面向 Ubuntu x86_64。先安装 C++ 依赖（会修改系统，由使用者自行执行）：

```sh
sudo bash tools/install-deps.sh
```

### 设备端

host 和 ASan 使用各自构建目录：

```sh
cmake -S device -B build-host -DCMAKE_BUILD_TYPE=Debug -DKM3_SANITIZER=none -DKM3_BUILD_TESTS=ON -DKM3_ENABLE_PROTO=ON -DKM3_DRV_MODEL=pmp4010
cmake --build build-host -j3
ctest --test-dir build-host --output-on-failure
cmake -S device -B build-asan -DCMAKE_BUILD_TYPE=Debug -DKM3_SANITIZER=address -DKM3_BUILD_TESTS=ON -DKM3_ENABLE_PROTO=ON -DKM3_DRV_MODEL=pmp4010
cmake --build build-asan -j3
ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 ctest --test-dir build-asan --output-on-failure
```

TSan 先构建固定版本的插桩 libzmq。前缀必须是当前用户拥有的全新绝对路径，不需要 sudo；重复构建请换一个不存在的前缀。脚本不带 `--build` 时仅预览，可用 `--archive` 指定已下载的源码包。

```sh
ZMQ_TSAN_PREFIX="$HOME/.cache/km3/libzmq-4.3.4-tsan"
bash tools/build_tsan_zmq.sh --build --prefix "$ZMQ_TSAN_PREFIX"
PKG_CONFIG_PATH="$ZMQ_TSAN_PREFIX/lib/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}" cmake -S device -B build-tsan -DCMAKE_BUILD_TYPE=Debug -DKM3_SANITIZER=thread -DKM3_BUILD_TESTS=ON -DKM3_ENABLE_PROTO=ON -DKM3_DRV_MODEL=pmp4010 -DCMAKE_BUILD_RPATH="$ZMQ_TSAN_PREFIX/lib"
cmake --build build-tsan -j3
LD_LIBRARY_PATH="$ZMQ_TSAN_PREFIX/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" setarch x86_64 -R ctest --test-dir build-tsan --output-on-failure
```

这里通过构建 RPATH 和测试运行时库路径选择插桩库，不使用 TSan suppression。`setarch` 需要当前环境允许关闭地址随机化。

ARM64 交叉编译的工具链路径必须是绝对路径；交叉产物不在 x86_64 主机执行：

```sh
cmake -S device -B build-arm64 -DCMAKE_TOOLCHAIN_FILE="$PWD/device/cmake/aarch64-linux-gnu.cmake" -DCMAKE_BUILD_TYPE=Release -DKM3_SANITIZER=none -DKM3_BUILD_TESTS=ON -DKM3_ENABLE_PROTO=ON -DKM3_DRV_MODEL=pmp4010
cmake --build build-arm64 -j3
```

### 服务器端

先构建经过修补的 libpqxx 到一个全新的用户前缀，构建库和服务器的 sanitizer 必须一致：

```sh
PQXX_PREFIX="$HOME/.cache/km3/libpqxx-6.4.5-none"
bash tools/build_pqxx_compat.sh --build --prefix "$PQXX_PREFIX" --sanitizer none
cmake -S server -B build-server -DCMAKE_BUILD_TYPE=Debug -DKM3_SANITIZER=none -DKM3_BUILD_TESTS=ON -DKM3_PQXX_PREFIX="$PQXX_PREFIX"
cmake --build build-server -j2
ctest --test-dir build-server --output-on-failure
```

真实 PostgreSQL 16 集成测试是可选项，需要独立的本地测试数据库及权限；参考 `tools/testing/install_pg16_test.sh` 的说明，由使用者审阅后自行安装和配置。完成后添加 `-DKM3_TEST_POSTGRES=ON` 重新配置；如需实际设备 mock 互操作，还需指定 `-DKM3_TEST_DEVICE_BUILD_DIR="$PWD/build-host"`。默认测试不代表真实数据库集成验证。

### Android

需要 JDK 17 和 Android SDK 34（含 build-tools 34.0.0、platform-tools）。`tools/android-setup.sh` 还检查 NDK 26.1.10909125；当前 Android 构建配置未声明 NDK 或原生构建，此次测试不以下载 NDK 为前提。运行 `bash tools/android-setup.sh` 检查环境并参考其提示；各人自己创建被 Git 忽略的 `android/local.properties`，将 `sdk.dir` 设置为本机 SDK 路径。首次需要联网下载 Gradle 和依赖，缓存齐全后可离线重跑：

```sh
cd android
./gradlew --no-daemon --no-build-cache --max-workers=2 :app:testDebugUnitTest :app:assembleDebug
./gradlew --offline --no-daemon --no-build-cache --max-workers=2 :app:testDebugUnitTest :app:assembleDebug
cd ..
```

### 第三方资料与机检

云卓 SDK 四个快照不入库；预览 `python3 -I tools/fetch_third_party.py`，实际拉取运行 `python3 -I tools/fetch_third_party.py --apply`。来源和使用边界见 [快照索引](third_party/skydroid/README.md)。仓库根目录的七项机检：

```sh
bash tools/check-deps.sh
bash tools/check-docs.sh
bash tools/check-drivers.sh
bash tools/check-manual-citations.sh
python3 tools/hwdriver/gen-canopen.py --check
python3 tools/hwdriver/gen-pmp4010-access.py --check
python3 tools/hwdriver/gen-od.py --model pmp4010 --check
```

主机工具测试可运行 `python3 -B -m unittest discover -s tools/tests -v`。

## 状态与验收边界

主框架交付、已知缺口和复现证据见 [协作入口](docs/协作开发/README.md)与 [里程碑报告](docs/协作开发/主框架/)。M8 的三端和急停解除验收使用软件 mock，不能代替真实执行器及现场验收；各次验证的版本、命令、结果和限制以对应报告为准。

[设备一键部署说明](docs/部署/设备一键部署.md)描述部署入口和使用边界；部署和现场操作须按现场条件单独授权。
