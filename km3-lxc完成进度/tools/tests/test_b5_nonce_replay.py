#!/usr/bin/env python3
"""Local fixture keys and fake transports only; no SSH, ADB, or live sockets."""
import base64
import contextlib
import copy
import datetime as dt
import importlib.util
import io
import json
import os
from pathlib import Path
import struct
import subprocess
import tempfile
import time
import unittest
from unittest import mock

from cryptography.hazmat.primitives import serialization
from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey

ROOT = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location('b5_nonce_replay', ROOT/'tools/testing/b5_nonce_replay.py')
probe = importlib.util.module_from_spec(spec)
spec.loader.exec_module(probe)
FIXTURES = Path(__file__).parent / 'fixtures'
_FIXTURE_STACK = contextlib.ExitStack()
ARTIFACT = None


def setUpModule():
    """Materialize synthetic site inputs and a real compiled ARM64 ELF privately.

    Exact source snapshots keep all production hash guards active in the private root.
    No historical evidence or pre-existing /tmp signer is needed.
    """
    global ARTIFACT
    try:
        directory = _FIXTURE_STACK.enter_context(tempfile.TemporaryDirectory(prefix='km3-b5-unit-'))
        root = Path(directory)
        sources = ('tools/testing/b5_nonce_replay.py', 'tools/testing/device_auth_nonce_probe.cpp',
                   'common/src/security.cpp', 'common/include/km3/security.hpp',
                   'common/src/error_code.cpp', 'common/include/km3/result.hpp',
                   'common/include/km3/error_code.hpp', 'tools/tests/test_b5_nonce_replay.py',
                   'server/src/application.cpp', 'server/include/km3/server/config.hpp')
        for name in sources:
            target = root / name
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_bytes((ROOT / name).read_bytes())
        evidence = root / 'docs/b5-unit'
        evidence.mkdir(parents=True)
        staging = root / 'staging'
        staging.mkdir(mode=0o700)
        site = json.loads((FIXTURES / 'b5-site.json').read_text())
        for name in ('board', 'vps'):
            public = evidence / (name + '-preflight.stdout')
            public.write_text('synthetic offline preflight fixture; never field evidence\n')
            site['reviewed_public_preflight'][name + '_stdout'] = str(public.relative_to(root))
            site['reviewed_public_preflight'][name + '_stdout_sha256'] = probe.digest(public.read_bytes())
        site_path = evidence / 'site.json'
        site_path.write_bytes(probe.canonical(site) + b'\n')
        ARTIFACT = staging / 'device-auth-nonce-probe-arm64'
        command = ['aarch64-linux-gnu-g++', '-std=c++17', '-O2', '-Wall', '-Wextra', '-Wpedantic',
                   '-Werror', '-Wno-error=deprecated-declarations', '-Icommon/include',
                   'tools/testing/device_auth_nonce_probe.cpp', 'common/src/security.cpp',
                   'common/src/error_code.cpp', '-lsodium', '-lcrypto', '-o', str(ARTIFACT)]
        result = subprocess.run(command, cwd=ROOT, capture_output=True, timeout=90)
        if result.returncode:
            raise RuntimeError('ARM64 fixture signer compile failed: ' + result.stderr.decode())
        prep = evidence / 'local-prep'
        prep.mkdir()
        (prep / 'build-inputs.json').write_bytes(probe.canonical({
            'schema': 'synthetic-unit-build-inputs-v1', 'compiler': command[0],
            'sources_sha256': {name: probe.digest((ROOT / name).read_bytes()) for name in
                               ('tools/testing/device_auth_nonce_probe.cpp', 'common/src/security.cpp',
                                'common/src/error_code.cpp')},
            'artifact_sha256': probe.digest(ARTIFACT.read_bytes()),
            'not_operational_evidence': True}) + b'\n')
        for name, value in {'ROOT': root, '__file__': str(root / 'tools/testing/b5_nonce_replay.py'),
                            'EVIDENCE': evidence, 'SITE_PATH': site_path, 'STAGING': staging,
                            'DEFAULT_ARTIFACT': ARTIFACT}.items():
            _FIXTURE_STACK.enter_context(mock.patch.object(probe, name, value))
        probe.load_site(site_path)
    except BaseException:
        _FIXTURE_STACK.close()
        raise


def tearDownModule():
    _FIXTURE_STACK.close()


def payload(nonce=b'A'*32, age=0):
    ts = dt.datetime.now(dt.timezone.utc)-dt.timedelta(seconds=age)
    return {'device_id': probe.DEVICE, 'nonce': base64.b64encode(nonce).decode(),
            'ts': ts.strftime('%Y-%m-%dT%H:%M:%S.%f')[:-3]+'Z'}


class SignerTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory(prefix='km3-b5noncecandidate-fixture-')
        cls.base = Path(cls.temp.name)
        cls.binary = cls.base/'signer-host'
        cmd = ['/usr/bin/g++', '-std=c++17', '-O2', '-Wall', '-Wextra', '-Wpedantic',
               '-Werror', '-Wno-error=deprecated-declarations', '-Icommon/include',
               'tools/testing/device_auth_nonce_probe.cpp', 'common/src/security.cpp',
               'common/src/error_code.cpp', '-lsodium', '-lcrypto', '-o', str(cls.binary)]
        result = subprocess.run(cmd, cwd=ROOT, capture_output=True, timeout=90)
        if result.returncode:
            cls.temp.cleanup()
            raise RuntimeError('host signer compile failed: '+result.stderr.decode())

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def setUp(self):
        self.directory = tempfile.TemporaryDirectory(prefix='key-', dir=self.base)
        self.path = Path(self.directory.name)/'fixture.ed25519'
        self.private = Ed25519PrivateKey.generate()
        self.public = self.private.public_key().public_bytes(serialization.Encoding.Raw,
                                                           serialization.PublicFormat.Raw)
        seed = self.private.private_bytes(serialization.Encoding.Raw, serialization.PrivateFormat.Raw,
                                         serialization.NoEncryption())
        fd = os.open(self.path, os.O_CREAT|os.O_EXCL|os.O_WRONLY, 0o600)
        with os.fdopen(fd, 'wb') as out:
            out.write(seed+self.public)
        self.public_sha = probe.digest(self.public)
        self.args = [str(self.binary), '--key-file', str(self.path), '--expected-key-uid',
                     str(os.getuid()), '--device-id', probe.DEVICE,
                     '--expected-public-key-sha256', self.public_sha]

    def tearDown(self):
        self.directory.cleanup()
        self.private = None

    def invoke(self, value=None, raw=None, args=None):
        return subprocess.run(args or self.args, input=raw if raw is not None else probe.canonical(value or payload()),
                              capture_output=True, timeout=3)

    def rejected(self, **kwargs):
        result = self.invoke(**kwargs)
        self.assertEqual(result.returncode, 1)
        self.assertEqual(result.stdout, b'')
        self.assertEqual(result.stderr, b'nonce signer rejected request\n')

    def test_valid_fixture_signature_matches_common_f4(self):
        value = payload()
        result = self.invoke(value)
        self.assertEqual(result.returncode, 0, 'fixture signer failed')
        self.assertEqual(result.stderr, b'')
        reply = probe.strict_json(result.stdout)
        self.assertEqual(set(reply), {'sig', 'public_key_sha256'})
        self.assertEqual(reply['public_key_sha256'], self.public_sha)
        self.private.public_key().verify(probe.b64(reply['sig'], 64), probe.auth_input(probe.DEVICE, value))

    def test_reject_wrong_device_nonce_schema_and_business_payload(self):
        for change in ({'device_id':'other-device'}, {'nonce':base64.b64encode(b'x'*31).decode()},
                       {'nonce':'!'}, {'command_type':'estop'}, {'ts':False}):
            with self.subTest(change=list(change)):
                self.rejected(value={**payload(), **change})

    def test_reject_duplicate_trailing_and_oversized_json_with_redaction(self):
        value = payload()
        raw = probe.canonical(value)
        cases = [raw[:-1]+b',"nonce":"sensitive-input-marker"}', raw+b'{}',
                 b'{"sensitive-input-marker":'+b' '*2048+b'}', b'sensitive-input-marker']
        for value in cases:
            with self.subTest(kind=len(value)):
                self.rejected(raw=value)

    def test_reject_stale_and_future_timestamp(self):
        self.rejected(value=payload(age=31))
        self.rejected(value=payload(age=-5))
        self.rejected(value={**payload(), 'ts':'2026-02-30T00:00:00.000Z'})

    def test_reject_wrong_public_binding_and_owner(self):
        args = list(self.args); args[-1] = '0'*64
        self.rejected(args=args)
        args = list(self.args); args[4] = str(os.getuid()+1)
        self.rejected(args=args)

    def test_reject_leaf_and_parent_symlink(self):
        leaf = self.path.with_name('linked-key'); leaf.symlink_to(self.path)
        args = list(self.args); args[2] = str(leaf)
        self.rejected(args=args)
        parent = self.path.parent/'linked-parent'; parent.symlink_to(self.path.parent, target_is_directory=True)
        args[2] = str(parent/self.path.name)
        self.rejected(args=args)

    def test_reject_permissions_hardlink_and_nonregular(self):
        self.path.chmod(0o640); self.rejected(); self.path.chmod(0o600)
        linked = self.path.with_name('hardlink'); os.link(self.path, linked)
        self.rejected(); linked.unlink()
        fifo = self.path.with_name('fifo'); os.mkfifo(fifo, 0o600)
        args = list(self.args); args[2] = str(fifo)
        self.rejected(args=args)

    def test_reject_corrupt_and_short_key_without_output(self):
        # No private bytes are ever included in assertion messages or reports.
        self.path.write_bytes(os.urandom(64)); self.rejected()
        self.path.write_bytes(b'x'*63); self.rejected()


class MemoryStream:
    def __init__(self, raw):
        self.raw, self.sent = raw, []
    def settimeout(self, value):
        pass
    def recv(self, n):
        value, self.raw = self.raw[:n], self.raw[n:]
        return value
    def sendall(self, raw):
        self.sent.append(raw)


class ReplayTests(unittest.TestCase):
    def setUp(self):
        self.private = Ed25519PrivateKey.generate()
        public = self.private.public_key().public_bytes(serialization.Encoding.Raw, serialization.PublicFormat.Raw)
        self.patch_public = mock.patch.object(probe, 'PUBLIC', base64.b64encode(public).decode())
        self.patch_sha = mock.patch.object(probe, 'PUBLIC_SHA', probe.digest(public))
        self.patch_public.start(); self.patch_sha.start()
        self.a, self.b = payload(), payload(b'B'*32)
        self.a.pop('device_id'); self.b.pop('device_id')
        self.connections, self.events = [], []

    def tearDown(self):
        self.patch_public.stop(); self.patch_sha.stop(); self.private = None

    def sign(self, value):
        self.assertTrue(self.connections[0].closed, 'A must close before signer invocation')
        sig = self.private.sign(probe.auth_input(probe.DEVICE, value))
        return {'sig':base64.b64encode(sig).decode(), 'public_key_sha256':probe.PUBLIC_SHA}

    def connection_factory(self, b=None, result=None):
        test = self
        class FakeConnection:
            def __init__(self):
                self.sent, self.closed = [], False
                self.opened = time.monotonic()
                index = len(test.connections)
                self.responses = iter([('challenge', test.a)] if index == 0 else
                                      [('challenge', b if b is not None else test.b),
                                       result or ('auth_fail', {'error_code':'EUNAUTHORIZED'}),
                                       ('close', {'code':4001})])
                self.reader = self
                test.connections.append(self)
            def send(self, raw):
                self.sent.append(raw)
            def next(self):
                return next(self.responses)
            def close(self):
                self.closed = True
        return FakeConnection

    def test_valid_old_A_exact_bytes_sent_once_on_distinct_B(self):
        result = probe.replay_once(self.connection_factory(), self.sign,
                                   lambda name, data:self.events.append((name, data)))
        self.assertEqual(len(self.connections), 2)
        self.assertTrue(all(c.closed for c in self.connections))
        self.assertEqual([len(c.sent) for c in self.connections], [1, 2])
        self.assertEqual(probe.strict_json(self.connections[0].sent[0])['type'], 'hello')
        raw = self.connections[1].sent[1]
        stored = next(value for name, value in self.events if name == 'auth-A-public')
        self.assertEqual(raw, probe.canonical(stored))
        self.assertEqual(result['auth_A_sha256'], probe.digest(raw))
        self.assertEqual(stored['payload']['nonce'], self.a['nonce'])
        self.assertTrue(result['signature_verified_for_A'])

    def test_same_nonce_stops_without_any_auth(self):
        with self.assertRaises(ValueError):
            probe.replay_once(self.connection_factory(b=self.a), self.sign, lambda *_:None)
        self.assertEqual([len(c.sent) for c in self.connections], [1, 1])
        self.assertTrue(all(c.closed for c in self.connections))

    def test_issued_A_age_budget_stops_without_B_auth(self):
        old_epoch = probe.timestamp(self.a['ts']).timestamp()
        with self.assertRaises(ValueError):
            probe.replay_once(self.connection_factory(), self.sign, lambda *_:None,
                              lambda:old_epoch+3.01)
        self.assertEqual([len(c.sent) for c in self.connections], [1,1])
        self.assertTrue(all(c.closed for c in self.connections))

    def test_B_send_budget_stops_without_B_auth(self):
        factory = self.connection_factory()
        def delayed():
            value = factory()
            if len(self.connections) == 2:
                value.opened -= 2.01
            return value
        with self.assertRaises(ValueError):
            probe.replay_once(delayed, self.sign, lambda *_:None)
        self.assertEqual([len(c.sent) for c in self.connections], [1,1])
        self.assertTrue(all(c.closed for c in self.connections))

    def test_bad_signature_never_opens_B(self):
        with self.assertRaises(Exception):
            probe.replay_once(self.connection_factory(),
                lambda _: {'sig':base64.b64encode(bytes(64)).decode(),'public_key_sha256':probe.PUBLIC_SHA}, lambda *_:None)
        self.assertEqual(len(self.connections), 1)
        self.assertTrue(self.connections[0].closed)

    def test_unexpected_success_stops_and_closes_without_retry(self):
        with self.assertRaises(ValueError):
            probe.replay_once(self.connection_factory(result=('auth_ok', {'session_id':'DO-NOT-LOG'})),
                              self.sign, lambda *_:None)
        self.assertEqual(len(self.connections), 2)
        self.assertTrue(all(c.closed for c in self.connections))

    def test_reader_auth_success_payload_is_suppressed(self):
        raw = b'{"type":"auth_ok","payload":{"session_id":"DO-NOT-LOG"}}'
        stream = MemoryStream(bytes([0x81, len(raw)])+raw)
        with self.assertRaises(ValueError) as raised:
            probe.Reader(stream, time.monotonic()+1).next()
        self.assertNotIn('DO-NOT-LOG', str(raised.exception))

    def test_reader_mask_and_oversized_frames_rejected(self):
        for raw in (b'\x81\x80', b'\x81\x7f'+struct.pack('!Q', 65537)):
            with self.assertRaises(ValueError):
                probe.Reader(MemoryStream(raw), time.monotonic()+1).next()

    def test_ping_close_and_rfc_mask_vector(self):
        self.assertEqual(probe.frame(1,b'Hello',bytes.fromhex('37fa213d')).hex(),
                         '818537fa213d7f9f4d5158')
        stream = MemoryStream(b'\x89\x01p\x88\x02'+struct.pack('!H',4001))
        self.assertEqual(probe.Reader(stream,time.monotonic()+1).next(), ('close',{'code':4001}))
        self.assertEqual(len(stream.sent),1)


class GuardTests(unittest.TestCase):
    def test_challenge_schema_freshness_nonce_and_json_duplicates(self):
        valid = payload(); valid.pop('device_id')
        self.assertEqual(probe.challenge(probe.envelope('challenge',valid)),valid)
        for change in ({'nonce':'x'}, {'ts':payload(age=10)['ts']}, {'extra':'x'}):
            with self.subTest(change=list(change)), self.assertRaises(Exception):
                probe.challenge(probe.envelope('challenge',{**valid,**change}))
        with self.assertRaises(ValueError):
            probe.strict_json('{"nonce":"a","nonce":"b"}')

    def test_generated_remote_programs_compile_and_do_not_read_private_file(self):
        for name, source in [('board',probe.board_source()),('vps',probe.vps_source())]:
            compile(source,name,'exec')
            self.assertNotIn('/proc/self/environ',source)
            self.assertNotIn('server.env',source)
            self.assertNotIn("sha('/etc/km3/keys/device.ed25519')",source)
        sql = probe.sql_source(42)
        self.assertIn('BEGIN READ ONLY;',sql)
        self.assertIn('WHERE id>42',sql)
        self.assertNotIn('password',sql)
        self.assertNotIn('session_id',sql)
        with self.assertRaises(ValueError):probe.sql_source('0; DROP TABLE devices')

    def test_default_dry_run_forbids_all_subprocess_and_sockets(self):
        # Uses the real ARM64 signer built in setUpModule; no fake ELF or archived binary.
        with mock.patch.object(probe.socket,'create_connection',side_effect=AssertionError('network forbidden')), \
             mock.patch.object(probe.subprocess,'run',side_effect=AssertionError('subprocess forbidden')), \
             contextlib.redirect_stdout(io.StringIO()) as output:
            self.assertEqual(probe.main([]),0)
        value = json.loads(output.getvalue())
        self.assertEqual(value['mode'],'dry-run')
        self.assertEqual(value['network_calls'],0)
        self.assertEqual(value['subprocess_calls'],0)

    def test_execute_without_reviewed_plan_never_opens_network_or_process(self):
        with mock.patch.object(probe.socket,'create_connection',side_effect=AssertionError('network forbidden')), \
             mock.patch.object(probe.subprocess,'run',side_effect=AssertionError('subprocess forbidden')), \
             self.assertRaises(ValueError):
            probe.main(['--execute'])

    def test_frozen_plan_accepts_exact_and_rejects_command_budget_source_tamper(self):
        p = probe.plan(ARTIFACT)
        probe.validate_plan(p)
        for mutate in (lambda q:q['inventory']['sign_A']['argv'].append('injected'),
                       lambda q:q.update(connection_limit=3),
                       lambda q:q['sources_sha256'].update({'tools/testing/b5_nonce_replay.py':'0'*64})):
            q = copy.deepcopy(p); mutate(q)
            with self.assertRaises(ValueError):probe.validate_plan(q)

    def test_all_board_mutation_commands_repeat_identity_guard(self):
        p = probe.plan(ARTIFACT)
        for action in ('upload','sign_A','cleanup'):
            command = p['inventory'][action]['argv'][-1]
            self.assertTrue(command.startswith(probe.fixed_board_guard()))
        self.assertIn('test ! -e ',p['inventory']['upload']['argv'][-1])

    def test_low_vps_memory_floor_config_rejected(self):
        bad = copy.deepcopy(probe.SITE)
        bad['vps']['minimum_available_kib'] = 131072
        with mock.patch.object(Path,'read_bytes',return_value=probe.canonical(bad)), self.assertRaises(ValueError):
            probe.load_site(probe.SITE_PATH)

    def test_exact_audit_and_no_session_replacement_guards(self):
        board = {'pin':'same'}
        sql = {'counts':{'device_commands':0},'auth_count':2,'latest_device_auth_id':12,
               'active_keys':[{'fingerprint':'public'}],'device':{'status':'online','age_seconds':0.1,
               'last_seen':'2026-11-08T00:00:00+00:00'},'max_audit_id':20,
               'server_epoch':1794096000,'audits':[]}
        before = {'hostname':'same','units':{},'config_sha256':'x','unit_sha256':'y','timing':{},'sql':sql}
        after = copy.deepcopy(before)
        after['sql']['server_epoch'] += 1
        after['sql']['audits'] = [{'id':21,'action':'device_auth_failed','target':probe.DEVICE,
                                  'reason':'challenge_mismatch','ts':'2026-11-08T00:00:00.500+00:00'}]
        probe.validate_after(board,board,before,after)
        concurrent_login = copy.deepcopy(after)
        concurrent_login['sql']['counts']['user_public_keys'] = 1
        probe.validate_after(board,board,before,concurrent_login)
        changes = [lambda q:q['sql'].update(auth_count=3),
                   lambda q:q['sql']['audits'][0].update(reason='signature_mismatch'),
                   lambda q:q['sql']['audits'][0].update(ts='2026-11-08T00:00:02+00:00'),
                   lambda q:q['sql']['audits'].append(copy.deepcopy(q['sql']['audits'][0])),
                   lambda q:q['units'].update({'km3-server':{'MainPID':'changed'}})]
        for mutate in changes:
            q=copy.deepcopy(after);mutate(q)
            with self.assertRaises(ValueError):probe.validate_after(board,board,before,q)


if __name__=='__main__':
    unittest.main(verbosity=2)
