# G30 public preparation 005 — local ready, default closed

Fresh preparation for frozen014, beginning at the measured deep DEBUG viewport where the exact verified expired public command and raw-status label are visible. Initial zero/formal controls need not be visible. Their state is not inferred. Final current full group must pass both original `ui.ready(..., prior_sha)` and original `ui.ready(...)` without a prior argument, matching unchanged014 execution. Visible old JSON at the final viewport fails closed; there is no extra recovery retry.

Only this new directory is written. 003/004, late001, contrast002, frozen014 and operational helpers are unchanged. No actual gate, consumed marker, UI/device/network call, sign/send/Save/edit/debug tap/IME Back/SSH/SQL/lifecycle action was performed. Actual fresh scan and geometry remain unmeasured.

Default CLI (exit 0, no external action):

```sh
python3 -B docs/协作开发/主框架/证据/M6/independent/G30-public-preparation-005/prepare.py
# CLOSED_LOCAL_ONLY_NO_AUTHORIZATION
```

Future execution requires root review and a fresh external gate, not supplied here:

```sh
python3 -B docs/协作开发/主框架/证据/M6/independent/G30-public-preparation-005/prepare.py --root-gate /absolute/path/to/root-issued-gate.json
```

Gate schema `km3-g30-public-preparation005-root-v1`, exact keys:

- schema, issued_utc (UTC, age 0–300 seconds), root_confirmed=true
- source_sha256=`prepare.pins()` exact014 source8; source_freeze_sha256=`956f139ae5597cd0770a2dfa28e82925ca34013dfcd2d64e41cbdf9fea08c4c6`
- helper_sha256=SHA256 of prepare.py
- preparation003_sha256=`prepare.OLD_SHA`, diagnostic002_sha256=`prepare.D2_SHA`, app_source_sha256=`prepare.APP_SOURCE_SHA`
- prior_public_sha256=`9a16e1f38ecd0dcc444d7b8e584c09da2675d533e1c678143eba5c9d8c72d08e`
- proof_sha256=`prepare.proofs()` exact contrast actual root review + sanitized diagnostic + known public envelope + historical prior-Save proof + pinned003/004/diagnostic002 helpers
- limits=`prepare.LIMITS`: ADB240, scroll32, Settings navigation1, navigation Back1; IME Back/debug tap/About/Save/timeout edit/zero edit/sign/send/SSH/SQL/lifecycle0
- exclusive_actors=`PROCEDURAL_ROOT_COORDINATION_ALL_EXTERNAL_ACTORS_CLOSED`
- output_name=fresh `actual-` followed by `[A-Za-z0-9-]{1,70}`

Source8/helper/dependency/proofs/known prior bytes, unchanged fresh gate, global hold absence and shared phase-lock inode are checked before every call. Original PublicUI checks existing listener/hold and performs bounded reads; no listener/lock is created. Nonblocking exclusive flock and exclusive once marker are preserved. Only the original proven Settings chip may arm one tap; the single navigation Back is allowed only in the guarded Settings phase. Source predicates compute all scroll geometry and share a 32-scroll budget.

Sequence:

1. Verify the named known public envelope bytes by SHA and original014 formal-SPKI/P256 `source`, with exact30000 ms timeout. Historical expiry grants no send/bridge authority.
2. XML first: sanitize with pinned002 helper, stop on password/foreign sensitive UI before later calls or facts. Require original fresh header/normal frame/current `source_debug(strict_debug_nav=True)`, five unchecked source navigation chips, exact known prior envelope and visible source raw-status label in the body. No initial field/formal demand.
3. Same PID22806 and unique MainActivity; strictly parsed four known IME metadata fields, manager `mInputShown=false`. Sticky internal `mIsInputViewShown=true` remains allowed and recorded.
4. Original identity checks. Recheck exact current prior before the one original Settings navigation. Freshly scan all eight values: original seven, timeout30000. Historical before values are validated by original `prior_save_check`; no old reopened settings receipt is reused or restamped.
5. Require source Settings/normal frame and strictly known hidden IME manager before one navigation Back. Require source DEBUG after Back, allowing the preserved deep viewport without fields. Original `restore_debug_entry(strict_nav=True)` restores title/notice from the raw-status landmark, then original coarse/adaptive alignment observes the full target group.
6. Original full readiness requires current formal toggle false, complete thruster group, exact zero, enabled sign button and source body. Call original `ready` with bound prior SHA, then again without prior SHA; do not change014 CLI. Bind current entry witness and fresh eight-value receipt through original settings/geometry predicates.

Every returned XML is sanitized before use. Any complete visible command envelope must equal the exact bound prior bytes, including intermediate identity/settings/restoration trees. Unknown/ambiguous public commands stop with fixed codes; they are never persisted or hashed. Only fixed geometry labels/classes/flags/enums leave memory; XML/dumpsys/arbitrary exception strings and unknown values/hashes are not saved.

Success writes fresh `sign-geometry.json`, `settings-receipt.json`, `completion-provenance.json`, fixed command receipts and result receipt. Provenance binds source freeze, proof hashes, known prior hash, fresh measurement time, fresh receipt/geometry hashes and exact action counts. It states old measurement reused/restamped=false and final ready without prior=true. Failure retains fixed error codes/phase and sanitized geometry; no retry or resign.

Local validation:

```sh
python3 -B -m unittest discover -s docs/协作开发/主框架/证据/M6/independent/G30-public-preparation-005 -p 'test_prepare.py' -v
```

Final exit0, 42 tests OK (`local-tests-final.txt`). Tests execute real frozen014 header/frame/source/navigation/Settings scan/restore/adaptive/ready/geometry predicates and real formal P256 verification of the bound public artifact. Device replies, scrolling, identity and settings page model are local fakes; no field acceptance is claimed. Cases cover deep prior→Settings→Back with no immediate fields→restore/full ready(None), unknown/missing/ambiguous envelopes, first and later password/foreign stops, checked nav/frame/IME failures, settings mismatch, lost zero/formal checked, final visible known prior refusal, receipt freshness/binding and source/proof/hold/once/action/call limits. First run had one failure/four errors due solely to synthetic raw-status text lacking its actual TextView class; corrected fixture, runtime predicates unchanged. That failure is retained in `local-tests-first.txt`; the intermediate38-test passing run is `local-tests.txt`.

`source-freeze.json` records helper/tests/README/raw-output SHA256 and all source/proof bindings. Temporary test directories are removed; no bytecode or actual artifacts remain. Stop for root review.
