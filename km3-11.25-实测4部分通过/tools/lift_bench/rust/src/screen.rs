//! Pure Ratatui presentation. All measured values and action authority belong to Engine.
use crate::contract::View;
use ratatui::{
    layout::{Constraint, Layout, Rect},
    style::{Color, Modifier, Style},
    text::{Line, Span},
    widgets::{Block, Borders, Cell, Paragraph, Row, Table, Wrap},
    Frame,
};

#[derive(Clone, Copy)]
struct Theme {
    heading: Style,
    warning: Style,
    focus: Style,
    muted: Style,
}
impl Theme {
    fn new(color: bool) -> Self {
        let bold = Style::default().add_modifier(Modifier::BOLD);
        if color {
            Self {
                heading: bold,
                warning: bold.fg(Color::Yellow),
                focus: bold.fg(Color::Cyan),
                muted: Style::default().fg(Color::Gray),
            }
        } else {
            Self {
                heading: bold,
                warning: bold,
                focus: bold,
                muted: Style::default(),
            }
        }
    }
}
fn line(f: &mut Frame, rect: Rect, value: impl Into<String>, style: Style) {
    f.render_widget(Paragraph::new(value.into()).style(style), rect);
}
fn at(rect: Rect, y: u16, height: u16) -> Rect {
    Rect::new(
        rect.x,
        rect.y.saturating_add(y),
        rect.width,
        height.min(rect.height.saturating_sub(y)),
    )
}
fn page_name(page: &str) -> &str {
    match page {
        "discovery" => "设备发现",
        "edit" => "输入",
        "help" => "帮助",
        "diagnostics" => "诊断",
        "parameters" => "完整参数",
        "review" => "操作后果",
        "exit" => "退出处理",
        _ => "电机控制",
    }
}
fn pairs(values: &[(String, String)]) -> String {
    values
        .iter()
        .map(|(key, label)| format!("{key} {label}"))
        .collect::<Vec<_>>()
        .join("  ")
}

fn gain_value(value: &str) -> String {
    value.replace("Kp", "").replace(" Kd", "/")
}

fn b_mode(model: &str, mode: &str) -> &'static str {
    if model != "B" {
        return "";
    }
    match mode {
        "原生最终位置" | "原生位置" => "原生",
        "主机步进" | "步进" => "步进",
        _ => "未知",
    }
}
fn shown(value: &str) -> &str {
    if value.is_empty() {
        "未知"
    } else {
        value
    }
}

fn key_line(values: &[(String, String)], theme: Theme) -> Line<'static> {
    Line::from(
        values
            .iter()
            .flat_map(|(key, label)| {
                [
                    Span::styled(format!("[{key}]"), theme.heading),
                    Span::raw(format!(" {label}  ")),
                ]
            })
            .collect::<Vec<_>>(),
    )
}
fn compact_actions(view: &View) -> Vec<(String, String)> {
    let has = |key: &str| view.actions.iter().any(|(k, _)| k == key);
    let mut result = Vec::new();
    if has("j") && has("J") {
        result.push(("g/j/J".into(), "组选/成员".into()));
    }
    if has("r") && has("p") {
        result.push(("r/p".into(), "相对/绝对".into()));
    }
    if has("f") && has("b") {
        result.push(("f/b".into(), "点动".into()));
    }
    for (key, label) in &view.actions {
        if has("j") && has("J") && key == "g" {
            continue;
        }
        if has("r") && has("p") && matches!(key.as_str(), "r" | "p") {
            continue;
        }
        if has("f") && has("b") && matches!(key.as_str(), "f" | "b") {
            continue;
        }
        // The complete binding list remains available through ?, with parameter
        // details under P. Keep common motion/device controls on the floor.
        if matches!(
            key.as_str(),
            "!" | "z" | "n" | "D" | "c" | "t" | "i" | "?" | "j" | "J"
        ) {
            continue;
        }
        let label = match key.as_str() {
            "P" => "参数",
            "s" => "速度",
            "a" => "步长",
            "l" => "范围",
            "g" => "组选",
            "k" => "增益",
            "w" => "帧步幅",
            "h" => "B模式",
            "m" => "机械零",
            "d" => "失能",
            "v" => {
                if label.contains("重新使能") {
                    "清错使能"
                } else {
                    "清错"
                }
            }
            _ => label.as_str(),
        };
        result.push((key.clone(), label.into()));
    }
    result
}

pub fn draw(f: &mut Frame, view: &View, ascii: bool, color: bool) {
    let area = f.area();
    let theme = Theme::new(color);
    if area.width == 0 || area.height == 0 {
        return;
    }
    if area.width < 60 || area.height < 20 {
        let safe = area.width >= 39 && area.height >= 10;
        line(
            f,
            at(area, 0, 1),
            format!(
                "{} / {}",
                if view.mock {
                    "模拟设备"
                } else {
                    "真实设备"
                },
                page_name(&view.page)
            ),
            theme.heading,
        );
        line(
            f,
            at(area, 1, 2),
            "终端过小：控制需要 60x20，请扩大窗口",
            theme.warning,
        );
        if view.debug {
            line(
                f,
                at(area, 3, 1),
                "B调试：角度限位/扭矩上限已关闭",
                theme.warning,
            );
        }
        if safe {
            line(f, at(area, 5, 2), &view.result, theme.muted);
        }
        line(
            f,
            at(area, area.height.saturating_sub(2), 1),
            "空格 全停  x 对象停",
            theme.warning,
        );
        line(
            f,
            at(area, area.height.saturating_sub(1), 1),
            "q 退出  Esc 取消",
            theme.heading,
        );
        return;
    }
    let title = format!(
        "机身抬降 / {} / {}{}",
        if view.mock {
            "模拟设备"
        } else {
            "真实设备"
        },
        page_name(&view.page),
        if view.mode.is_empty() {
            String::new()
        } else {
            format!(" / {}", view.mode)
        }
    );
    line(f, at(area, 0, 1), title, theme.heading);
    line(
        f,
        at(area, 1, 1),
        format!("控制范围：{}", view.scope),
        Style::default(),
    );
    line(f, at(area, 2, 1), &view.connection, theme.muted);
    let mut top = 3;
    if view.debug {
        line(
            f,
            at(area, top, 1),
            "B调试：软件角度限位、主机扭矩上限已关闭",
            theme.warning,
        );
        top += 1;
    }
    let footer = 3;
    let content = Rect::new(
        area.x,
        area.y + top,
        area.width,
        area.height.saturating_sub(top + footer),
    );
    // Fixed viewport: all eight installed motors fit at the control floor. Debug spends
    // one row on a persistent safety warning; wide screens reclaim the eighth row.
    let capacity = if view.debug && area.height < 26 { 7 } else { 8 };
    let table_height = ((view.motors.len().min(capacity as usize) as u16 + 1).max(2))
        .min(content.height.saturating_sub(5));
    draw_motors(f, at(content, 0, table_height), view, theme);
    let details = at(
        content,
        table_height,
        content.height.saturating_sub(table_height),
    );
    draw_details(f, details, view, ascii, theme);
    let hints = pairs(&view.hints);
    line(
        f,
        at(area, area.height - 3, 1),
        if ascii {
            hints.replace("↑↓", "上下")
        } else {
            hints
        },
        theme.heading,
    );
    line(
        f,
        at(area, area.height - 2, 1),
        format!(
            "结果：{}",
            if view.result.is_empty() {
                "尚无操作结果"
            } else {
                &view.result
            }
        ),
        theme.warning,
    );
    line(
        f,
        at(area, area.height - 1, 1),
        "空格 全停  x 对象停  q 退出  Esc 返回  ? 帮助",
        theme.heading,
    );
}

fn draw_motors(f: &mut Frame, area: Rect, view: &View, theme: Theme) {
    if area.height < 2 {
        return;
    }
    let capacity = (area.height - 1) as usize;
    let selected = view.selected.min(view.motors.len().saturating_sub(1));
    let start = selected.saturating_sub(capacity - 1);
    let wide = area.width >= 100;
    let headers = if wide {
        vec![
            "对象",
            if view.debug {
                "模式/状态/新鲜度"
            } else {
                "状态/新鲜度"
            },
            "位置",
            "实际速度",
            "请求目标",
            "反馈-请求",
            "Kp/Kd",
        ]
    } else if view.debug {
        vec!["对象 +组", "模式/状态", "位置", "请求目标", "误差", "Kp/Kd"]
    } else {
        vec!["对象", "状态", "位置", "实际速度", "请求目标", "误差"]
    };
    let widths = if wide {
        vec![
            Constraint::Length(12),
            Constraint::Min(15),
            Constraint::Length(14),
            Constraint::Length(14),
            Constraint::Length(14),
            Constraint::Length(14),
            Constraint::Length(18),
        ]
    } else if view.debug {
        vec![
            Constraint::Length(8),
            Constraint::Min(9),
            Constraint::Length(10),
            Constraint::Length(10),
            Constraint::Length(8),
            Constraint::Length(10),
        ]
    } else {
        vec![
            Constraint::Length(8),
            Constraint::Min(7),
            Constraint::Length(10),
            Constraint::Length(11),
            Constraint::Length(10),
            Constraint::Length(9),
        ]
    };
    let rows = view
        .motors
        .iter()
        .enumerate()
        .skip(start)
        .take(capacity)
        .map(|(i, m)| {
            let object = format!(
                "{}{}{}:{}",
                if i == selected { ">" } else { " " },
                if m.selected_group { "+" } else { " " },
                m.model,
                m.id
            );
            let display_error = m
                .error
                .strip_prefix("反馈-请求 ")
                .unwrap_or(&m.error)
                .to_owned();
            let status = if view.debug && m.model == "B" {
                format!("{} {}", b_mode(&m.model, &m.mode), m.status)
            } else {
                m.status.clone()
            };
            let values = if wide {
                vec![
                    object,
                    status.clone(),
                    m.position.clone(),
                    m.velocity.clone(),
                    m.target.clone(),
                    display_error.clone(),
                    gain_value(&m.gains),
                ]
            } else if view.debug {
                vec![
                    object,
                    status.clone(),
                    m.position.clone(),
                    m.target.clone(),
                    display_error.clone(),
                ]
            } else {
                vec![
                    object,
                    status.clone(),
                    m.position.clone(),
                    m.velocity.clone(),
                    m.target.clone(),
                    display_error.clone(),
                ]
            };
            let mut values = values;
            if view.debug && !wide {
                values.push(gain_value(&m.gains));
            }
            Row::new(values.into_iter().map(Cell::from)).style(
                if m.status.contains("故障") || m.status.contains("报警") {
                    theme.warning
                } else if i == selected {
                    theme.focus
                } else {
                    Style::default()
                },
            )
        });
    f.render_widget(
        Table::new(rows, widths)
            .header(Row::new(headers).style(theme.heading))
            .column_spacing(1),
        area,
    );
    if view.motors.is_empty() {
        line(
            f,
            at(area, 1, 1),
            "尚无电机反馈；请先发现并选择设备",
            theme.muted,
        );
    }
}

fn draw_details(f: &mut Frame, area: Rect, view: &View, ascii: bool, theme: Theme) {
    if area.height == 0 {
        return;
    }
    let special = view.page != "main" && view.page != "discovery";
    if special {
        let text_height = area.height;
        let mut pinned = Vec::<Line>::new();
        if let Some((label, value, context)) = &view.input {
            pinned.push(Line::styled(format!("{label} > {value}_"), theme.focus));
            pinned.push(Line::raw(context.clone()));
        }
        if !view.alert.is_empty() {
            pinned.push(Line::styled(view.alert.clone(), theme.warning));
        }
        let pinned_height = pinned
            .iter()
            .map(|line| line.width().max(1).div_ceil(area.width as usize))
            .sum::<usize>()
            .min(text_height as usize) as u16;
        let pinned_widget = Paragraph::new(pinned).wrap(Wrap { trim: false });
        f.render_widget(pinned_widget, at(area, 0, pinned_height));
        let mut lines: Vec<Line> = view.body.iter().cloned().map(Line::raw).collect();
        if view.page == "parameters" {
            lines.extend(
                view.parameters
                    .iter()
                    .map(|(name, value, key)| Line::raw(format!("{key} {name}：{value}"))),
            );
        }
        f.render_widget(
            Paragraph::new(lines)
                .wrap(Wrap { trim: false })
                .scroll((view.scroll.min(u16::MAX as usize) as u16, 0)),
            at(
                area,
                pinned_height,
                text_height.saturating_sub(pinned_height),
            ),
        );
        // Details and parameters share the same visual-line scrolling viewport;
        // contextual navigation is pinned in the global footer.
        return;
    }
    if area.width >= 110 && area.height >= 10 {
        if let Some(m) = view.motors.get(view.selected) {
            let model = if m.model == "A" {
                "PMMP4010B"
            } else {
                "P65MAX-S"
            };
            line(
                f,
                at(area, 1, 1),
                format!("当前检查  {} {}  ID{}   {}", m.model, model, m.id, m.status),
                theme.focus,
            );
            let mut metrics = format!(
                "位置 {}   实际速度 {}   请求目标 {}",
                shown(&m.position),
                shown(&m.velocity),
                shown(&m.target)
            );
            if !m.error.is_empty() {
                metrics.push_str(&format!(
                    "   误差 {}",
                    m.error.strip_prefix("反馈-请求 ").unwrap_or(&m.error)
                ));
            }
            line(f, at(area, 2, 1), metrics, Style::default());
        }
        let controls = at(area, 5, area.height.saturating_sub(5));
        let sections = Layout::horizontal([
            Constraint::Percentage(34),
            Constraint::Percentage(33),
            Constraint::Percentage(33),
        ])
        .split(controls);
        let separator = if ascii { Borders::NONE } else { Borders::TOP };
        let titles = [
            "位置与运动",
            if view.actions.iter().any(|(k, _)| k == "P") {
                "[P] 参数"
            } else {
                "参数"
            },
            "设备操作",
        ];
        let mut action_groups: [Vec<Line>; 3] = Default::default();
        for (key, label) in &view.actions {
            let group = match key.as_str() {
                "r" | "p" | "r/p" | "f/b" | "f" | "b" => 0,
                "s" | "a" | "t" | "l" | "k" | "P" | "h" | "w" | "c" | "s/a/l" | "h/k/w" => 1,
                _ => 2,
            };
            if group != 1 || view.parameters.is_empty() {
                action_groups[group].push(key_line(&[(key.clone(), label.clone())], theme));
            }
        }
        if let Some(m) = view.motors.get(view.selected) {
            if m.model == "B"
                && !view
                    .parameters
                    .iter()
                    .any(|(label, _, _)| label.contains("Kp"))
            {
                action_groups[1].push(Line::raw(format!("Kp/Kd {}", gain_value(&m.gains))));
            }
        }
        for (label, value, key) in &view.parameters {
            action_groups[1].push(Line::raw(format!("{key} {label} {value}")));
        }

        if !view.alert.is_empty() {
            action_groups[2].insert(0, Line::styled(view.alert.clone(), theme.warning));
        }
        for i in 0..3 {
            let block = Block::default()
                .borders(separator)
                .title(Line::styled(titles[i], theme.heading));
            f.render_widget(
                Paragraph::new(action_groups[i].clone())
                    .block(block)
                    .wrap(Wrap { trim: false }),
                sections[i],
            );
        }
    } else {
        let mut lines = Vec::new();
        if let Some(m) = view.motors.get(view.selected) {
            lines.push(Line::styled(
                format!(
                    "当前 {} {} ID{}  {}{}",
                    m.model,
                    if m.model == "A" {
                        "PMMP4010B"
                    } else {
                        "P65MAX-S"
                    },
                    m.id,
                    if m.model == "B" {
                        format!("Kp/Kd {}  ", shown(&gain_value(&m.gains)))
                    } else {
                        String::new()
                    },
                    m.mode
                ),
                theme.focus,
            ));
        }
        if !view.alert.is_empty() {
            lines.push(Line::styled(view.alert.clone(), theme.warning));
        }
        // Native paragraphs wrap by cell width, including Chinese. Parameters have
        // a dedicated P page; no numeric state is shortened or recomputed here.
        lines.push(key_line(&compact_actions(view), theme));
        if view.page == "discovery" {
            lines.extend(view.body.iter().skip(view.scroll).cloned().map(Line::raw));
        }
        if view.motors.len() < 8 && view.page == "main" {
            let mut used = lines
                .iter()
                .map(|line| line.width().max(1).div_ceil(area.width as usize))
                .sum::<usize>();
            for (label, value, key) in &view.parameters {
                let row = Line::raw(format!("[{key}] {label}：{}", shown(value)));
                let count = row.width().max(1).div_ceil(area.width as usize);
                if used + count > area.height as usize {
                    break;
                }
                lines.push(row);
                used += count;
            }
        }
        let text_area = area;
        f.render_widget(Paragraph::new(lines).wrap(Wrap { trim: false }), text_area);
    }
}

/// Linear, labelled output for the accessible terminal loop. Contains no ANSI codes.
pub fn plain(view: &View) -> String {
    let mut out = format!(
        "机身抬降 / {} / {}\n控制范围：{}\n连接：{}\n",
        if view.mock {
            "模拟设备"
        } else {
            "真实设备"
        },
        page_name(&view.page),
        view.scope,
        view.connection
    );
    if view.debug {
        out.push_str("B调试：软件角度限位、主机扭矩上限已关闭\n");
    }
    for (i, m) in view.motors.iter().enumerate() {
        let mut detail = format!(
            "{} 对象 {}:{}；组成员 {}；状态 {}；位置 {}；实际速度 {}；请求目标 {}",
            if i == view.selected {
                "当前"
            } else {
                "电机"
            },
            m.model,
            m.id,
            if m.selected_group { "是" } else { "否" },
            shown(&m.status),
            shown(&m.position),
            shown(&m.velocity),
            shown(&m.target)
        );
        if !m.error.is_empty() {
            detail.push_str(&format!(
                "；误差 {}",
                m.error.strip_prefix("反馈-请求 ").unwrap_or(&m.error)
            ));
        }
        if m.model == "B" {
            detail.push_str(&format!("；Kp/Kd {}", shown(&gain_value(&m.gains))));
            if view.debug {
                detail.push_str(&format!("；模式 {}", b_mode(&m.model, &m.mode)));
            }
        }
        out.push_str(&detail);
        out.push('\n');
    }
    if let Some((label, value, context)) = &view.input {
        out.push_str(&format!("输入 {label}：{value}\n{context}\n"));
    }
    for (label, value, key) in &view.parameters {
        out.push_str(&format!("参数 {key} {label}：{value}\n"));
    }
    for body in &view.body {
        out.push_str(body);
        out.push('\n');
    }
    out.push_str(&format!(
        "警报：{}\n操作：{}\n结果：{}\n按键：{}\n空格 全停；x 对象停；q 退出；Esc 返回；? 帮助\n",
        view.alert,
        pairs(&view.actions),
        view.result,
        pairs(&view.hints)
    ));
    out
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::contract::MotorRow;
    use ratatui::{backend::TestBackend, Terminal};

    fn fixture() -> View {
        View {
            page: "main".into(),
            mock: true,
            scope: "同型号组 B [1,2,3,4]".into(),
            connection: "控制会话：部分反馈过期；不自动重试".into(),
            motors: (1..=8)
                .map(|id| MotorRow {
                    model: if id <= 4 { "A" } else { "B" }.into(),
                    id: if id <= 4 { id } else { id - 4 },
                    selected_group: id > 4,
                    status: if id == 8 { "过期" } else { "新鲜/失能" }.into(),
                    position: if id <= 4 { "12.3 mm" } else { "12.3 °" }.into(),
                    velocity: if id <= 4 { "0 mm/s" } else { "0 °/s" }.into(),
                    target: "未知".into(),
                    error: "未知".into(),
                    gains: if id <= 4 { "" } else { "450/0.3" }.into(),
                    mode: "原生位置".into(),
                })
                .collect(),
            selected: 7,
            actions: vec![
                ("r/p".into(), "相对/绝对".into()),
                ("f/b".into(), "点动".into()),
                ("s".into(), "速度".into()),
                ("k".into(), "增益".into()),
                ("e".into(), "使能".into()),
                ("v".into(), "清错".into()),
            ],
            hints: vec![
                ("Tab/上下".into(), "选台".into()),
                ("g/j/J".into(), "组选".into()),
                ("P".into(), "参数".into()),
            ],
            result: "状态未知，未发送；请查看 i 诊断".into(),
            ..View::default()
        }
    }
    fn render(
        view: &View,
        width: u16,
        height: u16,
        ascii: bool,
    ) -> (String, ratatui::buffer::Buffer) {
        let mut term = Terminal::new(TestBackend::new(width, height)).unwrap();
        term.draw(|f| draw(f, view, ascii, false)).unwrap();
        let buf = term.backend().buffer().clone();
        let text = (0..height)
            .map(|y| {
                let mut row = String::new();
                let mut x = 0;
                while x < width {
                    let symbol = buf[(x, y)].symbol();
                    row.push_str(symbol);
                    x += ratatui::text::Span::raw(symbol).width().max(1) as u16;
                }
                row
            })
            .collect::<Vec<_>>()
            .join("\n");
        (text, buf)
    }
    #[test]
    fn control_floor_preserves_eight_motor_rows_and_global_safety() {
        let (text, _) = render(&fixture(), 60, 20, false);
        for id in 1..=8 {
            assert!(
                text.contains(&format!(
                    "{}:{}",
                    if id <= 4 { "A" } else { "B" },
                    if id <= 4 { id } else { id - 4 }
                )),
                "{text}"
            );
        }
        for word in [
            "模拟设备",
            "控制范围",
            "过期",
            "未知",
            "空格 全停",
            "q 退出",
            "Kp/Kd",
            "实际速度",
            "0 °/s",
        ] {
            assert!(text.contains(word), "missing {word}: {text}");
        }
    }
    #[test]
    fn debug_viewport_tracks_selected_motor_without_hiding_warning() {
        let mut view = fixture();
        view.debug = true;
        for (width, height) in [(60, 20), (80, 24), (120, 32)] {
            let (text, _) = render(&view, width, height, true);
            for word in ["B:4", "主机扭矩上限已关闭", "空格 全停", "q 退出"] {
                assert!(text.contains(word), "{text}");
            }
            if width == 60 {
                assert!(!text.contains("A:1"), "seven-row debug viewport: {text}");
            }
        }
    }
    #[test]
    fn cjk_edit_keeps_typed_value_scope_and_risk_visible() {
        let mut view = fixture();
        view.page = "edit".into();
        view.selected = 0;
        view.input = Some((
            "相对目标 mm".into(),
            "-12.5".into(),
            "锁定 A:1；速度 1 mm/s；范围 -20..20".into(),
        ));
        view.alert = "反馈过期：禁止提交".into();
        view.hints = vec![
            ("Enter".into(), "提交一次".into()),
            ("Esc".into(), "取消".into()),
        ];
        let (text, _) = render(&view, 60, 20, true);
        for word in ["-12.5", "锁定 A:1", "禁止提交", "Enter", "空格 全停"] {
            assert!(text.contains(word), "{text}");
        }
    }
    #[test]
    fn all_pages_render_faults_unknown_and_help_without_color() {
        for page in [
            "discovery",
            "help",
            "diagnostics",
            "parameters",
            "review",
            "exit",
        ] {
            let mut view = fixture();
            view.page = page.into();
            view.alert = "故障：结果未知，不自动重试".into();
            view.body = vec!["没有收到终态；Esc 返回，q 请求安全退出".into()];
            for (width, height) in [(39, 10), (60, 20), (80, 24), (120, 32), (1, 1)] {
                let (text, buf) = render(&view, width, height, true);
                assert!(!text.contains('\u{1b}'));
                for cell in buf.content {
                    assert_eq!(cell.fg, Color::Reset);
                    assert_eq!(cell.bg, Color::Reset);
                }
                if width >= 60 {
                    assert!(text.contains("故障"), "{page}: {text}");
                }
            }
        }
    }
    #[test]
    fn wide_layout_has_three_named_action_sections() {
        let (text, _) = render(&fixture(), 120, 32, true);
        for title in [
            "位置与运动",
            "参数",
            "设备操作",
            "实际速度",
            "Kp/Kd",
            "Tab",
            "P65MAX-S",
        ] {
            assert!(text.contains(title), "{text}");
        }
        assert!(
            !text
                .chars()
                .any(|ch| ('\u{2500}'..='\u{257f}').contains(&ch)),
            "ASCII fallback: {text}"
        );
    }
    #[test]
    fn direct_actions_at_floor_keep_motion_device_and_navigation_keys() {
        let mut view = fixture();
        view.selected = 0;
        view.actions = [
            ("r", "相对目标"),
            ("p", "绝对目标"),
            ("f", "正向点动"),
            ("b", "反向点动"),
            ("a", "点动步长"),
            ("e", "使能"),
            ("d", "失能/断线圈"),
            ("v", "清错保持失能"),
            ("m", "机械设零"),
            ("z", "会话零"),
            ("!", "手动报警确认"),
            ("i", "诊断"),
            ("P", "完整参数"),
            ("?", "帮助"),
            ("s", "速度mm/s"),
            ("t", "加减速"),
            ("c", "比例mm/转"),
            ("n", "修改本台ID"),
            ("g", "同型号组/单台"),
            ("D", "全部已登记B断线圈采集"),
            ("l", "软件范围"),
        ]
        .iter()
        .map(|(k, v)| (k.to_string(), v.to_string()))
        .collect();
        let (text, _) = render(&view, 60, 20, true);
        for word in [
            "[r/p]",
            "[f/b]",
            "[e]",
            "[d]",
            "[v]",
            "[m]",
            "[s]",
            "PMMP4010B",
            "Tab",
            "空格 全停",
        ] {
            assert!(text.contains(word), "missing {word}: {text}");
        }
    }
    #[test]
    fn debug_mixed_motor_modes_are_visible_per_id_at_floor_and_wide() {
        let mut view = fixture();
        view.debug = true;
        view.selected = 1;
        view.motors = [
            ("A", 1, "主机步进"),
            ("B", 1, "原生最终位置"),
            ("B", 2, "主机步进"),
            ("B", 3, ""),
        ]
        .iter()
        .map(|(model, id, mode)| MotorRow {
            model: (*model).into(),
            id: *id,
            mode: (*mode).into(),
            status: "新 失能".into(),
            position: if *model == "A" { "1 mm" } else { "1 °" }.into(),
            velocity: if *model == "A" { "0 mm/s" } else { "0 °/s" }.into(),
            target: if *model == "A" { "2 mm" } else { "2 °" }.into(),
            error: if *model == "A" { "" } else { "-1 °" }.into(),
            gains: if *model == "B" { "4/0.5" } else { "" }.into(),
            ..Default::default()
        })
        .collect();
        for (width, height) in [(60, 20), (80, 24), (100, 30), (120, 32)] {
            let (text, _) = render(&view, width, height, true);
            for (id, mode) in [(1, "原生"), (2, "步进"), (3, "未知")] {
                let row = text
                    .lines()
                    .find(|line| line.contains(&format!("B:{id}")))
                    .unwrap();
                for value in [mode, "1 °", "2 °", "-1 °", "4/0.5"] {
                    assert!(row.contains(value), "{width}: missing {value}: {row}");
                }
            }
            let a = text.lines().find(|line| line.contains("A:1")).unwrap();
            assert!(
                !a.contains("步进") && !a.contains("原生") && !a.contains("未知"),
                "{a}"
            );
        }
        let linear = plain(&view);
        assert!(linear.contains("模式 原生"));
        assert!(linear.contains("模式 步进"));
        assert!(linear.contains("模式 未知"));
        assert!(!linear
            .lines()
            .find(|line| line.contains("A:1"))
            .unwrap()
            .contains("模式"));
    }
    #[test]
    fn spare_narrow_rows_show_selected_settings_and_parameter_entry() {
        let mut view = fixture();
        view.motors.truncate(2);
        view.selected = 0;
        view.actions.push(("P".into(), "完整参数".into()));
        view.parameters = vec![
            ("设速".into(), "1 mm/s".into(), "s".into()),
            ("软件范围".into(), "[-50,50]".into(), "l".into()),
        ];
        let (text, _) = render(&view, 60, 20, true);
        for label in ["[P] 参数", "[s] 设速：1 mm/s", "[l] 软件范围：[-50,50]"] {
            assert!(text.contains(label), "{text}");
        }
        view.motors[0].error.clear();
        let (wide, _) = render(&view, 120, 32, true);
        let caption = wide.lines().find(|line| line.starts_with("位置 ")).unwrap();
        assert!(!caption.contains("误差"), "{caption}");
        let linear = plain(&view);
        let a = linear.lines().find(|line| line.contains("A:1")).unwrap();
        assert!(!a.contains("误差") && !a.contains("Kp/Kd"), "{a}");
    }
    #[test]
    fn compact_unknown_and_debug_gain_values_remain_readable() {
        let mut view = fixture();
        view.debug = true;
        for motor in &mut view.motors {
            motor.error = "反馈-请求 Unknown".into();
        }
        let (text, _) = render(&view, 60, 20, true);
        assert_eq!(text.matches("Unknown").count(), 7, "{text}");
        assert!(text.matches("450/0.3").count() >= 4, "{text}");
    }
    #[test]
    fn short_and_empty_motor_lists_leave_room_for_detail() {
        let mut view = fixture();
        view.page = "help".into();
        view.motors.truncate(2);
        view.selected = 0;
        view.body = (0..9).map(|i| format!("帮助第{i}行")).collect();
        let (text, _) = render(&view, 60, 20, true);
        assert!(text.contains("帮助第8行"), "{text}");
        view.page = "discovery".into();
        view.motors.clear();
        view.body = vec!["发现为空：R重新发现，q退出".into()];
        let (text, _) = render(&view, 60, 20, true);
        assert!(text.contains("发现为空"), "{text}");
    }
    #[test]
    fn parameters_scroll_as_one_document_after_body() {
        let mut view = fixture();
        view.page = "parameters".into();
        view.body = vec!["正文首行".into()];
        view.parameters = (0..20)
            .map(|i| (format!("参数{i}"), format!("数值{i}"), "P".into()))
            .collect();
        view.scroll = 9;
        let (text, _) = render(&view, 60, 20, true);
        assert!(text.contains("参数8"), "{text}");
        assert!(!text.contains("正文首行"));
        assert!(!text.contains("参数0："));
        assert!(text.contains("q 退出"));
    }
    #[test]
    #[ignore = "requires explicit local C++ mock DSO and output path"]
    fn emit_native_mock_testbackend_preview_when_requested() {
        let output_path =
            std::env::var_os("KM3_RUST_MOCK_UI_PREVIEW").expect("explicit preview path required");
        let library =
            std::env::var_os("KM3_RUST_MOCK_LIBRARY").expect("explicit local mock DSO required");
        let root = std::path::PathBuf::from(&output_path)
            .parent()
            .unwrap()
            .join("screen-native-mock");
        let opts = crate::cli::Options {
            mock: true,
            multi: true,
            scenario: 2,
            debug: std::env::var_os("KM3_RUST_MOCK_DEBUG").is_some(),
            library: library.into(),
            log_root: root,
            config: crate::cli::load_config(None).unwrap(),
            ..Default::default()
        };
        let mut engine = crate::engine::Engine::new(opts);
        engine.input(crate::contract::Input::Resize(120, 32));
        let deadline = std::time::Instant::now() + std::time::Duration::from_secs(8);
        while engine.view().page != "main" && std::time::Instant::now() < deadline {
            engine.tick();
            std::thread::sleep(std::time::Duration::from_millis(10));
        }
        assert_eq!(engine.view().page, "main", "{:?}", engine.view());
        for _ in 0..20 {
            engine.tick();
            std::thread::sleep(std::time::Duration::from_millis(10));
        }
        let mut output = String::from(
            "本地 C++ 原生 mock 会话 / 实际 Rust Engine View + Ratatui TestBackend；非设备验收\n\n",
        );
        for key in [
            None,
            Some(crate::contract::Key::Tab),
            Some(crate::contract::Key::Char('r')),
            Some(crate::contract::Key::Esc),
            Some(crate::contract::Key::Char('P')),
            Some(crate::contract::Key::Esc),
            Some(crate::contract::Key::Char('?')),
        ] {
            if let Some(key) = key {
                engine.input(crate::contract::Input::Key(key));
                engine.tick();
            }
            let view = engine.view();
            for (width, height) in [(60, 20), (80, 24), (120, 32)] {
                output.push_str(&format!(
                    "--- {} {width}x{height} ---\n{}\n\n",
                    view.page,
                    render(&view, width, height, true).0
                ));
            }
        }
        std::fs::write(&output_path, &output).unwrap();
        engine.input(crate::contract::Input::Quit);
        for _ in 0..50 {
            engine.tick();
            std::thread::sleep(std::time::Duration::from_millis(10));
        }
        // This is the documented explicit local-mock exit capture, never an
        // automatic retry and never a motion/enable operation.
        engine.input(crate::contract::Input::Key(crate::contract::Key::Char('D')));
        let deadline = std::time::Instant::now() + std::time::Duration::from_secs(8);
        while !engine.view().done && std::time::Instant::now() < deadline {
            engine.tick();
            std::thread::sleep(std::time::Duration::from_millis(10));
        }
        if !engine.view().done {
            // Explicit fixture operator step: preserve Unknown and ask native to
            // release communication resources. This never asserts physical stop.
            engine.input(crate::contract::Input::Key(crate::contract::Key::Char('u')));
            let deadline = std::time::Instant::now() + std::time::Duration::from_secs(8);
            while !engine.view().done && std::time::Instant::now() < deadline {
                engine.tick();
                std::thread::sleep(std::time::Duration::from_millis(10));
            }
        }
        assert!(
            engine.view().done,
            "mock cleanup not confirmed: {:?}",
            engine.view()
        );
        output.push_str(&format!(
            "--- 原生mock退出回执；资源释放不证明物理停止 ---\n{}",
            plain(&engine.view())
        ));
        std::fs::write(output_path, output).unwrap();
    }
    #[test]
    fn emit_actual_testbackend_fixture_preview() {
        if let Some(path) = std::env::var_os("KM3_RUST_UI_PREVIEW") {
            let mut output = String::from(
                "纯布局夹具 / 实际 Ratatui TestBackend 缓冲；非运行时、非设备反馈\n\n",
            );
            for (width, height) in [(60, 20), (80, 24), (120, 32)] {
                for page in ["main", "edit", "help", "exit"] {
                    let mut view = fixture();
                    view.page = page.into();
                    if page == "edit" {
                        view.input =
                            Some(("相对目标".into(), "-12.5".into(), "锁定 B:4；单位 °".into()));
                    }
                    if page != "main" {
                        view.body = vec!["结果未知时不重发；所有数值为布局夹具".into()];
                    }
                    output.push_str(&format!(
                        "--- {width}x{height} {page} ---\n{}\n\n",
                        render(&view, width, height, true).0
                    ));
                }
            }
            let mut mixed = fixture();
            mixed.debug = true;
            mixed.motors[4].mode = "原生最终位置".into();
            mixed.motors[5].mode = "主机步进".into();
            mixed.motors[6].mode.clear();
            for (width, height) in [(60, 20), (120, 32)] {
                output.push_str(&format!(
                    "--- 调试逐台混合模式 {width}x{height} / 纯布局夹具 ---\n{}\n\n",
                    render(&mixed, width, height, true).0
                ));
            }
            std::fs::write(path, output).unwrap();
        }
    }
}
