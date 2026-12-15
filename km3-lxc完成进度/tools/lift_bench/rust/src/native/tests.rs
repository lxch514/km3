use super::*;
use std::time::{Duration, Instant};
#[track_caller]
fn wait(mut f: impl FnMut() -> bool) {
    let end = Instant::now() + Duration::from_secs(15);
    while !f() {
        assert!(Instant::now() < end, "native mock deadline");
        std::thread::sleep(Duration::from_millis(10));
    }
}
#[test]
fn config_rejects_truncation_and_nontext() {
    let path = Path::new("/tmp/native-test");
    assert!(make_config(&serde_json::json!({"node_a":-1}), path, true, path).is_err());
    assert!(make_config(
        &serde_json::json!({"node_a":4294967296u64}),
        path,
        true,
        path
    )
    .is_err());
    assert!(make_config(&serde_json::json!({"kp":true}), path, true, path).is_err());
    assert!(make_config(
        &serde_json::json!({"serial":"a\u{0000}b"}),
        path,
        true,
        path
    )
    .is_err());
    assert!(make_config(&serde_json::json!({"serial":false}), path, true, path).is_err());
    assert!(Native::load(Path::new("relative.so")).is_err());
    assert!(Native::load(Path::new("/definitely/not/present.so")).is_err());
}
#[test]
fn rejects_missing_symbols_and_wrong_version_before_creation() {
    for (env, expect) in [
        ("KM3_TEST_MISSING_LIBRARY", "缺少原生符号"),
        ("KM3_TEST_VERSION_LIBRARY", "版本不匹配"),
    ] {
        let Ok(path) = std::env::var(env) else {
            continue;
        };
        match Native::load(Path::new(&path)) {
            Err(e) => assert!(e.contains(expect), "{e}"),
            Ok(_) => panic!("invalid library accepted"),
        }
    }
}
#[test]
fn mock_discovery_single_and_multi_control_lifecycle() {
    let Ok(path) = std::env::var("KM3_TEST_NATIVE_LIBRARY") else {
        eprintln!("mock native integration skipped: set KM3_TEST_NATIVE_LIBRARY");
        return;
    };
    for multi in [false, true] {
        let native = Native::load(Path::new(&path)).unwrap();
        let logs = std::env::temp_dir().join(format!(
            "km3-rust-native-test-{}-{multi}",
            std::process::id()
        ));
        std::fs::create_dir_all(&logs).unwrap();
        let mut c = make_config(
            &serde_json::json!({}),
            &logs,
            true,
            Path::new("/no-helper-required-in-mock"),
        )
        .unwrap();
        let mut dc = Km3LiftDiscoveryConfig {
            transport: c,
            mock_scenario: 0,
            ..Default::default()
        };
        dc.transport.node_a = 0;
        dc.transport.joint_b = 0;
        let mut d = native.discover(&dc).unwrap();
        assert!(d.destroy().is_err());
        wait(|| d.ready());
        let discovered = d.poll().unwrap();
        assert!(discovered
            .nodes
            .iter()
            .any(|n| n.node_id == 1 && n.state == 2));
        assert!(discovered
            .joints
            .iter()
            .any(|n| n.joint_id == 1 && n.observed != 0));
        c.node_a = 1;
        c.joint_b = 1;
        let mut session = if multi {
            let mut mc = Km3LiftMultiConfig {
                transport: c,
                a_count: 1,
                b_count: 1,
                powered_b_mask: 1,
                ..Default::default()
            };
            mc.a[0] = Km3LiftMultiMemberConfig {
                id: 1,
                scale: c.mm_per_rev,
                minimum: c.min_mm,
                maximum: c.max_mm,
                ..Default::default()
            };
            mc.b[0] = Km3LiftMultiMemberConfig {
                id: 1,
                scale: 1.0,
                minimum: c.min_deg,
                maximum: c.max_deg,
                ..Default::default()
            };
            native
                .open_multi(&mc, 30000, &Default::default(), true, Some(&mut d))
                .unwrap()
        } else {
            native.open_single(&c, 30000, Some(&mut d)).unwrap()
        };
        wait(|| d.close() == 0);
        d.destroy().unwrap();
        assert!(session.destroy().is_err());
        wait(|| {
            session
                .snapshot(0, 1)
                .map(|s| s.state.fresh != 0)
                .unwrap_or(false)
        });
        let a = session.snapshot(0, 1).unwrap();
        assert_eq!(a.state.size, 200);
        assert_eq!(a.motion.size, 96);
        assert!(session.fault(0, 1).is_ok());
        assert!(session.profile(0, 1).is_ok());
        assert!(session.native_position(1, 1).is_ok());
        assert_eq!(session.request(0, 7, 1, 0.0, 0.0, 0), 1001);
        if multi {
            let policy = session.debug_policy().unwrap();
            assert_eq!(policy.host_torque_limit_enabled, 0);
            assert_eq!(policy.software_position_limits_enabled, 0);
            assert!(session.tuning(1, 1).is_ok());
            assert!(session.motion_mode(1).is_ok());
            assert!(session.execution(0, 1).is_ok());
            assert_eq!(session.acquire_disabled(100, 2), 0);
            wait(|| session.snapshot(1, 1).unwrap().state.fresh != 0);
        }
        let baseline = session.action_result(0, 1, 1).unwrap().0;
        assert_eq!(session.request(0, 1, 1, 0.0, 0.0, 0), 0);
        wait(|| session.action_result(0, 1, 1).unwrap().0 > baseline);
        assert_eq!(session.action_result(0, 1, 1).unwrap().1, 0);
        if multi {
            let mut r = Km3LiftMultiReviewRequest {
                model: 0,
                count: 1,
                ticket: 1,
                ..Default::default()
            };
            r.targets[0] = Km3LiftMultiTarget {
                id: 1,
                value: 0.1,
                speed: 1.0,
                ..Default::default()
            };
            assert_eq!(session.review(&r), 0);
            wait(|| session.group(0).unwrap().review_ready != 0);
            assert_eq!(session.execute(0, 1), 0);
            wait(|| session.execution(0, 1).unwrap().phase == 2);
        } else {
            assert_eq!(session.request(0, 1, 6, 0.1, 1.0, 0), 0);
            wait(|| session.snapshot(0, 1).unwrap().state.review_ready != 0);
            assert_eq!(session.request(0, 1, 8, 0.0, 0.0, 0), 0);
            wait(|| {
                let s = session.snapshot(0, 1).unwrap();
                s.state.busy == 0 && s.state.moving == 0 && (s.state.position - 0.1).abs() < 0.02
            });
        }
        let stop_baseline = session.action_result(0, 1, STOP).unwrap().0;
        assert_eq!(session.stop_all(), 0);
        wait(|| session.action_result(0, 1, STOP).unwrap().0 > stop_baseline);
        wait(|| session.snapshot(0, 1).unwrap().state.busy == 0);
        assert_eq!(session.request(0, 1, DISABLE, 0.0, 0.0, 2), 0);
        wait(|| session.snapshot(0, 1).unwrap().state.enabled == 0);
        if multi {
            assert_eq!(session.acquire_disabled(101, 2), 0);
            wait(|| session.snapshot(1, 1).unwrap().state.fresh != 0);
        }
        let mut last = 999;
        wait(|| {
            let rc = session.close();
            if rc != last {
                eprintln!(
                    "close multi={multi} rc={rc} status={:?}",
                    session.close_status()
                );
                last = rc;
            }
            assert!([0, 2002, 2004].contains(&rc), "close {rc}");
            if multi && rc == 2004 {
                // Quiet disabled B has no fresh ordinary feedback. Explicit
                // communication-only release retains Unknown; never assert stop.
                let released = session.release_unknown(2);
                assert!([0, 2002].contains(&released), "release {released}");
                return released == 0;
            }
            rc == 0
        });
        session.destroy().unwrap();
        session.destroy().unwrap();
    }
}

#[test]
fn multi_a_only_normal_close() {
    let Ok(path) = std::env::var("KM3_TEST_NATIVE_LIBRARY") else {
        return;
    };
    let native = Native::load(Path::new(&path)).unwrap();
    let logs = std::env::temp_dir().join(format!("km3-rust-native-a-close-{}", std::process::id()));
    std::fs::create_dir_all(&logs).unwrap();
    let c = make_config(&serde_json::json!({}), &logs, true, Path::new("/no-helper")).unwrap();
    let mut mc = Km3LiftMultiConfig {
        transport: c,
        a_count: 1,
        ..Default::default()
    };
    mc.a[0] = Km3LiftMultiMemberConfig {
        id: 1,
        scale: 4.,
        minimum: -50.,
        maximum: 50.,
        ..Default::default()
    };
    let mut s = native
        .open_multi(&mc, 30000, &Default::default(), false, None)
        .unwrap();
    wait(|| s.snapshot(0, 1).unwrap().state.fresh != 0);
    wait(|| {
        let rc = s.close();
        assert!([0, 2002].contains(&rc), "A close {rc}");
        rc == 0
    });
    assert_eq!(s.close_status().unwrap().resources_closed, 1);
    assert_eq!(s.close_status().unwrap().release_unknown, 0);
    s.destroy().unwrap();
}
