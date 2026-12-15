# Removal observation after unsuccessful phase2

LOCAL ONLY until the root reviews this helper/plan and supplies a new exact short-lived gate. This packet never promotes the original phase2 STOPPED receipt or opens the original phase3 gate. Its only successful classification is `REMOVAL_OBSERVED_AFTER_PHASE2_STOP`; complete C6 acceptance remains false.

Default local entry and boundary fixtures:

```sh
python3 docs/协作开发/主框架/证据/M6/C6-public-ui-001/removal-after-stop001/observe.py
python3 docs/协作开发/主框架/证据/M6/C6-public-ui-001/removal-after-stop001/test_local.py
```

The helper imports the exact original reviewed reader's definitions without invoking its main/local195-source path. It separately verifies frozen Android77 inputs/current+frozen76 regular files, proto symlink targets, local installed APK artifacts, and exact current App pair/PID22806/UID/policy/six-property bindings. Full current C6 backend195 source validation is intentionally excluded: unrelated local backend repair files may change, while frozen installed App77 remains exact. Runtime identity/restoration is bound to the separate root proof, not inferred from another boot alone.

Bound historical evidence remains unchanged:

- Failed original phase2 receipt SHA `c203d05b4febdbd85f996d120904ddb6fffdab22a486dead3d4d6986b96edf05`.
- Independent bounded C6-open diagnostic SHA `871879535156d9caf6a6ab785c45948a33a9a4f0621b45116616514ff88942e2`, whose actual target-sample label is unknown.
- Root restoration proof `independent/C6-recovery007/root-restoration-acceptance001.json`, SHA `ec3d8e48e2c6ffce6b621ee754da6876612dd2e98ed444c700b57e99204fb7aa`.

Future execution requires the global hold absent and exclusive nonblocking lock on existing `g30-remote-login/phase.lock`. `once-start.json` is O_EXCL/O_NOFOLLOW; a failure consumes this attempt. No retry/overwrite/delete path exists. All evidence writes are O_EXCL. Before and after identity checks are mandatory for success; password anywhere triggers immediate stop and skips further device calls, and hold blocks every call.

The ADB prefix is fixed to the existing listener and exact endpoint:

```text
/home/zakiu/Android/Sdk/platform-tools/adb -H 127.0.0.1 -P 5037 -s 192.168.0.199:1234
```

Only exact argv forms for metadata/identity, foreground, UI dump and fixed status-content vertical swipes are accepted. There is no navigation tap, back, text input, App launch/restart, screenshot, control/signing/business command, SSH or network API. The only App-private metadata is the approved policy stat/hash. Raw UI XML/dumpsys/command stdout/stderr remain memory-only; command argv, UTC/rc/byte counts and allowlisted public facts are retained. Unknown text is omitted. The exact existing foreground/component/password/header/page/input-field and capability parsers are reused, so no new UI parser is introduced.

After the gate, the observer passively waits at most30 seconds/12 iterations for a fresh pathB public status page with no C6 navigation, source boot exactly `e58b9c94-d046-4b95-9ae7-607f97d21a7d` (also distinct from removed C6 boot `50b19f64-008d-419b-9730-9a75a7876225`). It obtains two increasing source sequences, scans the complete status body to a stable bottom with at most6 up swipes and returns to visible source at top with at most6 down swipes. Each swipe must stay inside the proven scrollable content viewport at x600/y430–950. Both original targets must remain explicitly `可用 · mock`, and C6 nav/target must be absent. Individual ADB commands time out at20 seconds; scan/identity work is outside the30-second passive wait budget. It never navigates to obtain a status page.

The endpoint transition evidence is carefully limited: the prior bound diagnosis showed C6 open, root must attest no intervening UI navigation, and this observer must find status with zero navigation of its own. This supports automatic removal redirection under that chain; it is not a continuous recording of the transition. Two growing source sequences do not establish1Hz. The UI-only observation cannot independently validate RT/config; root's exact restore proof remains authoritative for that separate claim.

Root creates `root-gate.json` with these exact fields and a maximum10-minute aware UTC window:

```json
{
  "schema": "km3-c6-removal-after-stop-root-gate-v1",
  "helper_sha256": "REVIEWED_HELPER_SHA256",
  "plan_sha256": "REVIEWED_PLAN_SHA256",
  "exclusive_adb_window": true,
  "no_intervening_ui_navigation_since_diag": true,
  "purpose": "UNSUCCESSFUL_PHASE2_CLEANUP_OBSERVATION_ONLY",
  "failed_phase2_sha256": "c203d05b4febdbd85f996d120904ddb6fffdab22a486dead3d4d6986b96edf05",
  "open_c6_diag_sha256": "871879535156d9caf6a6ab785c45948a33a9a4f0621b45116616514ff88942e2",
  "screenshots": false,
  "root_independently_verified_original_rt_config_restored": true,
  "root_restore_final_proof": {
    "path": "/home/zakiu/km3/docs/协作开发/主框架/证据/M6/independent/C6-recovery007/root-restoration-acceptance001.json",
    "sha256": "ec3d8e48e2c6ffce6b621ee754da6876612dd2e98ed444c700b57e99204fb7aa"
  },
  "not_before_utc": "AWARE_UTC_TIMESTAMP",
  "expires_utc": "AWARE_UTC_TIMESTAMP_AT_MOST_600_SECONDS_LATER"
}
```

After separate root approval, exact argv:

```sh
python3 docs/协作开发/主框架/证据/M6/C6-public-ui-001/removal-after-stop001/observe.py --execute-once --approve-helper-sha256 REVIEWED_HELPER_SHA256 --approve-plan-sha256 REVIEWED_PLAN_SHA256 --gate-sha256 ROOT_GATE_SHA256 --exclusive-adb-window
```

The local preparer does not create a gate or execution marker. Failures and stopped historical receipts remain preserved. This directory is the only writable scope for this packet.
