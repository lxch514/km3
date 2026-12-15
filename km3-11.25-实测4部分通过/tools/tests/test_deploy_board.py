#!/usr/bin/env python3
"""离线部署边界；不联网，不调用真实 mount/useradd/systemctl。"""
import contextlib
import copy
import hashlib
import io
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tarfile
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import deploy_board as local
import deploy_board_remote as remote


def elf(machine=183):
    data = bytearray(100)
    data[:6] = b'\x7fELF\x02\x01'
    struct.pack_into('<H', data, 18, machine)
    return bytes(data)


def make_blob(version='v1', changes=None):
    files = {name: (elf(), 0o755) for name in remote.BINS}
    files[remote.LIB] = (elf(), 0o644)
    files[remote.RULE] = (b'# serial rule fixture\n', 0o644)
    files['device.json'] = ((local.REPO / 'device/config/device.json').read_bytes(), 0o644)
    files.update({'units/' + name: (b'[Service]\nUser=km3\n', 0o644) for name in remote.UNITS})
    if changes:
        changes(files)
    manifest = {'schema': 1, 'version': version, 'sanitizer': 'none',
                'source': {'git_head': 'a' * 40, 'dirty': False, 'source_sha256': 'b' * 64},
                'files': {name: {'sha256': remote.digest(data), 'size': len(data), 'mode': mode}
                          for name, (data, mode) in files.items()}}
    files['manifest.json'] = (json.dumps(manifest).encode(), 0o644)
    out = io.BytesIO()
    with tarfile.open(fileobj=out, mode='w:gz') as archive:
        for name, (data, mode) in files.items():
            item = tarfile.TarInfo(name)
            item.size, item.mode = len(data), mode
            archive.addfile(item, io.BytesIO(data))
    return out.getvalue()


class FakeSystem(remote.System):
    def __init__(self, root):
        super().__init__(root)
        self.mount_list = [{'target': '/mnt/ssd', 'root': '/', 'fstype': 'ext4',
                            'source': '/dev/nvme0n1p1', 'options': ['rw'], 'device': '259:1'}]
        self.info = {'architecture': 'aarch64', 'serial': 'f0f4bb9470d87104', 'boot_id': 'boot-test',
                     'uid': 0, 'processes': [], 'services': {u: {'ActiveState': 'inactive', 'UnitFileState': 'disabled'} for u in remote.UNITS}}
        self.fail = None
        self.validated = []
        for path in ('/etc/systemd/system', '/mnt/ssd', '/proc', '/etc', '/opt'):
            self.p(path).mkdir(parents=True, exist_ok=True)
        self.p('/opt').chmod(0o755)
        self.p('/etc/fstab').write_text('UUID=test /mnt/ssd ext4 defaults 0 2\n')

    def disk_uuid(self, mount):
        return mount.get('uuid', 'test')

    def matches_disk(self, spec, mount, disk_uuid):
        return spec == 'UUID=' + disk_uuid or spec == mount['source']

    def facts(self):
        return copy.deepcopy(self.info)

    def mounts(self):
        return copy.deepcopy(self.mount_list)

    def owner(self):
        return os.getuid(), os.getgid()

    def log_owner(self, owner):
        return owner

    def run(self, args, allowed=(0,), **kwargs):
        self.commands.append(args)
        if args[0] == 'mount':
            self.mount_list.append({'target': '/data', 'root': '/km3-data', 'fstype': 'ext4',
                                    'source': '/dev/nvme0n1p1', 'options': ['rw'], 'device': '259:1'})
        elif args[0] == 'umount':
            self.mount_list = [m for m in self.mount_list if m['target'] != '/data']
        elif args != ['systemctl', 'daemon-reload']:
            raise AssertionError('非预期外部命令：' + repr(args))
        return subprocess.CompletedProcess(args, 0, '', '')

    def validate(self, stage, config):
        self.validated.append((str(stage), json.loads(config.read_text())))
        if self.fail == 'validate':
            raise remote.DeployError('配置验证失败/动态库缺失（注入）')

    def failpoint(self, phase):
        if phase == self.fail:
            raise remote.DeployError('故障注入：' + phase)


class InstallTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.s = FakeSystem(self.tmp.name)
        self.b = remote.Board(self.s)

    def apply(self, version='v1', blob=None, device_id=''):
        blob = blob or make_blob(version)
        return self.b.apply('/mnt/ssd', blob, remote.digest(blob), device_id)

    def assert_no_service_actions(self):
        for argv in self.s.commands:
            self.assertFalse(any(word in argv for word in ('enable', 'start', 'restart', 'stop', 'ip', 'can', 'resize2fs', 'mkfs')))
            if argv[0] == 'umount':
                self.assertEqual(argv[1], str(self.s.p('/data')))

    def test_default_snapshot_read_only(self):
        before = sorted(str(p) for p in Path(self.tmp.name).rglob('*'))
        status = self.b.snapshot('/mnt/ssd')
        self.assertTrue(status['ready'])
        self.assertEqual(status['installation'], '首次安装')
        self.assertEqual(self.s.commands, [])
        self.assertEqual(before, sorted(str(p) for p in Path(self.tmp.name).rglob('*')))

    def test_first_install_real_files_and_source_mount_kept(self):
        receipt = self.apply(device_id='km3-test-001')
        self.assertEqual(receipt['exit_code'], 0)
        self.assertEqual(os.readlink(self.s.p('/opt/km3/current')), 'releases/v1')
        config = json.loads(self.s.p('/etc/km3/device.json').read_text())
        self.assertEqual(config['device']['id'], 'km3-test-001')
        self.assertNotIn('${DEVICE_ID}', self.s.p('/etc/km3/device.json').read_text())
        self.assertIn('RequiresMountsFor=/mnt/ssd', self.s.p('/etc/systemd/system/data.mount').read_text())
        self.assertIn('ConditionPathIsMountPoint=/mnt/ssd', self.s.p('/etc/systemd/system/data.mount').read_text())
        self.assertTrue(self.s.p('/mnt/ssd/km3-data').is_dir())
        self.assertTrue(self.s.p('/etc/systemd/system/local-fs.target.wants/data.mount').is_symlink())
        self.assertFalse(self.s.p('/etc/km3/can.env').exists())
        self.assertTrue(self.s.p('/etc/udev/rules.d/' + remote.RULE).is_file())
        self.assertEqual(self.s.mount_list[0]['target'], '/mnt/ssd')
        self.assertTrue(self.b.snapshot('/mnt/ssd')['ready'])
        self.assert_no_service_actions()

    def test_serial_derived_id(self):
        self.apply()
        self.assertEqual(json.loads(self.s.p('/etc/km3/device.json').read_text())['device']['id'], 'km3-test-' + str(int('f0f4bb9470d87104', 16)))

    def test_id_rules_and_serial_mapping(self):
        for value in ('km3-test-001', 'km3-demo-2', 'prefix-extra-prod-3', 'a--test-1'):
            self.assertEqual(remote.validate_device_id(value), value)
        for value in ('km3-user-001', 'km3-test-xyz', 'km3-REPLACE-test-1', 'km3-test-', 'km3-test-１'):
            with self.subTest(value=value), self.assertRaisesRegex(remote.DeployError, 'km3-test-001'):
                remote.validate_device_id(value)
        for serial in ('f0f4bb9470d87104', 'serial-with-dashes', 'f' * 200):
            value = remote.device_id_from_serial(serial)
            self.assertEqual(value, remote.device_id_from_serial(serial))
            self.assertEqual(remote.validate_device_id(value), value)
            self.assertLessEqual(len(value), 96)
        with self.assertRaisesRegex(remote.DeployError, '显式'):
            remote.device_id_from_serial('')

    def test_invalid_id_and_empty_serial_rejected_before_write(self):
        blob = make_blob()
        for value in ('km3-user-001', 'km3-test-abc', 'km3-REPLACE-test-1'):
            with self.subTest(value=value), self.assertRaises(remote.DeployError):
                self.b.apply('/mnt/ssd', blob, remote.digest(blob), value)
            self.assertFalse(self.s.p('/opt/km3').exists())
        self.s.info['serial'] = ''
        with self.assertRaisesRegex(remote.DeployError, '显式'):
            self.b.apply('/mnt/ssd', blob, remote.digest(blob))
        self.assertFalse(self.s.p('/opt/km3').exists())

    def test_generated_full_candidate_passes_real_cpp_parser(self):
        self.apply()
        candidate = json.dumps(self.s.validated[-1][1])
        with tempfile.TemporaryDirectory(prefix='km3-config-probe-') as folder:
            root = Path(folder)
            source = root / 'probe.cpp'
            source.write_text('''#include <iostream>\n#include <iterator>\n#include "km3/config.hpp"\nint main() { std::string s((std::istreambuf_iterator<char>(std::cin)), {}); auto c = km3::LoadConfigText(s); return c.ok() && km3::ValidateConfig(c.value()).ok() ? 0 : 1; }\n''')
            binary = root / 'probe'
            build = subprocess.run(['g++', '-std=c++17', '-I' + str(local.REPO / 'device/include'),
                                    '-I' + str(local.REPO / 'common/include'), str(source),
                                    str(local.REPO / 'device/src/common/config.cpp'),
                                    str(local.REPO / 'common/src/error_code.cpp'), '-o', str(binary)],
                                   capture_output=True, text=True)
            self.assertEqual(build.returncode, 0, build.stderr)
            result = subprocess.run([str(binary)], input=candidate, capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)
            bad = json.loads(candidate)
            bad['device']['id'] = 'km3-user-001'
            self.assertNotEqual(subprocess.run([str(binary)], input=json.dumps(bad), text=True).returncode, 0)

    def test_upgrade_preserves_config_units_data_can_and_enable(self):
        self.apply()
        custom_config = json.loads(self.s.p('/etc/km3/device.json').read_text())
        custom_config['device']['id'] = 'keep-demo-002'
        custom = json.dumps(custom_config).encode()
        self.s.p('/etc/km3/device.json').write_bytes(custom)
        unit = self.s.p('/etc/systemd/system/km3-core.service')
        unit.write_text('custom unit retained\n')
        self.s.p('/etc/km3/can.env').write_text('CAN_BITRATE=777777\n')
        self.s.p('/etc/udev/rules.d/' + remote.RULE).write_text('user serial rules')
        self.s.p('/data/recordings/user-video').write_bytes(b'keep')
        self.s.info['services']['km3-core.service']['UnitFileState'] = 'enabled'
        receipt = self.apply('v2', device_id='ignored-prod-003')
        self.assertEqual(receipt['previous'], 'v1')
        self.assertEqual(self.s.p('/etc/km3/device.json').read_bytes(), custom)
        self.assertEqual(unit.read_text(), 'custom unit retained\n')
        self.assertEqual(self.s.p('/etc/km3/can.env').read_text(), 'CAN_BITRATE=777777\n')
        self.assertEqual(self.s.p('/etc/udev/rules.d/' + remote.RULE).read_text(), 'user serial rules')
        self.assertEqual(self.s.p('/data/recordings/user-video').read_bytes(), b'keep')
        self.assertEqual(self.s.info['services']['km3-core.service']['UnitFileState'], 'enabled')
        self.assert_no_service_actions()

    def test_release_never_chowns_code_or_dependencies_to_business_user(self):
        # Distinct business uid exposes transient ownership even when tests run unprivileged.
        business=(999,999);calls=[];real_chown=os.chown;real_fchown=os.fchown
        def chown(path,uid,gid,*args,**kwargs):
            calls.append((Path(path),uid,gid))
            if (uid,gid)!=(business):real_chown(path,uid,gid,*args,**kwargs)
        def fchown(fd,uid,gid):
            if (uid,gid)!=(business):real_fchown(fd,uid,gid)
        with patch.object(self.s,'owner',return_value=business),patch.object(os,'chown',side_effect=chown),patch.object(os,'fchown',side_effect=fchown):
            self.apply()
        payload_calls=[c for c in calls if any(p.startswith('.km3-stage-') for p in c[0].parts)]
        self.assertTrue(payload_calls)
        self.assertTrue(any(c[0].name==remote.CLEAR_ESTOP for c in payload_calls))
        self.assertTrue(all((uid,gid)==(os.geteuid(),os.getegid()) for _,uid,gid in payload_calls))
        release=self.s.p('/opt/km3/current').resolve()
        for path in [release,*release.rglob('*')]:
            with self.subTest(path=path.relative_to(release)):
                self.assertEqual((path.stat().st_uid,path.stat().st_gid),(os.geteuid(),os.getegid()))
                self.assertEqual(path.stat().st_mode & 0o022,0)
                if path.is_dir():self.assertEqual(path.stat().st_mode & 0o777,0o755)

    def test_unit_log_files_are_prepared_and_existing_contents_preserved(self):
        self.apply()
        directory = self.s.p('/data/km3/logs')
        self.assertEqual(directory.stat().st_mode & 0o777, 0o700)
        for unit in remote.UNITS:
            path = directory / (unit[:-len('.service')] + '.log')
            self.assertTrue(path.is_file())
            self.assertEqual(path.stat().st_mode & 0o777, 0o640)
            self.assertEqual((path.stat().st_uid, path.stat().st_gid), self.s.owner())
            path.write_bytes(b'prior log\n')
        self.apply('v2')
        for unit in remote.UNITS:
            self.assertEqual((directory / (unit[:-len('.service')] + '.log')).read_bytes(), b'prior log\n')

    def test_log_symlink_and_nonregular_file_rejected(self):
        self.apply()
        directory = self.s.p('/data/km3/logs')
        path = directory / 'km3-can.log'
        for kind in ('symlink', 'fifo', 'hardlink'):
            with self.subTest(kind=kind):
                path.unlink()
                target = directory / 'untouched'
                target.write_bytes(b'keep')
                if kind == 'symlink':
                    path.symlink_to(target)
                elif kind == 'fifo':
                    os.mkfifo(path)
                else:
                    os.link(target, path)
                with self.assertRaises(remote.DeployError):
                    self.apply('v2')
                self.assertEqual(target.read_bytes(), b'keep')
                path.unlink()
                path.write_bytes(b'')

    def test_source_units_append_to_data_with_mount_dependency(self):
        for unit in remote.UNITS:
            with self.subTest(unit=unit):
                source = (local.REPO / 'device/deploy/systemd' / unit).read_text()
                self.assertIn('RequiresMountsFor=/data\n', source)
                self.assertIn('StandardOutput=append:/data/km3/logs/' + unit[:-len('.service')] + '.log\n', source)
                self.assertIn('StandardError=inherit\n', source)

    def test_rollback_preserves_new_log_once_written(self):
        def fail_after_log(phase):
            if phase == '配置及单元已安装':
                self.s.p('/data/km3/logs/km3-can.log').write_bytes(b'logged\n')
                raise remote.DeployError('injected')
        self.s.failpoint = fail_after_log
        with self.assertRaises(remote.DeployError):
            self.apply()
        self.assertEqual(self.s.p('/data/km3/logs/km3-can.log').read_bytes(), b'logged\n')
        receipt = json.loads(self.s.p('/opt/km3/.deploy-journal.json').read_text())
        self.assertEqual(receipt['rollback_status'], 'partial')

    def test_rollback_restores_existing_log_permissions_and_contents(self):
        self.apply()
        directory = self.s.p('/data/km3/logs')
        path = directory / 'km3-can.log'
        path.write_bytes(b'prior log\n')
        directory.chmod(0o755)
        path.chmod(0o600)
        before = [(p.stat().st_uid, p.stat().st_gid, p.stat().st_mode & 0o777) for p in (directory, path)]
        self.s.fail = '配置及单元已安装'
        with self.assertRaises(remote.DeployError):
            self.apply('v2')
        self.assertEqual(path.read_bytes(), b'prior log\n')
        self.assertEqual([(p.stat().st_uid, p.stat().st_gid, p.stat().st_mode & 0o777) for p in (directory, path)], before)

    def test_expected_target_identity_mismatch_refused_before_any_write(self):
        blob = make_blob()
        for identity in (('other-board', 'boot-test'), ('f0f4bb9470d87104', 'other-boot')):
            with self.subTest(identity=identity), self.assertRaisesRegex(remote.DeployError, 'serial/boot_id'):
                self.b.apply('/mnt/ssd', blob, remote.digest(blob), expected_identity=identity)
            self.assertFalse(self.s.p('/opt/km3').exists())
            self.assertEqual(self.s.commands, [])

    def test_journal_after_commit_write_failure_rolls_back(self):
        original = os.replace
        calls = {'journals': 0}
        def failure(source, destination):
            if Path(destination).name == '.deploy-journal.json':
                calls['journals'] += 1
                if calls['journals'] == 8:
                    raise OSError('journal disk full')
            return original(source, destination)
        with patch.object(remote.os, 'replace', side_effect=failure):
            with self.assertRaisesRegex(remote.DeployError, 'journal disk full'):
                self.apply()
        self.assertFalse(os.path.lexists(self.s.p('/opt/km3/current')))
        self.assertFalse(self.s.p('/opt/km3/releases/v1').exists())
        self.assertFalse(list(self.s.p('/opt/km3').glob('.journal-*')))

    def test_active_rt_refused_without_writes(self):
        self.s.info['services']['km3-rt-controller.service']['ActiveState'] = 'active'
        with self.assertRaisesRegex(remote.DeployError, '预检拒绝'):
            self.apply()
        self.assertFalse(self.s.p('/opt/km3').exists())
        self.assertEqual(self.s.commands, [])

    def test_manual_process_refused(self):
        self.s.info['processes'] = [{'pid': '123', 'exe': '/opt/km3/current/hwtools/pmp4010_manual_test'}]
        with self.assertRaisesRegex(remote.DeployError, '预检拒绝'):
            self.apply()

    def test_same_version_never_overwritten(self):
        self.apply()
        prior = self.s.p('/opt/km3/releases/v1/manifest.json').read_bytes()
        with self.assertRaisesRegex(remote.DeployError, '同名版本'):
            self.apply()
        self.assertEqual(prior, self.s.p('/opt/km3/releases/v1/manifest.json').read_bytes())

    def test_data_nonempty_refused(self):
        self.s.p('/data').mkdir()
        self.s.p('/data/keep').write_text('user data')
        with self.assertRaisesRegex(remote.DeployError, '非空'):
            self.apply()
        self.assertEqual(self.s.p('/data/keep').read_text(), 'user data')

    def test_root_overlay_tmpfs_ro_unmounted_rejected(self):
        for change in ({'fstype': 'overlay'}, {'fstype': 'tmpfs'}, {'options': ['ro']}, {'source': 'overlay'}, {'root': '/subdir'}):
            with self.subTest(change=change):
                saved = copy.deepcopy(self.s.mount_list)
                self.s.mount_list[0].update(change)
                self.assertFalse(self.b.snapshot('/mnt/ssd')['ready'])
                self.s.mount_list = saved
        self.s.mount_list = []
        self.assertFalse(self.b.snapshot('/mnt/ssd')['ready'])

    def test_missing_source_persistence_refused(self):
        self.s.p('/etc/fstab').write_text('')
        self.assertIn('持久配置', ' '.join(self.b.snapshot('/mnt/ssd')['blockers']))

    def test_fstab_and_mount_unit_conflict(self):
        self.s.p('/etc/fstab').write_text('UUID=test /mnt/ssd ext4 defaults 0 2\n/dev/x /data ext4 defaults 0 0\n')
        self.assertIn('fstab', ' '.join(self.b.snapshot('/mnt/ssd')['blockers']))
        self.s.p('/etc/fstab').write_text('UUID=test /mnt/ssd ext4 defaults 0 2\n')
        self.s.p('/etc/systemd/system/data.mount').write_text('user unit')
        self.assertIn('data.mount', ' '.join(self.b.snapshot('/mnt/ssd')['blockers']))

    def test_reuse_existing_independent_data_mount(self):
        self.s.p('/data').mkdir()
        self.s.p('/data/existing').write_text('retained')
        self.s.p('/etc/fstab').write_text('UUID=test /mnt/ssd ext4 defaults 0 2\nUUID=test /data ext4 defaults 0 2\n')
        self.s.mount_list.append({'target': '/data', 'root': '/', 'fstype': 'ext4', 'source': '/dev/nvme0n1p1', 'options': ['rw'], 'device': '259:1'})
        self.apply()
        self.assertFalse(self.s.p('/mnt/ssd/km3-data').exists())
        self.assertFalse(any(c[0] == 'mount' for c in self.s.commands))
        self.assertEqual(self.s.p('/data/existing').read_text(), 'retained')

    def test_symlink_data_and_source_refused(self):
        self.s.p('/data').symlink_to(self.s.p('/mnt/ssd'), target_is_directory=True)
        with self.assertRaisesRegex(remote.DeployError, '符号链接'):
            self.apply()
        self.s.p('/data').unlink()
        self.s.p('/mnt/ssd').rmdir()
        self.s.p('/mnt/ssd').symlink_to(self.s.p('/etc'), target_is_directory=True)
        with self.assertRaisesRegex(remote.DeployError, '符号链接'):
            self.apply()

    def test_unknown_partial_install_refused_but_empty_skeleton_allowed(self):
        self.s.p('/opt/km3/releases').mkdir(parents=True)
        self.assertTrue(self.b.snapshot('/mnt/ssd')['ready'])
        self.s.p('/opt/km3/unknown').write_text('retain')
        with self.assertRaisesRegex(remote.DeployError, '未接管'):
            self.apply()
        self.assertEqual(self.s.p('/opt/km3/unknown').read_text(), 'retain')

    def test_other_stage_not_ignored(self):
        self.s.p('/opt/km3/.km3-stage-other').mkdir(parents=True)
        self.assertFalse(self.b.snapshot('/mnt/ssd')['ready'])

    def test_config_validation_failure_keeps_first_current_absent(self):
        self.s.fail = 'validate'
        with self.assertRaisesRegex(remote.DeployError, '配置验证失败'):
            self.apply()
        self.assertFalse(os.path.lexists(self.s.p('/opt/km3/current')))
        self.assertFalse(self.s.p('/etc/km3/device.json').exists())
        self.assertFalse(list(self.s.p('/opt/km3').glob('.km3-stage-*')))

    def test_first_failure_before_and_after_commit_rolls_back_new_only(self):
        for phase in ('数据挂载已就绪', '配置及单元已安装', '新版本已落盘', '准备切换', 'current 已原子切换', '完成'):
            with self.subTest(phase=phase), tempfile.TemporaryDirectory() as folder:
                system = FakeSystem(folder)
                board = remote.Board(system)
                system.fail = phase
                blob = make_blob()
                with self.assertRaises(remote.DeployError):
                    board.apply('/mnt/ssd', blob, remote.digest(blob))
                self.assertFalse(os.path.lexists(system.p('/opt/km3/current')))
                self.assertFalse(system.p('/etc/km3/device.json').exists())
                self.assertFalse(system.p('/etc/systemd/system/km3-core.service').exists())
                self.assertFalse(system.p('/etc/systemd/system/data.mount').exists())
                self.assertFalse(system.p('/etc/udev/rules.d/' + remote.RULE).exists())
                self.assertFalse(system.p('/opt/km3/releases/v1').exists())
                self.assertFalse(list(system.p('/opt/km3').glob('.km3-stage-*')))
                self.assertEqual(system.mount_list[0]['target'], '/mnt/ssd')
                self.assertEqual(len(system.mount_list), 1)
                journal = json.loads(system.p('/opt/km3/.deploy-journal.json').read_text())
                self.assertEqual(journal['exit_code'], 1)
                self.assertTrue(board.snapshot('/mnt/ssd')['ready'])

    def test_upgrade_after_switch_failure_restores_old_current(self):
        self.apply()
        config = self.s.p('/etc/km3/device.json').read_bytes()
        self.s.fail = 'current 已原子切换'
        with self.assertRaisesRegex(remote.DeployError, 'current 已恢复到原值'):
            self.apply('v2')
        self.assertEqual(os.readlink(self.s.p('/opt/km3/current')), 'releases/v1')
        self.assertTrue(self.s.p('/opt/km3/releases/v1').is_dir())
        self.assertFalse(self.s.p('/opt/km3/releases/v2').exists())
        self.assertEqual(self.s.p('/etc/km3/device.json').read_bytes(), config)

    def test_fstab_wrong_uuid_and_device_drift_refused(self):
        self.s.p('/etc/fstab').write_text('UUID=wrong-disk /mnt/ssd ext4 defaults 0 2\n')
        self.assertIn('不一致', ' '.join(self.b.snapshot('/mnt/ssd')['blockers']))
        self.s.p('/etc/fstab').write_text('UUID=test /mnt/ssd ext4 defaults 0 2\n')
        self.apply()
        self.s.mount_list[0]['uuid'] = 'replacement-disk'
        self.s.p('/etc/fstab').write_text('UUID=replacement-disk /mnt/ssd ext4 defaults 0 2\n')
        self.assertIn('绑定记录冲突', ' '.join(self.b.snapshot('/mnt/ssd')['blockers']))

    def test_existing_data_on_other_disk_refused(self):
        self.s.mount_list.append({'target': '/data', 'root': '/', 'fstype': 'ext4',
                                 'source': '/dev/sdb1', 'options': ['rw'], 'device': '8:17'})
        self.assertIn('不是同一', ' '.join(self.b.snapshot('/mnt/ssd')['blockers']))

    def test_foreign_release_created_during_transaction_not_deleted(self):
        original = self.s.failpoint
        def insert(phase):
            if phase == '包已核验':
                target = self.s.p('/opt/km3/releases/v1')
                target.mkdir()
                (target / 'foreign-file').write_text('other operator')
                raise remote.DeployError('foreign release race')
            original(phase)
        self.s.failpoint = insert
        with self.assertRaisesRegex(remote.DeployError, 'foreign release race'):
            self.apply()
        self.assertEqual(self.s.p('/opt/km3/releases/v1/foreign-file').read_text(), 'other operator')

    def test_failure_after_daemon_reload_reloads_after_cleanup(self):
        self.s.fail = '新版本已落盘'
        with self.assertRaises(remote.DeployError):
            self.apply()
        self.assertEqual(sum(c == ['systemctl', 'daemon-reload'] for c in self.s.commands), 2)
        self.assert_no_service_actions()

    def test_lock_conflict(self):
        self.s.p('/opt/km3').mkdir(parents=True)
        with self.s.p('/opt/km3/.deploy-lock').open('a') as handle:
            remote.fcntl.flock(handle, remote.fcntl.LOCK_EX | remote.fcntl.LOCK_NB)
            with self.assertRaisesRegex(remote.DeployError, '另一部署'):
                self.apply()


class PreserveCanSystem(FakeSystem):
    def __init__(self, root):
        super().__init__(root)
        self.info['can_state'] = {'can0': {'tx_packets': 0, 'flags': [], 'operstate': 'down'},
                                  'can1': {'tx_packets': 0, 'flags': [], 'operstate': 'down'}}
        self.fail_stop = False

    def run(self, args, allowed=(0,), **kwargs):
        if args[0] != 'systemctl' or args[1] == 'daemon-reload':
            return super().run(args, allowed, **kwargs)
        self.commands.append(args)
        if self.fail_stop and args[1] == 'stop':
            raise remote.DeployError('injected stop failure')
        for unit in args[2:]:
            detail = self.info['services'][unit]
            if args[1] == 'stop':
                detail['ActiveState'] = 'inactive'
                detail['SubState'] = 'dead'
                self.info['processes'] = [p for p in self.info['processes'] if p['pid'] != detail.get('MainPID')]
                detail['MainPID'] = '0'
            elif args[1] == 'start':
                detail.update(ActiveState='active', SubState='running', MainPID=str(100 + remote.UNITS.index(unit)))
                self.info['processes'].append({'pid': detail['MainPID'], 'exe': str(self.p('/opt/km3/current').resolve() / unit.removesuffix('.service'))})
            elif args[1] in ('enable', 'disable'):
                detail['UnitFileState'] = 'enabled' if args[1] == 'enable' else 'disabled'
            else:
                raise AssertionError('unexpected service mutation '+repr(args))
        return subprocess.CompletedProcess(args, 0, '', '')


class PreserveCanTests(unittest.TestCase):
    def fixture(self):
        tmp = tempfile.TemporaryDirectory(); self.addCleanup(tmp.cleanup)
        system = PreserveCanSystem(tmp.name); board = remote.Board(system)
        blob = make_blob(); board.apply('/mnt/ssd', blob, remote.digest(blob))
        config_path = system.p('/etc/km3/device.json')
        config = json.loads(config_path.read_text())
        config.update(schema_version=2, instances=[{'model': 'mock_thruster', 'bus': 'software-test'}])
        config['network']['sync_enabled'] = False
        config['bus']['mock'] = [{'logical': 'software-test', 'protocol': 'software', 'device': 'software:test'}]
        config['security']['replay_state_file'] = '/data/km3/state/replay.json'
        config['security']['estop_latch_file'] = '/data/km3/state/estop-latch.json'
        config_path.write_text(json.dumps(config))
        system.p('/data/km3/state').mkdir(mode=0o700)
        system.p('/data/km3/state/replay.json').write_bytes(b'preserved replay journal')
        system.p('/data/km3/state/estop-latch.json').write_bytes(b'persisted estop')
        # Simulate the real M6 predecessor, which has no clear executable.
        release = system.p('/opt/km3/releases/v1')
        manifest = json.loads((release/'manifest.json').read_text())
        del manifest['files'][remote.CLEAR_ESTOP]
        (release/'manifest.json').write_text(json.dumps(manifest))
        (release/remote.CLEAR_ESTOP).unlink()
        for index, unit in enumerate(remote.UNITS):
            detail = system.info['services'][unit]
            detail.update(ActiveState='active', SubState='exited' if unit == 'km3-can.service' else 'running',
                          UnitFileState='enabled', MainPID='0' if index == 0 else str(100+index))
            if index:
                system.info['processes'].append({'pid': detail['MainPID'], 'exe': str(release/unit.removesuffix('.service'))})
        system.commands.clear()
        return system, board

    def apply(self, board):
        blob = make_blob('v2')
        with patch.object(remote.time, 'sleep'):
            return board.apply('/mnt/ssd', blob, remote.digest(blob), activate=True, preserve_can_state=True)

    def assert_can_untouched(self, system, before):
        self.assertEqual(system.info['can_state'], before['can_state'])
        self.assertEqual(system.info['services']['km3-can.service'], before['services']['km3-can.service'])
        self.assertFalse(any('km3-can.service' in c for c in system.commands))
        self.assertFalse(any(c[0] in ('ip', 'cansend', 'canopen') or any('setup_can' in a for a in c) for c in system.commands))

    def test_upgrade_from_legacy_preserves_can_and_installs_root_controlled_clear(self):
        system, board = self.fixture(); before = system.facts()
        can_unit = system.p('/etc/systemd/system/km3-can.service').read_bytes()
        receipt = self.apply(board)
        self.assertEqual(receipt['exit_code'], 0)
        self.assert_can_untouched(system, before)
        self.assertEqual(system.p('/etc/systemd/system/km3-can.service').read_bytes(), can_unit)
        self.assertNotIn('km3-can.service', receipt['backup_sha256'])
        clear = system.p('/opt/km3/current').resolve()/remote.CLEAR_ESTOP
        self.assertEqual((clear.stat().st_uid, clear.stat().st_gid, clear.stat().st_mode & 0o777), (os.geteuid(), os.getegid(), 0o755))
        self.assertEqual(clear.parent.stat().st_uid, os.geteuid())
        self.assertEqual(clear.parent.stat().st_mode & 0o777, 0o755)
        logs = system.p('/data/km3/logs')
        self.assertEqual((logs.stat().st_uid, logs.stat().st_gid, logs.stat().st_mode & 0o777), (*system.owner(), 0o700))
        self.assertEqual(system.p('/data/km3/state/replay.json').read_bytes(), b'preserved replay journal')
        self.assertEqual(system.p('/data/km3/state/estop-latch.json').read_bytes(), b'persisted estop')
        self.assertFalse(any('--initialize-security-state' in c for c in system.commands))

    def test_unsafe_can_or_nonactive_can_unit_refused_before_mutations(self):
        for change in ('up', 'tx', 'inactive'):
            with self.subTest(change=change):
                system, board = self.fixture()
                if change == 'up': system.info['can_state']['can0']['flags'] = ['UP']
                if change == 'tx': system.info['can_state']['can0']['tx_packets'] = 1
                if change == 'inactive': system.info['services']['km3-can.service']['ActiveState'] = 'inactive'
                with self.assertRaises(remote.DeployError): self.apply(board)
                self.assertEqual(system.commands, [])
                self.assertEqual(os.readlink(system.p('/opt/km3/current')), 'releases/v1')

    def test_failure_restores_metadata_but_never_restarts_legacy_rt_or_clears_state(self):
        system, board = self.fixture(); before = system.facts()
        log_dir = system.p('/data/km3/logs'); log_dir.chmod(0o750)
        log = log_dir/'km3-core.log'; log.chmod(0o600); log.write_bytes(b'prior log')
        original = [(p.stat().st_uid,p.stat().st_gid,p.stat().st_mode & 0o777) for p in (log_dir,log)]
        def fail(phase):
            if phase == '新服务已启动':
                system.p('/data/km3/state/estop-latch.json').write_bytes(b'new persistent latch')
                raise remote.DeployError('injected post-start failure')
        system.failpoint = fail
        with self.assertRaises(remote.DeployError) as caught: self.apply(board)
        receipt = json.loads(str(caught.exception))
        self.assertEqual(receipt['rollback_status'], 'partial')
        self.assertIn('restart suppressed', receipt['rollback_safe_stop'])
        self.assertEqual(os.readlink(system.p('/opt/km3/current')), 'releases/v1')
        self.assertEqual([(p.stat().st_uid,p.stat().st_gid,p.stat().st_mode & 0o777) for p in (log_dir,log)], original)
        self.assertEqual(log.read_bytes(), b'prior log')
        self.assertEqual(receipt['log_metadata_before'][0]['mode'], 0o750)
        self.assertEqual(system.info['services']['km3-rt-controller.service']['ActiveState'], 'inactive')
        starts = [c for c in system.commands if c[:2] == ['systemctl','start']]
        self.assertEqual(len(starts), 1)  # only the attempted NEW release, never after restoring old current
        self.assert_can_untouched(system, before)
        self.assertEqual(system.p('/data/km3/state/estop-latch.json').read_bytes(), b'new persistent latch')
        self.assertEqual(system.p('/data/km3/state/replay.json').read_bytes(), b'preserved replay journal')

    def test_stop_failure_reports_partial_without_can_actions_or_legacy_restart(self):
        system, board = self.fixture(); before = system.facts(); system.fail_stop = True
        with self.assertRaises(remote.DeployError) as caught: self.apply(board)
        receipt = json.loads(str(caught.exception))
        self.assertEqual(receipt['rollback_status'], 'partial')
        self.assertTrue(any('injected stop failure' in e for e in receipt['cleanup_errors']))
        self.assertFalse(any(c[:2] == ['systemctl','start'] for c in system.commands))
        self.assert_can_untouched(system, before)
        self.assertEqual(system.p('/data/km3/state/estop-latch.json').read_bytes(), b'persisted estop')

    def test_first_missing_can_log_is_prepared_before_start_and_maintenance_is_passive(self):
        import importlib.util
        system, board = self.fixture()
        log = system.p('/data/km3/logs/km3-can.log'); log.unlink()
        module_spec = importlib.util.spec_from_file_location('can_log_deployment_fixture', local.REPO/'device/deploy/setup_can.py')
        can = importlib.util.module_from_spec(module_spec); module_spec.loader.exec_module(can)
        config = {'storage': {'data_root': str(system.p('/data/km3')), 'log_max_bytes': 64,
                              'log_retention_days': 3, 'log_archive_max_bytes': 4096}}
        config_path=system.p('/can-maintenance-config.json');config_path.write_text(json.dumps(config))
        original_run = system.run; starts=[]
        def run(args, allowed=(0,), **kwargs):
            if args[:2] == ['systemctl','start']:
                starts.append(args)
                self.assertTrue(log.is_file())
                self.assertEqual((log.stat().st_uid,log.stat().st_gid,log.stat().st_mode & 0o777), (*system.owner(),0o640))
                self.assertEqual(log.parent.stat().st_mode & 0o777,0o700)
                with patch.object(can.pwd,'getpwnam',return_value=type('Account',(),{'pw_uid':system.owner()[0]})()), \
                     patch.object(can,'commands',side_effect=AssertionError('no CAN plan')), \
                     patch.object(can,'check_interfaces',side_effect=AssertionError('no CAN interfaces')), \
                     patch.object(can.subprocess,'run',side_effect=AssertionError('no CAN commands')):
                    self.assertEqual(can.main(['--config',str(config_path),'--maintain-log-only']),0)
            return original_run(args,allowed,**kwargs)
        system.run=run
        self.assertEqual(self.apply(board)['exit_code'],0)
        self.assertEqual(len(starts),1)
        self.assertFalse(any('km3-can.service' in c for c in system.commands))

    def test_missing_replay_refuses_activation_without_initialization_optin(self):
        system, board = self.fixture()
        state = system.p('/data/km3/state/replay.json'); state.unlink()
        with self.assertRaisesRegex(remote.DeployError, '高水位永久丢失'):
            self.apply(board)
        self.assertFalse(state.exists())
        self.assertFalse(any('--initialize-security-state' in c for c in system.commands))
        self.assertFalse(any(c[:2] in (['systemctl', 'stop'], ['systemctl', 'start']) for c in system.commands))
        self.assertEqual(os.readlink(system.p('/opt/km3/current')), 'releases/v1')
        self.assertEqual(system.p('/data/km3/state/estop-latch.json').read_bytes(), b'persisted estop')

    def test_explicit_initialization_records_risk_and_keeps_state_on_rollback(self):
        system, board = self.fixture()
        state = system.p('/data/km3/state/replay.json'); state.unlink()
        original = system.run
        def run(args, allowed=(0,), **kwargs):
            if '--initialize-security-state' in args:
                system.commands.append(args)
                state.write_bytes(b'new replay highwater')
                return subprocess.CompletedProcess(args, 0, '', '')
            return original(args, allowed, **kwargs)
        system.run = run
        system.fail = '数据挂载已就绪'
        blob = make_blob('v2')
        with self.assertRaises(remote.DeployError) as caught:
            board.apply('/mnt/ssd', blob, remote.digest(blob), activate=True,
                        preserve_can_state=True, initialize_security_state=True)
        receipt = json.loads(str(caught.exception))
        self.assertIn('高水位永久丢失', receipt['security_state_initialization_risk'])
        self.assertEqual(receipt['security_state_initialized'], '/data/km3/state/replay.json')
        self.assertEqual(state.read_bytes(), b'new replay highwater')
        self.assertEqual(sum('--initialize-security-state' in c for c in system.commands), 1)
        self.assertEqual(system.p('/data/km3/state/estop-latch.json').read_bytes(), b'persisted estop')

    def test_optin_never_overwrites_existing_replay(self):
        system, board = self.fixture(); blob = make_blob('v2')
        with patch.object(remote.time, 'sleep'):
            receipt = board.apply('/mnt/ssd', blob, remote.digest(blob), activate=True,
                                  preserve_can_state=True, initialize_security_state=True)
        self.assertNotIn('security_state_initialized', receipt)
        self.assertEqual(receipt['security_state_preserved_sha256'], remote.digest(b'preserved replay journal'))
        self.assertEqual(system.p('/data/km3/state/replay.json').read_bytes(), b'preserved replay journal')
        self.assertFalse(any('--initialize-security-state' in c for c in system.commands))

    def test_initialization_cli_propagates_only_explicit_optin_and_records_risk(self):
        system, board = self.fixture(); calls = []
        class SSH:
            def __init__(self, args): self.records = []
            def call(self, args, blob=b''):
                calls.append(args)
                if '--apply' not in args:
                    return board.snapshot('/mnt/ssd', activate=True, preserve_can_state=True)
                return {'exit_code': 0}
        evidence = system.p('/client-evidence'); evidence.mkdir()
        with patch.object(local.tempfile, 'mkdtemp', return_value=str(evidence)), \
             patch.object(local, 'build'), patch.object(local, 'package', return_value=({}, b'package')), \
             patch.object(local, 'source_identity', return_value={'git_head': 'a'*40}), \
             contextlib.redirect_stdout(io.StringIO()) as output:
            rc = local.main(['--apply', '--activate', '--preserve-can-state', '--initialize-security-state',
                             '--version', 'optin-v2'], ssh_class=SSH)
        self.assertEqual(rc, 0)
        self.assertNotIn('--initialize-security-state', calls[0])
        self.assertIn('--initialize-security-state', calls[1])
        self.assertIn('高水位永久丢失', output.getvalue())
        self.assertIn('security_state_initialization_risk', json.loads((evidence/'receipt.json').read_text()))
        self.assertEqual(system.commands, [])

    def test_initialization_without_activation_rejected_before_ssh(self):
        with patch.object(local, 'SSH', side_effect=AssertionError('no SSH')) as ssh, \
             contextlib.redirect_stderr(io.StringIO()):
            self.assertEqual(local.main(['--initialize-security-state']), 1)
        ssh.assert_not_called()

    def test_mode_requires_activation_and_cli_propagates_to_readonly_preflight(self):
        system, board = self.fixture()
        with self.assertRaisesRegex(remote.DeployError, '--activate'):
            board.snapshot('/mnt/ssd', preserve_can_state=True)
        calls=[]
        class SSH:
            def __init__(self, args): self.records=[]
            def call(self, args, blob=b''):
                calls.append(args)
                return board.snapshot('/mnt/ssd', activate=True, preserve_can_state=True)
        evidence=system.p('/client-evidence');evidence.mkdir()
        with patch.object(local.tempfile,'mkdtemp',return_value=str(evidence)),contextlib.redirect_stdout(io.StringIO()):
            rc=local.main(['--check','--activate','--preserve-can-state'],ssh_class=SSH)
        self.assertEqual(rc,0)
        self.assertEqual(calls,[['--data-source','/mnt/ssd','--activate','--preserve-can-state']])
        self.assertEqual(system.commands,[])


class PackageTests(unittest.TestCase):
    def test_real_package_curated_files_library_alias_and_hash(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            build = root / 'build'
            build.mkdir()
            for name in remote.BINS:
                (build / name).write_bytes(elf())
            (build / 'libpmp4010_velocity.so.1.0.0').write_bytes(elf())
            (build / 'libpmp4010_velocity.so.1').symlink_to('libpmp4010_velocity.so.1.0.0')
            (build / 'libpmp4010_velocity.so').symlink_to('libpmp4010_velocity.so.1')
            (build / 'CMakeCache.txt').write_text('KM3_SANITIZER:STRING=none\n')
            manifest, blob = local.package(build, 'actual-v1', {'git_head': 'real-source', 'dirty': True}, root / 'out.tar.gz')
            checked, files = remote.unpack(blob, remote.digest(blob))
            self.assertEqual(manifest, checked)
            self.assertEqual(files[remote.LIB][0], elf())
            self.assertEqual(files[remote.LIB + '.1'][0], elf())
            self.assertIn('hwtools/hwtui/tui.py', files)
            self.assertIn('hwtools/drivers/pmp4010/od.json', files)
            self.assertNotIn('hwtools/drivers/pmp4010/_test_manual.py', files)
            self.assertFalse(any('driver-dashboard' in n or 'harness' in n or n.endswith('.log') for n in files))
            for name in remote.BINS:
                (build / name).unlink()
                with self.assertRaisesRegex(remote.DeployError, '缺少必要'):
                    local.package(build, 'bad', {}, root / 'bad.tar.gz')
                (build / name).write_bytes(elf())
            (build / 'libpmp4010_velocity.so').unlink()
            with self.assertRaisesRegex(remote.DeployError, '共享库缺失'):
                local.package(build, 'bad', {}, root / 'bad.tar.gz')

    def test_clear_tool_is_required_and_requires_exact_executable_mode(self):
        for change, message in ((lambda files: files.pop(remote.CLEAR_ESTOP), '必要产物'),
                                (lambda files: files.update({remote.CLEAR_ESTOP: (elf(), 0o777)}), '执行权限')):
            with self.subTest(message=message):
                blob = make_blob(changes=change)
                with self.assertRaisesRegex(remote.DeployError, message):
                    remote.unpack(blob, remote.digest(blob))

    def test_mutable_runtime_dependency_or_script_is_rejected(self):
        for name in [remote.LIB,'launch_process.py','hwtools/hwtui/helper.py']:
            with self.subTest(name=name):
                blob=make_blob(changes=lambda files:files.update({name:(elf() if name==remote.LIB else b'# python',0o666)}))
                with self.assertRaisesRegex(remote.DeployError,'权限'):
                    remote.unpack(blob,remote.digest(blob))

    def test_wrong_hash_arch_sanitizer_missing(self):
        blob = make_blob()
        with self.assertRaisesRegex(remote.DeployError, 'SHA256'):
            remote.unpack(blob, '0' * 64)
        for changes, message in ((lambda f: f.update({remote.BINS[0]: (elf(62), 0o755)}), 'AArch64'),
                                 (lambda f: f.update({remote.LIB: (elf() + b'libasan.so', 0o644)}), 'sanitizer'),
                                 (lambda f: f.pop(remote.LIB), '必要产物')):
            blob = make_blob(changes=changes)
            with self.assertRaisesRegex(remote.DeployError, message):
                remote.unpack(blob, remote.digest(blob))

    def test_tar_traversal_symlink_hardlink_duplicate_refused(self):
        for name, kind in (('../escape', tarfile.REGTYPE), ('/escape', tarfile.REGTYPE),
                           ('alias', tarfile.SYMTYPE), ('alias', tarfile.LNKTYPE)):
            with self.subTest(name=name, kind=kind):
                out = io.BytesIO()
                with tarfile.open(fileobj=out, mode='w:gz') as archive:
                    item = tarfile.TarInfo(name)
                    item.type, item.linkname = kind, '/etc/passwd'
                    archive.addfile(item, io.BytesIO(b''))
                blob = out.getvalue()
                with self.assertRaisesRegex(remote.DeployError, '非法'):
                    remote.unpack(blob, remote.digest(blob))

    def test_inner_manifest_mismatch_refused(self):
        blob = make_blob()
        out = io.BytesIO()
        with tarfile.open(fileobj=io.BytesIO(blob), mode='r:gz') as original, tarfile.open(fileobj=out, mode='w:gz') as modified:
            for item in original:
                data = original.extractfile(item).read()
                if item.name == remote.BINS[1]:
                    data += b'tampered'
                    item.size = len(data)
                modified.addfile(item, io.BytesIO(data))
        blob = out.getvalue()
        with self.assertRaisesRegex(remote.DeployError, 'hash/size/mode'):
            remote.unpack(blob, remote.digest(blob))


class CLITests(unittest.TestCase):
    def test_help_no_network_any_cwd(self):
        with tempfile.TemporaryDirectory() as folder:
            result = subprocess.run([str(local.REPO / 'tools/deploy_board.sh'), '--help'], cwd=folder,
                                    capture_output=True, text=True, env={**os.environ, 'PATH': os.environ['PATH']})
        self.assertEqual(result.returncode, 0)
        self.assertIn('默认只读', result.stdout)
        self.assertIn('--apply', result.stdout)

    def test_non_tty_default_only_check_and_receipt(self):
        records = []
        class FakeSSH:
            def __init__(self, args):
                self.records = []
            def call(self, args, blob=b''):
                records.append(args)
                return {'architecture': 'aarch64', 'serial': 'test-serial', 'installation': '首次安装',
                        'services': {}, 'storage_plan': {}, 'blockers': [], 'ready': True}
        with tempfile.TemporaryDirectory() as folder, patch.object(local.tempfile, 'mkdtemp', return_value=folder), patch.object(local, 'build', side_effect=AssertionError('不应构建')):
            out = io.StringIO()
            with contextlib.redirect_stdout(out):
                self.assertEqual(local.main(['--host', 'other-board', '--port', '2222', '--data-source', '/media/disk'], ssh_class=FakeSSH), 0)
            self.assertEqual(records, [['--data-source', '/media/disk']])
            self.assertIn('--host other-board --user root --port 2222 --data-source /media/disk', out.getvalue())
            self.assertIn('只读检查结束', out.getvalue())
            self.assertEqual(json.loads((Path(folder) / 'receipt.json').read_text())['exit_code'], 0)

    def test_injection_refused_before_ssh(self):
        for argv in (['--host', '-oProxyCommand=evil'], ['--host', 'x;touch'], ['--version', '../x'],
                     ['--device-id', '${DEVICE_ID}'], ['--device-id', 'km3-user-001'],
                     ['--device-id', 'km3-test-abc'], ['--device-id', 'km3-REPLACE-test-1'], ['--data-source', '/mnt/ssd;id'],
                     ['--data-source', '/mnt/../etc'], ['--user', 'root;id'], ['--port', '0']):
            with self.subTest(argv=argv), patch.object(local.subprocess, 'run', side_effect=AssertionError('不得调用 SSH')):
                with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
                    try:
                        result = local.main(argv)
                    except SystemExit as exc:
                        result = exc.code
                self.assertNotEqual(result, 0)

    def test_apply_cli_real_package_fake_build_and_ssh_to_temp_board(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            evidence = root / 'evidence'
            evidence.mkdir()
            system = FakeSystem(root / 'board')
            board = remote.Board(system)
            captured = []
            class FakeSSH:
                def __init__(self, args):
                    self.records = []
                def call(self, args, blob=b''):
                    captured.append(args)
                    if '--apply' not in args:
                        return board.snapshot('/mnt/ssd')
                    values = dict(zip(args[::2], args[1::2])) if '--apply' not in args else None
                    get = lambda flag: args[args.index(flag) + 1]
                    return board.apply(get('--data-source'), blob, get('--package-sha256'), get('--device-id'),
                                       (get('--expected-serial'), get('--expected-boot-id')))
            def fake_build(build_dir, logs, manual):
                build_dir.mkdir()
                for name in remote.BINS:
                    (build_dir / name).write_bytes(elf())
                (build_dir / 'CMakeCache.txt').write_text('KM3_SANITIZER:STRING=none\n')
                (build_dir / 'libpmp4010_velocity.so.1.0.0').write_bytes(elf())
                (build_dir / 'libpmp4010_velocity.so.1').symlink_to('libpmp4010_velocity.so.1.0.0')
                (build_dir / 'libpmp4010_velocity.so').symlink_to('libpmp4010_velocity.so.1')
            original_mkdtemp = tempfile.mkdtemp
            def allocate(*args, **kwargs):
                if kwargs.get('prefix') == 'km3-board-deploy-':
                    return str(evidence)
                return original_mkdtemp(*args, **kwargs)
            with patch.object(local.tempfile, 'mkdtemp', side_effect=allocate), \
                 patch.object(local, 'build', side_effect=fake_build), \
                 patch.object(local, 'source_identity', return_value={'git_head': 'a' * 40, 'dirty': True}):
                with contextlib.redirect_stdout(io.StringIO()):
                    rc = local.main(['--apply', '--version', 'cli-v1', '--build-dir', str(root / 'build')], ssh_class=FakeSSH)
            self.assertEqual(rc, 0)
            self.assertEqual(os.readlink(system.p('/opt/km3/current')), 'releases/cli-v1')
            receipt = json.loads((evidence / 'receipt.json').read_text())
            self.assertEqual(receipt['remote_receipt']['exit_code'], 0)
            self.assertEqual((evidence / 'receipt.json').stat().st_mode & 0o777, 0o600)
            self.assertEqual(captured[0], ['--data-source', '/mnt/ssd'])
            self.assertIn('--expected-serial', captured[1])
            self.assertEqual(remote.digest((evidence / 'package.tar.gz').read_bytes()), receipt['package_sha256'])
            for argv in system.commands:
                self.assertFalse(any(a in ('enable', 'start', 'restart', 'stop', 'ip') for a in argv))

    def test_system_validate_only_safe_config_flag_and_missing_library_refused(self):
        with tempfile.TemporaryDirectory() as folder:
            stage = Path(folder)
            for name in remote.BINS:
                (stage / name).write_bytes(elf())
            config = stage / 'candidate.json'
            config.write_text('{}')
            system = remote.System(folder)
            calls = []
            def good(args, **kwargs):
                calls.append(args)
                return subprocess.CompletedProcess(args, 0, 'libc.so.6 => /lib/libc.so.6', '')
            system.run = good
            system.validate(stage, config)
            self.assertIn('--validate-config-only', calls[-1])
            self.assertIn('--require-config', calls[-1])
            self.assertFalse(any('--duration-s' in args for args in calls))
            system.run = lambda args, **kwargs: subprocess.CompletedProcess(args, 0, 'libmissing.so => not found', '')
            with self.assertRaisesRegex(remote.DeployError, '动态运行依赖不满足'):
                system.validate(stage, config)

    def test_ssh_argv_options_quote_and_failure_chinese(self):
        args = local.parser().parse_args([])
        ssh = local.SSH(args)
        self.assertIn('BatchMode=yes', ssh.base)
        self.assertIn('StrictHostKeyChecking=accept-new', ssh.base)
        with patch.object(local.subprocess, 'run', return_value=subprocess.CompletedProcess([], 255, b'', b'Permission denied')):
            with self.assertRaisesRegex(remote.DeployError, 'SSH/板端 Python'):
                ssh.call(['--data-source', '/mnt/ssd'])

    def test_ssh_failure_summary_preserves_raw_receipt(self):
        ssh = local.SSH(local.parser().parse_args([]))
        detail = {'source': {'files': {'huge-source-mapping': 'x' * 1000}},
                  'phase': '动态依赖及配置校验', 'error': '配置错误', 'rollback': '无需回退',
                  'cleanup_errors': [], 'command_results': [{'argv': ['rt', '--validate-config-only'],
                    'exit_code': 3, 'stdout': 'out', 'stderr': 'EINVALID_CONFIG'}]}
        response = json.dumps({'error': json.dumps(detail), 'exit_code': 1}).encode()
        with patch.object(local.subprocess, 'run', return_value=subprocess.CompletedProcess([], 1, response, b'raw stderr')):
            with self.assertRaises(remote.DeployError) as caught:
                ssh.call(['--apply'])
        message = str(caught.exception)
        for expected in ('动态依赖及配置校验', 'rc=3', 'out', 'EINVALID_CONFIG', '无需回退'):
            self.assertIn(expected, message)
        self.assertNotIn('huge-source-mapping', message)
        self.assertEqual(ssh.records[0]['stdout'], response.decode())
        self.assertEqual(ssh.records[0]['stderr'], 'raw stderr')

    def test_facts_python_c_source_not_process_but_real_tool_is(self):
        with tempfile.TemporaryDirectory() as folder:
            system = remote.System(folder)
            proc = system.p('/proc')
            (proc / 'sys/kernel/random').mkdir(parents=True)
            (proc / 'sys/kernel/random/boot_id').write_text('testboot')
            for pid, args, comm in [('1000', ['python3', '-c', "path='/opt/km3/current'; text='pmp4010.py'"], 'python3'),
                                    ('1001', ['/bin/sh', '-c', "python3 -c 'source /opt/km3/current'"], 'sh')]:
                entry = proc / pid
                entry.mkdir()
                (entry / 'exe').symlink_to('/usr/bin/' + comm)
                (entry / 'comm').write_text(comm)
                (entry / 'cmdline').write_bytes(b'\0'.join(a.encode() for a in args))
            system.run = lambda *a, **k: subprocess.CompletedProcess([], 0, 'LoadState=not-found\nActiveState=inactive\n', '')
            self.assertEqual(system.facts()['processes'], [])
            (proc / '1000/cmdline').write_bytes(b'python3\0/tmp/pmp4010.py\0--interface\0can1')
            self.assertEqual([p['pid'] for p in system.facts()['processes']], ['1000'])


if __name__ == '__main__':
    unittest.main(verbosity=2)
