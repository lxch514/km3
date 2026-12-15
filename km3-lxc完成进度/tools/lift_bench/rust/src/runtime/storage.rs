use crate::cli::Options;
use serde_json::{json, Value};
use sha2::{Digest, Sha256};
use std::{
    fs::{self, File, OpenOptions},
    io::{self, Write},
    path::{Path, PathBuf},
    time::{SystemTime, UNIX_EPOCH},
};
fn invalid(message: impl ToString) -> io::Error {
    io::Error::new(io::ErrorKind::InvalidData, message.to_string())
}
fn sha(raw: &[u8]) -> String {
    format!("{:x}", Sha256::digest(raw))
}
pub fn atomic_write(path: &Path, data: &Value) -> io::Result<()> {
    let parent = path.parent().unwrap_or(Path::new("."));
    fs::create_dir_all(parent)?;
    let tmp = parent.join(format!(
        ".{}.{}.tmp",
        path.file_name().unwrap_or_default().to_string_lossy(),
        std::process::id()
    ));
    let mut created = false;
    let result = (|| {
        let mut f = OpenOptions::new().write(true).create_new(true).open(&tmp)?;
        created = true;
        serde_json::to_writer_pretty(&mut f, data)?;
        f.write_all(b"\n")?;
        f.sync_all()?;
        fs::rename(&tmp, path)?;
        File::open(parent)?.sync_all()
    })();
    if result.is_err() && created {
        let _ = fs::remove_file(tmp);
    }
    result
}
fn validate_member(model: u32, v: &Value) -> io::Result<()> {
    let o = v.as_object().ok_or_else(|| invalid("成员设置必须是对象"))?;
    let allowed = if model == 0 {
        &[
            "scale",
            "minimum",
            "maximum",
            "speed_mm_s",
            "step",
            "acceleration_mm_s2",
            "deceleration_mm_s2",
        ][..]
    } else {
        &["minimum", "maximum", "step", "kp", "kd", "torque_limit_nm"][..]
    };
    for (k, v) in o {
        if !allowed.contains(&k.as_str()) {
            return Err(invalid("成员设置包含未知字段"));
        }
        let x = v
            .as_f64()
            .filter(|x| x.is_finite())
            .ok_or_else(|| invalid("成员设置必须是有限数值"))?;
        if k != "minimum" && k != "maximum" && x <= 0. {
            return Err(invalid("成员设置必须大于零"));
        }
        let limit = match k.as_str() {
            "kp" => Some(500.),
            "kd" => Some(5.),
            "torque_limit_nm" => Some(100.),
            _ => None,
        };
        if let Some(max) = limit {
            if x > max
                || (["kp", "kd"].contains(&k.as_str()) && (x / max * 65535. + 0.5).floor() == 0.)
            {
                return Err(invalid("B参数超出编码范围"));
            }
        }
    }
    for fields in [
        &["minimum", "maximum"][..],
        &["acceleration_mm_s2", "deceleration_mm_s2"][..],
        &["kp", "kd", "torque_limit_nm"][..],
    ] {
        if fields.iter().any(|k| o.contains_key(*k)) && !fields.iter().all(|k| o.contains_key(*k)) {
            return Err(invalid("成员设置缺少成对字段"));
        }
    }
    if o.contains_key("minimum") && o["minimum"].as_f64() >= o["maximum"].as_f64() {
        return Err(invalid("成员软件范围无效"));
    }
    Ok(())
}
enum DiskTask {
    Json(PathBuf, Value),
    Event(PathBuf, Value),
    Close(PathBuf),
}
struct Writer {
    tx: Option<std::sync::mpsc::SyncSender<(u64, DiskTask)>>,
    rx: std::sync::mpsc::Receiver<(u64, Option<String>)>,
    worker: Option<std::thread::JoinHandle<()>>,
    accepted: u64,
    written: u64,
    failed: u64,
    dropped: u64,
    last_error: Option<String>,
    rejected: std::sync::Arc<std::sync::atomic::AtomicU64>,
}
impl Writer {
    fn new() -> io::Result<Self> {
        let (tx, rx) = std::sync::mpsc::sync_channel::<(u64, DiskTask)>(128);
        let (rt, rr) = std::sync::mpsc::channel();
        let rejected = std::sync::Arc::new(std::sync::atomic::AtomicU64::new(0));
        let worker_rejected = rejected.clone();
        let worker = std::thread::Builder::new()
            .name("lift-disk-writer".into())
            .spawn(move || {
                let mut written=0u64;
                let mut failed=0u64;
                let mut last_error=None;
                while let Ok((seq,task))=rx.recv() {
                    let result=match task {
                        DiskTask::Json(path,value)=>atomic_write(&path,&value),
                        DiskTask::Event(directory,value)=>append_event(&directory,&value),
                        DiskTask::Close(path)=>{
                            let dropped=worker_rejected.load(std::sync::atomic::Ordering::Relaxed);
                            let status=json!({"accepted":written+failed,"written":written,"failed":failed,"errors":failed+dropped,"dropped":dropped,"last_error":last_error,"pending":0,"closed":true,"worker_alive":false});
                            atomic_write(&path,&status)
                        }
                    };
                    let error=result.err().map(|e|e.to_string());
                    if let Some(error)=&error {failed+=1;last_error=Some(error.clone());}else{written+=1;}
                    if rt.send((seq,error)).is_err(){break;}
                }
            })?;
        Ok(Self {
            tx: Some(tx),
            rx: rr,
            worker: Some(worker),
            accepted: 0,
            written: 0,
            failed: 0,
            dropped: 0,
            last_error: None,
            rejected,
        })
    }
    fn submit(&mut self, seq: u64, task: DiskTask) -> io::Result<()> {
        let Some(tx) = self.tx.as_ref() else {
            return Err(self.reject("写入器已关闭"));
        };
        let result = tx.try_send((seq, task));
        match result {
            Ok(()) => {
                self.accepted += 1;
                Ok(())
            }
            Err(e) => {
                self.dropped += 1;
                self.rejected
                    .fetch_add(1, std::sync::atomic::Ordering::Relaxed);
                self.last_error = Some(e.to_string());
                Err(io::Error::other(e.to_string()))
            }
        }
    }
    fn reject(&mut self, message: &str) -> io::Error {
        self.dropped += 1;
        self.rejected
            .fetch_add(1, std::sync::atomic::Ordering::Relaxed);
        self.last_error = Some(message.into());
        invalid(message)
    }
    fn poll(&mut self) -> Vec<(u64, Option<String>)> {
        let mut result = Vec::new();
        while let Ok((seq, error)) = self.rx.try_recv() {
            if let Some(e) = &error {
                self.failed += 1;
                self.last_error = Some(e.clone())
            } else {
                self.written += 1
            }
            result.push((seq, error))
        }
        result
    }
    fn finish(&mut self) -> bool {
        self.tx.take();
        if self.worker.as_ref().is_some_and(|w| w.is_finished()) {
            if self.worker.take().unwrap().join().is_err() {
                self.failed += 1;
                self.last_error = Some("磁盘写入线程异常".into());
            }
        }
        self.worker.is_none()
    }
    fn status(&mut self) -> Value {
        let _ = self.poll();
        json!({"accepted":self.accepted,"written":self.written,"failed":self.failed,"dropped":self.dropped,"errors":self.failed+self.dropped,"last_error":self.last_error,"pending":self.accepted.saturating_sub(self.written+self.failed),"closed":self.tx.is_none(),"worker_alive":self.worker.is_some()})
    }
}
fn append_event(directory: &Path, row: &Value) -> io::Result<()> {
    let raw = serde_json::to_vec(row)?;
    let path = directory.join("ui-events.jsonl");
    if raw.len() > 10 * 1024 * 1024 {
        return Err(invalid("日志事件过大"));
    }
    if fs::metadata(&path).map(|m| m.len()).unwrap_or(0) + raw.len() as u64 > 10 * 1024 * 1024 {
        for i in (1..5).rev() {
            let from = if i == 1 {
                path.clone()
            } else {
                directory.join(format!("ui-events.jsonl.{}", i - 1))
            };
            if from.exists() {
                fs::rename(from, directory.join(format!("ui-events.jsonl.{i}")))?
            }
        }
    }
    let mut f = OpenOptions::new().create(true).append(true).open(path)?;
    f.write_all(&raw)?;
    f.write_all(b"\n")?;
    if row["event"] == "session_metadata" {
        atomic_write(&directory.join("ui-session.json"), row)?
    }
    Ok(())
}
pub struct MemberState {
    pub path: PathBuf,
    pub sha256: String,
    data: Value,
    pub revision: u64,
    pub saved_revision: u64,
    pub error: String,
    writer: Writer,
}
impl MemberState {
    pub fn load(path: &Path) -> io::Result<Self> {
        let path = if path.is_absolute() {
            path.to_owned()
        } else {
            std::env::current_dir()?.join(path)
        };
        let (raw, data) = match fs::read(&path) {
            Ok(raw) => {
                let data: Value = crate::cli::json::parse(&raw).map_err(invalid)?;
                (Some(raw), data)
            }
            Err(e) if e.kind() == io::ErrorKind::NotFound => {
                (None, json!({"schema":1,"members":{}}))
            }
            Err(e) => return Err(e),
        };
        if data.as_object().map(|o| o.len()) != Some(2) || data["schema"].as_u64() != Some(1) {
            return Err(invalid("设置文件版本不受支持"));
        }
        let members = data["members"]
            .as_object()
            .ok_or_else(|| invalid("设置文件成员表无效"))?;
        for (label, rows) in members {
            let model = match label.as_str() {
                "A" => 0,
                "B" => 1,
                _ => return Err(invalid("设置文件型号无效")),
            };
            for (id, v) in rows.as_object().ok_or_else(|| invalid("成员表无效"))? {
                let n = id.parse::<u32>().map_err(invalid)?;
                if n.to_string() != *id || n < 1 || n > if model == 0 { 127 } else { 6 } {
                    return Err(invalid("设置文件ID无效"));
                }
                validate_member(model, v)?;
            }
        }
        Ok(Self {
            path,
            sha256: raw.map(|r| sha(&r)).unwrap_or("missing".into()),
            data,
            revision: 0,
            saved_revision: 0,
            error: String::new(),
            writer: Writer::new()?,
        })
    }
    pub fn member(&self, model: u32, id: u32) -> Value {
        self.data["members"][if model == 0 { "A" } else { "B" }][id.to_string()]
            .as_object()
            .cloned()
            .map(Value::Object)
            .unwrap_or(json!({}))
    }
    pub fn update(&mut self, model: u32, id: u32, settings: &Value) -> io::Result<()> {
        if model > 1 || id < 1 || id > if model == 0 { 127 } else { 6 } {
            return Err(invalid("成员ID无效"));
        }
        let mut merged = self.member(model, id);
        for (k, v) in settings
            .as_object()
            .ok_or_else(|| invalid("成员设置无效"))?
        {
            merged[k] = v.clone()
        }
        validate_member(model, &merged)?;
        let mut next = self.data.clone();
        let label = if model == 0 { "A" } else { "B" };
        if next["members"][label].is_null() {
            next["members"][label] = json!({})
        }
        next["members"][label][id.to_string()] = merged;
        self.writer.submit(
            self.revision + 1,
            DiskTask::Json(self.path.clone(), next.clone()),
        )?;
        self.data = next;
        self.revision += 1;
        Ok(())
    }
    pub fn poll(&mut self) -> Vec<(u64, Option<String>)> {
        let receipts = self.writer.poll();
        for (revision, error) in &receipts {
            if let Some(e) = error {
                self.error = e.clone()
            } else {
                self.saved_revision = *revision;
                self.error.clear();
            }
        }
        receipts
    }
    pub fn finish(&mut self) -> bool {
        let _ = self.poll();
        let done = self.writer.finish();
        let _ = self.poll();
        if let Some(error) = &self.writer.last_error {
            self.error = error.clone();
        }
        done
    }
}
pub struct SessionLog {
    directory: PathBuf,
    seq: u64,
    session: String,
    writer: Writer,
    close_written: bool,
    metadata: Value,
}
impl SessionLog {
    pub fn new(opts: &Options) -> io::Result<Self> {
        let stamp = SystemTime::now()
            .duration_since(UNIX_EPOCH)
            .map_err(invalid)?
            .as_nanos();
        let session = format!("{stamp}-{}", std::process::id());
        let directory = opts.log_root.join(&session);
        fs::create_dir_all(&opts.log_root)?;
        fs::create_dir(&directory)?;
        let mut s = Self {
            directory,
            seq: 0,
            session,
            writer: Writer::new()?,
            close_written: false,
            metadata: json!({}),
        };
        let mut metadata = json!({"mock":opts.mock,"multi":opts.multi,"b_debug":opts.debug,"interaction_policy":"direct","direct_commands":true,"confirmations_semantics":"legacy_abi_adapter","source_sha":"unknown","manifest_sha256":"unknown","abi":"unknown","members":"unknown","working_set":"pending discovery selection","paths":{"session":s.directory},"config_sha":sha(&serde_json::to_vec(&opts.config)?),"units":{"A":"mm / mm/s","B":"deg / deg/s"}});
        if let Ok(exe) = std::env::current_exe() {
            if let Some(base) = exe.parent() {
                if let Ok(raw) = fs::read(base.join("MANIFEST.json")) {
                    metadata["manifest_sha256"] = json!(sha(&raw));
                    if let Ok(manifest) = crate::cli::json::parse(&raw) {
                        if let Some(source) = manifest["source_sha"].as_str().filter(|s| {
                            [40, 64].contains(&s.len()) && s.bytes().all(|c| c.is_ascii_hexdigit())
                        }) {
                            metadata["source_sha"] = json!(source)
                        }
                    }
                }
            }
        }
        s.metadata = metadata.clone();
        s.record("session_metadata", &json!({"metadata":metadata}))?;
        Ok(s)
    }
    pub fn directory(&self) -> &Path {
        &self.directory
    }
    pub fn write_session(&mut self, data: &Value) -> io::Result<()> {
        self.writer.submit(
            self.seq,
            DiskTask::Json(self.directory.join("session.json"), data.clone()),
        )
    }
    /// Publish only after native binding succeeds. It records configuration,
    /// never upgrades connection/feedback observations into a ready claim.
    pub fn publish_working_set(
        &mut self,
        opts: &Options,
        members: &Value,
        actual_config: &Value,
    ) -> io::Result<()> {
        let baseconfig_sha = sha(&serde_json::to_vec(&opts.config)?);
        let config_sha = sha(&serde_json::to_vec(actual_config)?);
        let abi = json!({"control":2,"multi":1,"linear_speed":1,"fault_status":1,"profile":1,"node_id":1,"trajectory_limit":1,"native_position":1,"transport_handoff":1,"b_debug_policy":1,"b_motion_mode":1});
        let paths = json!({"session":self.directory,"library":opts.library,"helper":opts.helper,"ownership_directory":opts.config["ownership_directory"]});
        let mut metadata = self.metadata.clone();
        metadata["members"] = members.clone();
        metadata["working_set"] = members.clone();
        metadata["abi"] = abi.clone();
        metadata["paths"] = paths;
        metadata["baseconfig_sha"] = json!(baseconfig_sha);
        metadata["config_sha"] = json!(config_sha);
        let mut document = metadata.clone();
        document["settings"] = opts.config.clone();
        document["config"] = opts.config.clone();
        document["actual_config"] = actual_config.clone();
        document["abi_version"] = json!(2);
        document["multi_abi_version"] = json!(1);
        document["native_position_abi_version"] = json!(1);
        document["transport_handoff_abi_version"] = json!(1);
        document["fault_status_abi_version"] = json!(1);
        document["b_motion_mode"] = json!("native_position");
        document["b_arrival_timeout_ms"] = opts.config["b_arrival_timeout_ms"].clone();
        self.write_session(&document)?;
        self.record("session_metadata", &json!({"metadata":metadata}))?;
        self.record("working_set_opened",&json!({"members":members,"actual_config":actual_config,"config_sha":config_sha,"baseconfig_sha":baseconfig_sha,"connection_state":"connecting","feedback_ready":false}))?;
        self.metadata = metadata;
        Ok(())
    }
    pub fn record(&mut self, event: &str, fields: &Value) -> io::Result<()> {
        let _ = self.writer.poll();
        if event.is_empty() {
            return Err(self.writer.reject("日志事件名为空"));
        }
        let mut row = fields
            .as_object()
            .cloned()
            .ok_or_else(|| self.writer.reject("日志字段必须是对象"))?;
        for k in [
            "schema",
            "wall_utc",
            "mono_ns",
            "session_id",
            "event_seq",
            "event",
        ] {
            if row.contains_key(k) {
                return Err(self.writer.reject("日志字段包含保留键"));
            }
        }
        // Keep the existing offline reader's canonical code fields while retaining
        // Rust's explicit rc alias and event names.
        if let Some(rc) = row.get("rc").cloned() {
            if event.ends_with("_submitted") || event == "execute_admission" {
                row.entry("admission_rc").or_insert(rc.clone());
            }
            if event.ends_with("_terminal") {
                row.entry("result").or_insert(rc);
            }
        }
        self.seq += 1;
        let wall = SystemTime::now()
            .duration_since(UNIX_EPOCH)
            .map_err(invalid)?;
        let mut tm: libc::tm = unsafe { std::mem::zeroed() };
        let secs = wall.as_secs() as libc::time_t;
        unsafe { libc::gmtime_r(&secs, &mut tm) };
        let utc = format!(
            "{:04}-{:02}-{:02}T{:02}:{:02}:{:02}.{:06}+00:00",
            tm.tm_year + 1900,
            tm.tm_mon + 1,
            tm.tm_mday,
            tm.tm_hour,
            tm.tm_min,
            tm.tm_sec,
            wall.subsec_micros()
        );
        // Native mono_us uses CLOCK_MONOTONIC, so UI rows must share its epoch;
        // process-relative elapsed time makes the legacy reader misorder events.
        let mut mono: libc::timespec = unsafe { std::mem::zeroed() };
        if unsafe { libc::clock_gettime(libc::CLOCK_MONOTONIC, &mut mono) } != 0 {
            return Err(io::Error::last_os_error());
        }
        let mono_ns = (mono.tv_sec as u64)
            .saturating_mul(1_000_000_000)
            .saturating_add(mono.tv_nsec as u64);
        row.extend(json!({"schema":1,"wall_utc":utc,"mono_ns":mono_ns,"session_id":self.session,"event_seq":self.seq,"event":event}).as_object().unwrap().clone());
        if serde_json::to_vec(&row)?.len() > 10 * 1024 * 1024 {
            return Err(self.writer.reject("日志事件超过文件上限"));
        }
        self.writer.submit(
            self.seq,
            DiskTask::Event(self.directory.clone(), Value::Object(row)),
        )
    }
    pub fn finish(&mut self) -> bool {
        if !self.close_written {
            if self
                .writer
                .submit(
                    self.seq + 1,
                    DiskTask::Close(self.directory.join("ui-close-status.json")),
                )
                .is_ok()
            {
                self.close_written = true
            } else if self.writer.worker.as_ref().is_some_and(|w| w.is_finished()) {
                self.close_written = true;
            } else {
                return false;
            }
        }
        self.writer.finish()
    }
    pub fn status(&mut self) -> Value {
        self.writer.status()
    }
    pub fn close(&mut self) -> Value {
        let _ = self.finish();
        self.writer.status()
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    fn temp(label: &str) -> PathBuf {
        std::env::temp_dir().join(format!(
            "lift-rust-{label}-{}-{}",
            std::process::id(),
            SystemTime::now()
                .duration_since(UNIX_EPOCH)
                .unwrap()
                .as_nanos()
        ))
    }
    #[test]
    fn confirmed_state_is_atomic_and_schema_compatible() {
        let root = temp("state");
        let path = root.join("state.json");
        let mut s = MemberState::load(&path).unwrap();
        s.update(1, 2, &json!({"kp":3.,"kd":1.,"torque_limit_nm":2.1}))
            .unwrap();
        assert_eq!(s.saved_revision, 0);
        while !s.finish() {
            std::thread::sleep(std::time::Duration::from_millis(1));
        }
        assert_eq!(s.saved_revision, 1);
        let mut loaded = MemberState::load(&path).unwrap();
        assert_eq!(loaded.member(1, 2)["kp"], 3.);
        while !loaded.finish() {
            std::thread::yield_now();
        }
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn failed_write_has_receipt_and_retains_original_file() {
        let root = temp("failure");
        fs::create_dir(&root).unwrap();
        let path = root.join("state.json");
        let original = b"{\"schema\":1,\"members\":{}}\n";
        fs::write(&path, original).unwrap();
        let mut s = MemberState::load(&path).unwrap();
        let tmp = root.join(format!(".state.json.{}.tmp", std::process::id()));
        fs::write(&tmp, b"occupied").unwrap();
        s.update(0, 1, &json!({"step":0.2})).unwrap();
        while !s.finish() {
            std::thread::yield_now();
        }
        assert_eq!(s.saved_revision, 0);
        assert!(!s.error.is_empty());
        assert_eq!(fs::read(&path).unwrap(), original);
        assert_eq!(fs::read(&tmp).unwrap(), b"occupied");
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn session_close_fences_events_and_final_status() {
        let root = temp("log");
        let opts = Options {
            log_root: root.clone(),
            mock: true,
            config: json!({}),
            ..Options::default()
        };
        let mut log = SessionLog::new(&opts).unwrap();
        let dir = log.directory().to_owned();
        log.record("test_event", &json!({"outcome":"Unknown"}))
            .unwrap();
        while !log.finish() {
            std::thread::yield_now();
        }
        let status = log.close();
        assert_eq!(status["pending"], 0);
        assert_eq!(status["worker_alive"], false);
        let persisted: Value =
            serde_json::from_slice(&fs::read(dir.join("ui-close-status.json")).unwrap()).unwrap();
        assert_eq!(persisted["pending"], 0);
        assert_eq!(persisted["closed"], true);
        assert!(fs::read_to_string(dir.join("ui-events.jsonl"))
            .unwrap()
            .contains("Unknown"));
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn bound_metadata_and_failed_disk_receipts_remain_compatible() {
        let root = temp("metadata");
        let opts = Options {
            log_root: root.clone(),
            mock: true,
            multi: true,
            config: json!({"mm_per_rev":4.0,"ownership_directory":"/data/locks","b_arrival_timeout_ms":30000}),
            ..Default::default()
        };
        let mut log = SessionLog::new(&opts).unwrap();
        let directory = log.directory().to_owned();
        let members = json!({"0":[{"id":1,"scale":4.0}],"1":[{"id":2,"kp":3.0}]});
        let actual = json!({"settings":opts.config,"members":members});
        log.publish_working_set(&opts, &members, &actual).unwrap();
        let clock = || {
            let mut ts: libc::timespec = unsafe { std::mem::zeroed() };
            assert_eq!(
                unsafe { libc::clock_gettime(libc::CLOCK_MONOTONIC, &mut ts) },
                0
            );
            ts.tv_sec as u64 * 1_000_000_000 + ts.tv_nsec as u64
        };
        let before = clock();
        log.record("member_terminal", &json!({"model":1,"id":2,"rc":2004}))
            .unwrap();
        let after = clock();
        while !log.finish() {
            std::thread::yield_now();
        }
        let terminal: Value = fs::read_to_string(directory.join("ui-events.jsonl"))
            .unwrap()
            .lines()
            .filter_map(|line| serde_json::from_str::<Value>(line).ok())
            .find(|row| row["event"] == "member_terminal")
            .unwrap();
        assert!(
            (before..=after).contains(&terminal["mono_ns"].as_u64().unwrap()),
            "UI and native timestamps must share CLOCK_MONOTONIC epoch"
        );
        let session: Value =
            serde_json::from_slice(&fs::read(directory.join("session.json")).unwrap()).unwrap();
        assert_eq!(session["members"], members);
        assert_eq!(session["settings"], opts.config);
        assert_eq!(session["units"]["B"], "deg / deg/s");
        assert_eq!(session["source_sha"], "unknown");
        assert_eq!(
            session["baseconfig_sha"],
            sha(&serde_json::to_vec(&opts.config).unwrap())
        );
        assert_eq!(
            session["config_sha"],
            sha(&serde_json::to_vec(&actual).unwrap())
        );
        assert!(fs::read_to_string(directory.join("ui-events.jsonl"))
            .unwrap()
            .contains("\"result\":2004"));
        let mut failure = SessionLog::new(&opts).unwrap();
        let failed_directory = failure.directory().to_owned();
        fs::create_dir(failed_directory.join("session.json")).unwrap();
        failure.write_session(&json!({"test":"must fail"})).unwrap();
        while !failure.finish() {
            std::thread::yield_now();
        }
        let status = failure.close();
        assert_eq!(status["failed"], 1);
        let persisted: Value = serde_json::from_slice(
            &fs::read(failed_directory.join("ui-close-status.json")).unwrap(),
        )
        .unwrap();
        assert_eq!(persisted["failed"], 1);
        assert!(persisted["last_error"].is_string());
        fs::remove_dir_all(root).unwrap();
    }
}
