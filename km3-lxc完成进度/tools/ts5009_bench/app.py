"""中文 curses view; C++ owns IO, state, safety and all motor-unit conversion."""
from dataclasses import dataclass
from lift_bench.ts_fields import FIELD_LABELS
import sys
from hwtui.tui import TuiApp, Grid, _display_width, fit, curses, key_name
from .abi import STOP, RUN, BRAKE_APPLY, BRAKE_RELEASE, JOG, RETURN_ORIGIN

JOG_MAX_RAW, TOTAL_MAX_RAW, SPEED_MAX_DPS, A4_MAX_DPS = 18000, 4608000, 72000, 65535


@dataclass(frozen=True)
class Binding:
    keys: tuple
    label: str
    scope: str
    method: str


BINDINGS = (
    Binding(("q", "esc"), "q / Esc 退出并执行当前会话的退出策略", "全局", "quit"),
    Binding(("?", "f1"), "? / F1 显示或收起帮助", "全局", "help"),
    Binding(("up", "down", "tab"), "↑ / ↓ / Tab 选择电机", "当前视图", "select"),
    Binding(("c",), "c 查看配置与逐项现场核实标记", "当前视图", "configuration"),
    Binding(("pgup", "pgdn"), "PgUp/PgDn 翻页查看帮助/配置", "当前视图", "page"),
    Binding(("r",), "r 刷新所选节点（运动时仅活动节点）", "当前视图", "refresh"),
    Binding(("s",), "s 全局停止活动电机；取消未提交输入（0x81）", "全局", "stop"),
    Binding(("b",), "b 输入放/刹，Enter一次确认", "控制", "brake"),
    Binding(("o",), "o 开电机（0x88），Enter一次确认", "控制", "run_motor"),
    Binding(("j",), "j 输入±raw，Enter点动（默认3600）", "控制", "jog"),
    Binding(("0",), "0 回起点，仍受单次与累计限值约束", "控制", "origin"),
    Binding(("enter",), "Enter 提交当前输入/确认", "输入", "accept"),
    Binding(("backspace",), "Backspace 删除输入末尾字符", "输入", "erase"),
)
DISPATCH = {key: binding.method for binding in BINDINGS for key in binding.keys}
SAFETY = (
    "只读会话退出零控制写；交互会话退出先0x81、观察、尝试恢复初始抱闸。",
    "发送不代表物理停止；抱闸写ACK与独立8C10确认一致才解除未知。",
    "运动期间拒绝新控制；s始终取消输入并停止活动节点，等待后续读数。",
    "同步安全刷新不可抢占；停止需等当前C ABI返回，不是可靠急停。",
    "禁止参数写、设零、清错、0x38、0x80及ROM写；未知状态拒绝运动。",
    "单次≤18000raw，累计≤4608000raw；A4速度≤65535dps（总红线72000）。",
)


def validate_jog(row, delta, speed):
    """Second budget guard only. Does not calculate targets, units or protocol."""
    if isinstance(delta, bool) or not isinstance(delta, int):
        raise ValueError("点动必须输入整数raw")
    if abs(delta) > min(JOG_MAX_RAW, row.get("jog_max_raw", JOG_MAX_RAW)):
        raise ValueError("单次点动超过18000raw或配置上限")
    if not isinstance(speed, int) or isinstance(speed, bool) or not 0 < speed <= min(SPEED_MAX_DPS, A4_MAX_DPS):
        raise ValueError("速度超过72000dps或A4字段65535dps上限")
    consumed = row.get("session_cumulative_raw", 0)
    if consumed < 0 or consumed + abs(delta) > TOTAL_MAX_RAW:
        raise ValueError("会话累计超过4608000raw")
    if row.get("cumulative_raw", 0) + abs(delta) > min(TOTAL_MAX_RAW, row.get("cumulative_max_raw", TOTAL_MAX_RAW)):
        raise ValueError("该电机累计预算不足")


def available(row, command, value):
    return value if row.get("samples", {}).get(command, {}).get("valid", False) else "未知"


class BenchApp(TuiApp):
    title = "TS5009-36 毛刷/刮条抬降台架"

    def __init__(self, backend=None, snapshot=None, interactive=False, **kwargs):
        super().__init__(poll_ms=100, **kwargs)
        self.backend = backend
        self.state = snapshot or {"nodes": []}
        self.interactive = interactive
        self.selected = 0
        self.help_open = False
        self.help_page = 0
        self.config_open = False
        self.config_page = 0
        self.pending = None
        self.input_pristine = False
        self.input_text = ""
        self.message = "状态快照，r刷新；配置值，未现场核实"
        self.refresh_due = 0
        self.failure = False
        self.control_locked = False
        self.last_stop_targets = ""
        self._input_screen = None

    @property
    def row(self):
        nodes = self.state.get("nodes", [])
        return nodes[self.selected % len(nodes)] if nodes else None

    def hints(self):
        return ["s停止", "q/Esc退出", "?帮助", "F1帮助", "r刷新", "j点动", "0回起点"]

    def _consume_queued_keys(self, first=None):
        """Read before synchronous IO; never call the ABI from another thread.

        Prioritize s over the other buffered input so Enter cannot submit an
        unfinished command ahead of an already queued stop. If a full batch
        did not reach the queue's end, cancel pending input and discard ordinary
        keys before dispatch: a later batch may still contain s.
        """
        screen = self._input_screen
        if screen is None:
            return False
        keys = [first] if first is not None else []
        full_batch = True
        try:
            screen.timeout(0)
            for _ in range(64):
                key = screen.getch()
                if key == -1:
                    full_batch = False
                    break
                if curses is not None and key == getattr(curses, "KEY_RESIZE", None):
                    self._winch = True
                    continue
                keys.append((key_name(key), key))
        finally:
            screen.timeout(self.poll_ms)
        if any(name in ("q", "esc") or key == 3 for name, key in keys):
            self._cancel_input()
            self._running = False
            return True
        if any(name == "s" for name, _ in keys):
            super().dispatch_key("s", ord("s"))
            return True
        if full_batch:
            # Never submit an Enter while the bounded read has not established
            # that the queue is empty. In particular, s may be key 65 or later.
            self._cancel_input()
            self.message = "输入过多；已取消未提交动作并丢弃本批输入，s仍可停止"
            return True
        for name, key in keys:
            if super().dispatch_key(name, key):
                self._running = False
                return True
        return False

    def dispatch_key(self, name, key):
        # getch at the end of the shared loop may wake on Enter while s is
        # already behind it. Include that first key in the same priority batch;
        # doing this only in poll would leave an Enter-before-s race.
        if self._input_screen is not None:
            if not self._running:
                return True
            self._consume_queued_keys(first=(name, key))
            return not self._running
        return super().dispatch_key(name, key)

    def _active_nodes(self):
        active = [node for node in self.state.get("nodes", []) if node.get("motion_active")]
        if len(active) > 1:
            self.control_locked = self.failure = True
            self.message = "异常：多节点同时活动；仅允许s停止或退出"
        return active

    def poll(self):
        # The shared shell calls poll before getch. Consume queued input here
        # first, while preserving its resize, rendering and finally cleanup.
        if self._input_screen is not None and not self._running:
            return
        if self._consume_queued_keys():
            return
        if self.backend:
            import time
            if time.monotonic() >= self.refresh_due:
                self.refresh_due = time.monotonic() + .5
                active = self._active_nodes()
                # Never stack multiple blocking node refreshes in one turn.
                # Multiple active nodes violate the one-motor contract: only
                # explicit global stop/exit may control them.
                if len(active) == 1:
                    self._refresh(active[0]["node_id"], full=False)
                self.state = self.backend.snapshot()

    def _refresh(self, node, full=True):
        try:
            self.backend.refresh(node, full)
            self.message = "只读盘点完成；发送与收到的原始帧见JSON/日志"
        except Exception as error:
            if getattr(error,"code",None) == 2002:
                self.message = "另一节点运动中；保留缓存，稍后刷新"
            else:
                self.failure = True
                self.message = "刷新失败：%s；运动时C++已执行中止策略" % error
        finally:
            self.state = self.backend.snapshot()

    def _cancel_input(self):
        self.pending = None
        self.input_text = ""
        self.input_pristine = False

    def _control_allowed(self):
        if not self.interactive:
            self.message = "只读模式；控制须显式使用--interactive"
            return False
        active = self._active_nodes()
        if active or self.control_locked:
            self._cancel_input()
            self.message = "运动或停止待确认；拒绝新控制，请按s停止或退出"
            return False
        return True

    def _action(self, action, delta=0, speed=0, confirmation=0):
        if not self.interactive or not self.backend:
            self.message = "只读模式；控制须显式使用--interactive"
            return
        if action != STOP and not self._control_allowed():
            return
        target = self.row
        if target is None:
            self.message = "没有可操作节点"
            return
        try:
            if action in (JOG, RETURN_ORIGIN):
                validate_jog(target, delta, speed)
            self.backend.action(target["node_id"], action, delta, speed, confirmation)
            self.message = "请求已交给C++；发送不代表物理完成"
        except Exception as error:
            self.failure = True
            self.message = "动作未完成：%s" % error
        finally:
            self.state = self.backend.snapshot()

    def on_key(self, name, key):
        # Esc and Ctrl-C always leave through the outer safe-finally boundary,
        # even during numeric entry or a confirmation prompt.
        if name in ("q", "esc") or key == 3:
            return True
        if name == "s":
            self._cancel_input()
            self.stop(name)
            return False
        if name in ("?", "f1"):
            self.help_open = not self.help_open
            self.help_page = 0
            return False
        if self.help_open and name in ("pgup","pgdn"):
            self.page(name)
            return False
        if self.pending:
            if name == "enter":
                self.accept(name)
            elif name in ("backspace",) or key in (8, 127):
                self.input_text = self.input_text[:-1]
            elif key >= 32 and key < 127 and self.pending == "jog":
                if chr(key) in "+-0123456789" and len(self.input_text) < 20:
                    if self.input_pristine:
                        self.input_text = ""
                        self.input_pristine = False
                    self.input_text += chr(key)
            elif self.pending == "brake" and name in ("1", "2"):
                self.input_text = name
            return False
        method = DISPATCH.get(name)
        if method:
            getattr(self, method)(name)
        return False

    def quit(self, _):
        return True

    def help(self, _):
        self.help_open = not self.help_open

    def configuration(self, _):
        self.config_open = not self.config_open
        self.help_open = False
        self.config_page = 0

    def page(self, name):
        if self.help_open:
            self.help_page = max(0,self.help_page + (-1 if name == "pgup" else 1))
        else:
            self.config_page = max(0,self.config_page + (-1 if name == "pgup" else 1))

    def select(self, name):
        count = len(self.state.get("nodes", []))
        if count:
            self.selected = (self.selected + (-1 if name == "up" else 1)) % count

    def refresh(self, _):
        if self.backend and self.row:
            active = self._active_nodes()
            if len(active) > 1:
                return
            target = active[0] if active else self.row
            self._refresh(target["node_id"], full=not bool(active))

    def stop(self, _):
        self._cancel_input()
        if not self.interactive or not self.backend:
            self.message = "只读模式；控制须显式使用--interactive"
            return
        targets = self._active_nodes() or ([self.row] if self.row else [])
        self.last_stop_targets = "、".join(str(row["node_id"]) for row in targets)
        errors = []
        # Send to every actually active node before any new safety reads. A
        # failed stop on one node must not suppress attempts on the other nodes.
        for row in targets:
            try:
                self.backend.action(row["node_id"], STOP, 0, 0, 0)
            except Exception as error:
                self.failure = True
                errors.append("ID%s:%s" % (row["node_id"], error))
        self.state = self.backend.snapshot()
        self.message = ("停止请求ID:%s；%s" % (self.last_stop_targets or "无节点",
                        "；".join(errors) if errors else "等待后续读数确认，发送不代表物理停止"))

    def brake(self, _):
        if not self._control_allowed():
            return
        self.pending, self.input_text = "brake", ""
        self.message = "抱闸：1刹住 / 2释放，Enter一次确认；须写ACK及独立8C10确认一致"

    def run_motor(self, _):
        if not self._control_allowed():
            return
        self.pending, self.input_text = "run", ""
        self.message = "Enter确认开启0x88；本轮禁用0x80，不能恢复原关闭态"

    def jog(self, _):
        if not self._control_allowed():
            return
        self.pending, self.input_text = "jog", "3600"
        self.input_pristine = True
        self.message = "输入±raw，Enter点动；默认3600raw，单位换算仅由C++提供"

    def origin(self, _):
        if not self._control_allowed() or not self.row:
            return
        delta = self.row.get("return_delta_raw")
        if delta is None:
            self.message = "当前位置或起点未知，拒绝回起点"
            return
        self._action(RETURN_ORIGIN, delta, self.row["jog_speed_dps"])

    def accept(self, _):
        pending, text = self.pending, self.input_text
        self._cancel_input()
        if not self._control_allowed():
            return
        if pending == "jog":
            try:
                delta = int(text)
            except ValueError:
                self.message = "raw必须是有符号整数"
                return
            self._action(JOG, delta, self.row["jog_speed_dps"])
        elif pending == "brake":
            if text not in ("1", "2"):
                self.message = "未选择抱闸动作；没有发帧"
            else:
                self._action(BRAKE_APPLY if text == "1" else BRAKE_RELEASE, confirmation=1)
        elif pending == "run":
            self._action(RUN, confirmation=1)

    def erase(self, _):
        self.input_text = self.input_text[:-1]

    def _help_lines(self):
        entries = ["【%s】%s" % (binding.scope, binding.label) for binding in BINDINGS]
        entries.extend("【常驻安全】"+text for text in SAFETY)
        lines = []
        for entry in entries:
            piece = ""
            for char in entry:
                if _display_width(piece+char) > self.cols:
                    lines.append(piece)
                    piece = ""
                piece += char
            if piece: lines.append(piece)
        return lines

    def build(self):
        grid = Grid(self.rows, self.cols, strict=False)
        mode = "交互控制" if self.interactive else "只读"
        mock = "模拟，无实机证据" if self.state.get("mock") else "未打开设备" if not self.backend else "真实总线"
        lines = [self.title, "%s | %s | can-2 / can1" % (mode, mock)]
        for index, row in enumerate([] if self.help_open else self.state.get("nodes", [])):
            lines.append("%s %s %s 抱闸:%s%s" % (
                ">" if index == self.selected else " ", row.get("request_id_hex", "未读取ID"),
                row.get("role", "未分配（毛刷/刮条待定）"), row.get("brake", "未知"),
                " [锁止]" if row.get("isolated") or row.get("brake_tainted") else ""))
        if self.help_open:
            entries = self._help_lines()
            page_size = max(1,self.rows-7)
            pages = max(1,(len(entries)+page_size-1)//page_size)
            self.help_page = min(self.help_page,pages-1)
            lines.append("帮助第%d/%d页 PgUp/PgDn翻页" % (self.help_page+1,pages))
            lines.extend(entries[self.help_page*page_size:(self.help_page+1)*page_size])
        elif self.row and self.config_open:
            row = self.row
            labels = FIELD_LABELS
            config = row.get("configuration",{})
            entries = []
            verified = row.get("field_verified",{})
            for key,label in labels.items():
                value = config.get(key)
                value = "未设限" if value is None and key.startswith("soft_") else value
                entries.append("%s:%s [%s]" % (label,value,"已登记现场核实" if verified.get(key,False) else "配置值，未现场核实"))
            entries.append("接收策略:%s" % row.get("identical_read_policy_label","未知"))
            entries.append("传输来源:%s" % row.get("rx_origin_policy","未知"))
            entries.append("位速率:%s [%s]" % (self.state.get("bitrate"),self.state.get("bitrate_source","配置值，未现场核实")))
            page_size = max(1,self.rows-9)
            pages = max(1,(len(entries)+page_size-1)//page_size)
            self.config_page = min(self.config_page,pages-1)
            lines.append("配置第%d/%d页：PgUp/PgDn翻页 c返回" % (self.config_page+1,pages))
            lines.extend(entries[self.config_page*page_size:(self.config_page+1)*page_size])
        elif self.row:
            row = self.row
            val = lambda cmd, key: available(row, cmd, row.get(key, "未知"))
            lines.extend([
                "温度:%s℃ 电压:%sV 母线电流:%sA" % (val("0x9A", "temperature_c"), val("0x9A", "voltage_v"), val("0x9A", "bus_current_a")),
                "IQ:%sA(raw:%s) 速度:%sdps" % (val("0x9C", "iq_a"), val("0x9C", "iq_raw"), val("0x9C", "speed_dps")),
                "motorState:%s(%s) errorState:%s" % (val("0x9A", "motor_state_hex"), val("0x9A", "motor_state_label"), val("0x9A", "error_state_hex")),
                "错误位:%s" % ("、".join(row.get("error_labels", [])) or "无已知错误位（以有效样本为准）"),
                "编码器0x90:%s" % available(row,"0x90", str(row.get("encoder",{}))),
                "多圈0x92:%sraw" % val("0x92", "multi_angle_raw"),
                "电机轴:%s° 输出轴:%s°" % (val("0x92", "motor_degrees"),val("0x92", "output_degrees")),
                "单圈0x94:%sraw 电机:%s° 输出:%s°" % (val("0x94","single_angle_raw"),val("0x94","single_motor_degrees"),val("0x94","single_output_degrees")),
                "减速比:%s 方向:%s（%s）" % (row.get("reduction_ratio","未知"), row.get("direction","未知"), "配置值，未现场核实" if not (row.get("ratio_field_verified") and row.get("direction_field_verified")) else "已登记现场核实"),
                "软件限位:%s / %s" % ("未设限" if row.get("soft_min_raw") is None else row["soft_min_raw"], "未设限" if row.get("soft_max_raw") is None else row["soft_max_raw"]),
                "预算:%sraw/%sraw 起点:%s" % (row.get("session_cumulative_raw",0),TOTAL_MAX_RAW,row.get("origin_raw","未知")),
                "活动:%s 到位容差:%sraw 停止请求ID:%s" % ("是/停止待确认" if row.get("motion_active") else "否", row.get("arrival_tolerance_raw", "未知"), self.last_stop_targets or "无"),
                "中止:%s 停止已发:%s 停止错误:%s" % (row.get("abort_reason",0), row.get("abort_stop_sent",False),row.get("abort_stop_error",0)),
            ])
        else:
            lines.extend(["离线预览：未打开库、未创建CAN会话", "角色/方向/减速比：配置值，未现场核实", "软件限位：未设限"])
        # Reserve final four lines for input/message and permanent safety context.
        content_height = max(0,self.rows-4)
        for index, text in enumerate(lines[:content_height]):
            grid.put(index,0,fit(text,self.cols))
        status = ("输入:%s  %s" % (self.input_text,self.message)) if self.pending else self.message
        tail = [status, "s停止 q/Esc退出 r刷新 j点动 0回起点 ?/F1帮助", SAFETY[1], "只读退出零控制写；交互退出停止、观察并尝试恢复初始抱闸"]
        for offset,text in enumerate(tail):
            grid.put(self.rows-4+offset,0,fit(text,self.cols))
        # Explicitly use the shared terminal-width oracle; no local width copy.
        assert all(_display_width(line) == self.cols for line in grid.to_lines())
        return grid

    def _emit_plain(self, grid):
        for line in grid.to_lines():
            print(line.rstrip())

    def _main(self, stdscr):
        self._input_screen = stdscr
        try:
            return super()._main(stdscr)
        finally:
            self._input_screen = None

    def run(self):
        if not self._curses_usable():
            self._emit_plain(self.build())
            return 0
        return curses.wrapper(self._main)
