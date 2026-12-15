//! Presentation snapshots contain facts only; rendering has no native authority.
#[derive(Clone, Debug, PartialEq)]
pub enum Key {
    Char(char),
    Ctrl(char),
    Enter,
    Esc,
    Tab,
    Backspace,
    Up,
    Down,
    PageUp,
    PageDown,
    Home,
    End,
    Delete,
    Other,
}
#[derive(Clone, Debug)]
pub enum Input {
    Key(Key),
    Resize(u16, u16),
    Quit,
    Suspend,
}
#[derive(Clone, Debug, Default)]
pub struct MotorRow {
    pub model: String,
    pub id: u32,
    pub selected_group: bool,
    pub status: String,
    pub position: String,
    pub velocity: String,
    pub target: String,
    pub error: String,
    pub gains: String,
    pub mode: String,
}
#[derive(Clone, Debug, Default)]
pub struct View {
    pub page: String,
    pub mode: String,
    pub mock: bool,
    pub debug: bool,
    pub scope: String,
    pub connection: String,
    pub motors: Vec<MotorRow>,
    pub selected: usize,
    pub parameters: Vec<(String, String, String)>,
    pub actions: Vec<(String, String)>,
    pub body: Vec<String>,
    pub input: Option<(String, String, String)>,
    pub result: String,
    pub alert: String,
    pub hints: Vec<(String, String)>,
    pub scroll: usize,
    pub exiting: bool,
    pub done: bool,
}
