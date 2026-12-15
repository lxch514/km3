#!/usr/bin/env python3
"""Install only the API renewal helpers/oneshot/timer; default SSH read-only plan."""
import argparse
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import sys
import tempfile
import time

REPO=Path(__file__).resolve().parent.parent
MAINT=Path('/opt/km3-server/maintenance')
STATE=Path('/var/lib/km3-server/acme/maintenance')
UNITDIR=Path('/etc/systemd/system')
SERVICE='km3-server-acme-renew.service'
TIMER='km3-server-acme-renew.timer'
RUNTIME_FILES=['server_acme_renew.py','server_ingress.py','server_deploy_remote.py','km3-acme.py']


def core_state(remote):
    return {name:remote.run(['systemctl','show',name,'--property=ActiveState,SubState,MainPID,ExecMainStartTimestampMonotonic,NRestarts']).stdout
            for name in ['km3-server.service','postgresql@16-main.service']}


def ingress_state(remote):
    fragment=Path('/root/rtmp/certs/km3-server-ingress/api.conf')
    return {'main_sha256':remote.sha(remote.NGINX),'main_inode':remote.NGINX.stat().st_ino,'api_fragment_sha256':remote.sha(fragment)}


def rollback_install(remote,created):
    remote.RESOURCE_CHECKS=False
    failures=[]
    for argv in [['systemctl','stop',TIMER],['systemctl','disable',TIMER],['systemctl','stop',SERVICE]]:
        remote.rollback_attempt(failures,' '.join(argv),lambda a=argv:remote.run(a))
    # A unit that could still launch must retain its executable files for recovery.
    if not failures:
        for p in reversed(created):
            if p.is_file():remote.rollback_attempt(failures,'remove own renewal file '+p.name,lambda f=p:f.unlink())
            elif p.is_dir():remote.rollback_attempt(failures,'remove empty own renewal directory '+p.name,lambda f=p:f.rmdir())
    remote.rollback_attempt(failures,'reload unit metadata',lambda:remote.run(['systemctl','daemon-reload']))
    retained=[str(p) for p in created if p.exists() or p.is_symlink()]
    receipt={'renewal_install_rollback':'partial' if failures else 'complete','failed_steps':failures,'retained_paths':retained}
    print(json.dumps(receipt),flush=True)
    return receipt


def sources():
    return {'server_acme_renew.py':REPO/'tools/server_acme_renew.py','server_ingress.py':REPO/'tools/server_ingress.py',
            'server_deploy_remote.py':REPO/'tools/server_deploy_remote.py','km3-acme.py':REPO/'tools/driver-dashboard/deploy/container/km3-acme.py',
            SERVICE:REPO/'server/deploy/systemd'/SERVICE,TIMER:REPO/'server/deploy/systemd'/TIMER,
            'install_server_renewal.py':Path(__file__).resolve()}


def run(argv,*,data=None):
    print(json.dumps({'argv':list(map(str,argv))}),flush=True)
    p=subprocess.run(list(map(str,argv)),input=data,capture_output=True,text=True)
    print(json.dumps({'rc':p.returncode,'stdout':p.stdout,'stderr':p.stderr}),flush=True)
    if p.returncode:raise RuntimeError('renewal installation command failed')
    return p.stdout


def remote_install(stage, site):
    if os.geteuid()!=0:raise RuntimeError('remote root required')
    os.umask(0o077)
    manifest=json.loads((stage/'manifest.json').read_text())
    expected=set(RUNTIME_FILES+[SERVICE,TIMER,'install_server_renewal.py'])
    if set(manifest)!=expected:raise RuntimeError('renewal manifest coverage mismatch')
    for name,digest in manifest.items():
        p=stage/name
        if p.is_symlink() or not p.is_file() or hashlib.sha256(p.read_bytes()).hexdigest()!=digest:raise RuntimeError('renewal helper hash mismatch')
    spec=importlib.util.spec_from_file_location('controlled_remote',stage/'server_deploy_remote.py')
    remote=importlib.util.module_from_spec(spec);spec.loader.exec_module(remote)
    remote.configure_site(site);remote.RESOURCE_CHECKS=True
    before=remote.snapshot()
    original_core=core_state(remote)
    original_ingress=ingress_state(remote)
    paths=[MAINT,STATE,UNITDIR/SERVICE,UNITDIR/TIMER]
    for p in paths:
        if p.exists() or p.is_symlink():raise RuntimeError('fresh renewal install path already exists: '+str(p))
    old_timer=Path('/etc/systemd/system/km3-driver-dashboard-renew.timer')
    old_service=Path('/etc/systemd/system/km3-driver-dashboard-renew.service')
    old_hash={str(p):remote.sha(p) for p in [old_timer,old_service]}
    original_timer=remote.run(['systemctl','show','km3-driver-dashboard-renew.timer','--property=ActiveState,UnitFileState']).stdout
    certificate=Path('/root/rtmp/certs')/remote.DOMAIN/'current'
    previous_cert=os.readlink(certificate)
    # This acceptance run must not contact CA; refuse install if certificate is already due.
    remote.run(['openssl','x509','-in',str(certificate/'fullchain.pem'),'-checkend','2592000','-noout'])
    (stage/'installation-before.json').write_text(json.dumps({'baseline':before,'core_services':original_core,'ingress':original_ingress,'old_timer_hash':old_hash,'old_timer_state':original_timer,'api_certificate_pointer':previous_cert},indent=2))
    created=[]
    try:
        for p in [MAINT,STATE]:p.mkdir(mode=0o700);created.append(p);p.chmod(0o700)
        for name in RUNTIME_FILES:
            target=MAINT/name;created.append(target);shutil.copyfile(stage/name,target);target.chmod(0o644)
        for name in [SERVICE,TIMER]:
            target=UNITDIR/name;created.append(target);shutil.copyfile(stage/name,target);target.chmod(0o644)
        remote.run(['systemd-analyze','verify',str(UNITDIR/SERVICE),str(UNITDIR/TIMER)])
        remote.run(['systemctl','daemon-reload'])
        remote.run(['systemctl','start',SERVICE],timeout=900)
        result=remote.run(['systemctl','show',SERVICE,'--property=Result,ExecMainStatus,ActiveState,SubState']).stdout
        if 'Result=success' not in result or 'ExecMainStatus=0' not in result:raise RuntimeError('renewal oneshot did not succeed')
        if os.readlink(certificate)!=previous_cert:raise RuntimeError('not-due acceptance changed API certificate')
        for name,digest in old_hash.items():
            if remote.sha(name)!=digest:raise RuntimeError('old dashboard renewal unit changed')
        if remote.run(['systemctl','show','km3-driver-dashboard-renew.timer','--property=ActiveState,UnitFileState']).stdout!=original_timer:raise RuntimeError('old dashboard timer state changed')
        remote.compare(before,remote.snapshot())
        if core_state(remote)!=original_core or ingress_state(remote)!=original_ingress:raise RuntimeError('core service or ingress changed during renewal install')
        remote.run(['systemctl','enable','--now',TIMER])
        timer_state=remote.run(['systemctl','show',TIMER,'--property=ActiveState,UnitFileState,NextElapseUSecRealtime,LastTriggerUSec']).stdout.splitlines()
        if 'ActiveState=active' not in timer_state or 'UnitFileState=enabled' not in timer_state:raise RuntimeError('new renewal timer not active and enabled')
        remote.run(['journalctl','-u',SERVICE,'--since=-5minutes','--no-pager'],timeout=30)
        remote.compare(before,remote.snapshot())
        if core_state(remote)!=original_core or ingress_state(remote)!=original_ingress:raise RuntimeError('core service or ingress changed during renewal install')
        print(json.dumps({'renewal_installed':True,'helper_sha256':manifest,'backup':str(stage/'installation-before.json'),'certificate_changed':False,'old_dashboard_timer_unchanged':True}),flush=True)
    except Exception as error:
        rollback_install(remote,created)
        raise RuntimeError('renewal install STOP') from error


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--host')
    parser.add_argument('--apply',action='store_true')
    parser.add_argument('--remote-stage',type=Path,help=argparse.SUPPRESS)
    site_args=parser.add_mutually_exclusive_group(required=True)
    site_args.add_argument('--site',type=Path,help='external public maintenance site JSON')
    site_args.add_argument('--site-json',help=argparse.SUPPRESS)
    args=parser.parse_args()
    public_site=json.loads(args.site.read_text() if args.site else args.site_json)
    if args.remote_stage:
        if not args.apply:parser.error('remote install requires --apply')
        # remote_install verifies the entire staged manifest before importing helpers.
        remote_install(args.remote_stage,public_site);return
    spec=importlib.util.spec_from_file_location('renewal_site',Path(__file__).with_name('server_deploy_remote.py'))
    site_module=importlib.util.module_from_spec(spec);spec.loader.exec_module(site_module)
    site=site_module.configure_site(public_site)
    if not args.host or not re.fullmatch(r'(?:root@)?[A-Za-z0-9][A-Za-z0-9.-]*',args.host):parser.error('valid --host required')
    host=args.host if '@' in args.host else 'root@'+args.host
    files=sources();manifest={n:hashlib.sha256(p.read_bytes()).hexdigest() for n,p in files.items()}
    print(json.dumps({'mode':'APPLY' if args.apply else 'DRY RUN','stable_helpers':str(MAINT),'own_state':str(STATE),'schedule':'05,17:40 + 0..10min; persistent','CA_acceptance':'existing certificate not due; no request','sha256':manifest}),flush=True)
    ssh=['ssh','-o','BatchMode=yes','-o','StrictHostKeyChecking=yes','-o','ConnectTimeout=8',host]
    source=(REPO/'tools/server_deploy_remote.py').read_text()
    check='import types,pathlib,json,subprocess\nm=types.ModuleType("reviewed_snapshot");exec('+repr(source)+',m.__dict__);m.configure_site('+repr(site)+');m.snapshot()\n'
    check+="for name in ['/opt/km3-server/maintenance','/var/lib/km3-server/acme/maintenance','/etc/systemd/system/km3-server-acme-renew.service','/etc/systemd/system/km3-server-acme-renew.timer']:\n p=pathlib.Path(name); print(json.dumps({'path':name,'exists':p.exists()}))\n if p.exists() or p.is_symlink():raise RuntimeError('renewal path already exists')\n"
    check+="p=subprocess.run(['systemctl','cat','km3-driver-dashboard-renew.timer'],capture_output=True,text=True);print(json.dumps({'old_timer_rc':p.returncode,'old_timer':p.stdout}))\n"
    check+="m.run(['systemctl','show','km3-driver-dashboard-renew.timer','--property=ActiveState,UnitFileState,NextElapseUSecRealtime,LastTriggerUSec'])\n"
    check+="for name in ['km3-server.service','postgresql@16-main.service']:\n m.run(['systemctl','show',name,'--property=ActiveState,SubState,MainPID,ExecMainStartTimestampMonotonic,NRestarts'])\n"
    check+="for name in ['km3-driver-dashboard-renew.timer','km3-driver-dashboard-renew.service']:\n print(json.dumps({'old_unit':name,'sha256':m.sha(pathlib.Path('/etc/systemd/system')/name)}))\n"
    check+="cert=pathlib.Path('/root/rtmp/certs')/m.DOMAIN/'current';print(json.dumps({'api_certificate_pointer':str(cert.readlink())}));m.run(['openssl','x509','-in',str(cert/'fullchain.pem'),'-checkend','2592000','-noout']);m.run(['openssl','x509','-in',str(cert/'fullchain.pem'),'-noout','-enddate','-fingerprint','-sha256','-ext','subjectAltName'])\n"
    check+="for name in ['/var/lib/km3-server/acme','/root/rtmp/certs/'+m.DOMAIN,'/root/rtmp/well-known/'+m.DOMAIN]:\n p=pathlib.Path(name);i=p.stat();print(json.dumps({'write_whitelist_path':name,'directory':p.is_dir(),'symlink':p.is_symlink(),'mode':oct(i.st_mode&0o777),'uid':i.st_uid}));assert p.is_dir() and not p.is_symlink()\n"
    check+="m.run(['docker','exec','rtmp-server','nginx','-t']);m.run(['ss','-lntp']);print(json.dumps({'api_fragment_sha256':m.sha('/root/rtmp/certs/km3-server-ingress/api.conf')}))\n"
    run(ssh+['python3 -'],data=check)
    if not args.apply:
        print('DRY RUN complete: no uploads, local package build, remote writes or enable.');return
    work=Path(tempfile.mkdtemp(prefix='km3-server-renewal-'))
    for name,path in files.items():shutil.copyfile(path,work/name)
    (work/'manifest.json').write_text(json.dumps(manifest,indent=2)+'\n')
    stage='/var/lib/km3-server-deploy/'+time.strftime('%Y%m%dT%H%M%SZ',time.gmtime())+'-renewal-'+str(time.time_ns()%1000000)
    run(ssh+[shlex.join(['mkdir','--mode=0700',stage])])
    run(['scp',*ssh[1:-1],*sorted(work.iterdir()),host+':'+stage+'/'])
    run(ssh+[shlex.join(['python3',stage+'/install_server_renewal.py','--remote-stage',stage,'--apply','--site-json',json.dumps(site,separators=(',',':'))])])
    print(json.dumps({'local_retained_bundle':str(work),'remote_backup_stage':stage}),flush=True)

if __name__=='__main__':
    try:main()
    except Exception:
        print('API renewal installation STOP; inspect controlled receipt',file=sys.stderr);raise SystemExit(1)
