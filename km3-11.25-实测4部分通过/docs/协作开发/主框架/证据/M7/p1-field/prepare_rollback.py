ROLLBACK_SOURCE = '#!/usr/bin/env python3\n"""M7 P1 timed rollback: restore payload metadata, leave all legacy business services stopped."""\nimport base64\nimport hashlib\nimport json\nimport os\nfrom pathlib import Path\nimport stat\nimport subprocess\nimport sys\nimport uuid\n\nROOT = Path(\'/\')\nUNITS = (\'km3-video.service\', \'km3-core.service\', \'km3-rt-controller.service\')\n\ndef p(name):\n    return ROOT / name.lstrip(\'/\')\n\ndef require(value, message):\n    if not value:\n        raise RuntimeError(message)\n\ndef no_links(path):\n    while path != ROOT and path != path.parent:\n        require(not path.is_symlink(), \'unexpected symlink\')\n        path = path.parent\n\ndef run(argv):\n    r = subprocess.run(argv, text=True, capture_output=True, timeout=45)\n    print(json.dumps({\'argv\': argv, \'rc\': r.returncode, \'stdout\': r.stdout, \'stderr\': r.stderr}), flush=True)\n    return r\n\ndef sync_dir(path):\n    fd = os.open(path, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW)\n    try:\n        os.fsync(fd)\n    finally:\n        os.close(fd)\n\ndef main(directory):\n    require(os.geteuid() == 0, \'root required\')\n    base = p(directory)\n    no_links(base)\n    require(base.stat().st_uid == 0 and stat.S_IMODE(base.stat().st_mode) == 0o700, \'private root backup required\')\n    meta = json.loads((base / \'snapshot.json\').read_text())\n    require(p(\'/proc/device-tree/serial-number\').read_text().strip(\'\\0\\n\') == meta[\'serial\'], \'serial changed\')\n    require(p(\'/proc/sys/kernel/random/boot_id\').read_text().strip() == meta[\'boot_id\'], \'boot changed\')\n    current = p(\'/opt/km3/current\')\n    require(current.is_symlink() and os.readlink(current) in (meta[\'current\'], \'releases/\' + meta[\'new_version\']), \'unexpected current; refuse to overwrite\')\n    stop = run([\'systemctl\', \'stop\', *UNITS])\n    observed = run([\'systemctl\', \'show\', *UNITS, \'-p\', \'ActiveState\', \'--value\'])\n    require(stop.returncode == 0 and observed.returncode == 0 and len(observed.stdout.split()) == 3 and\n            all(x in (\'inactive\', \'failed\') for x in observed.stdout.split()),\n            \'SAFE STOP UNCONFIRMED; retain current payload and inspect services, never start legacy RT\')\n    # Restore only public config and private-key metadata; never key bytes/state/trust.\n    cfg = p(\'/etc/km3/device.json\')\n    no_links(cfg)\n    require(hashlib.sha256(cfg.read_bytes()).hexdigest() in (meta[\'config_sha256\'], meta[\'candidate_sha256\']), \'config changed externally; safe-stop retained\')\n    data = (base/\'device.json.before\').read_bytes()\n    record = meta[\'config_metadata\']\n    require(hashlib.sha256(data).hexdigest() == meta[\'config_sha256\'], \'config backup hash changed\')\n    tmp = cfg.with_name(\'.m7-p1-config-rollback-\' + uuid.uuid4().hex)\n    fd = os.open(tmp, os.O_WRONLY|os.O_CREAT|os.O_EXCL|os.O_NOFOLLOW, 0o600)\n    with os.fdopen(fd,\'wb\') as out:\n        out.write(data); out.flush(); os.fchown(out.fileno(),record[\'uid\'],record[\'gid\']); os.fchmod(out.fileno(),record[\'mode\']); os.fsync(out.fileno())\n    for attr,value in record.get(\'xattrs\',{}).items():os.setxattr(tmp,attr,base64.b64decode(value),follow_symlinks=False)\n    os.replace(tmp,cfg);sync_dir(cfg.parent)\n    record = meta[\'key_metadata\']; key=p(record[\'path\']); no_links(key)\n    # O_PATH validates inode without reading private bytes; /proc/self/fd targets that exact inode.\n    fd=os.open(key,os.O_PATH|os.O_NOFOLLOW)\n    try:\n        info=os.fstat(fd)\n        require(stat.S_ISREG(info.st_mode) and info.st_nlink==1 and (info.st_dev,info.st_ino)==(record[\'dev\'],record[\'ino\']), \'key inode changed; no metadata rollback\')\n        os.chown(\'/proc/self/fd/\'+str(fd),record[\'uid\'],record[\'gid\'])\n        os.chmod(\'/proc/self/fd/\'+str(fd),record[\'mode\'])\n    finally:os.close(fd)\n    # Nothing in /data/km3/state or trust/network/CAN is restored or removed.\n    for unit in UNITS:\n        record = meta[\'units\'][unit]\n        data = (base / unit).read_bytes()\n        require(hashlib.sha256(data).hexdigest() == record[\'sha256\'], \'unit backup hash changed\')\n        dest = p(\'/etc/systemd/system/\' + unit)\n        no_links(dest)\n        tmp = dest.with_name(\'.m7-rollback-\' + uuid.uuid4().hex)\n        fd = os.open(tmp, os.O_WRONLY | os.O_CREAT | os.O_EXCL | os.O_NOFOLLOW, 0o600)\n        with os.fdopen(fd, \'wb\') as out:\n            out.write(data)\n            out.flush()\n            os.fsync(out.fileno())\n            os.fchown(out.fileno(), record[\'uid\'], record[\'gid\'])\n            os.fchmod(out.fileno(), record[\'mode\'])\n        os.replace(tmp, dest)\n        sync_dir(dest.parent)\n    link = current.with_name(\'.m7-rollback-current-\' + uuid.uuid4().hex)\n    link.symlink_to(meta[\'current\'])\n    os.replace(link, current)\n    sync_dir(current.parent)\n    errors = []\n    for record in meta[\'logs_metadata\']:\n        try:\n            path = p(record[\'path\'])\n            no_links(path)\n            flags = os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK | (os.O_DIRECTORY if record[\'directory\'] else 0)\n            fd = os.open(path, flags)\n            try:\n                info = os.fstat(fd)\n                require((info.st_dev, info.st_ino) == (record[\'dev\'], record[\'ino\']), \'log inode changed; preserve content and report partial\')\n                os.fchown(fd, record[\'uid\'], record[\'gid\'])\n                os.fchmod(fd, record[\'mode\'])\n                os.fsync(fd)\n            finally:\n                os.close(fd)\n        except Exception as error:\n            errors.append({\'path\': record[\'path\'], \'error\': str(error)})\n    require(run([\'systemctl\', \'daemon-reload\']).returncode == 0, \'daemon-reload failed\')\n    for unit in UNITS:\n        r = run([\'systemctl\', \'is-enabled\', unit])\n        wanted = meta[\'units\'][unit][\'enabled\']\n        if r.stdout.strip() != wanted:\n            require(wanted in (\'enabled\', \'disabled\'), \'unsupported original enable state\')\n            require(run([\'systemctl\', \'enable\' if wanted == \'enabled\' else \'disable\', unit]).returncode == 0, \'enable state restore failed\')\n    can_hash = hashlib.sha256(p(\'/etc/systemd/system/km3-can.service\').read_bytes()).hexdigest()\n    require(can_hash == meta[\'can_unit_sha256\'], \'CAN unit changed externally; no CAN action attempted\')\n    for iface, before in meta[\'can\'].items():\n        net = p(\'/sys/class/net/\' + iface)\n        require((net / \'operstate\').read_text().strip() == \'down\' and\n                (net / \'statistics/tx_packets\').read_text().strip() == str(before[\'tx_packets\']), \'CAN invariant changed; no CAN action attempted\')\n    print(json.dumps({\'rollback\': \'safe-stop\' if not errors else \'partial-safe-stop\', \'current\': meta[\'current\'],\n                      \'legacy_rt_restart_attempted\': False, \'persistent_state_touched\': False, \'errors\': errors}), flush=True)\n    return 1 if errors else 0\n\nif __name__ == \'__main__\':\n    try:\n        sys.exit(main(sys.argv[1]))\n    except Exception as error:\n        print(json.dumps({\'rollback\': \'partial-safe-stop\', \'error\': str(error), \'legacy_rt_restart_attempted\': False}), flush=True)\n        sys.exit(1)\n'
#!/usr/bin/env python3
"""Root-approved future invocation only: snapshot exactly three units and metadata, then queue rollback."""
import argparse
import base64
import hashlib
import json
import os
from pathlib import Path
import re
import stat
import subprocess
import sys

OLD_SHA256 = {'km3-core': '5e04ab2531886fefd0ad3b3080af958e166927c7eb8272ccea3f257fa7fb4a51', 'km3-rt-controller': '6c404ba46fe6821dd343d16d0adb2cd5b4d562ddff0a71a70b23d92491c9ab01', 'km3-video': '701aae44014b7bf8a32bee9bbbe39b919e289d7a16f4b67c3d5044b5f5735222', 'km3-clear-estop-latch': 'ac8abf77ee3c9aa0ca448198ef69a43513533df3e9feff8fef22dc8e1dc0a8c7'}
ROOT = Path('/')
UNITS = ('km3-video.service', 'km3-core.service', 'km3-rt-controller.service')

def p(name):
    return ROOT / name.lstrip('/')

def need(value, message):
    if not value:
        raise RuntimeError(message)

def no_links(path):
    while path != ROOT and path != path.parent:
        need(not path.is_symlink(), 'unexpected symlink')
        path = path.parent

def command(argv):
    r = subprocess.run(argv, text=True, capture_output=True, timeout=45)
    print(json.dumps({'argv': argv, 'rc': r.returncode, 'stdout': r.stdout, 'stderr': r.stderr}), flush=True)
    need(r.returncode == 0, 'command failed')
    return r.stdout.strip()

def write(path, data):
    fd = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_EXCL | os.O_NOFOLLOW, 0o600)
    with os.fdopen(fd, 'wb') as out:
        out.write(data)
        out.flush()
        os.fsync(out.fileno())

def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('version', 'expected-serial', 'expected-boot-id', 'expected-current', 'expected-config-sha256'):
        parser.add_argument('--' + name, required=True)
    parser.add_argument('--timeout-seconds', type=int, default=1200)
    args = parser.parse_args(argv)
    need(os.geteuid() == 0, 'root required')
    need(re.fullmatch(r'[A-Za-z0-9][A-Za-z0-9_.-]{0,70}', args.version), 'invalid version')
    need(120 <= args.timeout_seconds <= 3600, 'invalid rollback interval')
    serial = p('/proc/device-tree/serial-number').read_text().strip('\0\n')
    boot = p('/proc/sys/kernel/random/boot_id').read_text().strip()
    need(serial == args.expected_serial and boot == args.expected_boot_id, 'identity changed')
    current = p('/opt/km3/current')
    no_links(current.parent)
    need(current.is_symlink() and os.readlink(current) == args.expected_current, 'current changed')
    need(current.resolve().parent == p('/opt/km3/releases').resolve(), 'current target escaped')
    for name,expected in OLD_SHA256.items():
        binary=current.resolve()/name; no_links(binary)
        need(hashlib.sha256(binary.read_bytes()).hexdigest()==expected,'old ELF changed')
    cfg_path = p('/etc/km3/device.json')
    no_links(cfg_path)
    cfg_bytes = cfg_path.read_bytes()
    need(hashlib.sha256(cfg_bytes).hexdigest() == args.expected_config_sha256, 'config changed')
    def unique_pairs(pairs):
        result={}
        for key,value in pairs:
            need(key not in result,'duplicate config key'); result[key]=value
        return result
    cfg = json.loads(cfg_bytes,object_pairs_hook=unique_pairs)
    cfg_info=cfg_path.stat()
    need(stat.S_ISREG(cfg_info.st_mode) and cfg_info.st_nlink==1 and cfg_info.st_uid==0,'unsafe public config')
    key_path=p(cfg['security']['device_key_file']); no_links(key_path)
    key_info=key_path.lstat()
    need(stat.S_ISREG(key_info.st_mode) and key_info.st_nlink==1,'unsafe key metadata')
    need((key_info.st_uid,key_info.st_gid,stat.S_IMODE(key_info.st_mode))==(999,999,0o600),'unexpected key metadata; refresh plan')
    for ancestor in key_path.parents:
        info=ancestor.lstat();need(info.st_uid==0 and not info.st_mode&0o022,'unsafe key ancestor')
        if ancestor==ROOT:break
    candidate=json.loads(cfg_bytes,object_pairs_hook=unique_pairs)
    need(isinstance(candidate.get('network'),dict),'missing network config section')
    need('command' not in candidate or isinstance(candidate['command'],dict),'invalid command config section')
    if 'command' not in candidate:
        candidate['command']={}
    for section,key,value in [('network','direct_allowed_peers',['192.168.144.11']),('command','timeout_max_ms',60000),('command','future_skew_ms',30000)]:
        need(key not in candidate[section] or candidate[section][key]==value,'P1 field already differs; review required')
        candidate[section][key]=value
    candidate_bytes=(json.dumps(candidate,ensure_ascii=False,indent=2)+'\n').encode()

    need(cfg.get('network', {}).get('sync_enabled') is False, 'SYNC must remain false')
    data_root = cfg['storage']['data_root']
    need(data_root.startswith('/data/') and '..' not in data_root.split('/'), 'invalid data root')
    can = {}
    for iface in ('can0', 'can1'):
        net = p('/sys/class/net/' + iface)
        need((net/'operstate').read_text().strip() == 'down' and (net/'statistics/tx_packets').read_text().strip() == '0', 'CAN must remain DOWN/TX0')
        can[iface] = {'tx_packets': 0}
    need(command(['systemctl', 'show', 'km3-can.service', '-p', 'ActiveState', '--value']) == 'active', 'CAN service must already be active')
    need(command(['systemctl', 'show', 'km3-can.service', '-p', 'SubState', '--value']) == 'exited', 'CAN service must already be exited')
    base = p('/data/km3-m7-p1-rollback-' + args.version)
    no_links(base.parent)
    base.mkdir(mode=0o700)
    base.chmod(0o700)
    snapshot = {'serial': serial, 'boot_id': boot, 'current': args.expected_current, 'new_version': args.version,
                'config_sha256': args.expected_config_sha256, 'units': {}, 'logs_metadata': [], 'can': can,
                'can_unit_sha256': hashlib.sha256(p('/etc/systemd/system/km3-can.service').read_bytes()).hexdigest()}
    write(base/'device.json.before',cfg_bytes)
    write(base/'device.json.candidate',candidate_bytes)
    snapshot['candidate_sha256']=hashlib.sha256(candidate_bytes).hexdigest()
    snapshot['config_metadata']={'uid':cfg_info.st_uid,'gid':cfg_info.st_gid,'mode':stat.S_IMODE(cfg_info.st_mode),'xattrs':{k:base64.b64encode(os.getxattr(cfg_path,k,follow_symlinks=False)).decode() for k in os.listxattr(cfg_path,follow_symlinks=False)}}
    snapshot['key_metadata']={'path':'/'+str(key_path.relative_to(ROOT)),'uid':key_info.st_uid,'gid':key_info.st_gid,'mode':stat.S_IMODE(key_info.st_mode),'dev':key_info.st_dev,'ino':key_info.st_ino}
    for unit in UNITS:
        path = p('/etc/systemd/system/' + unit)
        no_links(path)
        st = path.stat()
        need(stat.S_ISREG(st.st_mode) and st.st_nlink == 1, 'unsafe unit file')
        data = path.read_bytes()
        write(base/unit, data)
        snapshot['units'][unit] = {'uid': st.st_uid, 'gid': st.st_gid, 'mode': stat.S_IMODE(st.st_mode),
                                    'sha256': hashlib.sha256(data).hexdigest(), 'enabled': command(['systemctl', 'is-enabled', unit])}
    log_dir = data_root + '/logs'
    for name in [log_dir, *[log_dir + '/' + u.removesuffix('.service') + '.log' for u in (*UNITS, 'km3-can.service')]]:
        path = p(name)
        no_links(path)
        if not path.exists():
            continue
        st = path.stat()
        need(stat.S_ISDIR(st.st_mode) or (stat.S_ISREG(st.st_mode) and st.st_nlink == 1), 'unsafe log metadata')
        snapshot['logs_metadata'].append({'path': name, 'directory': stat.S_ISDIR(st.st_mode), 'uid': st.st_uid,
                                          'gid': st.st_gid, 'mode': stat.S_IMODE(st.st_mode), 'dev': st.st_dev, 'ino': st.st_ino})
    write(base/'snapshot.json', (json.dumps(snapshot, indent=2)+'\n').encode())
    write(base/'rollback.py', ROLLBACK_SOURCE.encode())
    fd = os.open(base, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW)
    try:
        os.fsync(fd)
    finally:
        os.close(fd)
    timer = 'km3-m7-p1-rollback-' + args.version
    remote_base = '/' + str(base.relative_to(ROOT))
    command(['systemd-run', '--unit=' + timer, '--on-active=' + str(args.timeout_seconds) + 's',
             '/usr/bin/python3', remote_base + '/rollback.py', remote_base])
    need(command(['systemctl', 'is-active', timer + '.timer']) == 'active', 'rollback timer not active')
    need(command(['systemctl', 'show', timer + '.timer', '-p', 'SubState', '--value']) == 'waiting', 'rollback timer not waiting')
    print(json.dumps({'prepared': remote_base, 'timer': timer + '.timer', 'rollback_sha256': hashlib.sha256(ROLLBACK_SOURCE.encode()).hexdigest(),
                      'new_version': args.version, 'config_modified': False, 'latch_or_replay_read_or_modified': False}), flush=True)
    return 0

if __name__ == '__main__':
    sys.exit(main())
