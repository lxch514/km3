"""Synthetic local-only uplink tests. No SSH, hardware, systemd or network IO."""
import ast
import contextlib
import copy
import importlib.util
import io
import json
import os
from pathlib import Path
import stat
import subprocess
import sys
import tempfile
import types
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import board_backup_uplink as uplink
import deploy_board as local
import deploy_board_remote as remote
import provision_board as provision_local
import provision_board_remote as provision
from test_deploy_board import FakeSystem, make_blob
import test_board_provision as provision_tests

SITE = json.loads((Path(__file__).resolve().parents[1] / 'backup-uplink-site.example.json').read_text())


def watchdog_fake_output(argv, state):
    """Typed public systemd responses; used only by offline runner fixtures."""
    if argv[0] == 'systemd-run':
        state['script'] = argv[-1]
        state['unit'] = next(arg.split('=',1)[1] for arg in argv if arg.startswith('--unit='))
        state['seconds'] = int(next(arg.split('=',1)[1][:-1] for arg in argv if arg.startswith('--on-active=')))
        state['deadline_us'] = uplink.time.clock_gettime_ns(uplink.time.CLOCK_MONOTONIC)//1000 + state['seconds']*1000000
        state['stopped'] = False
        return ''
    if argv[:2] == ['systemctl','stop'] and any('km3-provision-rollback-' in arg for arg in argv):
        state['stopped'] = True
        return ''
    if argv[0] != 'busctl':
        return None
    def obj(unit):
        return '/org/freedesktop/systemd1/unit/'+''.join(c if c.isascii() and c.isalnum() else '_{:02x}'.format(ord(c)) for c in unit)
    if argv[1] == 'call':
        if argv[5] == 'GetUnit':return 'o '+json.dumps(obj(argv[-1]))
        if argv[5] == 'ListJobs':return 'a(usssoo) 0'
        if argv[5] == 'ListUnits':
            rows=[]
            for suffix in ('.timer','.service'):
                unit=state['unit']+suffix
                active=suffix=='.timer' and not state['stopped']
                row=[unit,'fake rollback','loaded','active' if active else 'inactive','waiting' if active else 'dead','',obj(unit),'0','','/']
                rows.extend(json.dumps(value) if index!=7 else value for index,value in enumerate(row))
            return 'a(ssssssouso) 2 '+' '.join(rows)
    name=argv[-1]
    if name=='Job':return '(uo) 0 "/"'
    if name=='ActiveState':return 's '+json.dumps('active' if argv[3].endswith('_2etimer') and not state['stopped'] else 'inactive')
    if name=='SubState':return 's '+json.dumps('waiting' if argv[3].endswith('_2etimer') and not state['stopped'] else 'dead')
    if name=='NextElapseUSecMonotonic':return 't '+str(state['deadline_us'])
    if name=='TimersMonotonic':return 'a(stt) 1 "OnActiveUSec" '+str(state['seconds']*1000000)+' '+str(state['deadline_us'])
    if name=='ExecStart':return 'a(sasbttttuii) 1 "/usr/bin/python3" 2 "/usr/bin/python3" '+json.dumps(state['script'])+' false 0 0 0 0 0 0 0'
    raise AssertionError('unexpected fake watchdog command '+repr(argv))


def fake_root_metadata(original):
    def read(path, *args, **kwargs):
        st = original(path, *args, **kwargs)
        values = {name: getattr(st, name) for name in dir(st) if name.startswith('st_')}
        values.update(st_uid=0, st_gid=0)
        return types.SimpleNamespace(**values)
    return read


@contextlib.contextmanager
def root_metadata():
    # Files are owned by the unprivileged test runner. Emulate root ownership,
    # retaining real type/mode/nlink/inode/bytes checks; never chown the host.
    with patch.object(Path, 'lstat', fake_root_metadata(Path.lstat)), patch.object(uplink.os, 'fstat', fake_root_metadata(os.fstat)):
        yield


class SiteTests(unittest.TestCase):
    def test_frozen_renderer_matches_both_files_byte_for_byte(self):
        path = local.REPO / 'docs/协作开发/主框架/证据/M8/network/nm_restore_design.py'
        spec = importlib.util.spec_from_file_location('frozen_uplink_design', path)
        frozen = importlib.util.module_from_spec(spec); spec.loader.exec_module(frozen)
        site = {k: v for k, v in SITE.items() if k != 'schema_version'}
        site.update(expected_boot='00000000-0000-0000-0000-000000000000', expected_config_sha256='a'*64,
                    direct_cidr='192.0.2.1/24', rollback_seconds=600, run_id='synthetic')
        expected = frozen.render(site); actual = uplink.render(SITE)
        self.assertEqual(actual['profile_uuid'], expected['profile_uuid'])
        self.assertEqual(actual['files'], {k:v.encode() for k,v in expected['files'].items()})

    def test_site_changes_reach_selectors_priorities_and_stable_uuid(self):
        before = uplink.render(SITE)
        changed = {**SITE, 'expected_serial':'other-board', 'iface':'backup8', 'usb_vendor':'5678',
                   'usb_product':'def0', 'usb_id_path':'platform-other:1.0', 'usb_interface_number':'02',
                   'route_metric':850, 'dns_priority':300, 'autoconnect_priority':80}
        after = uplink.render(changed)
        self.assertNotEqual(before['profile_uuid'], after['profile_uuid'])
        self.assertEqual(after, uplink.render(changed))
        profile = after['files'][uplink.PROFILE].decode(); rule = after['files'][uplink.RULE].decode()
        for text in ('interface-name=backup8\n', 'route-metric=850\n', 'dns-priority=300\n', 'autoconnect-priority=80\n'):
            self.assertIn(text, profile)
        for text in ('"5678"', '"def0"', '"platform-other:1.0"', '"02"', 'KERNEL=="backup8"'):
            self.assertIn(text, rule)
        self.assertNotIn('modem', profile)

    def test_schema_injection_secrets_types_bounds_and_unknown_fields_rejected(self):
        changes = [{'password':'bad'}, {'expected_boot':'bad'}, {'schema_version':True}, {'iface':'x";run'},
                   {'iface':SITE['main_iface']}, {'usb_vendor':'1234"'}, {'usb_driver':'qmi_wwan'},
                   {'usb_id_path':'path*'}, {'usb_interface_number':'0'}, {'expected_serial':'bad\n'},
                   {'route_metric':True}, {'route_metric':0}, {'route_metric':4294967296}, {'dns_priority':-1},
                   {'dns_priority':32768}, {'autoconnect_priority':1000},
                   {'health_url':'https://user:secret@example.invalid/x'}, {'health_url':'http://example.invalid/x'},
                   {'health_url':'https://example.invalid/x?token=secret'}, {'health_url':'https://example.invalid/x#secret'},
                   {'health_url':'https://example.invalid:99999/x'}, {'health_url':'https://example.invalid/x\nrun'}]
        for change in changes:
            with self.subTest(change=change), self.assertRaises(ValueError):
                uplink.validate({**SITE, **change})
        with self.assertRaises(ValueError): uplink.validate({k:v for k,v in SITE.items() if k!='iface'})

    def test_missing_invalid_duplicate_site_is_rejected_before_ssh(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder); bad = root/'bad.json'; bad.write_text('{"iface":1,"iface":2}')
            spec = root/'spec.json'; spec.write_text(json.dumps({'expected_serial':SITE['expected_serial'],
                 'uplink_iface':SITE['main_iface'],'direct_iface':SITE['direct_iface']}))
            for path in (root/'absent.json', bad, local.REPO/'tools/backup-uplink-site.example.json'):
                with self.subTest(path=path), patch.object(local, 'SSH', side_effect=AssertionError('no SSH')), contextlib.redirect_stderr(io.StringIO()), contextlib.redirect_stdout(io.StringIO()):
                    self.assertEqual(local.main(['--backup-uplink-site',str(path)],ssh_class=local.SSH),1)
                with patch.object(provision_local, 'SSH', side_effect=AssertionError('no SSH')), self.assertRaises((ValueError, OSError)):
                    provision_local.main(['--spec-file',str(spec),'--backup-uplink-site',str(path)])

    def test_embedded_remote_module_runs_without_installed_helper(self):
        for path in (local.REMOTE, Path(provision.__file__)):
            source = uplink.remote_source(path)
            result = subprocess.run([sys.executable,'-I','-c',source,'--help'], cwd='/', capture_output=True,text=True)
            self.assertEqual(result.returncode,0,result.stderr)
            self.assertIn('usage:',result.stdout)
        with tempfile.TemporaryDirectory() as folder:
            probe=Path(folder)/'probe.py'
            probe.write_text('import board_backup_uplink as u\nprint(u.implementation_sha256())\n')
            result=subprocess.run([sys.executable,'-I','-c',uplink.remote_source(probe)],cwd='/',capture_output=True,text=True)
            self.assertEqual(result.returncode,0,result.stderr)
            self.assertEqual(result.stdout.strip(),remote.digest(Path(uplink.__file__).read_bytes()))

    def test_host_cli_forwards_same_validated_site_through_check_and_apply(self):
        with tempfile.TemporaryDirectory() as folder:
            root=Path(folder);site=root/'site.json';site.write_text(json.dumps(SITE));evidence=root/'evidence';evidence.mkdir()
            calls=[]
            class SSH:
                records=[]
                def __init__(self,args):pass
                def call(self,args,blob=b''):
                    calls.append((args,blob))
                    if '--apply' in args:return {'previous':'v1'}
                    return {'architecture':'aarch64','serial':SITE['expected_serial'],'boot_id':'test-boot',
                            'installation':'完整已有安装','services':{},'blockers':[],'ready':True}
            with patch.object(local,'source_identity',return_value={'git_head':'a'*40}),\
                 patch.object(local,'build',return_value=None),patch.object(local,'package',return_value=({},b'payload')),\
                 patch.object(local.tempfile,'mkdtemp',return_value=str(evidence)),contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(local.main(['--backup-uplink-site',str(site),'--apply','--version','cli',
                                 '--build-dir',str(root/'build')],ssh_class=SSH),0)
            self.assertEqual(len(calls),2)
            for args,blob in calls:self.assertEqual(json.loads(args[args.index('--backup-uplink-site-json')+1]),SITE)
            self.assertIn('--expected-serial',calls[1][0]);self.assertIn('--expected-boot-id',calls[1][0])
            self.assertEqual(calls[1][1],b'payload')

    def test_provision_cli_sends_explicit_site_and_rollback_budget_without_installing_helper(self):
        with tempfile.TemporaryDirectory() as folder:
            root=Path(folder);site=root/'site.json';site.write_text(json.dumps(SITE));spec=root/'spec.json'
            spec.write_text(json.dumps({'expected_serial':SITE['expected_serial'],'uplink_iface':SITE['main_iface'],
                                        'direct_iface':SITE['direct_iface']}))
            with patch.object(provision_local.subprocess,'run',return_value=subprocess.CompletedProcess([],0,b'',b'')) as call:
                self.assertEqual(provision_local.main(['--spec-file',str(spec),'--backup-uplink-site',str(site),
                                 '--network-rollback-seconds','650']),0)
            import shlex
            argv=shlex.split(call.call_args.args[0][-1])
            self.assertIn('650',argv);self.assertIn('board_backup_uplink',argv[2])
            self.assertEqual(json.loads(call.call_args.kwargs['input'])['backup_uplink_site'],SITE)


class UplinkSystem(FakeSystem):
    def __init__(self, root):
        super().__init__(root)
        self.info['serial'] = SITE['expected_serial']
        self.active = uplink.render(SITE)['profile_uuid']
        self.routes = [{'dst':'default','dev':SITE['main_iface'],'metric':100},
                       {'dst':'default','dev':SITE['iface'],'metric':SITE['route_metric']}]

    def run(self, args, allowed=(0,), **kwargs):
        if args[0] == 'nmcli':
            self.commands.append(args)
            if args == ['nmcli','-g','GENERAL.CON-UUID','device','show',SITE['iface']]:
                return subprocess.CompletedProcess(args,0,self.active+'\n','')
            raise AssertionError('network mutation or unexpected query: '+repr(args))
        if args == ['ip','-j','-4','route','show','default']:
            self.commands.append(args)
            return subprocess.CompletedProcess(args,0,json.dumps(self.routes),'')
        return super().run(args,allowed,**kwargs)

    def install_site(self):
        for name, data in uplink.render(SITE)['files'].items():
            path = self.p(name); path.parent.mkdir(parents=True,exist_ok=True)
            path.write_bytes(data); path.chmod(uplink.MODES[name])
        for path in self.root.rglob('*'):
            if path.is_dir(): path.chmod(0o755)


class PreservationTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(); self.addCleanup(self.tmp.cleanup)
        self.system = UplinkSystem(self.tmp.name); self.system.install_site()

    def test_upgrade_preserves_exact_bytes_metadata_active_connection_and_defaults(self):
        # Install ordinary payload first; then perform an actual version upgrade.
        board = remote.Board(self.system)
        blob = make_blob('v1'); board.apply('/mnt/ssd',blob,remote.digest(blob))
        before = {p:self.system.p(p).stat() for p in uplink.MODES}
        with root_metadata():
            board = remote.Board(self.system,SITE)
            proof = board.snapshot('/mnt/ssd')['backup_uplink_preserved']
            blob = make_blob('v2'); receipt = board.apply('/mnt/ssd',blob,remote.digest(blob))
        self.assertEqual(receipt['backup_uplink_preserved'],proof)
        self.assertEqual(self.system.active,uplink.render(SITE)['profile_uuid'])
        for name,data in uplink.render(SITE)['files'].items():
            self.assertEqual(self.system.p(name).read_bytes(),data)
            after=self.system.p(name).stat()
            self.assertEqual((after.st_ino,after.st_mtime_ns,after.st_mode,after.st_uid,after.st_gid,after.st_nlink),
                             (before[name].st_ino,before[name].st_mtime_ns,before[name].st_mode,before[name].st_uid,before[name].st_gid,before[name].st_nlink))
        self.assertFalse(any(c[0] in ('udevadm','mmcli') or c[:2] in (['nmcli','connection'],['nmcli','device']) for c in self.system.commands))
        self.assertFalse(any('unbind' in str(c) or 'bind' in str(c) and 'mount' not in c for c in self.system.commands))

    def test_missing_drift_wrong_mode_hardlink_and_inactive_refuse_before_write(self):
        target=self.system.p(uplink.PROFILE); original=target.read_bytes()
        mutations=(lambda:target.unlink(),lambda:target.write_bytes(b'drift'),lambda:target.chmod(0o644),
                   lambda:os.link(target,self.system.p('/etc/linked-profile')),lambda:setattr(self.system,'active','wrong-uuid'))
        for mutate in mutations:
            with self.subTest(mutate=mutate):
                if target.exists(): target.unlink()
                target.write_bytes(original);target.chmod(0o600)
                self.system.p('/etc/linked-profile').unlink(missing_ok=True);self.system.active=uplink.render(SITE)['profile_uuid']
                mutate();blob=make_blob('refused')
                with root_metadata(), self.assertRaises(remote.DeployError):
                    remote.Board(self.system,SITE).apply('/mnt/ssd',blob,remote.digest(blob))
                self.assertFalse(self.system.p('/opt/km3').exists())

    def test_symlink_parent_nonroot_and_writable_path_rejected(self):
        with self.assertRaises(ValueError): uplink.checked_file(uplink.PROFILE,self.system.p)
        parent=self.system.p(uplink.PROFILE).parent;parent.chmod(0o777)
        with root_metadata(),self.assertRaises(ValueError): uplink.checked_file(uplink.PROFILE,self.system.p)
        parent.chmod(0o755)
        target=self.system.p(uplink.RULE);target.unlink();target.symlink_to(self.system.p(uplink.PROFILE))
        with root_metadata(),self.assertRaises(ValueError): uplink.checked_file(uplink.RULE,self.system.p)

    def test_wrong_serial_or_dangerous_priority_or_missing_default_refused(self):
        for site, routes in (({**SITE,'expected_serial':'other'},self.system.routes),
                             ({**SITE,'route_metric':50},self.system.routes),
                             (SITE,[self.system.routes[1]]),(SITE,[self.system.routes[0]])):
            # Render site bytes so priority tests exercise runtime route checks.
            for name,data in uplink.render(site)['files'].items(): self.system.p(name).write_bytes(data)
            self.system.routes=routes
            with root_metadata():
                self.assertFalse(remote.Board(self.system,site).snapshot('/mnt/ssd')['ready'])

    def test_without_flag_preserves_even_unknown_existing_backup_and_has_no_network_queries(self):
        self.system.p(uplink.PROFILE).write_bytes(b'existing site config not owned by this tool')
        before={p:self.system.p(p).read_bytes() for p in uplink.MODES}
        blob=make_blob('unconfigured');remote.Board(self.system).apply('/mnt/ssd',blob,remote.digest(blob))
        self.assertEqual(before,{p:self.system.p(p).read_bytes() for p in uplink.MODES})
        self.assertFalse(any(c[0] in ('nmcli','ip','udevadm','mmcli') for c in self.system.commands))

    def test_mid_upgrade_drift_refuses_switch_and_restores_previous_payload(self):
        board=remote.Board(self.system);blob=make_blob('v1');board.apply('/mnt/ssd',blob,remote.digest(blob))
        original=self.system.failpoint
        def mutate(phase):
            if phase=='新版本已落盘': self.system.p(uplink.RULE).write_bytes(b'external drift')
            original(phase)
        self.system.failpoint=mutate
        blob=make_blob('v2')
        with root_metadata(),self.assertRaises(remote.DeployError): remote.Board(self.system,SITE).apply('/mnt/ssd',blob,remote.digest(blob))
        self.assertEqual(os.readlink(self.system.p('/opt/km3/current')),'releases/v1')
        self.assertEqual(self.system.p(uplink.RULE).read_bytes(),b'external drift')

    def test_manifest_helper_identity_mismatch_refuses_before_any_board_write(self):
        blob=make_blob('wrong-helper');original=remote.unpack
        def changed(*args):
            manifest,files=original(*args);manifest['source']['files']={'tools/board_backup_uplink.py':'0'*64}
            return manifest,files
        with patch.object(remote,'unpack',side_effect=changed),self.assertRaisesRegex(remote.DeployError,'helper SHA256'):
            remote.Board(self.system).apply('/mnt/ssd',blob,remote.digest(blob))
        self.assertFalse(self.system.p('/opt/km3').exists());self.assertEqual(self.system.commands,[])


class ProvisionUplinkTests(unittest.TestCase):
    def test_watchdog_stops_writer_tree_before_killing_and_ignores_reused_pid(self):
        procstat=lambda value:'999 (nm cli with spaces) '+('0 '*19)+value+'\n'
        files={'/proc/sys/kernel/random/boot_id':'same-boot','/proc/900/stat':procstat('100'),
               '/proc/900/task/900/children':'901','/proc/901/stat':procstat('101'),
               '/proc/901/task/901/children':''}
        with patch.object(Path,'read_text',side_effect=lambda *a,**kw:files[str(a[0])],autospec=True),patch.object(uplink.os,'kill') as kill:
            uplink.terminate_writer({'boot_id':'same-boot','pid':900,'pid_start':'100'})
            self.assertEqual([c.args for c in kill.call_args_list],[(900,uplink.signal.SIGSTOP),(901,uplink.signal.SIGSTOP),
                              (901,uplink.signal.SIGKILL),(900,uplink.signal.SIGKILL)])
            kill.reset_mock();uplink.terminate_writer({'boot_id':'same-boot','pid':900,'pid_start':'wrong-start'})
            kill.assert_not_called()

    def provision_fixture(self, folder):
        root=Path(folder)
        def p(value):
            path=Path(value)
            if path.is_absolute() and not path.is_relative_to(root): return root/str(path).lstrip('/')
            return path
        spec={**provision_tests.SPEC,'expected_serial':SITE['expected_serial'],'direct_iface':SITE['direct_iface'],
              'uplink_iface':SITE['main_iface'],'direct_cidr':'192.0.2.1/24','backup_uplink_site':SITE}
        config=provision_tests.ProvisionTests().config()
        old_uuid='00000000-0000-0000-0000-000000000001';main_uuid='00000000-0000-0000-0000-000000000002'
        initial={
            '/proc/device-tree/serial-number':(SITE['expected_serial']+'\0').encode(),
            '/proc/sys/kernel/random/boot_id':b'test-boot',
            '/proc/self/cmdline':b'python3\0-c\0fixed-test-implementation\0',
            '/etc/km3/device.json':json.dumps(config).encode(),
            '/etc/NetworkManager/system-connections/original-direct.nmconnection':('[connection]\nuuid='+old_uuid+'\nautoconnect=true\n').encode()}
        for name,data in initial.items():
            path=p(name);path.parent.mkdir(parents=True,exist_ok=True);path.write_bytes(data);path.chmod(0o600)
        for name in ('/data/km3-maintenance','/etc/udev/rules.d'):p(name).mkdir(parents=True,exist_ok=True)
        for path in root.rglob('*'):
            if path.is_dir():path.chmod(0o755)
        calls=[];state={}
        def run(argv,**kwargs):
            calls.append(list(argv));out=''
            watchdog_output=watchdog_fake_output(argv,state)
            if watchdog_output is not None:return subprocess.CompletedProcess(argv,0,watchdog_output,'')
            if argv[0]=='nmcli':
                if argv[1:3]==['-g','GENERAL.CON-UUID']:
                    out=old_uuid if argv[-1]==SITE['direct_iface'] else '' if argv[-1]==SITE['iface'] else main_uuid
                elif argv[1:3]==['-g','ipv4.method']:out='auto'
            elif argv[:2]==['systemctl','show']:
                if '--property=ExecStart' in argv:out=state['script']
                elif '--property=NextElapseUSecMonotonic' in argv:out='600000000'
                elif 'km3-dhcp.service' in argv:out='LoadState=not-found\nActiveState=inactive\nUnitFileState='
                else:out='ActiveState=inactive\n'*4
            elif argv[:2]==['systemctl','is-active']:out='active' if argv[-1].endswith('.timer') else 'inactive'
            elif argv[0]=='systemd-run':state['script']=argv[-1]
            elif argv[:2]==['systemctl','stop']:out=''
            elif argv[:4]==['ip','-j','-4','route']:out=json.dumps([{'dev':SITE['main_iface'],'metric':100}])
            elif argv[:4]==['ip','-j','-4','address']:out=json.dumps([{'addr_info':[{'local':'192.0.2.1','prefixlen':24}]}])
            elif argv[0]=='ip':out='[]'
            elif argv[0]=='ss':out=''
            elif argv[:2]!=['systemctl','daemon-reload']:raise AssertionError('unexpected command '+repr(argv))
            return subprocess.CompletedProcess(argv,0,out,'')
        return p,spec,initial,calls,run

    def run_provision(self,p,spec,run,args):
        out=io.StringIO()
        with patch.object(provision,'Path',side_effect=p), patch.object(provision,'protected'),\
             patch.object(provision.os,'geteuid',return_value=0),patch.object(provision.os,'chown'),\
             patch.object(provision.pwd,'getpwnam',return_value=types.SimpleNamespace(pw_uid=os.getuid(),pw_gid=os.getgid())),\
             patch.object(provision,'device_key',return_value='AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA='),\
             patch.object(provision.subprocess,'run',side_effect=run),patch.object(sys,'stdin',io.StringIO(json.dumps(spec))),\
             root_metadata(),contextlib.redirect_stdout(out):
            rc=provision.main(args)
        return rc,json.loads(out.getvalue())

    def test_full_first_provision_timer_precedes_writes_and_backup_follows_last_nm_reload(self):
        with tempfile.TemporaryDirectory() as folder:
            p,spec,initial,calls,run=self.provision_fixture(folder)
            rc,plan=self.run_provision(p,spec,run,[])
            self.assertEqual(rc,0)
            self.assertEqual(plan['generated_files'][uplink.PROFILE],uplink.render(SITE)['files'][uplink.PROFILE].decode())
            self.assertEqual(plan['generated_files'][uplink.RULE],uplink.render(SITE)['files'][uplink.RULE].decode())
            checks=[]
            def checked_run(argv,**kwargs):
                if argv[0]=='systemd-run':
                    self.assertEqual(p('/etc/km3/device.json').read_bytes(),initial['/etc/km3/device.json'])
                    self.assertFalse(p(uplink.PROFILE).exists());self.assertFalse(p(uplink.RULE).exists())
                if argv==['nmcli','connection','reload']:
                    checks.append('reload-before-backup-files')
                    self.assertFalse(p(uplink.PROFILE).exists());self.assertFalse(p(uplink.RULE).exists())
                return run(argv,**kwargs)
            rc,result=self.run_provision(p,spec,checked_run,['--apply','--expected-plan-sha256',plan['plan_sha256']])
            self.assertEqual(rc,0,result);self.assertEqual(checks,['reload-before-backup-files'])
            for name,data in uplink.render(SITE)['files'].items():
                self.assertEqual(p(name).read_bytes(),data)
                self.assertEqual(stat.S_IMODE(p(name).stat().st_mode),uplink.MODES[name])
            self.assertTrue(result['network_rollback']['cancelled_after_checks'])
            self.assertFalse(any(c[0] in ('udevadm','mmcli') or 'unbind' in str(c) for c in calls))
            self.assertFalse(any(c[:3]==['nmcli','connection','up'] and SITE['iface'] in c for c in calls))

    def test_full_provision_late_failure_restores_config_direct_profile_and_removes_new_pair(self):
        with tempfile.TemporaryDirectory() as folder:
            p,spec,initial,calls,run=self.provision_fixture(folder)
            _,plan=self.run_provision(p,spec,run,[])
            def fail_proof(*args,**kwargs):
                self.assertTrue(p(uplink.PROFILE).exists());self.assertTrue(p(uplink.RULE).exists())
                raise ValueError('injected post-install proof failure')
            with patch.object(uplink,'preserve',side_effect=fail_proof):
                rc,result=self.run_provision(p,spec,run,['--apply','--expected-plan-sha256',plan['plan_sha256']])
            self.assertEqual(rc,1);self.assertEqual(result['rollback'],'complete',result)
            self.assertFalse(p(uplink.PROFILE).exists());self.assertFalse(p(uplink.RULE).exists())
            for name in ('/etc/km3/device.json','/etc/NetworkManager/system-connections/original-direct.nmconnection'):
                self.assertEqual(p(name).read_bytes(),initial[name]);self.assertEqual(stat.S_IMODE(p(name).stat().st_mode),0o600)
            self.assertIn(['nmcli','connection','up',plan['plan']['old_direct_uuid']],calls)

    def test_first_provision_generates_pair_existing_preserves_and_partial_refuses(self):
        with tempfile.TemporaryDirectory() as folder:
            p=lambda name:Path(folder)/name.lstrip('/')
            spec={'expected_serial':SITE['expected_serial'],'uplink_iface':SITE['main_iface'],'direct_iface':SITE['direct_iface']}
            for name in uplink.render(SITE)['files']:
                p(name).parent.mkdir(parents=True,exist_ok=True)
            for path in Path(folder).rglob('*'):
                if path.is_dir(): path.chmod(0o755)
            with root_metadata():
                self.assertEqual(uplink.provision_files(SITE,SITE['expected_serial'],spec,p),uplink.render(SITE)['files'])
            for name,data in uplink.render(SITE)['files'].items():
                path=p(name);path.parent.mkdir(parents=True,exist_ok=True);path.write_bytes(data);path.chmod(uplink.MODES[name])
            for path in Path(folder).rglob('*'):
                if path.is_dir(): path.chmod(0o755)
            with root_metadata(): self.assertEqual(uplink.provision_files(SITE,SITE['expected_serial'],spec,p),{})
            p(uplink.RULE).unlink()
            with root_metadata(),self.assertRaises(ValueError): uplink.provision_files(SITE,SITE['expected_serial'],spec,p)
            with self.assertRaises(ValueError): uplink.provision_files(SITE,'wrong',spec,p)

    def test_watchdog_restores_new_file_absence_old_metadata_and_only_target_connection(self):
        with tempfile.TemporaryDirectory() as folder:
            root=Path(folder);old=root/'direct';old.write_bytes(b'changed');new=root/'backup';new.write_bytes(b'new')
            unrelated=root/'unrelated';unrelated.write_bytes(b'KEEP');saved=root/'original';saved.write_bytes(b'OLD')
            marker=root/'watch.armed';marker.write_text('armed')
            snapshot={'marker':str(marker),'receipt':str(root/'receipt'),'old_uuid':'original-direct',
                      'directory':{'path':str(root),'uid':os.getuid(),'gid':os.getgid(),'mode':0o750},
                      'files':{str(old):{'backup':str(saved),'uid':os.getuid(),'gid':os.getgid(),'mode':0o600},str(new):None},
                      'new_backup_site':SITE}
            calls=[]
            def run(argv,allowed=(0,)):
                calls.append(argv)
                return uplink.render(SITE)['profile_uuid'] if argv[:2]==['nmcli','-g'] else ''
            self.assertEqual(uplink.watchdog_restore(snapshot,run,terminate=False),[])
            self.assertEqual(old.read_bytes(),b'OLD');self.assertEqual(stat.S_IMODE(old.stat().st_mode),0o600)
            self.assertFalse(new.exists());self.assertEqual(unrelated.read_bytes(),b'KEEP')
            self.assertEqual(stat.S_IMODE(root.stat().st_mode),0o750)
            self.assertEqual(calls,[['nmcli','-g','GENERAL.CON-UUID','device','show',SITE['iface']],
                 ['nmcli','connection','down',uplink.render(SITE)['profile_uuid']],['nmcli','connection','reload'],
                 ['nmcli','connection','up','original-direct']])
            self.assertEqual(json.loads((root/'receipt').read_text())['rollback'],'complete')

    def test_watchdog_continues_after_restore_fault_and_does_not_stop_other_uuid(self):
        with tempfile.TemporaryDirectory() as folder:
            root=Path(folder);marker=root/'watch.armed';marker.touch();new=root/'new';new.touch();calls=[]
            snapshot={'marker':str(marker),'receipt':str(root/'receipt'),'old_uuid':'original', 'new_backup_site':SITE,
                'directory':{'path':str(root),'uid':os.getuid(),'gid':os.getgid(),'mode':0o700},
                'files':{str(root/'missing-dir/file'):{'backup':str(root/'missing'),'uid':0,'gid':0,'mode':0o600},str(new):None}}
            def run(argv,allowed=(0,)): calls.append(argv);return 'another-active-uuid'
            errors=uplink.watchdog_restore(snapshot,run,terminate=False)
            self.assertTrue(errors);self.assertFalse(new.exists())
            self.assertIn(['nmcli','connection','up','original'],calls)
            self.assertFalse(any(c[:3]==['nmcli','connection','down'] for c in calls))
            self.assertEqual(json.loads((root/'receipt').read_text())['rollback'],'partial')

    def test_timer_is_verified_before_return_and_disarm_refuses_a_fired_watchdog(self):
        with tempfile.TemporaryDirectory() as folder:
            root=Path(folder);calls=[];state={}
            def run(argv,allowed=(0,)):
                calls.append(argv)
                watchdog_output=watchdog_fake_output(argv,state)
                if watchdog_output is not None:return watchdog_output
                if argv[:2]==['systemctl','is-active']:return 'active' if argv[-1].endswith('.timer') else 'inactive'
                if '--property=ExecStart' in argv:return str(root/'network-rollback.py')
                return '600000000'
            guard=uplink.arm_watchdog(root,{}, {},{'uid':os.getuid(),'gid':os.getgid(),'mode':0o700},'direct','test-boot',run)
            self.assertEqual(calls[0][0],'systemd-run');self.assertIn('--on-active=600s',calls[0])
            self.assertTrue(any('--property=NextElapseUSecMonotonic' in c for c in calls))
            ast.parse((root/'network-rollback.py').read_text())
            Path(guard['marker']).with_suffix('.fired').touch()
            with self.assertRaises(ValueError):uplink.disarm_watchdog(guard,run)
            Path(guard['marker']).with_suffix('.fired').unlink()
            uplink.disarm_watchdog(guard,run)
            self.assertFalse(Path(guard['marker']).exists())

    def test_timer_verification_failure_disarms_before_any_managed_file_write(self):
        with tempfile.TemporaryDirectory() as folder:
            calls=[]
            def run(argv,allowed=(0,)):calls.append(argv);return 'inactive'
            with self.assertRaises(ValueError):
                uplink.arm_watchdog(folder,{}, {},{'uid':0,'gid':0,'mode':0o750},'direct','boot',run)
            self.assertFalse((Path(folder)/'network-rollback.armed').exists())
            self.assertEqual(calls[-1][:2],['systemctl','stop'])
        with tempfile.TemporaryDirectory() as folder:
            p,spec,initial,calls,run=self.provision_fixture(folder)
            _,plan=self.run_provision(p,spec,run,[])
            before={name:(p(name).stat().st_ino,p(name).stat().st_mtime_ns) for name in initial}
            def inactive_timer(argv,**kwargs):
                result=run(argv,**kwargs)
                if argv[:2]==['systemctl','is-active'] and argv[-1].endswith('.timer'):
                    return subprocess.CompletedProcess(argv,0,'inactive','')
                return result
            with self.assertRaisesRegex(ValueError,'timer is not active'):
                self.run_provision(p,spec,inactive_timer,['--apply','--expected-plan-sha256',plan['plan_sha256']])
            self.assertEqual(before,{name:(p(name).stat().st_ino,p(name).stat().st_mtime_ns) for name in initial})
            self.assertFalse(p(uplink.PROFILE).exists());self.assertFalse(p(uplink.RULE).exists())
            self.assertFalse(any(c[:2]==['nmcli','connection'] for c in calls))


if __name__=='__main__': unittest.main()
