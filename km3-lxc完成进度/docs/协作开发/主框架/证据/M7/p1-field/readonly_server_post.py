import hashlib,json,os,subprocess
from pathlib import Path
expected='694fd69b688ceaf1a84535cbe3541f7dd9a640a3e78265fe3ed340c78a7dba45'
assert os.readlink('/opt/km3-server/current')=='releases/m7-p1-20261109'
release=Path('/opt/km3-server/current').resolve();assert hashlib.sha256((release/'km3-server').read_bytes()).hexdigest()==expected
raw=Path('/etc/km3-server/config.json').read_bytes();assert hashlib.sha256(raw).hexdigest()=='e4a9ce936ea078562fcf8a4079d8ae64db941172251bc93463712cff1842fe49';cfg=json.loads(raw)
selected={k:cfg['server'].get(k) for k in ['environment','listen','port']};assert selected=={'environment':'test','listen':'172.17.0.1','port':18080}
limits={k:cfg.get('limits',{}).get(k,d) for k,d in [('timeout_max_ms',60000),('future_skew_ms',30000)]};assert limits=={'timeout_max_ms':60000,'future_skew_ms':30000}
argv=['systemctl','show','km3-server.service','-p','User','-p','MainPID','-p','ActiveState','-p','SubState','-p','UnitFileState','-p','ExecStart'];r=subprocess.run(argv,text=True,capture_output=True,timeout=20);r.check_returncode();unit=dict(s.split('=',1) for s in r.stdout.splitlines());assert unit['User']=='km3' and unit['ActiveState']=='active' and unit['UnitFileState']=='enabled' and '/opt/km3-server/current/km3-server' in unit['ExecStart'];process_sha=hashlib.sha256(Path('/proc/'+unit['MainPID']+'/exe').read_bytes()).hexdigest();assert process_sha==expected
print(json.dumps({'current':'releases/m7-p1-20261109','release_sha256':expected,'process_sha256':process_sha,'selected_unit':unit,'config_sha256':hashlib.sha256(raw).hexdigest(),'selected_config':selected,'effective_limits':limits,'explicit_limits_present':{k:k in cfg.get('limits',{}) for k in limits}}),flush=True)
for argv in [['ss','-ltn','sport',':18080'],['curl','--noproxy','*','--silent','--show-error','--max-time','15','--output','/dev/null','--write-out','%{http_code}\n','http://172.17.0.1:18080/readyz']]:
 r=subprocess.run(argv,text=True,capture_output=True,timeout=20);print(json.dumps({'argv':argv,'rc':r.returncode,'stdout':r.stdout,'stderr':r.stderr}));r.check_returncode()
 if argv[0]=='ss':assert '172.17.0.1:18080' in r.stdout and '0.0.0.0:18080' not in r.stdout
 else:assert r.stdout.strip()=='200'
sql="BEGIN READ ONLY; SELECT device_id,status,last_seen_at,EXTRACT(EPOCH FROM(clock_timestamp()-last_seen_at)) FROM devices WHERE device_id='km3-test-17362708709642891524'; COMMIT;"
argv=['runuser','-u','km3','--','psql','-X','-At','-d','km3','-v','ON_ERROR_STOP=1','-c',sql];r=subprocess.run(argv,text=True,capture_output=True,timeout=30);print(json.dumps({'argv':argv,'rc':r.returncode,'stdout':r.stdout,'stderr':r.stderr}));r.check_returncode();rows=[s for s in r.stdout.splitlines() if s.startswith('km3-test-')];assert len(rows)==1;did,status,last_seen,age=rows[0].split('|');assert status=='online' and 0<=float(age)<=15
print(json.dumps({'device_id':did,'status':status,'last_seen_at':last_seen,'age_seconds':float(age),'new_native_server_C_reconnected':True,'DB_read_only':True}),flush=True)
