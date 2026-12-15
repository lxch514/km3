# server-source-repro-001

The retained deployed ELF is **byte-for-byte reproducible** from the frozen source snapshot in this directory. Two separate clean local x86-64 Release builds each produced:

`9d55e3371078c8f4d8448423ea3101c4b8ed7ad037a50426c1b26595ec64fb5a`

Both `cmp` commands returned **0**. The three B4-server-rewrite-004 C++ inputs (`application.cpp`, `command_service.cpp`, `storage.cpp`) match that work package's source freeze. This establishes a reproducible content binding between these frozen inputs and the retained deployed-hash ELF. It does **not** manufacture or recover an original build-time C++ source attestation. The old deployment manifest contains ELF and SQL hashes only.

## Frozen pair and provenance

- `original-km3-server`, `rebuilt-km3-server`, `final-rebuilt-km3-server`: identical ELF bytes; original build artifact remains untouched.
- `source-snapshot.tar.gz`: 46 explicitly allowlisted project files, SHA256 `719b78f8e40cf4e54b06c00a0336969239513b126f58a768f0792c6fdce479c9`.
- `external-inputs-materialized.tar.gz`: all 2,176 recorded external file views, including actual headers, CMake detection inputs/templates, existing patched static pqxx, libraries and toolchain executables. Symlinks were dereferenced and every member was checked against the pre-build manifest. SHA256 `eaacb3a6d11ef3526bc8c4bb34c2cac8161edd7fedb63e83b14124471b20f21a`.
- `source-inputs-before.json`, `source-inputs-after.json`, `source-inputs-final.json`, `external-complete-before.json`, `external-complete-after.json`: exact per-file hashes, size and resolved source path. Current source, frozen source, external files and retained ELF stayed unchanged.
- `result.json`: final machine-readable conclusion. `SHA256SUMS` seals all evidence files except itself.
- `allowlist.json`, `new-dependency-audit.json`: bounded input derivation and initial audit. Initial reused-build metadata omitted 55 standard CMake compiler-detection inputs used by clean configuration. They were recorded before the second clean build; its final dependency audit had **zero** unrecorded external paths. Earlier exploratory archives and logs remain as evidence of that first pass.

The input list comes from the retained build's 15 compiler dependency files and CMake input list, plus explicit server/common header, existing unit-test, SQL and process-test-tool paths. No root directory copy or harness directory traversal was used. No `.proto` or generated protobuf file is compiled by these server targets; configuration verifies existing protoc/protobuf availability only.

## Commands and effective flags

The original commands are retained in M5-server/build-command-ledger.json and their old build metadata in `original-metadata/`. Original `compile_commands.json` was absent. Exact fresh commands, stdout/stderr and exit codes are in `command-ledger.json` and `final-command-ledger.json`.

The final clean build used this immutable snapshot, a new build directory and the existing read-only dependency prefix:

```sh
cmake -S /tmp/km3-server-source-repro-001-drgpf6n2/source/server -B /tmp/km3-server-source-repro-001-drgpf6n2/release-final -G 'Unix Makefiles' -DCMAKE_BUILD_TYPE=Release -DKM3_SANITIZER=none -DKM3_BUILD_TESTS=OFF -DKM3_PQXX_PREFIX=/tmp/km3-m3-pqxx-native/prefix -DCMAKE_EXPORT_COMPILE_COMMANDS=ON -DFETCHCONTENT_FULLY_DISCONNECTED=ON
cmake --build /tmp/km3-server-source-repro-001-drgpf6n2/release-final --parallel 2
cmp -- /tmp/km3-m5-server-release/km3-server /tmp/km3-server-source-repro-001-drgpf6n2/release-final/km3-server
```

All three returned **0**. Effective compile flags remain `-O3 -DNDEBUG -Wall -Wextra -Wpedantic -Wshadow -Wconversion -O2 -std=c++17`, using Ubuntu GCC 11.4.0, CMake 3.22.1, patched pqxx static archive SHA256 `f70224883cc8605e88a1a611ef67de68d69170168ceb99bfc6455ad764ca2f04`. Full definitions, includes, linker command and tool versions are retained. Exporting compile commands and the offline guard do not change compiler/linker flags. CMake reported the offline guard unused because this project has no FetchContent operation.

## Focused validation

A separate Release/none build configured existing tests ON. Build targets `test_command_service`, `test_application`, `test_storage`, `test_security` returned **0**. Then:

```sh
ctest --test-dir /tmp/km3-server-source-repro-001-drgpf6n2/tests --output-on-failure -R '^(command_service|application|storage|security)$'
```

returned **0**, with **4/4 tests passed**. Raw output is `focused-tests.stdout`. These tests check command/result parsing, signature fields, application failure behavior without a database, migration/partition/pool helpers and security vectors. They are local unit evidence, not PostgreSQL/remote/hardware acceptance.

## Scope, sealing and cleanup

Only this new evidence directory and `/tmp/km3-server-source-repro-001-drgpf6n2` were created. The latter is intentionally retained for independent inspection. The old build was never reconfigured, rebuilt or cleaned; existing dependency installation and production source files were never changed. No network, SSH, deployment, database writes, hardware actions, commit or push occurred. Runtime model, effort and actual input usage were not exposed and remain unknown; the supplied initial 14K context figure is an estimate.

Scripts `reproduce.py`, `finalize.py`, and `seal.py` are the one-shot recipes actually executed for this evidence directory; they are retained for review and should not be rerun over this sealed output. File permissions are made read-only and hashes provide content integrity; this is not a claim of filesystem-enforced immutability against the owner.
