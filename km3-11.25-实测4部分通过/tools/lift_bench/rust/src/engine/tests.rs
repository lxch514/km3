use super::*;
fn options() -> Options {
    Options {
        mock: true,
        config: crate::cli::load_config(None).unwrap(),
        ..Default::default()
    }
}
fn member(model: u32, id: u32) -> Member {
    Member {
        key: (model, id),
        snapshot: Default::default(),
        fault: None,
        speed: 1.,
        step: 0.1,
        receipt: String::new(),
    }
}
#[test]
fn constructor_offline_and_exit_before_tick() {
    let mut e = Engine::new(options());
    assert!(!e.started);
    assert!(e.native.is_none());
    e.input(Input::Quit);
    e.tick();
    assert!(e.view().done);
    assert!(e.log.is_none());
}
#[test]
fn empty_group_recover_and_id_cursor_stable() {
    let mut e = Engine::new(options());
    e.members = vec![member(0, 2), member(0, 4)];
    e.multi = true;
    e.group = true;
    e.action_key('j');
    assert!(e.groups.contains(&(0, 2)));
    e.action_key('J');
    assert_eq!(e.groups.len(), 2);
    e.action_key('J');
    assert!(e.groups.is_empty());
    e.action_key('g');
    assert!(!e.group);
    assert_eq!(e.keys(), vec![(0, 2)]);
}
#[test]
fn resize_and_stop_invalidate_edit_authority() {
    let mut e = Engine::new(options());
    e.members.push(member(0, 1));
    e.edit = Some(Edit {
        kind: 'r',
        keys: vec![(0, 1)],
        text: "3".into(),
    });
    e.input(Input::Resize(59, 20));
    assert!(e.edit.is_none());
    e.review = Some(Review {
        epoch: 0,
        ready_seen: false,
        model: 0,
        ticket: 4,
        keys: vec![(0, 1)],
        started: Instant::now(),
    });
    e.input(Input::Key(Key::Char(' ')));
    assert!(e.review.is_none());
}
#[test]
fn tiny_floor_does_not_open_confirmation_or_device_action() {
    let mut e = Engine::new(options());
    e.members.push(member(0, 1));
    e.cols = 39;
    e.rows = 10;
    e.key(Key::Char('d'));
    assert!(e.bulk.is_none());
    assert!(e.confirm.is_none());
    e.cols = 38;
    e.view.exiting = true;
    e.key(Key::Char('u'));
    assert!(!e.close_started);
}
#[test]
fn input_objects_pinned_to_ids() {
    let mut e = Engine::new(options());
    e.members = vec![member(0, 1), member(0, 2)];
    e.edit = Some(Edit {
        kind: 'r',
        keys: vec![(0, 1)],
        text: String::new(),
    });
    e.key(Key::Down);
    assert_eq!(e.view.selected, 0);
    e.key(Key::Char('2'));
    assert_eq!(e.edit.as_ref().unwrap().text, "2");
    e.key(Key::Esc);
    assert!(e.edit.is_none());
}
fn wait(e: &mut Engine, mut predicate: impl FnMut(&Engine) -> bool) {
    let end = Instant::now() + Duration::from_secs(20);
    while !predicate(e) {
        e.tick();
        assert!(
            Instant::now() < end,
            "engine timeout: {} / {} / {}",
            e.view.connection,
            e.view.result,
            e.view.alert
        );
        std::thread::sleep(Duration::from_millis(10));
    }
}
#[test]
fn native_mock_engine_direct_motion_debug_and_clean_exit() {
    let Ok(lib) = std::env::var("KM3_TEST_NATIVE_LIBRARY") else {
        eprintln!("requires KM3_TEST_NATIVE_LIBRARY");
        return;
    };
    for (debug, multi) in [(false, false), (false, true), (true, true)] {
        let mut opts = options();
        opts.library = lib.clone().into();
        opts.helper = "/never-needed-mock".into();
        opts.multi = multi;
        opts.debug = debug;
        opts.log_root = std::env::temp_dir().join(format!(
            "lift-engine-{}-{debug}-{multi}",
            std::process::id()
        ));
        let mut e = Engine::new(opts);
        wait(&mut e, |e| {
            e.discovery.as_ref().map(|d| d.ready()).unwrap_or(false) || e.session.is_some()
        });
        if !multi {
            e.input(Input::Key(Key::Enter));
        }
        wait(&mut e, |e| {
            e.session.is_some()
                && e.startup_acquired
                && e.bulk.is_none()
                && e.acquisition.is_empty()
        });
        assert!(!e.failed, "{}", e.view.alert);
        e.input(Input::Key(Key::Char('e')));
        wait(&mut e, |e| e.bulk.is_none());
        assert!(e.members[0].snapshot.state.enabled != 0);
        e.input(Input::Key(Key::Char('r')));
        e.input(Input::Key(Key::Char('1')));
        e.input(Input::Key(Key::Enter));
        assert!(e.edit.is_none());
        wait(&mut e, |e| e.review.is_none());
        assert!(
            e.targets.get(&(0, 1)).map(|t| t.submitted).unwrap_or(false),
            "{}",
            e.view.result
        );
        e.input(Input::Key(Key::Enter));
        e.input(Input::Key(Key::Char(' ')));
        wait(&mut e, |e| e.members[0].snapshot.state.moving == 0);
        if debug {
            for _ in 0..20 {
                e.tick();
                std::thread::sleep(Duration::from_millis(10));
            }
            e.input(Input::Key(Key::Tab));
            e.input(Input::Key(Key::Char('e')));
            wait(&mut e, |e| e.bulk.is_none());
            assert!(
                e.members
                    .iter()
                    .find(|m| m.key == (1, 1))
                    .unwrap()
                    .snapshot
                    .state
                    .enabled
                    != 0,
                "{}",
                e.view.result
            );
            for _ in 0..60 {
                e.tick();
                std::thread::sleep(Duration::from_millis(10));
            }
            e.input(Input::Key(Key::Char('h')));
            wait(&mut e, |e| e.mode_pending.is_none());
            assert_eq!(
                e.session.as_ref().unwrap().motion_mode(1).unwrap().mode,
                1,
                "{}",
                e.view.result
            );
            e.input(Input::Key(Key::Char('!')));
            wait(&mut e, |e| e.bulk.is_none());
            e.input(Input::Key(Key::Char('p')));
            e.input(Input::Key(Key::Char('1')));
            e.input(Input::Key(Key::Enter));
            wait(&mut e, |e| e.review.is_none());
            assert!(
                e.targets.get(&(1, 1)).map(|t| t.submitted).unwrap_or(false),
                "{}",
                e.view.result
            );
            wait(&mut e, |e| e.execution.is_none());
            let b = e.session.as_ref().unwrap().motion_mode(1).unwrap();
            assert!(b.reference_complete != 0 && b.arrival_observed != 0);
            assert!(e
                .view
                .motors
                .iter()
                .find(|m| m.id == 1 && m.model == "B")
                .unwrap()
                .error
                .contains("反馈-请求"));
            e.input(Input::Key(Key::Char('d')));
            wait(&mut e, |e| e.bulk.is_none());
            e.input(Input::Key(Key::Tab));
        }
        e.input(Input::Quit);
        for _ in 0..20 {
            e.tick();
            if e.view.done {
                break;
            }
            std::thread::sleep(Duration::from_millis(10));
        }
        if !e.view.done {
            e.input(Input::Key(Key::Char('d')));
            wait(&mut e, |e| e.bulk.is_none());
            e.input(Input::Key(Key::Tab));
        }
        if !e.view.done {
            e.input(Input::Key(Key::Char('d')));
        }
        wait(&mut e, |e| e.bulk.is_none());
        for _ in 0..50 {
            e.tick();
            if e.view.done {
                break;
            }
            std::thread::sleep(Duration::from_millis(10));
        }
        if !e.view.done {
            e.input(Input::Key(Key::Char('u')));
        }
        wait(&mut e, |e| e.view.done);
        assert!(e.session.is_none());
    }
}

#[test]
fn cancellation_epoch_revokes_unconsumed_review() {
    let mut e = Engine::new(options());
    e.members.push(member(0, 1));
    let epoch = Arc::new(AtomicU64::new(0));
    e.set_cancel_epoch(epoch.clone());
    e.review = Some(Review {
        epoch: 0,
        ready_seen: true,
        model: 0,
        ticket: 9,
        keys: vec![(0, 1)],
        started: Instant::now(),
    });
    epoch.fetch_add(1, Ordering::AcqRel);
    e.input(Input::Key(Key::Esc));
    assert!(e.review.is_none());
}

#[test]
fn single_preopen_config_is_local_and_not_auto_open() {
    let mut e = Engine::new(options());
    e.input(Input::Key(Key::Char('g')));
    assert_eq!(e.view.page, "parameters");
    e.input(Input::Key(Key::Char('k')));
    assert_eq!(e.config_edit.as_deref(), Some("kp"));
    e.input(Input::Key(Key::Ctrl('u')));
    e.input(Input::Key(Key::Char('4')));
    e.input(Input::Key(Key::Enter));
    assert_eq!(e.opts.config["kp"].as_f64(), Some(4.));
    assert!(e.native.is_none() && e.session.is_none());
    assert_eq!(e.view.page, "parameters");
    e.refresh_view();
    assert!(e.view.parameters.iter().any(|p| p.2 == "4"));
}
#[test]
fn debug_target_edit_shows_effective_guard_policy() {
    let mut opts = options();
    opts.debug = true;
    let mut e = Engine::new(opts);
    e.members.push(member(1, 1));
    e.edit = Some(Edit {
        kind: 'p',
        keys: vec![(1, 1)],
        text: "1".into(),
    });
    e.refresh_view();
    let context = &e.view.input.as_ref().unwrap().2;
    assert!(context.contains("软件限位关闭"));
    assert!(context.contains("原生位置不提供限速"));
    assert!(!context.contains("[-30,30]"));
}
#[test]
fn duplicate_capture_and_release_never_discard_committed_bulk() {
    for multi in [false, true] {
        let mut opts = options();
        opts.multi = multi;
        let mut e = Engine::new(opts);
        e.members.push(member(1, 1));
        e.bulk = Some(Bulk {
            keys: vec![(1, 1)],
            operation: Operation::Action(DISABLE, 0.),
            index: 0,
            baseline: Some(88),
            started: Instant::now(),
            cancel: false,
        });
        e.action_key('D');
        assert_eq!(e.bulk.as_ref().unwrap().baseline, Some(88));
        assert!(!e.bulk.as_ref().unwrap().cancel);
        e.view.exiting = true;
        e.action_key('u');
        assert_eq!(e.bulk.as_ref().unwrap().baseline, Some(88));
        e.action_key('d');
        assert_eq!(e.bulk.as_ref().unwrap().baseline, Some(88));
        assert!(e.acquisition.is_empty());
    }
}
#[test]
fn stop_before_first_tick_does_not_open_or_collect() {
    let mut e = Engine::new(options());
    e.input(Input::Key(Key::Char(' ')));
    e.tick();
    assert!(e.native.is_none() && e.discovery.is_none() && e.session.is_none() && e.log.is_none());
    assert!(e.startup_acquired && e.startup_cancelled);
}
#[test]
fn native_priority_epoch_cancels_startup_capture_before_first_evaluation() {
    let Ok(lib) = std::env::var("KM3_TEST_NATIVE_LIBRARY") else {
        return;
    };
    let mut opts = options();
    opts.multi = true;
    opts.library = lib.into();
    opts.helper = "/no-mock-helper".into();
    opts.log_root =
        std::env::temp_dir().join(format!("lift-engine-cancel-startup-{}", std::process::id()));
    let mut e = Engine::new(opts);
    let epoch = Arc::new(AtomicU64::new(0));
    e.set_cancel_epoch(epoch.clone());
    wait(&mut e, |e| e.session.is_some());
    assert!(!e.startup_acquired);
    epoch.fetch_add(1, Ordering::AcqRel);
    e.tick();
    assert!(e.startup_acquired && e.startup_cancelled);
    assert!(e.acquisition.is_empty());
    let b = e.session.as_ref().unwrap().snapshot(1, 1).unwrap();
    assert_eq!(b.diagnostics.disable_admitted, 0);
    e.input(Input::Quit);
    for _ in 0..30 {
        e.tick();
        if e.view.done {
            break;
        }
        std::thread::sleep(Duration::from_millis(10));
    }
    if !e.view.done {
        e.input(Input::Key(Key::Char('u')))
    }
    wait(&mut e, |e| e.view.done);
}

#[test]
fn discovery_preserves_original_scan_policy() {
    let mut c = Km3LiftConfig::default();
    c.node_a = 48;
    c.joint_b = 6;
    let d = Engine::discovery_config(c, 2);
    assert_eq!(d.transport.node_a, 0);
    assert_eq!(d.transport.joint_b, 0);
    assert_eq!(d.preferred_node_a, 1);
    assert_eq!((d.node_timeout_ms, d.passive_ms, d.probe_ms), (0, 0, 0));
    assert_eq!(d.mock_scenario, 2);
}

#[test]
fn stale_host_alarm_is_not_an_active_device_alarm() {
    let mut e = Engine::new(options());
    let mut m = member(0, 1);
    m.snapshot.state.feedback_us = 1;
    m.snapshot.state.alarm = 1;
    m.fault = Some(Km3LiftFaultStatus {
        valid: 1,
        ..Default::default()
    });
    e.members.push(m);
    e.refresh_view();
    assert!(!e.view.motors[0].status.contains("报警"));
    assert!(!e.view.motors[0].status.contains("故障"));
    e.members[0].fault.as_mut().unwrap().active_alarm = 1;
    e.refresh_view();
    assert!(e.view.motors[0].status.contains("报警"));
}

#[test]
fn native_state_file_metadata_event_has_no_reserved_key_or_dropped_logs() {
    let Ok(lib) = std::env::var("KM3_TEST_NATIVE_LIBRARY") else {
        return;
    };
    let root = std::env::temp_dir().join(format!(
        "lift-state-log-regression-{}-{}",
        std::process::id(),
        Engine::monotonic_us()
    ));
    std::fs::create_dir_all(&root).unwrap();
    let state_file = root.join("state.json");
    let document =
        json!({"schema":1,"members":{"B":{"1":{"kp":3.,"kd":1.,"torque_limit_nm":2.1}}}});
    std::fs::write(&state_file, serde_json::to_vec(&document).unwrap()).unwrap();
    let mut opts = options();
    opts.multi = true;
    opts.debug = true;
    opts.library = lib.into();
    opts.helper = "/no-mock-helper".into();
    opts.log_root = root.join("logs");
    opts.state_file = Some(state_file.clone());
    let mut e = Engine::new(opts);
    e.tick();
    assert!(!e.failed, "{}", e.view.alert);
    let log_dir = e.log.as_ref().unwrap().directory().to_owned();
    e.input(Input::Quit);
    wait(&mut e, |e| e.view.done);
    let events = std::fs::read_to_string(log_dir.join("ui-events.jsonl")).unwrap();
    let rows: Vec<Value> = events
        .lines()
        .map(|s| serde_json::from_str(s).unwrap())
        .collect();
    let metadata = rows
        .iter()
        .find(|v| v["event"] == "member_settings_loaded")
        .expect("state-file metadata must be written");
    assert_eq!(metadata["schema"], json!(1));
    assert_eq!(metadata["settings_schema"], json!(1));
    assert_eq!(metadata["path"], json!(state_file));
    assert_eq!(metadata["sha256"].as_str().unwrap().len(), 64);
    let close: Value =
        serde_json::from_slice(&std::fs::read(log_dir.join("ui-close-status.json")).unwrap())
            .unwrap();
    assert_eq!(close["dropped"], json!(0), "{close}");
    assert_eq!(close["failed"], json!(0), "{close}");
    assert_eq!(close["errors"], json!(0), "{close}");
    assert_eq!(close["pending"], json!(0), "{close}");
    assert_eq!(close["accepted"], close["written"], "{close}");
    let unchanged: Value = serde_json::from_slice(&std::fs::read(&state_file).unwrap()).unwrap();
    assert_eq!(unchanged, document);
}
