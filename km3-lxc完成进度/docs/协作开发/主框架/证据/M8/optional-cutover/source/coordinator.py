#!/usr/bin/env python3
"""LOCAL default. Single optional cutover only with explicit root-reviewed GO.
All receipts contain only public network/service metadata, never private material.
"""
import argparse,datetime,hashlib,importlib.util,json,os,shlex,socket,subprocess,time
from pathlib import Path
import board_cutover as b
ROOT=Path(__file__).resolve().parent
OUT=Path('/home/zakiu/km3/docs/协作开发/主框架/证据/M8/optional-cutover')
BOARD=['ssh','-o','BatchMode=yes','-o','StrictHostKeyChecking=yes','-o','ConnectTimeout=10','-o','UserKnownHostsFile=/home/zakiu/km3/docs/协作开发/主框架/证据/M6/B4-live-prep-015/root-known-hosts-001','root@192.168.0.246']
VPS=['ssh','-o','BatchMode=yes','-o','StrictHostKeyChecking=yes','-o','ConnectTimeout=10','root@47.102.210.95']
LOG=None

def emit(o):
 line=json.dumps({**b.stamp(),**o},ensure_ascii=False);print(line,flush=True)
 if LOG:LOG.write(line+'\n');LOG.flush()
def remote(host,args,timeout=30,input=None,check=True):
 argv=host+[shlex.join(args)]
 try:
  p=subprocess.run(argv,input=input,capture_output=True,text=True,timeout=timeout);r={'argv':argv,'rc':p.returncode,'stdout':p.stdout,'stderr':p.stderr}
 except subprocess.TimeoutExpired as e:r={'argv':argv,'rc':124,'stdout':e.stdout.decode() if isinstance(e.stdout,bytes) else e.stdout or '','stderr':'SSH_TIMEOUT_UNCERTAIN'}
 emit(r)
 if check:b.need(r['rc']==0,'REMOTE_FAILED')
 return r

def public_ui():
 # Reuse exact reviewed public classifier and policy; no raw XML or UI actions.
 p=Path('/home/zakiu/km3-artifacts/M8/session-fix-field/session_recovery.py')
 b.need(hashlib.sha256(p.read_bytes()).hexdigest()==MANIFEST['public_ui_reuse_sha256'],'UI_REUSE_CHANGED')
 spec=importlib.util.spec_from_file_location('public_ui_reuse',p);m=importlib.util.module_from_spec(spec);spec.loader.exec_module(m)
 module,field=m.load_field();summary=m.public_ui(module,field);emit({'public_ui':summary});return summary

def check_owned_absent():
 code="""import pathlib,subprocess
p=pathlib.Path('/data/km3-maintenance/m8-cutover-20261110-01')
assert not p.exists() and not p.is_symlink()
for u in ['km3-m8-eth0-reconnect-20261110-01.timer','km3-m8-eth0-reconnect-20261110-01.service','km3-m8-cutover-collector-20261110-01.service']:
 r=subprocess.run(['systemctl','show',u,'-p','LoadState','--value'],capture_output=True,text=True)
 assert r.stdout.strip()=='not-found'
r=subprocess.run(['systemctl','list-jobs','--no-legend'],capture_output=True,text=True);assert r.returncode==0 and not r.stdout.strip()
r=subprocess.run(['systemctl','list-timers','--all','--no-legend','--no-pager'],capture_output=True,text=True);assert r.returncode==0
assert not any('km3-' in x for x in r.stdout.splitlines())
print('EXACT_STAGE_UNITS_ABSENT_AND_NO_KM3_TIMER_OR_JOB')
"""
 remote(BOARD,['python3','-c',code])

def stage(ips):
 # Only after GO. Exclusive creation; no overwriting existing stage or inputs.
 contents={n:(ROOT/n).read_text() for n in ['board_cutover.py']};contents['server-ip.json']=json.dumps(ips)
 code="""import json,os,pathlib,stat,sys,hashlib
p=pathlib.Path('/data/km3-maintenance/m8-cutover-20261110-01')
for x in [p.parent,*p.parent.parents]:
 s=x.lstat();assert stat.S_ISDIR(s.st_mode) and s.st_uid==s.st_gid==0 and not s.st_mode&0o022 and not x.is_symlink()
p.mkdir(mode=0o700)
for name,value in json.load(sys.stdin).items():
 assert name in ['board_cutover.py','server-ip.json']
 fd=os.open(p/name,os.O_WRONLY|os.O_CREAT|os.O_EXCL|os.O_NOFOLLOW,0o600)
 with os.fdopen(fd,'w') as o:o.write(value);o.flush();os.fsync(o.fileno())
 print(name,hashlib.sha256((p/name).read_bytes()).hexdigest())
"""
 remote(BOARD,['python3','-c',code],input=json.dumps(contents))

def validate_uplink(ips, health):
 b.need(ips==['47.102.210.95'],'PUBLIC_IP_UNEXPECTED')
 b.need(health.get('rc')==0 and health.get('stdout')=='200','USB0_HEALTH_NOT_EXACT_200')

def collector_snapshot(label):
 code="""import pathlib,json,subprocess,time,hashlib,stat
p=pathlib.Path('/data/km3-maintenance/m8-cutover-20261110-01/collector.jsonl')
s=p.lstat();assert stat.S_ISREG(s.st_mode) and s.st_uid==s.st_gid==0 and s.st_nlink==1 and not p.is_symlink()
r=subprocess.run(['systemctl','show','km3-m8-cutover-collector-20261110-01.service','-p','ActiveState','-p','SubState','-p','Result','-p','ExecMainStatus','-p','ExecMainStartTimestampMonotonic'],capture_output=True,text=True)
assert r.returncode==0
state=dict(x.split('=',1) for x in r.stdout.splitlines() if '=' in x)
raw=p.read_bytes();now=time.monotonic_ns()
print(json.dumps({'unit':state,'unit_show_rc':r.returncode,'sha256':hashlib.sha256(raw).hexdigest(),'bytes':len(raw),'data':raw.decode(),'remote_monotonic_ns':now,'elapsed_seconds':(now-int(state['ExecMainStartTimestampMonotonic'])*1000)/1e9}))
"""
 r=remote(BOARD,['python3','-c',code]);v=json.loads(r['stdout'])
 raw=v['data'].encode();b.need(hashlib.sha256(raw).hexdigest()==v['sha256'] and len(raw)==v['bytes'],'COLLECTOR_SNAPSHOT_HASH')
 v['partial']=v['unit'].get('ActiveState') in ['active','activating','deactivating']
 with (OUT/('collector-'+label+'.json')).open('x') as f:json.dump(v,f)
 emit({'collector_snapshot':label,'partial':v['partial'],'sha256':v['sha256'],'bytes':v['bytes'],'unit':v['unit'],'elapsed_seconds':v['elapsed_seconds']})
 return v

def finalize_collector():
 first=collector_snapshot('initial')
 if first['partial']:
  # Only waits; never stop a running collector to manufacture a complete window.
  remaining=max(0,min(243,243-first['elapsed_seconds']))
  while remaining>0:
   step=min(15,remaining);time.sleep(step);remaining-=step
   emit({'collector_final_wait_remaining_seconds':remaining})
 final=collector_snapshot('final')
 b.need(not final['partial'],'COLLECTOR_STILL_ACTIVE_AFTER_HARD_BOUND')
 rows=[json.loads(line) for line in final['data'].splitlines()]
 emit({'collector_final_complete_snapshot':True,'sample_count':len(rows),'observed_span_seconds':(rows[-1]['monotonic_ns']-rows[0]['monotonic_ns'])/1e9 if rows else None,'full_240s_claimed':False,'unit':final['unit'],'sha256':final['sha256']})
 return final

def cleanup_unconsumed():
 # Used only before disconnect request was ever sent. Cannot reconnect or reset anything.
 code="""import pathlib,subprocess,json
p=pathlib.Path('/data/km3-maintenance/m8-cutover-20261110-01')
assert not (p/'disconnect-consumed.json').exists()
results=[]
for u in ['km3-m8-cutover-collector-20261110-01.service','km3-m8-eth0-reconnect-20261110-01.timer']:
 r=subprocess.run(['systemctl','stop',u],capture_output=True,text=True)
 results.append({'unit':u,'stop_rc':r.returncode})
for v in results:
 r=subprocess.run(['systemctl','show',v['unit'],'-p','ActiveState','--value'],capture_output=True,text=True)
 v.update(show_rc=r.returncode,active_state=r.stdout.strip())
r=subprocess.run(['systemctl','list-jobs','--no-legend','--no-pager'],capture_output=True,text=True)
owned=['km3-m8-cutover-collector-20261110-01.service','km3-m8-eth0-reconnect-20261110-01.timer','km3-m8-eth0-reconnect-20261110-01.service']
owned_jobs=[line for line in r.stdout.splitlines() if any(u in line.split() for u in owned)]
print(json.dumps({'cleanup':results,'list_jobs_rc':r.returncode,'owned_jobs':owned_jobs}))
assert all(v['stop_rc']==0 and v['show_rc']==0 and v['active_state']=='inactive' for v in results) and r.returncode==0 and not owned_jobs
"""
 r=remote(BOARD,['python3','-c',code],check=False)
 emit({'preconsume_cleanup_confirmed':r['rc']==0,'cleanup_rc':r['rc']})
 return r['rc']==0

def run():
 global LOG
 LOG=(OUT/'live-coordinator.jsonl').open('x')
 remote(BOARD,['python3','-c',(ROOT/'board_cutover.py').read_text().replace("if __name__=='__main__': main()","print(json.dumps(preflight()))")])
 check_owned_absent();public_ui()
 health=remote(BOARD,['curl','--silent','--show-error','--fail','--noproxy','*','--tlsv1.3','--interface','usb0','--max-time','15','--output','/dev/null','--write-out','%{http_code}','https://api.km3.robot.klnzz.com/api/v1/healthz'])
 ips=sorted({x[4][0] for x in socket.getaddrinfo('api.km3.robot.klnzz.com',443,socket.AF_INET,socket.SOCK_STREAM)})
 validate_uplink(ips,health);emit({'resolved_server_ipv4':ips})
 stage(ips)
 obsout=(OUT/'vps-observer.jsonl').open('x');obserr=(OUT/'vps-observer.stderr').open('x')
 obs=subprocess.Popen(VPS+['python3 -'],stdin=subprocess.PIPE,stdout=obsout,stderr=obserr,text=True)
 obs.stdin.write((ROOT/'vps_observer.py').read_text());obs.stdin.close()
 staged=True;attempted=False;start=time.monotonic();last_ui=start
 try:
  # First observer row must confirm native ready + same fixed device online/fresh.
  deadline=time.monotonic()+15
  while time.monotonic()<deadline:
   obsout.flush();rows=(OUT/'vps-observer.jsonl').read_text().splitlines()
   if rows:
    row=json.loads(rows[0]);d=row.get('device',{})
    b.need(row.get('ready_status')=='200' and d.get('status')=='online' and 0<=float(d.get('age_seconds',999))<=15,'VPS_PREFLIGHT')
    break
   b.need(obs.poll() is None,'OBSERVER_EXITED');time.sleep(.5)
  else:raise ValueError('OBSERVER_NOT_READY')
  remote(BOARD,['systemd-run','--unit='+b.COLLECTOR,'--property=RuntimeMaxSec=240s','--property=TimeoutStopSec=3s','--property=UMask=0077','/usr/bin/python3',str(b.STAGE/'board_cutover.py'),'collect'])
  # Read first valid sample; collector must have actual primary core443 socket.
  first="import json,pathlib; p=pathlib.Path('"+str(b.STAGE/'collector.jsonl')+"'); r=json.loads(p.read_text().splitlines()[0]); assert r.get('safety') is True and any(s['local']=='192.168.0.246' for s in r.get('core_443',[]));print(json.dumps(r))"
  time.sleep(1)
  remote(BOARD,['python3','-c',first]);public_ui()
  b.need(obs.poll() is None,'OBSERVER_EXITED')
  # Exclusive local attempt marker BEFORE sending remote one-shot. Never retry if SSH times out.
  with (ROOT/'cutover-attempt-consumed.json').open('x') as f:json.dump(b.stamp(),f);f.flush();os.fsync(f.fileno())
  attempted=True;cutover_time=time.monotonic()
  remote(BOARD,['python3',str(b.STAGE/'board_cutover.py'),'arm-disconnect'],timeout=30,check=False)
  emit({'disconnect_request_sent_once':True,'automatic_reconnect_only':True})
  # No SSH until automatic180s reconnect +30s nmcli budget; public G30 only every15s.
  while time.monotonic()-cutover_time<212:
   try:public_ui()
   except Exception as exc:emit({'public_ui_error':type(exc).__name__,'recovery_timer_left_intact':True})
   time.sleep(min(15,max(.01,212-(time.monotonic()-cutover_time))))
  recovered=False
  while time.monotonic()-cutover_time<600:
   r=remote(BOARD,['python3',str(b.STAGE/'board_cutover.py'),'preflight'],timeout=15,check=False)
   if r['rc']==0:recovered=True;break
   emit({'ssh_recovery_pending':True});time.sleep(15)
  if not recovered:
   emit({'STOP_ALL_BOARD_OPERATIONS':True,'onsite_recovery_required':True});return 2
  # Transfer only own public collection/one-shot receipt. No trust/config/private reads.
  finalize_collector()
  remote(BOARD,['cat',str(b.STAGE/'disconnect-consumed.json')],check=False)
  remote(BOARD,['systemctl','show',b.TIMER+'.timer',b.TIMER+'.service','-p','ActiveState','-p','SubState','-p','Result','-p','ExecMainStatus'])
  public_ui();emit({'recovered':True,'cleanup_requires_root_acceptance':True,'public_edge_source':'UNPROVEN'})
  return 0
 finally:
  # Do not cancel an armed recovery timer after uncertain SSH outcome.
  cleanup_ok=True
  if staged and not attempted:cleanup_ok=cleanup_unconsumed()
  try:obs.wait(timeout=max(1,250-(time.monotonic()-start)))
  except subprocess.TimeoutExpired:obs.terminate();obs.wait(timeout=5)
  obsout.close();obserr.close();emit({'observer_rc':obs.returncode,'observer_hard_cap_exit':obs.returncode==124,'preconsume_cleanup_confirmed':cleanup_ok if not attempted else 'NOT_APPLICABLE_ATTEMPTED_TIMER_PRESERVED'})
  b.need(cleanup_ok,'PRECONSUME_CLEANUP_UNCONFIRMED')

def freeze_verify():
 m=json.loads((ROOT/'frozen-manifest.json').read_text())
 for name,want in m['sha256'].items():b.need(hashlib.sha256((ROOT/name).read_bytes()).hexdigest()==want,'FROZEN_CODE_CHANGED:'+name)
 return m
if __name__=='__main__':
 p=argparse.ArgumentParser();p.add_argument('--root-reviewed-cutover-go',action='store_true');a=p.parse_args();MANIFEST=freeze_verify()
 if a.root_reviewed_cutover_go:raise SystemExit(run())
 print(json.dumps({'status':'LOCAL_ONLY_NOT_STAGED_NOT_EXECUTED','manifest':MANIFEST}))
