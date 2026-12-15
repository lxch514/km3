# Future root-only completion from current Status — no authorization

The root independently authors/reviews/hashes both proofs and a fresh outer gate. This document is only a schema/CLI description. This tool never creates prior proof files or an outer root approval. All placeholders below must be filled by the root; no command below has been run on a device in this delivery.

```text
python3.10 -B docs/协作开发/主框架/证据/M6/B4-live-prep-011/local_operator.py complete-from-status \
  --prior-save-proof <absolute011-root-prior-save-proof> \
  --prior-status-proof <absolute011-root-prior-status-proof> \
  --outer-gate <absolute011-fresh-root-gate> --outer-gate-sha256 <raw-gate-SHA256> \
  --known-hosts <absolute011-root-pinned-hosts> --output <absolute011-new-direct-child> --execute
```

Without `--execute`, this prints a CLOSED plan and makes no external call. `path_under` requires actual proof, gate and host-pin regular files under011, with no whitespace/comma, no symlink and <=262144 bytes for each existing input. Output is a new direct child of011. The root gate schema remains the exact `km3-b4-local-operator-root-gate-v1`, source8, fixed constraints, pinned three runtime ELF values and a fresh <=360s window. Phase is exactly `complete-from-status`; `inputs_sha256` is exactly `{known_hosts:SHA,prior_save_proof:SHA,prior_status_proof:SHA}`. Payload exact keys/values:

```json
{"algorithm":"COMPLETE_FROM_PROVEN_STATUS_V1","max_scrolls":32,"max_nav_taps":1,"max_about_taps":7}
```

`max_scrolls` may be integer0..32 (never bool). `max_nav_taps` must be integer1 and `max_about_taps` integer7; actual About is zero or seven. No Save/timeout edit is permitted. Fresh fixed read-only board/VPS probes, same-process inherited shared phase.lock, hold/source/identity/PID checks and all existing no-pending/mock/CAN/observer rules remain. The derived inner `km3-b4-live-prep-011-root-gate-v1` binds source6 plus exact site_receipt/root_guard/prior_save_proof/prior_status_proof input hashes, <=300s, max_sign_taps0/max_ssh_invocations0/max_experiments1. This derivation implements the outer gate and is not independent approval.

The independent `prior_status_proof` must have exactly six top-level keys, the types and values below. This is a textual schema illustration, not an instantiated authorization:

```text
schema: string = km3-b4-prior-status-proof-v1
root_confirmed: boolean = true
historical_phase: string = complete-preparation
historical_gate_sha256: string = 7e2298a38b13bf75932a2682fb143dbc89684d12039306c65fb07c5cb2ac577d
root_confirmed_counts: exact object {
  status_tap:integer1, settings_tap:integer0, scroll:integer0,
  about:integer0, debug:integer0, save:integer0, timeout_edit:integer0,
  zero_edit:integer0, back:integer0, sign:integer0, send:integer0, install:integer0
}
evidence: exact object {
  commands: exact object {path:absoluteM6/B4-live-prep-010/operator-complete-preparation-001-ui/commands.json,
    sha256:fdb24e5ed1ae1e195e0b9f613365b734d59ce7eabd76df5155d160c3456d9ce6},
  receipt: exact object {path:absoluteM6/B4-live-prep-010/operator-complete-preparation-001-ui/receipt.json,
    sha256:094013568b920dac59ebfaddfba6f68cad8e6d06d3c2e8ca1289fad5c7b74b49},
  root_completion_review: exact object {path:absoluteM6/independent/G30-complete-preparation-010/root-actual-review001.json,
    sha256:b2c4edc7377277431d9bf390c1faf862dd74b3d2aa70bfe93abbf899c6e2ec17},
  diagnostic: exact object {path:absoluteM6/independent/G30-status-diagnostic001/actual-status-001/result.json,
    sha256:000bcb67ef97d9444d5fdcb6b7c2f45571d57207f9f9e73f8486047be97cae01},
  root_diagnostic_review: exact object {path:absoluteM6/independent/G30-status-diagnostic001/root-actual-review001.json,
    sha256:c2257ff9126dee64f3b8a5c8fa886515bc6f40205c226bbeda3e883a1706ddfe}
}
```

`absoluteM6` is `/home/zakiu/km3/docs/协作开发/主框架/证据/M6`. All paths, raw bytes and hashes are fixed, including the historical010 path (never re-aliased to011). Extra/missing keys, bool counts, any alternate counts/path/hash/gate/phase, false root confirmation or changed historical bytes reject before preflight. The verifier independently checks historical24 ADB rc0 and sole input tap243,270, stopped receipt/reason/gate, independent root counts/no AFTER8, diagnostic3 rc0/actions0/header/body and root PID/frame/checked Status corroboration. This prior evidence cannot stand in for fresh current Status checks.

The other required `prior_save_proof` retains the exact unchanged schema and three fixed009 paths/SHAs documented below. Its BEFORE UTC2026-11-08T20:07:58.101091Z is never restamped. These two proofs are separate hashed outer inputs. The new phase does not repeat either historical timeout edit/Save or010 Status tap.

Fresh current Status must have the four unique ordered top source labels inside the normal frame and exactly its source Status chip checked. Then the phase performs one Settings navigation, scans all eight and requires the historical original seven plus30000. It never repairs15000 or another changed value. Only after all eight and the existing About/Debug/empty→0 guarded IME tail succeed may new settings-receipt/sign-geometry/completion-provenance be published. No settings-before file is produced. Direct content clicks and bounded find both require entire source text/target inside the current body; About/Debug/Save do not depend on simultaneous visibility of unrelated footer labels.

The six-field settings receipt is unchanged. Separate completion-provenance includes unchanged prior_save_proof_sha256/historical_before_utc/historical_evidence/historical_gate_sha256, prior_status_proof_sha256/historical_status_evidence/historical_status_gate_sha256, historical_status_taps1/new_status_taps0/new_settings_taps1, completion_phase `complete-from-status`, completion_nav_taps1, new_settings_receipt_sha256/new_geometry_sha256, historical_original_reread_or_restamped=false, actual_reopen_and_all_eight_checked=true, completion_save_taps0/completion_timeout_edits0/completion_sign_send_taps0. Thus it reports009→010→011 honestly; it does not claim011 remeasured BEFORE or executed two navigation taps.

Durable new markers are `operator-consumed-complete-from-status.json` and `completion-from-status-consumed.json`; both are consumed before phase input. Never remove a consumed marker or retry with another output. Old010 markers remain untouched and are not copied. Failure `STOPPED_PHASE_INCOMPLETE` records actual ui_phase_invocations/inner_rc; zero UI is not assumed after a phase invocation. A successful011 preparation only supplies fresh settings/geometry; execute-once,013 rewrite and final restore-ui require separate fresh root gates and receipt freshness<=15min.

---

# Existing complete-preparation contract (Settings→Status→Settings, nav2)

The parent independently reviews/fills/hashes a real proof and fresh gate. This tool does not generate either. All paths below are placeholders until root supplies them.

```
python3.10 -B docs/协作开发/主框架/证据/M6/B4-live-prep-011/local_operator.py complete-preparation \
  --prior-save-proof <absolute010-proof-path> \
  --outer-gate <absolute010-fresh-root-gate> --outer-gate-sha256 <raw-gate-SHA256> \
  --known-hosts <absolute010-root-pinned-hosts> --output <absolute010-new-direct-child> --execute
```

Without `--execute` it prints a closed local plan and makes no external call. Completion outer gate keeps the existing exact `km3-b4-local-operator-root-gate-v1` schema, source8 hashes, runtime ELF bindings, fixed constraints and fresh <=360s window. Its phase is `complete-preparation`, `inputs_sha256` is exactly `{known_hosts:SHA,prior_save_proof:SHA}`, and payload is exactly:

```json
{"algorithm":"COMPLETE_AFTER_PRIOR_SAVE_V1","max_scrolls":32,"max_nav_taps":2,"max_about_taps":7}
```

max_scrolls can be an integer0..32; max_nav_taps must be2 and max_about_taps7. The inner derived gate schema is `km3-b4-live-prep-011-root-gate-v1`, phase `complete-preparation`, source6, exact site/root_guard/prior_save_proof input hashes, <=300s, max_sign_taps0/max_ssh_invocations0/max_experiments1. It inherits the already-held shared phase.lock. Both `operator-consumed-complete-preparation.json` and `completion-consumed.json` are durable once markers; no automatic retry or marker removal exists.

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
