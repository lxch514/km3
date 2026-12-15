#!/usr/bin/python3
"""Single authorized M7 field attempt; no retries. Public output only."""
import base64, hashlib, json, os, pathlib, signal, subprocess, sys, time
ROOT=pathlib.Path('/home/zakiu/km3/docs/协作开发/主框架/证据/M7/network-cleanup')
SSH=['ssh','-o','BatchMode=yes','-o','StrictHostKeyChecking=yes','-o','UserKnownHostsFile=/home/zakiu/km3/docs/协作开发/主框架/证据/M6/B4-live-prep-015/root-known-hosts-001','-o','ConnectTimeout=5','root@192.168.0.246']
GUARD='/run/km3-m7-network-cleanup/network_guard.py'
expected='de36662db0b55d135fef24b425f3507ae02b9fd590cfea8bf1ad0be6d28d8f11'
helper=pathlib.Path('/home/zakiu/km3/tools/testing/m7_g30_field.py')
rows=[]
def run(name,args,data=None,timeout=15):
    begin=time.monotonic(); epoch=time.time()
    p=subprocess.Popen(args,stdin=subprocess.PIPE if data is not None else subprocess.DEVNULL,stdout=subprocess.PIPE,stderr=subprocess.PIPE,start_new_session=True)
    try:out,err=p.communicate(data,timeout=timeout)
    except subprocess.TimeoutExpired:
        os.killpg(p.pid,signal.SIGKILL);out,err=p.communicate();rc=124
    else:rc=p.returncode
    observed=time.time()
    row=dict(name=name,argv=args,started_epoch=epoch,started_monotonic=begin,ended_monotonic=time.monotonic(),elapsed=time.monotonic()-begin,rc=rc,stdout=out.decode('utf-8','replace'),stderr=err.decode('utf-8','replace'))
    rows.append(row); (ROOT/(name+'.json')).write_text(json.dumps(row,ensure_ascii=False,indent=2)+'\n')
    print(json.dumps(row,ensure_ascii=False),flush=True)
    return rc,out,observed

def sshpy(name,code,timeout=15):return run(name,SSH+['python3 -'],code.encode(),timeout)

code=pathlib.Path('/home/zakiu/km3-artifacts/M7/network-cleanup/network_guard.py').read_bytes()
assert hashlib.sha256(code).hexdigest()==expected
assert hashlib.sha256(helper.read_bytes()).hexdigest()=='99f3132f7c1ea05f21ffd5027fe488cec4e80886a6e5e4e9ae8b9450224e69e1'
# Before any write: device identity, sole scope, actual SSH route, CAN/SYNC/mocks, no old attempt/timer.
pre=r'''
import os,pathlib,subprocess,json,hashlib
assert os.geteuid()==0
assert pathlib.Path('/proc/device-tree/serial-number').read_bytes().rstrip(b'\0').decode()=='f0f4bb9470d87104'
assert pathlib.Path('/proc/sys/kernel/random/boot_id').read_text().strip()=='cc2ae7fd-f426-4b7c-9c2a-5648bfd8cec3'
def c(a):
 p=subprocess.run(a,capture_output=True,text=True,timeout=4);print(json.dumps({'argv':a,'rc':p.returncode,'stdout':p.stdout,'stderr':p.stderr}),flush=True);return p
p=c(['nmcli','-g','connection.id,connection.uuid,ipv4.method,ipv4.addresses,ipv4.gateway,ipv4.dns','connection','show','c9dc9dbe-39e4-5e50-b8bf-b083708c7b32']);assert p.returncode==0
assert p.stdout.strip().splitlines()[:4]==['km3-direct','c9dc9dbe-39e4-5e50-b8bf-b083708c7b32','manual','192.168.10.1/24, 192.168.144.10/24']
peer=os.environ['SSH_CONNECTION'].split();assert peer[2]=='192.168.0.246';p=c(['ip','-4','route','get',peer[0]]);assert p.returncode==0 and 'dev eth0' in p.stdout
for iface in ['can0','can1']:
 b=pathlib.Path('/sys/class/net')/iface;flags=int((b/'flags').read_text(),16);tx=int((b/'statistics/tx_packets').read_text());assert flags&1==0 and tx==0;print(json.dumps({'CAN':iface,'DOWN':True,'TX':tx}))
b=pathlib.Path('/etc/km3/device.json').read_bytes();j=json.loads(b);assert j['network']['sync_enabled'] is False;assert len(j['instances'])==2;assert {x['model'] for x in j['instances']}=={'mock_thruster','mock_climber'};print(json.dumps({'SYNC':False,'only_software_mocks':True,'config_sha256':hashlib.sha256(b).hexdigest()}))
assert not os.path.lexists('/run/km3-m7-network-cleanup')
p=c(['systemctl','show','km3-m7-eth1-rollback.timer','-p','LoadState','-p','ActiveState','-p','SubState']);assert 'ActiveState=active' not in p.stdout and 'SubState=waiting' not in p.stdout
print('PREWRITE_PUBLIC_GUARDS_OK')
'''
rc,_,_=sshpy('actual-preflight',pre)
if rc:sys.exit(rc)
install=r'''
import os,pathlib,base64,hashlib,stat
base='/run/km3-m7-network-cleanup';os.umask(0o077)
assert not os.path.lexists(base)
os.mkdir(base,0o700)
d=os.open(base,os.O_RDONLY|os.O_DIRECTORY|os.O_NOFOLLOW)
try:
 s=os.fstat(d);assert s.st_uid==0 and stat.S_IMODE(s.st_mode)==0o700
 b=base64.b64decode('PAYLOAD')
 assert hashlib.sha256(b).hexdigest()=='DIGEST'
 f=os.open('network_guard.py',os.O_WRONLY|os.O_CREAT|os.O_EXCL|os.O_NOFOLLOW,0o700,dir_fd=d)
 try:
  with os.fdopen(f,'wb',closefd=False) as stream:stream.write(b);stream.flush();os.fsync(stream.fileno())
  s=os.fstat(f);assert s.st_uid==0 and stat.S_IMODE(s.st_mode)==0o700
 finally:os.close(f)
 os.fsync(d)
 f=os.open('network_guard.py',os.O_RDONLY|os.O_NOFOLLOW,dir_fd=d)
 try:
  with os.fdopen(f,'rb',closefd=False) as stream:assert hashlib.sha256(stream.read()).hexdigest()=='DIGEST'
 finally:os.close(f)
finally:os.close(d)
p=os.open('/run',os.O_RDONLY|os.O_DIRECTORY|os.O_NOFOLLOW);os.fsync(p);os.close(p)
print('ROOT0700_OEXCL_NOFOLLOW_FSYNC_SHA_OK DIGEST')
'''.replace('PAYLOAD',base64.b64encode(code).decode()).replace('DIGEST',expected)
rc,_,_=sshpy('actual-install',install)
if rc:sys.exit(rc)
start=time.monotonic()
rc,_,_=run('actual-apply',SSH+[GUARD+' apply'],timeout=16)
committed=False
if rc==0:
    hrc,raw,observed=run('actual-g30-inspect', ['python3','-B',str(helper),'inspect','--execute'],timeout=8)
    try:
        result=json.loads(raw);ui=result['result']['ui']
        valid=(hrc==0 and result['status']=='COMPLETED' and ui['classification']=='PUBLIC_APP' and ui['path_a'] is True and ui['freshness']=='FRESH' and isinstance(ui['age_seconds'],(int,float)) and ui['age_seconds']<=2)
    except (ValueError,KeyError,TypeError):valid=False
    if valid:
        proof=dict(fresh=True,path='A',observed_epoch=observed,raw_sha256=hashlib.sha256(raw).hexdigest())
        crc,_,_=run('actual-commit',SSH+[GUARD+' commit'],json.dumps(proof).encode(),timeout=7)
        committed=crc==0
# Allow any already queued timer to finish before independently verifying final state.
remaining=32-(time.monotonic()-start)
if remaining>0:time.sleep(remaining)
post=r'''
import json,subprocess,pathlib,os
for a in [['/run/km3-m7-network-cleanup/network_guard.py','status'],['systemctl','show','km3-m7-eth1-rollback.timer','-p','ActiveState','-p','SubState'],['systemctl','show','km3-m7-eth1-rollback.service','-p','ActiveState','-p','SubState'],['systemctl','list-jobs','--no-legend'],['nmcli','-g','connection.id,connection.uuid,ipv4.method,ipv4.addresses,ipv4.gateway,ipv4.dns','connection','show','c9dc9dbe-39e4-5e50-b8bf-b083708c7b32'],['ip','-4','-o','address','show','dev','eth1'],['ss','-Htn','state','established','( sport = :8888 )'],['ip','-4','route','get',os.environ['SSH_CONNECTION'].split()[0]]]:
 p=subprocess.run(a,capture_output=True,text=True,timeout=4);print(json.dumps({'argv':a,'rc':p.returncode,'stdout':p.stdout,'stderr':p.stderr}),flush=True)
print('EVENTS_BEGIN');print(pathlib.Path('/run/km3-m7-network-cleanup/events.jsonl').read_text());print('EVENTS_END')
'''
prc,_,_=sshpy('actual-postverify',post,timeout=15)
summary=dict(committed=committed,postverify_rc=prc,local_elapsed=time.monotonic()-start,attempts=1)
(ROOT/'actual-summary.json').write_text(json.dumps(summary,indent=2)+'\n');print(json.dumps(summary),flush=True)
sys.exit(0 if committed and prc==0 else 1)
