# native018 local readiness

Status: local source compatible; future actual execution CLOSED. No actual gate issued, no remote/device/SQL/lifecycle calls, no consumed markers created by this task.

Local verification: `python3 -B /home/zakiu/km3/docs/协作开发/主框架/证据/M6/B4-server-rewrite-018/local_operator.py` returned rc=0 and `CLOSED_LOCAL_SOURCE_ONLY`; all 30 source entries equal frozen native018. Both source-freeze hashes and six supplied static proof/pin artifacts match their given SHA256. Original settings receipt bytes also match a21886d1d4ade8efcea3ad55e2b665b057283288a58e934ee3b3ae019f82c0fc. Raw stdout/stderr and measured checks are retained alongside this file. Root's existing 520-test acceptance was read; this task did not rerun those tests.

`future-argv-NOT-AUTHORIZED.json` contains the full future operator argv with unresolved fields clearly marked. It is a data template only. The operator requires actual output as a new direct child of native018, rather than this independent readiness directory. `actual-once-001` is a proposed future path, subject to root's exact output selection and absence check.

Minimal inputs still required from root:

1. Accepted actual016 result and exact prior public-envelope canonical absolute path + SHA256; its command_id, command_seq and ts populate previous_public. Existing check_outer dynamically accepts these fields, so no native clone or source change is needed. New min_command_seq must exceed that prior, and excluded_command_ids must include all used IDs and the original OLD_COMMAND.
2. Newly measured and independently accepted geometry005 exact path + SHA256, with the original settings receipt witness; it does not exist yet and was not read. Helper local acceptance alone is not actual geometry acceptance.
3. Fresh native018 outer gate exact canonical path + raw SHA256, explicitly approving sources()/all eight input hashes, one unique UUID4 event, exact CONSTRAINTS/PUBLIC and algorithm, known-host pins, prior metadata, sequence floor and exclusions; window <=360s. No gate is created here.
4. Root exact future output selection, and verification that it plus operator/sign/native one-use markers are absent. Existing native018 operator-consumed/sign-consumed were absent at local check time. Any already consumed/partial actual run forbids retry or marker cleanup.

Root readiness checklist before dispatch:

- Actual016 completed and independently accepted; no in-flight command. No reuse of earlier015 partial as if complete. Fresh original G30 ready page includes exact prior envelope; original PID/APKs/formal trusted key remain pinned.
- Settings receipt freshness is rechecked from original measurement 2026-11-09T00:31:35.039919Z; expires 00:46:35.039919Z. Never restamp. If expired, separate authorized fresh settings/preparation is required before a gate.
- Native018 operator itself performs one board and one VPS measured collection and observer window under the shared existing phase.lock, verifies hold absent, source/input bytes unchanged, fixed release/config/trust, software mocks only and sync false, CAN TX/raw BCM zero, coherent NTP/IPC epoch, no inflight/pending, >=300MiB memory, stable native server ELF/unit and all board runtime units. Do not reset RT to obtain a baseline. Historical PIDs/counters are context only; fresh collectors decide.
- Same original RT epoch must persist across the operation; RT/video/VPS stay active and unchanged. No app sends, settings writes, bridge calls, reconnects or retries. B5 nonce helper remains provider-blocked, untouched. Fiber A remains deferred.
- Exactly one G30 DATE read before one sign-only tap, G30_READ_BEFORE_TAP_V1, mandatory verified actual016 prior, fresh UUID7/newer seq/ts; TTL30000, capture6/2trees/1DEEP, capture/build>=24s remaining, native consume>=23s. No model round trip between signing and consume.
- Exactly one SQL transaction inserts original queued user_id NULL attempts0; updates ONLY signed_envelope params output_percent string 0 -> 0.0; command_data preserves original and one rewrite audit is retained. Exactly one original-core restart permits native Ed25519 authentication then PendingCommands delivery.
- Acceptance requires one native source-bound attempt, ACK accepted=false EUNAUTHORIZED, terminal failed, no RESULT, no pending/other-row change, one fresh device_authenticated plus one rewrite audit, same RT epoch and IPC submit/dispatch/stop delta0. This is equivalent database/source/authentication evidence, not a wire capture.
- Any password/foreign-sensitive UI appearance stops all later calls including cleanup. Failures retain raw evidence, markers, row/audit; no retry. Core recovery start is only the explicitly bounded original-core recovery allowed by the exact gate; settings restoration needs its separate gate.

Cleanup: no transient test files were created; only this assigned readiness directory was created and retained. No product source, old source, lifecycle, marker, trust/config or hardware changes. Runtime model/effort and last_token_usage.input_tokens are unavailable and recorded unknown; delegator estimate 65K is not actual usage.
