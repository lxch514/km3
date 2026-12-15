import json,subprocess,shlex,os
from pathlib import Path
B=Path('/home/zakiu/km3-artifacts/M7/p1-field');E=Path('/home/zakiu/km3/docs/协作开发/主框架/证据/M7/p1-field')
ssh=['ssh','-o','BatchMode=yes','-o','StrictHostKeyChecking=yes','-o','UserKnownHostsFile=/home/zakiu/km3/docs/协作开发/主框架/证据/M6/B4-live-prep-015/root-known-hosts-001','-o','ConnectTimeout=10','root@192.168.0.246']
def remote(name,source,flags=[]):
 argv=ssh+[shlex.join(['python3','-',*flags])];r=subprocess.run(argv,input=source,capture_output=True,timeout=90)
 (E/name).write_text(json.dumps({'argv':argv})+'\nRC '+str(r.returncode)+'\n'+r.stdout.decode()+r.stderr.decode());print(name,'RC',r.returncode,flush=True)
 assert r.returncode==0,name+' failed; no blind repeat, timer remains queued'
 return r.stdout.decode()
def public(name,mode):
 data=remote(name,(B/'public_p1_state.py').read_bytes(),['--mode',mode]);result={}
 for line in data.splitlines():
  kind,_,payload=line.partition(' ')
  if kind in ['LATCH','AUDIT_BASELINE','RT_PROCESS','FRESH_PASSIVE_STATE']:result[kind]=json.loads(payload)
 return result
before=public('live-preclear-public.log','estop');(E/'live-preclear-summary.json').write_text(json.dumps(before,indent=2)+'\n')
# Permanent host marker claims exactly this one invocation. Never remove/retry it blindly.
fd=os.open(B/'p1-root-clear-issued',os.O_WRONLY|os.O_CREAT|os.O_EXCL,0o600)
with os.fdopen(fd,'w') as out:out.write('ROOT GO P1 audited maintenance clear, one invocation\n');out.flush();os.fsync(out.fileno())
remote('live-maintenance-clear-command.log',b'''import subprocess,time,json,hashlib,stat
from pathlib import Path
assert Path('/opt/km3/current').readlink()==Path('releases/m7-p1-20261109')
helper=Path('/opt/km3/current').resolve()/'km3-clear-estop-latch';assert hashlib.sha256(helper.read_bytes()).hexdigest()=='5b5c67407b6250545eb8a4d46d678fe441cb61378a0584151332deb61664a939'
for path in [helper,*helper.parents]:
 s=path.lstat();assert not path.is_symlink() and s.st_uid==0 and s.st_gid==0 and not s.st_mode&0o022
units=['km3-core.service','km3-video.service'];pids={u:subprocess.check_output(['systemctl','show',u,'-p','MainPID','--value'],text=True).strip() for u in units}
argv=['/opt/km3/current/km3-clear-estop-latch','--config','/etc/km3/device.json'];start=time.time_ns()//1000
r=subprocess.run(argv,text=True,capture_output=True,timeout=45);end=time.time_ns()//1000
print(json.dumps({'argv':argv,'rc':r.returncode,'stdout':r.stdout,'stderr':r.stderr,'start_us':start,'end_us':end,'unchanged_core_video_pids_before':pids}),flush=True);r.check_returncode()
audit=Path('/data/km3/state/estop-latch.json.audit.jsonl');s=audit.lstat();assert not audit.is_symlink() and stat.S_ISREG(s.st_mode) and s.st_uid==0 and stat.S_IMODE(s.st_mode)==0o600
raw=audit.read_bytes();rows=raw.splitlines();last=json.loads(rows[-1]);assert last['action']=='clear_estop_latch' and last['uid']==0 and start<=last['timestamp_us']<=end
assert all(x in last['original_reasons'] for x in ['shutdown','persistent_latch'])
for unit,pid in pids.items():assert subprocess.check_output(['systemctl','show',unit,'-p','MainPID','--value'],text=True).strip()==pid
print(json.dumps({'audit_record_count':len(rows),'audit_sha256':hashlib.sha256(raw).hexdigest(),'audit_new_record':{k:last[k] for k in ['action','uid','timestamp_us','original_reasons']},'new_record_sha256':hashlib.sha256(rows[-1]).hexdigest(),'core_video_pids_unchanged':True}),flush=True)
''')
after=public('live-postclear-public.log','mock');assert after['AUDIT_BASELINE']['record_count']==before['AUDIT_BASELINE']['record_count']+1
assert after['RT_PROCESS']['pid']!=before['RT_PROCESS']['pid'];assert after['FRESH_PASSIVE_STATE'][0]['boot_id']!=before['FRESH_PASSIVE_STATE'][0]['boot_id']
assert after['LATCH']['state']=='running' and after['LATCH']['reasons']==[]
assert all(r['driver_dispatch_count']==0 and r['driver_submit_count']==0 for r in after['FRESH_PASSIVE_STATE'])
(E/'live-maintenance-clear-summary.json').write_text(json.dumps({'clear_invocations':1,'before':before,'after':after,'audit_count_increment':1,'new_RT_pid_and_IPC_boot':True,'actual_mode':'mock','CAN_DOWN_TX0':True,'FIFO90_CPU4_7':True,'timer_cancelled':False,'ADB_actions':False},indent=2)+'\n')
print('ONE CLEAR RC0; AUDIT+1; NEW RT PID/BOOT; MOCK FRESH; CAN DOWN TX0; TIMER CANCEL HOLD')
