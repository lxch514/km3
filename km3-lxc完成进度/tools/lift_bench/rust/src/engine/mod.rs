//! Native ownership and operator intent. This module runs only on the owner thread.
//! An accepted request is never reported as physical completion and is never retried.
use crate::{
    cli::Options,
    contract::{Input, Key, MotorRow, View},
    native::{ffi::*, Discovery, Native, Session},
    runtime::storage::{MemberState, SessionLog},
};
use serde_json::{json, Value};
use std::sync::{
    atomic::{AtomicU64, Ordering},
    Arc,
};
use std::{
    collections::{BTreeMap, BTreeSet},
    time::{Duration, Instant},
};
type Id = (u32, u32);
#[derive(Clone)]
struct Member {
    key: Id,
    snapshot: Km3LiftMultiMemberSnapshot,
    fault: Option<Km3LiftFaultStatus>,
    speed: f64,
    step: f64,
    receipt: String,
}
#[derive(Clone)]
struct Edit {
    kind: char,
    keys: Vec<Id>,
    text: String,
}
#[derive(Clone)]
struct Target {
    ticket: u64,
    created: u64,
    requested: f64,
    submitted: bool,
}
struct Review {
    epoch: u64,
    ready_seen: bool,
    model: u32,
    ticket: u64,
    keys: Vec<Id>,
    started: Instant,
}
#[derive(Clone)]
enum Operation {
    Action(u32, f64),
    Range(f64, f64),
    Profile(f64, f64),
    Tuning(f64, f64, Option<f64>),
    Node(u32),
}
struct Bulk {
    keys: Vec<Id>,
    operation: Operation,
    index: usize,
    baseline: Option<u64>,
    started: Instant,
    cancel: bool,
}
struct ModePending {
    baselines: Vec<(u32, u64)>,
    started: Instant,
}
pub struct Engine {
    opts: Options,
    view: View,
    native: Option<Native>,
    discovery: Option<Discovery>,
    session: Option<Session>,
    log: Option<SessionLog>,
    state: Option<MemberState>,
    started: bool,
    failed: bool,
    multi: bool,
    members: Vec<Member>,
    groups: BTreeSet<Id>,
    group: bool,
    edit: Option<Edit>,
    config_edit: Option<String>,
    rejected_edit: Option<Edit>,
    confirm: Option<(Vec<Id>, Operation)>,
    review: Option<Review>,
    bulk: Option<Bulk>,
    mode_pending: Option<ModePending>,
    ticket: u64,
    cols: u16,
    rows: u16,
    close_started: bool,
    unknown_closed: bool,
    close_retry: bool,
    startup_acquired: bool,
    startup_cancelled: bool,
    startup_epoch: u64,
    acquisition: Vec<(Id, u64)>,
    picked: BTreeSet<Id>,
    cursors: [Option<Id>; 2],
    targets: BTreeMap<Id, Target>,
    cancel_epoch: Arc<AtomicU64>,
    execution: Option<(u32, u64, Vec<Id>)>,
}
impl Engine {
    pub fn new(opts: Options) -> Self {
        let view = View {
            page: "discovery".into(),
            mock: opts.mock,
            debug: opts.debug,
            connection: "等待发现".into(),
            ..View::default()
        };
        let cols = opts.cols.unwrap_or(120);
        let rows = opts.rows.unwrap_or(32);
        let multi = opts.multi || opts.debug;
        Self {
            opts,
            view,
            native: None,
            discovery: None,
            session: None,
            log: None,
            state: None,
            started: false,
            failed: false,
            multi,
            members: vec![],
            groups: BTreeSet::new(),
            group: false,
            edit: None,
            config_edit: None,
            rejected_edit: None,
            confirm: None,
            review: None,
            bulk: None,
            mode_pending: None,
            ticket: 0,
            cols,
            rows,
            close_started: false,
            unknown_closed: false,
            close_retry: false,
            startup_acquired: false,
            startup_cancelled: false,
            startup_epoch: 0,
            acquisition: vec![],
            picked: BTreeSet::new(),
            cursors: [None, None],
            targets: BTreeMap::new(),
            cancel_epoch: Arc::new(AtomicU64::new(0)),
            execution: None,
        }
    }
    pub fn set_cancel_epoch(&mut self, epoch: Arc<AtomicU64>) {
        self.cancel_epoch = epoch;
    }
    fn monotonic_us() -> u64 {
        let mut t: libc::timespec = unsafe { std::mem::zeroed() };
        unsafe { libc::clock_gettime(libc::CLOCK_MONOTONIC, &mut t) };
        (t.tv_sec as u64) * 1_000_000 + (t.tv_nsec as u64) / 1000
    }
    fn say(&mut self, s: impl Into<String>) {
        self.view.result = s.into();
        self.record("result", json!({"message":self.view.result}));
    }
    fn record(&mut self, event: &str, data: Value) {
        if let Some(log) = self.log.as_mut() {
            if let Err(e) = log.record(event, &data) {
                self.view.alert = format!("日志写入失败：{e}");
            }
        }
    }
    fn fault(&mut self, e: String) {
        self.failed = true;
        self.startup_acquired = true;
        self.startup_cancelled = true;
        self.review = None;
        self.edit = None;
        self.view.input = None;
        self.view.alert = format!("结果未知：{e}；本会话禁止新运动；空格停止/q退出");
        self.record("native_error", json!({"error":e}));
    }
    fn keys(&self) -> Vec<Id> {
        let Some(m) = self.members.get(self.view.selected) else {
            return vec![];
        };
        if self.group {
            self.groups
                .iter()
                .copied()
                .filter(|k| k.0 == m.key.0)
                .collect()
        } else {
            vec![m.key]
        }
    }
    fn invalidate(&mut self) {
        self.review = None;
        self.edit = None;
        self.config_edit = None;
        self.rejected_edit = None;
        self.confirm = None;
        self.view.input = None;
        if let Some(b) = self.bulk.as_mut() {
            b.cancel = true;
        }
        if let Some(s) = self.session.as_mut() {
            for model in 0..2 {
                let rc = s.invalidate(model);
                if rc != 0 {
                    self.failed = true;
                    self.view.alert = format!("撤销旧目标失败 rc={rc}；禁止新运动");
                }
            }
        }
    }
    fn stop(&mut self, all: bool) {
        self.startup_acquired = true;
        self.startup_cancelled = true;
        if self.session.is_none() {
            if let Some(d) = self.discovery.as_mut() {
                let _ = d.cancel();
            }
        }
        let keys = self.keys();
        self.invalidate();
        if let Some(s) = self.session.as_mut() {
            if all {
                let rc = s.stop_all();
                self.say(format!("全部停止请求 rc={rc}；等待设备反馈，不代表已停"));
            } else {
                let results: Vec<_> = keys
                    .iter()
                    .map(|&(m, id)| (m, id, s.request(m, id, STOP, 0., 1., 0)))
                    .collect();
                self.say(format!("范围停止请求 {results:?}；不代表已停"));
            }
        }
    }
    pub fn input(&mut self, event: Input) {
        match event {
            Input::Resize(c, r) => {
                let shrink = c < 60 || r < 20;
                self.cols = c;
                self.rows = r;
                if shrink {
                    self.invalidate();
                    self.say("终端过小；旧目标已撤销，停止/退出仍可用");
                }
                return;
            }
            Input::Quit => {
                self.exit();
                return;
            }
            Input::Suspend => {
                self.invalidate();
                self.say("拒绝挂起：会暂停保持与观察；请先安全退出");
                return;
            }
            Input::Key(k) => self.key(k),
        }
    }
    fn exit(&mut self) {
        if self.view.exiting {
            return;
        }
        self.invalidate();
        self.view.exiting = true;
        self.view.page = "exit".into();
        self.close_retry = true;
        self.stop(true);
        self.say("正在请求安全关闭；B使能时保持，可靠承托后d失能；u显式释放未知通信");
    }
    fn key(&mut self, key: Key) {
        match key {
            Key::Char(' ') => {
                self.stop(true);
                return;
            }
            Key::Char('x' | 'X') => {
                self.stop(false);
                return;
            }
            Key::Char('q') | Key::Ctrl('c') => {
                self.exit();
                return;
            }
            Key::Esc => {
                if self.session.is_none() && self.view.page == "discovery" {
                    self.startup_acquired = true;
                    self.startup_cancelled = true;
                    if let Some(d) = self.discovery.as_mut() {
                        let _ = d.cancel();
                    }
                }
                if let Some(b) = self.bulk.as_ref() {
                    if b.baseline.is_some()
                        && matches!(
                            b.operation,
                            Operation::Action(MECHANICAL_ZERO | MECHANICAL_ZERO_WITH_CAPTURE, _)
                        )
                    {
                        let k = b.keys[b.index];
                        if let Some(s) = self.session.as_mut() {
                            let rc = s.request(k.0, k.1, STOP, 0., 1., 0);
                            self.record(
                                "mechanical_cancel_requested",
                                json!({"model":k.0,"id":k.1,"rc":rc}),
                            );
                        }
                    }
                }
                self.invalidate();
                self.view.page = if self.view.exiting {
                    "exit"
                } else if self.session.is_some() {
                    "main"
                } else {
                    "discovery"
                }
                .into();
                self.say("已取消尚未执行意图；在途结果继续跟踪");
                return;
            }
            _ => {}
        }
        if self.cols < 39 || self.rows < 10 {
            self.say("尺寸过小；仅停止/q/Esc，请放大至39×10退出");
            return;
        }
        let exit_only = self.cols < 60 || self.rows < 20;
        if exit_only
            && (!self.view.exiting
                || !matches!(
                    key,
                    Key::Char('d' | 'D' | 'u') | Key::Up | Key::Down | Key::Tab
                ))
        {
            self.say("控制需60×20；退出专用可切台、d/D失能、u未知释放");
            return;
        }
        if let Some(edit) = self.edit.as_mut() {
            match key {
                Key::PageDown => self.view.scroll += 4,
                Key::PageUp => self.view.scroll = self.view.scroll.saturating_sub(4),
                Key::Ctrl('u') => edit.text.clear(),
                Key::Backspace => {
                    edit.text.pop();
                }
                Key::Char(c) if "0123456789+-.eE,".contains(c) => edit.text.push(c),
                Key::Enter => {
                    self.finish_edit();
                }
                _ => {
                    self.say("输入对象已锁定；Esc取消后切台");
                }
            }
            return;
        }
        if !self.multi && matches!(key, Key::Char('1' | '2')) {
            let model = if key == Key::Char('1') { 0 } else { 1 };
            if let Some(i) = self.members.iter().position(|m| m.key.0 == model) {
                self.invalidate();
                self.view.selected = i;
            }
            return;
        }
        if self.confirm.is_some() {
            if key == Key::Char('y') {
                let (keys, op) = self.confirm.take().unwrap();
                self.start_bulk(keys, op);
            }
            return;
        }
        if self.view.exiting
            && !matches!(
                key,
                Key::Char('d' | 'D' | 'u' | '!' | '?' | 'i') | Key::Up | Key::Down | Key::Tab
            )
        {
            self.say("退出中：切台/d失能/D全部B采集/u释放未知；空格停止");
            return;
        }
        if self.session.is_none() && !self.multi && self.view.page == "parameters" {
            if let Key::Char(c) = key {
                let field = match c {
                    '4' => Some("min_mm"),
                    '5' => Some("max_mm"),
                    '6' => Some("min_deg"),
                    '7' => Some("max_deg"),
                    'c' => Some("mm_per_rev"),
                    'k' => Some("kp"),
                    'j' => Some("kd"),
                    's' => Some("max_speed_rad_s"),
                    't' => Some("torque_limit_nm"),
                    _ => None,
                };
                if let Some(field) = field {
                    let text = self.opts.config[field].to_string();
                    self.config_edit = Some(field.into());
                    self.edit = Some(Edit {
                        kind: 'C',
                        keys: self.keys(),
                        text,
                    });
                    self.view.page = "edit".into();
                    return;
                }
            }
            if key == Key::Enter {
                self.view.page = "discovery".into();
                return;
            }
        }
        if matches!(
            self.view.page.as_str(),
            "help" | "diagnostics" | "parameters"
        ) {
            match key {
                Key::Down => self.view.scroll += 1,
                Key::PageDown => self.view.scroll += 8,
                Key::Up => self.view.scroll = self.view.scroll.saturating_sub(1),
                Key::PageUp => self.view.scroll = self.view.scroll.saturating_sub(8),
                Key::Home => self.view.scroll = 0,
                Key::Char('?' | 'i' | 'P') => {
                    self.view.page = if self.view.exiting { "exit" } else { "main" }.into()
                }
                _ => {}
            }
            return;
        }
        match key {
            Key::Char('?') => {
                self.invalidate();
                self.view.page = "help".into();
                self.view.scroll = 0
            }
            Key::Char('i' | 'P') => {
                self.invalidate();
                self.view.page = if key == Key::Char('i') {
                    "diagnostics"
                } else {
                    "parameters"
                }
                .into();
                self.view.scroll = 0
            }
            Key::Up | Key::Down if !self.members.is_empty() => {
                self.invalidate();
                self.view.selected = if key == Key::Down {
                    (self.view.selected + 1) % self.members.len()
                } else {
                    (self.view.selected + self.members.len() - 1) % self.members.len()
                };
            }
            Key::Tab if !self.members.is_empty() => {
                let k = self.members[self.view.selected].key;
                self.cursors[k.0 as usize] = Some(k);
                self.invalidate();
                let target = 1 - k.0;
                let remembered = self.cursors[target as usize];
                if let Some(i) = remembered
                    .and_then(|id| self.members.iter().position(|m| m.key == id))
                    .or_else(|| self.members.iter().position(|m| m.key.0 == target))
                {
                    self.view.selected = i;
                }
            }
            Key::Char('g') if self.session.is_none() && !self.multi => {
                self.view.page = "parameters".into();
                self.view.scroll = 0;
            }
            Key::Char('j') if self.session.is_none() => {
                if let Some(m) = self.members.get(self.view.selected) {
                    let k = m.key;
                    self.picked.retain(|x| x.0 != k.0);
                    self.picked.insert(k);
                    self.say(format!(
                        "已选择 {} ID{}",
                        if k.0 == 0 { "A" } else { "B" },
                        k.1
                    ));
                }
            }
            Key::Enter if self.session.is_none() => self.try_open(),
            Key::Char('d') if self.session.is_none() => {
                if let Some(d) = self.discovery.as_mut() {
                    let rc = d.confirm(2);
                    self.say(format!(
                        "全通道FD采集请求 rc={rc}；断开线圈，无制动；请求不等于ACK"
                    ));
                }
            }
            Key::Char('R') if self.session.is_none() => {
                if self.discovery.is_none() {
                    self.startup_cancelled = false;
                    self.startup_acquired = false;
                    self.started = false;
                    self.failed = false;
                    return;
                }
                if let Some(d) = self.discovery.as_mut() {
                    let rc = d.restart();
                    if rc == 0 {
                        self.startup_cancelled = false;
                        self.startup_acquired = false;
                        self.members.clear();
                        self.groups.clear();
                        self.picked.clear();
                        self.cursors = [None, None];
                        self.ticket = 0;
                        self.view.selected = 0;
                    }
                    self.say(format!("重新发现请求 rc={rc}"));
                }
            }
            Key::Char(c) if self.session.is_some() => self.action_key(c),
            _ => {}
        }
    }
    fn action_key(&mut self, c: char) {
        if !self.multi && c == 'g' {
            self.invalidate();
            self.view.page = "parameters".into();
            return;
        }
        if !self.multi && matches!(c, 'j' | 'J' | 'k' | 'l') {
            self.say("此项仅多机入口支持；使用 --multi");
            return;
        }
        if matches!(c, 'g' | 'j' | 'J')
            && (self.bulk.is_some() || self.mode_pending.is_some() || !self.acquisition.is_empty())
        {
            self.say("批处理冻结成员；Esc取消未提交，已提交继续跟踪");
            return;
        }
        let keys = self.keys();
        let model = self
            .members
            .get(self.view.selected)
            .map(|m| m.key.0)
            .unwrap_or(0);
        if c == 'g' {
            self.invalidate();
            self.group = !self.group;
            self.say(if self.group {
                "同型号组：j选择/J全选；参数和目标作用于选中ID"
            } else {
                "单台模式"
            });
            return;
        }
        if c == 'j' && self.group {
            self.invalidate();
            let k = self.members[self.view.selected].key;
            if !self.groups.remove(&k) {
                self.groups.insert(k);
            }
            return;
        }
        if c == 'J' && self.group {
            self.invalidate();
            let all: Vec<_> = self
                .members
                .iter()
                .filter(|m| m.key.0 == model)
                .map(|m| m.key)
                .collect();
            let clear = all.iter().all(|k| self.groups.contains(k));
            for k in all {
                if clear {
                    self.groups.remove(&k);
                } else {
                    self.groups.insert(k);
                }
            }
            return;
        }
        if keys.is_empty() && !matches!(c, 'D' | 'u') {
            self.say("本型号未选组成员；j选入当前台/J全选");
            return;
        }
        if self.close_started {
            self.say("原生清理已准入；等待资源回收，不重复提交");
            return;
        }
        if matches!(c, 'u' | 'D') && self.inflight() {
            self.say("已有在途操作；保留原回执，本次采集/释放未提交；停止/退出仍可用");
            return;
        }
        if c == 'u' && self.view.exiting {
            self.invalidate();
            let rc = self.session.as_mut().unwrap().release_unknown(2);
            self.record("release_unknown", json!({"rc":rc}));
            self.say(format!(
                "释放未知通信 rc={rc}；电机物理停止/失能未知，可能继续运行或保持"
            ));
            if rc == 0 {
                self.close_started = true;
                self.unknown_closed = true;
            }
            return;
        }
        if c == 'D' && !self.multi {
            self.say("D仅多机全部B采集；双轴入口用d显式失能采集本台");
            return;
        }
        if c == 'D' {
            self.invalidate();
            self.acquire_all();
            return;
        }
        if self.bulk.is_some()
            || self.review.is_some()
            || self.mode_pending.is_some()
            || !self.acquisition.is_empty()
        {
            self.say("有在途操作；等待终态，空格停止/Esc取消后续/q退出");
            return;
        }
        if self.failed && !matches!(c, 'd' | '!') {
            self.say("结果未知；本会话禁止新运动或参数，可停止/d/D/q/u");
            return;
        }
        if c == 'h' && self.opts.debug && model == 1 {
            self.submit_mode(keys, None);
            return;
        }
        if "rpsalctnkw".contains(c) {
            if model == 1 && matches!(c, 'c' | 't' | 'n') {
                self.say("此项仅A支持；B协议没有改ID命令");
                return;
            }
            if c == 'n' && self.group {
                self.say("请切单台修改ID；总线只连接本台电机，断电后生效");
                return;
            }
            if c == 'k' && model == 0 {
                self.say("Kp/Kd仅B支持");
                return;
            }
            if c == 'l' && model == 1 && self.opts.debug {
                self.say("B调试：软件限位关闭；协议角度编码范围仍有效");
                return;
            }
            if model == 1
                && matches!(c, 's' | 'w')
                && (!self.opts.debug
                    || keys.iter().any(|k| {
                        self.session
                            .as_ref()
                            .unwrap()
                            .motion_mode(k.1)
                            .map(|v| v.mode != 1)
                            .unwrap_or(true)
                    }))
            {
                self.say("B原生位置无速度上限；调试可先h切主机步进");
                return;
            }
            self.invalidate();
            let mut text = String::new();
            if c == 'k' {
                match self.session.as_ref().unwrap().tuning(model, keys[0].1) {
                    Ok(t) => {
                        text = if self.opts.debug {
                            format!("{},{}", t.kp, t.kd)
                        } else {
                            format!("{},{},{}", t.kp, t.kd, t.torque_limit_nm)
                        }
                    }
                    Err(e) => {
                        self.fault(e);
                        return;
                    }
                }
            }
            if model == 1 && matches!(c, 's' | 'w') {
                if let Ok(m) = self.session.as_ref().unwrap().motion_mode(keys[0].1) {
                    text = format!(
                        "{}",
                        if c == 's' {
                            m.speed_deg_s
                        } else {
                            m.max_step_deg
                        }
                    );
                }
            }
            self.edit = Some(Edit {
                kind: c,
                keys,
                text,
            });
            self.view.page = "edit".into();
            return;
        }
        match c {
            'f' | 'b' => {
                let steps: Vec<_> = keys
                    .iter()
                    .filter_map(|k| self.members.iter().find(|m| m.key == *k).map(|m| m.step))
                    .collect();
                if steps.iter().any(|v| *v != steps[0]) {
                    self.say("组选步长混合；先a设置");
                } else {
                    self.motion(keys, true, steps[0] * if c == 'f' { 1. } else { -1. });
                }
            }
            'e' => {
                let capture = model == 1
                    && keys.iter().any(|k| {
                        self.members
                            .iter()
                            .any(|m| m.key == *k && m.snapshot.state.fresh == 0)
                    });
                self.start_bulk(
                    keys,
                    Operation::Action(if capture { ENABLE_WITH_CAPTURE } else { ENABLE }, 0.),
                );
            }
            'd' | 'v' => {
                self.start_bulk(
                    keys,
                    Operation::Action(if c == 'd' { DISABLE } else { RESET }, 0.),
                );
            }
            'm' => self.start_bulk(
                keys,
                Operation::Action(
                    if model == 1 {
                        MECHANICAL_ZERO_WITH_CAPTURE
                    } else {
                        MECHANICAL_ZERO
                    },
                    0.,
                ),
            ),
            'z' => self.start_bulk(keys, Operation::Action(ZERO, 0.)),
            '!' => self.start_bulk(keys, Operation::Action(ACK_ALARM, 0.)),
            'R' => self.say("r/p输入后Enter直接执行；无需R"),
            _ => {}
        }
    }
    fn restore_rejected(&mut self) {
        if let Some(e) = self.rejected_edit.take() {
            self.edit = Some(e);
            self.view.page = "edit".into();
        }
    }
    fn finish_edit(&mut self) {
        let e = self.edit.clone().unwrap();
        if let Some(field) = self.config_edit.clone() {
            let Ok(x) = e.text.parse::<f64>() else {
                self.say("请输入有限数值");
                return;
            };
            if !x.is_finite()
                || (!field.starts_with("min_") && !field.starts_with("max_") && x <= 0.)
            {
                self.say("参数须有限，比例/增益/速度/扭矩须正数");
                return;
            }
            let mut next = self.opts.config.clone();
            next[&field] = json!(x);
            if next["min_mm"].as_f64() >= next["max_mm"].as_f64()
                || next["min_deg"].as_f64() >= next["max_deg"].as_f64()
            {
                self.say("下限须小于上限；配置未修改");
                return;
            }
            self.opts.config = next;
            self.edit = None;
            self.config_edit = None;
            self.view.page = "parameters".into();
            self.say("本次会话启动配置已更新；尚未打开控制、不写硬件；Esc回发现核对ID");
            return;
        }

        if e.keys != self.keys() {
            self.invalidate();
            self.say("对象变化；本次未提交");
            return;
        }
        let v: Result<Vec<f64>, _> = e.text.split(',').map(str::parse::<f64>).collect();
        let Ok(v) = v else {
            self.say("请输入有限数值；多个值用逗号分隔");
            return;
        };
        if v.iter().any(|v| !v.is_finite()) {
            self.say("请输入有限数值");
            return;
        }
        let x = v[0];
        let model = e.keys[0].0;
        if matches!(e.kind, 's' | 'a' | 'c' | 'w') && x <= 0. {
            self.say("速度/步长/比例须大于零");
            return;
        }
        match e.kind {
            'r' | 'p' if v.len() == 1 => {
                self.edit = None;
                self.motion(e.keys.clone(), e.kind == 'r', x);
                if self.review.is_some() {
                    self.rejected_edit = Some(e);
                } else {
                    self.edit = Some(e);
                    self.view.page = "edit".into();
                }
            }
            'a' | 's' if v.len() == 1 && !(model == 1 && e.kind == 's') => {
                self.invalidate();
                for k in e.keys {
                    if let Some(m) = self.members.iter_mut().find(|m| m.key == k) {
                        if e.kind == 'a' {
                            m.step = x
                        } else {
                            m.speed = x
                        }
                    }
                    self.save(
                        k,
                        if e.kind == 'a' {
                            json!({"step":x})
                        } else {
                            json!({"speed_mm_s":x})
                        },
                    );
                }
                self.view.page = "main".into();
                self.say("主机设置已应用；持久写入等待回执；下次新目标使用，已在途轨迹不变");
            }
            's' | 'w' if model == 1 && v.len() == 1 => {
                self.edit = None;
                self.submit_mode(e.keys, Some((e.kind, x)));
            }
            'l' if v.len() == 2 && v[0] != v[1] => {
                self.edit = None;
                self.start_bulk(e.keys, Operation::Range(v[0].min(v[1]), v[0].max(v[1])));
            }
            't' if v.len() == 2 && v.iter().all(|x| *x > 0.) => {
                self.edit = None;
                self.start_bulk(e.keys, Operation::Profile(v[0], v[1]));
            }
            'k' if v.len() == if self.opts.debug { 2 } else { 3 } => {
                self.edit = None;
                self.start_bulk(e.keys, Operation::Tuning(v[0], v[1], v.get(2).copied()));
            }
            'c' if v.len() == 1 => {
                self.edit = None;
                self.start_bulk(e.keys, Operation::Action(CALIBRATE, x));
            }
            'n' if v.len() == 1 && x.fract() == 0. && (1.0..=127.0).contains(&x) => {
                self.edit = None;
                self.start_bulk(e.keys, Operation::Node(x as u32));
            }
            _ => self.say("格式无效；范围/加减速用两个数，Kp/Kd按页面格式输入"),
        }
    }
    fn save(&mut self, k: Id, v: Value) {
        if let Some(state) = self.state.as_mut() {
            if let Err(e) = state.update(k.0, k.1, &v) {
                self.view.alert = format!("参数落盘失败：{e}");
            }
        }
    }
    fn motion(&mut self, keys: Vec<Id>, relative: bool, value: f64) {
        if self.failed || self.view.exiting {
            return;
        }
        self.invalidate();
        if self.failed {
            return;
        }
        self.ticket += 1;
        let ticket = self.ticket;
        let model = keys[0].0;
        let epoch = self.cancel_epoch.load(Ordering::Acquire);
        let created = Self::monotonic_us();
        for k in &keys {
            self.targets.remove(k);
        }
        let mut request = Km3LiftMultiReviewRequest::default();
        request.model = model;
        request.ticket = ticket;
        request.count = keys.len() as u32;
        for (i, k) in keys.iter().enumerate() {
            let m = self.members.iter().find(|m| m.key == *k).unwrap();
            request.targets[i] = Km3LiftMultiTarget {
                id: k.1,
                relative: relative as u32,
                value,
                speed: m.speed,
            };
        }
        for k in &keys {
            let m = self.members.iter().find(|m| m.key == *k).unwrap();
            self.targets.insert(
                *k,
                Target {
                    ticket,
                    created,
                    requested: if relative {
                        m.snapshot.state.position + value
                    } else {
                        value
                    },
                    submitted: false,
                },
            );
        }
        let s = self.session.as_mut().unwrap();
        let rc = if self.multi {
            s.review(&request)
        } else {
            s.request(
                model,
                keys[0].1,
                if relative {
                    REVIEW_RELATIVE
                } else {
                    REVIEW_ABSOLUTE
                },
                value,
                request.targets[0].speed,
                0,
            )
        };
        self.record(
            "review_submitted",
            json!({"ids":keys,"ticket":ticket,"relative":relative,"value":value,"rc":rc}),
        );
        if rc == 0 {
            self.review = Some(Review {
                epoch,
                ready_seen: false,
                model,
                ticket,
                keys,
                started: Instant::now(),
            });
            self.say("原生检查中；停止/Esc/缩小/退出撤销执行权限");
        } else {
            self.say(format!("检查未入队 rc={rc}；不自动重试"));
        }
        self.view.page = "main".into();
    }
    fn inflight(&self) -> bool {
        self.bulk.is_some()
            || self.review.is_some()
            || self.mode_pending.is_some()
            || !self.acquisition.is_empty()
            || self.execution.is_some()
    }
    fn start_bulk(&mut self, keys: Vec<Id>, operation: Operation) {
        if self.bulk.is_some() {
            self.say("已有逐台提交在途；保留原回执，本次未提交");
            return;
        }
        if keys.is_empty() {
            self.say("操作范围为空，本次未提交");
            return;
        }
        if let Err(e) = self.preflight(&keys, &operation) {
            self.say(e);
            return;
        }
        self.invalidate();
        self.bulk = Some(Bulk {
            keys,
            operation,
            index: 0,
            baseline: None,
            started: Instant::now(),
            cancel: false,
        });
        self.view.page = if self.view.exiting { "exit" } else { "main" }.into();
        self.poll_bulk();
    }
    fn preflight(&self, keys: &[Id], op: &Operation) -> Result<(), String> {
        for k in keys {
            let m = self
                .members
                .iter()
                .find(|m| m.key == *k)
                .ok_or("冻结ID已不属于本会话")?;
            let v = &m.snapshot.state;
            match op {
                Operation::Range(a, b) => {
                    let tolerance = if k.0 == 0 { 0.01 } else { 0. };
                    if !a.is_finite()
                        || !b.is_finite()
                        || a >= b
                        || v.fresh == 0
                        || v.moving != 0
                        || v.position < *a - tolerance
                        || v.position > *b + tolerance
                        || (k.0 == 1 && m.snapshot.motion.stationary_observed == 0)
                    {
                        return Err(format!("ID{} 范围[{a},{b}]未提交：原始位置{}，须新鲜静止且包含当前位置（B须稳定观察）",k.1,v.position));
                    }
                }
                Operation::Profile(a, b) => {
                    if k.0 != 0 || !a.is_finite() || !b.is_finite() || *a <= 0. || *b <= 0. {
                        return Err("加减速须A轴有限正数；全部未提交".into());
                    }
                }
                Operation::Tuning(kp, kd, t) => {
                    if k.0 != 1
                        || !kp.is_finite()
                        || !kd.is_finite()
                        || *kp <= 0.
                        || *kp > 500.
                        || *kd <= 0.
                        || *kd > 5.
                        || (*kp / 500. * 65535. + 0.5).floor() == 0.
                        || (*kd / 5. * 65535. + 0.5).floor() == 0.
                        || t.map(|t| !t.is_finite() || t <= 0. || t > 100.)
                            .unwrap_or(false)
                    {
                        return Err(
                            "B增益范围(0,500]/(0,5]且编码非零；扭矩(0,100]，全部未提交".into()
                        );
                    }
                }
                Operation::Node(id) => {
                    if keys.len() != 1
                        || k.0 != 0
                        || *id == k.1
                        || self.members.iter().any(|m| m.key == (0, *id))
                    {
                        return Err("新ID与工作集重复或未改变；全部未提交".into());
                    }
                }
                _ => {}
            }
            if let Operation::Action(a, _) = op {
                if *a == RESET {
                    let f = self.session.as_ref().unwrap().fault(k.0, k.1)?;
                    if f.transport_quarantined != 0
                        || v.online == 0 && matches!(v.error, 2001 | 2003 | 2004)
                    {
                        return Err(format!(
                            "ID{}通信不可用，状态未知；清错不能修复USB，本次未提交",
                            k.1
                        ));
                    }
                }
                if matches!(*a, ENABLE | ENABLE_WITH_CAPTURE) {
                    let f = self.session.as_ref().unwrap().fault(k.0, k.1)?;
                    if f.valid != 0
                        && (f.device_fault != 0 || f.active_alarm != 0 || f.motion_blocked != 0)
                    {
                        return Err(format!(
                            "ID{} 当前报警/故障阻止使能；v手动清错，未自动FD/使能",
                            k.1
                        ));
                    }
                }
            }
        }
        Ok(())
    }
    fn submit_mode(&mut self, keys: Vec<Id>, change: Option<(char, f64)>) {
        let mut request = Km3LiftBMotionModeRequest::default();
        request.count = keys.len() as u32;
        let mut baseline = vec![];
        let mut all_step = true;
        for k in &keys {
            match self.session.as_ref().unwrap().motion_mode(k.1) {
                Ok(m) => all_step &= m.mode == 1,
                Err(e) => {
                    self.fault(e);
                    return;
                }
            }
        }
        for (i, k) in keys.iter().enumerate() {
            let m = self.session.as_ref().unwrap().motion_mode(k.1).unwrap();
            baseline.push((k.1, m.completion));
            request.members[i] = Km3LiftBMotionModeMember {
                id: k.1,
                mode: if change.is_none() {
                    if all_step {
                        0
                    } else {
                        1
                    }
                } else {
                    m.mode
                },
                speed_deg_s: if let Some(('s', v)) = change {
                    v
                } else {
                    m.speed_deg_s
                },
                max_step_deg: if let Some(('w', v)) = change {
                    v
                } else {
                    m.max_step_deg
                },
            };
        }
        self.invalidate();
        let rc = self.session.as_mut().unwrap().set_motion_mode(&request);
        if rc == 0 {
            self.mode_pending = Some(ModePending {
                baselines: baseline,
                started: Instant::now(),
            });
        }
        self.view.page = "main".into();
        self.say(format!(
            "B模式/步进设置 rc={rc}；等待共同终态，不运动、不自动重试"
        ));
    }
    fn action_label(action: u32) -> &'static str {
        match action {
            ENABLE => "使能",
            DISABLE => "失能/断线圈",
            ZERO => "会话零",
            RESET => "手动清错",
            CALIBRATE => "比例标定",
            MECHANICAL_ZERO | MECHANICAL_ZERO_WITH_CAPTURE => "机械设零",
            ACK_ALARM => "报警确认",
            ENABLE_WITH_CAPTURE => "采集后使能",
            SET_RANGE => "软件范围配置",
            SET_PROFILE => "加减速配置",
            CONFIGURE_NODE_ID => "改ID",
            SET_P65_TUNING => "B增益配置",
            _ => "设备操作",
        }
    }
    fn poll_bulk(&mut self) {
        let Some(mut b) = self.bulk.take() else {
            return;
        };
        if b.index >= b.keys.len() {
            self.say("逐台操作已完成；各台结果见列表/诊断");
            return;
        }
        let k = b.keys[b.index];
        let action = match b.operation {
            Operation::Action(a, _) => a,
            Operation::Range(..) => SET_RANGE,
            Operation::Profile(..) => SET_PROFILE,
            Operation::Tuning(..) => SET_P65_TUNING,
            Operation::Node(..) => CONFIGURE_NODE_ID,
        };
        if let Some(base) = b.baseline {
            let result = if action == MECHANICAL_ZERO_WITH_CAPTURE {
                self.session.as_ref().unwrap().snapshot(k.0, k.1).map(|s| {
                    let z = s.zero_operation;
                    if z.active == 0 && z.stage == 6 {
                        (z.operation_seq, z.error)
                    } else {
                        (0, 0)
                    }
                })
            } else {
                self.session
                    .as_ref()
                    .unwrap()
                    .action_result(k.0, k.1, action)
            };
            match result {
                Ok((seq, rc)) if seq > base => {
                    let mut ok = rc == 0;
                    let mut message = format!(
                        "{} ID{} {}终态 rc={rc}",
                        if k.0 == 0 { "A" } else { "B" },
                        k.1,
                        Self::action_label(action)
                    );
                    if action == RESET && ok {
                        let fresh = self.session.as_ref().unwrap().snapshot(k.0, k.1);
                        let fault = self.session.as_ref().unwrap().fault(k.0, k.1);
                        let recovered = match (fresh, fault) {
                            (Ok(v), Ok(f)) => {
                                v.state.fresh != 0
                                    && v.state.busy == 0
                                    && f.valid != 0
                                    && f.fresh != 0
                                    && f.device_fault == 0
                                    && f.active_alarm == 0
                                    && f.motion_blocked == 0
                                    && f.transport_quarantined == 0
                                    && (k.0 == 1 || v.state.enabled == 0)
                            }
                            _ => false,
                        };
                        if !recovered {
                            if b.started.elapsed() < Duration::from_secs(5) {
                                self.bulk = Some(b);
                                return;
                            }
                            ok = false;
                            message =
                                "清错终态已到但新鲜健康状态未确认；结果未知，后续未提交，不重发"
                                    .into();
                        }
                    }
                    if action == MECHANICAL_ZERO_WITH_CAPTURE {
                        let z = self.session.as_ref().unwrap().snapshot(k.0, k.1);
                        match z {
                            Ok(s) => {
                                let z = s.zero_operation;
                                if z.active != 0 {
                                    self.bulk = Some(b);
                                    return;
                                }
                                ok &= z.zero_readback_confirmed != 0;
                                message = if ok {
                                    "机械零反馈已读回；掉电保持待验证".into()
                                } else {
                                    format!(
                                        "机械零结果未知/失败 error={} EF准入={} EFphase={}；不重发",
                                        z.error, z.ef_admitted, z.ef_phase
                                    )
                                }
                            }
                            Err(e) => {
                                self.fault(e);
                                ok = false;
                            }
                        }
                    }
                    if action == MECHANICAL_ZERO && ok {
                        let s = self.session.as_ref().unwrap().snapshot(k.0, k.1);
                        ok = s
                            .as_ref()
                            .map(|s| {
                                s.state.fresh != 0
                                    && s.state.enabled == 0
                                    && s.state.busy == 0
                                    && s.state.position.abs() < 0.01
                            })
                            .unwrap_or(false);
                        message = if ok {
                            "机械零反馈已读回；掉电保持待验证".into()
                        } else {
                            "A机械零命令完成；等待新鲜失能零位读回，结果未知".into()
                        };
                    }
                    if action == CONFIGURE_NODE_ID {
                        if let Ok(n) = self.session.as_ref().unwrap().node_id_operation(k.0, k.1) {
                            message=format!("改ID {}→{} 写尝试{} ACK{} 读回{} 保存ACK{}；断电生效/保持待验证，控制冻结{}",n.old_id,n.new_id,n.id_write_attempted,n.id_write_ack,n.id_readback_confirmed,n.save_ack,n.controls_frozen);
                        }
                    }
                    if let Some(m) = self.members.iter_mut().find(|m| m.key == k) {
                        m.receipt = message.clone();
                    }
                    self.record("member_terminal",json!({"model":k.0,"id":k.1,"action":action,"completion":seq,"rc":rc,"message":message}));
                    self.say(message);
                    if !ok {
                        self.say(format!(
                            "ID{}失败或Unknown；后续ID {:?}未提交，不重发",
                            k.1,
                            &b.keys[b.index + 1..]
                        ));
                        return;
                    }
                    let persisted=match b.operation{Operation::Range(..)=>self.session.as_ref().unwrap().effective_config(k.0,k.1).ok().map(|v|json!({"minimum":v.minimum,"maximum":v.maximum})),Operation::Profile(..)=>self.session.as_ref().unwrap().profile(k.0,k.1).ok().map(|v|json!({"acceleration_mm_s2":v.acceleration_mm_s2,"deceleration_mm_s2":v.deceleration_mm_s2})),Operation::Tuning(..)=>self.session.as_ref().unwrap().tuning(k.0,k.1).ok().map(|v|json!({"kp":v.kp,"kd":v.kd,"torque_limit_nm":v.torque_limit_nm})),Operation::Action(CALIBRATE,_)=>self.session.as_ref().unwrap().effective_config(k.0,k.1).ok().map(|v|json!({"scale":v.scale})),_=>None};
                    if let Some(v) = persisted {
                        self.save(k, v)
                    }
                    b.index += 1;
                    b.baseline = None;
                    if b.cancel {
                        self.say(format!(
                            "已取消后续ID {:?}；已提交成员终态保留",
                            &b.keys[b.index..]
                        ));
                        return;
                    }
                    b.started = Instant::now();
                    self.bulk = Some(b);
                    return;
                }
                Ok(_) => {}
                Err(e) => {
                    self.fault(e);
                    return;
                }
            }
            if b.started.elapsed() > Duration::from_secs(5) {
                self.view.result = format!(
                    "ID{}等待终态超时，结果未知；继续跟踪，不重发，空格/q仍可用",
                    k.1
                );
                b.cancel = true;
            }
            self.bulk = Some(b);
            return;
        }
        if b.cancel {
            self.say(format!("后续ID {:?}已取消，未提交", &b.keys[b.index..]));
            return;
        }
        let s = self.session.as_mut().unwrap();
        let baseline = match if action == MECHANICAL_ZERO_WITH_CAPTURE {
            s.snapshot(k.0, k.1)
                .map(|v| (v.zero_operation.operation_seq, 0))
        } else {
            s.action_result(k.0, k.1, action)
        } {
            Ok((v, _)) => v,
            Err(e) => {
                self.fault(e);
                return;
            }
        };
        let rc = match b.operation {
            Operation::Action(a, v) => s.request(
                k.0,
                k.1,
                a,
                v,
                1.,
                if matches!(a, 3 | 5 | 10 | 14 | 15) {
                    2
                } else {
                    0
                },
            ),
            Operation::Range(a, z) => s.set_range(k.0, k.1, a, z),
            Operation::Profile(a, d) => {
                let mut v = Km3LiftProfileConfig::default();
                v.acceleration_mm_s2 = a;
                v.deceleration_mm_s2 = d;
                s.set_profile(k.0, k.1, &v)
            }
            Operation::Tuning(kp, kd, t) => {
                let old = match s.tuning(k.0, k.1) {
                    Ok(v) => v,
                    Err(e) => {
                        self.fault(e);
                        return;
                    }
                };
                let mut v = Km3LiftP65Tuning::default();
                v.kp = kp;
                v.kd = kd;
                v.torque_limit_nm = t.unwrap_or(old.torque_limit_nm);
                s.set_tuning(k.0, k.1, &v)
            }
            Operation::Node(id) => {
                let mut v = Km3LiftNodeIdRequest::default();
                v.old_id = k.1;
                v.new_id = id;
                v.confirmations = 2;
                v.single_motor_confirmed = 1;
                s.configure_node_id(k.0, k.1, &v)
            }
        };
        self.record(
            "member_submitted",
            json!({"model":k.0,"id":k.1,"action":action,"baseline":baseline,"rc":rc}),
        );
        if rc != 0 {
            self.say(format!(
                "ID{} {}未入队 rc={rc}；后续ID {:?}未提交，不重试",
                k.1,
                Self::action_label(action),
                &b.keys[b.index + 1..]
            ));
            return;
        }
        b.baseline = Some(baseline);
        b.started = Instant::now();
        self.say(format!(
            "ID{} {}已入队，等待本次终态",
            k.1,
            Self::action_label(action)
        ));
        self.bulk = Some(b);
    }
    fn discovery_config(transport: Km3LiftConfig, scenario: u32) -> Km3LiftDiscoveryConfig {
        crate::runtime::discovery_config(transport, scenario)
    }
    fn discovery_phase(phase: u32) -> &'static str {
        match phase {
            1 => "扫描中",
            2 => "等待可靠承托后显式FD采集",
            3 => "发现完成",
            4 => "发现已取消",
            5 => "发现失败",
            _ => "发现状态未知",
        }
    }
    fn close_guard(guard: u32) -> &'static str {
        match guard {
            0 => "资源边界检查",
            1 => "等待队列清空",
            2 => "等待主机在途操作",
            3 => "B仍使能，可靠承托后d断线圈",
            4 => "反馈过期/未知，核对后显式d或u",
            5 => "仍有运动反馈",
            6 => "尚不满足未知通信释放边界",
            7 => "原生资源清理中",
            _ => "关闭阻挡未知",
        }
    }
    fn initialize(&mut self) -> Result<(), String> {
        let path = self
            .opts
            .state_file
            .clone()
            .unwrap_or_else(|| "/data/km3/hwtools/lift-bench-state.json".into());
        if self.opts.state_file.is_some() || (!self.opts.mock && self.multi) {
            self.state = Some(MemberState::load(&path).map_err(|e| e.to_string())?);
        }
        let log = SessionLog::new(&self.opts).map_err(|e| e.to_string())?;
        let dir = log.directory().to_owned();
        self.log = Some(log);
        if let Some(log) = self.log.as_mut() {
            log.write_session(&json!({"config":self.opts.config,"mock":self.opts.mock,"multi":self.multi,"debug":self.opts.debug,"interaction_policy":"direct"})).map_err(|e|e.to_string())?;
        }
        let n = Native::load(&self.opts.library)?;
        let config =
            crate::native::make_config(&self.opts.config, &dir, self.opts.mock, &self.opts.helper)?;
        let d = Self::discovery_config(config, self.opts.scenario);
        self.discovery = Some(n.discover(&d)?);
        self.native = Some(n);
        self.view.connection = "正在发现：回包不等于控制就绪".into();
        if let Some(state) = self.state.as_ref() {
            let metadata = json!({"settings_schema":1,"path":state.path,"sha256":state.sha256});
            self.record("member_settings_loaded", metadata);
        }
        self.record(
            "discovery_started",
            json!({"mock":self.opts.mock,"multi":self.multi}),
        );
        Ok(())
    }
    fn poll_discovery(&mut self) {
        let Some(d) = self.discovery.as_ref() else {
            return;
        };
        let snap = match d.poll() {
            Ok(s) => s,
            Err(e) => {
                self.fault(e);
                return;
            }
        };
        self.view.connection = format!(
            "{} A候选{} B候选{} 耗时{}ms rc={}",
            Self::discovery_phase(snap.phase),
            snap.a_candidates,
            snap.b_candidates,
            snap.elapsed_ms,
            snap.error
        );
        let selected = self.members.get(self.view.selected).map(|m| m.key);
        let mut ids = vec![];
        for n in snap.nodes {
            if n.state == 2 {
                ids.push((0, n.node_id));
            }
        }
        for j in snap.joints {
            if j.observed != 0 {
                ids.push((1, j.joint_id));
            }
        }
        if !self.started || self.session.is_none() {
            for k in ids {
                if !self.members.iter().any(|m| m.key == k) {
                    let values = self
                        .state
                        .as_ref()
                        .map(|s| s.member(k.0, k.1))
                        .unwrap_or(json!({}));
                    self.members.push(Member {
                        key: k,
                        snapshot: Km3LiftMultiMemberSnapshot::default(),
                        fault: None,
                        speed: values["speed_mm_s"].as_f64().unwrap_or(1.),
                        step: values["step"]
                            .as_f64()
                            .unwrap_or(if k.0 == 0 { 0.1 } else { 0.2 }),
                        receipt: "候选：协议特征不证明厂家型号".into(),
                    });
                    self.groups.insert(k);
                }
            }
            self.members.sort_by_key(|m| m.key);
            if let Some(k) = selected {
                if let Some(i) = self.members.iter().position(|m| m.key == k) {
                    self.view.selected = i;
                }
            }
        }
        if self.view.exiting {
            let d = self.discovery.as_mut().unwrap();
            let _ = d.cancel();
            let rc = d.close();
            if rc == 0 && d.destroy().is_ok() {
                self.discovery = None;
                self.view.done = true;
            }
            return;
        }
        if snap.error != 0 {
            self.view.alert = format!("发现失败 rc={}；保留候选取证，R显式重扫", snap.error);
        }
        if snap.phase == 3
            && snap.error == 0
            && self.discovery.as_ref().unwrap().ready()
            && self.multi
        {
            self.try_open();
        }
    }
    fn try_open(&mut self) {
        if self.session.is_some() || self.failed || self.view.exiting {
            return;
        }
        let Some(d) = self.discovery.as_ref() else {
            return;
        };
        let snap = match d.poll() {
            Ok(v) => v,
            Err(e) => {
                self.fault(e);
                return;
            }
        };
        if snap.phase != 3 || snap.error != 0 || !d.ready() {
            self.say("尚未满足原生交接条件；B需d显式FD采集并可靠承托");
            return;
        }
        if self.members.is_empty() {
            self.say("未发现可用候选，不打开控制");
            return;
        }
        if self.members.iter().filter(|m| m.key.0 == 0).count() > 8
            || self.members.iter().filter(|m| m.key.0 == 1).count() > 6
        {
            self.fault("发现超出容量；不截断".into());
            return;
        }
        if !self.multi {
            for model in 0..2 {
                let candidates: Vec<_> = self
                    .members
                    .iter()
                    .filter(|m| m.key.0 == model)
                    .map(|m| m.key)
                    .collect();
                let configured = self.opts.config[if model == 0 { "node_a" } else { "joint_b" }]
                    .as_u64()
                    .unwrap_or(0) as u32;
                let chosen = self
                    .picked
                    .iter()
                    .find(|k| k.0 == model)
                    .copied()
                    .or_else(|| candidates.iter().find(|k| k.1 == configured).copied())
                    .or_else(|| {
                        if candidates.len() == 1 {
                            Some(candidates[0])
                        } else {
                            None
                        }
                    });
                if let Some(k) = chosen {
                    self.picked.insert(k);
                } else if !candidates.is_empty() {
                    if let Some(k) = self
                        .members
                        .get(self.view.selected)
                        .map(|m| m.key)
                        .filter(|k| k.0 == model)
                    {
                        self.picked.retain(|id| id.0 != model);
                        self.picked.insert(k);
                        self.say(format!(
                            "已选择 {} ID{}；Tab核对其他型号，再Enter打开",
                            if model == 0 { "A" } else { "B" },
                            k.1
                        ));
                    } else {
                        self.say("仍有型号多候选未选择；Tab切该型号，上下选择后Enter锁定");
                    }
                    return;
                }
            }
        }
        let dir = self.log.as_ref().unwrap().directory();
        let mut config = match crate::native::make_config(
            &self.opts.config,
            dir,
            self.opts.mock,
            &self.opts.helper,
        ) {
            Ok(v) => v,
            Err(e) => {
                self.fault(e);
                return;
            }
        };
        let timeout = self.opts.config["b_arrival_timeout_ms"]
            .as_u64()
            .unwrap_or(30000) as u32;
        let opening_epoch = self.cancel_epoch.load(Ordering::Acquire);
        let result = if self.multi {
            let mut c = Km3LiftMultiConfig::default();
            c.transport = config;
            let mut initial = Km3LiftMultiInitialOptions::default();
            for m in &self.members {
                let (model, id) = m.key;
                let v = self
                    .state
                    .as_ref()
                    .map(|s| s.member(model, id))
                    .unwrap_or(json!({}));
                let row = Km3LiftMultiMemberConfig {
                    id,
                    reserved: 0,
                    scale: v["scale"].as_f64().unwrap_or(if model == 0 {
                        config.mm_per_rev
                    } else {
                        1.
                    }),
                    minimum: v["minimum"].as_f64().unwrap_or(if model == 0 {
                        config.min_mm
                    } else {
                        config.min_deg
                    }),
                    maximum: v["maximum"].as_f64().unwrap_or(if model == 0 {
                        config.max_mm
                    } else {
                        config.max_deg
                    }),
                };
                if model == 0 {
                    c.a[c.a_count as usize] = row;
                    c.a_count += 1;
                } else {
                    c.b[c.b_count as usize] = row;
                    c.b_count += 1;
                    c.powered_b_mask |= 1 << (id - 1);
                }
                let mut i = Km3LiftMultiInitialMember::default();
                i.model = model;
                i.id = id;
                let valid = if model == 0 {
                    if let (Some(a), Some(d)) = (
                        v["acceleration_mm_s2"].as_f64(),
                        v["deceleration_mm_s2"].as_f64(),
                    ) {
                        i.acceleration_mm_s2 = a;
                        i.deceleration_mm_s2 = d;
                        true
                    } else {
                        false
                    }
                } else {
                    if let (Some(kp), Some(kd), Some(t)) = (
                        v["kp"].as_f64(),
                        v["kd"].as_f64(),
                        v["torque_limit_nm"].as_f64(),
                    ) {
                        i.kp = kp;
                        i.kd = kd;
                        i.torque_limit_nm = t;
                        true
                    } else {
                        false
                    }
                };
                if valid {
                    initial.members[initial.count as usize] = i;
                    initial.count += 1;
                }
            }
            self.native.as_ref().unwrap().open_multi(
                &c,
                timeout,
                &initial,
                self.opts.debug,
                self.discovery.as_mut(),
            )
        } else {
            config.node_a = self
                .picked
                .iter()
                .find(|m| m.0 == 0)
                .map(|m| m.1)
                .unwrap_or(0);
            config.joint_b = self
                .picked
                .iter()
                .find(|m| m.0 == 1)
                .map(|m| m.1)
                .unwrap_or(0);
            // Dual ABI binds one ID per model. Freeze the actual selected identities.
            self.members
                .retain(|m| m.key == (0, config.node_a) || m.key == (1, config.joint_b));
            self.groups = self.members.iter().map(|m| m.key).collect();
            self.native
                .as_ref()
                .unwrap()
                .open_single(&config, timeout, self.discovery.as_mut())
        };
        match result {
            Ok(s) => {
                self.startup_epoch = opening_epoch;
                self.session = Some(s);
                if self.opts.debug {
                    match self.session.as_ref().unwrap().debug_policy() {
                        Ok(p)
                            if p.software_position_limits_enabled == 0
                                && p.host_torque_limit_enabled == 0 => {}
                        Ok(_) => {
                            self.fault("B调试原生策略不符，保留owner".into());
                            return;
                        }
                        Err(e) => {
                            self.fault(e);
                            return;
                        }
                    }
                }
                self.publish_working_set();
                self.view.selected = 0;
                self.view.page = "main".into();
                self.view.connection = "已建立owner；连接状态以真实反馈为准".into();
                self.say("控制会话已建立；核对每台ID与软件范围，空格停止/q退出");
                if let Some(d) = self.discovery.as_mut() {
                    if d.close() == 0 && d.destroy().is_ok() {
                        self.discovery = None;
                    }
                }
            }
            Err(e) => self.fault(e),
        }
    }
    fn publish_working_set(&mut self) {
        let Some(s) = self.session.as_ref() else {
            return;
        };
        let mut rows = json!({"0":[],"1":[]});
        let mut saved = json!({});
        for m in &self.members {
            let k = m.key;
            let mut row = json!({"id":k.1});
            if let Ok(c) = s.effective_config(k.0, k.1) {
                row["scale"] = json!(c.scale);
                row["minimum"] = json!(c.minimum);
                row["maximum"] = json!(c.maximum);
            }
            if k.0 == 1 {
                if let Ok(n) = s.native_position(k.0, k.1) {
                    if n.valid != 0 {
                        row["kp"] = json!(n.kp);
                        row["kd"] = json!(n.kd);
                        row["torque_limit_nm"] = json!(n.torque_limit_nm);
                    }
                }
            }
            rows[if k.0 == 0 { "0" } else { "1" }]
                .as_array_mut()
                .unwrap()
                .push(row);
            if let Some(state) = self.state.as_ref() {
                saved[format!("{}:{}", k.0, k.1)] = state.member(k.0, k.1);
            }
        }
        let actual = json!({"settings":self.opts.config,"members":rows,"member_settings":saved,"b_debug":self.opts.debug});
        if let Some(log) = self.log.as_mut() {
            if let Err(e) = log.publish_working_set(&self.opts, &rows, &actual) {
                self.view.alert = format!("会话元数据写入失败：{e}；保留原生owner");
            }
        }
    }
    fn acquire_all(&mut self) {
        if !self.acquisition.is_empty() {
            self.say("全部B采集已在途；本次不重发");
            return;
        }
        let mut pending = vec![];
        for m in self.members.iter().filter(|m| m.key.0 == 1) {
            match self
                .session
                .as_ref()
                .unwrap()
                .action_result(1, m.key.1, ACQUIRE_P65_DISABLED)
            {
                Ok((seq, _)) => pending.push((m.key, seq)),
                Err(e) => {
                    self.fault(e);
                    return;
                }
            }
        }
        if pending.is_empty() {
            self.say("没有已登记B，不采集");
            return;
        }
        self.ticket += 1;
        let rc = self
            .session
            .as_mut()
            .unwrap()
            .acquire_disabled(self.ticket, 2);
        self.record("p65_acquire_submitted",json!({"ids":pending.iter().map(|r|r.0.1).collect::<Vec<_>>(),"ticket":self.ticket,"rc":rc}));
        if rc == 0 {
            self.acquisition = pending;
        }
        self.say(format!(
            "全部已登记B断线圈采集 rc={rc}；须可靠承托，无机械制动；不自动重试"
        ));
    }
    fn poll_session(&mut self) {
        for i in 0..self.members.len() {
            let k = self.members[i].key;
            match self.session.as_ref().unwrap().snapshot(k.0, k.1) {
                Ok(s) => {
                    self.members[i].snapshot = s;
                    match self.session.as_ref().unwrap().fault(k.0, k.1) {
                        Ok(f) => self.members[i].fault = Some(f),
                        Err(e) => {
                            self.fault(e);
                            if self.view.exiting {
                                self.poll_close();
                            }
                            return;
                        }
                    }
                }
                Err(e) => {
                    self.fault(e);
                    if self.view.exiting {
                        self.poll_close();
                    }
                    return;
                }
            }
        }
        if !self.startup_acquired && self.cancel_epoch.load(Ordering::Acquire) != self.startup_epoch
        {
            self.startup_acquired = true;
            self.startup_cancelled = true;
            self.record(
                "startup_acquisition_cancelled",
                json!({"reason":"priority_epoch_changed"}),
            );
        }
        if !self.startup_acquired {
            self.startup_acquired = true;
            let b: Vec<_> = self.members.iter().filter(|m| m.key.0 == 1).collect();
            if b.iter().any(|m| m.snapshot.state.fresh == 0) {
                if self.multi {
                    self.acquire_all();
                } else {
                    let keys = b.iter().map(|m| m.key).collect();
                    self.start_bulk(keys, Operation::Action(DISABLE, 0.));
                }
            } else {
                self.record(
                    "startup_acquisition_satisfied",
                    json!({"source":"fresh_native_cache"}),
                );
            }
        }
        if !self.acquisition.is_empty() {
            let mut waiting = vec![];
            let pending = std::mem::take(&mut self.acquisition);
            for (k, base) in pending {
                match self
                    .session
                    .as_ref()
                    .unwrap()
                    .action_result(k.0, k.1, ACQUIRE_P65_DISABLED)
                {
                    Ok((seq, rc)) if seq > base => {
                        let msg = format!("ID{} 全B采集终态 rc={rc}；FD不是制动", k.1);
                        if let Some(m) = self.members.iter_mut().find(|m| m.key == k) {
                            m.receipt = msg.clone();
                        }
                        self.record("acquisition_terminal", json!({"id":k.1,"rc":rc}));
                        self.say(msg);
                    }
                    Ok(_) => waiting.push((k, base)),
                    Err(e) => self.fault(e),
                }
            }
            self.acquisition = waiting;
        }
        if let Some(mut r) = self.review.take() {
            if r.epoch != self.cancel_epoch.load(Ordering::Acquire) {
                self.invalidate();
                self.say("优先停止/取消已到达；旧检查执行权限撤销");
                return;
            }
            let mut ready = false;
            let mut error = 0;
            if self.multi {
                match self.session.as_ref().unwrap().group(r.model) {
                    Ok(g) => {
                        ready = g.review_ready != 0 && g.review_ticket == r.ticket;
                        error = g.error
                    }
                    Err(e) => self.fault(e),
                }
            } else {
                let s = &self
                    .members
                    .iter()
                    .find(|m| m.key == r.keys[0])
                    .unwrap()
                    .snapshot
                    .state;
                ready = s.review_ready != 0;
                error = s.error;
            }
            if self.failed {
                return;
            }
            if ready && !r.ready_seen {
                r.ready_seen = true;
                self.review = Some(r);
                return;
            }
            if ready {
                for k in &r.keys {
                    if let (Some(t), Some(m)) = (
                        self.targets.get_mut(k),
                        self.members.iter().find(|m| m.key == *k),
                    ) {
                        t.requested = m.snapshot.state.review_target;
                    }
                }
                // Consume authority BEFORE crossing FFI. Busy/error/exception never restores it.
                self.record(
                    "execute_intent",
                    json!({"model":r.model,"ids":r.keys,"ticket":r.ticket}),
                );
                if r.epoch != self.cancel_epoch.load(Ordering::Acquire) {
                    self.invalidate();
                    self.say("优先取消已到达，本次未执行");
                    return;
                }
                let s = self.session.as_mut().unwrap();
                let rc = if self.multi {
                    s.execute(r.model, r.ticket)
                } else {
                    s.request(r.model, r.keys[0].1, EXECUTE, 0., 1., 0)
                };
                self.record("execute_admission", json!({"ticket":r.ticket,"rc":rc}));
                if rc == 0 {
                    for k in &r.keys {
                        if let Some(t) = self.targets.get_mut(k) {
                            t.submitted = true;
                        }
                    }
                    self.execution = Some((r.model, r.ticket, r.keys));
                    self.say("目标执行已入队；等待设备到位反馈，主机发送不等于机械完成");
                } else {
                    self.say(format!("执行未入队 rc={rc}；本次意图已消费，不重试"));
                }
            } else if error != 0 {
                self.say(format!(
                    "原生检查拒绝 rc={error}；本次未执行，可修改输入重新提交"
                ));
                self.restore_rejected();
            } else if r.started.elapsed() > Duration::from_secs(30) {
                self.invalidate();
                self.say("检查超过30秒；结果未知，已撤执行权限，不自动执行");
            } else {
                self.review = Some(r);
            }
        }
        self.poll_bulk();
        if let Some(p) = self.mode_pending.take() {
            let mut done = true;
            let mut result = 0;
            for (id, base) in &p.baselines {
                match self.session.as_ref().unwrap().motion_mode(*id) {
                    Ok(m) => {
                        done &= m.completion > *base && m.pending == 0;
                        if m.result != 0 {
                            result = m.result
                        }
                    }
                    Err(e) => {
                        self.fault(e);
                        return;
                    }
                }
            }
            if done {
                self.say(format!("B模式共同终态 rc={result}；不代表运动到位"));
            } else {
                if p.started.elapsed() > Duration::from_secs(5) {
                    self.view.result = "B模式等待超时，结果未知；保留跟踪，不重试".into();
                }
                self.mode_pending = Some(p);
            }
        }
        if let Some((model, ticket, keys)) = self.execution.clone() {
            let mut done = true;
            for k in &keys {
                if self.multi {
                    match self.session.as_ref().unwrap().execution(k.0, k.1) {
                        Ok(e) if e.ticket == ticket => {
                            done &= e.phase >= 2;
                            let receipt = format!(
                                "ticket{} phase{} rc{} 组rc{} 触发ID{} 停止尝试{} rc{}",
                                ticket,
                                e.phase,
                                e.result,
                                e.group_error,
                                e.trigger_id,
                                e.stop_attempted,
                                e.stop_result
                            );
                            if let Some(m) = self.members.iter_mut().find(|m| m.key == *k) {
                                m.receipt = receipt;
                            }
                        }
                        _ => done = false,
                    }
                } else {
                    let s = &self.members.iter().find(|m| m.key == *k).unwrap().snapshot;
                    done &= s.state.busy == 0
                        && s.motion.trajectory_active == 0
                        && s.motion.stationary_observed != 0;
                }
            }
            if done {
                self.record(
                    "execution_terminal",
                    json!({"model":model,"ticket":ticket,"ids":keys}),
                );
                self.execution = None;
                self.say("本次执行已进入原生终态；逐台成功/失败/Unknown见诊断，不保证机械同步");
            }
        }
        if self.view.exiting {
            self.poll_close();
        }
    }
    fn poll_close(&mut self) {
        let Some(s) = self.session.as_mut() else {
            return;
        };
        let rc = s.close(); // Close itself guards and polls cleanup; it never confirms physical stop.
        if rc == 0 || s.resources_closed() {
            match s.destroy() {
                Ok(()) => {
                    self.unknown_closed |= rc != 0;
                    self.record(
                        "native_resources_closed",
                        json!({"unknown":rc!=0,"physical_stop_verified":false}),
                    );
                    self.session = None;
                    self.view.done = true;
                    self.view.connection = "原生资源已释放".into();
                    self.say(if rc == 0 {
                        "会话关闭完成；终端即将恢复"
                    } else {
                        "通信资源已释放（Unknown）；物理停止/失能与未确认命令仍未知，不自动重发"
                    });
                }
                Err(e) => {
                    self.view.result = format!("原生销毁未完成：{e}；保留owner");
                }
            }
        } else if self.multi {
            match self.session.as_ref().unwrap().close_status() {
                Ok(c) => {
                    if c.resources_closed != 0 {
                        match self.session.as_mut().unwrap().destroy() {
                            Ok(()) => {
                                self.session = None;
                                self.view.done = true;
                                self.view.connection = "原生资源已释放（Unknown）".into();
                                self.say(
                                    "通信资源已释放；物理停止/失能和未确认命令仍未知，不自动重发",
                                );
                            }
                            Err(e) => self.view.result = format!("资源已关闭但销毁失败：{e}"),
                        }
                        return;
                    }
                    self.close_started = c.cleanup_active != 0 || c.resources_closed != 0;
                    self.view.connection = format!(
                        "关闭等待 {} ID{}：{} rc{} 清理{}",
                        if c.model == 0 { "A" } else { "B" },
                        c.id,
                        Self::close_guard(c.guard),
                        c.result,
                        c.cleanup_active
                    );
                }
                Err(e) => self.fault(e),
            }
        } else {
            self.view.connection =
                format!("关闭等待 rc={rc}；B仍使能须可靠承托后d，反馈未知可u显式释放");
        }
    }
    pub fn tick(&mut self) {
        if self.view.done {
            self.finish_storage();
            return;
        }
        if let Some(l) = self.log.as_mut() {
            let status = l.status();
            if status["failed"].as_u64().unwrap_or(0) > 0
                || status["dropped"].as_u64().unwrap_or(0) > 0
            {
                let text = format!(
                    "日志写入异常：失败{} 丢弃{} {}",
                    status["failed"], status["dropped"], status["last_error"]
                );
                if !self.view.alert.contains("结果未知") {
                    self.view.alert = text;
                }
            }
        }
        let receipts = self.state.as_mut().map(|s| s.poll()).unwrap_or_default();
        for (rev, error) in receipts {
            if let Some(e) = error {
                self.view.alert = format!("设置revision{rev}落盘失败：{e}");
            } else {
                self.record("settings_persisted", json!({"revision":rev}));
            }
        }
        if !self.started {
            self.started = true;
            if self.startup_cancelled && !self.view.exiting {
                self.view.connection = "启动已取消；未打开发现或发送采集；R显式重新发现".into();
                self.refresh_view();
                return;
            }
            if self.view.exiting {
                self.view.done = true;
                return;
            }
            if let Err(e) = self.initialize() {
                self.fault(e);
                self.view.connection = "启动失败；q退出并清理已有owner".into();
            }
        }
        if self.session.is_some() {
            self.poll_session();
        } else if self.discovery.is_some() {
            self.poll_discovery();
        } else if self.view.exiting {
            self.view.done = true;
        }
        if self.view.done {
            self.finish_storage();
        }
        self.refresh_view();
    }
    fn finish_storage(&mut self) {
        let state_done = self.state.as_mut().map(|s| s.finish()).unwrap_or(true);
        let logs_done = self.log.as_mut().map(|s| s.finish()).unwrap_or(true);
        if !state_done || !logs_done {
            self.view.done = false;
            self.view.connection = "原生资源已释放；等待设置与日志写入回执".into();
        } else {
            if let Some(l) = self.log.as_mut() {
                let status = l.close();
                self.view.result = format!(
                    "{}；日志回执 {status}",
                    if self.unknown_closed {
                        "通信资源已释放，物理停止/失能仍未知"
                    } else {
                        "会话关闭完成"
                    }
                );
            }
        }
    }
    fn refresh_view(&mut self) {
        self.view.mode = if self.multi { "多电机" } else { "双轴" }.into();
        self.view.mock = self.opts.mock;
        self.view.debug = self.opts.debug;
        self.view.selected = self.view.selected.min(self.members.len().saturating_sub(1));
        let keys = self.keys();
        self.view.scope = if self.group {
            format!(
                "{} 组选 ID{:?}；光标只查看",
                self.members
                    .get(self.view.selected)
                    .map(|m| if m.key.0 == 0 {
                        "A / PMMP4010B"
                    } else {
                        "B / P65MAX-S"
                    })
                    .unwrap_or("未知"),
                keys.iter().map(|k| k.1).collect::<Vec<_>>()
            )
        } else {
            self.members
                .get(self.view.selected)
                .map(|m| {
                    format!(
                        "本台 {} ID{}",
                        if m.key.0 == 0 {
                            "A / PMMP4010B"
                        } else {
                            "B / P65MAX-S"
                        },
                        m.key.1
                    )
                })
                .unwrap_or_else(|| "候选发现中".into())
        };
        self.view.motors = self
            .members
            .iter()
            .map(|m| {
                let s = &m.snapshot.state;
                let unit = if m.key.0 == 0 { "mm" } else { "°" };
                let observed = s.feedback_us != 0;
                MotorRow {
                    model: if m.key.0 == 0 { "A" } else { "B" }.into(),
                    id: m.key.1,
                    selected_group: self.group
                        && self.groups.contains(&m.key)
                        && keys.first().map(|k| k.0 == m.key.0).unwrap_or(false),
                    status: if !observed {
                        "未采集/未知".into()
                    } else {
                        format!(
                            "{} {} {}{}",
                            if s.fresh != 0 { "新" } else { "旧" },
                            if s.enabled != 0 { "使能" } else { "失能" },
                            if s.moving != 0 {
                                "运动"
                            } else {
                                "静止观测"
                            },
                            m.fault
                                .as_ref()
                                .map(|f| if f.transport_quarantined != 0 {
                                    " 通信隔离"
                                } else if f.valid != 0 && f.device_fault != 0 {
                                    " 故障"
                                } else if f.valid != 0 && f.active_alarm != 0 {
                                    " 报警"
                                } else {
                                    ""
                                })
                                .unwrap_or("")
                        )
                    },
                    position: if observed {
                        format!(
                            "{:.4} {unit}{}",
                            s.position,
                            if s.fresh == 0 { " 旧" } else { "" }
                        )
                    } else {
                        "未知".into()
                    },
                    velocity: if observed {
                        format!("{:.4} {unit}/s", s.velocity)
                    } else {
                        "未知".into()
                    },
                    target: if s.review_ready != 0 {
                        format!("{:.4} {unit}", s.review_target)
                    } else {
                        "—".into()
                    },
                    error: if s.error == 0 {
                        String::new()
                    } else {
                        format!("rc{}", s.error)
                    },
                    gains: String::new(),
                    mode: String::new(),
                }
            })
            .collect();
        for (i, m) in self.members.iter().enumerate() {
            let k = m.key;
            if k.0 != 1 {
                if let Some(t) = self.targets.get(&k) {
                    self.view.motors[i].target = format!("{:.4} mm", t.requested);
                }
                continue;
            }
            if let Some(s) = self.session.as_ref() {
                if let Ok(t) = s.tuning(k.0, k.1) {
                    self.view.motors[i].gains = format!("Kp{} Kd{}", t.kp, t.kd);
                }
                let mode = if self.opts.debug {
                    s.motion_mode(k.1).ok()
                } else {
                    None
                };
                if let Some(b) = &mode {
                    self.view.motors[i].mode = if b.mode == 1 {
                        "主机步进"
                    } else {
                        "原生位置"
                    }
                    .into();
                }
                if let Some(t) = self.targets.get(&k) {
                    self.view.motors[i].target = format!("{:.6}°", t.requested);
                    let mut usable = false;
                    if let (Ok(n), Ok(e)) = (s.native_position(k.0, k.1), s.execution(k.0, k.1)) {
                        let d = &m.snapshot.diagnostics;
                        let v = &m.snapshot.state;
                        let final_reply = if self.opts.debug {
                            mode.as_ref()
                                .map(|b| {
                                    b.reference_sent != 0
                                        && b.reference_complete != 0
                                        && b.final_reference_tx_us > t.created
                                        && b.final_reference_tx_us >= m.snapshot.first_start_tx_us
                                        && d.matched_reply_mono_us > b.final_reference_tx_us
                                        && (b.final_goal_deg - n.quantized_final_deg).abs() < 1e-9
                                })
                                .unwrap_or(false)
                        } else {
                            true
                        };
                        usable = t.submitted
                            && n.valid != 0
                            && n.applicable != 0
                            && n.target_sent != 0
                            && (n.requested_target_deg - t.requested).abs() < 1e-9
                            && e.ticket == t.ticket
                            && e.result == 0
                            && e.phase != 3
                            && e.phase != 4
                            && m.snapshot.admitted != 0
                            && m.snapshot.first_start_tx_us > t.created
                            && d.matched_reply_mono_us > m.snapshot.first_start_tx_us
                            && d.observation_source == 2
                            && d.feedback_mono_us == d.matched_reply_mono_us
                            && v.feedback_us == d.feedback_mono_us
                            && v.online != 0
                            && v.fresh != 0
                            && v.error == 0
                            && v.fault == 0
                            && v.alarm == 0
                            && !self.failed
                            && final_reply;
                    }
                    self.view.motors[i].error = if usable {
                        format!("反馈-请求 {:+.6}°", m.snapshot.state.position - t.requested)
                    } else {
                        "偏差未知".into()
                    };
                } else {
                    self.view.motors[i].error = "偏差未知".into();
                }
            }
        }
        if self.session.is_some() && !self.view.exiting {
            let fresh = self
                .members
                .iter()
                .filter(|m| m.snapshot.state.fresh != 0 && m.snapshot.state.online != 0)
                .count();
            self.view.connection = format!(
                "原生反馈：{fresh}/{}台新鲜；其余未采集/已过期（运动状态未知）",
                self.members.len()
            );
        }
        self.view.parameters.clear();
        self.view.actions.clear();
        self.view.body.clear();
        if self.opts.debug {
            self.view.body.push(
                "B调试：软件限位关闭/主机扭矩上限关闭；A保持普通限制；协议编码范围仍有效".into(),
            );
        }
        if let Some(m) = self.members.get(self.view.selected) {
            let k = m.key;
            if k.0 == 0 {
                self.view.parameters.push((
                    "设速".into(),
                    format!(
                        "{} {}",
                        m.speed,
                        if k.0 == 0 {
                            "mm/s"
                        } else {
                            "deg/s（原生位置不提供限速）"
                        }
                    ),
                    "s".into(),
                ));
            }
            self.view.parameters.push((
                "点动步长".into(),
                format!("{} {}", m.step, if k.0 == 0 { "mm" } else { "°" }),
                "a".into(),
            ));
            if let Some(s) = self.session.as_ref() {
                if let Ok(c) = s.effective_config(k.0, k.1) {
                    if !(k.0 == 1 && self.opts.debug) {
                        self.view.parameters.push((
                            "软件范围".into(),
                            format!("[{},{}]", c.minimum, c.maximum),
                            "l".into(),
                        ));
                    } else {
                        self.view.parameters.push((
                            "B软件限位".into(),
                            "已关闭；协议编码边界有效".into(),
                            String::new(),
                        ));
                    }
                    if k.0 == 0 {
                        self.view.parameters.push((
                            "比例 mm/转".into(),
                            format!("{}（未标定须核对）", c.scale),
                            "c".into(),
                        ));
                    }
                }
                if k.0 == 0 {
                    if let Ok(p) = s.profile(k.0, k.1) {
                        self.view.parameters.push((
                            "加/减速 mm/s²".into(),
                            format!("{},{}", p.acceleration_mm_s2, p.deceleration_mm_s2),
                            "t".into(),
                        ));
                    }
                } else {
                    if let Ok(t) = s.tuning(k.0, k.1) {
                        self.view.parameters.push((
                            if self.opts.debug {
                                "Kp/Kd/扭矩缓存（上限关闭）"
                            } else {
                                "Kp/Kd/主机扭矩预算"
                            }
                            .into(),
                            format!("{}/{}/{} N·m", t.kp, t.kd, t.torque_limit_nm),
                            "k".into(),
                        ));
                        self.view.motors[self.view.selected].gains =
                            format!("Kp{} Kd{}", t.kp, t.kd);
                    }
                    if self.view.page == "diagnostics" {
                        if let Ok(n) = s.native_position(k.0, k.1) {
                            self.view.body.push(format!("B最终目标{}° 编码目标{}° 目标发送{} 反馈到位{} 拒绝原因{} 预测扭矩{}N·m（主机准入，非实测）",n.requested_target_deg,n.quantized_final_deg,n.target_sent,n.arrival_observed,n.rejection_reason,n.predicted_nm));
                        }
                    }
                    if self.opts.debug {
                        if let Ok(b) = s.motion_mode(k.1) {
                            self.view.motors[self.view.selected].mode = if b.mode == 1 {
                                "主机步进"
                            } else {
                                "原生最终位置"
                            }
                            .into();
                            self.view.parameters.push((
                                "B模式".into(),
                                self.view.motors[self.view.selected].mode.clone(),
                                "h".into(),
                            ));
                            if b.mode == 1 {
                                self.view.parameters.push((
                                    "步进速度/每帧上限".into(),
                                    format!("{}°/s / {}°", b.speed_deg_s, b.max_step_deg),
                                    "s/w".into(),
                                ));
                            }
                            if self.view.page == "diagnostics" {
                                self.view.body.push(format!("步进参考 {:.6}° 最终 {:.6}° 已发{} 参考完成{} 反馈到位{} 最终发送{}us 到期{}us",b.reference_deg,b.final_goal_deg,b.reference_sent,b.reference_complete,b.arrival_observed,b.final_reference_tx_us,b.arrival_deadline_us));
                            }
                        }
                    }
                }
                if self.view.page == "diagnostics" {
                    if let Ok(p) = s.profile_review(k.0, k.1) {
                        self.view.body.push(format!(
                            "冻结Profile token{} ready{} 加/减速{}/{} mm/s²",
                            p.token, p.ready, p.acceleration_mm_s2, p.deceleration_mm_s2
                        ));
                    }
                    if let Ok(t) = s.trajectory_limit(k.0, k.1) {
                        self.view.body.push(format!(
                            "主机扭矩限制次数{} 预测{} 应用{}N·m（非硬件限流）",
                            t.torque_limit_count, t.requested_predicted_nm, t.applied_predicted_nm
                        ));
                    }
                    self.view.body.push(format!("ID{} {}", k.1, m.receipt));
                    let d = &m.snapshot.diagnostics;
                    self.view.body.push(format!(
                        "FD准入{} phase{} 特殊命令{} phase{} MID{} 严格匹配{} 反馈{}us",
                        d.disable_admitted,
                        d.capture_disable_phase,
                        d.special_command,
                        d.special_phase,
                        d.pending_msgid,
                        d.matched_reply_count,
                        d.feedback_mono_us
                    ));
                    if let Ok(f) = s.fault(k.0, k.1) {
                        self.view.body.push(format!(
                            "当前故障{} 报警{} Warning{} 603F历史=0x{:04X} 通信隔离{}",
                            f.device_fault,
                            f.active_alarm,
                            f.warning,
                            f.last_device_error,
                            f.transport_quarantined
                        ));
                    }
                    if let Ok(n) = s.node_id_operation(k.0, k.1) {
                        self.view.body.push(format!(
                            "改ID {}→{} phase{} error{} 写ACK{} 读回{} 保存ACK{} 冻结{} 掉电验证{}",
                            n.old_id,
                            n.new_id,
                            n.phase,
                            n.error,
                            n.id_write_ack,
                            n.id_readback_confirmed,
                            n.save_ack,
                            n.controls_frozen,
                            n.reboot_verified
                        ));
                    }
                    for member in &self.members {
                        self.view.body.push(format!(
                            "{} ID{} {}",
                            if member.key.0 == 0 { "A" } else { "B" },
                            member.key.1,
                            member.receipt
                        ));
                    }
                }
            }
        }
        if let Some(e) = self.edit.as_ref().filter(|_| self.config_edit.is_none()) {
            let unit = match e.kind {
                'n' => "ID",
                't' => "mm/s²",
                'c' => "mm/转",
                'k' => "增益/主机参数",
                's' => {
                    if e.keys[0].0 == 0 {
                        "mm/s"
                    } else {
                        "°/s"
                    }
                }
                _ => {
                    if e.keys[0].0 == 0 {
                        "mm"
                    } else {
                        "°"
                    }
                }
            };
            let label = match e.kind {
                'r' => "相对目标",
                'p' => "绝对目标",
                's' => "下次目标速度",
                'a' => "点动步长",
                'l' => "软件范围 下限,上限",
                't' => "加速度,减速度 mm/s²",
                'k' => {
                    if self.opts.debug {
                        "Kp,Kd"
                    } else {
                        "Kp,Kd,主机扭矩N·m"
                    }
                }
                'n' => "新ID 1..127",
                'w' => "每帧步幅 °",
                'c' => "比例 mm/转",
                _ => "输入",
            };
            self.view.input = Some((
                format!(
                    "{label} / {unit} / ID{:?}",
                    e.keys.iter().map(|k| k.1).collect::<Vec<_>>()
                ),
                e.text.clone(),
                format!(
                    "设速{}；范围{}；Enter一次/Esc取消",
                    self.members
                        .iter()
                        .find(|m| m.key == e.keys[0])
                        .map(|m| m.speed)
                        .unwrap_or(0.),
                    self.session
                        .as_ref()
                        .and_then(|s| s.effective_config(e.keys[0].0, e.keys[0].1).ok())
                        .map(|c| format!("[{},{}]", c.minimum, c.maximum))
                        .unwrap_or("缓存未知".into())
                ),
            ));
            if e.keys.first().map(|k| k.0 == 1).unwrap_or(false) {
                let speed = self
                    .session
                    .as_ref()
                    .and_then(|s| s.motion_mode(e.keys[0].1).ok())
                    .filter(|b| b.mode == 1)
                    .map(|b| format!("主机参考{}°/s", b.speed_deg_s))
                    .unwrap_or("原生位置不提供限速".into());
                let limits = if self.opts.debug {
                    "软件限位关闭；协议编码边界有效".into()
                } else {
                    self.session
                        .as_ref()
                        .and_then(|s| s.effective_config(1, e.keys[0].1).ok())
                        .map(|c| format!("软件范围[{},{}]°", c.minimum, c.maximum))
                        .unwrap_or("软件范围缓存未知".into())
                };
                if let Some(input) = self.view.input.as_mut() {
                    input.2 = format!("{speed}；{limits}；Enter一次/Esc取消");
                }
            }
            if e.kind == 'n' {
                self.view.body.insert(0,"当前旧ID→输入的新ID；总线只连接本台；保存全部当前参数，断电重上电生效；可能写入后冻结控制，不重试/自动改配置".into());
            }
            if matches!(e.kind, 'r' | 'p') {
                if let Some(m) = self.members.iter().find(|m| m.key == e.keys[0]) {
                    if m.snapshot.state.fresh != 0 {
                        if let Ok(v) = e.text.parse::<f64>() {
                            if v.is_finite() {
                                self.view.body.insert(
                                    0,
                                    format!(
                                        "预计绝对目标 {} {unit}；原生检查后才执行一次",
                                        if e.kind == 'r' {
                                            m.snapshot.state.position + v
                                        } else {
                                            v
                                        }
                                    ),
                                );
                            }
                        }
                    }
                }
            }
        } else {
            self.view.input = None;
        }
        if let Some((keys, op)) = &self.confirm {
            self.view.body.insert(
                0,
                format!(
                    "冻结对象 {:?}；{}；y执行一次，Enter不执行，Esc取消",
                    keys,
                    match op {
                        Operation::Action(DISABLE, _) =>
                            "失能会断线圈，无机械制动，负载可能下落；先可靠承托",
                        Operation::Action(5, _) =>
                            "手动清错：B清错并重新使能，不发送角度目标；A保持失能",
                        _ => "设备操作",
                    }
                ),
            );
            self.view.actions = vec![("y".into(), "确认一次".into())];
        } else if self.session.is_some() {
            if !self.view.exiting && !self.failed {
                let model = self
                    .members
                    .get(self.view.selected)
                    .map(|m| m.key.0)
                    .unwrap_or(0);
                self.view.actions = vec![
                    ("r".into(), "相对目标".into()),
                    ("p".into(), "绝对目标".into()),
                    ("f".into(), "正向点动".into()),
                    ("b".into(), "反向点动".into()),
                    ("a".into(), "点动步长".into()),
                    ("e".into(), "使能".into()),
                    ("d".into(), "失能/断线圈".into()),
                    (
                        "v".into(),
                        if model == 1 {
                            "清错并重新使能"
                        } else {
                            "清错保持失能"
                        }
                        .into(),
                    ),
                    ("m".into(), "机械设零".into()),
                    ("z".into(), "会话零".into()),
                    ("!".into(), "手动报警确认".into()),
                    ("i".into(), "诊断".into()),
                    ("P".into(), "完整参数".into()),
                    ("?".into(), "帮助".into()),
                ];
                if model == 0 {
                    for (k, v) in [("s", "速度mm/s"), ("t", "加减速"), ("c", "比例mm/转")] {
                        self.view.actions.push((k.into(), v.into()));
                    }
                    if !self.group {
                        self.view.actions.push(("n".into(), "修改本台ID".into()));
                    }
                }
                if self.multi {
                    self.view.actions.push(("g".into(), "同型号组/单台".into()));
                    if self.group {
                        self.view.actions.extend([
                            ("j".into(), "选入/移出".into()),
                            ("J".into(), "全选/清空".into()),
                        ]);
                    }
                    self.view
                        .actions
                        .push(("D".into(), "全部已登记B断线圈采集".into()));
                    if model == 0 || !self.opts.debug {
                        self.view.actions.push(("l".into(), "软件范围".into()));
                    }
                    if model == 1 {
                        self.view.actions.push(("k".into(), "增益/主机参数".into()));
                    }
                }
                if self.opts.debug && model == 1 {
                    self.view
                        .actions
                        .push(("h".into(), "原生位置/主机步进".into()));
                    if keys.iter().all(|k| {
                        self.session
                            .as_ref()
                            .unwrap()
                            .motion_mode(k.1)
                            .map(|m| m.mode == 1)
                            .unwrap_or(false)
                    }) {
                        self.view.actions.extend([
                            ("s".into(), "主机步进速度".into()),
                            ("w".into(), "每帧最大步幅".into()),
                        ]);
                    }
                }
            } else {
                self.view.body.insert(0,"退出中：可靠承托后d断线圈；D全部已登记B失能采集；u仅请求原生守卫允许的Unknown通信释放（不等于已停/失能）".into());
                self.view.actions = vec![
                    ("d".into(), "本台/组选失能".into()),
                    ("D".into(), "全部B采集".into()),
                    ("u".into(), "未知通信释放".into()),
                ];
            }
        } else {
            self.view.actions = vec![
                ("d".into(), "承托后FD采集".into()),
                ("Enter".into(), "核对并打开".into()),
                ("R".into(), "重新发现".into()),
            ];
            self.view.body.push("CANopen/402与MSGID仅协议特征，不证明厂家型号；状态回包不等于失能确认；先可靠承托全部负载".into());
        }
        if self.view.page == "help" {
            self.view.body.extend([
                "上下切台，Tab切型号；g组模式，j选成员/J全选；光标不改变组选".into(),
                "r/p输入后Enter直接一次检查与执行；f/b按可见步长点动".into(),
                "s速度/a步长/l范围/c比例/t加减速；参数变更撤销旧审阅，不改已在途轨迹".into(),
                "n改ID仅A单台，总线只连接本台，断电后生效；k B增益".into(),
                "e使能；d/v直接一次；m机械零直接一次；z软件会话零；!手动报警确认".into(),
                "B调试h切原生位置/主机步进；s步进速度/w每帧步幅；实际到位看新鲜反馈，不看参考终点"
                    .into(),
                "多机D：全部已登记B断线圈采集（含组选外槽位），无机械制动须承托".into(),
                "空格全部停止，x本台/组选停止；q/Ctrl-C不可逆退出，健康B使能时仍保持".into(),
                "停止是异步请求；Unknown不自动重发；u仅结束通信，不证明物理停止".into(),
                "软件范围是会话数值边界，机械零/比例后须重新核对；掉电保持未验".into(),
            ]);
        }
        if self.group && keys.len() > 1 {
            for row in &mut self.view.parameters {
                let values: Vec<String> = keys
                    .iter()
                    .filter_map(|k| self.members.iter().find(|m| m.key == *k))
                    .map(|m| match row.2.as_str() {
                        "s" => m.speed.to_string(),
                        "a" => m.step.to_string(),
                        "l" => self
                            .session
                            .as_ref()
                            .and_then(|s| s.effective_config(m.key.0, m.key.1).ok())
                            .map(|c| format!("{},{}", c.minimum, c.maximum))
                            .unwrap_or("缓存未知".into()),
                        "c" => self
                            .session
                            .as_ref()
                            .and_then(|s| s.effective_config(m.key.0, m.key.1).ok())
                            .map(|c| c.scale.to_string())
                            .unwrap_or("缓存未知".into()),
                        "t" => self
                            .session
                            .as_ref()
                            .and_then(|s| s.profile(m.key.0, m.key.1).ok())
                            .map(|c| format!("{},{}", c.acceleration_mm_s2, c.deceleration_mm_s2))
                            .unwrap_or("缓存未知".into()),
                        "k" => self
                            .session
                            .as_ref()
                            .and_then(|s| s.tuning(m.key.0, m.key.1).ok())
                            .map(|c| format!("{},{},{}", c.kp, c.kd, c.torque_limit_nm))
                            .unwrap_or("缓存未知".into()),
                        "h" | "s/w" => self
                            .session
                            .as_ref()
                            .and_then(|s| s.motion_mode(m.key.1).ok())
                            .map(|c| format!("{},{},{}", c.mode, c.speed_deg_s, c.max_step_deg))
                            .unwrap_or("缓存未知".into()),
                        _ => String::new(),
                    })
                    .collect();
                if values.iter().any(|v| v != &values[0]) {
                    row.1 = "混合；输入将应用冻结选中ID".into();
                }
            }
        }
        if self.session.is_none()
            && !self.multi
            && matches!(self.view.page.as_str(), "parameters" | "edit")
        {
            self.view.parameters = vec![];
            for (key, field, label) in [
                ("4", "min_mm", "A下限mm"),
                ("5", "max_mm", "A上限mm"),
                ("6", "min_deg", "B下限°"),
                ("7", "max_deg", "B上限°"),
                ("c", "mm_per_rev", "A比例mm/转"),
                ("k", "kp", "B Kp"),
                ("j", "kd", "B Kd"),
                ("s", "max_speed_rad_s", "旧兼容速度rad/s（非B原生限速）"),
                ("t", "torque_limit_nm", "B主机扭矩N·m"),
            ] {
                self.view.parameters.push((
                    label.into(),
                    self.opts.config[field].to_string(),
                    key.into(),
                ));
            }
            self.view.body = vec![
                "仅修改本次会话启动配置；不发送硬件命令、不保存永久配置；ID必须从发现候选核对选择"
                    .into(),
            ];
            self.view.actions = vec![
                ("4/5/6/7".into(), "A/B范围".into()),
                ("c/k/j/s/t".into(), "比例/增益/旧速度/扭矩".into()),
                ("Esc".into(), "返回发现".into()),
            ];
            if let (Some(field), Some(e)) = (&self.config_edit, &self.edit) {
                self.view.input = Some((
                    format!("启动配置 {field}"),
                    e.text.clone(),
                    "有限数值；Enter保存本次配置，Esc取消".into(),
                ));
            }
        }
        if self.view.page == "diagnostics" && self.session.is_none() {
            if let Some(d) = self.discovery.as_ref() {
                if let Ok(s) = d.poll() {
                    self.view.body.push(format!(
                        "发现原始 phase={} rc={} active_node={} resources_closed={} probe_sent={}",
                        s.phase, s.error, s.active_node_a, s.resources_closed, s.probe_sent
                    ));
                }
            }
        }
        self.view.hints = vec![
            ("↑↓/Tab".into(), "切台/型号".into()),
            ("Esc".into(), "取消未执行".into()),
            ("?".into(), "帮助".into()),
        ];
    }
    pub fn view(&self) -> View {
        self.view.clone()
    }
}
#[cfg(test)]
mod tests;
