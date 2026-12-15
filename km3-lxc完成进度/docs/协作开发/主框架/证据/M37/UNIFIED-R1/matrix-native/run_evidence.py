from pathlib import Path
import subprocess,json,datetime,os,sys
root=Path('/home/zakiu/km3-worktrees/ts5009-lift');base=root/'docs/协作开发/主框架/证据/M37/UNIFIED-R1/matrix-native'
name=sys.argv[1];command=sys.argv[2:];start=datetime.datetime.now(datetime.timezone.utc).isoformat()
env=dict(os.environ);env['PYTHONDONTWRITEBYTECODE']='1'
with (base/(name+'.stdout')).open('wb') as out,(base/(name+'.stderr')).open('wb') as err:
    result=subprocess.run(command,cwd=root,env=env,stdout=out,stderr=err)
record={'command':command,'cwd':str(root),'start':start,'end':datetime.datetime.now(datetime.timezone.utc).isoformat(),'rc':result.returncode,'stdout':name+'.stdout','stderr':name+'.stderr','environment':{'PYTHONDONTWRITEBYTECODE':'1'}}
(base/(name+'.json')).write_text(json.dumps(record,ensure_ascii=False,indent=2)+'\n');print(json.dumps(record,ensure_ascii=False))
print((base/(name+'.stdout')).read_text(errors='replace')[-10000:]);print((base/(name+'.stderr')).read_text(errors='replace')[-5000:]);sys.exit(result.returncode)
