#!/usr/bin/env python3
"""API certificate renewal only; explicit --apply, independent lock and CA window."""
import argparse
from contextlib import contextmanager
from datetime import datetime, timezone
import fcntl
import importlib.util
import json
import os
from pathlib import Path
import re
import stat
import sys

spec=importlib.util.spec_from_file_location('km3_server_ingress',Path(__file__).with_name('server_ingress.py'))
ingress=importlib.util.module_from_spec(spec);spec.loader.exec_module(ingress)
CONFIG=Path('/etc/km3-server/config.json')
STAGE=Path('/var/lib/km3-server/acme/maintenance')
RUNTIME=Path('/run/km3-server-acme')
LIBRARY=Path(__file__).with_name('km3-acme.py')


def assert_root_private(path, *, directory=False):
    info=path.lstat()
    valid=stat.S_ISDIR(info.st_mode) if directory else stat.S_ISREG(info.st_mode)
    if not valid or info.st_uid!=0 or stat.S_IMODE(info.st_mode)!=(0o700 if directory else 0o600):
        raise RuntimeError('untrusted renewal private path')


@contextmanager
def operation_lock(runtime=RUNTIME):
    if not runtime.exists():runtime.mkdir(mode=0o700)
    assert_root_private(runtime,directory=True)
    descriptor=os.open(runtime/'operation.lock',os.O_CREAT|os.O_RDWR|os.O_NOFOLLOW|os.O_CLOEXEC,0o600)
    try:
        info=os.fstat(descriptor)
        if not stat.S_ISREG(info.st_mode) or info.st_uid!=0 or stat.S_IMODE(info.st_mode)!=0o600:
            raise RuntimeError('untrusted renewal lock')
        fcntl.flock(descriptor,fcntl.LOCK_EX|fcntl.LOCK_NB)
        yield
    finally:os.close(descriptor)


def endpoint(path=CONFIG):
    info=path.lstat()
    if not stat.S_ISREG(info.st_mode) or info.st_uid!=0 or stat.S_IMODE(info.st_mode) not in {0o600,0o640}:
        raise RuntimeError('untrusted server endpoint config')
    config=json.loads(path.read_text())['server']
    address=config['listen'];port=config['port']
    import ipaddress
    ip=ipaddress.ip_address(address)
    if not ip.is_private or ip.is_unspecified or not isinstance(port,int) or not 1024<=port<=65535:
        raise RuntimeError('invalid renewal endpoint')
    return address,port


def due(acme,now=None):
    result=ingress.remote.run([acme.OPENSSL,'x509','-in',str(acme.CERTROOT/'current/fullchain.pem'),'-noout','-enddate']).stdout
    value=result.strip().removeprefix('notAfter=')
    month,day,clock,year,zone=value.split()
    months={name:index+1 for index,name in enumerate(['Jan','Feb','Mar','Apr','May','Jun','Jul','Aug','Sep','Oct','Nov','Dec'])}
    if zone!='GMT':raise RuntimeError('unexpected certificate expiry timezone')
    expiry=datetime(int(year),months[month],int(day),*map(int,clock.split(':')),tzinfo=timezone.utc)
    remaining=(expiry-(now or datetime.now(timezone.utc))).total_seconds()
    print(json.dumps({'renewal_remaining_seconds':int(remaining),'renewal_window_days':30,'due':remaining<=30*86400}),flush=True)
    return remaining<=30*86400


def renew(acme,configuration,*,check_only=False):
    before=ingress.remote.snapshot()
    current=acme.CERTROOT/'current'
    previous=os.readlink(current)
    if not re.fullmatch(r'releases/[0-9a-f]{64}',previous):raise RuntimeError('untrusted API certificate pointer')
    changed=False
    try:
        if not due(acme):
            fingerprint=acme.validate_certificate(acme.certificate_files())
            ingress.api_gate()
            ingress.remote.compare(before,ingress.remote.snapshot())
            print(json.dumps({'renewal':'not due','certificate_sha256':fingerprint,'certbot_started':False,'nginx_reloaded':False}),flush=True)
            return False
        if check_only:raise RuntimeError('certificate due; check-only prohibits CA request')
        for ns in ingress.remote.require_site()['authoritative_nameservers']:ingress.authoritative_a(ns)
        acme.disk_gate();acme.prepare();acme.certbot(configuration,'renew')
        files=acme.certificate_files();fingerprint=acme.validate_certificate(files)
        changed=acme.publish(files,fingerprint,True)
        ingress.api_gate()
        ingress.remote.memory_gate();ingress.remote.compare(before,ingress.remote.snapshot())
        print(json.dumps({'renewal':'changed' if changed else 'unchanged','certificate_sha256':fingerprint,'nginx_reloaded':changed}),flush=True)
        return changed
    except Exception as original:
        ingress.remote.RESOURCE_CHECKS=False
        errors=[]
        if current.is_symlink() and os.readlink(current)!=previous:
            restored=ingress.remote.rollback_attempt(errors,'restore ONLY API certificate pointer',lambda:acme.switch_link(previous))
            if restored:
                tested=ingress.remote.rollback_attempt(errors,'test restored API certificate',lambda:ingress.remote.run(['docker','exec','rtmp-server','nginx','-t']))
                if tested:ingress.remote.rollback_attempt(errors,'reload restored API certificate',lambda:ingress.remote.run(['docker','exec','rtmp-server','nginx','-s','reload']))
        if ingress.remote.memory_available()<300*1024:
            for unit in ['km3-server.service','postgresql@16-main.service']:
                ingress.remote.rollback_attempt(errors,'stop new KM3 workload on low memory',lambda u=unit:ingress.remote.run(['systemctl','stop',u]))
        print(json.dumps({'renewal':'STOP','certificate_pointer_restored':current.is_symlink() and os.readlink(current)==previous,'rollback_partial':errors}),flush=True)
        if errors:raise RuntimeError('API renewal rollback partial') from original
        raise


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--apply',action='store_true')
    parser.add_argument('--site',type=Path,required=True,help='external public maintenance site JSON')
    parser.add_argument('--check-only',action='store_true',help='never request CA even when due')
    args=parser.parse_args()
    ingress.configure_site(json.loads(args.site.read_text()))
    if not args.apply:
        print(json.dumps({'mode':'DRY RUN','config':str(CONFIG),'stage':str(STAGE),'lock':str(RUNTIME/'operation.lock'),'CA':'only when <=30 days; never force','writes':False}));return
    if os.geteuid()!=0:raise RuntimeError('root renewal maintenance identity required')
    os.umask(0o077)
    assert_root_private(STAGE,directory=True)
    address,port=endpoint()
    # api_gate uses this exact service's configured endpoint behind its API vhost.
    ingress.remote.RESOURCE_CHECKS=True
    with operation_lock():
        acme=ingress.acme_module(LIBRARY)
        def guarded(arguments,data=None):return ingress.run_acme_command(acme,arguments,data,STAGE)
        acme.run=guarded
        configuration=acme.private_configuration(acme.CONFIG)
        print(json.dumps({'configured_backend':address+':'+str(port),'check_only':args.check_only}),flush=True)
        renew(acme,configuration,check_only=args.check_only)

if __name__=='__main__':
    try:main()
    except Exception:
        print('API certificate renewal STOP; inspect controlled journal; no other certificate modified',file=sys.stderr)
        raise SystemExit(1)
