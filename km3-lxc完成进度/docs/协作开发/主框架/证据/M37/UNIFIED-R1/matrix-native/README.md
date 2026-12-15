# UNIFIED-R1 native matrix acceptance

Final source: `ee6120c2bbd7b7249660cd035a3bedd996bb1acf`.

The build started from `d26845a2c57860e6e225a2fd65858d32c92b6dbd` plus the frozen working-tree C++/CMake changes. Configure did not run at the later frozen commit. All 429 recorded input file hashes match its Git blob bytes and remain unchanged after all builds. Aggregate SHA256: `18975ba54873c91b33bda2ea95a5d22e51b8fac4923014e3b4c1b35751ac2b39`. See [inputs-before.json](inputs-before.json), [inputs-after.json](inputs-after.json), and [frozen-source-match.json](frozen-source-match.json).

| Gate | Result | rc | Skipped | CTest real time |
| --- | --- | --- | --- | --- |
| [Full host Debug none](03-host-ctest.stdout) | 104/104 passed | 0 | 0 | 207.82s |
| [Fresh standalone lift_bench](06-standalone-ctest.stdout) | 9/9 passed | 0 | 0 | 48.38s |
| [First full TSan](10-tsan-ctest.stdout) | 102/104 passed | 8 | 0 | 303.70s |
| [Same-binary isolated retry](10d-tsan-isolated-repro.stdout) | 2/2 passed | 0 | 0 | 16.38s |
| [Final full quiet TSan](10f-tsan-full-quiet.stdout) | 104/104 passed | 0 | 0 | 302.49s |

Full ARM Release configure and `cmake --build build-arm64 -j8` returned 0. Build ran 2026-11-18 02:40:07–03:13:09 UTC. ARM tests were compiled; ARM executables were not run on hardware. Compiler warnings remain in the raw stderr logs.

The first full TSan run failed `lift_p3g_estop_after_admit` and `lift_runtime`. The same binaries passed both isolated tests, then all 104 tests in the final quiet full run. No source, assertion, deadline, or optimizer changes were made between these runs. The root cause remains **unconfirmed**. Original failure logs, E02 payloads/timestamps, source comparison, and measured quiet-start/end process/load/binary snapshots are retained. See [tsan-first-failure-triage.md](tsan-first-failure-triage.md), [first-tsan-E02-files.json](first-tsan-E02-files.json), and [summary.json](summary.json).

TSan configure preserves the existing instrumented ZMQ prefix and GCC12 libtsan linker/RPATH workaround. All audited project TSan delivery ELFs depend on `libtsan.so.2`. Build/configure/test commands, UTC timestamps, environment overrides, raw stdout, raw stderr, and exit codes are recorded in each numbered command JSON and its sibling logs.

## ARM artifact handoff

Use [arm-build-receipt.json](arm-build-receipt.json) for the bound artifact paths, SHA256 values, exact SONAME/unversioned symlink names, external dependencies, and exact CMake cache hash. The original [PENDING proposal](arm-build-receipt-proposed.json) is retained. All four project delivery ELFs are AArch64:

| Relative to build-arm64 | SHA256 |
| --- | --- |
| `tools/lift_bench/libkm3_lift_bench.so.2.0.0` | `f7788ca2c35226490cb40c9f448f4612ffdcfa23ac5d965ac6c1ba78e13b91ba` |
| `tools/lift_bench/libkm3_ts5009_bench.so.1.0.0` | `a61a9fc82faf091ae5837fee52ec5c95bfca554c8d2dc605b2197bdbf40bb3f9` |
| `tools/lift_bench/km3-lift-can-helper` | `b809a620c93362b8ee5732fe611bc58162f498df088ce7a86389880042d79b62` |
| `libpmp4010_velocity.so.1.0.0` | `59ab5e0554b12cc21d47ea8b8113387bd4c02c0766ada28def0051986b726404` |

The AB DSO was built with `KM3_WITH_LYS_SDK=1` and depends on `liblyscan.so`, `libusb-1.0.so.0`, and `libpmp4010_velocity.so.1`; the helper depends on `libkm3_lift_bench.so.2`. The TS DSO has exactly the 11 expected `km3_ts5009_bench_*` C exports and has no SDK/libusb dependency. `readelf` headers, dynamic dependencies/RPATH/SONAME, dynamic symbols, and defined exports for every delivery ELF are retained under `host-elf/`, `standalone-elf/`, `tsan-elf/`, and `arm-elf/` with corresponding inventories.

Audited vendor libusb: `/tmp/km3-lift-debug-deploy-20261116/vendor/libusb-1.0.so.0`, SHA256 `392266971a4bc816ca3f7fe0b0b763306aefb242f14244b83aa8fe6b568ee57c`. SDK SHA256 `ac9128608479af6a50fa26c85a1f7e8cec79e8e88a53cc8318a070e06bceb071`. The ARM cache explicitly selects this deployed vendor libusb, preserving the SDK runtime dependency. [17-external-inputs-final.stdout](17-external-inputs-final.stdout) contains final external ELF/hash checks.

Current AB and TS DSOs are adjacent under `tools/lift_bench/`. Older TS artifacts in reused build trees were left untouched and listed in `summary.json`. Root will stage only the four receipted real ELF files, required symlinks, and exact cache, retaining the original build provenance; this worker did not package or deploy.

## Exact primary commands

[02-host-build](02-host-build.json), rc=0:

```sh
cmake --build build-host -j8
```

[03-host-ctest](03-host-ctest.json), rc=0:

```sh
ctest --test-dir build-host --output-on-failure
```

[05-standalone-build](05-standalone-build.json), rc=0:

```sh
cmake --build build-lift-bench-unified -j8
```

[06-standalone-ctest](06-standalone-ctest.json), rc=0:

```sh
ctest --test-dir build-lift-bench-unified --output-on-failure
```

[09-tsan-build](09-tsan-build.json), rc=0:

```sh
cmake --build build-tsan -j8
```

[10-tsan-ctest](10-tsan-ctest.json), rc=8:

```sh
setarch x86_64 -R ctest --test-dir build-tsan --output-on-failure
```

[10d-tsan-isolated-repro](10d-tsan-isolated-repro.json), rc=0:

```sh
/usr/bin/time -v setarch x86_64 -R ctest --test-dir build-tsan -R '^(lift_p3g_estop_after_admit|lift_runtime)$' --output-on-failure -V
```

[10f-tsan-full-quiet](10f-tsan-full-quiet.json), rc=0:

```sh
/usr/bin/time -v setarch x86_64 -R ctest --test-dir build-tsan --output-on-failure
```

[13-arm-build](13-arm-build.json), rc=0:

```sh
cmake --build build-arm64 -j8
```

All commands ran in `/home/zakiu/km3-worktrees/ts5009-lift`. Only this worker held C++ build ownership during this matrix; builds ran sequentially with at most `-j8`. No production source changes, hardware operations, commits, or deployment were performed for this matrix task. Requested route and unknown actual runtime metadata remain in [route.json](route.json).

Native matrix work is complete. Exclusive build ownership is released to Root after this receipt; no additional builds or writes are planned by this worker.

[01-host-config](01-host-config.json), rc=0:

```sh
cmake -S device -B build-host -DCMAKE_BUILD_TYPE=Debug -DKM3_SANITIZER=none -DKM3_BUILD_TESTS=ON -DKM3_BENCH_SANITIZER=none
```

[04-standalone-config](04-standalone-config.json), rc=0:

```sh
cmake -S device/tools/lift_bench -B build-lift-bench-unified -DCMAKE_BUILD_TYPE=Debug -DKM3_BENCH_SANITIZER=none -DKM3_SANITIZER=none -DKM3_BUILD_TESTS=ON
```

[08-tsan-config](08-tsan-config.json), rc=0:

```sh
env PKG_CONFIG_PATH=/home/zakiu/km3-worktrees/ts5009-lift/build-tsan/m37-deps/zmq-prefix/lib/pkgconfig cmake -S device -B build-tsan -U '*ZMQ*' -U '*ZeroMQ*' -U '*zmq*' -DCMAKE_BUILD_TYPE=Debug -DKM3_SANITIZER=thread -DKM3_BUILD_TESTS=ON -DKM3_BENCH_SANITIZER=none -DCMAKE_EXE_LINKER_FLAGS=-L/usr/lib/gcc/x86_64-linux-gnu/12 -DCMAKE_SHARED_LINKER_FLAGS=-L/usr/lib/gcc/x86_64-linux-gnu/12 -DCMAKE_MODULE_LINKER_FLAGS=-L/usr/lib/gcc/x86_64-linux-gnu/12 -DCMAKE_BUILD_RPATH=/home/zakiu/km3-worktrees/ts5009-lift/build-tsan/m37-deps/zmq-prefix/lib
```

[12-arm-config](12-arm-config.json), rc=0:

```sh
cmake -S device -B build-arm64 -DCMAKE_TOOLCHAIN_FILE=/home/zakiu/km3-worktrees/ts5009-lift/device/cmake/aarch64-linux-gnu.cmake -DCMAKE_BUILD_TYPE=Release -DKM3_SANITIZER=none -DKM3_BUILD_TESTS=ON -DKM3_BENCH_SANITIZER=none -DKM3_LYS_SYSTEM_LIBUSB=/tmp/km3-lift-debug-deploy-20261116/vendor/libusb-1.0.so.0
```
