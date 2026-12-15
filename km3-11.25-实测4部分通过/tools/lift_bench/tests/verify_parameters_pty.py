#!/usr/bin/env python3
"""M28 two small PTY paths through actual ctypes/native mock; never hardware."""
import argparse
import fcntl
import hashlib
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
    parser.add_argument('--library',required=True,type=Path)
    parser.add_argument('--output',required=True,type=Path)
    parser.add_argument('--multi',action='store_true')
    parser.add_argument('--plain',action='store_true')
    args=parser.parse_args();args.output.mkdir(parents=True,exist_ok=True)
    library=args.library.resolve();master,slave=pty.openpty()
    cols=80 if args.plain else 60
    fcntl.ioctl(slave,termios.TIOCSWINSZ,struct.pack('HHHH',24,cols,0,0))
    initial=termios.tcgetattr(slave)
    env=dict(os.environ,TERM='xterm-256color',NO_COLOR='1',PYTHONPATH=str(Path(__file__).resolve().parents[2]))
    argv=[sys.executable,'-m','lift_bench','--mock','--library',str(library),'--log-root',str(args.output/'logs')]
    if args.multi:argv += ['--multi','--models','a,b']
    else:argv.append('--legacy-dual')
    if args.plain:argv.append('--no-tui')
    proc=subprocess.Popen(argv,stdin=slave,stdout=slave,stderr=slave,env=env,close_fds=True)
    captured=bytearray();report={};checks=[]
    def pump(seconds=.05):
        end=time.monotonic()+seconds
        while time.monotonic()<end:
            if select.select([master],[],[],max(0,end-time.monotonic()))[0]:
                try:data=os.read(master,65536)
                except OSError:break
                if not data:break
                captured.extend(data)
    def send(raw):
        if args.plain:
            raw={b'\r':b'\n',b'\t':'切换\n'.encode(),b'\x1b':'返回\n'.encode()}.get(raw,raw+b'\n')
        os.write(master,raw);pump(.1)
    def command(text):
        if args.plain:send(text[:1]+b' '+text[1:])
        else:send(text+b'\r')
    def events():
        roots=sorted((args.output/'logs').glob('*')) if (args.output/'logs').exists() else []
        path=roots[-1]/'ui-events.jsonl' if roots else None
        result=[]
        if path and path.exists():
            for line in path.read_text().splitlines():
                try:result.append(json.loads(line))
                except ValueError:pass
        return result
    def matches(event,**fields):
        return [row for row in events() if row['event']==event and all(row.get(k)==v for k,v in fields.items())]
    def wait(predicate,label,timeout=12):
        end=time.monotonic()+timeout
        while time.monotonic()<end:
            pump()
            if predicate():checks.append(label);return
            if proc.poll() is not None:raise AssertionError('child ended before '+label)
        raise AssertionError(label)
    try:
        if args.multi:
            wait(lambda:matches('discovery_finished',complete=True),'native mock discovery')
        else:
            end=time.monotonic()+12
            while not matches('session_owner_created') and time.monotonic()<end:send(b'\r')
        wait(lambda:matches('session_owner_created'),'native handle created')
        pump(.3)
        if args.multi:
            wait(lambda:matches('p65_acquire_submitted',source='startup',admission_rc=0) and
                 matches('action_finished',source='startup',model=1,id=1,action=17,result=0),
                 'automatic all-B disabled acquisition')
        command(b't12,21')
        wait(lambda:matches('parameter_finished',action=18,result=0),'profile typed completion')
        first=matches('profile_submitted')
        assert len(first)==1 and first[0]['acceleration_mm_s2']==12 and first[0]['deceleration_mm_s2']==21,first
        # Esc cancels an unfinished editor; Enter submits one ID change.
        if not args.plain:
            send(b'n12')
            send(b'\x1b')
            assert not matches('node_id_submitted')
        command(b'n12')
        send(b'y');send(b'y')
        wait(lambda:matches('parameter_finished',action=19),'node ID terminal cache')
        rows=matches('parameter_finished',action=19);last=rows[-1]
        assert last['id_write_attempted']==1 and last['controls_frozen']==1,last
        assert last['id_readback_confirmed']==1 and last['save_ack']==1 and last['reboot_verified']==0,last
        assert len(matches('node_id_submitted'))==1,'duplicate y must not replay'
        # Fenced A cannot admit enable, but Stop/exit remain reachable.
        send(b'e');send(b'x');send(b'q');pump(.3)
        if proc.poll() is None:
            # Disabled B feedback can age out. Use the existing explicit Unknown
            # communication release after its actual FD barrier, without FC/motion.
            send(b'u')
        wait(lambda:proc.poll() is not None,'safe process exit',15)
        assert proc.returncode==0,proc.returncode
        final=termios.tcgetattr(slave)
        assert final==initial,'termios restoration'
        decoded=captured.decode('utf-8','replace')
        assert '\x1b[?25h' in decoded or args.plain,'cursor restored'
        if args.plain:assert '\x1b[' not in decoded,'plain output must not use terminal escapes'
        sgr=__import__('collections').Counter(__import__('re').findall(r'\x1b\[[0-9;]*m',decoded))
        # curses.wrapper emits these pre-existing startup/cleanup palette resets;
        # pinned Grid tests separately require NO_COLOR frames to contain no SGR.
        assert set(sgr) <= {'\x1b[39;49m','\x1b[m','\x1b[37m','\x1b[40m'},sgr
        report=dict(ok=True,mock_only=True,multi=args.multi,plain=args.plain,cols=cols,rows=24,
                    library_sha256=hashlib.sha256(library.read_bytes()).hexdigest(),checks=checks,
                    profile=first[0],node_id=last,termios_restored=True,exit_code=proc.returncode,
                    startup_cleanup_sgr=dict(sgr),no_color_grid_test='test_parameters.ParameterFrameTests')
    finally:
        if proc.poll() is None:
            proc.kill();proc.wait();report['forced_cleanup']=True
        (args.output/'capture.ansi').write_bytes(captured)
        (args.output/'report.json').write_text(json.dumps(report,ensure_ascii=False,indent=2))
        os.close(master);os.close(slave)
    print(json.dumps(report,ensure_ascii=False))


if __name__=='__main__':main()
