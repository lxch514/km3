#!/usr/bin/env python3
"""Root review required. One native readonly inventory; no hardware setup."""
import datetime
import fcntl
import select
import struct
import termios
import hashlib
import json
import os
from pathlib import Path, PurePosixPath
import re
import shlex
import signal
import subprocess
import sys
import time
import traceback

BASE = Path('/data/km3/ts5009-lift')
PROTECTED = (Path('/etc/km3/device.json'), Path('/etc/km3/can.env'))
COMMANDS = ('9A', '9C', '8C', '92', '90', '94')


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def safe_file(root, name):
    p = PurePosixPath(name)
    require(name and p.as_posix() == name and not p.is_absolute() and
            all(part not in ('.', '..') for part in p.parts), 'unsafe manifest path: '+name)
    target = root
    for part in p.parts:
        target = target / part
        require(not target.is_symlink(), 'symlink in package: '+str(target))
    require(target.is_file(), 'missing package file: '+str(target))
    return target


def hashes(root, filename):
    entries = {}
    for line in (root / filename).read_text().splitlines():
        match = re.fullmatch(r'([0-9a-f]{64})  (.+)', line)
        require(match is not None, 'invalid checksum line in '+filename)
        sha, name = match.groups()
        require(name not in entries, 'duplicate checksum entry')
        require(digest(safe_file(root, name)) == sha, 'checksum mismatch: '+name)
        entries[name] = sha
    require(entries, 'empty '+filename)
    return entries


def package(root, source_sha):
    require(root.is_dir() and not root.is_symlink(), 'installed root missing or symlink')
    manifest = json.loads(safe_file(root, 'MANIFEST.json').read_text())
    require(manifest.get('source_sha') == source_sha and manifest.get('architecture') == 'aarch64', 'manifest identity mismatch')
    entries = manifest['files']
    names = set()
    for e in entries:
        name = e['path']
        require(name not in names, 'duplicate manifest entry')
        names.add(name)
        p = safe_file(root, name)
        require(p.stat().st_size == e['size'] and digest(p) == e['sha256'], 'manifest mismatch: '+name)
    sums = hashes(root, 'SHA256SUMS')
    require(set(sums) == names | {'MANIFEST.json'}, 'SHA256SUMS coverage mismatch')
    ins = hashes(root, 'INSTALL-SHA256SUMS')
    require(set(ins) == {'config.json', 'INSTALL-RECEIPT.json'}, 'INSTALL-SHA256SUMS coverage mismatch')
    receipt = json.loads(safe_file(root, 'INSTALL-RECEIPT.json').read_text())
    require(receipt.get('source_sha') == source_sha and receipt.get('generated_config_sha256') == ins['config.json'], 'install receipt mismatch')
    cfg = json.loads(safe_file(root, 'config.json').read_text())
    require(cfg.get('schema') == 1 and cfg.get('bus') == 'can-2' and cfg.get('interface') == 'can1' and cfg.get('bitrate') == 1000000 and str(cfg.get('bitrate_source', '')).strip(), 'bus configuration invalid')
    nodes = cfg['nodes']
    require(len(nodes) == 2 and {n['node_id'] for n in nodes} == {1, 3}, 'nodes mismatch')
    for n in nodes:
        require(n.get('response_policy') == 'verified_same_id' and str(n.get('response_evidence', '')).strip(), 'same-ID evidence missing')
        require(n.get('allow_identical_read_responses') is True and str(n.get('rx_origin_evidence', '')).strip(), 'identical-read evidence missing')
        require(n.get('field_verified', {}).get('allow_identical_read_responses') is True, 'identical-read verification missing')
        for key in ('jog_max_raw', 'cumulative_max_raw', 'jog_speed_dps', 'reply_timeout_ms', 'max_preflight_age_ms'):
            require(type(n.get(key)) is int and n[key] > 0, 'invalid explicit budget: '+key)
        for key, limit in (('jog_max_raw',18000), ('cumulative_max_raw',4608000),
                           ('jog_speed_dps',65535), ('reply_timeout_ms',60000),
                           ('max_preflight_age_ms',60000)):
            require(n[key] <= limit, 'budget exceeds limit: '+key)
        require(n['jog_speed_dps'] <= 72000, 'jog speed exceeds hard limit')
        require('soft_min_raw' in n and 'soft_max_raw' in n, 'soft bounds not explicit')
        if n['node_id'] == 3:
            require(n.get('motor_state_profile') == 'firmware_20_30' and str(n.get('state_profile_evidence', '')).strip(), '143 profile or evidence missing')
    return cfg


class Evidence:
    def __init__(self):
        self.root = BASE / (datetime.datetime.now(datetime.timezone.utc).strftime('%Y%m%dT%H%M%S.%fZ') + '-native-mock-workflow')
        self.root.mkdir(parents=True, exist_ok=False)
        self.rows = []
        print('Evidence: '+str(self.root), flush=True)

    def command(self, args, timeout=15, check=True):
        index = '%04d' % (len(self.rows)+1)
        print('COMMAND '+shlex.join(args), flush=True)
        try:
            p = subprocess.run(args, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=timeout)
            out, err, rc = p.stdout, p.stderr, p.returncode
        except subprocess.TimeoutExpired as e:
            out, err, rc = e.stdout or b'', e.stderr or b'', 124
        except OSError as e:
            out, err, rc = b'', str(e).encode(), 127
        (self.root / (index+'.stdout.raw')).write_bytes(out)
        (self.root / (index+'.stderr.raw')).write_bytes(err)
        row = dict(command=args, rc=rc, stdout=index+'.stdout.raw', stderr=index+'.stderr.raw')
        self.rows.append(row)
        (self.root / (index+'.json')).write_text(json.dumps(row, indent=2)+'\n')
        if check:
            require(rc == 0, 'command failed rc=%d: %s' % (rc, shlex.join(args)))
        return out, err, rc

    def link(self, name):
        return json.loads(self.command(['ip','-j','-details','-statistics','link','show',name])[0])

    def protected(self):
        result = {}
        for p in PROTECTED:
            result[str(p)] = {'exists': p.exists(), 'sha256': digest(p) if p.is_file() else None}
        return result


def config_view(link):
    row = link[0]
    # Statistics may change naturally; compare every non-statistics link attribute.
    return {k:v for k,v in row.items() if k not in ('stats', 'stats64')}


def captures(text):
    pattern = re.compile(r'\s*\(\s*\d+\.\d+\)\s+can1\s+(RX|TX)\s+-\s+-\s+([0-9A-Fa-f]{3})\s+\[8\]\s+([0-9A-Fa-f]{2}(?:\s+[0-9A-Fa-f]{2}){7})\s*')
    out = []
    for number, line in enumerate(text.splitlines(), 1):
        m = pattern.fullmatch(line)
        if m and m[1] == 'RX':
            out.append({'line': number, 'id': int(m[2], 16), 'hex': ' '.join(m[3].upper().split())})
    return out


def require_audit(audit):
    require(audit['overflow'] is False, 'TX audit overflow')
    for row in audit['records']:
        data=row['hex'].upper().split()
        require(row['id'] in (0x141,0x143) and row['dlc']==8 and not row['extended'] and not row['remote'] and not row['fd'] and row['send_attempted'] is True and row['hal_accepted'] is True and row['hal_error']==0, 'invalid mock TX audit')
        require(len(data)==8 and all(re.fullmatch('[0-9A-F]{2}', b) for b in data), 'malformed mock TX audit')
        command=data[0]
        if command in ('9A','9C','90','92','94','81','88'):
            require(data[1:]==['00']*7, 'invalid simple payload')
        elif command=='8C':
            require(data[1] in ('00','01','10') and data[2:]==['00']*6, 'invalid brake payload')
        else:
            require(command=='A4' and data[1]=='00', 'forbidden command')


def node(snapshot, node_id):
    return next(n for n in snapshot['nodes'] if n['node_id']==node_id)


def workflow(backend, abi, output):
    """Same-thread mock workflow; stop ordinary actions at first failure."""
    steps=[]
    def save(name, node_id=None):
        snap=backend.snapshot()
        require(snap['mock'] is True and snap['readonly'] is False, 'not control mock')
        require_audit(snap['tx_audit'])
        steps.append(dict(step=name,node_id=node_id,snapshot=snap))
        output.write_text(json.dumps(steps,ensure_ascii=False,indent=2)+'\n')
        return snap
    def refresh(node_id, full):
        backend.refresh(node_id,full)
        return save('full' if full else 'safety',node_id)
    def action(node_id, code, delta=0, speed=0, confirmation=0):
        backend.action(node_id,code,delta,speed,confirmation)
        snap=save('action',node_id)
        result=snap['last_action']
        require(result['node_id']==node_id and result['action']==code and result['error']==0 and result['sent'] is True, 'action failed/not sent')
        return snap
    def brake(node_id, code, label):
        snap=action(node_id,code,confirmation=1)
        state=node(snap,node_id)
        require(snap['last_action']['observation_confirmed'] is True and state['samples']['0x8C']['valid'] is True and state['brake']==label and state['brake_tainted'] is False, 'brake confirmation failed')
    def stable(node_id):
        refresh(node_id,False)
        snap=refresh(node_id,False)
        require(node(snap,node_id)['motion_active'] is False, 'motion still active')
    initial={}
    for node_id in (1,3):
        state=node(refresh(node_id,True),node_id)
        require(state['motor_state_known'] is True and state['motor_enabled'] is True, 'initial motor disabled/unknown; 0x80 forbidden')
        require(state['brake'] in ('释放','刹住') and state['samples']['0x8C']['valid'] is True and not state['brake_tainted'], 'initial brake unknown')
        initial[node_id]=state['brake']
    for node_id in (1,3):
        action(node_id,abi.RUN,confirmation=1)
        brake(node_id,abi.BRAKE_APPLY,'刹住')
        brake(node_id,abi.BRAKE_RELEASE,'释放')
        action(node_id,abi.JOG,delta=3600,speed=3600)
        stable(node_id)
        snap=backend.snapshot()
        require(node(snap,node_id)['return_delta_raw']==-3600, 'unexpected mock return delta')
        action(node_id,abi.RETURN_ORIGIN,speed=3600)
        stable(node_id)
        require(node(backend.snapshot(),node_id)['cumulative_raw']==7200, 'node mock travel budget mismatch')
        action(node_id,abi.STOP)
        stable(node_id)
        brake(node_id,abi.BRAKE_APPLY,'刹住')
        refresh(node_id,False)
        state=node(backend.snapshot(),node_id)
        require(state['brake']=='刹住' and state['samples']['0x8C']['valid'] is True and not state['brake_tainted'], 'independent applied observation failed')
        if initial[node_id]=='释放': brake(node_id,abi.BRAKE_RELEASE,'释放')
    return steps


def read_tables(ev):
    return {suffix: ev.command(['cat','/proc/net/can/rcvlist_'+suffix])[0].decode(errors='replace') for suffix in ('all','fil','inv','sff','eff','err')}


def main():
    require(len(sys.argv)==2 and re.fullmatch(r'[0-9a-f]{40}',sys.argv[1]) is not None, 'expected full lowercase source SHA')
    sha=sys.argv[1]
    print('COMMAND mountpoint -q /data',flush=True)
    mount=subprocess.run(['mountpoint','-q','/data'],stdout=subprocess.PIPE,stderr=subprocess.PIPE)
    require(mount.returncode==0,'/data not mounted')
    ev=Evidence()
    (ev.root/'mountpoint.stdout.raw').write_bytes(mount.stdout)
    (ev.root/'mountpoint.stderr.raw').write_bytes(mount.stderr)
    ev.rows.append(dict(command=['mountpoint','-q','/data'],rc=mount.returncode,stdout='mountpoint.stdout.raw',stderr='mountpoint.stderr.raw'))
    summary=dict(source_sha=sha,scope='target CPU mock only; no hardware claims',success=False)
    root=Path('/data/km3/hwtools')/('ts5009-bench-'+sha[:12])
    backend=None; before0=before1=tables=protected=None; failure=None
    mock_row=dict(command=['Backend',str(root/'libkm3_ts5009_bench.so'), 'mock=True','readonly=False','workflow'],rc=None)
    for sig in (signal.SIGTERM,signal.SIGHUP,signal.SIGINT):
        signal.signal(sig,lambda number,frame: (_ for _ in ()).throw(InterruptedError('signal %d' % number)))
    try:
        require(ev.command(['hostname'])[0].strip()==b'SBC3588' and ev.command(['uname','-m'])[0].strip()==b'aarch64','identity mismatch')
        summary['boot_before']=ev.command(['cat','/proc/sys/kernel/random/boot_id'])[0].decode().strip()
        summary['serial_before']=ev.command(['cat','/sys/firmware/devicetree/base/serial-number'])[0].decode(errors='replace').strip('\0\n')
        protected=ev.protected(); before0=ev.link('can0'); before1=ev.link('can1'); tables=read_tables(ev)
        summary.update(protected_before=protected,can0_before=before0,can1_before=before1,tables_before=tables)
        cfg=package(root,sha)
        require(all(type(n['reply_timeout_ms']) is int and 1<=n['reply_timeout_ms']<=200 for n in cfg['nodes']),'control mock timeout outside 1..200')
        cfg=json.loads(json.dumps(cfg)); cfg['log_dir']=str(ev.root/'session')
        sys.path.insert(0,str(root/'tools'))
        from ts5009_bench import abi
        print('COMMAND Backend(installed ARM library, config copy, mock=True, readonly=False); workflow',flush=True)
        backend=abi.Backend(root/'libkm3_ts5009_bench.so',cfg,mock=True,readonly=False)
        workflow(backend,abi,ev.root/'workflow.json')
        mock_row['rc']=0
    except BaseException as exc:
        mock_row['rc']=1
        failure='%s: %s' % (type(exc).__name__,exc)
        summary['traceback']=traceback.format_exc()
        if backend is not None:
            try: (ev.root/'failure-snapshot.json').write_text(json.dumps(backend.snapshot(),ensure_ascii=False,indent=2)+'\n')
            except BaseException as error: summary['failure_snapshot_error']=str(error)
    finally:
        for sig in (signal.SIGTERM,signal.SIGHUP,signal.SIGINT): signal.signal(sig,signal.SIG_IGN)
        if backend is not None:
            try:
                code,closed=backend.close()
                (ev.root/'closed.json').write_text(json.dumps(closed,ensure_ascii=False,indent=2)+'\n')
                require(code==0 and closed['exit']['result']==0 and closed['exit']['bus_close_error']==0,'mock close error')
                require(closed['mock'] is True and closed['readonly'] is False,'closed mock identity')
                require({n['node_id'] for n in closed['exit']['nodes']}=={1,3},'close nodes mismatch')
                for item in closed['exit']['nodes']:
                    require(all(item[k] is True for k in ('physical_stop_observed','brake_restored','position_restored','motor_state_restored')),'mock restore incomplete')
                summary['close']=closed['exit']
            except BaseException as exc: failure=(failure+'; ' if failure else '')+'close: '+str(exc)
        if mock_row['rc'] is not None: ev.rows.append(mock_row)
        try:
            log=ev.root/'session'/'bench.jsonl'
            if backend is not None:
                events=[json.loads(line) for line in log.read_text().splitlines()]
                require(events and events[0]['event']=='created' and events[0]['mock'] is True and events[0]['readonly'] is False and events[-1]['event']=='closed','mock session events incomplete')
                for event in events:
                    if 'snapshot' in event: require_audit(event['snapshot']['tx_audit'])
                    if 'tx_audit' in event: require_audit(event['tx_audit'])
                summary['event_count']=len(events)
        except BaseException as exc: failure=(failure+'; ' if failure else '')+'audit: '+str(exc)
        try:
            require(ev.command(['hostname'])[0].strip()==b'SBC3588' and ev.command(['uname','-m'])[0].strip()==b'aarch64','final identity mismatch')
            summary['boot_after']=ev.command(['cat','/proc/sys/kernel/random/boot_id'])[0].decode().strip()
            summary['serial_after']=ev.command(['cat','/sys/firmware/devicetree/base/serial-number'])[0].decode(errors='replace').strip('\0\n')
            require(summary.get('boot_before')==summary['boot_after'] and summary.get('serial_before')==summary['serial_after'],'boot/serial changed')
            after0=ev.link('can0'); after1=ev.link('can1'); after_tables=read_tables(ev); after_protected=ev.protected()
            summary.update(can0_after=after0,can1_after=after1,tables_after=after_tables,protected_after=after_protected)
            require(before0 is not None and before0==after0 and before1 is not None and before1==after1,'CAN link or statistics changed')
            require(tables is not None and tables==after_tables,'CAN receive tables changed')
            require(protected is not None and protected==after_protected,'protected files changed')
        except BaseException as exc: failure=(failure+'; ' if failure else '')+'postcheck: '+str(exc)
        summary.update(commands=ev.rows,failure=failure,success=failure is None)
        (ev.root/'summary.json').write_text(json.dumps(summary,ensure_ascii=False,indent=2)+'\n')
        print(json.dumps(summary,ensure_ascii=False,indent=2),flush=True)
    return 0 if failure is None else 1


if __name__=='__main__':
    try: result=main()
    except BaseException as exc:
        print('pre-evidence failure: %s: %s' % (type(exc).__name__,exc),file=sys.stderr)
        result=1
    sys.exit(result)
