# Header upgrade 001 — local ready, both remote gates closed

Only this new evidence directory was written. Existing nav-upgrade evidence, including the foreground failure, remains unchanged. The unchanged deploy helper installs the exact new header APK pair and rolls back only to the current nav pair on an identity-gated transaction failure. Historical input004 remains preserved, but is no longer the rollback baseline.

Readiness, deployment dry-run and restore default inventory all returned rc0. Four local certificate checks match the existing debug cert. New77 inputs =76 regular+1 explicit proto symlink; both workspace/frozen roots matched. The original nav frozen77 inputs and exact oldpair matched independently. Test APK bytes are identical to the previous public4/4 artifact; no instrumentation command/stage is present or authorized. Application JVM45/45 is implementer evidence reviewed by root, not rerun here.

Review hashes and exact argv are in local-verification.json. Raw local command stdout/stderr/rc/UTC are retained in *-local-001.command.json; apksigner details are in dry-run-001/receipt.json. The 19 tiny local parser cases cover short/full foreground components, the prior short-name defect, fresh0/1/2 acceptance and unknown/stale/password/missing-public-state rejection. No device calls occurred.

## First gate: exact APK pair only

Immediately before root-gated apply, rerun full local source/symlink/provenance readiness:

```sh
python3 '/home/zakiu/km3/docs/协作开发/主框架/证据/M6/g30-header-upgrade-001/readiness.py'
```

Only after root releases its exact deployment gate:

```sh
python3 '/home/zakiu/km3/docs/协作开发/主框架/证据/M6/g30-header-upgrade-001/deploy.py' --mode apply --attempt apply-001 --exclusive-adb-window --approve-runner-sha256 9285a3b06c24aa09b88e1e2a41bf0855345764d83b8c058e38da3948b363a4b7 --approve-plan-sha256 9ee86e45ca9d75c5d9e70bb9fb878ba09f7809707cfd8c064d781874248919d0
```

Stop and give root the apply receipt. The original helper checks six identity properties, shellUID2000/AppUID10140, fresh pm paths, both installed APK hashes and policy stat/SHA. It uses install-r main and install-r-t test, preserving existing data/session/selection. New main f3059b38b6586faf774d127492bfe43981ecf1d8da1f3cd9f34ff80b80c9a37a; test844c38e047f468a8e84e0f7cd4ef91089e32283d7a98e9f962e563a13db252e4. Exact rollback is nav main63a89647ad58ac7203a059237228882f1f4a9fb264bf3c3880a8d59f6fd48cda plus the same test. No source proof is rewritten. If rollback identity cannot be verified, withhold writes and report; do not retry.

## Second gate: one production restart and five public header reads

The default `python3 restore-public.py` is local inventory only. It binds deploy helper/plan/readiness hashes and the complete77-input manifest. It also requires a successful exact apply-001 receipt before restarting. Only after root accepts that apply receipt and separately opens this stage:

```sh
python3 '/home/zakiu/km3/docs/协作开发/主框架/证据/M6/g30-header-upgrade-001/restore-public.py' --execute --exclusive-adb-window --approve-runner-sha256 678c61d37a0d73c6879dbb4037db57ddfb3d18cace07fc08eafe8a7872b9413d --approve-plan-sha256 fe54c5446da02e6ae3f2212f1975c455c904895491559c98dd072e481ee692bd --approve-source-manifest-sha256 8584162e96ea0a6a246a314fc6c345d739faa538b7dde625934e2cf9b538df1a
```

The script performs source/identity/newpair/UID/policy/hold/exclusive guards; one force-stop of KM3; pidof rc1+empty confirmation; guards again; one am start-W of MainActivity; newPID; post-start guards. It then reads activity metadata and public UI five times (2s initial settle, .3s between samples, plus command runtime). Every sample must establish canonical MainActivity foreground, expected selected device km3-test-17362708709642891524, pathB, device-status page, all four navigation labels and exactly `新鲜 · [0-2] 秒前收到`. Unknown/absent/stale/age>2 is rejected immediately. A password node stops immediately without examining any field value. No retry or additional UI action occurs after failure. Final identity/newpair/UID/policy guards follow five accepted samples.

Both Android component formats `.MainActivity` and `com.km3.console.MainActivity` are normalized; old evidence/runner is preserved. Raw XML/activity output stays in memory; persisted output is limited to fixed public classifications and the grammar-checked header. There are no screenshots, field values, taps/input, login, key actions, settings save, logout, control, network reconfiguration, SSH or instrumentation. Standard production startup may reconnect already authorized B/C links using existing settings. No new credential/fingerprint approval is requested.

The script uses permanent O_EXCL restore.used and an exclusive restore-execute-001 directory. Never delete them to repeat the stage. Cleanup distinguishes App-stopped from new-production-process-started and public acceptance; no extra automatic recovery/start is issued after any failure. Raw safe commands, rc and UTC remain in receipt; UI/activity raw stdout/stderr are intentionally omitted to preserve the field boundary. All remote gates are currently closed, and no remote cleanup is needed.
