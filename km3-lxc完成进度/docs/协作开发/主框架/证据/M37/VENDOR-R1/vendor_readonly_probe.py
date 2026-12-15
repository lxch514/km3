#!/usr/bin/env python3
"""One vendor read-status operation. Requires prior independently authorized recovery."""
import copy, datetime, hashlib, json, os, re, shlex, signal, subprocess, sys, time
from pathlib import Path

INPUT = b'can1\n1\n7\nq\n'
SUFFIXES = ('all', 'fil', 'inv', 'sff', 'eff', 'err')
EXPECTED_SHA = '6ef3f0fb68b10f8c359ceceb4fdaf0c9249012fd66480994f2d88aa121b3d1a5'

def require(ok, why):
    if not ok: raise RuntimeError(why)

def rx_candidates(capture):
    # candump -t d -x: direction is an explicit RX marker, never infer from ID.
    pattern = re.compile(r'^\s*\([^)]*\)\s+can1\s+RX\s+-\s+-\s+141\s+\[8\]\s+9A(?:\s+[0-9A-Fa-f]{2}){7}\s*$', re.I)
    return [line for line in capture.splitlines() if pattern.match(line)]

def vendor_status(candidates, stdout):
    # Compare all eight received bytes; temperature proves read_status entered its success branch.
    candidate_bytes = {tuple(line.split()[-8:]) for line in candidates}
    pattern = re.compile(r'^\s*← 接收: ID=0x141 数据=((?:[0-9a-f]{2}\s+){7}[0-9a-f]{2})\s*$', re.I | re.M)
    received = [tuple(m.group(1).upper().split()) for m in pattern.finditer(stdout)]
    normalized = {tuple(byte.upper() for byte in data) for data in candidate_bytes}
    matched = [list(data) for data in received if data in normalized]
    temperature = bool(re.search(r'^\s*🌡️\s*温度:', stdout, re.M))
    return {'matched_data': matched, 'temperature_field': temperature,
            'vendor_received_status': bool(matched) and temperature}

def communication_success(probe):
    return bool(probe.get('candidates')) and probe.get('vendor_received_status', False)

def announce(argv, detail=''):
    print('COMMAND ' + shlex.join(argv) + detail, flush=True)

def announce_cleanup(action, proc):
    print('CLEANUP ' + action + ' pid=' + str(getattr(proc, 'pid', 'unknown')), flush=True)

def static_can(value):
    value = copy.deepcopy(value)
    for link in value:
        link.pop('stats64', None)
        info = link['linkinfo']; info.pop('info_xstats', None)
        for key in ('state', 'berr_counter'): info['info_data'].pop(key, None)
    return value

class Evidence:
    def __init__(self, root): self.root, self.rows = root, []
    def record(self, argv, rc, out, err, **extra):
        i = '%04d' % len(self.rows)
        row = dict(argv=argv, rc=rc, stdout=i+'.stdout.raw', stderr=i+'.stderr.raw', **extra)
        (self.root/row['stdout']).write_bytes(out); (self.root/row['stderr']).write_bytes(err)
        (self.root/(i+'.json')).write_text(json.dumps(row)+'\n')
        self.rows.append(row)
    def command(self, argv, ok=(0,)):
        announce(argv)
        p = subprocess.run(argv, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=10)
        self.record(argv, p.returncode, p.stdout, p.stderr)
        require(p.returncode in ok, 'command failed: '+repr(argv))
        return p.returncode, p.stdout

def snapshot(ev):
    def read(argv): return ev.command(argv)[1]
    s = dict(hostname=read(['hostname']).decode().strip(), arch=read(['uname','-m']).decode().strip(),
             serial=read(['cat','/sys/firmware/devicetree/base/serial-number']).decode().rstrip('\0\n'),
             boot=read(['cat','/proc/sys/kernel/random/boot_id']).decode().strip())
    for name in ('can0','can1'):
        s[name] = json.loads(read(['ip','-j','-details','-statistics','link','show',name]))
    s['listeners'] = {}
    for suffix in SUFFIXES:
        lines = read(['cat','/proc/net/can/rcvlist_'+suffix]).decode().splitlines()
        s['listeners'][suffix] = [line for line in lines if line.split() and line.split()[0] in ('can1','any')]
    s['device_sha256'] = read(['sha256sum','/etc/km3/device.json']).decode().split()[0]
    require(re.fullmatch('[0-9a-f]{64}', s['device_sha256']), 'invalid device hash')
    a = ev.command(['test','-e','/etc/km3/can.env'], (0,1))[0]
    b = ev.command(['test','-L','/etc/km3/can.env'], (0,1))[0]
    s['can_env_present'] = a == 0 or b == 0
    return s

def precheck(s):
    require((s['hostname'],s['arch'],s['serial'],s['boot']) == ('SBC3588','aarch64','f0f4bb9470d87104','79624970-e83a-4a21-87e2-4f21d1976ff6'), 'identity mismatch')
    require(not any(s['listeners'].values()), 'can1/any listener exists')
    require(len(s['can1']) == 1 and s['can1'][0]['ifname'] == 'can1', 'can1 identity mismatch')
    l=s['can1'][0]; d=l['linkinfo']['info_data']
    require(l['linkinfo']['info_kind']=='can' and 'UP' in l['flags'] and d['bittiming']['bitrate']==1000000 and d['bittiming']['sample_point']==0.75 and d['state']=='ERROR-ACTIVE' and d['berr_counter']=={'tx':0,'rx':0}, 'can1 not ready')

def run_once(ev, binary, popen=subprocess.Popen, sleep=time.sleep):
    capture = vendor = None; result = {'vendor_rc': None, 'timed_out': False}; started = time.monotonic()
    try:
        announce(['candump','-t','d','-x','can1'])
        capture = popen(['candump','-t','d','-x','can1'], stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        sleep(.3)
        require(capture.poll() is None, 'candump exited before vendor')
        announce([binary], ' stdin=' + repr(INPUT))
        vendor = popen([binary], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        try:
            announce_cleanup('send fixed stdin and wait vendor', vendor); out, err = vendor.communicate(INPUT, timeout=5)
        except subprocess.TimeoutExpired:
            result['timed_out'] = True; announce_cleanup('kill vendor after timeout', vendor); vendor.kill(); announce_cleanup('wait vendor', vendor); out, err = vendor.communicate()
        result['vendor_rc'] = vendor.returncode
        vendor_stdout = out.decode('utf-8', 'replace')
        ev.record([binary], vendor.returncode, out, err, stdin_hex=INPUT.hex(), timeout_seconds=5)
    finally:
        if vendor is not None and vendor.poll() is None:
            announce_cleanup('kill vendor', vendor); vendor.kill(); announce_cleanup('wait vendor', vendor); vendor.communicate()
        if capture is not None:
            if capture.poll() is None:
                announce_cleanup('SIGINT candump', capture); capture.send_signal(signal.SIGINT)
            try:
                announce_cleanup('wait candump', capture); out, err = capture.communicate(timeout=2)
            except subprocess.TimeoutExpired:
                announce_cleanup('kill candump', capture); capture.kill(); announce_cleanup('wait candump', capture); out, err = capture.communicate()
            ev.record(['candump','-t','d','-x','can1'], capture.returncode, out, err)
            result['capture_rc'] = capture.returncode
            result['candidates'] = rx_candidates(out.decode('utf-8','replace'))
            status = vendor_status(result['candidates'], locals().get('vendor_stdout', ''))
            result.update(status)
            result['candidate_RX'] = bool(result['candidates'])
            result['capture_file'] = ev.rows[-1]['stdout']
        result['elapsed_seconds'] = time.monotonic()-started
    return result

def main():
    def interrupted(sig, frame): raise RuntimeError('signal %s' % sig)
    for sig in (signal.SIGTERM,signal.SIGINT,signal.SIGHUP): signal.signal(sig, interrupted)
    result={'success':False,'communication_success':False,'errors':[],'commands':[]}; root=None; ev=None; before=None
    try:
        require(len(sys.argv)==3, 'usage: script BINARY_PATH SHA256')
        binary, sha=sys.argv[1:]; require(os.path.isabs(binary) and re.fullmatch('[0-9a-f]{64}',sha) and sha==EXPECTED_SHA,'binary arguments invalid')
        announce(['mountpoint','-q','/data'])
        mount=subprocess.run(['mountpoint','-q','/data'],stdout=subprocess.PIPE,stderr=subprocess.PIPE,timeout=10)
        require(mount.returncode==0, '/data not mounted')
        root=Path('/data/km3/ts5009-lift')/(datetime.datetime.now(datetime.timezone.utc).strftime('%Y%m%dT%H%M%S.%fZ')+'-vendor-example')
        root.mkdir(parents=True,exist_ok=False); ev=Evidence(root); ev.record(['mountpoint','-q','/data'],mount.returncode,mount.stdout,mount.stderr)
        actual=ev.command(['sha256sum',binary])[1].decode().split()[0]; require(actual==sha,'binary hash mismatch')
        before=snapshot(ev); result['before']=before; precheck(before)
        result['probe']=run_once(ev,binary)
        p=result['probe']; result['candidate_RX']=p['candidate_RX']; result['vendor_received_status']=p['vendor_received_status']; result['communication_success']=communication_success(p)
        require(not p['timed_out'] and p['vendor_rc']==0 and p.get('capture_rc') in (0,-signal.SIGINT,128+signal.SIGINT), 'vendor/capture failed')
        require(result['communication_success'], 'candidate RX and matching vendor status required')
    except BaseException as exc: result['errors'].append(repr(exc))
    finally:
        if ev is not None:
            try:
                after=snapshot(ev); result['after']=after
                require(not any(after['listeners'].values()), 'can1/any listener remains')
                if before is not None:
                    checks={k:before[k]==after[k] for k in ('hostname','arch','serial','boot','device_sha256','can_env_present')}
                    checks['can0_full'] = before['can0'] == after['can0']
                    checks['can1_static'] = static_can(before['can1']) == static_can(after['can1'])
                    result['checks']=checks; require(all(checks.values()),'protected/config changed')
            except BaseException as exc: result['errors'].append('final snapshot: '+repr(exc))
            result['commands']=ev.rows; result['evidence_dir']=str(root)
        result['success']=not result['errors'] and result['communication_success']
        if root is not None:
            try: (root/'summary.json').write_text(json.dumps(result,ensure_ascii=False,indent=2)+'\n')
            except BaseException as exc: result['success']=False; result['errors'].append('summary write: '+repr(exc))
        print('SUMMARY_JSON='+json.dumps(result,ensure_ascii=False,separators=(',',':')),flush=True)
    return 0 if result['success'] else 1

if __name__=='__main__': sys.exit(main())
