"""Startup integration tests exercise the actor with injected scan/native I/O."""
import contextlib
from copy import deepcopy
import io
import json
from pathlib import Path
import tempfile
import unittest
from types import SimpleNamespace
from unittest.mock import patch

from lift_bench import __main__ as cli
from lift_bench.ts_owner import SubmissionRefused, TsOwner
from lift_bench.unified_config import ts_state_path
from ts5009_bench.abi import RUN


_CONFIG = {'interface': 'can1', 'bus': 'can-2', 'nodes': []}
_GEOMETRY = {'reduction_ratio': 36, 'travel_mm_per_output_rev': 113.04,
             'direction': -1, 'minimum': -7.0, 'maximum': 12.0, 'speed_mm_s': 5.0}


def _status(raw):
    return bytes((0x9A, 24, 0, 0, 0, 0, raw, 0))


class _Bench:
    def __init__(self, config, failure=None):
        self.rows = [{'node_id': row['node_id']} for row in config['nodes']]
        self.failure = failure
        self.calls = []

    def snapshot(self):
        return {'nodes': self.rows, 'control_quarantined': False}

    def refresh(self, node, full):
        self.calls.append(('read', node, full))
        if node == self.failure:
            raise RuntimeError('采集协议不确定')

    def close(self):
        self.calls.append(('close',))
        return 0, dict(self.snapshot(), exit={'confirmed': True})


class _StartupApp:
    def __init__(self, *args, ts_owner, **kwargs):
        self.owner = ts_owner

    def run_plain(self):
        self.owner.start()
        self.owner.ready.result(timeout=2)
        return 0

    def _ensure_ts_closed(self):
        self.owner.close().result(timeout=2)


class OnboardingOwnerTests(unittest.TestCase):
    def test_actual_unified_factory_requires_peer_capability_for_final_active_workset(self):
        # Exercise CLI -> persistent setup -> discovery -> the real owner and
        # factory. A tiny app drives startup without terminal or hardware IO.
        for explicit, found, expected in (((1, 3, 4), (1, 3, 4), True),
                                          ((), (1, 3, 4), True), ((1,), (1,), False)):
            with self.subTest(explicit=explicit, found=found), tempfile.TemporaryDirectory() as root:
                path = Path(root)
                cfg = path / 'config.json'
                cfg.write_text(json.dumps({'ts5009': dict(_CONFIG, nodes=[{'node_id': n} for n in explicit])}
                                          if explicit else {}), encoding='utf-8')
                state = path / 'state.json'
                ts_state_path(state).write_text(json.dumps({'schema': 1, 'members': {
                    'TS5009': {str(n): _GEOMETRY for n in found}}}), encoding='utf-8')
                calls = []

                def factory(library, settings, **kwargs):
                    calls.append((deepcopy(settings), kwargs))
                    return _Bench(settings)

                with patch('lift_bench.unified_app.UnifiedBenchApp', _StartupApp), \
                        patch('lift_bench.ts_discovery.discover_ts5009_details',
                              return_value={n: _status(0x30) for n in found}), \
                        patch('ts5009_bench.abi.Backend', side_effect=factory), \
                        patch('sys.stdin.isatty', return_value=True), \
                        patch('sys.stdout.isatty', return_value=True):
                    code = cli.main(['--models', 'ts5009', '--no-tui', '--config', str(cfg),
                                     '--state-file', str(state), '--ts5009-library', '/fake/libts.so'])
                self.assertEqual(code, 0)
                self.assertEqual(len(calls), 1)
                self.assertEqual({row['node_id'] for row in calls[0][0]['nodes']}, set(found))
                self.assertIs(calls[0][1].get('require_peer_sampling'), expected)

    def test_actual_cli_with_incompatible_native_peer_exports_never_creates_session(self):
        for version, missing in ((None, ()), (2, ()), (1, ('refresh_peer_sample',)),
                                 (1, ('peer_sample_abi_version',))):
            with self.subTest(version=version, missing=missing), tempfile.TemporaryDirectory() as root:
                cfg = Path(root) / 'config.json'
                cfg.write_text(json.dumps({'ts5009': dict(_CONFIG, nodes=[{'node_id': n} for n in (1, 3, 4)])}))
                calls = []
                library = SimpleNamespace()

                def add(suffix, result=0):
                    def function(*args):
                        calls.append(suffix)
                        return result
                    setattr(library, 'km3_ts5009_bench_' + suffix, function)

                for suffix in ('create', 'refresh', 'snapshot_json', 'action', 'close', 'destroy',
                               'last_error', 'validate_linear_motion', 'move_linear', 'stop_linear', 'set_range_mm'):
                    add(suffix)
                for suffix in ('abi_version', 'linear_motion_abi_version', 'range_abi_version'):
                    add(suffix, 1)
                if version is not None:
                    for suffix in ('peer_sample_abi_version', 'refresh_peer_sample'):
                        if suffix not in missing:
                            add(suffix, version if suffix == 'peer_sample_abi_version' else 0)
                error = io.StringIO()
                with patch('lift_bench.unified_app.UnifiedBenchApp', _StartupApp), \
                        patch('lift_bench.ts_discovery.discover_ts5009_details',
                              return_value={n: _status(0x30) for n in (1, 3, 4)}), \
                        patch('ts5009_bench.abi.C.CDLL', return_value=library), \
                        patch('sys.stdin.isatty', return_value=True), \
                        patch('sys.stdout.isatty', return_value=True), contextlib.redirect_stderr(error):
                    code = cli.main(['--models', 'ts5009', '--no-tui', '--config', str(cfg),
                                     '--state-file', str(Path(root) / 'state.json'),
                                     '--ts5009-library', '/fake/libts.so'])
                self.assertEqual(code, 1)
                for text in ('旁台采集扩展', '未创建控制会话', '--ts5009-library', '/fake/libts.so', '更新整套'):
                    self.assertIn(text, error.getvalue())
                self.assertTrue(calls)
                self.assertLessEqual(set(calls), {'abi_version', 'linear_motion_abi_version',
                                                'range_abi_version', 'peer_sample_abi_version'})

    def start(self, config, scan, saved, failure=None):
        created = []

        def factory(settings):
            bench = _Bench(settings, failure)
            created.append((deepcopy(settings), bench))
            return bench

        owner = TsOwner(factory, config, discover=lambda interface: scan,
                        saved=saved, refresh_period=60)
        owner.start()
        self.addCleanup(lambda: owner.close().result(timeout=2))
        return owner, created

    def test_restart_only_uses_saved_geometry_and_new_response(self):
        for ids, states in (((1, 3), (0x10, 0x20)), ((4, 2), (0x20, 0x30))):
            with self.subTest(ids=ids):
                scan = dict(zip(ids, map(_status, states)))
                blank, blanks = self.start(_CONFIG, scan, {})
                blank.ready.result(timeout=2)
                self.assertEqual(blanks, [])
                self.assertEqual(set(blank.published()[0]['discovery']['auto_pending']), set(ids))
                with self.assertRaises(SubmissionRefused):
                    blank.submit('action', (ids[0],), 1).result(timeout=2)

                saved = {node: dict(_GEOMETRY) for node in ids}
                owner, created = self.start(_CONFIG, scan, saved)
                saved[ids[0]]['direction'] = 1
                owner.ready.result(timeout=2)
                rows = created[0][0]['nodes']
                self.assertEqual({r['node_id']: r['direction'] for r in rows}, {n: -1 for n in ids})
                self.assertEqual({r['node_id']: r['motor_state_profile'] for r in rows}, {
                    n: 'pdf_00_10' if raw in (0, 0x10) else 'firmware_20_30'
                    for n, raw in zip(ids, states)})
                self.assertEqual(created[0][1].calls, [('read', n, True) for n in sorted(ids)])
                discovery = owner.published()[0]['discovery']
                self.assertEqual(discovery['auto_activated'], sorted(ids))
                self.assertEqual(discovery['auto_pending'], {})
                self.assertEqual(discovery['unconfigured_responders'], [])
                with self.assertRaisesRegex(SubmissionRefused, '手动使能'):
                    owner.submit('action', (ids[0],), RUN).result(timeout=2)

    def test_pending_and_absent_nodes_excluded_while_explicit_peer_is_read(self):
        row = {'node_id': 3, 'motor_state_profile': 'manual-profile'}
        scan = {1: _status(0x50), 3: _status(0x20), 4: _status(0x10)}
        owner, created = self.start(dict(_CONFIG, nodes=[row, {'node_id': 2}]), scan,
                                    {1: _GEOMETRY, 2: _GEOMETRY})
        owner.ready.result(timeout=2)
        self.assertEqual(created[0][0]['nodes'], [row])
        self.assertEqual(created[0][1].calls, [('read', 3, True)])
        discovery = owner.published()[0]['discovery']
        self.assertEqual(discovery['configured_responders'], [3])
        self.assertEqual(discovery['absent_configured'], [2])
        self.assertEqual(discovery['auto_pending'][1]['reason'], 'unsupported_status')
        self.assertEqual(discovery['auto_pending'][4]['reason'], 'needs_setup')
        self.assertEqual(owner.active_nodes, frozenset((3,)))
        with self.assertRaises(SubmissionRefused):
            owner.submit('action', (3, 4), 1).result(timeout=2)

    def test_initial_refresh_error_does_not_activate(self):
        owner, created = self.start(_CONFIG, {1: _status(0x10)}, {1: _GEOMETRY}, failure=1)
        with self.assertRaisesRegex(RuntimeError, '采集协议不确定'):
            owner.ready.result(timeout=2)
        discovery = owner.published()[0]['discovery']
        self.assertEqual(discovery['auto_activated'], [])
        self.assertEqual(discovery['unconfigured_responders'], [1])
        self.assertEqual(created[0][1].calls, [('read', 1, True)])
        with self.assertRaises(SubmissionRefused):
            owner.submit('action', (1,), 1).result(timeout=2)

    def test_readonly_no_ts_config_loads_existing_setup_without_rewriting(self):
        with tempfile.TemporaryDirectory() as root:
            path = Path(root)
            cfg = path / 'base.json'
            cfg.write_text('{}', encoding='utf-8')
            state_path = path / 'state.json'
            ts_path = ts_state_path(state_path)
            raw = json.dumps({'schema': 1, 'members': {'TS5009': {'4': _GEOMETRY}}})
            ts_path.write_text(raw, encoding='utf-8')
            output = io.StringIO()
            created = []

            def factory(lib, settings, **kw):
                self.assertEqual(lib, '/fake/libts.so')
                self.assertTrue(kw['readonly'])
                self.assertFalse(kw['require_linear_motion'])
                self.assertFalse(kw['require_range'])
                self.assertFalse(kw['require_peer_sampling'])
                created.append(_Bench(settings))
                return created[-1]

            with contextlib.redirect_stdout(output), \
                    patch('lift_bench.ts_discovery.discover_ts5009_details',
                          return_value={4: _status(0x20), 2: _status(0x10)}) as discover, \
                    patch('ts5009_bench.abi.Backend', side_effect=factory):
                code = cli.main(['--models', 'ts5009', '--readonly', '--once', '--json',
                                 '--ts5009-library', '/fake/libts.so', '--config', str(cfg),
                                 '--state-file', str(state_path)])
            self.assertEqual(code, 0)
            discover.assert_called_once_with('can1')
            report = json.loads(output.getvalue())
            self.assertEqual(report['discovery']['auto_activated'], [4])
            self.assertEqual(set(report['discovery']['auto_pending']), {'2'})
            self.assertEqual(created[0].calls, [('read', 4, True), ('close',)])
            self.assertEqual(cfg.read_text(encoding='utf-8'), '{}')
            self.assertEqual(ts_path.read_text(encoding='utf-8'), raw)
            self.assertFalse(state_path.exists())
