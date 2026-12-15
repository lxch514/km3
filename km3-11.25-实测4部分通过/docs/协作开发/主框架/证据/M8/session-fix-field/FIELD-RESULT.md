# Repaired-build P0-1 field acceptance — PASS

After the user personally confirmed login, root authorized the exact frozen runner. Command: `python3 /home/zakiu/km3-artifacts/M8/session-fix-field/session_recovery.py --user-logged-in-root-go`; process exit 0. Raw public evidence: `km3-m8-session-postfix-20261110T030338.jsonl`; parsed summary: `field-summary.json`.

- Public installed APK exact SHA bf0926b6220a6c04e476a2dc4e76052fedae8c72ccb7c47bb67647c62d778fc4. Full frozen policy accepted fixed-device status page, A/FRESH, enabled ESTOP, PRESENT without offline banner before mutation.
- Baseline sessions: total3, valid2, minimum valid TTL81068.827845s. No unique-session assumption. Ready200, C online age0.713015s. Five sites200/200/200/302/200.
- Exclusive new postfix marker consumed/fsynced. Auto-start timer active/waiting; raw DBus NextElapse t18470320041646, a(stt) OnActiveUSec300000000 with matching deadline. Server CLOCK_MONOTONIC_ns18470022040172558, remaining298.001473442s. Only then actual server stop rc0, inactive rc3; timer reverified294.504935401s.
- Exactly one force-stop/launch cold start. Offline session/banner observed while A/FRESH and ESTOP enabled. No control taps.
- Explicit server start rc0. Readiness initially503 then200; C online age0.312418s. First post-ready public capture OFFLINE; next capture PRESENT/no offline banner with A/FRESH/ESTOP enabled. Recovery occurred inside the 60s window without user input or login.
- Before/after total3/valid2 and all selected created/expiry/revocation counts, extrema and sums unchanged. Audit: zakiu login0, global login_failed0. Five site codes unchanged.
- Final explicit server start rc0, ready200 and C online age0.398542s preceded exact timer stop rc0; timer is-active rc3 inactive.
- Final separate read-only snapshot rc0: native server active/running PID1556355; executable /opt/km3-server/releases/m7-p1-20261109/km3-server SHA694fd69b688ceaf1a84535cbe3541f7dd9a640a3e78265fe3ed340c78a7dba45; session timer queue0; session/server pending jobs0. First auxiliary collector returned rc1 without a usable snapshot; preserved in post-cycle-native-timer.json, compatible hash-reader retry recorded separately. No extra server cycle or App action occurred for that retry.

This verifies repaired-build recovery using a cached preexisting valid ticket from the unchanged valid set. It does not identify which ticket was used or prove the exact HTTP response body behind the old failure. No private data, credentials, session IDs, full key IDs, screenshots, logcat or raw UI were read/retained. No board network mutation, control tap, reprovisioning or reinstall occurred during this cycle.

Old failures and consumed markers remain unchanged. New marker is intentionally retained to prevent blind repeat. External scripts, APK and evidence intentionally retained; no application source changes. All ADB/SSH stopped after final read-only snapshot; root notified that task network HOLD is released.
