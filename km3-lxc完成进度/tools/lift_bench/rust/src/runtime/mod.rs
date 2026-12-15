mod demo;
pub mod storage;
use crate::{
    cli::Options,
    contract::{Input, Key, View},
    engine::Engine,
};
use std::{
    collections::VecDeque,
    io::{self, IsTerminal, Write},
    sync::{
        atomic::{AtomicBool, AtomicU64, Ordering},
        Arc, Mutex,
    },
    thread,
    time::Duration,
};
#[derive(Default)]
struct Queue {
    epoch: Arc<AtomicU64>,
    normal: VecDeque<Input>,
    priority: VecDeque<Input>,
}
fn priority(event: &Input) -> bool {
    matches!(
        event,
        Input::Quit
            | Input::Suspend
            | Input::Resize(..)
            | Input::Key(Key::Esc | Key::Ctrl('c') | Key::Char(' ' | 'x' | 'X' | 'q'))
    )
}
fn send(queue: &Mutex<Queue>, event: Input) {
    let mut q = queue.lock().unwrap_or_else(|e| e.into_inner());
    if priority(&event) {
        q.epoch.fetch_add(1, Ordering::AcqRel);
        q.normal.clear();
        q.priority.retain(|old| !match (&event, old) {
            (Input::Resize(..), Input::Resize(..))
            | (Input::Quit, Input::Quit)
            | (Input::Suspend, Input::Suspend) => true,
            (Input::Key(a), Input::Key(b)) => a == b,
            _ => false,
        });
        q.priority.push_back(event)
    } else if q.normal.len() < 256 {
        q.normal.push_back(event)
    } else {
        q.epoch.fetch_add(1, Ordering::AcqRel);
        q.normal.clear();
        q.priority.push_back(Input::Key(Key::Esc));
    }
}
/// Preserve legacy discovery ordering and native default time budgets. Configured
/// binding IDs are never scan authority; only discovered identities may bind.
pub fn discovery_config(
    mut transport: crate::native::ffi::Km3LiftConfig,
    scenario: u32,
) -> crate::native::ffi::Km3LiftDiscoveryConfig {
    transport.node_a = 0;
    transport.joint_b = 0;
    let mut config = crate::native::ffi::Km3LiftDiscoveryConfig::default();
    config.transport = transport;
    config.preferred_node_a = 1;
    config.mock_scenario = scenario;
    config
}
pub fn startup_summary(opts: &Options) -> String {
    let mode = if opts.debug {
        "B手动调试 / 多机工作集"
    } else if opts.multi {
        "多机工作集"
    } else {
        "双轴"
    };
    let source = if opts.mock {
        "模拟设备（交互时使用原生C++ mock）"
    } else {
        "真实设备（尚未建立连接）"
    };
    let mut lines = vec![
        format!("机身抬降 / {mode} / {source}"),
        "只读启动摘要：未加载共享库、未打开设备、未创建日志或控制会话。".into(),
        "注册型号：A PMMP4010B（mm / mm/s）；B P65MAX-S（deg / deg/s）。".into(),
        "连接、位置、使能及实际原生参数：未知；下列配置尚未应用。".into(),
        format!(
            "A配置：导程 {} mm/rev；软件范围 [{}, {}] mm。",
            opts.config["mm_per_rev"], opts.config["min_mm"], opts.config["max_mm"]
        ),
        format!(
            "B配置：Kp={} Kd={}；范围 [{}, {}] deg；主机扭矩预算 {} N·m。",
            opts.config["kp"],
            opts.config["kd"],
            opts.config["min_deg"],
            opts.config["max_deg"],
            opts.config["torque_limit_nm"]
        ),
        "r 相对移动 / p 绝对目标：A输入mm，B输入deg；Enter提交一次。".into(),
        "B原生位置方式无设备原生限速证明；兼容速度槽位不表示限速。".into(),
    ];
    if opts.debug {
        lines.push("调试策略：仅本次B关闭软件角度限位和主机扭矩上限；A限制保持。原生反馈、故障、协议编码与单owner约束继续检查。".into())
    }
    lines.push("交互启动：在TTY中运行 ./run.sh（模拟添加 --mock，多机添加 --multi）；线性交互添加 --no-tui。".into());
    lines.push("停止/退出：空格 全停；x 当前对象停；q 安全退出；Esc 撤销未执行意图。".into());
    lines.join("\n")
}
pub fn run(opts: Options) -> i32 {
    if opts.once || (!opts.demo && (!io::stdin().is_terminal() || !io::stdout().is_terminal())) {
        println!("{}", startup_summary(&opts));
        return 0;
    }
    if opts.demo {
        return demo::run(opts);
    }
    if !opts.mock {
        if let Err(e) = crate::cli::startup_preflight(
            &opts,
            io::stdin().is_terminal(),
            io::stdout().is_terminal(),
        ) {
            eprintln!("USB预检失败：{e}");
            return 1;
        }
    }
    let queue = Arc::new(Mutex::new(Queue::default()));
    let latest = Arc::new(Mutex::new(View::default()));
    let alive = Arc::new(AtomicBool::new(true));
    let (q, v, a) = (queue.clone(), latest.clone(), alive.clone());
    let owner_opts = opts.clone();
    let owner = thread::Builder::new()
        .name("lift-native-owner".into())
        .spawn(move || {
            struct Alive(Arc<AtomicBool>);
            impl Drop for Alive {
                fn drop(&mut self) {
                    self.0.store(false, Ordering::Release);
                }
            }
            let _alive = Alive(a.clone());
            let mut engine = Engine::new(owner_opts);
            engine.set_cancel_epoch(q.lock().unwrap_or_else(|e| e.into_inner()).epoch.clone());
            let mut ready = false;
            loop {
                let events = {
                    let mut queue = q.lock().unwrap_or_else(|e| e.into_inner());
                    if queue.priority.is_empty() {
                        queue.normal.pop_front().into_iter().collect::<Vec<_>>()
                    } else {
                        queue.priority.drain(..).collect()
                    }
                };
                for event in events {
                    if matches!(event, Input::Resize(..) | Input::Quit) {
                        ready = true;
                    }
                    engine.input(event);
                }
                if ready {
                    engine.tick();
                }
                let view = engine.view();
                let done = view.done;
                *v.lock().unwrap_or_else(|e| e.into_inner()) = view;
                if done {
                    break;
                }
                thread::sleep(Duration::from_millis(10));
            }
            a.store(false, Ordering::Release);
        });
    let owner = match owner {
        Ok(o) => o,
        Err(e) => {
            eprintln!("无法启动原生资源线程：{e}");
            return 1;
        }
    };
    let q = queue.clone();
    let v = latest.clone();
    let owner_alive = alive.clone();
    let result = if opts.no_tui {
        plain_loop(
            &opts,
            move |e| send(&q, e),
            move || {
                let mut view = v.lock().unwrap_or_else(|e| e.into_inner()).clone();
                if !owner_alive.load(Ordering::Acquire) {
                    view.done = true
                }
                view
            },
        )
    } else {
        crate::terminal::run(
            &opts,
            move |e| send(&q, e),
            move || {
                let mut view = v.lock().unwrap_or_else(|e| e.into_inner()).clone();
                if !owner_alive.load(Ordering::Acquire) {
                    view.done = true
                }
                view
            },
        )
    };
    // Terminal failure never detaches the native owner: request cleanup and retain
    // the process until native resource release is positively confirmed.
    send(&queue, Input::Quit);
    while alive.load(Ordering::Acquire) && !owner.is_finished() {
        thread::sleep(Duration::from_millis(20));
    }
    if owner.join().is_err() {
        eprintln!("原生资源线程异常结束；资源状态未知");
        return 1;
    }
    match result {
        Ok(()) => 0,
        Err(e) => {
            eprintln!("终端交互失败：{e}");
            1
        }
    }
}
fn line_events(line: &str) -> Vec<Input> {
    let raw = line.trim_end_matches(['\r', '\n']);
    let text = raw.trim();
    let alias = match text {
        "" if raw == " " => Some(Key::Char(' ')),
        "" | "enter" | "回车" => Some(Key::Enter),
        "help" | "帮助" => Some(Key::Char('?')),
        "stop" | "停止" => Some(Key::Char(' ')),
        "tab" | "切换" => Some(Key::Tab),
        "esc" | "返回" => Some(Key::Esc),
        "up" | "上" => Some(Key::Up),
        "down" | "下" => Some(Key::Down),
        _ => None,
    };
    if let Some(key) = alias {
        return vec![Input::Key(key)];
    }
    if text == "quit" {
        return vec![Input::Quit];
    }
    if text.chars().count() == 1 {
        return vec![Input::Key(Key::Char(text.chars().next().unwrap()))];
    }
    if let Some((command, value)) = text.split_once(char::is_whitespace) {
        if command.len() == 1 && "rpslcatnkw".contains(command) {
            let mut events = vec![
                Input::Key(Key::Char(command.chars().next().unwrap())),
                Input::Key(Key::Ctrl('u')),
            ];
            events.extend(value.trim().chars().map(|c| Input::Key(Key::Char(c))));
            events.push(Input::Key(Key::Enter));
            return events;
        }
    }
    vec![]
}

fn plain_loop(
    opts: &Options,
    mut event: impl FnMut(Input),
    mut latest: impl FnMut() -> View,
) -> io::Result<()> {
    use std::io::BufRead;
    let quit = Arc::new(AtomicBool::new(false));
    let suspend = Arc::new(AtomicBool::new(false));
    let mut ids = Vec::new();
    for sig in [signal_hook::consts::SIGINT, signal_hook::consts::SIGTERM] {
        ids.push(signal_hook::flag::register(sig, quit.clone())?)
    }
    ids.push(signal_hook::flag::register(
        signal_hook::consts::SIGTSTP,
        suspend.clone(),
    )?);
    let (tx, rx) = std::sync::mpsc::sync_channel(32);
    let reader = thread::Builder::new()
        .name("lift-plain-input".into())
        .spawn(move || {
            let stdin = io::stdin();
            let mut stdin = stdin.lock();
            loop {
                let mut line = String::new();
                match stdin.read_line(&mut line) {
                    Ok(0) => {
                        let _ = tx.send(Ok(None));
                        break;
                    }
                    Ok(_) => {
                        if tx.send(Ok(Some(line))).is_err() {
                            break;
                        }
                    }
                    Err(e) => {
                        let _ = tx.send(Err(e));
                        break;
                    }
                }
            }
        });
    if let Err(e) = reader {
        for id in ids {
            signal_hook::low_level::unregister(id);
        }
        return Err(e);
    }
    event(Input::Resize(
        opts.cols.filter(|n| *n > 0).unwrap_or(120),
        opts.rows.filter(|n| *n > 0).unwrap_or(32),
    ));
    let mut previous = String::new();
    let mut first_error = None;
    loop {
        if quit.swap(false, Ordering::Relaxed) {
            event(Input::Quit)
        }
        if suspend.swap(false, Ordering::Relaxed) {
            event(Input::Suspend)
        }
        let view = latest();
        if view.done {
            break;
        }
        let fingerprint = format!("{:?}", (&view.page, &view.result, &view.alert));
        let text = crate::screen::plain(&view);
        if fingerprint != previous && first_error.is_none() {
            if let Err(e) = writeln!(io::stdout(), "{text}").and_then(|_| io::stdout().flush()) {
                first_error = Some(e);
                event(Input::Quit)
            }
            previous = fingerprint;
        }
        match rx.recv_timeout(Duration::from_millis(30)) {
            Ok(Ok(Some(line))) => {
                if line.trim() == "状态" || line.trim() == "status" {
                    previous.clear();
                    continue;
                }
                previous.clear();
                let events = line_events(&line);
                if events.is_empty() {
                    eprintln!("无法识别；输入帮助查看按键。");
                }
                for e in events {
                    event(e)
                }
            }
            Ok(Ok(None)) => event(Input::Quit),
            Ok(Err(e)) => {
                first_error = Some(e);
                event(Input::Quit)
            }
            Err(std::sync::mpsc::RecvTimeoutError::Disconnected) => {}
            Err(std::sync::mpsc::RecvTimeoutError::Timeout) => {}
        }
    }
    for id in ids {
        signal_hook::low_level::unregister(id);
    }
    if let Some(e) = first_error {
        Err(e)
    } else {
        Ok(())
    }
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn stop_clears_pending_authority() {
        let q = Mutex::new(Queue::default());
        send(&q, Input::Key(Key::Enter));
        send(&q, Input::Key(Key::Char(' ')));
        let q = q.lock().unwrap();
        assert!(q.normal.is_empty());
        assert_eq!(q.priority.len(), 1)
    }
    #[test]
    fn cooked_lines_preserve_edit_and_exit_semantics() {
        let events = line_events("r 12.5\n");
        assert!(matches!(events[0], Input::Key(Key::Char('r'))));
        assert!(matches!(events[1], Input::Key(Key::Ctrl('u'))));
        assert!(matches!(events.last(), Some(Input::Key(Key::Enter))));
        assert!(matches!(line_events("\n")[0], Input::Key(Key::Enter)));
        assert!(matches!(line_events("quit")[0], Input::Quit));
    }
    #[test]
    fn fifo_preserves_input() {
        let q = Mutex::new(Queue::default());
        for c in ['r', '1', '2'] {
            send(&q, Input::Key(Key::Char(c)))
        }
        assert_eq!(q.lock().unwrap().normal.len(), 3)
    }
    #[test]
    fn discovery_discards_guessed_ids_and_preserves_native_default_budgets() {
        let mut transport = crate::native::ffi::Km3LiftConfig::default();
        transport.node_a = 42;
        transport.joint_b = 6;
        let d = discovery_config(transport, 3);
        assert_eq!((d.transport.node_a, d.transport.joint_b), (0, 0));
        assert_eq!(d.preferred_node_a, 1);
        assert_eq!((d.node_timeout_ms, d.passive_ms, d.probe_ms), (0, 0, 0));
        assert_eq!(d.mock_scenario, 3);
    }
}
