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

EXPECTED = {'km3-rt-controller': '6c404ba46fe6821dd343d16d0adb2cd5b4d562ddff0a71a70b23d92491c9ab01',
            'km3-core': '5e04ab2531886fefd0ad3b3080af958e166927c7eb8272ccea3f257fa7fb4a51',
            'km3-video': '701aae44014b7bf8a32bee9bbbe39b919e289d7a16f4b67c3d5044b5f5735222',
            'km3-clear-estop-latch': 'ac8abf77ee3c9aa0ca448198ef69a43513533df3e9feff8fef22dc8e1dc0a8c7'}

def emit(kind, value):
    print(kind+' '+json.dumps(value),flush=True)

def run(argv):
    r=subprocess.run(argv,text=True,capture_output=True,timeout=20)
    emit('COMMAND',{'argv':argv,'rc':r.returncode,'stdout':r.stdout,'stderr':r.stderr});r.check_returncode();return r.stdout.strip()

assert Path('/proc/device-tree/serial-number').read_text().strip('\0\n')=='f0f4bb9470d87104'
assert Path('/proc/sys/kernel/random/boot_id').read_text().strip()=='cc2ae7fd-f426-4b7c-9c2a-5648bfd8cec3'
assert 'dev eth0' in run(['ip','route','get',os.environ['SSH_CONNECTION'].split()[0]])
current=Path('/opt/km3/current');assert current.is_symlink() and os.readlink(current)=='releases/m7-p0-20261109'
release=current.resolve();actual={name:hashlib.sha256((release/name).read_bytes()).hexdigest() for name in EXPECTED};assert actual==EXPECTED
emit('CURRENT_FOUR_SHA256',{'current':os.readlink(current),'sha256':actual})
count=0
for path in [release,*release.rglob('*')]:
 s=path.lstat();assert not path.is_symlink() and s.st_uid==0 and s.st_gid==0 and not s.st_mode&0o022
 if path.is_dir():assert stat.S_IMODE(s.st_mode)==0o755
 count+=1
assert stat.S_IMODE((release/'km3-clear-estop-latch').stat().st_mode)==0o755
emit('ROOT_IMMUTABLE_RELEASE',{'checked_paths':count,'uid':0,'gid':0,'directories_mode':'0755','group_or_other_writable':False})
cfgbytes=Path('/etc/km3/device.json').read_bytes();assert hashlib.sha256(cfgbytes).hexdigest()=='5f616957c0230bcfbf4b3ada3838bea1e0beed417c68b1c46ab52ecbdafd7b7a';cfg=json.loads(cfgbytes);assert cfg['network']['sync_enabled'] is False
emit('SITE_CONFIG',{'sha256':hashlib.sha256(cfgbytes).hexdigest(),'modified':False,'sync_enabled':False})
units=['km3-can.service','km3-rt-controller.service','km3-core.service','km3-video.service'];services={}
for unit in units:
 text=run(['systemctl','show',unit,'-p','ActiveState','-p','SubState','-p','UnitFileState','-p','MainPID']);s=dict(line.split('=',1) for line in text.splitlines() if '=' in line);assert s['ActiveState']=='active' and s['UnitFileState']=='enabled';services[unit]=s
assert services['km3-can.service']['SubState']=='exited'
for name in ['km3-rt-controller','km3-core','km3-video']:
 pid=services[name+'.service']['MainPID'];assert hashlib.sha256(Path('/proc/'+pid+'/exe').read_bytes()).hexdigest()==EXPECTED[name]
emit('ACTIVE_PROCESSES_MATCH_RELEASE',services)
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
latch=Path(cfg['security'].get('estop_latch_file') or cfg['storage']['data_root']+'/state/estop-latch.json');assert not latch.is_symlink();l=json.loads(latch.read_text());assert l['version']==1 and l['state']=='latched' and 'missing_or_invalid_state' in l['reasons'];s=latch.stat();assert (s.st_uid,s.st_gid,stat.S_IMODE(s.st_mode))==(account.pw_uid,account.pw_gid,0o600)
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
timer='km3-m7-p0-rollback-m7-p0-20261109.timer';assert run(['systemctl','is-active',timer])=='active'
elapse=run(['systemctl','show',timer,'-p','NextElapseUSecMonotonic','--value']);units={'d':86400,'h':3600,'min':60,'s':1,'ms':.001,'us':.000001};due=sum(float(v)*units[u] for v,u in re.findall(r'([0-9.]+)(min|ms|us|d|h|s)',elapse));left=due-time.monotonic();emit('ROLLBACK_REMAINS_QUEUED',{'timer':timer,'remaining_seconds':round(left,3),'cancelled':False});assert left>0
emit('POSTDEPLOY_ACCEPTANCE',{'rc':0,'actual_mode':'estop','firstboot_persistent_latch':True,'four_hashes_match':True,'fifo90_cpu4_7':True,'CAN_DOWN_TX0':True,'SYNC':False,'timer_still_active':True})
