#!/usr/bin/env python3
"""Root review required. One native readonly inventory; no hardware setup."""
import datetime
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
        self.root = BASE / (datetime.datetime.now(datetime.timezone.utc).strftime('%Y%m%dT%H%M%S.%fZ') + '-native-tui-accept')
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


def inspect(report, events, capture):
    require(report['readonly'] is True and report['mock'] is False and report['emergency_invoked'] is False and report['tx_count'] == 12, 'snapshot identity/tx mismatch')
    require(report['exit']['readonly_zero_control_writes'] is True and report['exit']['result'] == 0 and report['exit']['bus_close_error'] == 0, 'strict close failed')
    require(len(events) == 4 and events[0]['event'] == 'created' and events[-1]['event'] == 'closed', 'unexpected session event sequence')
    require(events[0]['readonly'] is True and events[0]['mock'] is False, 'created mode mismatch')
    close = events[-1]
    require(close['exit']['readonly_zero_control_writes'] is True and close['exit']['result'] == 0 and close['tx_audit']['overflow'] is False and close['tx_audit']['records'] == [], 'close audit not empty')
    refreshes = events[1:-1]
    require({e['node_id'] for e in refreshes} == {1, 3}, 'refresh node set mismatch')
    for event in refreshes:
        require(event['event'] == 'refresh' and event['full'] is True and event['error'] == 0, 'refresh failed')
        audit = event['snapshot']['tx_audit']
        require(audit['overflow'] is False and len(audit['records']) == 6, 'refresh audit count/overflow')
        actual = []
        for row in audit['records']:
            data = row['hex'].upper().split()
            require(row['id'] == 0x140 + event['node_id'] and row['dlc'] == 8 and not row['extended'] and not row['remote'] and not row['fd'] and row['send_attempted'] is True and row['hal_accepted'] is True and row['hal_error'] == 0, 'invalid audit frame')
            require(len(data) == 8 and data[1:] == (['10'] + ['00']*6 if data[0] == '8C' else ['00']*7), 'forbidden audit payload')
            actual.append(data[0])
        require(sorted(actual) == sorted(COMMANDS), 'audit whitelist mismatch')
    require(len(report['nodes']) == 2 and {n['node_id'] for n in report['nodes']} == {1,3}, 'snapshot node set mismatch')
    available = captures(capture)
    matches, states = [], []
    for node in report['nodes']:
        require(node['isolated'] is False and node['last_error'] == 0, 'node isolated or error')
        for code in ('30', '33', '37'):
            require(node['samples']['0x'+code]['valid'] is False, 'deferred parameter sample unexpectedly valid: '+code)
        states.append({k:node[k] for k in ('node_id','motor_state','motor_state_label','motor_state_known','motor_enabled','error_state','error_labels','brake','speed_dps','multi_angle_raw','motor_degrees','output_degrees')})
        for code in COMMANDS:
            s = node['samples']['0x'+code]
            require(s['valid'] is True and s['retained_raw_is_current'] is True and s['id'] == 0x140 + node['node_id'] and s['id_hex'].lower() == hex(s['id']) and s['dlc'] == 8 and not s['extended'] and not s['remote'] and not s['fd'], 'invalid raw sample '+code)
            raw = ' '.join(s['hex'].upper().split())
            require(re.fullmatch(r'(?:[0-9A-F]{2} ){7}[0-9A-F]{2}', raw) is not None and raw.startswith(code+' '), 'malformed sample '+code)
            index = next((i for i, f in enumerate(available) if f['id'] == s['id'] and f['hex'] == raw), None)
            require(index is not None, 'no distinct RX match for node %s sample %s' % (node['node_id'],code))
            frame = available.pop(index)
            matches.append({'node_id':node['node_id'], 'sample':code, 'id':s['id'], 'hex':raw, 'capture_line':frame['line']})
    return states, matches


def main():
    require(len(sys.argv) == 2 and re.fullmatch(r'[0-9a-f]{40}', sys.argv[1]) is not None, 'expected lowercase full 40-digit source SHA')
    sha = sys.argv[1]
    print('COMMAND mountpoint -q /data', flush=True)
    mount = subprocess.run(['mountpoint','-q','/data'], stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    require(mount.returncode == 0, '/data not mounted')
    ev = Evidence()
    (ev.root/'mountpoint.stdout.raw').write_bytes(mount.stdout)
    (ev.root/'mountpoint.stderr.raw').write_bytes(mount.stderr)
    ev.rows.append({'command':['mountpoint','-q','/data'], 'rc':mount.returncode,
                    'stdout':'mountpoint.stdout.raw', 'stderr':'mountpoint.stderr.raw'})
    summary = {'source_sha':sha, 'pid_query':'not queried', 'parameter_queries':'30/33/37 deferred', 'motion':'not performed', 'j1':'not evaluated', 'matches':[], 'success':False}
    root = Path('/data/km3/hwtools') / ('ts5009-bench-'+sha[:12])
    before0 = before1 = protected = None
    child = out = err = None
    prior = None
    failure = None
    for sig in (signal.SIGTERM, signal.SIGHUP, signal.SIGINT):
        signal.signal(sig, lambda number, frame: (_ for _ in ()).throw(InterruptedError('signal %d' % number)))
    try:
        require(ev.command(['hostname'])[0].strip() == b'SBC3588', 'hostname mismatch')
        require(ev.command(['uname','-m'])[0].strip() == b'aarch64', 'architecture mismatch')
        ev.command(['cat','/proc/sys/kernel/random/boot_id'])
        ev.command(['cat','/sys/firmware/devicetree/base/serial-number'])
        protected = ev.protected()
        summary['protected_before'] = protected
        before0, before1 = ev.link('can0'), ev.link('can1')
        summary['can0_before'], summary['can1_before'] = before0, before1
        data = before1[0].get('linkinfo', {}).get('info_data', {})
        require('UP' in before1[0].get('flags', []) and data.get('bittiming', {}).get('bitrate') == 1000000, 'can1 not UP/1M')
        for suffix in ('all','fil','inv','sff','eff','err'):
            raw = ev.command(['cat','/proc/net/can/rcvlist_'+suffix])[0].decode(errors='replace')
            require(not any(line.split() and line.split()[0] in ('can1','any') for line in raw.splitlines()), 'unknown can1/any listener in '+suffix)
        package(root, sha)
        prior = {str(p) for p in BASE.rglob('bench.jsonl') if p.is_file()}
        (ev.root/'bench-before.json').write_text(json.dumps(sorted(prior),indent=2)+'\n')
        cmd = ['candump','-t','d','-x','can1']
        print('COMMAND '+shlex.join(cmd), flush=True)
        out = (ev.root/'candump.stdout.raw').open('wb')
        err = (ev.root/'candump.stderr.raw').open('wb')
        child = subprocess.Popen(cmd, stdout=out, stderr=err)
        time.sleep(.5)
        require(child.poll() is None, 'candump exited before inventory')
        stdout, _, rc = ev.command([str(root/'run.sh'),'--readonly','--once','--rows','24','--cols','80','--config',str(root/'config.json')], timeout=30, check=False)
        require(rc == 0, 'readonly CLI failed rc=%d' % rc)
        require(child.poll() is None, 'candump exited during inventory')
        require(len(stdout.decode('utf-8').splitlines()) == 24, 'expected 24 rendered rows')
        new = sorted(p for p in BASE.rglob('bench.jsonl') if p.is_file() and str(p) not in prior)
        require(len(new) == 1, 'expected exactly one new bench.jsonl, got %d' % len(new))
        content = new[0].read_bytes()
        (ev.root/'bench.jsonl').write_bytes(content)
        events = [json.loads(line) for line in content.splitlines()]
        report = dict(events[-2]['snapshot'])
        report['exit'] = events[-1]['exit']
        summary['rendered_rows'] = 24
        summary['view'] = 'real readonly Chinese TUI once'
        out.flush()
        summary['nodes'], summary['matches'] = inspect(report, events, (ev.root/'candump.stdout.raw').read_text(errors='replace'))
        summary['j1'] = [{'node_id':n['node_id'], 'brake':n['brake'],
                          'error_state':n['error_state'], 'error_labels':n['error_labels'],
                          'result':('motion skipped: brake applied or unknown' if n['brake'] in ('刹住','未知')
                                     else 'motion skipped: error state present' if n['error_state'] != 0
                                     else 'motion not performed; other prerequisites unconfirmed')}
                         for n in summary['nodes']]
        summary['bench_source'] = str(new[0])
    except BaseException as e:
        failure = '%s: %s' % (type(e).__name__, str(e))
        summary['traceback'] = traceback.format_exc()
    finally:
        for sig in (signal.SIGTERM, signal.SIGHUP, signal.SIGINT): signal.signal(sig, signal.SIG_IGN)
        if child is not None:
            print('COMMAND terminate own candump pid=%d' % child.pid, flush=True)
            try:
                if child.poll() is None: child.terminate()
                try: child.wait(timeout=3)
                except subprocess.TimeoutExpired:
                    print('COMMAND kill own candump pid=%d' % child.pid, flush=True)
                    child.kill(); child.wait(timeout=3)
                summary['candump_rc'] = child.returncode
                summary['candump_exited'] = child.poll() is not None
                ev.rows.append({'command':['candump','-t','d','-x','can1'], 'pid':child.pid,
                                'rc':child.returncode, 'stdout':'candump.stdout.raw',
                                'stderr':'candump.stderr.raw'})
                if not summary['candump_exited']: raise RuntimeError('own candump still alive')
            except BaseException as e:
                failure = (failure+'; ' if failure else '')+'candump cleanup: '+str(e)
        if out: out.close()
        if err: err.close()
        if prior is not None:
            try:
                new = sorted(p for p in BASE.rglob('bench.jsonl') if p.is_file() and str(p) not in prior and p.parent != ev.root)
                summary['new_bench_files'] = [str(p) for p in new]
                for index, path in enumerate(new):
                    (ev.root/('bench-new-%d.jsonl' % index)).write_bytes(path.read_bytes())
            except BaseException as e:
                failure = (failure+'; ' if failure else '')+'bench copy: '+str(e)
        try:
            after0, after1 = ev.link('can0'), ev.link('can1')
            after_protected = ev.protected()
            summary.update(can0_after=after0, can1_after=after1, protected_after=after_protected)
            for suffix in ('all','fil','inv','sff','eff','err'):
                raw = ev.command(['cat','/proc/net/can/rcvlist_'+suffix])[0].decode(errors='replace')
                require(not any(line.split() and line.split()[0] in ('can1','any') for line in raw.splitlines()), 'listener remains in '+suffix)
            require(protected is not None and protected == after_protected, 'protected metadata/hash changed or unavailable')
            require(before0 is not None and before0 == after0, 'can0 full JSON changed or unavailable')
            require(before1 is not None and config_view(before1) == config_view(after1), 'can1 configuration changed or unavailable')
        except BaseException as e:
            failure = (failure+'; ' if failure else '')+'postcheck: '+str(e)
        summary['commands'] = ev.rows
        summary['failure'] = failure
        summary['success'] = failure is None
        (ev.root/'summary.json').write_text(json.dumps(summary,ensure_ascii=False,indent=2)+'\n')
        print(json.dumps(summary,ensure_ascii=False,indent=2),flush=True)
    return 0 if failure is None else 1


if __name__ == '__main__':
    try:
        result = main()
    except BaseException as exc:
        print('pre-evidence failure: %s: %s' % (type(exc).__name__, exc), file=sys.stderr)
        result = 1
    sys.exit(result)
