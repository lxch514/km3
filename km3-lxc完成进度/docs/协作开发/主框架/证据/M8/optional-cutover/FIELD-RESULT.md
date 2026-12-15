# Optional M8 180s cutover — performed once; backup reconnection NOT observed

Root GO authorized frozen board17e2fdd3dc8863e019ebbe32bfc2fc39ca2394e7dae14d9b0135da5ee1ba0af8 / observer3a25595b88ce767946e68b748752f738bbdfdf07c479c9a1536f167479439b8e / coordinatore9e6e1ed37f56f1edb00920874728cd985abc2506b2a06968cd3cf53c02fe93d / testa81c1aa0db14bb8d90385415684e26e60c4d935bb5f1f3e76096b0a791f3f6a3. No frozen source was changed during execution.

Actual one-shot command: `python3 /home/zakiu/km3-artifacts/M8/optional-cutover/coordinator.py --root-reviewed-cutover-go`. Fresh fullguardSSH rc0; exactstage/unitabsence/nojobs rc0; G30PUBLIC/pathA/FRESH0s/sessionPRESENT/ESTOPenabled; boundusb0health rc0/stdoutEXACT200; DNSexact47.102.210.95. Exclusive root0700stage `/data/km3-maintenance/m8-cutover-20261110-01`, two root0600publicinputs matching SHA. VPSobserver first ready200/fixeddevicefresh/PID1556355; collectorprefirstsample primary .246 corePID16975 ESTABLISHED443, allguards true.

Recovery was armed BEFORE disconnect: consumedreceipt UTC03:50:15.315460, boardmonotonic182708236950441ns; rawbusctl deadline `t 182887950093`; events `a(stt) 1 "OnActiveUSec" 180000000 182887950093`; remaining179.727164554s; exactExecStart `/usr/bin/nmcli --wait 30 device connect eth0`. Single `nmcli --wait 10 device disconnect eth0` request sent. ArmSSH actualexit124/SSH_TIMEOUT_UNCERTAIN at03:50:44.436821, no remote return value claimed and no repeat. No premature reconnect/cancel/normalrestoreapply/USBrebind/NM/MMrestart/servicechange.

## Measured result

- Boardcollector240rows, monotonic first-to-last239.00091733s; systemd hard240s terminated it as Result=timeout/ExecMainStatus15, not clean0. SHA256 `3a8465971136a707ebc5d12e229271054be2a4f92a2699db0be365da271b0bfb`; stopped initial/final snapshots identicalSHA, partial=false. All240safetytrue, commandrcs0, CAN0/1DOWN/TX0 and SYNCfalse throughout observations.
- Sole usb0default metric700 for180samples03:50:15.471042..03:53:14.471031. Original core443socket still used old .246 until03:50:41; absent by03:50:42. NO established km3-core443socket with local192.168.43.100 in any sample. Thus routing failover occurred, but core backuptransport/reconnection was NOT observed.
- eth0 originaladdress .246/23/originalUUID returned at03:53:15.471051, defaultvia192.168.1.1 metric103. Core16975 primary443socket re-established by03:53:43.471027. No hardware/service reset performed.
- VPSobserver120samples/target2s, hardbound exit124 correctly retained; allready200, DBrc0/PID1556355 stable. Device last_seen1794282615.306 stopped before disconnect; offlinestatus observed03:50:45.496009..03:53:43.497107, lastobservedage208.238112s. First postcut advance only03:53:45.496160/last_seen1794282825.500 AFTER eth0restoration. Nozerooutage claim.
- FirstrecoverySSH03:53:47 rc1 DEFAULT_DRIFT, SSH itself succeeded. Two subsequent preflightSSHcalls03:54:02/03:54:18 had sameguardfailure. Automaticcoordinator locallySIGINTstopped03:54:28/exit130; no>600sSSHloss claim. Attempted=true preserved recoverytimer without cleanup. Failure and all rawreceipts retained.

## Authorized read-only drift diagnosis

`inspect_drift_readonly.py` executed once, rc0, receipts `drift-readonly.jsonl`; transportstdout/stderr external. eth0 connected sameUUIDdd5206f4-843a-358a-8794-8a26b7268285/address.246/23/gateway192.168.1.1, metric103 instead of100. Existing profile `ipv4.route-metric=-1` (automatic); this explains why assuming a fixed runtime100 across reconnection was too strict, but no profile change/normalization is authorized or performed. usb0 remains sameUUID/address.43.100/default700/setting700; eth1sole.144.10/24 unchanged. KernelroutegetAPI uses eth0/.246. ConfigSHA44aaeaa2d7c7f3728cb2d93d18ce4f888dcaace73a0ebebfc89da4360f1f50c6 unchanged, SYNCfalse, allfourservicesactiveenabled/CANDOWN/TX0. Selected DNS: eth0 .1.1,usb0 .43.1; resolv.conf stubnameserver127.0.0.53; getent resolves47.102.210.95. One boundusb0health check rc0/exact200. Freshfixeddevice DB last_seen1794282924.139 age0.804489 online, ready200; G30PUBLIC/pathA/FRESH0s/sessionpresent/ESTOPenabled.

Current ownedtimer/service show inactive/dead with Resultsuccess/ExecMainStatus0, but ExecMainStart/Exit0 means current show alone may be an unloaded/default unit representation; do not claim this is a persisted commandexecution receipt. Strong evidence: rawarmeddeadline/exactcommand and observedeth0restoration at180s. Jobs empty. Collector failedtimeout is the configured hardbound and preserved.

## Acceptance and cleanup boundary

Optional switch acceptance FAILED/TODO: core did not reconnect on usb0, even though usb0-bound health remained200. Publicedgeaddresschange also UNPROVEN/TODO per rootaccepted pretest logginglimit. Existing normal4G restoration is not relabeled as a successful corefailover. Further root-cause/code/network changes require a separate task; no second cutover authorized.

At this report: rootindependentacceptance/cleanupGO pending. No running observer/coordinator/collector; own collectorfailedunit and any remaining firedtimerunit left intact. Stage/consumedmarkers/publicreceipts retained; restore003 stages unchanged. No finalunitcleanup performed. Boardnetworkexclusive owner remains held until rootrelease.

## Root acceptance, exact cleanup, and final read-only diagnosis

This section supersedes the earlier cleanup-HOLD state. Root independently accepted eth0actualmetric103<usb0metric700, exact addresses/config/4activeenabledservices/CANDOWN0/SYNCfalse. Exact authorized cleanup executed once: only `systemctl stop km3-m8-cutover-collector-20261110-01.service` rc0, then exact `reset-failed` rc0. All three owned units now LoadState=not-found/inactive(dead), collector/recoveryMainPID0, exact cgroups absent/empty, ownedjobs/timers none. Recovery units were already absent and were skipped. No Resultsuccess from an absent unit is used as commandexecution proof. Stages, sources and consumedmarkers retained. No running owned task; exclusive boardnetwork ownership released to root.

Bounded READ ONLY triage, rawselectedoutputs/rc at `cleanup-triage-selected-raw.jsonl`:

- corePID16975 networknamespace matches host (`net:[4026531840]`), PrivateNetwork=no, NetworkNamespacePath/JoinsNamespaceOf/IPAddressAllow/IPAddressDeny empty. RestrictNetworkInterfaces property was not returned; support/effect UNKNOWN. No environment/private data read.
- Existing profileDNSpriority eth0=0/usb0=200; both ignore-auto-dns=no/never-default=no. POSTRECOVERY resolved shows eth0DefaultRoute+/DNS192.168.1.1+fe80::1 and usb0DefaultRoute-/Scopesnone/noDNS. This is only current recovered state; outage-window DNSregistration/resolution was not sampled, so DNS failure is a candidate, not a proven cause.
- Current `ip -j -4 route get 47.102.210.95 uid 999` rc0 selects eth0/.246. `ip -j -4 rule show` rc255/RTNETLINK Operation not supported; failure retained, no unrecorded fallback or rule modification.
- Window03:50:10..03:54:00 core eventfile fixed-name extraction inRAM found10cloud_offline events at03:50:42.432844,43.433902,45.445002,49.446907,57.450906,03:51:13.459011,43.466549,03:52:13.471152,43.476249,03:53:13.480674; then cloud_authenticated03:53:43.628425. Thus reconnect close/backoff callbacks continued during outage. No rawlog/payload/header/signature/keyidentifier exported. Bounded unitjournal had0records/rc0 and0known exceptionclass counts; absence of logs is not proof no exception occurred.
- Source `device/src/core/runtime.cpp` CloudSession has asynchronous DNS/connect/TLS/WS phases, generic Close callback and no SO_BINDTODEVICE. Phase errors converge on generic cloud_offline without preserving a phase-specific reason. Current evidence therefore cannot distinguish DNS, connect, TLS or websocket failure. Collector filtered ESTABLISHED only and cannot exclude transientSYN_SENT. No diagnosis is promoted from missing established sockets to a proven root cause.

Optionalcutover remains FAILED/TODO, publicedgeaddress UNPROVEN/TODO. This narrow diagnosis does not authorize a second cutover or network/protocol repair.

Evidence slimming: full immutable receipts moved externally after SHA verification, with named `raw_originals_external_refs.json` and README explaining originals/selectedderivatives. Repo payload fell from3811421bytes to approximately145KB before final report notes, while full rawcollector609386bytes and all duplicated originalreceipts remain externally retained. Frozen sourcecopies included in repo; unrelated evidence/source exclusions untouched.
