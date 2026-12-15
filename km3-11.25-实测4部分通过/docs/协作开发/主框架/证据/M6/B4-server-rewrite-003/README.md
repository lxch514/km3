# B4 actual server rewrite 003: preparation only

All actual ADB, SSH, database, network, signing and service actions remain **CLOSED**. This delivery contains an executable future algorithm behind `--execute` and an independent short root gate; it has only been exercised with local mocks. No actual G30 packet has been collected for this experiment. No production source, board/VPS file or service was changed. No commit.

Architecture and evidence limits are in [SOURCE-PLAN.md](SOURCE-PLAN.md). The independent five-scenario B4 bridge is a different experiment. Never reuse its packet, sequence or command ID here.

## Local entry points

Run from `/home/zakiu/km3`:

```sh
python3 -B docs/协作开发/主框架/证据/M6/B4-server-rewrite-003/test_local.py
python3 -B docs/协作开发/主框架/证据/M6/B4-server-rewrite-003/orchestrator.py hashes
```

`templates --output <new-directory-inside-this-folder>` creates explicitly CLOSED site/gate examples. They contain placeholders and false conditions; they are not approvals. `preflight` and `run` default to rendering disabled remote source. An approved gate alone does not enable a rendered dry-run program. Direct `remote_runtime.py` invocation refuses.

## Future root execution contract

This is documentation of a future reviewed gate, **not current authorization**. The root session supplies a receipt after C6 restoration, not this worker. No model round trip belongs between signing and consumption.

1. Root reviews exact tool/production source hashes, runtime identities, C6 restoration, the two software mocks, `SYNC=false`, zero CAN TX, no in-flight command and KM2 no-interference scope. Populate the site schema from `templates`: exact selected systemd properties, FragmentPath file hashes, PID start ticks and ELF hashes; fresh RT epoch; original core/release/config/trust; exact server PID start/ELF/config and source provenance; current DB total with pending zero. Fields containing token, private key, credentials, command line or environment are not accepted. Unit content is hashed, never printed. Root source provenance is an attestation and must be independently established; an ELF hash does not by itself prove source.
2. Root creates a separate event UUID4 gate, source/site/known_hosts hashes, at most 90 seconds validity, all four operation scopes and one preflight scope, one experiment, minimum new sequence and excluded prior command IDs. `approved=true` must come from that independent review. Gate files are authorization records, not cryptographic proof. Future public input is explicitly constrained to the pinned formal key, this device, new UUID7/sequence, thruster.left and string zero. The production input key pin cannot accept test ephemeral keys.
3. Run **one** preflight before signing:

```sh
python3 -B docs/协作开发/主框架/证据/M6/B4-server-rewrite-003/orchestrator.py preflight \
  --site-receipt ROOT_FRESH_SITE --gate ROOT_EVENT_GATE --known-hosts ROOT_PINNED_KNOWN_HOSTS \
  --output docs/协作开发/主框架/证据/M6/B4-server-rewrite-003/NEW_PREFLIGHT --execute
```

This uses fixed board and VPS root SSH targets, `ssh -F /dev/null`, strict known_hosts, no connection retries/multiplexing, fixed remote `timeout 38s python3 -` and local 43s bound. It checks original units/ELFs/config/trust/current symlink, free memory >=300 MiB, exact software mock shape, zero CAN TX and collects three installed observer samples. VPS preflight checks fixed host/ELF/config/peer UID and exact baseline. It does not sign, submit, mutate SQL or restart a unit. Its local O_EXCL marker makes this event's preflight once-only.

4. Immediately collect a **different new** formal G30 sign-only public envelope using the separate `B4-live-prep-002` public-UI API. That worker owns the UI. Set the public timeout to 30000 ms under its independently reviewed settings contract, then restore it under the same contract afterward. Do not App-send the command. Public API output is `public-envelope.json` (original UTF-8 bytes), `public-spki.der` and its verification receipt. A prior visible export requires the separate exporter's explicit prior-public-envelope hash gate; this consumer does not authorize clearing or replacing UI content. It never handles the TEE private key, App private data or any device identity key.
5. Within 20 seconds of the completed preflight, invoke consumer directly from the approved UI caller, with no model round trip:

```sh
python3 -B docs/协作开发/主框架/证据/M6/B4-server-rewrite-003/orchestrator.py run \
  --site-receipt ROOT_FRESH_SITE --gate ROOT_EVENT_GATE --known-hosts ROOT_PINNED_KNOWN_HOSTS \
  --preflight docs/协作开发/主框架/证据/M6/B4-server-rewrite-003/NEW_PREFLIGHT/result.json \
  --envelope NEW_PUBLIC_CAPTURE/public-envelope.json --spki NEW_PUBLIC_CAPTURE/public-spki.der \
  --output docs/协作开发/主框架/证据/M6/B4-server-rewrite-003/NEW_RUN --execute
```

`orchestrator.main(argv)` provides the same import API. The UI caller can call it synchronously after `capture_public_once`; its own capture gate and once marker remain mandatory. This tool verifies formal P256 twice (pure Python arithmetic and independent cryptography), exact eleven-field payload/nine signed fields, fresh new UUID7/sequence and >=23 seconds of signed lifetime. It changes only the single literal output string token from `"0"` to `"0.0"`, leaving all other UTF-8 bytes and signature unchanged, and requires both altered verifications to fail. Duplicate JSON keys, wrong target, extra fields, non-string params/seq, numeric substitutions, wrong algorithm/key and insufficient TTL refuse before mutation.

Then one durable local consume marker precedes the fixed VPS transaction: baseline/pending/device-online checks, original single-row insertion (`user_id NULL`, `queued`, `attempts=0`), exact original byte readback, single-column rewrite, altered byte readback and public audit; COMMIT once. PostgreSQL uses fixed local socket peer role/database `km3`, statement timeout 1200 ms and lock timeout 500 ms. It accepts no SQL or shell input. SQL demands >=16 seconds remaining. The signed deadline remains original `ts + timeout_ms` at microsecond precision.

The board guard is rechecked, including memory and every unchanged unit identity, then the sole `systemctl restart km3-core.service` demands >=10 seconds remaining. No configuration, release, trust, unit, RT/video/CAN/KM2 or VPS service change occurs. The existing unmodified core performs its own Ed25519 authentication. There is no old B5 nonce tool, custom auth construction or time parser repair. If the sole restart fails, the finally block checks core active and may make one bounded `start` of the exact original core unit only while original source hashes still match and memory is >=300 MiB. Recovery is recorded; recovery never turns the experiment into a pass.

Fixed read-only SQL queries only this command's row/attempts and the relevant new device-auth/audit entries, at most six bounded local reads in one SSH call. Then a separate board final observer runs **after** the persisted rejection ACK, verifies stable RT/core identities and takes three passive samples. Zero submit/dispatch/stop deltas are required conservatively. Normal core lifecycle stop behavior, if any, is an unresolved field constraint; a stop-count change currently causes refusal and must not be reclassified silently.

## Accepted evidence and failure behavior

Every remote operation saves exact stdin source/hash, transport argv, UTC, rc/stdout/stderr, template and payload provenance; each fixed remote child logs its own UTC/rc/stdout/stderr and SQL stdin hash. DB original and changed UTF-8 bytes are returned as base64, alongside original/changed public SHA256. Successful acceptance needs: one source UUID attempt; accepted=false and `EUNAUTHORIZED`; server failed row with attempts=1; no RESULT; exactly one fresh native device authentication; no other queued row or changed row count; same RT epoch; all six counters samples unchanged. Wrong ACK/code, timeout, connection failure or identity change is a failure, never a substituted expected result.

Payload evidence is explicitly **equivalent evidence**, not a wire capture: exact stored signed_envelope + independently established deployed server ELF/source + the native source-bound authenticated-device attempt/ACK. Field14 observations use the fixed installed observer getter/source chain, not raw IPC wire-presence capture. Static chain: proto `State.driver_dispatch_count=14` → original runtime getter → fixed observer binary; this new rejected request should not increment it.

There is no distributed ACID transaction across VPS commit and board restart. A timeout can leave an unknown committed row or a successful remote restart without returned evidence. Once any marker is consumed, **do not retry, reconnect, resign, restart again or delete the row/audit**. A committed row cannot be rolled back out of the device. Failed/partial output is retained for root's exact read-only diagnosis. Never erase once markers to reuse the event. Actual rows, markers and audits have not been created in this preparation.

## Local verification and cleanup

`validation.txt` records the local command, source hashes, UTC, rc and raw 14-test output. Tests cover exact byte rewrite, independent public verification, formal-key pin, strict schema/TTL/duplicate rejection, source/gate/site binding, future RT epoch, observer invariants, fixed SQL, direct/dry-run closed gates, one mock full flow, no writes on stale preflight or short TTL, durable replay refusal, one core recovery and low-memory stop. All SSH/DB/service operations are mocked; the only private test key exists in local process memory and is never saved. Fixture output directories and test markers are removed. No pycache is generated (`python3 -B`).

Remaining field limits: C6-restored fresh root receipt, actual distinct sign-only public packet, approved source provenance and short gate, real authentication/ACK/counters, and actual service restoration evidence all remain pending. Timing budgets are conservative refusal conditions, not a claim that site latency will fit. Model/effort and last input-token runtime metadata were not exposed to this worker and remain unknown. No recursive delegation.
