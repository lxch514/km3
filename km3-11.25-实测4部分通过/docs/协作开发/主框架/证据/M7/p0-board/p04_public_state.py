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

import argparse
args_parser=argparse.ArgumentParser()
args_parser.add_argument('--mode',choices=['estop','mock'],default='estop')
args_parser.add_argument('--require-reason',action='append',default=[])
args=args_parser.parse_args()
def emit(kind,value):print(kind+' '+json.dumps(value),flush=True)
def command(argv):
 r=subprocess.run(argv,text=True,capture_output=True,timeout=20);emit('COMMAND',{'argv':argv,'rc':r.returncode,'stdout':r.stdout,'stderr':r.stderr});r.check_returncode();return r.stdout.strip()
assert Path('/proc/device-tree/serial-number').read_text().strip('\0\n')=='f0f4bb9470d87104'
assert Path('/proc/sys/kernel/random/boot_id').read_text().strip()=='cc2ae7fd-f426-4b7c-9c2a-5648bfd8cec3'
assert os.readlink('/opt/km3/current')=='releases/m7-p0-20261109'
config_bytes=Path('/etc/km3/device.json').read_bytes();assert hashlib.sha256(config_bytes).hexdigest()=='5f616957c0230bcfbf4b3ada3838bea1e0beed417c68b1c46ab52ecbdafd7b7a';cfg=json.loads(config_bytes);assert cfg['network']['sync_enabled'] is False
software={b['logical'] for b in cfg.get('bus',{}).get('mock',[]) if b.get('protocol')=='software' and b.get('device','').startswith('software:')}
assert cfg.get('instances') and all(i.get('model') in ('mock_thruster','mock_climber') and i.get('bus') in software for i in cfg['instances'])
emit('CONFIG_GUARDS',{'sha256':hashlib.sha256(config_bytes).hexdigest(),'SYNC':False,'only_software_mock_instances':True,'instance_count':len(cfg['instances'])})
for name in ['can0','can1']:
 net=Path('/sys/class/net/'+name);assert (net/'operstate').read_text().strip()=='down' and (net/'statistics/tx_packets').read_text().strip()=='0' and not int((net/'flags').read_text().strip(),16)&1;emit('CAN',{'iface':name,'down':True,'tx_packets':0})
helper=Path('/opt/km3/current').resolve()/'km3-clear-estop-latch';assert hashlib.sha256(helper.read_bytes()).hexdigest()=='ac8abf77ee3c9aa0ca448198ef69a43513533df3e9feff8fef22dc8e1dc0a8c7'
for path in [helper,*helper.parents]:
 st=path.lstat();assert not path.is_symlink() and st.st_uid==0 and st.st_gid==0 and not st.st_mode&0o022
assert stat.S_IMODE(helper.stat().st_mode)==0o755
emit('ROOT_HELPER',{'path':str(helper),'sha256':hashlib.sha256(helper.read_bytes()).hexdigest(),'root_immutable_parents':True,'mode':'0755'})
pid=command(['systemctl','show','km3-rt-controller.service','-p','MainPID','--value']);assert pid.isdigit() and int(pid)>0
assert hashlib.sha256(Path('/proc/'+pid+'/exe').read_bytes()).hexdigest()=='6c404ba46fe6821dd343d16d0adb2cd5b4d562ddff0a71a70b23d92491c9ab01'
threads=[]
for t in Path('/proc/'+pid+'/task').iterdir():
 tid=int(t.name);threads.append({'tid':tid,'policy':os.sched_getscheduler(tid),'priority':os.sched_getparam(tid).sched_priority,'cpus':sorted(os.sched_getaffinity(tid))})
assert any(t['policy']==os.SCHED_FIFO and t['priority']==90 and t['cpus']==[4,5,6,7] for t in threads)
emit('RT_PROCESS',{'pid':pid,'threads':threads})
latch=Path(cfg['security'].get('estop_latch_file') or cfg['storage']['data_root']+'/state/estop-latch.json');assert not latch.is_symlink();raw=latch.read_bytes();l=json.loads(raw);account=pwd.getpwnam('km3');info=latch.stat();parent=latch.parent.stat();assert (info.st_uid,info.st_gid,stat.S_IMODE(info.st_mode))==(account.pw_uid,account.pw_gid,0o600);assert (parent.st_uid,parent.st_gid,stat.S_IMODE(parent.st_mode))==(account.pw_uid,account.pw_gid,0o700)
assert l['version']==1 and l['state']==('latched' if args.mode=='estop' else 'running');assert all(reason in l['reasons'] for reason in args.require_reason)
emit('LATCH',{'path':str(latch),'sha256':hashlib.sha256(raw).hexdigest(),'state':l['state'],'updated_us':l['updated_us'],'reasons':l['reasons'],'uid':info.st_uid,'gid':info.st_gid,'mode':'0600'})
audit=Path(str(latch)+'.audit.jsonl')
if audit.exists():
 assert not audit.is_symlink();s=audit.stat();assert s.st_uid==0 and stat.S_IMODE(s.st_mode)==0o600;data=audit.read_bytes();emit('AUDIT_BASELINE',{'exists':True,'sha256':hashlib.sha256(data).hexdigest(),'record_count':len(data.splitlines()),'uid':s.st_uid,'mode':'0600'})
else:emit('AUDIT_BASELINE',{'exists':False,'record_count':0})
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
  assert row['device_id']=='km3-test-17362708709642891524' and row['mode']==args.mode and uuid.UUID(row['boot_id']).version==4 and row['sequence']==row['sample_seq'] and 0<=time.monotonic_ns()//1000-row['sample_mono_us']<=2000000
  if rows:assert row['boot_id']==rows[-1]['boot_id'] and row['sequence']>rows[-1]['sequence']
  rows.append(row)
 emit('FRESH_PASSIVE_STATE',rows)
finally:
 z.zmq_close(sub);z.zmq_ctx_term(context)
assert command(['systemctl','show','km3-rt-controller.service','-p','MainPID','--value'])==pid
emit('P04_PUBLIC_VERIFICATION',{'rc':0,'mode':args.mode,'pid_stable_during_samples':True,'read_only':True})
