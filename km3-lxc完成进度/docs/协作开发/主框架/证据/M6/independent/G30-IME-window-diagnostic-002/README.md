# G30 readonly IME/window diagnostic 002

Default is CLOSED and makes zero external calls. This diagnostic is separate from all operational preparation/sign guards. It does not reuse the expired settings measurement, edit any original source, or authorize any action from diagnostic geometry.

Future root-reviewed invocation:

```sh
python3 -B docs/协作开发/主框架/证据/M6/independent/G30-IME-window-diagnostic-002/diagnostic.py --root-gate /absolute/path/to/root-authored-gate.json
```

The helper never authors a root gate. Exact gate keys:

- `schema`: `km3-g30-ime-window-diagnostic-root-v1`
- `issued_utc`: actual root-issued UTC timestamp, at most 180 seconds old
- `root_confirmed`: boolean `true`
- `source_sha256`: exact eight-entry `source_sha256` from frozen 012 `source-freeze.json`
- `helper_sha256`: SHA256 of this directory's exact `diagnostic.py`
- `proof_sha256`: `{"commands":"c79a8e5251694f2a1c86144a8dac4af2d1db52733bd7941149f3d51877234266","receipt":"1d599e7dec5227a82d9860c27f280ac42d4a9ffceda1d9f70a39fbdce36b9e98","executor":"162fafa7f12ecb5d09899c3680055df644571086fd0a67229d4ef730028996ef"}`
- `limits`: exact integer object `{"adb":4,"input":0,"scroll":0,"back":0,"nav":0,"edit":0,"sign":0,"send":0,"ssh":0,"sql":0,"lifecycle":0}`
- `exclusive_actors`: `PROCEDURAL_ROOT_COORDINATION_ALL_EXTERNAL_ACTORS_CLOSED` (procedural assertion, not an external-actor probe)
- `output_name`: unique direct child matching `actual-[A-Za-z0-9-]{1,70}`

Proof paths are fixed to `G30-sign-ready-finalize-001/actual-once-001/{commands,receipt}.json` and its `executor-command001.json`. Every call rechecks exact root gate bytes and age, source eight, helper, proof hashes, hold, shared phase-lock identity, and existing ADB listener. The helper uses original plan's exact ADB prefix. It acquires original shared lock, exclusively creates its own consumed marker and new output directory before any ADB. Attempts are never retried.

The only allowed call sequence, at most four:

1. `shell -tt uiautomator dump /dev/tty`: memory-only XML. Before any geometry/fact export or later call, scan all packages for `password=true`. Password stops immediately. Unknown foreign UI containing text/content description/input also stops immediately. There is no claim that a password was seen in the earlier failed finalizer.
2. `shell pidof com.km3.console`: exact PID 22806.
3. `shell dumpsys activity activities`: exact single foreground MainActivity check; raw output remains memory only.
4. Original frozen 012 bounded `dumpsys input_method` primitive, then original sanitized metadata and strict validation.

`normal_app_frame` is evaluated on the first XML and its PASS/FAIL is recorded with fixed codes. Its failure does not itself stop this readonly diagnostic. The helper deliberately does not call `PublicUI.tree`, which would require normal geometry before reaching the IME query. All existing operational guards remain unchanged. Other failure points stop with fixed phase, error type and error code, password observation flag and call count. Raw exception messages are never persisted.

`diagnostic.json` stores only known class/package categories, signed integer bounds within +/-32768, sanitized boolean flags, node/parent indexes, known source/header labels, input enum empty/0/OTHER, fresh-header predicate, body/nav/root geometry, focused zero input and approved IME category. Unknown text, class names, packages and their hashes are never persisted. Geometry is diagnostic fact only. The IME fields are original sanitized flags/categories, never raw owner or dump. `commands.json` stores fixed argv and return codes only. No UI input/Back/nav/scroll/field edit/settings/key/sign/send/SSH/SQL/lifecycle call exists.

Verification:

```sh
python3 -B -m unittest discover -s docs/协作开发/主框架/证据/M6/independent/G30-IME-window-diagnostic-002 -p 'test_diagnostic.py' -v
python3 -B docs/协作开发/主框架/证据/M6/independent/G30-IME-window-diagnostic-002/diagnostic.py
```

20 tests pass, rc0; default prints `CLOSED_LOCAL_ONLY_NO_AUTHORIZATION`, rc0. Tests use local synthetic XML and temporary fixture gates only. No actual gate, marker, attempt output, external call, harness traversal, deployment, commit or push was created by this work. Frozen 012 source eight are checked unchanged; 014 is not accessed or modified. Full inherited 429 tests were not rerun for unchanged primitives. No implementation fix is included; actual diagnostic review must precede a fix.
