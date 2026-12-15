# Independent post-export geometry helper

Default is `CLOSED_LOCAL_ONLY_NO_AUTHORIZATION`, exit 0, with zero external calls. This local deliverable prepares geometry between one completed public export and a separately authorized later sign. It imports frozen 012 `public_ui.py`, `orchestrator.py` and protocol without changing their checks. No 012/014/003 files are changed.

Current limitation: root reports the actual 012 attempt stopped after one sign click, before export/bridge, and produced no `operator-execute-once-001-ui/public-envelope.json`. Signing completion is unverified. This helper cannot run without that exact prior file. It does not recover, export, retry, or sign. The accepted 003 settings measurement is `2026-11-08T22:36:07.801918Z`, expires `2026-11-08T22:51:07.801918Z`; a new gate never refreshes it. A different preparation requires a separately reviewed change to this fixed helper and proof pin.

Future CLI, only after independent root review and an externally authored gate:

```sh
python3 -B docs/协作开发/主框架/证据/M6/independent/G30-post-export-geometry-002/reposition.py --root-gate /absolute/path/to/root-authored-gate.json
```

The gate must contain exactly these ten keys:

| Key | Required value |
| --- | --- |
| `schema` | `km3-g30-post-export-geometry-root-v1` |
| `issued_utc` | Real root UTC timestamp, age 0 through 180 seconds |
| `root_confirmed` | Boolean `true` |
| `source_sha256` | Exact eight-entry `source_sha256` from frozen 012 manifest |
| `helper_sha256` | SHA256 of exact `reposition.py` bytes; see local freeze |
| `input_sha256` | Exact five-entry map below |
| `limits` | Exact integer object below |
| `exclusive_actors` | `PROCEDURAL_ROOT_COORDINATION_ALL_EXTERNAL_ACTORS_CLOSED` |
| `output_name` | New direct child matching `actual-[A-Za-z0-9-]{1,70}` |

`input_sha256` has exactly these keys, bound to the fixed paths in `reposition.INPUTS`:

| Key | Input / required SHA256 |
| --- | --- |
| `source_freeze` | `B4-live-prep-012/source-freeze.json`: `d253cff6a39ca2cda7c32e15a606e36cc9a242740f321a3e6f6086cbf5dd0d40` |
| `preparation_review` | `independent/G30-public-preparation-003/root-actual-acceptance001.json`: `bc05e741e69b1ee2e6c82fa0f2e35c2cee7afb7ef1e5d774411897a24591b95e` |
| `geometry` | `independent/G30-public-preparation-003/actual-once-001/sign-geometry.json`: `3568d9a5b68bc157b1ac3cd983686cc4d4e58be1be573b2703c415ceee2948db` |
| `settings_receipt` | Same 003 attempt, `settings-receipt.json`: `92b81ed8f376f44716e1946fdce71b3247f1b0c2f1200c4b545b1a9f8372a444` |
| `prior_envelope` | `B4-live-prep-012/operator-execute-once-001-ui/public-envelope.json`: currently missing; root must independently verify exact completed output before supplying its SHA |

```json
{"adb":180,"scrolls":32,"back":0,"nav":0,"about":0,"save":0,"edit":0,"sign":0,"send":0,"ssh":0,"sql":0,"lifecycle":0}
```

Before every ADB call the helper rechecks gate bytes and age, eight frozen sources, helper bytes, all five input bytes, pinned preparation review, original receipt freshness/geometry witness binding, hold and shared `phase.lock` identity. Original PublicUI also requires an already listening local ADB server, identity/PID/APK/policy metadata, foreground, fresh header, password-free frame and normal layout. Root's exclusive-actors value is a procedural coordination assertion, not a probe of other actors. The shared lock is held throughout execution. `consumed.json` and output directory are exclusive, without retry or cleanup calls after failure. No ADB server is started.

Prior validation calls original `public_protocol.source` with frozen plan formal SPKI. The original P-256 signature, formal key `0221f9798d83445e8e26f71c112641d6fc1ff35f14c04872866eade5084a76e9`, command `thruster.set_output`, target `thruster.left`, string output `0`, and integer timeout `30000` are mandatory. Prior TTL may already be expired: this is evidence verification without send or timestamp refresh. The tree wrapper checks every capture returned by original PublicUI, including all nodes, for complete command JSON. At most one is permitted and its UTF-8 bytes must exactly equal the gated current prior envelope. This happens before any caller can gesture; no unknown command text or hashes are saved.

The algorithm calls original `restore_debug_entry(before, after, strict_nav=True)`, derives a fresh witness from the real current entry body, takes one original coarse content UP, and calls original `align_debug_group`. The 32-scroll allowance is shared across restoration, coarse UP and alignment. Existing zero, full unchecked formal toggle, strict source navigation, adjacency, full current group, original `ready(..., prior_sha256)` and `geometry_check(..., original_receipt_bytes)` all remain required. No field replacement or IME dismissal is called. Deep viewport without a current source DEBUG landmark stops immediately; the historical payload exception is never enabled. New body height may differ from old 003 geometry within original source bounds, but cannot be invented from old coordinates.

Success writes standard `sign-geometry.json`, original unchanged `settings-receipt.json`, provenance with hashes/counts/original measurement time, `commands.json`, and `receipt.json`. Failure records fixed phase/type/code/password flag and bounded counts. Only fixed frozen UI metadata is saved; no XML, subprocess raw output, unknown text values or their hashes, or exception messages are saved. These outputs do not authorize native014, another sign, board bridge or send.

Local verification:

```sh
python3 -B -m unittest discover -s docs/协作开发/主框架/证据/M6/independent/G30-post-export-geometry-002 -p test_reposition.py -v
python3 -B docs/协作开发/主框架/证据/M6/independent/G30-post-export-geometry-002/reposition.py
```

35 focused tests pass, exit 0. Synthetic UI tests exercise frozen restoration/alignment/readiness at body tops 324/406/488, known/unknown prior at multiple captures, nonzero/empty inputs, true formal toggle, password, foreign UI, frame/navigation drift, 32-scroll no-motion stop, timestamp and exact receipt bytes, input/source/helper/gate drift, hold/lock, one-use primitives, 180-ADB/32-scroll caps, forbidden actions, and missing listener. Fixtures mock only protocol `verify` and the preparation-review SHA pin; strict protocol parsing and all UI predicates still run. A separate test uses the real verifier and rejects the synthetic non-signature. No keys are generated. Positive live formal-key verification and actual post-sign/export layout compatibility remain unmeasured.

The initial local test run had one failure and one subtest error because the frame mutation assumed an absent FrameLayout and the nav mutation selected the body checkbox. Only fixture targeting changed; the rerun passed 32 tests. Three subsequent guard/listener cases increased the final total to 35. Raw final test output and gate results are retained in `validation-local.json`. Frozen 012 source eight are rehashed, not reimplemented or rerun through all 429 historical tests. Development created no actual gate, consumed marker, attempt output, ADB/SSH/network/deployment action, harness traversal, commit or push. Temporary fixtures are removed and bytecode disabled.
