#!/usr/bin/env python3
"""Reviewed KM3-only native deployment operations; default read-only."""
import argparse
import hashlib
import ipaddress
import pwd
import grp
import json
import os
from pathlib import Path
import re
import shutil
import socket
import signal
import ssl
import subprocess
import time
import urllib.request

ROOT = Path('/opt/km3-server')
CONFIG = Path('/etc/km3-server')
DATA = Path('/var/lib/km3-server')
NGINX = Path('/root/rtmp/nginx.conf')
# Public site parameters are supplied explicitly; never infer an installed site.
SITE = None
DOMAIN = None
DOMAINS = {}
PG_KEY = 'B97B0AFCAA1A47F044F244A07FCC7D46ACCC4CF8'

class DeploymentError(RuntimeError):
    pass


RESOURCE_CHECKS = False


def configure_site(value):
    """Validate public deployment metadata before any network or mutation."""
    global SITE, DOMAIN, DOMAINS
    keys = {'api_domain', 'monitored_sites', 'expected_public_ipv4', 'authoritative_nameservers'}
    if not isinstance(value, dict) or set(value) != keys:
        raise DeploymentError('site requires exactly public fields: ' + ', '.join(sorted(keys)))
    def domain(name):
        if not isinstance(name, str) or len(name) > 253 or not re.fullmatch(
                r'(?:[a-z0-9](?:[a-z0-9-]{0,61}[a-z0-9])?\.)+[a-z][a-z0-9-]{0,62}', name):
            raise DeploymentError('invalid site domain')
    domain(value['api_domain'])
    sites = value['monitored_sites']
    if not isinstance(sites, dict) or not sites or value['api_domain'] in sites:
        raise DeploymentError('nonempty independent baseline sites required')
    for name, status in sites.items():
        domain(name)
        if type(status) is not int or not 100 <= status <= 599:
            raise DeploymentError('invalid monitored site HTTP status')
    try:
        ip = ipaddress.IPv4Address(value['expected_public_ipv4'])
    except (ValueError, TypeError):
        raise DeploymentError('invalid expected public IPv4') from None
    if ip.is_unspecified or ip.is_loopback or ip.is_multicast or ip.is_link_local:
        raise DeploymentError('invalid expected public IPv4')
    nameservers = value['authoritative_nameservers']
    if not isinstance(nameservers, list) or not nameservers or len(set(nameservers)) != len(nameservers):
        raise DeploymentError('explicit authoritative nameservers required')
    for name in nameservers: domain(name)
    # Copy through JSON so callers cannot mutate accepted configuration afterwards.
    SITE = json.loads(json.dumps(value))
    DOMAIN, DOMAINS = SITE['api_domain'], SITE['monitored_sites']
    return SITE


def require_site():
    if SITE is None:
        raise DeploymentError('explicit public site configuration required (--site/--site-json)')
    return SITE


def memory_available():
    return int(re.search(r'^MemAvailable:\s+(\d+)', Path('/proc/meminfo').read_text(), re.M)[1])


def run(argv, *, data=None, check=True, timeout=120, env=None, text=True, private=False, stdout_file=None, stdin_file=None):
    if RESOURCE_CHECKS: memory_gate()
    started=time.monotonic()
    process=subprocess.Popen(argv, stdin=stdin_file if stdin_file is not None else (subprocess.PIPE if data is not None else None),
        stdout=stdout_file if stdout_file is not None else subprocess.PIPE,stderr=subprocess.PIPE,
        text=text,env=env,start_new_session=True)
    first=True;budget_failure=False;timed_out=False;last_sample=0
    while True:
        try:
            stdout,stderr=process.communicate(input=data if first else None,timeout=0.25)
            break
        except subprocess.TimeoutExpired:
            first=False
            now=time.monotonic()
            if RESOURCE_CHECKS and now-last_sample >= 0.5:
                available=memory_available();last_sample=now
                print(json.dumps({'memory_watch_kB':available,'child_pid':process.pid}),flush=True)
                budget_failure=available < 300*1024
            timed_out=now-started > timeout
            if budget_failure or timed_out:
                os.killpg(process.pid,signal.SIGTERM)
                try: stdout,stderr=process.communicate(timeout=2)
                except subprocess.TimeoutExpired:
                    os.killpg(process.pid,signal.SIGKILL);stdout,stderr=process.communicate()
                break
    result=subprocess.CompletedProcess(argv,process.returncode,stdout or ('' if text else b''),stderr or ('' if text else b''))
    record={'argv':[str(x) for x in argv] if not private else [Path(argv[0]).name,'<private arguments redacted>'],
            'rc':result.returncode,'stdout':result.stdout if text and not private else '<private/binary output redacted>',
            'stderr':result.stderr if text and not private else '<private/binary output redacted>'}
    print(json.dumps(record),flush=True)
    if budget_failure: raise DeploymentError('STOP: MemAvailable below 300MiB; child process group terminated')
    if timed_out: raise DeploymentError('command timeout: '+argv[0])
    if check and result.returncode: raise DeploymentError('command failed: '+argv[0])
    if RESOURCE_CHECKS: memory_gate()
    return result


def sha(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def memory_gate():
    available = memory_available()
    print(json.dumps({'MemAvailable_kB': available}), flush=True)
    if available < 300 * 1024:
        raise DeploymentError('STOP: MemAvailable below 300MiB')
    if shutil.disk_usage('/').free < 1024 ** 3:
        raise DeploymentError('STOP: less than 1GiB root disk available')


def site_probe(domain):
    # Connect to host loopback while retaining real SNI/Host and certificate verification.
    context = ssl.create_default_context()
    with socket.create_connection(('127.0.0.1', 443), timeout=10) as raw:
        with context.wrap_socket(raw, server_hostname=domain) as stream:
            certificate = hashlib.sha256(stream.getpeercert(binary_form=True)).hexdigest()
            stream.sendall(('GET / HTTP/1.1\r\nHost: '+domain+'\r\nConnection: close\r\n\r\n').encode())
            data = b''
            while b'\r\n\r\n' not in data:
                part = stream.recv(4096)
                if not part: break
                data += part
            headers = data.split(b'\r\n\r\n')[0].decode('latin1')
            lines = headers.split('\r\n')
            return {'status': int(lines[0].split()[1]), 'certificate_sha256': certificate,
                    'location': next((x.split(':',1)[1].strip() for x in lines if x.lower().startswith('location:')), None), 'tls': stream.version()}


def snapshot():
    require_site()
    memory_gate()
    sites = {domain: site_probe(domain) for domain in DOMAINS}
    for domain in DOMAINS:
        expected = DOMAINS[domain]
        if sites[domain]['status'] != expected:
            raise DeploymentError('STOP: existing site status baseline mismatch ' + domain)
    names = run(['docker','ps','--format','{{.Names}}']).stdout.splitlines()
    containers = [json.loads(line) for line in run(['docker','inspect','--format','{"Name":{{json .Name}},"Id":{{json .Id}},"State":{"StartedAt":{{json .State.StartedAt}},"Running":{{json .State.Running}}},"RestartCount":{{.RestartCount}}}',*names]).stdout.splitlines()]
    state = {'sites': sites, 'containers': {c['Name']: {'id': c['Id'], 'started': c['State']['StartedAt'], 'running': c['State']['Running'], 'restart_count': c['RestartCount']} for c in containers},
             'native_services': {name:run(['systemctl','show',name,'--property=ActiveState,SubState,MainPID,ExecMainStartTimestampMonotonic,NRestarts']).stdout for name in ['km2-server-dev.service','km2-server-staging.service','km2-server-prod.service']},
             'nginx_sha256': sha(NGINX), 'nginx_inode': NGINX.stat().st_ino}
    # Only the filtered state is persisted. Docker inspect itself can contain env secrets.
    print(json.dumps({'snapshot': state}), flush=True)
    return state


def compare(before, after):
    if before['sites'] != after['sites'] or before['containers'] != after['containers'] or before.get('native_services') != after.get('native_services'):
        raise DeploymentError('STOP: existing site/container state changed')


def preflight(address, port, *, fresh_provision=False):
    if fresh_provision:
        for lookup in [pwd.getpwnam,grp.getgrnam]:
            try: lookup("km3")
            except KeyError: pass
            else: raise DeploymentError("km3 user/group already exists; ownership review required")
    ip = ipaddress.ip_address(address)
    if ip.is_unspecified or ip.is_loopback or ip.is_multicast or not ip.is_private:
        raise DeploymentError('listen must be a private Docker bridge address')
    network = json.loads(run(['docker','network','inspect','bridge']).stdout)[0]
    if address not in [x['Gateway'] for x in network['IPAM']['Config']]:
        raise DeploymentError('listen must match inspected Docker bridge gateway')
    run(['ss','-lntp'])
    with socket.socket() as probe:
        probe.bind((address, port))
    if Path('/etc/postgresql').exists() and not Path('/etc/postgresql/16/main').exists():
        raise DeploymentError('unexpected existing PostgreSQL installation')
    audit=run(['dpkg','--audit'])
    if audit.stdout.strip(): raise DeploymentError('dpkg has pending state; refuse package changes')
    state = snapshot()
    run(['docker','exec','rtmp-server','nginx','-t'])
    return state


def write_new(path, text, mode=0o644):
    path = Path(path)
    if path.exists() or path.is_symlink():
        raise DeploymentError('refuse overwrite: ' + str(path))
    with path.open('x') as stream:
        stream.write(text)
        stream.flush()
        os.fsync(stream.fileno())
    os.chmod(path, mode)


def package_changes(text):
    if re.search(r'^Remv ', text, re.M):
        raise DeploymentError('package removals forbidden')
    changes = re.findall(r'^Inst (\S+)(?: \[([^\]]+)\])? \((\S+)', text, re.M)
    for name, old, version in changes:
        if old and name != 'libpq5':
            raise DeploymentError('unreviewed existing package upgrade: ' + name)
        if name == 'libpq5' and not version.startswith('16.'):
            raise DeploymentError('libpq must remain major 16')
    return changes


def provision_inner(stage, address, port, environment, before):
    # Fully fresh installation only. Existing production state requires separate review.
    for path in [ROOT, CONFIG, DATA, Path('/etc/postgresql/16/main')]:
        if path.exists(): raise DeploymentError('provision requires new path: ' + str(path))
    backup = stage / 'backup'
    backup.mkdir(mode=0o700)
    (backup/'baseline.json').write_text(json.dumps(before, indent=2))
    # Key is validated locally and remotely; source uses only PGDG main + 16.
    key = stage/'pgdg.asc'
    keyhome=stage/'gpg';keyhome.mkdir(mode=0o700)
    keyinfo = run(['gpg','--homedir',str(keyhome),'--batch','--show-keys','--with-colons',str(key)]).stdout
    if not re.search(r'^fpr:::::::::'+PG_KEY+':', keyinfo, re.M):
        raise DeploymentError('PGDG signing key fingerprint mismatch')
    source = Path('/etc/apt/sources.list.d/km3-pgdg.sources')
    preferences = Path('/etc/apt/preferences.d/km3-pgdg16')
    keydest = Path('/usr/share/keyrings/km3-pgdg.asc')
    write_new(keydest, key.read_text())
    write_new(source, 'Types: deb\nURIs: https://apt.postgresql.org/pub/repos/apt\nSuites: jammy-pgdg\nComponents: main 16\nArchitectures: amd64\nSigned-By: '+str(keydest)+'\n')
    write_new(preferences, 'Package: libpq5\nPin: version 16.*\nPin-Priority: 1001\n')
    memory_gate()
    packages = sorted(str(x) for x in (stage/'packages').glob('*.deb'))
    if not packages: raise DeploymentError('verified offline package bundle required')
    simulation = run(['apt-get','-s','--no-remove','--no-install-recommends','install',*packages]).stdout
    changes = package_changes(simulation)
    approved = json.loads((stage/'package-plan.json').read_text())
    if [list(x) for x in changes] != approved:
        raise DeploymentError('package plan differs from reviewed manifest')
    policy = Path('/usr/sbin/policy-rc.d')
    old_policy = policy.read_bytes() if policy.exists() else None
    old_mode = policy.stat().st_mode & 0o777 if policy.exists() else None
    if policy.is_symlink(): raise DeploymentError('policy-rc.d symlink requires review')
    # Avoid package postinst starts/restarts of any service, including needrestart.
    policy.write_text('#!/bin/sh\nexit 101\n');policy.chmod(0o755)
    env = dict(os.environ, DEBIAN_FRONTEND='noninteractive', NEEDRESTART_MODE='l')
    try:
        run(['apt-get','--yes','--no-remove','--no-install-recommends','--no-download','-o','Dir::Cache::archives='+str(stage/'packages'),'-o','DPkg::Pre-Invoke::=/usr/bin/touch '+str(stage/'packages-started'),'install',*packages], env=env, timeout=600)
    finally:
        if old_policy is None: policy.unlink()
        else: policy.write_bytes(old_policy);policy.chmod(old_mode)
    memory_gate()
    # Postinst may create a stopped default cluster; tune before its first start.
    pg = Path('/etc/postgresql/16/main')
    if not pg.exists(): run(['pg_createcluster','16','main','--start-conf=manual'])
    write_new(pg/'conf.d/km3-budget.conf', "listen_addresses = ''\nshared_buffers = 64MB\neffective_cache_size = 256MB\nwork_mem = 2MB\nmaintenance_work_mem = 32MB\nmax_connections = 24\nmax_worker_processes = 2\nmax_parallel_workers = 0\nmax_parallel_workers_per_gather = 0\nwal_buffers = 4MB\nmin_wal_size = 80MB\nmax_wal_size = 256MB\nlogging_collector = off\n")
    run(['useradd','--system','--user-group','--home-dir',str(DATA),'--shell','/usr/sbin/nologin','km3'])
    for path, mode in [(ROOT,0o755),(ROOT/'releases',0o755),(CONFIG,0o750),(DATA,0o700)]:
        path.mkdir(mode=mode);path.chmod(mode)
    shutil.chown(CONFIG, group='km3');shutil.chown(DATA,user='km3',group='km3')
    config = {'server': {'listen': address, 'port': port, 'environment': environment, 'worker_threads': 4},
              'database': {'postgres': {'host':'/var/run/postgresql','user':'km3','dbname':'km3','max_connections':8}},
              'storage': {'data_root':str(DATA),'migrations_path':str(ROOT/'current/migrations')},
              'firmware': {'distribution_root':str(DATA/'firmware')}}
    write_new(CONFIG/'config.json', json.dumps(config, indent=2)+'\n', 0o640)
    shutil.chown(CONFIG/'config.json',group='km3')
    write_new(CONFIG/'server.env','# Local Unix socket peer authentication; no database password.\n',0o600)
    shutil.copyfile(stage/'km3-server.service','/etc/systemd/system/km3-server.service')
    run(['systemctl','daemon-reload'])
    run(['systemctl','start','postgresql@16-main.service'])
    run(['runuser','-u','postgres','--','psql','-X','-v','ON_ERROR_STOP=1','-c',"CREATE ROLE km3 LOGIN NOSUPERUSER NOCREATEDB NOCREATEROLE NOREPLICATION;"])
    run(['runuser','-u','postgres','--','createdb','--owner=km3','km3'])
    run(['runuser','-u','km3','--','psql','-X','-d','km3','-c','SELECT current_user, version();'])
    compare(before, snapshot())


def provision(stage, address, port, environment):
    # Every rejection before the first write must remain a read-only STOP.
    before=preflight(address,port,fresh_provision=True)
    source=Path('/etc/apt/sources.list.d/km3-pgdg.sources')
    preferences=Path('/etc/apt/preferences.d/km3-pgdg16')
    keydest=Path('/usr/share/keyrings/km3-pgdg.asc')
    unit=Path('/etc/systemd/system/km3-server.service')
    for path in [ROOT,CONFIG,DATA,Path('/etc/postgresql/16/main'),source,preferences,keydest,unit,stage/'packages-started']:
        if path.exists() or path.is_symlink():raise DeploymentError('fresh provision path already exists: '+str(path))
    try:
        provision_inner(stage,address,port,environment,before)
    except Exception as original_error:
        global RESOURCE_CHECKS
        RESOURCE_CHECKS=False
        errors=[]
        packages_started=(stage/'packages-started').exists()
        if packages_started:
            for command in [['systemctl','stop','km3-server.service'],['systemctl','disable','km3-server.service'],['systemctl','stop','postgresql@16-main.service'],['systemctl','disable','postgresql@16-main.service']]:
                # The new application unit need not yet exist during package failure.
                rollback_attempt(errors,'stop/disable newly introduced workload',lambda c=command:run(c,check=False))
            rollback=stage/'rollback-packages.sh'
            if rollback.is_file():
                rollback_attempt(errors,'restore reviewed package set',lambda:run(['bash',str(rollback)],timeout=600,env=dict(os.environ,LC_ALL='C',DEBIAN_FRONTEND='noninteractive',NEEDRESTART_MODE='l')))
            else:errors.append('reviewed package rollback script missing')
        if unit.exists():
            rollback_attempt(errors,'remove new application unit',lambda:unit.unlink())
            rollback_attempt(errors,'reload unit metadata',lambda:run(['systemctl','daemon-reload']))
        for path in [source,keydest,preferences]:
            if path.exists():rollback_attempt(errors,'remove new PGDG metadata '+path.name,lambda p=path:p.unlink())
        print(json.dumps({'rollback':'partial' if errors else 'complete','packages_started':packages_started,'failed_steps':errors,'retained':'private stage and new database/data directories'}),flush=True)
        if errors:raise DeploymentError('PROVISION ROLLBACK PARTIAL; STOP') from original_error
        raise


def ready(address, port, seconds=45):
    deadline = time.monotonic()+seconds
    while time.monotonic() < deadline:
        memory_gate()
        try:
            with urllib.request.build_opener(urllib.request.ProxyHandler({})).open(f'http://{address}:{port}/readyz',timeout=2) as response:
                if response.status == 200: return
        except (OSError, ValueError): pass
        time.sleep(1)
    raise DeploymentError('/readyz timeout')


def rollback_attempt(errors, label, action):
    try:
        action();return True
    except Exception as error:
        errors.append(label+': '+type(error).__name__)
        print(json.dumps({'rollback_partial_step':label,'error_type':type(error).__name__}),flush=True)
        return False


def rollback_release(previous, was_active, was_enabled):
    errors=[]
    rollback_attempt(errors,'stop new service',lambda:run(['systemctl','stop','km3-server.service']))
    current=ROOT/'current'
    def restore_link():
        if previous is not None:
            temp=ROOT/'.rollback-current';temp.symlink_to(previous);os.replace(temp,current)
        elif current.is_symlink():current.unlink()
    link_ok=rollback_attempt(errors,'restore current link',restore_link)
    rollback_attempt(errors,'restore enabled state',lambda:run(['systemctl','enable' if was_enabled else 'disable','km3-server.service']))
    if previous and was_active and link_ok:
        rollback_attempt(errors,'restart previous service',lambda:run(['systemctl','start','km3-server.service']))
    return errors


def deploy(stage, address, port, version, environment):
    memory_gate()
    before = snapshot()
    release = ROOT/'releases'/version
    if release.exists() or release.is_symlink(): raise DeploymentError('release already exists')
    manifest = json.loads((stage/'manifest.json').read_text())
    if manifest.get('environment') != environment: raise DeploymentError('manifest environment mismatch')
    effective=json.loads((CONFIG/'config.json').read_text())['server']['environment']
    if effective != environment: raise DeploymentError('deployment environment differs from installed configuration')
    expected={'km3-server'} | {'migrations/'+x.name for x in (stage/'migrations').glob('*.sql')}
    if set(manifest['sha256']) != expected or len(expected)<2: raise DeploymentError('manifest must exactly cover binary and all SQL')
    for name, digest in manifest['sha256'].items():
        if not re.fullmatch(r'(?:km3-server|migrations/[0-9]{4}_[A-Za-z0-9_-]+\.sql)',name):
            raise DeploymentError('invalid manifest path')
        if sha(stage/name) != digest: raise DeploymentError('release hash mismatch')
    ldd = run(['ldd',str(stage/'km3-server')]).stdout
    if any(x in ldd for x in ['not found','libasan','libtsan','libubsan','libpqxx.so']):
        raise DeploymentError('unapproved/missing runtime library')
    current = ROOT/'current'
    previous = os.readlink(current) if current.is_symlink() else None
    if current.exists() and previous is None: raise DeploymentError('current not a symlink')
    if previous and not re.fullmatch(r'releases/[A-Za-z0-9][A-Za-z0-9_.-]{0,79}',previous):
        raise DeploymentError('previous release path invalid')
    was_active = run(['systemctl','is-active','--quiet','km3-server.service'],check=False).returncode == 0
    was_enabled = run(['systemctl','is-enabled','--quiet','km3-server.service'],check=False).returncode == 0
    backup = stage/'release-backup';backup.mkdir(mode=0o700)
    (backup/'state.json').write_text(json.dumps({'previous':previous,'active':was_active,'enabled':was_enabled,'baseline':before},indent=2))
    # Before any release migration, preserve an exact logical DB snapshot for offline recovery.
    dump_argv = ['runuser','-u','km3','--','pg_dump','-Fc','--create','--dbname=km3']
    backup_complete=False
    try:
        if was_active: run(['systemctl','stop','km3-server.service'])
        with (backup/'database.dump').open('xb') as output:
            run(dump_argv,stdout_file=output)
        backup_complete=True
        print(json.dumps({'backup_sha256':sha(backup/'database.dump')}),flush=True)
        release.mkdir(mode=0o755);release.chmod(0o755)
        shutil.copy2(stage/'km3-server',release/'km3-server');(release/'km3-server').chmod(0o755)
        shutil.copytree(stage/'migrations',release/'migrations');shutil.copy2(stage/'manifest.json',release/'manifest.json')
        run(['runuser','-u','km3','--',str(release/'km3-server'),'--config',str(CONFIG/'config.json'),'--migrations-dir',str(release/'migrations'),'--migrate-only'])
        link = ROOT/'.new-current';link.symlink_to('releases/'+version);os.replace(link,current)
        run(['systemctl','enable','km3-server.service'])
        run(['systemctl','restart','km3-server.service'])
        ready(address,port)
        compare(before,snapshot())
    except Exception as original_error:
        global RESOURCE_CHECKS
        RESOURCE_CHECKS=False
        errors=[]
        rollback_attempt(errors,'stop new service',lambda:run(['systemctl','stop','km3-server.service']))
        restored_ok=True
        if backup_complete:
            restore_argv=['runuser','-u','postgres','--','pg_restore','--exit-on-error','--clean','--if-exists','--create','--dbname=postgres']
            def restore_database():
                with (backup/'database.dump').open('rb') as source:run(restore_argv,stdin_file=source)
            restored_ok=rollback_attempt(errors,'restore database',restore_database)
        errors.extend(rollback_release(previous,was_active and restored_ok,was_enabled))
        if previous and was_active and restored_ok:
            rollback_attempt(errors,'verify previous readiness',lambda:ready(address,port))
        if memory_available()<300*1024:
            rollback_attempt(errors,'stop new PostgreSQL on low memory',lambda:run(['systemctl','stop','postgresql@16-main.service']))
        if errors:
            print(json.dumps({'rollback':'partial','failed_steps':errors,'database_restore_ok':restored_ok}),flush=True)
            raise DeploymentError('ROLLBACK PARTIAL; service/link/enable restoration attempted; STOP') from original_error
        print(json.dumps({'rollback':'complete','previous':previous,'enabled':was_enabled}),flush=True)
        raise
    print(json.dumps({'deployed':version,'previous':previous,'binary_sha256':sha(release/'km3-server')}))


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('operation',choices=['preflight','provision','deploy'])
    parser.add_argument('--apply',action='store_true')
    parser.add_argument('--stage',type=Path)
    parser.add_argument('--listen',required=True)
    parser.add_argument('--port',type=int,required=True)
    parser.add_argument('--version')
    parser.add_argument('--environment',choices=['test','demo','prod'],required=True)
    parser.add_argument('--fresh-provision',action='store_true')
    site = parser.add_mutually_exclusive_group(required=True)
    site.add_argument('--site', type=Path, help='external public maintenance site JSON')
    site.add_argument('--site-json', help='public site JSON propagated by host CLI')
    args = parser.parse_args()
    configure_site(json.loads(args.site.read_text() if args.site else args.site_json))
    if not 1024 <= args.port <= 65535: parser.error('port must be 1024..65535')
    if args.version and not re.fullmatch(r'[A-Za-z0-9][A-Za-z0-9_.-]{0,79}',args.version): parser.error('invalid version')
    if not args.apply or args.operation == 'preflight': preflight(args.listen,args.port,fresh_provision=args.fresh_provision or args.operation=='provision');return
    if os.geteuid() != 0: raise DeploymentError('remote root provisioning identity required')
    os.umask(0o077)
    global RESOURCE_CHECKS
    RESOURCE_CHECKS=True
    if not args.stage or not args.stage.is_dir(): raise DeploymentError('stage required')
    if args.operation == 'provision': provision(args.stage,args.listen,args.port,args.environment)
    else: deploy(args.stage,args.listen,args.port,args.version,args.environment)

if __name__ == '__main__':
    try: main()
    except (DeploymentError,OSError,subprocess.SubprocessError) as error:
        print('DEPLOYMENT STOP: '+str(error),flush=True)
        raise SystemExit(1)
