# core/security/video handoff

Current authoritative source freeze: `source-freeze-v2.sha256.json` (18 files), manifest SHA256
`4efc128d4a4552ec916a71d58e342d8f3ee06c2c7f95dce9c53dc79ce0a12d9f`.
Original v1 manifest remains `source-freeze.sha256.json`, SHA256
`f31406945e771cc788f016ec10d702a6b68b69e0cbd2461c800cd49c9c9a0c5c`.
After v1, cross-owner reading found boundary confirmed RESULT uses error_code=EOK while core only
accepted empty success error. Root authorized exactly command_processor.cpp and its security test:
success now accepts empty OR existing EOK, and a new real-RT EOK fixture verifies confirmation.
Native exact v2 is134 checks/0 failures, rc0 (`eok-interoperability-native-*`). ASan/TSan for the last
v2 hash remain the fresh integration owner's job; prior132 ASan is not claimed as134 final coverage.

## Ownership and build wiring

- command library: `src/core/security_state.cpp`, `command_processor.cpp`, `protocol_adapter.cpp`;
  public headers in `include/km3/core/`; links km3_security/km3_proto/config/link.
- safety receipts: `src/core/safety_journal.cpp`; separate km3_safety_journal library links
  km3_security + internal km3_ipc_proto. Runtime links that library.
- runtime: `src/core/runtime.cpp`, links command/security, IPC, Boost headers, OpenSSL SSL/Crypto.
- video: `src/video/catalog.cpp`, header `include/km3/video/catalog.hpp`; metadata only.
- apps/core/main.cpp and apps/video/main.cpp support --config and strict runtime config.
- tests/test_core_security.cpp and test_core_safety_journal.cpp have independent main functions.
- test-only tests/core_fixture_main.cpp requires compile definition KM3_CORE_FIXTURE_TARGET=1,
  target name km3-core-fixture, only KM3_BUILD_TESTS, no install/package/deployment.
  It reads current-UID 0600 offline keys locally and injects TrustedKeys at construction into the
  identical runtime. Production RunCore always loads root-owned trust through safe parent paths.

No CMake/proto/driver/config changes were made by this worker. Fresh m2_integration owns those.

## Verified local evidence

- final-native and final-asan: 132 checks / 0 failures; UBSAN halt_on_error=1:print_stacktrace=1,
  ASAN detect_leaks=1, rc=0. This tests command processor, replay/persistence/Clock/adapter/catalog.
- safety-journal native/asan: 13 checks / 0 failures, rc=0, same sanitizer options.
  After that run an extra load-time boot-format guard was added. The unified owner must rerun the
  test against the final frozen source; do not claim that exact last hash already passed this suite.
- M1 empty-base64 UB fix: m1-empty-base64-fix-* logs, 153 checks / 0 failures under ASan+UBSan,
  rc=0 and no sanitizer diagnostic. Original M1 manifest remains untouched; authorized old/new
  common source/test hashes are in m1-authorized-ub-fix.sha256.json.
- runtime-final-compile: latest full runtime translation unit compiled with -Wall/-Wextra/
  -Wpedantic/-Wshadow/-Wconversion, rc=0. Full final linking is pending fresh CMake owner.
- source-diff-check rc=0.

Earlier failures remain: stale build-host protobuf generated header; test typo; 109-check ASan
run exited0 but printed a latent M1 null-output base64 UBSan diagnostic. That run is explicitly NOT
passed. Optional helper extraction failed a substring replacement without source write and was
retried with a direct guard; edit-retry-note.txt preserves that fact.

## IPC final consumption

External signed Message stays intact. Request carries deadline_mono_us projected from signed expiry
and capped at timeout_ms; never resets budget. Reliable Reply.state and PUB State use ConsumeState.
StopOutcome event seq is per boundary boot; ordered safety_events append+fsync to data-root receipt
file before core sends acknowledged_safety_boot_id/acknowledged_safety_event_seq on periodic reliable
query. Retired boot/reordered state must not replace source freshness. No unconditional ControlIntent
is sent by core: boundary arms only after actual accepted valid message (including queue admission).
Heartbeat cannot feed motion watchdog.

Latest root-authorized schema fields: Request acknowledged seq7/boot8; Reply state3;
State safety_events8/overflow9/control_overflow10/health_overflow11. Temporary generated headers
in /tmp/km3-m2-proto are test artifacts, not source or authoritative outputs.

## Required remaining acceptance

1. EOK gate resolved by root-approved freeze-v2; verify v2 hash and rerun complete matrix.
2. Build/test production core/video + test-only fixture + both tests in host/ASan/TSan, arm64 compile.
3. Independent fake G30/cloud must use fixture executable and preserve its name/hash/stdout evidence;
   official core must reject current-UID trust file. Production root:km3 0640 actual filesystem success
   is not tested by this unprivileged host; deterministic metadata policy and refusal tests exist.
4. Real-process A ACK/RESULT use original frameSeq (including42), only real HEARTBEAT refreshes30s.
5. RT explicit rejection => failed/unconfirmed target preserved; transport ambiguity => Unknown
   with original Timeout/Offline cause; result write failure never publishes Confirmed.
6. Capture actual A status/ACK/RESULT Message and C JSON fixtures for M3/M4, preserve snake_case,
   symbolic enum JSON, uint64 strings, valid_fields absence. fake client worker owns capture.
7. Exercise full safety-journal receipts/query ACK, backpressure, Unknown, watchdog stop outcomes,
   restart and shutdown failure reporting; no physical HAL/CAN/RS485 opens.
8. Full source hash recheck after acceptance. Never count a build skip/zero tests as passed.

## Limits and cleanup

Ledger preserves command IDs permanently; JSON full copy/atomic rewrite and 64MiB read/write budget
are framework/mock limits, not long-term high-rate acceptance. Capacity/IO failure keeps prior state
and rejects before new dispatch; result write failure leaves pending for Unknown recovery. No silent
ID eviction, no new SQLite dependency, no invented retention policy. Receipt log also caps64MiB.

No hardware/network outside localhost has been operated. No harness traversal/read/write,
commit/push, sudo or recursive delegation. Temporary owned test binaries/objects/proto sources remain
under /tmp/km3-m2-* pending final parent cleanup; the early /tmp/km3-m2-core and core-fixture snapshots
are STALE and must never be deployed or used for final acceptance. Retain source/evidence; parent may
remove these explicitly named owned artifacts once no fake-client preflight uses them.

Runtime input usage is unavailable (actual unknown). Conservative current estimate150-180K from
visible history plus prior packet, not measured. Stop extending this thread after precise handoff;
root/fresh integration owns full link/matrix and process acceptance.
