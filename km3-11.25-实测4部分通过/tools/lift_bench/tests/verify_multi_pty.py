#!/usr/bin/env python3
"""Real PTY, immutable host DSO, native mock only; all actions are local."""
import argparse
import fcntl
import json
import os
from pathlib import Path
import pty
import select
import struct
import subprocess
import sys
import termios
import time


def main():
    parser=argparse.ArgumentParser()
    parser.add_argument('--library',required=True)
    parser.add_argument('--output',required=True,type=Path)
    parser.add_argument('--plain',action='store_true',help='same native mock keys through actual --no-tui linear session')
    parser.add_argument('--manual-clear',action='store_true',help='inject native mock device alarms and exercise per-member v recovery before normal motion')
    args=parser.parse_args();args.output.mkdir(parents=True,exist_ok=True)
    master,slave=pty.openpty()
    fcntl.ioctl(slave,termios.TIOCSWINSZ,struct.pack('HHHH',24,80,0,0))
    initial=termios.tcgetattr(slave)
    env=dict(os.environ,TERM='xterm-256color',NO_COLOR='1',PYTHONPATH=str(Path(__file__).resolve().parents[2]))
    argv=[sys.executable,'-m','lift_bench','--multi','--models','a,b','--mock','--mock-discovery','multiple',
        '--library',str(Path(args.library).resolve()),'--log-root',str(args.output/'logs')]
    if args.plain:argv.append('--no-tui')
    if args.manual_clear:
        wrapper = '''
from lift_bench import multi_app
from lift_bench.__main__ import main
Original = multi_app.MultiBenchApp
class Injected(Original):
    def __init__(self, *args, **kwargs):
        assert len(args) > 2 and args[2] is True, "test injection requires explicit mock"
        self.test_alarm_injected = False
        super().__init__(*args, **kwargs)
    def _poll_actions(self):
        super()._poll_actions()
        if self.test_alarm_injected or not self.backend or not self.working[1]:
            return
        if any(self.backend.action_result(1, ident, 17)[0] == 0 or self.backend.action_result(1, ident, 17)[1] != 0 for ident in self.working[1]):
            return
        if any(member.state.busy for member in self.members.values()):
            return
        # Fixture only: alarms arise after the operator's original explicit D
        # has established the other powered joints' required safe state.
        self.test_alarm_injected = True
        assert self.backend.request(0, 1, 12, 1) == 0
        assert self.backend.request(1, 1, 12, 0) == 0
multi_app.MultiBenchApp = Injected
raise SystemExit(main())
'''
        argv=[sys.executable,'-c',wrapper,*argv[3:]]
    proc=subprocess.Popen(argv,stdin=slave,stdout=slave,stderr=slave,env=env,close_fds=True)
    capture=bytearray();report={};steps=[]
    def pump(seconds=.04):
        end=time.monotonic()+seconds
        while time.monotonic()<end:
            if select.select([master],[],[],max(0,end-time.monotonic()))[0]:
                try:data=os.read(master,65536)
                except OSError:break
                if not data:break
                capture.extend(data)
    def send(raw):
        if args.plain:
            aliases={b'\r':'',b'\t':'切换',b'\x1b':'返回',b'\x1bOB':'下',b'\x1bOA':'上',b' ':'停止'}
            if raw in aliases:raw=(aliases[raw]+'\n').encode()
            elif raw.endswith(b'\r') and raw[:1] in (b'r',b'p',b's',b'c',b'a',b'l',b't'):
                raw=raw[:1]+b' '+raw[1:-1]+b'\n'
            else:raw+=b'\n'
        os.write(master,raw);pump(.08)
    def session():
        rows=sorted((args.output/'logs').glob('*')) if (args.output/'logs').exists() else []
        return rows[-1] if rows else None
    def events():
        root=session();path=root/'ui-events.jsonl' if root else None
        result=[]
        if path and path.exists():
            for row in path.read_text().splitlines():
                try:result.append(json.loads(row))
                except ValueError:pass
        return result
    def wait(predicate,label,seconds=12):
        end=time.monotonic()+seconds
        while time.monotonic()<end:
            pump()
            if predicate():steps.append(dict(step=label,status='passed'));return
            if proc.poll() is not None:raise AssertionError('child ended before '+label)
        raise AssertionError(label)
    def event_after(offset,event,**fields):
        return next((e for e in events()[offset:] if e['event']==event and all(e.get(k)==v for k,v in fields.items())),None)
    def command(raw,event,**fields):
        before=len(events());send(raw)
        wait(lambda:event_after(before,event,**fields),event+' '+str(fields),35 if event in ('review_ready','execute_finished') else 12)
        return event_after(before,event,**fields)
    def action(raw,model,identity,number,double=False):
        before=len(events());send(raw)
        # An enable with stale feedback uses the native capture action 14.
        candidates=(1,14) if raw==b'e' else (number,)
        wait(lambda:any(event_after(before,'action_finished',model=model,id=identity,action=n) for n in candidates),
             'member action '+str((model,identity,number)))
        completed=[e for e in events()[before:] if e['event']=='action_finished' and
                   e.get('model')==model and e.get('id')==identity and e.get('action') in candidates]
        assert len(completed)==1 and completed[0]['result']==0,completed
        submitted=[e for e in events()[before:] if e['event']=='action_submitted' and
                   e.get('model')==model and e.get('id')==identity and e.get('action') in candidates]
        assert len(submitted)==1,submitted
        return completed[0]
    def edit(raw,event=None,**fields):
        before=len(events());send(raw+b'\r')
        if event:
            wait(lambda:event_after(before,event,**fields),event+' '+str(fields))
            return event_after(before,event,**fields)
    def special_counts():
        path=session()/'B'/'frames.jsonl'
        counts=dict(FC=0,FD=0,EF=0)
        for line in path.read_text().splitlines() if path.exists() else []:
            try:row=json.loads(line)
            except ValueError:continue
            if row.get('direction')!='TX':continue
            slot=bytes.fromhex(row['bytes'])[2:12]  # B ID1 only.
            if len(slot)==10 and slot[:9]==b'\xff'*9 and slot[9] in (0xFC,0xFD,0xEF):
                counts[{0xFC:'FC',0xFD:'FD',0xEF:'EF'}[slot[9]]]+=1
        return counts
    def finish_execution(review, model):
        ticket=review['ticket']
        wait(lambda:any(e['event']=='execute_submitted' and e.get('model')==model and e.get('ticket')==ticket for e in events()),'Enter/R automatic execute admission')
        send(b'\r\r');send(b'R')
        wait(lambda:any(e['event']=='execute_finished' and e.get('model')==model and e.get('ticket')==ticket for e in events()),'automatic execute finished',35)
        logged=events()
        attempts=[e for e in logged if e['event']=='execute_submitted' and e.get('model')==model and e.get('ticket')==ticket]
        assert len(attempts)==1,attempts
        execution=next(e for e in reversed(logged) if e['event']=='execute_finished' and e.get('model')==model and e.get('ticket')==ticket)
        assert execution['result']==0,execution
        return execution
    def bulk(raw,model,ids,kind,values=None):
        before=len(events());send(raw)
        wait(lambda:event_after(before,'bulk_started',model=model,kind=kind),'bulk started '+kind)
        started=event_after(before,'bulk_started',model=model,kind=kind)
        assert started['members']==ids and (values is None or started['values']==values),started
        operation=started['operation_id']
        wait(lambda:event_after(before,'bulk_finished',operation_id=operation),'bulk finished '+kind,35)
        logged=events()[before:]
        for ident in ids:
            for event in ('bulk_member_admission','bulk_member_admitted','bulk_member_finished'):
                matches=[e for e in logged if e['event']==event and e.get('operation_id')==operation and e.get('id')==ident]
                assert len(matches)==1,matches
                if event=='bulk_member_admitted':assert matches[0]['admission_rc']==0,matches
                if event=='bulk_member_finished':assert matches[0]['result']==0,matches
        if kind=='range':
            for ident in ids:
                submitted=[e for e in logged if e['event']=='range_submitted' and e.get('model')==model and e.get('id')==ident]
                assert len(submitted)==1 and submitted[0]['admission_rc']==0 and [submitted[0]['minimum'],submitted[0]['maximum']]==values,submitted
                completed=[e for e in logged if e['event']=='action_finished' and e.get('model')==model and e.get('id')==ident and e.get('action')==16]
                assert len(completed)==1 and completed[0]['result']==0 and '[-20,20]' in completed[0]['message'],completed
        finished=event_after(before,'bulk_finished',operation_id=operation)
        assert finished['complete'] and [r['id'] for r in finished['results']]==ids,finished
        assert all(r['result']==0 for r in finished['results']),finished
        assert not any(e['event']=='bulk_member_unknown' and e.get('operation_id')==operation for e in logged),logged
        return finished
    def review_execute(raw,model):
        review=command(raw+b'\r','review_ready',model=model)
        assert review.get('frozen'),review
        finish_execution(review,model)
    down=b'\x1bOB';up=b'\x1bOA'
    try:
        wait(lambda:any(e['event']=='discovery_finished' and e.get('complete') for e in events()),'multiple ID discovery',16)
        wait(lambda:any(e['event']=='session_owner_created' for e in events()),'automatic session owner')
        send(down);send(b'\t');send(down)  # A ID7 and B ID4, preserving the per-member matrix below.
        root=session();settings=json.loads((root/'session.json').read_text())
        assert [r['id'] for r in settings['members']['0']]==[1,7],settings
        assert [r['id'] for r in settings['members']['1']]==[1,4],settings
        assert settings['linear_speed_abi_version']==1 and settings['units']==dict(A='mm / mm/s',B='deg / deg/s'),settings
        # Complete automatic startup acquisition before explicitly testing D.
        wait(lambda:all(any(e['event']=='action_finished' and e.get('source')=='startup' and
                            e.get('model')==1 and e.get('id')==ident and e.get('action')==17 and e.get('result')==0
                            for e in events()) for ident in (1,4)), 'automatic whole B acquisition')
        before=len(events());send(b'D')
        wait(lambda:all(event_after(before,'action_finished',source='manual',model=1,id=ident,action=17,result=0)
                        for ident in (1,4)), 'manual whole B acquisition')
        wait(lambda:next((e.get('fresh') for e in reversed(events()) if e['event']=='member_state_changed' and e.get('model')==1 and e.get('id')==4),1)==0,'disabled B feedback truthfully ages out')
        if args.manual_clear:
            wait(lambda:any(e['event']=='member_state_changed' and e.get('model')==0 and e.get('id')==1 and e.get('active_alarm') and e.get('device_warning') and not e.get('device_fault') for e in events()),'A warning without Fault is visible')
            wait(lambda:any(e['event']=='member_state_changed' and e.get('model')==1 and e.get('id')==1 and e.get('fault_bits')==2 for e in events()),'B actual fault bits visible')
            send(b'\t');send(up)  # A ID1, rather than the last selected ID7.
            command(b'e','request_blocked_device_alarm',model=0,id=1)
            action(b'v',0,1,5,True)
            wait(lambda:next((e.get('active_alarm') for e in reversed(events()) if e['event']=='member_state_changed' and e.get('model')==0 and e.get('id')==1),1)==0,'A v clears active error')
            send(down)  # Restore A ID7 for the original enable order below.
            send(b'\t');send(up)  # B ID1, rather than ID4.
            command(b'e','request_blocked_device_alarm',model=1,id=1)
            special_before=special_counts()
            action(b'v',1,1,5,True)
            special_after=special_counts()
            manual_clear_special_delta={k:special_after[k]-special_before[k] for k in special_before}
            assert manual_clear_special_delta==dict(FC=1,FD=0,EF=0),manual_clear_special_delta
            wait(lambda:next((bool(e.get('enabled')) and not e.get('active_alarm') for e in reversed(events()) if e['event']=='member_state_changed' and e.get('model')==1 and e.get('id')==1),False),'B v reenables without active error')
            send(down)  # Restore ID4 for the original D/e/zero/group matrix below.
        # B4/B1 and A7/A1 enable independently; ACK is always a typed operator key.
        action(b'e',1,4,1);action(b'!',1,4,11)
        send(up);action(b'e',1,1,1);action(b'!',1,1,11)
        send(b'\t');action(b'e',0,7,1)
        send(up);action(b'e',0,1,1)
        action(b'm',0,1,10,True)
        edit(b'c5','action_finished',model=0,id=1,action=9)
        edit(b'l-20,20','action_finished',model=0,id=1,action=16)
        # Preserve bounded trajectory duration with physical mm/s inputs, not old rpm numerals.
        changed=edit(b's0.8','speed_changed',model=0,id=1)
        assert changed['speed']==0.8 and changed['speed_unit']=='mm/s',changed
        action(b'e',0,1,1);action(b'!',0,1,11)
        review_execute(b'r0.1',0)
        send(b'\t')
        action(b'm',1,1,15,True)
        action(b'e',1,1,1);action(b'!',1,1,11)
        wait(lambda:next((e.get('stationary_observed') for e in reversed(events()) if e['event']=='member_state_changed' and e.get('model')==1 and e.get('id')==1),0)==1,'B stable observation before range')
        edit(b'l-20,20','action_finished',model=1,id=1,action=16)
        before=len(events());send(b's');assert '不提供限速'.encode() in capture
        assert not event_after(before,'speed_changed',model=1,id=1)
        review_execute(b'p0.1',1)
        # B group defaults to all working members; one Enter executes one
        # frozen group ticket, and j/J change selection without moving.
        send(b'g')
        bulk(b'd',1,[1,4],'action')
        bulk(b'e',1,[1,4],'enable')
        bulk(b'!',1,[1,4],'action')
        setting=edit(b'a0.05','group_setting_applied',model=1,kind='a')
        assert setting['members']==[1,4] and setting['value']==0.05,setting
        ready=command(b'r0.05\r','review_ready',model=1)
        assert [r['id'] for r in ready['frozen']]==[1,4],ready
        finish_execution(ready,1)
        for direction in (b'f',b'b'):
            ready=command(direction,'review_ready',model=1)
            assert [r['id'] for r in ready['frozen']]==[1,4],ready
            finish_execution(ready,1)
        selected=command(b'j','group_selection_changed',model=1)
        assert selected['ids']==[4],selected
        ready=command(b'p0.15\r','review_ready',model=1)
        assert [r['id'] for r in ready['frozen']]==[4],ready
        finish_execution(ready,1)
        selected=command(b'J','group_selection_changed',model=1)
        assert selected['ids']==[1,4],selected
        selected=command(b'J','group_selection_changed',model=1)
        assert selected['ids']==[],selected
        selected=command(b'J','group_selection_changed',model=1)
        assert selected['ids']==[1,4],selected
        # Same-model A configuration is applied serially to every selected
        # member. Reversed endpoints exercise normalization and readback.
        send(b'\t')
        setting=edit(b's0.8','group_setting_applied',model=0,kind='s')
        assert setting['members']==[1,7] and setting['value']==0.8,setting
        setting=edit(b'a0.05','group_setting_applied',model=0,kind='a')
        assert setting['members']==[1,7] and setting['value']==0.05,setting
        bulk(b'm',0,[1,7],'action')
        bulk(b'l20,-20\r',0,[1,7],'range',values=[-20,20])
        bulk(b'c5\r',0,[1,7],'action',values=[5])
        bulk(b't12,21\r',0,[1,7],'profile',values=[12,21])
        bulk(b'e',0,[1,7],'enable')
        bulk(b'!',0,[1,7],'action')
        ready=command(b'p0.15\r','review_ready',model=0)
        assert [r['id'] for r in ready['frozen']]==[1,7],ready
        assert ready['speed_unit']=='mm/s' and [r['speed'] for r in ready['frozen']]==[0.8,0.8],ready
        assert all(r['speed_unit']=='mm/s' for r in ready['frozen']),ready
        finish_execution(ready,0)
        stopped=command(b'x','stop_requested',all_members=False)
        assert stopped['members']==[1,7] and stopped['results']==[0,0] and stopped['result']==0,stopped
        send(b'g')  # Return to single-member exit handling.
        send(down)  # A ID7 for the existing per-member disable matrix.
        # Floor resize, help/cancel and stop remain in the real keyboard path.
        fcntl.ioctl(slave,termios.TIOCSWINSZ,struct.pack('HHHH',20,60,0,0));pump(.15)
        send(b'?');send(b'\x1b');send(b' ')
        exit_offset=len(events())
        command(b'q','exit_requested')
        wait(lambda:event_after(exit_offset,'exit_blocker_selected',model=1,id=1,previous_model=0,previous_id=7),
             'q selects actual enabled B1 close blocker')
        focus=[e for e in events()[exit_offset:] if e['event']=='exit_blocker_selected' and e.get('model')==1 and e.get('id')==1]
        assert len(focus)==1,focus
        fcntl.ioctl(slave,termios.TIOCSWINSZ,struct.pack('HHHH',10,39,0,0));pump(.15)
        send(b'\t')  # Explicitly return from the reported B1 blocker to retained A ID7.
        action(b'd',0,7,3,True);send(up);action(b'd',0,1,3,True)
        send(b'\t');send(down);action(b'd',1,4,3,True);send(up);action(b'd',1,1,3,True)
        pump(.5)
        if proc.poll() is None:
            send(b'u')
        wait(lambda:proc.poll() is not None,'terminal shutdown',8)
        assert proc.wait(timeout=1)==0
        pump(.1)
        assert termios.tcgetattr(slave)==initial
        if args.plain:assert b'\x1b' not in capture,'plain interaction must not emit ANSI'
        logged=events()
        log_status=json.loads((root/'ui-close-status.json').read_text())
        assert not any(log_status[k] for k in ('errors','dropped','pending','failed')),log_status
        assert log_status['closed'] and not log_status['worker_alive'],log_status
        assert sum(e['event']=='action_submitted' and e.get('action')==15 for e in logged)==1
        for source in ('startup','manual'):
            acquisitions=[e for e in logged if e['event']=='p65_acquire_submitted' and e.get('source')==source]
            assert len(acquisitions)==1,acquisitions
            acquired=acquisitions[0]
            assert acquired['ids']==[1,4] and acquired['admission_rc']==0,acquired
            for ident in (1,4):
                completions=[e for e in logged if e['event']=='action_finished' and e.get('source')==source and
                             e.get('ticket')==acquired['ticket'] and e.get('model')==1 and
                             e.get('id')==ident and e.get('action')==17]
                assert len(completions)==1 and completions[0]['result']==0,completions
        assert sum(e['event']=='p65_acquire_submitted' for e in logged)==2
        assert not any(e['event']=='action_submitted' and e.get('confirmations')!=2 for e in logged if e.get('action') in (3,10,15))
        assert not any(e['event']=='action_finished' and e.get('result') for e in logged)
        if args.manual_clear:
            clears=[e for e in logged if e['event']=='action_submitted' and e.get('action')==5]
            assert [(e['model'],e['id']) for e in clears]==[(0,1),(1,1)],clears
        report=dict(status='passed',native_mock=True,hardware=False,plain=args.plain,exit_code=proc.returncode,
                    termios_restored=True,A_ids=[1,7],B_ids=[1,4],mechanical_zero='per-member A/B',
                    workflows=['speed','range','scale A','relative','absolute','A group','B group','stop','exit'],
                    ui_log_status=log_status,persistence_verified=False,steps=steps)
        report.update(pasted_enter_never_repeats_execution=True,direct_actions=True,exit_floor=[39,10],manual_clear=args.manual_clear,manual_clear_special_delta=manual_clear_special_delta if args.manual_clear else None)
    finally:
        if proc.poll() is None:
            # Failure cleanup is deliberately a process-boundary kill of mock
            # only. Never interpret it as native Close or physical stopping.
            proc.kill();proc.wait(timeout=3)
        (args.output/'capture.ansi').write_bytes(capture)
        (args.output/'result.json').write_text(json.dumps(report or dict(status='failed',steps=steps,child_exit_code=proc.returncode),ensure_ascii=False,indent=2)+'\n')
        os.close(master);os.close(slave)
    print(json.dumps(report,ensure_ascii=False))


if __name__=='__main__':main()
