import hashlib,json,os,stat,subprocess
from pathlib import Path
print('READONLY_BOARD')
def meta(path):
 s=path.lstat();return dict(path=str(path),uid=s.st_uid,gid=s.st_gid,mode=oct(stat.S_IMODE(s.st_mode)),nlink=s.st_nlink,kind='symlink' if stat.S_ISLNK(s.st_mode) else 'regular' if stat.S_ISREG(s.st_mode) else 'directory' if stat.S_ISDIR(s.st_mode) else 'other')
def chain(raw):
 p=Path(raw);assert p.is_absolute() and '..' not in p.parts
 out=[]
 for n in [p,*p.parents]:
  m=meta(n);out.append(m)
  if m['kind']=='symlink':break
 return out
cfgp=Path('/etc/km3/device.json');raw=cfgp.read_bytes();cfg=json.loads(raw)
print(json.dumps({'serial':Path('/proc/device-tree/serial-number').read_text().strip('\0\n'),'boot':Path('/proc/sys/kernel/random/boot_id').read_text().strip(),'current':os.readlink('/opt/km3/current'),'config_sha256':hashlib.sha256(raw).hexdigest(),'config_metadata':meta(cfgp),'selected':{'network':{k:cfg['network'].get(k) for k in ['sync_enabled','direct_allowed_peers','heartbeat_interval_ms','heartbeat_timeout_ms','direct_takeover_idle_ms']},'command':{k:cfg.get('command',{}).get(k) for k in ['timeout_max_ms','future_skew_ms']},'data_root':cfg['storage']['data_root']}}))
for key in ['device_key_file','authorized_users_file']:
 path=cfg['security'][key];assert path
 # STAT ONLY. Never open/read/hash either security file.
 entries=chain(path);leaf=entries[0]
 compatible=all(e['uid']==0 and not int(e['mode'],8)&0o022 and e['kind']!='symlink' for e in entries) and leaf['kind']=='regular' and leaf['nlink']==1 and int(leaf['mode'],8) in (0o600,0o640)
 print(json.dumps({'security_field':key,'metadata_only':True,'strict_loader_compatible':compatible,'chain':entries}))
for key,default in [('replay_state_file','/state/replay.json'),('estop_latch_file','/state/estop-latch.json')]:
 path=Path(cfg['security'].get(key) or cfg['storage']['data_root']+default);assert not path.is_symlink();raw=path.read_bytes()
 print(json.dumps({'nonsecret_state':key,'metadata':meta(path),'size':len(raw),'sha256':hashlib.sha256(raw).hexdigest()}))
for iface in ['can0','can1']:
 p=Path('/sys/class/net')/iface
 print(json.dumps({'CAN':iface,'operstate':(p/'operstate').read_text().strip(),'flags':(p/'flags').read_text().strip(),'tx_packets':(p/'statistics/tx_packets').read_text().strip()}))
for argv in [['systemctl','show','km3-rt-controller','km3-core','km3-video','km3-can','-p','Id','-p','ActiveState','-p','SubState'],['ip','-4','addr','show','dev','eth1'],['ip','-4','route','show','default'],['ss','-tn','state','established','sport',':8888'],['systemctl','list-timers','--all','--no-pager','km3-m7-*']]:
 r=subprocess.run(argv,text=True,capture_output=True,timeout=20);print(json.dumps({'argv':argv,'rc':r.returncode,'stdout':r.stdout,'stderr':r.stderr}));r.check_returncode()
