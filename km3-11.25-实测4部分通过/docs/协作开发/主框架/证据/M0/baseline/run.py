#!/usr/bin/env python3
import subprocess,sys,json,datetime,os,shlex,time
from pathlib import Path
base=Path(__file__).resolve().parent
label=sys.argv[1]; command=sys.argv[2:]; start=datetime.datetime.now(datetime.timezone.utc).isoformat(); tick=time.monotonic()
env=os.environ.copy();env['PYTHONDONTWRITEBYTECODE']='1'
with (base/(label+'.log')).open('wb') as log:
 try:
  result=subprocess.run(command,stdout=log,stderr=subprocess.STDOUT,env=env)
  rc=result.returncode
 except Exception as exc:
  log.write(str(exc).encode());rc=127
record={'label':label,'command':command,'display':shlex.join(command),'cwd':os.getcwd(),'start_utc':start,'duration_seconds':round(time.monotonic()-tick,3),'exit_code':rc}
(base/(label+'.json')).write_text(json.dumps(record,ensure_ascii=False,indent=2)+'\n')
print(json.dumps(record,ensure_ascii=False))
print((base/(label+'.log')).read_text(errors='replace')[-3000:])
sys.exit(rc)
