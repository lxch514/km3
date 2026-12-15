#!/usr/bin/env python3
"""置备和启动事务的离线边界，绝不连接设备或宿主systemd。"""
import copy
import importlib.util
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import stat
import unittest
from unittest.mock import patch
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import provision_board_remote as provision
import provision_user_key as trust
import deploy_board_remote as remote
from test_deploy_board import FakeSystem, make_blob

spec_loader=importlib.util.spec_from_file_location('setup_can',Path(__file__).resolve().parents[2]/'device/deploy/setup_can.py')
can=importlib.util.module_from_spec(spec_loader);spec_loader.loader.exec_module(can)
SPEC={'device_id':'km3-test-42','direct_iface':'eth1','uplink_iface':'eth0','direct_cidr':'192.168.10.1/24',
      'dhcp_pool':['192.168.10.20','192.168.10.80'],'listen_port':8888,
      'server_url':'wss://api.km3.robot.klnzz.com/api/v1/device/ws','runtime_root':'/data/km3',
      'authorized_users_file':'/etc/km3/authorized_users.json','device_key_file':'/etc/km3/keys/device.ed25519',
      'rt_priority':90,'rt_cpus':[4,5,6,7],'boundary_cpus':[0,1,2,3]}


class ProvisionTests(unittest.TestCase):
    def config(self):
        return {'device':{'id':'km3-test-42','site':'keep'},'network':{'g30_ip':'old','site':'keep'},
                'bus':{'can':[{'iface':'can0','bitrate':500000},{'iface':'can1','bitrate':1000000}],
                       'rs485':[{'device':'/dev/ttyS5'}]},'unknown':{'site':['keep']}}

    def test_explicit_merge_preserves_id_bus_unknown_and_replay_path(self):
        old=self.config();before=copy.deepcopy(old);new=provision.merge_config(old,SPEC)
        self.assertEqual(old,before)
        self.assertEqual(new['device'],old['device']);self.assertEqual(new['unknown'],old['unknown'])
        self.assertEqual(new['bus']['can'],old['bus']['can']);self.assertEqual(new['bus']['rs485'],old['bus']['rs485'])
        self.assertNotIn('g30_ip',new['network']);self.assertFalse(new['network']['sync_enabled'])
        self.assertEqual(new['security']['replay_state_file'],'/data/km3/state/replay.json')
        self.assertEqual(new,provision.merge_config(new,SPEC))
        self.assertTrue(all(i['bus']=='m5-software' and i['model'].startswith('mock_') for i in new['instances']))

    def test_existing_mock_site_fields_and_ipc_extensions_are_preserved(self):
        original=provision.merge_config(self.config(),SPEC)
        original['ipc']['site_unknown']={'retain':42}
        original['instances'][0].update(inventory_id='field.asset.23',limits={'max_percent':17,'max_climb_speed_mps':0.2},site_notes=['do not reset'])
        expected=copy.deepcopy(original['instances'])
        merged=provision.merge_config(original,SPEC)
        self.assertEqual(merged['instances'],expected)
        self.assertEqual(merged['ipc']['site_unknown'],{'retain':42})

    def test_invalid_or_physical_instances_fail_closed(self):
        old=self.config();old['instances']=[{'model':'pmp4010','bus':'can-2'}]
        with self.assertRaises(ValueError):provision.merge_config(old,SPEC)
        for change in [{'device_id':'other'},{'direct_iface':'eth0'},{'rt_cpus':[4,4]},
                       {'boundary_cpus':[4]},{'server_url':'ws://unsafe/x'},
                       {'runtime_root':'/etc/site'},{'device_key_file':'/etc/km3/../key'}]:
            with self.subTest(change=change),self.assertRaises(ValueError):provision.merge_config(self.config(),{**SPEC,**change})

    def test_static_direct_has_no_dhcp_dns_gateway_or_uplink_profile(self):
        files=provision.network_files(SPEC)
        self.assertEqual(set(files),{'/etc/NetworkManager/system-connections/km3-direct.nmconnection'})
        self.assertNotIn('/etc/km3/dnsmasq-direct.conf',files)
        self.assertNotIn('/etc/systemd/system/km3-dhcp.service',files)
        profile=files['/etc/NetworkManager/system-connections/km3-direct.nmconnection'].decode()
        self.assertIn('never-default=true',profile);self.assertNotIn('gateway',profile)
        self.assertIn('ignore-auto-dns=true',profile)
        self.assertIn('interface-name=eth1\n',profile)
        self.assertNotIn('dhcp',profile)
        self.assertNotIn('interface-name=eth0',profile)
        for cidr in ['192.168.10.0/24','192.168.10.255/24','not-an-address','2001:db8::1/64']:
            with self.subTest(cidr=cidr),self.assertRaises(ValueError):
                provision.network_files({**SPEC,'direct_cidr':cidr})

    def test_direct_address_is_required_and_taken_from_config(self):
        for cidr in ['192.0.2.44/27','198.51.100.72/25']:
            with self.subTest(cidr=cidr):
                spec={k:v for k,v in SPEC.items() if k!='dhcp_pool'}
                spec['direct_cidr']=cidr
                profile=next(iter(provision.network_files(spec).values())).decode()
                self.assertIn('address1='+cidr+'\n',profile)
                self.assertEqual(provision.merge_config(self.config(),spec)['network']['listen_address'],cidr.split('/')[0])
                self.assertNotIn('192.168.10.1',profile)
        missing={k:v for k,v in SPEC.items() if k!='direct_cidr'}
        with self.assertRaises(KeyError):provision.network_files(missing)
        with self.assertRaises(KeyError):provision.merge_config(self.config(),missing)

    def test_dry_run_static_plan_needs_no_dnsmasq_or_lease_directory(self):
        import contextlib
        import io
        with tempfile.TemporaryDirectory() as folder:
            base=Path(folder)
            def path(value):
                p=Path(value)
                return base/str(p).lstrip('/') if p.is_absolute() else p
            for name,data in {
                '/proc/device-tree/serial-number':b'test-serial\0',
                '/proc/sys/kernel/random/boot_id':b'test-boot',
                '/proc/self/cmdline':b'python3\0-c\0test-implementation\0',
                '/etc/km3/device.json':json.dumps(self.config()).encode(),
                '/etc/NetworkManager/system-connections/direct.nmconnection':b'[connection]\nuuid=00000000-0000-0000-0000-000000000001\n',
            }.items():
                p=path(name);p.parent.mkdir(parents=True,exist_ok=True);p.write_bytes(data)
            calls=[]
            def run(argv,**kwargs):
                calls.append(argv)
                if argv[0]=='nmcli':
                    value='00000000-0000-0000-0000-000000000001' if argv[-1]=='eth1' else 'auto' if argv[2]=='ipv4.method' else '00000000-0000-0000-0000-000000000002'
                elif argv[:2]==['systemctl','show']:
                    value='LoadState=not-found\nActiveState=inactive\nUnitFileState=' if 'km3-dhcp.service' in argv else 'ActiveState=inactive\n'*4
                elif argv[0]=='ip':value='[]'
                elif argv[0]=='ss':value=''
                else:raise AssertionError('unexpected command '+repr(argv))
                return subprocess.CompletedProcess(argv,0,value,'')
            capture=io.StringIO()
            with patch.object(provision,'Path',side_effect=path),patch.object(provision,'protected'),patch.object(provision.os,'geteuid',return_value=0),patch.object(provision.subprocess,'run',side_effect=run),patch.object(sys,'stdin',io.StringIO(json.dumps({**SPEC,'expected_serial':'test-serial'}))),contextlib.redirect_stdout(capture):
                self.assertEqual(provision.main([]),0)
            result=json.loads(capture.getvalue())
            self.assertEqual(len(result['plan']['files_after_sha256']),2)
            self.assertEqual(len(result['generated_files']),1)
            self.assertFalse(any('dnsmasq' in str(c) for c in calls))
            self.assertFalse(any(c[:2]==['systemctl','enable'] for c in calls))
            self.assertFalse(path('/data/km3-dhcp').exists())
            self.assertFalse(path('/data/km3').exists())

    def test_can_uses_each_existing_configured_bitrate_and_no_frames(self):
        commands=can.commands(self.config())
        self.assertIn(['ip','link','set','dev','can0','type','can','bitrate','500000'],commands)
        self.assertIn(['ip','link','set','dev','can1','type','can','bitrate','1000000'],commands)
        self.assertEqual(can.commands(self.config(),True),[commands[0],commands[3]])
        self.assertTrue(all(c[:3]==['ip','link','set'] for c in commands))

    def test_can_refuses_ethernet_before_any_mutation(self):
        with tempfile.TemporaryDirectory() as folder:
            root=Path(folder)
            for name,kind in [('can0','280'),('can1','280'),('eth0','1')]:
                (root/name).mkdir();(root/name/'type').write_text(kind)
            config=self.config();can.check_interfaces(config,root)
            config['bus']['can'][1]['iface']='eth0'
            with self.assertRaises(ValueError):can.check_interfaces(config,root)

    def test_trust_apply_requires_exact_user_fingerprint_before_ssh(self):
        with patch.object(trust,'public_entry',return_value={'key_id':'a'*64}),patch.object(trust,'SSH',side_effect=AssertionError('SSH不应发生')):
            with patch.object(sys,'argv',['tool','--host','board.example.invalid','--public-key','public.der','--apply','--confirm-fingerprint','b'*64]),self.assertRaises(ValueError):trust.main()
        self.assertIn("request['expected_before']!=r['before_sha256']",trust.REMOTE)
        self.assertNotIn('device_key_file',trust.REMOTE)


class ActivationSystem(FakeSystem):
    def __init__(self,root):
        super().__init__(root)
        self.info['can_state']={'can0':{'tx_packets':0,'flags':[]},'can1':{'tx_packets':0,'flags':[]}}

    def run(self,args,allowed=(0,),**kwargs):
        if args[:1]!=['systemctl'] or args[1]=='daemon-reload':return super().run(args,allowed,**kwargs)
        self.commands.append(args)
        action=args[1]
        for unit in args[2:]:
            if action=='stop':self.info['services'][unit]['ActiveState']='inactive'
            if action=='start':
                self.info['services'][unit]['ActiveState']='active'
                if unit!='km3-can.service':
                    pid=str(100+list(remote.UNITS).index(unit))
                    self.info['services'][unit]['MainPID']=pid
                    binary=self.p('/opt/km3/current').resolve()/unit.removesuffix('.service')
                    self.info['processes'].append({'pid':pid,'exe':str(binary),'executable_sha256':remote.digest(binary.read_bytes())})
            if action in ('enable','disable'):self.info['services'][unit]['UnitFileState']='enabled' if action=='enable' else 'disabled'
        if action=='stop':self.info['processes']=[]
        return subprocess.CompletedProcess(args,0,'','')


class ActivationTests(unittest.TestCase):
    def fixture(self):
        tmp=tempfile.TemporaryDirectory();self.addCleanup(tmp.cleanup)
        system=ActivationSystem(tmp.name);board=remote.Board(system)
        blob=make_blob();board.apply('/mnt/ssd',blob,remote.digest(blob))
        config=json.loads(system.p('/etc/km3/device.json').read_text())
        config['security']['replay_state_file']='/data/test-state/replay.json'
        system.p('/etc/km3/device.json').write_text(json.dumps(config))
        system.p('/data/test-state').mkdir();system.p('/data/test-state/replay.json').write_text('preserved replay journal')
        return system,board

    def test_activate_stops_switches_enables_starts_and_backs_up(self):
        system,board=self.fixture();original=system.p('/etc/systemd/system/km3-core.service').read_bytes()
        blob=make_blob('v2')
        with patch.object(remote.time,'sleep'):
            receipt=board.apply('/mnt/ssd',blob,remote.digest(blob),activate=True)
        self.assertEqual(receipt['exit_code'],0)
        backup=Path(receipt['backup']);self.assertEqual((backup/'km3-core.service').read_bytes(),original)
        self.assertTrue(all(v['ActiveState']=='active' and v['UnitFileState']=='enabled' for v in system.info['services'].values()))
        actions=[c[1] for c in system.commands if c[0]=='systemctl']
        self.assertLess(actions.index('stop'),actions.index('enable'))
        self.assertEqual(os.readlink(system.p('/opt/km3/current')),'releases/v2')

    def test_failure_restores_current_units_and_original_service_states(self):
        system,board=self.fixture()
        system.info['services']['km3-core.service'].update(ActiveState='active',UnitFileState='enabled',MainPID='42')
        system.info['processes']=[{'pid':'42','exe':'/opt/km3/current/km3-core'}]
        original=system.p('/etc/systemd/system/km3-core.service').read_bytes()
        system.p('/etc/systemd/system/km3-core.service').chmod(0o600)
        old_stat=system.p('/etc/systemd/system/km3-core.service').stat()
        blob=make_blob('v2');system.fail='current 已原子切换'
        with self.assertRaises(remote.DeployError):board.apply('/mnt/ssd',blob,remote.digest(blob),activate=True)
        self.assertEqual(os.readlink(system.p('/opt/km3/current')),'releases/v1')
        self.assertEqual(system.p('/etc/systemd/system/km3-core.service').read_bytes(),original)
        self.assertEqual(stat.S_IMODE(system.p('/etc/systemd/system/km3-core.service').stat().st_mode),0o600)
        self.assertEqual(system.p('/etc/systemd/system/km3-core.service').stat().st_uid,old_stat.st_uid)
        self.assertEqual(system.p('/etc/systemd/system/km3-core.service').stat().st_gid,old_stat.st_gid)
        self.assertEqual(system.info['services']['km3-core.service']['ActiveState'],'active')
        self.assertEqual(system.info['services']['km3-can.service']['ActiveState'],'inactive')
        self.assertEqual(system.info['services']['km3-can.service']['UnitFileState'],'disabled')


class RollbackFaultTests(unittest.TestCase):
    def test_stop_failure_still_restores_current_units_and_reports_partial_pid(self):
        helper=ActivationTests();helper.addCleanup=self.addCleanup
        system,board=helper.fixture()
        old_unit=system.p('/etc/systemd/system/km3-core.service').read_bytes()
        blob=make_blob('v2',lambda files:files.update({'units/km3-core.service':(b'new unit',0o644)}))
        original_run=system.run;stops=0
        def run(argv,allowed=(0,),**kwargs):
            nonlocal stops
            if argv[:2]==['systemctl','stop']:
                stops+=1
                if stops==2:
                    raise remote.DeployError('injected rollback stop failure')
            return original_run(argv,allowed,**kwargs)
        system.run=run;system.fail='新服务已启动'
        with patch.object(remote.time,'sleep'),self.assertRaises(remote.DeployError) as raised:
            board.apply('/mnt/ssd',blob,remote.digest(blob),activate=True)
        receipt=json.loads(str(raised.exception))
        self.assertEqual(receipt['rollback_status'],'partial')
        self.assertIn('STOP',receipt['next_action'])
        self.assertEqual(os.readlink(system.p('/opt/km3/current')),'releases/v1')
        self.assertEqual(system.p('/etc/systemd/system/km3-core.service').read_bytes(),old_unit)
        self.assertEqual(receipt['rollback_observed']['services']['km3-core.service']['ActiveState'],'active')
        self.assertTrue(any('stop failure' in e for e in receipt['cleanup_errors']))
        self.assertTrue(receipt['rollback_observed']['processes'])
        self.assertTrue(all('/releases/v2/' in p['exe'] and len(p['executable_sha256'])==64 for p in receipt['rollback_observed']['processes']))
        self.assertTrue(system.p('/opt/km3/releases/v2').exists())

    def test_none_notfound_unit_state_does_not_abort_remaining_rollback(self):
        helper=ActivationTests();helper.addCleanup=self.addCleanup
        system,board=helper.fixture()
        for index,unit in enumerate(remote.UNITS):
            system.info['services'][unit].update(LoadState='not-found',UnitFileState=None if index%2 else '')
        blob=make_blob('v2');system.fail='current 已原子切换'
        with self.assertRaises(remote.DeployError) as raised:
            board.apply('/mnt/ssd',blob,remote.digest(blob),activate=True)
        receipt=json.loads(str(raised.exception))
        self.assertEqual(receipt['rollback_status'],'complete')
        self.assertEqual(sum(c[:2]==['systemctl','disable'] for c in system.commands),4)
        self.assertEqual(os.readlink(system.p('/opt/km3/current')),'releases/v1')
        self.assertFalse(system.p('/opt/km3/releases/v2').exists())

    def test_true_first_install_notfound_failure_removes_current_and_all_new_units(self):
        with tempfile.TemporaryDirectory() as folder:
            system=ActivationSystem(folder);board=remote.Board(system)
            for unit in remote.UNITS:
                system.info['services'][unit].update(LoadState='not-found',UnitFileState=None)
            system.p('/data/km3/state').mkdir(parents=True)
            system.p('/data/km3/state/replay.json').write_text('existing persistent replay')
            system.mount_list.append({'target':'/data','root':'/','fstype':'ext4','source':'/dev/nvme0n1p1','options':['rw'],'device':'259:1'})
            system.p('/etc/fstab').write_text('UUID=test /mnt/ssd ext4 defaults 0 2\nUUID=test /data ext4 defaults 0 2\n')
            candidate=provision.merge_config(ProvisionTests().config(),SPEC)
            def changes(files):files['device.json']=(json.dumps(candidate).encode(),0o644)
            blob=make_blob('first-v1',changes)
            self.assertFalse(os.path.lexists(system.p('/opt/km3/current')))
            system.fail='current 已原子切换'
            with self.assertRaises(remote.DeployError) as raised:
                board.apply('/mnt/ssd',blob,remote.digest(blob),device_id=SPEC['device_id'],activate=True)
            receipt=json.loads(str(raised.exception))
            self.assertEqual(receipt['rollback_status'],'complete')
            self.assertFalse(os.path.lexists(system.p('/opt/km3/current')))
            self.assertTrue(all(not system.p('/etc/systemd/system/'+unit).exists() for unit in remote.UNITS))
            self.assertFalse(system.p('/etc/km3/device.json').exists())
            self.assertFalse(system.p('/opt/km3/releases/first-v1').exists())
            self.assertEqual(system.p('/data/km3/state/replay.json').read_text(),'existing persistent replay')
            self.assertEqual(sum(c[:2]==['systemctl','disable'] for c in system.commands),4)

    def test_dhcp_enabled_active_lease_and_unknown_files_restore_after_fault(self):
        with tempfile.TemporaryDirectory() as folder:
            root=Path(folder);directory=root/'etc';directory.mkdir()
            lease=root/'lease';lease.write_bytes(b'NEW LEASE')
            config=root/'config';config.write_bytes(b'NEW CONFIG')
            saved={str(lease):b'original lease',str(config):b'original config'}
            metadata={str(p):(os.getuid(),os.getgid(),0o600) for p in (lease,config)}
            state={'enabled':True,'active':True};calls=[]
            def run(argv,allowed=(0,)):
                calls.append(argv)
                if argv[:2]==['systemctl','stop']:state['active']=False
                if argv[:2]==['systemctl','enable']:state['enabled']=True
                if argv[:2]==['systemctl','disable']:state['enabled']=False
                if argv[:2]==['systemctl','start']:state['active']=True
                if argv==['nmcli','connection','reload']:raise ValueError('injected NM reload failure')
            errors=provision.rollback_provision(saved,metadata,directory,
                {'uid':os.getuid(),'gid':os.getgid(),'mode':0o750},
                {'LoadState':'loaded','ActiveState':'active','UnitFileState':'enabled'},True,True,'original-uuid',run)
            self.assertEqual(lease.read_bytes(),b'original lease');self.assertEqual(config.read_bytes(),b'original config')
            self.assertEqual(stat.S_IMODE(config.stat().st_mode),0o600)
            self.assertEqual(state,{'enabled':True,'active':True})
            self.assertEqual(len(errors),1)
            self.assertIn(['nmcli','connection','up','original-uuid'],calls)

    def test_dhcp_no_service_touch_on_pre_activation_failure_and_lease_absence_restored(self):
        with tempfile.TemporaryDirectory() as folder:
            root=Path(folder);lease=root/'lease';lease.write_bytes(b'new lease');calls=[]
            errors=provision.rollback_provision({str(lease):None},{},root,
                {'uid':os.getuid(),'gid':os.getgid(),'mode':0o750},
                {'LoadState':'not-found','ActiveState':'inactive','UnitFileState':''},False,False,'id',
                lambda argv,allowed=(0,):calls.append(argv))
            self.assertEqual(errors,[]);self.assertFalse(lease.exists())
            self.assertFalse(any('km3-dhcp.service' in argv for argv in calls))


if __name__=='__main__':unittest.main()
