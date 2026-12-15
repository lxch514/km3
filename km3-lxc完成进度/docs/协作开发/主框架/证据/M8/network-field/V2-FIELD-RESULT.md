# M8 native 4G field attempt 002 v2 — guarded failure and rollback

## Exact version and preflight

Exact hashes: `v2-input-sha256.json`; on-board hash/mode/root ownership check: `v2-stage.stdout` (SSH rc0). V1 stage and receipts preserved. V2 site only changes run_id to20261110-02; rendered profile/rule unchanged.

Fresh VPS gate (`v2-vps-fresh-preflight.jsonl`): readyz200, same PID1546460 active/running, deviceonline age0.373845s; prior server autostarttimer inactive rc3 and listtimers0.

Full board `preflight()` ONLY with v2 exactimports (`v2-full-preflight-readonly.*`): rc0, all9recordedcommandsrc0; expected serial/boot/configSHA, actual ECM control+data layout, exact udev USB match, all3option ATports, MMregistered/on/home, primary default eth0metric100/UUID, SSHreturneth0, directeth1sole192.168.144.10/24, fourservicesactive, CANDOWN/TX0, SYNCfalse, target+temppathsabsent. `orchestrate_invoked=false`.

## Actual apply and failure

`ssh -o BatchMode=yes -o StrictHostKeyChecking=yes -o ConnectTimeout=10 -o UserKnownHostsFile=/home/zakiu/km3/docs/协作开发/主框架/证据/M6/B4-live-prep-015/root-known-hosts-001 root@192.168.0.246 PYTHONDONTWRITEBYTECODE=1 /usr/bin/python3 /data/km3-maintenance/m8-network-20261110-02/nm_restore_apply.py`

SSH/apply rc1, error `unsafe generated parent`; complete output `apply-attempt002-v2.stdout`. Timer creation/activewaiting and rawmonotonicdeadline checks allrc0; rawdeadline `t178164799366`. The new NM profile was atomically published before publishing the second file failed: existing `/etc/udev/rules.d` is UID1001:GID1001/mode0775. No ownership/permission changes or guard relaxation were performed. No udevreload/test, NMprofileload, ECMunbind/bind, DHCP or healthzcurl were reached by apply.

Correction retained: an immediate parent message initially inferred no file publication from the commandlog, but fresh filesystem proof showed the profile existed; parent was corrected immediately before rollback. Python file writes are not recorded as command entries.

## Protected rollback and independent safety

Same frozen rollback script invoked ONCE (`v2-rollback-once.*`): SSH/rollback_rc0, errors[]. Expected allowlisted rc10 for `nmcli device disconnect usb0` (not an NMdevice) and UUIDdelete (notloaded); udevrulesreloadrc0; seven remaining ROcommandsrc0. Exact publishedprofile deleted. Rule was neverpublished. No protected main/direct network changes occurred.

Fresh independent pinned SSH (`v2-post-rollback-readonly.*`): rc0; expected identity/configSHA, fourservicesactiveenabled, eth0.0.246/23/default.1.1metric100/originalUUID+SSHroute, eth1sole.144.10/24, CAN0/1DOWN/TX0/SYNCfalse, MMregistered/on/home. usb0IPv4=[] and nobackupdefault. `v2-timer-at-readonly.*` rc0 additionally verifies all3ATpaths/optiondrivers exactlyunchanged, two targetfiles+twoownedtempsabsent. Timerrawdeadline178164799366 atmonotonic177654.927s gave509.872sremaining.

## Retained state and limits

Protected v2 boardstage retains fourpublicfrozeninputs plus rollback.json/applyreceipt/rollbackreceipt; v1 retained. External ownv2inputs+ROscripts retained; transportinputremovedlocally. No canonical/source/formaltool changes. No owned background process except exact600stimer `km3-m8-network-rollback-20261110-02.timer`, stillwaiting pending rootindependentreview/cleanupGO; due02:34:31UTC (10:34:31CST). No timer cancellation by fieldworker yet.

Two fullapply invocations consumed; no third attempt. 4Grestore remains incomplete, interfacehealthzcurl and optional180scutover unperformed. Further progress requires root decision on existing unsafeudev directory and explicit new authorization beyond currentattemptbudget.

## Final timer cleanup after root independent acceptance

Root independently verified rollback state, then explicitly authorized only timer cancellation. `v2-cancel-owned-timer.*`: SSHrc0; exact `systemctl stop km3-m8-network-rollback-20261110-02.timer` rc0; is-active rc3/inactive; exact list-timers rc0/empty. `v2-final-protected-status.*` fresh pinned SSH rc0 repeats expected serial/boot/configSHA, fourservicesactiveenabled, main/directaddresses+primarymetric100/UUID/SSH unchanged, usb0IPv4[], bothgeneratedfilesabsent, CANDOWN/TX0/SYNCfalse/MMregistered; timerstillinactive andqueued0. No owned background processes or timers remain. Both protectedstages/publicinputs/receipts remain. FieldtaskDONE; no furtherliveoperations bythisworker.

## Later explicit root retry-budget clarification

Root subsequently reconciled userliteral「最多重试2次」as initial001+retry1/002+onefinalretry2/003, superseding earlier stricterroot2-callinternalcap. This is append-only clarification; prior stop/evidence preserved. Finalexecution003 separately documented in FINAL-FIELD-RESULT.md.
