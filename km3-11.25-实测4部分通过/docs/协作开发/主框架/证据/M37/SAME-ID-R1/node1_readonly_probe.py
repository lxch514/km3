#!/usr/bin/env python3
"""One bounded node-1 standard-ID read probe; no interface recovery or motor control."""
import copy
import datetime
import json
from pathlib import Path
import re
import shlex
import signal
import subprocess
import sys
import time

SUFFIXES = ('all', 'fil', 'inv', 'sff', 'eff', 'err')
SENDER = ['cansend', 'can1', '141#9A00000000000000']
CAPTURE = ['candump', '-t', 'd', '-x', 'can1']
FRAME = re.compile(r'^\s*\([^)]*\)\s+can1\s+(RX|TX)\s+.*?\b([0-9A-F]{3})\s+\[8\]\s+(9A(?:\s+[0-9A-F]{2}){7})\s*$', re.I)
DIRECTION = re.compile(r'^\s*\([^)]*\)\s+can1\s+(RX|TX)\b', re.I)


def now():
    return datetime.datetime.now(datetime.timezone.utc).isoformat()


def require(ok, why):
    if not ok:
        raise RuntimeError(why)


def parse_capture(raw):
    rx, tx, candidates, node1 = [], [], [], []
    for line in raw.splitlines():
        direction = DIRECTION.match(line)
        if not direction:
            continue
        (rx if direction.group(1).upper() == 'RX' else tx).append(line)
        frame = FRAME.match(line)
        if frame and frame.group(1).upper() == 'RX' and int(frame.group(2), 16) <= 0x7FF:
            candidate = {'id': frame.group(2).upper(), 'data': frame.group(3).upper().split(), 'raw': line}
            candidates.append(candidate)
            if candidate['id'] in ('141', '241'):
                node1.append(candidate)
    return {'rx': rx, 'tx': tx, 'observed_reply_candidates': candidates, 'node1_candidates': node1}


def static_can(value):
    value = copy.deepcopy(value)
    for link in value:
        link.pop('stats64', None)
        link.pop('stats', None)
        info = link['linkinfo']
        info.pop('info_xstats', None)
        for key in ('state', 'berr_counter'):
            info['info_data'].pop(key, None)
    return value


def announce(argv):
    print('COMMAND ' + shlex.join(argv), flush=True)


class Evidence:
    def __init__(self, root):
        self.root, self.rows = root, []

    def record(self, argv, rc, out, err, **extra):
        index = len(self.rows)
        stem = '%04d' % index
        row = dict(index=index, argv=argv, rc=rc, stdout=stem+'.stdout.raw', stderr=stem+'.stderr.raw', **extra)
        self.rows.append(row)
        (self.root / row['stdout']).write_bytes(out)
        (self.root / row['stderr']).write_bytes(err)
        (self.root / (stem+'.json')).write_text(json.dumps(row)+'\n')
        return row

    def command(self, argv, ok=(0,), timeout=10):
        announce(argv)
        try:
            p = subprocess.run(argv, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=timeout)
            rc, out, err = p.returncode, p.stdout, p.stderr
        except subprocess.TimeoutExpired as exc:
            rc, out, err = None, exc.stdout or b'', (exc.stderr or b'') + b'\ntimeout\n'
        except BaseException as exc:
            self.record(argv, None, b'', repr(exc).encode(), timeout_seconds=timeout, interrupted=True)
            raise
        row = self.record(argv, rc, out, err, timeout_seconds=timeout)
        require(rc in ok, 'command failed: '+repr(argv))
        return row, out


def snapshot(ev):
    def read(argv): return ev.command(argv)[1]
    s = {'time_utc': now(), 'hostname': read(['hostname']).decode().strip(),
         'arch': read(['uname', '-m']).decode().strip(),
         'serial': read(['cat', '/sys/firmware/devicetree/base/serial-number']).decode().rstrip('\0\n'),
         'boot': read(['cat', '/proc/sys/kernel/random/boot_id']).decode().strip()}
    for name in ('can0', 'can1'):
        s[name] = json.loads(read(['ip', '-j', '-details', '-statistics', 'link', 'show', name]))
    s['listeners'] = {}
    for suffix in SUFFIXES:
        lines = read(['cat', '/proc/net/can/rcvlist_'+suffix]).decode().splitlines()
        s['listeners'][suffix] = [line for line in lines if line.split() and line.split()[0] in ('can1', 'any')]
    s['device_sha256'] = read(['sha256sum', '/etc/km3/device.json']).decode().split()[0]
    require(re.fullmatch('[0-9a-f]{64}', s['device_sha256']), 'invalid device hash')
    a = ev.command(['test', '-e', '/etc/km3/can.env'], (0, 1))[0]['rc']
    b = ev.command(['test', '-L', '/etc/km3/can.env'], (0, 1))[0]['rc']
    s['can_env_present'] = a == 0 or b == 0
    return s


def precheck(s):
    require((s['hostname'], s['arch'], s['serial'], s['boot']) ==
            ('SBC3588', 'aarch64', 'f0f4bb9470d87104', '79624970-e83a-4a21-87e2-4f21d1976ff6'), 'identity mismatch')
    require(not any(s['listeners'].values()), 'can1/any listener exists')
    require(len(s['can1']) == 1 and s['can1'][0]['ifname'] == 'can1', 'can1 identity mismatch')
    link = s['can1'][0]
    d = link['linkinfo']['info_data']
    require(link['linkinfo']['info_kind'] == 'can' and 'UP' in link['flags'] and
            d['bittiming']['bitrate'] == 1000000 and d['bittiming']['sample_point'] == 0.75 and
            d['state'] == 'ERROR-ACTIVE' and d['berr_counter'] == {'tx': 0, 'rx': 0}, 'can1 not ready')


def run_once(ev, result, popen=subprocess.Popen, sleep=time.sleep):
    capture = None
    result.update(start_time_utc=now(), expectedtx=SENDER, send_index=None, capture_index=None,
                  rawcapturefile=None, rx=[], tx=[], observed_reply_candidates=[], node1_candidates=[])
    try:
        announce(CAPTURE)
        capture = popen(CAPTURE, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        sleep(0.3)
        require(capture.poll() is None, 'candump exited before send')
        # This is the sole invocation of cansend, even on timeout or failure.
        try:
            row, _ = ev.command(SENDER, timeout=3)
            result['send_index'] = row['index']
        finally:
            sleep(1)
    finally:
        if capture is not None:
            # Block repeat termination signals during cleanup and reaping.
            sigs = {signal.SIGINT, signal.SIGTERM, signal.SIGHUP}
            old = signal.pthread_sigmask(signal.SIG_BLOCK, sigs)
            try:
                if capture.poll() is None:
                    print('CLEANUP SIGINT candump pid='+str(capture.pid), flush=True)
                    capture.send_signal(signal.SIGINT)
                try:
                    out, err = capture.communicate(timeout=2)
                except subprocess.TimeoutExpired:
                    print('CLEANUP kill candump pid='+str(capture.pid), flush=True)
                    capture.kill()
                    out, err = capture.communicate()
                row = ev.record(CAPTURE, capture.returncode, out, err)
                result.update(capture_index=row['index'], rawcapturefile=row['stdout'], capture_rc=capture.returncode)
                result.update(parse_capture(out.decode('utf-8', 'replace')))
            finally:
                signal.pthread_sigmask(signal.SIG_SETMASK, old)
        # A failed command is recorded even if command() raised before returning.
        sends = [row for row in ev.rows if row['argv'] == SENDER]
        if sends:
            result['send_index'] = sends[0]['index']
        result['end_time_utc'] = now()


def main():
    def interrupted(sig, _frame): raise RuntimeError('signal %s' % sig)
    for sig in (signal.SIGTERM, signal.SIGINT, signal.SIGHUP): signal.signal(sig, interrupted)
    result = {'success': False, 'communication_success': False, 'expectedtx': SENDER,
              'candidate_scope': 'success requires explicit RX standard ID 141 or 241, DLC 8, command byte 9A; correlation is not proven',
              'errors': [], 'commands': [], 'probe': {}}
    root = ev = before = None
    try:
        require(len(sys.argv) == 1, 'no arguments accepted')
        announce(['mountpoint', '-q', '/data'])
        p = subprocess.run(['mountpoint', '-q', '/data'], stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=10)
        require(p.returncode == 0, '/data not mounted')
        root = Path('/data/km3/ts5009-lift') / (datetime.datetime.now(datetime.timezone.utc).strftime('%Y%m%dT%H%M%S.%fZ')+'-same-id1-probe')
        root.mkdir(parents=True, exist_ok=False)
        ev = Evidence(root)
        ev.record(['mountpoint', '-q', '/data'], p.returncode, p.stdout, p.stderr)
        before = snapshot(ev)
        result['before'] = before
        precheck(before)
        run_once(ev, result['probe'])
        require(result['probe'].get('capture_rc') in (0, -signal.SIGINT, 128+signal.SIGINT), 'capture failed')
        require(bool(result['probe']['node1_candidates']), 'no qualifying node1 RX candidate')
    except BaseException as exc:
        result['errors'].append(repr(exc))
    finally:
        result['communication_success'] = bool(result['probe'].get('node1_candidates'))
        if ev is not None:
            try:
                after = snapshot(ev)
                result['after'] = after
                require(not any(after['listeners'].values()), 'can1/any listener remains')
                if before is not None:
                    checks = {k: before[k] == after[k] for k in ('hostname', 'arch', 'serial', 'boot', 'device_sha256', 'can_env_present')}
                    checks['can0_full'] = before['can0'] == after['can0']
                    checks['can1_static'] = static_can(before['can1']) == static_can(after['can1'])
                    result['checks'] = checks
                    require(all(checks.values()), 'protected/config changed')
            except BaseException as exc:
                result['errors'].append('final snapshot: '+repr(exc))
            result['commands'] = ev.rows
            result['evidence_dir'] = str(root)
        result['success'] = not result['errors'] and result['communication_success']
        if root is not None:
            try: (root/'summary.json').write_text(json.dumps(result, ensure_ascii=False, indent=2)+'\n')
            except BaseException as exc:
                result['success'] = False
                result['errors'].append('summary write: '+repr(exc))
        print('SUMMARY_JSON='+json.dumps(result, ensure_ascii=False, separators=(',', ':')), flush=True)
    return 0 if result['success'] else 1


if __name__ == '__main__': sys.exit(main())
