# Independent G30 sign-ready finalizer

Default is CLOSED, with zero external calls. This directory is a small continuation of the actual 012 32-scroll budget stop. It imports unchanged frozen 012 modules; it neither clones nor recompiles tools. It does not perform a new eight-field scan. Historical before is from 009 via the pinned prior-Save proof; measured after is from actual 012. Measurement time remains **2026-11-08T22:03:20.168609Z**, expires **2026-11-08T22:18:20.168609Z**. Expiry stops execution and cannot be refreshed by this helper.

Authorized future invocation, only after independent root review and root-authored gate:

```sh
python3 -B docs/协作开发/主框架/证据/M6/independent/G30-sign-ready-finalize-001/finalize.py --root-gate /absolute/path/to/root-authored-gate.json
```

No gate is created here. The gate must have exactly these keys and values:

- `schema`: `km3-g30-sign-ready-finalize-root-v1`
- `issued_utc`: root's actual current UTC timestamp, at most 180 seconds old
- `root_confirmed`: boolean `true`
- `source_sha256`: exact eight-entry `source_sha256` from frozen 012 `source-freeze.json`
- `helper_sha256`: SHA256 of this directory's exact `finalize.py` bytes
- `input_sha256`: object with `root_actual_review` = `59515be25e76d88936e3b1a5923fdc2c2b6204356a0a654c426f8a05ab7e3536`, `prior_save_proof` = `c59abfe41a1ffc754d55484ea7dcf30c7beec049e85b5bb89e11361b5176dbc4`, `source_freeze` = `d253cff6a39ca2cda7c32e15a606e36cc9a242740f321a3e6f6086cbf5dd0d40`
- `limits`: exact integer object `{"scrolls":4,"nav":0,"about":0,"save":0,"sign":0,"send":0,"ssh":0,"lifecycle":0,"adb":80}`
- `exclusive_actors`: `PROCEDURAL_ROOT_COORDINATION_ALL_EXTERNAL_ACTORS_CLOSED` (root coordination assertion, not a probe)
- `output_name`: unique direct child name beginning `actual-`, otherwise ASCII/alphanumeric or hyphen, less than 80 characters

Gate, source eight, helper bytes, pinned proofs and actual evidence bytes, hold, shared lock identity, 15-minute measurement age, and 180-second gate age are rechecked before every ADB call. ADB uses original 012 identity/PID/APK/policy/password/frame checks. Original 012 `Preparation.align_debug_group`, `debug_group`, `replace`, guarded one-Back IME dismissal and `ready` remain unchanged. Strict navigation validation is enabled. No Settings/About/navigation/Save/Sign/send/SSH/lifecycle actions are invoked. Alignment allows at most four original bounded gestures; no new gesture algorithm is introduced. Any failure stops later ADB, without cleanup calls or retry.

Before any ADB, execution acquires original shared `phase.lock`, checks hold, exclusively creates this directory's `consumed.json` once, and exclusively creates the new output directory. A failed attempt remains consumed. Success writes `sign-geometry.json`, exact six-key `settings-receipt.json`, and truthful continuation provenance. Witness receipt SHA is attached only after original full readiness passes. Root may separately copy accepted outputs into 012 for its `path_under` rule; this helper never copies them. No new eight-field scan is claimed. Sign and send remain zero. Further 012/014 execute work still requires its own independent fresh gates/probes.

Only fixed allowlisted frozen-UI metadata, argv and return codes are persisted. Raw XML, unknown text values or their hashes, subprocess raw output, and exception text are not persisted. Output readiness requires unexpired original settings evidence; failure evidence retains its old measurement timestamp.

Local verification:

```sh
python3 -B -m unittest discover -s docs/协作开发/主框架/证据/M6/independent/G30-sign-ready-finalize-001 -p 'test_finalize.py' -v
python3 -B docs/协作开发/主框架/证据/M6/independent/G30-sign-ready-finalize-001/finalize.py
```

18 tests passed, exit 0. The synthetic continuation uses actual latest metadata as a fixed input, plus explicitly synthetic clipped-parent extent and measured-style 16-pixel motion for an original 32-pixel gesture. This is local model evidence, not new device geometry. Initial test execution exposed float-formatted synthetic bounds; the fixture now coerces simulated offsets to integers. That initial run was exit 1 (2 failures, 2 errors); helper behavior was unchanged by the fixture correction. No full 429-test rerun was needed; frozen source eight remain byte-identical. No actual gate, consumed marker, output attempt, ADB/SSH/network call, deployment, harness traversal, commit or push was created by development.
