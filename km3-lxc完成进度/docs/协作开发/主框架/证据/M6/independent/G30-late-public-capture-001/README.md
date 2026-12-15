# G30 late public capture 001 — local preparation only

This helper diagnoses the current viewport and verifies an already-generated public signature, including an expired command. It never signs, sends, bridges, shares, scrolls, navigates, edits, invokes SSH/SQL, or changes process lifecycle. Historical signature validity does not establish command freshness, bridge execution, server post-sign counters, or field acceptance. The failed 013 actual directory is immutable.

Default CLI (exit 0, no device calls):

```sh
python3 -B docs/协作开发/主框架/证据/M6/independent/G30-late-public-capture-001/capture.py
# CLOSED_LOCAL_ONLY_NO_AUTHORIZATION
```

Only after root review, root may issue a fresh external gate and use this CLI once:

```sh
python3 -B docs/协作开发/主框架/证据/M6/independent/G30-late-public-capture-001/capture.py --root-gate /absolute/path/to/root-issued-gate.json
```

No real gate or consumed marker has been created by this local work. The exact gate keys are:

- `schema`: `km3-g30-late-public-capture-root-v1`
- `issued_utc`: UTC ISO timestamp, checked before every call and before successful persistence; age 0–180 seconds
- `root_confirmed`: Boolean true
- `source_sha256`: exact eight-entry map returned by `capture.pins()`
- `helper_sha256`: SHA256 of `capture.py` (below)
- `proof_sha256`: exact five-entry map returned by `capture.proofs()`; includes the root failure review, immutable UI commands/receipt, executor command, and pinned 002 diagnostic dependency
- `limits`: exact `capture.LIMITS`: adb 4, all input/scroll/back/nav/edit/sign/send/ssh/sql/lifecycle budgets 0
- `exclusive_actors`: `PROCEDURAL_ROOT_COORDINATION_ALL_EXTERNAL_ACTORS_CLOSED`
- `output_name`: fresh `actual-` name matching `[A-Za-z0-9-]{1,70}` after the prefix

Root must coordinate external actors. Existing ADB listener, original phase lock inode and nonblocking flock, global hold absence, source8, helper, dependency, proof bindings, unchanged gate bytes, bounded gate age, exact call order, and a one-time exclusive `consumed.json` are preserved. The helper creates no listener or lock. It reuses pinned 002's `Guard.call` and `xml_facts`, with small fixed-label additions. All paths point to 013 source and this new independent evidence directory.

At most four calls, XML first:

1. `shell -tt uiautomator dump /dev/tty`; stop immediately on password or foreign sensitive UI before any later call or geometry facts.
2. `shell pidof com.km3.console`; exact PID 22806.
3. `shell dumpsys activity activities`; exact unique MainActivity foreground.
4. `shell dumpsys input_method`; original bounded metadata reader; unique known fields, display 0 and known pinyin IME. The visibility authority is `mInputShown=false`; `mIsInputViewShown` is strictly parsed as either Boolean and preserved in metadata, including the observed sticky true state.

Only after all four checks, fresh header and original normal-frame predicate pass does the original 013 `ui.extract_envelope` extract one complete App command JSON from that same first XML. Original `public_protocol.source(raw, plan formal SPKI)` performs strict schema/identity/P256 validation. Additional timeout requirement is exactly 30000 ms; original validation requires `thruster.set_output`, `target_id=thruster.left`, and string `output_percent=0`. Missing, ambiguous, malformed or invalid exports stop with fixed codes. The original XML is never saved or hashed.

Successful output contains `validated-public-envelope.json`, `public-spki.der`, `diagnostic.json`, and fixed command receipt `commands.json`. Verification includes exact envelope SHA256, command UUID, sequence, signed timestamp, expiry, actual UTC measurement, and whether expired. It explicitly says `NOT_FOR_BRIDGE`, `sign_freshness_claim=false`, and server post-sign state `UNMEASURED`. No transport packet is constructed. Failure saves only diagnostic and command receipts; it never persists unvalidated JSON or arbitrary exception strings.

Geometry contains fixed categories, bounds, booleans/enums and class categories only. Fixed categories also include climb command/parameter, up/down, public-share, and raw-status label; unknown text/classes, raw XML/dumpsys and hashes of unknown values are discarded. No geometry is relabeled as a fresh settings measurement.

Local validation:

```sh
python3 -B -m unittest discover -s docs/协作开发/主框架/证据/M6/independent/G30-late-public-capture-001 -p 'test_capture.py' -v
```

Result: exit 0, 35 tests, OK. All original 34 test methods and assertions are unchanged; the added test verifies a real historical P256 signature with manager hidden / internal shown, retaining both strictly parsed flags. Raw output: `local-tests.txt`. The public verification tests use real P256 with a synthetic public key passed as the original source verifier's explicit expected identity. UI frame/header predicates in these small unit fixtures are mocked and labelled as such; runtime uses the unchanged frozen 013 predicates. Original accepted P256/framework test files are unchanged and were not rerun. These tests establish local behavior only; no actual device/network action has occurred.

Frozen review values:

- helper SHA256: `0352e2efb0fd8a2baaa5c4d4d38a5c22efeb0707ecc9c5c3dc7f721feb6b02d1`
- tests SHA256: `947a22299ccf86668734be5089cda66a1223fe8e4e0ddd3167662942de69878c`
- raw tests SHA256: `5d944eafdb95fe8ddc1eb033cd9d0c5005369bc05c0f8f691ccf6427daaebd56`
- source8 manifest SHA256: `2a3f7042e544064360756a7cadb4aeb816491d44fd493c0bdad9da40416ac16e`
- 002 dependency SHA256: `d66da7d0dc1904b96779be3c795190f92d9559f558ce26ddd3a75388aba40cbf`

Cleanup: temporary unittest directories removed; no bytecode, actual output directory, gate, consumed marker, device/network calls, commits, or pushes. Only this new independent directory was written. The four pre-review files are retained byte-exact under `revision001-before-IME-visibility-review/`, with their SHA256 manifest. Stop here for root review.
