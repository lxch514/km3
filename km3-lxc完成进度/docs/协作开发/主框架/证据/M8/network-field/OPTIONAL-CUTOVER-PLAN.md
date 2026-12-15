# Optional180s eth0cutover — LOCAL PREPARATION ONLY / NOT EXECUTED

Normalrestore is complete. This optional transaction requires separate rootGO after review. No script/unit/disconnect below has been run or staged. No serverstop/deploy/APKinstall overlaps; useronsite recovery remains required if SSH unavailable >10min. No commands/actuators/NMT/CANactivation/AT/SIM/APN/globalNM/MMrestart.

## Exact target and immutable baseline

Board root@192.168.0.246, strictpinned knownhosts `/home/zakiu/km3/docs/协作开发/主框架/证据/M6/B4-live-prep-015/root-known-hosts-001`, BatchModeyes/ConnectTimeout10. Expected serialf0f4bb9470d87104/bootcc2ae7fd-f426-4b7c-9c2a-5648bfd8cec3/configSHA44aaeaa2d7c7f3728cb2d93d18ce4f888dcaace73a0ebebfc89da4360f1f50c6. eth0primaryUUIDdd5206f4-843a-358a-8794-8a26b7268285,192.168.0.246/23,defaultvia192.168.1.1metric100; eth1sole192.168.144.10/24/G30peer192.168.144.11. usb0UUID30ce1dfc-bc64-5a2d-9ee8-cd877d7c30fb,192.168.43.100/24,defaultvia192.168.43.1metric700. CAN0/1DOWN/TX0,SYNCfalse; fourservicesactive/mock. Never read privatekeys/trust/secrets.

Use separate unique exactunit `km3-m8-eth0-reconnect-20261110-01` (mustnotexist) and newroot0700stage `/data/km3-maintenance/m8-cutover-20261110-01` (mustnotexist). Do not reuse/cancel any normalrestoretimer; all03restoreartifacts remain unchanged.

## Prepared execution contract for root review

1. Freshread-only board/VPS/G30 snapshots and preconditions: exactidentity/config/primary+backup+direct/AT/MM/safetyguards; interfaceboundusb0healthz200; readyz200/deviceonline fresh; fourservicesactiveenabled; no live serveroperations/deploy; no othermaintenancequeuedtimer/job. Save UTC and monotonic timestamps. Record server device last_seen_epoch beforecutover. G30 publicstatus must remain pathA FRESH throughout; no Appcommands.
2. Stage a rootcontrolled bounded **collector only**, reviewed source and hashes first. Proposed sampling 1Hz for240s: UTC+monotonic, IPv4addresses/defaults, `ip -j route get <resolved actualserverIPv4>`; kernel established server443socket metadata filtered to km3-core process (no payload/env/cmdline), serviceactivecounts, CANflags/TX, SYNCbool, threeATpaths/driver+selectedMMstatus every10s, eth1address and publicApeer from existing publicstatus only. DNSresolution is recorded beforedisconnect and does not write configuration. Never log tokens/headers/ws payloads or commandtraffic. Keep sampling errors and actualrc. Collector has no recovery/mutation authority. Prestart as a bounded240s transientservice under exactownedunit, or under a preexistingapproved detachedrunner; plain SSHbackground is inadequate because SSHwilldrop.
3. Before any disconnect, create the separate recovery reservation exactly:

   `systemd-run --unit=km3-m8-eth0-reconnect-20261110-01 --on-active=180s --timer-property=AccuracySec=1s /usr/bin/nmcli --wait 30 device connect eth0`

   Require commandrc0; timerActiveStateactive/SubStatewaiting; rawbusctlNextElapseUSecMonotonic readback withremaining>=170s and<=190s immediatelybeforedisconnect. Require timerExecStart to contain only exactnmcli/eth0 command, ownedcollectoralive and samebaselineguardsstilltrue. Anyfailure => NOdisconnect, stoponlyownedcollector and cleanupthisexacttimer afterindependentproof. No rebinding/networkrestoretools.
4. ONE `nmcli --wait 10 device disconnect eth0` only after above/rootGO. SSHmayclose; lackofSSHreturn doesnotmeancommandfailed. Record localrc/timeout+partialoutput; neverrepeatdisconnect. Beforethen, serverobserver alreadyrunning so observation survivesboardSSHloss.
5. VPSobserver polls readyz plus fixeddevice row in **READ ONLY transaction** every2s for<=240s. Recordstatus,last_seen_epoch/age and serverPID; require postdisconnect newlast_seen_epoch and onlineage<=15s during a window when boardcollector proveseth0inactive/noeth0default, usb0soledefault and coreoutbound443boundusb0source192.168.43.100. Preserveofflinegap/latency withoutclaimingzerooutage. No databasewrites, no RESTcommands/queue writes.
6. Do not prematurely reconnecteth0 or cancel180stimer. Wait for automaticexactcommand; after180s allow30scommandwait+boundedSSHreadattempts. FreshSSH verifies eth0primaryoriginalUUID/address/default100+SSH, usb0backup700, eth1/Apeer/AT/MM/fourservices/CAN/SYNC; VPSready200/devicefresh/G30A-FRESH. Recordtimer/service ExecMainStatus. SSHloss>10min => stopallboardoperations and requestuseronsiterecovery; no credential/routeguessing or alternateboardactions.
7. Only after independentrootacceptance clean up exactownedcollector and ownfiredtimer ifstillloaded. Preserve immutablepublicstages/receipts; do not deleteotherbackups/newactiveNMfiles. Optionalfailure never triggersanothernormalrestoreapply.

## Actual networksource proof (required distinction)

The nativekm3-server sees the nginxproxy peer172.17.x.x; that value is **not** the device's Internetaddress. Do not use injectedXFF, a fabricatedDBsourcecolumn or the nativepeer as publicsourceproof.

Strongboardproof: within the outagewindow, collector records noeth0default and actualkm3-core established443socket localaddress192.168.43.100 plus routeviausb0, while VPSfixeddevice last_seen advances. This demonstrates observedbackuptransport/reconnection when combined with timestamps, but does not alone establish the modem's carrierNATpublicaddress.

Publicsourcechangeproof, if existinglogging permits: root first does minimalread-only discovery of the KM3api accesslog **path and existingformatdefinition only**; do not dumpnginxfullconfig, certificates, lograwrequests, cookies or bodies. Verify firstaddressfield is actualconnectionremotepeer (or verifiedrealip_remote_addr) and not untrustedXFF; confirm trustedreverseproxyrealip semantics. Then prestart a bounded scopedmetadataextractor which exports only UTC, exactpath `/api/v1/device/ws`, HTTPstatus101, actualconnectionpeerIP, and duration/connectionid ifalreadylogged. Match **exactpath withoutquery**, neverexportwholeline. Keep baselineprimarysessiontermination and backupsessiontermination entries, correlated to collector/VPSlast_seenwindows. Existing nginxaccesslogs may emit websocket101 only when that websocketcloses; delay sourceproof until aftereth0autorestoration andbackupWSclosure. A differentpeerIP plus successfuldevicehandshake needs exactwindow correlation; unrelatedclients cannot be silentlyattributed.

No approvedcurrentaccesslogpath/format has been read by this LOCALONLY task. Thus publicedgeaddressproof availability is currently UNKNOWN. If existinglogs cannot prove actualsource or distinguishdeviceconnections without privatepayloads, report that limit; do not changenginx/logformat, sendcommands, or claim sourceaddresschange. Optionalacceptance may record backupobserved/edgeaddressunproven explicitly; final root decision beforeGO.

## Review gates still pending

This is a concrete runbook, not an executable approvedcollector. BeforeactualGO root must freeze collector/observercode and objectiveboundedoutputs, resolve safe existingpublicAstatus reads, verify exactpublicserverIPv4/socketfilter and accesslogmetadataavailability, and independentlyreview the180stimer-first ordering. No optionalcutover has been executed.
