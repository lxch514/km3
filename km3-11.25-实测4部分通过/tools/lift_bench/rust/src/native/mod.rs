//! Single-mutator adapter for the frozen C ABI. A zero mutator result is admission,
//! not drive acknowledgement. Only cache receipts can establish completion.
pub mod ffi;
use ffi::*;
include!("layout.rs");
use std::{ffi::c_void, path::Path, ptr, rc::Rc};
struct Loaded {
    api: Api,
    _library: libloading::Library,
}
#[derive(Clone)]
pub struct Native {
    inner: Rc<Loaded>,
}
pub struct Discovery {
    inner: Rc<Loaded>,
    handle: *mut c_void,
    closed: bool,
    mock: bool,
    config: Km3LiftDiscoveryConfig,
}
pub struct Session {
    inner: Rc<Loaded>,
    handle: *mut c_void,
    multi: bool,
    ids: [u32; 2],
    closed: bool,
}
fn checked<T>(code: i32, value: T) -> Result<T, String> {
    if code == 0 {
        Ok(value)
    } else {
        Err(format!("原生缓存读取失败：{code}"))
    }
}
impl Native {
    pub fn load(path: &Path) -> Result<Self, String> {
        if !path.is_absolute() {
            return Err("共享库路径必须为绝对路径".into());
        }
        // Resolve *all* symbols before even a discovery controller can be created.
        let library = unsafe { libloading::Library::new(path) }
            .map_err(|e| format!("加载原生库失败：{e}"))?;
        let api = unsafe { Api::load(&library) }?;
        let versions = [
            ("bench", unsafe { (api.km3_lift_bench_abi_version)() }, 2),
            ("multi", unsafe { (api.km3_lift_multi_abi_version)() }, 1),
            (
                "native_position",
                unsafe { (api.km3_lift_bench_native_position_abi_version)() },
                1,
            ),
            (
                "fault",
                unsafe { (api.km3_lift_bench_fault_status_abi_version)() },
                1,
            ),
            (
                "linear_speed",
                unsafe { (api.km3_lift_bench_linear_speed_abi_version)() },
                1,
            ),
            (
                "profile",
                unsafe { (api.km3_lift_bench_profile_abi_version)() },
                1,
            ),
            (
                "node_id",
                unsafe { (api.km3_lift_bench_node_id_abi_version)() },
                1,
            ),
            (
                "trajectory",
                unsafe { (api.km3_lift_bench_trajectory_limit_abi_version)() },
                1,
            ),
            (
                "handoff",
                unsafe { (api.km3_lift_transport_handoff_abi_version)() },
                1,
            ),
            (
                "debug_policy",
                unsafe { (api.km3_lift_b_debug_policy_abi_version)() },
                1,
            ),
            (
                "motion_mode",
                unsafe { (api.km3_lift_b_motion_mode_abi_version)() },
                1,
            ),
        ];
        for (name, actual, want) in versions {
            if actual != want {
                return Err(format!("原生 ABI {name} 版本不匹配：{actual} != {want}"));
            }
        }
        Ok(Self {
            inner: Rc::new(Loaded {
                api,
                _library: library,
            }),
        })
    }
    pub fn discover(&self, config: &Km3LiftDiscoveryConfig) -> Result<Discovery, String> {
        let mock = config.transport.mock != 0;
        let h = unsafe {
            if mock {
                (self.inner.api.km3_lift_discovery_create_auto_fd)(config)
            } else {
                (self.inner.api.km3_lift_discovery_create_handoff)(config)
            }
        };
        if h.is_null() {
            return Err("无法创建原生发现会话".into());
        }
        Ok(Discovery {
            inner: self.inner.clone(),
            handle: h,
            closed: false,
            mock,
            config: *config,
        })
    }
    pub fn open_single(
        &self,
        c: &Km3LiftConfig,
        timeout: u32,
        discovery: Option<&mut Discovery>,
    ) -> Result<Session, String> {
        if !(1000..=600000).contains(&timeout) {
            return Err("到位观察预算无效".into());
        }
        let donor = if let Some(d) = discovery {
            self.check_donor(d)?;
            if d.mock {
                if c.mock == 0 {
                    return Err("拒绝将模拟发现绑定到真实控制".into());
                }
                d.destroy()?;
                ptr::null_mut()
            } else {
                if c.mock != 0 {
                    return Err("拒绝将真实发现绑定到模拟控制".into());
                }
                d.handle
            }
        } else {
            ptr::null_mut()
        };
        let h = unsafe {
            if donor.is_null() {
                (self.inner.api.km3_lift_bench_create_native_position)(c, timeout)
            } else {
                (self
                    .inner
                    .api
                    .km3_lift_bench_create_from_discovery_native_position)(
                    c, timeout, donor
                )
            }
        };
        if h.is_null() {
            return Err("无法创建原生控制会话，未自动重试".into());
        }
        Ok(Session {
            inner: self.inner.clone(),
            handle: h,
            multi: false,
            ids: [c.node_a, c.joint_b],
            closed: false,
        })
    }
    fn check_donor(&self, d: &Discovery) -> Result<(), String> {
        if !Rc::ptr_eq(&self.inner, &d.inner) || !d.ready() {
            Err("发现通信资源尚未就绪或不属于同一原生库".into())
        } else {
            Ok(())
        }
    }
    pub fn open_multi(
        &self,
        c: &Km3LiftMultiConfig,
        timeout: u32,
        initial: &Km3LiftMultiInitialOptions,
        debug: bool,
        discovery: Option<&mut Discovery>,
    ) -> Result<Session, String> {
        if !(1000..=600000).contains(&timeout) {
            return Err("到位观察预算无效".into());
        }
        let d = if let Some(d) = discovery {
            self.check_donor(d)?;
            if d.mock {
                if c.transport.mock == 0 {
                    return Err("拒绝将模拟发现绑定到真实控制".into());
                }
                d.destroy()?;
                ptr::null_mut()
            } else {
                if c.transport.mock != 0 {
                    return Err("拒绝将真实发现绑定到模拟控制".into());
                }
                d.handle
            }
        } else {
            ptr::null_mut()
        };
        let p = Km3LiftBDebugPolicy {
            b_debug: debug as u32,
            ..Default::default()
        };
        let h = unsafe {
            (self.inner.api.km3_lift_multi_create_with_b_debug_policy)(c, timeout, d, initial, &p)
        };
        if h.is_null() {
            return Err("无法创建原生多机控制会话，未自动重试".into());
        }
        Ok(Session {
            inner: self.inner.clone(),
            handle: h,
            multi: true,
            ids: [0, 0],
            closed: false,
        })
    }
}
impl Discovery {
    pub fn poll(&self) -> Result<Km3LiftDiscoverySnapshot, String> {
        let mut v = Km3LiftDiscoverySnapshot::default();
        checked(
            unsafe { (self.inner.api.km3_lift_discovery_poll)(self.handle, &mut v) },
            v,
        )
    }
    pub fn ready(&self) -> bool {
        if self.handle.is_null() {
            return false;
        }
        if self.mock {
            return self
                .poll()
                .map(|s| s.phase == 3 && s.resources_closed != 0)
                .unwrap_or(false);
        }
        (unsafe { (self.inner.api.km3_lift_discovery_handoff_ready)(self.handle) }) == 1
    }
    pub fn confirm(&mut self, n: u32) -> i32 {
        unsafe { (self.inner.api.km3_lift_discovery_confirm_p65)(self.handle, n) }
    }
    pub fn restart(&mut self) -> i32 {
        if self.mock {
            // Explicit operator rescan; closed discovery mock has no retained owner.
            if !self.ready() {
                return 2005;
            }
            if self.destroy().is_err() {
                return 2005;
            }
            self.handle =
                unsafe { (self.inner.api.km3_lift_discovery_create_auto_fd)(&self.config) };
            self.closed = false;
            return if self.handle.is_null() { 1000 } else { 0 };
        }
        unsafe { (self.inner.api.km3_lift_discovery_restart)(self.handle) }
    }
    pub fn cancel(&mut self) -> i32 {
        unsafe { (self.inner.api.km3_lift_discovery_cancel)(self.handle) }
    }
    pub fn close(&mut self) -> i32 {
        if self.handle.is_null() {
            return 0;
        }
        let rc = unsafe { (self.inner.api.km3_lift_discovery_close)(self.handle) };
        if rc == 0 {
            self.closed = true
        }
        rc
    }
    pub fn destroy(&mut self) -> Result<(), String> {
        if self.handle.is_null() {
            return Ok(());
        }
        if !self.closed && self.poll()?.resources_closed == 0 {
            return Err("发现资源尚未关闭".into());
        }
        unsafe { (self.inner.api.km3_lift_discovery_destroy)(self.handle) };
        self.handle = ptr::null_mut();
        Ok(())
    }
}
// An unfinished owner must keep its code mapped. Never implicitly close, destroy,
// issue FD or wait on a live worker from Drop. Engine owns explicit cleanup.
impl Drop for Discovery {
    fn drop(&mut self) {
        if !self.handle.is_null() {
            std::mem::forget(self.inner.clone())
        }
    }
}
impl Drop for Session {
    fn drop(&mut self) {
        if !self.handle.is_null() {
            std::mem::forget(self.inner.clone())
        }
    }
}
macro_rules! member_cache {
    ($name:ident,$ty:ty,$multi:ident,$single:ident) => {
        pub fn $name(&self, m: u32, id: u32) -> Result<$ty, String> {
            self.identity(m, id)?;
            let mut v = <$ty>::default();
            let a = &self.inner.api;
            let rc = unsafe {
                if self.multi {
                    (a.$multi)(self.handle, m, id, &mut v)
                } else {
                    (a.$single)(self.handle, m, &mut v)
                }
            };
            checked(rc, v)
        }
    };
    ($name:ident,$ty:ty,$multi:ident) => {
        pub fn $name(&self, m: u32, id: u32) -> Result<$ty, String> {
            self.identity(m, id)?;
            if !self.multi {
                return Err("此缓存仅支持多机 ABI".into());
            }
            let mut v = <$ty>::default();
            checked(
                unsafe { (self.inner.api.$multi)(self.handle, m, id, &mut v) },
                v,
            )
        }
    };
}
impl Session {
    fn identity(&self, m: u32, id: u32) -> Result<(), String> {
        if self.handle.is_null()
            || m > 1
            || id == 0
            || id > if m == 0 { 127 } else { 6 }
            || (!self.multi && self.ids[m as usize] != id)
        {
            Err("型号或 ID 不属于当前会话".into())
        } else {
            Ok(())
        }
    }
    pub fn request(&mut self, m: u32, id: u32, action: u32, value: f64, speed: f64, n: u32) -> i32 {
        if self.identity(m, id).is_err() || (self.multi && m == 0 && (action == 6 || action == 7)) {
            return 1001;
        }
        let a = &self.inner.api;
        unsafe {
            if self.multi {
                (a.km3_lift_multi_request)(self.handle, m, id, action, value, speed, n)
            } else if m == 0 && (action == 6 || action == 7) {
                (a.km3_lift_bench_request_linear_mm_s)(self.handle, m, action, value, speed, n)
            } else {
                (a.km3_lift_bench_request)(self.handle, m, action, value, speed, n)
            }
        }
    }
    pub fn review(&mut self, r: &Km3LiftMultiReviewRequest) -> i32 {
        if !self.multi {
            return 1001;
        }
        unsafe {
            if r.model == 0 {
                (self.inner.api.km3_lift_multi_review_linear_mm_s)(self.handle, r)
            } else {
                (self.inner.api.km3_lift_multi_review)(self.handle, r)
            }
        }
    }
    pub fn execute_both(&mut self) -> i32 {
        if self.multi {
            return 1001;
        }
        unsafe { (self.inner.api.km3_lift_bench_execute_both)(self.handle) }
    }
    pub fn execute(&mut self, m: u32, t: u64) -> i32 {
        if !self.multi {
            return 1001;
        }
        unsafe { (self.inner.api.km3_lift_multi_execute)(self.handle, m, t) }
    }
    pub fn invalidate(&mut self, m: u32) -> i32 {
        if m > 2 {
            return 1001;
        }
        unsafe {
            if self.multi {
                if m == 2 {
                    let a = (self.inner.api.km3_lift_multi_invalidate)(self.handle, 0);
                    let b = (self.inner.api.km3_lift_multi_invalidate)(self.handle, 1);
                    if a != 0 {
                        a
                    } else {
                        b
                    }
                } else {
                    (self.inner.api.km3_lift_multi_invalidate)(self.handle, m)
                }
            } else {
                (self.inner.api.km3_lift_bench_invalidate_review)(self.handle, m)
            }
        }
    }
    pub fn stop_all(&mut self) -> i32 {
        unsafe {
            if self.multi {
                (self.inner.api.km3_lift_multi_stop_all)(self.handle)
            } else {
                (self.inner.api.km3_lift_bench_stop_all)(self.handle)
            }
        }
    }
    pub fn close(&mut self) -> i32 {
        if self.handle.is_null() {
            return 0;
        }
        let rc = unsafe {
            if self.multi {
                (self.inner.api.km3_lift_multi_close)(self.handle)
            } else {
                (self.inner.api.km3_lift_bench_close)(self.handle)
            }
        };
        if rc == 0 || self.resources_closed() {
            self.closed = true
        }
        rc
    }
    pub fn resources_closed(&self) -> bool {
        if self.handle.is_null() {
            return true;
        }
        if self.multi {
            return self
                .close_status()
                .map(|s| s.resources_closed != 0)
                .unwrap_or(false);
        }
        let mut observed = false;
        for (model, id) in self.ids.iter().enumerate() {
            if *id == 0 {
                continue;
            }
            match self.snapshot(model as u32, *id) {
                Ok(s) => {
                    if s.motion.resources_closed == 0 {
                        return false;
                    }
                    observed = true
                }
                Err(_) => return false,
            }
        }
        observed
    }
    pub fn release_unknown(&mut self, n: u32) -> i32 {
        let rc = unsafe {
            if self.multi {
                (self.inner.api.km3_lift_multi_release_unknown)(self.handle, n)
            } else {
                (self.inner.api.km3_lift_bench_release_unknown)(self.handle, n)
            }
        };
        if rc == 0 || self.resources_closed() {
            self.closed = true
        }
        rc
    }
    pub fn destroy(&mut self) -> Result<(), String> {
        if self.handle.is_null() {
            return Ok(());
        }
        if !self.closed {
            return Err("控制资源尚未关闭，不允许销毁".into());
        }
        unsafe {
            if self.multi {
                (self.inner.api.km3_lift_multi_destroy)(self.handle)
            } else {
                (self.inner.api.km3_lift_bench_destroy)(self.handle)
            }
        };
        self.handle = ptr::null_mut();
        Ok(())
    }
    pub fn snapshot(&self, m: u32, id: u32) -> Result<Km3LiftMultiMemberSnapshot, String> {
        self.identity(m, id)?;
        let mut v = Km3LiftMultiMemberSnapshot::default();
        let a = &self.inner.api;
        if self.multi {
            return checked(
                unsafe { (a.km3_lift_multi_member_snapshot)(self.handle, m, id, &mut v) },
                v,
            );
        }
        v.model = m;
        v.id = id;
        v.state = Default::default();
        v.diagnostics = Default::default();
        v.motion = Default::default();
        v.zero_operation = Default::default();
        let rc = unsafe { (a.km3_lift_bench_snapshot)(self.handle, m, &mut v.state) };
        if rc != 0 {
            return checked(rc, v);
        }
        checked(
            unsafe { (a.km3_lift_bench_diagnostics)(self.handle, m, &mut v.diagnostics) },
            (),
        )?;
        checked(
            unsafe { (a.km3_lift_bench_motion_state)(self.handle, m, &mut v.motion) },
            (),
        )?;
        checked(
            unsafe { (a.km3_lift_bench_zero_operation)(self.handle, m, &mut v.zero_operation) },
            (),
        )?;
        Ok(v)
    }
    member_cache!(
        fault,
        Km3LiftFaultStatus,
        km3_lift_multi_fault_status,
        km3_lift_bench_fault_status
    );
    member_cache!(
        native_position,
        Km3LiftNativePositionState,
        km3_lift_multi_native_position,
        km3_lift_bench_native_position
    );
    member_cache!(
        profile,
        Km3LiftProfileState,
        km3_lift_multi_profile,
        km3_lift_bench_profile
    );
    member_cache!(
        profile_review,
        Km3LiftProfileReview,
        km3_lift_multi_profile_review,
        km3_lift_bench_profile_review
    );
    member_cache!(
        node_id_operation,
        Km3LiftNodeIdOperation,
        km3_lift_multi_node_id_operation,
        km3_lift_bench_node_id_operation
    );
    member_cache!(
        trajectory_limit,
        Km3LiftTrajectoryLimitState,
        km3_lift_multi_trajectory_limit,
        km3_lift_bench_trajectory_limit
    );
    member_cache!(
        effective_config,
        Km3LiftMultiEffectiveConfig,
        km3_lift_multi_effective_config
    );
    member_cache!(tuning, Km3LiftP65TuningState, km3_lift_multi_p65_tuning);
    member_cache!(
        execution,
        Km3LiftMultiMemberExecution,
        km3_lift_multi_member_execution
    );
    pub fn group(&self, m: u32) -> Result<Km3LiftMultiGroupSnapshot, String> {
        if !self.multi {
            return Err("单机会话无组缓存".into());
        }
        let mut v = Km3LiftMultiGroupSnapshot::default();
        checked(
            unsafe { (self.inner.api.km3_lift_multi_group_snapshot)(self.handle, m, &mut v) },
            v,
        )
    }
    pub fn close_status(&self) -> Result<Km3LiftMultiCloseStatus, String> {
        if !self.multi {
            return Err("单机会话无多机关闭缓存".into());
        }
        let mut v = Km3LiftMultiCloseStatus::default();
        checked(
            unsafe { (self.inner.api.km3_lift_multi_close_status)(self.handle, &mut v) },
            v,
        )
    }
    pub fn debug_policy(&self) -> Result<Km3LiftBDebugPolicyState, String> {
        if !self.multi {
            return Err("单机会话无调试策略".into());
        }
        let mut v = Km3LiftBDebugPolicyState::default();
        checked(
            unsafe { (self.inner.api.km3_lift_multi_b_debug_policy)(self.handle, &mut v) },
            v,
        )
    }
    pub fn motion_mode(&self, id: u32) -> Result<Km3LiftBMotionModeState, String> {
        if !self.multi {
            return Err("单机会话无运动方式缓存".into());
        }
        let mut v = Km3LiftBMotionModeState::default();
        checked(
            unsafe { (self.inner.api.km3_lift_multi_b_motion_mode)(self.handle, id, &mut v) },
            v,
        )
    }
    pub fn action_result(&self, m: u32, id: u32, action: u32) -> Result<(u64, i32), String> {
        self.identity(m, id)?;
        let (mut seq, mut result) = (0, 0);
        checked(
            unsafe {
                if self.multi {
                    (self.inner.api.km3_lift_multi_action_result)(
                        self.handle,
                        m,
                        id,
                        action,
                        &mut seq,
                        &mut result,
                    )
                } else {
                    (self.inner.api.km3_lift_bench_action_result)(
                        self.handle,
                        m,
                        action,
                        &mut seq,
                        &mut result,
                    )
                }
            },
            (seq, result),
        )
    }
    pub fn set_range(&mut self, m: u32, id: u32, min: f64, max: f64) -> i32 {
        if !self.multi || self.identity(m, id).is_err() {
            return 1001;
        }
        unsafe { (self.inner.api.km3_lift_multi_set_range)(self.handle, m, id, min, max) }
    }
    pub fn set_profile(&mut self, m: u32, id: u32, v: &Km3LiftProfileConfig) -> i32 {
        if self.identity(m, id).is_err() {
            return 1001;
        }
        unsafe {
            if self.multi {
                (self.inner.api.km3_lift_multi_set_profile)(self.handle, m, id, v)
            } else {
                (self.inner.api.km3_lift_bench_set_profile)(self.handle, m, v)
            }
        }
    }
    pub fn configure_node_id(&mut self, m: u32, id: u32, v: &Km3LiftNodeIdRequest) -> i32 {
        if self.identity(m, id).is_err() {
            return 1001;
        }
        unsafe {
            if self.multi {
                (self.inner.api.km3_lift_multi_configure_node_id)(self.handle, m, id, v)
            } else {
                (self.inner.api.km3_lift_bench_configure_node_id)(self.handle, m, v)
            }
        }
    }
    pub fn set_tuning(&mut self, m: u32, id: u32, v: &Km3LiftP65Tuning) -> i32 {
        if !self.multi || self.identity(m, id).is_err() {
            return 1001;
        }
        unsafe { (self.inner.api.km3_lift_multi_set_p65_tuning)(self.handle, m, id, v) }
    }
    pub fn set_motion_mode(&mut self, v: &Km3LiftBMotionModeRequest) -> i32 {
        if !self.multi {
            return 1001;
        }
        unsafe { (self.inner.api.km3_lift_multi_set_b_motion_mode)(self.handle, v) }
    }
    pub fn acquire_disabled(&mut self, t: u64, n: u32) -> i32 {
        if !self.multi {
            return 1001;
        }
        unsafe { (self.inner.api.km3_lift_multi_acquire_p65_disabled)(self.handle, t, n) }
    }
}
pub fn make_config(
    settings: &serde_json::Value,
    log_dir: &Path,
    mock: bool,
    helper: &Path,
) -> Result<Km3LiftConfig, String> {
    let mut c = Km3LiftConfig::default();
    c.mock = mock as u32;
    macro_rules! number {
        ($field:ident,$default:expr) => {
            c.$field = match settings.get(stringify!($field)) {
                Some(v) => v
                    .as_f64()
                    .filter(|n| n.is_finite())
                    .ok_or_else(|| format!("配置数值无效：{}", stringify!($field)))?,
                None => $default,
            };
        };
    }
    macro_rules! integer {
        ($field:ident,$default:expr) => {
            c.$field = match settings.get(stringify!($field)) {
                Some(v) => v
                    .as_u64()
                    .and_then(|n| u32::try_from(n).ok())
                    .ok_or_else(|| format!("配置整数无效：{}", stringify!($field)))?,
                None => $default,
            };
        };
    }
    integer!(node_a, 0);
    integer!(joint_b, 0);
    integer!(device_type, 41);
    integer!(channel_a, 1);
    integer!(channel_b, 0);
    number!(mm_per_rev, 4.0);
    number!(min_mm, -50.0);
    number!(max_mm, 50.0);
    number!(min_deg, -30.0);
    number!(max_deg, 30.0);
    number!(kp, 3.0);
    number!(kd, 1.0);
    number!(max_speed_rad_s, 0.10);
    number!(torque_limit_nm, 2.1);
    fn put<const N: usize>(dst: &mut [std::ffi::c_char; N], s: &str) -> Result<(), String> {
        if s.len() >= N || s.as_bytes().contains(&0) {
            return Err("配置路径过长或含空字符".into());
        }
        for (d, b) in dst.iter_mut().zip(s.bytes()) {
            *d = b as _
        }
        Ok(())
    }
    fn text<'a>(s: &'a serde_json::Value, k: &str, default: &'a str) -> Result<&'a str, String> {
        match s.get(k) {
            Some(v) => v.as_str().ok_or_else(|| format!("配置字段必须为文本：{k}")),
            None => Ok(default),
        }
    }
    put(&mut c.serial, text(settings, "serial", "")?)?;
    put(
        &mut c.ownership_directory,
        text(
            settings,
            "ownership_directory",
            "/data/km3/hwtools/lys-ownership",
        )?,
    )?;
    put(
        &mut c.log_dir,
        log_dir.to_str().ok_or("日志路径不是 UTF-8")?,
    )?;
    put(
        &mut c.helper_path,
        helper.to_str().ok_or("辅助程序路径不是 UTF-8")?,
    )?;
    Ok(c)
}

#[cfg(test)]
mod tests;
