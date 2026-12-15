# M7 P1 board + native server complete — final MOCK, zero rollback timers

FINAL STATUS: board and native VPS P1 deployment completed; audited maintenance clear executed once, MOCK fresh, CANDOWN/TX0, FIFO90CPU4-7. Board rollback timer canceled after parent independent acceptance: stopRC0/inactiveRC3/zero scheduled M7timers. Native VPS m7-p1 processSHA694fd69b688ceaf1a84535cbe3541f7dd9a640a3e78265fe3ed340c78a7dba45, envtest, config preserved, internal/publicreadyz200, deviceC heartbeat fresh, monitoredsites200/admin302 TLS1.3 proxyoff. See final live-server-summary.json and live-board-summary.json. Protected on-board/VPS backups and audit intentionally retained. No owned process/temp guard. Field artifacts frozen for append worker. Do not rerun historical action recipes below. Live renewal and IPCUID migration remain TODO.

HISTORICAL PRIOR-STAGE RECORD:

2026-11-09 LIVE UPDATE: parent ROOT GO received and board P1 deployment completed. See live-board-summary.json and raw live-*.log: backup/timer confirmed first, config/key-metadata-only merge, reviewed package apply and independent SSH postcheck all RC0. Four services activeenabled, current m7-p1, RT FIFO90CPU4-7, CANDOWN/TX0, SYNCfalse, state fresh ESTOP, latch shutdown/persistent_latch. Apeer.11 established and fresh C server heartbeat confirmed. ROOT CLEAR AND TIMER CANCEL REMAIN HOLD. Timer1200s queued and still active at last read; parent must decide before expiry. No VPS deploy or ADB actions. On-board backups intentionally retained.

The following preparation record/GO recipe is historical; do not rerun a completed transaction.

2026-11-09 PREPARATION PHASE. Only read-only SSH/public HTTPS, local scripts/simulations, frozen ARM64 packaging and native server Release build ran. No board/VPS writes, timer scheduling, deployment, restart, clearing, network/user/IPC changes or ADB. Full P1 matrix, source/package independent acceptance and explicit ROOT GO remain prerequisites. Frozen local version is m7-p1-20261109; artifact hashes below await parent acceptance. Preserve all other workers' files; do not traverse harness.

## Fresh read-only facts

See readonly-board.log, readonly-server.log and public-health.log (raw argv/rc). Board serial f0f4bb9470d87104, boot cc2ae7fd-f426-4b7c-9c2a-5648bfd8cec3, current releases/m7-p0-20261109. Public config SHA256 5f616957c0230bcfbf4b3ada3838bea1e0beed417c68b1c46ab52ecbdafd7b7a, root:999 0640. Four services active, CAN service exited; both CAN DOWN/TX0. eth1 only 192.168.144.10/24; A peer 192.168.144.11 established; default only eth0; zero km3-m7 timers. SYNC=false.

Private key **metadata only**: /etc/km3/keys/device.ed25519, uid999/gid999 0600 regular/single-link; all ancestors root/nonwritable, no symlinks. P1 root-owned strict loader would reject this leaf. Prepared migration uses O_PATH and chown/chmod /proc/self/fd to root:999 0640, same inode; it never opens key data for reading/writing, hashes/copies/exports/regenerates/reprovisions it. Root:999 0640 permits existing km3 service to read it. Metadata rollback restores 999:999 0600 only after services safely stop. This migration requires ROOT GO and a confirmed queued rollback. No live migration performed. Trust /etc/km3/authorized_users.json root:999 0640 with compliant parents; STAT only, no contents accessed.

Nonsecret security-state ledger (raw bytes never dumped): replay 2380 bytes SHA256 b6e2349e0fc0367818ca0e4ebb9dbf96fe8e8a631fc6a8b1e7e93abfe1fcc122; latch74 bytes SHA2561566980c2a414152afc20bf7d8ab8f63973876d3c455efa2a1f3d147267b628a. Replay/latch may naturally change on RT shutdown; they are never restored/deleted/initialized by this rollback.

VPS installed selected fields: environment=test, listen172.17.0.1 port18080; optional limits absent. Service active, MemoryCurrent8241152; native/public readyz200; DB read-only reports km3-test-17362708709642891524 online. Public TLS1.3 forced, proxy disabled; dev/staging/prod/km3200, admin302. This is current point evidence, not eventual final acceptance.

## Exact public config merge

Only these three semantic additions are permitted; all other values/mappings remain identical:

```json
{"network":{"direct_allowed_peers":["192.168.144.11"]},"command":{"timeout_max_ms":60000,"future_skew_ms":30000}}
```

These snippets extend existing sections, never replace them. Do not use this snippet as a complete config. direct_takeover_idle_ms remains absent, compiled fallback heartbeat_timeout_ms=30000 (existing heartbeat interval5000/timeout30000). Empty allowed peers default denies all sessions, so merge must precede new candidate validation/activation. Public config original bytes, uid/gid/mode and xattrs are backed up locally on board; candidate atomic replacement retains those attributes. Rollback restores exact original bytes/uid/gid/mode/xattrs. Unchanged server config can use new compiled defaults60000/30000; independent fresh selected fields must confirm before deployment. No state-initialization flag is appropriate.

## Reviewable files and GO-only execution

External source directory /home/zakiu/km3-artifacts/M7/p1-field; text copies and hashes in docs/协作开发/主框架/证据/M7/p1-field. prepare_rollback.py embeds exact rollback.py. Existing old P0 tools are not invoked. New preparation guards serial/boot/current/config SHA, exact four P0 ELF hashes, CAN down/TX0, existing active/exited CAN service, root/regular config, selected key metadata/ancestor safety, no symlinks and duplicate JSON keys. It creates new root0700 /data/km3-m7-p1-rollback-VERSION, original/candidate public config, three unit snapshots, original enabled states, log inode/metadata, key metadata only, rollback and snapshot; no service changes. It queues systemd-run, checks is-active=active and SubState=waiting before return. No live timer has been validated in this preparation phase.

After full matrix/package review and ROOT GO, use exact reviewed version (no placeholders). The following Python is a host-side invocation recipe, not an already executed command:

```python
import subprocess, shlex
from pathlib import Path
stage=Path('/home/zakiu/km3-artifacts/M7/p1-field')
version='m7-p1-20261109'  # fixed reviewed version, absent on board at preflight
ssh=['ssh','-o','BatchMode=yes','-o','StrictHostKeyChecking=yes','-o',
     'UserKnownHostsFile=/home/zakiu/km3/docs/协作开发/主框架/证据/M6/B4-live-prep-015/root-known-hosts-001',
     '-o','ConnectTimeout=10','root@192.168.0.246']
flags=['--version',version,'--expected-serial','f0f4bb9470d87104',
       '--expected-boot-id','cc2ae7fd-f426-4b7c-9c2a-5648bfd8cec3',
       '--expected-current','releases/m7-p0-20261109',
       '--expected-config-sha256','5f616957c0230bcfbf4b3ada3838bea1e0beed417c68b1c46ab52ecbdafd7b7a',
       '--timeout-seconds','1200']
def streamed(script,flags):
    r=subprocess.run(ssh+[shlex.join(['python3','-',*flags])],
        input=(stage/script).read_bytes(),capture_output=True,timeout=180)
    print(script,'RC',r.returncode);print(r.stdout.decode());print(r.stderr.decode())
    assert r.returncode==0
streamed('prepare_rollback.py',flags)
# Independently inspect raw systemd-run RC0, timer active/waiting before continuing.
base='/data/km3-m7-p1-rollback-'+version
streamed('merge_config.py',[base])
# Independently re-read key metadata/config SHA and verify the queued timer still exists.
```

Only now may the existing reviewed deployment transaction install the exact frozen four arm64 ELF package, with --apply --activate --preserve-can-state --data-source /mnt/ssd and expected serial/boot, package SHA and source identity. The local package below was generated with existing package()/unpack() tooling; parent must accept it before field apply. Four final ARM64 files were never rebuilt. Never add --initialize-security-state. No CAN/unit/network changes. Existing tool validates merged candidate and immutable root-owned release. IPC/video UID migration is TODO; no accounts/groups/ACL/IPC/log paths are changed in this round.

Deployment shuts down RT, which persists a latch. Expect the new RT to boot ESTOP, with --require-realtime in the new unit; do not call this failure or try bypassing it. Independently verify exact ELF hashes/new current, 4services active, RT FIFO90 CPU4–7, CAN down/TX0/SYNCfalse, strict key/trust metadata and fresh A. Parent may authorize one necessary audited maintenance root clear for final MOCK after new version healthy. Do not repeat P0-4 or tap App ESTOP again (the one App event is already consumed). Parent coordinates G30 separately; this worker does no ADB.

## Rollback and commit of transaction

Manual rollback uses the already staged on-board script (ROOT GO scope):

```sh
python3 /data/km3-m7-p1-rollback-VERSION/rollback.py /data/km3-m7-p1-rollback-VERSION
```

Timer runs the identical script automatically. It checks original identity/current, stops only video/core/RT and verifies all inactive/failed. A failed stop refuses payload/config/key changes. After confirmed stop, restore exact public config, original key inode metadata, three units/current and log metadata when inode matches, daemon-reload and original enabled states. Old business services remain SAFE-STOP; **no automatic start/restart**, no CAN operations. External config/current/key inode changes cause refusal/partial-safe-stop. Rotation changing log inode yields partial while preserving content. No replay/latch/trust/key bytes ever restored/deleted/read by rollback. Reboot invalidates boot guard; this tool is not power-loss recovery and may require parent-directed recovery after new read-only identity review.

Only after parent independent success acceptance, cancel `km3-m7-p1-rollback-VERSION.timer`; record stopRC0, inactiveRC3/4 and list-timers zero. Keep backups/script/audit intentionally. Failure/uncertainty: preserve timer and raw output, do not clear latch. Stop board work if SSH lost >10min. Never manually start old payload to manufacture mock.

## VPS GO-only deployment

Fresh installed environment=test confirmed. Use existing native server deploy only, exact parent-frozen version/Release binary and required flags; retain native pqxx/build selections:

```sh
./tools/deploy_server.sh --host root@47.102.210.95 --listen 172.17.0.1 --port 18080 --environment test --version m7-p1-20261109 --build-dir /home/zakiu/km3-artifacts/M7/server-release-p1 --site /home/zakiu/km3-artifacts/M7/p1-site-config/maintenance-site.json --apply
```

The wrapper already chooses deployment; do not append another `deploy`. Existing readyz failure rollback remains required. Recheck device online and exact TLS1.3/proxy-off site codes after. Do not change nginx/KM2/cert/container/PG service or ACME maintenance units. Site-aware renewal source migration remains LIVE TODO; current deployer updates only native server. No use of archived password reset plans/configs.

## Local verification/limits/cleanup

local-rollback-check.log: RC0, successful safe-stop and failed-stop simulations; each also proves missing/inactive timer refuses merge before config/key mode changes. Synthetic old ELF hash, config unchanged value tree, exact-byte+0640+xattr restore, key same inode0640→0600, replay/latch unchanged, no start/ssh/adb/CAN commands. uid/root ownership guards and chown are emulated for non-root host fixture; real chmod/xattrs/config atomic writes occur only inside TemporaryDirectory. This does not prove live owner transition or real systemd timer dispatch. All fixture directories cleaned. Python compile and embedded source equality checked. Public scripts/evidence intentionally retained, no live deployment, no secret content or binary evidence, no background process remains.

## Local frozen artifacts (parent review pending, HOLD)

Public config section shape was freshly read only: command ABSENT. prepare now creates only candidate command{} when absent; present non-dict is rejected before snapshot/timer. merge removes only the three authorized leaves and the newly introduced empty command section before equality against the untouched original tree. Original config byte backup remains exact. Seven local scenarios RC0: six flows above plus present-list rejection with original config/key mode unchanged and no timer.

Board package /home/zakiu/km3-artifacts/M7/p1-field/package.tar.gz, 2268581 bytes, SHA25647c3915ea2ace19aeb7dd49a5e43fc4812590e2e65d4f93648a2a23d9c38dbe9. Source identity3cb7814106f6a3749b43ea843f998c2fed0c83f609922f73c3bdeda260cd96be. package-summary.json/manifest.json list every member. Four exact final ARM64 binaries matched their independent final-binaries.json before dependency target, before/after package and independent unpack. The pmp4010_velocity-only target reported Built target without compilation; no CMake configure or rebuilding four frozen ARM64 binaries. Shared velocity librarySHA59ab5e0554b12cc21d47ea8b8113387bd4c02c0766ada28def0051986b726404. Remote release/version path confirmed absent; no overwrite authorized.

Server local Release executable /home/zakiu/km3-artifacts/M7/server-release-p1/km3-server SHA256694fd69b688ceaf1a84535cbe3541f7dd9a640a3e78265fe3ed340c78a7dba45. Standalone local cmake configure Release/none/testsOFF/static pqxx prefix and -j2 build both RC0, raw logs retained. file/ldd RC0, x86-64, no missing dependency or sanitizer/shared pqxx. Exact source inputs device/common/server/tools (4729 selected files) before/after maps identical, canonical board source identity identical. source-freeze-comparison.json records hashes and external paths. Site config validated by current strict parser and exact full-field comparison to five existing monitored domains/statuses; site-validation.json records public fields/hash.

The existing future server --apply command creates a remote stage before rechecking local build. Do not invoke it until separate ROOT GO. Even with --build-dir it configures/builds existing tree; expected no-op binary SHA must match this frozen hash before upload; if source/build changes report rather than silently replacing the accepted artifact. Live renewal remains TODO.
