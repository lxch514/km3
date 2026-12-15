import contextlib
import importlib.util
import io
import json
import os
import pty
from pathlib import Path
import subprocess
import sys
import termios
import unittest
from unittest import mock
import urllib.error

ROOT = Path(__file__).resolve().parents[2]
PATH = ROOT / 'tools/testing/account_login_check.py'
spec = importlib.util.spec_from_file_location('account_login_check', PATH)
m = importlib.util.module_from_spec(spec)
spec.loader.exec_module(m)
C = {'server_url': 'https://example.test', 'username': 'zakiu', 'expected_role': 'superadmin'}
TOKEN = 'a' * 64
SENTINEL = 'PUBLIC_SENTINEL_934'

def env(data, ok=True):
    return {'success': ok, 'data': data if ok else None, 'error': None if ok else {'code': data}}

def login():
    return (200, env({'token': TOKEN, 'token_type': 'Bearer', 'expires_in': 60}))

def identity():
    return (200, env({'username': 'zakiu', 'role': 'superadmin'}))

def logout():
    return (200, env({'status': 'logged_out'}))

class Tests(unittest.TestCase):
    def setUp(self):
        # The production default remains an operational evidence path.
        self.config_patch = mock.patch.object(m, 'DEFAULT_CONFIG', Path(__file__).parent / 'fixtures/account-site.json')
        self.config_patch.start()
        self.addCleanup(self.config_patch.stop)

    def test_plan_binds_current_source_bytes(self):
        plan = m.plan(m.config_at(m.DEFAULT_CONFIG))
        self.assertEqual(plan['source_sha256'], m.digest(m.SOURCE.read_bytes()))
        self.assertEqual(plan['site']['server_url'], 'https://example.invalid')

    def run_diagnosis(self, responses, password=SENTINEL):
        with mock.patch.object(m, 'request', side_effect=responses) as req:
            result = m.diagnose(C, password, object())
        self.assertNotIn(TOKEN, json.dumps(result))
        self.assertNotIn(password, json.dumps(result))
        return result, req

    def test_offline_default(self):
        with mock.patch.object(m, 'prompt', side_effect=AssertionError), mock.patch.object(m, 'make_opener', side_effect=AssertionError), mock.patch.object(sys, 'argv', ['tool']):
            with contextlib.redirect_stdout(io.StringIO()) as out:
                self.assertEqual(m.main(), 0)
            self.assertIn('ZERO_NETWORK_ZERO_GETPASS', out.getvalue())

    def test_success_and_logout(self):
        result, req = self.run_diagnosis([login(), identity(), logout()], ' 带空格 ')
        self.assertEqual(result['result'], 'CREDENTIAL_MATCHED')
        self.assertEqual(result['cleanup'], 'confirmed')
        self.assertEqual(json.loads(req.call_args_list[0].args[4])['password'], ' 带空格 ')
        self.assertFalse(result['adb_input_supported'])
        self.assertEqual([x.args[3] for x in req.call_args_list], ['/auth/login', '/users/me', '/auth/logout'])

    def test_401_and_500(self):
        r, req = self.run_diagnosis([(401, env('EUNAUTHORIZED', False))])
        self.assertEqual(r['result'], 'CREDENTIAL_REJECTED')
        self.assertIsNone(r['adb_input_supported'])
        self.assertEqual(req.call_count, 1)
        r, _ = self.run_diagnosis([(500, env('EUNAUTHORIZED', False))])
        self.assertEqual(r['result'], 'UNKNOWN')

    def test_identity_failure_and_logout_failure(self):
        r, req = self.run_diagnosis([login(), (200, env({'username': 'other', 'role': 'viewer'})), logout()])
        self.assertEqual(req.call_count, 3)
        self.assertEqual(r['result'], 'UNKNOWN')
        self.assertEqual(r['cleanup'], 'confirmed')
        r, _ = self.run_diagnosis([login(), identity(), RuntimeError(SENTINEL)])
        self.assertEqual(r['result'], 'UNKNOWN')
        self.assertEqual(r['cleanup'], 'unconfirmed')
        self.assertTrue(r['adb_input_supported'])

    def test_malformed_login_and_error_redaction(self):
        for response in [(200, env({'token': 'bad'})), TimeoutError(SENTINEL), (302, env({}))]:
            r, req = self.run_diagnosis([response])
            self.assertEqual(r['result'], 'UNKNOWN')
            self.assertEqual(r['cleanup'], 'unconfirmed')
            self.assertEqual(req.call_count, 1)
            self.assertNotIn(SENTINEL, json.dumps(r))
        r, req = self.run_diagnosis([(200, env({'token': TOKEN, 'token_type': 'wrong', 'expires_in': 2})), logout()])
        self.assertEqual(req.call_count, 2)
        self.assertEqual(r['cleanup'], 'confirmed')

    def test_request_http_errors_and_payload(self):
        password = ' 空格 Public '
        body = m.canonical({'username': 'zakiu', 'password': password})
        for code, obj in [(401, env('EUNAUTHORIZED', False)), (302, env({}))]:
            payload = json.dumps(obj).encode()
            opener = mock.Mock()
            opener.open.side_effect = urllib.error.HTTPError('https://example.test', code, 'ignored', {}, io.BytesIO(payload))
            status, parsed = m.request(opener, C, 'POST', '/auth/login', body)
            self.assertEqual(status, code)
            self.assertEqual(parsed, obj)
            opener.open.assert_called_once()
            req = opener.open.call_args.args[0]
            self.assertEqual(req.full_url, 'https://example.test/api/v1/auth/login')
            self.assertEqual(req.get_method(), 'POST')
            self.assertEqual(req.get_header('Content-type'), 'application/json')
            self.assertEqual(req.get_header('Accept'), 'application/json')
            self.assertEqual(json.loads(req.data)['password'], password)
            self.assertEqual(opener.open.call_args.kwargs['timeout'], 10)
        opener = mock.Mock()
        response = mock.MagicMock()
        response.__enter__.return_value = response
        response.status = 200
        opener.open.return_value = response
        for payload in [b' ' * (m.LIMIT + 1), b'{"x":1,"x":2}']:
            response.read.return_value = payload
            with self.assertRaises(ValueError): m.request(opener, C, 'GET', '/users/me', token=TOKEN)
            response.read.assert_called_with(m.LIMIT + 1)
        req = opener.open.call_args.args[0]
        self.assertEqual(req.get_header('Authorization'), 'Bearer ' + TOKEN)

    def test_main_success_rejected_and_duplicate(self):
        import tempfile
        for responses, expected, rc in [([login(), identity(), logout()], 'CREDENTIAL_MATCHED', 0), ([(401, env('EUNAUTHORIZED', False))], 'CREDENTIAL_REJECTED', 2)]:
            with self.subTest(expected=expected), tempfile.TemporaryDirectory() as d:
                directory = Path(d)
                approval = m.digest(m.canonical(m.plan(m.config_at(m.DEFAULT_CONFIG))) + b'\n')
                args = ['tool', '--execute', '--approved-plan-sha256', approval]
                with mock.patch.object(m, 'DIR', directory), mock.patch.object(sys, 'argv', args), mock.patch.object(sys.stdin, 'isatty', return_value=True), mock.patch.object(m, 'prompt', return_value=SENTINEL) as prompt, mock.patch.object(m, 'make_opener', return_value=object()), mock.patch.object(m, 'request', side_effect=responses) as request:
                    with contextlib.redirect_stdout(io.StringIO()) as out, contextlib.redirect_stderr(io.StringIO()):
                        self.assertEqual(m.main(), rc)
                        self.assertEqual(m.main(), 1)
                prompt.assert_called_once()
                self.assertEqual(sum(x.args[3] == '/auth/login' for x in request.call_args_list), 1)
                raw = (directory / 'receipt.json').read_text()
                receipt = json.loads(raw)
                self.assertEqual(receipt['schema'], 'account-login-check-receipt-v1')
                self.assertEqual(receipt['plan_sha256'], approval)
                self.assertEqual(receipt['result'], expected)
                self.assertNotIn(TOKEN, raw)
                self.assertNotIn(SENTINEL, raw)
                self.assertNotIn(TOKEN, out.getvalue())
                self.assertNotIn(SENTINEL, out.getvalue())
                if rc == 0:
                    self.assertIn('此结果不代表 G30 已登录', out.getvalue())
                else:
                    self.assertIsNone(receipt['adb_input_supported'])

    def test_parse_strict(self):
        for s in [b'{"x":1,"x":2}', b'{', b' ' * (m.LIMIT+1), b'{"x":NaN}']:
            with self.assertRaises((ValueError, UnicodeError)):
                m.parse(s)

    def test_transport_security(self):
        opener = m.make_opener()
        self.assertFalse(any(isinstance(h, m.urllib.request.ProxyHandler) for h in opener.handlers))
        handler = next(h for h in opener.handlers if isinstance(h, m.urllib.request.HTTPSHandler))
        self.assertEqual(handler._context.minimum_version, m.ssl.TLSVersion.TLSv1_3)
        self.assertTrue(handler._context.check_hostname)
        self.assertEqual(handler._context.verify_mode, m.ssl.CERT_REQUIRED)
        redirect = next(h for h in opener.handlers if isinstance(h, m.NoRedirect))
        self.assertIsNone(redirect.redirect_request(None, None, 302, '', {}, 'https://other.test'))

    def test_gate_and_claim(self):
        with mock.patch.object(m, 'prompt', side_effect=AssertionError), mock.patch.object(m, 'make_opener', side_effect=AssertionError), mock.patch.object(sys, 'argv', ['tool', '--execute', '--approved-plan-sha256', 'bad']):
            with contextlib.redirect_stderr(io.StringIO()): self.assertEqual(m.main(), 1)
        with mock.patch.object(m, 'prompt', side_effect=AssertionError), mock.patch.object(m, 'make_opener', side_effect=AssertionError), mock.patch.object(sys, 'argv', ['tool', '--execute', '--approved-plan-sha256', m.digest(m.canonical(m.plan(m.config_at(m.DEFAULT_CONFIG))) + b'\n')]), mock.patch.object(sys.stdin, 'isatty', return_value=False):
            with contextlib.redirect_stderr(io.StringIO()): self.assertEqual(m.main(), 1)
        import tempfile
        with tempfile.TemporaryDirectory() as d:
            path = Path(d)/'claim'
            m.secure_create(path, b'x')
            self.assertEqual(path.stat().st_mode & 0o777, 0o600)
            with self.assertRaises(FileExistsError): m.secure_create(path, b'y')

    def test_cancel_receipt_and_duplicate_execution(self):
        import tempfile
        with tempfile.TemporaryDirectory() as d:
            directory = Path(d)
            approval = m.digest(m.canonical(m.plan(m.config_at(m.DEFAULT_CONFIG))) + b'\n')
            args = ['tool', '--execute', '--approved-plan-sha256', approval]
            with mock.patch.object(m, 'DIR', directory), mock.patch.object(sys, 'argv', args), mock.patch.object(sys.stdin, 'isatty', return_value=True), mock.patch.object(m, 'prompt', side_effect=KeyboardInterrupt), mock.patch.object(m, 'make_opener', side_effect=AssertionError):
                with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
                    self.assertEqual(m.main(), 1)
                    self.assertEqual(m.main(), 1)
            receipt = json.loads((directory / 'receipt.json').read_text())
            self.assertEqual(receipt['result'], 'UNKNOWN')
            self.assertEqual(receipt['cleanup'], 'not_applicable')
            self.assertNotIn(TOKEN, json.dumps(receipt))

    def test_cancellation_logs_out(self):
        r, req = self.run_diagnosis([login(), KeyboardInterrupt(), logout()])
        self.assertEqual(req.call_count, 3)
        self.assertEqual(r['cleanup'], 'confirmed')
        self.assertEqual(r['result'], 'UNKNOWN')

    def test_real_pty_echo_restored(self):
        master, slave = pty.openpty()
        code = "import importlib.util,sys,termios; s=importlib.util.spec_from_file_location('m',sys.argv[1]); m=importlib.util.module_from_spec(s); s.loader.exec_module(m); v=m.prompt(); print('\\nDONE', v == 'PUBLIC_SENTINEL_934', bool(termios.tcgetattr(sys.stdin)[3] & termios.ECHO), flush=True)"
        def child():
            os.setsid()
            import fcntl
            fcntl.ioctl(slave, termios.TIOCSCTTY, 0)
        p = subprocess.Popen([sys.executable, '-c', code, str(PATH)], stdin=slave, stdout=slave, stderr=slave, preexec_fn=child, close_fds=True)
        os.close(slave)
        try:
            import select
            out = b''
            while '请输入密码：'.encode() not in out:
                self.assertTrue(select.select([master], [], [], 5)[0])
                out += os.read(master, 4096)
            os.write(master, (SENTINEL + '\n').encode())
            while p.poll() is None:
                if select.select([master], [], [], 5)[0]:
                    try: out += os.read(master, 4096)
                    except OSError: break
                else: self.fail('PTY timeout')
            p.wait(timeout=5)
            try: out += os.read(master, 4096)
            except OSError: pass
            self.assertEqual(p.returncode, 0)
            self.assertNotIn(SENTINEL.encode(), out)
            self.assertIn(b'DONE True True', out)
        finally:
            if p.poll() is None: p.kill(); p.wait()
            os.close(master)

if __name__ == '__main__': unittest.main()
