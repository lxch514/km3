# S06 bounded local diagnostic

This is diagnostic evidence, not acceptance and not a source repair. No tracked business/test source, assertion or deadline was edited. Existing build objects/cache/archive/executable were read-only. Only scratch binding.cpp, owner.cpp and test_lift_p3g_sdo.cpp were compiled; the original fixture object was reused. Both runs used `setarch x86_64 -R`, the existing libtsan.so.2 and existing instrumented ZeroMQ prefix. No board, CAN or remote action occurred.

## Results

- Run 1: rc=1, 77 checks, 4 failures. Both initial waits failed because helper Open returned 4001=EInvalidConfig before any useful traffic. Diagnostic mkdtemp relocation put ownership under mode-0775 worktree ancestors. `OpenOwnershipDirectory` rejects group-writable ancestors (except root-owned sticky `/tmp`); see `source-excerpts.txt` and `run1-ownership-mode-evidence.txt`. This is a diagnostic setup failure, not the original S06 failure. The preliminary path-length guess was superseded by this measured permission cause.
- Run 2: corrected only diagnostic mkdtemp wrapper to the newly authorized `/tmp/m37-s06-XXXXXX`; rc=0, 20301 checks, 0 failures. Neither stdout nor stderr contains a TSan report. Two `shutdown retained undelivered IPC...safety=5` lines remain preserved in stderr. All original guards are retained (`forbidden=0`, wrapper and module overflows=0). Initial wait failure/true-to-false transition was not reproduced.
- Run 2 recorder: 5370 records, capacity 131072, overflow 0. No owner fence, binding fence, transport failure or RX-full event was recorded. Both original input hash comparisons passed (`original-inputs-unchanged.json`).

## Proven branch, bounded conclusion

`run2-provenance.tsv` ordinals 3526 and 3528 (physical lines 3528 and 3530) capture node 2 reading odd health sequence 41 at monotonic 2512238741607 us and returning the exact Fault/EDeviceBusy snapshot at 2512238741608 us. Snapshot fields are consistent=0, failure=0, last_failure=0, validity=4, error=2002, sample_seq=19, first=41, last=41, reason=1 (odd), module_failure=0, channel_failure=0, closing=0. Ordinal 3527 records the concurrent healthy owner publication ending sequence 42. This snapshot took binding.cpp299-303's inconsistent-read branch, not a true owner failure/fence/RX overflow. Node 3's other EDeviceBusy snapshots have validity=Stale (2) and consistent=1 after the deliberate scripted read fault; they are a separate path.

The observed node-2 snapshot matches the error/validity signature in the original failed readiness check. It proves the single-shot seqlock mechanism is reachable on the unchanged source semantics. It does **not** establish that the original first full-matrix failure had the same internal sequence state: that old binary did not record this provenance and its historical hash is unavailable. This run's collision happened after initial readiness, while the late fault subcase was already active. Therefore the original initial-wait failure remains a strongly supported explanation, not a conclusively replayed root cause.

`Fixture::Wait` exits its polling loop on first true predicate, then unconditionally drains and evaluates the predicate again (fixture.cpp1739-1743). Ready is based on the latest copied validity. A transient inconsistent ReadSnapshot can consequently make the second evaluation false before the original wait budget expires. This is source-backed reasoning, not a reproduction of the original failure. No Wait repair was made or accepted.

## Files and reproducibility

- `instrumentation.patch`, diagnostic recorder sources, generated original command files, `commands.json`, `run2-build-commands.json`: exact instrumentation and compilation/linking provenance. The only additional wrapper relocates fixture temp state; original budgets/assertions are preserved.
- `run1-command.json`, `run2-command.json`, raw stdout/stderr/rc and provenance TSV: both attempted executions, kept separately.
- `logs/run1/` and `logs/run2/`: complete small text logs plus explicitly labeled excerpts of larger logs. ALL full original text logs, binary logs and both diagnostic executables remain under ignored `build-tsan/m37-s06-diagnostic/`. `full-text-log-index.json` records each original path, exact byte count, SHA256 and evidence disposition; this avoids adding approximately 70 MB of mostly repetitive SDK JSON to the repository.
- `final-artifact-fingerprints.json`: current normal executable/helper/fixture/runtime archive and diagnostic object/executable SHA256. `inputs.json` proves the previously captured normal executable/source/archive inputs remain unchanged.
- Full initial build+nm output is retained at ignored `build-tsan/m37-s06-diagnostic/build-run1-full.txt`; `build.txt` contains the relevant excerpt and full-output hash. Compiler warnings are only misleading-indentation warnings in diagnostic Dump/wrapper formatting.

No further run or compile is authorized or performed by this worker. Root has assigned the single unchanged full TSan verification to the matrix owner; a passing verification does not itself repair the first failure or prove historical binary identity.

Completed UTC: 2026-11-17T03:59:43.535202+00:00
