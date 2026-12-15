import importlib.util
import json
import os
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest.mock import Mock,patch
from types import SimpleNamespace

ROOT=Path(__file__).resolve().parents[2]
spec=importlib.util.spec_from_file_location('renew',ROOT/'tools/server_acme_renew.py')
renew=importlib.util.module_from_spec(spec);spec.loader.exec_module(renew)
spec=importlib.util.spec_from_file_location('renew_install',ROOT/'tools/install_server_renewal.py')
install=importlib.util.module_from_spec(spec);spec.loader.exec_module(install)

class RenewalTests(unittest.TestCase):
    def setUp(self):
        renew.ingress.configure_site(json.loads((ROOT/'tools/server-maintenance-site.example.json').read_text()))
    def acme(self,root):
        old='releases/'+'a'*64;new='releases/'+'b'*64
        (root/'current').symlink_to(old)
        acme=SimpleNamespace(CERTROOT=root,OPENSSL='openssl',certificate_files=Mock(return_value={}),validate_certificate=Mock(return_value='f'*64),certbot=Mock(),publish=Mock(return_value=False),disk_gate=Mock(),prepare=Mock())
        def switch(target):
            (root/'current').unlink();(root/'current').symlink_to(target)
        acme.switch_link=Mock(side_effect=switch)
        return acme,old,new
    def test_not_due_does_not_start_certbot_or_reload(self):
        with tempfile.TemporaryDirectory() as d:
            acme,old,new=self.acme(Path(d))
            with patch.object(renew,'due',return_value=False),patch.object(renew.ingress.remote,'snapshot',return_value={}),patch.object(renew.ingress.remote,'compare'),patch.object(renew.ingress,'api_gate') as gate:
                self.assertFalse(renew.renew(acme,{}))
            acme.certbot.assert_not_called();acme.publish.assert_not_called();gate.assert_called_once()
    def test_changed_certificate_api_failure_restores_only_previous_pointer(self):
        with tempfile.TemporaryDirectory() as d:
            root=Path(d);acme,old,new=self.acme(root)
            def publish(*args):acme.switch_link(new);return True
            acme.publish.side_effect=publish
            calls=[]
            with patch.object(renew,'due',return_value=True),patch.object(renew.ingress,'authoritative_a'),patch.object(renew.ingress.remote,'snapshot',return_value={}),patch.object(renew.ingress.remote,'run',side_effect=lambda args: calls.append(args)),patch.object(renew.ingress,'api_gate',side_effect=RuntimeError('new API gate failed')):
                with self.assertRaisesRegex(RuntimeError,'API gate'):renew.renew(acme,{})
            self.assertEqual((root/'current').readlink(),Path(old))
            self.assertEqual(calls,[['docker','exec','rtmp-server','nginx','-t'],['docker','exec','rtmp-server','nginx','-s','reload']])
    def test_check_only_when_due_never_calls_CA(self):
        with tempfile.TemporaryDirectory() as d:
            acme,_,_=self.acme(Path(d))
            with patch.object(renew,'due',return_value=True),patch.object(renew.ingress.remote,'snapshot',return_value={}):
                with self.assertRaisesRegex(RuntimeError,'check-only'):renew.renew(acme,{},check_only=True)
            acme.certbot.assert_not_called();acme.publish.assert_not_called()
    def test_concurrent_lock_refuses_second_operation(self):
        with tempfile.TemporaryDirectory() as d:
            path=Path(d)/'run'
            original=os.fstat
            def trusted(fd):
                info=original(fd)
                return SimpleNamespace(st_uid=0,st_mode=info.st_mode)
            with patch.object(renew,'assert_root_private'),patch.object(renew.os,'fstat',side_effect=trusted):
                with renew.operation_lock(path):
                    with self.assertRaises(BlockingIOError):
                        with renew.operation_lock(path):self.fail('second lock acquired')
    def test_expiry_window_uses_exact_30_days(self):
        from datetime import datetime,timezone
        acme=SimpleNamespace(CERTROOT=Path('/api'),OPENSSL='openssl')
        with patch.object(renew.ingress.remote,'run',return_value=subprocess.CompletedProcess([],0,'notAfter=Feb  4 06:58:29 2027 GMT\n','')):
            self.assertFalse(renew.due(acme,datetime(2026,11,6,tzinfo=timezone.utc)))
            self.assertTrue(renew.due(acme,datetime(2027,1,6,tzinfo=timezone.utc)))
    def test_renewal_dry_run_with_explicit_site_zero_network_and_writes(self):
        import contextlib, io, sys
        with patch.object(sys, 'argv', ['server_acme_renew.py', '--site', str(ROOT/'tools/server-maintenance-site.example.json')]), \
             patch.object(renew.ingress.remote, 'snapshot') as snapshot, patch.object(renew, 'operation_lock') as lock, \
             patch.object(renew, 'endpoint') as endpoint, contextlib.redirect_stdout(io.StringIO()) as output:
            renew.main()
        self.assertIn('DRY RUN', output.getvalue()); snapshot.assert_not_called(); lock.assert_not_called(); endpoint.assert_not_called()

    def test_unit_requires_external_site_and_does_not_embed_live_site(self):
        service=(ROOT/'server/deploy/systemd/km3-server-acme-renew.service').read_text()
        self.assertIn('--site /etc/km3-server/maintenance-site.json', service)
        self.assertIn('Required site drop-in', service)
        self.assertNotIn('robot.klnzz.com', service)
        self.assertNotIn('/root/rtmp/certs ', service)
        self.assertNotIn('/root/rtmp/well-known ', service)

    def test_installer_site_propagation_keeps_default_readonly_preflight(self):
        import contextlib, io, sys
        argv=['install_server_renewal.py', '--host', '192.0.2.10', '--site', str(ROOT/'tools/server-maintenance-site.example.json')]
        with patch.object(sys, 'argv', argv), patch.object(install, 'run', return_value='') as command, \
             patch.object(install, 'remote_install') as apply, contextlib.redirect_stdout(io.StringIO()):
            install.main()
        self.assertEqual(command.call_count, 1); apply.assert_not_called()
        self.assertEqual(command.call_args.args[0][-1], 'python3 -')
        script=command.call_args.kwargs['data']
        self.assertIn('m.configure_site(', script); self.assertIn('api.example.invalid', script)
        self.assertIn('m.DOMAIN', script)
        compile(script, '<read-only-preflight>', 'exec')
        self.assertNotIn('robot.klnzz.com', script)

    def test_installer_missing_site_does_not_start_preflight_or_apply(self):
        import contextlib, io, sys
        with patch.object(sys, 'argv', ['install_server_renewal.py', '--host', '192.0.2.10']), \
             patch.object(install, 'run') as command, patch.object(install, 'remote_install') as apply, \
             contextlib.redirect_stderr(io.StringIO()):
            with self.assertRaises(SystemExit) as rejected: install.main()
        self.assertEqual(rejected.exception.code, 2); command.assert_not_called(); apply.assert_not_called()

    def test_remote_installer_verifies_manifest_before_importing_site_helper(self):
        with tempfile.TemporaryDirectory() as directory:
            stage=Path(directory); (stage/'manifest.json').write_text('{}')
            with patch.object(install.os,'geteuid',return_value=0), patch.object(install.os,'umask'), \
                 patch.object(install.importlib.util,'spec_from_file_location') as helper:
                with self.assertRaisesRegex(RuntimeError, 'manifest coverage'):
                    install.remote_install(stage,{})
            helper.assert_not_called()

    def test_unit_uses_stable_helper_and_independent_paths(self):
        service=(ROOT/'server/deploy/systemd/km3-server-acme-renew.service').read_text()
        timer=(ROOT/'server/deploy/systemd/km3-server-acme-renew.timer').read_text()
        self.assertIn('/opt/km3-server/maintenance/server_acme_renew.py --apply',service)
        self.assertNotIn('/tmp/',service);self.assertNotIn('releases/',service)
        self.assertIn('Persistent=true',timer);self.assertIn('05,17:40',timer)
        self.assertIn('RuntimeDirectoryPreserve=yes',service)
        self.assertIn('MemoryMax=128M',service)


class InstallationRollbackTests(unittest.TestCase):
    def rollback(self,created,failed_commands):
        remote=renew.ingress.remote
        commands=[]
        def process(argv,**kwargs):
            commands.append(argv)
            failed=tuple(argv) in failed_commands
            return Mock(returncode=1 if failed else 0,communicate=Mock(return_value=('', 'injected systemctl failure' if failed else '')))
        with patch.object(remote,'RESOURCE_CHECKS',False),patch.object(remote.subprocess,'Popen',side_effect=process):
            receipt=install.rollback_install(remote,created)
        return receipt,commands

    def test_each_nonzero_stop_or_disable_is_partial_and_retains_helpers(self):
        stop_commands=[['systemctl','stop',install.TIMER],['systemctl','disable',install.TIMER],['systemctl','stop',install.SERVICE]]
        for failed in stop_commands:
            with self.subTest(failed=failed),tempfile.TemporaryDirectory() as d:
                root=Path(d)/'maintenance';root.mkdir();helper=root/'helper.py';helper.write_text('recovery copy')
                receipt,commands=self.rollback([root,helper],{tuple(failed)})
                self.assertEqual(receipt['renewal_install_rollback'],'partial')
                self.assertEqual(len(receipt['failed_steps']),1)
                self.assertIn(' '.join(failed),receipt['failed_steps'][0])
                self.assertEqual(receipt['retained_paths'],[str(root),str(helper)])
                self.assertEqual(helper.read_text(),'recovery copy')
                self.assertEqual(commands,stop_commands+[['systemctl','daemon-reload']])

    def test_all_stop_failures_are_aggregated_without_deleting_files(self):
        failures={('systemctl','stop',install.TIMER),('systemctl','disable',install.TIMER),('systemctl','stop',install.SERVICE)}
        with tempfile.TemporaryDirectory() as d:
            helper=Path(d)/'helper.py';helper.write_text('keep')
            receipt,commands=self.rollback([helper],failures)
            self.assertEqual(receipt['renewal_install_rollback'],'partial')
            self.assertEqual(len(receipt['failed_steps']),3)
            self.assertTrue(helper.exists());self.assertEqual(len(commands),4)

    def test_successful_rollback_removes_only_created_paths(self):
        with tempfile.TemporaryDirectory() as d:
            root=Path(d)/'maintenance';root.mkdir();helper=root/'helper.py';helper.write_text('own')
            unrelated=Path(d)/'unrelated';unrelated.write_text('preserve')
            receipt,_=self.rollback([root,helper],set())
            self.assertEqual(receipt['renewal_install_rollback'],'complete')
            self.assertEqual(receipt['failed_steps'],[]);self.assertFalse(root.exists())
            self.assertEqual(unrelated.read_text(),'preserve')

    def test_nonzero_daemon_reload_remains_partial(self):
        with tempfile.TemporaryDirectory() as d:
            helper=Path(d)/'helper.py';helper.write_text('own')
            receipt,_=self.rollback([helper],{('systemctl','daemon-reload')})
            self.assertEqual(receipt['renewal_install_rollback'],'partial')
            self.assertFalse(helper.exists());self.assertEqual(len(receipt['failed_steps']),1)

    def test_cleanup_failure_preserves_unrelated_file_and_reports_partial(self):
        with tempfile.TemporaryDirectory() as d:
            root=Path(d)/'maintenance';root.mkdir();other=root/'not-created-by-installer';other.write_text('preserve')
            receipt,_=self.rollback([root],set())
            self.assertEqual(receipt['renewal_install_rollback'],'partial')
            self.assertEqual(other.read_text(),'preserve')
            self.assertEqual(receipt['retained_paths'],[str(root)])

if __name__=='__main__':unittest.main()
