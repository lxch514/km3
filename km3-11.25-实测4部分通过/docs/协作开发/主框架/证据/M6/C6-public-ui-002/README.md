# C6 actual public UI evidence — bounded preparation

Status: LOCAL PREPARATION ONLY. No App/device acceptance is established by these files. Do not execute any phase until the main session supplies its exact hashed phase gate and exclusive ADB window, after formal B/C releases ADB. This packet never contacts the board, server or network directly, changes RT/config, runs instrumentation, reads credentials/private storage, starts/restarts the App, or sends a C6/control command.

Owned files are only this new directory. Existing evidence, source, harness and production are untouched. The current G30 package/UID/PID, six properties, exact APK paths/hashes and approved signing-policy metadata are fixed in `plan.json`; before/after checks are mandatory for a successful phase. A password node anywhere immediately aborts and skips further device calls, including the normal postguard. A global hold also blocks every subsequent call. Any incomplete postguard prevents completion.

Local commands (zero ADB/network calls):

```sh
python3 docs/协作开发/主框架/证据/M6/C6-public-ui-002/runner.py
PYTHONDONTWRITEBYTECODE=1 python3 -m unittest discover -s docs/协作开发/主框架/证据/M6/C6-public-ui-002 -p test_runner.py -k BindingDiagnostics -v
```

Freeze008 and independent root artifact review are now pinned for LOCAL consistency only. Independent baseline/candidate/restoration runtime acceptance and exact phase gates remain CLOSED; no phase has run. The local default validates files only and makes zero subprocess/device calls. The runner validates current/frozen Android 77 inputs (76 regular, one explicit proto symlink), full C6 195 regular sources in two roots, public182 baseline, exact local APKs, provenance certificate and the historical root-derived unchanged-App production summary/raw receipt. The 45 JVM and five fresh-header results remain historical evidence; this packet does not rerun them. Both local ARM RT artifacts are hashed. No old UI001 phase receipt is reused, rewritten or promoted. That is local consistency, not a new device observation. Frozen certificate provenance plus unchanged APK SHA binds certificate preservation; the runner does not invoke a signing/key API.

Each phase exclusively locks the existing `g30-remote-login/phase.lock`; it never creates/steals a shared lock. Presence of `g30-remote-login/hold.json` blocks execution. Each phase uses a new fixed `phase1/`, `phase2/` or `phase3/` directory with `exist_ok=False`, and O_EXCL/O_NOFOLLOW evidence writes. Failure receipts remain; rerunning a phase is blocked. A replacement attempt requires a newly reviewed packet, not deleting old receipts.

The exact allowed device prefix is:

```text
/home/zakiu/Android/Sdk/platform-tools/adb -H 127.0.0.1 -P 5037 -s 192.168.0.199:1234
```

Every invocation verifies that the existing 127.0.0.1:5037 listener remains present. No connect/start-server/root/install/instrumentation/launch/back/keyevent/input-text action exists. The only input operations are one optional exact `状态` navigation tap in phase1, one exact `C6 模拟探针` navigation tap in phase2, and fixed vertical content swipes. Phase3 permits zero navigation taps. Each tap resolves one exact known label to its enabled clickable parent entirely inside the visible navigation row; no arbitrary tap CLI is exposed. Scrolls require a recognized read-only page, no input fields, and an actual scrollable viewport containing both endpoints. Bounds: phase1≤12 swipes, phase2≤36, phase3≤12; each scan≤6 up+6 down. End-of-content must be demonstrated by stable public label positions, and status returns to the visible report boot/sequence at top. No horizontal scroll is authorized; missing nav labels stop the phase.

The runner saves structured allowlisted public nodes, facts, command argv/rc/UTC timestamps and byte counts. UI XML, dumpsys and all raw command streams remain memory-only. Input fields are never persisted. Optional PNGs require the exact status/C6 page and fresh authenticated header, password absence across all packages, no editable fields, all visible app text allowlisted, and no foreign visible text before and after capture; otherwise the PNG is omitted or the phase stops. Old screenshots are never used.

Phase sequence:

1. Root independently proves the exact timestamp-fixed baseline RT, original config and source boot, formal B/C complete and ADB released. Phase1 navigates to status at most once, requires path B fresh age0–2, report source boot/sequence advancing, original `thruster.left`/`climb.main` available mock, and C6 nav/target absence through a full bounded status scan.
2. Root independently activates only the software C6 instance. Phase2 passively polls≤30 seconds for fresh status with boot different from phase1 and C6 nav, verifies original targets plus `c6.probe · c6_probe / 可用 · mock`, then opens C6 with one tap. It scans the actual read-only module for `mock`, available=yes, `VALIDITY_VALID`, fresh target sample, `feedback_reached`, valid measured fields, and at least two increasing source sequences under the same new boot as status. It leaves C6 open.
3. Root independently removes the instance and restores the exact timestamp-fixed baseline RT/original config and independently proves the restored source boot. Phase3 passively polls≤30 seconds for another changed boot, fresh real status, C6 nav absence and the App's automatic module→status redirect. It does not tap status/C6/back. It verifies two increasing report samples, original targets still available and complete bounded C6 absence.

Each passive poll has at most12 iterations and a30-second monotonic deadline applied to all constituent ADB calls. Identity checks and full page scans are outside that passive wait budget; every individual call has a20-second timeout. A missing literal/viewport/target/sample fails closed. Two source sequences demonstrate advancing source state, not 1Hz frequency. C6 UI does not display raw `clock_domain`/`valid_fields`; only valid numeric/bool rendering from the reviewed module can be asserted. Root's independent RT/config, server payload/IPC and restoration proof remain mandatory, including any field not publicly visible.

Root gate format, created independently by the main session as `gates/phase1.json` (then phase2/phase3), with no placeholder values accepted:

```json
{
  "schema": "km3-c6-public-ui-root-phase-gate-v1",
  "phase": "phase1",
  "runner_sha256": "<exact reviewed runner SHA256>",
  "plan_sha256": "<exact reviewed plan SHA256>",
  "source_manifest_sha256": "<exact freeze008 source-manifest SHA256>",
  "runtime_sha256": "cd8d63581e65a4f5f2c30ea4e050b75d81b76ec3b86837387e95311d46edaf32",
  "source_boot_id": "<root independently observed exact UUID>",
  "semantic_attestation": "EXACT_RT_CONFIG_SOURCE_BOOT_INDEPENDENTLY_VERIFIED",
  "rt_health_proof": {
    "path": "/home/zakiu/km3/docs/协作开发/主框架/证据/M6/independent/C6-current008/root-baseline-runtime-acceptance001.json",
    "sha256": "<exact independently reviewed acceptance SHA256>"
  },
  "exclusive_adb_window": true,
  "formal_bc_released": true,
  "screenshots": false,
  "rt_phase": "ORIGINAL_RT_BASELINE",
  "not_before_utc": "<aware ISO UTC timestamp>",
  "expires_utc": "<aware ISO UTC timestamp>"
}
```

Phase2 `rt_phase` is `C6_INSTANCE_ACTIVE`; phase3 is `ORIGINAL_RT_AND_CONFIG_RESTORED`. Phase2 uses candidate runtime SHA256 `54024ab89f0b02959f778c69078aa18e48c618d72c6a84c747d4c733298a608b` and `root-candidate-runtime-acceptance001.json`; phase3 uses the baseline SHA256 and `root-restored-runtime-acceptance001.json`. These fixed proof paths must be regular files with no symlink in any parent. The gate explicitly attests the exact RT/config/source boot; its hash binds the independent proof without guessing that proof's internal schema. Each phase's observed source boot must equal its root gate and phase2/3 must also differ from the prior phase. These proofs do not exist until root verifies the corresponding deployment. Both also require `previous_receipt_sha256` binding the successfully completed prior phase receipt with the same runner/plan SHA. Root must independently review these facts before creating a gate. This preparer does not create approval gates.

Exact execution argv template (tokens are separate Python/shell argv values; substitute reviewed hashes only):

```sh
python3 docs/协作开发/主框架/证据/M6/C6-public-ui-002/runner.py --phase phase1 --approve-runner-sha256 RUNNER_SHA256 --approve-plan-sha256 PLAN_SHA256 --gate-sha256 ROOT_PHASE1_GATE_SHA256 --exclusive-adb-window
```

Use `--phase phase2` or `--phase phase3` and its own gate hash for later phases. PNG execution additionally requires `--screenshots` and `"screenshots": true` in that exact gate. `SHA256SUMS`, `local-validation.json`, and local raw logs record the final reviewed packet and fixture results. No gates or phase directories are prepared by the worker.

Only the binding and diagnostic fixture group (six tests) is new in this packet. Existing parser fixtures are retained for reference. Known target sample diagnostics `新鲜（上报时 N ms）`, `陈旧（上报时 N ms）`, `未知`, and `未知或无效` are allowlisted for evidence. `c6-public-facts-diagnostic.json` is written before a missing-fact stop, with actual known diagnostic literals and structured `missing_public_facts`; stale/unknown/invalid never satisfy the unchanged fresh requirement. A subsequent successful collection still needs all original literals, valid measured fields, and source boot/sequence checks. Default command calls and screenshots remain zero.
