#!/usr/bin/env python3
"""Actual curses/PTTY and FakeMulti only. No DSO, SDK or physical hardware."""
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


def fixture(output):
    from test_multi_ui import fixture as make
    app,fake=make(ids={0:[1,2,3,4],1:[1,2,3,4]},size=(120,32))
    app.box='ascii';fake.close_code=0
    for group in fake.groups.values():group.resources_closed=1
    for member in fake.snapshots.values():member.state.enabled=0
    original_build=app.build
    original_key=app.dispatch_key
    actions=[]
    def build():
        grid=original_build()
        (output/('screen-%dx%d.txt' % (app.cols,app.rows))).write_text('\n'.join(grid.to_lines())+'\n')
        return grid
    def dispatch(name,key):
        result=original_key(name,key)
        if name == 'm' and fake.requests:
            op=fake.snapshots[(1,1)].zero_operation
            op.operation_seq=1;op.stage=6;op.phase=2;op.ef_phase=2
            op.ef_admitted=1;op.zero_readback_confirmed=1
        actions.append(dict(name=name,key=key,selected=app.selected_key,edit_key=app.edit_key,editor=app.editor,
                            view=app.view,requests=fake.requests,reviews=fake.reviews,stops=fake.stops))
        (output/'keys.json').write_text(json.dumps(actions,ensure_ascii=False))
        return result
    app.build=build;app.dispatch_key=dispatch
    return app.run()


def main():
    parser=argparse.ArgumentParser()
    parser.add_argument('--output',required=True,type=Path)
    parser.add_argument('--fixture',action='store_true')
    args=parser.parse_args();args.output.mkdir(parents=True,exist_ok=True)
    if args.fixture:return fixture(args.output)
    master,slave=pty.openpty();initial=termios.tcgetattr(slave)
    fcntl.ioctl(slave,termios.TIOCSWINSZ,struct.pack('HHHH',32,120,0,0))
    env=dict(os.environ,TERM='xterm-256color',NO_COLOR='1',PYTHONPATH=str(Path(__file__).resolve().parents[2])+':'+str(Path(__file__).parent))
    proc=subprocess.Popen([sys.executable,__file__,'--fixture','--output',str(args.output)],stdin=slave,stdout=slave,stderr=slave,env=env)
    capture=bytearray();checks=[]
    def pump(seconds=.05):
        until=time.monotonic()+seconds
        while time.monotonic()<until:
            if select.select([master],[],[],max(0,until-time.monotonic()))[0]:
                try:data=os.read(master,65536)
                except OSError:break
                if not data:break
                capture.extend(data)
    def wait(predicate,label):
        until=time.monotonic()+4
        while time.monotonic()<until:
            pump()
            if predicate():checks.append(label);return
            if proc.poll() is not None:raise AssertionError(label+'; child ended')
        raise AssertionError(label)
    def send(raw):os.write(master,raw);pump(.12)
    def actions():
        try:return json.loads((args.output/'keys.json').read_text())
        except (OSError,ValueError):return []
    try:
        for cols,rows in ((120,32),(80,24),(60,24),(60,20)):
            fcntl.ioctl(slave,termios.TIOCSWINSZ,struct.pack('HHHH',rows,cols,0,0));proc.send_signal(signal.SIGWINCH)
            path=args.output/('screen-%dx%d.txt' % (cols,rows))
            wait(path.exists,'actual resize %dx%d' % (cols,rows))
            lines=path.read_text().splitlines();assert len(lines)==rows
            assert all('%s / ID%d' % (m,i) in '\n'.join(lines) for m in 'AB' for i in range(1,5))
        send(b'p12');wait(lambda:actions() and actions()[-1]['editor']=='12','digits 1/2 stay in locked input')
        assert actions()[-1]['selected']==[0,1] and actions()[-1]['edit_key']==[0,1]
        assert not actions()[-1]['requests'] and not actions()[-1]['reviews']
        send(b'\x1b');send(b'\t');send(b'm')
        wait(lambda:len(actions()[-1]['requests'])==1,'mechanical zero directly submits')
        assert actions()[-1]['requests'][0][:3]==[1,1,15],actions()[-1]['requests']
        send(b'y');pump(.2)
        assert len(actions()[-1]['requests'])==1,'y must not replay zero'
        send(b' ');wait(lambda:actions()[-1]['stops']>=1,'global stop works after direct action')
        send(b'\x1b');send(b'q');wait(lambda:proc.poll() is not None,'normal guarded shutdown')
        assert proc.wait(timeout=1)==0
        assert termios.tcgetattr(slave)==initial,'termios must be restored'
        report=dict(status='passed',fake=True,DSO=False,hardware=False,exit_code=0,termios_restored=True,NO_COLOR=True,ASCII=True,checks=checks)
        (args.output/'result.json').write_text(json.dumps(report,ensure_ascii=False,indent=2)+'\n')
        print(json.dumps(report,ensure_ascii=False))
    finally:
        if proc.poll() is None:proc.kill();proc.wait(timeout=3)
        (args.output/'terminal.raw').write_bytes(capture)
        os.close(master);os.close(slave)
    return 0


if __name__=='__main__':raise SystemExit(main())
