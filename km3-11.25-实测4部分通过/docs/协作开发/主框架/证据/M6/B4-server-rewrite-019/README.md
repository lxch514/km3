# B4 server rewrite 019 — CLOSED NTP selector candidate

This local candidate clones the exact six native files from frozen018 (`39815b7708243b71334af34a0463c45e1fa1fda6c7ddb450b4577c4d77a6a63a`). Native preparation remains `B4-live-prep-015`. The three consumer files are literal018→019 aliases only. The only functional change is collector `timedatectl show --property=NTPSynchronized --property=Timezone`, matching `B4-live-prep-017/preflight_probe.py`.

The collector retains timeout4, rc0, the exact two-property schema and `NTPSynchronized=yes`. Serial, boot/config/trust, observer/source, noPending, identity, clock, prior-envelope, TTL30000ms, capture6, one sign, 24second capture/bridge and 23second native consumer limits remain unchanged. Schemas, module aliases, audit action and remote once marker use019; local marks remain scoped to the new019 directory.

The consumed018 attempt remains immutable. Its first board collector failed at `board NTP synchronized` with empty partial evidence; it provides no successful019 collector or downstream proof. Independently collected diagnostic013 confirmed empty rc0 output for the comma selector and both fields for repeated selectors at `2026-11-09T01:10:22Z`. Its exact raw file is referenced by SHA in the local validation; no new remote query was issued for this candidate.

Local validation runs 18 tests: seven selector/guard/lineage tests and all11 original018 operator tests loaded through an in-memory literal alias adapter. Original methods, fixture helpers and assertions are preserved, and no520-test copy/rerun is claimed. Negative cases include no/missing/unknown/extra NTP properties, nonzero/unknown rc, serial/config/observer/epoch changes, pending before sign, timeout, old sequence and counter drift.

Evidence: `../independent/B4-NTP-selector-019/validation.json`, `source-alias-ledger.json`, `function-and-test-ledger.json`, `operational.diff`, and complete raw test/default-CLOSED outputs. Reproduce locally with `python3 -B ../independent/B4-NTP-selector-019/validate.py` from this directory.

Status: **CLOSED_LOCAL_ONLY_NO_AUTHORIZATION**. No actual gates, host pins, provenance, consumed markers or measured actual outputs were copied into019. Ephemeral test fixtures and fixture marks were removed by their original cleanup. No ADB/SSH/network/SQL/lifecycle/actuator action, sudo, product edit or commit was performed. Independent root review and any future fresh gated actual019 attempt remain pending.
