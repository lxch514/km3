import datetime,hashlib,json,os,pathlib,subprocess,sys
print('COMMAND mountpoint -q /data',flush=True)
assert subprocess.run(['mountpoint','-q','/data']).returncode==0
root=pathlib.Path('/data/km3/ts5009-lift')/(datetime.datetime.now(datetime.timezone.utc).strftime('%Y%m%dT%H%M%S.%fZ')+'-deploy-preflight')
root.mkdir(parents=True,exist_ok=False)
rows=[]
def run(args,check=True):
 print('COMMAND '+repr(args),flush=True)
 p=subprocess.run(args,stdout=subprocess.PIPE,stderr=subprocess.PIPE,timeout=15)
 stem='%04d'%(len(rows)+1)
 (root/(stem+'.stdout.raw')).write_bytes(p.stdout);(root/(stem+'.stderr.raw')).write_bytes(p.stderr)
 rows.append({'command':args,'rc':p.returncode,'stdout':stem+'.stdout.raw','stderr':stem+'.stderr.raw'})
 print(p.stdout.decode('utf-8','replace'),end='',flush=True)
 print(p.stderr.decode('utf-8','replace'),end='',file=sys.stderr,flush=True)
 if check: assert p.returncode==0,(args,p.returncode)
 return p.stdout
assert run(['hostname']).strip()==b'SBC3588'
assert run(['uname','-m']).strip()==b'aarch64'
serial=run(['cat','/sys/firmware/devicetree/base/serial-number']).decode().rstrip('\x00\n')
assert serial=='f0f4bb9470d87104'
boot=run(['cat','/proc/sys/kernel/random/boot_id']).decode().strip()
can0=json.loads(run(['ip','-j','-details','-statistics','link','show','can0']))
can1=json.loads(run(['ip','-j','-details','-statistics','link','show','can1']))
listeners={}
for suffix in ('all','fil','inv','sff','eff','err'):
 text=run(['cat','/proc/net/can/rcvlist_'+suffix]).decode()
 listeners[suffix]=[line for line in text.splitlines() if line.split() and line.split()[0] in ('can1','any')]
services=run(['systemctl','is-active','km3-core','km3-rt-controller','km3-video'],False).decode()
run(['dpkg-query','-W','can-utils'],False)
run(['sha256sum','/usr/bin/candump'])
protected={}
for name in ('/etc/km3/device.json','/etc/km3/can.env'):
 print('READ FILE HASH '+name,flush=True)
 p=pathlib.Path(name);protected[name]={'exists':p.exists(),'sha256':hashlib.sha256(p.read_bytes()).hexdigest() if p.is_file() else None}
parent=pathlib.Path('/data/km3/hwtools')
target=parent/'ts5009-bench-79e0ef972bc7';stable=parent/'ts5009-bench'
installation={'parent_real_directory':parent.is_dir() and not parent.is_symlink(),'target_exists':target.exists() or target.is_symlink(),'target_is_symlink':target.is_symlink(),'stable_is_symlink':stable.is_symlink(),'stable_exists':stable.exists(),'stable_target':os.readlink(stable) if stable.is_symlink() else None}
value={'scope':'new user-authorized deployment; OS preflight only; no CAN socket','remote_log_directory':str(root),'serial':serial,'boot_id':boot,'can0':can0,'can1':can1,'listeners':listeners,'protected':protected,'services':services,'installation':installation,'commands':rows}
(root/'summary.json').write_text(json.dumps(value,ensure_ascii=False,indent=2)+'\n')
print('RESULT_JSON='+json.dumps(value,ensure_ascii=False),flush=True)
assert installation['parent_real_directory']
assert not any(listeners.values())
assert 'UP' in can1[0]['flags'] and can1[0]['linkinfo']['info_data']['bittiming']['bitrate']==1000000
assert can1[0]['linkinfo']['info_data']['state']=='ERROR-ACTIVE'
