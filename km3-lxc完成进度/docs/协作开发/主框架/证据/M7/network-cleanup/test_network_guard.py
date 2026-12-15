#!/usr/bin/python3
import contextlib, importlib.util, io, json, pathlib, tempfile, unittest
from unittest.mock import patch
spec=importlib.util.spec_from_file_location('guard', pathlib.Path(__file__).with_name('network_guard.py'))
g=importlib.util.module_from_spec(spec); spec.loader.exec_module(g)

class GuardTest(unittest.TestCase):
    def setUp(self):
        self.tmp=tempfile.TemporaryDirectory(); self.addCleanup(self.tmp.cleanup)
        self.base=pathlib.Path(self.tmp.name); self.calls=[]; self.clock=100.0; self.epoch=1000.0
        self.profile=g.ORIGINAL; self.timer=True; self.waiting=True; self.fail=None
        for target,value in [('BASE',self.base)]:
            p=patch.object(g,target,value); p.start(); self.addCleanup(p.stop)
        for target,value in [('monotonic',lambda:self.clock),('time',lambda:self.epoch)]:
            p=patch.object(g.time,target,value); p.start(); self.addCleanup(p.stop)
        p=patch.object(g,'command',self.command);p.start();self.addCleanup(p.stop)
        p=patch.object(g,'ssh_eth0',lambda:self.calls.append(['ssh_eth0']));p.start();self.addCleanup(p.stop)
        read_bytes=pathlib.Path.read_bytes;read_text=pathlib.Path.read_text
        def rb(p,*a,**kw):
            return (g.SERIAL+'\0').encode() if str(p)=='/proc/device-tree/serial-number' else read_bytes(p,*a,**kw)
        def rt(p,*a,**kw):
            return g.BOOT if str(p)=='/proc/sys/kernel/random/boot_id' else read_text(p,*a,**kw)
        for method,func in [('read_bytes',rb),('read_text',rt)]:
            p=patch.object(pathlib.Path,method,func);p.start();self.addCleanup(p.stop)
    def command(self,args,timeout=3):
        self.calls.append(args)
        if self.fail and self.fail(args):
            self.fail=None; raise RuntimeError('injected NM failure')
        if args[:2]==['nmcli','-g']:
            return '\n'.join(['km3-direct',g.UUID,'manual',self.profile,'','']) if ',' in args[2] else self.profile
        if args[:5]==['nmcli','--wait','2','connection','modify']:
            self.profile=args[-1]; return ''
        if args[:2]==['systemctl','is-active']: return 'active' if self.timer else 'inactive'
        if args[:2]==['systemctl','show']: return 'waiting' if self.waiting else 'elapsed'
        if args[0]=='ss': return '0 0 192.168.144.10:8888 192.168.144.11:45406'
        if args[:4]==['ip','-4','-o','address']: return '5: eth1 inet '+self.profile+' scope global eth1'
        if args[:2]==['systemctl','stop']: self.timer=False
        return ''
    def mutations(self):return [c for c in self.calls if c and c[0]=='nmcli' and '--wait' in c]
    def proof(self,**kwargs):
        p=dict(fresh=True,path='A',observed_epoch=self.epoch,raw_sha256='a'*64);p.update(kwargs)
        return patch.object(g.sys,'stdin',io.StringIO(json.dumps(p)))
    def test_success_and_late_timer_noop(self):
        g.apply();self.clock+=2;self.epoch+=2
        with self.proof():g.commit()
        before=list(self.mutations());g.rollback()
        self.assertEqual(g.state()['phase'],'committed');self.assertEqual(self.profile,g.TARGET);self.assertEqual(self.mutations(),before)
    def test_timer_inactive_prevents_nm_mutation(self):
        self.timer=False
        with self.assertRaises(RuntimeError):g.apply()
        self.assertEqual(self.mutations(),[])
    def test_timer_not_waiting_prevents_nm_mutation(self):
        self.waiting=False
        with self.assertRaises(RuntimeError):g.apply()
        self.assertEqual(self.mutations(),[])
    def test_modify_failure_immediately_restores(self):
        self.fail=lambda a:a[:5]==['nmcli','--wait','2','connection','modify']
        with self.assertRaises(RuntimeError):g.apply()
        self.assertEqual(g.state()['phase'],'rolled_back');self.assertEqual(self.profile,g.ORIGINAL)
    def test_reapply_failure_immediately_restores(self):
        self.fail=lambda a:a[-3:]==['device','reapply','eth1']
        with self.assertRaises(RuntimeError):g.apply()
        self.assertEqual(g.state()['phase'],'rolled_back');self.assertEqual(self.profile,g.ORIGINAL)
    def test_stale_proof_keeps_timer_then_restores(self):
        g.apply();self.epoch+=5;self.clock+=5
        with self.proof(observed_epoch=1000.0),self.assertRaises(RuntimeError):g.commit()
        self.assertTrue(self.timer);g.rollback();self.assertEqual(self.profile,g.ORIGINAL)
    def test_deadline_keeps_timer_then_restores(self):
        g.apply();self.clock+=18;self.epoch+=18
        with self.proof(),self.assertRaises(RuntimeError):g.commit()
        self.assertTrue(self.timer);g.rollback();self.assertEqual(g.state()['rollback_elapsed'],18)
    def test_no_proof_auto_rollback(self):
        g.apply();self.clock+=20;g.rollback()
        self.assertEqual(self.profile,g.ORIGINAL);self.assertEqual(g.state()['phase'],'rolled_back')
        self.assertEqual([c[-1] for c in self.mutations() if 'modify' in c],[g.TARGET,g.ORIGINAL])
    def test_no_second_attempt(self):
        g.apply()
        with self.assertRaises(RuntimeError):g.apply()
    def test_production_nm_calls_only_allowed_fields_and_reapply(self):
        g.apply();g.rollback()
        for c in self.mutations():
            self.assertTrue(c==['nmcli','--wait','2','device','reapply','eth1'] or c[:7]==['nmcli','--wait','2','connection','modify',g.UUID,'ipv4.addresses'])

if __name__=='__main__':unittest.main(verbosity=2)
