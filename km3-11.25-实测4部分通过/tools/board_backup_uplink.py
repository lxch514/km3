"""Site-configured backup Ethernet uplink. Pure rendering; explicit bounded IO only.

No boot/config digest lives in the durable site file. The caller's per-run
identity/plan guards remain authoritative. Only the reviewed cdc_ether ECM
layout is supported; live ModemManager handoff is a separate recovery action.
"""
import hashlib
import contextlib
import fcntl
import json
import os
from pathlib import Path
import re
import shlex
import signal
import stat
import subprocess
import time
import uuid
from urllib.parse import urlsplit

PROFILE = '/etc/NetworkManager/system-connections/km3-backup-uplink.nmconnection'
RULE_BASENAME = '99-km3-backup-uplink.rules'
RULE_DIRS = ('/etc/udev/rules.d', '/usr/lib/udev/rules.d')
# Check all supported udev search locations, including same-name /dev/null
# masks. Unselected directories may be unprivileged-owned: absence here is a
# point-in-time guard, not a claim that the whole OS udev policy is hardened.
UDEV_SEARCH_DIRS = ('/etc/udev/rules.d', '/run/udev/rules.d',
                    '/usr/local/lib/udev/rules.d', '/usr/lib/udev/rules.d')
RULE = RULE_DIRS[0] + '/' + RULE_BASENAME
MODES = {PROFILE: 0o600, RULE: 0o644}  # Legacy v1 callers; v2 uses file_mode().
FIELDS = {'schema_version', 'expected_serial', 'iface', 'main_iface', 'direct_iface',
          'usb_vendor', 'usb_product', 'usb_driver', 'usb_id_path', 'usb_interface_number',
          'route_metric', 'dns_priority', 'autoconnect_priority', 'health_url'}


def need(ok, message):
    if not ok:
        raise ValueError('backup uplink: ' + message)


def validate(site):
    need(type(site) is dict and type(site.get('schema_version')) is int and site['schema_version'] in (1, 2), 'unsupported schema')
    fields = FIELDS if site['schema_version'] == 1 else FIELDS | {'udev_rules_dir'}
    need(set(site) == fields, 'unknown/missing site fields')
    if site['schema_version'] == 2:
        need(isinstance(site['udev_rules_dir'], str) and site['udev_rules_dir'] in RULE_DIRS, 'invalid udev_rules_dir')
    for key in ('iface', 'main_iface', 'direct_iface'):
        need(isinstance(site[key], str) and re.fullmatch(r'[A-Za-z][A-Za-z0-9_-]{0,14}', site[key]), 'invalid interface')
    need(len({site[k] for k in ('iface', 'main_iface', 'direct_iface')}) == 3, 'interfaces overlap')
    for key in ('usb_vendor', 'usb_product'):
        need(isinstance(site[key], str) and re.fullmatch('[0-9a-f]{4}', site[key]), 'invalid USB identity')
    need(site['usb_driver'] == 'cdc_ether', 'only reviewed cdc_ether ECM supported')
    need(isinstance(site['usb_interface_number'], str) and re.fullmatch('[0-9a-f]{2}', site['usb_interface_number']), 'invalid USB interface')
    need(isinstance(site['usb_id_path'], str) and re.fullmatch(r'[A-Za-z0-9_.:-]{1,160}', site['usb_id_path']), 'invalid exact USB path')
    for key, high in (('route_metric', 4294967295), ('dns_priority', 32767), ('autoconnect_priority', 999)):
        need(type(site[key]) is int and 1 <= site[key] <= high, 'invalid ' + key)
    need(isinstance(site['expected_serial'], str) and re.fullmatch('[A-Za-z0-9_-]{1,64}', site['expected_serial']), 'invalid serial')
    url = site['health_url']
    need(isinstance(url, str) and len(url) <= 2048 and re.fullmatch(r'https://[A-Za-z0-9.:-]+/[A-Za-z0-9._~/%-]*', url), 'invalid public health URL')
    parsed = urlsplit(url)
    need(parsed.hostname and re.fullmatch(r'[A-Za-z0-9.-]+', parsed.hostname) and not parsed.username and not parsed.password and not parsed.query and not parsed.fragment, 'invalid public health URL')
    need(parsed.port is None or 1 <= parsed.port <= 65535, 'invalid URL port')
    return dict(site)


def load(path):
    # Reject duplicate fields instead of silently choosing one copy.
    def pairs(items):
        result = {}
        for key, value in items:
            need(key not in result, 'duplicate site field')
            result[key] = value
        return result
    path = Path(path).expanduser().resolve()
    need(not path.is_relative_to(Path(__file__).resolve().parent.parent), 'site must be external to the checkout; copy and edit the example outside it')
    with path.open('rb') as stream:
        raw = stream.read(16385)
    need(len(raw) <= 16384, 'site exceeds 16 KiB')
    return validate(json.loads(raw, object_pairs_hook=pairs))


def implementation_sha256():
    return hashlib.sha256((globals().get('_SOURCE') or Path(__file__).read_text()).encode()).hexdigest()


def rule_path(site):
    return site.get('udev_rules_dir', RULE_DIRS[0]) + '/' + RULE_BASENAME


def file_mode(logical):
    need(logical == PROFILE or logical in (directory + '/' + RULE_BASENAME for directory in RULE_DIRS), 'unexpected destination')
    return 0o600 if logical == PROFILE else 0o644


def render(site):
    site = validate(site)
    ident = str(uuid.uuid5(uuid.NAMESPACE_DNS, 'km3.backup-uplink.' + site['expected_serial'] + '.' + site['iface']))
    profile = '''[connection]
id=km3-backup-uplink
uuid={uuid}
type=ethernet
interface-name={iface}
autoconnect=true
autoconnect-priority={autoconnect_priority}

[ethernet]

[ipv4]
method=auto
route-metric={route_metric}
dns-priority={dns_priority}
ignore-auto-dns=false
never-default=false
dhcp-timeout=45

[ipv6]
method=disabled
'''.format(uuid=ident, **site)
    rule = ('ACTION=="add|change|move", SUBSYSTEM=="net", KERNEL=="{iface}", '
            'ENV{{ID_NET_DRIVER}}=="{usb_driver}", ENV{{ID_PATH}}=="{usb_id_path}", '
            'ENV{{ID_USB_INTERFACE_NUM}}=="{usb_interface_number}", '
            'ATTRS{{idVendor}}=="{usb_vendor}", ATTRS{{idProduct}}=="{usb_product}", '
            'ENV{{ID_MM_CANDIDATE}}:="0", ENV{{ID_MM_PORT_IGNORE}}:="1"\n').format(**site)
    return {'profile_uuid': ident, 'files': {PROFILE: profile.encode(), rule_path(site): rule.encode()}}


def checked_parents(logical, p, strict=True):
    """No symlink traversal; selected destinations require existing root parents.

    Shadow lookup deliberately does not repair/reject ownership of other udev
    directories. A missing search directory means its same-name rule is absent.
    """
    for parent in reversed(Path(logical).parents):
        try:
            st = p(str(parent)).lstat()
        except FileNotFoundError:
            need(not strict, 'destination parent missing: ' + str(parent))
            return
        need(stat.S_ISDIR(st.st_mode) and not stat.S_ISLNK(st.st_mode), 'parent is not a real directory: ' + str(parent))
        if strict:
            need(st.st_uid == st.st_gid == 0 and not st.st_mode & 0o022, 'path not root-controlled: ' + str(parent))


def preflight_paths(site, p):
    """Validate the whole pair before publishing either file or arming writes."""
    plan = render(site)
    for logical in plan['files']:
        checked_parents(logical, p)
        if os.path.lexists(p(logical)):
            checked_file(logical, p)
        temporary = logical + '.km3-tmp'
        need(not os.path.lexists(p(temporary)), 'destination temporary path already exists: ' + temporary)
    selected = rule_path(site)
    absent = []
    for directory in UDEV_SEARCH_DIRS:
        logical = directory + '/' + RULE_BASENAME
        if logical == selected:
            continue
        checked_parents(logical, p, strict=False)
        need(not os.path.lexists(p(logical)), 'same-name udev shadow/mask exists: ' + logical)
        absent.append(logical)
    return {'udev_rule_path': selected, 'other_rule_paths_absent': absent}


def checked_file(logical, p):
    checked_parents(logical, p)
    path = p(logical)
    need(stat.S_ISREG(path.lstat().st_mode), 'expected regular file: ' + logical)
    fd = os.open(path, os.O_RDONLY | os.O_NOFOLLOW)
    try:
        st = os.fstat(fd)
        need(stat.S_ISREG(st.st_mode) and st.st_nlink == 1 and st.st_uid == st.st_gid == 0
             and stat.S_IMODE(st.st_mode) == file_mode(logical), 'unsafe file metadata: ' + logical)
        with os.fdopen(fd, 'rb', closefd=False) as stream:
            data = stream.read(16385)
        return data, {'sha256': hashlib.sha256(data).hexdigest(), 'uid': st.st_uid,
                      'gid': st.st_gid, 'mode': stat.S_IMODE(st.st_mode), 'nlink': st.st_nlink,
                      'inode': st.st_ino, 'device': st.st_dev, 'mtime_ns': st.st_mtime_ns}
    finally:
        os.close(fd)


def preserve(site, serial, p, run, active=True):
    plan = render(site)
    need(serial == site['expected_serial'], 'board serial differs from site')
    proof = {'profile_uuid': plan['profile_uuid'], 'files': {}, 'renderer_sha256': implementation_sha256()}
    proof.update(preflight_paths(site, p))
    for name, expected in plan['files'].items():
        try:
            actual, metadata = checked_file(name, p)
        except OSError as exc:
            raise ValueError('backup uplink: missing/unsafe expected file: ' + name) from exc
        need(actual == expected, 'expected file drift: ' + name)
        proof['files'][name] = metadata
    if active:
        result = run(['nmcli', '-g', 'GENERAL.CON-UUID', 'device', 'show', site['iface']])
        output = result.stdout if hasattr(result, 'stdout') else result
        need(output.strip() == plan['profile_uuid'], 'expected connection is not active')
        proof['active_uuid'] = output.strip()
        proof['default_routes'] = check_main_priority(site, run, active_backup=True)
    return proof


def check_main_priority(site, run, active_backup=False):
    result = run(['ip', '-j', '-4', 'route', 'show', 'default'])
    output = result.stdout if hasattr(result, 'stdout') else result
    routes = json.loads(output)
    need(type(routes) is list, 'invalid default-route response')
    main = [route for route in routes if route.get('dev') == site['main_iface']]
    need(main and all(type(route.get('metric', 0)) is int for route in main), 'main default route missing/invalid')
    need(min(route.get('metric', 0) for route in main) < site['route_metric'], 'backup metric must exceed main default metric')
    backup = [route for route in routes if route.get('dev') == site['iface']]
    if active_backup:
        need(backup and all(route.get('metric', 0) == site['route_metric'] for route in backup), 'backup default route missing/metric differs')
    return [route for route in routes if route.get('dev') in (site['main_iface'], site['direct_iface'], site['iface'])]


def provision_files(site, serial, spec, p=Path):
    """Return new persistent bytes, or verify existing bytes without rewriting.

    Install after the direct-link NM reload, without another reload/trigger/up.
    A present partial/drifted pair is never silently replaced.
    """
    plan = render(site)
    need(serial == site['expected_serial'] == spec['expected_serial'], 'board serial differs from site/spec')
    need(site['main_iface'] == spec['uplink_iface'] and site['direct_iface'] == spec['direct_iface'], 'site interfaces differ from provision spec')
    preflight_paths(site, p)
    existing = [os.path.lexists(p(name)) for name in plan['files']]
    if any(existing):
        preserve(site, serial, p, None, active=False)
        return {}
    return plan['files']


def remote_source(path):
    """Embed this exact module for SSH python -c; no installed helper required."""
    source = Path(__file__).read_text()
    return ('import sys, types\n'
            '_uplink = types.ModuleType("board_backup_uplink")\n'
            'sys.modules[_uplink.__name__] = _uplink\n'
            '_uplink._SOURCE = ' + repr(source) + '\n'
            'exec(compile(_uplink._SOURCE, "board_backup_uplink.py", "exec"), _uplink.__dict__)\n' + Path(path).read_text())


def stop_new_backup(site, run):
    """Only undo an unexpectedly activated connection created by this run."""
    result = run(['nmcli', '-g', 'GENERAL.CON-UUID', 'device', 'show', site['iface']], (0, 10))
    output = result.stdout if hasattr(result, 'stdout') else result
    if output.strip() == render(site)['profile_uuid']:
        run(['nmcli', 'connection', 'down', render(site)['profile_uuid']])


def terminate_writer(snapshot):
    """Stop this writer and its in-flight command tree before restoring NM.

    Stopping each parent first prevents it from spawning another writer while
    descendants are collected. A stopped parent cannot reap/reuse its direct
    child's PID. Start-time checks also protect the top-level PID from reuse.
    """
    if Path('/proc/sys/kernel/random/boot_id').read_text().strip() != snapshot['boot_id']:
        return
    def stop(pid, expected_start):
        try:
            prefix = '/proc/' + str(pid)
            start = Path(prefix + '/stat').read_text().rsplit(')', 1)[1].split()[19]
            if start != expected_start:
                return
            os.kill(pid, signal.SIGSTOP)
            children = Path(prefix + '/task/' + str(pid) + '/children').read_text().split()
            for child in children:
                try:
                    child_start = Path('/proc/' + child + '/stat').read_text().rsplit(')', 1)[1].split()[19]
                    stop(int(child), child_start)
                except FileNotFoundError:
                    pass
            os.kill(pid, signal.SIGKILL)
        except (ProcessLookupError, FileNotFoundError):
            pass
    stop(snapshot['pid'], snapshot['pid_start'])


@contextlib.contextmanager
def watchdog_lock(marker, blocking=True):
    """Serialize cancellation with callback entry, including queued callbacks."""
    lock = Path(marker).with_suffix('.lock')
    with lock.open('a') as stream:
        os.fchmod(stream.fileno(), 0o600)
        try:
            fcntl.flock(stream, fcntl.LOCK_EX | (0 if blocking else fcntl.LOCK_NB))
        except BlockingIOError as exc:
            raise ValueError('backup uplink: rollback callback holds transaction lock') from exc
        try:
            yield
        finally:
            fcntl.flock(stream, fcntl.LOCK_UN)


def watchdog_restore(snapshot, run=None, terminate=True):
    with watchdog_lock(snapshot['marker']):
        return watchdog_restore_locked(snapshot, run, terminate)


def watchdog_restore_locked(snapshot, run=None, terminate=True):
    """Independent timer entry: stop timed-out writer, restore only saved paths.

    All backup material stays in the board's root-only maintenance directory.
    The boot/start-time guard prevents PID reuse from targeting another process.
    """
    marker = Path(snapshot['marker'])
    if not marker.exists():
        return []
    # A service queued before successful typed proof must never restore files.
    # Legacy standalone snapshots without this field retain their old contract.
    if snapshot.get('ready_marker') and not Path(snapshot['ready_marker']).exists():
        return []
    marker.with_suffix('.fired').write_text('rollback started\n')
    if terminate:
        terminate_writer(snapshot)
    errors = []
    def attempt(label, operation):
        try:
            operation()
        except Exception as exc:
            errors.append(label + ': ' + str(exc))
    if run is None:
        def run(argv, allowed=(0,)):
            result = subprocess.run(argv, capture_output=True, text=True, timeout=45)
            need(result.returncode in allowed, 'rollback command failed: ' + repr(argv))
            return result.stdout.strip()
    if snapshot.get('new_backup_site'):
        attempt('stop newly created backup connection', lambda: stop_new_backup(snapshot['new_backup_site'], run))
    for name, record in snapshot['files'].items():
        def restore(name=name, record=record):
            target = Path(name)
            if record is None:
                target.unlink(missing_ok=True)
            else:
                tmp = target.with_name(target.name + '.rollback-' + uuid.uuid4().hex)
                try:
                    with tmp.open('xb') as stream:
                        stream.write(Path(record['backup']).read_bytes()); stream.flush(); os.fsync(stream.fileno())
                    os.chown(tmp, record['uid'], record['gid']); tmp.chmod(record['mode'])
                    os.replace(tmp, target)
                finally:
                    tmp.unlink(missing_ok=True)
        attempt(name, restore)
    meta = snapshot['directory']
    attempt('directory metadata', lambda: (os.chown(meta['path'], meta['uid'], meta['gid']), os.chmod(meta['path'], meta['mode'])))
    attempt('reload target connection files', lambda: run(['nmcli', 'connection', 'reload']))
    attempt('restore original direct connection', lambda: run(['nmcli', 'connection', 'up', snapshot['old_uuid']]))
    Path(snapshot['receipt']).write_text(json.dumps({'rollback': 'partial' if errors else 'complete', 'errors': errors}) + '\n')
    return errors


def raw_uint(value):
    need(isinstance(value, str) and re.fullmatch(r'[0-9]{1,20}', value), 'invalid raw uint64')
    number = int(value)
    need(number <= 2**64 - 1, 'raw uint64 overflow')
    return number


def unit_object(unit, run):
    raw = shlex.split(run(['busctl', 'call', 'org.freedesktop.systemd1', '/org/freedesktop/systemd1',
                          'org.freedesktop.systemd1.Manager', 'GetUnit', 's', unit]))
    expected = '/org/freedesktop/systemd1/unit/' + ''.join(
        char if char.isascii() and char.isalnum() else '_{:02x}'.format(ord(char)) for char in unit)
    need(raw == ['o', expected], 'invalid typed unit object')
    return expected


def unit_property(obj, interface, name, run):
    return shlex.split(run(['busctl', 'get-property', 'org.freedesktop.systemd1', obj,
                           'org.freedesktop.systemd1.' + interface, name]))


def idle_unit(obj, run, active, sub):
    need(unit_property(obj, 'Unit', 'Job', run) == ['(uo)', '0', '/'], 'rollback unit has a queued/running job')
    need(unit_property(obj, 'Unit', 'ActiveState', run) == ['s', active]
         and unit_property(obj, 'Unit', 'SubState', run) == ['s', sub], 'rollback unit state differs')


def manager_rows(method, signature, width, run):
    raw = shlex.split(run(['busctl', 'call', 'org.freedesktop.systemd1', '/org/freedesktop/systemd1',
                          'org.freedesktop.systemd1.Manager', method]))
    need(len(raw) >= 2 and raw[0] == signature, 'invalid typed ' + method)
    count = raw_uint(raw[1])
    need(count <= 16384 and len(raw) == 2 + count * width, 'invalid typed row count: ' + method)
    return [raw[2 + index * width:2 + (index + 1) * width] for index in range(count)]


def stopped_units(unit, run):
    # Transient units may be garbage-collected immediately after stop. Typed
    # manager snapshots prove either inactive/dead or absence, without treating
    # an arbitrary GetUnit error as proof of absence.
    names = {unit + '.timer', unit + '.service'}
    for _ in range(2):
        units = manager_rows('ListUnits', 'a(ssssssouso)', 10, run)
        seen = set()
        for row in units:
            if row[0] in names:
                need(row[0] not in seen, 'duplicate owned unit')
                seen.add(row[0])
                need(row[2:5] == ['loaded', 'inactive', 'dead']
                     and row[7:] == ['0', '', '/'], 'rollback unit still active or has a queued/running job')
        jobs = manager_rows('ListJobs', 'a(usssoo)', 6, run)
        need(not any(row[1] in names for row in jobs), 'rollback unit has a queued/running job')


def verify_exec_start(raw, script):
    # ExecStart is an array of (path, argv, ignore_failure, four timestamps,
    # PID, exit code, exit status). Before first use every execution field is 0.
    need(len(raw) == 14 and raw[:4] == ['a(sasbttttuii)', '1', '/usr/bin/python3', '2']
         and raw[4:7] == ['/usr/bin/python3', str(script), 'false']
         and raw[7:] == ['0'] * 7, 'rollback service exact ExecStart argv/state differs')


def verify_timer_deadline(deadline, events, requested_seconds, started_ns, now_ns):
    need(len(deadline) == 2 and deadline[0] == 't', 'invalid typed monotonic deadline')
    deadline_ns = raw_uint(deadline[1]) * 1000
    need(len(events) == 5 and events[:3] == ['a(stt)', '1', 'OnActiveUSec'], 'invalid typed timer events')
    need(raw_uint(events[3]) == requested_seconds * 1000000
         and raw_uint(events[4]) * 1000 == deadline_ns, 'timer duration/deadline differs')
    remaining = deadline_ns - now_ns
    need(deadline_ns >= started_ns + requested_seconds * 1000000000 - 1000000
         and (requested_seconds - 30) * 1000000000 <= remaining <= (requested_seconds + 1) * 1000000000,
         'rollback actual monotonic deadline lacks requested margin')
    return deadline_ns


def arm_watchdog(backup, saved, metadata, directory, old_uuid, boot_id, run, seconds=600, new_backup_site=None):
    need(type(seconds) is int and 180 <= seconds <= 900, 'invalid rollback duration')
    backup = Path(backup)
    unit = 'km3-provision-rollback-' + uuid.uuid4().hex
    marker = backup / 'network-rollback.armed'
    ready = marker.with_suffix('.ready')
    snapshot = {'marker': str(marker), 'receipt': str(backup / 'network-rollback-result.json'),
                'ready_marker': str(ready),
                'pid': os.getpid(), 'pid_start': Path('/proc/self/stat').read_text().rsplit(')', 1)[1].split()[19],
                'boot_id': boot_id, 'old_uuid': old_uuid, 'directory': dict(directory, path='/etc/km3'),
                'new_backup_site': new_backup_site,
                'files': {name: None if data is None else dict(zip(('uid', 'gid', 'mode'), metadata[name]),
                           backup=str(backup / Path(name).relative_to('/'))) for name, data in saved.items()}}
    # snapshot contains paths/metadata only; original bytes stay in board backup.
    script = backup / 'network-rollback.py'
    script.write_text((globals().get('_SOURCE') or Path(__file__).read_text()) + '\nwatchdog_restore(' + repr(snapshot) + ')\n')
    script.chmod(0o700)
    marker.write_text(unit + '\n'); marker.chmod(0o600)
    with watchdog_lock(marker):
        try:
            started_ns = time.clock_gettime_ns(time.CLOCK_MONOTONIC)
            run(['systemd-run', '--unit=' + unit, '--on-active=' + str(seconds) + 's', '--timer-property=AccuracySec=1s', '--', '/usr/bin/python3', str(script)])
            need(run(['systemctl', 'is-active', unit + '.timer']) == 'active', 'rollback timer is not active')
            # Diagnostic only: human formatting is never a safety input.
            run(['systemctl', 'show', unit + '.timer', '--property=NextElapseUSecMonotonic', '--value'])
            timer = unit_object(unit + '.timer', run)
            service = unit_object(unit + '.service', run)
            idle_unit(timer, run, 'active', 'waiting')
            idle_unit(service, run, 'inactive', 'dead')
            verify_exec_start(unit_property(service, 'Service', 'ExecStart', run), script)
            deadline_ns = verify_timer_deadline(
                unit_property(timer, 'Timer', 'NextElapseUSecMonotonic', run),
                unit_property(timer, 'Timer', 'TimersMonotonic', run), seconds,
                started_ns, time.clock_gettime_ns(time.CLOCK_MONOTONIC))
            need(not marker.with_suffix('.fired').exists(), 'automatic rollback has fired')
            ready.write_text('ready\n'); ready.chmod(0o600)
        except Exception as error:
            ready.unlink(missing_ok=True)
            marker.unlink(missing_ok=True)
            try:
                run(['systemctl', 'stop', unit + '.timer', unit + '.service'])
            except Exception as cleanup:
                raise ValueError('backup uplink: timer proof failed; owned-unit cleanup unconfirmed: ' + str(cleanup)) from error
            raise
    return {'unit': unit, 'marker': str(marker), 'ready_marker': str(ready), 'seconds': seconds,
            'deadline_ns': deadline_ns, 'deadline': deadline_ns / 1000000000}


def disarm_watchdog(guard, run):
    marker = Path(guard['marker'])
    with watchdog_lock(marker, blocking=False):
        need(time.clock_gettime_ns(time.CLOCK_MONOTONIC) < guard['deadline_ns'], 'rollback deadline elapsed')
        need(not marker.with_suffix('.fired').exists(), 'automatic rollback has fired')
        run(['systemctl', 'stop', guard['unit'] + '.timer'])
        state = run(['systemctl', 'is-active', guard['unit'] + '.service'], (0, 3, 4))
        need(state in ('inactive', 'unknown'), 'rollback service is running/has fired')
        # Stopping a timer does not cancel an already queued service start job.
        stopped_units(guard['unit'], run)
        need(time.clock_gettime_ns(time.CLOCK_MONOTONIC) < guard['deadline_ns']
             and not marker.with_suffix('.fired').exists(), 'rollback fired/deadline elapsed during cancellation')
        Path(guard['ready_marker']).unlink()
        marker.unlink()
