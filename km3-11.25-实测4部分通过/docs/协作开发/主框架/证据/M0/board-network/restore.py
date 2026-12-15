#!/usr/bin/env python3
import datetime,json,pathlib,subprocess,time,signal,sys
base=pathlib.Path(__file__).resolve().parent
stamp=datetime.datetime.now(datetime.timezone.utc).strftime('%Y%m%dT%H%M%SZ')
ssh=['ssh','-o','BatchMode=yes','-o','ConnectTimeout=5','-o','ConnectionAttempts=1','-o','ServerAliveInterval=3','-o','ServerAliveCountMax=2','root@192.168.0.246']
log=(base/'restore.log').open('x',buffering=1)
def run(args,stdin=None,timeout=20):
 log.write('\nUTC '+datetime.datetime.now(datetime.timezone.utc).isoformat()+'\nCOMMAND '+json.dumps(args,ensure_ascii=False)+'\n')
 if stdin: log.write('STDIN\n'+stdin+'\n')
 try:
  r=subprocess.run(args,input=stdin,capture_output=True,text=True,timeout=timeout)
  log.write('STDOUT\n'+r.stdout+'\nSTDERR\n'+r.stderr+'\nEXIT_CODE '+str(r.returncode)+'\n');return r
 except subprocess.TimeoutExpired as e:
  log.write('TIMEOUT '+str(timeout)+'\nSTDOUT\n'+str(e.stdout)+'\nSTDERR\n'+str(e.stderr)+'\n');return None
backup=r'''import pathlib,subprocess,os,hashlib,json
root=pathlib.Path('/data/km3-maintenance/networkmanager-STAMP')
os.umask(0o077);root.mkdir(parents=True,exist_ok=False)
paths=['etc/NetworkManager','run/NetworkManager/system-connections','etc/netplan','etc/dnsmasq.conf','etc/dnsmasq.d','etc/systemd/system/multi-user.target.wants/NetworkManager.service','etc/systemd/system/dbus-org.freedesktop.NetworkManager.service']
paths=[p for p in paths if pathlib.Path('/'+p).exists()]
cmd=['tar','-C','/','-czf',str(root/'configuration-before.tar.gz'),'--']+paths
print('COMMAND',json.dumps(cmd));r=subprocess.run(cmd,capture_output=True,text=True);print(r.stdout,end='');print(r.stderr,end='');print('EXIT_CODE',r.returncode);r.check_returncode()
p=root/'configuration-before.tar.gz';print('BACKUP',str(p),'SHA256',hashlib.sha256(p.read_bytes()).hexdigest(),'MODE',oct(p.stat().st_mode&0o777))
for args in [['ip','-j','address','show'],['ip','-j','route','show'],['systemctl','show','NetworkManager','-p','ActiveState','-p','SubState','-p','UnitFileState']]:
 r=subprocess.run(args,capture_output=True,text=True);print('COMMAND',json.dumps(args),'EXIT_CODE',r.returncode);print(r.stdout,end='');print(r.stderr,end='')
(root/'backup-info.txt').write_text('Private backup retained on board. No connection secrets copied to development host.\n')
'''.replace('STAMP',stamp)
r=run(ssh+['python3 -'],backup)
if r is None or r.returncode:sys.exit('Backup failed; no service start attempted')
pingf=(base/'ping.log').open('x',buffering=1)
pingcmd=['ping','-D','-O','-i','1','192.168.0.246']
log.write('CONTINUOUS_PING_COMMAND '+json.dumps(pingcmd)+'\n')
ping=subprocess.Popen(pingcmd,stdout=pingf,stderr=subprocess.STDOUT,text=True)
start=time.monotonic();unit='km3-m0-networkmanager-'+stamp.lower()
try:
 run(ssh+['systemd-run --unit='+unit+' --description="KM3 M0 authorized NetworkManager recovery" /bin/systemctl enable --now NetworkManager'],timeout=18)
 sample='date -u --iso-8601=seconds; systemctl show NetworkManager -p ActiveState -p SubState -p UnitFileState; ip -j address show dev eth0; ip -j address show dev eth1; ip -j route show'
 success=False
 while time.monotonic()-start<300:
  r=run(ssh+[sample],timeout=min(15,max(1,300-(time.monotonic()-start))))
  success=r is not None and r.returncode==0 and 'ActiveState=active' in r.stdout
  print('elapsed_seconds',round(time.monotonic()-start,1),'ssh_rc',None if r is None else r.returncode,'NM_active',success,flush=True)
  if success and time.monotonic()-start>=60:break
  remaining=300-(time.monotonic()-start)
  if remaining>0:time.sleep(min(5,remaining))
 if not success:
  log.write('STOP: SSH/NM did not recover within 300 seconds. No additional board operations.\n');sys.exit(2)
 final=r'''python3 - <<'REMOTE'
import subprocess,pathlib,hashlib,json
for cmd in [['systemctl','show','NetworkManager','dnsmasq','km3-can','km3-core','km3-video','km3-rt-controller','-p','Id','-p','ActiveState','-p','SubState','-p','UnitFileState'],['systemctl','show','UNIT','-p','Id','-p','Result','-p','ExecMainStatus'],['nmcli','-f','GENERAL.STATE,GENERAL.CONNECTION,IP4.ADDRESS,IP4.GATEWAY,DHCP4.OPTION','device','show','eth0'],['nmcli','-g','connection.interface-name,connection.autoconnect,ipv4.method,ipv4.addresses,ipv4.never-default','connection','show','Wired connection 2'],['ip','-j','route','show'],['ip','-j','address','show']]:
 r=subprocess.run(cmd,capture_output=True,text=True);print('COMMAND',json.dumps(cmd),'EXIT_CODE',r.returncode);print(r.stdout,end='');print(r.stderr,end='')
for root in ['/etc/NetworkManager','/run/NetworkManager/system-connections','/etc/netplan','/etc/dnsmasq.d']:
 for p in sorted(pathlib.Path(root).rglob('*')):
  if p.is_file():print('SHA256',hashlib.sha256(p.read_bytes()).hexdigest(),str(p))
REMOTE'''.replace('UNIT',unit)
 r=run(ssh+[final]);sys.exit(0 if r and r.returncode==0 else 1)
finally:
 ping.send_signal(signal.SIGINT)
 try:ping.wait(timeout=5)
 except subprocess.TimeoutExpired:ping.kill();ping.wait()
 log.write('PING_EXIT_CODE '+str(ping.returncode)+'\n');pingf.close();log.close()
