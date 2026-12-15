#!/usr/bin/env python3
"""Root-session acceptance runner. Commands, exit codes, and logs stay separate."""
import datetime
import hashlib
import json
import pathlib
import subprocess
import sys
import time

REPO = pathlib.Path('/home/zakiu/km3')
OUT = REPO / 'docs/协作开发/主框架/证据/M2/independent'
OUT.mkdir(parents=True, exist_ok=True)

def check_sources(label):
    path = REPO / 'docs/协作开发/主框架/证据/M2/integration/source-inputs.sha256.json'
    entries = json.loads(path.read_text())
    mismatches = []
    for name, entry in entries.items():
        target = REPO / name
        assert 'harness' not in pathlib.Path(name).parts
        actual = hashlib.sha256(target.read_bytes()).hexdigest()
        if actual != entry['sha256']:
            mismatches.append(name)
    result = {'files': len(entries), 'manifest_sha256': hashlib.sha256(path.read_bytes()).hexdigest(), 'mismatches': mismatches}
    (OUT / (label + '.json')).write_text(json.dumps(result, indent=2) + '\n')
    print(label, json.dumps(result), flush=True)
    if mismatches:
        raise SystemExit('Frozen input mismatch')

def run(name, command, expected=0):
    started = time.monotonic()
    record = {'command': command, 'cwd': str(REPO), 'started_utc': datetime.datetime.now(datetime.timezone.utc).isoformat(), 'expected_exit_code': expected}
    with (OUT / (name + '.log')).open('w') as stream:
        try:
            process = subprocess.run(command, cwd=REPO, stdout=stream, stderr=subprocess.STDOUT, timeout=300)
            record['exit_code'] = process.returncode
        except subprocess.TimeoutExpired:
            record['exit_code'] = 124
            record['error'] = 'acceptance runner timeout'
    record['seconds'] = round(time.monotonic() - started, 3)
    (OUT / (name + '.json')).write_text(json.dumps(record, ensure_ascii=False, indent=2) + '\n')
    print(name, 'rc=' + str(record['exit_code']), 'expected=' + str(expected), flush=True)
    if record['exit_code'] != expected:
        raise SystemExit('Unexpected acceptance result: ' + name)

resume = sys.argv[1:] == ['--resume-after-tools']
check_sources('sources-before-resume' if resume else 'sources-before')
if not resume:
    run('device-none', ['ctest', '--test-dir', '/tmp/km3-mainframework-m2-host', '--output-on-failure', '-V'])
    run('device-asan', ['env', 'UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1', 'ctest', '--test-dir', '/tmp/km3-mainframework-m2-asan', '--output-on-failure', '-V'])
    run('device-tsan', ['setarch', 'x86_64', '-R', 'env', 'TSAN_OPTIONS=halt_on_error=1', 'ctest', '--test-dir', '/tmp/km3-mainframework-m2-tsan-zmq', '--output-on-failure', '-V'])
run('tools-python-retry' if resume else 'tools-python', ['python3', '-I', '-m', 'unittest', 'discover', '-s', 'tools/tests', '-p', 'test_*.py', '-v'])
run('server-none-build', ['cmake', '--build', '/tmp/km3-mainframework-m1-server-none', '-j2'])
run('server-none', ['ctest', '--test-dir', '/tmp/km3-mainframework-m1-server-none', '--output-on-failure', '-V'])
run('server-asan-build', ['cmake', '--build', '/tmp/km3-mainframework-m1-server-asan', '-j2'])
run('server-asan', ['env', 'UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1', 'ctest', '--test-dir', '/tmp/km3-mainframework-m1-server-asan', '--output-on-failure', '-V'])
run('server-tsan-build', ['cmake', '--build', '/tmp/km3-mainframework-m1-server-tsan', '-j2'])
run('server-tsan', ['setarch', 'x86_64', '-R', 'env', 'TSAN_OPTIONS=halt_on_error=1', 'ctest', '--test-dir', '/tmp/km3-mainframework-m1-server-tsan', '--output-on-failure', '-V'])
run('android-units', ['bash', 'android/gradlew', '-p', 'android', '--no-daemon', '--max-workers=2', 'testDebugUnitTest', '--rerun-tasks'])
run('mock-processes', ['python3', 'tools/testing/verify_device_framework.py', '--core-fixture', '/tmp/km3-mainframework-m2-host/km3-core-fixture', '--production-core', '/tmp/km3-mainframework-m2-host/km3-core', '--rt', '/tmp/km3-mainframework-m2-host/km3-rt-controller', '--video', '/tmp/km3-mainframework-m2-host/km3-video', '--evidence', str(OUT / 'process-run')], expected=2)
check_sources('sources-after')
print('Root acceptance commands completed; mock runner rc2 retains three separately unit-covered scenarios.', flush=True)
