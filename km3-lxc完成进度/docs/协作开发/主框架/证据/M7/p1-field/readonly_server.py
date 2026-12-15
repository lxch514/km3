import json,subprocess
from pathlib import Path
cfg=json.loads(Path('/etc/km3-server/config.json').read_bytes())
print(json.dumps({'selected_installed_config':{'server':{k:cfg['server'].get(k) for k in ['environment','listen','port']},'limits':{k:cfg.get('limits',{}).get(k) for k in ['rate_limit_per_min','max_command_queue','timeout_max_ms','future_skew_ms']}}}))
assert cfg['server']['environment']=='test'
for argv in [['systemctl','show','km3-server.service','-p','ActiveState','-p','SubState','-p','MemoryCurrent'],['curl','--noproxy','*','--silent','--show-error','--max-time','15','--output','/dev/null','--write-out','%{http_code}\n','http://172.17.0.1:18080/readyz'],['runuser','-u','km3','--','psql','-X','-d','km3','-v','ON_ERROR_STOP=1','-c',"BEGIN READ ONLY; SELECT device_id,status,last_seen_at FROM devices ORDER BY device_id; COMMIT;"]]:
 r=subprocess.run(argv,text=True,capture_output=True,timeout=30);print(json.dumps({'argv':argv,'rc':r.returncode,'stdout':r.stdout,'stderr':r.stderr}));r.check_returncode()
