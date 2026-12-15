# G30 Settings restore 021: local four-call diagnostic candidate

Default `diagnostic.py` is closed and makes zero external calls. This directory contains a local candidate for root review, not an approved gate or an executed diagnostic. No original source or guard changes are included.

Frozen015 restore failed after the attempt to replace 30000 with 15000, in the first `q.tree()` inside `dismiss_keyboard_once`, at the shared App ancestor's exact normal bounds check. The historical receipt records 57 ADB calls, all rc0; IME query, Back and Save counts are zero. Actual edited value, IME root cause and saved restoration remain unproven. The three failure files and root's failure review are byte-pinned. The original eight settings receipt is separately pinned as historical evidence only; it is not current measurement.

The exact four calls, with prefix `/home/zakiu/Android/Sdk/platform-tools/adb -H 127.0.0.1 -P 5037 -s 192.168.0.199:1234`, are:

1. `shell -tt uiautomator dump /dev/tty`
2. `shell pidof com.km3.console` (must be 22806)
3. `shell dumpsys activity activities` (single foreground MainActivity)
4. `shell dumpsys input_method` through frozen015 `bounded_input_method(prefix, 5)`

No connect/start/root, input, Back, nav, scroll, edit, Save, signing, sending, SSH, SQL, lifecycle or hardware operation exists. There is no retry path.

Before facts or any later call, XML is scanned across all packages for password flags and password semantics in resource ID, class, input type, exact password/login text and content description. Empty password fields stop too. This mirrors frozen005 `upgrade.password_node` and also recognizes the fixed Android numeric password variations. Unknown foreign text/content description/input stops; only the App and three fixed known IME packages are exempt from this foreign-content check. Unknown values are never exported or hashed. Any password, foreign-sensitive content, XML parse failure, nonzero call, timeout, hold, stale gate, source or proof drift latches all later calls closed.

Only sanitized node/parent indexes, package/class categories, bounded integer geometry, boolean flags, literal source label categories and field categories `15000` / `30000` / `empty` / `OTHER` are persisted. Resource IDs and content descriptions are never persisted. Known Settings descendant-label relations identify timeout candidates; focus and exact category 15000 are reported without assuming either. The closest shared App ancestor, nav/body geometry, original header predicate and strict original IME metadata are reported. The original `normal_app_frame` failure is an intentional diagnostic observation; it never authorizes an action. Original header freshness is mandatory before PID. No old settings measurement is reused or restamped.

Every call binds frozen015 source-freeze SHA `91d07316c299cd6f3826a42330c1cdece5080be55f570f85a592b599166387fe`, exact source8, helper bytes, failure/original proof bytes, timer constants and original77 Android manifest/current/immutable checks. Android verification imports the byte-pinned existing `B4-server-rewrite-019/source77.py`; it reads only manifest-listed paths. Static timer pins remain plan/signed 30000, historical original 15000, capture/bridge 24000000us and native consumer 23000000us. These are source constants, not current UI measurements.

A future gate must be authored by root after review, contain exactly these keys, and be <=180 seconds old at every check:

- `schema`: `km3-g30-settings-restore-diagnostic-021-root-v1`
- `issued_utc`: actual root-issued UTC timestamp
- `root_confirmed`: boolean true
- `android77`: exact object returned by `diagnostic.android_pins()`
- `source_sha256`: exact eight-entry object returned by `diagnostic.pins()`
- `helper_sha256`: exact diagnostic.py SHA from this source-freeze
- `proof_sha256`: exact five-entry object returned by `diagnostic.proofs()`
- `limits`: exact `{"adb":4,"input":0,"scroll":0,"back":0,"nav":0,"edit":0,"sign":0,"send":0,"ssh":0,"sql":0,"lifecycle":0}`
- `exclusive_actors`: `PROCEDURAL_ROOT_COORDINATION_ALL_EXTERNAL_ACTORS_CLOSED` (root coordination assertion; no external-actor probe)
- `output_name`: unique direct child matching `actual-021-[A-Za-z0-9-]{1,60}`

The existing plan's hold and shared phase.lock apply. The helper acquires that lock nonblocking, checks inode identity and the pre-existing local ADB listener, creates its unique `diagnostic-consumed-021.json` with O_EXCL and creates the output directory before any ADB. Existing markers/outputs are never overwritten. `commands.json` stores fixed argv and return codes only; raw XML/dumpsys and exception text stay in memory.

Reviewed future CLI (not executed here):

```sh
python3 -B /home/zakiu/km3/docs/协作开发/主框架/证据/M6/independent/G30-settings-restore-021/diagnostic.py --root-gate /home/zakiu/km3/docs/协作开发/主框架/证据/M6/independent/G30-settings-restore-021/root-diagnostic-gate001.json
```

Offline validation:

```sh
python3 -B -m unittest discover -s docs/协作开发/主框架/证据/M6/independent/G30-settings-restore-021 -p test_diagnostic.py -v
python3 -B docs/协作开发/主框架/证据/M6/independent/G30-settings-restore-021/diagnostic.py
```

41 synthetic local tests pass, rc0. Default prints `CLOSED_LOCAL_ONLY_NO_AUTHORIZATION`, rc0. Tests use temporary fixtures under this directory and delete them. No actual gate, consumed marker, actual output, network/ADB/SSH call, harness access, deployment, commit or push was created. No broad inherited suite was rerun for unchanged original primitives. Any dismissal/Save continuation requires a separate future review and implementation; this helper contains neither.
