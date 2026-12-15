# M2 fake clients run-001 checkpoint

First real unified-none mock process run finished. Do not count it as overall acceptance: rc=1, 18 passed / 8 failed / 3 pending / 83 assertions. Preserve `run-001/`, outer command/stdout/stderr, preflight and focused-triage JSON. No second process run was performed in this context.

## Proven first-run facts

- All five ready source hashes and four none binary hashes matched before launch; production binary hashes still match after run and focused triage. Exact four hashes: integration/none-binaries.json and run-001/artifacts.json.
- Test-only core identified `HOST MOCK TEST ONLY; injected offline TrustedKeys`. Actual TLS1.3 + hello/challenge/auth/auth_ok succeeded using fresh Ed25519 test identity. `cloud-events.json` contains the full auth exchange; startup scenario passed. This does not prove production root-owned trust-chain positive acceptance.
- Production core with same valid config rejected UID1001 temporary authorized_users + untrusted parent chain, rc2 and exact trust-path diagnostic. Security init rc0. Logs named production-self-owned-key-negative.*.
- A seq42 ACK then RESULT, uint64>2^53, initial admission negative cases, duplicate/replay, Unknown result, direct watchdog, invalid ESTOP zero Submit/Stop window, malformed frames, C local-authority and C tamper rejection passed.
- All runner child processes and heartbeat/cloud threads exited; temporary device/TLS private keys removed. Actual RT rc3 retained safety=3 is preserved (old cleanup stopped core too early). Owned listeners127.0.0.1:43393 and :53827 now return connect_errno111. This confirms no active owned listener, not a clean rc0 RT shutdown.
- Original trace assertion failed on metadata `newfstatat`, not an open. Focused offline reclassification of four syscall logs found physical open/AF_CAN count0 in each; metadata probe counts2/2/2/6. Do not rewrite original failed assertion. See run-001-focused-triage.json.

## Why it failed; focused script repairs now completed

1. Earlier unconfirmed mock stop latched global capabilities `available=false, reason=stop_unknown`; later C motion was correctly rejected ECOMMAND_REJECTED. No guard weakening needed. Main fixture now has all three confirmed mocks. Dedicated pending-full and Unknown fixtures restart rt/core only after all normal A/C cases. Final isolated Unknown command + signed ESTOP remain terminal.
2. Failed C scenario left `client=None`, causing downstream AttributeError cascades. A restoration now runs in finally.
3. Trace matcher now restricts physical path checks to open/openat/openat2 (plus any AF_CAN), allowing separate fstat metadata evidence.
4. Cleanup/restart now stops rt while core still lives to consume/ack shutdown safety journal. This improvement has not yet been re-exercised in a process run.

Changed only owned Python/docs/evidence. `py_compile` and 11 client tests rc0 after focused edits (full logs saved). Latest source snapshot: source-freeze-post-run001.json. No production source or binary was modified.

## Fresh runner exact command

```sh
python3 tools/testing/verify_device_framework.py \
  --core-fixture /tmp/km3-mainframework-m2-host/km3-core-fixture \
  --production-core /tmp/km3-mainframework-m2-host/km3-core \
  --rt /tmp/km3-mainframework-m2-host/km3-rt-controller \
  --video /tmp/km3-mainframework-m2-host/km3-video \
  --evidence /home/zakiu/km3/docs/协作开发/主框架/证据/M2/fake-clients/run-002
```

Use fresh evidence names for every attempt. Hash-check latest owned source snapshot and integration/none-binaries.json first. Source manifest216 items is integration/source-inputs.sha256.json, SHA25699670b4ac0ed90e30d37b22afcbca8a112f0684f8a9570c3c1373f3737a38e11. Do not read whole strace/frame logs into model context; extract scoped counters/tails with scripts.

## Three lower-level evidence mappings (not process passes)

- Unsynchronized motion Clock DI: device/tests/test_core_security.cpp TestAdmission(), clock.synced=false at line190. Suite executed in integration/final-none-ctest.log lines49-54: core_security134 checks0fail. Source216 hash anchors the case; suite does not print per-function names.
- Contradictory success/execution_state + late Unknown: same source TestPersistenceAndResults(), begins line236. Same core_security suite134checks0fail. Not App/UI evidence.
- normal64 queue full P1 bypass: integration/final-none-ctest.log line90 names `normal64_ring_really_full_still_performs_p1_before_rt_step`; rt_pipeline suite passed at line110. Distinct from script's configured max_pending1 process case. Integration owner states it asserts QueuedCommands()==64, RT not stepped, Submit/dispatch0 and stopcalls2, then64 old commands rejected.

Runner still labels these pending until fresh executor explicitly attaches this owner suite/source mapping as covered_by_unit. Do not claim they were externally injected process scenarios. Final-none CTest total27/27 is log lines566-568.

Latest actual last_token_usage.input_tokens remains unknown. Conservative current estimate near200K (not measured); this checkpoint intentionally stops before another full process run. Fresh task should use fork none and this concise packet.
