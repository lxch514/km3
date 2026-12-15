# B4 missing negatives 016 — CLOSED / local only

016 is a fixed experiment for the two missing cases only: `simulated-rewrite` then `naturally-expired`. Actual execution is CLOSED. This delivery creates no gate, consumed marker, host pin, signing action or remote output. It does not authorize any device/network action.

The immutable015 source8 freeze is `91d07316c299cd6f3826a42330c1cdece5080be55f570f85a592b599166387fe`. Its actual `operator-execute-once-001-ui/ssh.stdout.raw` records the first three cases completing, followed by `TTL exhausted before connect; no retry/resign` before simulated-rewrite. 016 does not retry015 or repeat its positive command.

Only the eight files returned by015 `local_operator.sources()` were cloned. The codec `public_protocol.py` and `preflight_probe.py` are byte-identical; `public_ui.py` only changes its isolated protocol import alias. `runner.build_packet` derives exactly the original `p.cases(envelope)[3:]`; board `packet_checks` re-derives and compares those exact two objects including names, commands, errors, frame sequences, bytes and hashes. No cryptographic or protocol algorithm changed. Expiry and positive semantics use names/explicit `False`, never the new list index. The bridge has no positive send/wait branch.

Every case has a separate three-row BEFORE observer process and three-row AFTER observer process: four processes, twelve fresh increasing sequence samples. Original strict observer argv/rc/bounds, epoch/device binding, freshness, clock order, monotonic counters, stable windows and cross-case anchor remain. Both cases require all submit/dispatch/stop deltas zero, strict negative ACK errors `EUNAUTHORIZED` then `ECOMMAND_TIMEOUT`, socket close, and exactly ordered online/offline cleanup. Nonzero stable baseline counters (including1/1/2) are valid; this does not waive the zero-delta contract.

Original signed TTL30000ms, capture/build and immediate bridge margin24s, before-connect margin3.5s, before-send margin3s and total receive budget3s remain. Natural expiry waits the ORIGINAL signed deadline plus original0.1s; no timestamp, sequence, signature or deadline is changed. Date read, exact prior-envelope verification, single sign, G30 clock bounds, DEEP and shared six-second actual capture path remain unchanged. Gates explicitly pin the two-negative scope and send/sample limits, use unique016 schemas and markers, and retain root source/input/hold/once guards.

Local validation:

```sh
python3.10 -B docs/协作开发/主框架/证据/M6/independent/B4-missing-cases-016/validate_local.py
```

Latest recorded `validation-attempt-004.json`: rc0 for three CLOSED entry points, 17 new fixed-profile tests and26 borrowed-clock/hotpath tests (25 unchanged015 clock assertion methods plus one016 hotpath test), total43. Raw command stdout/stderr and failed attempt001 are retained in the independent directory. The first attempt failed in a test-only `sys.modules` restoration that unloaded lazy cryptography enums; the corrected fixture preserves lazy imports. No operational guard was changed to repair it. Attempts002/003/004 passed their then-current17/42/43 tests.

The old520 suite remains intact in015/018 and is not copied into016. Its recorded successful evidence is `../independent/B4-clock-boundary-015018/validation-attempt-004.json` (485 inherited +35 clock =520); this delivery verifies exact old file bytes rather than rerunning520. The original rerun command, when needed, is:

```sh
python3.10 -B docs/协作开发/主框架/证据/M6/independent/B4-clock-boundary-015018/validate_local.py
```

Native018 stays unchanged. Its `proof_path` permits its own stage, and `check_outer.previous_public` takes root-bound UUID/sequence/timestamp/hash values. A later root-approved exact016 prior may be copied under018's own root-proof path and bound through those dynamic values; no copy, prior substitution, native capture or native clone is performed here. Its existing frozen015 capture dependency remains untouched.

Review artifacts: `../independent/B4-missing-cases-016/copy-ledger.json`, `operational.diff`, `exact-delta.json`, `integrity-report.json`, and this stage's `source-freeze.json`. Local mocks and cryptographic checks do not establish board acceptance, actual server rewrite, B/C routing or physical fiber behavior. STOP ready for root review; actual remains CLOSED.
