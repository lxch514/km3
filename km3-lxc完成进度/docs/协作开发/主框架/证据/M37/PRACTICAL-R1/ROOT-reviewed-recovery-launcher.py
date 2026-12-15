"""Root-only launch after signed-off local evidence. Never auto-retry hardware."""
import hashlib,json,re,subprocess,sys
from pathlib import Path
R=Path('/home/zakiu/km3-worktrees/ts5009-lift');E=R/'docs/协作开发/主框架/证据/M37/PRACTICAL-R1'
SSH=['ssh','-o','BatchMode=yes','-o','StrictHostKeyChecking=yes','-o','ConnectTimeout=10','root@192.168.0.246']
SCP=['scp','-r','-o','BatchMode=yes','-o','StrictHostKeyChecking=yes','-o','ConnectTimeout=10']
SHA='1aa68eb7b2ff4d994a900a1520e705a067215fd9'
def run(out,name,args,payload=None,timeout=60):
 print('COMMAND '+repr(args),flush=True)
 x=subprocess.run(args,input=payload,capture_output=True,timeout=timeout)
 (out/(name+'.stdout.raw')).write_bytes(x.stdout);(out/(name+'.stderr.raw')).write_bytes(x.stderr)
 (out/(name+'.json')).write_text(json.dumps({'argv':args,'stdin_sha256':hashlib.sha256(payload).hexdigest() if payload else None,'rc':x.returncode},indent=2)+'\n')
 return x
if __name__=='__main__':
 approval=json.loads((E/'ROOT-recovery-script-approval.json').read_text());assert approval['approved_for_real_run'] is True and approval['source_sha']==SHA
 script=(E/'recovery-prep/physical_acceptance.py').read_bytes();h=hashlib.sha256(script).hexdigest();assert h==approval['script_sha256']
 out=E/'actual-recovery';out.mkdir(exist_ok=False) # exact once only; failed runs are never overwritten
 guard=(R/'docs/协作开发/主框架/证据/M37/DEPLOY-R1/preflight_remote.py').read_bytes();g=run(out,'preflight',SSH+['python3 -'],guard);assert g.returncode==0,g.stderr.decode()
 s=json.loads(next(l[12:] for l in g.stdout.decode().splitlines() if l.startswith('RESULT_JSON=')))
 baseline=json.loads((E/'preflight/summary.json').read_text());assert s['serial']==baseline['serial'] and s['boot_id']==baseline['boot_id'] and s['can0']==baseline['can0'] and s['protected']==baseline['protected'] and s['services']==baseline['services'] and not any(s['listeners'].values())
 assert s['can1'][0]['linkinfo']['info_data']['berr_counter']=={'tx':0,'rx':0} and s['installation']['stable_target']=='ts5009-bench-1aa68eb7b2ff'
 (out/'preflight-summary.json').write_text(json.dumps(s,ensure_ascii=False,indent=2)+'\n')
 payload=('import datetime,hashlib,os,runpy,sys\nfrom pathlib import Path\n'
          'data=bytes.fromhex('+repr(script.hex())+')\n'
          'assert hashlib.sha256(data).hexdigest()=='+repr(h)+'\n'
          'assert hashlib.sha256(Path("/data/km3/hwtools/ts5009-bench-1aa68eb7b2ff/MANIFEST.json").read_bytes()).hexdigest()=="0e05245ab95be3c8f4bc3e833411960592eae9a8da237c144402b8af09a49212"\n'
          'root=Path("/data/km3/ts5009-lift")/(datetime.datetime.now(datetime.timezone.utc).strftime("%Y%m%dT%H%M%S.%fZ")+"-physical-script")\n'
          'root.mkdir(exist_ok=False)\np=root/"physical_acceptance.py"\np.write_bytes(data)\n'
          'print("SCRIPT_EVIDENCE="+str(root),flush=True)\nsys.dont_write_bytecode=True\n'
          'sys.argv=[str(p),"--source-sha",'+repr(SHA)+',"--execute-real"]\n'
          'runpy.run_path(str(p),run_name="__main__")\n').encode()
 support=(E/'recovery-prep/recovery_sequence.py').read_bytes()
 assert hashlib.sha256(support).hexdigest()==approval['files']['recovery_sequence.py']
 insertion=('(root/"recovery_sequence.py").write_bytes(bytes.fromhex('+repr(support.hex())+'))\n').encode()
 payload=payload.replace(b'p=root/"physical_acceptance.py"',insertion+b'p=root/"physical_acceptance.py"')
 (out/'bootstrap.py').write_bytes(payload)
 x=run(out,'execute',SSH+['python3 -'],payload,timeout=240)
 text=x.stdout.decode(errors='replace');matches=re.findall(r'^EVIDENCE (/data/km3/ts5009-lift/[A-Za-z0-9.\-]+)$',text,re.M);stages=re.findall(r'^SCRIPT_EVIDENCE=(/data/km3/ts5009-lift/[A-Za-z0-9.\-]+)$',text,re.M)
 for name,items in [('remote-evidence',matches),('remote-script',stages),('preflight-evidence',[s['remote_log_directory']])]:
  assert len(items)<=1
  if items:
   f=run(out,'fetch-'+name,SCP+['root@192.168.0.246:'+items[0],str(out/name)]);assert f.returncode==0,f.stderr.decode()
 summary={'source_sha':SHA,'script_sha256':h,'rc':x.returncode,'remote_evidence':matches,'remote_script':stages,'no_hardware_retry':True}
 if matches:
  try:
   result=json.loads((out/'remote-evidence/summary.json').read_text());summary.update(success=result['success'],electrical_success=result.get('electrical_success'),status=result.get('status'),failure=result.get('failure'),postcheck_failure=result.get('postcheck_failure'),checks=len(result.get('checks',[])))
  except Exception as e:summary['summary_read_error']=str(e)
 (out/'ROOT-launch-result.json').write_text(json.dumps(summary,ensure_ascii=False,indent=2)+'\n')
 print(text[-2200:],flush=True);print(json.dumps(summary,ensure_ascii=False,indent=2),flush=True);sys.exit(x.returncode)
