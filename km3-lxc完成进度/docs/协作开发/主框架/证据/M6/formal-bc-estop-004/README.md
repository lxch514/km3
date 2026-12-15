# Final public UI ESTOP 004 — local preparation, default CLOSED

This directory prepares a future **last control test**, after independent B4 acceptance, final command timeout restoration to 15000 ms, software mock ESTOP reset, exact Router patch integration and independently accepted upgrade005. Preparation does not authorize any device action. This delivery ran local synthetic tests only: no ADB, SSH, network, SQL, signing, install, restart, control action, actual gate, or actual issued/consumed marker.

Historical 003 is immutable. Its UUID `01a1bc35-8eaa-73ad-9f2f-b2b073cb174a` delivered software STOP with raw accepted device ACK, confirmed/feedback_reached/EOK RESULT and counter delta0/0/+2. Its public UI remained Unknown/unconfirmed, so it did not pass full UI acceptance. The independent historical receipt is referenced, not copied: `independent/formal-bc-estop-003/root-device-acceptance001.json`, SHA256 `930edeb953b4e73f72988a7ec2182fc9237cd2eb5397bad7a818b6a550634860`. Never resend that UUID. Physical A remains deferred.

## Local entry points

From `/home/zakiu/km3`:

```bash
python3 -B docs/协作开发/主框架/证据/M6/formal-bc-estop-004/runner.py
python3 -B -m unittest discover -s docs/协作开发/主框架/证据/M6/formal-bc-estop-004 -p 'test_*.py' -v
python3 -B docs/协作开发/主框架/证据/M6/formal-bc-estop-004/preflight_probe.py
```

The default runner checks the 78 fixed candidate inputs in their frozen eligible tree, immutable dependencies and independent source reviews. It does not claim that the working tree is upgraded. Future execution additionally checks all 77 regular candidate files plus the proto symlink against the working tree on every gate recheck. No old77 readiness function is called or bypassed. The old77 manifest is used only to require exactly one changed original file (Router) and one added test. No directory walk or harness is used.

Exact source lineage: eligible manifest raw SHA `270f4f8eedb33fe6f0867f356866fc9670cd4b9556b0820216fc1e97d4ab7320`, independently reviewed semantic inventory `be0f21e8b8ae56022cb2e1a040017fc40c9ae0f050c2a7baf48b9cee272b12c3`, root content review SHA `9329c7663579fb6e19db6a9652da202c7e6afbea81ee23ce70e345a96efa3452`, combined patch `2f189eb55325f3a230eb2801fa8f999f00c71d486936ebe651620479e520497b`. Fixed Router SHA is `3f9e03150cfb0805cba183f02bf6ebff41a35b0f45ef9f4ced9bcb4d34b497a3`; new test SHA is `9e558efa90a9f99ae0b45da4084a84450bd6edf4475ce3003ffab4e9bf31feed`. The semantic hash is the independent review's identifier; this runner verifies the exact raw reviewed manifest and every listed input rather than inventing another canonicalization.

## Future root proof contract

No future measured PID or installed path is supplied in this delivery. Root must independently inspect the actual upgrade/restoration/public evidence and issue its own public attestation **after** those operations. Copying test fixtures or treating these instructions as evidence is invalid. The attestation's raw SHA is pinned in a separately authorized fresh root gate. `provenance.upgraded_public` is the executable, strict schema validator; duplicate keys/nonfinite JSON are rejected. Every object below has exactly the stated keys.

The proof has schema `km3-root-postupgrade-public-estop004-v1` and these fields:

| Field | Required value |
| --- | --- |
| `accepted` | Boolean true, independent root acceptance |
| `measured_utc` | A timezone-qualified measurement timestamp, 0–360 s old throughout execution |
| `source78_semantic_sha256` | Exact semantic inventory above |
| `candidate_manifest_sha256` | Exact raw eligible manifest above |
| `fixed_patch_sha256` | Exact combined patch above |
| `app` | Actual measured public identity object below |
| `runtime` | Exact freshly measured runtime object below; equal to gate `runtime` |
| `prerequisites` | Exact prerequisite object below |
| `evidence_sha256` | Five exact public raw evidence references below |

`app` contains exactly:

- `pid`: measured positive integer after upgrade, different from old App PID22806; `uid`: integer10140.
- `installed`: exactly `com.km3.console` and `com.km3.console.test`, each an object with actual public `pm path` `path` and `sha256`. Paths must be distinct `/data/app/.../base.apk`. Main SHA must be `2d3560d2bf731a68e374672aa0eaa0199b8e1e76df823860aea0a461c5142bc0`; unchanged test SHA must be `844c38e047f468a8e84e0f7cd4ef91089e32283d7a98e9f962e563a13db252e4`. Future identity rechecks both exact paths and hashes.
- `policy`: exactly `{"path":"no_backup/signing-policy.json","stat":"10140:600:regular file","sha256":"3e4b699e50b4feb9bab72aebdc9119340d131d8756f2efa8dc222c8725af26a6"}`; only metadata/hash are read.
- `key_id`: `0221f9798d83445e8e26f71c112641d6fc1ff35f14c04872866eade5084a76e9`.
- `settings`: exactly `{"command_timeout_ms":15000,"direct_host":"","direct_port":"","self_verified":true}` from the final restored public UI.
- `session_status`: exactly `{"authenticated":true,"password_absent":true,"selected_device_id":"km3-test-17362708709642891524","path":"B","fresh_seconds_max":2,"source_known_status":true}` from actual post-upgrade public STATUS.

`runtime` contains exactly `os_boot_id`, `ipc_boot_id` (actual lowercase UUIDv4), and objects `core`, `rt`, `video`. Each process object contains exactly `pid`, `starttime_ticks`, `unit_start_monotonic` (positive integers), `nrestarts` (nonnegative integer), `exe_link` (actual `/opt/km3/...` public executable link), and `elf_sha256`. **Core/RT PID, proc start ticks and unit start must be freshly measured after B4/reset. No old core5803/RT8255 active pin is retained.** Board probes check every one of these fields before and after observation, and both windows must match the same OS boot and IPC epoch.

Fixed ELF SHA values are:

- core: `b0d446ba0be5564877ef1e3bffa1f712cdc0745b6b84ba452af733569120d3c5`.
- RT: `cd8d63581e65a4f5f2c30ea4e050b75d81b76ec3b86837387e95311d46edaf32`; exact link `/opt/km3/releases/rt-report-time-baseline-008-20261108/km3-rt-controller`.
- video: `b16c14d0f97c9c498ef3ee989a867137792c890bfeabdc5dfbb4f4a310a9833f`, fixed PID2221.

`prerequisites` is exactly `{"B4_independently_accepted":true,"final_timeout15000_restored":true,"mock_estop_reset_completed":true,"source78_integrated":true,"upgrade005_independently_accepted":true,"pending_commands":0,"last_control_test":true}`. Booleans cannot be integer substitutes.

`evidence_sha256` contains exactly `upgrade_receipt`, `B4_acceptance`, `final_settings_restore`, `runtime_restore`, `public_status`. Each is exactly `{"path": "ABSOLUTE_EXISTING_PUBLIC_JSON", "sha256": "ROOT_MEASURED_RAW_SHA256"}`. No symlink references. Root is responsible for deriving the attestation's measured fields from these independently reviewed actual receipts; the runner binds and rechecks their exact bytes, rather than interpreting a future unrelated receipt format or inventing measurement data.

## Future root gate and execution interface

A future gate must be a new regular JSON file inside this directory. No approved gate is generated here. Its exact keys are `schema`, `approved`, `source_sha256`, `inputs_sha256`, `not_before_utc`, `expires_utc`, `constraints`, `runtime_elf_sha256`, `runtime`, `postupgrade_proof`:

- schema `km3-estop004-root-gate-v1`; approved boolean true only after separate root authorization.
- `source_sha256`: exact result of `runner.check_inputs(plan)` for the final reviewed files; binds runner, owned provenance/probe/plan, historical dependencies and candidate/review/patch inputs. Root must review these final bytes.
- `inputs_sha256`: exactly one absolute existing public known_hosts path to its measured raw SHA; no hosts are copied. CLI `--known-hosts` must resolve to it.
- timezone-qualified `not_before_utc`/`expires_utc`, active duration strictly positive and at most360 s; every call rechecks expiry, hold and exact source/proof hashes while holding the existing shared phase lock.
- `constraints`: exactly the typed object in `plan.json`; `runtime_elf_sha256`: exact three ELF map in `plan.json`.
- `runtime`: exact dynamic object above; `postupgrade_proof`: absolute public JSON reference `{path,sha256}` to the independently accepted proof above.

Only after all prerequisites and separate root authorization, the future interface is:

```text
python3 -B .../formal-bc-estop-004/runner.py --execute \
  --gate ROOT_NEW_LOCAL_GATE_PATH --gate-sha256 ROOT_MEASURED_GATE_SHA \
  --known-hosts EXISTING_PUBLIC_KNOWN_HOSTS --attempt execute-once-004
```

This command has not been executed with an approved gate. Calling `--execute` without one exits1 before any subprocess, attempt directory, or marker. The default proof exits0 with `actual_calls:0` and `gate_issued:false`.

## Future flow, budgets and acceptance

A source-known public session page is observed before later identity reads. It must be STATUS or the already-visible exact wide Control layout. First identity binds six properties, shell UID2000, App UID10140, newly measured PID, exact installed pair and policy hash/stat, unlocked state, selected device and path B fresh0–2. STATUS is source-known and only one exact Control navigation is allowed; an already recognized Control page uses no navigation.

Before/after board observations use exactly two SSH invocations, each running the unchanged three-sample passive observer. Exactly two VPS invocations perform initial highwater/pending/freshness/mock selection and final correlation. The fixed board checks retain original config054/trustc04, exactly two software mocks, SYNCfalse, all four TX statistics zero on both CAN interfaces, global RAW/BCM socket counts zero, nonphysical FD symlink metadata, runtime ELF/start identity and NTP synchronization. Native VPS PID1274335, unit start18321172548686, restart0 and ELF9d55 remain fixed. Every VPS runtime/read-only SQL phase requires MemAvailable≥307200KiB; low memory fails before a new SQL subprocess. All raw argv/rc/timestamps, public selected results and counts are retained by a future attempt.

The pre-click source label, single enabled clickable ancestor with Button semantics and header containment select ESTOP. No hardcoded coordinate is an authorization. A durable `issued.json` is created O_EXCL+NOFOLLOW+fsync before one tap; experiment consumption is also exclusive. No retry or second attempt. At most100 ADB calls, one navigation, one ESTOP and one source history scroll. No other text/key/gesture/control/screenshot is permitted.

The tap plus history read share a monotonic20 s deadline, and subprocess timeouts shrink to the remaining budget. Only the measured right noninteractive ScrollView of the frozen wide ControlScreen may receive one inset upward gesture. It must have its own source title/body and exact App/nav/header relationship; after the gesture it must retain the same body rectangle and source command semantics. ACK/RESULT steps can be retained across snapshots only for the same UUID with immutable numbered step text. The original visible-UUID/resource-tag branch remains supported, but current source does not export test tags as resource IDs, so it is not relied on for a UUID above the fold. The separate strict overlapping-frame branch below can retain the previously observed UUID. Missing evidence stops; no invented visible UUID, last-result inference, second scroll or other input is used.

Passing requires a fresh UUIDv7 in the click window, actual retained UI **ACK · 已受理 before RESULT · 反馈达到（按上报来源）**, and exact `execution_state=confirmed · completion_basis=feedback_reached`. Unknown, rejected, insufficient basis, failed, write-only confirmation and changed/mixed cards fail. UI ACK origin is separately proven by the final read-only highwater SQL: exactly one new estop row, same UUID/key/device/priority/empty params, exactly one attempt with raw accepted device ACK, completed successful EOK feedback result, and no pending commands. Before-last/after-first driver submit/dispatch/stop deltas must equal0/0/+2, same IPC epoch and stable full runtime identity.

Password semantics in any package, unknown text, parse/foreground/source-page failure permanently close **all later ADB**, including identity and cleanup. Read-only board/VPS correlation may still record device effects; it cannot convert an unknown UI into a pass. On any outcome do not resend, clear ESTOP, reset RT or perform a later control test. Leave the final RT latch untouched. Physical frames remain0 and fiber A is deferred.

## Validation and lineage

`validation.json` records exact local commands, exit codes, full captured stdout/stderr and test totals. The inherited35 test names/assertions remain represented; the first reviewed candidate had58 total; the current refinement adds6 tests, making64 total. Two required schema/count adaptations are explicit in `lineage-review.json`: test30's old current+frozen76×2=152 assertion becomes77 candidate regular reads during local-only preparation (future execute requires154 across candidate+working tree), and test31 uses the new measured post-upgrade proof/runtime schema while preserving approval/expiry/source/hash/known-host negative assertions. Original 003 files are never edited; their raw hashes and per-test assertion correspondence are recorded. NTP's exact query/5 response cases now execute actual004+immutable003 statement AST; title/password tests are retained.

The initial expanded56-case run had two fixture defects (synthetic core PID collided with RT after mutation; fake transport lacked its empty XML response); both were corrected, then56/56 passed. The expanded58/58 passed before root review; that complete candidate and raw validation are preserved in `revision001-before-review`. The refined64/64 suite passed locally. No actual UI/device/hardware acceptance has occurred. Future root acceptance must review the final freeze, actual measured source78/upgrade/restoration evidence and strict schema compatibility; no gate/proof can be synthesized from this local validation.


## Root review refinement: UUID above the fold without resource IDs

`revision001-before-review/revision-manifest.json` pins the exact twelve previously delivered files, including the old source freeze and complete raw58-test validation. No original assertion was removed. `lineage-review.json` additionally compares every old58 test function's assertion AST against the current files.

The one authorized history swipe is armed only while the new UUID and exact device/path are actually observed in the source-known right Page. That frame must contain one visible command card with at least two distinct numbered steps. Its canonical source ancestry must select the **first/newest** card (source `records.asReversed()`); the path ignores only pure noninteractive subtrees containing exactly one of the two frozen Page headings. Its card starts below the body top and reaches the clipped body bottom, establishing the source card boundary before a needed scroll. Mixed visible cards or UUIDs prevent arming. A future attempt saves `history-scroll-plan.json` with only allowlisted public metadata, the measured body/card geometry, numbered anchors, source78/App PID binding, and exact one-swipe argv before performing the gesture.

After that single swipe, if no UUID or resource ID is available, continuation requires exactly the same source body rectangle, canonical card path/class and all outside-card hierarchy. Only the known headings may have disappeared. The same newest card must now be clipped at the body top, with unchanged horizontal bounds and a nonincreasing bottom. Every visible numbered step and result field must belong to that one card; any other old/new UUID or separate card is rejected.

At least **two distinct numbered steps** must overlap the prior source card. Each retains identical text, source step-container ancestry, horizontal span and height. Both must have moved upward by the same positive displacement (within2 px), no more than half the body height; missing, changed, duplicate, reversed or inconsistent anchors stop. A generic ACK by itself is insufficient. Frozen source uses a separate Column per step; flattened accessibility that cannot expose this ancestry also stops. The retained UUID is explicitly recorded as `identity_basis: retained_uuid_with_overlapping_source_card` and `visible_uuid_in_current_frame:false`, together with public matching anchor bounds and text. No raw XML or unknown text/hash is retained.

This branch does not relax final correlation: the root-gated App PID/source/session must remain unchanged, final exact identity must succeed, and SQL must prove exactly one new row for that same UUID with actual accepted device ACK, successful feedback RESULT and pending0. Any UI continuity failure latches all later ADB, including identity/cleanup. Existing ESTOP1/navigation1/history-swipe1/20s limits are unchanged.

The six added regressions cover no-resource-id UUID-above-fold success with two overlapping anchors, missing overlap/ACK-only rejection, mixed cards/other old or new UUIDs, changed step text/inconsistent motion, changed card/body ancestry, and zero later ADB after continuity failure. **Actual accessibility compatibility remains unmeasured.** If the real frame omits the required ancestry or two anchors, the tool stays stopped; this delivery is not root acceptance or authorization for a field run.
