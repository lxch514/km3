"""Offline parser, ownership, timeout and evidence tests; no module/DSO/device use."""
import copy
import importlib.util
import json
from pathlib import Path
import signal
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

sys.dont_write_bytecode = True
HERE = Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location('unified_readonly_remote', HERE / 'unified_readonly_remote.py')
remote = importlib.util.module_from_spec(spec)
spec.loader.exec_module(remote)


def fixture():
    lines, nodes = [], []
    for node in (1, 3):
        samples = {}
        for opcode in sorted(remote.ALLOWED):
            raw = '%02X 01 02 03 04 05 06 07' % opcode
            samples['0x%02X' % opcode] = dict(valid=True, retained_raw_is_current=True,
                                             received_mono_us=150, id=0x140 + node, hex=raw)
            lines.append('(1.123456) can1 RX - - %03X [8] %s' % (0x140 + node, raw))
        nodes.append(dict(node_id=node, samples=samples))
    data = dict(readonly=True, mock=False, interface='can1', bus='can-2', nodes=nodes,
                tx_count=12, rx_count=12,
                exit=dict(readonly_zero_control_writes=True, result=0, bus_close_error=0, nodes=[]))
    return '\n'.join(lines) + '\n', data


class ReadonlyTests(unittest.TestCase):
    def test_rx_only_capture_is_real_evidence_not_fabricated_tx(self):
        text, data = fixture()
        audit = remote.audit_capture(text)
        self.assertTrue(audit['tx_allowed'])
        self.assertEqual(audit['tx_count'], 0)
        self.assertEqual(audit['rx_count'], 12)
        remote.verify_readout(data, 100, 200)
        matches = remote.match_rx_samples(audit, data)
        self.assertEqual(len(matches), 12)
        self.assertTrue(all(r['response_policy'] == 'same ID as request' for r in matches))

    def test_observed_tx_allowlist_duplicate_and_zero_payload_guards(self):
        base, _ = fixture()
        good = '(1.1) can1 TX - - 141 [8] 90 00 00 00 00 00 00 00\n'
        self.assertTrue(remote.audit_capture(base + good)['tx_allowed'])
        for bad in ('81 00 00 00 00 00 00 00', '8C 01 00 00 00 00 00 00',
                    'A4 00 01 00 00 00 00 00', '90 00 00 00 00 00 00', '90 00 00 00 00 00 00 GG'):
            line = '(1.1) can1 TX - - 141 [8] ' + bad + '\n'
            self.assertFalse(remote.audit_capture(base + line)['tx_allowed'])
        self.assertFalse(remote.audit_capture(base + good + good)['tx_allowed'])
        self.assertFalse(remote.audit_capture(base + good.replace('141', '142'))['tx_allowed'])
        self.assertFalse(remote.audit_capture(base + good.replace('[8]', '[7]'))['tx_allowed'])

    def test_sample_capture_mismatch_and_partial_reads_fail_without_retry(self):
        text, data = fixture()
        with self.assertRaises(RuntimeError):
            remote.match_rx_samples(remote.audit_capture(text.replace('8C 01', '8C 02', 1)), data)
        with self.assertRaises(RuntimeError):
            remote.match_rx_samples(remote.audit_capture('\n'.join(text.splitlines()[:-1])), data)
        for key, value in (('tx_count', 13), ('rx_count', 11)):
            bad = dict(data, **{key: value})
            with self.assertRaises(RuntimeError):
                remote.verify_readout(bad, 100, 200)
        bad = copy.deepcopy(data)
        bad['nodes'][0]['samples']['0x9A']['received_mono_us'] = 99
        with self.assertRaises(RuntimeError):
            remote.verify_readout(bad, 100, 200)

    def test_brake_read10_allowed_apply00_release01_rejected(self):
        text, _ = fixture()
        prefix = '(1.1) can1 TX - - 143 [8] '
        self.assertTrue(remote.audit_capture(text + prefix + '8C 10 00 00 00 00 00 00\n')['tx_allowed'])
        for byte1 in ('00', '01'):
            self.assertFalse(remote.audit_capture(text + prefix +
                             '8C ' + byte1 + ' 00 00 00 00 00 00\n')['tx_allowed'])

    def test_listeners_include_any_and_explicit_can1_only(self):
        text = 'device can_id\n can0 0000\n can1 0000\n any 0000\n (any) 0000\n'
        self.assertEqual(len(remote.listener_rows(text)), 3)

    def test_historical_tx_errors90_allowed_only_if_link_state_is_healthy(self):
        rows = [dict(ifname='can1', flags=['UP'], stats64={'tx': {'errors': 90}},
                     linkinfo={'info_data': {'state': 'ERROR-ACTIVE', 'bittiming': {'bitrate': 1000000}}})]
        remote.can1_valid(rows)
        rows[0]['linkinfo']['info_data']['state'] = 'BUS-OFF'
        with self.assertRaises(RuntimeError):
            remote.can1_valid(rows)

    def test_timeout_signals_only_owned_process_group_once(self):
        process = mock.Mock(pid=24680)
        process.wait.side_effect = [subprocess.TimeoutExpired(['fake'], 15),
                                    subprocess.TimeoutExpired(['fake'], 3), -9]
        with mock.patch.object(remote.os, 'killpg') as kill:
            result = remote.finish_group(process)
        self.assertEqual(kill.call_args_list, [mock.call(24680, signal.SIGTERM), mock.call(24680, signal.SIGKILL)])
        self.assertEqual(process.wait.call_args_list, [mock.call(timeout=15), mock.call(timeout=3), mock.call(timeout=3)])
        self.assertTrue(result['timed_out'])
        self.assertTrue(result['kill_sent'])

    def test_successful_owned_child_is_never_signaled(self):
        process = mock.Mock(pid=24680)
        process.wait.return_value = 0
        with mock.patch.object(remote.os, 'killpg') as kill:
            result = remote.finish_group(process)
        kill.assert_not_called()
        self.assertEqual(result, dict(rc=0, timed_out=False, term_sent=False, kill_sent=False))

    def test_proc_inventory_detects_modules_and_mapped_dsos(self):
        with tempfile.TemporaryDirectory() as temp:
            proc = Path(temp)
            for pid, argv, maps in ((1, b'python3\0-m\0lift_bench\0', ''),
                                    (2, b'ordinary\0', '/data/x/libkm3_ts5009_bench.so.1\n'),
                                    (3, b'ordinary\0', ''),
                                    (4, b'km3-lift-can-helper\0', '')):
                path = proc / str(pid)
                path.mkdir()
                (path / 'cmdline').write_bytes(argv)
                (path / 'maps').write_text(maps)
            rows = remote.process_inventory(proc, own_pid=4)
            self.assertEqual(sorted(row['pid'] for row in rows), [1, 2])
            self.assertNotIn('argv', rows[0])

    def test_package_exact_source_config_and_manifest_file_hashes(self):
        with tempfile.TemporaryDirectory() as temp:
            source = 'a' * 40
            root = Path(temp) / ('lift-bench-' + source[:12])
            root.mkdir()
            (root.parent / 'lift-bench').symlink_to(root.name)
            names = ('run.sh', 'tools/lift_bench/ts_owner.py', 'tools/lift_bench/unified_readonly.py',
                     'tools/ts5009_bench/abi.py')
            entries = []
            for name in names:
                path = root / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(b'# offline fixture; never execute\n')
                entries.append(dict(path=name, type='file', size=path.stat().st_size, sha256=remote.sha256(path)))
            (root / 'MANIFEST.json').write_text(json.dumps(dict(source_sha=source, architecture='aarch64',
                                                               ts5009_output_motion_api_version=1, files=entries)))
            (root / 'config.json').write_text('{}')
            with mock.patch.object(remote, 'CONFIG_SHA', remote.sha256(root / 'config.json')):
                self.assertEqual(remote.package(root, source)['source_sha'], source)
                with self.assertRaises(RuntimeError):
                    remote.package(root, 'b' * 40)
                (root / names[-1]).write_bytes(b'tampered')
                with self.assertRaises(RuntimeError):
                    remote.package(root, source)


if __name__ == '__main__':
    unittest.main()
