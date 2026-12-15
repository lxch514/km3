use serde_json::{json, Value};
use std::{
    env, fs,
    path::{Path, PathBuf},
    process::Command as Process,
};
pub mod json;
mod usb;
pub const HELP:&str = "用法：km3-lift-tui [选项]\n机身抬降中文台架（Rust + C++ C ABI）\n  --mock               原生 C++ 模拟，禁止真实 USB/CAN\n  --multi              多机工作集\n  --debug              B手动调试（自动多机，关闭B软件限位和主机扭矩上限）\n  --mock-discovery single|empty|multiple|silent|abort\n  --demo               原生模拟演示，必须配合 --mock\n  --no-tui             线性中文交互\n  --once               只读启动摘要，不加载库或创建日志\n  --config PATH        JSON配置\n  --state-file PATH    多机持久设置\n  --library PATH       C ABI共享库绝对路径\n  --helper PATH        传输辅助进程绝对路径\n  --log-root PATH      日志根目录（默认 /data/km3/lift-bench-logs）\n  --rows N --cols N    终端尺寸覆盖\n  --ascii              ASCII边框\n  --list-modules       只读模块枚举，原样传递辅助进程选项\n  --usb-preflight PORT 只读USB预检；auto自动解析\n  -h, --help           帮助";
#[derive(Clone, Debug, Default)]
pub struct Options {
    pub mock: bool,
    pub multi: bool,
    pub debug: bool,
    pub scenario: u32,
    pub library: PathBuf,
    pub helper: PathBuf,
    pub log_root: PathBuf,
    pub state_file: Option<PathBuf>,
    pub config: Value,
    pub rows: Option<u16>,
    pub cols: Option<u16>,
    pub ascii: bool,
    pub no_tui: bool,
    pub once: bool,
    pub demo: bool,
}
pub enum Command {
    Help,
    Checked,
    Run(Options),
    List(Options, Vec<String>),
}
fn defaults() -> Value {
    json!({"node_a":0,"joint_b":0,"mm_per_rev":4.0,"min_mm":-50.0,"max_mm":50.0,"min_deg":-30.0,"max_deg":30.0,"kp":3.0,"kd":1.0,"max_speed_rad_s":0.10,"torque_limit_nm":2.1,"device_type":41,"channel_a":1,"channel_b":0,"serial":"","ownership_directory":"/data/km3/hwtools/lys-ownership","b_arrival_timeout_ms":30000})
}
pub fn load_config(path: Option<&Path>) -> Result<Value, String> {
    let mut result = defaults();
    if let Some(path) = path {
        let data: Value = json::parse(&fs::read(path).map_err(|e| format!("无法读取配置：{e}"))?)
            .map_err(|e| format!("配置JSON无效：{e}"))?;
        let obj = data.as_object().ok_or("配置必须是对象")?;
        for (k, v) in obj {
            if result.get(k).is_none() {
                return Err(format!("配置包含未知字段：{k}"));
            }
            result[k] = v.clone();
        }
    }
    for (k, v) in result.as_object().unwrap() {
        if ["serial", "ownership_directory"].contains(&k.as_str()) {
            if !v.is_string() {
                return Err(format!("配置字段必须是文本：{k}"));
            }
        } else if [
            "node_a",
            "joint_b",
            "device_type",
            "channel_a",
            "channel_b",
            "b_arrival_timeout_ms",
        ]
        .contains(&k.as_str())
        {
            if v.as_u64().filter(|v| *v <= u32::MAX as u64).is_none() {
                return Err(format!("必须是 uint32 整数：{k}"));
            }
        } else if v.as_f64().filter(|v| v.is_finite()).is_none() {
            return Err(format!("配置数值无效：{k}"));
        }
    }
    if !(1000..=600000).contains(&result["b_arrival_timeout_ms"].as_u64().unwrap()) {
        return Err("B到位等待必须为1000..600000毫秒".into());
    }
    Ok(result)
}
pub fn parse(args: impl Iterator<Item = String>) -> Result<Command, String> {
    let args: Vec<String> = args.collect();
    if args
        .iter()
        .any(|s| s == "--usb-preflight" || s.starts_with("--usb-preflight="))
        && args.iter().any(|s| s == "--mock" || s == "--once")
    {
        return Err("USB预检不能与--mock或--once组合".into());
    }
    if args.iter().any(|s| s == "--help" || s == "-h") {
        return Ok(Command::Help);
    }
    let exe = env::current_exe().map_err(|e| e.to_string())?;
    let base = exe.parent().unwrap();
    let library = env::var_os("KM3_LIFT_BENCH_LIBRARY")
        .map(PathBuf::from)
        .unwrap_or_else(|| base.join("libkm3_lift_bench.so"));
    let mut opts = Options {
        library: library.clone(),
        helper: library.parent().unwrap_or(base).join("km3-lift-can-helper"),
        log_root: PathBuf::from("/data/km3/lift-bench-logs"),
        ..Default::default()
    };
    let mut config = None;
    let mut helper_explicit = false;
    let mut list = false;
    let mut list_args = Vec::new();
    let mut i = 0;
    while i < args.len() {
        let raw = &args[i];
        let (name, inline) = raw
            .split_once('=')
            .map(|(a, b)| (a, Some(b.to_owned())))
            .unwrap_or((raw.as_str(), None));
        if name == "--list-modules" {
            list = true;
            i += 1;
            continue;
        }
        if list && !["--library", "--helper", "--config", "--mock"].contains(&name) {
            list_args.push(raw.clone());
            i += 1;
            continue;
        }
        if inline.is_some()
            && [
                "--mock", "--multi", "--debug", "--ascii", "--once", "--no-tui", "--demo",
            ]
            .contains(&name)
        {
            return Err(format!("{name} 不接受附加值"));
        }
        let mut val = || -> Result<String, String> {
            if let Some(v) = inline.clone() {
                Ok(v)
            } else {
                i += 1;
                args.get(i)
                    .cloned()
                    .ok_or_else(|| format!("{name} 需要参数"))
            }
        };
        match name {
            "--mock" => opts.mock = true,
            "--multi" => opts.multi = true,
            "--debug" => {
                opts.debug = true;
                opts.multi = true
            }
            "--ascii" => opts.ascii = true,
            "--once" => opts.once = true,
            "--no-tui" => opts.no_tui = true,
            "--demo" => opts.demo = true,
            "--library" => opts.library = PathBuf::from(val()?),
            "--helper" => {
                opts.helper = PathBuf::from(val()?);
                helper_explicit = true
            }
            "--log-root" => opts.log_root = PathBuf::from(val()?),
            "--state-file" => opts.state_file = Some(PathBuf::from(val()?)),
            "--config" => config = Some(PathBuf::from(val()?)),
            "--rows" => opts.rows = Some(val()?.parse().map_err(|_| "行数必须为0..65535整数")?),
            "--cols" => opts.cols = Some(val()?.parse().map_err(|_| "列数必须为0..65535整数")?),
            "--mock-discovery" => {
                opts.scenario = match val()?.as_str() {
                    "single" => 0,
                    "empty" => 1,
                    "multiple" => 2,
                    "silent" => 3,
                    "abort" => 4,
                    _ => return Err("模拟发现情景无效".into()),
                }
            }
            "--usb-preflight" => {
                usb::preflight(&val()?)?;
                return Ok(Command::Checked);
            }
            _ => return Err(format!("未知选项：{raw}")),
        }
        i += 1;
    }
    if !helper_explicit {
        opts.helper = opts
            .library
            .parent()
            .unwrap_or(base)
            .join("km3-lift-can-helper")
    }
    if opts.state_file.is_some() && !opts.multi {
        return Err("--state-file 仅适用于 --multi".into());
    }
    if opts.demo && !opts.mock {
        return Err("--demo 必须与 --mock 一起使用".into());
    }
    if opts.demo && opts.multi {
        return Err("--multi 使用交互流程；--demo 仅用于双轴演示".into());
    }
    if opts.scenario != 0 && !opts.mock {
        return Err("非默认发现情景必须配合 --mock".into());
    }
    if config.is_none() && base.join("config.json").is_file() {
        config = Some(base.join("config.json"));
    }
    opts.config = load_config(config.as_deref())?;
    if list {
        Ok(Command::List(opts, list_args))
    } else {
        Ok(Command::Run(opts))
    }
}
pub fn startup_preflight(opts: &Options, input_tty: bool, output_tty: bool) -> Result<(), String> {
    let configured = env::var("KM3_LIFT_FIXED_FD2_PORT").ok();
    if let Some(port) = usb::startup(
        opts,
        input_tty,
        output_tty,
        configured.as_deref(),
        Path::new("/sys/bus/usb/devices"),
    )? {
        env::set_var("KM3_LIFT_FIXED_FD2_PORT", port)
    }
    Ok(())
}
pub fn list_modules(opts: Options, args: Vec<String>) -> i32 {
    if opts.mock {
        eprintln!("--mock 不访问真实模块；请使用交互模拟发现。");
        return 2;
    }
    if !opts.mock {
        let explicit = args
            .windows(2)
            .find(|w| w[0] == "--fixed-fd2-port")
            .map(|w| w[1].clone())
            .or_else(|| {
                args.iter()
                    .find_map(|a| a.strip_prefix("--fixed-fd2-port=").map(str::to_owned))
            });
        let configured = env::var("KM3_LIFT_FIXED_FD2_PORT").ok();
        let check = usb::selection(
            explicit.as_deref(),
            configured.as_deref(),
            Path::new("/sys/bus/usb/devices"),
        );
        match check {
            Ok(Some(port)) => env::set_var("KM3_LIFT_FIXED_FD2_PORT", port),
            Ok(None) => {}
            Err(e) => {
                eprintln!("USB预检失败：{e}");
                return 1;
            }
        }
    }
    if !opts.helper.is_absolute() {
        eprintln!("辅助进程必须是绝对路径");
        return 2;
    }
    match Process::new(opts.helper)
        .arg("--list-modules")
        .args(args)
        .status()
    {
        Ok(s) => s.code().unwrap_or(1),
        Err(e) => {
            eprintln!("无法启动模块枚举：{e}");
            1
        }
    }
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn config_rejects_bad() {
        let mut c = defaults();
        c["node_a"] = json!(true);
        let p = std::env::temp_dir().join(format!("lift-config-{}", std::process::id()));
        fs::write(&p, c.to_string()).unwrap();
        assert!(load_config(Some(&p)).is_err());
        fs::remove_file(p).unwrap()
    }
    #[test]
    fn offline_options() {
        let c = parse(
            ["--debug", "--mock", "--once"]
                .into_iter()
                .map(str::to_owned),
        )
        .unwrap();
        assert!(matches!(
            c,
            Command::Run(Options {
                multi: true,
                debug: true,
                once: true,
                ..
            })
        ));
        assert!(parse(["--demo"].into_iter().map(str::to_owned)).is_err())
    }
    #[test]
    fn explicit_config_and_helper_paths_are_not_guessed_from_cwd() {
        let path =
            std::env::temp_dir().join(format!("lift-cli-explicit-{}.json", std::process::id()));
        fs::write(&path, br#"{"mm_per_rev":9}"#).unwrap();
        let args = vec![
            "--library".into(),
            "/frozen/libkm3_lift_bench.so".into(),
            "--config".into(),
            path.to_string_lossy().into_owned(),
            "--once".into(),
        ];
        let Command::Run(opts) = parse(args.into_iter()).unwrap() else {
            panic!("run options expected")
        };
        assert_eq!(opts.config["mm_per_rev"], 9);
        assert_eq!(opts.helper, PathBuf::from("/frozen/km3-lift-can-helper"));
        let Command::Run(opts) = parse(
            [
                "--helper",
                "/explicit/helper",
                "--library",
                "/other/libkm3_lift_bench.so",
                "--once",
            ]
            .into_iter()
            .map(str::to_owned),
        )
        .unwrap() else {
            panic!("run options expected")
        };
        assert_eq!(opts.helper, PathBuf::from("/explicit/helper"));
        fs::remove_file(path).unwrap();
    }
}
