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

def exercise(stop_failure=False, command_shape='empty'):
    prepare=load('prepare_rollback');rollback=load('rollback');merge=load('merge_config');commands=[]
    with tempfile.TemporaryDirectory(prefix='km3-m7-rollback-local-') as directory:
        root=Path(directory);prepare.ROOT=rollback.ROOT=merge.ROOT=root
        # The filesystem surrogate is owned by the local user, emulating board root.
        before_need=prepare.need;before_require=rollback.require
        prepare.need=lambda ok,message: None if message in ('root required','unsafe public config','unexpected key metadata; refresh plan','unsafe key ancestor') else before_need(ok,message)
        rollback.require=lambda ok,message: None if message in ('root required','private root backup required') else before_require(ok,message)
        before_merge_need=merge.need
        merge.need=lambda ok,message: None if message in ('root required','private root backup required','key metadata migration failed') else before_merge_need(ok,message)
        def write(name,data):
            p=root/name.lstrip('/');p.parent.mkdir(parents=True,exist_ok=True);p.write_bytes(data);return p
        write('/proc/device-tree/serial-number',b'board-test\0');write('/proc/sys/kernel/random/boot_id',b'boot-test')
        for iface in ('can0','can1'):
            write('/sys/class/net/'+iface+'/operstate',b'down');write('/sys/class/net/'+iface+'/statistics/tx_packets',b'0')
        config={'network':{'sync_enabled':False},'storage':{'data_root':'/data/km3'},'security':{'device_key_file':'/etc/km3/keys/device.ed25519'},'other':{'preserve':['yes',42]}}
        if command_shape!='absent':config['command']={} if command_shape=='empty' else {'max_pending':77,'custom_nested':{'keep':True}}
        if command_shape=='invalid-list':config['command']=[]
        cfg=write('/etc/km3/device.json',json.dumps(config).encode())
        original_cfg=cfg.read_bytes();cfg.chmod(0o640);os.setxattr(cfg,'user.km3-test',b'preserve-config-attrs')
        key=write('/etc/km3/keys/device.ed25519',b'LOCAL SYNTHETIC KEY NEVER READ BY SCRIPTS');key.chmod(0o600);key_inode=key.stat().st_ino
        for unit in (*prepare.UNITS,'km3-can.service'):write('/etc/systemd/system/'+unit,('OLD '+unit).encode())
        logs=root/'data/km3/logs';logs.mkdir(parents=True);logs.chmod(0o750)
        for unit in (*prepare.UNITS,'km3-can.service'):write('/data/km3/logs/'+unit.removesuffix('.service')+'.log',b'original log')
        old=root/'opt/km3/releases/old';old.mkdir(parents=True);(old/'manifest.json').write_text('{}')
        (old/'km3-core').write_bytes(b'FAKE LOCAL OLD ELF');prepare.OLD_SHA256={'km3-core':prepare.hashlib.sha256(b'FAKE LOCAL OLD ELF').hexdigest()}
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
        if command_shape=='invalid-list':
            with patch.object(prepare.subprocess,'run',side_effect=run),contextlib.redirect_stdout(io.StringIO()):
                try:prepare.main(['--version','new','--expected-serial','board-test','--expected-boot-id','boot-test','--expected-current','releases/old','--expected-config-sha256',prepare.hashlib.sha256(cfg.read_bytes()).hexdigest()])
                except RuntimeError as error:assert 'invalid command config section' in str(error)
                else:raise AssertionError('present non-dict command accepted')
            assert cfg.read_bytes()==original_cfg and key.stat().st_mode&0o777==0o600
            assert not (root/'data/km3-m7-p1-rollback-new').exists()
            print(json.dumps({'case':'reject-present-nondict-command','rc':0,'config_unchanged':True,'timer_not_queued':True}));return
        with patch.object(prepare.subprocess,'run',side_effect=run),contextlib.redirect_stdout(io.StringIO()):
            rc=prepare.main(['--version','new','--expected-serial','board-test','--expected-boot-id','boot-test','--expected-current','releases/old','--expected-config-sha256',prepare.hashlib.sha256(cfg.read_bytes()).hexdigest()])
            assert rc==0
        base='/data/km3-m7-p1-rollback-new'
        def inactive_timer(argv,**kwargs):return subprocess.CompletedProcess(argv,3,'inactive','')
        with patch.object(merge.subprocess,'run',side_effect=inactive_timer),contextlib.redirect_stdout(io.StringIO()):
            try:merge.main(base)
            except RuntimeError as error:assert 'rollback timer not queued' in str(error)
            else:raise AssertionError('unqueued merge accepted')
        assert cfg.read_bytes()==original_cfg and key.stat().st_mode&0o777==0o600
        with patch.object(merge.subprocess,'run',side_effect=run), patch.object(merge.os,'chown'),contextlib.redirect_stdout(io.StringIO()):
            merge.main(base)
        candidate=json.loads(cfg.read_bytes())
        assert os.getxattr(cfg,'user.km3-test')==b'preserve-config-attrs'
        assert candidate['other']=={'preserve':['yes',42]}
        assert candidate['network']['direct_allowed_peers']==['192.168.144.11']
        assert candidate['command']=={**config.get('command',{}),'timeout_max_ms':60000,'future_skew_ms':30000}
        assert key.stat().st_ino==key_inode and key.stat().st_mode&0o777==0o640

        current.unlink();current.symlink_to('releases/new');logs.chmod(0o700)
        for unit in prepare.UNITS:(root/'etc/systemd/system'/unit).write_bytes(b'NEW UNIT')
        replay=write('/data/km3/state/replay.json',b'new replay');latch=write('/data/km3/state/estop-latch.json',b'new latch')
        commands.clear()
        with patch.object(rollback.subprocess,'run',side_effect=run),patch.object(rollback.os,'chown'),contextlib.redirect_stdout(io.StringIO()):
            if stop_failure:
                try:rollback.main(base)
                except RuntimeError as error:assert 'SAFE STOP UNCONFIRMED' in str(error)
                else:raise AssertionError('unsafe stop accepted')
                assert os.readlink(current)=='releases/new'
                assert all((root/'etc/systemd/system'/unit).read_bytes()==b'NEW UNIT' for unit in prepare.UNITS)
            else:
                assert rollback.main(base)==0
                assert os.readlink(current)=='releases/old'
                assert os.getxattr(cfg,'user.km3-test')==b'preserve-config-attrs'
                assert cfg.read_bytes()==original_cfg and cfg.stat().st_mode&0o777==0o640
                assert key.stat().st_ino==key_inode and key.stat().st_mode&0o777==0o600
                assert logs.stat().st_mode&0o777==0o750
                assert all((root/'etc/systemd/system'/unit).read_bytes()==('OLD '+unit).encode() for unit in prepare.UNITS)
        assert replay.read_bytes()==b'new replay' and latch.read_bytes()==b'new latch'
        assert not any(argv[:2]==['systemctl','start'] or 'km3-can.service' in argv or argv[0] in ('ip','ssh','adb') for argv in commands)
        print(json.dumps({'command_shape':command_shape,'inactive_timer_refused':True,'case':'stop-failure' if stop_failure else 'successful-safe-stop','rc':0,'legacy_restart':False,'CAN_mutation':False,'persistent_state_preserved':True}))

for shape in ['absent','empty','existing-other-key']:
    exercise(False,shape);exercise(True,shape)
exercise(False,'invalid-list')
print('6 local P1 prepare/merge/rollback simulations passed, each inactive-timer refusal, plus present-nondict rejection; no live commands; temporary fixtures removed')
