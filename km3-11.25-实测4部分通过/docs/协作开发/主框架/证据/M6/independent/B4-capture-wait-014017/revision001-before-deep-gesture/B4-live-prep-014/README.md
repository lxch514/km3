# B4 public preparation 014

CLOSED, local source clone of frozen 013. No device or network work is authorized here. Old 013/015 actual attempts remain immutable and consumed. Only operational modules, test files and fixtures were cloned, with explicit stage/module/schema aliases.

`capture_public_once(..., *, capture_seconds=5)` accepts exact integers 5 or 6 and validates before UI access or a sign tap. Its single shared UI deadline begins after the sole sign-only tap, covers at most two post-sign XML captures and one source-verified export swipe, and is truthfully recorded as `capture_seconds_limit`. Direct `execute_once(..., *, capture_seconds=5)` retains the legacy five-second default. The actual 014 CLI execute-once branch explicitly passes 6. There is no user-supplied CLI budget override.

Six seconds is only the maximum UI wait. The signed timeout stays 30000 ms. Capture/build_packet still requires at least 24000000 us remaining; the bridge still rechecks at least 24000000 us immediately before SSH. A full six-second wait can exhaust that margin and must stop without sending. No TTL, verifier, bridge, signature, identity/PID, header, password, ready, post-sign source/layout, gesture, sequence or retry guard is relaxed. UI/crypto/runner/bridge modules are exact alias-only bytes from 013.

Root gates bind the exact algorithm through `source_sha256`, including the orchestrator containing the literal six-second actual call. The existing execute payload schema stays unchanged. No new gate, marker, actual output, trust, configuration or public envelope is supplied. Fresh settings/geometry and any forensic prior require separate root review and authorization.

Local render/check commands:

```sh
python3.10 -B docs/协作开发/主框架/证据/M6/B4-live-prep-014/local_operator.py
python3.10 -B docs/协作开发/主框架/证据/M6/B4-live-prep-014/orchestrator.py local-plan
python3.10 -B docs/协作开发/主框架/证据/M6/independent/B4-capture-wait-014017/validate_local.py
```

See `../independent/B4-capture-wait-014017/` for copied inputs, exact nonalias delta, all 446 inherited test methods/assertions, focused simulated timings, raw local attempts and fresh source8/source30 freezes. No hardware or field acceptance is claimed.
