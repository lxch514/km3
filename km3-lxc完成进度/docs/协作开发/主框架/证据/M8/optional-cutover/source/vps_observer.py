#!/usr/bin/env python3
"""Runs on VPS via stdin; bounded public fixed-row READ ONLY observer, no config/env."""
import datetime,json,subprocess,time,signal
DEVICE='km3-test-17362708709642891524'
QUERY="BEGIN READ ONLY; SET LOCAL statement_timeout=1500; SELECT json_build_object('device_id',device_id,'status',status,'last_seen_epoch',EXTRACT(EPOCH FROM(last_seen_at)),'age_seconds',EXTRACT(EPOCH FROM(clock_timestamp()-last_seen_at))) FROM devices WHERE device_id='"+DEVICE+"'; COMMIT;"
def command(args):
 try:
  r=subprocess.run(args,capture_output=True,text=True,timeout=1.8)
  return r.returncode,r.stdout
 except subprocess.TimeoutExpired: return 124,''
def main():
 signal.signal(signal.SIGALRM,lambda *_: (_ for _ in ()).throw(SystemExit(124)))
 signal.alarm(240)
 start=time.monotonic();end=start+240
 for i in range(120):
  if time.monotonic()>=end: break
  event={'sample':i,'utc':datetime.datetime.now(datetime.timezone.utc).isoformat(),'epoch':time.time(),'monotonic_ns':time.monotonic_ns()}
  rc,out=command(['curl','--noproxy','*','--silent','--max-time','1','--output','/dev/null','--write-out','%{http_code}','http://172.17.0.1:18080/readyz']);event.update(ready_rc=rc,ready_status=out if out.isdecimal() else 'UNKNOWN')
  rc,out=command(['runuser','-u','km3','--','psql','-X','-At','-d','km3','-v','ON_ERROR_STOP=1','-c',QUERY]);event['db_rc']=rc
  rows=[v for v in out.splitlines() if v.startswith('{')]
  if rc==0 and len(rows)==1:
   row=json.loads(rows[0]);event['device']={k:row[k] for k in ['device_id','status','last_seen_epoch','age_seconds']}
  rc,out=command(['systemctl','show','km3-server','-p','MainPID','--value']);event['server_pid_rc']=rc;event['server_pid']=int(out) if out.strip().isdecimal() else None
  print(json.dumps(event),flush=True)
  time.sleep(max(0,min(end-time.monotonic(),start+(i+1)*2-time.monotonic())))
if __name__=='__main__':main()
