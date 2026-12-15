#!/usr/bin/env python3
"""Exact single-use M8 cutover. Remote staging/execution requires separate root GO."""
import argparse, datetime, hashlib, ipaddress, json, os, re, shlex, stat, subprocess, time
from pathlib import Path
STAGE=Path('/data/km3-maintenance/m8-cutover-20261110-01')
TIMER='km3-m8-eth0-reconnect-20261110-01'
COLLECTOR='km3-m8-cutover-collector-20261110-01'
SERVICES=['km3-rt-controller','km3-core','km3-video','km3-can']
CONFIG_SHA='44aaeaa2d7c7f3728cb2d93d18ce4f888dcaace73a0ebebfc89da4360f1f50c6'
BOOT='cc2ae7fd-f426-4b7c-9c2a-5648bfd8cec3'
SERIAL='f0f4bb9470d87104'
UUIDS={'eth0':'dd5206f4-843a-358a-8794-8a26b7268285','usb0':'30ce1dfc-bc64-5a2d-9ee8-cd877d7c30fb'}
IPS={'eth0':[('192.168.0.246',23)],'eth1':[('192.168.144.10',24)],'usb0':[('192.168.43.100',24)]}

def need(ok, code):
 if not ok: raise ValueError(code)
def stamp(): return {'utc':datetime.datetime.now(datetime.timezone.utc).isoformat(),'epoch':time.time(),'monotonic_ns':time.monotonic_ns()}
def run(argv, timeout=4, check=True):
 try:
  p=subprocess.run(argv,capture_output=True,text=True,timeout=timeout)
  obj={'argv':argv,'rc':p.returncode,'stdout':p.stdout,'stderr':p.stderr}
 except subprocess.TimeoutExpired:
  obj={'argv':argv,'rc':124,'stdout':'','stderr':'TIMEOUT'}
 if check: need(obj['rc']==0,'COMMAND_FAILED:'+argv[0])
 return obj

def data(argv): return json.loads(run(argv)['stdout'])
def secure_stage():
 for p in [STAGE,*STAGE.parents]:
  s=p.lstat();need(stat.S_ISDIR(s.st_mode) and s.st_uid==0 and s.st_gid==0 and not s.st_mode&0o022 and not p.is_symlink(),'UNSAFE_STAGE')
 for name in ['board_cutover.py','server-ip.json']:
  p=STAGE/name;s=p.lstat();need(stat.S_ISREG(s.st_mode) and s.st_uid==0 and s.st_gid==0 and s.st_nlink==1 and stat.S_IMODE(s.st_mode)==0o600 and not p.is_symlink(),'UNSAFE_INPUT')

def safety():
 cfg=Path('/etc/km3/device.json').read_bytes()
 need(hashlib.sha256(cfg).hexdigest()==CONFIG_SHA,'CONFIG_DRIFT')
 need(json.loads(cfg)['network']['sync_enabled'] is False,'SYNC_ENABLED')
 for name in ['can0','can1']:
  p=Path('/sys/class/net')/name
  need(not int((p/'flags').read_text(),16)&1 and int((p/'statistics/tx_packets').read_text())==0,'CAN_GUARD')
 r=run(['systemctl','show',*SERVICES,'-p','ActiveState','-p','UnitFileState'])['stdout']
 need(r.splitlines().count('ActiveState=active')==4 and r.splitlines().count('UnitFileState=enabled')==4,'SERVICE_GUARD')
 return True

def modem_and_at():
 root=Path('/sys/devices/platform/usbdrd3_1/fc400000.usb/xhci-hcd.4.auto/usb5/5-1/5-1.3')
 m=data(['mmcli','-m','0','-J'])['modem'];g=m['generic']
 selected={k:g.get(k) for k in ['device','primary-port','state','power-state']}
 selected['registration-state']=m.get('3gpp',{}).get('registration-state')
 need(selected=={'device':str(root),'primary-port':'ttyUSB2','state':'registered','power-state':'on','registration-state':'home'},'MODEM_DRIFT')
 ports={}
 for tty in Path('/sys/class/tty').glob('ttyUSB*'):
  q=tty/'device'
  if q.exists() and root in q.resolve().parents:
   need((q/'driver').resolve()==Path('/sys/bus/usb-serial/drivers/option1'),'AT_DRIVER_DRIFT')
   ports[tty.name]={'path':str(q.resolve()),'driver':str((q/'driver').resolve())}
 need(len(ports)==3,'AT_PORT_COUNT_DRIFT')
 return {'modem':selected,'at_paths':ports}

def preflight():
 need(Path('/proc/sys/kernel/random/boot_id').read_text().strip()==BOOT,'BOOT_DRIFT')
 need(Path('/sys/firmware/devicetree/base/serial-number').read_bytes().rstrip(b'\x00').decode()==SERIAL,'SERIAL_DRIFT')
 safety();modem_and_at()
 for iface,want in IPS.items():
  rows=data(['ip','-j','-4','addr','show','dev',iface])
  need([(a['local'],a['prefixlen']) for d in rows for a in d.get('addr_info',[]) if a['scope']=='global']==want,'ADDRESS_DRIFT:'+iface)
 for iface,uuid in UUIDS.items(): need(run(['nmcli','-g','GENERAL.CON-UUID','device','show',iface])['stdout'].strip()==uuid,'UUID_DRIFT')
 routes=data(['ip','-j','-4','route','show','default'])
 need(sorted((r['dev'],r.get('gateway'),r.get('metric',0)) for r in routes)==[('eth0','192.168.1.1',100),('usb0','192.168.43.1',700)],'DEFAULT_DRIFT')
 return {'guards':True,**modem_and_at(),**stamp()}

def raw_timer(deadline, events, now):
 d=shlex.split(deadline);e=shlex.split(events)
 need(len(d)==2 and d[0]=='t' and re.fullmatch(r'[0-9]{1,20}',d[1]),'DEADLINE_SCHEMA')
 need(len(e)==5 and e[:3]==['a(stt)','1','OnActiveUSec'] and e[3]=='180000000' and e[4]==d[1],'TIMER_EVENTS')
 need(int(d[1])<=2**64-1,'DEADLINE_RANGE')
 remaining=int(d[1])*1000-now
 need(170_000_000_000<=remaining<=190_000_000_000,'DEADLINE_MARGIN')
 return remaining/1e9

def verify_timer(io=run, clock=time.monotonic_ns):
 s=io(['systemctl','show',TIMER+'.timer','-p','ActiveState','-p','SubState'])['stdout']
 need(set(s.splitlines())=={'ActiveState=active','SubState=waiting'},'TIMER_NOT_WAITING')
 obj='/org/freedesktop/systemd1/unit/'+''.join(c if c.isascii() and c.isalnum() else '_'+format(ord(c),'02x') for c in TIMER+'.timer')
 prefix=['busctl','get-property','org.freedesktop.systemd1',obj,'org.freedesktop.systemd1.Timer']
 d=io(prefix+['NextElapseUSecMonotonic'])['stdout']; e=io(prefix+['TimersMonotonic'])['stdout']
 remaining=raw_timer(d,e,clock())
 # Compare the complete executable/argv identity; never accept substring-only matches.
 ex=io(['systemctl','show',TIMER+'.service','-p','ExecStart','--value'])['stdout'].strip()
 need(re.fullmatch(r'\{ path=/usr/bin/nmcli ; argv\[\]=/usr/bin/nmcli --wait 30 device connect eth0 ; ignore_errors=no ; start_time=\[n/a\] ; stop_time=\[n/a\] ; pid=0 ; code=\(null\) ; status=0/0 \}',ex) is not None,'RECOVERY_EXEC_MISMATCH')
 return {'deadline_raw':d,'events_raw':e,'remaining_seconds':remaining,'exec_start':ex}

def arm_disconnect(io=run, guard=preflight, clock=time.monotonic_ns, consume=None):
 guard()
 need(io(['systemctl','is-active',COLLECTOR+'.service'])['stdout'].strip()=='active','COLLECTOR_NOT_ACTIVE')
 io(['systemd-run','--unit='+TIMER,'--on-active=180s','--timer-property=AccuracySec=1s','/usr/bin/nmcli','--wait','30','device','connect','eth0'])
 proof=verify_timer(io,clock)
 guard()
 # Read raw timer again immediately before consuming the single disconnect.
 proof=verify_timer(io,clock)
 if consume: consume(proof)
 # A timeout or lost SSH is an uncertain one-shot outcome; caller MUST NOT retry.
 return io(['nmcli','--wait','10','device','disconnect','eth0'],timeout=14,check=False)

def sockets(ips):
 pid=run(['systemctl','show','km3-core','-p','MainPID','--value'])['stdout'].strip();need(pid.isdecimal() and int(pid)>0,'CORE_PID')
 inodes=set()
 for fd in (Path('/proc')/pid/'fd').iterdir():
  try:
   m=re.fullmatch(r'socket:\[([0-9]+)\]',os.readlink(fd))
   if m: inodes.add(m[1])
  except FileNotFoundError: pass
 out=[]
 for line in (Path('/proc')/pid/'net/tcp').read_text().splitlines()[1:]:
  p=line.split()
  if p[3]!='01' or p[9] not in inodes: continue
  lh,lp=p[1].split(':');rh,rp=p[2].split(':')
  peer=str(ipaddress.IPv4Address(bytes.fromhex(rh)[::-1]));local=str(ipaddress.IPv4Address(bytes.fromhex(lh)[::-1]))
  if peer in ips and int(rp,16)==443: out.append({'pid':int(pid),'local':local,'local_port':int(lp,16),'peer':peer,'peer_port':443,'state':'ESTABLISHED'})
 return out

def collect():
 secure_stage();ips=json.loads((STAGE/'server-ip.json').read_text());need(ips and all(ipaddress.ip_address(x).version==4 for x in ips),'IP_SCHEMA')
 fd=os.open(STAGE/'collector.jsonl',os.O_WRONLY|os.O_CREAT|os.O_EXCL|os.O_NOFOLLOW,0o600)
 start=time.monotonic();end=start+240
 with os.fdopen(fd,'w') as out:
  for i in range(240):
   if time.monotonic()>=end: break
   event={'sample':i,**stamp(),'commands':[]}
   for argv in [['ip','-j','-4','addr','show'],['ip','-j','-4','route','show','default'],*[['ip','-j','-4','route','get',ip] for ip in ips],['systemctl','show',*SERVICES,'-p','ActiveState']]:
    event['commands'].append(run(argv,timeout=min(2,max(.01,end-time.monotonic())),check=False))
   try: event['core_443']=sockets(ips);event['safety']=safety()
   except Exception as exc: event['sample_error']=type(exc).__name__+':'+str(exc)[:120]
   event['can']={n:{'flags':(Path('/sys/class/net')/n/'flags').read_text().strip(),'tx_packets':(Path('/sys/class/net')/n/'statistics/tx_packets').read_text().strip()} for n in ['can0','can1']}
   if i%10==0:
    r=run(['mmcli','-m','0','-J'],timeout=2,check=False)
    event['modem_rc']=r['rc']
    if r['rc']==0:
     m=json.loads(r['stdout'])['modem'];g=m['generic'];event['modem']={k:g.get(k) for k in ['device','primary-port','state','power-state']};event['modem']['registration-state']=m.get('3gpp',{}).get('registration-state')
    try:event.update(modem_and_at())
    except Exception as exc:event['modem_at_guard_error']=type(exc).__name__+':'+str(exc)[:120]
   out.write(json.dumps(event)+'\n');out.flush()
   time.sleep(max(0,min(end-time.monotonic(),start+i+1-time.monotonic())))

def consume(proof):
 fd=os.open(STAGE/'disconnect-consumed.json',os.O_WRONLY|os.O_CREAT|os.O_EXCL|os.O_NOFOLLOW,0o600)
 with os.fdopen(fd,'w') as out: json.dump({**stamp(),'timer_proof':proof},out);out.flush();os.fsync(out.fileno())
 fd=os.open(STAGE,os.O_RDONLY|os.O_DIRECTORY);os.fsync(fd);os.close(fd)

def main():
 p=argparse.ArgumentParser();p.add_argument('mode',choices=['preflight','collect','arm-disconnect']);a=p.parse_args()
 if a.mode=='preflight': print(json.dumps(preflight()))
 elif a.mode=='collect': collect()
 else:
  secure_stage();need(not (STAGE/'disconnect-consumed.json').exists(),'ALREADY_CONSUMED')
  print(json.dumps(arm_disconnect(consume=consume)),flush=True)
if __name__=='__main__': main()
