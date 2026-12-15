# C6 public UI 003 — local continuation preparation

Status: LOCAL ONLY; no new phase or device acceptance. No gate/phase directory is created by this preparer. Actual execution requires a newly reviewed exact runner/plan hash, root gate and exclusive ADB window. This packet never changes RT/config/App, starts a server, reads credentials, sends a C6/control command or contacts a board/server/network directly. Screenshots default false. No old record is rewritten or promoted.

The prior UI002 phase1 succeeded (receipt `d8b40bcfbc44f29afd57e979bb43413e684674767e1bd1175e5cd4b8d60d0f78`). UI002 phase2 STOPPED at `STATUS_VALIDITY_CLOCK` (receipt `c8f1479a8f4026316270a4790cae75dd4a5cd1bfd5636540e759b79427c9f428`) before opening C6. Those bytes remain immutable. The source-only diagnosis is that strict parsing was also used during partial status scroll viewports: a boot/sequence row can be visible while its separate clock row is clipped. The failed raw frame was memory-only, so clipping of that actual frame is an inference, not an observed invalid status diagnosis.

`source_sample` is byte-identical to UI002. Formal samples still require same-frame boot/sequence and `VALIDITY_VALID / device_monotonic`, plus the unchanged exact fresh authenticated header. No cross-frame combination, fallback validity or clock inference is permitted. Only scan viewport/return captures, fixed content-scroll guards, and the new bounded initial return-to-top use `scroll_source_observation`. A missing clock row produces `INCOMPLETE`, a null source sample and a structured public diagnostic. An observed invalid clock still stops, after retaining its diagnostic. Only known enum/device-monotonic/unknown literals are saved; unrecognized apparent clock text is represented by a boolean and causes a stop. Ambiguous source pairs still stop. C6 parsing and strict target sample freshness/valid measured requirements are unchanged.

Status scan return now continues through incomplete frames up to the existing six down-swipes, and ends only on a complete same-frame source. Its final call to the unchanged strict parser remains mandatory. This is not an exception for formal sampling, passive phase3 polling, screenshots or final-top validation.

Local verification (zero ADB/network/device calls):

```sh
python3 docs/协作开发/主框架/证据/M6/C6-public-ui-003/runner.py
PYTHONDONTWRITEBYTECODE=1 python3 -m unittest discover -s docs/协作开发/主框架/证据/M6/C6-public-ui-003 -p test_runner.py -v
```

The local proof rehashes unchanged Android77 inputs (76 regular and one explicit proto symlink), current/frozen C6 source195, public182, local ARM baseline/candidate, App APKs, exact freeze008 provenance, root artifact review and prior receipts/candidate acceptance. Historical 45 JVM tests and five fresh header observations remain historical. The local fixtures do not establish hardware acceptance or 1Hz source frequency.

Only two live stages exist:

1. `phase2-continuation` is a new once-only stage, not a rerun or successful promotion of UI002 phase2. It binds the actual prior success/stopped receipts and candidate proof `b59e9f83578131450e7d13d1a0314e052c10cd37bd7c5ebb7058ad73833b9ec0`. Candidate source boot must remain `79b3c033-1bf9-41f6-a19c-f0da07e703cf`. Starting from the current partial status viewport, it permits at most six fixed down-swipes to strict top, collects two actual full increasing source samples, performs a full three-target status scan, uses at most one exact C6 navigation tap, then requires actual fresh valid measured public C6 facts and two increasing target samples under the same boot. It leaves C6 open on success. Initial return and all subsequent scans share the original total phase2 budget of 36 content swipes.
2. `phase3` remains closed until the root independently restores exact fixed baseline RT/original config and proves its new boot. It binds a successful receipt from this packet's `phase2-continuation`, not UI002 phase2. It passively observes automatic C6→status redirection and a new boot, then original2 available mock and full C6 absence; zero navigation/back, at most12 content swipes. Passive poll stays at30 seconds/12 iterations. UI002 phase3 stays closed.

Both stages preserve exact package APK paths/hashes, PID22806/UID10140, six properties, signing-policy metadata, before/after identity checks, existing listener127.0.0.1:5037, global hold and existing phase.lock flock. A password node anywhere immediately stops all subsequent calls, including the normal postguard. No editable fields are allowed. New stage directories use exist_ok=False and evidence writes use O_EXCL/O_NOFOLLOW; no retries, overwrites or lock stealing. Optional PNG capture retains all original fresh-header/public-text/before/after guards, but is disabled by default.

The exact device prefix remains:

```text
/home/zakiu/Android/Sdk/platform-tools/adb -H 127.0.0.1 -P 5037 -s 192.168.0.199:1234
```

Root independently creates `gates/phase2-continuation.json` using this schema (placeholders are documentation only; no gate is included):

```json
{
  "schema": "km3-c6-public-ui-root-phase-gate-v1",
  "phase": "phase2-continuation",
  "runner_sha256": "<reviewed runner hash>",
  "plan_sha256": "<reviewed plan hash>",
  "source_manifest_sha256": "a3d25e4be08e0cc8c2a7b79610608b12b13301198ff566221e8fa2caa4ef1019",
  "exclusive_adb_window": true,
  "formal_bc_released": true,
  "screenshots": false,
  "rt_phase": "C6_INSTANCE_ACTIVE_CONTINUATION",
  "runtime_sha256": "54024ab89f0b02959f778c69078aa18e48c618d72c6a84c747d4c733298a608b",
  "source_boot_id": "79b3c033-1bf9-41f6-a19c-f0da07e703cf",
  "semantic_attestation": "EXACT_RT_CONFIG_SOURCE_BOOT_INDEPENDENTLY_VERIFIED",
  "rt_health_proof": {
    "path": "/home/zakiu/km3/docs/协作开发/主框架/证据/M6/independent/C6-current008/root-candidate-runtime-acceptance001.json",
    "sha256": "b59e9f83578131450e7d13d1a0314e052c10cd37bd7c5ebb7058ad73833b9ec0"
  },
  "baseline_receipt_sha256": "d8b40bcfbc44f29afd57e979bb43413e684674767e1bd1175e5cd4b8d60d0f78",
  "stopped_attempt_receipt_sha256": "c8f1479a8f4026316270a4790cae75dd4a5cd1bfd5636540e759b79427c9f428",
  "candidate_acceptance_sha256": "b59e9f83578131450e7d13d1a0314e052c10cd37bd7c5ebb7058ad73833b9ec0",
  "not_before_utc": "<aware UTC timestamp>",
  "expires_utc": "<aware UTC timestamp>"
}
```

For `gates/phase3.json`, use phase `phase3`, rt_phase `ORIGINAL_RT_AND_CONFIG_RESTORED`, fixed baseline SHA `cd8d63581e65a4f5f2c30ea4e050b75d81b76ec3b86837387e95311d46edaf32`, independently observed new boot and `root-restored-runtime-acceptance001.json` path/hash in that same independent folder. Instead of the three continuation prerequisite gate fields, require `previous_receipt_sha256` for the successful new continuation. Runtime proof paths must be exact regular files with no symlink in any parent. Gate hashes bind explicit root semantic attestation; the runner does not guess root proof internal schema.

Exact execution template, only after root authorization:

```sh
python3 docs/协作开发/主框架/证据/M6/C6-public-ui-003/runner.py --phase phase2-continuation --approve-runner-sha256 RUNNER_SHA256 --approve-plan-sha256 PLAN_SHA256 --gate-sha256 ROOT_CONTINUATION_GATE_SHA256 --exclusive-adb-window
```

For later phase3 substitute its stage and own gate hash. Default command calls remain0; screenshots remain0 unless separately authorized in the exact gate/CLI. `local-validation.json`, local proof/test logs and `SHA256SUMS` describe only local verification.
