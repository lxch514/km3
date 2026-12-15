#!/usr/bin/python3
"""Root-only, single-profile guarded address cleanup. No G30 control."""
import datetime, fcntl, hashlib, json, os, pathlib, re, subprocess, sys, time

UUID = 'c9dc9dbe-39e4-5e50-b8bf-b083708c7b32'
ORIGINAL = '192.168.10.1/24, 192.168.144.10/24'
TARGET = '192.168.144.10/24'
SERIAL = 'f0f4bb9470d87104'
BOOT = 'cc2ae7fd-f426-4b7c-9c2a-5648bfd8cec3'
BASE = pathlib.Path('/run/km3-m7-network-cleanup')
UNIT = 'km3-m7-eth1-rollback'

def command(args, timeout=3):
    p = subprocess.run(args, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=timeout)
    emit('command', argv=args, rc=p.returncode, output=p.stdout)
    if p.returncode:
        raise RuntimeError('command failed')
    return p.stdout.strip()

def emit(event, **fields):
    row = dict(event=event, utc=datetime.datetime.now(datetime.timezone.utc).isoformat(), monotonic=time.monotonic(), **fields)
    print(json.dumps(row, ensure_ascii=False), flush=True)
    if BASE.exists():
        with (BASE / 'events.jsonl').open('a') as f:
            f.write(json.dumps(row, ensure_ascii=False) + '\n')

def state():
    return json.loads((BASE / 'state.json').read_text())

def save(s):
    tmp = BASE / 'state.tmp'
    tmp.write_text(json.dumps(s, indent=2) + '\n')
    os.replace(tmp, BASE / 'state.json')

def addresses():
    return command(['nmcli', '-g', 'ipv4.addresses', 'connection', 'show', UUID])

def change(value):
    # nmcli's own 2s wait and Python's 3s timeout bound each call.
    command(['nmcli', '--wait', '2', 'connection', 'modify', UUID, 'ipv4.addresses', value])
    command(['nmcli', '--wait', '2', 'device', 'reapply', 'eth1'])

def rollback():
    with (BASE / 'lock').open('a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        s = state()
        if s['phase'] == 'committed':
            emit('rollback_skipped_committed'); return
        s['phase'] = 'rollback_started'; save(s)
        emit('rollback_started', elapsed=time.monotonic() - s['started_monotonic'])
        try:
            change(s['original_addresses'])
            s['phase'] = 'rolled_back'
            s['rollback_elapsed'] = time.monotonic() - s['started_monotonic']
            save(s)
            emit('rolled_back', elapsed=s['rollback_elapsed'], profile=addresses())
        except Exception as exc:
            s['phase'] = 'rollback_failed'; save(s)
            emit('rollback_failed', error=str(exc), elapsed=time.monotonic() - s['started_monotonic'])
            raise

def apply():
    if (BASE / 'state.json').exists():
        raise RuntimeError('existing attempt: refuse reuse; inspect it and use a separately reviewed retry')
    if pathlib.Path('/proc/device-tree/serial-number').read_bytes().rstrip(b'\0').decode() != SERIAL:
        raise RuntimeError('serial mismatch')
    if pathlib.Path('/proc/sys/kernel/random/boot_id').read_text().strip() != BOOT:
        raise RuntimeError('boot mismatch; re-review before any mutation')
    public = command(['nmcli', '-g', 'connection.id,connection.uuid,ipv4.method,ipv4.addresses,ipv4.gateway,ipv4.dns', 'connection', 'show', UUID])
    if public.splitlines()[:4] != ['km3-direct', UUID, 'manual', ORIGINAL]:
        raise RuntimeError('profile mismatch')
    ssh_eth0()
    if addresses() != ORIGINAL:
        raise RuntimeError('original addresses mismatch')
    s = dict(phase='prepared', original_addresses=ORIGINAL, started_monotonic=time.monotonic(), started_epoch=time.time())
    save(s)
    # The installed file is itself the rollback entry point, root-owned mode 0700.
    script = str(pathlib.Path(__file__).resolve())
    command(['systemd-run', '--unit=' + UNIT, '--on-active=20s', '--timer-property=AccuracySec=1s', script, 'rollback'])
    if command(['systemctl', 'is-active', UNIT + '.timer']) != 'active':
        raise RuntimeError('timer not active')
    if command(['systemctl', 'show', UNIT + '.timer', '-p', 'SubState', '--value']) != 'waiting':
        raise RuntimeError('timer not waiting')
    s['phase'] = 'guarded'; save(s)
    emit('guard_verified_before_mutation', elapsed=time.monotonic()-s['started_monotonic'])
    try:
        change(TARGET)
        s['phase'] = 'applied'; s['applied_epoch'] = time.time(); save(s)
        emit('applied', elapsed=time.monotonic()-s['started_monotonic'], profile=addresses())
    except Exception:
        rollback()
        raise

def ssh_eth0():
    peer = os.environ.get('SSH_CONNECTION', '').split()
    if len(peer) != 4 or peer[2] != '192.168.0.246':
        raise RuntimeError('must execute over pinned eth0 SSH')
    route = command(['ip', '-4', 'route', 'get', peer[0]])
    if not re.search(r'\bdev eth0\b', route):
        raise RuntimeError('SSH return path is not eth0')

def commit():
    # Root coordinator supplies a NEW read-only G30 observation and raw-log hash.
    proof = json.load(sys.stdin)
    with (BASE / 'lock').open('a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        s = state()
        now = time.time()
        if s['phase'] != 'applied' or time.monotonic()-s['started_monotonic'] >= 18:
            raise RuntimeError('confirmation window closed; leave rollback armed')
        if not (proof.get('fresh') is True and proof.get('path') == 'A'
                and s['applied_epoch'] <= proof.get('observed_epoch', 0) <= now
                and now-proof['observed_epoch'] <= 4
                and re.fullmatch(r'[0-9a-f]{64}', proof.get('raw_sha256', ''))):
            raise RuntimeError('missing current post-apply App A/FRESH proof; leave rollback armed')
        ssh_eth0()
        sockets = command(['ss', '-Htn', 'state', 'established', '( sport = :8888 )'])
        if not re.search(r'192\.168\.144\.10:8888\s+192\.168\.144\.11:\d+', sockets):
            raise RuntimeError('path A peer absent; leave rollback armed')
        if addresses() != TARGET:
            raise RuntimeError('target profile absent; leave rollback armed')
        runtime = command(['ip', '-4', '-o', 'address', 'show', 'dev', 'eth1'])
        ips = re.findall(r'\binet (\S+)', runtime)
        if ips != [TARGET]:
            raise RuntimeError('runtime addresses differ; leave rollback armed')
        if command(['systemctl', 'is-active', UNIT + '.timer']) != 'active':
            raise RuntimeError('guard not active; refuse commit')
        if time.monotonic()-s['started_monotonic'] >= 18:
            raise RuntimeError('confirmation deadline reached; leave rollback armed')
        command(['systemctl', 'stop', UNIT + '.timer'])
        # A timer service already started is serialized by this same flock;
        # after saving committed it will observe success and do no NM writes.
        s['phase'] = 'committed'; s['fresh_proof'] = proof; s['commit_elapsed'] = time.monotonic()-s['started_monotonic']; save(s)
        emit('committed', elapsed=s['commit_elapsed'], fresh_proof=proof)

def main():
    if os.geteuid() != 0:
        raise RuntimeError('root required')
    os.umask(0o077)
    BASE.mkdir(mode=0o700, parents=True, exist_ok=True)
    if BASE.stat().st_uid != 0 or BASE.stat().st_mode & 0o077:
        raise RuntimeError('state directory must be root-only')
    if len(sys.argv) != 2 or sys.argv[1] not in ('apply', 'commit', 'rollback', 'status'):
        raise RuntimeError('usage: network_guard.py apply|commit|rollback|status')
    if sys.argv[1] == 'status':
        print(json.dumps(state(), indent=2)); return
    globals()[sys.argv[1]]()

if __name__ == '__main__':
    try:
        main()
    except Exception as error:
        emit('failed', error=str(error)); sys.exit(1)
