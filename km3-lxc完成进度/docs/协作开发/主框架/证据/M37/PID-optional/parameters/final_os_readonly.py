import datetime,hashlib,json,pathlib,subprocess,sys
print('COMMAND mountpoint -q /data',flush=True)
assert subprocess.run(['mountpoint','-q','/data']).returncode==0
root=pathlib.Path('/data/km3/ts5009-lift')/(datetime.datetime.now(datetime.timezone.utc).strftime('%Y%m%dT%H%M%S.%fZ')+'-final-os')
root.mkdir(parents=True,exist_ok=False)
rows=[]
def command(args):
 print('COMMAND '+repr(args),flush=True)
 p=subprocess.run(args,stdout=subprocess.PIPE,stderr=subprocess.PIPE,timeout=15)
 stem='%04d'%(len(rows)+1)
 (root/(stem+'.stdout.raw')).write_bytes(p.stdout); (root/(stem+'.stderr.raw')).write_bytes(p.stderr)
 row={'command':args,'rc':p.returncode,'stdout':stem+'.stdout.raw','stderr':stem+'.stderr.raw'}
 rows.append(row)
 print(p.stdout.decode('utf-8','replace'),end='',flush=True)
 print(p.stderr.decode('utf-8','replace'),end='',file=sys.stderr,flush=True)
 assert p.returncode==0
 return p.stdout
assert command(['hostname']).strip()==b'SBC3588'
assert command(['uname','-m']).strip()==b'aarch64'
boot=command(['cat','/proc/sys/kernel/random/boot_id']).decode().strip()
can0=json.loads(command(['ip','-j','-details','-statistics','link','show','can0']))
can1=json.loads(command(['ip','-j','-details','-statistics','link','show','can1']))
listeners={}
for suffix in ('all','fil','inv','sff','eff','err'):
 text=command(['cat','/proc/net/can/rcvlist_'+suffix]).decode()
 listeners[suffix]=[line for line in text.splitlines() if line.split() and line.split()[0] in ('can1','any')]
protected={}
for name in ('/etc/km3/device.json','/etc/km3/can.env'):
 print('READ FILE HASH '+name,flush=True)
 path=pathlib.Path(name)
 protected[name]={'exists':path.exists(),'sha256':hashlib.sha256(path.read_bytes()).hexdigest() if path.is_file() else None}
data={'scope':'OS metadata only after 143 0x33 timeout; no CAN sockets or motor frames','log_directory':str(root),'boot_id':boot,'can0':can0,'can1':can1,'protected':protected,'listeners':listeners,'commands':rows}
(root/'summary.json').write_text(json.dumps(data,ensure_ascii=False,indent=2)+'\n')
print('RESULT_JSON='+json.dumps(data,ensure_ascii=False),flush=True)
assert not any(listeners.values())
