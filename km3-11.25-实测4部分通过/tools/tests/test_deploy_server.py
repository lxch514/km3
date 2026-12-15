#!/usr/bin/env python3
"""Offline safety checks; never connect to a VPS or invoke systemd."""
import importlib.util
import argparse
import contextlib
import io
import sys
import json
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest.mock import patch

ROOT=Path(__file__).resolve().parents[2]
sys.path.insert(0,str(ROOT/'tools'))
def load(name):
    spec=importlib.util.spec_from_file_location(name,ROOT/'tools'/f'{name}.py')
    module=importlib.util.module_from_spec(spec);spec.loader.exec_module(module);return module
remote=load('server_deploy_remote')
ingress=load('server_ingress')
SITE=json.loads((ROOT/'tools/server-maintenance-site.example.json').read_text())

class DeploymentTests(unittest.TestCase):
    def setUp(self):
        remote.configure_site(SITE)
        ingress.configure_site(SITE)
    def test_package_removal_rejected(self):
        with self.assertRaises(remote.DeploymentError):remote.package_changes('Remv nginx [1.0]')
    def test_unrelated_upgrade_rejected(self):
        with self.assertRaises(remote.DeploymentError):remote.package_changes('Inst libc6 [2.35] (2.36 Ubuntu [amd64])')
    def test_libpq_wrong_major_rejected(self):
        with self.assertRaises(remote.DeploymentError):remote.package_changes('Inst libpq5 [14.24] (18.1 repo [amd64])')
    def test_reviewed_libpq_upgrade_and_new_packages(self):
        self.assertEqual(remote.package_changes('Inst libpq5 [14.24] (16.15 repo [amd64])\nInst postgresql-16 (16.15 repo [amd64])'),[('libpq5','14.24','16.15'),('postgresql-16','','16.15')])
    def test_first_deployment_rollback_removes_current(self):
        with tempfile.TemporaryDirectory() as d,patch.object(remote,'ROOT',Path(d)),patch.object(remote,'run') as run:
            (Path(d)/'current').symlink_to('releases/bad')
            remote.rollback_release(None,False,False)
            self.assertFalse((Path(d)/'current').is_symlink())
            self.assertEqual(run.call_args_list[0].args[0],['systemctl','stop','km3-server.service'])
            self.assertEqual(run.call_args_list[1].args[0],['systemctl','disable','km3-server.service'])
    def test_upgrade_rollback_restores_previous_active(self):
        with tempfile.TemporaryDirectory() as d,patch.object(remote,'ROOT',Path(d)),patch.object(remote,'run') as run:
            (Path(d)/'current').symlink_to('releases/bad')
            remote.rollback_release('releases/old',True,True)
            self.assertEqual((Path(d)/'current').readlink(),Path('releases/old'))
            self.assertIn(['systemctl','start','km3-server.service'],[c.args[0] for c in run.call_args_list])
    def test_site_or_native_service_change_stops(self):
        before={'sites':{'x':200},'containers':{},'native_services':{'s':'PID=1'}}
        with self.assertRaises(remote.DeploymentError):remote.compare(before,{**before,'native_services':{'s':'PID=2'}})
    def test_certificate_change_stops(self):
        before={'sites':{'cert':'old'},'containers':{}}
        with self.assertRaises(remote.DeploymentError):remote.compare(before,{**before,'sites':{'cert':'new'}})
    def test_nginx_same_inode_write(self):
        with tempfile.TemporaryDirectory() as d:
            path=Path(d)/'nginx.conf';path.write_bytes(b'original');inode=path.stat().st_ino
            ingress.inode_write(path,b'new')
            self.assertEqual(path.read_bytes(),b'new');self.assertEqual(path.stat().st_ino,inode)
    def test_nginx_failed_test_rolls_back_before_reload(self):
        with tempfile.TemporaryDirectory() as d:
            base=Path(d);nginx=base/'nginx.conf';nginx.write_text('http {\n}\n');original=nginx.read_bytes();inode=nginx.stat().st_ino
            fragment=base/'include/api.conf';stage=base/'stage';stage.mkdir()
            commands=[]
            def command(argv):
                commands.append(argv)
                if len(commands)==1:raise remote.DeploymentError('nginx -t injected failure')
            with patch.object(ingress,'FRAGMENT',fragment),patch.object(ingress.remote,'NGINX',nginx),patch.object(ingress.remote,'snapshot',return_value={}),patch.object(ingress.remote,'run',side_effect=command):
                with self.assertRaises(Exception):ingress.nginx_transaction('server {}',stage)
            self.assertEqual(nginx.read_bytes(),original);self.assertEqual(nginx.stat().st_ino,inode)
            self.assertFalse(fragment.exists());self.assertEqual([x[-1] for x in commands],['-t','-t'])
    def test_upgrade_stops_writer_before_backup_and_restores_on_failure(self):
        import hashlib
        with tempfile.TemporaryDirectory() as d:
            base=Path(d);root=base/'root';(root/'releases/old').mkdir(parents=True)
            (root/'current').symlink_to('releases/old')
            stage=base/'stage';(stage/'migrations').mkdir(parents=True)
            (stage/'km3-server').write_bytes(b'binary');(stage/'migrations/0001_init.sql').write_text('SELECT 1;')
            files={'km3-server':hashlib.sha256(b'binary').hexdigest(),'migrations/0001_init.sql':hashlib.sha256(b'SELECT 1;').hexdigest()}
            (stage/'manifest.json').write_text(json.dumps({'sha256':files,'environment':'test'}))
            config=base/'config';config.mkdir();(config/'config.json').write_text(json.dumps({'server':{'environment':'test'}}))
            calls=[]
            def command(argv,**kwargs):
                calls.append(argv)
                if '--migrate-only' in argv:raise remote.DeploymentError('injected migration failure')
                return subprocess.CompletedProcess(argv,0,'', '')
            with patch.object(remote,'ROOT',root),patch.object(remote,'CONFIG',config),patch.object(remote,'snapshot',return_value={}),patch.object(remote,'memory_gate'),patch.object(remote,'run',side_effect=command),patch.object(remote,'ready'):
                with self.assertRaisesRegex(remote.DeploymentError,'injected'):remote.deploy(stage,'172.17.0.1',18080,'new','test')
            stopped=next(i for i,a in enumerate(calls) if a==['systemctl','stop','km3-server.service'])
            dumped=next(i for i,a in enumerate(calls) if 'pg_dump' in a)
            migrated=next(i for i,a in enumerate(calls) if '--migrate-only' in a)
            restored=next(i for i,a in enumerate(calls) if 'pg_restore' in a)
            self.assertLess(stopped,dumped);self.assertLess(dumped,migrated);self.assertLess(migrated,restored)
            self.assertEqual((root/'current').readlink(),Path('releases/old'))
    def test_https_failed_gate_rolls_back_loaded_config(self):
        with tempfile.TemporaryDirectory() as d:
            base=Path(d);nginx=base/'nginx.conf';nginx.write_text('http {\n}\n');original=nginx.read_bytes()
            fragment=base/'include/api.conf';fragment.parent.mkdir();fragment.write_text('old api')
            stage=base/'stage';stage.mkdir();commands=[]
            with patch.object(ingress,'FRAGMENT',fragment),patch.object(ingress.remote,'NGINX',nginx),patch.object(ingress.remote,'snapshot',return_value={}),patch.object(ingress.remote,'run',side_effect=lambda a:commands.append(a)),patch.object(ingress,'api_gate',side_effect=RuntimeError('injected API failure')):
                with self.assertRaisesRegex(RuntimeError,'API'):ingress.nginx_transaction('new api',stage,https=True)
            self.assertEqual(nginx.read_bytes(),original);self.assertEqual(fragment.read_text(),'old api')
            self.assertEqual([x[-1] for x in commands],['-t','reload','-t','reload'])
    def test_existing_km3_identity_rejected_before_remote_commands(self):
        with patch.object(remote.pwd,'getpwnam',return_value=object()),patch.object(remote,'run') as command:
            with self.assertRaisesRegex(remote.DeploymentError,'ownership review'):remote.preflight('172.17.0.1',18080,fresh_provision=True)
            command.assert_not_called()
    def test_rollback_link_failure_still_restores_enabled_state(self):
        with tempfile.TemporaryDirectory() as d,patch.object(remote,'ROOT',Path(d)),patch.object(remote,'run') as command:
            (Path(d)/'.rollback-current').write_text('conflict')
            errors=remote.rollback_release('releases/old',True,False)
            self.assertTrue(errors)
            self.assertIn(['systemctl','disable','km3-server.service'],[x.args[0] for x in command.call_args_list])
    def test_failed_database_restore_does_not_skip_link_and_unit_restore(self):
        import hashlib
        with tempfile.TemporaryDirectory() as d:
            base=Path(d);root=base/'root';(root/'releases/old').mkdir(parents=True);(root/'current').symlink_to('releases/old')
            stage=base/'stage';(stage/'migrations').mkdir(parents=True)
            (stage/'km3-server').write_bytes(b'binary');(stage/'migrations/0001_init.sql').write_text('SELECT 1;')
            files={n:hashlib.sha256((stage/n).read_bytes()).hexdigest() for n in ['km3-server','migrations/0001_init.sql']}
            (stage/'manifest.json').write_text(json.dumps({'sha256':files,'environment':'test'}))
            config=base/'config';config.mkdir();(config/'config.json').write_text(json.dumps({'server':{'environment':'test'}}))
            calls=[]
            def command(argv,**kwargs):
                calls.append(argv)
                if '--migrate-only' in argv or 'pg_restore' in argv:raise remote.DeploymentError('injected failure')
                return subprocess.CompletedProcess(argv,0,'','')
            with patch.object(remote,'ROOT',root),patch.object(remote,'CONFIG',config),patch.object(remote,'snapshot',return_value={}),patch.object(remote,'memory_gate'),patch.object(remote,'run',side_effect=command):
                with self.assertRaisesRegex(remote.DeploymentError,'ROLLBACK PARTIAL'):remote.deploy(stage,'172.17.0.1',18080,'new','test')
            self.assertEqual((root/'current').readlink(),Path('releases/old'))
            self.assertIn(['systemctl','enable','km3-server.service'],calls)
            self.assertNotIn(['systemctl','start','km3-server.service'],calls)
    def test_provision_preflight_failure_performs_no_rollback_writes(self):
        with patch.object(remote,'preflight',side_effect=remote.DeploymentError('unrelated pending package')),patch.object(remote,'run') as command:
            with self.assertRaisesRegex(remote.DeploymentError,'pending'):remote.provision(Path('/unused'),'172.17.0.1',18080,'test')
            command.assert_not_called()
    def test_source_only_failure_removes_only_new_metadata_no_packages(self):
        with tempfile.TemporaryDirectory() as d:
            base=Path(d);stage=base/'stage';stage.mkdir()
            source=base/'etc/apt/sources.list.d/km3-pgdg.sources'
            def mapped_path(value):return base/str(value).lstrip('/')
            def failed_inner(*args):
                source.parent.mkdir(parents=True);source.write_text('new source')
                raise remote.DeploymentError('source phase failed')
            with patch.object(remote,'ROOT',base/'opt'),patch.object(remote,'CONFIG',base/'config'),patch.object(remote,'DATA',base/'data'),patch.object(remote,'Path',side_effect=mapped_path),patch.object(remote,'preflight',return_value={}),patch.object(remote,'provision_inner',side_effect=failed_inner),patch.object(remote,'run') as command:
                with self.assertRaisesRegex(remote.DeploymentError,'source phase'):remote.provision(stage,'172.17.0.1',18080,'test')
            command.assert_not_called();self.assertFalse(source.exists())
    def test_certbot_cli_failure_removes_only_owned_daemon_container(self):
        from types import SimpleNamespace
        token='ab'*16;identity='c'*64;alive={'value':False};calls=[]
        with tempfile.TemporaryDirectory() as d:
            stage=Path(d)
            def command(argv,**kwargs):
                calls.append(argv)
                if argv[:2]==['docker','run']:
                    alive['value']=True
                    Path(argv[argv.index('--cidfile')+1]).write_text(identity)
                    raise remote.DeploymentError('injected killed Docker CLI')
                if argv[:2]==['docker','inspect']:
                    if not alive['value']:return subprocess.CompletedProcess(argv,1,'','Error: No such object: '+argv[-1])
                    state={'Id':identity,'Name':'/km3-server-acme-'+token,'Labels':{'km3.server.acme.run':token}}
                    return subprocess.CompletedProcess(argv,0,json.dumps(state),'')
                if argv[:3]==['docker','rm','--force']:
                    self.assertEqual(argv[-1],identity);alive['value']=False
                    return subprocess.CompletedProcess(argv,0,identity,'')
                self.fail('unexpected command '+repr(argv))
            with patch.object(ingress.secrets,'token_hex',return_value=token),patch.object(ingress.remote,'run',side_effect=command):
                with self.assertRaises(remote.DeploymentError):ingress.run_acme_command(SimpleNamespace(DOCKER='docker'),['docker','run','--rm','--memory=256m','image'],None,stage)
            self.assertFalse(alive['value'])
            self.assertTrue(any(a[:3]==['docker','rm','--force'] for a in calls))
    def test_lowercase_docker_absence_allows_start_and_final_cleanup(self):
        from types import SimpleNamespace
        calls=[]
        def command(argv,**kwargs):
            calls.append(argv)
            if argv[:2]==['docker','inspect']:return subprocess.CompletedProcess(argv,1,'','error: no such object: '+argv[-1])
            if argv[:2]==['docker','run']:return subprocess.CompletedProcess(argv,0,b'completed',b'')
            self.fail('unexpected command '+repr(argv))
        with tempfile.TemporaryDirectory() as d,patch.object(ingress.remote,'run',side_effect=command):
            self.assertEqual(ingress.run_acme_command(SimpleNamespace(DOCKER='docker'),['docker','run','--rm','--memory=256m','image'],None,Path(d)),b'completed')
        self.assertEqual(sum(c[:2]==['docker','run'] for c in calls),1)
        self.assertEqual(sum(c[:2]==['docker','inspect'] for c in calls),2)
    def test_daemon_socket_failure_does_not_establish_container_absence(self):
        from types import SimpleNamespace
        message='Cannot connect to Docker daemon unix:///var/run/docker.sock: no such file or directory'
        with tempfile.TemporaryDirectory() as d,patch.object(ingress.remote,'run',return_value=subprocess.CompletedProcess([],1,'',message)) as command:
            with self.assertRaisesRegex(RuntimeError,'absence not established'):ingress.run_acme_command(SimpleNamespace(DOCKER='docker'),['docker','run','--rm','image'],None,Path(d))
            self.assertEqual(command.call_count,1)
    def test_absence_requires_exact_current_random_name(self):
        p=subprocess.CompletedProcess([],1,'','error: no such object: km3-server-acme-other')
        self.assertFalse(ingress.docker_object_absent(p,'km3-server-acme-current'))
        p=subprocess.CompletedProcess([],1,'','Error response from daemon: No such container: km3-server-acme-current\n')
        self.assertTrue(ingress.docker_object_absent(p,'km3-server-acme-current'))
    def test_acme_cleanup_refuses_unowned_container(self):
        state={'Id':'c'*64,'Name':'/km3-server-acme-token','Labels':{'km3.server.acme.run':'other'}}
        with patch.object(ingress.remote,'run',return_value=subprocess.CompletedProcess([],0,json.dumps(state),'')) as command:
            with self.assertRaisesRegex(RuntimeError,'ownership mismatch'):ingress.cleanup_acme_container('km3-server-acme-token','token',Path('/missing-cid'))
            self.assertEqual(command.call_count,1)
    def test_memory_dip_terminates_own_process_group(self):
        with patch.object(remote,'RESOURCE_CHECKS',True),patch.object(remote,'memory_available',side_effect=[400*1024,299*1024]):
            with self.assertRaisesRegex(remote.DeploymentError,'process group terminated'):
                remote.run(['python3','-c','import time; time.sleep(10)'])
    def test_https_gate_checks_both_protocols_and_readiness(self):
        results=[{'status':200},{'status':200},{'status':200},{'status':426}]
        with patch.object(ingress,'api_request',side_effect=results) as request:
            ingress.api_gate()
            self.assertEqual([c.args[0] for c in request.call_args_list],['/api/v1/healthz','/api/v1/readyz','/readyz','/api/v1/healthz'])
    def test_https_gate_rejects_old_tls_success(self):
        with patch.object(ingress,'api_request',side_effect=[{'status':200},{'status':200},{'status':200},{'status':200}]):
            with self.assertRaisesRegex(RuntimeError,'TLS1.2'):ingress.api_gate()
    def test_vhost_exact_domain_and_upgrade(self):
        text=ingress.vhost('172.17.0.1',18080,True)
        self.assertEqual(text.count('server_name api.example.invalid;'),2)
        self.assertIn('proxy_pass http://172.17.0.1:18080;',text)
        self.assertIn('ssl_protocols TLSv1.3;',text);self.assertIn('return 426;',text)
        self.assertIn('proxy_set_header Upgrade $http_upgrade;',text)
        self.assertNotIn('default_server',text)
    def test_cli_bad_version_rejected_before_ssh(self):
        p=subprocess.run(['python3',str(ROOT/'tools/server_deploy.py'),'deploy','--host','192.0.2.10','--site',str(ROOT/'tools/server-maintenance-site.example.json'),'--listen','172.17.0.1','--port','18080','--environment','test','--version','../escape'],capture_output=True,text=True)
        self.assertEqual(p.returncode,2);self.assertNotIn('ARGV ssh',p.stdout)
    def test_cli_default_apply_is_false(self):
        text=(ROOT/'tools/server_deploy.py').read_text()
        self.assertIn("parser.add_argument('--apply',action='store_true')",text)
        self.assertIn('if not args.apply:',text)
    def test_systemd_native_user_and_persistent_root(self):
        text=(ROOT/'server/deploy/systemd/km3-server.service').read_text()
        self.assertIn('User=km3\n',text);self.assertIn('ProtectSystem=strict',text)
        self.assertIn('ReadWritePaths=/var/lib/km3-server',text);self.assertNotIn('/data',text)
        self.assertIn('--migrations-dir /opt/km3-server/current/migrations',text)

class SiteConfigurationTests(unittest.TestCase):
    def test_missing_configuration_refuses_before_network_or_commands(self):
        with patch.object(remote, 'SITE', None), patch.object(remote, 'memory_gate') as budget, \
             patch.object(remote, 'site_probe') as probe, patch.object(remote, 'run') as command:
            with self.assertRaisesRegex(remote.DeploymentError, 'configuration required'):
                remote.snapshot()
        budget.assert_not_called(); probe.assert_not_called(); command.assert_not_called()

    def test_site_schema_rejects_missing_fields_and_private_fields_without_effects(self):
        for value in ({}, {**SITE, 'password': 'PUBLIC_SENTINEL'},
                      {**SITE, 'api_domain': 'bad;example.invalid'},
                      {**SITE, 'monitored_sites': {}},
                      {**SITE, 'expected_public_ipv4': '127.0.0.1'},
                      {**SITE, 'authoritative_nameservers': []}):
            with self.subTest(value=value), patch.object(remote, 'run') as command:
                with self.assertRaises(remote.DeploymentError): remote.configure_site(value)
                command.assert_not_called()

    def test_explicit_site_changes_exact_domain_and_dns_expectation(self):
        site = {**SITE, 'api_domain': 'alternate.example.invalid', 'expected_public_ipv4': '192.0.2.20'}
        ingress.configure_site(site)
        try:
            text = ingress.vhost('172.17.0.1', 18080, True)
            self.assertEqual(text.count('server_name alternate.example.invalid;'), 2)
            self.assertEqual(ingress.CERTROOT, Path('/root/rtmp/certs/alternate.example.invalid'))
            self.assertEqual(ingress.remote.require_site()['expected_public_ipv4'], '192.0.2.20')
        finally: ingress.configure_site(SITE)

    def test_ingress_dry_run_zero_network_and_zero_writes(self):
        argv = ['server_ingress.py', 'https', '--site', str(ROOT/'tools/server-maintenance-site.example.json'),
                '--stage', '/uncreated-public-stage', '--listen', '172.17.0.1', '--port', '18080']
        with patch.object(sys, 'argv', argv), patch.object(ingress.remote, 'snapshot') as snapshot, \
             patch.object(ingress.remote, 'run') as command, patch.object(ingress, 'nginx_transaction') as transaction, \
             contextlib.redirect_stdout(io.StringIO()) as output:
            ingress.main()
        self.assertIn('DRY RUN', output.getvalue())
        snapshot.assert_not_called(); command.assert_not_called(); transaction.assert_not_called()

    def test_missing_site_cli_refuses_zero_network(self):
        for module, argv in ((remote, ['server_deploy_remote.py', 'deploy', '--listen', '172.17.0.1', '--port', '18080', '--environment', 'test']),
                             (ingress, ['server_ingress.py', 'https', '--stage', '/uncreated', '--listen', '172.17.0.1', '--port', '18080'])):
            with self.subTest(module=module.__name__), patch.object(sys, 'argv', argv), \
                 patch.object(module, 'snapshot' if module is remote else 'nginx_transaction') as action, \
                 contextlib.redirect_stderr(io.StringIO()):
                with self.assertRaises(SystemExit) as rejected: module.main()
                self.assertEqual(rejected.exception.code, 2)
                action.assert_not_called()

    def test_host_deploy_cli_propagates_public_site_to_readonly_preflight(self):
        host = load('server_deploy')
        argv = ['server_deploy.py', 'deploy', '--host', '192.0.2.10', '--listen', '172.17.0.1',
                '--port', '18080', '--environment', 'test', '--version', 'public-v1',
                '--site', str(ROOT/'tools/server-maintenance-site.example.json')]
        with patch.object(sys, 'argv', argv), patch.object(host, 'run', return_value='') as command, \
             contextlib.redirect_stdout(io.StringIO()): host.main()
        self.assertEqual(command.call_count, 1)
        args = command.call_args.args[0]
        self.assertEqual(args[0], 'ssh')
        self.assertIn('preflight', args[-1]); self.assertIn('--site-json', args[-1])
        self.assertIn('api.example.invalid', args[-1]); self.assertNotIn('--apply', args[-1])

    def test_public_key_provision_requires_explicit_host_before_key_or_ssh(self):
        provision = load('provision_user_key')
        with patch.object(sys, 'argv', ['provision_user_key.py', '--public-key', '/unread-key']), \
             patch.object(provision, 'public_entry') as key, patch.object(provision.subprocess, 'run') as command, \
             contextlib.redirect_stderr(io.StringIO()):
            with self.assertRaises(SystemExit) as rejected: provision.main()
        self.assertEqual(rejected.exception.code, 2)
        key.assert_not_called(); command.assert_not_called()

    def test_public_key_apply_still_requires_manual_exact_fingerprint(self):
        provision=load('provision_user_key')
        args=['provision_user_key.py','--host','192.0.2.10','--public-key','/public-fixture.der',
              '--apply','--confirm-fingerprint','b'*64]
        with patch.object(sys,'argv',args), patch.object(provision,'public_entry',return_value={'key_id':'a'*64}), \
             patch.object(provision.subprocess,'run') as command, contextlib.redirect_stderr(io.StringIO()):
            with self.assertRaisesRegex(ValueError, 'confirm-fingerprint'): provision.main()
        command.assert_not_called()

    def test_dns_a_record_must_match_explicit_site_exactly(self):
        import struct
        ingress.configure_site(SITE)
        class Socket:
            def __init__(self, address):self.address=address
            def __enter__(self):return self
            def __exit__(self,*args):pass
            def settimeout(self,value):pass
            def sendto(self,query,endpoint):self.query=query
            def recvfrom(self,length):
                token=struct.unpack('!H',self.query[:2])[0]
                packet=struct.pack('!HHHHHH',token,0x8400,1,1,0,0)+self.query[12:]
                packet+=b'\xc0\x0c'+struct.pack('!HHIH',1,1,60,4)+bytes(map(int,self.address.split('.')))
                return packet,('192.0.2.53',53)
        for address,accepted in [('192.0.2.10',True),('192.0.2.11',False)]:
            with self.subTest(address=address), patch.object(ingress.socket,'socket',return_value=Socket(address)), \
                 patch.object(ingress.socket,'gethostbyname',return_value='192.0.2.53'), \
                 contextlib.redirect_stdout(io.StringIO()):
                if accepted:ingress.authoritative_a('ns1.example.invalid')
                else:
                    with self.assertRaisesRegex(RuntimeError,'A mismatch'):ingress.authoritative_a('ns1.example.invalid')

    def test_reset_requires_site_before_build_manifest_or_plan_writes(self):
        spec=importlib.util.spec_from_file_location('reset_host_site', ROOT/'tools/testing/admin-password-reset/admin_password_reset.py')
        reset=importlib.util.module_from_spec(spec);spec.loader.exec_module(reset)
        with patch.object(reset, 'sources_match') as sources, patch.object(reset, 'command') as command:
            with self.assertRaises(ValueError):
                reset.make_plan(argparse.Namespace(site=None, binary='/unread-binary'))
        sources.assert_not_called(); command.assert_not_called()
        with patch.object(sys, 'argv', ['admin_password_reset.py']), patch.object(reset, 'command') as command, \
             contextlib.redirect_stderr(io.StringIO()):
            self.assertEqual(reset.main(), 2)
        command.assert_not_called()

    def test_reset_external_site_and_source_freeze_without_real_binary_or_ssh(self):
        spec=importlib.util.spec_from_file_location('reset_host_plan', ROOT/'tools/testing/admin-password-reset/admin_password_reset.py')
        reset=importlib.util.module_from_spec(spec);spec.loader.exec_module(reset)
        with tempfile.TemporaryDirectory() as directory:
            base=Path(directory);binary=base/'km3-admin-password-reset';binary.write_bytes(b'public fixture')
            manifest=base/'build-source-manifest.txt';manifest.write_text('')
            site=base/'site.json';site.write_text((ROOT/'tools/testing/admin-password-reset/tests/site.fixture.json').read_text())
            output=base/'plan'
            args=argparse.Namespace(site=str(site),binary=str(binary),output=str(output),rollback_plan=None)
            with patch.object(reset, 'command', return_value=subprocess.CompletedProcess([],0,reset.sha(manifest),'public')) as command, \
                 contextlib.redirect_stdout(io.StringIO()):reset.make_plan(args)
            self.assertEqual(command.call_args.args[0], [str(binary), '--build-info'])
            plan=json.loads((output/'plan.json').read_text())
            self.assertEqual(plan['site_config_sha256'],reset.sha(site))
            self.assertEqual(plan['site']['ssh_target'],'root@192.0.2.10')
            self.assertIn('site.example.json',plan['tool_source_sha256'])
            self.assertNotIn('site.json',plan['tool_source_sha256'])
            self.assertFalse((ROOT/'tools/testing/admin-password-reset/site.json').exists())

if __name__=='__main__':unittest.main()
