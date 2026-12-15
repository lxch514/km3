//! Explicit --mock-only scripted acceptance uses the same native dual ABI.
use super::storage::SessionLog;
use crate::{
    cli::Options,
    native::{Native, Session},
};
use std::{
    sync::{
        atomic::{AtomicBool, Ordering},
        Arc,
    },
    thread,
    time::{Duration, Instant},
};
fn wait(
    mut condition: impl FnMut() -> Result<bool, String>,
    seconds: u64,
    cancel: &AtomicBool,
) -> Result<(), String> {
    let start = Instant::now();
    while start.elapsed() < Duration::from_secs(seconds) {
        if cancel.load(Ordering::Relaxed) {
            return Err("模拟演示已取消".into());
        }
        if condition()? {
            return Ok(());
        }
        thread::sleep(Duration::from_millis(5))
    }
    Err("模拟演示等待原生反馈超时".into())
}
fn admitted(rc: i32) -> Result<(), String> {
    if rc == 0 {
        Ok(())
    } else {
        Err(format!("原生请求未受理 rc={rc}"))
    }
}
pub fn run(opts: Options) -> i32 {
    if !opts.mock {
        eprintln!("演示仅允许 --mock");
        return 2;
    }
    let cancel = Arc::new(AtomicBool::new(false));
    let mut signals = Vec::new();
    for sig in [signal_hook::consts::SIGTERM, signal_hook::consts::SIGINT] {
        match signal_hook::flag::register(sig, cancel.clone()) {
            Ok(id) => signals.push(id),
            Err(e) => {
                eprintln!("无法注册退出信号：{e}");
                return 1;
            }
        }
    }
    let worker_cancel = cancel.clone();
    let result = thread::Builder::new()
        .name("lift-native-demo".into())
        .spawn(move || script(&opts, &worker_cancel))
        .and_then(|h| {
            h.join()
                .map_err(|_| std::io::Error::other("模拟资源线程异常"))
        });
    for id in signals {
        signal_hook::low_level::unregister(id);
    }
    match result {
        Ok(Ok(())) => 0,
        Ok(Err(e)) => {
            eprintln!("模拟演示失败：{e}");
            1
        }
        Err(e) => {
            eprintln!("模拟演示失败：{e}");
            1
        }
    }
}
fn script(opts: &Options, cancel: &AtomicBool) -> Result<(), String> {
    let mut log = SessionLog::new(opts).map_err(|e| e.to_string())?;
    let n = Native::load(&opts.library)?;
    let mut config = crate::native::make_config(&opts.config, log.directory(), true, &opts.helper)?;
    let dc = super::discovery_config(config, opts.scenario);
    let mut discovery = n.discover(&dc)?;
    let mut confirmed = false;
    let found = (|| {
        wait(
            || {
                let s = discovery.poll()?;
                if s.phase == 1 && s.b_candidates > 0 && s.probe_sent == 0 && !confirmed {
                    confirmed = true;
                    admitted(discovery.confirm(2))?;
                }
                if s.error != 0 {
                    return Err(format!("模拟发现失败 rc={}", s.error));
                }
                Ok(s.phase == 3 && discovery.ready())
            },
            12,
            cancel,
        )?;
        discovery.poll()
    })();
    let found = match found {
        Ok(s) => s,
        Err(e) => {
            let _ = discovery.cancel();
            while discovery.close() != 0 {
                thread::sleep(Duration::from_millis(10));
            }
            discovery.destroy()?;
            return Err(e);
        }
    };
    let a: Vec<_> = found
        .nodes
        .iter()
        .filter(|n| n.state == 2)
        .map(|n| n.node_id)
        .collect();
    let b: Vec<_> = found
        .joints
        .iter()
        .filter(|j| j.observed != 0)
        .map(|j| j.joint_id)
        .collect();
    if a.len() != 1 || b.len() != 1 {
        let _ = discovery.cancel();
        while discovery.close() != 0 {
            thread::sleep(Duration::from_millis(10));
        }
        discovery.destroy()?;
        return Err("演示需要唯一双轴候选".into());
    }
    config.node_a = a[0];
    config.joint_b = b[0];
    let opened = n.open_single(
        &config,
        opts.config["b_arrival_timeout_ms"].as_u64().unwrap() as u32,
        Some(&mut discovery),
    );
    let mut s = match opened {
        Ok(s) => s,
        Err(e) => {
            let _ = discovery.cancel();
            while discovery.close() != 0 {
                thread::sleep(Duration::from_millis(10));
            }
            discovery.destroy()?;
            return Err(e);
        }
    };
    discovery.destroy()?;
    let members = serde_json::json!({"0":[{"id":a[0]}],"1":[{"id":b[0]}]});
    let actual = serde_json::json!({"settings":opts.config,"members":members,"node_a":a[0],"joint_b":b[0],"mock":true});
    log.publish_working_set(opts, &members, &actual)
        .map_err(|e| e.to_string())?;

    let result: Result<(), String> = (|| {
        wait(
            || Ok(s.snapshot(0, a[0])?.state.fresh != 0 && s.snapshot(1, b[0])?.state.fresh != 0),
            3,
            cancel,
        )?;
        admitted(s.request(0, a[0], 1, 0., 1., 0))?;
        admitted(s.request(1, b[0], 1, 0., 1., 0))?;
        wait(
            || {
                Ok(s.snapshot(0, a[0])?.state.enabled != 0
                    && s.snapshot(1, b[0])?.state.enabled != 0)
            },
            3,
            cancel,
        )?;
        admitted(s.request(0, a[0], 7, 2., 1., 0))?;
        admitted(s.request(1, b[0], 7, 10., 1., 0))?;
        wait(
            || {
                Ok(s.snapshot(0, a[0])?.state.review_ready != 0
                    && s.snapshot(1, b[0])?.state.review_ready != 0)
            },
            3,
            cancel,
        )?;
        admitted(s.execute_both())?;
        wait(
            || {
                Ok(s.snapshot(0, a[0])?.state.moving != 0
                    && s.native_position(1, b[0])?.target_sent != 0)
            },
            3,
            cancel,
        )?;
        println!("模拟：两轴执行已启动（B原生目标已发出）");
        thread::sleep(Duration::from_millis(200));
        admitted(s.stop_all())?;
        wait(
            || Ok(s.snapshot(0, a[0])?.state.moving == 0 && s.snapshot(1, b[0])?.state.moving == 0),
            3,
            cancel,
        )?;
        println!("模拟：两轴已停止，P65继续保持");
        Ok(())
    })();
    cleanup(&mut s, a[0], b[0])?;
    log.record(
        "demo_finished",
        &serde_json::json!({"success":result.is_ok()}),
    )
    .map_err(|e| e.to_string())?;
    while !log.finish() {
        thread::sleep(Duration::from_millis(5));
    }
    result?;
    println!("模拟：安全退出");
    Ok(())
}
fn cleanup(s: &mut Session, a: u32, b: u32) -> Result<(), String> {
    let _ = s.stop_all();
    let settle = Instant::now();
    while s.snapshot(0, a)?.state.busy != 0 || s.snapshot(1, b)?.state.busy != 0 {
        if settle.elapsed() > Duration::from_secs(3) {
            return Err("模拟停止收尾未确认，失能未提交".into());
        }
        thread::sleep(Duration::from_millis(5));
    }
    let rc = s.request(1, b, 3, 0., 1., 2);
    if rc != 0 {
        return Err(format!("模拟退出失能未受理 rc={rc}；资源状态未知"));
    }
    let disabled = Instant::now();
    while s.snapshot(1, b)?.state.enabled != 0 || s.snapshot(1, b)?.state.busy != 0 {
        if disabled.elapsed() > Duration::from_secs(3) {
            return Err("模拟失能反馈未确认；不关闭owner".into());
        }
        thread::sleep(Duration::from_millis(5));
    }
    let start = Instant::now();
    loop {
        let rc = s.close();
        if rc == 0 {
            break;
        }
        if start.elapsed() > Duration::from_secs(5) {
            return Err(format!("模拟安全关闭未确认 rc={rc}；资源状态未知"));
        }
        thread::sleep(Duration::from_millis(10));
    }
    s.destroy()
}
