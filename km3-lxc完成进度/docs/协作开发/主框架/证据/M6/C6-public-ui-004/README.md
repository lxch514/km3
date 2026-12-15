# C6 public UI 004 — module and removal observers

Status: CLOSED / LOCAL PREPARATION ONLY. Actual device execution requires a new exact root gate and exclusive ADB window for each action. This preparer creates neither gates nor action directories and makes no ADB/network/device calls. UI002/UI003 and their failed receipts remain byte-exact. No RT/App/config changes, restarts, login, C6/control commands or instrumentation exist in this observer. Screenshots default false.

This is a separate purpose observer. It does not retry or promote the failed multi-card status scans. UI002 phase2 remains STOPPED (`c8f1479a8f4026316270a4790cae75dd4a5cd1bfd5636540e759b79427c9f428`, STATUS_VALIDITY_CLOCK); UI003 continuation remains STOPPED (`622a4cbbadac806b31a3971f6244b3d1e7bf04240899cad08fa06069aa52e140`, CAPABILITY_CARD_AMBIGUOUS). UI002 successful baseline receipt `d8b40bcfbc44f29afd57e979bb43413e684674767e1bd1175e5cd4b8d60d0f78` is historical. No old full status-card scan is declared successful.

Root's composite evidence remains separate: independent frozen sources/RT/config/server three-target validity; retained actual UI002 public viewport observations showing each target available mock; this new actual C6 module observation; then root restored-config/server two-target evidence plus this new automatic redirect/navigation absence observation. `plan.json` pins each historical viewport path/hash under `historical_ui002_availability_refs`; they are not reinterpreted as current status-card results.

Status capture does not call `capability_facts`, catch-and-ignore an association failure, or assert card associations. Captures/receipts explicitly record `status_cards_not_asserted`; no successful action claims a full status body scan. The old helper and all inherited test assertions remain for regression checks, but neither action calls `status_scan`. The new C6 scan does not need capability-card association. Formal module facts still require mock source, available=yes, VALIDITY_VALID, fresh target sample, feedback_reached, valid numeric/bool measured values and two actual increasing module sequences under the candidate boot. Missing/stale/unknown/invalid does not pass.

`header`, `source_sample`, `c6_facts`, password/input guards and bounded partial source parsing remain byte-identical to003. Formal sources require same-frame boot/sequence and VALIDITY_VALID/device_monotonic plus exact fresh authenticated header. A clipped clock is INCOMPLETE only during the explicitly bounded initial content-scroll return, never inferred or borrowed from another frame. Visible invalid clock still stops after a structured safe diagnostic. No security criterion is waived.

Actions:

1. `inspect-module`: starts from the current partial status viewport on exact candidate boot `79b3c033-1bf9-41f6-a19c-f0da07e703cf`. At most six fixed down-swipes restore a complete strict status source; then require two actual full increasing source samples. Resolve exactly one enabled visible C6 nav label inside the original navigation bounds and tap its semantic parent once. Scan only the actual C6 module with all original strict facts and two increasing source samples; leave it open. All swipes share the original36 total budget. No status body/card scan occurs.
2. `observe-removal`: closed until root independently restores fixed baseline RT and exact original config, proves a new source boot and supplies a new gate bound to successful `inspect-module`. Passively wait at most30 seconds/12 iterations for automatic C6→status redirect with no C6 navigation label and new boot. Require two strict same-frame increasing status source samples matching the new root boot, with fresh headers and C6 nav absent in each, then a final strict guarded frame. Zero nav/back and zero content swipes. It asserts only automatic redirect/navigation absence; `body_target_absence_not_asserted` remains true. Root config/server two-target and old baseline UI facts remain separate.

All original identity boundaries stay fixed: exact current APK paths/hashes, PID22806/UID10140, six properties and signing-policy metadata; before/after identity checks, existing127.0.0.1:5037 listener, hold and phase.lock guards. Any password node across packages immediately stops all later calls, including the normal postguard. No editable fields are allowed. New action folders use exist_ok=False; evidence writes O_EXCL/O_NOFOLLOW. No retry, evidence overwrite, server start or lock stealing is allowed. Optional screenshots preserve every original public-text/fresh-header/before/after criterion but default false.

Local verification commands (zero device/network calls):

```sh
python3 docs/协作开发/主框架/证据/M6/C6-public-ui-004/runner.py
PYTHONDONTWRITEBYTECODE=1 python3 -m unittest discover -s docs/协作开发/主框架/证据/M6/C6-public-ui-004 -p test_runner.py -v
```

The default verifies exact Android77 inputs, current/frozen source195/public182/symlink, both local ARM artifacts, unchanged APKs, freeze008 provenance/root artifact review, historical receipts and historical viewport hashes. The45 JVM results and five fresh headers are historical, not new tests. Local fixtures do not establish device acceptance, raw target clock_domain/valid_fields or1Hz source frequency.

Root creates `gates/inspect-module.json` independently. Example schema, not an executable gate:

```json
{
  "schema": "km3-c6-public-ui-root-phase-gate-v1",
  "phase": "inspect-module",
  "runner_sha256": "<reviewed runner hash>",
  "plan_sha256": "<reviewed plan hash>",
  "source_manifest_sha256": "a3d25e4be08e0cc8c2a7b79610608b12b13301198ff566221e8fa2caa4ef1019",
  "exclusive_adb_window": true,
  "formal_bc_released": true,
  "screenshots": false,
  "rt_phase": "C6_MODULE_PUBLIC_INSPECTION",
  "runtime_sha256": "54024ab89f0b02959f778c69078aa18e48c618d72c6a84c747d4c733298a608b",
  "source_boot_id": "79b3c033-1bf9-41f6-a19c-f0da07e703cf",
  "semantic_attestation": "EXACT_RT_CONFIG_SOURCE_BOOT_INDEPENDENTLY_VERIFIED",
  "rt_health_proof": {
    "path": "/home/zakiu/km3/docs/协作开发/主框架/证据/M6/independent/C6-current008/root-candidate-runtime-acceptance001.json",
    "sha256": "b59e9f83578131450e7d13d1a0314e052c10cd37bd7c5ebb7058ad73833b9ec0"
  },
  "baseline_receipt_sha256": "d8b40bcfbc44f29afd57e979bb43413e684674767e1bd1175e5cd4b8d60d0f78",
  "stopped_attempt_receipt_sha256": "c8f1479a8f4026316270a4790cae75dd4a5cd1bfd5636540e759b79427c9f428",
  "stopped_continuation_receipt_sha256": "622a4cbbadac806b31a3971f6244b3d1e7bf04240899cad08fa06069aa52e140",
  "candidate_acceptance_sha256": "b59e9f83578131450e7d13d1a0314e052c10cd37bd7c5ebb7058ad73833b9ec0",
  "not_before_utc": "<aware UTC timestamp>",
  "expires_utc": "<aware UTC timestamp>"
}
```

For `gates/observe-removal.json`, set phase `observe-removal`, rt_phase `ORIGINAL_RT_AND_CONFIG_RESTORED`, baseline runtime SHA `cd8d63581e65a4f5f2c30ea4e050b75d81b76ec3b86837387e95311d46edaf32`, independently proved new boot and exact `root-restored-runtime-acceptance001.json` path/hash in the same independent folder. Replace the four inspection-history gate fields with `previous_receipt_sha256` binding this packet's successful `inspect-module`. Runtime proof paths must be exact regular files with no symlink in any parent. Root's semantic attestation and exact proof hash bind its independent verification without assuming that proof's internal schema.

Authorized execution template:

```sh
python3 docs/协作开发/主框架/证据/M6/C6-public-ui-004/runner.py --phase inspect-module --approve-runner-sha256 RUNNER_SHA256 --approve-plan-sha256 PLAN_SHA256 --gate-sha256 ROOT_INSPECT_GATE_SHA256 --exclusive-adb-window
```

For removal, use `--phase observe-removal` with its own gate hash. The exact allowed prefix remains `/home/zakiu/Android/Sdk/platform-tools/adb -H 127.0.0.1 -P 5037 -s 192.168.0.199:1234`. No other ADB/probe/action is authorized by this packet. Default control/C6 command calls0 and screenshots0. Local proof/test logs, local-validation.json and SHA256SUMS document only local work.
