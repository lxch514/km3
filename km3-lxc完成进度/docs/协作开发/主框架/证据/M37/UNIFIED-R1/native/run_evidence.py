from pathlib import Path
import subprocess,json,hashlib,datetime,os,sys
root=Path('/home/zakiu/km3-worktrees/ts5009-lift')
base=root/'docs/协作开发/主框架/证据/M37/UNIFIED-R1/native'
name=sys.argv[1]; command=sys.argv[2:]
start=datetime.datetime.now(datetime.timezone.utc).isoformat()
env=dict(os.environ);env['PYTHONPATH']=str(root/'tools');env['PYTHONDONTWRITEBYTECODE']='1'
result=subprocess.run(command,cwd=root,env=env,stdout=subprocess.PIPE,stderr=subprocess.PIPE)
(base/(name+'.stdout')).write_bytes(result.stdout)
(base/(name+'.stderr')).write_bytes(result.stderr)
record={'command':command,'cwd':str(root),'start':start,'end':datetime.datetime.now(datetime.timezone.utc).isoformat(),'rc':result.returncode,'environment':{'PYTHONPATH':env['PYTHONPATH'],'PYTHONDONTWRITEBYTECODE':'1'}}
(base/(name+'.json')).write_text(json.dumps(record,ensure_ascii=False,indent=2)+'\n')
print(json.dumps(record,ensure_ascii=False));print(result.stdout.decode(errors='replace')[-12000:]);print(result.stderr.decode(errors='replace')[-8000:]);sys.exit(result.returncode)
