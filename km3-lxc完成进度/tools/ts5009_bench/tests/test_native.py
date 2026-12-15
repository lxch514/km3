"""Native C++ mock integration. Set KM3_TS5009_TEST_LIBRARY after host build."""
import copy
import os
import unittest
from ts5009_bench.abi import Backend, BenchError, JOG, RETURN_ORIGIN, BRAKE_APPLY, BRAKE_RELEASE
from ts5009_bench.__main__ import read_config
from ts5009_bench.app import BenchApp

LIBRARY=os.environ.get("KM3_TS5009_TEST_LIBRARY")


@unittest.skipUnless(LIBRARY,"需要构建后的C++ mock共享库")
class NativeTests(unittest.TestCase):
    def backend(self,readonly=True,config=None):
        return Backend(LIBRARY,config or read_config(),mock=True,readonly=readonly)

    def test_raw_units_and_readonly_exit(self):
        backend=self.backend()
        try:
            backend.refresh(1)
            state=backend.snapshot()
            row=state["nodes"][0]
            self.assertEqual(row["request_id_hex"],"0x141")
            self.assertEqual(row["multi_angle_raw"],100000)
            self.assertEqual(row["motor_degrees"],1000.0)
            self.assertAlmostEqual(row["output_degrees"],27.77777777777778)
            self.assertEqual(row["samples"]["0x92"]["hex"],"92 A0 86 01 00 00 00 00")
            self.assertEqual(len(row["samples"]),9)
            for parameter in ("0x30","0x33","0x37"):
                self.assertFalse(row["samples"][parameter]["valid"])
                self.assertEqual(row["samples"][parameter]["received_mono_us"],0)
            self.assertEqual(len(state["tx_audit"]["records"]),6)
            self.assertFalse(any(frame["hex"].startswith(("30 ","33 ","37 "))
                                 for frame in state["tx_audit"]["records"]))
            tx=state["tx_count"]
            for action in range(1,7):
                with self.assertRaises(BenchError): backend.action(1,action,3600,3600,1)
            code,closed=backend.close()
            self.assertEqual(code,0)
            self.assertEqual(closed["tx_count"],tx)
            self.assertTrue(closed["exit"]["readonly_zero_control_writes"])
        finally:
            backend.close()

    def test_native_feedback_configuration_roundtrip_and_validation(self):
        defaults = dict(stationary_speed_dps=20, overspeed_instant_percent=200,
                        overspeed_sustained_percent=120, overspeed_sustain_ms=200)
        configured = dict(stationary_speed_dps=0, overspeed_instant_percent=101,
                          overspeed_sustained_percent=100, overspeed_sustain_ms=1)
        config = copy.deepcopy(read_config())
        config["nodes"][1].update(configured)
        backend = self.backend(config=config)
        try:
            first, second = backend.snapshot()["nodes"]
            for row, expected in ((first, defaults), (second, configured)):
                for key, value in expected.items():
                    self.assertEqual(row[key], value)
                    self.assertEqual(row["configuration"][key], value)
        finally:
            backend.close()
        for key, value in (("stationary_speed_dps", 101),
                           ("overspeed_instant_percent", 100),
                           ("overspeed_sustained_percent", 201),
                           ("overspeed_sustain_ms", 0)):
            config = copy.deepcopy(read_config()); config["nodes"][0][key] = value
            with self.subTest(key=key), self.assertRaises(BenchError):
                self.backend(config=config)

    def test_per_node_profile_and_native_labels(self):
        config=copy.deepcopy(read_config())
        node=config["nodes"][1]
        node.update(motor_state_profile="firmware_20_30",state_profile_evidence="mock only",
                    response_policy="verified_same_id",response_evidence="mock only",
                    allow_identical_read_responses=True,rx_origin_evidence="mock transport only")
        backend=self.backend(config=config)
        try:
            backend.refresh(1,False); backend.refresh(3,False)
            first,alternate=backend.snapshot()["nodes"]
            self.assertEqual(first["motor_state_profile"],"pdf_00_10")
            self.assertFalse(first["allow_identical_read_responses"])
            self.assertEqual(alternate["motor_state_hex"],"0x30")
            self.assertEqual(alternate["motor_state_label"],"开启")
            self.assertTrue(alternate["motor_state_known"])
            self.assertTrue(alternate["motor_enabled"])
            self.assertIn("仅模拟",alternate["rx_origin_policy"])
            self.assertEqual(alternate["state_profile_evidence"],"mock only")
        finally:
            backend.close()

    def test_origin_and_independently_confirmed_brake(self):
        backend=self.backend(False)
        try:
            backend.refresh(1); backend.refresh(3)
            backend.action(1,JOG,3600,3600)
            backend.refresh(1,False)
            self.assertTrue(backend.snapshot()["nodes"][0]["motion_active"])
            backend.refresh(1,False)
            row=backend.snapshot()["nodes"][0]
            self.assertFalse(row["motion_active"])
            self.assertEqual(row["return_delta_raw"],-3600)
            backend.action(1,RETURN_ORIGIN,0,3600)
            backend.refresh(1,False); backend.refresh(1,False)
            self.assertEqual(backend.snapshot()["nodes"][0]["multi_angle_raw"],100000)
            backend.action(1,BRAKE_APPLY,confirmation=1)
            row=backend.snapshot()["nodes"][0]
            self.assertFalse(row["brake_tainted"])
            self.assertEqual(row["brake"],"刹住")
            with self.assertRaises(BenchError): backend.action(1,JOG,1,3600)
            backend.action(1,BRAKE_RELEASE,confirmation=1)
            row=backend.snapshot()["nodes"][0]
            self.assertFalse(row["brake_tainted"])
            self.assertEqual(row["brake"],"释放")
            code,closed=backend.close()
            self.assertEqual(code,0)
            self.assertTrue(closed["exit"]["nodes"][0]["brake_restored"])
        finally:
            backend.close()

    def test_manual_controls_through_real_dispatch_and_poll(self):
        backend=self.backend(False)
        try:
            backend.refresh(1); backend.refresh(3)
            app=BenchApp(backend=backend,snapshot=backend.snapshot(),interactive=True)
            def press(name, code=None):
                return app.dispatch_key(name, ord(name) if code is None else code)
            def observe_twice():
                for _ in range(2):
                    app.refresh_due=0
                    app.poll()
            press("o"); press("enter",13)
            self.assertFalse(app.failure,app.message)
            for choice,expected in (("1","刹住"),("2","释放")):
                press("b"); press(choice); press("enter",13)
                self.assertFalse(app.failure,app.message)
                self.assertEqual(app.row["brake"],expected)
                self.assertFalse(app.row["brake_tainted"])
            press("j"); press("enter",13)
            self.assertTrue(app.row["motion_active"])
            press("tab",9)
            self.assertEqual(app.row["node_id"],3)
            press("s")
            self.assertEqual(app.last_stop_targets,"1")
            observe_twice()
            self.assertFalse(app.state["nodes"][0]["motion_active"])
            press("tab",9)
            press("0")
            self.assertFalse(app.failure,app.message)
            observe_twice()
            self.assertFalse(app.row["motion_active"])
            self.assertEqual(app.row["multi_angle_raw"],app.row["origin_raw"])
            self.assertTrue(press("q"))
            self.assertTrue(app.dispatch_key("esc",27))
            code,closed=backend.close()
            self.assertEqual(code,0,closed["exit"])
            for row in closed["exit"]["nodes"]:
                self.assertTrue(row["brake_restored"])
        finally:
            backend.close()

    def test_interactive_timeout_cap_keeps_readonly_long_timeout_available(self):
        config=copy.deepcopy(read_config())
        config["nodes"][0]["reply_timeout_ms"]=201
        with self.assertRaises(BenchError): self.backend(False,config)
        backend=self.backend(True,config)
        try:
            backend.refresh(1,False)
            self.assertEqual(backend.snapshot()["nodes"][0]["configuration"]["reply_timeout_ms"],201)
            code,closed=backend.close()
            self.assertEqual(code,0)
            self.assertTrue(closed["exit"]["readonly_zero_control_writes"])
        finally:
            backend.close()

    def test_all_speed_and_raw_boundaries(self):
        backend=self.backend(False)
        try:
            backend.refresh(1); backend.refresh(3)
            initial=backend.snapshot()["tx_count"]
            for delta,speed in ((18001,3600),(-18001,3600),(1,65536),(1,72000),(1,72001),(1,0)):
                with self.assertRaises(BenchError): backend.action(1,JOG,delta,speed)
            self.assertEqual(backend.snapshot()["tx_count"],initial)
        finally:
            backend.close()

if __name__=="__main__": unittest.main()
