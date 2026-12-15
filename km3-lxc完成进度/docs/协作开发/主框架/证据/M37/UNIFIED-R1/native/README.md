# Native output-motion extension evidence

Worktree: /home/zakiu/km3-worktrees/ts5009-lift; branch feat/ts5009-lift-drivers;
HEAD d26845a2c57860e6e225a2fd65858d32c92b6dbd. No commits made.

Implemented: original ABI 1 eight exports remain, plus exactly marker1,
validate_output_motion and move_output (11 exports). C++ owns output-degree/
degrees-per-second conversion, exact integer wire quantization, configured ratio
and direction; Python passes units unchanged. Relative zero is input-validation
only. Validation is zero IO even during active control; absolute delta and all
motion budgets use the position from the same fresh Safety cycle on execution.
Motion final error, two distinct fresh stability cycles, errors, brake and timeouts
remain enforced. Small transient overshoot does not itself cause a fault.

Backend(..., require_output_motion=True) handshakes marker plus both extension
operations before create; original legacy callers default False and continue with
only eight exports. Both new methods lazily require the extension too. Existing
bounded BUFFER reads and native handle owner-thread guard remain in place.
New snapshot node fields: motion_target_output_degrees, origin_output_degrees
(the latter is null until initial complete fresh safety observation).

## Commands and results

Every numbered JSON records exact argv, cwd, timestamps and rc, with matching
stdout/stderr files. All test commands returned rc=0. No failed regression run.

- 01/04: targeted host build of Controller test, C ABI test and TS DSO, -j8.
  04 is final native source. Existing unsigned-conversion warnings are retained
  in stderr; the two new checked-node conversion warnings from 01 were fixed.
- 02: initial host Controller+CABI CTest, 2/2.
- 03: initial Python adapter suite, 17/17.
- 05: standalone TS DSO/test build, -j8, rc=0, stderr empty.
- 06: final host Controller+CABI CTest, 2/2; Controller 44 tests / 3933 checks /
  0 failures, C ABI 745 assertions.
- 07: final standalone C ABI CTest, 1/1, 745 assertions.
- 08: final Python adapter 18/18, including real new standalone DSO mock
  relative/absolute/validation roundtrip; old-eight compatibility is exercised
  by an eight-export callable fixture and existing native legacy C ABI tests.
- 09: both final DSOs have exactly 11 km3_ts5009_bench_* exports, old ABI1 and
  extension marker1. Audit loads ELF and calls markers only; no create/device IO.
- 10: owned-file git diff --check rc=0.
- 11: all owned C++/header files clang-format --dry-run --Werror rc=0.

Native regression expectations are hand-calculated literal A4 bytes (ratio36
positive fractional motion, ratio7.5 negative fractional/absolute motion).
The fresh-absolute regression changes raw10000 to raw10700 during the new 0x92
read: absolute target10800 must reserve100 raw under budget100, while using the
old cached position would wrongly require800. Further tests reject fresh single,
cumulative, soft, zero, brake, error and disabled-state violations, and keep a
101raw overshoot active until two new in-tolerance samples settle it.

source-artifact-manifest.json pins the eight owned sources and five build
artifacts. native.patch captures only the eight owned source files. Host DSO is
now tools/lift_bench/ts5009_bench/ under build-host after delivery CMake nesting;
the previous build-host/tools/ts5009_bench path may be stale.

Full host/TSan/ARM matrices, complete unified frontend/PTY/delivery gates and all
hardware acceptance were not run by this worker. No SSH/hardware, CAN link
changes, main-tree writes, architecture/runtime/configuration edits, harness
access or delegation. Build ownership returns to root after this report.
