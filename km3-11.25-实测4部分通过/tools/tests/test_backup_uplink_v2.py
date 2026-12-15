"""Local-only root rule-path, shadow-mask and transaction regressions."""
import contextlib
import ast
import importlib.util
import io
import json
import os
import shlex
from pathlib import Path
import stat
import subprocess
import tempfile
import types
import unittest
from unittest.mock import patch

import test_backup_uplink as base
import board_backup_uplink as uplink
import deploy_board as local
import deploy_board_remote as remote

SITE = json.loads((Path(__file__).resolve().parents[1]/'backup-uplink-site-v2.example.json').read_text())
USR_RULE = SITE['udev_rules_dir']+'/'+uplink.RULE_BASENAME


class RuleDirectoryTests(unittest.TestCase):
    def prepare(self, folder):
        system=base.UplinkSystem(folder)
        for name,data in uplink.render(SITE)['files'].items():
            path=system.p(name);path.parent.mkdir(parents=True,exist_ok=True)
            path.write_bytes(data);path.chmod(uplink.file_mode(name))
        system.p('/etc/udev/rules.d').mkdir(parents=True,exist_ok=True)
        for path in system.root.rglob('*'):
            if path.is_dir():path.chmod(0o755)
        return system

    def test_v2_selects_only_rule_path_and_v1_and_v2_etc_remain_byte_compatible(self):
        before=uplink.render(base.SITE);after=uplink.render(SITE)
        self.assertEqual(before['profile_uuid'],after['profile_uuid'])
        self.assertEqual(before['files'][uplink.PROFILE],after['files'][uplink.PROFILE])
        self.assertEqual(before['files'][uplink.RULE],after['files'][USR_RULE])
        self.assertNotIn(uplink.RULE,after['files'])
        self.assertEqual(before,uplink.render({**SITE,'udev_rules_dir':'/etc/udev/rules.d'}))

    def test_invalid_directory_schema_and_injection_fail_before_ssh(self):
        with tempfile.TemporaryDirectory() as folder:
            path=Path(folder)/'site.json'
            invalid=[{**SITE,'udev_rules_dir':directory} for directory in ('/run/udev/rules.d','/lib/udev/rules.d',
                '/usr/lib/udev/rules.d/','/usr/lib/../rules.d','/usr/lib/udev/rules.d\nRUN+=bad','/etc/udev/rules.d/*')]
            invalid += [{k:v for k,v in SITE.items() if k!='udev_rules_dir'}, {**base.SITE,'udev_rules_dir':'/usr/lib/udev/rules.d'}]
            for site in invalid:
                path.write_text(json.dumps(site))
                with self.subTest(site=site),patch.object(local,'SSH',side_effect=AssertionError('no SSH')),contextlib.redirect_stdout(io.StringIO()),contextlib.redirect_stderr(io.StringIO()):
                    self.assertEqual(local.main(['--backup-uplink-site',str(path)],ssh_class=local.SSH),1)

    def test_all_shadow_locations_refuse_regular_and_broken_masks_without_reading_contents(self):
        with tempfile.TemporaryDirectory() as folder:
            system=self.prepare(folder)
            for directory in ('/etc/udev/rules.d','/run/udev/rules.d','/usr/local/lib/udev/rules.d'):
                shadow=system.p(directory+'/'+uplink.RULE_BASENAME);shadow.parent.mkdir(parents=True,exist_ok=True)
                for mask in (False,True):
                    if mask:shadow.symlink_to('/absent-mask-target')
                    else:shadow.write_bytes(b'not read')
                    with self.subTest(directory=directory,mask=mask),base.root_metadata(),self.assertRaisesRegex(ValueError,'shadow/mask'):
                        uplink.preserve(SITE,SITE['expected_serial'],system.p,system.run)
                    shadow.unlink()
            self.assertEqual(system.commands,[])

    def test_all_selected_parent_owner_mode_symlink_and_temporary_paths_refuse_early(self):
        with tempfile.TemporaryDirectory() as folder:
            system=self.prepare(folder)
            for name in (uplink.PROFILE,USR_RULE):system.p(name).unlink()
            spec={'expected_serial':SITE['expected_serial'],'uplink_iface':SITE['main_iface'],'direct_iface':SITE['direct_iface']}
            for logical in ('/etc/NetworkManager','/usr/lib/udev/rules.d'):
                parent=system.p(logical);parent.chmod(0o775)
                with base.root_metadata(),self.assertRaisesRegex(ValueError,'root-controlled'):
                    uplink.provision_files(SITE,SITE['expected_serial'],spec,system.p)
                parent.chmod(0o755)
                with base.root_metadata():
                    original=Path.lstat
                    def bad_owner(path,*args,**kwargs):
                        result=original(path,*args,**kwargs)
                        if path==parent:
                            return types.SimpleNamespace(**{**vars(result),'st_uid':1001,'st_gid':1001})
                        return result
                    with patch.object(Path,'lstat',bad_owner),self.assertRaisesRegex(ValueError,'root-controlled'):
                        uplink.provision_files(SITE,SITE['expected_serial'],spec,system.p)
            for name in (uplink.PROFILE,USR_RULE):
                tmp=system.p(name+'.km3-tmp');tmp.symlink_to('/absent-tmp-target')
                with base.root_metadata(),self.assertRaisesRegex(ValueError,'temporary'):
                    uplink.provision_files(SITE,SITE['expected_serial'],spec,system.p)
                tmp.unlink()
            parent=system.p('/usr/lib/udev/rules.d');parent.rename(parent.with_name('real-rules'))
            parent.symlink_to(parent.with_name('real-rules'))
            with base.root_metadata(),self.assertRaisesRegex(ValueError,'real directory'):
                uplink.provision_files(SITE,SITE['expected_serial'],spec,system.p)
            self.assertFalse(system.p(uplink.PROFILE).exists());self.assertFalse(system.p(USR_RULE).exists())
            self.assertEqual(system.commands,[])

    def test_usr_upgrade_preserves_pair_and_untrusted_etc_directory_without_network_mutations(self):
        with tempfile.TemporaryDirectory() as folder:
            system=self.prepare(folder);blob=base.make_blob('v1')
            remote.Board(system).apply('/mnt/ssd',blob,remote.digest(blob))
            etc=system.p('/etc/udev/rules.d');etc.chmod(0o775)
            before=etc.stat();files={name:system.p(name).stat() for name in uplink.render(SITE)['files']}
            blob=base.make_blob('v2')
            with base.root_metadata():receipt=remote.Board(system,SITE).apply('/mnt/ssd',blob,remote.digest(blob))
            after=etc.stat()
            self.assertEqual((before.st_uid,before.st_gid,before.st_mode,before.st_ino,before.st_mtime_ns),
                             (after.st_uid,after.st_gid,after.st_mode,after.st_ino,after.st_mtime_ns))
            self.assertEqual(receipt['backup_uplink_preserved']['udev_rule_path'],USR_RULE)
            for name,data in uplink.render(SITE)['files'].items():
                self.assertEqual(system.p(name).read_bytes(),data)
                self.assertEqual((system.p(name).stat().st_ino,system.p(name).stat().st_mtime_ns),
                                 (files[name].st_ino,files[name].st_mtime_ns))
            self.assertFalse(any(c[0] in ('udevadm','mmcli') or c[:2]==['nmcli','connection'] for c in system.commands))

    def test_full_provision_bad_usr_parent_refuses_before_timer_and_every_managed_write(self):
        helper=base.ProvisionUplinkTests()
        with tempfile.TemporaryDirectory() as folder:
            p,spec,initial,calls,run=helper.provision_fixture(folder);spec['backup_uplink_site']=SITE
            parent=p('/usr/lib/udev/rules.d');parent.mkdir(parents=True);parent.chmod(0o775)
            before={name:(p(name).read_bytes(),p(name).stat().st_mtime_ns) for name in initial}
            with self.assertRaisesRegex(ValueError,'root-controlled'):
                helper.run_provision(p,spec,run,['--apply','--expected-plan-sha256','not-used'])
            self.assertEqual(before,{name:(p(name).read_bytes(),p(name).stat().st_mtime_ns) for name in initial})
            self.assertEqual(calls,[]);self.assertFalse(p(uplink.PROFILE).exists());self.assertFalse(p(USR_RULE).exists())

    def test_full_usr_provision_late_failure_removes_pair_and_preserves_etc_metadata(self):
        helper=base.ProvisionUplinkTests()
        with tempfile.TemporaryDirectory() as folder:
            p,spec,initial,calls,run=helper.provision_fixture(folder);spec['backup_uplink_site']=SITE
            p('/usr/lib/udev/rules.d').mkdir(parents=True)
            for parent in (p('/usr'),p('/usr/lib'),p('/usr/lib/udev'),p('/usr/lib/udev/rules.d')):parent.chmod(0o755)
            etc=p('/etc/udev/rules.d');etc.chmod(0o775);before=etc.stat()
            _,plan=helper.run_provision(p,spec,run,[])
            def fail(*args,**kwargs):
                self.assertTrue(p(uplink.PROFILE).exists());self.assertTrue(p(USR_RULE).exists())
                raise ValueError('injected final usr proof failure')
            with patch.object(uplink,'preserve',side_effect=fail):
                rc,result=helper.run_provision(p,spec,run,['--apply','--expected-plan-sha256',plan['plan_sha256']])
            self.assertEqual(rc,1);self.assertEqual(result['rollback'],'complete')
            self.assertFalse(p(uplink.PROFILE).exists());self.assertFalse(p(USR_RULE).exists());self.assertFalse(p(uplink.RULE).exists())
            self.assertEqual((before.st_uid,before.st_gid,before.st_mode,before.st_ino,before.st_mtime_ns),
                             (etc.stat().st_uid,etc.stat().st_gid,etc.stat().st_mode,etc.stat().st_ino,etc.stat().st_mtime_ns))
            self.assertEqual(p('/etc/km3/device.json').read_bytes(),initial['/etc/km3/device.json'])

    def test_watchdog_restores_usr_rule_with_atomic_replace_and_leaves_etc_entries_alone(self):
        with tempfile.TemporaryDirectory() as folder:
            root=Path(folder);target=root/'usr/lib/udev/rules.d'/uplink.RULE_BASENAME
            target.parent.mkdir(parents=True);target.write_bytes(b'NEW');original=root/'original';original.write_bytes(b'OLD')
            other=root/'etc-rule';other.write_bytes(b'KEEP');marker=root/'watch.armed';marker.touch()
            snapshot={'marker':str(marker),'receipt':str(root/'receipt'),'old_uuid':'direct',
                'directory':{'path':str(root),'uid':os.getuid(),'gid':os.getgid(),'mode':0o700},
                'files':{str(target):{'backup':str(original),'uid':os.getuid(),'gid':os.getgid(),'mode':0o644}}}
            replace=os.replace;seen=[]
            def atomic(source,dest):
                self.assertEqual(target.read_bytes(),b'NEW');self.assertEqual(Path(source).read_bytes(),b'OLD')
                self.assertEqual(Path(source).parent,target.parent);seen.append(dest);replace(source,dest)
            with patch.object(uplink.os,'replace',side_effect=atomic):
                self.assertEqual(uplink.watchdog_restore(snapshot,lambda argv:'',terminate=False),[])
            self.assertEqual(seen,[target]);self.assertEqual(target.read_bytes(),b'OLD')
            self.assertEqual(stat.S_IMODE(target.stat().st_mode),0o644);self.assertEqual(other.read_bytes(),b'KEEP')


class WatchdogProofTests(unittest.TestCase):
    def arm(self, folder, mutate=None):
        state={};calls=[]
        def run(argv,allowed=(0,)):
            calls.append(argv)
            result=base.watchdog_fake_output(argv,state)
            if result is None:
                result='active' if argv[:2]==['systemctl','is-active'] and argv[-1].endswith('.timer') else 'inactive'
            return mutate(argv,result,state) if mutate else result
        guard=uplink.arm_watchdog(folder,{}, {},{'uid':os.getuid(),'gid':os.getgid(),'mode':0o700},'direct','boot',run)
        return guard,state,calls,run

    def test_typed_deadline_rejects_zero_past_far_future_wrong_duration_and_schema(self):
        started=1000000000000;now=started+10000000000;deadline=(started+600000000000)//1000
        good=['a(stt)','1','OnActiveUSec','600000000',str(deadline)]
        self.assertEqual(uplink.verify_timer_deadline(['t',str(deadline)],good,600,started,now),deadline*1000)
        for raw,events in ((['t','0'],good),(['s',str(deadline)],good),(['t','-1'],good),
                           (['t',str(2**64)],good),(['t',str((now-1)//1000)],['a(stt)','1','OnActiveUSec','600000000',str((now-1)//1000)]),
                           (['t',str(deadline+1000000000)],['a(stt)','1','OnActiveUSec','600000000',str(deadline+1000000000)]),
                           (['t',str(deadline)],['a(stt)','1','OnActiveUSec','180000000',str(deadline)]),
                           (['t',str(deadline)],['a(stt)','2','OnActiveUSec','600000000',str(deadline)])):
            with self.subTest(raw=raw,events=events),self.assertRaises(ValueError):
                uplink.verify_timer_deadline(raw,events,600,started,now)

    def test_arm_captures_actual_deadline_and_never_extends_it_after_readback(self):
        now=[1000000000000]
        def delay(argv,result,state):
            if argv[-1]=='TimersMonotonic':now[0]+=10000000000
            return result
        with tempfile.TemporaryDirectory() as folder,patch.object(uplink.time,'clock_gettime_ns',side_effect=lambda clock:now[0]):
            guard,state,calls,run=self.arm(folder,delay)
            self.assertEqual(guard['deadline_ns'],1600000000000)
            self.assertEqual(guard['deadline'],1600)
            self.assertTrue(Path(guard['ready_marker']).exists())
            self.assertNotEqual(guard['deadline_ns'],now[0]+600000000000)
            uplink.disarm_watchdog(guard,run)
            self.assertFalse(Path(guard['marker']).exists());self.assertFalse(Path(guard['ready_marker']).exists())

    def test_invalid_timer_or_nonexact_execstart_refuses_before_managed_writes_and_cleans_units(self):
        helper=base.ProvisionUplinkTests()
        for bad in ('zero','past','future','different-command','extra-argv','already-executed'):
            with self.subTest(bad=bad),tempfile.TemporaryDirectory() as folder:
                p,spec,initial,calls,normal=helper.provision_fixture(folder)
                _,plan=helper.run_provision(p,spec,normal,[])
                before={name:(p(name).read_bytes(),p(name).stat().st_ino,p(name).stat().st_mtime_ns) for name in initial}
                def mutate(argv,**kwargs):
                    result=normal(argv,**kwargs);out=result.stdout
                    if argv[0]=='busctl' and argv[-1]=='NextElapseUSecMonotonic' and bad in ('zero','past','future'):
                        value=0 if bad=='zero' else uplink.time.clock_gettime_ns(uplink.time.CLOCK_MONOTONIC)//1000+(-1000000 if bad=='past' else 3600000000)
                        out='t '+str(value)
                    if argv[0]=='busctl' and argv[-1]=='ExecStart':
                        if bad=='different-command':out=out.replace('"/usr/bin/python3"','"/bin/sh"')
                        if bad=='extra-argv':out=out.replace(' 2 ', ' 3 ',1).replace(' false ',' "extra" false ')
                        if bad=='already-executed':out=out[:-1]+'1'
                    return subprocess.CompletedProcess(argv,result.returncode,out,result.stderr)
                with self.assertRaises(ValueError):
                    helper.run_provision(p,spec,mutate,['--apply','--expected-plan-sha256',plan['plan_sha256']])
                self.assertEqual(before,{name:(p(name).read_bytes(),p(name).stat().st_ino,p(name).stat().st_mtime_ns) for name in initial})
                self.assertFalse(p(uplink.PROFILE).exists());self.assertFalse(p(uplink.RULE).exists())
                self.assertFalse(any(c[:2]==['nmcli','connection'] for c in calls))
                self.assertEqual(calls[-1][:2],['systemctl','stop'])
                self.assertEqual(len(calls[-1]),4)
                self.assertFalse(any(p('/data/km3-maintenance').rglob('network-rollback.ready')))
                self.assertFalse(any(p('/data/km3-maintenance').rglob('network-rollback.armed')))

    def test_execstart_requires_one_exact_command_arguments_and_prerun_metadata(self):
        script='/data/owned/network-rollback.py'
        good=shlex.split('a(sasbttttuii) 1 "/usr/bin/python3" 2 "/usr/bin/python3" "'+script+'" false 0 0 0 0 0 0 0')
        uplink.verify_exec_start(good,script)
        for index,value in ((1,'2'),(2,'/bin/sh'),(3,'3'),(4,'/bin/python3'),(5,script+'.evil'),(6,'true'),(7,'1'),(11,'99')):
            bad=good.copy();bad[index]=value
            with self.subTest(index=index),self.assertRaises(ValueError):uplink.verify_exec_start(bad,script)
        with self.assertRaises(ValueError):uplink.verify_exec_start(good+['extra'],script)

    def test_queued_job_with_inactive_service_keeps_both_markers(self):
        with tempfile.TemporaryDirectory() as folder:
            guard,state,calls,run=self.arm(folder)
            def queued(argv,allowed=(0,)):
                out=run(argv,allowed)
                if argv[0]=='busctl' and argv[5]=='ListJobs':
                    return 'a(usssoo) 1 8 '+json.dumps(guard['unit']+'.service')+' "start" "waiting" "/org/freedesktop/systemd1/job/8" "/org/freedesktop/systemd1/unit/owned"'
                return out
            with self.assertRaisesRegex(ValueError,'queued/running job'):uplink.disarm_watchdog(guard,queued)
            self.assertTrue(Path(guard['marker']).exists());self.assertTrue(Path(guard['ready_marker']).exists())

    def test_timer_still_active_after_stop_or_firing_marker_during_proof_refuses_cancel(self):
        for fault in ('timer-active','fired'):
            with self.subTest(fault=fault),tempfile.TemporaryDirectory() as folder:
                guard,state,calls,run=self.arm(folder)
                def race(argv,allowed=(0,)):
                    result=run(argv,allowed)
                    if argv[0]=='busctl' and argv[5]=='ListUnits' and fault=='timer-active':
                        return result.replace('"inactive" "dead"','"active" "waiting"',1)
                    if argv[0]=='busctl' and argv[5]=='ListJobs' and fault=='fired':Path(guard['marker']).with_suffix('.fired').touch()
                    return result
                with self.assertRaises(ValueError):uplink.disarm_watchdog(guard,race)
                self.assertTrue(Path(guard['marker']).exists());self.assertTrue(Path(guard['ready_marker']).exists())

    def test_callback_lock_prevents_cancel_from_removing_markers(self):
        with tempfile.TemporaryDirectory() as folder:
            guard,state,calls,run=self.arm(folder);count=len(calls)
            with uplink.watchdog_lock(guard['marker']):
                with self.assertRaisesRegex(ValueError,'transaction lock'):uplink.disarm_watchdog(guard,run)
            self.assertEqual(len(calls),count)
            self.assertTrue(Path(guard['marker']).exists());self.assertTrue(Path(guard['ready_marker']).exists())

    def test_pending_and_cancelled_callbacks_cannot_restore_files_or_run_commands(self):
        with tempfile.TemporaryDirectory() as folder:
            root=Path(folder);marker=root/'watch.armed';ready=root/'watch.ready';target=root/'target';marker.touch();target.write_bytes(b'KEEP')
            snapshot={'marker':str(marker),'ready_marker':str(ready),'files':{str(target):None}}
            calls=[]
            self.assertEqual(uplink.watchdog_restore(snapshot,lambda argv:calls.append(argv),terminate=False),[])
            self.assertEqual(target.read_bytes(),b'KEEP');self.assertFalse(marker.with_suffix('.fired').exists());self.assertEqual(calls,[])
            ready.touch();marker.unlink()
            self.assertEqual(uplink.watchdog_restore(snapshot,lambda argv:calls.append(argv),terminate=False),[])
            self.assertEqual(target.read_bytes(),b'KEEP');self.assertEqual(calls,[])

    def test_deadline_expiring_during_cancel_keeps_recovery_ready(self):
        now=[1000000000000]
        with tempfile.TemporaryDirectory() as folder,patch.object(uplink.time,'clock_gettime_ns',side_effect=lambda clock:now[0]):
            guard,state,calls,run=self.arm(folder);now[0]=1500000000000
            def expired(argv,allowed=(0,)):
                result=run(argv,allowed)
                if argv[0]=='busctl' and argv[5]=='ListJobs':now[0]=1700000000000
                return result
            with self.assertRaisesRegex(ValueError,'deadline elapsed'):uplink.disarm_watchdog(guard,expired)
            self.assertTrue(Path(guard['marker']).exists());self.assertTrue(Path(guard['ready_marker']).exists())

    def test_unloaded_units_need_typed_absence_and_malformed_proof_never_means_absent(self):
        for malformed in (False,True):
            with self.subTest(malformed=malformed),tempfile.TemporaryDirectory() as folder:
                guard,state,calls,run=self.arm(folder)
                def unloaded(argv,allowed=(0,)):
                    result=run(argv,allowed)
                    if argv[:2]==['systemctl','is-active']:return 'unknown'
                    if argv[0]=='busctl' and argv[5]=='ListUnits':return '' if malformed else 'a(ssssssouso) 0'
                    return result
                if malformed:
                    with self.assertRaisesRegex(ValueError,'typed ListUnits'):uplink.disarm_watchdog(guard,unloaded)
                    self.assertTrue(Path(guard['marker']).exists());self.assertTrue(Path(guard['ready_marker']).exists())
                else:
                    uplink.disarm_watchdog(guard,unloaded)
                    self.assertFalse(Path(guard['marker']).exists());self.assertFalse(Path(guard['ready_marker']).exists())


if __name__=='__main__':unittest.main()
