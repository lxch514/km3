"""Isolated filesystem/command simulation; never invokes SSH, systemd or hardware."""
import contextlib
import io
import json
import os
from pathlib import Path
import subprocess
import tempfile
import types
from unittest.mock import patch

HERE = Path(__file__).parent

def load(name):
    module = types.ModuleType(name)
    module.__file__ = str(HERE/(name+'.py'))
    exec(compile(Path(module.__file__).read_text(),module.__file__,'exec'),module.__dict__)
    return module

def exercise(stop_failure=False):
    prepare=load('prepare_rollback');rollback=load('rollback');commands=[]
    with tempfile.TemporaryDirectory(prefix='km3-m7-rollback-local-') as directory:
        root=Path(directory);prepare.ROOT=rollback.ROOT=root
        # The filesystem surrogate is owned by the local user, emulating board root.
        before_need=prepare.need;before_require=rollback.require
        prepare.need=lambda ok,message: None if message=='root required' else before_need(ok,message)
        rollback.require=lambda ok,message: None if message in ('root required','private root backup required') else before_require(ok,message)
        def write(name,data):
            p=root/name.lstrip('/');p.parent.mkdir(parents=True,exist_ok=True);p.write_bytes(data);return p
        write('/proc/device-tree/serial-number',b'board-test\0');write('/proc/sys/kernel/random/boot_id',b'boot-test')
        for iface in ('can0','can1'):
            write('/sys/class/net/'+iface+'/operstate',b'down');write('/sys/class/net/'+iface+'/statistics/tx_packets',b'0')
        cfg=write('/etc/km3/device.json',json.dumps({'network':{'sync_enabled':False},'storage':{'data_root':'/data/km3'}}).encode())
        for unit in (*prepare.UNITS,'km3-can.service'):write('/etc/systemd/system/'+unit,('OLD '+unit).encode())
        logs=root/'data/km3/logs';logs.mkdir(parents=True);logs.chmod(0o750)
        for unit in (*prepare.UNITS,'km3-can.service'):write('/data/km3/logs/'+unit.removesuffix('.service')+'.log',b'original log')
        old=root/'opt/km3/releases/old';old.mkdir(parents=True);(old/'manifest.json').write_text('{}')
        new=root/'opt/km3/releases/new';new.mkdir()
        current=root/'opt/km3/current';current.symlink_to('releases/old')
        def run(argv,**kwargs):
            commands.append(argv)
            output=''
            rc=0
            if argv[:2]==['systemctl','show']:
                output='exited' if 'SubState' in argv else 'active' if argv[2]=='km3-can.service' else 'active active active' if stop_failure else 'inactive inactive inactive'
            if argv[:2]==['systemctl','is-enabled']:output='enabled'
            if argv[:2]==['systemctl','is-active']:output='active'
            if argv[:2]==['systemctl','show'] and argv[2].endswith('.timer'):output='waiting'
            if argv[:2]==['systemctl','stop'] and stop_failure:rc=1
            return subprocess.CompletedProcess(argv,rc,output,'')
        with patch.object(prepare.subprocess,'run',side_effect=run),contextlib.redirect_stdout(io.StringIO()):
            rc=prepare.main(['--version','new','--expected-serial','board-test','--expected-boot-id','boot-test','--expected-current','releases/old','--expected-config-sha256',prepare.hashlib.sha256(cfg.read_bytes()).hexdigest()])
            assert rc==0
        base='/data/km3-m7-p0-rollback-new'
        current.unlink();current.symlink_to('releases/new');logs.chmod(0o700)
        for unit in prepare.UNITS:(root/'etc/systemd/system'/unit).write_bytes(b'NEW UNIT')
        replay=write('/data/km3/state/replay.json',b'new replay');latch=write('/data/km3/state/estop-latch.json',b'new latch')
        commands.clear()
        with patch.object(rollback.subprocess,'run',side_effect=run),contextlib.redirect_stdout(io.StringIO()):
            if stop_failure:
                try:rollback.main(base)
                except RuntimeError as error:assert 'SAFE STOP UNCONFIRMED' in str(error)
                else:raise AssertionError('unsafe stop accepted')
                assert os.readlink(current)=='releases/new'
                assert all((root/'etc/systemd/system'/unit).read_bytes()==b'NEW UNIT' for unit in prepare.UNITS)
            else:
                assert rollback.main(base)==0
                assert os.readlink(current)=='releases/old'
                assert logs.stat().st_mode&0o777==0o750
                assert all((root/'etc/systemd/system'/unit).read_bytes()==('OLD '+unit).encode() for unit in prepare.UNITS)
        assert replay.read_bytes()==b'new replay' and latch.read_bytes()==b'new latch'
        assert not any(argv[:2]==['systemctl','start'] or 'km3-can.service' in argv or argv[0] in ('ip','ssh','adb') for argv in commands)
        print(json.dumps({'case':'stop-failure' if stop_failure else 'successful-safe-stop','rc':0,'legacy_restart':False,'CAN_mutation':False,'persistent_state_preserved':True}))

exercise();exercise(True)
print('2 local rollback simulations passed; no live commands; temporary fixture removed')
