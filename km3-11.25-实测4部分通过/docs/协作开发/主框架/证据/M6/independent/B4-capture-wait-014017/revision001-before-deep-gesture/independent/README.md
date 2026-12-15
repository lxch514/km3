# B4 capture UI wait 014/017 — CLOSED local only

This pair addresses the measured 013 five-second Android XML deadline failure with a minimal fixed six-second actual UI wait. It does not claim that six seconds will succeed on hardware. Accepted 013/015 source and root review/failure proofs are pinned in `copy-ledger.json`; no old consumed attempt is retried or changed.

The original low-level capture API gains keyword-only `capture_seconds=5`, exact integer domain `{5,6}`. The default keeps the 446 inherited methods and assertions unchanged under declared stage/module/schema aliases. `execute_once` also retains default5 for legacy direct fixtures and explicitly forwards its keyword. The actual 014 main call is a source-bound literal6. The actual 017 operator call is literal6, with the exact root-bound constraint budget6. No test adapters were changed. No new root payload field is needed: source hashes bind the fixed algorithm, and 017 already binds its exact budget constraints.

There are still one pre-sign tree, the same ready check, one sign tap, then at most two post-sign trees and one verified body swipe. Both post-sign XML calls and the swipe share one deadline starting after the sign tap. The first post-sign tree is always inspected. No blind gesture, reorder, TTL extension, re-sign, retry or recapture loop exists. Capture requires remaining >=24000000 us, bridge rechecks >=24000000 us immediately before SSH, and native consume requires >=23000000 us. At a full six-second UI wait the capture can legitimately fail its unchanged minimum; it must not send.

`verify_lineage.py` reverses only the enumerated parameter/deadline/metadata/callsite/constraint edits and requires all other files equal to the accepted old bytes after declared aliases. It independently compares all inherited test ASTs and counts their method/assertion/subtest nodes. All native core three remain exact alias-only from accepted015. Original source77 and Android bindings are unchanged.

Local command:

```sh
python3.10 -B docs/协作开发/主框架/证据/M6/independent/B4-capture-wait-014017/validate_local.py
```

Every run is retained as `validation-attempt-NNN.json` with real argv, raw stdout/stderr, rc and counts. Attempt001 ran all 446 inherited tests successfully; one new test incorrectly expected arbitrary extra static text to fail the existing ready predicate (2 assertions failed). This fixture was corrected to the actual unchanged unknown-old-public-export guard. No production guard was modified in response. Later attempts remain separate.

The focused fake Android replay uses first post-sign XML 2.945 s, one swipe 0.2 s, and second XML 2.6 s: default5 times out with 1.855 s left for the second XML; explicit6 completes at 5.745 s with the same trees/gesture. This is a deterministic local test, not a measurement of hardware. Other focused tests cover exact-int rejection before UI/tap, shared exhaustion/no third XML, truthful metadata, password/header/PID and unknown-old-export checks, exact 24-second bridge/capture boundaries, 23-second native boundaries, literal actual callsites/root source and budget binding, and real mocked 017 pipeline selecting6 with no native consume after insufficient capture margin.

All actual paths stay CLOSED. Only new operational modules/tests/fixtures/manifests and this local evidence are created. No gates, actual outputs, consumed markers, known hosts, trust, config, original Android/native production source, device/network/hardware, sudo, commit or push actions form part of this work. Local test fixtures clean themselves; raw failed validation attempts are intentionally retained.

Boundary correction: initial AGENTS discovery ran `rg --files -g 'AGENTS.md' -g '!harness/**' /opt 2>/dev/null | head -30` from `/home/zakiu/km3` and returned zero output. This broad `/opt` filename discovery violated the exact-scope/no-traversal boundary. No harness content read is observed, but traversal scope is unverified; the exclusion glob is not proof of no traversal. Broad discovery stopped. Subsequent work used explicit named M6 operational/evidence paths; details are retained in `boundary-incident.json`.
