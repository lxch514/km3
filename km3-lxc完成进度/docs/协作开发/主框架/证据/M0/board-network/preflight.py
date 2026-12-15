#!/usr/bin/env python3
"""Read-only SSH collection; secret connection fields never leave the board."""
import datetime,pathlib,subprocess,sys
base=pathlib.Path(__file__).resolve().parent
remote=r'''import configparser,pathlib,subprocess,json,hashlib
print('UTC',subprocess.check_output(['date','-u','--iso-8601=seconds'],text=True).strip())
for root in ['/etc/NetworkManager','/run/NetworkManager/system-connections','/etc/netplan','/etc/network','/etc/dnsmasq.d']:
 p=pathlib.Path(root)
 if not p.exists(): continue
 for f in sorted(p.rglob('*')):
  if not f.is_file(): continue
  data=f.read_bytes();print('SHA256',hashlib.sha256(data).hexdigest(),str(f))
  if f.suffix=='.nmconnection':
   c=configparser.ConfigParser(interpolation=None,strict=False);c.read_string(data.decode())
   print('SAFE_PROFILE',json.dumps({'file':str(f),'connection':{k:c.get('connection',k,fallback=None) for k in ['id','type','interface-name','autoconnect']},'ipv4':{k:c.get('ipv4',k,fallback=None) for k in ['method','address1','gateway','never-default']}},ensure_ascii=False))
  elif str(f).startswith('/etc/NetworkManager/') and 'system-connections/' not in str(f) and f.suffix in ['.conf']:
   c=configparser.ConfigParser(interpolation=None,strict=False);c.read_string(data.decode())
   for section in c.sections():
    for k in ['managed','unmanaged-devices','no-auto-default','plugins','match-device']:
     if c.has_option(section,k):print('SAFE_NM_SETTING',str(f),section,k,c.get(section,k))
for cmd in [['hostname'],['uname','-a'],['ip','-j','address','show'],['ip','-j','route','show'],['systemctl','show','NetworkManager','dnsmasq','km3-can','km3-core','km3-video','km3-rt-controller','-p','Id','-p','ActiveState','-p','SubState','-p','UnitFileState'],['findmnt','/data'],['systemctl','show','NetworkManager','-p','ExecStart','-p','FragmentPath']]:
 r=subprocess.run(cmd,capture_output=True,text=True);print('COMMAND',json.dumps(cmd),'RC',r.returncode);print(r.stdout,end='');print(r.stderr,end='')
'''
cmd=['ssh','-o','BatchMode=yes','-o','ConnectTimeout=8','-o','StrictHostKeyChecking=accept-new','root@192.168.0.246','python3 -']
r=subprocess.run(cmd,input=remote,text=True,capture_output=True)
log='UTC '+datetime.datetime.now(datetime.timezone.utc).isoformat()+'\nCOMMAND '+repr(cmd)+'\nREMOTE_STDIN\n'+remote+'\nSTDOUT\n'+r.stdout+'\nSTDERR\n'+r.stderr+'\nEXIT_CODE '+str(r.returncode)+'\n'
(base/'preflight.log').write_text(log);print(log);sys.exit(r.returncode)
