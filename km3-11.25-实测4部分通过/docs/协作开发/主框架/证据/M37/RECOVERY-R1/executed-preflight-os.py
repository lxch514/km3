import datetime,hashlib,json,os,pathlib,subprocess
base=pathlib.Path('/data/km3/ts5009-lift')
log=base/(datetime.datetime.now(datetime.timezone.utc).strftime('%Y%m%dT%H%M%S.%fZ')+'-deploy-final-os')
log.mkdir(exist_ok=False)
summary={'scope':'OS and installed file metadata only after 1419A timeout; no CAN socket or frames','remote_log_directory':str(log),'commands':[]}
def command(args):
 print('COMMAND '+repr(args),flush=True)
 p=subprocess.run(args,stdout=subprocess.PIPE,stderr=subprocess.PIPE,timeout=15)
 index='%04d'%(len(summary['commands'])+1)
 (log/(index+'.stdout.raw')).write_bytes(p.stdout);(log/(index+'.stderr.raw')).write_bytes(p.stderr)
 summary['commands'].append({'command':args,'rc':p.returncode,'stdout':index+'.stdout.raw','stderr':index+'.stderr.raw'})
 return p.stdout.decode('utf8','replace')
summary['boot_id']=command(['cat','/proc/sys/kernel/random/boot_id']).strip()
summary['serial']=command(['cat','/sys/firmware/devicetree/base/serial-number']).strip('\x00\n')
for name in ('can0','can1'): summary[name]=json.loads(command(['ip','-j','-details','-statistics','link','show',name]))
summary['listeners']={}
for suffix in ('all','fil','inv','sff','eff','err'):
 text=command(['cat','/proc/net/can/rcvlist_'+suffix])
 summary['listeners'][suffix]=[line for line in text.splitlines() if line.split() and line.split()[0] in ('can1','any')]
summary['services']=command(['systemctl','is-active','km3-core','km3-rt-controller','km3-video'])
summary['protected']={}
for filename in ('/etc/km3/device.json','/etc/km3/can.env'):
 p=pathlib.Path(filename);summary['protected'][filename]={'exists':p.exists(),'sha256':hashlib.sha256(p.read_bytes()).hexdigest() if p.is_file() else None}
installed=pathlib.Path('/data/km3/hwtools/ts5009-bench-79e0ef972bc7'); stable=installed.parent/'ts5009-bench'
summary['stable_target']=os.readlink(stable)
summary['installed_root']=str(installed);summary['installed_root_is_symlink']=installed.is_symlink()
summary['installed_files']={}
for name in ('MANIFEST.json','SHA256SUMS','INSTALL-SHA256SUMS','INSTALL-RECEIPT.json','config.json','libkm3_ts5009_bench.so'):
 p=installed/name;data=p.read_bytes();summary['installed_files'][name]={'sha256':hashlib.sha256(data).hexdigest(),'size':len(data)}
 if name!='libkm3_ts5009_bench.so':
  (log/name).write_bytes(data);summary['installed_files'][name]['content']=data.decode()
(log/'summary.json').write_text(json.dumps(summary,ensure_ascii=False,indent=2)+'\n')
print('SUMMARY_JSON='+json.dumps(summary,ensure_ascii=False))
