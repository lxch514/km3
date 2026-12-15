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
        self.root = BASE / (datetime.datetime.now(datetime.timezone.utc).strftime('%Y%m%dT%H%M%S.%fZ') + '-native-readonly-pty')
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


def inspect(events, capture):
    require(len(events) == 5 and events[0]['event'] == 'created' and events[-1]['event'] == 'closed', 'event sequence mismatch')
    require(events[0]['readonly'] is True and events[0]['mock'] is False, 'mode mismatch')
    close = events[-1]
    require(close['exit']['readonly_zero_control_writes'] is True and close['exit']['result'] == 0 and close['exit']['bus_close_error'] == 0, 'close failure')
    require(close['tx_audit']['overflow'] is False and close['tx_audit']['records'] == [], 'close control audit not empty')
    available = captures(capture)
    matches = []
    for event, expected in zip(events[1:4], (1, 3, 3)):
        require(event['event'] == 'refresh' and event['node_id'] == expected and event['full'] is True and event['error'] == 0, 'refresh sequence/error')
        snap = event['snapshot']
        audit = snap['tx_audit']
        require(audit['overflow'] is False and len(audit['records']) == 6, 'audit count/overflow')
        commands = []
        for row in audit['records']:
            data = row['hex'].upper().split()
            require(row['id'] == 0x140 + expected and row['dlc'] == 8 and not row['extended'] and not row['remote'] and not row['fd'] and row['send_attempted'] is True and row['hal_accepted'] is True and row['hal_error'] == 0, 'invalid audit frame')
            require(len(data) == 8 and data[1:] == (['10'] + ['00']*6 if data[0] == '8C' else ['00']*7), 'forbidden audit payload')
            commands.append(data[0])
        require(sorted(commands) == sorted(COMMANDS), 'audit whitelist mismatch')
        node = next(n for n in snap['nodes'] if n['node_id'] == expected)
        require(node['isolated'] is False and node['last_error'] == 0, 'node error')
        for code in COMMANDS:
            sample = node['samples']['0x'+code]
            require(sample['valid'] is True and sample['retained_raw_is_current'] is True and sample['id'] == 0x140 + expected and sample['dlc'] == 8 and not sample['extended'] and not sample['remote'] and not sample['fd'], 'invalid sample '+code)
            raw = ' '.join(sample['hex'].upper().split())
            require(re.fullmatch(r'(?:[0-9A-F]{2} ){7}[0-9A-F]{2}', raw) is not None and raw.startswith(code+' '), 'malformed sample')
            index = next((i for i, frame in enumerate(available) if frame['id'] == sample['id'] and frame['hex'] == raw), None)
            require(index is not None, 'missing distinct physical RX: %s %s' % (expected, code))
            matches.append(dict(node_id=expected, sample=code, capture_line=available.pop(index)['line'], hex=raw))
    return matches


def new_logs(prior, evidence_root=None):
    return sorted(p for p in BASE.glob('*/bench.jsonl') if p.is_file() and str(p) not in prior and p.parent != evidence_root)


def read_events(path):
    if path is None or not path.exists(): return []
    data = path.read_bytes()
    # A writer may be between writes; only parse complete records.
    return [json.loads(line) for line in data.splitlines(keepends=True) if line.endswith(b'\n')]


def pty_run(command, evidence, prior, child_factory=subprocess.Popen):
    """Run one child, bounded waits; returns evidence paths and terminal state."""
    master, slave = os.openpty()
    fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack('HHHH',24,80,0,0))
    size = struct.unpack('HHHH', fcntl.ioctl(slave, termios.TIOCGWINSZ, b'\0'*8))[:2]
    require(size == (24,80), 'PTY dimensions mismatch')
    original = termios.tcgetattr(slave)
    env = dict(os.environ, TERM='xterm-256color')
    raw_path = evidence.root/'pty.stdout.raw'
    raw = bytearray()
    child = None
    log = None
    quit_sent = False
    command_row = dict(command=command, stdout=raw_path.name, stderr='merged into PTY', rc=None)
    print('COMMAND '+shlex.join(command), flush=True)
    try:
        child = child_factory(command, stdin=slave, stdout=slave, stderr=slave, env=env, close_fds=True)
        def pump():
            ready, _, _ = select.select([master], [], [], .05)
            if ready:
                try: chunk = os.read(master, 65536)
                except OSError: chunk = b''
                raw.extend(chunk)
            raw_path.write_bytes(raw)
        def until(predicate, seconds, description):
            end = time.monotonic()+seconds
            while time.monotonic() < end:
                pump()
                if predicate(): return
                require(child.poll() is None, 'child exited before '+description)
            raise RuntimeError('timeout waiting for '+description)
        def logs():
            paths = new_logs(prior)
            require(len(paths) <= 1, 'multiple new sessions')
            return paths
        def events():
            nonlocal log
            paths = logs()
            if paths: log = paths[0]
            return read_events(log)
        until(lambda: len(events()) >= 3 and b'\xe5\x8f\xaa\xe8\xaf\xbb' in raw, 15, 'initial refreshes and readonly display')
        first = events()
        require([e.get('node_id') for e in first[1:3]] == [1,3] and all(e.get('event') == 'refresh' and e.get('full') is True and e.get('error') == 0 for e in first[1:3]), 'initial refresh failed')
        start = len(raw)
        os.write(master,b'?')
        until(lambda: '帮助第'.encode() in raw[start:], 3, 'help display')
        os.write(master,b'?')
        # Wait for a redraw before changing selection; raw output is not a VT screen reconstruction.
        start = len(raw)
        until(lambda: len(raw) > start, 3, 'help close redraw')
        os.write(master,b'\t')
        start = len(raw)
        until(lambda: len(raw) > start, 3, 'selection redraw')
        os.write(master,b'r')
        until(lambda: len(events()) >= 4, 8, 'selected refresh')
        fourth = events()[3]
        require(fourth.get('event') == 'refresh' and fourth.get('node_id') == 3 and fourth.get('full') is True and fourth.get('error') == 0, 'selected refresh failed')
        os.write(master,b'q'); quit_sent = True
        until(lambda: child.poll() is not None, 5, 'clean exit')
        while select.select([master], [], [], 0)[0]:
            n=len(raw); pump()
            if len(raw)==n: break
        require(child.returncode == 0, 'PTY child nonzero')
        require(len(logs()) == 1, 'expected one session log')
        require(termios.tcgetattr(slave) == original, 'terminal attributes not restored')
        return log, dict(rows=size[0], cols=size[1], terminal_restored=True, rc=child.returncode,
                         limitations='raw ANSI labels and event sequence only; no VT screen reconstruction')
    finally:
        if child is not None:
            if child.poll() is None:
                if not quit_sent:
                    try: os.write(master,b'q')
                    except OSError: pass
                try: child.wait(timeout=3)
                except subprocess.TimeoutExpired:
                    print('COMMAND terminate own PTY pid=%d' % child.pid, flush=True)
                    child.terminate()
                    try: child.wait(timeout=3)
                    except subprocess.TimeoutExpired:
                        print('COMMAND kill own PTY pid=%d' % child.pid, flush=True)
                        child.kill(); child.wait(timeout=3)
            # Preserve all terminal bytes already queued even on failure.
            while select.select([master], [], [], 0)[0]:
                try: chunk = os.read(master, 65536)
                except OSError: break
                if not chunk: break
                raw.extend(chunk)
            command_row.update(pid=child.pid, rc=child.returncode)
        raw_path.write_bytes(raw)
        evidence.rows.append(command_row)
        os.close(master); os.close(slave)


def main():
    require(len(sys.argv) == 2 and re.fullmatch(r'[0-9a-f]{40}', sys.argv[1]) is not None, 'expected full lowercase source SHA')
    sha = sys.argv[1]
    print('COMMAND mountpoint -q /data', flush=True)
    mount = subprocess.run(['mountpoint','-q','/data'], stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    require(mount.returncode == 0, '/data not mounted')
    ev = Evidence()
    (ev.root/'mountpoint.stdout.raw').write_bytes(mount.stdout)
    (ev.root/'mountpoint.stderr.raw').write_bytes(mount.stderr)
    ev.rows.append(dict(command=['mountpoint','-q','/data'], rc=mount.returncode, stdout='mountpoint.stdout.raw', stderr='mountpoint.stderr.raw'))
    summary = dict(source_sha=sha, success=False, motion='not performed', failure=None)
    root = Path('/data/km3/hwtools')/('ts5009-bench-'+sha[:12])
    before0 = before1 = protected = prior = child = out = err = None
    failure = None
    for sig in (signal.SIGTERM,signal.SIGHUP,signal.SIGINT):
        signal.signal(sig, lambda number, frame: (_ for _ in ()).throw(InterruptedError('signal %d' % number)))
    try:
        require(ev.command(['hostname'])[0].strip() == b'SBC3588', 'hostname mismatch')
        require(ev.command(['uname','-m'])[0].strip() == b'aarch64', 'architecture mismatch')
        summary['boot_before'] = ev.command(['cat','/proc/sys/kernel/random/boot_id'])[0].decode().strip()
        summary['serial_before'] = ev.command(['cat','/sys/firmware/devicetree/base/serial-number'])[0].decode(errors='replace').strip('\0\n')
        protected = ev.protected(); summary['protected_before'] = protected
        before0, before1 = ev.link('can0'), ev.link('can1')
        summary.update(can0_before=before0,can1_before=before1)
        info = before1[0].get('linkinfo',{}).get('info_data',{})
        require('UP' in before1[0].get('flags',[]) and info.get('bittiming',{}).get('bitrate') == 1000000, 'can1 not UP/1M')
        for suffix in ('all','fil','inv','sff','eff','err'):
            text = ev.command(['cat','/proc/net/can/rcvlist_'+suffix])[0].decode(errors='replace')
            require(not any(line.split() and line.split()[0] in ('can1','any') for line in text.splitlines()), 'unknown listener '+suffix)
        package(root,sha)
        prior = {str(p) for p in BASE.glob('*/bench.jsonl') if p.is_file()}
        (ev.root/'bench-before.json').write_text(json.dumps(sorted(prior),indent=2)+'\n')
        command = ['candump','-t','d','-x','can1']
        print('COMMAND '+shlex.join(command),flush=True)
        out=(ev.root/'candump.stdout.raw').open('wb'); err=(ev.root/'candump.stderr.raw').open('wb')
        child=subprocess.Popen(command,stdout=out,stderr=err)
        time.sleep(.5)
        require(child.poll() is None, 'candump exited before PTY')
        log, summary['pty'] = pty_run([str(root/'run.sh'),'--readonly','--config',str(root/'config.json')],ev,prior)
        require(child.poll() is None, 'candump exited during PTY')
        summary['bench_source']=str(log)
        (ev.root/'bench.jsonl').write_bytes(log.read_bytes())
        out.flush()
        summary['matches']=inspect(read_events(log),(ev.root/'candump.stdout.raw').read_text(errors='replace'))
    except BaseException as exc:
        failure='%s: %s' % (type(exc).__name__,exc)
        summary['traceback']=traceback.format_exc()
    finally:
        for sig in (signal.SIGTERM,signal.SIGHUP,signal.SIGINT): signal.signal(sig,signal.SIG_IGN)
        if child is not None:
            try:
                if child.poll() is None:
                    print('COMMAND terminate own candump pid=%d' % child.pid,flush=True)
                    child.terminate()
                try: child.wait(timeout=3)
                except subprocess.TimeoutExpired:
                    print('COMMAND kill own candump pid=%d' % child.pid,flush=True)
                    child.kill(); child.wait(timeout=3)
                ev.rows.append(dict(command=['candump','-t','d','-x','can1'],pid=child.pid,rc=child.returncode,stdout='candump.stdout.raw',stderr='candump.stderr.raw'))
            except BaseException as exc: failure=(failure+'; ' if failure else '')+'candump cleanup: '+str(exc)
        if out: out.close()
        if err: err.close()
        if prior is not None:
            try:
                paths=new_logs(prior, ev.root); summary['new_bench_files']=[str(p) for p in paths]
                for i,path in enumerate(paths): (ev.root/('bench-new-%d.jsonl' % i)).write_bytes(path.read_bytes())
                require(len(paths)==1, 'expected exactly one new session')
            except BaseException as exc: failure=(failure+'; ' if failure else '')+'bench: '+str(exc)
        try:
            require(ev.command(['hostname'])[0].strip()==b'SBC3588' and ev.command(['uname','-m'])[0].strip()==b'aarch64','final identity mismatch')
            summary['boot_after']=ev.command(['cat','/proc/sys/kernel/random/boot_id'])[0].decode().strip()
            summary['serial_after']=ev.command(['cat','/sys/firmware/devicetree/base/serial-number'])[0].decode(errors='replace').strip('\0\n')
            require(summary.get('boot_before')==summary['boot_after'] and summary.get('serial_before')==summary['serial_after'],'boot/serial changed')
            after0,after1=ev.link('can0'),ev.link('can1'); after_protected=ev.protected()
            summary.update(can0_after=after0,can1_after=after1,protected_after=after_protected)
            for suffix in ('all','fil','inv','sff','eff','err'):
                text=ev.command(['cat','/proc/net/can/rcvlist_'+suffix])[0].decode(errors='replace')
                require(not any(line.split() and line.split()[0] in ('can1','any') for line in text.splitlines()),'listener remains '+suffix)
            require(protected is not None and protected==after_protected,'protected files changed/unavailable')
            require(before0 is not None and before0==after0,'can0 changed/unavailable')
            require(before1 is not None and config_view(before1)==config_view(after1),'can1 config changed/unavailable')
        except BaseException as exc: failure=(failure+'; ' if failure else '')+'postcheck: '+str(exc)
        summary.update(commands=ev.rows,failure=failure,success=failure is None)
        (ev.root/'summary.json').write_text(json.dumps(summary,ensure_ascii=False,indent=2)+'\n')
        print(json.dumps(summary,ensure_ascii=False,indent=2),flush=True)
    return 0 if failure is None else 1


if __name__ == '__main__':
    try: result=main()
    except BaseException as exc:
        print('pre-evidence failure: %s: %s' % (type(exc).__name__,exc),file=sys.stderr)
        result=1
    sys.exit(result)
