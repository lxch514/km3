from __future__ import annotations
import argparse
import datetime
import hashlib
import json
import os
import sys
from pathlib import Path
import time
from .abi import ABI_VERSION, Backend, Discovery, load_config, ENABLE, REVIEW_REL, DISABLE
from .app import BenchApp
from .errors import ChineseParser, exception_text, exception_diagnostic

_diagnostic_directory = None
_session_logger = None


def release_identity(module_dir):
    """Read only the exact frozen package manifest; a worktree has no claimed HEAD."""
    result = dict(source_sha="unknown", manifest_sha256="unknown")
    try:
        raw = (Path(module_dir).parents[1] / "MANIFEST.json").read_bytes()
        result["manifest_sha256"] = hashlib.sha256(raw).hexdigest()
        manifest = json.loads(raw)
        source = manifest.get("source_sha") if isinstance(manifest, dict) else None
        if isinstance(source, str) and len(source) in (40, 64) and all(c in "0123456789abcdefABCDEF" for c in source):
            result["source_sha"] = source
    except (OSError, ValueError, UnicodeError):
        pass
    return result


def demo(backend):
    """离线演示也通过相同 C++ C ABI；无协议模拟捷径。"""
    def wait(predicate, message, timeout=3):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            if predicate():
                return
            time.sleep(.005)
        raise RuntimeError(message)

    wait(lambda: all(backend.snapshot(i).fresh for i in (0, 1)), "反馈未就绪")
    for axis in (0, 1):
        assert backend.request(axis, ENABLE) == 0
    wait(lambda: all(backend.snapshot(i).enabled for i in (0, 1)), "使能失败")
    for axis in (0, 1):
        assert backend.request(axis, REVIEW_REL, 2 if axis == 0 else 10, 1) == 0
    wait(lambda: all(backend.snapshot(i).review_ready for i in (0, 1)), "双轴审阅失败")
    assert backend.both() == 0
    wait(lambda: backend.snapshot(0).moving and backend.native_position(1).target_sent,
         "两轴执行未启动")
    print("模拟：两轴执行已启动（B原生目标已发出）")
    time.sleep(.2)
    backend.stop_all()
    wait(lambda: all(not backend.snapshot(i).moving for i in (0, 1)), "全停失败")
    print("模拟：两轴已停止，P65 继续保持")
    assert backend.request(1, DISABLE, confirmations=2) == 0
    wait(lambda: not backend.snapshot(1).enabled, "P65 失能失败")
    deadline = time.monotonic() + 3
    while backend.close() and time.monotonic() < deadline:
        time.sleep(.01)
    if backend.close():
        raise RuntimeError("安全退出未完成")
    backend.destroy()
    print("模拟：安全退出")


def _main(argv=None):
    class ChineseHelp(argparse.HelpFormatter):
        def _format_usage(self, usage, actions, groups, prefix):
            return super()._format_usage(usage, actions, groups, "用法：")
    parser = ChineseParser(description="统一电机台架（PMMP / P65MAX-S / TS5009）", add_help=False, formatter_class=ChineseHelp)
    parser._optionals.title = "选项"
    parser.add_argument("--mock-discovery", choices=("single", "empty", "multiple", "silent", "abort"), default="single", help="模拟发现情景；仅 --mock 生效")
    parser.add_argument("--no-tui", action="store_true", help="线性中文交互（需可交互输入）；非 TTY 仅只读摘要")
    parser.add_argument("--mock", action="store_true", help="模拟模式，不访问 USB、socket 或真实 CAN")
    parser.add_argument("--debug", action="store_true", help="B手动调试；关闭B软件限位和主机扭矩上限，k编辑Kp,Kd")
    parser.add_argument("--multi", action="store_true", help="统一多机界面兼容别名（现在为默认）")
    parser.add_argument("--legacy-dual", action="store_true", help="显式启用旧双轴回归入口")
    parser.add_argument("--models", default="a,b,ts5009", help="本次型号：a,b,ts5009 的逗号列表")
    parser.add_argument("--ts5009-library", default=os.environ.get("KM3_TS5009_BENCH_LIBRARY"), help="TS5009 独立共享库；默认与 A/B 库相邻")
    parser.add_argument("--readonly", action="store_true", help="真实TS5009只读；须 --models ts5009，退出零控制写")
    parser.add_argument("--interactive", action="store_true", help="控制会话兼容别名；需要可交互终端")
    parser.add_argument("--json", action="store_true", help="完整TS只读JSON；须 --readonly --once")
    parser.add_argument("--legacy-ts-config", action="store_true", help=argparse.SUPPRESS)
    parser.add_argument("--demo", action="store_true", help="离线演示同时运动、全停和安全退出；必须与 --mock 一起使用")
    parser.add_argument("--config", help="台架 JSON 配置，单设备可留空序列号，多设备须登记唯一序列号")
    parser.add_argument("--state-file", help="多机持久设置JSON；默认 /data/km3/hwtools/lift-bench-state.json，模拟仅显式启用")
    parser.add_argument("--library", default=os.environ.get("KM3_LIFT_BENCH_LIBRARY"), help="C ABI 共享库绝对路径")
    parser.add_argument("--helper", help="隔离传输辅助进程绝对路径")
    parser.add_argument("--log-root", default="/data/km3/lift-bench-logs", help="会话日志根目录（默认 /data）")
    parser.add_argument("--rows", type=int, help="终端行数覆盖，0x0 使用共用外壳兜底")
    parser.add_argument("--cols", type=int, help="终端列数覆盖")
    parser.add_argument("--ascii", action="store_true", help="使用 ASCII 边框")
    parser.add_argument("--once", action="store_true", help="只显示启动审阅，不打开模块或创建日志")
    args = parser.parse_args(argv)
    from .models import parse_models
    try:
        models = parse_models(args.models)
    except ValueError as error:
        parser.error(str(error))
    tty = sys.stdin.isatty() and sys.stdout.isatty()
    if args.interactive and (args.once or not tty):
        parser.error("--interactive 需要可交互终端且不能与 --once 一起使用")
    if args.json and not (args.readonly and args.once):
        parser.error("--json 必须与 --readonly --once 一起使用")
    if args.readonly and models != (2,):
        parser.error("A/B 原生库未提供零控制写只读能力；请用 --readonly --models ts5009")
    if args.readonly and args.interactive:
        parser.error("--readonly 不能与 --interactive 一起使用")
    if args.legacy_dual and (args.multi or args.models != "a,b,ts5009" or args.readonly):
        parser.error("--legacy-dual 不与统一型号选项同时使用")
    if args.debug and 1 not in models:
        parser.error("--debug 是 B 专用调试模式，请在 --models 中选择 b")
    if args.debug and (args.legacy_dual or args.demo):
        parser.error("--debug 使用统一多机流程，不与旧双轴/演示同时启用")
    args.multi = args.debug or not (args.legacy_dual or args.demo)
    if args.state_file and not args.multi:
        parser.error("--state-file 仅适用于 --multi 多机界面")
    if args.demo and not args.mock:
        parser.error("--demo 必须与 --mock 一起使用")
    if args.multi and args.demo:
        parser.error("--multi 使用交互工作集流程；--demo 仅用于原双轴演示")
    if args.mock_discovery != "single" and not args.mock:
        parser.error("--mock-discovery 的非默认情景必须与 --mock 一起使用")
    # The package wrapper and direct module share config precedence.
    module_dir = Path(__file__).resolve().parent
    package_config = module_dir / "config.json"
    if not package_config.is_file() and (module_dir.parents[1] / "libkm3_lift_bench.so").is_file():
        package_config = module_dir.parents[1] / "config.json"
    try:
        from .unified_config import read_config
        settings, ts_config = read_config(args.config or (package_config if package_config.is_file() else None),
                                          models=models if args.multi else (0, 1), legacy_ts=args.legacy_ts_config)
        if args.multi and args.mock and 2 in models and ts_config is None:
            # Explicit mock may use the complete shipped TS sample, never opens
            # a real device and does not imply actual hardware configuration.
            import ts5009_bench
            sample = Path(ts5009_bench.__file__).with_name("config.example.json")
            ts_config = json.loads(sample.read_text(encoding="utf-8"))
    except (ValueError, OSError) as exc:
        parser.error("无法读取有效台架配置：%s" % exc)
    from .state import MemberState, DEFAULT_STATE_FILE
    member_state = None
    if args.multi and set(models) & {0, 1} and (args.state_file or not args.mock):
        try:
            member_state = MemberState(args.state_file or DEFAULT_STATE_FILE)
        except (ValueError, OSError, UnicodeError) as exc:
            parser.error("无法读取持久设置%s：%s；原文件未改写" % (args.state_file or DEFAULT_STATE_FILE, exc))
    ts_member_state = None
    if args.multi and (ts_config is not None or models == (2,)) and (args.state_file or not args.mock):
        from .unified_config import ts_state_path, overlay_ts_ranges
        ts_path = ts_state_path(args.state_file or DEFAULT_STATE_FILE)
        try:
            ts_member_state = MemberState(ts_path)
            ts_config = overlay_ts_ranges(ts_config, ts_member_state)
        except (ValueError, OSError, UnicodeError) as exc:
            parser.error("无法读取持久设置%s：%s；原文件未改写" % (ts_path, exc))
    scenario = ("single", "empty", "multiple", "silent", "abort").index(args.mock_discovery)
    baseconfig_sha = hashlib.sha256(json.dumps(settings, sort_keys=True, separators=(",", ":")).encode()).hexdigest()
    frozen_identity = None
    log_dir = None
    multi_logger = None
    app = None
    discovery_sequence = 0
    def session_directory():
        global _diagnostic_directory, _session_logger
        nonlocal log_dir, multi_logger, frozen_identity
        if not args.library:
            raise RuntimeError("请用 run.sh 启动，或通过 --library 指定共享库绝对路径")
        if log_dir is not None:
            return log_dir
        root = Path(args.log_root)
        root.mkdir(parents=True, exist_ok=True)
        name = datetime.datetime.now(datetime.timezone.utc).strftime("%Y%m%dT%H%M%S.%fZ") + "-%d" % os.getpid()
        log_dir = root / name
        log_dir.mkdir()
        _diagnostic_directory = log_dir
        from .session_log import SessionLog
        frozen_identity = release_identity(module_dir)
        multi_logger = SessionLog(log_dir, dict(multi=args.multi, mock=args.mock,
            member_settings=(dict(path=str(member_state.path), schema=1, sha256=member_state.sha256) if member_state else None),
            direct_commands=True, interaction_policy='direct', confirmations_semantics='legacy_abi_adapter',
            abi=dict(control=ABI_VERSION, multi=1, linear_speed=1, fault_status=1, profile=1, node_id=1, trajectory_limit=1, native_position=1), working_set="pending discovery selection",
            **frozen_identity, baseconfig_sha=baseconfig_sha, config_sha=baseconfig_sha,
            units=dict(A="mm / mm/s", B="deg / deg/s"), paths=dict(session=str(log_dir))))
        _session_logger = multi_logger
        if app is not None:
            app.logger = multi_logger
        if not args.mock:
            guard = Path(settings["ownership_directory"])
            if not guard.is_absolute():
                raise ValueError("模块独占锁目录必须为绝对路径")
            guard.mkdir(parents=True, exist_ok=True, mode=0o700)
        return log_dir

    def create(discovery=None):
        directory = session_directory()
        (directory / "session.json").write_text(json.dumps(dict(settings=settings, mock=args.mock, abi_version=ABI_VERSION, linear_speed_abi_version=1, fault_status_abi_version=1, profile_abi_version=1, node_id_abi_version=1, trajectory_limit_abi_version=1, native_position_abi_version=1, transport_handoff_abi_version=1,
            member_settings=(dict(path=str(member_state.path), schema=1, sha256=member_state.sha256) if member_state else None),
            direct_commands=True, interaction_policy='direct', confirmations_semantics='legacy_abi_adapter',
            raw_sdk_trace={m: str((discovery.log_dir / 'discovery' if discovery else directory) / m / 'raw-sdk.jsonl') for m in ('A', 'B')},
            b_motion_mode="native_position", b_arrival_timeout_ms=settings.get("b_arrival_timeout_ms",30000), units=dict(A="mm / mm/s", B="deg / deg/s")), ensure_ascii=False, indent=2), encoding="utf-8")
        return Backend(args.library, settings, directory, args.mock, args.helper, discovery=discovery)

    def discover():
        nonlocal discovery_sequence
        discovery_sequence += 1
        directory = session_directory() / ("discovery-%03d" % discovery_sequence)
        directory.mkdir(exist_ok=True)
        return Discovery(args.library, settings, directory, args.mock, args.helper, scenario,
                         retain_transport=not args.mock,
                         cancel_wait=lambda: bool(app and (app.exiting or app.discovery_cancelled)))

    def create_multi(members, powered_b_mask, discovery=None):
        from .multi_abi import MultiBackend
        directory = session_directory()
        actual_config = dict(settings=settings, members={str(m): values for m, values in members.items()}, powered_b_mask=powered_b_mask)
        if args.debug:
            actual_config["b_debug"] = True
        initial_member_settings = {(m, row['id']): member_state.member((m, row['id']))
                                   for m, rows in members.items() for row in rows} if member_state else {}
        if any(initial_member_settings.values()):
            actual_config['member_settings'] = {'AB'[m]: {str(row['id']): initial_member_settings[(m, row['id'])]
                                                        for row in rows} for m, rows in members.items()}
        config_sha = hashlib.sha256(json.dumps(actual_config, sort_keys=True, separators=(",", ":")).encode()).hexdigest()
        (directory / "session.json").write_text(json.dumps(dict(settings=settings, mock=args.mock,
            abi_version=ABI_VERSION, multi_abi_version=1, linear_speed_abi_version=1, fault_status_abi_version=1, profile_abi_version=1, node_id_abi_version=1, trajectory_limit_abi_version=1, native_position_abi_version=1, transport_handoff_abi_version=1,
            member_settings=(dict(path=str(member_state.path), schema=1, sha256=member_state.sha256) if member_state else None),
            direct_commands=True, interaction_policy='direct', confirmations_semantics='legacy_abi_adapter',
            raw_sdk_trace={m: str((discovery.log_dir / 'discovery' if discovery else directory) / m / 'raw-sdk.jsonl') for m in ('A', 'B')},
            b_motion_mode="native_position", b_arrival_timeout_ms=settings.get("b_arrival_timeout_ms",30000), multi=True, b_debug=args.debug, b_debug_policy_abi_version=1,
            units=dict(A="mm / mm/s", B="deg / deg/s"),
            **frozen_identity, baseconfig_sha=baseconfig_sha, config_sha=config_sha,
            members=actual_config["members"], powered_b_mask=powered_b_mask,
            initial_member_settings=actual_config.get("member_settings")),
            ensure_ascii=False, indent=2), encoding="utf-8")
        multi_logger.record("working_set_open_requested", members=actual_config["members"], powered_b_mask=powered_b_mask,
                            initial_member_settings=actual_config.get("member_settings"),
                            baseconfig_sha=baseconfig_sha, config_sha=config_sha, **frozen_identity)
        return MultiBackend(args.library, settings, members, directory, args.mock, args.helper, powered_b_mask,
                            discovery=discovery, member_settings=initial_member_settings, debug_mode=args.debug)

    if args.demo:
        discovery = discover()
        try:
            deadline = time.monotonic() + 12
            while True:
                found = discovery.poll()
                if found.phase == 3 and found.resources_closed:
                    break
                if found.phase in (2, 4, 5) or time.monotonic() >= deadline:
                    raise RuntimeError("模拟发现未取得唯一双轴候选，不创建控制会话")
                time.sleep(.01)
            nodes = [n.node_id for n in found.nodes if n.state == 2]
            joints = [j.joint_id for j in found.joints if j.observed]
            if len(nodes) != 1 or len(joints) != 1:
                raise RuntimeError("演示需要唯一双轴候选")
            settings["node_a"], settings["joint_b"] = nodes[0], joints[0]
        finally:
            discovery.destroy()
        backend = create()
        try:
            demo(backend)
        finally:
            backend.destroy()
        return 0
    if args.multi:
        from .unified_app import UnifiedBenchApp
        from .ts_owner import TsOwner
        ts_owner = None
        connect = args.readonly or (tty and not args.once)
        if connect and (ts_config is not None or models == (2,)):
            ts_library = args.ts5009_library or (str(Path(args.library).with_name("libkm3_ts5009_bench.so")) if args.library else None)
            if ts_config is not None and not ts_library:
                parser.error("TS5009 访问需要 --ts5009-library 或通过 run.sh 启动")
            ts_settings = dict(ts_config) if ts_config is not None else {'interface': 'can1', 'nodes': []}
            from .unified_config import snapshot_ts_member_settings
            saved = snapshot_ts_member_settings(ts_member_state) if ts_library else {}
            ts_settings['log_dir'] = str(Path('/data/km3/ts5009-lift' if not args.mock else args.log_root) /
                (datetime.datetime.now(datetime.timezone.utc).strftime('%Y%m%dT%H%M%S.%fZ')+'-%d' % os.getpid()))
            def ts_factory(active_settings):
                from ts5009_bench.abi import Backend as TsBackend
                # Discovery may add saved members even without an explicit TS
                # config. Check the final workset before native create: an old
                # library must not start a multi-node control session and only
                # reveal missing peer telemetry after motion has begun.
                return TsBackend(ts_library, active_settings, mock=args.mock, readonly=args.readonly,
                                 require_linear_motion=not args.readonly, require_range=not args.readonly,
                                 require_peer_sampling=not args.readonly and len(active_settings['nodes']) > 1)
            def ts_discover(interface):
                if args.mock:
                    return sorted(row['node_id'] for row in ts_settings['nodes'])
                from .ts_discovery import discover_ts5009_details
                return discover_ts5009_details(interface)
            ts_owner = TsOwner(ts_factory, ts_settings, readonly=args.readonly, discover=ts_discover, saved=saved)
        if args.readonly:
            from .unified_readonly import readonly_once
            return readonly_once(ts_owner, json_output=args.json)
        app = UnifiedBenchApp(settings, create_multi, args.mock,
                            models=models, ts_config=ts_config, ts_owner=ts_owner,
                            discovery_factory=discover if set(models) & {0, 1} else None,
                            async_backend=True, member_state=member_state, ts_member_state=ts_member_state, debug_mode=args.debug, rows=args.rows, cols=args.cols, box="ascii" if args.ascii else None)
    else:
        app = BenchApp(settings, create, args.mock, discovery_factory=discover, async_backend=True, rows=args.rows, cols=args.cols, box="ascii" if args.ascii else None)
    if args.once or not sys.stdin.isatty() or not sys.stdout.isatty():
        app.emit_summary()
        return 0
    import signal
    def request_safe_exit(signum, frame):
        # Signals only flag intent; native calls stay in the normal event loop.
        app.interrupt_requested = True
        app.termination_signal = signum
    previous = {sig: signal.signal(sig, request_safe_exit) for sig in (signal.SIGTERM, signal.SIGINT, signal.SIGHUP)}
    if hasattr(signal, "SIGTSTP"):
        def refuse_unsafe_suspend(signum, frame):
            app.suspend_requested = True
        previous[signal.SIGTSTP] = signal.signal(signal.SIGTSTP, refuse_unsafe_suspend)
    try:
        result = app.run_plain() if args.no_tui else app.run()
        return 128 + app.termination_signal if getattr(app, 'termination_signal', None) else result
    finally:
        if args.multi:
            app._ensure_ts_closed()
        if multi_logger is not None:
            status = multi_logger.close()
            if log_dir is not None:
                try:
                    (log_dir / 'ui-close-status.json').write_text(json.dumps(status, ensure_ascii=False, indent=2)+'\n', encoding='utf-8')
                except OSError as exc:
                    print('日志关闭状态保存失败：'+exception_text(exc), file=sys.stderr)
        if log_dir is not None and app.diagnostic_records:
            try:
                (log_dir / "ui-diagnostics.json").write_text(json.dumps(dict(diagnostics=app.diagnostic_records), ensure_ascii=False, indent=2)+"\n", encoding="utf-8")
            except OSError as exc:
                print("诊断日志保存失败："+exception_text(exc), file=sys.stderr)
        for sig, handler in previous.items():
            signal.signal(sig, handler)


def main(argv=None):
    global _diagnostic_directory, _session_logger
    _diagnostic_directory = None
    _session_logger = None
    try:
        return _main(argv)
    except KeyboardInterrupt:
        print('收到中断；已执行退出策略，请保留原生退出报告。', file=sys.stderr)
        return 130
    except Exception as exc:
        diagnostic = exception_diagnostic(exc, 'startup_or_terminal')
        saved = False
        if _diagnostic_directory is not None:
            try:
                (_diagnostic_directory / 'startup-diagnostic.json').write_text(
                    json.dumps(diagnostic, ensure_ascii=False, indent=2)+'\n', encoding='utf-8')
                saved = True
            except OSError:
                pass
        print('工具运行失败：'+exception_text(exc), file=sys.stderr)
        print('原始诊断已写入会话日志。' if saved else '原始诊断未能落盘，请检查日志目录权限和空间。', file=sys.stderr)
        return 1
    finally:
        if _session_logger is not None:
            _session_logger.close()


if __name__ == "__main__":
    raise SystemExit(main())
