# G30 PUBLIC + clock diagnostic 001

STOP_LOCAL_READY — closed local preparation only. No root gate, consumed marker or actual output has been created. Actual ADB/SSH/network/device calls: 0. The parent/root owns review and any later once-only execution.

This helper freezes source8 from B4-live-prep-014 (manifest SHA256 956f139ae5597cd0770a2dfa28e82925ca34013dfcd2d64e41cbdf9fea08c4c6), the accepted sign014 failure proof, three exact actual014 command/receipt/executor proofs, the original late-PUBLIC helper, and the 002 sanitizer. No old files were edited. Old PUBLIC seq6 / UUID / envelope SHA are comparison metadata supplied by root; no old envelope is read or treated as a new observation.

## Read-only call boundary

Exactly these possible ADB calls, in order, at most once each:

1. `shell -tt uiautomator dump /dev/tty`
2. `shell pidof com.km3.console`
3. `shell dumpsys activity activities`
4. `shell dumpsys input_method`
5. `shell date +%s%N`

The first XML uses the original014 real fresh header and normal frame predicates plus 002's password/foreign-sensitive inspection across all packages. Any failure stops later calls immediately. PID must be 22806; foreground must be the unique MainActivity. IME metadata must have four unique known fields: known-pinyin, display0, manager mInputShown=false and a valid boolean mIsInputViewShown (either boolean allowed). There are no inputs, navigation, signing, sending, SSH, SQL or lifecycle actions and no fallback commands. Unknown XML and dumpsys text is discarded, never saved or hashed. Two exact source feedback strings produce booleans only; these do not diagnose a signing or Keystore root cause.

The fifth call occurs only after all UI guards pass, before PUBLIC extraction/validation. Thus absent/invalid PUBLIC may still retain a clock record. Android output must be a canonical decimal epoch nanoseconds value (optional single newline), within [2000-01-01,2100-01-01). Unsupported `%N`, seconds-only and arbitrary outputs stop without fallback or raw persistence. Host wall and monotonic brackets are decimal strings. Offset bounds are Android minus host: [Android-host_after, Android-host_before]. Neither clock is assumed correct. Wall elapsed time diverging from monotonic elapsed by more than 100ms + 0.1% elapsed, or reversing, stops with HOST_WALL_STEP_STOP and null offset bounds. This threshold cannot detect smaller clock corrections.

PUBLIC comes only from the original014 single complete command JSON text-node extractor, then original014 p.source verifies formal identity, real P256 DER signature, exact thruster.left / output_percent string0 and timeout30000. Expired signatures may be verified for history. All successful outputs remain NOT_FOR_BRIDGE, with no TTL refresh or sign freshness claim. Expiry comparison is explicitly against host measurement time, whose correctness is not assumed. History UUID/seq/hash comparisons are metadata only, not proof of a new signature or clock correctness.

## Execution protection

No-argument invocation prints CLOSED_LOCAL_ONLY_NO_AUTHORIZATION and exits0. This helper never generates a gate. A future root gate must have the exact schema `km3-g30-public-clock-diagnostic-root-v1`, UTC issue time no more than180s old, root_confirmed=true, exact source/helper/proof SHA bindings, exact LIMITS, procedural exclusive-actors assertion and a unique actual-* output name. Gate/source/helper/proof/hold/lock checks run before every ADB call. The existing 127.0.0.1:5037 listener is required; the helper does not start it. The original phase-lock inode and flock, exclusive consumed marker and stop latch are retained. A failed or consumed run is not retried. No authorization or gate template is supplied here.

Only validated PUBLIC and its public SPKI may be saved, along with sanitized diagnostic.json and fixed commands.json. Failed PUBLIC validation saves no PUBLIC/SPKI. Failed outputs and consumed markers must be retained for root review; do not delete/reset them to retry. Source or proof drift requires a fresh root review, not weaker guards.

## Local verification

`python3 -B docs/协作开发/主框架/证据/M6/independent/G30-public-clock-diagnostic-001/test_diagnostic.py`

Exit0; 53 tests passed. Real014 header/frame/extractor/IME predicates and real P256 checks with ephemeral fixture keys; all device IO is mocked. Coverage includes password-first/foreign-first stop, no node fallback, absent/invalid PUBLIC still retaining clock, exact timeout/zero/formal-key checks, clock parsing/range/unsupported/step/bounds, fifth-only order/no sixth call, source/proof/helper/gate/hold/lock/once/listener/latch, and sanitized persistence. Ephemeral fixture keys do not replace the actual formal identity requirement. Local temporary fixtures self-cleaned. Logs run001/run002/run003 are retained, including intermediate successful runs; there were no failed test runs.

`python3 -B docs/协作开发/主框架/证据/M6/independent/G30-public-clock-diagnostic-001/diagnostic.py`

Exit0; CLOSED_LOCAL_ONLY_NO_AUTHORIZATION. No hardware acceptance was performed. Post-sign board/server state remains UNMEASURED.

Routing record: parent requested laborer / GPT-6.1 Sol / medium; runtime resolved model/effort metadata unavailable. Latest actual last_token_usage.input_tokens unavailable; inherited parent conservative estimate42K (unknown actual) is below240K. No delegation performed by this worker.
