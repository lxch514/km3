# B4 server rewrite005 — LOCAL ONLY / CLOSED

005 derives from immutable004, uses new public preparation003, and retains original `B4-server-rewrite-003` as the consumer/runtime algorithm lineage baseline. No actual SSH, ADB, network, SQL, signing, settings or lifecycle operation was performed by this correction. No root gates, known_hosts, provenance approval, once markers or attempt outputs were cloned. Original002 failure rc1 and consumed marker remain unchanged; it had zero UI invocations and no settings artifacts, so no restoration was performed.

The concrete defect was Python3.10 rejecting PostgreSQL JSON timestamp `2026-11-09T01:32:47.24027+08:00`. Only read-only metadata parsing changes:003 preflight and005 collector normalize strict ISO timestamps with0..6 fractional digits and `Z`/`±HH:MM`; missing trailing fractional zeroes are padded to6. Calendar/clock/offset validation remains mandatory. Exact integer microseconds represent the original instant; no rounding or receipt refresh occurs.005 `check_result` uses the same separate parser for PostgreSQL sent_at, acked_at, rewrite audit.ts and authenticated audit.ts. Existing deadline and event-order comparisons remain identical. Signed protocol `public_input.py` is byte-identical to004/original003;003 `public_protocol.py` is byte-identical to002. This does not alter or repackage B5 nonce parsing.

[metadata-correction-lineage.json](metadata-correction-lineage.json) proves exact byte and AST equality under the explicit002→003/004→005 allowlist, with original hashes and complete diffs. [algorithm-lineage.json](algorithm-lineage.json) separately proves original server003→005, retaining004 fixed008 RT/video pins and strengthened per-query VPS memory guards. Shared phase.lock/hold, installed App/source77 pins, private UI guards, single capture/transaction/core-cycle, no retry/reconnect, all TTL budgets and six-sample submit/dispatch/stop delta0 remain unchanged.003 positive contract stays1/1/2 with four negative delta0.005 must start after003 completes and watchdog settles; its constraints key is now `previous_003_complete_and_watchdog_settled`.

```sh
python3 -B docs/协作开发/主框架/证据/M6/B4-server-rewrite-005/local_operator.py
python3 -B docs/协作开发/主框架/证据/M6/B4-server-rewrite-005/closed_contract.py
python3 -B docs/协作开发/主框架/证据/M6/B4-server-rewrite-005/lineage.py
python3 -B docs/协作开发/主框架/证据/M6/B4-server-rewrite-005/correction_lineage.py
python3 -B docs/协作开发/主框架/证据/M6/B4-server-rewrite-005/source77.py
python3 -B docs/协作开发/主框架/证据/M6/B4-server-rewrite-005/test_local.py
python3 -B docs/协作开发/主框架/证据/M6/B4-server-rewrite-005/test_operator.py
/usr/bin/python3.10 -B docs/协作开发/主框架/证据/M6/B4-server-rewrite-005/test_metadata.py
```

`contract.CLOSED.json` is regenerated from current code with approved=false and unknown future runtime/public fields. Root must independently provide seven exact-byte files: existing trusted known_hosts, new003 geometry/settings receipt, original source/runtime/restoration proofs, and005-schema root provenance referencing those unchanged original proofs. Paths remain absolute canonical regular files under005,003 or M6/independent; <=2MiB; no symlinks/space/comma. Known-host raw key/type/blob and whole-file hashes remain independently root-pinned. No keyscan or trust write occurs. Root will stage known-host/provenance inputs separately after review.

Future invocation interface only, not authorization:

```sh
python3 -B docs/协作开发/主框架/证据/M6/B4-server-rewrite-005/local_operator.py \
  --outer-gate ROOT_EXACT_OUTER --outer-gate-sha256 ROOT_EXACT_OUTER_SHA \
  --known-hosts ROOT_EXISTING_TRUSTED_HOSTS --geometry EXACT_003_GEOMETRY \
  --settings-receipt EXACT_003_ALL8_SETTINGS_RECEIPT \
  --source-proof ORIGINAL_ROOT_SOURCE_PROOF --runtime-proof ORIGINAL_008_RUNTIME_PROOF \
  --restoration-proof ORIGINAL_C6_RESTORATION_PROOF --provenance ROOT_005_PROVENANCE \
  --output /home/zakiu/km3/docs/协作开发/主框架/证据/M6/B4-server-rewrite-005/NEW_EVENT --execute
```

Outer window remains<=360s. Previous successful003 UUID7, sequence, timestamp and raw hash are mandatory; a new UUID7/higher sequence/newer timestamp is required. Optional `--prior-envelope EXACT_SUCCESSFUL003_RAW` requires the identical input hash. Preparation receipt remains<=15min, timeout30000 saved/reopened all8. No settings writes in005; restoration requires a separate003 gate. Actual RT/core/video ELF, fixed008 release/cfg2/trust and native server ELF pins are unchanged from004. PID/start/RT epoch are future actual measured facts, not placeholders.

Local14+11 inherited fixtures and11 new metadata tests use fake I/O and ephemeral fixture-only keys. The real failure raw JSON hash is retained in `metadata-failure-fixture.json`. Since the failed probe did not retain selected JSON, tests explicitly reconstruct its fixed SQL selected schema with the observed timestamp; they do not claim a captured selection. Tests exercise actual vps_probe/validate_vps, Python3.10 injected-template compile/parse, native rejection evidence metadata and unchanged ACK/deadline/audit-order guards. `validation-local.txt` retains commands, exit codes and complete output. These checks do not establish live timing, signing, transaction or native ACK acceptance.

Only new003/005 local deliverables remain; no local fixture directories/private keys or actual markers/rows/audits are created. Original002/004 tool, gate, failure and consumed-marker bytes stay preserved. `source-freeze.json` and `original-integrity.json` retain the exact boundaries. Runtime resolved model/effort and actual input-token usage remain unavailable; no routing acceptance is claimed.
