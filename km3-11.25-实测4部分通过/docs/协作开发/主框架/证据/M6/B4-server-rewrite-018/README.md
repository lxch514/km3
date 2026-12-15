# B4 server rewrite 018 — CLOSED clock boundary candidate

Local source/test clone of root-accepted frozen017 (`9e06157a57a95ec271adca9a78435c43864a66e65840e965ed15a5f3ae973536`), using preparation015. No actual gates, markers, outputs, host pins or provenance are copied. Old017 and failed attempts remain unchanged.

The actual operator requires an exact root-hash-gated prior envelope before any operation and uses literal `G30_READ_BEFORE_TAP_V1`, capture6 and DEEP. Root CONSTRAINTS fix mode, one read-only G30 clock read and mandatory exact prior in addition to all original scopes/budgets. Original optional prior schema parsing is retained; actual execute independently requires it. The existing proof/input hash gate and prior-envelope SHA equality remain exact. Prior bytes can come from a root-approved previous stage1 PUBLIC file through the existing path flow.

Capture verifies the prior before UI, authorizes, samples one fixed DATE through the original adapter, authorizes again, taps once, and enforces source-ms device lower plus monotonic future upper boundaries. The sign marker is consumed once before that clock read; the second authorization repeats all root/source/input/hold/preflight guards without consuming another marker. Missing/invalid prior or clock never permits a tap/downstream action. No CLI clock controls are introduced.

Native `orchestrator.py`, `public_input.py` and `remote_runtime.py` remain exact017->018 alias-only bytes. SQL/Ed25519/Pending/ACK/lifecycle and all original algorithms remain unchanged. TTL30000ms, capture/build>=24seconds, bridge immediate>=24seconds and native consumer>=23seconds stay fixed. Six seconds is the original shared post-tap UI ceiling, with two post-trees/one DEEP gesture and no extension.

All485 inherited test methods and assertions remain alias-exact. The only inherited fixture adaptation is `test_operator.py`'s shared setup/pipeline helper: provide a real signed prior with root input SHA and one fixed fake DATE reply. Its test methods/assertions are unchanged; no guard is mocked away. The new focused tests independently reproduce a consistent -200ms Android clock domain with real P-256 signatures.

Default local commands render CLOSED plans. Full raw checks, lineage and source freezes live in `../independent/B4-clock-boundary-015018/`. No actual/hardware success is claimed. Stop for root review before any separately authorized actual work.
