#!/usr/bin/env python3
"""SSH 内执行的字段迁移/网络置备；私钥只在板上产生与保管。"""
import argparse
import base64
import configparser
import copy
import contextlib
import io
import ctypes
import ctypes.util
import fcntl
import hashlib
import ipaddress
import json
import os
from pathlib import Path
import pwd
import re
import shutil
import stat
import subprocess
import sys
import time
import uuid
import board_backup_uplink as backup_uplink


def need(ok, message):
    if not ok:
        raise ValueError(message)


def sha(data):
    return hashlib.sha256(data).hexdigest()


def json_bytes(value):
    return (json.dumps(value, ensure_ascii=False, indent=2) + '\n').encode()


def protected(path, file=False, migrate=False):
    path = Path(path)
    need(path.is_absolute() and str(path) == os.path.normpath(path), '路径必须为规范绝对路径')
    for item in [*reversed(path.parents), path]:
        if not item.exists() and not item.is_symlink():
            continue
        st = item.lstat()
        legacy = migrate and str(item) in ('/etc/km3', '/etc/km3/device.json')
        need(not stat.S_ISLNK(st.st_mode) and (legacy or (st.st_uid == 0 and not st.st_mode & 0o022)),
             '路径必须由 root 控制且不可组/其他人写：' + str(item))
    if file and path.exists():
        need(path.is_file() and path.stat().st_nlink == 1, '文件类型/链接数不安全')


def merge_config(original, spec):
    """只修改列明字段，原总线映射/未知现场字段/device_id 保持。"""
    config = copy.deepcopy(original)
    need(config['device']['id'] == spec['device_id'], '设备 ID 与预期不同')
    address = ipaddress.IPv4Interface(spec['direct_cidr'])
    need(address.ip not in (address.network.network_address, address.network.broadcast_address), '直连地址不是主机地址')
    need(type(spec['listen_port']) is int and 1 <= spec['listen_port'] <= 65535, '监听端口非法')
    need(re.fullmatch(r'wss://[A-Za-z0-9.-]+(?::[0-9]+)?/[^\s]*', spec['server_url']) is not None,
         '服务端必须是带路径的 WSS URL')
    for key in ('direct_iface', 'uplink_iface'):
        need(re.fullmatch(r'[A-Za-z0-9_-]{1,15}', spec[key]) is not None, '接口名非法')
    need(spec['direct_iface'] != spec['uplink_iface'], '直连与上行接口不能相同')
    root = spec['runtime_root']
    need(re.fullmatch(r'/data/[A-Za-z0-9_/-]+', root) is not None and '..' not in root.split('/'), '运行目录必须在 /data 下')
    cpus = spec['rt_cpus'] + spec['boundary_cpus']
    need(cpus and all(type(c) is int and 0 <= c < 1024 for c in cpus) and len(set(cpus)) == len(cpus), 'CPU 集合必须非空、互斥且无重复')
    need(spec['rt_cpus'] and spec['boundary_cpus'] and type(spec['rt_priority']) is int and 1 <= spec['rt_priority'] <= 90, 'RT 配置超出 unit 限制')
    for key in ('device_key_file', 'authorized_users_file'):
        need(re.fullmatch(r'/etc/km3/[A-Za-z0-9_./-]+', spec[key]) is not None and '..' not in spec[key].split('/'), '安全文件必须在 /etc/km3 下')
    need(spec['device_key_file'] != spec['authorized_users_file'], '密钥/信任文件不可同路径')
    config['schema_version'] = 2
    network = config.setdefault('network', {})
    for old in ('g30_ip', 'g30_port'):
        network.pop(old, None)
    network.update(server_url=spec['server_url'], listen_address=str(address.ip), listen_port=spec['listen_port'],
                   iface_g30=spec['direct_iface'], iface_uplink=spec['uplink_iface'], sync_enabled=False,
                   heartbeat_interval_ms=5000, heartbeat_timeout_ms=30000, status_interval_ms=1000,
                   server_ca_file=spec.get('server_ca_file', ''))
    config.setdefault('ipc', {}).update({name + '_endpoint': 'ipc://' + root + '/ipc/' + name + '.sock'
                     for name in ('command', 'state', 'video')})
    config.setdefault('security', {}).update(authorized_users_file=spec['authorized_users_file'],
          device_key_file=spec['device_key_file'], replay_state_file=root + '/state/replay.json')
    config.setdefault('runtime', {}).update(rt_priority=spec['rt_priority'], rt_cpus=spec['rt_cpus'],
          boundary_cpus=spec['boundary_cpus'], require_realtime=True)
    config.setdefault('time', {})['require_sync_before_signed_ops'] = True
    config.setdefault('storage', {}).update(data_root=root, recording_root=root + '/recordings', recording_enabled=False)
    buses = config.setdefault('bus', {}).setdefault('mock', [])
    mock = {'logical': 'm5-software', 'device': 'software:m5', 'protocol': 'software'}
    need(not any(b.get('logical') == mock['logical'] and b != mock for b in buses), '软件总线标识冲突')
    if mock not in buses:
        buses.append(mock)
    existing = config.get('instances', [])
    need(not existing or all(i.get('model') in ('mock_thruster', 'mock_climber') and
                            i.get('bus') == 'm5-software' for i in existing), '已有实例需要人工审查，不覆盖')
    if not existing:
        config['instances'] = [
        {'instance_id': n, 'runtime_id': runtime, 'inventory_id': 'm5.' + runtime, 'model': model,
         'bus': 'm5-software', 'address': n, 'limits': {'max_percent': 80, 'max_climb_speed_mps': 1},
         'stop_policy_approved': True, 'max_age_ms': 1000, 'completion_basis': 'feedback_reached'}
            for n, runtime, model in [(1, 'thruster.left', 'mock_thruster'), (2, 'climb.main', 'mock_climber')]]
    config.setdefault('drivers', {}).update(queue_capacity=32, max_pending=128)
    return config


def network_files(spec):
    """静态直连地址必须来自置备配置；不生成 DHCP 服务或租约。"""
    address = ipaddress.IPv4Interface(spec['direct_cidr'])
    need(address.ip not in (address.network.network_address, address.network.broadcast_address),
         '直连地址不是主机地址')
    iface = spec['direct_iface']
    need(re.fullmatch(r'[A-Za-z0-9_-]{1,15}', iface) is not None, '接口名非法')
    profile = ('[connection]\nid=km3-direct\nuuid=' + str(uuid.uuid5(uuid.NAMESPACE_DNS, 'km3.direct.' + spec['device_id'])) +
        '\ntype=ethernet\ninterface-name=' + iface + '\nautoconnect=true\nautoconnect-priority=100\n\n[ethernet]\n\n'
        '[ipv4]\nmethod=manual\naddress1=' + str(address) + '\nnever-default=true\nignore-auto-dns=true\n\n'
        '[ipv6]\nmethod=disabled\n')
    return {'/etc/NetworkManager/system-connections/km3-direct.nmconnection': profile.encode()}


def device_key(path, uid, gid):
    """libsodium 原始 64 字节 seed+public，匹配 LoadDeviceKey；只返回公钥。"""
    path = Path(path)
    lib = ctypes.CDLL(ctypes.util.find_library('sodium'))
    need(lib.sodium_init() >= 0, 'libsodium 初始化失败')
    public = ctypes.create_string_buffer(32)
    secret = ctypes.create_string_buffer(64)
    if path.exists():
        st = path.lstat()
        need(stat.S_ISREG(st.st_mode) and not stat.S_ISLNK(st.st_mode) and st.st_nlink == 1 and
             st.st_uid == uid and stat.S_IMODE(st.st_mode) == 0o600, '既有私钥权限/类型不符；不改动')
        raw = path.read_bytes()
        need(len(raw) == 64, '既有私钥必须是 libsodium 原始 64 字节格式')
        seed = ctypes.create_string_buffer(raw[:32], 32)
        need(lib.crypto_sign_seed_keypair(public, secret, seed) == 0 and secret.raw == raw, '既有私钥损坏')
    else:
        need(lib.crypto_sign_keypair(public, secret) == 0, '生成 Ed25519 密钥失败')
        fd = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_EXCL | os.O_NOFOLLOW, 0o600)
        with os.fdopen(fd, 'wb') as out:
            out.write(secret.raw)
            out.flush()
            os.fsync(out.fileno())
        os.chown(path, uid, gid)
    lib.sodium_memzero(secret, 64)
    return base64.b64encode(public.raw).decode()



def dhcp_evidence():
    """仅读取已知dnsmasq/NM配置，输出hash和相关指令，秘密不进入报告。"""
    pending = [Path('/etc/dnsmasq.conf'), Path('/etc/NetworkManager/NetworkManager.conf')]
    for directory in ('/etc/dnsmasq.d', '/etc/NetworkManager/conf.d', '/run/NetworkManager/conf.d'):
        path = Path(directory)
        if path.is_dir():
            pending.extend(p for p in path.iterdir() if p.is_file() and not p.is_symlink())
    result = {'files': {}, 'processes': []}
    seen = set()
    while pending:
        path = pending.pop()
        if path in seen or not path.is_file():
            continue
        need(len(seen) < 128, 'dnsmasq配置引用超过边界，需人工检查')
        seen.add(path)
        data = path.read_bytes()
        directives = []
        for line in data.decode(errors='replace').splitlines():
            line = line.split('#', 1)[0].strip()
            if not line:
                continue
            if re.match(r'(dhcp-range|interface|except-interface|listen-address|bind-interfaces|bind-dynamic|port|dns)\s*=', line):
                directives.append(line)
            if line.startswith('dhcp-range='):
                raise ValueError('既有dnsmasq有DHCP范围配置，需人工确认：' + str(path))
            if line.startswith('dns=') and 'dnsmasq' in line:
                raise ValueError('NetworkManager已启用dnsmasq插件，需人工确认')
            if line.startswith('conf-file='):
                pending.append(Path(line.split('=', 1)[1]))
            if line.startswith('conf-dir='):
                directory = Path(line.split('=', 1)[1].split(',', 1)[0])
                if directory.is_dir():
                    pending.extend(p for p in directory.iterdir() if p.is_file() and not p.is_symlink())
        result['files'][str(path)] = {'sha256': sha(data), 'directives': directives}
    for entry in Path('/proc').iterdir():
        if not entry.name.isdigit():
            continue
        try:
            args = (entry / 'cmdline').read_bytes().decode(errors='replace').split('\0')
            if args and Path(args[0]).name == 'dnsmasq':
                result['processes'].append({'pid': entry.name, 'argv': [a for a in args if a]})
        except OSError:
            pass
    return result


def rollback_provision(saved, metadata, directory, directory_metadata, dhcp_before,
                       dhcp_touched, changed_network, old_uuid, run):
    """每步独立恢复；返回错误集合，调用方据此明确标注partial。"""
    errors = []
    def attempt(label, operation):
        try:
            operation()
        except Exception as error:
            errors.append(label + ': ' + str(error))
    if dhcp_touched:
        attempt('停止新DHCP', lambda: run(['systemctl', 'stop', 'km3-dhcp.service']))
    for path, data in saved.items():
        def restore(path=path, data=data):
            p = Path(path)
            if data is None:
                p.unlink(missing_ok=True)
            else:
                p.write_bytes(data)
                os.chown(p, metadata[path][0], metadata[path][1]);p.chmod(metadata[path][2])
        attempt('恢复文件' + path, restore)
    def restore_directory():
        os.chown(directory, directory_metadata['uid'], directory_metadata['gid'])
        os.chmod(directory, directory_metadata['mode'])
    attempt('恢复目录权限', restore_directory)
    attempt('重新读取单元', lambda: run(['systemctl', 'daemon-reload']))
    if dhcp_touched:
        enabled = dhcp_before.get('UnitFileState')
        if enabled == 'enabled':
            attempt('恢复DHCP启用状态', lambda: run(['systemctl', 'enable', 'km3-dhcp.service']))
        elif enabled in ('disabled', '', None) or dhcp_before.get('LoadState') == 'not-found':
            attempt('恢复DHCP禁用状态', lambda: run(['systemctl', 'disable', 'km3-dhcp.service'], (0, 1)))
        else:
            errors.append('原DHCP启用状态无法自动恢复：' + str(enabled))
        if dhcp_before.get('ActiveState') == 'active':
            attempt('恢复原DHCP运行状态', lambda: run(['systemctl', 'start', 'km3-dhcp.service']))
    if changed_network:
        attempt('重新读取NM连接', lambda: run(['nmcli', 'connection', 'reload']))
        attempt('恢复原直连连接', lambda: run(['nmcli', 'connection', 'up', old_uuid]))
    return errors

def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--apply', action='store_true')
    parser.add_argument('--expected-plan-sha256')
    parser.add_argument('--network-rollback-seconds', type=int, default=600)
    args = parser.parse_args(argv)
    spec = json.load(sys.stdin)
    need(180 <= args.network_rollback_seconds <= 900, '自动网络回滚必须为180..900秒')
    backup_site = spec.get('backup_uplink_site')
    if backup_site is not None:
        backup_uplink.validate(backup_site)
    records = []
    def run(cmd, allowed=(0,), input=None):
        r = subprocess.run(cmd, text=True, input=input, capture_output=True, timeout=45)
        records.append({'argv': cmd, 'rc': r.returncode, 'stdout': r.stdout, 'stderr': r.stderr})
        need(r.returncode in allowed, '命令失败：' + repr(cmd))
        return r.stdout.strip()
    need(os.geteuid() == 0, '板端置备需要 root')
    serial = Path('/proc/device-tree/serial-number').read_text().strip('\0\n')
    need(serial == spec['expected_serial'], '板卡 serial 不匹配')
    boot_id = Path('/proc/sys/kernel/random/boot_id').read_text().strip()
    config_path = Path('/etc/km3/device.json')
    protected(config_path, True, True)
    old_config = config_path.read_bytes()
    candidate = json_bytes(merge_config(json.loads(old_config), spec))
    files = network_files(spec)
    backup_files = backup_uplink.provision_files(backup_site, serial, spec, Path) if backup_site is not None else {}
    files.update(backup_files)
    files[str(config_path)] = candidate
    for path in files:
        protected(path, True, True)
        temporary = Path(path).with_name(Path(path).name + '.km3-tmp')
        protected(temporary, True, True)
        need(not os.path.lexists(temporary), '目标临时文件已存在，拒绝写入：' + str(temporary))
        if path in backup_files:
            need(Path(path).parent.is_dir(), '目标配置目录缺失：' + str(Path(path).parent))
    for path in [spec['authorized_users_file'], str(Path(spec['device_key_file']).parent)]:
        protected(path, path == spec['authorized_users_file'], True)
    services = run(['systemctl', 'show', 'km3-can', 'km3-core', 'km3-rt-controller', 'km3-video', '--property=ActiveState'])
    need(all(x in ('ActiveState=inactive', 'ActiveState=failed', '') for x in services.splitlines()), '置备要求四服务已停机')
    tx = json.loads(run(['ip', '-j', '-s', '-d', 'link', 'show']))
    can = {x['ifname']: {'tx': x.get('stats64', {}).get('tx', {}).get('packets', 0), 'flags': x['flags']}
           for x in tx if x.get('link_type') == 'can'}
    need(all('UP' not in x['flags'] and x['tx'] == 0 for x in can.values()), '置备要求 CAN DOWN/TX0')
    uplink = run(['nmcli', '-g', 'GENERAL.CON-UUID', 'device', 'show', spec['uplink_iface']])
    old_uuid = run(['nmcli', '-g', 'GENERAL.CON-UUID', 'device', 'show', spec['direct_iface']])
    need(re.fullmatch(r'[0-9a-f-]{36}', old_uuid) is not None and old_uuid != uplink, 'eth1 原连接身份不明确')
    uplink_method = run(['nmcli', '-g', 'ipv4.method', 'connection', 'show', uplink])
    need(uplink_method == 'auto', '上行必须保持DHCP auto；拒绝修改')
    if backup_site is not None:
        backup_uplink.check_main_priority(backup_site, run)
    profiles = {}
    old_profile = None
    profile_paths = []
    for directory in ('/etc/NetworkManager/system-connections', '/run/NetworkManager/system-connections'):
        if Path(directory).is_dir():
            profile_paths.extend(Path(directory).iterdir())
    for path in profile_paths:
        if path.is_file() and not path.is_symlink():
            profiles[str(path)] = sha(path.read_bytes())
            c = configparser.ConfigParser(interpolation=None);c.read(path)
            if c.get('connection', 'uuid', fallback='') == old_uuid:
                old_profile = path
    need(old_profile is not None, '未找到 eth1 原连接文件')
    dhcp_before_text = run(['systemctl', 'show', 'km3-dhcp.service', '--property=LoadState,ActiveState,UnitFileState'], (0, 1))
    dhcp_before = dict(line.split('=', 1) for line in dhcp_before_text.splitlines() if '=' in line)
    # 本工具不安装/启动 DHCP，也不创建或改写遗留租约。
    listener = run(['ss', '-H', '-lnt', 'sport', '=', ':' + str(spec['listen_port'])])
    need(not listener.strip(), '路径A TCP监听端口已占用')
    command_line = Path('/proc/self/cmdline').read_bytes().split(b'\0')
    implementation = command_line[2] if len(command_line) > 2 and command_line[1] == b'-c' else Path(__file__).read_bytes()
    plan = {'implementation_sha256': sha(implementation), 'serial': serial, 'boot_id': boot_id, 'device_id': spec['device_id'],
            'config_before_sha256': sha(old_config), 'config_after_sha256': sha(candidate),
            'files_after_sha256': {p: sha(data) for p, data in files.items()},
            'profiles_before_sha256': profiles, 'old_direct_uuid': old_uuid, 'uplink_uuid': uplink, 'uplink_ipv4_method': uplink_method,
            'spec_sha256': sha(json_bytes(spec)), 'can': can,
            'tcp_listener_gate': listener, 'dhcp_service_before': dhcp_before,
            'key_action': '保留既有私钥或仅板上生成64字节Ed25519；只导出公钥',
            'trust_action': '保留既有信任；缺失才建root:km3 0640空version1 keys[]',
            'permissions_before': {name: {'uid': p.stat().st_uid, 'gid': p.stat().st_gid, 'mode': stat.S_IMODE(p.stat().st_mode)} for name, p in (('/etc/km3', Path('/etc/km3')), ('/etc/km3/device.json', config_path))},
            'permissions_after': {'/etc/km3': 'root:km3 0750', '/etc/km3/device.json': 'root:km3 0640'},
            'network_rollback_seconds': args.network_rollback_seconds,
            'backup_uplink': None if backup_site is None else {
                'renderer_sha256': backup_uplink.implementation_sha256(),
                'profile_uuid': backup_uplink.render(backup_site)['profile_uuid'],
                'persistent_action': 'install-for-next-boot' if backup_files else 'preserve-existing-exact',
                'activation': 'none; existing MM handoff requires reviewed recovery transaction'},
            'rollback': '恢复现场config/NMprofile；重新加载连接并激活原eth1 UUID；保留密钥及持久state；不重启NM/eth0；不安装DHCP'}
    plan_hash = sha(json_bytes(plan))
    if not args.apply:
        print(json.dumps({'plan': plan, 'plan_sha256': plan_hash, 'candidate_config': json.loads(candidate),
                          'generated_files': {p: b.decode() for p, b in files.items() if p != str(config_path)}, 'commands': records}, indent=2))
        return 0
    need(args.expected_plan_sha256 == plan_hash, '与审查的 dry-run 不一致，拒绝写入')
    base = Path('/data/km3-maintenance')
    need(base.is_dir(), '维护目录缺失')
    protected(base)
    with (base / 'provision.lock').open('a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        # 锁内重采样整个同一只读计划；变化只拒绝，绝不自动换计划后apply。
        recheck = io.StringIO()
        original_input = sys.stdin
        try:
            sys.stdin = io.StringIO(json.dumps(spec))
            with contextlib.redirect_stdout(recheck):
                main(['--network-rollback-seconds', str(args.network_rollback_seconds)])
        finally:
            sys.stdin = original_input
        rechecked = json.loads(recheck.getvalue())
        records.extend(dict(item, phase='locked-preflight') for item in rechecked['commands'])
        need(rechecked['plan_sha256'] == plan_hash, '锁内完整计划已变化，拒绝写入；重新审查dry-run')
        backup = base / ('framework-' + time.strftime('%Y%m%dT%H%M%SZ', time.gmtime()))
        backup.mkdir(mode=0o700)
        saved = {}
        metadata = {}
        for path in [*files, str(old_profile)]:
            p = Path(path)
            if p.exists():metadata[path] = (p.stat().st_uid, p.stat().st_gid, stat.S_IMODE(p.stat().st_mode))
            saved[path] = p.read_bytes() if p.exists() else None
            if saved[path] is not None:
                dest = backup / p.relative_to('/')
                dest.parent.mkdir(parents=True, exist_ok=True)
                dest.write_bytes(saved[path]);dest.chmod(0o600)
        (backup / 'plan.json').write_bytes(json_bytes(plan))
        changed_network = False
        dhcp_touched = False
        # A scheduling/verification failure is still read-only with respect to
        # managed files. Do not enter file restoration without an armed timer.
        # The independent timer survives loss of SSH and stops this timed-out
        # writer before restoring bytes/metadata and the old direct UUID.
        watchdog = backup_uplink.arm_watchdog(backup, saved, metadata,
            plan['permissions_before']['/etc/km3'], old_uuid, boot_id, run, args.network_rollback_seconds,
            backup_site if backup_files else None)
        try:
            km3 = pwd.getpwnam('km3')
            etc = Path('/etc/km3')
            etc.chmod(0o750);os.chown(etc, 0, km3.pw_gid)
            root = Path(spec['runtime_root'])
            need(not root.is_symlink(), '运行目录不能是链接')
            for path, uid, gid, mode in [(root, km3.pw_uid, km3.pw_gid, 0o750),
                    (root/'ipc', km3.pw_uid, km3.pw_gid, 0o700), (root/'state', km3.pw_uid, km3.pw_gid, 0o700),
                    (root/'logs', km3.pw_uid, km3.pw_gid, 0o750), (root/'recordings', km3.pw_uid, km3.pw_gid, 0o750)]:
                path.mkdir(exist_ok=True);need(path.is_dir() and not path.is_symlink(), '运行子目录类型非法')
                if any(path.iterdir()):
                    need(path.stat().st_uid == uid and stat.S_IMODE(path.stat().st_mode) == mode, '非空既有数据目录权限不同；拒绝重置')
                else:
                    path.chmod(mode);os.chown(path, uid, gid)
            key = Path(spec['device_key_file'])
            key.parent.mkdir(exist_ok=True, mode=0o755);protected(key.parent)
            public = device_key(key, km3.pw_uid, km3.pw_gid)
            trust = Path(spec['authorized_users_file'])
            if not trust.exists():
                with trust.open('xb') as out:out.write(json_bytes({'version': 1, 'keys': []}))
                trust.chmod(0o640);os.chown(trust, 0, km3.pw_gid)
            protected(trust, True)
            need(trust.stat().st_gid == km3.pw_gid and stat.S_IMODE(trust.stat().st_mode) == 0o640, '既有信任文件须root:km3 0640；不自动覆盖')
            for path, data in files.items():
                if path in backup_files:
                    continue  # persistent backup files follow the last NM reload
                dest = Path(path)
                with dest.with_name(dest.name + '.km3-tmp').open('xb') as out:
                    out.write(data);out.flush();os.fsync(out.fileno())
                tmp = dest.with_name(dest.name + '.km3-tmp');tmp.chmod(0o600 if '.nmconnection' in path else 0o640 if path == str(config_path) else 0o644)
                os.chown(tmp, 0, km3.pw_gid if path == str(config_path) else 0);os.replace(tmp, dest)
            changed_network = True
            run(['nmcli', 'connection', 'modify', old_uuid, 'connection.autoconnect', 'no'])
            run(['nmcli', 'connection', 'reload'])
            run(['nmcli', 'connection', 'up', 'km3-direct', 'ifname', spec['direct_iface']])
            run(['systemctl', 'daemon-reload'])
            direct_state = json.loads(run(['ip', '-j', '-4', 'address', 'show', 'dev', spec['direct_iface']]))
            expected_ip = ipaddress.IPv4Interface(spec['direct_cidr'])
            need(any(a.get('local') == str(expected_ip.ip) and a.get('prefixlen') == expected_ip.network.prefixlen
                     for iface in direct_state for a in iface.get('addr_info', [])), 'eth1地址与计划不同')
            # No backup up/reload/udev trigger/unbind. Existing MM ownership is
            # intentionally left to the separately reviewed recovery procedure.
            if backup_site is not None:
                backup_uplink.preflight_paths(backup_site, Path)
            for path, data in backup_files.items():
                dest = Path(path)
                need(not os.path.lexists(dest), '备份上行文件在置备时出现，拒绝覆盖')
                tmp = dest.with_name(dest.name + '.km3-tmp')
                try:
                    with tmp.open('xb') as out:
                        out.write(data); out.flush(); os.fsync(out.fileno())
                    tmp.chmod(backup_uplink.file_mode(path)); os.chown(tmp, 0, 0)
                    os.replace(tmp, dest)
                finally:
                    tmp.unlink(missing_ok=True)
            installed = {path: sha(Path(path).read_bytes()) for path in files}
            need(all(installed[path] == sha(data) for path, data in files.items()), '安装配置hash与计划不符')
            need(run(['nmcli', '-g', 'GENERAL.CON-UUID', 'device', 'show', spec['uplink_iface']]) == uplink, '上行连接变化')
            for path, value in profiles.items():
                if path != str(old_profile) and path not in files:
                    need(sha(Path(path).read_bytes()) == value, '无关 NM profile 变化')
            backup_proof = backup_uplink.preserve(backup_site, serial, Path, run, active=False) if backup_site is not None else None
            backup_uplink.disarm_watchdog(watchdog, run)
            result = {'exit_code': 0, 'plan_sha256': plan_hash, 'backup': str(backup),
                      'device_id': spec['device_id'], 'installed_files_sha256': installed,
                      'device_public_key_base64': public,
                      'device_public_key_sha256': sha(base64.b64decode(public)), 'commands': records,
                      'backup_uplink_persistent': backup_proof,
                      'network_rollback': {'unit': watchdog['unit'], 'seconds': watchdog['seconds'], 'cancelled_after_checks': True}}
        except Exception as exc:
            backup_stop_errors = []
            if backup_files:
                try:
                    backup_uplink.stop_new_backup(backup_site, run)
                except Exception as error:
                    backup_stop_errors.append('停止本次新增备份连接失败：' + str(error))
            errors = rollback_provision(saved, metadata, Path('/etc/km3'),
                plan['permissions_before']['/etc/km3'], dhcp_before, dhcp_touched,
                changed_network, old_uuid, run)
            errors.extend(backup_stop_errors)
            if watchdog is not None and not errors:
                try:
                    backup_uplink.disarm_watchdog(watchdog, run)
                except Exception as error:
                    errors.append('自动回滚取消失败：' + str(error))
            try:
                observed = run(['systemctl', 'show', 'km3-dhcp.service', '--property=LoadState,ActiveState,UnitFileState,MainPID'], (0, 1))
            except Exception as error:
                observed = str(error)
                errors.append('回滚后状态读取失败：' + str(error))
            result = {'exit_code': 1, 'error': str(exc), 'rollback': 'partial' if errors else 'complete',
                      'rollback_errors': errors, 'rollback_dhcp_observed': observed,
                      'backup': str(backup), 'commands': records,
                      'next_action': 'STOP，主会话核对进程/文件/租约/网络，不自动重试' if errors else '保持停止，重新审查'}
        (backup / 'receipt.json').write_bytes(json_bytes(result))
        print(json.dumps(result, indent=2))
        return result['exit_code']


if __name__ == '__main__':
    try:
        sys.exit(main())
    except Exception as error:
        print(json.dumps({'exit_code': 1, 'error': str(error)}));sys.exit(1)
