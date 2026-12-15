import contextlib
import importlib.util
import io
import ipaddress
import hashlib
import json
from pathlib import Path
import tempfile
import types
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location('g30', ROOT / 'tools/testing/g30_acceptance.py')
g30 = importlib.util.module_from_spec(spec)
spec.loader.exec_module(g30)
CAPTURE = Path(__file__).parent / 'fixtures/ethernet-commands.json'
ROUTES = (Path(__file__).parent / 'fixtures/ethernet-routes.stdout').read_text()
ADDR = '12: eth0: <BROADCAST,MULTICAST,UP,LOWER_UP> mtu 1500 state UP\n    inet 192.168.50.42/24 scope global eth0\n'
DUMP = '''IP Configurations:
 eth0: IP assignment: DHCP
 eth1: IP assignment: STATIC
Network Capabilities:
Tracking interfaces:
 eth0:EthernetNetworkFactory$NetworkInterfaceState{ iface: eth0, linkProperties: {
 InterfaceName: eth0 LinkAddresses: [ 192.168.50.42/24, fe80::1/64 ]
 DnsAddresses: [ ] Routes: [ 192.168.50.0/24 -> 0.0.0.0 eth0 ] }}
 eth1:EthernetNetworkFactory$NetworkInterfaceState{ iface: eth1, linkProperties: {InterfaceName: eth1 LinkAddresses: [ 1.2.3.4/24 ] DnsAddresses: [ 8.8.8.8 ] }}
'''

class EthernetText(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.run = g30.Acceptance.__new__(g30.Acceptance)
        self.run.a = types.SimpleNamespace(ethernet_interface='eth0', pool_network=ipaddress.ip_network('192.168.50.0/24'), board_ip=ipaddress.ip_address('192.168.50.1'), stage='install', serial='mock', expected_model='mock', expected_manufacturer='mock', main_apk=Path('main'), test_apk=Path('test'))
        self.run.root = Path(self.tmp.name)
        self.run.state_path = self.run.root / 'state.json'
        self.run.state = {'serial': 'mock', 'artifacts': {}, 'probe_ok': True, 'install_ok': True}
        self.run.prefix = ['adb', '-s', 'mock']
        self.run.artifacts = {}
        self.run.identity = lambda: None
        self.calls = []

    def stage(self, addr=ADDR, routes=ROUTES, dump=DUMP):
        outputs = iter((addr, routes, dump))
        self.run.command = lambda cmd: (self.calls.append(cmd), next(outputs))[1]
        self.run.ethernet()

    def denied(self, **kwargs):
        with self.assertRaises(g30.Stop) as caught:
            self.stage(**kwargs)
        self.assertEqual(7, caught.exception.code)
        self.assertFalse(self.run.state['ethernet_ok'])

    def test_public_capture_fixture_hashes(self):
        manifest = json.loads((CAPTURE.parent / 'provenance.json').read_text())
        for entry in manifest:
            with self.subTest(fixture=entry['fixture']):
                self.assertEqual(hashlib.sha256((CAPTURE.parent / entry['fixture']).read_bytes()).hexdigest(), entry['sha256'])

    def test_healthy_and_wifi_gateway(self):
        self.stage()
        self.assertEqual(['192.168.50.42'], self.run.state['ethernet_addresses'])
        self.assertEqual([['shell','ip','addr','show','dev','eth0'], ['shell','ip','route','show','table','all'], ['shell','dumpsys','ethernet']], self.calls)

    def test_actual_capture_no_ipv4(self):
        captured = json.loads(CAPTURE.read_text())
        self.denied(addr=captured[3]['stdout'], dump=captured[5]['stdout'])

    def test_reject_unproven_cases(self):
        cases = [
            {'addr': ADDR.replace('inet 192.168.50.42/24', 'inet6 fe80::1/64')},
            {'dump': DUMP.replace('eth0: IP assignment: DHCP', 'eth0: IP assignment: STATIC')},
            {'dump': DUMP.replace('InterfaceName: eth0', 'InterfaceName: eth1')},
            {'addr': ADDR.replace('192.168.50.42', '192.168.51.42')},
            {'addr': ADDR.replace('192.168.50.42', '192.168.50.1')},
            {'dump': DUMP.replace('DnsAddresses: [ ]', 'DnsAddresses: [')},
            {'dump': DUMP.replace('DnsAddresses: [ ]', 'DnsAddresses: [ 8.8.8.8 ]')},
            {'routes': ROUTES + '\ndefault via 192.168.50.1 dev eth0\n'},
            {'addr': ADDR.replace('state UP', 'state DOWN')},
            {'addr': ADDR.replace('192.168.50.42', '192.168.50.43')},
            {'addr': '[{"addr_info": [{}]}]', 'routes': ROUTES},
            {'routes': '{broken json}'},
            {'dump': DUMP.replace('DnsAddresses: [ ]', 'MissingDns: [ ]')},
            {'dump': DUMP.replace('192.168.50.42/24, fe80::1/64 ]', '192.168.50.42/24, 192.168.50.43/24, fe80::1/64 ]', 1)},
            {'addr': ADDR + '    inet 192.168.50.43/24 scope global eth0\n'},
            {'addr': ADDR + '    inet 192.168.51.42/24 scope global eth0\n'},
            {'dump': DUMP.replace('192.168.50.42/24, fe80::1/64 ]', '192.168.50.42/24, 192.168.51.42/24, fe80::1/64 ]', 1)},
            {'dump': DUMP.replace('192.168.50.42/24, fe80::1/64 ]', '192.168.50.42/24, garbage, fe80::1/64 ]', 1)},
            {'routes': ROUTES + '\n0.0.0.0/0 dev eth0\n'},
            {'routes': ROUTES + '\n::/0 dev eth0\n'},
            {'addr': ADDR.replace('/24', '/25')},
            {'dump': DUMP.replace('192.168.50.42/24, fe80::1/64 ]', '192.168.50.42/25, fe80::1/64 ]', 1)},
        ]
        for case in cases:
            with self.subTest(case=case):
                self.denied(**case)

    def test_probe_gate_and_default_plan_no_adb(self):
        self.run.state = {}
        with self.assertRaises(g30.Stop):
            self.stage()
        self.assertEqual([], self.calls)
        with patch.object(g30.subprocess, 'run', side_effect=AssertionError('subprocess called')), contextlib.redirect_stdout(io.StringIO()):
            self.run.plan()
        plan = json.loads((self.run.root / 'dry-run.json').read_text())
        commands = plan['stages']['ethernet_after_TEE']
        self.assertEqual(['ip','addr','show','dev','eth0'], commands[0][-5:])
        self.assertEqual(['ip','route','show','table','all'], commands[1][-5:])
        self.assertEqual('7', next(k for k in plan['stop_codes'] if k == '7'))

if __name__ == '__main__':
    unittest.main(verbosity=2)
