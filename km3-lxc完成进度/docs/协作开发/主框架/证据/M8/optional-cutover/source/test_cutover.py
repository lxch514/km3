import unittest
import board_cutover as b
EXEC='{ path=/usr/bin/nmcli ; argv[]=/usr/bin/nmcli --wait 30 device connect eth0 ; ignore_errors=no ; start_time=[n/a] ; stop_time=[n/a] ; pid=0 ; code=(null) ; status=0/0 }'
class Mock:
 def __init__(self,fail=None):self.calls=[];self.fail=fail
 def __call__(self,args,**kw):
  self.calls.append(args)
  if self.fail and self.fail in ' '.join(args): raise ValueError('INJECTED')
  s=''
  if args[:2]==['systemctl','is-active']:s='active\n'
  elif 'ActiveState' in ' '.join(args):s='ActiveState=active\nSubState=waiting\n'
  elif args[-1]=='NextElapseUSecMonotonic':s='t 180000000'
  elif args[-1]=='TimersMonotonic':s='a(stt) 1 "OnActiveUSec" 180000000 180000000'
  elif 'ExecStart' in args:s=EXEC
  return {'rc':124 if args[0]=='nmcli' else 0,'stdout':s,'stderr':''}
class Tests(unittest.TestCase):
 def test_raw_deadline(self):self.assertEqual(b.raw_timer('t 180000000','a(stt) 1 "OnActiveUSec" 180000000 180000000',0),180)
 def test_bad_raw(self):
  for d,e,n in [('t 160000000','a(stt) 1 "OnActiveUSec" 180000000 160000000',0),('s 180000000','a(stt) 1 "OnActiveUSec" 180000000 180000000',0),('t 180000000','a(stt) 1 "OnActiveUSec" 300000000 180000000',0)]:
   with self.assertRaises(ValueError):b.raw_timer(d,e,n)
 def test_order_and_timeout_no_repeat(self):
  m=Mock();consumed=[];r=b.arm_disconnect(m,lambda:True,lambda:0,lambda x:consumed.append(x));self.assertEqual(r['rc'],124)
  self.assertEqual(sum(x[0]=='nmcli' for x in m.calls),1);self.assertEqual(len(consumed),1)
  self.assertLess(next(i for i,x in enumerate(m.calls) if x[0]=='systemd-run'),next(i for i,x in enumerate(m.calls) if x[0]=='nmcli'))
  self.assertEqual(m.calls[-2],['systemctl','show',b.TIMER+'.service','-p','ExecStart','--value'])
 def test_all_timer_errors_stop(self):
  for fail in ['systemd-run','NextElapseUSecMonotonic','TimersMonotonic','ExecStart']:
   m=Mock(fail)
   with self.assertRaises(ValueError):b.arm_disconnect(m,lambda:True,lambda:0)
   self.assertFalse(any(x[0]=='nmcli' for x in m.calls))
 def test_guard_stops(self):
  m=Mock()
  def guard():raise ValueError('GUARD')
  with self.assertRaises(ValueError):b.arm_disconnect(m,guard,lambda:0)
  self.assertEqual(m.calls,[])
 def test_exec_reject_extra(self):
  m=Mock();original=m.__call__
  def run(args,**kw):
   r=original(args,**kw)
   if 'ExecStart' in args:r['stdout']=EXEC.replace('connect eth0','connect eth1')
   return r
  with self.assertRaises(ValueError):b.arm_disconnect(run,lambda:True,lambda:0)
  self.assertFalse(any(x[0]=='nmcli' for x in m.calls))
if __name__=='__main__':unittest.main(verbosity=2)

class CoordinatorTests(unittest.TestCase):
 def test_cleanup_exact_owned_and_consumed_refusal(self):
  import coordinator as c,tempfile,pathlib,types
  captured=[]
  def remote(host,args,**kw):captured.append(args[-1]);return {'rc':0}
  original=c.remote;c.remote=remote
  try:c.cleanup_unconsumed()
  finally:c.remote=original
  code=captured[0]
  with tempfile.TemporaryDirectory() as raw:
   p=pathlib.Path(raw);calls=[]
   fake=types.SimpleNamespace(run=lambda args,**kw:(calls.append(args) or types.SimpleNamespace(returncode=0,stdout='inactive\n' if args[1]=='show' else '')))
   # Execute the reviewed cleanup code against a local temp only, never systemctl.
   code=code.replace('import pathlib,subprocess,json','import pathlib,json').replace(str(b.STAGE),raw)
   exec(code,{'subprocess':fake})
   self.assertEqual(calls[:2],[['systemctl','stop',b.COLLECTOR+'.service'],['systemctl','stop',b.TIMER+'.timer']])
   self.assertEqual(calls[2:],[['systemctl','show',b.COLLECTOR+'.service','-p','ActiveState','--value'],['systemctl','show',b.TIMER+'.timer','-p','ActiveState','--value'],['systemctl','list-jobs','--no-legend','--no-pager']])
   calls.clear();(p/'disconnect-consumed.json').write_text('{}')
   with self.assertRaises(AssertionError):exec(code,{'subprocess':fake})
   self.assertEqual(calls,[])

 def test_ip_and_http_exact(self):
  import coordinator as c
  c.validate_uplink(['47.102.210.95'],{'rc':0,'stdout':'200'})
  for ips,health in [(['47.102.210.95','1.1.1.1'],{'rc':0,'stdout':'200'}),(['47.102.210.95'],{'rc':0,'stdout':'301'}),(['47.102.210.95'],{'rc':0,'stdout':'200\n'}),(['47.102.210.95'],{'rc':22,'stdout':'200'})]:
   with self.assertRaises(ValueError):c.validate_uplink(ips,health)
 def test_cleanup_failure_retained(self):
  import coordinator as c,tempfile,types
  captured=[];original=c.remote
  c.remote=lambda host,args,**kw: (captured.append(args[-1]) or {'rc':1})
  try:self.assertFalse(c.cleanup_unconsumed())
  finally:c.remote=original
  with tempfile.TemporaryDirectory() as raw:
   calls=[]
   def run(args,**kw):
    calls.append(args)
    return types.SimpleNamespace(returncode=1 if args[1]=='stop' else 0,stdout='inactive' if args[1]=='show' else '')
   code=captured[0].replace('import pathlib,subprocess,json','import pathlib,json').replace(str(b.STAGE),raw)
   with self.assertRaises(AssertionError):exec(code,{'subprocess':types.SimpleNamespace(run=run)})
   self.assertEqual(len(calls),5)
 def test_collector_wait_and_final_snapshot(self):
  import coordinator as c
  saved=(c.collector_snapshot,c.time.sleep,c.emit);labels=[];waits=[];events=[]
  def snap(label):
   labels.append(label)
   return {'partial':label=='initial','elapsed_seconds':220,'data':'{"monotonic_ns":1}\n{"monotonic_ns":240000000001}\n','unit':{'ActiveState':'active' if label=='initial' else 'failed','Result':'timeout'},'sha256':'fixed'}
  c.collector_snapshot=snap;c.time.sleep=waits.append;c.emit=events.append
  try:c.finalize_collector()
  finally:c.collector_snapshot,c.time.sleep,c.emit=saved
  self.assertEqual(labels,['initial','final']);self.assertEqual(sum(waits),23);self.assertTrue(all(x<=15 for x in waits))
  self.assertFalse(events[-1]['full_240s_claimed']);self.assertEqual(events[-1]['unit']['Result'],'timeout')
