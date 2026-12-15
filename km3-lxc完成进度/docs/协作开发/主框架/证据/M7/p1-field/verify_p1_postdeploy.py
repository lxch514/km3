"""Read-only postdeploy inspection, including bounded passive local PUB subscription."""
import ctypes
import ctypes.util
import hashlib
import json
import os
from pathlib import Path
import pwd
import re
import stat
import subprocess
import time
import uuid

EXPECTED = {'km3-rt-controller': '908e38aa9fe8fbe349398ce71e61f483d1c5afa9c8da3d9fe21e9dfc6b49bdca',
            'km3-core': 'a5dd31f7d8fc98692fb3c39813c5d4b00d9f43ee3225c62b951f1bd8fe769ba8',
            'km3-video': '9b23e4a2b388a4c5219d6555cde88ceadd1bdaa827908735727028dd38476216',
            'km3-clear-estop-latch': '5b5c67407b6250545eb8a4d46d678fe441cb61378a0584151332deb61664a939'}

def emit(kind, value):
    print(kind+' '+json.dumps(value),flush=True)

def run(argv):
    r=subprocess.run(argv,text=True,capture_output=True,timeout=20)
    emit('COMMAND',{'argv':argv,'rc':r.returncode,'stdout':r.stdout,'stderr':r.stderr});r.check_returncode();return r.stdout.strip()

assert Path('/proc/device-tree/serial-number').read_text().strip('\0\n')=='f0f4bb9470d87104'
assert Path('/proc/sys/kernel/random/boot_id').read_text().strip()=='cc2ae7fd-f426-4b7c-9c2a-5648bfd8cec3'
assert 'dev eth0' in run(['ip','route','get',os.environ['SSH_CONNECTION'].split()[0]])
current=Path('/opt/km3/current');assert current.is_symlink() and os.readlink(current)=='releases/m7-p1-20261109'
release=current.resolve();actual={name:hashlib.sha256((release/name).read_bytes()).hexdigest() for name in EXPECTED};assert actual==EXPECTED
emit('CURRENT_FOUR_SHA256',{'current':os.readlink(current),'sha256':actual})
count=0
for path in [release,*release.rglob('*')]:
 s=path.lstat();assert not path.is_symlink() and s.st_uid==0 and s.st_gid==0 and not s.st_mode&0o022
 if path.is_dir():assert stat.S_IMODE(s.st_mode)==0o755
 count+=1
assert stat.S_IMODE((release/'km3-clear-estop-latch').stat().st_mode)==0o755
emit('ROOT_IMMUTABLE_RELEASE',{'checked_paths':count,'uid':0,'gid':0,'directories_mode':'0755','group_or_other_writable':False})
cfgbytes=Path('/etc/km3/device.json').read_bytes();assert hashlib.sha256(cfgbytes).hexdigest()=='44aaeaa2d7c7f3728cb2d93d18ce4f888dcaace73a0ebebfc89da4360f1f50c6';cfg=json.loads(cfgbytes);assert cfg['network']['sync_enabled'] is False
assert cfg['network']['direct_allowed_peers']==['192.168.144.11'] and cfg['command']['timeout_max_ms']==60000 and cfg['command']['future_skew_ms']==30000
emit('SITE_CONFIG',{'sha256':hashlib.sha256(cfgbytes).hexdigest(),'modified':True,'sync_enabled':False})
units=['km3-can.service','km3-rt-controller.service','km3-core.service','km3-video.service'];services={}
for unit in units:
 text=run(['systemctl','show',unit,'-p','ActiveState','-p','SubState','-p','UnitFileState','-p','MainPID']);s=dict(line.split('=',1) for line in text.splitlines() if '=' in line);assert s['ActiveState']=='active' and s['UnitFileState']=='enabled';services[unit]=s
assert services['km3-can.service']['SubState']=='exited'
for name in ['km3-rt-controller','km3-core','km3-video']:
 pid=services[name+'.service']['MainPID'];assert hashlib.sha256(Path('/proc/'+pid+'/exe').read_bytes()).hexdigest()==EXPECTED[name]
emit('ACTIVE_PROCESSES_MATCH_RELEASE',services)
rtcmd=Path('/proc/'+services['km3-rt-controller.service']['MainPID']+'/cmdline').read_bytes().split(b'\0');assert b'--require-realtime' in rtcmd;emit('REQUIRE_REALTIME_ACTUAL',{'flag_present':True})
rtpid=services['km3-rt-controller.service']['MainPID'];threads=[]
for task in Path('/proc/'+rtpid+'/task').iterdir():
 tid=int(task.name);threads.append({'tid':tid,'comm':(task/'comm').read_text().strip(),'policy':os.sched_getscheduler(tid),'priority':os.sched_getparam(tid).sched_priority,'cpus':sorted(os.sched_getaffinity(tid))})
assert any(t['policy']==os.SCHED_FIFO and t['priority']==90 and t['cpus']==[4,5,6,7] for t in threads)
emit('ACTUAL_THREAD_SCHEDULING',threads)
for iface in ['can0','can1']:
 net=Path('/sys/class/net/'+iface);assert (net/'operstate').read_text().strip()=='down' and (net/'statistics/tx_packets').read_text().strip()=='0';assert not int((net/'flags').read_text().strip(),16)&1
 emit('CAN',{'iface':iface,'operstate':'down','tx_packets':0,'up_flag':False})
assert hashlib.sha256(Path('/etc/systemd/system/km3-can.service').read_bytes()).hexdigest()=='6ead1debe9fd050f8258712a5ffa5be4bbdd11f8adba16c01d68cc46157fb0dc'
account=pwd.getpwnam('km3');logs=Path(cfg['storage']['data_root'])/'logs';st=logs.stat();assert (st.st_uid,st.st_gid,stat.S_IMODE(st.st_mode))==(account.pw_uid,account.pw_gid,0o700)
for unit in units:
 path=logs/(unit.removesuffix('.service')+'.log');st=path.stat();assert stat.S_ISREG(st.st_mode) and st.st_nlink==1 and st.st_uid==account.pw_uid and st.st_gid==account.pw_gid and not st.st_mode&0o022
emit('PRIVATE_LOGS',{'directory':str(logs),'uid':account.pw_uid,'gid':account.pw_gid,'mode':'0700','four_log_files_owner_and_nonwritable_guard':True})
latch=Path(cfg['security'].get('estop_latch_file') or cfg['storage']['data_root']+'/state/estop-latch.json');assert not latch.is_symlink();l=json.loads(latch.read_text());assert l['version']==1 and l['state']=='latched' and 'shutdown' in l['reasons'];s=latch.stat();assert (s.st_uid,s.st_gid,stat.S_IMODE(s.st_mode))==(account.pw_uid,account.pw_gid,0o600)
emit('FIRSTBOOT_LATCH',{'path':str(latch),'version':l['version'],'state':l['state'],'updated_us':l['updated_us'],'reasons':l['reasons'],'uid':s.st_uid,'gid':s.st_gid,'mode':'0600'})
# Inspect State.message.status from the authoritative protobuf field numbers.
# SUB receives only the local PUB state stream; it never opens a command socket or sends a Request.
def varint(data,pos):
 value=0
 for n in range(10):
  assert pos<len(data);b=data[pos];pos+=1;value|=(b&127)<<(7*n)
  if not b&128:return value,pos
 raise AssertionError('oversized varint')
def fields(data):
 assert len(data)<=1024*1024;result={};pos=0
 while pos<len(data):
  key,pos=varint(data,pos);number,wire=key>>3,key&7;assert number>0
  if wire==0:value,pos=varint(data,pos)
  elif wire==2:
   size,pos=varint(data,pos);assert size<=len(data)-pos;value=data[pos:pos+size];pos+=size
  elif wire in (1,5):
   size=8 if wire==1 else 4;assert size<=len(data)-pos;value=data[pos:pos+size];pos+=size
  else:raise AssertionError('unsupported wire type')
  result.setdefault(number,[]).append(value)
 return result
def one(parsed,n,default=None):
 if n not in parsed:assert default is not None;return default
 assert len(parsed[n])==1;return parsed[n][0]
endpoint=cfg['ipc']['state_endpoint'];assert endpoint.startswith('ipc:///') and '..' not in endpoint
path=Path(endpoint[6:]);assert stat.S_ISSOCK(path.lstat().st_mode)
for parent in [path,*path.parents]:assert not parent.is_symlink()
z=ctypes.CDLL(ctypes.util.find_library('zmq'))
z.zmq_ctx_new.restype=ctypes.c_void_p;z.zmq_socket.argtypes=[ctypes.c_void_p,ctypes.c_int];z.zmq_socket.restype=ctypes.c_void_p
z.zmq_setsockopt.argtypes=[ctypes.c_void_p,ctypes.c_int,ctypes.c_void_p,ctypes.c_size_t];z.zmq_connect.argtypes=[ctypes.c_void_p,ctypes.c_char_p];z.zmq_recv.argtypes=[ctypes.c_void_p,ctypes.c_void_p,ctypes.c_size_t,ctypes.c_int];z.zmq_getsockopt.argtypes=[ctypes.c_void_p,ctypes.c_int,ctypes.c_void_p,ctypes.POINTER(ctypes.c_size_t)];z.zmq_close.argtypes=[ctypes.c_void_p];z.zmq_ctx_term.argtypes=[ctypes.c_void_p]
context=z.zmq_ctx_new();assert context;sub=z.zmq_socket(context,2);assert sub
try:
 for option,value in [(17,0),(27,5000),(24,4)]:
  setting=ctypes.c_int(value);assert z.zmq_setsockopt(sub,option,ctypes.byref(setting),ctypes.sizeof(setting))==0
 maximum=ctypes.c_int64(1024*1024);assert z.zmq_setsockopt(sub,22,ctypes.byref(maximum),ctypes.sizeof(maximum))==0
 assert z.zmq_setsockopt(sub,6,ctypes.c_char_p(b''),0)==0 and z.zmq_connect(sub,endpoint.encode())==0
 rows=[]
 for index in range(3):
  buffer=ctypes.create_string_buffer(1024*1024);size=z.zmq_recv(sub,buffer,len(buffer),0);assert 0<size<=len(buffer)
  more=ctypes.c_int();more_size=ctypes.c_size_t(ctypes.sizeof(more));assert z.zmq_getsockopt(sub,13,ctypes.byref(more),ctypes.byref(more_size))==0 and more.value==0
  state=fields(buffer.raw[:size]);message=fields(one(state,1));assert one(message,1)==0x0200;status=fields(one(message,14))
  row={'device_id':one(status,1).decode(),'mode':one(status,3).decode(),'boot_id':one(status,11).decode(),'sequence':one(state,4),'sample_seq':one(status,12),'sample_mono_us':one(status,13),'received_mono_us':one(status,14),'driver_submit_count':one(state,2,0),'driver_dispatch_count':one(state,14,0),'stop_request_count':one(state,3,0)}
  assert row['device_id']=='km3-test-17362708709642891524' and row['mode']=='estop' and uuid.UUID(row['boot_id']).version==4 and row['sequence']==row['sample_seq'] and 0<=time.monotonic_ns()//1000-row['sample_mono_us']<=2000000
  if rows:assert row['boot_id']==rows[-1]['boot_id'] and row['sequence']>rows[-1]['sequence']
  rows.append(row)
 emit('FRESH_PASSIVE_STATE',rows)
finally:
 z.zmq_close(sub);z.zmq_ctx_term(context)
timer='km3-m7-p1-rollback-m7-p1-20261109.timer';assert run(['systemctl','is-active',timer])=='active'
elapse=run(['systemctl','show',timer,'-p','NextElapseUSecMonotonic','--value']);units={'d':86400,'h':3600,'min':60,'s':1,'ms':.001,'us':.000001};due=sum(float(v)*units[u] for v,u in re.findall(r'([0-9.]+)(min|ms|us|d|h|s)',elapse));left=due-time.monotonic();emit('ROLLBACK_REMAINS_QUEUED',{'timer':timer,'remaining_seconds':round(left,3),'cancelled':False});assert left>0
emit('POSTDEPLOY_ACCEPTANCE',{'rc':0,'actual_mode':'estop','firstboot_persistent_latch':True,'four_hashes_match':True,'fifo90_cpu4_7':True,'CAN_DOWN_TX0':True,'SYNC':False,'timer_still_active':True})

meta=json.loads(Path('/data/km3-m7-p1-rollback-m7-p1-20261109/snapshot.json').read_bytes())
k=Path(cfg['security']['device_key_file']);s=k.lstat();m=meta['key_metadata'];assert stat.S_ISREG(s.st_mode) and s.st_nlink==1 and (s.st_dev,s.st_ino)==(m['dev'],m['ino']) and (s.st_uid,s.st_gid,stat.S_IMODE(s.st_mode))==(0,999,0o640)
for p in [k,*k.parents]:
 t=p.lstat();assert not p.is_symlink() and t.st_uid==0 and not t.st_mode&0o022
emit('PRIVATE_KEY_METADATA_ONLY',{'uid':s.st_uid,'gid':s.st_gid,'mode':'0640','same_inode':True,'nlink':s.st_nlink,'strict_ancestors':True,'bytes_read':False})
t=Path(cfg['security']['authorized_users_file']);s=t.lstat();assert stat.S_ISREG(s.st_mode) and s.st_nlink==1 and (s.st_uid,s.st_gid,stat.S_IMODE(s.st_mode))==(0,999,0o640)
for p in [t,*t.parents]:
 u=p.lstat();assert not p.is_symlink() and u.st_uid==0 and not u.st_mode&0o022
emit('TRUST_METADATA_ONLY',{'uid':s.st_uid,'gid':s.st_gid,'mode':'0640','nlink':s.st_nlink,'bytes_read':False})
connections=run(['ss','-tn','state','established','sport',':8888']);assert '192.168.144.11:' in connections
listener=run(['ss','-ltn','sport',':8888']);assert '192.168.144.10:8888' in listener
emit('P1_DIRECT_LISTEN_PEER',{'listener':'192.168.144.10:8888','peer':'192.168.144.11','fresh_local_PUB_proven':True})
