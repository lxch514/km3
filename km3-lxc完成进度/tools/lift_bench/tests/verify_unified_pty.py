#!/usr/bin/env python3
"""Real curses/PT Y + both native DSOs in mock mode; never physical IO.

Root supplies frozen host artifacts. Test-only subclass publishes cache telemetry
without issuing native calls. Raw terminal stream, native logs, rc and terminal
restoration are retained for each size.
"""
import argparse
import fcntl
import json
import os
from pathlib import Path
import pty
import select
import signal
import struct
import subprocess
import sys
import termios
import time

WRAPPER = r'''
import json, os
from pathlib import Path
from lift_bench import unified_app
from lift_bench.__main__ import main
Original = unified_app.UnifiedBenchApp
class Observed(Original):
    def poll(self):
        super().poll()
        state = dict(selected=self.selected_key, keys=self.total_keys(), view=self.view,
            editor=self.editor, ts_edit=self.ts_edit, group=self.group_mode,
            message=self.message, native_error=self.native_error, ts_error=self.ts_error,
            ab=[dict(model=k[0],id=k[1],fresh=bool(v.state.fresh),enabled=bool(v.state.enabled),busy=bool(v.state.busy),stationary=bool(v.motion.stationary_observed)) for k,v in self.members.items()],
            modes={str(k[1]):dict(mode=v.mode,pending=v.pending,speed=v.speed_deg_s) for k,v in self.b_motion_modes.items()},
            gains={str(k[1]):[v.kp,v.kd] for k,v in self.p65_tunings.items()},
            ts=self.ts_snapshot, ts_speeds=self.ts_position_speeds, ts_active=self.ts_owner.active if self.ts_owner else None,
            ts_reserved=self.ts_owner.motion_reserved if self.ts_owner else False,
            ts_log=self.ts_owner.config['log_dir'] if self.ts_owner else None,
            rows=self.rows, cols=self.cols, exiting=self.exiting, exit_ready=self.exit_ready)
        target=Path(os.environ['UNIFIED_PTY_STATE'])
        temporary=target.with_suffix('.tmp')
        temporary.write_text(json.dumps(state,ensure_ascii=False))
        temporary.replace(target)
unified_app.UnifiedBenchApp = Observed
raise SystemExit(main())
'''


def scenario(args, rows, cols):
    folder = args.output / ('%dx%d' % (cols, rows))
    folder.mkdir(parents=True, exist_ok=False)
    master, slave = pty.openpty()
    fcntl.ioctl(slave,termios.TIOCSWINSZ,struct.pack('HHHH',rows,cols,0,0))
    original = termios.tcgetattr(slave)
    env = dict(os.environ, TERM='xterm-256color', NO_COLOR='1', PYTHONDONTWRITEBYTECODE='1',
               PYTHONPATH=str(Path(__file__).resolve().parents[2]), UNIFIED_PTY_STATE=str(folder/'state.json'))
    command = [sys.executable,'-c',WRAPPER,'--mock','--models','ts5009' if getattr(args,'ts_only',False) else 'a,b,ts5009',
               '--ts5009-library',str(args.ts5009_library.resolve()),'--log-root',str(folder/'logs')]
    if not getattr(args,'ts_only',False):
        command += ['--debug','--library',str(args.library.resolve()),'--mock-discovery',getattr(args,'mock_discovery','single')]
    child = subprocess.Popen(command,stdin=slave,stdout=slave,stderr=slave,env=env,close_fds=True)
    raw = bytearray(); steps=[]
    (folder/'command.json').write_text(json.dumps(command,ensure_ascii=False,indent=2)+'\n')
    def pump(seconds=.04):
        deadline=time.monotonic()+seconds
        while time.monotonic()<deadline:
            if select.select([master],[],[],max(0,deadline-time.monotonic()))[0]:
                try:data=os.read(master,65536)
                except OSError:break
                if not data:break
                raw.extend(data)
    def state():
        try:return json.loads((folder/'state.json').read_text())
        except (OSError,ValueError):return {}
    def wait(predicate,label,timeout=12):
        deadline=time.monotonic()+timeout
        while time.monotonic()<deadline:
            pump()
            if predicate():
                steps.append(dict(step=label,passed=True));return
            if child.poll() is not None:raise AssertionError(('child exited',label,child.returncode))
        raise AssertionError((label,state()))
    def send(keys,pause=.12):os.write(master,keys);pump(pause)
    def events():
        path=state().get('ts_log')
        if not path:return []
        try:lines=(Path(path)/'bench.jsonl').read_text().splitlines()
        except OSError:return []
        result=[]
        for line in lines:
            try:result.append(json.loads(line))
            except ValueError:pass
        return result
    def ab_events():
        result=[]
        for path in (folder/'logs').glob('*/ui-events.jsonl'):
            for line in path.read_text().splitlines():
                try:result.append(json.loads(line))
                except ValueError:pass
        return result
    def captured_b():
        return [e for e in ab_events() if e.get('event')=='action_finished' and e.get('action')==17 and e.get('result')==0]
    def moves():return [e for e in events() if e.get('event')=='linear_motion']
    def stops():return [e for e in events() if e.get('event')=='linear_stop']
    def stop_confirmed(start, nodes):
        receipts = [e['result'] for e in stops()[start:] if e['result'].get('node_id') in nodes]
        if {r['node_id'] for r in receipts if r.get('error') == 0} != set(nodes):
            return False
        snapshot = state().get('ts', {})
        last = snapshot.get('last_action') or {}
        if last.get('action_seq', 0) < max(r['action_seq'] for r in receipts):
            return False
        rows = {r['node_id']: r for r in snapshot.get('nodes', [])}
        return all(n in rows and rows[n].get('automatic_brake_pending') is False
                   and rows[n].get('automatic_brake_confirmed') is True
                   and rows[n].get('brake') == '刹住' for n in nodes)
    def edit(hotkey,text):
        send(hotkey)
        wait(lambda:state().get('view')=='edit','edit '+hotkey.decode())
        send(text+b'\r')
        wait(lambda:state().get('view')=='main','commit '+hotkey.decode())
    def ts_idle():return not state().get('ts_reserved',True) and not state().get('ts_active')
    result={}
    try:
        if getattr(args,'ts_only',False):
            wait(lambda:len(state().get('ts',{}).get('nodes',[]))==2 and all(r.get('origin_mm') is not None for r in state()['ts']['nodes']), 'TS-only native millimetre cache ready without AB owner')
            assert state().get('ab')==[] and state().get('keys')==[[2,1],[2,3]],state()
        else:
            expected_count=4 if getattr(args,'mock_discovery','single')=='multiple' else 2
            wait(lambda:len(state().get('ab',[]))==expected_count and all(r['fresh'] and not r['busy'] for r in state()['ab']) and len(state().get('ts',{}).get('nodes',[]))==2,
                 'three native model classes opened with fresh feedback')
            wait(lambda:[0,1] in state().get('keys',[]) and [1,1] in state().get('keys',[]) and [2,1] in state().get('keys',[]) and [2,3] in state().get('keys',[]),'shared overview identities')
            if expected_count==4:
                for expected in ([0,7],[1,1],[1,4],[2,1],[2,3],[0,1]):
                    send(b'\x1bOB');wait(lambda:state().get('selected')==expected,'multiple candidate selection '+str(expected))
                send(b'\t');wait(lambda:state().get('selected',[None])[0]==1,'Tab selects discovered B model')
                if state().get('selected') != [1,1]:send(b'\x1bOA')
                wait(lambda:state().get('selected')==[1,1],'select B1 while retaining model cursor')
                previous_captures=len(captured_b())
                send(b'D');wait(lambda:len(captured_b())>=previous_captures+2,'explicit all-B recapture native terminal receipts preserve powered set')
            else:
                send(b'\x1bOB');wait(lambda:state().get('selected')==[1,1],'down selects B')
            send(b'e');wait(lambda:any(r['model']==1 and r['id']==1 and r['enabled'] and r['fresh'] and r['stationary'] for r in state().get('ab',[])), 'B explicit enable before mode configuration')
            send(b'h');wait(lambda:state().get('modes',{}).get('1',{}).get('mode')==1 and not state()['modes']['1']['pending'],'B host-step toggle')
            send(b'k');wait(lambda:state().get('view')=='edit','B gains editor')
            send(b'\x1510,0.2\r');wait(lambda:state().get('gains',{}).get('1')==[10,.2],'B Kp/Kd readback')
            send(b'\t');wait(lambda:state().get('selected',[None])[0]==2,'Tab selects TS5009 model')
            if state().get('selected') != [2,1]:send(b'\x1bOA')
            wait(lambda:state().get('selected')==[2,1],'select TS5009 node1')
        before_actions = [e for e in events() if e.get('event') in ('action', 'linear_motion', 'linear_stop', 'group_brake_toggle')]
        send(b'ed')
        assert [e for e in events() if e.get('event') in ('action', 'linear_motion', 'linear_stop', 'group_brake_toggle')] == before_actions
        assert all(r.get('motor_enabled') for r in state()['ts']['nodes']), state()
        steps.append(dict(step='TS e/d keys produce no native actions', passed=True))
        for expected in ('刹住', '释放'):
            count=len([e for e in events() if e.get('event')=='action' and e.get('result',{}).get('action')==10])
            before=len(moves());send(b'b')
            wait(lambda:len([e for e in events() if e.get('event')=='action' and e.get('result',{}).get('action')==10])==count+1 and next(r for r in state()['ts']['nodes'] if r['node_id']==1).get('brake')==expected, 'direct brake '+expected)
            wait(ts_idle, 'brake toggle settled')
            assert len(moves())==before, moves()[before:]
        send(b'r');send(b'0.05');send(b'\x1bOB')
        assert state().get('selected')==[2,1] and state().get('ts_edit'),state()
        steps.append(dict(step='input locks motor identity across down',passed=True))
        before=len(moves()); stop_before=len(stops());send(b'\r ')
        wait(lambda:state().get('ts_edit') is None,'STOP cancels Enter batch')
        assert len(moves())==before,('Enter outran STOP',moves()[before:])
        wait(lambda:stop_confirmed(stop_before, (1, 3)), 'STOP confirmations before new motion')
        wait(ts_idle,'STOP settles before new motion')
        before=len(moves())
        actions_before=len([e for e in events() if e.get('event') in ('action', 'linear_motion', 'linear_stop')])
        edit(b's',b'2')
        wait(lambda:state().get('ts_speeds',{}).get('1') == 2 and ts_idle(), 'speed setting settled')
        assert len(moves())==before and len([e for e in events() if e.get('event') in ('action', 'linear_motion', 'linear_stop')])==actions_before, 'speed setting must not issue control'
        origin=next(r['origin_mm'] for r in state()['ts']['nodes'] if r['node_id']==1)
        for hotkey,target in ((b'r',b'0.05'),(b'p',format(origin,'.17g').encode())):
            before=len(moves());edit(hotkey,target)
            wait(lambda:len(moves())==before+1,'one native linear motion '+hotkey.decode())
            wait(ts_idle,'native stable after '+hotkey.decode())
            assert moves()[-1]['result']['error']==0,moves()[-1]
            assert moves()[-1]['result']['requested_speed_mm_s']==2, moves()[-1]
            node1=next(r for r in state()['ts']['nodes'] if r['node_id']==1)
            assert node1['automatic_brake_used'] and node1['automatic_brake_confirmed'] and node1['brake']=='刹住', node1
        before=len(moves()); stop_before=len(stops())
        edit(b'r',b'0.5')
        wait(lambda:len(moves())==before+1, 'linear move submitted before stop')
        send(b' ')
        wait(lambda:len(stops())>stop_before, 'native linear stop submitted')
        wait(lambda:stop_confirmed(stop_before, (1, 3)), 'native stop confirmations')
        wait(ts_idle, 'native stop settled')
        assert stops()[-1]['result']['error']==0, stops()[-1]
        node1=next(r for r in state()['ts']['nodes'] if r['node_id']==1)
        assert node1['brake']=='刹住' and node1['automatic_brake_confirmed'], node1
        before=len(moves())
        # Both held -> release only selected nodes. Then a singleton toggles
        # ID3 via legacy action 10, making the group mixed. Group b must apply
        # only to the still released ID1 and independently confirm both.
        send(b'g')
        def brake_groups():
            return [e for e in events() if e.get('event')=='group_brake_toggle']
        group_brakes = len(brake_groups())
        send(b'b')
        wait(lambda: len(brake_groups()) == group_brakes + 1, 'group release receipt')
        wait(ts_idle, 'group release settled')
        released = brake_groups()[-1]['result']
        assert released['brake'] == '释放' and released['error'] == 0 and released['node_mask'] == 5, released
        assert {m['node_id'] for m in released['members'] if m['observation_confirmed'] and m['sent']} == {1, 3}, released
        group_brakes += 1
        count=len([e for e in events() if e.get('event')=='action' and e.get('result',{}).get('action')==10])
        send(b'jb')
        wait(lambda: len([e for e in events() if e.get('event')=='action' and e.get('result',{}).get('action')==10]) == count + 1,
             'single selected group member uses direct brake')
        wait(ts_idle, 'single selected brake settled')
        direct = [e for e in events() if e.get('event')=='action' and e.get('result',{}).get('action')==10][-1]['result']
        assert direct['node_id'] == 3 and direct['brake'] == '刹住', direct
        send(b'Jb')
        wait(lambda: len(brake_groups()) == group_brakes + 1, 'mixed group apply receipt')
        wait(ts_idle, 'mixed group apply settled')
        held = brake_groups()[-1]['result']
        assert held['brake'] == '刹住' and held['error'] == 0 and held['node_mask'] == 5, held
        assert {m['node_id'] for m in held['members'] if m['sent']} == {1}, held
        assert {m['node_id'] for m in held['members'] if m['observation_confirmed']} == {1, 3}, held
        assert len(moves()) == before
        steps.append(dict(step='group release and mixed apply, singleton uses legacy action', passed=True))
        edit(b's',b'2')
        wait(lambda:state().get('ts_speeds',{}).get('3') == 2 and ts_idle(), 'group speed setting settled')
        group_before=len([e for e in events() if e.get('event')=='linear_group_motion'])
        edit(b'r',b'0.05')
        wait(lambda:len([e for e in events() if e.get('event')=='linear_group_motion'])==group_before+1,
             'one simultaneous TS group submission')
        group=[e for e in events() if e.get('event')=='linear_group_motion'][group_before:]
        receipt=group[0]['result']; snapshot=group[0]['snapshot']
        assert receipt['error']==0 and receipt['node_mask']==5,receipt
        assert {m['node_id'] for m in receipt['members'] if m['sent']}=={1,3},receipt
        assert snapshot['managed_group_mask']==5,snapshot
        assert all(r.get('managed_group_member') for r in snapshot['nodes'] if r['node_id'] in (1,3)),snapshot
        audit=snapshot['tx_audit']; frames=audit['records']
        assert not audit['overflow'],audit
        a4=[(i,f) for i,f in enumerate(frames) if f['hex'].startswith('A4 ')]
        assert len(a4)==2 and [f['id'] for _,f in a4]==[0x141,0x143] and all(f['hal_accepted'] for _,f in a4),audit
        assert a4[1][0]==a4[0][0]+1,audit
        assert type(a4[0][1].get('receive_sequence')) is int and a4[0][1]['receive_sequence']==a4[1][1].get('receive_sequence'),audit
        assert len(moves())==before,('legacy serial fallback',moves()[before:])
        wait(lambda:ts_idle() and all(r.get('automatic_brake_confirmed') is True and
             r.get('automatic_brake_pending') is False and r.get('brake')=='刹住'
             for r in state().get('ts',{}).get('nodes',[]) if r['node_id'] in (1,3)),
             'both group members settled and braked')
        send(b'g')
        # Restore each native-recorded millimetre origin explicitly. UI Close never
        # auto-returns; its actual position/brake restoration checks stay intact.
        for node in (1,3):
            if state().get('selected') != [2,node]:
                send(b'\x1bOB')
                wait(lambda:state().get('selected')==[2,node],'select return node '+str(node))
            origin=next(r['origin_mm'] for r in state()['ts']['nodes'] if r['node_id']==node)
            origin_raw=next(r['origin_raw'] for r in state()['ts']['nodes'] if r['node_id']==node)
            before=len(moves())
            edit(b'p',format(origin,'.17g').encode())
            wait(lambda:len(moves())==before+1,'explicit origin request '+str(node))
            wait(ts_idle,'explicit native origin return '+str(node))
            assert moves()[-1]['result']['target_raw']==origin_raw, moves()[-1]
        assert not any(e.get('event')=='action' and e.get('result',{}).get('action') in (8,9) for e in events()), events()
        send(b'?');wait(lambda:state().get('view')=='help','unified help')
        send(b'\x1b[6~');send(b'\x1b');wait(lambda:state().get('view')=='main','help returns')
        changed=(32,120) if (rows,cols)!=(32,120) else (24,80)
        fcntl.ioctl(slave,termios.TIOCSWINSZ,struct.pack('HHHH',*changed,0,0));child.send_signal(signal.SIGWINCH)
        wait(lambda:(state().get('rows'),state().get('cols'))==changed,'live resize')
        send(b'q');pump(.3)
        # B was never enabled; native Close may still require its exact fresh
        # disabled observation. D remains explicit only if that guard reports.
        if not getattr(args,'ts_only',False) and child.poll() is None and state().get('exiting'):
            for _ in range(3):
                if state().get('selected')==[1,1]:break
                send(b'\t')
            send(b'D' if getattr(args,'mock_discovery','single')=='multiple' else b'd')
        deadline=time.monotonic()+12
        while child.poll() is None and time.monotonic()<deadline:pump(.05)
        code=child.wait(timeout=1);pump(.1)
        restored=termios.tcgetattr(slave)==original
        assert code==0 and restored,(code,restored,state())
        close=[e for e in events() if e.get('event')=='closed']
        assert close,('missing actual native Close report',events()[-2:])
        assert all(r['physical_stop_observed'] and r['position_restored'] and r['brake_hold_confirmed'] and r['final_brake']=='刹住' and not r['brake_write_needed'] for r in close[-1]['exit']['nodes']),close[-1]
        ts_audits = [e.get('snapshot', {}).get('tx_audit', {}) for e in events()]
        ts_sent = [r for audit in ts_audits for r in audit.get('records', []) if r.get('send_attempted')]
        assert ts_sent and not any(r['hex'].split()[0] in ('88', '80') for r in ts_sent), ts_sent
        steps.append(dict(step='TS transmit audit has no 0x88/0x80 frames', passed=True))
        result=dict(rows=rows,cols=cols,exit_code=code,terminal_restored=restored,steps=steps,
                    ts_linear_motion=[e['result'] for e in moves()],ts_group_motion=group,
                    ts_group_brake=[e['result'] for e in brake_groups()],ts_exit=close[-1].get('exit'),raw_bytes=len(raw))
        return result
    except BaseException as error:
        result=dict(rows=rows,cols=cols,error=str(error),steps=steps,last_state=state(),child_exit=child.poll())
        raise
    finally:
        (folder/'terminal.raw').write_bytes(raw)
        (folder/'result.json').write_text(json.dumps(result,ensure_ascii=False,indent=2)+'\n')
        if child.poll() is None:child.kill();child.wait()
        os.close(master);os.close(slave)


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--library',type=Path)
    parser.add_argument('--ts-only',action='store_true')
    parser.add_argument('--mock-discovery',choices=('single','multiple'),default='single')
    parser.add_argument('--ts5009-library',required=True,type=Path)
    parser.add_argument('--output',required=True,type=Path)
    args=parser.parse_args();args.output=args.output.resolve();args.output.mkdir(parents=True,exist_ok=False)
    if not args.ts_only and args.library is None:parser.error('--library required for AB')
    sizes=(((24,80),(20,60),(0,0)) if args.ts_only else ((24,80),) if args.mock_discovery=='multiple' else ((24,80),(32,120),(20,60)))
    result=[scenario(args,r,c) for r,c in sizes]
    (args.output/'summary.json').write_text(json.dumps(result,ensure_ascii=False,indent=2)+'\n')
    print(json.dumps(result,ensure_ascii=False,indent=2))


if __name__=='__main__':main()
