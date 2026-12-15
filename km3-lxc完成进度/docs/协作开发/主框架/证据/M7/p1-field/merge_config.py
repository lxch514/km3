#!/usr/bin/env python3
"""GO-only: guarded atomic public-config merge plus metadata-only key migration."""
import base64
import hashlib,json,os,stat,sys,subprocess,uuid
from pathlib import Path
ROOT=Path('/')
def p(name):return ROOT/name.lstrip('/')
def need(ok,message):
 if not ok:raise RuntimeError(message)
def no_links(path):
 for node in [path,*path.parents]:
  need(not node.is_symlink(),'symlink forbidden')
  if node==ROOT:break
def main(directory):
 need(os.geteuid()==0,'root required');base=p(directory);no_links(base)
 need(base.stat().st_uid==0 and stat.S_IMODE(base.stat().st_mode)==0o700,'private root backup required')
 meta=json.loads((base/'snapshot.json').read_text())
 need(p('/proc/device-tree/serial-number').read_text().strip('\0\n')==meta['serial'],'serial changed')
 need(p('/proc/sys/kernel/random/boot_id').read_text().strip()==meta['boot_id'],'boot changed')
 need(os.readlink(p('/opt/km3/current'))==meta['current'],'current changed')
 timer='km3-m7-p1-rollback-'+meta['new_version']+'.timer'
 for flag,wanted in [(['is-active',timer],'active'),(['show',timer,'-p','SubState','--value'],'waiting')]:
  result=subprocess.run(['systemctl',*flag],text=True,capture_output=True,timeout=20)
  print(json.dumps({'argv':['systemctl',*flag],'rc':result.returncode,'stdout':result.stdout,'stderr':result.stderr}))
  need(result.returncode==0 and result.stdout.strip()==wanted,'rollback timer not queued')
 cfg=p('/etc/km3/device.json');no_links(cfg)
 need(hashlib.sha256(cfg.read_bytes()).hexdigest()==meta['config_sha256'],'config changed')
 data=(base/'device.json.candidate').read_bytes()
 need(hashlib.sha256(data).hexdigest()==meta['candidate_sha256'],'candidate changed')
 before=json.loads((base/'device.json.before').read_bytes());after=json.loads(data)
 for section,key,value in [('network','direct_allowed_peers',['192.168.144.11']),('command','timeout_max_ms',60000),('command','future_skew_ms',30000)]:
  need(after[section][key]==value,'candidate policy changed')
  if key in before.get(section,{}):after[section][key]=before[section][key]
  else:del after[section][key]
 if 'command' not in before:
  need(after.get('command')=={},'unexpected new command fields')
  del after['command']
 need(before==after,'unrelated config value changed')
 record=meta['key_metadata'];key=p(record['path']);no_links(key)
 fd=os.open(key,os.O_PATH|os.O_NOFOLLOW)
 try:
  info=os.fstat(fd)
  need(stat.S_ISREG(info.st_mode) and info.st_nlink==1 and (info.st_dev,info.st_ino,info.st_uid,info.st_gid,stat.S_IMODE(info.st_mode))==(record['dev'],record['ino'],record['uid'],record['gid'],record['mode']),'key metadata changed')
  os.chown('/proc/self/fd/'+str(fd),0,record['gid'])
  os.chmod('/proc/self/fd/'+str(fd),0o640)
  info=os.fstat(fd);need(info.st_uid==0 and info.st_gid==record['gid'] and stat.S_IMODE(info.st_mode)==0o640,'key metadata migration failed')
 finally:os.close(fd)
 record=meta['config_metadata'];tmp=cfg.with_name('.m7-p1-config-'+uuid.uuid4().hex)
 fd=os.open(tmp,os.O_WRONLY|os.O_CREAT|os.O_EXCL|os.O_NOFOLLOW,0o600)
 with os.fdopen(fd,'wb') as out:
  out.write(data);out.flush();os.fchown(out.fileno(),record['uid'],record['gid']);os.fchmod(out.fileno(),record['mode']);os.fsync(out.fileno())
 for attr,value in record.get('xattrs',{}).items():os.setxattr(tmp,attr,base64.b64decode(value),follow_symlinks=False)
 os.replace(tmp,cfg)
 fd=os.open(cfg.parent,os.O_RDONLY|os.O_DIRECTORY|os.O_NOFOLLOW)
 try:os.fsync(fd)
 finally:os.close(fd)
 print(json.dumps({'config_sha256':hashlib.sha256(cfg.read_bytes()).hexdigest(),'expected_sha256':meta['candidate_sha256'],'key_bytes_opened':False,'state_touched':False}))
if __name__=='__main__':main(sys.argv[1])
