#!/usr/bin/env python3
"""Single TS-only read-only invocation; Root reviews this script before SSH use.

stdin entry: python3 - /data/km3/hwtools/lift-bench-<sha12> <full-source-sha>
Only the packaged readonly program opens CAN. No ABI/control/retry is present.
"""
import datetime
import hashlib
import json
import os
from pathlib import Path, PurePosixPath
import re
import signal
import subprocess
import sys
import time
import traceback

sys.dont_write_bytecode = True
SERIAL = 'f0f4bb9470d87104'
BOOT = '44c7e872-7254-494c-af3e-4f8b8bdc6eb1'
CONFIG_SHA = '18dcf4b4c6a10f9293be2e07f87639b9a1ec59d656346fa4ef2fa4880d4b7bf1'
ALLOWED = {0x9A, 0x9C, 0x8C, 0x92, 0x90, 0x94}
TABLES = ('all', 'fil', 'inv', 'sff', 'eff', 'err')


def require(value, message):
    if not value:
        raise RuntimeError(message)


def sha256(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def stamp():
    return dict(monotonic_ns=time.monotonic_ns(), realtime_ns=time.time_ns())


def package(root, source):
    require(re.fullmatch('[0-9a-f]{40}', source), 'full source SHA required')
    require(root.is_absolute() and root.name == 'lift-bench-' + source[:12] and
            root.is_dir() and not root.is_symlink() and root.resolve() == root, 'exact bundle path')
    stable = root.parent / 'lift-bench'
    require(stable.is_symlink() and os.readlink(stable) == root.name, 'stable target mismatch')
    require((root / 'MANIFEST.json').is_file() and not (root / 'MANIFEST.json').is_symlink(),
            'manifest must be a regular file')
    manifest = json.loads((root / 'MANIFEST.json').read_text())
    require(manifest['source_sha'] == source and manifest['architecture'] == 'aarch64' and
            manifest['ts5009_output_motion_api_version'] == 1, 'manifest source/architecture/API')
    seen = set()
    for entry in manifest['files']:
        name = entry['path']
        rel = PurePosixPath(name)
        require(name not in seen and rel.as_posix() == name and not rel.is_absolute() and
                all(p not in ('.', '..') for p in rel.parts), 'unsafe manifest member')
        seen.add(name)
        path = root
        for index, part in enumerate(rel.parts):
            path = path / part
            if index != len(rel.parts) - 1:
                require(not path.is_symlink(), 'manifest parent symlink')
        if entry['type'] == 'symlink':
            require(path.is_symlink() and os.readlink(path) == entry['target'] and
                    path.resolve().is_relative_to(root) and path.is_file(), 'manifest alias')
        else:
            require(entry['type'] == 'file' and path.is_file() and not path.is_symlink() and
                    path.stat().st_size == entry['size'] and sha256(path) == entry['sha256'],
                    'manifest hash: ' + name)
    require({'run.sh', 'tools/lift_bench/ts_owner.py', 'tools/lift_bench/unified_readonly.py',
             'tools/ts5009_bench/abi.py'} <= seen, 'packaged readonly entry incomplete')
    config = root / 'config.json'
    require(config.is_file() and not config.is_symlink() and sha256(config) == CONFIG_SHA,
            'fixed config hash mismatch')
    return dict(source_sha=source, manifest_sha256=sha256(root / 'MANIFEST.json'),
                config_sha256=sha256(config), version=root.name)


def listener_rows(text):
    return [line for line in text.splitlines() if line.split() and
            line.split()[0] in ('can1', 'any', '(any)')]


def listeners(proc=Path('/proc')):
    raw = {suffix: (proc / ('net/can/rcvlist_' + suffix)).read_text() for suffix in TABLES}
    return dict(raw=raw, rows={suffix: listener_rows(text) for suffix, text in raw.items()})


def process_inventory(proc=Path('/proc'), own_pid=None):
    own_pid = os.getpid() if own_pid is None else own_pid
    found = []
    for directory in proc.iterdir():
        if not directory.name.isdigit() or int(directory.name) == own_pid:
            continue
        try:
            argv = (directory / 'cmdline').read_bytes().replace(b'\0', b' ').decode(errors='replace')
            maps = (directory / 'maps').read_text()
        except (FileNotFoundError, ProcessLookupError):
            continue
        markers = [name for name in ('lift_bench', 'ts5009_bench', 'km3-lift-can-helper') if name in argv]
        mapped = [line for line in maps.splitlines() if any(name in line for name in
                  ('libkm3_lift_bench.so', 'libkm3_ts5009_bench.so', 'liblyscan.so'))]
        if markers or mapped:
            # Preserve evidence without collecting unrelated argv/secrets.
            found.append(dict(pid=int(directory.name), argv_markers=markers, mapped_libraries=mapped))
    return found


def can1_valid(rows):
    require(len(rows) == 1 and rows[0]['ifname'] == 'can1', 'can1 JSON shape')
    row = rows[0]
    info = row['linkinfo']['info_data']
    require('UP' in row['flags'] and info['state'] == 'ERROR-ACTIVE' and
            info['bittiming']['bitrate'] == 1000000, 'can1 not UP/1M/ERROR-ACTIVE')
    # Existing TX error count (currently 90) is recorded unchanged as evidence;
    # this read-only procedure does not clear or require a zero historical count.


def audit_capture(text):
    records, tx, seen, unexpected = [], [], set(), []
    pattern = re.compile(r'^\s*\(\s*(\d+\.\d+)\)\s+can1\s+(RX|TX)\s+'
                         r'(\S+)\s+(\S+)\s+([0-9A-Fa-f]+)\s+\[(\d+)\]\s*(.*?)\s*$')
    for number, line in enumerate(text.splitlines(), 1):
        match = pattern.fullmatch(line)
        if not match:
            if line.strip():
                unexpected.append(dict(line=number, reason='unparsed capture line', raw=line))
            continue
        timestamp, direction, flag1, flag2, ident, length, data = match.groups()
        values = data.split()
        record = dict(line=number, timestamp=timestamp, direction=direction,
                      id=int(ident, 16), dlc=int(length), flags=[flag1, flag2], data=values)
        records.append(record)
        if direction != 'TX':
            continue
        tx.append(record)
        valid = (record['id'] in (0x141, 0x143) and record['dlc'] == 8 and
                 flag1 == flag2 == '-' and len(values) == 8 and
                 all(re.fullmatch('[0-9a-fA-F]{2}', v) for v in values))
        if valid:
            octets = [int(v, 16) for v in values]
            key = (record['id'], octets[0])
            # Codec::Read(Brake), protocol.cpp:105-109: 8C 10 is read;
            # 8C 00/01 are APPLY/RELEASE writes and are always forbidden here.
            read_tail = [0x10] + [0] * 6 if octets[0] == 0x8C else [0] * 7
            valid = octets[0] in ALLOWED and octets[1:] == read_tail and key not in seen
            seen.add(key)
        if not valid:
            unexpected.append(dict(line=number, reason='unexpected/duplicate TX', raw=line))
    return dict(records=records, tx_count=len(tx), expected_native_tx_count=12,
                rx_count=sum(r['direction'] == 'RX' for r in records),
                tx_allowed=len(tx) <= 12 and not unexpected,
                tx_visibility='HAL disables local TX echo; absent TX is not a measured wire-TX timestamp',
                unexpected=unexpected, observed_tx_queries=sorted([list(k) for k in seen]))


def finish_group(process, timeout=15):
    """Only signals this Popen-owned session; never matches/kills by process name."""
    timed_out, term, kill = False, False, False
    try:
        rc = process.wait(timeout=timeout)
    except subprocess.TimeoutExpired:
        timed_out, term = True, True
        try:
            os.killpg(process.pid, signal.SIGTERM)
        except ProcessLookupError:
            pass
        try:
            rc = process.wait(timeout=3)
        except subprocess.TimeoutExpired:
            kill = True
            try:
                os.killpg(process.pid, signal.SIGKILL)
            except ProcessLookupError:
                pass
            rc = process.wait(timeout=3)
    return dict(rc=rc, timed_out=timed_out, term_sent=term, kill_sent=kill)


def verify_readout(data, begin_us, end_us):
    require(data['readonly'] is True and data['mock'] is False and data['interface'] == 'can1' and
            data['bus'] == 'can-2' and len(data['nodes']) == 2 and
            {row['node_id'] for row in data['nodes']} == {1, 3}, 'TS-only real readonly report')
    require(data['tx_count'] == 12 and data['rx_count'] == 12, 'native cumulative TX/RX not 12/12')
    require(data['exit']['readonly_zero_control_writes'] is True and data['exit']['result'] == 0 and
            data['exit']['bus_close_error'] == 0 and data['exit']['nodes'] == [], 'readonly Close report')
    for row in data['nodes']:
        max_age_us = row.get('configuration', {}).get('max_preflight_age_ms', 1000) * 1000
        for opcode in ALLOWED:
            sample = row['samples']['0x%02X' % opcode]
            require(sample['valid'] is True and sample['retained_raw_is_current'] is True and
                    begin_us < sample['received_mono_us'] <= end_us and
                    end_us - sample['received_mono_us'] <= max_age_us, 'fresh Full read missing')


def match_rx_samples(audit, data):
    received = [record for record in audit['records'] if record['direction'] == 'RX']
    require(audit['tx_allowed'] and len(received) == 12, 'capture must contain 12 actual Full RX replies')
    remaining = list(received)
    matches = []
    for row in data['nodes']:
        for opcode in sorted(ALLOWED):
            sample = row['samples']['0x%02X' % opcode]
            raw = ' '.join(sample['hex'].upper().split())
            candidates = [record for record in remaining if record['id'] == sample['id'] and
                          record['dlc'] == 8 and record['flags'] == ['-', '-'] and
                          ' '.join(record['data']).upper() == raw]
            require(len(candidates) == 1 and sample['id'] == 0x140 + row['node_id'],
                    'RX sample not uniquely matched to same-ID capture')
            record = candidates[0]
            remaining.remove(record)
            matches.append(dict(node=row['node_id'], sample='0x%02X' % opcode,
                                capture_line=record['line'], capture_timestamp=record['timestamp'],
                                id=sample['id'], hex=raw, response_policy='same ID as request'))
    require(not remaining, 'unmatched captured RX frames')
    return matches


def main(argv=None):
    argv = sys.argv[1:] if argv is None else argv
    require(len(argv) == 2, 'usage: python3 - ABSOLUTE_BUNDLE FULL_SOURCE_SHA')
    root, source = Path(argv[0]), argv[1]
    base = Path('/data/km3/lift-bench-verification')
    require(base.is_dir() and not base.is_symlink(), 'verification parent missing/unsafe')
    label = datetime.datetime.now(datetime.timezone.utc).strftime('%Y%m%dT%H%M%S.%fZ')
    evidence = base / ('unified-readonly-' + label + '-' + str(os.getpid()))
    evidence.mkdir()
    receipt = dict(success=False, evidence_directory=str(evidence), source_sha=source,
                   scope='one TS-only real readonly; no control actions, no retry', commands=[], begin=stamp())
    capture = app = None
    streams = []

    def interrupted(number, frame):
        for pending in (signal.SIGINT, signal.SIGTERM, signal.SIGHUP):
            signal.signal(pending, signal.SIG_IGN)
        raise RuntimeError('orchestration signal ' + str(number))

    for pending in (signal.SIGINT, signal.SIGTERM, signal.SIGHUP):
        signal.signal(pending, interrupted)

    def save(name, data):
        (evidence / name).write_text(json.dumps(data, ensure_ascii=False, indent=2) + '\n')

    def os_command(args, stem):
        begin = stamp()
        try:
            result = subprocess.run(args, capture_output=True, timeout=5)
            rc, out, err, timed_out = result.returncode, result.stdout, result.stderr, False
        except subprocess.TimeoutExpired as exc:
            rc, out, err, timed_out = 124, exc.stdout or b'', exc.stderr or b'', True
        except OSError as exc:
            rc, out, err, timed_out = 127, b'', str(exc).encode(), False
        (evidence / (stem + '.stdout.raw')).write_bytes(out)
        (evidence / (stem + '.stderr.raw')).write_bytes(err)
        receipt['commands'].append(dict(argv=args, rc=rc, timed_out=timed_out, begin=begin, end=stamp(),
                                       stdout=stem + '.stdout.raw', stderr=stem + '.stderr.raw'))
        require(rc == 0, 'OS command failed: ' + repr(args))
        return out

    try:
        require(os.uname().nodename == 'SBC3588' and os.uname().machine == 'aarch64', 'SBC/aarch64')
        identity = dict(hostname=os.uname().nodename, arch=os.uname().machine,
                        serial=Path('/sys/firmware/devicetree/base/serial-number').read_text().strip('\0\n'),
                        boot=Path('/proc/sys/kernel/random/boot_id').read_text().strip())
        receipt['identity'] = identity
        require(identity['serial'] == SERIAL and identity['boot'] == BOOT, 'serial/boot mismatch')
        receipt['package'] = package(root, source)
        before = json.loads(os_command(['ip', '-j', '-details', '-statistics', 'link', 'show', 'can1'], 'can1-before'))
        receipt['can1_before'] = before
        can1_valid(before)
        before_listeners = listeners()
        save('listeners-before.json', before_listeners)
        require(not any(before_listeners['rows'].values()), 'existing can1/any listener')
        active = process_inventory()
        save('process-inventory-before.json', active)
        require(not active, 'existing bench/helper process or mapped native library')
        env = {k: v for k, v in os.environ.items() if k not in
               ('PYTHONPATH', 'PYTHONHOME', 'LD_PRELOAD', 'LD_LIBRARY_PATH') and
               not k.startswith(('KM3_LIFT_', 'KM3_TS5009_'))}
        env.update(PATH='/usr/sbin:/usr/bin:/sbin:/bin', PYTHONDONTWRITEBYTECODE='1')
        capture_args = ['/usr/bin/candump', '-t', 'a', '-x', 'can1']
        cout, cerr = (evidence / 'candump.stdout.raw').open('wb'), (evidence / 'candump.stderr.raw').open('wb')
        streams.extend((cout, cerr))
        receipt['capture'] = dict(argv=capture_args, begin=stamp(), stdout='candump.stdout.raw', stderr='candump.stderr.raw')
        capture = subprocess.Popen(capture_args, stdout=cout, stderr=cerr, env=env, start_new_session=True)
        receipt['capture']['pid'] = capture.pid
        deadline = time.monotonic() + 2
        while True:
            require(capture.poll() is None, 'owned candump exited before readonly')
            captured_listeners = listeners()
            entries = [(table, line) for table, lines in captured_listeners['rows'].items() for line in lines]
            if entries:
                require(len(entries) == 1 and entries[0][0] == 'all' and entries[0][1].split()[0] == 'can1',
                        'capture listener delta not exclusively one can1 all-filter')
                break
            require(time.monotonic() < deadline, 'owned capture listener deadline')
            time.sleep(.02)
        actual_argv = Path('/proc/%d/cmdline' % capture.pid).read_bytes().split(b'\0')
        require([x.decode() for x in actual_argv if x] == capture_args, 'owned capture argv changed')
        save('listeners-owned-capture.json', captured_listeners)
        args = ['./run.sh', '--models', 'ts5009', '--readonly', '--once', '--json']
        out, err = (evidence / 'readonly.stdout.raw').open('wb'), (evidence / 'readonly.stderr.raw').open('wb')
        streams.extend((out, err))
        begin = stamp()
        receipt['readonly'] = dict(argv=args, cwd=str(root), begin=begin,
                                   stdout='readonly.stdout.raw', stderr='readonly.stderr.raw')
        app = subprocess.Popen(args, cwd=root, stdout=out, stderr=err, env=env, start_new_session=True)
        receipt['readonly']['pid'] = app.pid
        receipt['readonly'].update(finish_group(app, 15), end=stamp())
        require(capture.poll() is None, 'owned capture stopped during readonly')
        time.sleep(.1)  # bounded delivery of frames already emitted; no extra query
    except BaseException as exc:
        receipt.update(error=repr(exc), traceback=traceback.format_exc())
    finally:
        # Never leave an owned readonly group behind if orchestration/logging failed.
        if app is not None and app.poll() is None:
            try:
                receipt['readonly_cleanup'] = finish_group(app, .01)
            except BaseException as exc:
                receipt['readonly_cleanup_error'] = repr(exc)
        if capture is not None:
            try:
                receipt['capture']['finish'] = finish_group(capture, .01)
            except BaseException as exc:
                receipt['capture_cleanup_error'] = repr(exc)
            receipt['capture']['end'] = stamp()
        for stream in streams:
            stream.close()
        try:
            after = json.loads(os_command(['ip', '-j', '-details', '-statistics', 'link', 'show', 'can1'], 'can1-after'))
            receipt['can1_after'] = after
            can1_valid(after)
            save('listeners-after.json', listeners())
            require(not any(listeners()['rows'].values()), 'post-readonly listener remains')
        except BaseException as exc:
            receipt['postcheck_error'] = repr(exc)
        try:
            capture_path = evidence / 'candump.stdout.raw'
            audit = audit_capture(capture_path.read_text() if capture_path.exists() else '')
            save('capture-audit.json', audit)
            require(audit['tx_allowed'], 'unexpected observed TX; no retry or extra action')
            call = receipt['readonly']
            require(call['rc'] == 0 and not call['timed_out'], 'readonly process failed/timed out')
            data = json.loads((evidence / 'readonly.stdout.raw').read_text())
            verify_readout(data, call['begin']['monotonic_ns'] // 1000,
                           call['end']['monotonic_ns'] // 1000)
            save('rx-sample-matches.json', match_rx_samples(audit, data))
            save('native-last-call-audit.json', dict(coverage='last native refresh only; not all 12 sends',
                                                   tx_audit=data.get('tx_audit')))
            receipt['measured'] = dict(native_tx_count=data['tx_count'], native_rx_count=data['rx_count'],
                                      captured_rx=audit['rx_count'], captured_tx=audit['tx_count'],
                                      wire_tx_timestamps='unavailable when local TX echo is disabled')
            receipt['success'] = not any(receipt.get(key) for key in
                                        ('error', 'postcheck_error', 'readonly_cleanup_error', 'capture_cleanup_error'))
        except BaseException as exc:
            receipt['validation_error'] = repr(exc)
        receipt['end'] = stamp()
        receipt['exit_code'] = 0 if receipt['success'] else 1
        save('receipt.json', receipt)
        for path in evidence.iterdir():
            if path.is_file() and not path.is_symlink():
                with path.open('rb') as stream:
                    os.fsync(stream.fileno())
        print(json.dumps({k: receipt.get(k) for k in
                          ('success', 'evidence_directory', 'exit_code', 'error', 'validation_error', 'postcheck_error')},
                         ensure_ascii=False), flush=True)
    return receipt['exit_code']


if __name__ == '__main__':
    sys.exit(main())
