# G30 navigation upgrade 001 — LOCAL PREPARATION, EXECUTION GATE PENDING

Only this new evidence directory was written. Existing M6 user deployment/repair authorization is retained; the parent session must review these concrete hashes and separately release its execution gate. No additional password/fingerprint approval is requested.

Local evidence: `local-verification.json`, `readiness-local-001.json`, `deploy-local-001.command.json`, `dry-run-001/receipt.json`, `regression-local-001.command.json`. All three local commands returned 0. Only four local apksigner calls were made by deploy dry-run; no ADB, SSH, network, installation, instrumentation or production launch occurred. Python compile checked three scripts without pycache.

## Frozen review hashes

- `deploy.py`: `9285a3b06c24aa09b88e1e2a41bf0855345764d83b8c058e38da3948b363a4b7`
- `plan.json`: `4a8bbdb1dcb88c8de2548fe22a9e258258ce3d2bd87910b9465581c93be2569f`
- `readiness.py`: `ed12a292b1ad3a6a3ce1c9b79205f9a3bbd7070d38c94a44d0d33f8a7f0cb112`
- `regression.py`: `51001adffbfe0383407b4f8593b6a4a13b5f3297ef650d32a940c9738b43ecc0`
- `instrumentation-plan.json`: `ebfb8068b657d29ffd2fc402ebe71b5e05767ce20a15d620d099763653692d29`
- `source-manifest.json`: `887f58910152914405d38a26dbe452f94436f832cc470ef6d2a2379f6b02e478`
- `inputs-original.json`: `423224431ad8fd7dbfff88a88ffd6993864f28faad02a70482ac1c75072303ec`

The copied deploy.py is byte-identical to g30-session-restore/g30-deploy/deploy.py. Its guards were not edited. plan.json old pair is the actually installed input004 pair, not the former input003 pair. Old candidates, evidence and their original source proofs remain unchanged.

Full source proof: inputs-original.json retains all 77 entries. source-manifest.json is the exact flat 76 regular-file path-to-SHA map (including both underlying device/proto files). Readiness separately validates os.readlink(android/app/src/main/proto) == ../../../../device/proto and its resolved destination in both workspace and frozen root. It must be rerun immediately before apply; deploy.py itself intentionally remains unchanged and does not understand symlink entries. The readiness script is SHA-bound into both plans. Four APK hashes and all four certificate verifications passed locally; app/test certificates equal the original debug certificate.

## Ordered execution after parent gate only

1. Parent opens its exclusive ADB window and confirms the real g30-remote-login/hold.json is absent. No process in this packet connects or starts an ADB server. Only existing 127.0.0.1:5037 and serial 192.168.0.199:1234 are allowed.
2. Recheck hashes above and run complete local readiness immediately before apply:

```sh
python3 '/home/zakiu/km3/docs/协作开发/主框架/证据/M6/g30-nav-upgrade-001/readiness.py'
```

3. After exact-hash root execution gate, use the unchanged deployment helper:

```sh
python3 '/home/zakiu/km3/docs/协作开发/主框架/证据/M6/g30-nav-upgrade-001/deploy.py' --mode apply --attempt apply-001 --exclusive-adb-window --approve-runner-sha256 9285a3b06c24aa09b88e1e2a41bf0855345764d83b8c058e38da3948b363a4b7 --approve-plan-sha256 4a8bbdb1dcb88c8de2548fe22a9e258258ce3d2bd87910b9465581c93be2569f
```

Require receipt status UPGRADED_EXACT_PAIR_UID_POLICY_VERIFIED_APP_NOT_STARTED. Fresh six-property identity, shell UID2000, App UID10140, fresh pm paths and both APK hashes, and policy stat/hash are checked before/after. Policy bytes, app data, tickets and keys are never read. The only metadata exception is stat+SHA for the approved signing policy.

4. Parent reviews the deployment receipt before releasing the separately hashed instrumentation stage. Its complete raw ADB invocation is:

```sh
/home/zakiu/Android/Sdk/platform-tools/adb -H 127.0.0.1 -P 5037 -s 192.168.0.199:1234 shell am instrument -w -r -e class com.km3.console.ui.ConsoleNavigationTest com.km3.console.test/androidx.test.runner.AndroidJUnitRunner
```

This invocation is an inventory for audit; execute it only through the gated runner below so one-shot markers, guards, raw logs and finally cleanup are enforced. It runs exactly the class containing these four tests:

- `runtimeScreensAndOrderedTimelineRemainVisibleAfterSingleFrame`
- `firstSelectionAndFirstCapabilitiesKeepAuthenticatedStatusAndDeviceNavigation`
- `capabilityModuleNavigatesAndDisappearsWhenDeviceCapabilitiesExpire`
- `validRangeEnablesControlAndStaleStateDisablesItWithoutHidingEstop`

The class uses createComposeRule, supplied fake state, and NoActions. Its ESTOP/send interactions only update local fake callbacks. It never launches ConsoleRoute/ConsoleViewModel. Do not run an entire androidTest suite: other classes contain device/Keystore/network probes. Application/Hilt/merged manifest startup review is retained in application-startup-review.json and startup-* snapshots. Standard AndroidX font/lifecycle/profile initialization exists; no claim of zero platform initialization is made.

```sh
python3 '/home/zakiu/km3/docs/协作开发/主框架/证据/M6/g30-nav-upgrade-001/regression.py' --execute --exclusive-adb-window --approve-runner-sha256 51001adffbfe0383407b4f8593b6a4a13b5f3297ef650d32a940c9738b43ecc0 --approve-plan-sha256 ebfb8068b657d29ffd2fc402ebe71b5e05767ce20a15d620d099763653692d29
```

The default `python3 regression.py` only prints the local plan. Execute requires exact regression.py + instrumentation-plan.json SHA, the root gate, exclusive window and no sibling hold. Both plans and helper/readiness dependencies are bound by hashes. instrumentation.used and instrumentation-execute-001 are exclusive permanent local one-shot markers: never remove them to retry. Any failure or incomplete result is reported with raw stdout/stderr, status records and observed Tests/Failures; no retry. A timeout retains available partial raw output.

Only after exact 4/4 success are eight newly generated public fixture PNGs pulled from the enumerated /sdcard/.../m4-ui names and hashed. Failed tests do not pull possibly stale prior screenshots. Old host evidence and device files are never deleted. These are fake fixture images, not production captures.

5. Whether instrumentation succeeds or fails, the finally stage revalidates identity, force-stops only com.km3.console, proves pidof absent, verifies the new installed pair and UID/policy again, and starts .MainActivity as a fresh production process. Existing session and selected device are restored through normal app startup, including authorized B/C links; direct host/port remain unchanged. It performs no login or control action. Instrumentation failure stops further UI acceptance, even when production process restoration succeeds.
6. After a successful fixture stage, wait briefly, require resumed MainActivity, inspect public XML in memory only, and save only literal allowlisted non-EditText labels. No production screenshot/XML/raw field text is persisted. Presence of a password node yields LOGIN_EMPTY/LOGIN_REDACTED classification and stop; unknown page also stops. Do not ask for a password. A status title plus four navigation labels is the bounded production result; it is not full link/hardware acceptance. No settings/key/export/logout/module/control button is pressed. The existing formal fingerprint remains 0221f9798d83445e8e26f71c112641d6fc1ff35f14c04872866eade5084a76e9 and no new trust approval is sought.

## Rollback and cleanup

The unchanged deployment helper auto-rolls back the exact input004 pair only after a mutation/install/postguard failure and fresh physical identity + shell/App UID gate. It rediscovers pm paths and rechecks both old hashes and policy after rollback. If identity cannot be verified, rollback writes are withheld and the stage is reported blocked. There is no data clear, uninstall, key/counter/trust modification or rollback to another candidate. A fixture assertion failure does not silently downgrade the app; report it, preserve the raw result, close fake App and restore the installed production process. An explicit later recovery decision belongs to the parent.

All remote argv/rc/UTC and safe stdout/stderr are retained. Production UI and activity metadata intentionally use memory-only raw output; their receipt records argv/rc/UTC plus public fixed-field classifications instead, so no login field or unrelated UI data can be logged. Cleanup failure/unverified identity is recorded without guessing, retries or business actions. No remote cleanup was needed during preparation. All local artifacts are intentionally retained for parent review; no commit/push, no harness access and no writes outside this evidence directory.
