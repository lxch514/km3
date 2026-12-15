# Future root-only completion contract — no authorization in this file

The parent independently reviews/fills/hashes a real proof and fresh gate. This tool does not generate either. All paths below are placeholders until root supplies them.

```
python3.10 -B docs/协作开发/主框架/证据/M6/B4-live-prep-010/local_operator.py complete-preparation \
  --prior-save-proof <absolute010-proof-path> \
  --outer-gate <absolute010-fresh-root-gate> --outer-gate-sha256 <raw-gate-SHA256> \
  --known-hosts <absolute010-root-pinned-hosts> --output <absolute010-new-direct-child> --execute
```

Without `--execute` it prints a closed local plan and makes no external call. Completion outer gate keeps the existing exact `km3-b4-local-operator-root-gate-v1` schema, source8 hashes, runtime ELF bindings, fixed constraints and fresh <=360s window. Its phase is `complete-preparation`, `inputs_sha256` is exactly `{known_hosts:SHA,prior_save_proof:SHA}`, and payload is exactly:

```json
{"algorithm":"COMPLETE_AFTER_PRIOR_SAVE_V1","max_scrolls":32,"max_nav_taps":2,"max_about_taps":7}
```

max_scrolls can be an integer0..32; max_nav_taps must be2 and max_about_taps7. The inner derived gate schema is `km3-b4-live-prep-010-root-gate-v1`, phase `complete-preparation`, source6, exact site/root_guard/prior_save_proof input hashes, <=300s, max_sign_taps0/max_ssh_invocations0/max_experiments1. It inherits the already-held shared phase.lock. Both `operator-consumed-complete-preparation.json` and `completion-consumed.json` are durable once markers; no automatic retry or marker removal exists.

The prior proof must have exactly these top-level keys, types and values. The following is a schema illustration, not an approval artifact or completed proof:

```text
schema: string = km3-b4-prior-save-proof-v1
root_confirmed: boolean = true
historical_phase: string = prepare-ui
historical_before_utc: string = 2026-11-08T20:07:58.101091Z
historical_gate_sha256: string = 3149d9ebfbb36b2ef9b8331051101eb7a21e29b77d60d62a23cd357314db43d1
before: object = exact eight strings from frozen009 settings-before.json
original_timeout_ms: integer = 15000
requested_timeout_ms: integer = 30000
root_confirmed_counts: exact object {save_taps:integer1,sign_taps:integer0,send_taps:integer0}
evidence: exact object {
  before_receipt: exact object {path:absolute009/operator-prepare-ui-001-ui/settings-before.json,
    sha256:0ad783187a4b40a3b811dbecdb98c392694ef204ebc191bc15ed9d886f061665},
  commands: exact object {path:absolute009/operator-prepare-ui-001-ui/commands.json,
    sha256:3c6c1b7f6f3d06ad3e42176e28f77a386be61df318aafaa4a85fc981721bb4e8},
  receipt: exact object {path:absolute009/operator-prepare-ui-001-ui/receipt.json,
    sha256:f63d8b7c0bb91774d6a303263f9675fddd5df47988ea076c7b37b53e797e0de3}
}
```

Here absolute009 is `/home/zakiu/km3/docs/协作开发/主框架/证据/M6/B4-live-prep-009`. `before` keys are settings-server, settings-host, settings-port, settings-timeout, settings-stale, settings-heartbeat, settings-heartbeat-timeout, settings-connect-timeout. Their exact values are the frozen BEFORE-only receipt strings. No extra keys, bool-as-int, alternate paths, replaced raw bytes, restamped historical time, pre-labelled `after` or saved_and_reopened=true historical proof is accepted. Additional independent root review provenance belongs outside this exact proof object.

The new settings-receipt.json remains the existing strict six-field schema. completion-provenance.json separately records prior_save_proof_sha256, historical_before_utc, historical_evidence, historical_gate_sha256, new_settings_receipt_sha256, new_geometry_sha256, historical_original_reread_or_restamped=false, actual_reopen_and_all_eight_checked=true and completion Save0/timeoutEdit0/SignSend0. The proof verifier reads old bytes for integrity; it never remeasures or restamps the historical original UI fact. The fresh receipt must be <=15min for later010 execute/012 reuse. A successful completion proves preparation only; signing/bridge/012 rewrite and restoration need their own fresh root gates.
