#!/usr/bin/env python3
"""板端受限部署事务。通过 SSH python3 -c 传入，无额外板端依赖。

System 是唯一外部命令边界；离线测试用临时 root 与 fake System 替换，绝不触碰宿主系统。
"""
import argparse
import fcntl
import hashlib
import grp
import io
import json
import os
from pathlib import Path, PurePosixPath
import platform
import pwd
import re
import shutil
import stat
import struct
import subprocess
import sys
import tarfile
import tempfile
import time
import uuid
import board_backup_uplink as backup_uplink

SERVICE_BINS = ('km3-rt-controller', 'km3-core', 'km3-video')
CLEAR_ESTOP = 'km3-clear-estop-latch'
BINS = (*SERVICE_BINS, CLEAR_ESTOP)
UNITS = ('km3-can.service', 'km3-core.service', 'km3-rt-controller.service', 'km3-video.service')
LIB = 'hwtools/drivers/pmp4010/libpmp4010_velocity.so'
RULE = '70-km3-serial.rules'
LIMIT = 256 * 1024 * 1024
LIMITATIONS = ['已实现 core/video、签名准入与软件 mock 框架；真实执行器未接入/未验收',
               '正式 PMP4010 driver 不构建；生产 OD 守卫保持，禁止启用 SYNC/NMT/实物动作',
               '默认只读；--apply 默认不启动，显式 --activate 才启用/启动四服务；CAN 仅接口配置']


class DeployError(RuntimeError):
    pass


def require(ok, message):
    if not ok:
        raise DeployError(message)


def token(value, label='版本'):
    require(bool(re.fullmatch(r'[A-Za-z0-9][A-Za-z0-9._-]{0,95}', value))
            and value not in ('.', '..'), label + '只允许字母数字、点、横线、下划线，最长 96 字符')
    return value


def validate_device_id(value):
    try:
        token(value, '设备 ID')
    except DeployError as exc:
        raise DeployError(str(exc) + '；示例：km3-test-001') from exc
    parts = value.split('-')
    require('REPLACE' not in value and len(parts) >= 3 and bool(parts[0]) and
            parts[-2] in ('test', 'demo', 'prod') and
            bool(re.fullmatch(r'[0-9]+', parts[-1])),
            '设备 ID 格式非法，示例：km3-test-001（环境为 test、demo 或 prod，末段为数字）')
    return value


def device_id_from_serial(serial):
    require(bool(serial), '无法读取板卡 serial，请显式 --device-id，例如 km3-test-001')
    # 十六进制 serial 直接转换；其他或过长 serial 用 SHA256 确定性映射到十进制。
    number = int(serial, 16) if re.fullmatch(r'[0-9a-fA-F]{1,64}', serial) else int(hashlib.sha256(serial.encode()).hexdigest(), 16)
    return validate_device_id('km3-test-' + str(number))


def safe_path(value):
    require(bool(re.fullmatch(r'/[A-Za-z0-9_./-]+', value)) and
            str(PurePosixPath(value)) == value and '..' not in value.split('/') and
            value not in ('/', '/data') and not value.startswith(('/data/', '/proc/', '/sys/', '/dev/')),
            '数据源必须是规范的绝对挂载路径，禁止根目录、/data、特殊路径或 shell 字符')
    return value


def digest(data):
    return hashlib.sha256(data).hexdigest()


def elf_check(data, name):
    require(len(data) >= 64 and data[:6] == b'\x7fELF\x02\x01' and
            struct.unpack_from('<H', data, 18)[0] == 183, name + ' 不是 AArch64 ELF64')
    require(not any(s in data for s in (b'libasan.so', b'libtsan.so', b'libubsan.so',
                                         b'__asan_init', b'__tsan_init', b'__ubsan_handle')),
            name + ' 含 sanitizer，禁止部署')


def elf_needed(data):
    """读取 ELF64 little-endian 动态段依赖，不运行产物；无 section 表时保留空列表。"""
    elf_check(data, 'ELF')
    offset = struct.unpack_from('<Q', data, 40)[0]
    size, count = struct.unpack_from('<HH', data, 58)
    if not offset or not count:
        return []
    require(size >= 64 and offset + size * count <= len(data), 'ELF section table 越界')
    sections = [struct.unpack_from('<IIQQQQIIQQ', data, offset + i * size) for i in range(count)]
    needed = []
    for section in sections:
        if section[1] != 6:
            continue
        require(section[6] < count, 'ELF string table 越界')
        strings = sections[section[6]]
        table = data[strings[4]:strings[4] + strings[5]]
        require(section[4] + section[5] <= len(data), 'ELF dynamic table 越界')
        for pos in range(section[4], section[4] + section[5], 16):
            tag, value = struct.unpack_from('<qQ', data, pos)
            if tag == 1:
                require(value < len(table), 'ELF NEEDED 越界')
                needed.append(table[value:].split(b'\0', 1)[0].decode('ascii'))
    return needed


def unpack(blob, expected):
    require(len(blob) <= LIMIT and digest(blob) == expected, '部署包 SHA256 不匹配或超过 256 MiB')
    files = {}
    with tarfile.open(fileobj=io.BytesIO(blob), mode='r:*') as archive:
        total = 0
        for item in archive:
            name = item.name
            parts = PurePosixPath(name).parts
            require(item.isfile() and not name.startswith('/') and '..' not in parts and
                    str(PurePosixPath(name)) == name and name not in files and
                    not item.mode & 0o7000, '包路径/类型/权限非法：' + name)
            require(all(re.fullmatch(r'[A-Za-z0-9_.-]+', p) for p in parts), '包路径包含非法字符')
            total += item.size
            require(total <= LIMIT, '部署包解压后超过 256 MiB')
            files[name] = (archive.extractfile(item).read(), item.mode)
    require('manifest.json' in files, '包缺 manifest.json')
    manifest = json.loads(files['manifest.json'][0])
    token(manifest['version'])
    require(manifest.get('schema') == 1 and manifest.get('sanitizer') == 'none', 'manifest 格式/sanitizer 错误')
    require(set(files) == set(manifest['files']) | {'manifest.json'}, 'manifest 文件枚举不匹配')
    for name, meta in manifest['files'].items():
        data, mode = files[name]
        require(meta == {'sha256': digest(data), 'size': len(data), 'mode': mode}, '文件 hash/size/mode 不匹配：' + name)
    for name in (*BINS, LIB):
        require(name in files, '包缺必要产物：' + name)
        elf_check(files[name][0], name)
    for name in BINS:
        require(files[name][1] == 0o755, '服务程序缺执行权限：' + name)
    require(all('units/' + u in files for u in UNITS) and 'device.json' in files and RULE in files,
            '包缺配置模板、串口规则或 systemd 单元')
    for name, (data, mode) in files.items():
        require(not mode & 0o022, 'release产物权限不可组/其他人写：' + name)
        if data.startswith(b'\x7fELF'):
            elf_check(data, name)
    return manifest, files


class System:
    def __init__(self, root='/'):
        self.root = Path(root)
        self.commands = []
        self.command_results = []

    def p(self, path):
        return self.root / path.lstrip('/')

    def run(self, args, allowed=(0,), **kwargs):
        self.commands.append(list(args))
        result = subprocess.run(args, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                text=True, timeout=kwargs.pop('timeout', 30), **kwargs)
        self.command_results.append({'argv': list(args), 'exit_code': result.returncode,
                                     'stdout': result.stdout, 'stderr': result.stderr})
        require(result.returncode in allowed, '命令失败 rc={}：{}\n{}'.format(
            result.returncode, ' '.join(args), result.stderr[-4000:]))
        return result

    def mounts(self):
        result = []
        for line in self.p('/proc/self/mountinfo').read_text().splitlines():
            fields = line.split()
            sep = fields.index('-')
            decode = lambda s: re.sub(r'\\([0-7]{3})', lambda m: chr(int(m[1], 8)), s)
            result.append({'target': decode(fields[4]), 'root': decode(fields[3]),
                           'options': fields[5].split(','), 'fstype': fields[sep + 1],
                           'source': decode(fields[sep + 2]), 'device': fields[2]})
        return result

    def disk_uuid(self, mount):
        result = self.run(['blkid', '-c', '/dev/null', '-s', 'UUID', '-o', 'value', '--', mount['source']], allowed=(0, 2))
        value = result.stdout.strip()
        require(result.returncode == 0 and bool(re.fullmatch(r'[A-Za-z0-9-]+', value)),
                '无法读取磁盘稳定 UUID：' + mount['source'])
        return value

    def matches_disk(self, spec, mount, disk_uuid):
        if spec.startswith('UUID='):
            return spec[5:] == disk_uuid
        path = spec
        for prefix, directory in (('LABEL=', 'by-label'), ('PARTUUID=', 'by-partuuid'), ('PARTLABEL=', 'by-partlabel')):
            if spec.startswith(prefix):
                path = '/dev/disk/' + directory + '/' + spec[len(prefix):]
        if not path.startswith('/dev/'):
            return False
        try:
            device = self.p(path).stat()
            return stat.S_ISBLK(device.st_mode) and '{}:{}'.format(os.major(device.st_rdev), os.minor(device.st_rdev)) == mount['device']
        except OSError:
            return False

    def facts(self):
        serial = ''
        for path in ('/proc/device-tree/serial-number', '/sys/firmware/devicetree/base/serial-number'):
            if self.p(path).exists():
                serial = self.p(path).read_text().strip('\0\n ')
                break
        services = {}
        for unit in UNITS:
            r = self.run(['systemctl', 'show', unit, '--property=LoadState,ActiveState,SubState,UnitFileState,MainPID', '--no-pager'], allowed=(0, 1))
            require(r.returncode == 0 or 'LoadState=not-found' in r.stdout, '无法读取 systemd 状态：' + r.stderr)
            services[unit] = dict(line.split('=', 1) for line in r.stdout.splitlines() if '=' in line)
        processes = []
        for entry in self.p('/proc').iterdir():
            if not entry.name.isdigit() or int(entry.name) == os.getpid():
                continue
            try:
                exe = os.readlink(entry / 'exe')
                comm = (entry / 'comm').read_text().strip()
                if exe.startswith('/opt/km3/') or comm.startswith(('km3-', 'pmp4010')) or 'pmp4010' in exe:
                    processes.append({'pid': entry.name, 'exe': exe, 'comm': comm,
                                      'executable_sha256': digest((entry / 'exe').read_bytes())})
                else:
                    args = (entry / 'cmdline').read_bytes().decode(errors='replace').split('\0')
                    if any(a.startswith('/opt/km3/') or re.fullmatch(r'(?:.*/)?pmp4010[^ /]*\.py', a) for a in args):
                        processes.append({'pid': entry.name, 'exe': exe, 'comm': comm,
                                      'executable_sha256': digest((entry / 'exe').read_bytes())})
            except (FileNotFoundError, ProcessLookupError, PermissionError):
                continue
        can_state = {}
        net = self.p('/sys/class/net')
        if net.is_dir():
            for item in net.iterdir():
                if (item / 'type').read_text().strip() != '280':  # Linux ARPHRD_CAN
                    continue
                flags = int((item / 'flags').read_text().strip(), 16)
                can_state[item.name] = {'tx_packets': int((item / 'statistics/tx_packets').read_text()),
                                        'flags': ['UP'] if flags & 1 else [],
                                        'operstate': (item / 'operstate').read_text().strip()}
        return {'can_state': can_state, 'architecture': platform.machine(), 'kernel': platform.release(), 'serial': serial,
                'boot_id': self.p('/proc/sys/kernel/random/boot_id').read_text().strip(),
                'services': services, 'processes': processes, 'uid': os.geteuid()}

    def owner(self):
        try:
            user = pwd.getpwnam('km3')
        except KeyError:
            groups = []
            for group in ('dialout', 'video'):
                try:
                    grp.getgrnam(group)
                    groups.append(group)
                except KeyError:
                    pass
            args = ['useradd', '--system', '--user-group', '--no-create-home', '--shell', '/usr/sbin/nologin']
            if groups:
                args.extend(['--groups', ','.join(groups)])
            self.run(args + ['km3'])
            user = pwd.getpwnam('km3')
        require(user.pw_uid != 0, 'km3 业务用户不能为 root')
        return user.pw_uid, user.pw_gid

    def validate(self, stage, config):
        names = [p.relative_to(stage).as_posix() for p in stage.rglob('*')
                 if p.is_file() and p.read_bytes()[:4] == b'\x7fELF']
        for name in names:
            # 仅对已核验包内可信 ELF 做 ldd，不执行板上未知旧程序。
            r = self.run(['runuser', '-u', 'km3', '--', 'ldd', str(stage / name)], allowed=(0, 1))
            require(r.returncode == 0 and 'not found' not in r.stdout + r.stderr,
                    '动态运行依赖不满足：' + name + '\n' + r.stdout + r.stderr)
        self.run(['runuser', '-u', 'km3', '--', str(stage / BINS[0]),
                  '--config', str(config), '--require-config', '--validate-config-only'])

    def log_owner(self, owner):
        try:
            return owner[0], grp.getgrnam('km3').gr_gid
        except KeyError as exc:
            raise DeployError('km3 组不存在，无法准备服务日志') from exc

    def failpoint(self, phase):
        pass


class Board:
    def __init__(self, system, backup_uplink_site=None):
        self.s = system
        self.events = []
        self.backup_uplink_site = backup_uplink.validate(backup_uplink_site) if backup_uplink_site is not None else None

    def preserve_backup_uplink(self, serial):
        try:
            return backup_uplink.preserve(self.backup_uplink_site, serial, self.p, self.s.run)
        except (ValueError, OSError) as exc:
            raise DeployError(str(exc)) from exc

    def p(self, path):
        return self.s.p(path)

    def no_links(self, path):
        path = self.p(path)
        while path != self.s.root and path != path.parent:
            require(not path.is_symlink(), '路径含符号链接，拒绝操作：' + str(path))
            path = path.parent

    @staticmethod
    def check_preserved_can(facts, before=None):
        can = facts.get('can_state')
        require(can and all(c.get('tx_packets') == 0 and 'UP' not in c.get('flags', [])
                            and c.get('operstate', 'down') == 'down' for c in can.values()),
                '保留CAN模式要求全部CAN DOWN/TX0')
        unit = facts['services']['km3-can.service']
        require(unit.get('ActiveState') == 'active' and unit.get('SubState') == 'exited',
                '保留CAN模式要求km3-can已active/exited；不得启动或重启CAN')
        if before is not None:
            require(can == before['can_state'] and unit == before['services']['km3-can.service'],
                    '保留CAN模式检测到CAN或CAN服务状态变化')

    def snapshot(self, source, activate=False, preserve_can_state=False):
        safe_path(source)
        self.no_links(source)
        for path in ('/opt/km3', '/opt/km3/releases', '/opt/km3/.deploy-journal.json', '/etc/km3', '/data', '/etc/udev/rules.d', '/etc/systemd/system',
                     '/etc/systemd/system/local-fs.target.wants'):
            self.no_links(path)
        facts = self.s.facts()
        mounts = self.s.mounts()
        facts['mounts'] = mounts
        facts['limitations'] = LIMITATIONS
        blockers = []
        if self.backup_uplink_site is not None:
            try:
                facts['backup_uplink_preserved'] = self.preserve_backup_uplink(facts['serial'])
            except DeployError as exc:
                blockers.append(str(exc))
        if preserve_can_state:
            require(activate, '保留CAN模式必须同时指定--activate')
            self.check_preserved_can(facts)
        if facts['architecture'] not in ('aarch64', 'arm64'):
            blockers.append('目标架构不是 aarch64')
        if facts['uid'] != 0:
            blockers.append('安装需要有 root 权限的维护 SSH 用户；业务用户仍是 km3')
        managed = {str(v.get('MainPID', '0')) for v in facts['services'].values()}
        unmanaged = [p for p in facts['processes'] if str(p['pid']) not in managed]
        if (unmanaged if activate else facts['processes']) or any(
                v.get('ActiveState') not in (('inactive', 'failed', 'active', None) if activate else ('inactive', 'failed', None))
                for v in facts['services'].values()):
            blockers.append('存在运行中/过渡状态 KM3 服务或业务/维护进程，请现场自行停机后重试')
        current = self.p('/opt/km3/current')
        state = '首次安装'
        if current.is_symlink():
            try:
                target = current.resolve(strict=True)
                require(target.parent == self.p('/opt/km3/releases').resolve() and target.is_dir(), 'current 目标越界')
                self.no_links('/opt/km3/releases/' + target.name + '/manifest.json')
                m = json.loads((target / 'manifest.json').read_text())
                token(m['version'])
                require(target.name == m['version'], 'current 与 manifest 版本不一致')
                for name in (*SERVICE_BINS, LIB, *((CLEAR_ESTOP,) if CLEAR_ESTOP in m['files'] else ())):
                    self.no_links('/opt/km3/releases/' + target.name + '/' + name)
                    require((target / name).is_file() and digest((target / name).read_bytes()) == m['files'][name]['sha256'],
                            'current 必要产物损坏：' + name)
                self.no_links('/etc/km3/device.json')
                self.no_links('/opt/km3/releases/' + target.name + '/manifest.json')
                require(self.p('/etc/km3/device.json').is_file() and all(
                    self.unit_existing(u) for u in UNITS), '已有安装缺配置/单元')
                facts['current'] = m['version']
                state = '完整已有安装'
            except (OSError, ValueError, KeyError, DeployError) as exc:
                blockers.append('已有安装不完整或来源未知：' + str(exc))
        elif current.exists():
            blockers.append('current 不是符号链接，禁止覆盖')
        else:
            # 空的目录骨架允许重试；未知文件、配置、单元不自动接管。
            unknown = []
            for base in ('/opt/km3', '/etc/km3'):
                if self.p(base).exists():
                    for child in self.p(base).iterdir():
                        if getattr(self, 'stage', None) == child:
                            continue
                        if base == '/opt/km3' and child.name in ('releases', '.deploy-lock', '.deploy-journal.json'):
                            continue
                        unknown.append(str(child))
            releases = self.p('/opt/km3/releases')
            if releases.exists() and any(releases.iterdir()):
                unknown.append(str(releases))
            unknown.extend(u for u in UNITS if self.unit_existing(u))
            if unknown:
                blockers.append('无完整 current 但存在未接管数据/单元：' + ', '.join(unknown))
        try:
            storage = self.storage(source, mounts)
            facts['storage_plan'] = storage
            usage = shutil.disk_usage(self.p(source))
            facts['data_disk'] = {'mount': source, 'uuid': storage['uuid'], 'total_bytes': usage.total, 'free_bytes': usage.free}
        except DeployError as exc:
            blockers.append(str(exc))
        facts.update({'installation': state, 'blockers': blockers, 'ready': not blockers})
        return facts

    def unit_existing(self, unit):
        return any(os.path.lexists(self.p(base + '/' + unit)) for base in
                   ('/etc/systemd/system', '/run/systemd/system', '/usr/lib/systemd/system', '/lib/systemd/system'))

    @staticmethod
    def disk(mount):
        return mount and mount['fstype'] in ('ext4', 'xfs', 'btrfs') and 'rw' in mount['options'] and mount['source'].startswith('/dev/')

    def persistent_disk(self, target, mount, disk_uuid):
        fstab = self.p('/etc/fstab')
        records = []
        if fstab.exists():
            for line in fstab.read_text().splitlines():
                if not line.strip() or line.lstrip().startswith('#'):
                    continue
                fields = line.split()
                if len(fields) >= 4 and fields[1] == target:
                    records.append(fields)
        if records:
            require(len(records) == 1 and self.s.matches_disk(records[0][0], mount, disk_uuid),
                    'fstab 持久挂载与当前磁盘 UUID/设备不一致：' + target)
            return
        name = '-'.join(''.join(chr(c) if chr(c).isalnum() or chr(c) in '_.' else '\\x%02x' % c
                               for c in part.encode()) for part in target.strip('/').split('/')) + '.mount'
        # 仅采信可直接核对 What/Where 的静态 mount unit；不推断动态生成器配置。
        for base in ('/etc/systemd/system', '/usr/lib/systemd/system', '/lib/systemd/system'):
            path = self.p(base + '/' + name)
            if path.is_file() and not path.is_symlink():
                text = path.read_text()
                what = re.findall(r'^What=(.+)$', text, re.M)
                where = re.findall(r'^Where=(.+)$', text, re.M)
                require(len(what) == len(where) == 1 and where[0] == target and
                        self.s.matches_disk(what[0], mount, disk_uuid),
                        '原 mount unit 持久配置与当前磁盘不一致：' + target)
                return
        raise DeployError('源磁盘当前已挂载，但未找到可核对的持久配置：' + target + '；请管理员先固定原挂载，工具不会修改 fstab')

    def storage(self, source, mounts):
        data = next((m for m in mounts if m['target'] == '/data'), None)
        selected = next((m for m in mounts if m['target'] == source), None)
        marker = self.p('/etc/km3/data-binding.json')
        require(self.disk(selected), '数据源必须是已挂载可写 ext4/xfs/btrfs 块设备根：' + source)
        source_uuid = self.s.disk_uuid(selected)
        self.persistent_disk(source, selected, source_uuid)
        require(not any(m['target'] in ('/', '/userdata', '/usr', '/var', '/home', '/boot') and
                        m['device'] == selected['device'] for m in mounts), '数据源与系统根/数据分区是同一设备，拒绝伪装系统分区')
        if data:
            require(self.disk(data), '/data 不是可写独立块设备数据挂载')
            require(self.disk(selected) and selected['device'] == data['device'],
                    '/data 与所选数据源不是同一已挂载磁盘，拒绝静默使用另一数据盘')
            if marker.exists():
                self.no_links('/etc/km3/data-binding.json')
                binding = json.loads(marker.read_text())
                require(binding['source'] == source and binding.get('uuid') == source_uuid and self.disk(selected) and
                        selected['device'] == data['device'] and
                        data['root'] == selected['root'].rstrip('/') + '/km3-data',
                        '/data 挂载与专属数据绑定记录冲突')
            else:
                require(data['root'] == selected['root'] == '/',
                        '/data 是未知子目录 bind，缺专属记录，拒绝接管')
                self.persistent_disk('/data', data, source_uuid)
            return {'kind': 'reuse', 'target': '/data', 'source': data['source'], 'uuid': source_uuid}
        require(self.disk(selected), '数据源必须是已挂载可写 ext4/xfs/btrfs 块设备根：' + source)
        require(selected['root'] == '/', '数据源必须是磁盘文件系统根，不能是另一个 bind 子目录')
        require(source not in ('/opt', '/etc', '/usr', '/var', '/boot', '/home', '/userdata') and
                not source.startswith(('/opt/', '/etc/', '/usr/', '/var/', '/boot/', '/home/', '/userdata/')),
                '拒绝把系统分区作为业务数据盘')
        require(not self.p('/data').exists() or (self.p('/data').is_dir() and not any(self.p('/data').iterdir())),
                '/data 非空，bind 会隐藏现有数据，拒绝安装')
        for m in mounts:
            require(not m['target'].startswith('/data/'), '/data 下已有挂载，拒绝遮盖')
        fstab = self.p('/etc/fstab')
        if fstab.exists():
            require(not any(len(line.split()) >= 2 and line.split()[1] == '/data'
                            for line in fstab.read_text().splitlines() if line.strip() and not line.lstrip().startswith('#')),
                    'fstab 已定义 /data，请先由现场管理员核对挂载')
        require(not self.unit_existing('data.mount'), '已有 data.mount 与新数据绑定冲突')
        self.no_links(source + '/km3-data')
        directory = self.p(source + '/km3-data')
        require(not directory.exists() or (directory.is_dir() and not any(directory.iterdir())),
                '数据源 km3-data 已有未接管数据，拒绝覆盖')
        return {'kind': 'bind', 'source': source, 'directory': source + '/km3-data', 'target': '/data', 'uuid': source_uuid}

    def apply(self, source, blob, package_hash, device_id='', expected_identity=None, activate=False, preserve_can_state=False, initialize_security_state=False):
        require(not initialize_security_state or activate, '--initialize-security-state要求--activate')
        if device_id:
            validate_device_id(device_id)
        manifest, files = unpack(blob, package_hash)
        helper_hash = manifest['source'].get('files', {}).get('tools/board_backup_uplink.py')
        require(helper_hash is None or helper_hash == backup_uplink.implementation_sha256(), '部署包与传入的备份上行 helper SHA256 不一致')
        version = manifest['version']
        before = self.snapshot(source, activate, preserve_can_state)
        if expected_identity is not None:
            require((before['serial'], before['boot_id']) == tuple(expected_identity),
                    '目标 serial/boot_id 与构建前预检不同，拒绝写入；请重新检查目标')
        if activate:
            require(before.get('can_state') and all(item.get('tx_packets') == 0 for item in before['can_state'].values()), '本次mock启动要求全部CAN TX为0')
        require(before['ready'], '预检拒绝：' + '；'.join(before['blockers']))
        if not self.p('/etc/km3/device.json').exists() and not device_id:
            device_id_from_serial(before['serial'])
        release = self.p('/opt/km3/releases/' + version)
        require(not os.path.lexists(release), '同名版本已存在，禁止覆盖：' + version)
        self.p('/opt/km3').mkdir(mode=0o755, parents=True, exist_ok=True)
        lock_path = self.p('/opt/km3/.deploy-lock')
        self.no_links('/opt/km3/.deploy-lock')
        with lock_path.open('a') as lock:
            try:
                fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
            except BlockingIOError:
                raise DeployError('另一部署正在进行，请稍后重试')
            # 锁内重检，避免两次本工具同时提交。
            locked = self.snapshot(source, activate, preserve_can_state)
            require((locked['serial'], locked['boot_id']) == (before['serial'], before['boot_id']), '锁内目标身份变化，停止安装')
            require(locked['ready'], '锁内预检拒绝：' + '；'.join(locked['blockers']))
            require(not os.path.lexists(release), '锁内同名版本已存在，禁止覆盖：' + version)
            return self.install(locked, source, manifest, files, package_hash, device_id, activate, preserve_can_state, initialize_security_state)

    def install(self, before, source, manifest, files, package_hash, device_id, activate=False, preserve_can_state=False, initialize_security_state=False):
        version = manifest['version']
        managed_units = tuple(u for u in UNITS if not preserve_can_state or u != 'km3-can.service')
        stop_units = [u for u in ('km3-video.service', 'km3-core.service', 'km3-rt-controller.service', 'km3-can.service') if u in managed_units]
        start_units = [u for u in ('km3-can.service', 'km3-rt-controller.service', 'km3-core.service', 'km3-video.service') if u in managed_units]
        base = self.p('/opt/km3')
        releases = base / 'releases'
        releases.mkdir(mode=0o755, exist_ok=True)
        stage = Path(tempfile.mkdtemp(prefix='.km3-stage-', dir=base))
        stage.chmod(0o755)
        self.stage = stage
        release = releases / version
        current = base / 'current'
        old = os.readlink(current) if current.is_symlink() else None
        created = []
        created_log_identities = {}
        log_metadata = []
        mounted = False
        committed = False
        release_created = False
        reloaded = False
        replaced_units = {}
        unit_metadata = {}
        services_stopped = False
        link = base / ('.current-' + uuid.uuid4().hex)
        receipt = {'version': version, 'package_sha256': package_hash, 'source': manifest['source'],
                   'serial': before['serial'], 'boot_id': before['boot_id'], 'previous': before.get('current'),
                   'events': self.events, 'rollback': '无需回退', 'exit_code': 1,
                   'preserve_can_state': preserve_can_state, 'log_metadata_before': []}
        journal = base / '.deploy-journal.json'

        def write_journal():
            temporary = base / ('.journal-' + uuid.uuid4().hex + '.tmp')
            try:
                fd = os.open(temporary, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
                with os.fdopen(fd, 'w') as out:
                    out.write(json.dumps(receipt, ensure_ascii=False, indent=2) + '\n')
                    out.flush()
                    os.fsync(out.fileno())
                os.replace(temporary, journal)
            finally:
                if temporary.exists():
                    temporary.unlink()

        def phase(name):
            receipt['phase'] = name
            self.events.append({'phase': name, 'time': time.time()})
            write_journal()
            self.s.failpoint(name)

        def mkdir(path, owner=None):
            if not path.exists():
                path.mkdir(mode=0o755, parents=True)
                created.append(('dir', path))
                if owner:
                    os.chown(path, *owner)
            else:
                require(path.is_dir() and not path.is_symlink(), '既有目录类型不正确：' + str(path))

        def put(path, data, mode=0o644, owner=None):
            require(not os.path.lexists(path), '文件已存在，拒绝覆盖：' + str(path))
            with path.open('xb') as out:
                out.write(data)
            created.append(('file', path))
            path.chmod(mode)
            if owner:
                os.chown(path, *owner)

        try:
            phase('包已核验')
            for name, (data, mode) in files.items():
                path = stage / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(data)
                path.chmod(mode)
            owner = self.s.owner()
            phase('基础用户已就绪')
            # 整个release及其依赖从创建起只由root写；业务用户仅read/exec。
            # 不得先chown业务用户再收回，避免root入口存在可写竞态窗口。
            for path in stage.rglob('*'):
                os.chown(path, os.geteuid(), os.getegid())
                if path.is_dir():
                    path.chmod(0o755)
            os.chown(stage, os.geteuid(), os.getegid())
            for parent in (self.p('/opt'), base, releases):
                self.no_links('/' + str(parent.relative_to(self.s.root)))
                info = parent.stat()
                require(info.st_uid == os.geteuid() and not info.st_mode & 0o022,
                        '清除工具父目录必须由root控制且不可组/其他人写：' + str(parent))
            config = self.p('/etc/km3/device.json')
            if config.exists():
                self.no_links('/etc/km3/device.json')
                candidate = stage / '.candidate-config.json'
                candidate.write_bytes(config.read_bytes())
                candidate.chmod(0o644)
            else:
                candidate = stage / '.candidate-config.json'
                template = json.loads(files['device.json'][0])
                template['device']['id'] = device_id or device_id_from_serial(before['serial'])
                candidate.write_text(json.dumps(template, ensure_ascii=False, indent=2) + '\n')
                candidate.chmod(0o644)
            receipt['phase'] = '动态依赖及配置校验'
            self.s.validate(stage, candidate)
            candidate_bytes = candidate.read_bytes()
            phase('动态依赖及配置已校验')
            if activate:
                runtime_config = json.loads(candidate_bytes)
                require(runtime_config.get('schema_version') == 2 and runtime_config.get('network', {}).get('sync_enabled') is False, '启动要求schema2及显式SYNC关闭')
                require(runtime_config.get('instances') and all(i.get('model') in ('mock_thruster', 'mock_climber') for i in runtime_config['instances']), '本次启动仅准入软件mock实例')
                software = {b['logical'] for b in runtime_config.get('bus', {}).get('mock', []) if b.get('protocol') == 'software' and b.get('device', '').startswith('software:')}
                require(all(i.get('bus') in software for i in runtime_config['instances']), 'mock必须绑定软件端点')
                state_path = runtime_config['security']['replay_state_file']
                require(state_path.startswith('/data/') and '..' not in state_path.split('/'), '持久state必须在/data')
                self.no_links(state_path)
                if not self.p(state_path).exists():
                    require(initialize_security_state, '防重放状态缺失，拒绝部署；仅首次置备时显式传入--initialize-security-state。风险：历史command_seq高水位永久丢失，旧签名命令可能重新被受理，不能通过回滚恢复')
                    receipt['security_state_initialization_risk'] = '显式初始化：历史command_seq高水位永久丢失，旧签名命令可能重新被受理；回滚不得恢复或删除replay/latch/trust'
                    write_journal()
                    self.s.run(['runuser', '-u', 'km3', '--', str(stage / 'km3-core'), '--config', str(candidate), '--initialize-security-state'])
                    require(self.p(state_path).is_file(), '安全state初始化未生成文件；拒绝启动')
                    receipt['security_state_initialized'] = state_path
                else:
                    receipt['security_state_preserved_sha256'] = digest(self.p(state_path).read_bytes())
            candidate.unlink()
            # 变更前再次确认进程、服务、数据盘未变化。
            now = self.snapshot(source, activate, preserve_can_state)
            require(now['ready'] and now['storage_plan'] == before['storage_plan'] and
                    now.get('current') == before.get('current') and now['boot_id'] == before['boot_id'],
                    '校验期间设备状态变化，拒绝提交')
            mkdir(self.p('/etc/km3'), owner)
            storage = before['storage_plan']
            if storage['kind'] == 'bind':
                data_dir = self.p(storage['directory'])
                mkdir(data_dir, owner)
                mkdir(self.p('/data'))
                unit = ('# km3 deploy_board 专属；不修改 fstab\n[Unit]\nDescription=KM3 data bind\n'
                        'RequiresMountsFor=' + source + '\nAfter=local-fs-pre.target\nBefore=local-fs.target\n'
                        'ConditionPathIsMountPoint=' + source + '\n\n[Mount]\nWhat=' + storage['directory'] +
                        '\nWhere=/data\nType=none\nOptions=bind\n\n[Install]\nWantedBy=local-fs.target\n')
                put(self.p('/etc/systemd/system/data.mount'), unit.encode())
                wants = self.p('/etc/systemd/system/local-fs.target.wants')
                mkdir(wants)
                mount_link = wants / 'data.mount'
                require(not os.path.lexists(mount_link), 'data.mount 持久链接已存在')
                mount_link.symlink_to('../data.mount')
                created.append(('file', mount_link))
                put(self.p('/etc/km3/data-binding.json'), json.dumps({'source': source, 'uuid': storage['uuid']}).encode())
                self.s.run(['mount', '--bind', str(data_dir), str(self.p('/data'))])
                mounted = True
                require(any(m['target'] == '/data' for m in self.s.mounts()), 'bind 后 /data 未挂载')
            phase('数据挂载已就绪')
            for name in ('logs', 'recordings', 'ota'):
                self.no_links('/data/' + name)
                mkdir(self.p('/data/' + name), owner)
            # systemd 在启动服务前打开日志；既有日志保留内容，拒绝链接和非普通文件。
            for directory in ('/data/km3', '/data/km3/logs'):
                self.no_links(directory)
                mkdir(self.p(directory))
            log_dir = self.p('/data/km3/logs')
            log_owner = self.s.log_owner(owner)
            dir_fd = os.open(log_dir, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW)
            try:
                if ('dir', log_dir) not in created:
                    info = os.fstat(dir_fd)
                    log_metadata.append((log_dir, True, info))
                    receipt['log_metadata_before'].append({'path': '/data/km3/logs', 'uid': info.st_uid,
                        'gid': info.st_gid, 'mode': stat.S_IMODE(info.st_mode)})
                    write_journal()
                os.fchown(dir_fd, *log_owner)
                os.fchmod(dir_fd, 0o700)
                for unit in UNITS:
                    name = unit[:-len('.service')] + '.log'
                    path = log_dir / name
                    try:
                        fd = os.open(name, os.O_WRONLY | os.O_CREAT | os.O_EXCL | os.O_NOFOLLOW,
                                     0o640, dir_fd=dir_fd)
                        created.append(('log', path))
                        info = os.fstat(fd)
                        created_log_identities[path] = (info.st_dev, info.st_ino)
                    except FileExistsError:
                        fd = os.open(name, os.O_RDONLY | os.O_NONBLOCK | os.O_NOFOLLOW, dir_fd=dir_fd)
                    try:
                        info = os.fstat(fd)
                        require(stat.S_ISREG(info.st_mode) and info.st_nlink == 1,
                                '日志路径不是单链接普通文件：' + str(path))
                        if ('log', path) not in created:
                            log_metadata.append((path, False, info))
                            receipt['log_metadata_before'].append({'path': '/data/km3/logs/' + name,
                                'uid': info.st_uid, 'gid': info.st_gid, 'mode': stat.S_IMODE(info.st_mode)})
                            write_journal()
                        os.fchown(fd, *log_owner)
                        os.fchmod(fd, 0o640)
                    finally:
                        os.close(fd)
            finally:
                os.close(dir_fd)
            if not config.exists():
                put(config, candidate_bytes, 0o640, owner)
            rule = self.p('/etc/udev/rules.d/' + RULE)
            if not os.path.lexists(rule):
                mkdir(rule.parent)
                put(rule, files[RULE][0])
            if activate:
                # 保留原单元文件（仅四个目标），备份绝不包含设备私钥。
                backup = self.p('/data/km3-maintenance/deployment-' + version)
                require(not backup.exists(), '部署备份目录已存在')
                backup.mkdir(parents=True, mode=0o700)
                backup.chmod(0o700)
                receipt['backup'] = str(backup)
                receipt['backup_sha256'] = {}
                for unit in managed_units:
                    path = self.p('/etc/systemd/system/' + unit)
                    self.no_links('/etc/systemd/system/' + unit)
                    data = path.read_bytes() if path.exists() else None
                    replaced_units[unit] = data
                    if data is not None:
                        original_stat = path.stat()
                        unit_metadata[unit] = {'uid': original_stat.st_uid, 'gid': original_stat.st_gid,
                                               'mode': stat.S_IMODE(original_stat.st_mode)}
                        (backup / unit).write_bytes(data)
                        (backup / unit).chmod(0o600)
                        receipt['backup_sha256'][unit] = digest(data)
                (backup / 'metadata.json').write_text(json.dumps(unit_metadata, indent=2) + '\n')
                (backup / 'metadata.json').chmod(0o600)
                receipt['backup_metadata'] = unit_metadata
                phase('单元已备份')
                services_stopped = True
                self.s.run(['systemctl', 'stop', *stop_units])
                stopped = self.s.facts()
                require(not stopped['processes'] and all(v.get('ActiveState') in ('inactive', 'failed', None)
                        for u, v in stopped['services'].items() if u in managed_units), '停机后仍有业务进程/服务')
                if preserve_can_state:
                    self.check_preserved_can(stopped, before)
                phase('旧服务已停止')
                for unit in managed_units:
                    self.p('/etc/systemd/system/' + unit).write_bytes(files['units/' + unit][0])
                    self.p('/etc/systemd/system/' + unit).chmod(0o644)
            for unit in managed_units:
                if not self.unit_existing(unit):
                    put(self.p('/etc/systemd/system/' + unit), files['units/' + unit][0])
            # can.env 有现值则保留；首次不猜 CAN 速率，不生成可误用的统一速率。
            phase('配置及单元已安装')
            reloaded = True
            self.s.run(['systemctl', 'daemon-reload'])
            require(not os.path.lexists(release), '同名版本已存在，禁止覆盖')
            release.mkdir()  # 原子独占预留版本名；仅替换本次创建的空目录。
            release_created = True
            release_identity = release.stat().st_ino
            os.rename(stage, release)
            release_identity = release.stat().st_ino
            phase('新版本已落盘')
            receipt['target_sha256'] = {name: digest((release / name).read_bytes()) for name in manifest['files']}
            require(all(receipt['target_sha256'][name] == manifest['files'][name]['sha256']
                        for name in manifest['files']), '落盘产物 hash 不匹配')
            require(config.read_bytes() == candidate_bytes, '提交前设备配置已变化，拒绝切换；请重新校验')
            latest = self.s.facts()
            require((latest['serial'], latest['boot_id']) == (before['serial'], before['boot_id']), '提交前目标身份变化')
            require(self.storage(source, self.s.mounts())['uuid'] == before['storage_plan']['uuid'], '提交前数据盘身份变化')
            require(not latest['processes'] and all(v.get('ActiveState') in ('inactive', 'failed', None)
                    for u, v in latest['services'].items() if u in managed_units), '提交前出现运行中服务/进程，拒绝切换')
            require((old is None and not os.path.lexists(current)) or
                    (current.is_symlink() and os.readlink(current) == old), '提交前 current 被其他操作者修改，拒绝切换')
            if preserve_can_state:
                self.check_preserved_can(latest, before)
            if self.backup_uplink_site is not None:
                require(self.preserve_backup_uplink(latest['serial']) == before['backup_uplink_preserved'], '备份上行在部署过程中变化，拒绝切换')
            phase('准备切换')
            link.symlink_to('releases/' + version)
            os.replace(link, current)
            committed = True
            phase('current 已原子切换')
            if activate:
                self.s.run(['systemctl', 'enable', *managed_units])
                self.s.run(['systemctl', 'start', *start_units])
                time.sleep(2)
                after = self.s.facts()
                require(all(v.get('ActiveState') == 'active' and v.get('UnitFileState') == 'enabled'
                            for v in after['services'].values()), '新服务未全部 active/enabled')
                require(after.get('can_state') and all(item.get('tx_packets') == 0 for item in after['can_state'].values()), '启动后CAN TX非0；停止并回滚，不继续动作')
                if preserve_can_state:
                    self.check_preserved_can(after, before)
                receipt['can_before'] = before['can_state']
                receipt['can_after'] = after['can_state']
                receipt['services'] = after['services']
                phase('新服务已启动')
            if self.backup_uplink_site is not None:
                receipt['backup_uplink_preserved'] = self.preserve_backup_uplink(before['serial'])
                require(receipt['backup_uplink_preserved'] == before['backup_uplink_preserved'], '备份上行未原样保留')
            receipt['command_results'] = self.s.command_results
            receipt['exit_code'] = 0
            phase('完成')
            return receipt
        except Exception as exc:
            receipt['exit_code'] = 1
            receipt['error'] = str(exc)
            recovery_errors = []
            def attempt(label, operation):
                try:
                    return operation()
                except Exception as cleanup:
                    recovery_errors.append(label + ': ' + str(cleanup))
                    return None
            if services_stopped:
                attempt('停止新服务', lambda: self.s.run(['systemctl', 'stop', *stop_units]))
            if committed:
                def restore_current():
                    if old is not None:
                        link.symlink_to(old)
                        os.replace(link, current)
                    else:
                        current.unlink()
                    receipt['rollback'] = 'current 已恢复到原值' if old else '首次 current 已移除'
                attempt('恢复current', restore_current)
            for unit, data in replaced_units.items():
                def restore_unit(unit=unit, data=data):
                    path = self.p('/etc/systemd/system/' + unit)
                    if data is None:
                        path.unlink(missing_ok=True)
                    else:
                        path.write_bytes(data)
                        original = unit_metadata[unit]
                        os.chown(path, original['uid'], original['gid'])
                        path.chmod(original['mode'])
                attempt('恢复单元' + unit, restore_unit)
            for path, is_dir, original in reversed(log_metadata):
                def restore_log_metadata(path=path, is_dir=is_dir, original=original):
                    self.no_links(str(path.relative_to(self.s.root)))
                    flags = os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK
                    if is_dir:
                        flags |= os.O_DIRECTORY
                    fd = os.open(path, flags)
                    try:
                        current_stat = os.fstat(fd)
                        require((current_stat.st_dev, current_stat.st_ino) == (original.st_dev, original.st_ino) and
                                (is_dir or (stat.S_ISREG(current_stat.st_mode) and current_stat.st_nlink == 1)),
                                '日志路径身份变化，无法恢复权限：' + str(path))
                        os.fchown(fd, original.st_uid, original.st_gid)
                        os.fchmod(fd, stat.S_IMODE(original.st_mode))
                    finally:
                        os.close(fd)
                attempt('恢复日志权限' + str(path), restore_log_metadata)
            # 每步独立恢复；任何一步失败都保留明确partial和现场，不虚称完整回滚。
            for kind, path in reversed(created):
                if kind == 'dir' and (path == self.p('/data') or path == self.p(source + '/km3-data')):
                    continue
                def cleanup_created(kind=kind, path=path):
                    if kind == 'dir':
                        path.rmdir()
                    elif kind == 'log':
                        info = path.lstat()
                        require(stat.S_ISREG(info.st_mode) and info.st_size == 0 and
                                (info.st_dev, info.st_ino) == created_log_identities[path],
                                '新增日志已有内容或类型变化，保留：' + str(path))
                        path.unlink()
                    else:
                        path.unlink()
                attempt('清理本次新增' + str(path), cleanup_created)
            if mounted:
                def unmount():
                    nonlocal mounted
                    self.s.run(['umount', str(self.p('/data'))])
                    mounted = False
                attempt('卸载本次bind', unmount)
            for path in (self.p('/data'), self.p(source + '/km3-data')):
                if ('dir', path) in created and not mounted:
                    attempt('清理本次挂载目录' + str(path), lambda path=path: path.rmdir())
            if reloaded:
                attempt('重新读取单元', lambda: self.s.run(['systemctl', 'daemon-reload']))
            if services_stopped:
                for unit, detail in before['services'].items():
                    if unit not in managed_units:
                        continue
                    state = detail.get('UnitFileState')
                    if state == 'enabled':
                        attempt('恢复启用' + unit, lambda unit=unit: self.s.run(['systemctl', 'enable', unit]))
                    elif state in ('disabled', '', None) or detail.get('LoadState') == 'not-found':
                        attempt('恢复禁用/未安装' + unit, lambda unit=unit: self.s.run(['systemctl', 'disable', unit], allowed=(0, 1)))
                    else:
                        recovery_errors.append('原启用状态无法自动恢复：' + unit + ' ' + str(state))
                for unit in managed_units:
                    if preserve_can_state:
                        receipt['rollback_safe_stop'] = 'legacy RT latch compatibility unproved; RT/core/video restart suppressed; persistent state retained; verify stopped state in rollback_observed'
                        continue
                    if before['services'][unit].get('ActiveState') == 'active':
                        attempt('恢复原运行状态' + unit, lambda unit=unit: self.s.run(['systemctl', 'start', unit]))
                observed = attempt('读取回滚后PID/程序hash', self.s.facts)
                receipt['rollback_observed'] = observed
                if observed is not None:
                    receipt['service_rollback'] = observed['services']
                    if any(observed['services'][unit].get('ActiveState') != detail.get('ActiveState')
                           for unit, detail in before['services'].items()):
                        recovery_errors.append('回滚后服务状态与原状态不同，必须人工核对PID/hash')
            if release_created and release.exists() and not recovery_errors:
                def cleanup_release():
                    require(release.stat().st_ino == release_identity, '本次 release 身份变化，保留现场不清理')
                    shutil.rmtree(release)
                attempt('清理本次release', cleanup_release)
            for path in (link, stage):
                def cleanup_path(path=path):
                    if path.is_symlink():
                        path.unlink()
                    elif path.exists() and path == stage:
                        shutil.rmtree(path)
                attempt('清理临时路径' + str(path), cleanup_path)
            receipt['rollback_status'] = 'partial' if recovery_errors else 'complete'
            if recovery_errors:
                receipt['rollback'] = 'partial；' + receipt['rollback']
                receipt['next_action'] = 'STOP；按rollback_observed核对PID和真实executable_sha256，不自动重试'
            receipt['command_results'] = self.s.command_results
            receipt['cleanup_errors'] = recovery_errors
            try:
                write_journal()
            except Exception as cleanup:
                recovery_errors.append('journal 写入失败：' + str(cleanup))
            raise DeployError(json.dumps(receipt, ensure_ascii=False)) from exc



def main(argv=None):
    parser = argparse.ArgumentParser()
    parser.add_argument('--data-source', required=True)
    parser.add_argument('--apply', action='store_true')
    parser.add_argument('--activate', action='store_true')
    parser.add_argument('--preserve-can-state', action='store_true')
    parser.add_argument('--initialize-security-state', action='store_true')
    parser.add_argument('--package-sha256')
    parser.add_argument('--device-id', default='')
    parser.add_argument('--expected-serial')
    parser.add_argument('--expected-boot-id')
    parser.add_argument('--backup-uplink-site-json')
    args = parser.parse_args(argv)
    try:
        board = Board(System(), json.loads(args.backup_uplink_site_json) if args.backup_uplink_site_json else None)
        if args.apply:
            require(args.expected_serial is not None and args.expected_boot_id is not None, '安装缺构建前目标身份约束')
            result = board.apply(args.data_source, sys.stdin.buffer.read(LIMIT + 1),
                                 args.package_sha256, args.device_id, (args.expected_serial, args.expected_boot_id), args.activate, args.preserve_can_state, args.initialize_security_state)
        else:
            result = board.snapshot(args.data_source, args.activate, args.preserve_can_state)
        print(json.dumps(result, ensure_ascii=False))
        return 0
    except Exception as exc:
        print(json.dumps({'error': str(exc), 'exit_code': 1}, ensure_ascii=False))
        return 1


if __name__ == '__main__':
    sys.exit(main())
