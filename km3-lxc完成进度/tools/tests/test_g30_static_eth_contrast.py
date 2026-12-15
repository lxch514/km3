"""全部使用内存 ADB stub；不调用设备、socket、SSH 或 Android SDK。"""
import contextlib
import copy
import importlib.util
import io
import json
import os
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest.mock import patch

SOURCE = Path(__file__).resolve().parents[1] / "testing/g30_static_eth_contrast.py"
spec = importlib.util.spec_from_file_location("g30_static", SOURCE)
g = importlib.util.module_from_spec(spec)
spec.loader.exec_module(g)


def fixture():
    return {"adb": "/offline/adb", "serial": "mock-g30", "interface": "eth0",
            "static_cidr": "192.168.10.2/24", "board_cidr": "192.168.10.1/24",
            "dhcp_start": "192.168.10.20", "dhcp_end": "192.168.10.80",
            "identity": dict(zip(g.IDENTITY, ["G30", "mock-vendor", "34", "arm64-v8a", "mock/full/build"])),
            "shell_uid": 2000, "policy_uid": 10140, "policy_sha256": "4" * 64,
            "apks": {p: {"sha256": str(i) * 64, "version_code": "1", "version_name": "test.1",
                         "path": "/system/app/mock" + str(i) + "/base.apk"}
                     for i, p in enumerate((g.SERVICE, g.APP, g.TEST), 1)},
            "properties": {k: "0" if k == g.BASE + "link_mode" else "" for k in g.PROPS},
            "management": {"wlan0": {"addresses": ["192.168.0.199/24"],
                                     "routes": ["192.168.0.0/24 dev wlan0 proto kernel", "default via 192.168.0.1 dev wlan0"]},
                           "ar_net0": {"addresses": ["192.168.144.10/24"],
                                       "routes": ["192.168.144.0/24 dev ar_net0 proto kernel"]}}}


class Device:
    def __init__(self, config):
        self.c = copy.deepcopy(config)
        self.props = dict(config["properties"])
        self.calls = []
        self.writes = []
        self.broadcasts = 0
        self.static = False
        self.fail_write = None
        self.fail_broadcast = False
        self.foreign = False
        self.agent = True
        self.tether = "empty"
        self.identity_drift = False
        self.apk_drift = False
        self.readback_fail = False
        self.write_fault = None
        self.broadcast_faults = {}
        self.delayed = []

    def __call__(self, argv, **kwargs):
        self.assert_bounds(argv)
        args = argv[7:]
        self.calls.append(args)
        rc, out = 0, ""
        if args == ["get-state"]:
            out = "device\n"
        elif args == ["shell", "id", "-u"]:
            out = "2000\n"
        elif args[:2] == ["shell", "getprop"]:
            key = args[2]
            if self.readback_fail and key == g.ADDRESS and self.writes:
                self.readback_fail = False
                raise subprocess.TimeoutExpired(argv, 10)
            out = self.c["identity"].get(key, self.props.get(key, "")) + "\n"
            if self.identity_drift and key == g.IDENTITY[0]:
                out = "other\n"
        elif args[:3] == ["shell", "pm", "path"]:
            out = "package:" + self.c["apks"][args[3]]["path"] + "\n"
        elif args[:2] == ["shell", "sha256sum"]:
            values = next(x for x in self.c["apks"].values() if x["path"] == args[2])
            out = ("f" * 64 if self.apk_drift else values["sha256"]) + "  " + args[2] + "\n"
        elif args[:3] == ["shell", "dumpsys", "package"]:
            out = "versionCode=1 minSdk=32\n versionName=test.1\n"
        elif args[:4] == ["shell", "run-as", g.APP, "stat"]:
            out = "10140:600:regular file\n"
        elif args[:4] == ["shell", "run-as", g.APP, "sha256sum"]:
            out = self.c["policy_sha256"] + "  " + g.POLICY + "\n"
        elif args == ["shell", "dumpsys", "ethernet"]:
            out = "IP Configurations:\n eth0: IP assignment: " + ("STATIC" if self.static else "DHCP")
            out += "\nNetwork Capabilities:\nTracking interfaces:\n"
            v4 = "192.168.10.2/24, " if self.static and self.agent else ""
            out += " eth0:EthernetNetworkFactory$NetworkInterfaceState{ iface: eth0, linkProperties: {InterfaceName: eth0 LinkAddresses: [ " + v4 + "fe80::1/64 ] DnsAddresses: [ ] Routes: [ fe80::/64 -> :: eth0 ] }}\n"
            out += "Interface used for tethering: eth0\nTethering interface mode: 1\n"
            if self.tether != "missing":
                out += "Tethered interface requests: " + ("1" if self.tether == "active" else "0") + "\n"
        elif args[:4] == ["shell", "ip", "addr", "show"]:
            interface = args[-1]
            out = "10: " + interface + ": <UP,LOWER_UP> mtu 1500 state UP\n"
            if interface == "eth0":
                out += "    inet6 fe80::1/64 scope link\n"
                if self.static and self.agent:
                    out += "    inet 192.168.10.2/24 scope global eth0\n"
            else:
                out += "    inet " + self.c["management"][interface]["addresses"][0] + " scope global " + interface + "\n"
        elif args == ["shell", "ip", "route", "show", "table", "all"]:
            out = "\n".join(r for item in self.c["management"].values() for r in item["routes"]) + "\n"
            if self.static and self.agent:
                out += "192.168.10.0/24 dev eth0 proto kernel\n"
        elif args[:2] == ["shell", "setprop"]:
            key, value = args[2:]
            value = "" if value == "''" else value
            self.writes.append((key, value))
            if self.write_fault is not None and self.write_fault[:2] == (key, value):
                kind = self.write_fault[2]
                self.write_fault = None
                self.delayed.append(lambda: self.props.__setitem__(key, value))
                if kind == "timeout":
                    raise subprocess.TimeoutExpired(argv, 10)
                if kind == "os_error":
                    raise OSError("transport completion unknown")
                return subprocess.CompletedProcess(argv, 1, "", "transport lost")
            if self.fail_write == (key, value):
                rc, out = 1, ""
            else:
                self.props[key] = value
        elif args == ["shell", "am", "broadcast", "-p", g.SERVICE, "-a", g.ACTION]:
            self.broadcasts += 1
            if self.broadcasts in self.broadcast_faults:
                kind = self.broadcast_faults[self.broadcasts]
                def delayed_broadcast():
                    self.static = self.props[g.OPEN] == "1"
                self.delayed.append(delayed_broadcast)
                if kind == "timeout":
                    raise subprocess.TimeoutExpired(argv, 10)
                raise OSError("broadcast transport completion unknown")
            if self.fail_broadcast and self.broadcasts == 1:
                rc = 1
            else:
                self.static = self.props[g.OPEN] == "1"
            out = "Broadcast completed: result=0\n"
        else:
            raise AssertionError("unexpected argv: " + repr(args))
        return subprocess.CompletedProcess(argv, rc, out, "denied" if rc else "")

    @staticmethod
    def assert_bounds(argv):
        assert argv[:7] == ["/offline/adb", "-H", "127.0.0.1", "-P", "5037", "-s", "mock-g30"]
        assert "connectivity" not in argv and "tethering" not in argv and "connect" not in argv and "root" not in argv


class ContrastTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        self.c = fixture()
        self.device = Device(self.c)

    def tool(self, name="run"):
        return g.Contrast(self.c, self.root / name, self.device, listener=lambda: None)

    def execute(self, observe=None, rollback_guard=None):
        self.run = self.tool()
        if observe is not None and rollback_guard is None:
            rollback_guard = lambda: True
        return self.run.run_contrast(True, g.digest(self.run.plan), observe, rollback_guard)

    def test_default_dryrun_no_process_listener_or_socket(self):
        config = self.root / "input.json"
        config.write_text(json.dumps(self.c))
        with patch.object(g.subprocess, "run", side_effect=AssertionError("process")), \
                patch.object(g, "existing_listener", side_effect=AssertionError("listener")), \
                patch("socket.socket", side_effect=AssertionError("socket")), contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(0, g.main(["--config", str(config), "--output", str(self.root / "dry")]))
        self.assertEqual([], self.device.calls)
        self.assertEqual(0o700, (self.root / "dry").stat().st_mode & 0o777)
        self.assertEqual(0o600, (self.root / "dry/plan.json").stat().st_mode & 0o777)

    def test_invalid_network_and_unsafe_baselines(self):
        for field, value in [("static_cidr", "192.168.10.20/24"), ("static_cidr", "192.168.10.1/24"),
                             ("static_cidr", "192.168.10.0/24"), ("static_cidr", "192.168.10.255/24"),
                             ("static_cidr", "192.168.11.2/24"), ("static_cidr", "192.168.10.2/25"),
                             ("static_cidr", "::1/24"), ("interface", "eth1")]:
            with self.subTest(field=field, value=value):
                config = copy.deepcopy(self.c)
                config[field] = value
                with self.assertRaises(g.Stop):
                    g.validate(config)
        for key in (g.ADDRESS, g.BASE + "is_eth_static_gateway", g.BASE + "is_eth_static_netmask"):
            config = copy.deepcopy(self.c)
            config["properties"][key] = "192.168.10.9"
            with self.assertRaises(g.Stop):
                g.validate(config)

    def test_missing_approval_or_hash_never_touches_adb(self):
        tool = self.tool()
        for approved, sha in [(False, g.digest(tool.plan)), (True, "0" * 64)]:
            with self.assertRaises(g.Stop):
                tool.run_contrast(approved, sha)
        self.assertEqual([], self.device.calls)

    def test_identity_and_apk_drift_stop_before_write(self):
        for drift in ("identity_drift", "apk_drift"):
            with self.subTest(drift=drift):
                self.device = Device(self.c)
                setattr(self.device, drift, True)
                tool = self.tool(drift)
                result = tool.run_contrast(True, g.digest(tool.plan))
                self.assertEqual("STOPPED", result["result"])
                self.assertEqual([], self.device.writes)
                # Every case gets a separate local attempt root; do not remove consumed markers.
                self.root = self.root / (drift + "-next")
                self.root.mkdir()

    def test_unexpected_live_property_prevents_overwrite(self):
        self.device.props[g.BASE + "is_eth_static_dns1"] = "8.8.8.8"
        self.assertEqual("STOPPED", self.execute()["result"])
        self.assertEqual([], self.device.writes)

    def test_missing_or_active_sharing_evidence_stops(self):
        for state in ("missing", "active"):
            self.device = Device(self.c)
            self.device.tether = state
            tool = self.tool(state)
            self.assertEqual("STOPPED", tool.run_contrast(True, g.digest(tool.plan))["result"])
            self.assertEqual([], self.device.writes)
            self.root = self.root / (state + "-next")
            self.root.mkdir()

    def test_write_readback_broadcast_restore_order_and_private_receipts(self):
        result = self.execute()
        self.assertEqual("RESTORED_VISIBLE_VALUES", result["rollback"])
        self.assertEqual("READY", result["address_ready"])
        self.assertEqual([(g.ADDRESS, "192.168.10.2"), (g.OPEN, "1"), (g.OPEN, ""), (g.ADDRESS, "")], self.device.writes)
        self.assertEqual(2, self.device.broadcasts)
        self.assertEqual(self.c["properties"], self.device.props)
        for file in (self.root / "run").iterdir():
            self.assertEqual(0o600, file.stat().st_mode & 0o777)
        calls = self.device.calls
        for index, cmd in enumerate(calls):
            if cmd[:2] == ["shell", "setprop"]:
                self.assertEqual(["shell", "getprop", cmd[2]], calls[index + 1])

    def test_first_denied_unchanged_has_no_rollback_write_or_broadcast(self):
        self.device.fail_write = (g.ADDRESS, "192.168.10.2")
        result = self.execute()
        self.assertEqual("STOPPED", result["result"])
        self.assertEqual([(g.ADDRESS, "192.168.10.2")], self.device.writes)
        self.assertEqual(0, self.device.broadcasts)
        self.assertEqual(self.c["properties"], self.device.props)
        self.assertEqual("PARTIAL", result["rollback"])
        self.assertEqual("nonzero_exit", result["mutation_completion_unknown"][0]["failure_kind"])

    def test_second_denied_restores_address_and_best_effort_broadcast_but_is_partial(self):
        self.device.fail_write = (g.OPEN, "1")
        result = self.execute()
        self.assertEqual("PARTIAL", result["rollback"])
        self.assertEqual([(g.ADDRESS, "192.168.10.2"), (g.OPEN, "1"), (g.ADDRESS, "")], self.device.writes)
        self.assertEqual(1, self.device.broadcasts)

    def test_failed_broadcast_still_restores_both_and_rebroadcasts_once(self):
        self.device.fail_broadcast = True
        result = self.execute()
        self.assertEqual("STOPPED", result["result"])
        self.assertEqual("PARTIAL", result["rollback"])
        self.assertEqual(2, self.device.broadcasts)

    def test_absent_agent_is_unproven_and_observer_still_runs(self):
        self.device.agent = False
        observed = []
        result = self.execute(lambda tool, proof: observed.append(proof["address_ready"]))
        self.assertEqual(["UNPROVEN"], observed)
        self.assertEqual("STATIC", result["configuration"])
        self.assertEqual("RESTORED_VISIBLE_VALUES", result["rollback"])

    def test_observer_exception_still_restores(self):
        def observe(tool, proof):
            raise RuntimeError("offline observer failure")
        result = self.execute(observe)
        self.assertEqual("STOPPED", result["result"])
        self.assertEqual("RESTORED_VISIBLE_VALUES", result["rollback"])

    def test_foreign_concurrent_value_is_partial_and_not_clobbered(self):
        def observe(tool, proof):
            self.device.props[g.ADDRESS] = "192.168.10.9"
        result = self.execute(observe)
        self.assertEqual("PARTIAL", result["rollback"])
        self.assertEqual("192.168.10.9", self.device.props[g.ADDRESS])
        self.assertEqual(2, len(self.device.writes))
        self.assertEqual(1, self.device.broadcasts)

    def test_restore_denied_is_partial_preserves_errors_and_stops(self):
        self.device.fail_write = (g.OPEN, "")
        result = self.execute(lambda tool, proof: (_ for _ in ()).throw(RuntimeError("observer failed")))
        self.assertEqual("PARTIAL", result["rollback"])
        self.assertEqual(3, len(result["errors"]))
        self.assertEqual("192.168.10.2", self.device.props[g.ADDRESS])
        self.assertEqual(1, self.device.broadcasts)

    def test_timedout_read_only_readback_is_reconciled_and_restored(self):
        self.device.readback_fail = True
        result = self.execute()
        self.assertEqual("STOPPED", result["result"])
        self.assertEqual("RESTORED_VISIBLE_VALUES", result["rollback"])
        self.assertEqual(self.c["properties"], self.device.props)
        self.assertEqual([], result["mutation_completion_unknown"])

    def test_observer_without_release_guard_stops_before_adb(self):
        tool = self.tool()
        with self.assertRaises(g.Stop):
            tool.run_contrast(True, g.digest(tool.plan), observe=lambda *_: None)
        self.assertEqual([], self.device.calls)

    def test_unreleased_request_blocks_all_network_rollback_mutations(self):
        def observe(tool, proof):
            raise RuntimeError("request cleanup unproven")
        result = self.execute(observe, rollback_guard=lambda: False)
        self.assertEqual("PARTIAL", result["rollback"])
        self.assertEqual("OWN_REQUEST_RELEASE_UNPROVEN", result["rollback_blocked"])
        self.assertEqual([(g.ADDRESS, "192.168.10.2"), (g.OPEN, "1")], self.device.writes)
        self.assertEqual(1, self.device.broadcasts)
        self.assertEqual("1", result["recovery"]["last_confirmed_visible_values"][g.OPEN])
        self.assertEqual("192.168.10.2", result["recovery"]["last_confirmed_visible_values"][g.ADDRESS])
        self.assertFalse(result["recovery"]["automatic_retry_permitted"])

    def test_release_guard_exception_is_fail_closed(self):
        def gate():
            raise RuntimeError("gate unavailable")
        result = self.execute(lambda *_: None, rollback_guard=gate)
        self.assertEqual("PARTIAL", result["rollback"])
        self.assertEqual(2, len(self.device.writes)); self.assertEqual(1, self.device.broadcasts)

    def test_delayed_setprop_cannot_be_cleared_by_current_original_readback(self):
        for key, value, kind in [(g.ADDRESS, "192.168.10.2", "timeout"),
                                 (g.OPEN, "1", "timeout"),
                                 (g.ADDRESS, "192.168.10.2", "os_error"),
                                 (g.ADDRESS, "192.168.10.2", "nonzero_exit")]:
            with self.subTest(key=key, kind=kind):
                self.device = Device(self.c); self.device.write_fault = (key, value, kind)
                result = self.execute()
                self.assertEqual(self.c["properties"], self.device.props)
                self.assertEqual("PARTIAL", result["rollback"])
                self.assertEqual(kind, result["mutation_completion_unknown"][0]["failure_kind"])
                receipt = next(x for x in self.run.receipts if x['mutating'] and x['remote_completion']=='UNKNOWN')
                self.assertEqual(kind, receipt['failure_kind'])
                self.assertEqual(1, len(self.device.delayed))
                self.device.delayed[0]()
                self.assertEqual(value, self.device.props[key])
                self.root = self.root / (key.rsplit('.', 1)[-1] + '-' + kind + '-next'); self.root.mkdir()

    def test_apply_and_restore_broadcast_timeout_remain_partial_after_matching_values(self):
        for number in (1, 2):
            with self.subTest(number=number):
                self.device = Device(self.c); self.device.broadcast_faults[number] = "timeout"
                result = self.execute()
                self.assertEqual(self.c["properties"], self.device.props)
                self.assertEqual("PARTIAL", result["rollback"])
                self.assertEqual("timeout", result["mutation_completion_unknown"][0]["failure_kind"])
                self.assertEqual(2, self.device.broadcasts)
                self.assertEqual(1, len(self.device.delayed)); self.device.delayed[0]()
                self.assertEqual("PARTIAL", result["rollback"])
                self.root = self.root / ('broadcast-' + str(number) + '-next'); self.root.mkdir()

    def test_once_marker_rejects_new_output_without_device_call(self):
        self.execute()
        count = len(self.device.calls)
        second = self.tool("second")
        with self.assertRaises(g.Stop):
            second.run_contrast(True, g.digest(second.plan))
        self.assertEqual(count, len(self.device.calls))

    def test_exact_scope_static_parser_and_no_gateway(self):
        self.device.static = True
        tool = self.tool()
        snapshot = tool.snapshot()
        self.assertEqual("READY", g.static_state(snapshot, self.c["static_cidr"])["address_ready"])
        snapshot["ethernet"] = snapshot["ethernet"].replace("InterfaceName: eth0", "InterfaceName: eth1")
        self.assertEqual("UNPROVEN", g.static_state(snapshot, self.c["static_cidr"])["address_ready"])
        snapshot["eth_routes"].append("default via 192.168.10.1 dev eth0")
        with self.assertRaises(g.Stop):
            g.static_state(snapshot, self.c["static_cidr"])

    def test_actual_saved_idle_ethernet_format(self):
        capture = Path(__file__).parent / "fixtures/ethernet-commands.json"
        dumps = [item["stdout"] for item in json.loads(capture.read_text())
                 if "Tethered interface requests:" in item.get("stdout", "")]
        self.assertEqual(1, len(dumps))
        g.no_sharing(dumps[0])
        self.assertEqual("DHCP", g.assignment(dumps[0]))
        with self.assertRaises(g.Stop):
            g.no_sharing(dumps[0].replace("Tethering interface mode: 1", "Tethering interface mode: 2"))


if __name__ == "__main__":
    unittest.main(verbosity=2)
