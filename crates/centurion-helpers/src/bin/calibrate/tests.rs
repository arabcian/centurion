use super::*;
#[test]
fn coupling_pairs_belong_to_the_same_cpu_state() {
    // Low CPU state 30 W / GPU 150 W, high 50 W / 130 W: printed low -> high for all three.
    let line = coupling_line([30.0, 50.0], [150.0, 130.0], [2100.0, 1950.0], 90.0);
    assert!(line.starts_with("CPU 30.0 -> 50.0 W, GPU 150.0 -> 130.0 W, GPU clock 2100 -> 1950 MHz"), "{line}");
    let (c_lo, c_hi, g_lo, g_hi) = (30.0_f64, 50.0, 150.0, 130.0);
    assert_eq!((-(g_hi - g_lo) / (c_hi - c_lo)).clamp(0.0, 1.5), 1.0);
}
#[test]
fn a_hanging_nvidia_smi_does_not_hold_the_coupling() {
    let dir = std::env::temp_dir().join(format!("centurion-fake-smi-{}", std::process::id()));
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(&dir).unwrap();
    let smi = dir.join("nvidia-smi");
    std::fs::write(&smi, "#!/bin/sh\nexec sleep 30\n").unwrap();
    std::fs::set_permissions(&smi, std::os::unix::fs::PermissionsExt::from_mode(0o755)).unwrap();
    let t = Instant::now();
    assert_eq!(nvidia_sample_from(&smi), None);
    assert!(t.elapsed() < Duration::from_secs(5), "{:?}", t.elapsed());
    std::fs::write(&smi, "#!/bin/sh\necho '95.5, 2100, 98'\n").unwrap();
    assert_eq!(nvidia_sample_from(&smi), Some((95.5, 2100.0, 98.0)));
    std::fs::remove_dir_all(dir).unwrap();
}
#[test]
fn a_signature_that_cannot_be_written_is_an_error() {
    let cal = Calibration::default();
    assert_eq!(save_with(&cal, |_| Err("No space left on device (os error 28)".into())),
               Err("signature not saved: No space left on device (os error 28)".to_owned()));
    assert_eq!(save_with(&cal, |_| Ok(())), Ok(()));
}
#[test]
fn recovery_preserves_the_whole_batch_until_verified_and_unlinked() {
    let fixture = json!([
        ["cpu.boost", "/a", "1", null],
        ["blk.scheduler", "/b", "none", {"device": 7}],
        ["cpu.boost", "/c", "0", null],
        ["blk.scheduler", "/d", "none", null]
    ]);
    let mut journal = Journal::decode(&fixture.to_string()).unwrap();
    let bytes = journal.encode().unwrap();
    assert_eq!(serde_json::from_slice::<Value>(&bytes).unwrap(), fixture);
    let calls = std::cell::RefCell::new(Vec::new());
    let errors = journal.restore_with(|e| {
        calls.borrow_mut().push(format!("write {}", e.path.display()));
        if e.path.ends_with("c") { Err("busy".into()) } else { Ok(()) }
    }, |e| {
        calls.borrow_mut().push(format!("read {}", e.path.display()));
        !e.path.ends_with("a")
    }, |j| {
        assert_eq!(j.encode().unwrap(), bytes);
        Err("disk full".into())
    }, || panic!("partial restore must not unlink"), |_| ());
    let calls = calls.into_inner();
    assert_eq!(calls.iter().filter(|c| *c == "read /a").count(), SETTLE_MS.len() + 1, "a value that never arrives ends the wait");
    assert_eq!(calls[..7], ["write /b", "write /d", "write /c", "write /a", "read /a", "read /b", "read /d"]);
    assert_eq!(errors, ["cpu.boost /c: busy", "cpu.boost /a: restore readback not confirmed", "journal: disk full"]);
    assert_eq!(journal.encode().unwrap(), bytes);
    let errors = journal.restore_with(|_| Ok(()), |_| true, |_| panic!(), || Err("unlink failed".into()), |_| panic!("nothing to wait for"));
    assert_eq!(errors, ["journal: unlink failed"]);
    assert_eq!(journal.encode().unwrap(), bytes);
    let mut retried = 0;
    let errors = journal.restore_with(|_| { retried += 1; Ok(()) }, |_| true, |_| panic!(), || Ok(()), |_| ());
    assert!(errors.is_empty());
    assert_eq!(retried, 4);
    assert!(journal.entries.is_empty());
}

#[test]
fn a_killed_wifi_probe_leaves_a_record_that_brings_the_adapter_back() {
    let w = WifiCard { iface: "wlan0".into(), how: WifiRestart::Driver, card: "/sys/devices/pci0000:00/0000:04:00.0".into(), driver: "/sys/bus/pci/drivers/rtw89_8852ce".into() };
    assert_eq!(WifiCard::decode(&w.encode()), Some(w.clone()));
    for (from, to) in [("wlan0", "../x"), ("/sys/devices/", "/tmp/"), ("/sys/bus/", "/sys/bus/../../tmp/"), (":\"driver\"", ":\"no\""), ("{", "")] {
        assert!(w.encode().contains(from), "{from}");
        assert_eq!(WifiCard::decode(&w.encode().replacen(from, to, 1)), None, "{from}");
    }
    let card = std::env::temp_dir().join(format!("centurion-wifi-card-{}", std::process::id()));
    let _ = std::fs::remove_dir_all(&card);
    // Taken out: nothing is started, nothing is left to do.
    let mut w = WifiCard { card: card.clone(), ..w };
    assert_eq!(w.back(|_| panic!("no adapter")), Ok(()));
    // Without its driver the card has no interface; that is what the driver's start brings back.
    std::fs::create_dir_all(&card).unwrap();
    assert_eq!(w.back(|_| Err("busy".into())), Err("busy".into()));
    assert_eq!(w.back(|_| Ok(())), Ok(()));
    // An interface is started by name only while it is this card's.
    w.how = WifiRestart::Interface;
    assert!(w.back(|_| panic!("another adapter's name")).is_err());
    std::fs::create_dir_all(card.join("net/wlan0")).unwrap();
    assert_eq!(w.back(|_| Ok(())), Ok(()));
    std::fs::remove_dir_all(card).unwrap();
}

/// A switch goes back first, then only what it reset, each row behind those it depends on; what was refused
/// on the way gets a second pass.
#[test]
fn a_switch_is_put_back_before_what_it_reset() {
    for k in calib::SWITCH_KEYS { assert_eq!(write_rank(k), u8::MAX, "{k}"); assert!(calib::why_excluded(k).is_none(), "{k}"); }
    assert!(!resets_others("sched.ext") && resets_others("cpu.smt") && !resets_others("cpu.boost"));
    let hit = |p: &str, irqs| reset_by_switch(std::path::Path::new(p), irqs);
    assert!(hit("/sys/devices/system/cpu/cpufreq/policy3/scaling_governor", false) && hit("/sys/kernel/debug/sched/domains/cpu0/domain1/imbalance_pct", false));
    assert!(!hit("/proc/irq/40/smp_affinity_list", false) && hit("/proc/irq/40/smp_affinity_list", true));
    assert!(!hit("/sys/class/powercap/intel-rapl:0/constraint_0_power_limit_uw", true) && !hit("/proc/sys/vm/swappiness", true));
    // The table order the restore relies on: `remember_resets` records it backwards.
    let at = |k: &str| tune::TUNABLES.iter().position(|t| t.key == k).unwrap();
    assert!(at("cpu.dynamic_epp") < at("cpu.epp") && at("cpu.governor") < at("cpu.epp") && at("cpu.governor") < at("cpu.epp_ccd0"));
    let mut j = Journal::decode(&json!([["cpu.epp_ccd0", "/epp", "power", null], ["cpu.governor", "/gov", "powersave", null], ["cpu.smt", "/smt", "on", null]]).to_string()).unwrap();
    let mut order = Vec::new();
    assert!(j.restore_with(|e| { order.push(e.key.clone()); Ok(()) }, |_| true, |_| panic!(), || Ok(()), |_| ()).is_empty());
    assert_eq!(order, ["cpu.smt", "cpu.governor", "cpu.epp_ccd0"]);
}

/// The switches never meet another setting: they leave the design and get runs of their own, the unmeasured first.
#[test]
fn switches_are_measured_alone() {
    let item = |key: &str, values: &[&str]| Item { key: key.into(), phase: Phase::Idle, benches: Benches::default(), reference: "ref".into(),
                                                   values: values.iter().map(|v| v.to_string()).collect(), secs: 1.0 };
    let (smt, scx, boost) = (item("cpu.smt", &["off"]), item("sched.ext", &["lavd", "lavd.gaming"]), item("cpu.boost", &["0"]));
    let its = [&smt, &scx, &boost];
    assert_eq!(mixed_factors(&its).iter().map(|f| f.key.as_str()).collect::<Vec<_>>(), ["cpu.boost"]);
    assert_eq!(phase_factors(&its).len(), 3);
    let mut c = Calibration::default();
    let row = |k: &str, v: &str, t: u64| Row { phase: Phase::Idle, sess: 1, t, cfg: vec![(k.to_owned(), v.to_owned())], y: [0.0; 4], w: 1.0, bv: calib::bench_version(Phase::Idle), ..Default::default() };
    for t in 0..7 { c.rows.push(row("cpu.smt", "off", t)); }
    c.rows.push(row("sched.ext", "lavd", 9));
    let keys = |all| switch_order(&c, Phase::Idle, &its, all).into_iter().map(|c| { assert_eq!(c.len(), 1); c[0].1.clone() }).collect::<Vec<_>>();
    assert_eq!(keys(false), ["lavd.gaming", "lavd"], "SMT has its runs");
    assert_eq!(keys(true), ["lavd.gaming", "lavd", "off"]);
    // A phase with nothing but switches still has a plan.
    let p = progress(&c, Phase::Idle, &mixed_factors(&[&smt, &scx]));
    assert!(p.pairs2 == 1.0 && Depth::progressive(p.stage(), 0, p.polish, false).cap > 0);
    assert!(initial_design_count(40, 0.5, &[], &[]) <= 40);
    assert!(model::design(&[], 10, &mut Rng::new(1), &Mix::lean(), &[]).is_empty());
}

/// scaling_min_freq shows the old value until a kernel worker has run.
#[test]
fn a_value_that_shows_late_is_confirmed_and_one_that_never_shows_is_not() {
    let mut journal = Journal::decode(&json!([["cpu.min_freq", "/p0", "1506850", null], ["cpu.min_freq", "/p1", "1506850", null]]).to_string()).unwrap();
    let waited = std::cell::Cell::new(Duration::ZERO);
    let errs = journal.restore_with(|_| Ok(()), |e| e.path.ends_with("p0") || waited.get() >= Duration::from_millis(25),
                                    |_| panic!("nothing failed"), || Ok(()), |d| waited.set(waited.get() + d));
    assert!(errs.is_empty() && journal.entries.is_empty(), "{errs:?}");
    assert!(waited.get() < Duration::from_millis(200), "{:?}", waited.get());
    waited.set(Duration::ZERO);
    assert_eq!(unsettled(3, |i| i != 1, |d| waited.set(waited.get() + d)), [1]);
    assert_eq!(waited.get(), Duration::from_secs(1));
    // Right at first, reset by a later write while another one was awaited: not confirmed.
    let round = std::cell::Cell::new(0);
    assert_eq!(unsettled(2, |i| if i == 0 { round.get() == 0 } else { round.get() > 0 }, |_| round.set(round.get() + 1)), [0]);
}

#[test]
fn a_restore_that_succeeded_in_the_end_is_not_reported_as_incomplete() {
    let e = after_final_restore(&[(Phase::Idle, PhaseError::restore_incomplete()), (Phase::Load, PhaseError::interrupted())]);
    assert!(!e[0].contains("incomplete") && e[0].starts_with("idle: ") && e[0].contains("everything is back"), "{}", e[0]);
    assert_eq!(e[1], "load: interrupted");
}

/// In a process of its own: signal handlers and STOP are process-wide.
#[test]
fn every_stop_signal_ends_the_session_and_nohup_is_kept() {
    const CASE: &str = "CENTURION_TEST_STOP_SIGNAL";
    if let Some(sig) = std::env::var(CASE).ok().and_then(|s| s.parse::<i32>().ok()) {
        unsafe { if sig < 0 { libc::signal(libc::SIGHUP, libc::SIG_IGN); } }
        catch_stop_signals();
        unsafe { libc::raise(sig.abs()); }
        assert_eq!(STOP.load(Ordering::SeqCst), sig > 0);
        return;
    }
    for sig in [libc::SIGINT, libc::SIGTERM, libc::SIGQUIT, libc::SIGHUP, -libc::SIGHUP] {
        let out = std::process::Command::new(std::env::current_exe().unwrap())
            .args(["every_stop_signal_ends_the_session_and_nohup_is_kept"]).env(CASE, sig.to_string()).output().unwrap();
        assert!(out.status.success() && String::from_utf8_lossy(&out.stdout).contains("1 passed"), "{sig}: {out:?}");
    }
}
#[test]
fn recovery_journal_rejects_duplicates_and_invalid_identity() {
    let row = json!(["cpu.boost", "/sys/example", "1"]);
    assert_eq!(Journal::decode(&json!([row.clone()]).to_string()).unwrap().entries.len(), 1);
    assert!(Journal::decode(&json!([row.clone(), row]).to_string()).is_err());
    assert!(Journal::decode(r#"[["cpu.boost","/sys/example","1",42]]"#).is_err());
    // The scheduler's feature bits share a file: one original each, and still only one per bit.
    let f = "/sys/kernel/debug/sched/features";
    let two = json!([["sched.feat_hrtick", f, "HRTICK"], ["sched.feat_place_lag", f, "NO_PLACE_LAG"]]);
    let j = Journal::decode(&two.to_string()).unwrap();
    assert_eq!(j.entries.iter().map(|e| e.original.as_str()).collect::<Vec<_>>(), ["HRTICK", "NO_PLACE_LAG"]);
    assert!(Journal::decode(&json!([["sched.feat_hrtick", f, "HRTICK"], ["sched.feat_hrtick", f, "NO_HRTICK"]]).to_string()).is_err());
    assert!(Journal::decode(&json!([["cpu.epp", "/sys/x/epp", "1"], ["cpu.epp_ccd0", "/sys/x/epp", "2"]]).to_string()).is_err(), "two names of one value");
    assert!(Journal::decode(r#"[["cpu.boost","relative","1"]]"#).is_err());
    assert!(Journal::decode("{}").is_err());
}
#[test]
fn verification_coverage_rejects_partial_and_different_metrics() {
    let sample: Sample = Metric::ALL.into_iter().map(|m| (m, 1.0)).collect();
    let mut runs = BTreeMap::new();
    runs.insert(Phase::Idle.idx(), (0..12).map(|i| Run { cfg: Vec::new(), s: sample.clone(), order: i, t: i as u64, w: 1.0, temp: None, budget: None, full: true }).collect::<Vec<_>>());
    assert!(verification_coverage(&runs, &[Phase::Idle], Weights::for_goal(Goal::Desktop), 3));
    runs.get_mut(&Phase::Idle.idx()).unwrap()[0].s.remove(&Metric::CpuSingle);
    assert!(!verification_coverage(&runs, &[Phase::Idle], Weights::for_goal(Goal::Desktop), 3));
    assert!(!verification_coverage(&runs, &[Phase::Idle, Phase::Io], Weights::for_goal(Goal::Desktop), 3));
}
fn meta() -> Meta { Meta { src: calib::PowerSrc::Rapl, cx: String::new(), sd: Default::default() } }
#[test]
fn verification_prediction_requires_matching_complete_evidence() {
    let p=paired_stats(&[0.02,0.04,0.06,0.08]).unwrap();
    let compare=|complete,restored,modelled,mu,sd|verification_prediction(complete,restored,&[],modelled,2,mu,sd,&p,Phase::Idle);
    assert_eq!(compare(true,true,2,0.05,0.01)["state"],"as_predicted");
    assert_eq!(compare(true,true,2,0.25,0.01)["state"],"surprise");
    assert_eq!(compare(false,true,2,0.25,0.01)["state"],"incomparable");
    assert_eq!(compare(true,false,2,0.25,0.01)["state"],"incomparable");
    assert_eq!(compare(true,true,1,0.25,0.01)["state"],"incomparable");
    assert_eq!(compare(true,true,2,f64::NAN,0.01)["state"],"incomparable");
    assert_eq!(verification_prediction(true,true,&["vm.swappiness".into()],2,2,0.05,0.01,&p,Phase::Idle)["state"],"incomparable");
}
#[test]
fn objective_paired_intervals_are_finite_and_corrected() {
    let p = paired_stats(&[0.02, 0.04, 0.06, 0.08]).unwrap();
    assert!((p.mean - 0.05).abs() < 1e-12);
    let nominal = paired_interval(Some(&p), 0.05);
    let corrected = paired_interval(Some(&p), 0.025);
    assert_eq!(nominal["blocks"], 4);
    assert_eq!(nominal["level"], 0.95);
    assert!((nominal["ci"][0].as_f64().unwrap() - p.lo).abs() < 1e-4);
    assert!(corrected["ci"][0].as_f64().unwrap() < nominal["ci"][0].as_f64().unwrap());
    assert!(corrected["ci"][1].as_f64().unwrap() > nominal["ci"][1].as_f64().unwrap());
    assert!(paired_interval(paired_stats(&[0.05]).as_ref(), 0.05).is_null());
    assert!(paired_stats(&[0.1, f64::NAN]).is_none());
    assert!(paired_stats(&[f64::MAX, f64::MAX]).is_none());
}
#[test]
fn early_shift_runs_at_the_second_reference_only() {
    let s = |v: f64| -> Sample { [(Metric::CpuSingle, v)].into_iter().collect() };
    let r = |cfg: Cfg, v: f64, i: usize| Run { cfg, s: s(v), order: i, t: i as u64, w: 1.0, temp: None, budget: None, full: true };
    let mut cal = Calibration::default();
    for (i, v) in [100.0, 101.0, 99.5, 100.5].into_iter().enumerate() {
        cal.note_baseline(baseline(&[r(Vec::new(), v, 0), r(Vec::new(), v, 1)], Phase::Idle, i as u64, &meta()));
    }
    let mut runs = vec![r(Vec::new(), 93.0, 0), r(vec![("k".into(), "1".into())], 90.0, 1)];
    assert!(early_shift(&cal, &runs, Phase::Idle, 9, &meta()).is_none(), "one reference run: too early");
    runs.push(r(Vec::new(), 93.0, 2));
    let sh = early_shift(&cal, &runs, Phase::Idle, 9, &meta()).expect("checked at the second reference");
    assert_eq!(sh.len(), 1, "a shifted session is flagged");
    let ok = vec![r(Vec::new(), 100.2, 0), r(Vec::new(), 100.4, 1)];
    assert!(early_shift(&cal, &ok, Phase::Idle, 9, &meta()).unwrap().is_empty(), "an ordinary session passes");
    runs.push(r(Vec::new(), 93.0, 3));
    assert!(early_shift(&cal, &runs, Phase::Idle, 9, &meta()).is_none(), "once only");
}
// ── 13 December autotune/calibration handover, items 01-04 ──
fn vmc(stall: u64, oom: u64) -> Result<bench::VmCounters, String> { Ok(bench::VmCounters { allocstall: stall, oom_kill: oom }) }
/// Counter reads served from a list (the sequence a fake /proc/vmstat gives).
fn reads(v: Vec<Result<bench::VmCounters, String>>) -> impl FnMut() -> Result<bench::VmCounters, String> {
    let mut it = v.into_iter();
    move || it.next().unwrap_or_else(|| Err("no more reads".into()))
}
#[test]
fn h01_battery_power_objective_takes_only_battery_readings() {
    // LOAD, 3 full references at 50 W package power, a candidate at 40 W, only PkgW measured.
    let pk = |w: f64| -> Sample { [(Metric::PkgW, w)].into_iter().collect() };
    let mut runs: Vec<Run> = (0..3).map(|i| Run { cfg: Vec::new(), s: pk(50.0), order: i, t: i as u64, w: 1.0, temp: None, budget: None, full: true }).collect();
    runs.push(Run { cfg: vec![("vm.a".into(), "1".into())], s: pk(40.0), order: 3, t: 3, w: 1.0, temp: None, budget: None, full: true });
    let bat = Meta { src: calib::PowerSrc::Battery, ..meta() };
    let rows = compute_rows(&runs, Phase::Load, 1, "", 4, &bat);
    assert!(rows.iter().all(|r| r.src == calib::PowerSrc::Battery && r.y[2].is_nan()), "package power is no battery observation: {:?}", rows[3].y);
    let mut cal = Calibration::default();
    cal.put_session(Phase::Load, 1, rows);
    assert_eq!(cal.rows.iter().filter(|r| r.src == calib::PowerSrc::Battery && !r.y[2].is_nan()).count(), 0);
    // The same data on RAPL (AC) keep their power score.
    let rapl = compute_rows(&runs, Phase::Load, 1, "", 4, &meta());
    assert!((rapl[3].y[2] - (50.0f64 / 40.0).ln()).abs() < 1e-6, "{:?}", rapl[3].y);
    // IDLE on battery: idle power constant, game-loop power moves - the battery score stays put.
    let idle = |w: f64, g: f64| -> Sample { [(Metric::IdleW, w), (Metric::GameW, g), (Metric::CpuSingle, 100.0)].into_iter().collect() };
    let mut runs: Vec<Run> = (0..3).map(|i| Run { cfg: Vec::new(), s: idle(10.0, 30.0), order: i, t: i as u64, w: 1.0, temp: None, budget: None, full: true }).collect();
    runs.push(Run { cfg: vec![("vm.a".into(), "1".into())], s: idle(10.0, 20.0), order: 3, t: 3, w: 1.0, temp: None, budget: None, full: true });
    let rows = compute_rows(&runs, Phase::Idle, 1, "", 4, &bat);
    assert!(rows[3].y[2].abs() < 1e-12, "battery score moved with the package's game-loop power: {:?}", rows[3].y);
    assert!(compute_rows(&runs, Phase::Idle, 1, "", 4, &meta())[3].y[2] > 0.05, "on RAPL the game-loop power counts");
    // DEV stays battery idle power.
    let dev: Vec<Run> = (0..4).map(|i| Run { cfg: if i == 3 { vec![("pm.pci_runtime".into(), "auto".into())] } else { Vec::new() }, s: [(Metric::IdleW, if i == 3 { 9.0 } else { 10.0 })].into_iter().collect(),
                                             order: i, t: i as u64, w: 1.0, temp: None, budget: None, full: true }).collect();
    assert!(compute_rows(&dev, Phase::Dev, 1, "", 4, &meta())[3].y[2] > 0.05);
}
#[test]
fn h02_an_oom_kill_survives_a_failed_probe_and_a_thrown_away_run() {
    // Counter rises while the probe fails: the error and the kill both come back.
    let (r, oom) = load_measured(reads(vec![vmc(0, 7), vmc(0, 8)]), || Err("probe child failed".into()));
    assert!(r.is_err());
    assert_eq!(oom, bench::Oom::Killed);
    // A kill in a run that measured goes to the halving search; in a run thrown away (forced idle,
    // power source change, interference: Ok(None)) or one ending in an error it is an uncertain event.
    let killed = Ok(Some(Done { s: Sample::new(), oom: true, w: 1.0, t: 0, temp: None, budget: None }));
    assert!(!uncertain_oom(&killed, bench::Oom::Killed));
    assert!(uncertain_oom(&Ok(None), bench::Oom::Killed), "forced idle / AC loss / interference");
    assert!(uncertain_oom(&Err("the charger was unplugged".into()), bench::Oom::Killed));
    assert!(uncertain_oom(&Ok(None), bench::Oom::Unknown));
    assert!(!uncertain_oom(&Ok(None), bench::Oom::None));
    // Any OOM event fails the verification, on either side or uncertain.
    assert!(verification_passes(4, &[], 0.05, 0));
    assert!(!verification_passes(4, &[], 0.05, 1));
}
#[test]
fn h03_vm_counters_fail_closed() {
    let text = "nr_free_pages 1\nallocstall_dma 0\nallocstall_dma32 2\nallocstall_normal 10\nallocstall_movable 3\nallocstall_device 0\nallocstall_foo 999\noom_kill 4\n";
    assert_eq!(bench::parse_vm_counters(text), Ok(bench::VmCounters { allocstall: 15, oom_kill: 4 }));
    assert_eq!(bench::parse_vm_counters("allocstall 6\noom_kill 0\n"), Ok(bench::VmCounters { allocstall: 6, oom_kill: 0 }), "pre-4.9 single counter");
    assert!(bench::parse_vm_counters("allocstall_normal 1\n").is_err(), "missing oom_kill is an error");
    assert!(bench::parse_vm_counters("oom_kill 1\n").is_err());
    assert!(bench::parse_vm_counters("allocstall_normal x\noom_kill 1\n").is_err());
    // 15 -> 12: no stalls figure (neither 0 nor 2^64); 0 -> 0: zero stalls, no kill; oom 7 -> 8: a kill.
    assert_eq!(bench::vm_delta(&vmc(15, 0), &vmc(12, 0)), (bench::Oom::None, None));
    assert_eq!(bench::vm_delta(&vmc(0, 0), &vmc(0, 0)), (bench::Oom::None, Some(0)));
    assert_eq!(bench::vm_delta(&vmc(0, 7), &vmc(0, 8)).0, bench::Oom::Killed);
    assert_eq!(bench::vm_delta(&vmc(0, 8), &vmc(0, 7)).0, bench::Oom::Unknown, "a counter going back is no proof of no kill");
    // A failed first or last read: unknown, never an old kill taken for a new one or for none.
    assert_eq!(bench::vm_delta(&Err("x".into()), &vmc(0, 8)), (bench::Oom::Unknown, None));
    assert_eq!(bench::vm_delta(&vmc(0, 8), &Err("x".into())), (bench::Oom::Unknown, None));
    let ok = || Ok(Sample::new());
    let (s, oom) = load_measured(reads(vec![Err("unreadable".into()), vmc(5, 1)]), ok);
    assert_eq!(oom, bench::Oom::Unknown);
    assert!(!s.unwrap().contains_key(&Metric::StallsPerSec), "unknown stalls are left out");
    let (s, oom) = load_measured(reads(vec![vmc(15, 1), vmc(12, 1)]), ok);
    assert_eq!(oom, bench::Oom::None);
    assert!(!s.unwrap().contains_key(&Metric::StallsPerSec));
    let (s, _) = load_measured(reads(vec![vmc(0, 0), vmc(0, 0)]), ok);
    assert_eq!(s.unwrap().get(&Metric::StallsPerSec), Some(&0.0));
}
#[test]
fn h04_fast_scan_only_shortens_idle_runs_with_a_power_reading() {
    assert!(fast_scan_ok(Phase::Idle, true, true));
    assert!(!fast_scan_ok(Phase::Load, true, true), "the load phase's package-power window keeps its memory work");
    assert!(!fast_scan_ok(Phase::Idle, true, false), "without a power reading a shortened run carries no objective");
    assert!(!fast_scan_ok(Phase::Idle, false, true));
    // Full and fast runs of the same settings, alternating: the fast ones keep only the power score,
    // which is the full runs' (same idle power after the same settling).
    let full = |w: f64| -> Sample { [(Metric::IdleW, w), (Metric::CpuSingle, 100.0), (Metric::AllocMs, 5.0)].into_iter().collect() };
    let fast = |w: f64| -> Sample { [(Metric::IdleW, w), (Metric::CpuSingle, 100.0)].into_iter().collect() };
    let runs: Vec<Run> = (0..8).map(|i| { let f = i % 2 == 0 || i < 3; Run { cfg: if i >= 3 { vec![("vm.a".into(), "1".into())] } else { Vec::new() },
        s: if f { full(10.0) } else { fast(10.0) }, order: i, t: i as u64, w: 1.0, temp: None, budget: None, full: f } }).collect();
    let rows = compute_rows(&runs, Phase::Idle, 1, "", 8, &meta());
    for (r, run) in rows.iter().zip(&runs) {
        if !run.full { assert!(r.y[0].is_nan() && r.y[1].is_nan() && r.y[3].is_nan(), "a fast run's other objectives are another suite's"); }
        assert!(r.y[2].abs() < 1e-12);
    }
}

#[test]
fn rows_carry_source_context_and_start_temperature() {
    let s = |w: f64| -> Sample { [(Metric::IdleW, w), (Metric::CpuSingle, 100.0)].into_iter().collect() };
    let hot = vec![("ctx.heat".to_owned(), "hot".to_owned())];
    let mut runs: Vec<Run> = (0..4).map(|i| Run { cfg: Vec::new(), s: s(10.0), order: i, t: i as u64, w: 1.0, temp: Some(50.0 + i as f64), budget: None, full: true }).collect();
    runs.push(Run { cfg: hot.clone(), s: s(12.0), order: 4, t: 9, w: 1.0, temp: Some(88.0), budget: None, full: true });
    runs.push(Run { cfg: hot.clone(), s: s(12.0), order: 5, t: 10, w: 1.0, temp: Some(92.0), budget: None, full: true });
    runs.push(Run { cfg: vec![("cpu.k".into(), "1".into())], s: s(10.0), order: 6, t: 11, w: 1.0, temp: None, budget: None, full: true });
    let m = Meta { src: calib::PowerSrc::Battery, cx: "c1".into(), sd: Default::default() };
    let rows = compute_rows(&runs, Phase::Idle, 3, "7.2", 7, &m);
    assert!(rows.iter().all(|r| r.src == calib::PowerSrc::Battery && r.cx == "c1"));
    // Cool runs against the cool median (51.5), hot ones against the hot median (90).
    assert!((rows[0].tc + 1.5).abs() < 1e-9 && (rows[4].tc + 2.0).abs() < 1e-9 && (rows[5].tc - 2.0).abs() < 1e-9 && rows[6].tc.is_nan());
    assert!(rows[4].y[2] < -0.1, "a hot run's power reads worse: {:?}", rows[4].y);
    assert_eq!(compute_rows(&runs, Phase::Dev, 3, "", 7, &meta())[0].src, calib::PowerSrc::Battery, "devices are always battery power");
    assert!(is_hot(&hot) && !is_hot(&runs[0].cfg));
    assert_eq!(cool_first(vec![hot.clone(), Vec::new(), hot.clone()]), vec![Vec::new(), hot.clone(), hot]);
    assert!(!Depth::pick(15.0, 20, None).heat() && Depth::pick(40.0, 20, None).heat());
    assert!(!Depth::progressive(Stage::Pairs, 20, [0; 3], false).heat() && Depth::progressive(Stage::Crowd, 20, [0; 3], false).heat());
    let lv = ref_levels(&runs, Phase::Idle, calib::PowerSrc::Battery);
    assert_eq!(lv, vec![("idle_w_battery".to_owned(), 10.0)]);
}
/// The OOM search's half runs are attempts (the design's cost per run counts them), and a half that
/// ran without an OOM kill is kept as an ordinary run: here a+b together kill, each alone does not.
#[test]
fn oom_search_counts_its_runs_and_keeps_the_clean_halves() {
    let kv = |k: &str| (k.to_string(), "1".to_string());
    let cfg: Cfg = vec![kv("vm.a"), kv("vm.b"), kv("vm.c"), kv("vm.d")];
    let mut seen: Vec<Cfg> = Vec::new();
    let mut run = |c: &Cfg| -> Result<Option<Done>, PhaseError> {
        seen.push(c.clone());
        let oom = c.contains(&kv("vm.a")) && c.contains(&kv("vm.b"));
        Ok(Some(Done { s: [(Metric::WakeP99Us, 100.0)].into_iter().collect(), oom, w: 1.0, t: 1, temp: None, budget: None }))
    };
    let (mut cal, mut left, mut kept, mut tries) = (Calibration::default(), 6usize, Vec::new(), 0usize);
    oom_cull(&mut cal, &mut run, Phase::Load, &cfg, &mut left, &BTreeMap::new(), "", &mut kept, &mut tries).unwrap();
    assert_eq!(seen.len(), 4, "{seen:?}");
    assert_eq!(tries, 4, "every half run is an attempt");
    assert_eq!(kept.iter().map(|k| k.0.clone()).collect::<Vec<_>>(), vec![vec![kv("vm.a")], vec![kv("vm.b")], vec![kv("vm.c"), kv("vm.d")]]);
    assert!(cal.unsafe_cfg(&[kv("vm.a"), kv("vm.b")]) && !cal.unsafe_cfg(&[kv("vm.a")]));
    assert_eq!(left, 2);
}
/// Runs are chosen by expected value per second: every candidate is also offered heat-soaked when
/// the design varies heat, and the soak's price decides whether that state is worth it (it used to
/// be a coin flip for 30 % of the picks); without heat no run is heated.
#[test]
fn runs_are_chosen_by_value_per_second_and_heat_by_its_price() {
    use centurion_helpers::model::PhaseSet;
    let fs = vec![Factor { key: "cpu.a".into(), reference: "0".into(), values: vec!["1".into()] },
                  Factor { key: "cpu.b".into(), reference: "0".into(), values: vec!["1".into()] },
                  Factor { key: "vm.c".into(), reference: "0".into(), values: vec!["1".into()] }];
    let heat = Factor { key: "ctx.heat".into(), reference: "cool".into(), values: vec!["hot".into()] };
    let mut rng = Rng::new(6);
    let mut all = fs.clone(); all.push(heat);
    // A few runs only, cpu.a's effect flips once heat-soaked: much is still in doubt on the hot side.
    let mut d = model::design(&all, 26, &mut rng, &Mix::lean(), &[]);
    for _ in 0..6 { d.push(Vec::new()); }
    let rows: Vec<model::Row> = d.iter().enumerate().map(|(i, c)| {
        let on = |k: &str| c.iter().any(|(x, _)| x == k);
        let y = if on("cpu.a") { if on("ctx.heat") { -0.06 } else { 0.06 } } else { 0.0 } + if on("ctx.heat") { -0.03 } else { 0.0 } + (rng.unit() - 0.5) * 0.03;
        model::Row { cfg: c.clone(), y: [y, y, f64::NAN, f64::NAN], w: 1.0, sess: 1, pos: i as f64 / d.len() as f64, t: i as f64 * 6.0, tc: 0.0, budget: 0.0 }
    }).collect();
    let ps = PhaseSet::build(all.clone(), rows).unwrap();
    let fits = std::array::from_fn(|o| ps.fit_obj(o, None, 1));
    let an = |ch: &Choice| analyse(goal_models(&ps.space, &fits, Phase::Load), Phase::Load, &fs, &[], 6, 4, 3, &mut Rng::new(1), &Vec::new(), ch).unwrap();
    let report = analyse(goal_models(&ps.space, &fits, Phase::Load), Phase::Load, &fs, &[], 0, 4, 3, &mut Rng::new(1), &Vec::new(),
                         &Choice { cost: &|_| panic!("report requested acquisition scoring"), heat: true, local_sensitivity: false, at: SEARCH_AT, own: None, by: BATCH_BY }).unwrap();
    let hot = |a: &Analysis| a.picks.iter().filter(|c| is_hot(c)).count();
    let cheap = an(&Choice { cost: &|c: &Cfg| if is_hot(c) { 6.0 } else { 5.0 }, heat: true, local_sensitivity: false, at: SEARCH_AT, own: None, by: BATCH_BY });
    assert_eq!(report.optima, cheap.optima);
    assert_eq!(report.risk, cheap.risk);
    assert!(report.picks.is_empty());
    assert!(hot(&cheap) >= 1, "a cheap soak is worth it here: {:?}", cheap.picks);
    let dear = an(&Choice { cost: &|c: &Cfg| if is_hot(c) { 1e4 } else { 5.0 }, heat: true, local_sensitivity: false, at: SEARCH_AT, own: None, by: BATCH_BY });
    // Only once no cool run has anything left to teach (six picks, seven cool configurations of three knobs).
    assert!(hot(&dear) < hot(&cheap) && dear.picks.iter().skip_while(|c| !is_hot(c)).all(|c| is_hot(c)), "{:?}", dear.picks);
    assert_eq!(hot(&an(&Choice { cost: &|_| 5.0, heat: false, local_sensitivity: false, at: SEARCH_AT, own: None, by: BATCH_BY })), 0);
}
#[test]
fn a_value_already_in_effect_is_not_left_unverified() {
    let values = json!({"cpu.smt": "on", "rf.wlan": "1", "vm.swappiness": 20, "vm.page-cluster": 0});
    let run = |smt: Standing| verification_cfg_with("p", values.as_object().unwrap(), false, &|t, _| match t.key {
        "cpu.smt" => smt, "rf.wlan" => Standing::InEffect, "vm.swappiness" => Standing::Differs, _ => Standing::InEffect });
    let key = |c: &Cfg| c.iter().map(|x| x.0.clone()).collect::<Vec<_>>();
    let (cfg, skipped) = run(Standing::InEffect).unwrap();
    assert_eq!(key(&cfg), ["vm.swappiness"]);
    assert!(!skipped.iter().any(|k| tune::find(k).is_some()), "{skipped:?}");
    // A real difference, or one that cannot be read, still blocks.
    for s in [Standing::Differs, Standing::Unknown] { assert!(run(s).unwrap().1.contains(&"cpu.smt".to_owned())); }
    let e = verification_cfg_with("p", json!({"cpu.smt": "off"}).as_object().unwrap(), false, &|_, _| Standing::Differs).unwrap_err();
    assert!(e.contains("not verifiable here: cpu.smt"), "{e}");
    let e = verification_cfg_with("p", json!({"cpu.smt": "off"}).as_object().unwrap(), false, &|_, _| Standing::InEffect).unwrap_err();
    assert!(e.contains("live already"), "{e}");
}

#[test]
fn a_verification_names_the_settings_that_act_elsewhere_too() {
    let cfg = |k: &[&str]| k.iter().map(|k| (k.to_string(), "1".to_owned())).collect::<Cfg>();
    let u = unmeasured_effects(&cfg(&["vm.stat_interval", "vm.swappiness", "vm.dirty_bytes", "thp.enabled"]), &[Phase::Idle]);
    let of = |k: &str| u.iter().find(|x| x["key"] == k).map(|x| x["phases"].clone());
    assert_eq!((of("vm.stat_interval"), of("vm.swappiness"), of("vm.dirty_bytes"), of("thp.enabled")),
               (None, Some(json!([Phase::Load.name()])), Some(json!([Phase::Io.name()])), Some(json!([Phase::Load.name()]))));
    assert!(unmeasured_effects(&cfg(&["vm.swappiness"]), &[Phase::Load]).is_empty());
}

#[test]
fn race_options_and_order() {
    let args = |s: &str| s.split_whitespace().map(str::to_owned).collect::<Vec<_>>();
    assert!(race_options(&args("--verify-race A,B --goal gaming --rounds 6")).is_ok());
    for bad in ["--verify-race A,A --goal gaming", "--verify-race A,B --goal all",
                "--verify-race A,B --goal gaming --rounds 2", "--verify-race A,B --goal gaming --io",
                "--verify-race A,B --goal gaming --verify C", "--verify-race ../A,B --goal gaming",
                "--verify-race A,B --goal gaming --rounds 3 --rounds 4"] {
        assert!(race_options(&args(bad)).is_err(), "{bad}");
    }
    assert_eq!(race_order(&[0, 1, 2], 0), vec![0, 1, 2]);
    assert_eq!(race_order(&[0, 1, 2], 1), vec![2, 1, 0]);
    assert_eq!(race_order(&[0, 1, 2], 2), vec![1, 2, 0]);
    assert_eq!(race_order(&[0, 2], 3), vec![0, 2]);
    assert!((race_alpha(4, 6) - 0.05 / 40.0).abs() < 1e-12);
}

#[test]
fn race_eliminates_only_supported_differences() {
    let alpha = race_alpha(4, 6);
    let d = vec![vec![0.30, 0.31, 0.29], vec![0.10, 0.11, 0.09],
                 vec![-0.30, -0.299, -0.301], vec![0.30, 0.31, 0.29]];
    let eliminated = race_eliminations(&d, &[0, 1, 2, 3], alpha);
    assert_eq!(eliminated, vec![(1, Some(0)), (2, None)]);
    assert!(race_eliminations(&[vec![0.2; 2], vec![-0.2; 2]], &[0, 1], alpha).is_empty());
    assert!(race_eliminations(&[vec![0.2; 3], vec![0.1; 4]], &[0, 1], alpha).is_empty());
    assert!(race_eliminations(&[vec![0.0; 3], vec![0.0; 3]], &[0, 1], alpha).is_empty());
    assert!(race_ci(&[0.0, 0.0, f64::NAN], alpha).is_none());
}

#[test]
fn race_null_familywise_and_early_savings() {
    let (rounds, n, trials) = (8, 3, 2000);
    let alpha = race_alpha(n, rounds);
    let mut rng = Rng::new(231);
    let mut noise = || (-2.0 * (1.0 - rng.unit()).ln()).sqrt() * (std::f64::consts::TAU * rng.unit()).cos();
    let mut false_decisions = 0;
    for _ in 0..trials {
        let all: Vec<Vec<f64>> = (0..n).map(|_| (0..rounds).map(|_| noise()).collect()).collect();
        let false_decision = (SEQ_MIN..=rounds).any(|k| {
            let d: Vec<Vec<f64>> = all.iter().map(|v| v[..k].to_vec()).collect();
            !race_eliminations(&d, &[0, 1, 2], alpha).is_empty()
                || d.iter().any(|v| race_ci(v, alpha).is_some_and(|(lo, _)| lo > 0.0))
        });
        false_decisions += usize::from(false_decision);
    }
    assert!(false_decisions as f64 / trials as f64 <= SEQ_ALPHA);
    let d = vec![vec![0.3; 3], vec![0.1; 3], vec![-0.1; 3]];
    assert_eq!(race_eliminations(&d, &[0, 1, 2], alpha), vec![(1, Some(0)), (2, None)]);
    assert!(race_ci(&d[0], alpha).is_some_and(|(lo, _)| lo > 0.0));
    assert!(4 * n * 3 < 4 * n * rounds);
}

/// --verify pairs by (round, ABBA position): a dropped run takes only its own slot out of the
/// cross-phase sum (summing by index paired runs of different rounds after it), and the gain is the
/// mean of one B-A difference per block with a t interval - drift between blocks cancels.
#[test]
fn sequential_verify_keeps_false_positives_under_5_percent() {
    for (df, t) in [(1, 12.706), (2, 4.303), (4, 2.776), (7, 2.365), (10, 2.228)] { assert!((t_crit(df, 0.05) - t).abs() < 2e-3, "t({df}) = {}", t_crit(df, 0.05)); }
    assert!((t_crit(2, 0.005) - 14.089).abs() < 0.01);
    let mut rng = Rng::new(11);
    let mut normal = || (-2.0 * (1.0 - rng.unit()).ln()).sqrt() * (std::f64::consts::TAU * rng.unit()).cos();
    let (rounds, trials) = (12, 4000);
    let looks = rounds - (SEQ_MIN - 1);
    let (mut fp, mut early) = (0, 0);
    for _ in 0..trials {
        let d: Vec<f64> = (0..rounds).map(|_| normal()).collect();
        if (SEQ_MIN..=rounds).any(|k| seq_decided(&d[..k], looks)) { fp += 1; }
        let e: Vec<f64> = (0..rounds).map(|_| 2.0 + normal()).collect();
        if (SEQ_MIN..rounds).any(|k| seq_decided(&e[..k], looks)) { early += 1; }
    }
    let fp = fp as f64 / trials as f64;
    eprintln!("sequential verify: false positive rate {fp:.4}, early {:.3}", early as f64 / trials as f64);
    assert!(fp <= 0.05, "false positive rate {fp}");
    assert!(early as f64 / trials as f64 > 0.8, "a 2-sd gain is found before the last round");
}
#[test]
fn verify_pairs_runs_by_round_and_position() {
    // Two phases, 3 rounds; a strong drift between rounds (+1 per round), the preset is +0.1.
    let mk = |drop: Option<(usize, usize)>| -> Vec<VRun> {
        let mut v = Vec::new();
        for r in 0..3usize { for pos in 0..4usize {
            if Some((r, pos)) == drop { continue; }
            let b = if r % 2 == 0 { pos == 1 || pos == 2 } else { pos == 0 || pos == 3 };
            let u = r as f64 + pos as f64 * 0.03 + if b { 0.1 } else { 0.0 };
            v.push(VRun { round: r, pos, b, y: [u, f64::NAN, f64::NAN, f64::NAN], u });
        } }
        v
    };
    let (idle, io) = (mk(None), mk(Some((0, 1))));
    let j = joint_utility(&[idle, io]);
    assert_eq!(j.len(), 11, "the slot io lost is left out of the sum");
    let d = block_diffs(j.into_iter());
    assert_eq!(d.len(), 2);
    assert!(d.iter().all(|x| (x - 0.2).abs() < 1e-12), "{d:?}: 0.1 per phase, never a round's drift");
    // Summing by index (the old pairing) mixed rounds once a run dropped out.
    let (a, b) = (mk(None), mk(Some((0, 1))));
    let by_index: Vec<f64> = a.iter().zip(&b).map(|(x, y)| x.u + y.u).collect();
    assert!(by_index.iter().zip(a.iter().zip(&b)).any(|(_, (x, y))| (x.round, x.pos) != (y.round, y.pos)));
    let st = paired_stats(&[0.10, 0.14, 0.06, 0.12]).unwrap();
    assert!((st.mean - 0.105).abs() < 1e-12 && st.n == 4);
    assert!((st.hi - st.mean - 3.182 * st.se).abs() < 1e-12 && st.lo < st.mean);
    assert!(paired_stats(&[0.1]).is_none());
    assert_eq!(block_diffs([(0, true, 1.0), (1, false, 0.0), (1, true, 0.5)].into_iter()), Vec::<f64>::new(), "incomplete blocks give nothing");
    let mut dup = mk(None); dup.push(VRun { round: 0, pos: 1, b: true, y: [0.0; 4], u: 0.1 });
    assert_eq!(block_diffs(joint_utility(&[dup, mk(None)]).into_iter()).len(), 2);
    assert!(t975(1) > 12.0 && (t975(1000) - 1.96).abs() < 0.01);
}
#[test]
fn dose_refinement_never_interpolates_from_off() {
    // Optimum 5000 between "off" (0) and the boot value 15000: only the geometric midpoint on the dose side.
    let mut fs = vec![Factor { key: "vm.watermark_boost_factor".into(), reference: "15000".into(), values: vec!["0".into(), "5000".into()] }];
    let optima = vec![(Goal::Gaming, vec![("vm.watermark_boost_factor".to_string(), "5000".to_string())], 0.0, 0.0)];
    let tries = ladder(&mut fs, &optima, &[], 4);
    assert_eq!(tries, vec![vec![("vm.watermark_boost_factor".to_string(), "8660".to_string())]], "{tries:?}");
    // "never autosuspend" (-1) is a mode too.
    let mut fs = vec![Factor { key: "usb.autosuspend_ms".into(), reference: "2000".into(), values: vec!["-1".into(), "500".into()] }];
    let optima = vec![(Goal::PowerSave, vec![("usb.autosuspend_ms".to_string(), "500".to_string())], 0.0, 0.0)];
    assert!(ladder(&mut fs, &optima, &[], 4).iter().all(|c| c[0].1.parse::<f64>().unwrap() > 500.0));
}
#[test]
fn refused_values_leave_the_design_and_quality_reads_back() {
    let fs = vec![Factor { key: "vm.a".into(), reference: "1".into(), values: vec!["2".into(), "4".into()] },
                  Factor { key: "vm.b".into(), reference: "0".into(), values: vec!["1".into()] }];
    let w = writable(&fs, &[("vm.a".into(), "4".into()), ("vm.b".into(), "1".into())]);
    assert_eq!(w.len(), 1, "a factor without values goes");
    assert_eq!(w[0].values, vec!["2".to_string()]);
    assert_eq!(robust_sd(&[1.0, 1.0, 1.0]), None);
    assert!(robust_sd(&[0.0, 0.01, -0.01, 0.02, -0.02, f64::NAN]).unwrap() > 0.0);
    let q = json!({"phase": "idle", "runs": 40, "refs": 7, "noise": [0.012, null, 0.03, null], "weak": 2, "refused": 1, "dropped": 3,
                   "power_waits": 1, "ended_early": true});
    let l = quality_line(&q);
    assert!(l.contains("latency ±1.2 %") && l.contains("power ±3.0 %") && l.contains("2 disturbed") && l.contains("ended early"), "{l}");
    let mut q2 = q.clone(); q2["checks"] = json!(4); q2["surprises"] = json!(1);
    assert!(quality_line(&q2).contains("1 of 4 confirmation(s) SURPRISE"));
}
#[test]
fn schedule() {
    let c: Vec<String> = ["a", "b", "c"].iter().map(|x| x.to_string()).collect();
    assert_eq!(order("r", &c, 1), vec!["r", "a", "b", "c", "r"]);
    assert_eq!(order("r", &c, 2), vec!["r", "a", "b", "c", "r", "b", "c", "a", "r"]);
    assert_eq!(runs_for(3, 1), 5);
    assert_eq!(runs_for(3, 2), 9);
    let cpu = Benches { cpu: true, idle: true, ..Default::default() };
    // A CPU knob with 3 candidates: 5 runs x 7.9 s (frame loop, game loop, cache-bound loop, contended window, short jobs
    // and the burst-job tail included; the windows alone add up to ~7.6 s).
    assert!(est_secs(Phase::Idle, cpu, 1.0) * runs_for(3, 1) as f64 <= 40.0);
    // Loaded CPU run: ~5.2 s of windows (the burst-job tail joined the suite), estimated at 5.4 s.
    assert!(est_secs(Phase::Load, Benches { cpu: true, ..Default::default() }, 1.0) <= 5.5);
    assert!(est_secs(Phase::Io, Benches { io: true, ..Default::default() }, 1.0) < 6.0);
    assert!(selects("@io", "blk.read_ahead_kb", "Storage") && selects("@io", "vm.dirty", "Memory") && !selects("@io", "vm.swappiness", "Memory"));
    assert_eq!(union_benches(Phase::Io, &[]), Benches { io: true, ..Default::default() });
}

fn run(cfg: Cfg, s: &[(Metric, f64)]) -> Run { Run { cfg, s: s.iter().copied().collect(), order: 0, t: 0, w: 1.0, temp: None, budget: None, full: true } }

#[test]
fn local_sensitivity_screening_protects_targets_and_budget() {
    let a = vec![("cpu.a".into(), "1".into())];
    let b = vec![("cpu.a".into(), "2".into())];
    let c = vec![("cpu.b".into(), "1".into())];
    let d = vec![("cpu.c".into(), "1".into())];
    let mut hot = b.clone(); hot.push(("ctx.heat".into(), "hot".into()));
    assert!(local_neighbours(&a, &b));
    assert!(!local_neighbours(&a, &c));
    assert!(!local_neighbours(&a, &hot));
    assert!(local_neighbours(&a, &vec![]));
    let pool = vec![a.clone(), b.clone(), c.clone(), d.clone()];
    let scores = vec![4.0, 3.0, 2.0, 1.0];
    let (off, log) = select_acquisitions(&pool, scores.clone(), &BTreeSet::new(), 2, false, |_, _| panic!("disabled"));
    assert_eq!(off, vec![a.clone(), b.clone()]);
    assert_eq!(log.checks, 0);
    let (on, log) = select_acquisitions(&pool, scores.clone(), &BTreeSet::new(), 2, true, |_, _| true);
    assert_eq!(on, vec![a.clone(), c]);
    assert_eq!(log.screened, 1);
    let protected = BTreeSet::from([b.clone()]);
    let (kept, log) = select_acquisitions(&pool, scores.clone(), &protected, 2, true, |_, _| panic!("protected"));
    assert_eq!(kept, off);
    assert_eq!(log.screened, 0);
    let (wide, log) = select_acquisitions(&pool, scores.clone(), &BTreeSet::new(), 2, true, |_, _| false);
    assert_eq!(wide, off);
    assert_eq!(log.checks, 1);
    let (full, log) = select_acquisitions(&pool, scores, &BTreeSet::new(), 4, true, |_, _| panic!("no spare candidate"));
    assert_eq!(full.len(), 4);
    assert_eq!(log.screened, 0);
    let pool: Vec<Cfg> = (1..=7).map(|i| vec![("cpu.a".into(), i.to_string())]).collect();
    let (bounded, log) = select_acquisitions(&pool, vec![7., 6., 5., 4., 3., 2., 1.], &BTreeSet::new(), 3, true, |_, _| true);
    assert_eq!(bounded.len(), 3);
    assert_eq!(log.screened, 2);
}

#[test]
fn dependency_control_repeats_only_strong_singleton_effects() {
    let meta = Meta { src: calib::PowerSrc::Rapl, cx: "test".into(), sd: std::array::from_fn(|_| BTreeMap::new()) };
    let cfg = vec![("test.knob".into(), "1".into())];
    let reference = || run(vec![], &[(Metric::CpuSingle, 100.0), (Metric::IdleW, 10.0)]);
    let candidate = || run(cfg.clone(), &[(Metric::CpuSingle, 140.0), (Metric::IdleW, 7.0)]);
    let mut runs = vec![reference(), candidate(), reference(), candidate(), reference()];
    let c = dependency_candidate(&runs[..3], &meta, |_| true).unwrap();
    assert_eq!(c.effects.len(), 2);
    assert_eq!(c.cfg, cfg);
    let r = dependency_result(&c, &runs, 2, Some(3), Some(4), &meta);
    assert_eq!(r["state"], "compared");
    assert!(r["metrics"].as_array().unwrap().iter().all(|m| m["state"] == "reproduced"));
    runs[3].s.remove(&Metric::IdleW);
    runs[3].s.insert(Metric::CpuSingle, 90.0);
    let r = dependency_result(&c, &runs, 2, Some(3), Some(4), &meta);
    assert!(r["metrics"].as_array().unwrap().iter().any(|m| m["state"] == "missing" && m["current_log"].is_null()));
    assert!(r["metrics"].as_array().unwrap().iter().any(|m| m["state"] == "changed"));
    runs[4].s.insert(Metric::CpuSingle, 150.0);
    assert_eq!(dependency_result(&c, &runs, 2, Some(3), Some(4), &meta)["state"], "reference_shift");
    assert_eq!(dependency_result(&c, &runs, 2, Some(3), None, &meta)["state"], "incomplete");
    runs[1].full = false;
    assert!(dependency_candidate(&runs[..3], &meta, |_| true).is_none());
    runs[1].full = true;
    runs[1].w = 0.5;
    assert!(dependency_candidate(&runs[..3], &meta, |_| true).is_none());
    runs[1].w = 1.0;
    assert!(dependency_candidate(&runs[..3], &meta, |_| false).is_none());
}

#[test]
fn dependency_control_has_bounded_coverage_slots() {
    for batch in 0..8 { assert_eq!(dependency_due(true, false, 0, batch, true), batch % 2 == 1); }
    assert!(!dependency_due(false, false, 0, 1, true));
    assert!(!dependency_due(true, true, 0, 1, true));
    assert!(!dependency_due(true, false, DEPENDENCY_LIMIT, 1, true));
    assert!(!dependency_due(true, false, 0, 1, false));
}

#[test]
fn one_epp_for_both_dies_waits_for_a_governor_that_leaves_it_free() {
    let g = |a: &str, b: &str| [Some(a.to_owned()), Some(b.to_owned())];
    assert_eq!(dies_epp_blocked(g("powersave", "powersave"), Some("disabled".into())), None);
    assert_eq!(dies_epp_blocked(g("powersave", "powersave"), None), None);
    assert!(dies_epp_blocked(g("powersave", "performance"), None).unwrap().contains("pins EPP"));
    assert!(dies_epp_blocked(g("powersave", "powersave"), Some("enabled".into())).unwrap().contains("dynamic EPP"));
    assert_eq!(calib::override_values(EPP_DIES_KEY, "balance_performance", 0).unwrap(), ["performance", "64", "balance_power", "power"]);
    assert_eq!(calib::group_of(EPP_DIES_KEY, "CPU"), "cpu");
}

/// The probes' slice request is not a file the journal restores: every run starts from the reference
/// (no request) again, and only a run that tries the knob sets it.
#[test]
fn a_tried_slice_does_not_outlive_its_run() {
    let mut j = Journal::default();
    apply(&mut j, centurion_helpers::autotune::SLICE_KEY, "2000", 0, 0).unwrap();
    assert_eq!(bench::PROBE_SLICE_US.load(Ordering::SeqCst), 2000);
    assert!(j.entries.is_empty(), "nothing system-wide is written for it");
    reset_probe_state();
    assert_eq!(bench::PROBE_SLICE_US.load(Ordering::SeqCst), 0);
}

/// A drive that wakes in 8 ms instead of 0.1 ms is noticed (half a frame), not eighty times worse.
#[test]
fn a_drive_wake_up_is_judged_against_a_frame() {
    let dev = |cfg: Cfg, wake: f64| run(cfg, &[(Metric::IdleW, 8.0), (Metric::DevWakeUs, wake)]);
    let mut runs: Vec<Run> = (0..4).map(|_| dev(Vec::new(), 8000.0)).collect();
    runs.push(dev(vec![("pm.nvme_latency_us".into(), "0".into())], 100.0));
    runs.push(dev(vec![("pm.nvme_latency_us".into(), "10000".into())], 7900.0));
    let rows = compute_rows(&runs, Phase::Dev, 1, "", 6, &meta());
    assert!((rows[4].y[0] - 0.386).abs() < 0.005, "ln(24.67 / 16.77): {}", rows[4].y[0]);
    assert!(rows[5].y[0].abs() < 0.01, "0.1 ms is nothing: {}", rows[5].y[0]);
}

#[test]
fn the_device_search_weighs_wake_ups_like_the_decision() {
    let w = Weights { latency: 1.2, storage: 0.8, power: 0.58, ..Weights::for_goal(Goal::Gaming) };
    let got = phase_weights(w, Phase::Dev);
    assert!((got[0] - 0.96).abs() < 1e-12 && got[1] == 0.0 && got[2] == 0.58 && got[3] == 0.0, "{got:?}");
}

#[test]
fn only_a_session_with_the_nvme_limit_pays_for_the_wake_up_reads() {
    let item = |k: &str| { let (phase, benches) = calib::phases_for(k, "Devices")[0]; Item { key: k.into(), phase, benches, reference: "1".into(), values: vec!["0".into()], secs: 1.0 } };
    let (nvme, usb) = (item("pm.nvme_latency_us"), item("pm.usb_runtime"));
    let with = est_secs(Phase::Dev, union_benches(Phase::Dev, &[&usb, &nvme]), 1.0);
    let without = est_secs(Phase::Dev, union_benches(Phase::Dev, &[&usb]), 1.0);
    assert!((without - 13.5).abs() < 1e-9 && with >= without + 5.0, "{without} {with}");
}

/// Blocks of an A/B probe: power save on in the 2nd and 3rd of every four.
fn wifi_blocks(on_ms: f64, off_ms: f64, lost_every: usize) -> Vec<(bool, Vec<Option<f64>>)> {
    (0..12).map(|b| {
        let on = b % 4 == 1 || b % 4 == 2;
        let ms = if on { on_ms } else { off_ms };
        (on, (0..25).map(|i| (lost_every == 0 || i % lost_every != 0).then(|| ms * (1.0 + ((i * 7 + b * 3) % 10) as f64 * 0.02))).collect())
    }).collect()
}

#[test]
fn a_wifi_probe_reports_only_a_difference_it_can_tell() {
    let clear = wifi_effect(&wifi_blocks(100.0, 2.0, 0)).unwrap();
    assert!(clear.lat > 0.9, "{}", clear.lat);
    assert!(clear.on[0] > 100.0 && clear.on[1] > clear.on[0] && clear.off[1] < 3.0);
    assert_eq!(wifi_effect(&wifi_blocks(2.0, 2.0, 0)).unwrap().lat, 0.0);
    // One slow block out of six is not power save's doing.
    let mut one = wifi_blocks(2.0, 2.0, 0);
    one[1].1.iter_mut().for_each(|v| *v = Some(40.0));
    assert!(wifi_effect(&one).is_err_and(|e| e.contains("noisy")), "neither a delay nor its absence was shown");
    // The same way round, power save may even measure faster.
    assert!(wifi_effect(&wifi_blocks(2.0, 30.0, 0)).unwrap().lat < -0.5);
}

#[test]
fn a_wifi_probe_without_enough_answers_gives_no_result() {
    assert!(wifi_effect(&wifi_blocks(100.0, 2.0, 5)).is_err(), "a fifth lost");
    assert!(wifi_effect(&wifi_blocks(100.0, 2.0, 1)).is_err(), "no answer at all");
    assert!(wifi_effect(&wifi_blocks(100.0, 2.0, 0)[..6]).is_err(), "stopped half-way");
    assert!(wifi_effect(&wifi_blocks(100.0, 2.0, 24)).is_ok(), "a few lost replies are normal on radio");
}

#[test]
fn an_adapters_sleep_is_probed_only_where_its_driver_has_it() {
    let states = |k: &str, a: &str, live: &str| wifi_states(k, a, live).map(|(v, r)| (v.join(" "), r));
    assert_eq!(states(WIFI_PS, "mt7925e 14c3:7925", "1"), Ok(("0 1".into(), WifiRestart::No)));
    assert_eq!(states("net.rtw88_no_deep_sleep", "rtw_8822bu", "0"), Ok(("1 0".into(), WifiRestart::Interface)));
    assert_eq!(states("net.rtw89_no_sleep", "rtw89_8852be 10ec:b852", "0"), Ok(("1 0".into(), WifiRestart::Driver)));
    assert!(states("net.rtw89_no_sleep", "rtw89_8852bu", "0").is_err(), "no such sleep on USB");
    // The bit for direct links stays.
    for (live, want) in [("3", "3 2"), ("2", "3 2"), ("1", "1 0"), ("0", "1 0")] { assert_eq!(states("net.iwlwifi_uapsd", "iwlwifi 8086:2725", live), Ok((want.into(), WifiRestart::Interface))); }
    for k in calib::WIFI_KEYS { assert!(states(k, "mt7925e 14c3:7925", "0").is_err_and(|e| e.contains("does nothing")), "{k}"); }
    assert!(states("vm.swappiness", "iwlwifi 8086:2725", "0").is_err());
}

#[test]
fn drive_interrupts_are_measured_on_the_drive_that_is_read() {
    let two = ["nvme1n1".to_owned(), "nvme0n1".to_owned()];
    let ok = |disk: &str, drives: &[String]| calib::NVME_IRQ_KEYS.map(|k| nvme_irq_blocked(k, disk, drives).is_none());
    assert_eq!(ok("nvme1n1", &two), [true, true, false]);
    assert_eq!(ok("nvme0n1", &two), [true, false, true]);
    assert_eq!(ok("nvme0n1", &two[1..]), [true, false, false], "one drive: the same as all drives");
    assert_eq!(ok("sda", &two), [false; 3]);
    assert!(write_rank("irq.affinity") < write_rank("irq.nvme") && write_rank("irq.nvme") < write_rank("irq.nvme2"));
}

#[test]
fn a_signature_with_only_a_side_measurement_is_not_empty() {
    let mut c = Calibration::default();
    assert!(nothing_measured(&c));
    c.wifi = Some(json!({"lat": 0.0}));
    assert!(!nothing_measured(&c));
    let mut c = Calibration::default();
    c.coupling = Some(json!({"c": 1.0}));
    assert!(!nothing_measured(&c));
}

#[test]
fn the_nvme_limit_is_planned_on_battery_and_single_drives_stay_manual() {
    let only = Some(vec!["@dev".to_owned(), "pm.nvme1_latency_us".to_owned()]);
    let left_out = |battery: bool| plan(1, 1.0, 16 << 30, &only, "both", &Calibration::default(), "/", &Err("no disk".into()), battery, JOINT_MARGIN).1;
    let why = |v: &[(String, String)], k: &str| v.iter().find(|(x, _)| x == k).map(|(_, w)| w.clone()).unwrap_or_default();
    assert!(why(&left_out(false), "pm.nvme_latency_us").contains("on battery only"));
    assert!(!why(&left_out(true), "pm.nvme_latency_us").contains("manual"));
    for k in ["pm.nvme1_latency_us", "pm.nvme2_latency_us"] { assert!(why(&left_out(true), k).contains("manual"), "{k}"); }
}

/// On an X3D chip the frequency die's boost is measured, and the global row, which writes both dies, is not.
#[test]
fn only_the_frequency_dies_boost_is_measured() {
    let measured = |cache, freq| ["cpu.boost", "cpu.boost_ccd0", "cpu.boost_ccd1"].map(|k| boost_blocked(k, cache, freq).is_none());
    assert_eq!(measured(Some(0), Some(1)), [false, false, true]);
    assert_eq!(measured(Some(1), Some(0)), [false, true, false]);
    assert_eq!(measured(None, Some(1)), [true, false, false], "two equal dies: no roles");
    assert_eq!(measured(Some(0), Some(0)), [true, false, false]);
    assert_eq!(measured(None, None), [true, false, false], "one die, or no boost file per die");
    assert!(boost_blocked("cpu.epp_boost", Some(0), Some(1)).is_none());
}

#[test]
fn small_file_rows_need_the_volume_the_suite_writes_to() {
    let vol = |fs: &str| Some((fs.to_owned(), "nvme0n1p2".to_owned()));
    let why = |k: &str, v: Option<(String, String)>, dev: &str| file_row_blocked(k, v.as_ref(), &[PathBuf::from(format!("/sys/fs/f2fs/{dev}/readdir_ra"))], false).is_none();
    assert!(why("fs.ext4_inode_readahead", vol("ext4"), "") && !why("fs.ext4_inode_readahead", vol("f2fs"), "") && !why("fs.ext4_stream_req", None, ""));
    assert!(why("fs.f2fs_ram_thresh", vol("f2fs"), "nvme1n1p1") && !why("fs.f2fs_ram_thresh", vol("ext4"), "nvme0n1p2"));
    assert!(why("f2fs.fs1.readdir_ra", vol("f2fs"), "nvme0n1p2"));
    assert!(!why("f2fs.fs2.readdir_ra", vol("f2fs"), "nvme1n1p1"), "the other volume");
    assert!(file_row_blocked("fs.ext4_inode_readahead", vol("ext4").as_ref(), &[], true).is_some(), "no global cache drop, no cold listing");
}

#[test]
fn the_new_benchmarks_run_only_for_their_rows() {
    let item = |key: &str, group: &str| { let (phase, benches) = calib::phases_for(key, group)[0]; Item { key: key.into(), phase, benches, reference: "0".into(), values: vec!["1".into()], secs: 1.0 } };
    let khp = item("thp.khp_max_ptes_none", "Memory");
    let (rcu, cpu, file, disk) = (item("kernel.rcu_normal", "Scheduler"), item("cpu.boost", "CPU"), item("fs.ext4_stream_req", "Storage"), item("blk.scheduler", "Storage"));
    assert!(union_benches(Phase::Idle, &[&cpu, &rcu]).rcu && !union_benches(Phase::Idle, &[&cpu]).rcu);
    assert!(union_benches(Phase::Idle, &[&cpu, &khp]).collapse && !union_benches(Phase::Idle, &[&cpu, &rcu]).collapse);
    let gpu = item("irq.nvidia", "Scheduler");
    assert!(union_benches(Phase::Idle, &[&cpu, &gpu]).gpu && !union_benches(Phase::Idle, &[&cpu, &khp]).gpu);
    assert!((0.0..1.0).contains(&(est_secs(Phase::Idle, khp.benches, 1.0) - est_secs(Phase::Idle, Benches::default(), 1.0))));
    assert!(union_benches(Phase::Io, &[&disk, &file]).files && !union_benches(Phase::Io, &[&disk]).files);
    let extra = |ph, with: &[&Item], without: &[&Item]| est_secs(ph, union_benches(ph, with), 1.0) - est_secs(ph, union_benches(ph, without), 1.0);
    assert!((0.0..1.0).contains(&extra(Phase::Idle, &[&cpu, &rcu], &[&cpu])));
    assert!((0.0..2.0).contains(&extra(Phase::Io, &[&disk, &file], &[&disk])));
    let cfg = |k: &str| vec![(k.to_owned(), "1".to_owned())];
    assert!(measures(&cfg("kernel.rcu_normal"), calib::rcu_key) && !measures(&cfg("cpu.boost"), calib::rcu_key));
}

#[test]
fn values_that_depend_on_the_dies() {
    let die = |index, l3_kib| tune::Ccx { index, cpus: vec![index], l3_kib, max_khz: 5_450_000 };
    let (x3d, equal) = ([die(0, 98_304), die(1, 32_768)], [die(0, 32_768), die(1, 32_768)]);
    let v = |k: &str, live: &str, dies: &[tune::Ccx]| topology_values(k, live, dies, false, None).unwrap();
    assert_eq!(v("cpu.max_freq_ccd0", "5450000", &x3d), ["4400000"], "the cap of the Desktop rule");
    assert_eq!(v("cpu.max_freq_ccd1", "5450000", &x3d), ["3815000"]);
    assert!(v("cpu.max_freq_ccd1", "2500000", &x3d).is_empty() && v("cpu.max_freq_ccd1", "mixed", &x3d).is_empty());
    for k in ["wq.cpumask", "irq.affinity", "irq.nvidia", "irq.nvme", "irq.nvme2"] {
        assert_eq!(v(k, "all", &x3d), ["ccd1"]);
        assert_eq!(v(k, "ccd1", &x3d), ["all"]);
        assert!(v(k, "mixed", &x3d).is_empty() && v(k, "all", &equal).is_empty());
        assert_eq!(topology_values(k, "all", &[], true, None).unwrap(), ["ecore"]);
    }
    assert!(v("cpu.max_freq_ccd0", "5450000", &equal).is_empty(), "two equal dies: no roles");
    let u = |k: &str| topology_values(k, "0", &[], false, Some((800_000, 3_800_000))).unwrap();
    assert_eq!((u("cpu.uncore_max_khz"), u("cpu.uncore_min_khz")), (vec!["2000000".to_owned()], vec!["2000000".to_owned()]));
    assert!(topology_values("vm.swappiness", "60", &x3d, false, None).is_none());
}

/// With boost off a die's cap reads the base clock, and a governor takes its files along.
#[test]
fn a_run_writes_what_others_reset_first_and_refinements_last() {
    for (first, then) in [("cpu.max_freq_ccd1", "cpu.boost_ccd1"), ("cpu.wake_latency_us", "cpu.wake_latency_ccd1"), ("cpu.epp", "cpu.epp_pcore"),
                          ("cpu.ondemand_up_threshold", "cpu.governor"), ("cpu.conservative_freq_step", "cpu.governor"), ("blk.scheduler", "blk.nr_requests")] {
        assert!(write_rank(first) < write_rank(then), "{first} before {then}");
    }
    assert!(tune::nested("cpu.wake_latency_us", "cpu.wake_latency_ccd1") && tune::nested("cpu.wake_latency_ccd1", "cpu.wake_latency_us"));
    assert!(!tune::nested("cpu.max_freq_ccd1", "cpu.min_freq"));
}

/// `--only KEY` cannot bring back a setting the calibration must not write.
#[test]
fn strict_overcommit_is_listed_as_left_out_even_when_asked_for() {
    let only = Some(vec!["vm.overcommit_memory".to_owned()]);
    let (items, skipped) = plan(1, 1.0, 16 << 30, &only, "both", &Calibration::default(), "/", &Err("no disk".into()), false, JOINT_MARGIN);
    assert!(items.iter().all(|i| i.key != "vm.overcommit_memory"));
    assert!(skipped.iter().any(|(k, why)| k == "vm.overcommit_memory" && why.contains("refuse")), "{skipped:?}");
}

/// Per-core floors that differ have no single value a run could go back to as its reference.
#[test]
fn a_frequency_floor_that_is_no_single_setting_is_not_measured() {
    assert_eq!(floor_blocked("lowest_nonlinear"), None);
    assert_eq!(floor_blocked("cpuinfo_min"), None);
    assert!(floor_blocked("mixed").is_some());
    assert!(floor_blocked("1100000 kHz").is_some());
}

#[test]
fn numeric_options_are_parsed_or_refused() {
    let a = |s: &str| -> Vec<String> { s.split(' ').map(str::to_owned).collect() };
    assert_eq!(num_opt::<f64>(&a("--budget 30"), "--budget"), Ok(Some(30.0)));
    assert_eq!(num_opt::<f64>(&a("--all"), "--budget"), Ok(None));
    for bad in ["--budget 30m", "--budget nan", "--budget -5", "--budget", "--budget --all",
                "--budget inf", "--budget infinity", "--budget +inf", "--budget 1e400"] {
        assert!(num_opt::<f64>(&a(bad), "--budget").is_err(), "{bad}");
    }
    assert_eq!(num_opt::<u64>(&a("--verify x --seed 7"), "--seed"), Ok(Some(7)));
    assert!(num_opt::<u64>(&a("--sessions two"), "--sessions").is_err());
    // Finite but too large to become seconds / bytes: refused, not saturated into "no limit".
    assert!(budget_secs(1e300).is_err() && budget_secs(15.0) == Ok(900.0));
    assert!(io_budget_bytes(1e300).is_err() && io_budget_bytes(2.0) == Ok(2 << 30));
}

#[test]
fn runs_thrown_away_in_a_row_end_the_phase() {
    let ctx = Ctx { exe: PathBuf::new(), dir: String::new(), disk: None, io_size: 0, scale: 1.0, battery: false, bat_period: None,
                    heat_secs: 0.0, cx: String::new(), heat: None, io_budget: 0, strict: false, own: None };
    let mut rn = Runner::new(&ctx, 0, 0);
    // A measured run in between starts the count again; a refused value (neither) leaves it alone.
    for _ in 0..BARREN_MAX - 1 { assert!(rn.tally(Phase::Io, false, true).is_ok()); }
    assert!(rn.tally(Phase::Io, false, false).is_ok());
    assert!(rn.tally(Phase::Io, true, false).is_ok());
    for _ in 0..BARREN_MAX - 1 { assert!(rn.tally(Phase::Io, false, true).is_ok()); }
    let e = rn.tally(Phase::Io, false, true).unwrap_err();
    assert!(e.starts_with("io phase") && rn.barren == 0, "{e}");
}
#[test]
fn a_storage_phase_that_cannot_be_measured_gives_its_time_away() {
    let item = |key: &str, phase| Item { key: key.into(), phase, benches: Benches::default(), reference: "0".into(), values: vec!["1".into()], secs: 1.0 };
    let (a, b, c) = (item("cpu.a", Phase::Idle), item("vm.b", Phase::Load), item("blk.c", Phase::Io));
    let v = || vec![(Phase::Idle, vec![&a], 300.0), (Phase::Load, vec![&b], 100.0), (Phase::Io, vec![&c], 200.0)];
    assert_eq!(limit_io(v(), f64::INFINITY).len(), 3);
    let w = limit_io(v(), 0.0);
    assert_eq!(w.iter().map(|e| (e.0, e.2)).collect::<Vec<_>>(), vec![(Phase::Idle, 450.0), (Phase::Load, 150.0)]);
    // --all: no budget to hand over.
    let inf = limit_io(vec![(Phase::Idle, vec![&a], f64::INFINITY), (Phase::Io, vec![&c], f64::INFINITY)], 0.0);
    assert!(inf.len() == 1 && inf[0].2.is_infinite());
}
#[test]
fn the_daily_write_limit_shortens_storage_and_the_others_get_its_time() {
    let gib = |g: f64| (g * (1u64 << 30) as f64) as u64;
    let run = io_run_bytes(IO_SIZE);
    assert_eq!([20.0, 8.0, 2.0, 1.0].map(|g| io_runs_within(0, gib(g), run)), [53, 21, 5, 2]);
    assert_eq!((io_runs_within(gib(7.9), gib(8.0), run), io_runs_within(gib(9.0), gib(8.0), run), io_runs_within(0, 1, 0)), (0, 0, 1));
    let item = |key: &str, phase| Item { key: key.into(), phase, benches: Benches { io: phase == Phase::Io, cpu: phase != Phase::Io, ..Default::default() },
                                         reference: "0".into(), values: vec!["1".into()], secs: 1.0 };
    let (a, b, c) = (item("cpu.a", Phase::Idle), item("vm.b", Phase::Load), item("blk.c", Phase::Io));
    let v = limit_io(vec![(Phase::Idle, vec![&a], 1200.0), (Phase::Load, vec![&b], 2400.0), (Phase::Io, vec![&c], 1000.0)], 100.0);
    assert_eq!(v.iter().map(|e| (e.0, e.2)).collect::<Vec<_>>(), vec![(Phase::Idle, 1500.0), (Phase::Load, 3000.0), (Phase::Io, 100.0)]);
    // Storage alone: it is only shortened, nobody else can use the time.
    let alone = limit_io(vec![(Phase::Io, vec![&c], 1000.0)], 100.0);
    assert!(alone.len() == 1 && alone[0].2 == 100.0 && after_io(&alone, 5000.0, 1.0).is_none());
    // What is left when the runs wrote more than expected goes to the largest other phase, if a small design fits.
    assert_eq!((after_io(&v, 5000.0, 1.0), after_io(&v, 5.0, 1.0), after_io(&v, f64::INFINITY, 1.0)), (Some(1), None, None));

    // The runner counts what earlier sessions wrote today and what its own runs really write.
    let ctx = Ctx { exe: PathBuf::new(), dir: String::new(), disk: None, io_size: IO_SIZE, scale: 1.0, battery: false, bat_period: None,
                    heat_secs: 0.0, cx: String::new(), heat: None, io_budget: gib(8.0), strict: false, own: None };
    let mut rn = Runner::new(&ctx, 0, 0);
    assert_eq!(rn.io_left(), 21);
    rn.io.reserve("a", today(), gib(2.0));
    assert_eq!(rn.io_left(), 16);
    rn.io_seen = (gib(3.0), 2);
    assert_eq!(rn.io_left(), 4);

    // A design run only starts while its closing reference fits, the reference while one run fits; neither is an error.
    let (mut cal, refs) = (Calibration::default(), BTreeMap::new());
    let mut d = Design { phase: Phase::Io, bs: Benches::default(), fast_scan: false, sess: 7, n_total: 12, kernel: "", refs: &refs, runs: Vec::new(), oom_left: 0,
                         t0: Instant::now(), secs: f64::INFINITY, spent: 0.0,
                         meta: Meta::new(&cal, calib::PowerSrc::Rapl, String::new()), strategy: "test", tries: 0, checked: false, soak0: 0.0, q0: QualityBase::of(&rn), seed: 0,
                         clock: Clock::default(), retune: Retune::default(), dependency: DependencyChecks::default(), local: LocalScreen::default(), saved: Default::default() };
    assert_eq!(d.left(&rn), 4);
    rn.io.reserve("b", today(), gib(4.0));
    assert_eq!(rn.io_left(), 1);
    d.exec(&mut cal, &mut rn, &vec![("blk.c".into(), "1".into())], false).unwrap();
    assert!(rn.io_limited && rn.runs == 0 && d.tries == 0);
    rn.io.reserve("c", today(), gib(2.0));
    d.exec(&mut cal, &mut rn, &Vec::new(), false).unwrap();
    assert!(rn.runs == 0 && d.runs.is_empty());
    for total in 0..12 { assert!(initial_design_count(total, 0.55, &[], &[]) <= total); }
}
#[test]
fn values_no_run_can_hold_do_not_keep_a_phase_in_the_base_stage() {
    let fs = vec![Factor { key: "vm.a".into(), reference: "0".into(), values: vec!["1".into(), "2".into()] },
                  Factor { key: "vm.b".into(), reference: "0".into(), values: vec!["1".into()] },
                  Factor { key: "vm.c".into(), reference: "0".into(), values: vec!["9".into()] }];
    let mut cal = Calibration::default();
    let kv = |k: &str, v: &str| (k.to_owned(), v.to_owned());
    // Every value but vm.a=2 and vm.c=9 in 6 runs, every measurable pair together.
    let rows: Vec<Row> = (0..6).map(|i| Row { phase: Phase::Idle, sess: 1, pos: 0.5, t: 1000 + i, kernel: String::new(), cfg: vec![kv("vm.a", "1"), kv("vm.b", "1")],
                                             y: [0.0, f64::NAN, f64::NAN, f64::NAN], w: 1.0, bv: calib::BENCH_VERSION, ..Default::default() }).collect();
    cal.put_session(Phase::Idle, 1, rows);
    let p = progress(&cal, Phase::Idle, &fs);
    assert!(p.main_min == 0.0 && p.stage() == Stage::Base);
    // vm.a=2 caused an OOM kill (never designed again), vm.c=9 is refused by the kernel.
    cal.add_unsafe_set(vec![kv("vm.a", "2")]);
    cal.note_quality(json!({"sess": 1, "phase": "idle", "refused_values": [["vm.c", "9"]]}));
    let p = progress(&cal, Phase::Idle, &fs);
    assert_eq!(p.main_min, 6.0);
    assert!(p.pairs2 >= 0.9 && p.stage() > Stage::Base, "{:?}", p.stage());
    // A combination that is unsafe only together forbids neither of its values.
    let mut cal2 = Calibration::default();
    cal2.add_unsafe_set(vec![kv("vm.a", "1"), kv("vm.b", "1")]);
    assert_eq!(progress(&cal2, Phase::Idle, &fs).stage(), Stage::Base);
    // The refusal is read from the phase's newest session only: a kernel that takes the value again clears it.
    cal.note_quality(json!({"sess": 2, "phase": "idle", "refused_values": []}));
    assert_eq!(progress(&cal, Phase::Idle, &fs).stage(), Stage::Base);
}
/// AT-12: many disturbed runs of an old kernel are not a finished measurement on the new one.
#[test]
fn weak_rows_of_an_old_kernel_leave_the_new_kernel_its_first_session() {
    let fs = vec![Factor { key: "vm.a".into(), reference: "0".into(), values: vec!["1".into()] },
                  Factor { key: "vm.b".into(), reference: "0".into(), values: vec!["1".into()] }];
    let kv = |k: &str, v: &str| (k.to_owned(), v.to_owned());
    let rows = |sess: u64, n: u64, kernel: &str, w: f64| -> Vec<Row> { (0..n).map(|i| Row { phase: Phase::Idle, sess, pos: 0.5, t: sess * 1000 + i, kernel: kernel.into(),
        cfg: vec![kv("vm.a", "1"), kv("vm.b", "1")], y: [0.0, f64::NAN, f64::NAN, f64::NAN], w, bv: calib::BENCH_VERSION, ..Default::default() }).collect() };
    let mut cal = Calibration::default();
    cal.kernel = "7.4.1-x".into();
    cal.put_session(Phase::Idle, 1, rows(1, 100, "7.3.9-x", 0.2));
    // These runs were CPU-bound by other processes. An unexplained 0.2 on AC means a legacy display penalty.
    for r in &cal.rows {
        cal.row_why.insert((r.sess, r.t), BTreeMap::from([("busy".into(), r.w)]));
    }
    let p = progress(&cal, Phase::Idle, &fs);
    assert!(p.runs == 100 && p.stage() == Stage::Base, "{}", p.line());
    assert!((cal.coverage("vm.a", Phase::Idle) - 100.0 * 0.2 * calib::OTHER_KERNEL).abs() < 1e-9);
    // Full runs of the old kernel shorten the base stage, they do not replace it ...
    cal.put_session(Phase::Idle, 2, rows(2, 50, "7.3.9-x", 1.0));
    assert_eq!(progress(&cal, Phase::Idle, &fs).stage(), Stage::Base);
    // ... one run of each value on the new kernel ends it, and a patch release is the same kernel.
    cal.put_session(Phase::Idle, 3, rows(3, 1, "7.4.0-x", 1.0));
    assert!(progress(&cal, Phase::Idle, &fs).stage() > Stage::Base);
    // The design: a dose needs one full run's worth on this kernel.
    let cfg = |v: f64| vec![(vec![kv("vm.a", "1"), kv("vm.b", "1")], v); 20];
    assert_eq!(initial_design_count(40, 0.55, &fs, &cfg(0.02)), 22);
    assert!(initial_design_count(40, 0.55, &fs, &cfg(1.0)) < 22);
}
/// The display costs a run on AC nothing; a panel that goes off or on starts a segment with a reference of its own.
#[test]
fn the_display_starts_a_segment_and_weakens_nothing_on_ac() {
    let ctx = |battery| Ctx { exe: PathBuf::new(), dir: String::new(), disk: None, io_size: 0, scale: 1.0, battery, bat_period: None,
                              heat_secs: 0.0, cx: String::new(), heat: None, io_budget: 0, strict: false, own: None };
    let disp = |b: &str, p: &str| bench::DisplayState { backlight: vec![("nvidia_0".into(), b.into())], power: vec![("card1-eDP-1".into(), p.into())] };
    let (ac, bat) = (ctx(false), ctx(true));
    let mut rn = Runner::new(&ac, 0, 0);
    assert_eq!((rn.note_display(&disp("80", "On"), true), rn.note_display(&disp("10", "On"), false), rn.segment, rn.need_ref), (1.0, 1.0, 0, false));
    // Off before a candidate: a new segment that still wants its reference; off before a reference: it has it.
    assert_eq!((rn.note_display(&disp("10", "Off"), false), rn.segment, rn.need_ref), (1.0, 1, true));
    assert_eq!((rn.note_display(&disp("10", "Off"), false), rn.segment), (1.0, 1));
    assert_eq!((rn.note_display(&disp("80", "On"), true), rn.segment, rn.need_ref), (1.0, 2, false));
    // On battery the whole machine is read: another brightness still counts less, a panel off is a segment as on AC.
    let mut rn = Runner::new(&bat, 0, 0);
    assert_eq!((rn.note_display(&disp("80", "On"), true), rn.note_display(&disp("10", "On"), false), rn.segment), (1.0, 0.2, 0));
    assert_eq!((rn.note_display(&disp("10", "Off"), true), rn.note_display(&disp("10", "Off"), false), rn.segment), (1.0, 1.0, 1));

    // The segment reaches the signature with its rows.
    let mut rn = Runner::new(&ac, 0, 0);
    rn.seg = [(103, 1), (104, 1)].into();
    let mut cal = Calibration::default();
    rn.keep_segments(&mut cal, &[Row { sess: 7, t: 102, ..Default::default() }, Row { sess: 7, t: 103, ..Default::default() }]);
    assert_eq!(cal.row_seg, BTreeMap::from([((7, 103), 1)]));
}

/// AT-11: the causes of a run's weight are kept apart and reach the row they belong to.
#[test]
fn a_weakened_run_keeps_its_causes() {
    let mut why = Causes::default();
    let w = why.take("irq", 0.5) * why.take("display", 0.2) * why.take("busy", 1.0);
    assert!((w - 0.1).abs() < 1e-12 && why.line() == "display x0.2, irq x0.5", "{}", why.line());
    let ctx = Ctx { exe: PathBuf::new(), dir: String::new(), disk: None, io_size: 0, scale: 1.0, battery: false, bat_period: None,
                    heat_secs: 0.0, cx: String::new(), heat: None, io_budget: 0, strict: false, own: None };
    let mut rn = Runner::new(&ctx, 0, 0);
    // Three small causes together are a weak run, not a lost one.
    let causes = |v: &[(&str, f64)]| { let mut c = Causes::default(); for (k, w) in v { c.take(k, *w); } c.invalid() };
    assert_eq!([causes(&[("irq", 0.5), ("disk", 0.5), ("network", 0.5)]), causes(&[("busy", 0.21), ("slc-cache", 0.3)]), causes(&[("busy", 0.19)]), causes(&[("forced-idle", 0.1)])],
               [false, false, true, true]);
    rn.why.insert(103, why.0);
    let refs = BTreeMap::new();
    let mut d = Design { phase: Phase::Idle, bs: Benches::default(), fast_scan: false, sess: 7, n_total: 12, kernel: "", refs: &refs, runs: Vec::new(), oom_left: 0,
                         t0: Instant::now(), secs: 60.0, spent: 0.0, meta: meta(), strategy: "lean", tries: 6, checked: true, soak0: 0.0, q0: QualityBase::default(),
                         seed: 0, clock: Clock::default(), retune: Retune::default(), dependency: DependencyChecks::default(), local: LocalScreen::default(), saved: Default::default() };
    for i in 0..6 { d.runs.push(Run { order: i, t: 100 + i as u64, w: if i >= 3 { 0.2 } else { 1.0 }, ..run(Vec::new(), &[(Metric::WakeP99Us, 100.0)]) }); }
    let mut cal = Calibration::default();
    d.commit(&mut cal, &rn);
    for r in &mut cal.rows { r.src = calib::PowerSrc::Battery; } // on AC the display weakens no run
    let back = Calibration::from_json(&serde_json::from_str(&cal.to_json().to_string()).unwrap());
    assert_eq!(back.row_why, cal.row_why);
    // Rows without a kept cause say so.
    assert_eq!(back.weight_causes(Phase::Idle), vec![("unknown".to_owned(), 2, 0.2), ("display".to_owned(), 1, 0.2), ("irq".to_owned(), 1, 0.5)]);
    assert!(back.evidence_lines()[0].contains("1 display (x0.20), 1 irq (x0.50)"), "{:?}", back.evidence_lines());
    // A row that left the log takes its causes with it.
    let mut v = cal.to_json();
    v["rows"] = json!([]);
    assert!(Calibration::from_json(&v).row_why.is_empty());
}

/// A phase that ends on an error (Ctrl-C, input during a boot calibration, the charger pulled, the
/// ballast braked, the write budget) keeps the runs it measured since its last commit.
#[test]
fn a_phase_that_ends_early_keeps_its_runs() {
    let ctx = Ctx { exe: PathBuf::new(), dir: String::new(), disk: None, io_size: 0, scale: 1.0, battery: false, bat_period: None,
                    heat_secs: 0.0, cx: String::new(), heat: None, io_budget: 0, strict: false, own: None };
    let mut rn = Runner::new(&ctx, 0, 0);
    // The power source is gone for good: the next run ends the phase before it touches anything.
    (rn.ac0, rn.power_lost) = (Some(true), true);
    let refs = BTreeMap::new();
    let mut d = Design { phase: Phase::Idle, bs: Benches::default(), fast_scan: false, sess: 7, n_total: 12, kernel: "", refs: &refs, runs: Vec::new(), oom_left: 0,
                         t0: Instant::now(), secs: 60.0, spent: 0.0, meta: meta(), strategy: "lean", tries: 0, checked: true, soak0: 0.0, q0: QualityBase::default(),
                         seed: 0, clock: Clock::default(), retune: Retune::default(), dependency: DependencyChecks::default(), local: LocalScreen::default(), saved: Default::default() };
    let mut cal = Calibration::default();
    // Too few runs to make rows: nothing to keep, and no empty session record either.
    d.runs.push(run(Vec::new(), &[(Metric::WakeP99Us, 100.0)]));
    assert!(d.exec(&mut cal, &mut rn, &Vec::new(), false).is_err());
    assert!(cal.rows.is_empty() && cal.quality.is_empty());
    for i in 1..6 { d.runs.push(Run { order: i, ..run(if i % 3 == 0 { Vec::new() } else { vec![("vm.a".into(), "1".into())] }, &[(Metric::WakeP99Us, 100.0 + i as f64)]) }); }
    assert!(d.exec(&mut cal, &mut rn, &Vec::new(), false).is_err());
    assert_eq!(cal.rows.iter().filter(|r| r.sess == 7 && r.phase == Phase::Idle).count(), 6, "the measured runs are in the signature");
    assert_eq!(cal.quality.len(), 1);
}

/// A crash costs at most the runs since the last multiple of `SAVE_EVERY`, also in the first scan.
#[test]
fn runs_are_saved_every_six() {
    let ctx = Ctx { exe: PathBuf::new(), dir: String::new(), disk: None, io_size: 0, scale: 1.0, battery: false, bat_period: None,
                    heat_secs: 0.0, cx: String::new(), heat: None, io_budget: 0, strict: false, own: None };
    let rn = Runner::new(&ctx, 0, 0);
    let refs = BTreeMap::new();
    let mut d = Design { phase: Phase::Idle, bs: Benches::default(), fast_scan: false, sess: 7, n_total: 60, kernel: "", refs: &refs, runs: Vec::new(), oom_left: 0,
                         t0: Instant::now(), secs: 60.0, spent: 0.0, meta: meta(), strategy: "lean", tries: 0, checked: true, soak0: 0.0, q0: QualityBase::default(),
                         seed: 0, clock: Clock::default(), retune: Retune::default(), dependency: DependencyChecks::default(), local: LocalScreen::default(), saved: Default::default() };
    let mut cal = Calibration::default();
    for i in 0..15 {
        d.runs.push(Run { order: i, t: 100 + i as u64, ..run(if i % 6 == 0 { Vec::new() } else { vec![("vm.a".into(), "1".into())] }, &[(Metric::WakeP99Us, 100.0 + i as f64)]) });
        d.save_often(&mut cal, &rn);
        assert_eq!(cal.rows.len(), (i + 1) / SAVE_EVERY * SAVE_EVERY);
    }
    // Another commit starts the count again, and a session keeps one record however often it is saved.
    d.commit(&mut cal, &rn);
    assert_eq!((cal.rows.len(), d.saved.get(), cal.quality.len()), (15, 15, 1));
}

#[test]
fn a_suspend_asks_for_a_reference() {
    let ctx = Ctx { exe: PathBuf::new(), dir: String::new(), disk: None, io_size: 0, scale: 1.0, battery: false, bat_period: None,
                    heat_secs: 0.0, cx: String::new(), heat: None, io_budget: 0, strict: false, own: None };
    let mut rn = Runner::new(&ctx, 0, 0);
    let t = suspended_s();
    assert!((t - rn.asleep).abs() < 0.1 && t > -0.1, "{t}");
    rn.last_hot = Some(Instant::now());
    assert!(!rn.slept(t + 0.01) && !rn.need_ref && rn.last_hot.is_some());
    assert!(rn.slept(t + 60.0) && rn.need_ref && rn.last_hot.is_none());
    assert!(!rn.slept(t + 60.0), "one sleep counts once");
}

#[test]
fn the_sleep_lock_ends_with_its_holder() {
    assert!(Awake::hold_with(&[&["no-such-inhibitor"], &["false"]], "sleep").is_none());
    let a = Awake::hold_with(&[&["no-such-inhibitor"], &["sh", "-c", "exec cat"]], "sleep").expect("the second tool holds it");
    let pid = a.0.id();
    assert!(PathBuf::from(format!("/proc/{pid}")).exists());
    drop(a);
    assert!(!PathBuf::from(format!("/proc/{pid}")).exists());
}

/// A phase's quality record counts that phase's events: the Runner lives for the whole session,
/// and the second phase's record carried the first one's thrown-away runs, refusals, power waits
/// and outside activity.
#[test]
fn quality_record_counts_its_own_phase() {
    let ctx = Ctx { exe: PathBuf::new(), dir: String::new(), disk: None, io_size: 0, scale: 1.0, battery: false, bat_period: None,
                    heat_secs: 0.0, cx: String::new(), heat: None, io_budget: 0, strict: false, own: None };
    let mut rn = Runner::new(&ctx, 0, 0);
    // The first phase: 5 runs thrown away, one value refused, one power wait, 3 runs with an IRQ storm.
    (rn.dropped, rn.power_waits) = (5, 1);
    rn.unwritable.push(("vm.a".into(), "9".into()));
    rn.parasites.insert("irq", 3);
    let refs = BTreeMap::new();
    let d = Design { phase: Phase::Load, bs: Benches::default(), fast_scan: false, sess: 8, n_total: 12, kernel: "", refs: &refs, runs: Vec::new(), oom_left: 0,
                     t0: Instant::now(), secs: 60.0, spent: 0.0, meta: meta(), strategy: "lean", tries: 0, checked: true, soak0: 0.0, q0: QualityBase::of(&rn),
                     seed: 0, clock: Clock::default(), retune: Retune::default(), dependency: DependencyChecks::default(), local: LocalScreen::default(), saved: Default::default() };
    // The second phase: 2 thrown away, one more refusal, one IRQ storm, one disk one.
    rn.dropped += 2;
    rn.unwritable.push(("vm.b".into(), "1".into()));
    *rn.parasites.get_mut("irq").unwrap() += 1;
    rn.parasites.insert("disk", 1);
    let q = session_quality(&[], &d, &rn);
    assert_eq!((q["dropped"].as_u64(), q["refused"].as_u64(), q["power_waits"].as_u64()), (Some(2), Some(1), Some(0)), "{q}");
    assert_eq!(q["parasites"], json!({"irq": 1, "disk": 1}));
    // What the kernel refuses is the kernel's state, not the phase's: the session's list stays whole
    // (progressive sessions read it to leave those values out of their designs).
    assert_eq!(q["refused_values"], json!([["vm.a", "9"], ["vm.b", "1"]]));
}

#[test]
fn fast_scan_full_probes_follow_decision_picks() {
    for attempt in 1..=6 {
        assert!(full_design_probe(false, false, false, attempt));
        assert!(full_design_probe(true, true, false, attempt));
        assert!(full_design_probe(true, false, true, attempt));
        assert_eq!(full_design_probe(true, false, false, attempt), attempt % 3 == 0);
    }
    // Thermal ordering may move an uncertain hot candidate after a cool coverage probe.
    let hot = vec![("ctx.heat".into(), "hot".into()), ("vm.a".into(), "1".into())];
    let cool = vec![("vm.b".into(), "1".into())];
    let decision_picks = [hot.clone()];
    let ordered = cool_first(vec![hot, cool]);
    assert!(!full_design_probe(true, false, decision_picks.contains(&ordered[0]), 1));
    assert!(full_design_probe(true, false, decision_picks.contains(&ordered[1]), 2));
}

#[test]
fn fast_probe_keeps_unmeasured_objectives_missing() {
    // Reference probes are always full. A short candidate can inform the
    // power model but must not invent latency, throughput or memory evidence.
    let s = |watts: f64| -> Sample { [(Metric::IdleW, watts), (Metric::WakeP99Us, 100.0)].into_iter().collect() };
    let mut v: Vec<Run> = (0..3).map(|i| Run { cfg: Vec::new(), s: s(10.0), order: i, t: i as u64,
        w: 1.0, temp: None, budget: None, full: true }).collect();
    v.push(Run { cfg: vec![("cpu.k".into(), "1".into())], s: s(9.0), order: 3,
        t: 3, w: 1.0, temp: None, budget: None, full: false });
    let rows = compute_rows(&v, Phase::Idle, 1, "kernel", 4, &meta());
    assert_eq!(rows.len(), 4);
    assert!(rows[3].y[0].is_nan() && rows[3].y[1].is_nan() && rows[3].y[3].is_nan(), "{:?}", rows[3].y);
    assert!(rows[3].y[2].is_finite(), "power still measured: {:?}", rows[3].y);
    assert!(rows[0].y[0].is_finite(), "full reference remains a latency observation");
}

#[test]
fn missing_probe_does_not_change_the_goal_being_compared() {
    let sample = [(Metric::FrameP99Us, 10.0), (Metric::WakeP99Us, 20.0), (Metric::IdleW, 2.0)];
    let mut runs: Vec<_> = (0..8).map(|i| {
        let cfg = if matches!(i, 1 | 2 | 4 | 7) { vec![("cpu.k".into(), "1".into())] } else { vec![] };
        run(cfg, &sample)
    }).collect();
    runs[1].s.remove(&Metric::WakeP99Us);
    let rows = compute_rows(&runs, Phase::Idle, 1, "", runs.len(), &meta());
    assert!(rows[1].y[0].is_nan() && rows[1].y[2].is_finite());
    let phases = [(Phase::Idle, rows, (0..8).map(|i| (i / 4, i % 4)).collect())];
    let weights = Weights::for_goal(Goal::Gaming);
    let gains = |w| block_diffs(joint_utility(&vruns(&phases, w)).into_iter());
    assert_eq!(gains(weights).len(), 1);
    assert_eq!(gains(Weights { latency: 0.0, ..weights }).len(), 2);
}

#[test]
fn saved_weights_can_reverse_verification_of_the_same_tradeoff() {
    let rows = (0..4).map(|i| {
        let mut row = Row::default();
        if i == 1 || i == 2 {
            row.cfg = vec![("cpu.k".into(), "1".into())];
            row.y = [0.1, 0.0, -0.1, 0.0];
        } else { row.y = [0.0; 4]; }
        row
    }).collect();
    let phases = [(Phase::Idle, rows, (0..4).map(|i| (0, i)).collect())];
    let gain = |w| block_diffs(joint_utility(&vruns(&phases, w)).into_iter())[0];
    let w = Weights::for_goal(Goal::Gaming);
    assert!(gain(w) > 0.0);
    assert!(gain(w.with_overrides(&json!({"power": 2.0}))) < 0.0);
}

#[test]
fn strict_abba_verdict_rejects_skips_small_samples_and_ambiguity() {
    let skip = vec!["cpu.ccd_park".to_string()];
    assert!(verification_passes(3, &[], 0.002, 0));
    assert!(!verification_passes(2, &[], 0.02, 0));
    assert!(!verification_passes(3, &skip, 0.02, 0));
    assert!(!verification_passes(3, &[], 0.0, 0));
    assert!(!verification_passes(4, &[], f64::NAN, 0));
    // An OOM kill under the preset is a failure however good its complete blocks look.
    assert!(!verification_passes(6, &[], 0.05, 1));
}

#[test]
fn noisy_metrics_weigh_less_inside_their_objective() {
    // Reference runs: wake tail scatters +-30 %, frame tail +-2 %.
    let refs: Vec<Run> = [1.0, 1.3, 0.75, 1.25, 0.8, 1.0].iter().zip([1.0, 1.02, 0.98, 1.01, 0.99, 1.0])
        .map(|(a, b)| run(vec![], &[(Metric::WakeP99Us, 100.0 * a), (Metric::FrameP99Us, 500.0 * b)])).collect();
    let r: Vec<&Run> = refs.iter().collect();
    let w = metric_weights(&r, &[Metric::WakeP99Us, Metric::FrameP99Us], &BTreeMap::new());
    // Two metrics, one far noisier: the shrinkage settles at 3:1 (1.5 / 0.5 of the equal share).
    assert!(w[&Metric::FrameP99Us] > 1.45 && w[&Metric::WakeP99Us] < 0.55, "{w:?}");
    let partial = metric_weights(&r, &[Metric::WakeP99Us, Metric::FrameP99Us, Metric::FrameMedUs], &BTreeMap::new());
    assert_eq!(partial[&Metric::FrameMedUs], 1.0);
    assert_eq!(partial[&Metric::WakeP99Us], w[&Metric::WakeP99Us]);
    assert_eq!(partial[&Metric::FrameP99Us], w[&Metric::FrameP99Us]);
    // Too few references: equal weights.
    let w2 = metric_weights(&r[..3], &[Metric::WakeP99Us, Metric::FrameP99Us], &BTreeMap::new());
    assert_eq!(w2[&Metric::WakeP99Us], 1.0);
    // A run 10 % better on the steady metric only now shows clearly more than half of it.
    let mut runs = refs;
    runs.push(run(vec![("k".into(), "1".into())], &[(Metric::WakeP99Us, 100.0), (Metric::FrameP99Us, 450.0)]));
    let rows = compute_rows(&runs, Phase::Idle, 1, "", 10, &meta());
    let y = rows.last().unwrap().y[0];
    assert!(y > 0.07, "{y}");
}
#[test]
fn an_effect_on_one_metric_is_not_diluted_by_the_others() {
    // Eight latency metrics, a knob that makes the game's frame tail 10 % better and touches nothing else.
    let lat = [Metric::WakeP99Us, Metric::FrameP99Us, Metric::FrameMedUs, Metric::PingPongP99Us, Metric::GameTailMs,
               Metric::BusyFrameP99Us, Metric::FaultP99Us, Metric::FaultHugeP99Us];
    let base = |game: f64| -> Vec<(Metric, f64)> { lat.iter().map(|m| (*m, if *m == Metric::GameTailMs { game } else { 100.0 })).collect() };
    let mut runs: Vec<Run> = (0..3).map(|_| run(vec![], &base(10.0))).collect();
    runs.push(run(vec![("k".into(), "1".into())], &base(9.0)));
    let y = compute_rows(&runs, Phase::Idle, 1, "", 10, &meta()).last().unwrap().y[0];
    // The plain mean gave ln(1/0.9) / 8 = 1.3 %: under every margin. Summed over the metrics and halved: 5.3 %.
    assert!((y - (1.0f64 / 0.9).ln() / 2.0).abs() < 1e-9, "{y}");
    // The same knob measured in a session without the memory probes (6 metrics) lands on the same scale.
    let few = |game: f64| -> Vec<(Metric, f64)> { base(game).into_iter().filter(|(m, _)| !matches!(m, Metric::FaultP99Us | Metric::FaultHugeP99Us)).collect() };
    let mut runs: Vec<Run> = (0..3).map(|_| run(vec![], &few(10.0))).collect();
    runs.push(run(vec![("k".into(), "1".into())], &few(9.0)));
    let y2 = compute_rows(&runs, Phase::Idle, 1, "", 10, &meta()).last().unwrap().y[0];
    assert!((y - y2).abs() < 1e-9, "{y} vs {y2}");
}
#[test]
fn a_change_of_every_metric_weighs_power_against_latency_by_scenarios() {
    // The idle suite; a clock-like change makes every latency/throughput metric 3 % better and costs 8 % power.
    let lat = [Metric::WakeP99Us, Metric::PingPongP99Us, Metric::FrameP99Us, Metric::FrameMedUs, Metric::GameTailMs, Metric::GameJitterUs,
               Metric::CacheTailMs, Metric::BusyFrameP99Us, Metric::BurstJobTailMs, Metric::FaultP99Us, Metric::FaultHugeP99Us];
    let thr = [Metric::GameFrameMs, Metric::CacheFrameMs, Metric::CpuSingle, Metric::CpuMulti, Metric::JobsPerSec, Metric::AllocMs,
               Metric::MemBwGbs, Metric::ThpPct, Metric::TlbRandNs, Metric::TlbHugeNs, Metric::ShmRandNs];
    let pwr = [Metric::IdleW, Metric::GameW, Metric::CpuEff];
    let s = |perf: f64, power: f64| -> Vec<(Metric, f64)> {
        let at = |m: Metric, f: f64| (m, 100.0 * if m.higher_better() { 1.0 / f } else { f });
        lat.iter().chain(&thr).map(|m| at(*m, perf)).chain(pwr.iter().map(|m| at(*m, power))).collect()
    };
    let mut runs: Vec<Run> = (0..3).map(|_| run(vec![], &s(1.0, 1.0))).collect();
    runs.push(run(vec![("cpu.epp".into(), "performance".into())], &s(0.97, 1.08)));
    let y = compute_rows(&runs, Phase::Idle, 1, "", 10, &meta()).last().unwrap().y;
    let (dp, dw) = ((1.0f64 / 0.97).ln(), 1.08f64.ln());
    // Four scenarios each for latency and throughput, two for power (idle, loaded): x2, x2, x1.
    assert!((y[0] - 2.0 * dp).abs() < 1e-9 && (y[1] - 2.0 * dp).abs() < 1e-4 && (y[2] + dw).abs() < 1e-9, "{y:?}");  // THP coverage reads against its offset
    // The desktop goal (latency 0.7, throughput 0.3, power 0.7) no longer buys 3 % speed for 8 % power:
    // summed per metric (x5.5, x5.5, x1.5) it read +0.087, now under the margin.
    let u = 0.7 * y[0] + 0.3 * y[1] + 0.7 * y[2];
    assert!(u < MARGIN && 0.7 * 5.5 * dp + 0.3 * 5.5 * dp - 0.7 * 1.5 * dw > 0.08, "{u}");
    // Another probe of the same scenario adds nothing to a change that moves the whole scenario.
    let drop = |r: &Run| Run { cfg: r.cfg.clone(), s: r.s.iter().filter(|(m, _)| !matches!(m, Metric::FrameMedUs | Metric::GameJitterUs)).map(|(m, v)| (*m, *v)).collect(),
                               order: r.order, t: r.t, w: r.w, temp: r.temp, budget: r.budget, full: r.full };
    let fewer: Vec<Run> = runs.iter().map(drop).collect();
    let y2 = compute_rows(&fewer, Phase::Idle, 1, "", 10, &meta()).last().unwrap().y;
    assert!((0..3).all(|o| (y[o] - y2[o]).abs() < 1e-9) && y2[3].is_nan(), "{y:?} vs {y2:?}");
}
#[test]
fn a_short_session_weighs_its_metrics_by_the_machines_earlier_scatter() {
    // This machine's reference runs: the wake tail scatters 30 %, the frame tail 2 %.
    let prior: BTreeMap<Metric, f64> = [(Metric::WakeP99Us, 0.3), (Metric::FrameP99Us, 0.02)].into_iter().collect();
    let ms = [Metric::WakeP99Us, Metric::FrameP99Us];
    let three: Vec<Run> = (0..3).map(|_| run(vec![], &[(Metric::WakeP99Us, 100.0), (Metric::FrameP99Us, 500.0)])).collect();
    let r: Vec<&Run> = three.iter().collect();
    let w = metric_weights(&r, &ms, &prior);
    assert!(w[&Metric::FrameP99Us] > 1.45 && w[&Metric::WakeP99Us] < 0.55, "three references: the earlier scatter, not equal weights: {w:?}");
    // Six references of its own that say the opposite (frame tail 30 %, wake tail 1.5 %): pooled, neither takes over.
    let six: Vec<Run> = [1.0, 1.02, 0.98, 1.01, 0.99, 1.0].iter().zip([1.0, 1.3, 0.75, 1.25, 0.8, 1.0])
        .map(|(a, b)| run(vec![], &[(Metric::WakeP99Us, 100.0 * a), (Metric::FrameP99Us, 500.0 * b)])).collect();
    let w6 = metric_weights(&six.iter().collect::<Vec<_>>(), &ms, &prior);
    assert!((0.85..1.15).contains(&w6[&Metric::FrameP99Us]) && (0.85..1.15).contains(&w6[&Metric::WakeP99Us]), "{w6:?}");
    // No history anywhere: equal weights, as before.
    assert_eq!(metric_weights(&r, &ms, &BTreeMap::new())[&Metric::WakeP99Us], 1.0);
}

#[test]
fn depth_grows_with_budget_and_ladders_refine_doses() {
    let (l, d, m) = (Depth::pick(15.0, 30, None), Depth::pick(40.0, 30, None), Depth::pick(f64::INFINITY, 30, None));
    assert_eq!((l.name, d.name, m.name), ("lean", "deep", "max"));
    assert!(l.cap < d.cap && d.cap < m.cap && l.mix.crowd == 0.0 && m.mix.crowd > d.mix.crowd && m.mix.crowd_k.1 <= 30);
    assert_eq!(Depth::pick(15.0, 30, Some("max")).name, "max");
    assert!(selects("@thp", "thp", "Memory") && selects("@thp", "thp.defrag", "Memory") && !selects("@thp", "vm.swappiness", "Memory"));
    assert!(selects("@sched", "sched.nr_migrate", "Scheduler") && selects("vm.swappiness", "vm.swappiness", "Memory"));
    // vm.dirty: 1 (ref) with 0.25, 0.5, 2 measured, optimum 0.5 -> geometric midpoints 0.35 and 0.71.
    let mut fs = vec![Factor { key: "vm.dirty".into(), reference: "1".into(), values: vec!["0.25".into(), "0.5".into(), "2".into()] }];
    let opt: Cfg = vec![("vm.dirty".into(), "0.5".into())];
    let tries = ladder(&mut fs, &[(Goal::Gaming, opt, 0.1, 0.01)], &[], 4);
    assert_eq!(tries, vec![vec![("vm.dirty".to_string(), "0.35".to_string())], vec![("vm.dirty".to_string(), "0.71".to_string())]]);
    assert_eq!(fs[0].values.len(), 5);
    assert!(ladder(&mut fs, &[(Goal::Gaming, vec![("vm.dirty".into(), "0.5".into())], 0.1, 0.01)], &[], 4).len() <= 2, "no level twice");
}
#[test]
fn confirmation_uses_fresh_complete_contrasts() {
    let cfg = vec![("cpu.test".to_string(), "on".to_string())];
    let mut runs = Vec::new();
    for candidate in [true, false, true, false, true] {
        runs.push(run(if candidate { cfg.clone() } else { vec![] }, &[(Metric::FrameMedUs, 100.0)]));
    }
    let mut rows = compute_rows(&runs, Phase::Idle, 1, "", runs.len(), &meta());
    for (r, v) in rows.iter_mut().zip([99.0, 2.0, 5.0, 4.0, f64::NAN]) {
        r.y = [v, f64::NAN, f64::NAN, f64::NAN];
    }
    let side = |mean: f64, n: usize| Side { mean, n, worth: n as f64 };
    assert_eq!(confirmation_contrast(&rows[1..], &cfg, [1.0, 0.0, 0.0, 0.0]), Some((2.0, side(5.0, 1), side(3.0, 2))));
    assert_eq!(confirmation_contrast(&rows[1..], &cfg, [1.0, 1.0, 0.0, 0.0]), None);
    assert_eq!(confirmation_contrast(&rows[2..], &cfg, [1.0, 0.0, 0.0, 0.0]), None);
    assert_eq!(confirmation_cost(4, 2), 10);
    assert_eq!(confirmation_cost(4, 3), 15);
}
// ── 13 December handover, items 05-08 ──
fn urow(cfg: &Cfg, u: f64, w: f64) -> Row { Row { cfg: cfg.clone(), y: [u, f64::NAN, f64::NAN, f64::NAN], w, ..Default::default() } }
#[test]
fn h05_only_complete_like_for_like_checks_are_kept() {
    let c = vec![("cpu.test".to_string(), "on".to_string())];
    let none: Cfg = Vec::new();
    // Reference, two repeats, interior reference, reference: complete for 2 repeats.
    let held = vec![urow(&none, 0.0, 1.0), urow(&c, 0.1, 1.0), urow(&c, 0.1, 1.0), urow(&none, 0.0, 1.0)];
    assert!(confirmation_complete(&held, &c, 2, 2));
    // Interrupted after the second block / a run thrown away: the closing reference or a repeat is missing.
    assert!(!confirmation_complete(&held[..3], &c, 2, 2), "no closing reference");
    assert!(!confirmation_complete(&[held[0].clone(), held[1].clone(), held[3].clone()], &c, 2, 1), "a repeat thrown away");
    assert!(!confirmation_complete(&held, &c, 2, 1), "a repeat without the objective");
    // Verify: a skipped key, another reference or a change the model does not hold keep the history as it is.
    assert!(predcheck_eligible(true, true, &[], 3, 3));
    assert!(!predcheck_eligible(false, true, &[], 3, 3), "incomplete (interrupted, skipped key, context changed)");
    assert!(!predcheck_eligible(true, false, &[], 3, 3), "restore failed");
    assert!(!predcheck_eligible(true, true, &["cpu.epp".into()], 3, 3), "another reference");
    assert!(!predcheck_eligible(true, true, &[], 2, 3), "one change outside the model");
    // A complete, like-for-like but negative result is kept.
    let mut cal = Calibration::default();
    let before = cal.predcheck.len();
    if predcheck_eligible(true, true, &[], 1, 1) { cal.note_predcheck_in(1, "verify", "idle", "gaming", 0.05, 0.01, -0.04); }
    assert_eq!(cal.predcheck.len(), before + 1);
}
#[test]
fn h06_weighted_contrast_and_honest_worth() {
    let c = vec![("cpu.test".to_string(), "on".to_string())];
    let none: Cfg = Vec::new();
    let w1 = [1.0, 0.0, 0.0, 0.0];
    // Same side utilities 0 and 1 at weights 1 and 0.2: mean 1/6.
    let rows = vec![urow(&none, 0.0, 1.0), urow(&none, 0.0, 1.0), urow(&c, 0.0, 1.0), urow(&c, 1.0, 0.2)];
    let (m, cand, refs) = confirmation_contrast(&rows, &c, w1).unwrap();
    assert!((m - 1.0 / 6.0).abs() < 1e-12 && (cand.mean - 1.0 / 6.0).abs() < 1e-12 && refs.mean == 0.0);
    // Effective count (Σw)²/Σw² = 1.38, capped at Σw = 1.2.
    assert!((cand.worth - 1.2).abs() < 1e-12, "{}", cand.worth);
    // One low-quality candidate: effective count 1, but it is worth only its weight.
    let one = vec![urow(&none, 0.0, 1.0), urow(&none, 0.0, 1.0), urow(&c, 0.3, 0.2)];
    let (_, cand, _) = confirmation_contrast(&one, &c, w1).unwrap();
    assert!((cand.worth - 0.2).abs() < 1e-12, "a 20 % run is no clean run: {}", cand.worth);
    // All weights 1: the old plain means and counts.
    let clean = vec![urow(&none, 0.0, 1.0), urow(&c, 0.2, 1.0), urow(&c, 0.4, 1.0), urow(&none, 0.1, 1.0)];
    let (m, cand, refs) = confirmation_contrast(&clean, &c, w1).unwrap();
    assert!((m - 0.25).abs() < 1e-12);
    assert_eq!((cand.n, cand.worth, refs.n, refs.worth), (2, 2.0, 2, 2.0));
}
#[test]
fn h07_the_check_reads_the_trained_scale() {
    // Training: 10 full runs, the heap metric in 8 of them (80 %: in the vocabulary).
    let c = vec![("vm.a".to_string(), "1".to_string())];
    let mk = |cfg: Cfg, i: usize, alloc: bool| Run { cfg, s: { let mut s: Sample = [(Metric::FrameMedUs, 100.0), (Metric::CpuSingle, 100.0)].into_iter().collect(); if alloc { s.insert(Metric::AllocMs, 5.0); } s },
                                                order: i, t: i as u64, w: 1.0, temp: None, budget: None, full: true };
    let mut runs: Vec<Run> = (0..10).map(|i| mk(if i % 2 == 1 { c.clone() } else { Vec::new() }, i, i < 8)).collect();
    let scale = row_scale(&runs, Phase::Idle, &meta());
    assert!(scale.base.contains_key(&Metric::AllocMs));
    // The confirmation's runs lack it: recomputed over everything it would fall under the 80 % gate.
    for i in 10..14 { runs.push(mk(if i % 2 == 1 { c.clone() } else { Vec::new() }, i, false)); }
    assert!(!row_scale(&runs, Phase::Idle, &meta()).base.contains_key(&Metric::AllocMs), "the moving scale changed the objective");
    // On the frozen scale the confirmation's throughput objective is incomplete: no check, no surprise.
    let held = rows_on(&scale, &runs[10..], Phase::Idle, 1, "", 14, &meta());
    assert!(held.iter().all(|r| r.y[1].is_nan()), "{:?}", held.iter().map(|r| r.y).collect::<Vec<_>>());
    assert!(confirmation_contrast(&held, &c, [0.0, 1.0, 0.0, 0.0]).is_none());
    assert!(confirmation_contrast(&held, &c, [1.0, 0.0, 0.0, 0.0]).is_some(), "the latency objective is still checked");
}
#[test]
fn h09_no_run_starts_after_the_deadline() {
    // A fake clock: seconds left in the phase. Runs cost 10 s, the closing reference 8 s.
    for (left, run, reference) in [(0.0, false, false), (12.0, false, true), (18.0, true, true), (f64::INFINITY, true, true)] {
        assert_eq!(may_start(left, 10.0, 8.0, false), run, "design run with {left} s left");
        assert_eq!(may_start(left, 8.0, 8.0, true), reference, "reference with {left} s left");
    }
    assert!(!may_start(-3.0, 10.0, 8.0, true), "past the deadline nothing starts");
    // Costs by kind: hot runs carry their soak until measured; a measured kind wins over the hint.
    let mut c = Clock { hint: 10.0, heat_s: 30.0, ..Default::default() };
    assert_eq!((c.est(true, false), c.est(true, true), c.est(false, false)), (10.0, 40.0, 10.0));
    c.kinds[Clock::kind(false, false)] = (12.0, 2);
    c.kinds[Clock::kind(true, true)] = (90.0, 2);
    assert_eq!((c.est(false, false), c.est(true, true), c.est(false, true)), (6.0, 45.0, 45.0));
}
#[test]
fn deadline_applies_to_a_whole_phase_as_run_costs_become_known() {
    // The synthetic clock uses the same admission and cost-learning methods as Design::exec.
    let schedule = |budget: f64, hint: f64, runs: &[(f64, bool, bool)]| {
        let mut clock = Clock { hint, ..Default::default() };
        let (mut spent, mut started) = (0.0, Vec::new());
        for (i, &(cost, reference, full)) in runs.iter().enumerate() {
            if clock.fits(budget - spent, full, false, reference) {
                started.push(i);
                spent += cost;
                clock.record(full, false, cost);
            } else {
                clock.late += 1;
            }
        }
        (started, clock.late, (spent - budget).max(0.0))
    };
    let runs = [(8.0, true, true), (8.0, false, true), (8.0, false, true), (8.0, true, true)];
    assert_eq!(schedule(24.0, 4.0, &runs), (vec![0, 1, 3], 1, 0.0));
    assert_eq!(schedule(16.0, 8.0, &runs), (vec![0, 3], 2, 0.0));
    assert_eq!(schedule(f64::INFINITY, 4.0, &runs), (vec![0, 1, 2, 3], 0, 0.0));

    // One unexpectedly slow kind may exhaust the budget. No further run then starts.
    let unknown = [(8.0, true, true), (20.0, false, false), (8.0, true, true)];
    assert_eq!(schedule(24.0, 4.0, &unknown), (vec![0, 1], 1, 4.0));
    // A fast run that costs less than a full one opens up room for a second one and the reference.
    let fast = [(8.0, true, true), (3.0, false, false), (3.0, false, false), (8.0, true, true)];
    assert_eq!(schedule(24.0, 4.0, &fast), (vec![0, 1, 2, 3], 0, 0.0));
}

#[test]
fn h10_coverage_counts_only_rows_of_this_frame() {
    let row = |phase: Phase, bv: u8, y: [f64; 4]| Row { phase, bv, y, cx: "c".into(), cfg: vec![("vm.a".into(), "1".into())], ..Default::default() };
    let nan = f64::NAN;
    let mut cal = Calibration::default();
    // 100 IO rows of another cache protocol and 20 power-only idle rows.
    let other_io = if calib::bench_version(Phase::Io) == calib::IO_BENCH_VERSION { calib::IO_BENCH_VERSION + 1 } else { calib::IO_BENCH_VERSION };
    for _ in 0..100 { cal.rows.push(row(Phase::Io, other_io, [0.1, 0.1, nan, nan])); }
    for _ in 0..20 { cal.rows.push(row(Phase::Idle, calib::bench_version(Phase::Idle), [nan, nan, 0.1, nan])); }
    cal.rows.push(Row { field: true, ..row(Phase::Idle, calib::bench_version(Phase::Idle), [0.1, nan, nan, nan]) });
    assert_eq!(cal.rows.iter().filter(|r| covers(r, Phase::Io, "c", false)).count(), 0, "another IO protocol is no coverage");
    assert_eq!(cal.rows.iter().filter(|r| covers(r, Phase::Idle, "c", false)).count(), 0, "power-only and field rows are no latency coverage");
    let fs = vec![Factor { key: "vm.a".into(), reference: "0".into(), values: vec!["1".into()] }];
    let prior: Vec<(Cfg, f64)> = cal.rows.iter().filter(|r| covers(r, Phase::Io, "c", false)).map(|r| (r.cfg.clone(), r.w)).collect();
    assert_eq!(initial_design_count(40, 0.5, &fs, &prior), initial_design_count(40, 0.5, &fs, &[]), "the new protocol's first design keeps its size");
    assert!(covers(&row(Phase::Io, calib::bench_version(Phase::Io), [0.1, nan, nan, nan]), Phase::Io, "c", false));
    assert!(covers(&row(Phase::Idle, calib::bench_version(Phase::Idle), [0.1, nan, 0.1, nan]), Phase::Idle, "c", false));
    assert!(!covers(&row(Phase::Idle, calib::bench_version(Phase::Idle), [0.1, nan, 0.1, nan]), Phase::Idle, "other", false));
}
#[test]
fn h11_the_reserve_follows_the_distinct_optima() {
    assert_eq!(confirmation_cost(1, 1), 3, "reference - candidate - reference");
    let c = vec![("vm.a".to_string(), "1".to_string())];
    let same: Vec<(Goal, Cfg, f64, f64)> = Goal::ALL.into_iter().map(|g| (g, c.clone(), 0.1, 0.02)).collect();
    let u = unique_optima(&same);
    assert_eq!((u.len(), u[0].1.len()), (1, Goal::ALL.len()), "four goals on one configuration: one candidate");
    assert_eq!(confirmation_cost(u.len(), 2), 4);
    assert!(confirmation_cost(u.len(), 2) < confirmation_cost(Goal::ALL.len(), 2));
    let empty: Vec<(Goal, Cfg, f64, f64)> = vec![(Goal::Gaming, Vec::new(), 0.0, 0.0)];
    assert!(unique_optima(&empty).is_empty(), "the reference is no candidate");
}
#[test]
fn h12_paired_repeats_cancel_a_linear_drift() {
    let ord = confirm_order(3, 2, 0);
    assert_eq!(ord, vec![vec![0, 1, 2], vec![2, 1, 0]]);
    // Linear drift by position, equal true effect: every candidate's mean position is the same.
    let mean_pos = |i: usize, ord: &[Vec<usize>]| ord.iter().map(|o| o.iter().position(|&x| x == i).unwrap() as f64).sum::<f64>() / ord.len() as f64;
    for n in 1..6 { let o = confirm_order(n, 4, 9); let m0 = mean_pos(0, &o); assert!((0..n).all(|i| (mean_pos(i, &o) - m0).abs() < 1e-12), "{n}: {o:?}"); }
    // An unpaired last repeat starts at a seeded rotation; one repeat alone stays forward.
    assert_eq!(confirm_order(3, 3, 4)[2], vec![1, 2, 0]);
    assert_eq!(confirm_order(3, 1, 4), vec![vec![0, 1, 2]]);
}
#[test]
fn h13_an_explicit_seed_does_not_follow_the_clock() {
    let fs = vec![Factor { key: "vm.a".into(), reference: "0".into(), values: vec!["1".into(), "2".into()] },
                  Factor { key: "vm.b".into(), reference: "x".into(), values: vec!["y".into()] }];
    let cands = |sess: u64, explicit: bool, phase: Phase| model::design(&fs, 12, &mut Rng::new(design_seed(42, explicit, phase, sess)), &model::Mix::lean(), &[]);
    // Same seed, other dates: the same candidates.
    assert_eq!(cands(1_765_000_000, true, Phase::Idle), cands(1_766_000_123, true, Phase::Idle));
    assert_ne!(design_seed(42, true, Phase::Idle, 0), design_seed(42, true, Phase::Load, 0), "phases draw apart");
    // Consecutive sessions of one run (main offsets the seed by the session's place): other streams.
    assert_ne!(design_seed(42, true, Phase::Idle, 0), design_seed(42u64.wrapping_add(0x9E37), true, Phase::Idle, 0));
    // Unseeded sessions keep their variety.
    assert_ne!(design_seed(42, false, Phase::Idle, 1), design_seed(42, false, Phase::Idle, 2));
}
#[test]
fn h18_a_settled_search_is_not_repeated_on_the_same_rows() {
    let fs = vec![Factor { key: "vm.a".into(), reference: "0".into(), values: vec!["1".into()] },
                  Factor { key: "vm.b".into(), reference: "x".into(), values: vec!["y".into()] }];
    let mut rng = Rng::new(3);
    let design = model::design(&fs, 40, &mut rng, &model::Mix::lean(), &[]);
    let row = |i: usize, c: &Cfg, rng: &mut Rng| Row { phase: Phase::Idle, sess: 1, pos: i as f64 / 40.0, t: 100 + i as u64, cfg: c.clone(), w: 1.0, bv: calib::bench_version(Phase::Idle),
        y: [if c.iter().any(|(k, _)| k == "vm.a") { 0.05 } else { 0.0 } + rng.unit() * 0.01, f64::NAN, f64::NAN, f64::NAN], ..Default::default() };
    let rows: Vec<Row> = design.iter().enumerate().map(|(i, c)| row(i, c, &mut rng)).collect();
    let mut cal = Calibration::default();
    cal.put_session(Phase::Idle, 1, rows);
    for f in &fs { cal.refs.insert(f.key.clone(), f.reference.clone()); }
    let mut tune = Retune::default();
    for _ in 0..4 { tune.run(&mut cal, Phase::Idle, 1); }
    assert!(tune.fits <= 3 && tune.skipped >= 1, "fits {} skipped {}", tune.fits, tune.skipped);
    // New rows: searched again.
    let fits = tune.fits;
    let more: Vec<Row> = (0..4).map(|i| row(40 + i, &design[i], &mut rng)).collect();
    cal.put_session(Phase::Idle, 2, more);
    tune.run(&mut cal, Phase::Idle, 1);
    assert_eq!(tune.fits, fits + 1);
    let mut quality = json!({"checks": 2, "surprises": 1});
    tune.record_quality(&mut quality);
    assert_eq!(quality, json!({"checks": 2, "surprises": 1,
                               "retune_fits": fits + 1, "retune_skipped": 4 - fits}));
}

#[test]
fn h08_a_failed_global_cache_drop_ends_the_storage_run() {
    let e = cold_cache(false, || Err("Read-only file system (os error 30)".into())).unwrap_err();
    assert_eq!(e, PhaseError { why: Ended::CacheDrop, text: "the page cache could not be dropped (Read-only file system (os error 30)): the global cold-cache storage benchmark cannot run".into() });
    let mut called = false;
    assert!(cold_cache(true, || { called = true; Ok(()) }).is_ok());
    assert!(!called, "benchmark 8 never drops the global cache");
}

#[test]
fn cache_drop_error_settles_writes_before_restore_and_stops_only_storage() {
    let error = cold_cache(false, || Err("read-only".into())).unwrap_err();
    for (phase, probe_error, restore_fails, stops) in [
        (Phase::Io, error.clone(), false, true),
        (Phase::Io, error.clone(), true, false),
        (Phase::Io, error.text.as_str().into(), false, false), // the same words from elsewhere,
        (Phase::Idle, error, false, false),
    ] {
        let mut state = (calib::IoLedger::default(), Vec::new());
        state.0.reserve("run", 100, 500);
        let stopped = finish_probe(&mut state, phase, Some(&probe_error), |(ledger, events)| {
            assert!(ledger.settle("run", written_bytes(Some(1000), Some(1128), 500)));
            events.push("settled");
        }, |(ledger, events)| {
            assert_eq!(ledger.written(100), 128);
            events.push("restored");
            if restore_fails { Err("restore failed".into()) } else { Ok(()) }
        });
        assert_eq!(state.1, ["settled", "restored"]);
        if restore_fails {
            assert_eq!(stopped.unwrap_err().text, "restore failed");
        } else if stops {
            assert!(stopped.unwrap().unwrap().starts_with("storage phase stopped:"));
        } else {
            assert_eq!(stopped.unwrap(), None);
        }
    }
    assert_eq!(written_bytes(Some(1000), Some(12), 500), 500);
    assert_eq!(written_bytes(Some(1000), None, 500), 500);
}

#[test]
fn rounded_refinement_stays_between_measured_doses() {
    let key = "vm.dirty";
    let mut fs = vec![Factor { key: key.into(), reference: "0.501".into(), values: vec!["0.503".into()] }];
    let cfg = vec![(key.into(), "0.503".into())];
    assert!(ladder(&mut fs, &[(Goal::Gaming, cfg, 0.1, 0.01)], &[], 1).is_empty());
}

/// Confirmations that miss their predictions are kept per session; when more than 30 % of the
/// recent ones did, a progressive session past the coverage stages chases doubt (polish-doubt)
/// instead of the next stage or rotation; before coverage is done, nothing changes.
#[test]
fn surprises_send_progressive_sessions_after_doubt() {
    let mut cal = Calibration::default();
    assert_eq!(surprise_rate(&cal, Phase::Idle), None);
    for s in 1..=3u64 { cal.note_quality(json!({"sess": s, "phase": "idle", "bv": calib::bench_version(Phase::Idle), "runs": 40})); note_surprises(&mut cal, s, Phase::Idle, 2, if s == 3 { 2 } else { 0 }); }
    cal.note_quality(json!({"sess": 9, "phase": "load", "bv": calib::bench_version(Phase::Load), "runs": 40}));
    note_surprises(&mut cal, 9, Phase::Load, 4, 4);
    let r = surprise_rate(&cal, Phase::Idle).unwrap();
    assert!((r - 2.0 / 6.0).abs() < 1e-12, "{r}");
    assert_eq!(surprise_rate(&cal, Phase::Load), Some(1.0));
    let back = Calibration::from_json(&cal.to_json());
    assert_eq!(surprise_rate(&back, Phase::Idle), Some(r));
    assert_eq!(Depth::progressive(Stage::Crowd, 20, [0; 3], true).name, "lean/polish-doubt");
    assert_eq!(Depth::progressive(Stage::Polish, 20, [0, 1, 1], false).name, "lean/polish-doubt");
    assert_eq!(Depth::progressive(Stage::Polish, 20, [3, 0, 1], true).name, "lean/polish-doubt", "out of turn");
    assert_eq!(Depth::progressive(Stage::Polish, 20, [3, 0, 1], false).name, "lean/polish-crowd");
    assert_eq!(Depth::progressive(Stage::Base, 20, [0; 3], true).name, "lean/base", "coverage first");
}
#[test]
fn lean_sessions_progress_through_the_stages() {
    let mut fs: Vec<Factor> = (0..12).map(|i| Factor { key: format!("{}.k{i}", if i % 2 == 0 { "vm" } else { "cpu" }), reference: "0".into(), values: vec!["1".into()] }).collect();
    fs.push(Factor { key: "cpu.n2".into(), reference: "10".into(), values: vec!["5".into(), "20".into(), "40".into()] });
    fs.push(Factor { key: "vm.dirty".into(), reference: "1".into(), values: vec!["0.25".into(), "0.5".into(), "2".into()] });
    let mut cal = Calibration::default();
    let mut rng = Rng::new(3);
    let mut seen: Vec<Stage> = Vec::new();
    for sess in 1..=14u64 {
        let p = progress(&cal, Phase::Idle, &fs);
        let st = p.stage();
        assert!(seen.last().map_or(true, |l| *l <= st), "stages only move forward: {seen:?} then {st:?}");
        seen.push(st);
        let dp = Depth::progressive(st, fs.len(), p.polish, false);
        assert!(dp.explore && dp.cap == 240);
        let prior: Vec<Cfg> = cal.rows.iter().map(|r| r.cfg.clone()).collect();
        let mut cfgs = model::design(&fs, 40, &mut rng, &dp.mix, &prior);
        if dp.ladder > 0 { cfgs.extend(ladder(&mut fs.clone(), &[(Goal::Gaming, vec![("vm.dirty".into(), "0.5".into())], 0.1, 0.01)], &[], dp.ladder)); }
        let rows = cfgs.into_iter().map(|cfg| Row { phase: Phase::Idle, sess, pos: 0.5, t: sess * 1000, kernel: String::new(), cfg,
                                                      y: [0.0, f64::NAN, f64::NAN, f64::NAN], w: 1.0, bv: calib::BENCH_VERSION, ..Default::default() }).collect();
        cal.put_session(Phase::Idle, sess, rows);
        cal.note_strategy(Phase::Idle, dp.name);
    }
    eprintln!("stages: {seen:?}");
    for st in [Stage::Base, Stage::Pairs, Stage::Crowd, Stage::Refine, Stage::Polish] { assert!(seen.contains(&st) || st == Stage::Pairs, "{st:?} reached: {seen:?}"); }
    assert!(seen.iter().filter(|s| **s == Stage::Polish).count() >= 3, "then polish rotates: {seen:?}");
    let pol: Vec<&String> = cal.strategies_of(Phase::Idle).iter().filter(|s| s.starts_with("lean/polish")).collect();
    let kinds: std::collections::BTreeSet<&String> = pol.iter().copied().collect();
    assert!(kinds.len() == 3.min(pol.len()), "polish rotates its three strategies: {pol:?}");
}
