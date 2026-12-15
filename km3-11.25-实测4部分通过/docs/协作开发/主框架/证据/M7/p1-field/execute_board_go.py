import hashlib,json,shlex,subprocess,sys
from pathlib import Path
B=Path('/home/zakiu/km3-artifacts/M7/p1-field');E=Path('/home/zakiu/km3/docs/协作开发/主框架/证据/M7/p1-field')
SSH=['ssh','-o','BatchMode=yes','-o','StrictHostKeyChecking=yes','-o','UserKnownHostsFile=/home/zakiu/km3/docs/协作开发/主框架/证据/M6/B4-live-prep-015/root-known-hosts-001','-o','ConnectTimeout=10','root@192.168.0.246']
def call(name,command,data=None,timeout=120):
 r=subprocess.run(SSH+[command],input=data,capture_output=True,timeout=timeout)
 (E/name).write_text(json.dumps({'ssh':SSH,'remote_command':command if len(command)<5000 else 'reviewed deploy_board_remote.py SHA256 '+hashlib.sha256(Path('/home/zakiu/km3/tools/deploy_board_remote.py').read_bytes()).hexdigest()})+'\nRC '+str(r.returncode)+'\n'+r.stdout.decode()+r.stderr.decode())
 print(name,'RC',r.returncode,flush=True)
 if r.returncode:raise RuntimeError(name+' failed; preserve timer and inspect raw log')
 return r.stdout

def streamed(name,file,flags=[]):return call(name,shlex.join(['python3','-',*flags]),(B/file).read_bytes())

def source_call(name,src):return call(name,'python3 -',src.encode())

expected={'prepare_rollback.py':'6a9a7de97af1b34fe9e054832bd69a9bf026206c6a45149925db2d0ea3666d13','merge_config.py':'33905931ee712941b6bee6dd0bfce044e18e67a76fdbe19108e9c89d2125fa05','rollback.py':'a42cf2ee69dae5c6762a07663beeb5073c8ef43e002ed2e657eaf89929d7fd13'}
for n,h in expected.items():assert hashlib.sha256((B/n).read_bytes()).hexdigest()==h
blob=(B/'package.tar.gz').read_bytes();assert hashlib.sha256(blob).hexdigest()=='47c3915ea2ace19aeb7dd49a5e43fc4812590e2e65d4f93648a2a23d9c38dbe9'
sys.path.insert(0,'/home/zakiu/km3/tools');from deploy_board import source_identity
assert source_identity()['source_sha256']=='3cb7814106f6a3749b43ea843f998c2fed0c83f609922f73c3bdeda260cd96be'
streamed('live-before-readonly.log','readonly_board.py')
source_call('live-before-guards.log','''import hashlib,json,os,stat
from pathlib import Path
assert Path('/proc/device-tree/serial-number').read_text().strip('\\0\\n')=='f0f4bb9470d87104'
assert Path('/proc/sys/kernel/random/boot_id').read_text().strip()=='cc2ae7fd-f426-4b7c-9c2a-5648bfd8cec3'
assert os.readlink('/opt/km3/current')=='releases/m7-p0-20261109'
p=Path('/etc/km3/device.json');raw=p.read_bytes();assert hashlib.sha256(raw).hexdigest()=='5f616957c0230bcfbf4b3ada3838bea1e0beed417c68b1c46ab52ecbdafd7b7a';cfg=json.loads(raw)
assert not os.path.lexists('/opt/km3/releases/m7-p1-20261109')
assert cfg['network']['sync_enabled'] is False
software={b['logical'] for b in cfg.get('bus',{}).get('mock',[]) if b.get('protocol')=='software' and b.get('device','').startswith('software:')}
assert cfg['instances'] and all(i['model'] in ('mock_thruster','mock_climber') and i['bus'] in software for i in cfg['instances'])
k=Path(cfg['security']['device_key_file']);s=k.lstat();assert not k.is_symlink() and stat.S_ISREG(s.st_mode) and s.st_nlink==1 and (s.st_uid,s.st_gid,stat.S_IMODE(s.st_mode))==(999,999,0o600)
for a in k.parents:
 t=a.lstat();assert not a.is_symlink() and t.st_uid==0 and not t.st_mode&0o022
print(json.dumps({'identity_current_cfg_mocks_guards':True,'key_metadata_only':{'path':str(k),'dev':s.st_dev,'ino':s.st_ino,'uid':s.st_uid,'gid':s.st_gid,'mode':oct(stat.S_IMODE(s.st_mode))}}))
''')
version='m7-p1-20261109';base='/data/km3-m7-p1-rollback-'+version
streamed('live-prepare-rollback.log','prepare_rollback.py',['--version',version,'--expected-serial','f0f4bb9470d87104','--expected-boot-id','cc2ae7fd-f426-4b7c-9c2a-5648bfd8cec3','--expected-current','releases/m7-p0-20261109','--expected-config-sha256','5f616957c0230bcfbf4b3ada3838bea1e0beed417c68b1c46ab52ecbdafd7b7a','--timeout-seconds','1200'])
call('live-timer-independent-before.log',shlex.join(['systemctl','show','km3-m7-p1-rollback-'+version+'.timer','-p','ActiveState','-p','SubState','-p','NextElapseUSecMonotonic']))
streamed('live-merge-config.log','merge_config.py',[base])
result=source_call('live-merged-independent.log','''import json,hashlib,os,stat,subprocess
from pathlib import Path
base=Path('/data/km3-m7-p1-rollback-m7-p1-20261109');meta=json.loads((base/'snapshot.json').read_bytes());before=json.loads((base/'device.json.before').read_bytes());cfg=Path('/etc/km3/device.json');raw=cfg.read_bytes();after=json.loads(raw)
assert hashlib.sha256(raw).hexdigest()==meta['candidate_sha256']
for section,key,value in [('network','direct_allowed_peers',['192.168.144.11']),('command','timeout_max_ms',60000),('command','future_skew_ms',30000)]:
 assert after[section][key]==value
 if key in before.get(section,{}):after[section][key]=before[section][key]
 else:del after[section][key]
if 'command' not in before:assert after['command']=={};del after['command']
assert before==after
s=cfg.stat();m=meta['config_metadata'];assert (s.st_uid,s.st_gid,stat.S_IMODE(s.st_mode))==(m['uid'],m['gid'],m['mode'])
k=Path(meta['key_metadata']['path']);s=k.lstat();m=meta['key_metadata'];assert not k.is_symlink() and stat.S_ISREG(s.st_mode) and s.st_nlink==1 and (s.st_dev,s.st_ino)==(m['dev'],m['ino']) and (s.st_uid,s.st_gid,stat.S_IMODE(s.st_mode))==(0,999,0o640)
for p in k.parents:
 s=p.lstat();assert not p.is_symlink() and s.st_uid==0 and not s.st_mode&0o022
for flag,value in [(['is-active','km3-m7-p1-rollback-m7-p1-20261109.timer'],'active'),(['show','km3-m7-p1-rollback-m7-p1-20261109.timer','-p','SubState','--value'],'waiting')]:
 r=subprocess.run(['systemctl',*flag],text=True,capture_output=True);assert r.returncode==0 and r.stdout.strip()==value
print(json.dumps({'candidate_sha256':meta['candidate_sha256'],'unrelated_tree_unchanged':True,'key_same_inode':True,'key_metadata_only':True,'timer_independently_active_waiting':True}))
''')
(E/'live-merged-summary.json').write_bytes(result)
source=Path('/home/zakiu/km3/tools/deploy_board_remote.py').read_text();flags=['--data-source','/mnt/ssd','--apply','--activate','--preserve-can-state','--package-sha256','47c3915ea2ace19aeb7dd49a5e43fc4812590e2e65d4f93648a2a23d9c38dbe9','--device-id','','--expected-serial','f0f4bb9470d87104','--expected-boot-id','cc2ae7fd-f426-4b7c-9c2a-5648bfd8cec3']
output=call('live-board-deploy.log',shlex.join(['python3','-c',source,*flags]),blob,600)
receipt=json.loads(output);(E/'live-deploy-receipt.json').write_text(json.dumps(receipt,indent=2)+'\n');assert receipt['exit_code']==0 and receipt['preserve_can_state'] is True
print('DEPLOY_SUCCESS; timer and root clear remain HOLD')
