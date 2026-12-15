#!/usr/bin/env python3
"""One authorized can1 controller reset; no CAN socket or motor commands."""
import copy
import datetime
import json
import os
from pathlib import Path
import shlex
import signal
import subprocess
import sys

DOWN = ['ip', 'link', 'set', 'dev', 'can1', 'down']
UP = ['ip', 'link', 'set', 'dev', 'can1', 'up']
SUFFIXES = ('all', 'fil', 'inv', 'sff', 'eff', 'err')
SERVICES = ('km3-core', 'km3-rt-controller', 'km3-video')

class Evidence:
    def __init__(self, root, runner=subprocess.run):
        self.root, self.runner, self.rows = root, runner, []

    def command(self, args):
        print('COMMAND ' + shlex.join(args), flush=True)
        try:
            p = self.runner(args, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
            out, err, rc = p.stdout, p.stderr, p.returncode
        except Exception as e:
            out, err, rc = b'', repr(e).encode(), 255
        i = '%04d' % (len(self.rows) + 1)
        row = {'argv': args, 'rc': rc, 'stdout': i+'.stdout.raw', 'stderr': i+'.stderr.raw'}
        self.rows.append(row)
        (self.root / row['stdout']).write_bytes(out)
        (self.root / row['stderr']).write_bytes(err)
        (self.root / (i+'.json')).write_text(json.dumps(row, ensure_ascii=False)+'\n')
        print(out.decode('utf-8', 'replace'), end='', flush=True)
        print(err.decode('utf-8', 'replace'), end='', file=sys.stderr, flush=True)
        return rc, out

def require(ok, msg):
    if not ok:
        raise RuntimeError(msg)

def snapshot(ev):
    def read(args):
        rc, out = ev.command(args)
        require(rc == 0, 'command failed: ' + shlex.join(args))
        return out
    hostname = read(['hostname']).decode().strip()
    arch = read(['uname', '-m']).decode().strip()
    serial = read(['cat', '/sys/firmware/devicetree/base/serial-number']).decode().rstrip('\x00\n')
    boot = read(['cat', '/proc/sys/kernel/random/boot_id']).decode().strip()
    can0 = json.loads(read(['ip', '-j', '-details', '-statistics', 'link', 'show', 'can0']))
    can1 = json.loads(read(['ip', '-j', '-details', '-statistics', 'link', 'show', 'can1']))
    listeners = {}
    for suffix in SUFFIXES:
        lines = read(['cat', '/proc/net/can/rcvlist_' + suffix]).decode().splitlines()
        listeners[suffix] = [line for line in lines if line.split() and line.split()[0] in ('can1', 'any')]
    services = {}
    for service in SERVICES:
        rc, out = ev.command(['systemctl', 'is-active', service])
        services[service] = {'rc': rc, 'state': out.decode().strip()}
        require(rc in (0, 3, 4), 'service query failed: '+service)
    digest = read(['sha256sum', '/etc/km3/device.json']).decode().split()[0]
    require(len(digest) == 64 and all(c in '0123456789abcdef' for c in digest), 'invalid hash')
    rc, _ = ev.command(['test', '-e', '/etc/km3/can.env'])
    rc_link, _ = ev.command(['test', '-L', '/etc/km3/can.env'])
    require(rc in (0, 1) and rc_link in (0, 1), 'can.env check failed')
    return dict(hostname=hostname, arch=arch, serial=serial, boot=boot, can0=can0,
                can1=can1, listeners=listeners, services=services, device_sha256=digest,
                can_env_present=(rc == 0 or rc_link == 0))

def static_can(value):
    value = copy.deepcopy(value)
    for link in value:
        link.pop('stats64', None)
        info = link['linkinfo']
        info.pop('info_xstats', None)
        for key in ('state', 'berr_counter'):
            info['info_data'].pop(key, None)
    return value

def validate_pre(s):
    require((s['hostname'], s['arch'], s['serial'], s['boot']) ==
            ('SBC3588', 'aarch64', 'f0f4bb9470d87104', '79624970-e83a-4a21-87e2-4f21d1976ff6'), 'identity mismatch')
    require(not s['can_env_present'], 'can.env exists')
    require(not any(s['listeners'].values()), 'can1/any listener exists')
    require(len(s['can1']) == 1 and s['can1'][0]['ifname'] == 'can1', 'can1 identity mismatch')
    link = s['can1'][0]
    data = link['linkinfo']['info_data']
    require(link['linkinfo']['info_kind'] == 'can' and 'UP' in link['flags'] and
            data['bittiming']['bitrate'] == 1000000 and data['bittiming']['sample_point'] == 0.75,
            'can1 configuration mismatch')

def recover(ev, after_down=None):
    # Block these signals until the restoration attempt has completed. A subprocess
    # invocation whose result is unknown also triggers one conservative up attempt.
    sigs = {signal.SIGTERM, signal.SIGINT, signal.SIGHUP}
    old = signal.pthread_sigmask(signal.SIG_BLOCK, sigs)
    attempted, down_rc, up_rc = False, None, None
    try:
        try:
            down_rc, _ = ev.command(DOWN)
            if down_rc == 0 and after_down is not None:
                after_down()
        finally:
            if down_rc is None or down_rc == 0:
                attempted = True
                up_rc, _ = ev.command(UP)
    finally:
        signal.pthread_sigmask(signal.SIG_SETMASK, old)
    return down_rc, attempted, up_rc

def execute(ev, after_down=None):
    result = {'success': False, 'down_attempted': False, 'up_attempted': False, 'may_left_down': False}
    try:
        before = snapshot(ev)
        result['before'] = before
        validate_pre(before)
        result['down_attempted'] = True
        # Track the action in the summary even if interrupted or evidence storage fails.
        down_rc, attempted, up_rc, recovery_error = None, False, None, None
        try:
            down_rc, attempted, up_rc = recover(ev, after_down)
            result.update(down_rc=down_rc, up_attempted=attempted, up_rc=up_rc,
                          may_left_down=(attempted and up_rc != 0))
        except BaseException as e:
            recovery_error = repr(e)
            result['recovery_error'] = recovery_error
        finally:
            mutations = [r for r in ev.rows if r['argv'] in (DOWN, UP)]
            up_rows = [r for r in mutations if r['argv'] == UP]
            result['up_attempted'] = bool(up_rows)
            result['may_left_down'] = bool(up_rows and up_rows[-1]['rc'] != 0) or (bool(mutations) and not up_rows and mutations[0]['rc'] == 0)
        after = snapshot(ev)
        result['after'] = after
        comparisons = {key: before[key] == after[key] for key in
                       ('hostname', 'arch', 'serial', 'boot', 'can0', 'services', 'device_sha256', 'can_env_present')}
        comparisons['can1_static'] = static_can(before['can1']) == static_can(after['can1'])
        comparisons['no_listener'] = not any(after['listeners'].values())
        data = after['can1'][0]['linkinfo']['info_data']
        comparisons['can1_recovered'] = ('UP' in after['can1'][0]['flags'] and data['state'] == 'ERROR-ACTIVE' and data['berr_counter'] == {'tx': 0, 'rx': 0})
        result['checks'] = comparisons
        require(recovery_error is None and down_rc == 0 and attempted and up_rc == 0 and all(comparisons.values()), 'recovery verification failed')
        result['success'] = True
    except BaseException as e:
        result['error'] = repr(e)
    result['commands'] = ev.rows
    return result

def main():
    def interrupted(signum, _frame):
        raise RuntimeError('received signal %s' % signum)
    for sig in (signal.SIGTERM, signal.SIGINT, signal.SIGHUP):
        signal.signal(sig, interrupted)
    print('COMMAND mountpoint -q /data', flush=True)
    p = subprocess.run(['mountpoint', '-q', '/data'], stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    if p.returncode != 0:
        print('SUMMARY_JSON='+json.dumps({'success': False, 'error': '/data not mounted', 'mountpoint_rc': p.returncode}, separators=(',', ':')), flush=True)
        return 1
    root = Path('/data/km3/ts5009-lift') / (datetime.datetime.now(datetime.timezone.utc).strftime('%Y%m%dT%H%M%S.%fZ')+'-can1-recovery')
    try:
        root.mkdir(parents=True, exist_ok=False)
        (root/'0000.stdout.raw').write_bytes(p.stdout)
        (root/'0000.stderr.raw').write_bytes(p.stderr)
        (root/'0000.json').write_text(json.dumps({'argv': ['mountpoint', '-q', '/data'], 'rc': p.returncode})+'\n')
        ev = Evidence(root)
        result = execute(ev)
        result['evidence_dir'] = str(root)
        (root/'summary.json').write_text(json.dumps(result, ensure_ascii=False, indent=2)+'\n')
    except BaseException as e:
        result = {'success': False, 'error': repr(e), 'evidence_dir': str(root)}
    print('SUMMARY_JSON='+json.dumps(result, ensure_ascii=False, separators=(',', ':')), flush=True)
    return 0 if result['success'] else 1

if __name__ == '__main__':
    sys.exit(main())
