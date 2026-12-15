//! The UI owns terminal resources; the engine owns native resources on its worker.
use crate::{
    cli::Options,
    contract::{Input, Key, View},
    screen,
};
use crossterm::{
    cursor::{Hide, Show},
    event::{self, Event, KeyCode, KeyEvent, KeyEventKind, KeyModifiers},
    execute,
    terminal::{disable_raw_mode, enable_raw_mode, EnterAlternateScreen, LeaveAlternateScreen},
};
use ratatui::{backend::CrosstermBackend, layout::Rect, Terminal, TerminalOptions, Viewport};
use signal_hook::{
    consts::signal::{SIGINT, SIGTERM, SIGTSTP},
    iterator::Signals,
};
use std::{
    io::{self, Write},
    time::Duration,
};

/// Partial initialization and unwinding both restore the shell's input/display.
struct TerminalGuard {
    raw: bool,
    alternate: bool,
}
impl TerminalGuard {
    fn enter(alternate: bool) -> io::Result<Self> {
        let mut guard = Self {
            raw: false,
            alternate: false,
        };
        enable_raw_mode()?;
        guard.raw = true;
        if alternate {
            // Mark before writing: an interrupted write may have entered the screen.
            guard.alternate = true;
            execute!(io::stdout(), EnterAlternateScreen, Hide)?;
        }
        Ok(guard)
    }
}
impl Drop for TerminalGuard {
    fn drop(&mut self) {
        let mut output = io::stdout();
        let _ = execute!(output, Show);
        if self.alternate {
            let _ = execute!(output, LeaveAlternateScreen);
        }
        let _ = output.flush();
        if self.raw {
            let _ = disable_raw_mode();
        }
    }
}

fn translate(key: KeyEvent) -> Option<Input> {
    // Enhanced keyboards distinguish repeat from press. Release events also carry
    // no authority. Legacy duplicated bytes are additionally invalidated by Engine.
    if key.kind != KeyEventKind::Press {
        return None;
    }
    // Modified printable shortcuts have no authority. In particular Crossterm
    // decodes legacy ESC+letter sequences as Alt: never reinterpret those as a
    // plain device action. Independently decoded Esc then a key remain separate.
    if key.modifiers.intersects(
        KeyModifiers::ALT | KeyModifiers::SUPER | KeyModifiers::HYPER | KeyModifiers::META,
    ) {
        return None;
    }
    if key.modifiers.contains(KeyModifiers::CONTROL) {
        return match key.code {
            KeyCode::Char('c' | 'C') => Some(Input::Quit),
            KeyCode::Char('z' | 'Z') => Some(Input::Suspend),
            KeyCode::Char('u' | 'U') => Some(Input::Key(Key::Ctrl('u'))),
            _ => None,
        };
    }
    Some(Input::Key(match key.code {
        KeyCode::Char(c) => Key::Char(c),
        KeyCode::Enter => Key::Enter,
        KeyCode::Esc => Key::Esc,
        KeyCode::Tab | KeyCode::BackTab => Key::Tab,
        KeyCode::Backspace => Key::Backspace,
        KeyCode::Up => Key::Up,
        KeyCode::Down => Key::Down,
        KeyCode::PageUp => Key::PageUp,
        KeyCode::PageDown => Key::PageDown,
        KeyCode::Home => Key::Home,
        KeyCode::End => Key::End,
        KeyCode::Delete => Key::Delete,
        _ => Key::Other,
    }))
}

pub fn run(
    opts: &Options,
    mut event: impl FnMut(Input),
    mut latest: impl FnMut() -> View,
) -> io::Result<()> {
    if opts.no_tui {
        return Err(io::Error::new(
            io::ErrorKind::InvalidInput,
            "线性模式应使用线性输入入口",
        ));
    }
    let result = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
        run_session(opts, &mut event, &mut latest)
    }));
    match result {
        Ok(result) => result,
        Err(_) => {
            event(Input::Quit);
            Err(io::Error::other("终端界面异常；已请求安全关闭"))
        }
    }
}

fn run_session(
    opts: &Options,
    event: &mut impl FnMut(Input),
    latest: &mut impl FnMut() -> View,
) -> io::Result<()> {
    // Register handlers before raw mode so external termination cannot strand it.
    let mut signals = Signals::new([SIGINT, SIGTERM, SIGTSTP])?;
    let _guard = match TerminalGuard::enter(true) {
        Ok(guard) => guard,
        Err(error) => {
            event(Input::Quit);
            return Err(error);
        }
    };
    let (detected_width, detected_height) = crossterm::terminal::size().unwrap_or((80, 24));
    let width = opts.cols.unwrap_or(if detected_width == 0 {
        80
    } else {
        detected_width
    });
    let height = opts.rows.unwrap_or(if detected_height == 0 {
        24
    } else {
        detected_height
    });
    let mut terminal = match Terminal::with_options(
        CrosstermBackend::new(io::stdout()),
        TerminalOptions {
            viewport: Viewport::Fixed(Rect::new(0, 0, width, height)),
        },
    ) {
        Ok(terminal) => terminal,
        Err(error) => {
            event(Input::Quit);
            return Err(error);
        }
    };
    let color = std::env::var_os("NO_COLOR").is_none();
    event(Input::Resize(width, height));
    let mut old_frame = String::new();
    let mut first_error = None;
    loop {
        for signal in signals.pending() {
            event(if signal == SIGTSTP {
                Input::Suspend
            } else {
                Input::Quit
            });
        }
        let view = latest();
        if view.done {
            break;
        }
        // Ratatui diffs the terminal buffer; this state fingerprint prevents even
        // rebuilding unchanged frames.
        let fingerprint = format!("{view:?}");
        if fingerprint != old_frame {
            let result = terminal
                .draw(|frame| screen::draw(frame, &view, opts.ascii, color))
                .map(|_| ());
            if let Err(error) = result {
                if first_error.is_none() {
                    first_error = Some(error);
                    event(Input::Quit);
                }
            }
            old_frame = fingerprint;
        }
        match event::poll(Duration::from_millis(40)) {
            Ok(true) => match event::read() {
                Ok(Event::Key(key)) => {
                    if let Some(input) = translate(key) {
                        event(input);
                    }
                }
                Ok(Event::Resize(w, h)) => {
                    event(Input::Resize(w, h));
                    if let Err(error) = terminal.resize(Rect::new(0, 0, w, h)) {
                        if first_error.is_none() {
                            first_error = Some(error);
                            event(Input::Quit);
                        }
                    }
                    old_frame.clear();
                }
                Ok(_) => {}
                Err(error) => {
                    if first_error.is_none() {
                        first_error = Some(error);
                        event(Input::Quit);
                    }
                }
            },
            Ok(false) => {}
            Err(error) => {
                if first_error.is_none() {
                    first_error = Some(error);
                    event(Input::Quit);
                }
                // Avoid an error spin while retaining signal and owner polling.
                std::thread::sleep(Duration::from_millis(40));
            }
        }
    }
    match first_error {
        Some(error) => Err(error),
        None => Ok(()),
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn repeated_keys_never_submit() {
        for code in [KeyCode::Enter, KeyCode::Char('m'), KeyCode::Char('e')] {
            for kind in [KeyEventKind::Repeat, KeyEventKind::Release] {
                let key = KeyEvent {
                    code,
                    modifiers: KeyModifiers::NONE,
                    kind,
                    state: event::KeyEventState::NONE,
                };
                assert!(translate(key).is_none());
            }
        }
    }
    #[test]
    fn modified_letters_do_not_gain_plain_shortcut_authority() {
        for modifiers in [
            KeyModifiers::ALT,
            KeyModifiers::SUPER,
            KeyModifiers::HYPER,
            KeyModifiers::META,
            KeyModifiers::ALT | KeyModifiers::CONTROL,
            KeyModifiers::CONTROL,
            KeyModifiers::CONTROL | KeyModifiers::SHIFT,
        ] {
            for c in ['e', 'd', 'm', 'v', 'D', 'r', 'p', 'h', 'k'] {
                assert!(translate(KeyEvent::new(KeyCode::Char(c), modifiers)).is_none());
            }
        }
        assert!(matches!(
            translate(KeyEvent::new(KeyCode::Char('D'), KeyModifiers::SHIFT)),
            Some(Input::Key(Key::Char('D')))
        ));
        // No sticky suppression: independently decoded Escape and plain e retain
        // their distinct semantics. Only the decoded Alt+e event is rejected.
        assert!(matches!(
            translate(KeyEvent::new(KeyCode::Esc, KeyModifiers::NONE)),
            Some(Input::Key(Key::Esc))
        ));
        assert!(matches!(
            translate(KeyEvent::new(KeyCode::Char('e'), KeyModifiers::NONE)),
            Some(Input::Key(Key::Char('e')))
        ));
    }
    #[test]
    fn control_signals_are_safe_requests() {
        assert!(matches!(
            translate(KeyEvent::new(KeyCode::Char('c'), KeyModifiers::CONTROL)),
            Some(Input::Quit)
        ));
        assert!(matches!(
            translate(KeyEvent::new(KeyCode::Char('z'), KeyModifiers::CONTROL)),
            Some(Input::Suspend)
        ));
        assert!(matches!(
            translate(KeyEvent::new(KeyCode::Char(' '), KeyModifiers::NONE)),
            Some(Input::Key(Key::Char(' ')))
        ));
    }
}
