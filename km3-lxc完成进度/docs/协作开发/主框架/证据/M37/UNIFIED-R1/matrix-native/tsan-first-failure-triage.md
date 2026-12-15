# TSan first failure and controlled retry

First complete run: 10-tsan-ctest, rc=8, 102/104 passed, 2 failed,
0 skipped, elapsed303.70s. No ThreadSanitizer warning/data-race report appears
in the preserved stdout/stderr. This is an observation, not proof of no race.

Failed16 lift_p3g_estop_after_admit: ordinal3 E02 combined predicate in
`device/tests/test_lift_p3g_p65.cpp:438` requires both accepted signed ESTOP ACK
and observed successful RequestStop epoch change within its existing100000us
wait. The original complete fixture output is copied to first-tsan-E02/ and all
copied files are SHA-bound in first-tsan-E02-files.json.

Actual first-run ordinal3 facts from network.tsv and binding.tsv:
- ordinary command position0.5deg, priority2, timeout3000ms, accepted=true;
- ESTOP command priority1, timeout3000ms, transmitted at2593133297178;
- RequestStop entry2593133303585, exit2593133303591, error0, ticket5,
  mailbox epoch observed=true, boundary epoch0->1 (+6407us from ESTOP TX);
- no COMMAND_ACK RX for the ESTOP command_id...0002 exists in that case's
  network.tsv. Therefore the combined test failed despite the actual mailbox
  Stop gate succeeding; it does not prove RequestStop was missing.
No original wait-expiry timestamp or reason for the missing ACK is logged, so
scheduler/transport timing remains a hypothesis, not an established root cause.

Failed76 lift_runtime: 31 test cases, 1110 checks, 7 assertions failed in
`owner_B_real_independent_thread_progresses_without_any_Host_Tick`:
submitted at699; reached at717 (4 axes); >=3 physical action attempts at718;
SpecialCount(0xfc)==4 at720. The output does not identify which submit failed
or its error code. The test starts a real owner thread, submits four native
commands separated by real10ms sleeps, then allows1000000us for confirmation.
Its native fixture has100000us instance freshness and2000000us command TTL.
These are source facts; first-run evidence does not establish which deadline
or freshness check caused the rejection.

Read-only comparison against HEAD d26845a2 before imported7f changes:
owner.cpp, binding.cpp, failing tests and lift_owner_fixture.hpp are unchanged
(triage-unchanged-paths.patch is empty). P65 changes are preserved separately.
New Config policy flags both defaulttrue, MotionMode defaultsNativePosition.
For finite fixture inputs, torque checks keep the configured limit; native
reference ETA remains0 and ArrivalBudgetUs adds0 to the original arrival timeout.
NativePosition next reference still goes straight to goal; carry reference_sent
is set by native control completion after admission, retaining the existing
uncertain-HAL policy, as native_target_sent was before.
This bounded review found no default-policy relaxation or demonstrated causal
change for either first-run failure; it is not an exhaustive equivalence proof.

After frontend confirmed all PTY/testing idle, same binaries were rerun once:
10d-tsan-isolated-repro rc0, E02=3198checks/0failures/0skips,
lift_runtime=31cases/1114checks/0failures. Total16.38s. /usr/bin/time -v resource
and context-switch counters are retained in stderr. No source, deadlines,
assertions or build outputs changed for the retry. This demonstrates
non-reproduction in the controlled retry, not the underlying cause.

Root requested a second complete quiet104-test run before final approval;
10e/10g preserve load/process/memory/binary-hash snapshots around10f.
