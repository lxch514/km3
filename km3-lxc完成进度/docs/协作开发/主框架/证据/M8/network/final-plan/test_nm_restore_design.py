import copy,importlib.util,json,os,stat,subprocess,tempfile,types,unittest
from pathlib import Path,PurePosixPath
from unittest.mock import patch
import nm_restore_apply as apply
import nm_restore_design as design
import nm_restore_rollback as rollback

SITE={'expected_serial':'fixture42','expected_boot':'00000000-0000-0000-0000-000000000000','expected_config_sha256':'a'*64,
      'iface':'usb7','main_iface':'lan7','direct_iface':'lan8','direct_cidr':'192.0.2.10/24',
      'usb_vendor':'1234','usb_product':'5678','usb_driver':'cdc_ether',
      'usb_id_path':'platform-fixture-usb-0:1.3:1.0','usb_interface_number':'00',
      'route_metric':700,'dns_priority':200,'autoconnect_priority':100,
      'health_url':'https://api.example.invalid/api/v1/healthz','rollback_seconds':600,'run_id':'fixture'}
SNAPSHOT={'main_iface':'lan7','direct_iface':'lan8','control_path':'/sys/devices/fixture/usb/7-1.3/7-1.3:1.0',
          'control_name':'7-1.3:1.0','usb_parent':'/sys/devices/fixture/usb/7-1.3',
          'at_ports':{},'modem_status':{},'main_uuid':'fixture-main',
          'addresses':{'lan7':[['198.51.100.20',24]],'lan8':[['192.0.2.10',24]]},
          'primary_default':{'dst':'default','gateway':'198.51.100.1','dev':'lan7','metric':100}}

class FakeIO:
    def __init__(self,fail=None,waiting=True,rule=True):self.events=[];self.fail=fail;self.waiting=waiting;self.rule=rule
    def event(self,kind,value=None):
        self.events.append((kind,value))
        if self.fail is not None and (self.fail==kind or self.fail==value):raise ValueError('injected '+kind)
    def validate_destinations(self,*args):self.event('destination_preflight')
    def stage_rollback(self,*args):self.event('stage')
    def timer_remaining(self,*args):self.event('timer_deadline');return 600
    def run(self,args,expect_stdout=None):
        self.event('run',args)
        if args[:2]==['systemctl','show']:return 'ActiveState=active\nSubState='+('waiting' if self.waiting else 'failed')+'\n'
        return '200\n' if args[0]=='curl' else ''
    def write_generated(self,path,*args):self.event('file',path)
    def udev_test(self,path):self.event('test',path);return {'ID_MM_CANDIDATE':'0' if self.rule else '1','ID_MM_PORT_IGNORE':'1'}
    def check_primary(self,*args):self.event('primary_guard')
    def check_at_ports(self,*args):self.event('AT_guard')
    def check_modem(self,*args):self.event('modem_guard')
    def check_safety(self,*args):self.event('CAN_SYNC_service_guard')
    def write_driver(self,path,value):self.event('driver',(path,value))
    def wait_net(self,*args):self.event('enumeration',args)
    def verify_backup(self,*args):self.event('backup_guard')

class PlanTests(unittest.TestCase):
    def test_site_values_render_exact_target_and_no_fixed_field_addresses(self):
        plan=design.render(SITE);rule=plan['files'][design.RULE];profile=plan['files'][design.PROFILE]
        self.assertIn('KERNEL=="usb7"',rule);self.assertIn('ATTRS{idVendor}=="1234"',rule)
        self.assertIn('ENV{ID_MM_CANDIDATE}:="0"',rule);self.assertIn('ENV{ID_MM_PORT_IGNORE}:="1"',rule)
        self.assertIn('interface-name=usb7\n',profile);self.assertIn('route-metric=700\n',profile)
        self.assertIn('dns-priority=200\n',profile);self.assertIn('ignore-auto-dns=false\n',profile)
        self.assertNotIn('192.168.',profile);self.assertNotIn('address1=',profile)
    def test_all_three_interfaces_must_be_disjoint(self):
        for key in ['main_iface','direct_iface']:
            with self.subTest(key=key),self.assertRaises(ValueError):design.render({**SITE,key:SITE['iface']})
    def test_shell_udev_and_url_injections_refused(self):
        for key,value in [('iface','usb0;id'),('usb_id_path','x" GOTO="x'),('usb_vendor','1234"'),('health_url','https://u:p@api.example.invalid/x'),('health_url','https://api.example.invalid/x?token=abc'),('health_url','http://api.example.invalid/x'),('usb_driver','option')]:
            with self.subTest(key=key,value=value),self.assertRaises(ValueError):design.render({**SITE,key:value})
    def test_unknown_fields_including_apn_are_rejected(self):
        with self.assertRaises(ValueError):design.render({**SITE,'apn':'not-accepted'})
    def test_invalid_priorities_and_duration_rejected(self):
        for key,value in [('route_metric',True),('route_metric',0),('dns_priority',-1),('autoconnect_priority',-999),('rollback_seconds',10)]:
            with self.subTest(key=key,value=value),self.assertRaises(ValueError):design.render({**SITE,key:value})
    def test_timer_failure_blocks_files_udev_nm_and_driver(self):
        for fake in [FakeIO(waiting=False),FakeIO(fail='stage'),FakeIO(fail=['systemd-run','--unit=km3-m8-network-rollback-fixture','--on-active=600s','--timer-property=AccuracySec=1s','/usr/bin/python3','/data/km3-maintenance/m8-network-fixture/nm_restore_rollback.py','/data/km3-maintenance/m8-network-fixture'])]:
            with self.subTest(events=fake.events),self.assertRaises(ValueError):apply.orchestrate(fake,SITE,'/data/km3-maintenance/m8-network-fixture',design.render(SITE),SNAPSHOT)
            self.assertFalse(any(k in ['file','driver','test'] for k,v in fake.events))
            self.assertFalse(any(k=='run' and v[0] in ['nmcli','udevadm'] for k,v in fake.events))
    def test_losing_udev_rule_prevents_profile_activation_and_unbind(self):
        fake=FakeIO(rule=False)
        with self.assertRaises(ValueError):apply.orchestrate(fake,SITE,'/data/km3-maintenance/m8-network-fixture',design.render(SITE),SNAPSHOT)
        self.assertFalse(any(k=='driver' for k,v in fake.events))
        self.assertFalse(any(k=='run' and v[0]=='nmcli' for k,v in fake.events))
    def test_short_timer_deadline_blocks_all_network_mutations(self):
        fake=FakeIO()
        with patch.object(fake,'timer_remaining',return_value=100),self.assertRaises(ValueError):apply.orchestrate(fake,SITE,'/data/km3-maintenance/m8-network-fixture',design.render(SITE),SNAPSHOT)
        self.assertFalse(any(k in ['file','driver','test'] for k,v in fake.events))
    def test_profile_is_loaded_before_only_net_function_is_unbound(self):
        fake=FakeIO();result=apply.orchestrate(fake,SITE,'/data/km3-maintenance/m8-network-fixture',design.render(SITE),SNAPSHOT)
        self.assertEqual(result['apply_rc'],0);self.assertTrue(result['timer_intentionally_left_waiting'])
        loaded=next(i for i,(k,v) in enumerate(fake.events) if k=='run' and v[:3]==['nmcli','connection','load'])
        driver=[(i,v) for i,(k,v) in enumerate(fake.events) if k=='driver']
        self.assertGreater(driver[0][0],loaded)
        self.assertEqual([v for i,v in driver],[('/sys/bus/usb/drivers/cdc_ether/unbind','7-1.3:1.0'),('/sys/bus/usb/drivers/cdc_ether/bind','7-1.3:1.0')])
        flat=json.dumps(fake.events)
        self.assertNotIn('systemctl restart',flat);self.assertNotIn('option1/unbind',flat);self.assertNotIn('/usb/unbind',flat)
        self.assertFalse(any(k=='run' and 'stop' in v and any('timer' in x for x in v) for k,v in fake.events))
    def test_profile_load_failure_never_unbinds(self):
        fake=FakeIO(fail=['nmcli','connection','load',design.PROFILE])
        with self.assertRaises(ValueError):apply.orchestrate(fake,SITE,'/data/km3-maintenance/m8-network-fixture',design.render(SITE),SNAPSHOT)
        self.assertFalse(any(k=='driver' for k,v in fake.events))
    def test_primary_guard_failure_prevents_next_phase(self):
        fake=FakeIO(fail='primary_guard')
        with self.assertRaises(ValueError):apply.orchestrate(fake,SITE,'/data/km3-maintenance/m8-network-fixture',design.render(SITE),SNAPSHOT)
        self.assertFalse(any(k=='driver' for k,v in fake.events))
    def test_bind_failure_leaves_timer_for_onboard_recovery(self):
        fake=FakeIO(fail=('/sys/bus/usb/drivers/cdc_ether/bind','7-1.3:1.0'))
        with self.assertRaises(ValueError):apply.orchestrate(fake,SITE,'/data/km3-maintenance/m8-network-fixture',design.render(SITE),SNAPSHOT)
        self.assertFalse(any(k=='run' and v[0]=='curl' for k,v in fake.events))
    def test_can_sync_service_guard_failure_prevents_unbind(self):
        fake=FakeIO(fail='CAN_SYNC_service_guard')
        with self.assertRaises(ValueError):apply.orchestrate(fake,SITE,'/data/km3-maintenance/m8-network-fixture',design.render(SITE),SNAPSHOT)
        self.assertFalse(any(k=='driver' for k,v in fake.events))

class IPv4PreflightRegressionTests(unittest.TestCase):
    def test_linux_no_ipv4_query_empty_array_is_unconfigured(self):
        self.assertIsNone(apply.validate_unconfigured_ipv4('[]','usb0'))
    def test_linux_device_object_with_no_ipv4_is_unconfigured(self):
        fixture='[{"ifindex":9,"ifname":"usb0","flags":["BROADCAST","MULTICAST","UP","LOWER_UP"],"mtu":1500,"addr_info":[]}]'
        self.assertIsNone(apply.validate_unconfigured_ipv4(fixture,'usb0'))
    def test_existing_ipv4_is_rejected(self):
        fixture='[{"ifindex":9,"ifname":"usb0","addr_info":[{"family":"inet","local":"192.0.2.100","prefixlen":24,"scope":"global"}]}]'
        with self.assertRaisesRegex(ValueError,'already configured'):apply.validate_unconfigured_ipv4(fixture,'usb0')
    def test_malformed_json_is_rejected(self):
        for fixture in ['', '[', 'not-json']:
            with self.subTest(fixture=fixture),self.assertRaises(ValueError):apply.validate_unconfigured_ipv4(fixture,'usb0')
    def test_non_list_is_rejected(self):
        for fixture in ['null','true','0','{}','{"ifname":"usb0","addr_info":[]}']:
            with self.subTest(fixture=fixture),self.assertRaises(ValueError):apply.validate_unconfigured_ipv4(fixture,'usb0')
    def test_wrong_interface_is_rejected_even_without_ipv4(self):
        with self.assertRaisesRegex(ValueError,'interface mismatch'):apply.validate_unconfigured_ipv4('[{"ifname":"eth0","addr_info":[]}]','usb0')
    def test_malformed_records_and_address_arrays_are_rejected(self):
        for fixture in ['[null]','[[]]','[{}]','[{"ifname":"usb0"}]','[{"ifname":"usb0","addr_info":null}]','[{"ifname":"usb0","addr_info":{}}]','[{"ifname":"usb0","addr_info":""}]']:
            with self.subTest(fixture=fixture),self.assertRaises(ValueError):apply.validate_unconfigured_ipv4(fixture,'usb0')
    def test_additional_device_cannot_hide_existing_ipv4(self):
        fixture='[{"ifname":"usb0","addr_info":[]},{"ifname":"usb0","addr_info":[{"family":"inet","local":"192.0.2.100"}]}]'
        with self.assertRaises(ValueError):apply.validate_unconfigured_ipv4(fixture,'usb0')
    def test_failed_ip_command_cannot_be_accepted_as_empty_array(self):
        io=apply.LiveIO();args=['ip','-j','-4','addr','show','dev','usb0']
        with patch.object(apply.subprocess,'run',return_value=subprocess.CompletedProcess(args,1,'[]','device missing')),self.assertRaisesRegex(ValueError,'command failed'):
            apply.validate_unconfigured_ipv4(io.run(args),'usb0')

class RollbackTests(unittest.TestCase):
    def fixture(self,base,unbound=False,edit=False,primary_drift=False):
        plan=design.render(SITE);stage='/data/km3-maintenance/m8-network-fixture';calls=[];manifest={'site':SITE,'profile_uuid':plan['profile_uuid'],'installed_files':plan['files'],'original_files':{k:'absent' for k in plan['files']},'runtime_policy':plan['rollback_runtime_policy'],**SNAPSHOT}
        def real(raw):return base/str(raw).lstrip('/')
        for raw,text in {stage+'/rollback.json':json.dumps(manifest),'/proc/device-tree/serial-number':'fixture42\0','/proc/sys/kernel/random/boot_id':SITE['expected_boot'],SNAPSHOT['usb_parent']+'/idVendor':'1234',SNAPSHOT['usb_parent']+'/idProduct':'5678',SNAPSHOT['control_path']+'/bInterfaceNumber':'00',SNAPSHOT['control_path']+'/bInterfaceClass':'02',SNAPSHOT['control_path']+'/bInterfaceSubClass':'06',**plan['files']}.items():
            p=real(raw);p.parent.mkdir(parents=True,exist_ok=True);p.write_text(text)
        if not unbound:
            p=real(SNAPSHOT['control_path']+'/driver');p.parent.mkdir(parents=True,exist_ok=True);p.mkdir()
        if edit:real(design.RULE).write_text('changed by another actor')
        for p in [base,*base.rglob('*')]:
            if p.is_dir():p.chmod(0o700)
            elif p.is_file():p.chmod(0o600)
        class FakePath:
            def __init__(self,raw):self.raw=PurePosixPath(str(raw))
            def __str__(self):return str(self.raw)
            def __truediv__(self,name):return FakePath(self.raw/name)
            def __eq__(self,other):return isinstance(other,FakePath) and self.raw==other.raw
            @property
            def parent(self):return FakePath(self.raw.parent)
            @property
            def parents(self):return [FakePath(x) for x in self.raw.parents]
            @property
            def name(self):return self.raw.name
            def exists(self):return real(self.raw).exists()
            def resolve(self):
                if str(self.raw)==SNAPSHOT['control_path']+'/driver':return FakePath('/sys/bus/usb/drivers/cdc_ether')
                return self
            def is_symlink(self):return real(self.raw).is_symlink()
            def lstat(self):
                x=real(self.raw).lstat();return types.SimpleNamespace(st_mode=x.st_mode,st_uid=0,st_gid=0,st_nlink=x.st_nlink)
            def read_text(self):return real(self.raw).read_text()
            def write_text(self,text):
                calls.append(['file-write',str(self.raw),text]);q=real(self.raw);q.parent.mkdir(parents=True,exist_ok=True);q.write_text(text)
                if str(self.raw)=='/sys/bus/usb/drivers/cdc_ether/bind':real(SNAPSHOT['control_path']+'/driver').mkdir(parents=True,exist_ok=True)
            def unlink(self):calls.append(['unlink',str(self.raw)]);real(self.raw).unlink()
        def run(args,**kwargs):
            calls.append(args)
            if args[:5]==['ip','-j','-4','route','show']:
                routes=[SNAPSHOT['primary_default'].copy()]
                if primary_drift:routes[0]['gateway']='203.0.113.1'
                out=json.dumps(routes)
            elif args[:5]==['ip','-j','-4','addr','show']:
                iface=args[-1];out=json.dumps([{'addr_info':[{'local':a,'prefixlen':n,'scope':'global'} for a,n in SNAPSHOT['addresses'].get(iface,[])]}])
            elif args[:3]==['nmcli','-g','GENERAL.CON-UUID']:out='fixture-main\n'
            else:out=''
            return subprocess.CompletedProcess(args,0,out,'')
        return stage,calls,FakePath,run,real
    def test_exact_absent_files_removed_and_primary_preserved(self):
        with tempfile.TemporaryDirectory() as folder:
            stage,calls,fakepath,run,real=self.fixture(Path(folder))
            with patch.object(rollback,'Path',fakepath),patch.object(rollback.subprocess,'run',side_effect=run):self.assertEqual(rollback.main(stage),0)
            self.assertFalse(real(design.RULE).exists());self.assertFalse(real(design.PROFILE).exists())
            self.assertTrue(any(x[:4]==['nmcli','--wait','20','device'] and x[-1]=='usb7' for x in calls))
            self.assertFalse(any(x[0]=='file-write' and x[1].startswith('/sys/') for x in calls))
    def test_mid_unbind_fault_recovers_only_control_while_profile_still_exists(self):
        with tempfile.TemporaryDirectory() as folder:
            stage,calls,fakepath,run,real=self.fixture(Path(folder),unbound=True)
            with patch.object(rollback,'Path',fakepath),patch.object(rollback.subprocess,'run',side_effect=run):self.assertEqual(rollback.main(stage),0)
            bind=next(i for i,x in enumerate(calls) if x[0]=='file-write')
            delete=next(i for i,x in enumerate(calls) if x[0]=='unlink')
            self.assertLess(bind,delete);self.assertEqual(calls[bind],['file-write','/sys/bus/usb/drivers/cdc_ether/bind','7-1.3:1.0'])
    def test_other_actor_file_edit_is_preserved_and_reported_partial(self):
        with tempfile.TemporaryDirectory() as folder:
            stage,calls,fakepath,run,real=self.fixture(Path(folder),edit=True)
            with patch.object(rollback,'Path',fakepath),patch.object(rollback.subprocess,'run',side_effect=run):self.assertEqual(rollback.main(stage),1)
            self.assertEqual(real(design.RULE).read_text(),'changed by another actor')
    def test_primary_route_drift_is_reported_not_repaired_by_touching_main(self):
        with tempfile.TemporaryDirectory() as folder:
            stage,calls,fakepath,run,real=self.fixture(Path(folder),primary_drift=True)
            with patch.object(rollback,'Path',fakepath),patch.object(rollback.subprocess,'run',side_effect=run):self.assertEqual(rollback.main(stage),1)
            self.assertFalse(any(x[0] in ['ip','nmcli'] and ('replace' in x or 'modify' in x or 'connect' in x) for x in calls))
    def test_rollback_is_idempotent(self):
        with tempfile.TemporaryDirectory() as folder:
            stage,calls,fakepath,run,real=self.fixture(Path(folder))
            with patch.object(rollback,'Path',fakepath),patch.object(rollback.subprocess,'run',side_effect=run):
                self.assertEqual(rollback.main(stage),0)
                self.assertEqual(rollback.main(stage),0)
            self.assertFalse(real(design.RULE).exists());self.assertFalse(real(design.PROFILE).exists())
    def test_crashed_atomic_temp_is_removed_only_at_owned_exact_path(self):
        with tempfile.TemporaryDirectory() as folder:
            stage,calls,fakepath,run,real=self.fixture(Path(folder))
            tmp=real(design.PROFILE+'.km3-m8-tmp');tmp.write_text('incomplete');tmp.chmod(0o600)
            unrelated=real('/etc/NetworkManager/system-connections/user-profile.nmconnection');unrelated.write_text('retain')
            with patch.object(rollback,'Path',fakepath),patch.object(rollback.subprocess,'run',side_effect=run):self.assertEqual(rollback.main(stage),0)
            self.assertFalse(real(design.PROFILE+'.km3-m8-tmp').exists());self.assertEqual(unrelated.read_text(),'retain')
    def test_rollback_usb_identity_drift_blocks_disconnect(self):
        with tempfile.TemporaryDirectory() as folder:
            stage,calls,fakepath,run,real=self.fixture(Path(folder))
            real(SNAPSHOT['usb_parent']+'/idProduct').write_text('abcd')
            with patch.object(rollback,'Path',fakepath),patch.object(rollback.subprocess,'run',side_effect=run),self.assertRaises(ValueError):rollback.main(stage)
            self.assertEqual(calls,[])
    def test_rollback_command_timeout_keeps_attempting_exact_file_cleanup(self):
        with tempfile.TemporaryDirectory() as folder:
            stage,calls,fakepath,run,real=self.fixture(Path(folder))
            def fail_once(args,**kwargs):
                if args[:5]==['nmcli','--wait','20','device','disconnect']:
                    calls.append(args);raise subprocess.TimeoutExpired(args,45)
                return run(args,**kwargs)
            with patch.object(rollback,'Path',fakepath),patch.object(rollback.subprocess,'run',side_effect=fail_once):self.assertEqual(rollback.main(stage),1)
            self.assertFalse(real(design.RULE).exists());self.assertFalse(real(design.PROFILE).exists())

# Real filesystem operations are confined to TemporaryDirectory. Absolute paths
# are mapped into it; metadata UID/GID are explicitly emulated as root (no sudo).
# Per-path overrides represent the real UID1001/GID1001/mode0775 failure.
class GuardFilesystem:
    def __init__(self,base):
        self.base=base;self.overrides={}
        for raw in ['/etc/NetworkManager/system-connections','/etc/udev/rules.d','/run/udev/rules.d','/usr/lib/udev/rules.d','/usr/local/lib/udev/rules.d']:
            self.real(raw).mkdir(parents=True,exist_ok=True)
        for directory in [base,*base.rglob('*')]:directory.chmod(0o755)
        owner=self
        class MappedPath:
            def __init__(self,raw):self.raw=PurePosixPath(str(raw))
            def __str__(self):return str(self.raw)
            def __fspath__(self):return str(owner.real(self.raw))
            def __eq__(self,other):return isinstance(other,MappedPath) and self.raw==other.raw
            @property
            def parent(self):return MappedPath(self.raw.parent)
            @property
            def parents(self):return [MappedPath(x) for x in self.raw.parents]
            @property
            def name(self):return self.raw.name
            def with_name(self,name):return MappedPath(self.raw.with_name(name))
            def exists(self):return owner.real(self.raw).exists()
            def is_symlink(self):return owner.real(self.raw).is_symlink()
            def resolve(self):
                actual=owner.real(self.raw).resolve()
                return MappedPath('/'+str(actual.relative_to(owner.base.resolve())))
            def lstat(self):
                x=owner.real(self.raw).lstat()
                fields=dict(st_mode=x.st_mode,st_uid=0,st_gid=0,st_nlink=x.st_nlink)
                fields.update(owner.overrides.get(str(self.raw),{}))
                return types.SimpleNamespace(**fields)
        self.Path=MappedPath
    def real(self,raw):return self.base/str(raw).lstrip('/')

class FinalDirectoryTests(unittest.TestCase):
    def site(self):return {**SITE,'udev_rules_dir':'/usr/lib/udev/rules.d'}
    def test_usr_renderer_changes_only_rule_path(self):
        old=design.render(SITE);new=design.render(self.site())
        self.assertEqual(new['profile_uuid'],old['profile_uuid'])
        self.assertEqual(new['files'][design.PROFILE],old['files'][design.PROFILE])
        self.assertEqual(new['files'][design.rule_path(self.site())],old['files'][design.RULE])
        self.assertEqual(set(new['files']),{design.PROFILE,'/usr/lib/udev/rules.d/99-km3-backup-uplink.rules'})
        self.assertEqual(design.render({**SITE,'udev_rules_dir':'/etc/udev/rules.d'}),old)
    def test_invalid_rule_directory_and_injections_rejected(self):
        for directory in ['',None,[], '/tmp/rules.d','/run/udev/rules.d','/usr/local/lib/udev/rules.d','/usr/lib/udev/rules.d/','/usr/lib/udev/../udev/rules.d','/usr/lib/udev/rules.d;id','/usr/lib/udev/rules.d\n']:
            with self.subTest(directory=directory),self.assertRaises(ValueError):design.render({**SITE,'udev_rules_dir':directory})
    def transaction(self,fs,site):
        class CheckedIO(FakeIO):
            def validate_destinations(self,site,plan):
                self.event('destination_preflight')
                apply.validate_destinations(site,plan)
        fake=CheckedIO()
        with patch.object(apply,'Path',fs.Path):
            apply.orchestrate(fake,site,'/data/km3-maintenance/m8-network-fixture',design.render(site),SNAPSHOT)
        return fake
    def test_all_parents_complete_before_stage_timer_and_first_publication(self):
        with tempfile.TemporaryDirectory() as folder:
            fs=GuardFilesystem(Path(folder));checked=[];real=apply.validate_generated_path
            def audit(raw,**kwargs):
                checked.append(raw);return real(raw,**kwargs)
            with patch.object(apply,'validate_generated_path',side_effect=audit):fake=self.transaction(fs,self.site())
            self.assertEqual(checked,[design.PROFILE,design.rule_path(self.site())])
            self.assertEqual([k for k,v in fake.events[:2]],['destination_preflight','stage'])
            deadline=next(i for i,(k,v) in enumerate(fake.events) if k=='timer_deadline')
            self.assertTrue(all(i>deadline for i,(k,v) in enumerate(fake.events) if k in ['file','driver','test']))
    def test_600_second_timer_boundary_570_allowed_569_blocks_all_network_mutations(self):
        for remaining in [569,570]:
            with self.subTest(remaining=remaining):
                fake=FakeIO()
                with patch.object(fake,'timer_remaining',return_value=remaining):
                    if remaining==569:
                        with self.assertRaisesRegex(ValueError,'deadline'):apply.orchestrate(fake,SITE,'/data/km3-maintenance/m8-network-fixture',design.render(SITE),SNAPSHOT)
                        self.assertFalse(any(k in ['file','driver','test'] for k,v in fake.events))
                        self.assertFalse(any(k=='run' and v[0] in ['nmcli','udevadm'] for k,v in fake.events))
                    else:self.assertEqual(apply.orchestrate(fake,SITE,'/data/km3-maintenance/m8-network-fixture',design.render(SITE),SNAPSHOT)['apply_rc'],0)
                self.assertTrue(any(k=='run' and v[0]=='systemd-run' and '--on-active=600s' in v for k,v in fake.events))
    def test_uid1001_rule_directory_refused_before_any_stage_or_profile_mutation(self):
        with tempfile.TemporaryDirectory() as folder:
            fs=GuardFilesystem(Path(folder));fs.overrides['/etc/udev/rules.d']={'st_uid':1001,'st_gid':1001,'st_mode':stat.S_IFDIR|0o775}
            fake=FakeIO()
            def checked(site,plan):
                fake.event('destination_preflight');apply.validate_destinations(site,plan)
            with patch.object(apply,'Path',fs.Path),patch.object(fake,'validate_destinations',side_effect=checked),self.assertRaisesRegex(ValueError,'unsafe generated parent'):
                apply.orchestrate(fake,SITE,'/data/km3-maintenance/m8-network-fixture',design.render(SITE),SNAPSHOT)
            self.assertEqual(fake.events,[('destination_preflight',None)])
            self.assertFalse(fs.real(design.PROFILE).exists())
            self.assertEqual(fs.overrides['/etc/udev/rules.d']['st_uid'],1001)
    def test_every_ancestor_uid_gid_mode_and_symlink_guard(self):
        for raw,override in [('/usr',{'st_uid':1001}),('/usr/lib',{'st_gid':1001}),('/usr/lib/udev',{'st_mode':stat.S_IFDIR|0o777}),('/usr/lib/udev/rules.d',{'st_mode':stat.S_IFLNK|0o755}),('/',{'st_uid':1001}),('/etc/NetworkManager',{'st_uid':1001})]:
            with self.subTest(raw=raw),tempfile.TemporaryDirectory() as folder:
                fs=GuardFilesystem(Path(folder));fs.overrides[raw]=override
                with patch.object(apply,'Path',fs.Path),self.assertRaisesRegex(ValueError,'unsafe generated parent'):
                    apply.validate_destinations(self.site(),design.render(self.site()))
                self.assertFalse(fs.real(design.PROFILE).exists())
    def test_readonly_filesystem_refused_before_publication(self):
        with tempfile.TemporaryDirectory() as folder:
            fs=GuardFilesystem(Path(folder))
            with patch.object(apply,'Path',fs.Path),patch.object(apply.os,'statvfs',return_value=types.SimpleNamespace(f_flag=os.ST_RDONLY)),self.assertRaisesRegex(ValueError,'read-only'):
                apply.validate_destinations(self.site(),design.render(self.site()))
            self.assertFalse(fs.real(design.PROFILE).exists())
    def test_all_higher_priority_shadows_and_broken_masks_refused_without_read(self):
        for directory in ['/etc/udev/rules.d','/run/udev/rules.d','/usr/local/lib/udev/rules.d']:
            for broken in [False,True]:
                with self.subTest(directory=directory,broken=broken),tempfile.TemporaryDirectory() as folder:
                    fs=GuardFilesystem(Path(folder));shadow=fs.real(directory+'/'+design.RULE_BASENAME)
                    if broken:shadow.symlink_to('missing-mask-target')
                    else:shadow.write_text('foreign rule - must retain')
                    before=shadow.lstat()
                    with patch.object(apply,'Path',fs.Path),self.assertRaisesRegex(ValueError,'higher-priority'):
                        apply.validate_destinations(self.site(),design.render(self.site()))
                    self.assertEqual(shadow.lstat(),before)
                    if not broken:self.assertEqual(shadow.read_text(),'foreign rule - must retain')
                    self.assertFalse(fs.real(design.PROFILE).exists())
    def test_existing_target_temp_and_broken_symlink_block_preflight(self):
        for raw in [design.PROFILE,design.PROFILE+'.km3-m8-tmp',design.rule_path(self.site()),design.rule_path(self.site())+'.km3-m8-tmp']:
            for broken in [False,True]:
                with self.subTest(raw=raw,broken=broken),tempfile.TemporaryDirectory() as folder:
                    fs=GuardFilesystem(Path(folder));target=fs.real(raw)
                    if broken:target.symlink_to('missing')
                    else:target.write_text('foreign')
                    with patch.object(apply,'Path',fs.Path),self.assertRaisesRegex(ValueError,'already exists'):
                        apply.validate_destinations(self.site(),design.render(self.site()))
                    self.assertTrue(target.exists() or target.is_symlink())
    def test_write_generated_retains_parent_guard_and_path_allowlist(self):
        with tempfile.TemporaryDirectory() as folder:
            fs=GuardFilesystem(Path(folder));fs.overrides['/usr']={'st_uid':1001}
            with patch.object(apply,'Path',fs.Path),patch.object(apply.os,'open',side_effect=AssertionError('must not open file')):
                with self.assertRaisesRegex(ValueError,'unsafe generated parent'):apply.LiveIO().write_generated(design.rule_path(self.site()),'rule',0o644)
                with self.assertRaisesRegex(ValueError,'allowlisted'):apply.LiveIO().write_generated('/tmp/injected','x',0o644)
    def test_plan_cannot_inject_destination_or_rule_content(self):
        for change in ['path','content']:
            with self.subTest(change=change),tempfile.TemporaryDirectory() as folder:
                fs=GuardFilesystem(Path(folder));plan=design.render(self.site())
                if change=='path':plan['files']['/tmp/injected']='x'
                else:plan['files'][design.rule_path(self.site())]='foreign'
                with patch.object(apply,'Path',fs.Path),self.assertRaisesRegex(ValueError,'approved renderer'):
                    apply.validate_destinations(self.site(),plan)

class FinalRollbackTests(unittest.TestCase):
    def fixture(self,folder):
        site={**SITE,'udev_rules_dir':'/usr/lib/udev/rules.d'}
        with patch.dict(globals(),{'SITE':site}):return RollbackTests().fixture(folder)
    def test_usr_rule_and_crash_temps_removed_idempotently_no_foreign_rule_or_dir_edits(self):
        with tempfile.TemporaryDirectory() as folder:
            stage,calls,fakepath,run,real=self.fixture(Path(folder))
            rule='/usr/lib/udev/rules.d/'+design.RULE_BASENAME
            for raw in [rule,design.PROFILE]:
                tmp=real(raw+'.km3-m8-tmp');tmp.write_text('incomplete');tmp.chmod(0o600)
            foreign=real('/usr/lib/udev/rules.d/50-foreign.rules');foreign.write_text('retain');before=foreign.parent.stat()
            with patch.object(rollback,'Path',fakepath),patch.object(rollback.subprocess,'run',side_effect=run):
                self.assertEqual(rollback.main(stage),0);self.assertEqual(rollback.main(stage),0)
            for raw in [rule,design.PROFILE,rule+'.km3-m8-tmp',design.PROFILE+'.km3-m8-tmp']:self.assertFalse(real(raw).exists())
            self.assertEqual(foreign.read_text(),'retain')
            self.assertEqual((foreign.parent.stat().st_uid,foreign.parent.stat().st_gid,foreign.parent.stat().st_mode),(before.st_uid,before.st_gid,before.st_mode))
            self.assertFalse(any(x[0] in ['chmod','chown'] for x in calls))
            self.assertFalse(any(x[:3]==['nmcli','connection','reload'] for x in calls))
    def test_usr_foreign_rule_edit_retained_as_partial(self):
        with tempfile.TemporaryDirectory() as folder:
            stage,calls,fakepath,run,real=self.fixture(Path(folder));rule='/usr/lib/udev/rules.d/'+design.RULE_BASENAME
            real(rule).write_text('changed by another actor')
            with patch.object(rollback,'Path',fakepath),patch.object(rollback.subprocess,'run',side_effect=run):self.assertEqual(rollback.main(stage),1)
            self.assertEqual(real(rule).read_text(),'changed by another actor')
    def test_manifest_cannot_supply_arbitrary_paths_originals_or_contents(self):
        for change in ['path','content','original','site']:
            with self.subTest(change=change),tempfile.TemporaryDirectory() as folder:
                stage,calls,fakepath,run,real=self.fixture(Path(folder));manifest=json.loads(real(stage+'/rollback.json').read_text())
                if change=='path':manifest['installed_files']['/tmp/injected']='x'
                elif change=='content':manifest['installed_files'][design.PROFILE]='evil'
                elif change=='original':manifest['original_files'][design.PROFILE]='existing'
                else:manifest['site']['udev_rules_dir']='/tmp'
                real(stage+'/rollback.json').write_text(json.dumps(manifest))
                with patch.object(rollback,'Path',fakepath),patch.object(rollback.subprocess,'run',side_effect=run),self.assertRaises(ValueError):rollback.main(stage)
                self.assertEqual(calls,[])

if __name__=='__main__':unittest.main()
