#!/usr/bin/env python3
"""M7 P1 timed rollback: restore payload metadata, leave all legacy business services stopped."""
import base64
import hashlib
import json
import os
from pathlib import Path
import stat
import subprocess
import sys
import uuid

ROOT = Path('/')
UNITS = ('km3-video.service', 'km3-core.service', 'km3-rt-controller.service')

def p(name):
    return ROOT / name.lstrip('/')

def require(value, message):
    if not value:
        raise RuntimeError(message)

def no_links(path):
    while path != ROOT and path != path.parent:
        require(not path.is_symlink(), 'unexpected symlink')
        path = path.parent

def run(argv):
    r = subprocess.run(argv, text=True, capture_output=True, timeout=45)
    print(json.dumps({'argv': argv, 'rc': r.returncode, 'stdout': r.stdout, 'stderr': r.stderr}), flush=True)
    return r

def sync_dir(path):
    fd = os.open(path, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW)
    try:
        os.fsync(fd)
    finally:
        os.close(fd)

def main(directory):
    require(os.geteuid() == 0, 'root required')
    base = p(directory)
    no_links(base)
    require(base.stat().st_uid == 0 and stat.S_IMODE(base.stat().st_mode) == 0o700, 'private root backup required')
    meta = json.loads((base / 'snapshot.json').read_text())
    require(p('/proc/device-tree/serial-number').read_text().strip('\0\n') == meta['serial'], 'serial changed')
    require(p('/proc/sys/kernel/random/boot_id').read_text().strip() == meta['boot_id'], 'boot changed')
    current = p('/opt/km3/current')
    require(current.is_symlink() and os.readlink(current) in (meta['current'], 'releases/' + meta['new_version']), 'unexpected current; refuse to overwrite')
    stop = run(['systemctl', 'stop', *UNITS])
    observed = run(['systemctl', 'show', *UNITS, '-p', 'ActiveState', '--value'])
    require(stop.returncode == 0 and observed.returncode == 0 and len(observed.stdout.split()) == 3 and
            all(x in ('inactive', 'failed') for x in observed.stdout.split()),
            'SAFE STOP UNCONFIRMED; retain current payload and inspect services, never start legacy RT')
    # Restore only public config and private-key metadata; never key bytes/state/trust.
    cfg = p('/etc/km3/device.json')
    no_links(cfg)
    require(hashlib.sha256(cfg.read_bytes()).hexdigest() in (meta['config_sha256'], meta['candidate_sha256']), 'config changed externally; safe-stop retained')
    data = (base/'device.json.before').read_bytes()
    record = meta['config_metadata']
    require(hashlib.sha256(data).hexdigest() == meta['config_sha256'], 'config backup hash changed')
    tmp = cfg.with_name('.m7-p1-config-rollback-' + uuid.uuid4().hex)
    fd = os.open(tmp, os.O_WRONLY|os.O_CREAT|os.O_EXCL|os.O_NOFOLLOW, 0o600)
    with os.fdopen(fd,'wb') as out:
        out.write(data); out.flush(); os.fchown(out.fileno(),record['uid'],record['gid']); os.fchmod(out.fileno(),record['mode']); os.fsync(out.fileno())
    for attr,value in record.get('xattrs',{}).items():os.setxattr(tmp,attr,base64.b64decode(value),follow_symlinks=False)
    os.replace(tmp,cfg);sync_dir(cfg.parent)
    record = meta['key_metadata']; key=p(record['path']); no_links(key)
    # O_PATH validates inode without reading private bytes; /proc/self/fd targets that exact inode.
    fd=os.open(key,os.O_PATH|os.O_NOFOLLOW)
    try:
        info=os.fstat(fd)
        require(stat.S_ISREG(info.st_mode) and info.st_nlink==1 and (info.st_dev,info.st_ino)==(record['dev'],record['ino']), 'key inode changed; no metadata rollback')
        os.chown('/proc/self/fd/'+str(fd),record['uid'],record['gid'])
        os.chmod('/proc/self/fd/'+str(fd),record['mode'])
    finally:os.close(fd)
    # Nothing in /data/km3/state or trust/network/CAN is restored or removed.
    for unit in UNITS:
        record = meta['units'][unit]
        data = (base / unit).read_bytes()
        require(hashlib.sha256(data).hexdigest() == record['sha256'], 'unit backup hash changed')
        dest = p('/etc/systemd/system/' + unit)
        no_links(dest)
        tmp = dest.with_name('.m7-rollback-' + uuid.uuid4().hex)
        fd = os.open(tmp, os.O_WRONLY | os.O_CREAT | os.O_EXCL | os.O_NOFOLLOW, 0o600)
        with os.fdopen(fd, 'wb') as out:
            out.write(data)
            out.flush()
            os.fsync(out.fileno())
            os.fchown(out.fileno(), record['uid'], record['gid'])
            os.fchmod(out.fileno(), record['mode'])
        os.replace(tmp, dest)
        sync_dir(dest.parent)
    link = current.with_name('.m7-rollback-current-' + uuid.uuid4().hex)
    link.symlink_to(meta['current'])
    os.replace(link, current)
    sync_dir(current.parent)
    errors = []
    for record in meta['logs_metadata']:
        try:
            path = p(record['path'])
            no_links(path)
            flags = os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK | (os.O_DIRECTORY if record['directory'] else 0)
            fd = os.open(path, flags)
            try:
                info = os.fstat(fd)
                require((info.st_dev, info.st_ino) == (record['dev'], record['ino']), 'log inode changed; preserve content and report partial')
                os.fchown(fd, record['uid'], record['gid'])
                os.fchmod(fd, record['mode'])
                os.fsync(fd)
            finally:
                os.close(fd)
        except Exception as error:
            errors.append({'path': record['path'], 'error': str(error)})
    require(run(['systemctl', 'daemon-reload']).returncode == 0, 'daemon-reload failed')
    for unit in UNITS:
        r = run(['systemctl', 'is-enabled', unit])
        wanted = meta['units'][unit]['enabled']
        if r.stdout.strip() != wanted:
            require(wanted in ('enabled', 'disabled'), 'unsupported original enable state')
            require(run(['systemctl', 'enable' if wanted == 'enabled' else 'disable', unit]).returncode == 0, 'enable state restore failed')
    can_hash = hashlib.sha256(p('/etc/systemd/system/km3-can.service').read_bytes()).hexdigest()
    require(can_hash == meta['can_unit_sha256'], 'CAN unit changed externally; no CAN action attempted')
    for iface, before in meta['can'].items():
        net = p('/sys/class/net/' + iface)
        require((net / 'operstate').read_text().strip() == 'down' and
                (net / 'statistics/tx_packets').read_text().strip() == str(before['tx_packets']), 'CAN invariant changed; no CAN action attempted')
    print(json.dumps({'rollback': 'safe-stop' if not errors else 'partial-safe-stop', 'current': meta['current'],
                      'legacy_rt_restart_attempted': False, 'persistent_state_touched': False, 'errors': errors}), flush=True)
    return 1 if errors else 0

if __name__ == '__main__':
    try:
        sys.exit(main(sys.argv[1]))
    except Exception as error:
        print(json.dumps({'rollback': 'partial-safe-stop', 'error': str(error), 'legacy_rt_restart_attempted': False}), flush=True)
        sys.exit(1)
