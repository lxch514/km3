use std::{env, fs, path::Path};
fn valid_name(s: &str) -> bool {
    let Some((bus, ports)) = s.split_once('-') else {
        return false;
    };
    !bus.is_empty()
        && bus.bytes().all(|b| b.is_ascii_digit())
        && ports
            .split('.')
            .all(|p| !p.is_empty() && p.bytes().all(|b| b.is_ascii_digit()))
}
fn resolve(root: &Path) -> Result<String, String> {
    let mut ports = Vec::new();
    for e in fs::read_dir(root).map_err(|e| format!("无法读取USB sysfs：{e}"))? {
        let e = e.map_err(|e| e.to_string())?;
        let name = e.file_name().to_string_lossy().into_owned();
        if !valid_name(&name) {
            continue;
        }
        let vendor = fs::read_to_string(e.path().join("idVendor"))
            .map_err(|e| format!("无法确认USB厂商：{e}"))?;
        let product = fs::read_to_string(e.path().join("idProduct"))
            .map_err(|e| format!("无法确认USB型号：{e}"))?;
        if vendor.trim().eq_ignore_ascii_case("3068") && product.trim().eq_ignore_ascii_case("0009")
        {
            ports.push(name)
        }
    }
    ports.sort();
    match ports.len() {
        0 => Err("未检测到USB设备3068:0009；请检查连接及供电".into()),
        1 => Ok(ports.remove(0)),
        _ => Err(format!(
            "检测到多个USB设备3068:0009：{}；请确认并仅保留指定设备",
            ports.join("、")
        )),
    }
}
pub(super) fn selection(
    explicit: Option<&str>,
    configured: Option<&str>,
    root: &Path,
) -> Result<Option<String>, String> {
    let Some(port) = explicit.or(configured) else {
        return Ok(None);
    };
    if port.is_empty() {
        return Err("固定FD2 USB物理端口为空".into());
    }
    let current = resolve(root)?;
    if port != "auto" && port != current {
        return Err(format!(
            "USB设备当前端口为{current}，配置端口为{port}；请人工确认连接"
        ));
    }
    Ok(Some(current))
}
pub(super) fn startup(
    opts: &super::Options,
    input_tty: bool,
    output_tty: bool,
    configured: Option<&str>,
    root: &Path,
) -> Result<Option<String>, String> {
    if opts.mock || opts.once || !input_tty || !output_tty {
        return Ok(None);
    }
    selection(None, configured, root)
}
pub fn preflight(port: &str) -> Result<(), String> {
    if let Some(current) = selection(Some(port), None, Path::new("/sys/bus/usb/devices"))? {
        env::set_var("KM3_LIFT_FIXED_FD2_PORT", current)
    }
    Ok(())
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn topology_names() {
        for n in ["5-1.2", "1-1", "12-12.3"] {
            assert!(valid_name(n))
        }
        for n in ["usb1", "1-", "-1", "1-2x"] {
            assert!(!valid_name(n))
        }
    }
    #[test]
    fn unique_topology_and_incomplete_enumeration_fail_closed() {
        let root = std::env::temp_dir().join(format!("lift-usb-fixture-{}", std::process::id()));
        let _ = fs::remove_dir_all(&root);
        fs::create_dir_all(root.join("5-1.2")).unwrap();
        assert!(resolve(&root).is_err());
        fs::write(root.join("5-1.2/idVendor"), "3068\n").unwrap();
        fs::write(root.join("5-1.2/idProduct"), "0009\n").unwrap();
        assert_eq!(resolve(&root).unwrap(), "5-1.2");
        fs::create_dir(root.join("5-1.3")).unwrap();
        fs::write(root.join("5-1.3/idVendor"), "3068").unwrap();
        fs::write(root.join("5-1.3/idProduct"), "0009").unwrap();
        assert!(resolve(&root).is_err());
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn real_start_and_list_share_fixed_port_guards_offline_skips_all_sysfs() {
        let root = std::env::temp_dir().join(format!("lift-usb-parity-{}", std::process::id()));
        let _ = fs::remove_dir_all(&root);
        fs::create_dir_all(root.join("5-1.2")).unwrap();
        fs::write(root.join("5-1.2/idVendor"), "3068").unwrap();
        fs::write(root.join("5-1.2/idProduct"), "0009").unwrap();
        let opts = super::super::Options::default();
        assert_eq!(
            startup(&opts, true, true, Some("auto"), &root).unwrap(),
            Some("5-1.2".into())
        );
        assert!(startup(&opts, true, true, Some("3-1"), &root).is_err());
        assert_eq!(
            selection(Some("5-1.2"), Some("3-1"), &root).unwrap(),
            Some("5-1.2".into())
        );
        assert!(selection(Some("3-1"), Some("5-1.2"), &root).is_err());
        let missing = root.join("never-exists");
        let mock = super::super::Options {
            mock: true,
            ..Default::default()
        };
        assert_eq!(
            startup(&mock, true, true, Some("auto"), &missing).unwrap(),
            None
        );
        assert_eq!(
            startup(&opts, false, true, Some("auto"), &missing).unwrap(),
            None
        );
        assert_eq!(
            startup(&opts, true, false, Some("auto"), &missing).unwrap(),
            None
        );
        let once = super::super::Options {
            once: true,
            ..Default::default()
        };
        assert_eq!(
            startup(&once, true, true, Some("auto"), &missing).unwrap(),
            None
        );
        fs::remove_dir_all(root).unwrap();
    }
}
