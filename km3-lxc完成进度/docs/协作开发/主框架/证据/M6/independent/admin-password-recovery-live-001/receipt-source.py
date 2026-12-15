import pathlib,json,stat,socket,hashlib,subprocess
assert socket.gethostname()=='iZuf6blyuuekyivahbj131Z'
b=pathlib.Path('/opt/km3-server/operator-password-recovery/78477ce51b623ca93d37a5e30dd72c66');r={'public_receipts':{},'metadata':{}}
for name in ['launcher-receipt.json','state/receipt.json','recovery-receipt.json']:
 p=b/name
 if p.exists():
  raw=p.read_bytes();assert len(raw)<16384;v=json.loads(raw);r['public_receipts'][name]={k:v.get(k) for k in ['schema','attempt','phase','plan_sha256','result'] if k in v}
 else:r['public_receipts'][name]=None
for name in ['state','state/operation.claim','state/backup.json']:
 p=b/name
 if p.exists():
  s=p.lstat();r['metadata'][name]={'exists':True,'uid':s.st_uid,'gid':s.st_gid,'mode':oct(stat.S_IMODE(s.st_mode)),'size':s.st_size}
 else:r['metadata'][name]={'exists':False}
r['binary_sha256']=hashlib.sha256((b/'km3-admin-password-reset').read_bytes()).hexdigest();r['launcher_sha256']=hashlib.sha256((b/'launcher.py').read_bytes()).hexdigest()
q=subprocess.run(['journalctl','--no-pager','-o','json','-n','40','-u','km3-password-maintenance-78477ce51b623ca93d37a5e30dd72c66.service','-u','km3-password-recovery-78477ce51b623ca93d37a5e30dd72c66.service'],capture_output=True,text=True,timeout=5)
r['systemd_manager_messages']=[]
for line in q.stdout.splitlines():
 try:v=json.loads(line)
 except ValueError:continue
 if v.get('SYSLOG_IDENTIFIER')=='systemd':r['systemd_manager_messages'].append({'ts':v.get('__REALTIME_TIMESTAMP'),'message':v.get('MESSAGE')})
print(json.dumps(r))
