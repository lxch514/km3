# M8 native 4G field attempt 001 — stopped before network mutation

Frozen approved apply script executed once; SSH/process rc=1, `apply_rc=1`, error `list index out of range`. The valid no-IPv4 response of `ip -j -4 addr show dev usb0` was `[]`; frozen `preflight()` at line185 assumes `[0]`. This failed before `orchestrate()` and before rollback manifest/timer, file publication, udev reload/test, profile load, or ECM unbind/bind. No blind retry or local freeze alteration was performed.

## Exact invocation

`ssh -o BatchMode=yes -o StrictHostKeyChecking=yes -o ConnectTimeout=10 -o UserKnownHostsFile=/home/zakiu/km3/docs/协作开发/主框架/证据/M6/B4-live-prep-015/root-known-hosts-001 root@192.168.0.246 PYTHONDONTWRITEBYTECODE=1 /usr/bin/python3 /data/km3-maintenance/m8-network-20261110-01/nm_restore_apply.py`

Start/end/rc: see `apply-attempt001.receipt.json`; all six recorded RO commands rc0; complete sanitized script output is `apply-attempt001.stdout`. SHA boundary is `frozen-input-sha256.json`: design a895c88b…, apply70b2f603…, rollbackbd425a3c…, sitec459cb3b…; on-board hashes/mode/UID are in `stage.stdout` (SSH rc0).

## Fresh safety evidence

`post-failure-readonly.stdout` / `.receipt.json` (independent new pinned SSH, rc0): expected serial/boot/config hash; four KM3 services active/enabled; eth0 192.168.0.246/23 with default192.168.1.1 metric100 and originalUUID; SSH return eth0; eth1 sole192.168.144.10/24; CAN0/1 DOWN/TX0 and SYNCfalse; MMregistered/on/home. usb0 still has noIPv4. Profile/rule/rollback.json absent. Timer `is-active` rc3/inactive, `list-timers` rc0/empty. Thus no protected rollback was needed or invoked.

`vps-fresh-preflight.jsonl`: immediately before staging, VPS readyz200, km3-server active/running PID1546460 unchanged, deviceonline age0.591061s; prior sessiontimer inactive/0queued.

## Retained state and next step

Retained protected board directory `/data/km3-maintenance/m8-network-20261110-01` contains only four frozen public inputs (root0600/root0700directory) plus apply-receipt.json. No rollbackmanifest/timer was created. External local `~/km3-artifacts/M8/network-field` retains exact inputs and log helper. No owned background processes or timers. Temporary staging transport input removed locally. Canonical designer files and formal tool source untouched.

4G restore remains unperformed. Root notified immediately and owns a separately reviewed minimal preflight fix and any new freeze/retry. Optional180s eth0cutover not started.
