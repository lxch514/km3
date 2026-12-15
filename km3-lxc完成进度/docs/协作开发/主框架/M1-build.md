# M1 构建、依赖与隔离验收

日期：2026-11-06。构建子任务已完成；本报告只证明构建契约、既有测试保留、链接边界与交叉产物，不代表三端主框架已接线或现场验收完成。

## 交付范围

- 设备/服务器/公共层 CMake 接入独立 `km3_security` 与 header-only `km3_driver_api`，挂接 security、driver_api、proto_contract。安全库源码、协议/API/向量由各自 owner 提供，本子任务未修改它们。
- `common/cmake/Km3Dependencies.cmake`：ZeroMQ/libpqxx/libsodium/protobuf 通过 pkg-config；arm64 显式清空继承 PKG_CONFIG_PATH，限制 target/架构无关 metadata 根，并仅在 metadata 的目标库目录查找无版本开发链接。发现 host 库或缺开发包即失败，不从版本化运行库伪造开发包。
- protoc 作为 host 可执行工具单独查找/运行校验版本，与目标 libprotobuf 的 pkg-config target 分离；目标头文件经实际交叉编译器 probe。Boost.Asio/Beast 通过编译器 header probe，Boost.System 采用 header-only 定义。
- PMP4010 生产 library 单独 `EXCLUDE_FROM_ALL`，默认不编译/链接注册生产驱动；既有隔离mock和OD负编译测试保持。删除生产旁路选项转发；truthy `KM3_ALLOW_UNVERIFIED_OD` 在配置时明确 FATAL，mock私有宏保持不变。
- `install-deps.sh --check-arm64` 无需root，只读报告四包；`--arm64-only` 是可审查的最小安装入口，不改apt源/外来架构。原默认分组保留。用户自行安装后四包实测齐全；agent没有sudo、安装/解包依赖。
- `check-deps.sh` 扫描明确的 device/server/common CMake 与 common/cmake/*.cmake，涵盖实际 pkg helper 调用与Boost header helper。未知依赖仍明确报告，缺包仍非零。新增3项隔离fixture测试（含6种逐包删除负例）。

## 冻结与最终结果

在API/proto与security owner最终ready后，封存 [162源码文件hash](证据/ARCHIVE-INDEX.md#entry-a54562c003c7f97f79c8)，manifest SHA256 `c27ae3a1d523769703e40fa89d9ff71c2ef320ddd3aa0de444b24885f4854204`。末次核对162文件0变化。F10新增两个纯Kotlin文件已追加于 [补充hash](证据/ARCHIVE-INDEX.md#entry-48aec821873c28ea39fd)，未使既有C++输入变化；对应owner证据XML为17项、0失败（8帧/4安全/5模块），root独立Android验收另行记录，本构建子任务未重跑Android或C++。

所有下表最终构建/测试按 none→ASan→TSan→server→arm64 串行执行；C++编译 -j2、CTest -j1，全部放独占 /tmp/km3-mainframework-m1-*。

| 验收 | 最终结果 | rc |
| --- | --- | --- |
| device none / ASan+UBSan / TSan(setarch x86_64 -R) | 各20/20 | 各0 |
| server none / ASan+UBSan / TSan(setarch x86_64 -R) | 各2/2 | 各0 |
| arm64 Release，绝对toolchain | default build成功，五个代表产物均ELF AArch64 | 0 |
| 原测试注册 | 原17全部保留，新增driver_api/proto_contract/security | -N为20，集合断言0 |
| 最终API / proto / security断言 | 154 / 301 / 152 checks，各0 failures | CTest0 |
| 依赖gate fixture | 3测试，其中6种单独删包均实际rc1、完整配置rc0、unknown明确提示 | 0 |
| 四闸门 docs / deps / drivers / manual-citations | 四条分别执行 | 各0 |
| 三生成器OD / CANopen / access | 保留M0已有OD来源hash注释漂移 | 1 / 0 / 0 |

最终完整CTest输出与内部断言数分别保存在 `final-*-ctest.log`、`final-*-LastTest.log`；未以缺依赖跳过或零项执行写成通过。

## 负例与链接边界

- [最终显式生产构建](证据/ARCHIVE-INDEX.md#entry-0b0d8a572c6295937f0d) rc2，失败直接来自既有OD `#error`；[显式ON配置](证据/ARCHIVE-INDEX.md#entry-fc8a89a4eb990584fe8e) rc1，诊断明确禁止生产旁路。两项是预期拒绝，并非交付构建失败。
- [最终生产编译命令](证据/ARCHIVE-INDEX.md#entry-5f917dbab10093f447c7) 没有 KM3_ALLOW_UNVERIFIED_OD / PMP4010_OD_VERIFIED。既有 `pmp4010_production_od_guard` / `verified_fixture` / `mock_contract` 均实际执行通过。
- [RT目标图遍历](证据/ARCHIVE-INDEX.md#entry-a0fd73251fd96d68e0ef) 显示 km3_core、km3_hal、km3_rt_control 传递闭包只有common/Threads等原语，没有security/OpenSSL/sodium/JSON/protobuf/ZeroMQ。安全库单向依赖common；common/core不反向依赖安全库。
- [arm64 security NEEDED](证据/ARCHIVE-INDEX.md#entry-b7c292efc10449249535) 有libcrypto.so.3/libsodium.so.23；[arm64 rt进程NEEDED](证据/ARCHIVE-INDEX.md#entry-0ce4ea3bb1c016d5c448) 仅标准库/libgcc/libc/loader，无crypto/sodium。
- [host pkg-config污染负例](证据/ARCHIVE-INDEX.md#entry-a59b3f56b14954df7586) 在人为指定x86 metadata根后rc1拒绝x86 libzmq.so；正常cross目标实际链接路径在arm64目录，protoc命令仍是/usr/bin/protoc。

## 保留的过程失败与限制

1. 第一次PMP目录级EXCLUDE_FROM_ALL写法被旧driver检查regex拒绝（gate-drivers rc1）；调整为library目标级EXCLUDE后及最终四闸门均rc0，未弱化driver checker。
2. TSan首次build rc2：API owner在生成期间更新proto/test，旧生成头仍uint32而新test要求string。失败日志保留；两owner随后明确freeze，统一hash后重建，最终三种设备配置均20/20。早期成功不替代冻结后的验收。
3. `arm64-check` 首次rc1准确报告两缺包，用户执行安装后 `arm64-check-after-install` rc0。早期probe标签 `cross-dependency-probe-missing` 恰逢安装完成而实际rc0；它不是缺包拒绝证据，真实缺包证据是上述只读check。
4. OD生成器rc1与M0一致，仅两份来源SHA注释漂移，未修改OD/生成物。Python3仍为deps映射unknown，脚本rc0不表示它已映射核验。
5. 编译保留OpenSSL3弃用API及UTF16转换相关warning，没有把warning写成零。此子任务不修改security实现；功能/向量由对应owner和review接受。
6. 没有运行arm64测试二进制、部署、远端连接或真实硬件；cross结果仅为编译/静态ELF核对。板上运行与后续M2业务接线待后续里程碑。

## 文件与清理

[owned-files.json](证据/ARCHIVE-INDEX.md#entry-3e890927bd0425d8cd99) 是本子任务8个可写代码/脚本文件清单；[最终hash](证据/ARCHIVE-INDEX.md#entry-4e708188ae78e654b4b1)、[差异](证据/ARCHIVE-INDEX.md#entry-64fc6934b70aec65bb93) 可复核。证据写于本目录与本报告，不回退他人修改。未commit/push，harness未遍历/读取/写入。没有持续测试进程；独占/tmp构建目录保留供独立验收和后续M2复用，未清理他人文件。

路由：requested laborer/gpt-6.1-sol/medium/fork none；运行resolved metadata和实际input token用量不可得，记unknown；复用时packet估计是估算，未当作实测。

## 逐条命令与原始证据

[command-ledger.json](证据/ARCHIVE-INDEX.md#entry-9e13aa226065c325bbd4) 保存实际argv/cwd/起始时间/耗时/returncode；同名.log是完整合并stdout/stderr。下表中的多行Python命令将换行显示为文字\n，精确原文以JSON参数为准。每次命令独立取subprocess.returncode，没有pipeline假rc0。

| 标签 | 命令 | rc | 原始输出 |
| --- | --- | --- | --- |
| install-deps-syntax | `bash -n tools/install-deps.sh` | 0 | [install-deps-syntax.log](证据/ARCHIVE-INDEX.md#entry-370a51a53d7e54e06479) |
| arm64-check | `bash tools/install-deps.sh --check-arm64` | 1 | [arm64-check.log](证据/ARCHIVE-INDEX.md#entry-19dd678a4a871e4675e1) |
| dependency-check | `bash tools/check-deps.sh` | 0 | [dependency-check.log](证据/ARCHIVE-INDEX.md#entry-1d894c522cc1ed57501d) |
| native-dependency-probe-config | `cmake -S /tmp/km3-mainframework-m1-dependency-probe -B /tmp/km3-mainframework-m1-dependency-probe/host` | 0 | [native-dependency-probe-config.log](证据/ARCHIVE-INDEX.md#entry-c3281ff0648bb39a64f0) |
| cross-dependency-probe-missing | `cmake -S /tmp/km3-mainframework-m1-dependency-probe -B /tmp/km3-mainframework-m1-dependency-probe/arm64 -DCMAKE_TOOLCHAIN_FILE=/home/zakiu/km3/device/cmake/aarch64-linux-gnu.cmake` | 0 | [cross-dependency-probe-missing.log](证据/ARCHIVE-INDEX.md#entry-1a280d3c3602c4e1c101) |
| arm64-check-after-install | `bash tools/install-deps.sh --check-arm64` | 0 | [arm64-check-after-install.log](证据/ARCHIVE-INDEX.md#entry-8b322c47fdb271887dc3) |
| native-dependency-probe-build | `cmake --build /tmp/km3-mainframework-m1-dependency-probe/host -j2` | 0 | [native-dependency-probe-build.log](证据/ARCHIVE-INDEX.md#entry-55c2ea601e4d46b5f359) |
| cross-dependency-probe-build | `cmake --build /tmp/km3-mainframework-m1-dependency-probe/arm64 -j2` | 0 | [cross-dependency-probe-build.log](证据/ARCHIVE-INDEX.md#entry-707265f047d942be22b7) |
| dependency-elf | `file /tmp/km3-mainframework-m1-dependency-probe/host/probe /tmp/km3-mainframework-m1-dependency-probe/arm64/probe` | 0 | [dependency-elf.log](证据/ARCHIVE-INDEX.md#entry-e4d09c458a9691f4e443) |
| device-contract-config | `cmake -S device -B /tmp/km3-mainframework-m1-device-contract -DCMAKE_BUILD_TYPE=Debug -DKM3_SANITIZER=none -DKM3_BUILD_TESTS=OFF --graphviz=/tmp/km3-mainframework-m1-device-contract/targets.dot` | 0 | [device-contract-config.log](证据/ARCHIVE-INDEX.md#entry-aab2f174865b76771cb4) |
| install-deps-final-syntax | `bash -n tools/install-deps.sh` | 0 | [install-deps-final-syntax.log](证据/ARCHIVE-INDEX.md#entry-73b3b5267204f59edb2e) |
| device-none-config | `cmake -S device -B /tmp/km3-mainframework-m1-device-none -DCMAKE_BUILD_TYPE=Debug -DKM3_SANITIZER=none -DCMAKE_EXPORT_COMPILE_COMMANDS=ON --graphviz=/tmp/km3-mainframework-m1-device-none/targets.dot` | 0 | [device-none-config.log](证据/ARCHIVE-INDEX.md#entry-d9f89bf7e3153228cfba) |
| server-none-config | `cmake -S server -B /tmp/km3-mainframework-m1-server-none -DCMAKE_BUILD_TYPE=Debug -DKM3_SANITIZER=none` | 0 | [server-none-config.log](证据/ARCHIVE-INDEX.md#entry-a1e3f0ed52407bc4d655) |
| device-arm64-config | `cmake -S device -B /tmp/km3-mainframework-m1-device-arm64 -DCMAKE_TOOLCHAIN_FILE=/home/zakiu/km3/device/cmake/aarch64-linux-gnu.cmake -DCMAKE_BUILD_TYPE=Release -DKM3_SANITIZER=none -DCMAKE_EXPORT_COMPILE_COMMANDS=ON --graphviz=/tmp/km3-mainframework-m1-device-arm64/targets.dot` | 0 | [device-arm64-config.log](证据/ARCHIVE-INDEX.md#entry-cb6225f4f62a8aa1a004) |
| device-none-build | `cmake --build /tmp/km3-mainframework-m1-device-none -j2` | 0 | [device-none-build.log](证据/ARCHIVE-INDEX.md#entry-6f769c4e730de81b0d8d) |
| dependency-check-expanded | `bash tools/check-deps.sh` | 0 | [dependency-check-expanded.log](证据/ARCHIVE-INDEX.md#entry-8fe62b133bb931358af5) |
| dependency-check-fixtures | `python3 -I -m unittest discover -s tools/tests -p test_check_deps.py -v` | 0 | [dependency-check-fixtures.log](证据/ARCHIVE-INDEX.md#entry-f81f14d84a094b1442b0) |
| device-none-ctest-list | `ctest --test-dir /tmp/km3-mainframework-m1-device-none -N` | 0 | [device-none-ctest-list.log](证据/ARCHIVE-INDEX.md#entry-456f9f867f01e3b5f045) |
| device-none-ctest | `ctest --test-dir /tmp/km3-mainframework-m1-device-none --output-on-failure -j1` | 0 | [device-none-ctest.log](证据/ARCHIVE-INDEX.md#entry-dae3211d1540eea010b1) |
| server-none-build | `cmake --build /tmp/km3-mainframework-m1-server-none -j2` | 0 | [server-none-build.log](证据/ARCHIVE-INDEX.md#entry-97bdaa5034ddcb6273c3) |
| device-asan-config | `cmake -S device -B /tmp/km3-mainframework-m1-device-asan -DCMAKE_BUILD_TYPE=Debug -DKM3_SANITIZER=address` | 0 | [device-asan-config.log](证据/ARCHIVE-INDEX.md#entry-d76f78bf1f7c1cea5fff) |
| production-explicit-guard | `cmake --build /tmp/km3-mainframework-m1-device-none --target km3_drv_pmp4010 -j2` | 2 | [production-explicit-guard.log](证据/ARCHIVE-INDEX.md#entry-0e6ba48d6545c9679c52) |
| device-tsan-config | `cmake -S device -B /tmp/km3-mainframework-m1-device-tsan -DCMAKE_BUILD_TYPE=Debug -DKM3_SANITIZER=thread` | 0 | [device-tsan-config.log](证据/ARCHIVE-INDEX.md#entry-ff423d43806a4105b84a) |
| device-asan-build | `cmake --build /tmp/km3-mainframework-m1-device-asan -j2` | 0 | [device-asan-build.log](证据/ARCHIVE-INDEX.md#entry-1612778f2e61b1dfe91e) |
| server-none-ctest | `ctest --test-dir /tmp/km3-mainframework-m1-server-none --output-on-failure -j1` | 0 | [server-none-ctest.log](证据/ARCHIVE-INDEX.md#entry-547f8280b683d7ffdd69) |
| gate-docs | `bash tools/check-docs.sh` | 0 | [gate-docs.log](证据/ARCHIVE-INDEX.md#entry-5448c261f2a4af8b64af) |
| gate-drivers | `bash tools/check-drivers.sh` | 1 | [gate-drivers.log](证据/ARCHIVE-INDEX.md#entry-49332092d41c4b51ac62) |
| gate-manual-citations | `bash tools/check-manual-citations.sh` | 0 | [gate-manual-citations.log](证据/ARCHIVE-INDEX.md#entry-f9cae74d47b62887d551) |
| gate-drivers-retry | `bash tools/check-drivers.sh` | 0 | [gate-drivers-retry.log](证据/ARCHIVE-INDEX.md#entry-b817bcf8a491687f8000) |
| device-asan-build-after-exclude-target | `cmake --build /tmp/km3-mainframework-m1-device-asan -j2` | 0 | [device-asan-build-after-exclude-target.log](证据/ARCHIVE-INDEX.md#entry-927e8756afa90a7aeaa0) |
| device-asan-ctest | `ctest --test-dir /tmp/km3-mainframework-m1-device-asan --output-on-failure -j1` | 0 | [device-asan-ctest.log](证据/ARCHIVE-INDEX.md#entry-9c5b529010025c3aed7b) |
| device-tsan-build | `cmake --build /tmp/km3-mainframework-m1-device-tsan -j2` | 2 | [device-tsan-build.log](证据/ARCHIVE-INDEX.md#entry-376fe78cae9ef0dcb8bd) |
| generator-od | `python3 -I tools/hwdriver/gen-od.py --model pmp4010 --check` | 1 | [generator-od.log](证据/ARCHIVE-INDEX.md#entry-67e5d262a3e240c0eaa8) |
| generator-canopen | `python3 -I tools/hwdriver/gen-canopen.py --check` | 0 | [generator-canopen.log](证据/ARCHIVE-INDEX.md#entry-8c81a8feba74ebdc869b) |
| generator-access | `python3 -I tools/hwdriver/gen-pmp4010-access.py --check` | 0 | [generator-access.log](证据/ARCHIVE-INDEX.md#entry-ebf72f1743996a41ddae) |
| production-bypass-on-config-rejected | `cmake -S device -B /tmp/km3-mainframework-m1-production-bypass-on -DKM3_SANITIZER=none -DKM3_ALLOW_UNVERIFIED_OD=ON` | 1 | [production-bypass-on-config-rejected.log](证据/ARCHIVE-INDEX.md#entry-fc8a89a4eb990584fe8e) |
| dependency-check-fixtures-final | `python3 -I -m unittest discover -s tools/tests -p test_check_deps.py -v` | 0 | [dependency-check-fixtures-final.log](证据/ARCHIVE-INDEX.md#entry-74d18ce307805a95068c) |
| device-tsan-build-retry | `cmake --build /tmp/km3-mainframework-m1-device-tsan -j2` | 0 | [device-tsan-build-retry.log](证据/ARCHIVE-INDEX.md#entry-2e04cd6cfa15a665cfa7) |
| server-asan-config | `cmake -S server -B /tmp/km3-mainframework-m1-server-asan -DCMAKE_BUILD_TYPE=Debug -DKM3_SANITIZER=address` | 0 | [server-asan-config.log](证据/ARCHIVE-INDEX.md#entry-641ed26d0797be53c3b9) |
| server-tsan-config | `cmake -S server -B /tmp/km3-mainframework-m1-server-tsan -DCMAKE_BUILD_TYPE=Debug -DKM3_SANITIZER=thread` | 0 | [server-tsan-config.log](证据/ARCHIVE-INDEX.md#entry-a6f07068f43d4adbb3f1) |
| cross-host-pkgconfig-rejected | `cmake -S /tmp/km3-mainframework-m1-dependency-probe -B /tmp/km3-mainframework-m1-dependency-probe/reject-host -DCMAKE_TOOLCHAIN_FILE=/home/zakiu/km3/device/cmake/aarch64-linux-gnu.cmake -DKM3_TARGET_PKGCONFIG_DIRS=/usr/lib/x86_64-linux-gnu/pkgconfig` | 1 | [cross-host-pkgconfig-rejected.log](证据/ARCHIVE-INDEX.md#entry-a59b3f56b14954df7586) |
| final-owned-diff-check | `git diff --check -- device/CMakeLists.txt server/CMakeLists.txt common/CMakeLists.txt tools/install-deps.sh tools/check-deps.sh device/drivers/pmp4010/CMakeLists.txt` | 0 | [final-owned-diff-check.log](证据/ARCHIVE-INDEX.md#entry-06a39827c2d9f1cbc17c) |
| final-device-none-build | `cmake --build /tmp/km3-mainframework-m1-device-none -j2` | 0 | [final-device-none-build.log](证据/ARCHIVE-INDEX.md#entry-467aca2f3faf776be635) |
| final-device-none-ctest | `ctest --test-dir /tmp/km3-mainframework-m1-device-none --output-on-failure -j1` | 0 | [final-device-none-ctest.log](证据/ARCHIVE-INDEX.md#entry-c74dd5704b57c800ddb6) |
| final-source-check | `python3 -c 'import json,hashlib,os;from pathlib import Path;b=Path("docs/协作开发/主框架/证据/M1/build");r=json.loads((b/"source-freeze.json").read_text());bad=[]\nfor f in r["files"]:\n p=Path(f["path"]);data=os.fsencode(os.readlink(p)) if f["kind"]=="symlink-target" else p.read_bytes()\n if hashlib.sha256(data).hexdigest()!=f["sha256"]:bad.append(str(p))\nprint("frozen_files",len(r["files"]),"changed",bad);raise SystemExit(bool(bad))'` | 0 | [final-source-check.log](证据/ARCHIVE-INDEX.md#entry-8bfd573714d4b36aeec6) |
| final-device-asan-build | `cmake --build /tmp/km3-mainframework-m1-device-asan -j2` | 0 | [final-device-asan-build.log](证据/ARCHIVE-INDEX.md#entry-c901e279a770f1a15af1) |
| final-device-asan-ctest | `ctest --test-dir /tmp/km3-mainframework-m1-device-asan --output-on-failure -j1` | 0 | [final-device-asan-ctest.log](证据/ARCHIVE-INDEX.md#entry-2445a8c98eec92c28eb3) |
| final-device-tsan-build | `cmake --build /tmp/km3-mainframework-m1-device-tsan -j2` | 0 | [final-device-tsan-build.log](证据/ARCHIVE-INDEX.md#entry-1860ade92128c6193871) |
| final-device-tsan-ctest | `setarch x86_64 -R ctest --test-dir /tmp/km3-mainframework-m1-device-tsan --output-on-failure -j1` | 0 | [final-device-tsan-ctest.log](证据/ARCHIVE-INDEX.md#entry-952a71b37b284fbfd7de) |
| final-server-none-build | `cmake --build /tmp/km3-mainframework-m1-server-none -j2` | 0 | [final-server-none-build.log](证据/ARCHIVE-INDEX.md#entry-ca982b7cc128cc24a02c) |
| final-server-none-ctest | `ctest --test-dir /tmp/km3-mainframework-m1-server-none --output-on-failure -j1` | 0 | [final-server-none-ctest.log](证据/ARCHIVE-INDEX.md#entry-126ec31d9195bd3c9279) |
| final-server-asan-build | `cmake --build /tmp/km3-mainframework-m1-server-asan -j2` | 0 | [final-server-asan-build.log](证据/ARCHIVE-INDEX.md#entry-f7a6dcc478b73902ccee) |
| final-server-asan-ctest | `ctest --test-dir /tmp/km3-mainframework-m1-server-asan --output-on-failure -j1` | 0 | [final-server-asan-ctest.log](证据/ARCHIVE-INDEX.md#entry-d8fcafebdbbb67fd879f) |
| final-server-tsan-build | `cmake --build /tmp/km3-mainframework-m1-server-tsan -j2` | 0 | [final-server-tsan-build.log](证据/ARCHIVE-INDEX.md#entry-1d8d58cc865a664ed7d1) |
| final-server-tsan-ctest | `setarch x86_64 -R ctest --test-dir /tmp/km3-mainframework-m1-server-tsan --output-on-failure -j1` | 0 | [final-server-tsan-ctest.log](证据/ARCHIVE-INDEX.md#entry-1472ee9e849be12eaba7) |
| final-device-arm64-build | `cmake --build /tmp/km3-mainframework-m1-device-arm64 -j2` | 0 | [final-device-arm64-build.log](证据/ARCHIVE-INDEX.md#entry-771c29a152f2d0c10b36) |
| final-gate-docs | `bash tools/check-docs.sh` | 0 | [final-gate-docs.log](证据/ARCHIVE-INDEX.md#entry-17fe81ad79a5520269c5) |
| final-gate-deps | `bash tools/check-deps.sh` | 0 | [final-gate-deps.log](证据/ARCHIVE-INDEX.md#entry-42bccc9414bd19f89b3e) |
| final-gate-drivers | `bash tools/check-drivers.sh` | 0 | [final-gate-drivers.log](证据/ARCHIVE-INDEX.md#entry-f13b62d381169ee00349) |
| final-gate-manual-citations | `bash tools/check-manual-citations.sh` | 0 | [final-gate-manual-citations.log](证据/ARCHIVE-INDEX.md#entry-96e158ea28c0fb0e8e52) |
| final-arm64-elf | `file /tmp/km3-mainframework-m1-device-arm64/km3-core /tmp/km3-mainframework-m1-device-arm64/km3-rt-controller /tmp/km3-mainframework-m1-device-arm64/km3-video /tmp/km3-mainframework-m1-device-arm64/common/test_security /tmp/km3-mainframework-m1-device-arm64/test_proto_contract` | 0 | [final-arm64-elf.log](证据/ARCHIVE-INDEX.md#entry-509aeaed5ebe3b5c03eb) |
| final-arm64-security-needed | `aarch64-linux-gnu-readelf -d /tmp/km3-mainframework-m1-device-arm64/common/test_security` | 0 | [final-arm64-security-needed.log](证据/ARCHIVE-INDEX.md#entry-b7c292efc10449249535) |
| final-arm64-rt-needed | `aarch64-linux-gnu-readelf -d /tmp/km3-mainframework-m1-device-arm64/km3-rt-controller` | 0 | [final-arm64-rt-needed.log](证据/ARCHIVE-INDEX.md#entry-0ce4ea3bb1c016d5c448) |
| final-generator-od | `python3 -I tools/hwdriver/gen-od.py --model pmp4010 --check` | 1 | [final-generator-od.log](证据/ARCHIVE-INDEX.md#entry-5328afa254668161d756) |
| final-generator-canopen | `python3 -I tools/hwdriver/gen-canopen.py --check` | 0 | [final-generator-canopen.log](证据/ARCHIVE-INDEX.md#entry-8504adc1bc188e873e3c) |
| final-generator-access | `python3 -I tools/hwdriver/gen-pmp4010-access.py --check` | 0 | [final-generator-access.log](证据/ARCHIVE-INDEX.md#entry-cd70b0131944c2828bc1) |
| final-source-recheck | `python3 -c 'import json,hashlib,os;from pathlib import Path;b=Path("docs/协作开发/主框架/证据/M1/build");r=json.loads((b/"source-freeze.json").read_text());bad=[]\nfor f in r["files"]:\n p=Path(f["path"]);data=os.fsencode(os.readlink(p)) if f["kind"]=="symlink-target" else p.read_bytes()\n if hashlib.sha256(data).hexdigest()!=f["sha256"]:bad.append(str(p))\nprint("frozen_files",len(r["files"]),"changed",bad);raise SystemExit(bool(bad))'` | 0 | [final-source-recheck.log](证据/ARCHIVE-INDEX.md#entry-64ba4fec0be12e3a0fb7) |
| final-production-explicit-guard | `cmake --build /tmp/km3-mainframework-m1-device-none --target km3_drv_pmp4010 -j2` | 2 | [final-production-explicit-guard.log](证据/ARCHIVE-INDEX.md#entry-0b0d8a572c6295937f0d) |
