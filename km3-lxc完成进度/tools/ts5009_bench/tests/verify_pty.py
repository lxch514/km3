#!/usr/bin/env python3
"""TS compatibility entry now uses unified controls and TS-only owner isolation.

The common verifier covers full output-degree/manual/STOP/group/help/resize/q
flows. This wrapper retains real signal, exception and terminal recovery checks.
Esc cancels input; q exits, matching the shared body-lift interaction contract.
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


def lifecycle(library, output, action):
    folder=output/('80x24-'+action);folder.mkdir()
    master,slave=pty.openpty()
    fcntl.ioctl(slave,termios.TIOCSWINSZ,struct.pack('HHHH',24,80,0,0))
    original=termios.tcgetattr(slave)
    env=dict(os.environ,TERM='xterm-256color',PYTHONDONTWRITEBYTECODE='1',
             PYTHONPATH=str(Path(__file__).resolve().parents[2]))
    if action=='exception':
        program="""from lift_bench import unified_app
from ts5009_bench.__main__ import main
Original=unified_app.UnifiedBenchApp
class Bad(Original):
 def poll(self):
  super().poll()
  self.ts_owner.ready.result(timeout=2)
  raise RuntimeError('PTY统一界面测试异常')
unified_app.UnifiedBenchApp=Bad
raise SystemExit(main())
"""
        command=[sys.executable,'-c',program]
    else:
        command=[sys.executable,'-m','ts5009_bench']
    command += ['--mock','--interactive','--library',str(library),'--log-root',str(folder/'logs')]
    (folder/'command.json').write_text(json.dumps(command,ensure_ascii=False,indent=2)+'\n')
    child=subprocess.Popen(command,stdin=slave,stdout=slave,stderr=slave,env=env,close_fds=True)
    raw=bytearray();result={}
    def pump(seconds):
        end=time.monotonic()+seconds
        while time.monotonic()<end:
            if select.select([master],[],[],min(.1,max(0,end-time.monotonic())))[0]:
                try:data=os.read(master,65536)
                except OSError:break
                if not data:break
                raw.extend(data)
    try:
        pump(.7)
        if action=='esc':
            os.write(master,b'r1');pump(.1);os.write(master,b'\x1b');pump(.1);os.write(master,b'q')
        elif action in ('sigint','sigterm','sighup'):
            child.send_signal({'sigint':signal.SIGINT,'sigterm':signal.SIGTERM,'sighup':signal.SIGHUP}[action])
        pump(.6)
        code=child.wait(timeout=5);pump(.1)
        expected={'sigint':130,'sigterm':143,'sighup':129,'exception':1}.get(action,0)
        restored=termios.tcgetattr(slave)==original
        assert code==expected and restored,(action,code,expected,restored)
        files=list((folder/'logs').glob('*/bench.jsonl'))
        assert len(files)==1,files
        events=[json.loads(line) for line in files[0].read_text().splitlines()]
        assert not any(e.get('event') in ('action','output_motion') for e in events),events
        close=[e for e in events if e.get('event')=='closed']
        assert close,events[-2:]
        assert not list((folder/'logs').glob('*/ui-events.jsonl')),'TS-only opened AB session'
        result=dict(scenario=action,exit_code=code,terminal_restored=restored,ts_exit=close[-1]['exit'],raw_bytes=len(raw))
        return result
    except BaseException as error:
        result=dict(scenario=action,error=str(error),child_exit=child.poll());raise
    finally:
        (folder/'terminal.raw').write_bytes(raw)
        (folder/'result.json').write_text(json.dumps(result,ensure_ascii=False,indent=2)+'\n')
        if child.poll() is None:child.kill();child.wait()
        os.close(master);os.close(slave)


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--library',type=Path,required=True)
    parser.add_argument('--output',type=Path,required=True)
    args=parser.parse_args();args.output.mkdir(parents=True,exist_ok=False)
    from lift_bench.tests.verify_unified_pty import scenario
    shared=argparse.Namespace(library=None,ts5009_library=args.library.resolve(),output=args.output,ts_only=True)
    result=[scenario(shared,r,c) for r,c in ((24,80),(20,60),(0,0))]
    result += [lifecycle(args.library.resolve(),args.output,action) for action in ('esc','sigint','sigterm','sighup','exception')]
    (args.output/'summary.json').write_text(json.dumps(result,ensure_ascii=False,indent=2)+'\n')
    print(json.dumps(result,ensure_ascii=False,indent=2))


if __name__=='__main__':main()
