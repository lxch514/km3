# Unified frontend integration review

Worktree `/home/zakiu/km3-worktrees/ts5009-lift`, original HEAD baseline `d26845a2`.
This worker changed only frontend files and authorized frontend test fixtures. No
builds, SSH, hardware IO, commits, main-tree writes, or harness access were done.

## Existing deployed AB behavior

Root verified board source `7f3f5a4f3953fd192be03451443823088c458e3c`. The explicitly
assigned AB files were imported from that exact git object. `AB-import.json`
records original source bytes and hashes. CLI three-way conflicts are preserved
in `AB-main-threeway-conflict.txt`; resolution retained the new unified parser
and all existing B debug policy/factory arguments. AB `working` dictionaries
continue to contain models 0/1 only. Existing discovery/handoff, powered-B mask,
startup capture, native group review, host-step h/s/w, and two-field debug k
semantics remain native-backed. Discovered live B remains visible even with an
A-only requested filter. AB discovery/probe/candidate pages reuse their proven
renderer, and pre-open navigation uses candidate IDs.

## Unified behavior

Default entry is UnifiedBenchApp, with `--multi` as an alias and
`--legacy-dual` for explicit historical dual-axis regressions. Old TS entry
forwards to the same app; original TS app.py is retained only as historical
helper/test coverage. Old TS main injection tests were migrated to patch the
actual unified frontend and actor factories; the original five entry-test
failures are retained in `ts-ui-before-entry-migration.log`.

Configuration splits optional full `ts5009` before strict AB Config parsing.
TS-only bypasses AB config parsing, DSO loading, discovery, native AB owner and
shell USB preflight. AB-only never creates TS. Ordinary once/non-TTY output is
inert; explicit TS-only readonly inventory runs native IO on the TS actor.

TS uses its JSON snapshots directly, with no fabricated AB structures or Python
raw/unit conversion. Output-degree motion/validation passes unchanged to the
versioned native extension. The TS worker creates, validates, acts, refreshes,
snapshots, and closes/destroys on one thread. The bounded ordinary queue has
separate STOP/close priority. A motion reservation covers queued, native-call
in-flight, and active-motion periods. Groups execute serially and advance only
after native motion_active becomes false without a native error. STOP/close
cancel the remaining group and all unadmitted work; unknown actions never retry.

Root review fixes are covered by focused tests: initial-refresh failure keeps
STOP available, snapshot faults lock without further ordinary refresh, blocking
move admission keeps its reservation across STOP, one failed owner never
suppresses another stop, TS group mode cannot leak model2 into AB stop, q does
not fabricate a failed STOP after native Close has already taken responsibility,
small-screen input is cancelled/blocked while stop/exit remain reachable, native
sample age marks retained values old, B mode-change navigation stays frozen,
compact IDs remain distinct at 120/80/60 columns, and debug overview retains
request/feedback/error/KpKd/mode comparison columns. STOP requests coalesce into
at most one pending Future plus the admitted batch. Native AB stop failures lock
unknown state and clear pending edits even if diagnostic reporting itself fails;
TS stopping remains independent. Close cancels unadmitted STOP Futures in both
normal and fault cleanup paths; admitted STOP retains its actual result, and
only actual native Close reports establish exit restoration. Initial native
target zero is hidden until cumulative_raw proves an accepted move; native
target values then remain unchanged. The TS parameter page uses shared Chinese
field labels without changing protocol identifiers.

## Evidence boundaries and retries

All command logs retain command text, environment, exit code, complete output,
and earlier failures. Final production/test source is bound by
`final-source-and-dso-sha256.json`; its SHA256 is
`0bbd779e6f059019f0385eb9527ad366d324825c7543713caf01692aa8c52650`.
Every final gate raw log records that manifest digest, exact command/environment,
exit code and elapsed time. Both DSOs were supplied frozen by the native worker;
this worker performed no builds. The manifest records their exact hashes/sizes.

`final-lift-python.log` reports 427 tests, rc0, no skips;
`final-ts-python.log` reports 56 tests, rc0, no skips. Final PTY outcomes and
commands are recorded in `final-gates.json` and the corresponding raw logs.
`final-unified-pty/summary.json` covers real curses/native-mock sessions at
80x24, 120x32 and 60x20; `final-multiple-pty/summary.json` covers actual multiple
AB discovery candidates, explicit membership selection/open, B debug controls
and native readback; `final-ts-pty/summary.json` covers the shared TS-only UI
plus old-entry Esc/signal/exception recovery. Each successful interactive case
checks actual native exit position/brake/stability restoration and exact
termios restoration. Production/test source hashes were rechecked after all
five final gates; no post-PTY production changes are included.

Earlier full runs and PTY attempts remain intact, including the immediately
preceding 426+56 all-green Python run and its PTY sessions. The final 427th test
specifically establishes cancellation of a STOP receipt preempted by Close,
without a fabricated ACK or error, while actual native Close remains reported.

PTY retries are intentionally retained. First B-mode attempts were rejected by
native freshness/stability checks; the fixture now explicitly enables and waits
for native stationary observation. A q return-code failure was traced to a UI
STOP placeholder after Close (native exit itself had result0 and all restore
fields true); that frontend lifecycle defect was fixed and regression-tested.
Multi-candidate fixture retries preserve original failures: Tab correctly
retained its per-model B4 cursor, telemetry JSON needed atomic publication, and
an explicit D receipt must be observed as a terminal action instead of expecting
its 100ms disabled-feedback freshness to persist after a 120ms keyboard pause.
No native safety or timing assertion was weakened for these fixture corrections.

Old TS PTY assumptions (j raw, b brake, o+Enter Run, s stop, Esc exit) were
replaced by the common unified verifier and separate signal/exception recovery
checks. `ts-pty-before-migration.log` retains the obsolete-entry failure. New
controls are r/p output degrees, f/b jog, a/s, B brake, e Run, space stop, Esc
cancel, q exit. Explicit native-origin moves return each test node before Close;
production Close never auto-returns.

This evidence is local mock/source acceptance. It does not establish physical
motor behavior, board deployment, electrical stop, or field accuracy.
