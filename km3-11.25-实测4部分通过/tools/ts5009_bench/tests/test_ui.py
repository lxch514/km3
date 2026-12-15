import contextlib
import copy
import io
import json
from pathlib import Path
import subprocess
import signal
import sys
import tempfile
import time
import threading
from collections import deque
import unittest
from unittest.mock import patch
from hwtui.tui import _display_width, resolve_size, key_name, curses
from ts5009_bench.app import BenchApp, BINDINGS, DISPATCH, validate_jog
from ts5009_bench.abi import JOG, RETURN_ORIGIN, STOP, BenchError
from ts5009_bench.__main__ import main, preview, read_config


# Frozen display fixture: values are supplied as a C ABI snapshot would supply
# them. Test code does not encode or simulate a motor protocol.
def state():
    row=dict(node_id=1,request_id_hex="0x141",role="未分配（毛刷/刮条待定）",brake="释放",
             samples={command:{"valid":True} for command in ("0x9A","0x9C","0x90","0x92","0x94")},
             temperature_c=25,voltage_v=24.0,bus_current_a=0.0,iq_a=0.0,iq_raw=0,speed_dps=0,
             motor_state_hex="0x00",error_state_hex="0x00",error_labels=[],
             encoder=dict(position=1,raw=0,offset=0),multi_angle_raw=100000,motor_degrees=1000.0,
             output_degrees=27.777777,single_angle_raw=100000,single_motor_degrees=1000.0,
             single_output_degrees=27.777777,reduction_ratio=36,direction=1,
             jog_max_raw=18000,jog_speed_dps=3600,cumulative_max_raw=4608000,
             cumulative_raw=0,session_cumulative_raw=0,origin_raw=100000,return_delta_raw=0,
             field_verified={},configuration=dict(node_id=1,role="unassigned",reduction_ratio=36,direction=1))
    other=copy.deepcopy(row); other.update(node_id=3,request_id_hex="0x143")
    return dict(mock=True,nodes=[row,other],readonly=True,bitrate=1000000)


class FakeBackend:
    instances=[]
    def __init__(self,*args,**kwargs):
        self.value=state(); self.calls=[]; self.closed=False
        self.readonly=kwargs.get("readonly",True)
        self.instances.append(self)
    def snapshot(self): return copy.deepcopy(self.value)
    def refresh(self,node,full=True): self.calls.append(("refresh",node,full))
    def action(self,*args): self.calls.append(("action",)+args)
    def close(self):
        self.calls.append(("close",self.readonly)); self.closed=True
        return 0,dict(exit=dict(readonly_zero_control_writes=self.readonly))


class QueuedScreen:
    def __init__(self, keys=()):
        self.keys=deque(keys)
        self.timeouts=[]
    def getch(self): return self.keys.popleft() if self.keys else -1
    def timeout(self,value): self.timeouts.append(value)


class UiTests(unittest.TestCase):
    def test_width_and_chinese_contents(self):
        for rows,cols in ((24,80),(20,60),(1,1)):
            app=BenchApp(snapshot=state(),rows=rows,cols=cols)
            app.rows,app.cols=rows,cols
            lines=app.build().to_lines()
            self.assertEqual(len(lines),rows)
            self.assertTrue(all(_display_width(line)==cols for line in lines))
            if cols>=60:
                text="\n".join(lines)
                for label in ("0x141","0x143","温度","电压","IQ","motorState","errorState","编码器","电机轴","输出轴","未设限"):
                    self.assertIn(label,text)

    def test_state_label_and_policy_are_native_supplied(self):
        snapshot=state()
        row=snapshot["nodes"][0]
        row.update(motor_state_hex="0x30",motor_state_label="关闭",
                   identical_read_policy_label="拒绝同形应答",rx_origin_policy="模拟来源",
                   configuration={"motor_state_profile":"firmware_20_30","state_profile_evidence":"模拟证据",
                                  "allow_identical_read_responses":False,"rx_origin_evidence":""})
        app=BenchApp(snapshot=snapshot,rows=24,cols=80)
        self.assertIn("motorState:0x30(关闭)","\n".join(app.build().to_lines()))
        app.configuration("c")
        text=""
        for _ in range(5):
            text+="\n".join(app.build().to_lines())
            app.on_key("pgdn",0)
        for expected in ("运行态配置:firmware_20_30","运行态证据:模拟证据","拒绝同形应答","模拟来源"):
            self.assertIn(expected,text)

    def test_zero_size_fallback(self):
        self.assertEqual(resolve_size(0,0,ioctl=lambda:(0,0),env={}),(24,80))
        with patch("hwtui.tui._ioctl_size",return_value=(0,0)),patch.dict("os.environ",{},clear=True):
            app=BenchApp(snapshot=state(),rows=0,cols=0)
            self.assertEqual((app.rows,app.cols),(24,80))

    def test_help_keys_are_real(self):
        app=BenchApp(snapshot=state(),rows=20,cols=60)
        app.rows,app.cols=20,60
        for binding in BINDINGS:
            self.assertTrue(callable(getattr(app,binding.method)))
            for key in binding.keys: self.assertIn(key,DISPATCH)
        app.on_key("?",ord("?")); self.assertTrue(app.help_open)
        text="\n".join(app.build().to_lines())
        for key in ("F1","PgUp/PgDn","Backspace","Enter","0x88","0x81"):
            self.assertIn(key,text)
        app.on_key("f1",getattr(curses,"KEY_F1",265)); self.assertFalse(app.help_open)
        if curses: self.assertEqual(key_name(curses.KEY_F1),"f1")

    def test_help_safety_page_and_input_replacement(self):
        app=BenchApp(snapshot=state(),rows=20,cols=60,interactive=True)
        app.rows,app.cols=20,60
        app.on_key("?",ord("?"))
        text=""
        for _ in range(5):
            text += "\n".join(app.build().to_lines())
            app.on_key("pgdn",0)
        for fact in ("18000raw","4608000raw","65535dps","0x38","0x80","ROM"):
            self.assertIn(fact,text)
        app.on_key("?",ord("?"))
        app.on_key("j",ord("j")); app.on_key("-",ord("-"))
        app.on_key("1",ord("1"))
        self.assertEqual(app.input_text,"-1")

    def test_jog_limits(self):
        row=state()["nodes"][0]
        validate_jog(row,18000,65535)
        for delta,speed in ((18001,3600),(-18001,3600),(1,65536),(1,72000),(1,72001),(1,0)):
            with self.assertRaises(ValueError): validate_jog(row,delta,speed)
        row["session_cumulative_raw"]=4607999
        with self.assertRaises(ValueError): validate_jog(row,2,3600)

    def test_origin_cannot_bypass_limits(self):
        backend=FakeBackend()
        backend.value["nodes"][0]["return_delta_raw"]=18001
        app=BenchApp(backend=backend,snapshot=backend.snapshot(),interactive=True)
        app.origin("0")
        self.assertFalse(any(call[0]=="action" for call in backend.calls))
        backend.value["nodes"][0]["return_delta_raw"]=-3600
        app.state=backend.snapshot(); app.origin("0")
        self.assertEqual(backend.calls[-1],("action",1,RETURN_ORIGIN,-3600,3600,0))

    def test_stop_and_brake_one_confirmation(self):
        backend=FakeBackend()
        app=BenchApp(backend=backend,snapshot=backend.snapshot(),interactive=True)
        app.on_key("b",ord("b")); app.on_key("2",ord("2"))
        self.assertFalse(any(call[0]=="action" for call in backend.calls))
        app.on_key("enter",13)
        self.assertEqual(len([call for call in backend.calls if call[0]=="action"]),1)
        app.stop("s")
        self.assertEqual(backend.calls[-1],("action",1,STOP,0,0,0))
        self.assertFalse(any(call[0]=="refresh" for call in backend.calls))

    def test_esc_during_entry_exits(self):
        app=BenchApp(snapshot=state(),interactive=True)
        app.jog("j")
        self.assertTrue(app.on_key("esc",27))
        self.assertTrue(app.on_key("",3))

    def test_readonly_actions_zero_calls(self):
        backend=FakeBackend()
        app=BenchApp(backend=backend,snapshot=backend.snapshot())
        for key in ("s","b","o","j","0"):
            app.on_key(key,ord(key))
        self.assertFalse(any(call[0]=="action" for call in backend.calls))

    def test_active_refresh_only(self):
        backend=FakeBackend(); backend.value["nodes"][1]["motion_active"]=True
        app=BenchApp(backend=backend,snapshot=backend.snapshot(),interactive=True)
        app.refresh("r")
        self.assertEqual(backend.calls,[("refresh",3,False)])

    def test_stop_cancels_every_pending_action_before_enter(self):
        for starter, choice in (("j", "-3600"), ("b", "2"), ("o", "")):
            with self.subTest(starter=starter):
                backend=FakeBackend()
                app=BenchApp(backend=backend,snapshot=backend.snapshot(),interactive=True)
                app.dispatch_key(starter,ord(starter))
                for char in choice:
                    app.dispatch_key(char,ord(char))
                self.assertIsNotNone(app.pending)
                app.dispatch_key("s",ord("s"))
                self.assertIsNone(app.pending)
                self.assertEqual(app.input_text, "")
                app.dispatch_key("enter",13)
                self.assertEqual(backend.calls,[("action",1,STOP,0,0,0)])

    def test_stop_uses_activity_after_selection_changes(self):
        backend=FakeBackend()
        backend.value["nodes"][0]["motion_active"]=True
        app=BenchApp(backend=backend,snapshot=backend.snapshot(),interactive=True)
        app.dispatch_key("tab",9)
        self.assertEqual(app.row["node_id"],3)
        app.dispatch_key("s",ord("s"))
        self.assertEqual(backend.calls,[("action",1,STOP,0,0,0)])
        self.assertIn("停止请求ID:1",app.message)
        self.assertIn("停止请求ID:1","\n".join(app.build().to_lines()))

    def test_active_node_rejects_all_new_controls_and_stale_pending(self):
        for key in ("j","b","o","0"):
            with self.subTest(key=key):
                backend=FakeBackend(); backend.value["nodes"][0]["motion_active"]=True
                app=BenchApp(backend=backend,snapshot=backend.snapshot(),interactive=True)
                app.dispatch_key("tab",9)
                app.dispatch_key(key,ord(key))
                self.assertIsNone(app.pending)
                self.assertIn("拒绝新控制",app.message)
                app.dispatch_key("enter",13)
                self.assertFalse(backend.calls)
        backend=FakeBackend()
        app=BenchApp(backend=backend,snapshot=backend.snapshot(),interactive=True)
        app.dispatch_key("j",ord("j"))
        backend.value["nodes"][1]["motion_active"]=True
        app.state=backend.snapshot()
        app.dispatch_key("enter",13)
        self.assertFalse(backend.calls)
        self.assertIsNone(app.pending)

    def test_multiple_active_nodes_lock_controls_and_stop_each_even_on_error(self):
        class StopFailure(FakeBackend):
            def action(self,*args):
                super().action(*args)
                if args[0]==1: raise BenchError(2001,"测试停止发送失败")
        backend=StopFailure()
        for row in backend.value["nodes"]: row["motion_active"]=True
        app=BenchApp(backend=backend,snapshot=backend.snapshot(),interactive=True)
        app.poll()
        self.assertTrue(app.control_locked)
        self.assertFalse(backend.calls)
        app.dispatch_key("j",ord("j")); app.dispatch_key("enter",13)
        self.assertFalse(backend.calls)
        app.dispatch_key("s",ord("s"))
        self.assertEqual(backend.calls,[("action",1,STOP,0,0,0),("action",3,STOP,0,0,0)])
        self.assertIn("停止请求ID:1、3",app.message)
        self.assertIn("测试停止发送失败",app.message)

    def test_poll_prioritizes_queued_stop_over_enter_and_refresh(self):
        for starter in ("j","b","o"):
            backend=FakeBackend()
            app=BenchApp(backend=backend,snapshot=backend.snapshot(),interactive=True)
            app.dispatch_key(starter,ord(starter))
            app._input_screen=QueuedScreen([13,ord("s")]); app._running=True
            started=time.monotonic()
            app.poll()
            elapsed=time.monotonic()-started
            self.assertEqual(backend.calls,[("action",1,STOP,0,0,0)])
            self.assertIsNone(app.pending)
            self.assertEqual(app._input_screen.timeouts[-1],app.poll_ms)
            print("queued-stop pending=%s elapsed_s=%.6f refresh_calls=0"%(starter,elapsed))

    def test_getch_enter_dispatch_checks_stop_queued_behind_it(self):
        for starter in ("j","b","o"):
            backend=FakeBackend()
            app=BenchApp(backend=backend,snapshot=backend.snapshot(),interactive=True)
            app.dispatch_key(starter,ord(starter))
            app._input_screen=QueuedScreen([ord("s")]); app._running=True
            self.assertFalse(app.dispatch_key("enter",13))
            self.assertTrue(app._running)
            self.assertIsNone(app.pending)
            self.assertEqual(backend.calls,[("action",1,STOP,0,0,0)])

    def test_queued_quit_does_not_process_later_input_before_shared_loop_ends(self):
        backend=FakeBackend()
        app=BenchApp(backend=backend,snapshot=backend.snapshot(),interactive=True)
        app.dispatch_key("j",ord("j"))
        app._input_screen=QueuedScreen([ord("q")]); app._running=True
        app.poll()
        self.assertFalse(app._running)
        app._input_screen.keys.extend([ord("j"),13])
        self.assertTrue(app.dispatch_key("enter",13))
        self.assertFalse(backend.calls)
        self.assertIsNone(app.pending)

    def test_stop_arriving_during_one_safety_refresh_waits_for_it(self):
        screen=QueuedScreen()
        entered=threading.Event()
        stamps={}
        class SlowRefresh(FakeBackend):
            def refresh(self,node,full=True):
                super().refresh(node,full)
                stamps["refresh_started"]=time.monotonic()
                entered.set()
                # Four delayed reads model the documented synchronous ABI
                # boundary only; no CAN, encoding or protocol implementation.
                for _ in range(4): time.sleep(.04)
                stamps["refresh_returned"]=time.monotonic()
            def action(self,*args):
                stamps["stop_action"]=time.monotonic()
                super().action(*args)
        backend=SlowRefresh(); backend.value["nodes"][0]["motion_active"]=True
        app=BenchApp(backend=backend,snapshot=backend.snapshot(),interactive=True)
        app._input_screen=screen; app._running=True
        def type_stop():
            entered.wait(1)
            time.sleep(.02)
            stamps["stop_queued"]=time.monotonic()
            screen.keys.append(ord("s"))
        typing=threading.Thread(target=type_stop)
        typing.start()
        try:
            app.poll()
            self.assertEqual(backend.calls,[("refresh",1,False)])
            app.poll()
        finally:
            typing.join(timeout=1)
        self.assertFalse(typing.is_alive())
        self.assertEqual(backend.calls,[("refresh",1,False),("action",1,STOP,0,0,0)])
        self.assertGreaterEqual(stamps["stop_action"],stamps["refresh_returned"])
        self.assertGreater(stamps["stop_action"]-stamps["stop_queued"],.10)
        print("in-flight-stop refresh_s=%.6f queue_to_stop_s=%.6f next_refresh_calls=0"%
              (stamps["refresh_returned"]-stamps["refresh_started"],
               stamps["stop_action"]-stamps["stop_queued"]))

    def test_poll_drains_long_key_queue_before_refresh(self):
        backend=FakeBackend(); backend.value["nodes"][0]["motion_active"]=True
        app=BenchApp(backend=backend,snapshot=backend.snapshot(),interactive=True)
        app._input_screen=QueuedScreen([ord("x")]*64+[ord("s")]); app._running=True
        app.poll()
        self.assertFalse(backend.calls)
        app.poll()
        self.assertEqual(backend.calls,[("action",1,STOP,0,0,0)])

    def _input_batch_stop_case(self, path, starter, stop_position):
        backend=FakeBackend()
        app=BenchApp(backend=backend,snapshot=backend.snapshot(),interactive=True)
        app.dispatch_key(starter,ord(starter))
        if starter=="b": app.input_text="2"
        queued=[13]+[ord("x") for _ in range(stop_position-2)]+[ord("s")]
        app._input_screen=QueuedScreen(queued if path=="poll" else queued[1:])
        app._running=True
        if path=="poll": app.poll()
        else: self.assertFalse(app.dispatch_key("enter",13))
        # Before a later batch has been inspected, only STOP may have run.
        self.assertTrue(all(call==("action",1,STOP,0,0,0) for call in backend.calls),
                        (path,starter,stop_position,backend.calls))
        self.assertIsNone(app.pending)
        while app._input_screen.keys:
            app.poll()
        self.assertEqual(backend.calls,[("action",1,STOP,0,0,0)])

    def test_poll_input_batch_boundaries_never_submit_ahead_of_later_stop(self):
        for starter in ("j","b","o"):
            for stop_position in (64,65,66,130):
                with self.subTest(starter=starter,stop_position=stop_position):
                    self._input_batch_stop_case("poll",starter,stop_position)

    def test_getch_input_batch_boundaries_never_submit_ahead_of_later_stop(self):
        for starter in ("j","b","o"):
            for stop_position in (64,65,66,130):
                with self.subTest(starter=starter,stop_position=stop_position):
                    self._input_batch_stop_case("getch",starter,stop_position)

    def test_full_input_batch_without_stop_cancels_pending_before_dispatch(self):
        for path in ("poll","getch"):
            for starter in ("j","b","o"):
                with self.subTest(path=path,starter=starter):
                    backend=FakeBackend()
                    app=BenchApp(backend=backend,snapshot=backend.snapshot(),interactive=True)
                    app.dispatch_key(starter,ord(starter))
                    if starter=="b": app.input_text="2"
                    # poll reads 64 total keys; getch contributes its first key
                    # separately and can then read 64 more. Neither saw -1.
                    app._input_screen=QueuedScreen([13]+[ord("x")]*63 if path=="poll" else [ord("x")]*64)
                    app._running=True
                    if path=="poll": app.poll()
                    else: self.assertFalse(app.dispatch_key("enter",13))
                    self.assertFalse(backend.calls)
                    self.assertIsNone(app.pending)
                    self.assertEqual(app.input_text,"")
                    self.assertIn("输入过多",app.message)

    def test_readonly_return_exit_exception_and_signals_have_zero_actions(self):
        # The compatibility CLI now performs read-only inventory through the
        # shared actor. It never constructs the retired TS-only BenchApp.
        import os
        scenarios = ((None, 0), (RuntimeError("只读异常"), 1), (signal.SIGINT, 130),
                     (signal.SIGTERM, 143), (signal.SIGHUP, 129))
        for issue, expected in scenarios:
            class Inventory(FakeBackend):
                fired = False
                def refresh(self, node, full=True):
                    super().refresh(node, full)
                    if not self.fired and issue is not None:
                        self.fired = True
                        if isinstance(issue, Exception):
                            raise issue
                        os.kill(os.getpid(), issue)
                        time.sleep(.01)
            with tempfile.TemporaryDirectory(dir=Path(__file__).resolve().parent) as root, patch("ts5009_bench.abi.Backend", Inventory), contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
                result = main(["--mock", "--readonly", "--once", "--library", "test.so", "--log-root", root])
            self.assertEqual(result, expected)
            backend = FakeBackend.instances[-1]
            self.assertTrue(backend.closed)
            self.assertFalse(any(call[0] == "action" for call in backend.calls))

    def test_template_keeps_brake_contract_unverified_and_tolerance_explicit(self):
        for node in read_config()["nodes"]:
            self.assertEqual(node["arrival_tolerance_raw"],100)
            self.assertIs(node["brake_ack_contract_verified"],False)
            self.assertEqual(node["brake_ack_evidence"],"")

    def test_default_once_without_library(self):
        def forbidden(*args,**kwargs): self.fail("离线帧创建了后端")
        output=io.StringIO()
        with contextlib.redirect_stdout(output),patch("hwtui.tui._ioctl_size",return_value=(0,0)),patch.dict("os.environ",{},clear=True),patch("ctypes.CDLL",side_effect=forbidden):
            result=main(["--once","--rows","20","--cols","60"])
        self.assertEqual(result,0)
        self.assertEqual(len(output.getvalue().splitlines()),21)
        self.assertIn("未现场核实",output.getvalue())

    def test_readonly_json_exit(self):
        output=io.StringIO()
        with tempfile.TemporaryDirectory(dir=Path(__file__).resolve().parent) as root,contextlib.redirect_stdout(output),patch("ts5009_bench.abi.Backend",FakeBackend):
            result=main(["--mock","--readonly","--once","--json","--library","test.so","--log-root",root])
        self.assertEqual(result,0)
        self.assertTrue(json.loads(output.getvalue())["exit"]["readonly_zero_control_writes"])
        self.assertFalse(any(call[0]=="action" for call in FakeBackend.instances[-1].calls))

    def test_exception_and_sigint_close(self):
        from lift_bench.unified_app import UnifiedBenchApp
        class Throwing(UnifiedBenchApp):
            error = RuntimeError("测试异常")
            def run(self):
                self.poll()
                self.ts_owner.ready.result(timeout=2)
                raise self.error
        for error, code in ((RuntimeError("测试异常"), 1), (KeyboardInterrupt(), 130)):
            Throwing.error = error
            with tempfile.TemporaryDirectory(dir=Path(__file__).resolve().parent) as root, patch("sys.stdin.isatty",return_value=True), patch("sys.stdout.isatty",return_value=True), patch("ts5009_bench.abi.Backend",FakeBackend), patch("lift_bench.unified_app.UnifiedBenchApp",Throwing), contextlib.redirect_stderr(io.StringIO()):
                result = main(["--mock","--interactive","--library","test.so","--log-root",root])
            self.assertEqual(result,code)
            self.assertTrue(FakeBackend.instances[-1].closed)
            self.assertEqual(FakeBackend.instances[-1].calls[-1],("close",False))

    def test_term_hup_handlers_close(self):
        from lift_bench.unified_app import UnifiedBenchApp
        for number in (signal.SIGTERM,signal.SIGHUP):
            class Signalling(UnifiedBenchApp):
                def run(self):
                    self.poll()
                    self.ts_owner.ready.result(timeout=2)
                    signal.getsignal(number)(number,None)
                    self.poll()
                    self._ensure_ts_closed()
                    return 0
            previous = {sig:signal.getsignal(sig) for sig in (signal.SIGINT,signal.SIGTERM,signal.SIGHUP)}
            with tempfile.TemporaryDirectory(dir=Path(__file__).resolve().parent) as root, patch("sys.stdin.isatty",return_value=True), patch("sys.stdout.isatty",return_value=True), patch("ts5009_bench.abi.Backend",FakeBackend), patch("lift_bench.unified_app.UnifiedBenchApp",Signalling), contextlib.redirect_stderr(io.StringIO()):
                result = main(["--mock","--interactive","--library","test.so","--log-root",root])
            self.assertEqual(result,128+number)
            self.assertTrue(FakeBackend.instances[-1].closed)
            self.assertEqual({sig:signal.getsignal(sig) for sig in previous},previous)

    def test_feedback_policy_configuration_pages_use_actual_template(self):
        snapshot = preview(read_config())
        for index in (0, 1):
            app = BenchApp(snapshot=snapshot, rows=20, cols=60)
            app.rows, app.cols = 20, 60
            if index:
                app.on_key("down", 0)
            app.on_key("c", ord("c"))
            text = ""
            for _ in range(6):
                text += "\n".join(app.build().to_lines())
                app.on_key("pgdn", 0)
            for expected in ("稳定速度容差dps:20", "瞬时速度阈值%:200",
                             "持续速度阈值%:120", "持续偏差时限ms:200"):
                self.assertIn(expected, text)

    def test_config_pages(self):
        app=BenchApp(snapshot=state(),rows=20,cols=60)
        app.rows,app.cols=20,60
        app.on_key("c",ord("c"))
        self.assertIn("配置第1/", "\n".join(app.build().to_lines()))
        app.on_key("pgdn",0)
        self.assertIn("配置第2/", "\n".join(app.build().to_lines()))

if __name__=="__main__": unittest.main()
