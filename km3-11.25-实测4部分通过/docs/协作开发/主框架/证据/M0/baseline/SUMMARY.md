# M0 本地基线与检查证据

冻结 HEAD：`0ee1967df6ea3219554bd6bea321878f209b0201`。冻结时间：`2026-11-06T02:48:05.744081+00:00`。

工作目录为 `/home/zakiu/km3`。只写本证据目录；未改业务、测试或构建配置，未 commit/push，未安装系统依赖、sudo、远端操作或运行真实硬件。原有脏文件保留。

## 不可变快照

- `status-short.txt`：最早完整 `git -c core.quotepath=false status --short` 原始输出。
- `status-porcelain-v1.z`：最早 `git status --porcelain=v1 -z --untracked-files=all` 原始输出。
- `untracked-sha256.json`：3207 项未跟踪文件/链接，排除本目录及任何路径分量为 harness 的条目；链接哈希为链接目标文本。
- `tracked-working-tree-sha256.json`：7762 个 tracked 工作树普通文件，涵盖关键源码、检查脚本和获授权待修架构文档初始 SHA256。
- 初次快照脚本因宿主 Python 没有 `hashlib.file_digest` 报 AttributeError；随后流式 SHA256 补齐，最初 HEAD/status 保留，未重新抓取替代。
- `concurrent-working-tree-delta.json`：收尾复核仅9份父会话架构修订文档相对初始 hash 变化；没有业务/测试/构建配置变化。

## 已跑结果

| 套件 | 数量与结果 | 退出码 |
| --- | --- | --- |
| 设备 native KM3_SANITIZER=none | 17/17 | 0 |
| 设备 ASan+UBSan | 17/17 | 0 |
| 设备 TSan，setarch x86_64 -R | 17/17 | 0 |
| 服务器 none / ASan+UBSan / TSan | 每组1/1 | 各0 |
| PMP4010 独立 C++ mock/backend/preflight | 2/2 | 0 |
| Python tools/tests | 48/48 | 0 |
| Python tools/hwtui | 218/218 | 0 |
| Python PMP4010工具含PTY | 472/472 | 0 |
| Python dashboard container | 22/22 | 0 |
| Android existing unit | 8/8，XML附于 android-results/ | 在线0，先前离线1 |
| admin-web unit | 7/7 | 0 |
| dashboard unit | 57/57，5文件 | 0 |
| dashboard integration | 92通过，2失败，共94 | 1 |
| dashboard E2E | 9/9，缓存shell1208 | 重试0，首次1 |
| check-docs / deps / drivers / manual-citations | 四条分别运行 | 各0 |
| gen-od / gen-canopen / gen-pmp4010-access --check | 分别运行 | 1 / 0 / 0 |

## 已有失败与重试

1. `generator-od.log`：od_generated.hpp 与 canopen_consts.py 的来源 SHA 注释期望为 `6fb20e791057179897ec9e6df0fca15a15e0d0960157817fb92270d52c4f7bbc`，磁盘为 `1cc28b19cf94349d83497af7c252a5fa68702af433df7fd7afd431b6cdfa6a6e`。只记录，不再生成/修复。
2. `dashboard-integration-retry.log`：inventory.test.ts:70 断言 revision2/旧sourceSha256，数据实际revision3/98ea5978c04ac14e19d0732a6cd916858cae973a5b1303c3e942f9acb08a780d；:208 归档历史revision同样期望2实际3。首次 `dashboard-integration.log` 因临时副本漏拷贝 packages/db/data fixture而加载失败，86项通过；补齐只读fixture后得到上述真实基线，不将首次失败归因于工程。
3. Android首次offline因缓存无JUnit/MockK/coroutines-test失败，0项执行；同一副本在线解析现有项目依赖后8/8，保留两次日志。无系统依赖安装。
4. E2E首次因Playwright默认shell1248缺失而9项启动失败；通过现有配置变量 PLAYWRIGHT_CHROMIUM_EXECUTABLE 指向缓存shell1208，重试9/9。临时副本节点依赖符号链接触发Vite字体路径allow-list警告，测试仍通过；这不证明字体资源交付正常。
5. check-deps rc0但报告 Python3 未列入依赖映射，不能把它写成所有映射均已核验。

## 范围与资源

四闸门执行前审查扫描根：check-docs三个根find均有`./harness` prune；deps仅明确文件；drivers/manual-citations只扫驱动树。未改脚本、未用排除wrapper。git只枚举索引/未跟踪文件名；未对harness遍历、读取或写入。测试递归仅固定源码/临时夹具根。检查脚本mtime已记录于script-stat.json；少数工具测试首次静态rg检查在补记mtime前执行，不能声称所有工具源码读取均严格先stat。

开始时可用内存约7.1GiB、swap33GiB；检查既有build目录但未复用/删除。C++构建均独占/tmp、-j2，CTest -j1；Android max-workers2。Web/Android复制源码到/tmp后运行，不改原项目。dashboard仅127.0.0.1临时端口13240/13241，以及既有setup.e2e临时服务3210/3211，结束时监听与测试进程已退出。

设备配置输出 ZeroMQ未找到，km3_middleware跳过；server libpqxx未找到，使用libpq回退。这是现有构建事实，不能视为IPC/数据库主框架已实现。

保留 `/tmp/km3-mainframework-m0-*` 构建/源码副本与E2E结果用于后续独立复核；未清理他人目录。没有测试进程持续运行。

路由记录：requested laborer / gpt-6.1-sol / medium / fork none；latest last_token_usage.input_tokens unknown，派单packet估计<12K，非实测；本工具界面无resolved model/effort/input metadata，均记unknown，不宣称运行路由验活。

## 逐条命令、退出码与原始输出

每行对应独立 subprocess 执行，退出码直接取 returncode；完整输出在同名.log，参数/cwd/起始时间/时长在同名.json。未用pipeline尾命令覆盖退出码。

| 标签 | 原始命令 | rc | 输出 |
| --- | --- | --- | --- |
| gate-docs | `bash tools/check-docs.sh` | 0 | [gate-docs.log](gate-docs.log) |
| gate-deps | `bash tools/check-deps.sh` | 0 | [gate-deps.log](gate-deps.log) |
| gate-drivers | `bash tools/check-drivers.sh` | 0 | [gate-drivers.log](gate-drivers.log) |
| gate-manual-citations | `bash tools/check-manual-citations.sh` | 0 | [gate-manual-citations.log](gate-manual-citations.log) |
| generator-od | `python3 -I tools/hwdriver/gen-od.py --model pmp4010 --check` | 1 | [generator-od.log](generator-od.log) |
| generator-canopen | `python3 -I tools/hwdriver/gen-canopen.py --check` | 0 | [generator-canopen.log](generator-canopen.log) |
| generator-access | `python3 -I tools/hwdriver/gen-pmp4010-access.py --check` | 0 | [generator-access.log](generator-access.log) |
| device-none-config | `cmake -S device -B /tmp/km3-mainframework-m0-device-none -DCMAKE_BUILD_TYPE=Debug -DKM3_SANITIZER=none` | 0 | [device-none-config.log](device-none-config.log) |
| device-none-build | `cmake --build /tmp/km3-mainframework-m0-device-none -j2` | 0 | [device-none-build.log](device-none-build.log) |
| device-none-ctest | `ctest --test-dir /tmp/km3-mainframework-m0-device-none --output-on-failure -j1` | 0 | [device-none-ctest.log](device-none-ctest.log) |
| python-tools | `python3 -I -m unittest discover -s tools/tests -p 'test_*.py' -v` | 0 | [python-tools.log](python-tools.log) |
| python-hwtui | `python3 -I -m unittest discover -s tools/hwtui -p 'test*.py' -v` | 0 | [python-hwtui.log](python-hwtui.log) |
| python-pmp4010 | `env PMP4010_VELOCITY_LIBRARY=/tmp/km3-mainframework-m0-device-none/libpmp4010_velocity.so python3 -I -m unittest discover -s device/drivers/pmp4010/tools -p '_test_*.py' -v` | 0 | [python-pmp4010.log](python-pmp4010.log) |
| device-asan-config | `cmake -S device -B /tmp/km3-mainframework-m0-device-asan -DCMAKE_BUILD_TYPE=Debug -DKM3_SANITIZER=address` | 0 | [device-asan-config.log](device-asan-config.log) |
| device-asan-build | `cmake --build /tmp/km3-mainframework-m0-device-asan -j2` | 0 | [device-asan-build.log](device-asan-build.log) |
| android-unit | `bash /tmp/km3-mainframework-m0-android/gradlew -p /tmp/km3-mainframework-m0-android --offline --no-daemon --max-workers=2 -Dorg.gradle.parallel=false testDebugUnitTest` | 1 | [android-unit.log](android-unit.log) |
| device-tsan-config | `cmake -S device -B /tmp/km3-mainframework-m0-device-tsan -DCMAKE_BUILD_TYPE=Debug -DKM3_SANITIZER=thread` | 0 | [device-tsan-config.log](device-tsan-config.log) |
| device-asan-ctest | `ctest --test-dir /tmp/km3-mainframework-m0-device-asan --output-on-failure -j1` | 0 | [device-asan-ctest.log](device-asan-ctest.log) |
| device-tsan-build | `cmake --build /tmp/km3-mainframework-m0-device-tsan -j2` | 0 | [device-tsan-build.log](device-tsan-build.log) |
| server-none-config | `cmake -S server -B /tmp/km3-mainframework-m0-server-none -DCMAKE_BUILD_TYPE=Debug -DKM3_SANITIZER=none` | 0 | [server-none-config.log](server-none-config.log) |
| standalone-none-config | `cmake -S tools/pmp4010_cpp_test -B /tmp/km3-mainframework-m0-pmp4010-none -DCMAKE_BUILD_TYPE=Debug -DPMP4010_SANITIZER=none` | 0 | [standalone-none-config.log](standalone-none-config.log) |
| device-tsan-ctest | `setarch x86_64 -R ctest --test-dir /tmp/km3-mainframework-m0-device-tsan --output-on-failure -j1` | 0 | [device-tsan-ctest.log](device-tsan-ctest.log) |
| server-none-build | `cmake --build /tmp/km3-mainframework-m0-server-none -j2` | 0 | [server-none-build.log](server-none-build.log) |
| server-none-ctest | `ctest --test-dir /tmp/km3-mainframework-m0-server-none --output-on-failure -j1` | 0 | [server-none-ctest.log](server-none-ctest.log) |
| standalone-none-build | `cmake --build /tmp/km3-mainframework-m0-pmp4010-none -j2` | 0 | [standalone-none-build.log](standalone-none-build.log) |
| python-dashboard-container | `python3 -I -m unittest discover -s tools/driver-dashboard/deploy/container -p 'test_*.py' -v` | 0 | [python-dashboard-container.log](python-dashboard-container.log) |
| server-asan-config | `cmake -S server -B /tmp/km3-mainframework-m0-server-asan -DCMAKE_BUILD_TYPE=Debug -DKM3_SANITIZER=address` | 0 | [server-asan-config.log](server-asan-config.log) |
| standalone-none-ctest | `ctest --test-dir /tmp/km3-mainframework-m0-pmp4010-none --output-on-failure -j1` | 0 | [standalone-none-ctest.log](standalone-none-ctest.log) |
| server-asan-build | `cmake --build /tmp/km3-mainframework-m0-server-asan -j2` | 0 | [server-asan-build.log](server-asan-build.log) |
| android-unit-online | `bash /tmp/km3-mainframework-m0-android/gradlew -p /tmp/km3-mainframework-m0-android --no-daemon --max-workers=2 -Dorg.gradle.parallel=false testDebugUnitTest` | 0 | [android-unit-online.log](android-unit-online.log) |
| server-asan-ctest | `ctest --test-dir /tmp/km3-mainframework-m0-server-asan --output-on-failure -j1` | 0 | [server-asan-ctest.log](server-asan-ctest.log) |
| server-tsan-config | `cmake -S server -B /tmp/km3-mainframework-m0-server-tsan -DCMAKE_BUILD_TYPE=Debug -DKM3_SANITIZER=thread` | 0 | [server-tsan-config.log](server-tsan-config.log) |
| server-tsan-build | `cmake --build /tmp/km3-mainframework-m0-server-tsan -j2` | 0 | [server-tsan-build.log](server-tsan-build.log) |
| admin-web-unit | `node /home/zakiu/km3/admin-web/node_modules/vitest/vitest.mjs run --root /tmp/km3-mainframework-m0-admin-web --maxWorkers=2 --minWorkers=1` | 0 | [admin-web-unit.log](admin-web-unit.log) |
| dashboard-unit | `/home/zakiu/km3/tools/driver-dashboard/node_modules/.bin/vp test --project unit --run --maxWorkers=2` | 0 | [dashboard-unit.log](dashboard-unit.log) |
| server-tsan-ctest | `setarch x86_64 -R ctest --test-dir /tmp/km3-mainframework-m0-server-tsan --output-on-failure -j1` | 0 | [server-tsan-ctest.log](server-tsan-ctest.log) |
| dashboard-integration | `/home/zakiu/km3/tools/driver-dashboard/node_modules/.bin/vp test --project integration --run --maxWorkers=2` | 1 | [dashboard-integration.log](dashboard-integration.log) |
| dashboard-e2e | `env E2E_TEST_PORT=13240 /home/zakiu/km3/tools/driver-dashboard/apps/web/node_modules/.bin/playwright test --workers=2` | 1 | [dashboard-e2e.log](dashboard-e2e.log) |
| dashboard-integration-retry | `/home/zakiu/km3/tools/driver-dashboard/node_modules/.bin/vp test --project integration --run --maxWorkers=2` | 1 | [dashboard-integration-retry.log](dashboard-integration-retry.log) |
| dashboard-e2e-existing-browser | `env E2E_TEST_PORT=13240 PLAYWRIGHT_CHROMIUM_EXECUTABLE=/home/zakiu/.cache/ms-playwright/chromium_headless_shell-1208/chrome-headless-shell-linux64/chrome-headless-shell /home/zakiu/km3/tools/driver-dashboard/apps/web/node_modules/.bin/playwright test --workers=2` | 0 | [dashboard-e2e-existing-browser.log](dashboard-e2e-existing-browser.log) |

补充环境预检：`arm64-dependency-preflight.log` 明确记录 dpkg-query 子命令 rc1；libssl-dev:arm64 与 libprotobuf-dev:arm64 已安装，libzmq3-dev:arm64 / libsodium-dev:arm64 缺失，但有版本化运行库；此评估包装命令rc0不表示包查询全部成功。
