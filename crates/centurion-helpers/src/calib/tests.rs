#[test]
fn a_damaged_write_ledger_is_not_an_empty_one() {
    use super::*;
    let path = std::env::temp_dir().join(format!("centurion-ledger-{}", std::process::id()));
    let p = path.to_str().unwrap();
    assert_eq!(IoLedger::load(p), Ok(IoLedger::default()), "no file");
    std::fs::write(&path, "{not json").unwrap();
    assert!(IoLedger::load(p).is_err(), "written today");
    let old = std::time::SystemTime::now() - std::time::Duration::from_secs(3 * 86_400);
    std::fs::File::options().write(true).open(&path).unwrap().set_modified(old).unwrap();
    assert_eq!(IoLedger::load(p), Ok(IoLedger::default()), "from an earlier day");
    std::fs::remove_file(path).unwrap();
}

#[test]
fn a_verdict_from_data_holds_only_where_it_was_reached() {
    use super::*;
    let mut c = Calibration::default();
    c.parked.insert("vm.x".into(), json!({"by": "data", "margin": crate::autotune::JOINT_MARGIN, "bv": {}, "sources": ["rapl"], "reference": "60"}));
    let m = crate::autotune::JOINT_MARGIN;
    assert!(c.parked_here("vm.x", m, false, Some("60")));
    assert!(!c.parked_here("vm.x", m, true, Some("60")), "not measured on battery");
    assert!(!c.parked_here("vm.x", m, false, Some("10")), "another reference");
    c.parked.insert("vm.y".into(), json!({"by": "user"}));
    assert!(c.parked_here("vm.y", m, true, Some("1")));
}

#[test]
fn format_10_battery_power_scores_are_masked_when_read() {
    use super::*;
    let row = |phase: Phase, src: PowerSrc, y: [f64; 4]| Row { phase, sess: 1, pos: 0.5, t: 10, kernel: "7.2".into(), cfg: vec![("vm.a".into(), "1".into())], y, w: 1.0,
                                                           bv: BENCH_VERSION, src, cx: String::new(), tc: f64::NAN, budget: None, field: false };
    let mut c = Calibration { rows: vec![row(Phase::Idle, PowerSrc::Battery, [0.1, 0.2, 0.3, f64::NAN]), row(Phase::Idle, PowerSrc::Rapl, [0.1, 0.2, 0.3, f64::NAN]),
                  row(Phase::Load, PowerSrc::Battery, [f64::NAN, f64::NAN, 0.22, f64::NAN]), row(Phase::Load, PowerSrc::Rapl, [f64::NAN, f64::NAN, 0.22, f64::NAN]),
                  row(Phase::Dev, PowerSrc::Battery, [f64::NAN, f64::NAN, 0.05, f64::NAN]), row(Phase::Load, PowerSrc::Rapl, [0.1, 0.1, 0.22, 0.0])], ..Default::default() };
    c.hyp.insert("idle2b".into(), vec![0.0; 8]);
    let mut v = c.to_json();
    assert_eq!(v["version"], json!(SIGNATURE_VERSION));
    // Read back as written: nothing masked.
    let now = Calibration::from_json(&v);
    assert_eq!(now.rows.len(), 6);
    assert_eq!(now.masked_battery_power_rows, 0);
    assert!((now.rows[0].y[2] - 0.3).abs() < 1e-12);
    // The same file as format 10: the battery idle power score goes, the row's others stay; the
    // battery and fast-scan load rows (power only) go; DEV, AC and full rows are untouched.
    v["version"] = json!(10);
    for h in v["hyp"].as_object_mut().unwrap().values_mut() { *h = json!([0.1, 0.1, 0.1, 0.1, 0.1, 0.1, 0.1, 0.1]); }
    let old = Calibration::from_json(&v);
    assert_eq!(old.masked_battery_power_rows, 2);
    let mut migrated = Calibration::from_json(&old.to_json());
    assert_eq!(migrated.masked_battery_power_rows, 2, "an unrelated signature save preserves the warning");
    migrated.refresh_battery_power_warning(1);
    assert_eq!(migrated.masked_battery_power_rows, 2, "legacy or AC evidence cannot clear the warning");
    let mut candidate = row(Phase::Idle, PowerSrc::Battery, [0.0, 0.0, 0.1, f64::NAN]);
    candidate.sess = 2;
    migrated.rows.push(candidate.clone());
    migrated.refresh_battery_power_warning(2);
    assert_eq!(migrated.masked_battery_power_rows, 2, "a candidate alone cannot clear the warning");
    candidate.cfg.clear();
    migrated.rows.push(candidate);
    migrated.refresh_battery_power_warning(2);
    assert_eq!(migrated.masked_battery_power_rows, 0);
    assert_eq!(old.rows.len(), 4, "{:?}", old.rows.iter().map(|r| (r.phase, r.src, r.y)).collect::<Vec<_>>());
    assert!(old.rows[0].y[2].is_nan() && (old.rows[0].y[0] - 0.1).abs() < 1e-12);
    assert!((old.rows[1].y[2] - 0.3).abs() < 1e-12, "AC idle power stays");
    assert!(old.rows.iter().any(|r| r.phase == Phase::Dev && (r.y[2] - 0.05).abs() < 1e-12), "DEV stays");
    assert!(old.rows.iter().any(|r| r.phase == Phase::Load && (r.y[2] - 0.22).abs() < 1e-12 && r.y[0] == 0.1), "full load row stays");
    assert!(!old.hyp.contains_key("idle2b"), "the battery power model's kept scales go with its rows");
}
#[test]
fn io_reservations_survive_an_interrupted_session() {
    const MIB: u64 = 1 << 20;
    let (budget, est, day) = (1024 * MIB, 384 * MIB, 20_000);
    let mut l = IoLedger::default();
    // Two runs reserved and saved; the process dies before either settles.
    l.reserve("a", day, est);
    l.reserve("b", day, est);
    let l = IoLedger::from_json(&l.to_json());
    // The restart sees both: a third 384 MiB run would pass the 1 GiB budget.
    assert!(l.written(day) + est > budget);
    // Settled once only, with the measured bytes, on the day the run started.
    let mut l = l;
    assert!(l.settle("a", 300 * MIB));
    assert!(!l.settle("a", 300 * MIB));
    assert_eq!(l.written(day), 300 * MIB + est);
    // After midnight the new day starts from its own total; the open run stays on its day.
    assert_eq!(l.written(day + 1), 0);
    assert!(l.settle("b", 10 * MIB));
    assert_eq!((l.written(day), l.written(day + 1)), (310 * MIB, 0));
}
use super::*;
fn s(pairs: &[(Metric, f64)]) -> Sample { pairs.iter().copied().collect() }
fn m(lat: f64, thr: f64) -> Measured { Measured { lat: Some(lat), thr: Some(thr), pwr: None, mem: None, n: 1.0, ns: [1.0; 4] } }

/// Every EEVDF/scheduler feature bit in the table is either measured by the calibration or named in
/// EXCLUDED with a reason: a new bit cannot silently fall out of (or into) the plan.
#[test]
fn every_sched_feature_bit_is_measured_or_excluded() {
    use crate::tune::{Target, TUNABLES};
    let mut measured = 0;
    for t in TUNABLES.iter().filter(|t| matches!(t.target, Target::SchedFeature(_))) {
        assert!(t.key.starts_with("sched.feat_") && t.debugfs && t.group == "Scheduler", "{}", t.key);
        if !excluded(t.key) {
            assert!(!phases_for(t.key, t.group).is_empty(), "{} is neither measured nor excluded", t.key);
            measured += 1;
        }
    }
    // 12 bits were measured before; PICK_BUDDY, DELAY_ZERO, WA_IDLE, WA_WEIGHT, WA_BIAS, UTIL_EST, NI_RANDOM joined them,
    // then ATTACH_AGE_LOAD, NONTASK_CAPACITY, LB_MIN, NI_RATE, and PARANOID_AVG.
    assert_eq!(measured, 12 + 7 + 4 + 1);
    assert!(excluded("sched.feat_hrtick_dl"));
}

#[test]
fn fingerprint_ram_tolerance_has_no_signed_overflow() {
    let mk = |ram_mib| Fingerprint { product: "Legion".into(), cpu: "Ryzen".into(), ram_mib, bios: String::new() };
    assert!(mk(32768).matches(&mk(33000)));
    assert!(!mk(32768).matches(&mk(35000)));
    assert!(!mk(u64::MAX).matches(&mk(0)));
    assert!(mk(u64::MAX).matches(&mk(u64::MAX)));
    assert!(!mk(0).matches(&mk(u64::MAX)));
}

// What a pair of samples says per metric and per objective: the tests below check the scales of the metrics with it.
/// Median absolute deviation relative to the median (noise level, 0..).
fn rel_mad(v: &[f64]) -> f64 {
    let mut a = v.to_vec();
    let Some(m) = median(&mut a) else { return 0.0 };
    if m == 0.0 { return 0.0; }
    let mut d: Vec<f64> = v.iter().map(|x| (x - m).abs()).collect();
    median(&mut d).unwrap_or(0.0) / m.abs()
}

/// Relative change per metric (+ = better), None where unmeasured,
/// 0 where the difference is within the reference's noise.
fn metric_effects(refs: &[Sample], cands: &[Sample]) -> BTreeMap<Metric, f64> {
    let mut out = BTreeMap::new();
    for m in Metric::ALL {
        let r: Vec<f64> = refs.iter().filter_map(|s| s.get(&m).copied()).collect();
        let c: Vec<f64> = cands.iter().filter_map(|s| s.get(&m).copied()).collect();
        let (Some(mr), Some(mc)) = (median(&mut r.clone()), median(&mut c.clone())) else { continue };
        if mr <= 0.0 || !mr.is_finite() || !mc.is_finite() { continue; }
        // On the scale of `Metric::eps`, like the design's log-ratios.
        let scale = mr / (mr + m.eps());
        let raw = (mc / mr - 1.0) * scale;
        let delta = if m.higher_better() { raw } else { -raw };
        let noise = (2.0 * scale * rel_mad(&r).max(rel_mad(&c))).max(m.noise_floor());
        out.insert(m, if delta.abs() <= noise { 0.0 } else { delta.clamp(-1.0, 1.0) });
    }
    out
}

fn fold(effects: &BTreeMap<Metric, f64>) -> Measured {
    let mean = |o: Objective| {
        let mut fam: BTreeMap<&str, (f64, f64)> = BTreeMap::new();
        for (m, e) in effects.iter().filter(|(m, _)| m.objective() == o) { let a = fam.entry(m.family()).or_default(); a.0 += e; a.1 += 1.0; }
        (!fam.is_empty()).then(|| fam.values().map(|(s, n)| s / n).sum::<f64>() / fam.len() as f64 * objective_gain(fam.len()))
    };
    Measured { lat: mean(Objective::Lat), thr: mean(Objective::Thr), pwr: mean(Objective::Pwr), mem: mean(Objective::Mem), n: 1.0, ns: [1.0; 4] }
}

#[test]
fn effects_sign_noise_and_fold() {
    let refs = vec![s(&[(Metric::MemBwGbs, 50.0), (Metric::WakeP99Us, 100.0)]), s(&[(Metric::MemBwGbs, 51.0), (Metric::WakeP99Us, 102.0)]),
                    s(&[(Metric::MemBwGbs, 49.0), (Metric::WakeP99Us, 98.0)])];
    let cands = vec![s(&[(Metric::MemBwGbs, 60.0), (Metric::WakeP99Us, 101.0)]), s(&[(Metric::MemBwGbs, 61.0), (Metric::WakeP99Us, 99.0)]),
                     s(&[(Metric::MemBwGbs, 59.0), (Metric::WakeP99Us, 100.0)])];
    let e = metric_effects(&refs, &cands);
    assert!((e[&Metric::MemBwGbs] - 0.2).abs() < 1e-9);
    assert_eq!(e[&Metric::WakeP99Us], 0.0);
    let f = fold(&e);
    assert!((f.thr.unwrap() - 0.2).abs() < 1e-9 && f.lat == Some(0.0) && f.pwr.is_none());
    let e2 = metric_effects(&[s(&[(Metric::CpuEff, 10.0)])], &[s(&[(Metric::CpuEff, 12.0)])]);
    assert!((e2[&Metric::CpuEff] - 0.2).abs() < 1e-9, "work per joule: higher is better");
}

#[test]
fn a_barely_measured_phase_does_not_take_the_say_of_a_well_measured_one() {
    let (v, n) = blend_phases((0.2, 30.0), (-0.2, 0.5), 0.5);
    assert!(v.unwrap() > 0.09 && n > 1.0, "{v:?} {n}");
    // The same evidence in both: the plain blend. None in either: the plain blend, worth nothing.
    let (v, n) = blend_phases((0.2, 4.0), (-0.1, 4.0), 0.25);
    assert!((v.unwrap() - 0.125).abs() < 1e-12 && (n - 4.0).abs() < 1e-9);
    let (v, n) = blend_phases((0.2, 0.0), (-0.1, 0.0), 0.25);
    assert!((v.unwrap() - 0.125).abs() < 1e-12 && n == 0.0);
    // Evidence for a goal is that of the objectives it weighs.
    let m = Measured::of([None, Some(0.1), None, Some(0.0)], [9.0, 8.0, 7.0, 0.1]);
    assert_eq!((m.evidence([1.0, 1.0, 1.0, 0.0]), m.evidence([1.0, 1.0, 1.0, 1.0]), m.n), (8.0, 0.1, 0.1));
    assert_eq!(m.evidence([1.0, 0.0, 1.0, 0.0]), 0.0, "nothing measured that the goal weighs");
}

#[test]
fn signature_accumulates_weights_and_migrates() {
    let now = 400 * 86_400;
    let mut c = Calibration { kernel: "7.2.8".into(), now, ..Default::default() };
    c.add("k", "128", "1024", Phase::Idle, Some(m(0.0, 0.10)), ( false, now, "7.2.8"));
    c.add("k", "128", "1024", Phase::Idle, Some(m(0.0, 0.30)), ( false, now - HALF_LIFE_DAYS as u64 * 86_400, "7.2.1"));
    c.add("k", "128", "1024", Phase::Load, Some(m(-0.2, 0.0)), ( false, now, "7.2.8"));
    c.add("k", "128", "256", Phase::Idle, Some(m(0.0, 0.04)), ( false, now, "7.2.8"));
    c.add("k", "128", "4096", Phase::Load, None, ( true, now, "7.2.8"));
    // Newest weighs 1, the one a half-life old 0.5 -> (0.10 + 0.15) / 1.5.
    let i = c.get_phase("k", "128", "1024", Phase::Idle).unwrap();
    assert!((i.thr.unwrap() - 0.25 / 1.5).abs() < 1e-9 && (i.n - 1.5).abs() < 1e-9);
    // Another kernel counts `OTHER_KERNEL`.
    let mut c2 = c.clone();
    c2.kernel = "7.3.0".into();
    assert!((c2.get_phase("k", "128", "256", Phase::Idle).unwrap().n - OTHER_KERNEL).abs() < 1e-9);
    // Blend + rebase + unsafe + roundtrip.
    let b = c.get("k", "128", "1024", Blend { load: 0.6, io: 1.0 }).unwrap();
    // Mixed into any estimate, the blend gives what the phases give mixed in one by one, each by its
    // own evidence (idle 1.5 runs, load 1).
    for est in [0.0, 0.3, -1.0] {
        let mix = |n: f64, v: f64| (n * v + est) / (n + 1.0);
        assert!((mix(b.ns[0], b.lat.unwrap()) - (0.4 * mix(1.5, 0.0) + 0.6 * mix(1.0, -0.2))).abs() < 1e-9);
    }
    assert!((c.get_phase("k", "256", "1024", Phase::Idle).unwrap().thr.unwrap() - (0.25 / 1.5 - 0.04)).abs() < 1e-9);
    assert!(c.is_unsafe("k", "4096"));
    let mut back = Calibration::from_json(&c.to_json());
    back.kernel = c.kernel.clone(); back.now = now;
    assert_eq!(back.keys, c.keys);
    assert_eq!(c.coverage("k", Phase::Idle), 3.0);
    // Records beyond KEEP drop the oldest.
    for _ in 0..15 { c.add("k", "128", "256", Phase::Idle, Some(m(0.0, 0.0)), ( false, now, "7.2.8")); }
    assert_eq!(c.keys["k"][0].values["256"].idle.len(), KEEP);
    // Files of an older benchmark set load, but their idle/load records are not kept (the
    // old benchmarks were blind to most CPU and scheduler knobs); unsafe values stay unsafe.
    let v2 = json!({"version": 2, "keys": {"k": {"reference": "a", "values": {"b": {"idle": {"lat": 0.1}, "load": null, "unsafe": false},
                                                                                 "c": {"idle": null, "load": null, "unsafe": true}}}}});
    let c3 = Calibration::from_json(&v2);
    assert!(c3.migrated && c3.get_phase("k", "a", "b", Phase::Idle).is_none() && c3.is_unsafe("k", "c") && !c3.is_unsafe("k", "b"));
    // Version 5: idle/load rows go, IO rows are brought to the summed objective scale; the next write is format 6.
    let row = |ph: u64| json!({"ph": ph, "s": 1, "p": 0.5, "t": 1, "k": "7.2", "w": 1.0, "bv": 3, "c": [["blk.scheduler", "none"]], "y": [0.1, 0.1, 0.1, null]});
    let v5 = json!({"version": 5, "rows": [row(0), row(1), row(2)], "hyp": {"io0": [0.03, 0.03, 0.012, 0.004, 0.004, 0.01]},
                    "strategies": {"idle": ["lean/base"], "io": ["lean/base"]}});
    let c5 = Calibration::from_json(&v5);
    assert_eq!(c5.rows.len(), 1);
    assert!(c5.migrated && c5.rows[0].phase == Phase::Io && c5.rows[0].bv == BENCH_VERSION && c5.hyp.is_empty());
    // x (2, 1.5, 1) to the summed scale, then x (1/2, 2/3, 1) to the family scale (4 latency metrics in 2 families, 3 throughput in 2).
    assert!((c5.rows[0].y[0] - 0.1).abs() < 1e-12 && (c5.rows[0].y[1] - 0.1).abs() < 1e-12 && (c5.rows[0].y[2] - 0.1).abs() < 1e-12);
    assert!(c5.strategies_of(Phase::Idle).is_empty() && c5.strategies_of(Phase::Io).len() == 1);
    let again = Calibration::from_json(&c5.to_json());
    assert!(!again.migrated && again.rows.len() == 1 && again.rows[0].y[0] == c5.rows[0].y[0]);
    assert_eq!((objective_gain(1), objective_gain(2), objective_gain(8)), (1.0, 1.0, 4.0));
}

#[test]
fn curve_and_plan_values() {
    let pts = vec![(10, m(0.0, 0.0)), (40, m(0.2, 0.0)), (160, m(0.1, 0.0))];
    let c = curve(&pts);
    assert_eq!(c.len(), 2);
    let (mid, e) = c[0];
    assert!(mid > 10 && mid < 40 && e.lat.unwrap() > 0.0 && e.lat.unwrap() < 0.2 && (e.n - 0.5).abs() < 1e-9);
    use crate::tune::Kind;
    assert_eq!(generic_values(&Kind::Int { min: 0, max: 100 }, "40", &[]), vec!["20", "80"]);
    assert_eq!(generic_values(&Kind::Int { min: 0, max: 50 }, "40", &[]), vec!["20", "50"]);
    assert!(generic_values(&Kind::Int { min: 0, max: 50 }, "0", &[]).is_empty());
    assert_eq!(generic_values(&Kind::Bool, "1", &[]), vec!["0"]);
    assert_eq!(generic_values(&Kind::Choice, "b", &["a".into(), "b".into(), "c".into()]), vec!["a", "c"]);
    assert!(excluded("cpu.dynamic_epp") && !excluded("cpu.boost"));
    assert_eq!(override_values("vm.percpu_pagelist_high_fraction", "0", 0).unwrap(), vec!["8", "32", "128"]);
    assert_eq!(override_values("blk.max_sectors_kb", "1280", 0).unwrap(), vec!["320", "640"]);
    assert_eq!(phases_for("kernel.nmi_watchdog", "Scheduler"), vec![(Phase::Idle, Benches { idle: true, cpu: true, ..Default::default() })]);
    assert_eq!(phases_for("vm.percpu_pagelist_high_fraction", "Memory").len(), 2);
    assert_eq!(Metric::ALL.iter().filter(|m| m.objective() == Objective::Pwr).count(), 5);
    let mf = override_values("vm.min_free_kbytes", "67584", 32_000_000).unwrap();
    assert!(mf.iter().all(|x| x.parse::<u64>().unwrap() <= 320_000));
    assert!(EXCLUDED.iter().any(|(k, _)| *k == "kernel.watchdog"));
    assert_eq!(phases_for("vm.swappiness", "Memory").len(), 1);
    assert_eq!(phases_for("vm.dirty", "Memory"), vec![(Phase::Io, Benches { io: true, ..Default::default() })]);
    assert_eq!(phases_for("blk.read_ahead_kb", "Storage")[0].0, Phase::Io);
    assert!(phases_for("vm.dirty_writeback_centisecs", "Memory").iter().all(|p| p.0 == Phase::Load), "excluded from the plan, not an IO knob");
    assert_eq!(override_values("blk.read_ahead_kb", "128", 0).unwrap(), vec!["32", "64", "256", "512"]);
    assert_eq!(override_values("blk.nr_requests", "1023", 0).unwrap(), vec!["255", "511"]);
    assert!(override_values("blk.wbt_lat_usec", "2000", 0).unwrap().contains(&"0".to_string()));
    assert_eq!(phases_for("sched.preempt", "Scheduler").len(), 2);
}

/// Synthetic design log: `a` (dose ladder) helps a lot, `b` helps nothing; rows carry NaN for unmeasured objectives.
fn synthetic(c: &mut Calibration) {
    let mut rng = crate::model::Rng::new(5);
    let mut rows = Vec::new();
    for i in 0..60usize {
        let cfg: Cfg = match i % 6 { 0 => vec![], 1 => vec![("vm.a".into(), "16".into())], 2 => vec![("vm.a".into(), "64".into())],
                                       3 => vec![("vm.b".into(), "1".into())], 4 => vec![("vm.a".into(), "64".into()), ("vm.b".into(), "1".into())], _ => vec![("vm.a".into(), "16".into()), ("vm.b".into(), "1".into())] };
        let a = cfg.iter().find(|(k, _)| k == "vm.a").map_or(0.0, |(_, v)| if v == "64" { 0.10 } else { 0.05 });
        let noise = ((rng.unit() + rng.unit()) - 1.0) * 0.03;
        rows.push(Row { phase: Phase::Load, sess: 9, pos: i as f64 / 60.0, t: i as u64 * 5, kernel: String::new(), cfg, y: [a + noise, f64::NAN, f64::NAN, 0.0], w: 1.0, bv: BENCH_VERSION, ..Default::default() });
    }
    c.put_session(Phase::Load, 9, rows);
    c.refs.insert("vm.a".into(), "8".into());
    c.refs.insert("vm.b".into(), "0".into());
}

#[test]
fn imported_launches_roundtrip_by_stable_id() {
    let mut cal = Calibration::default();
    let record = |id: &str, med: f64| json!({"id": id, "game": "game", "start": 100, "med": med});
    cal.add_field_sessions(vec![record("a", 10.0), record("b", 11.0), record("a", 12.0)]);
    let mut saved = cal.to_json();
    saved["rows"] = json!([{"fd": true, "y": [1, 2]}]);
    let loaded = Calibration::from_json(&saved);
    assert_eq!(loaded.field_sessions, vec![record("b", 11.0), record("a", 12.0)]);
    assert!(loaded.rows.is_empty());
}

#[test]
fn rows_roundtrip_and_feed_standalone_effects() {
    let mut c = Calibration::default();
    synthetic(&mut c);
    c.add_unsafe_set(vec![("vm.a".into(), "64".into()), ("vm.b".into(), "1".into())]);
    c.note_strategy(Phase::Load, "lean/base");
    c.note_strategy(Phase::Load, "lean/crowd");
    let back = Calibration::from_json(&c.to_json());
    assert_eq!(back.strategies_of(Phase::Load), ["lean/base", "lean/crowd"]);
    assert!(back.strategies_of(Phase::Idle).is_empty());
    assert_eq!(back.rows.len(), 60);
    assert_eq!(back.rows[1].cfg, c.rows[1].cfg);
    assert!(back.rows[1].y[1].is_nan() && (back.rows[1].y[0] - c.rows[1].y[0]).abs() < 1e-12);
    assert_eq!(back.refs, c.refs);
    assert!(back.unsafe_cfg(&[("vm.a".into(), "64".into()), ("vm.b".into(), "1".into()), ("x".into(), "1".into())]) && !back.unsafe_cfg(&[("vm.a".into(), "64".into())]));
    // Stand-alone effects come from the joint model: the dose ladder is monotone, the inert knob ~0, the untouched objective absent.
    let e64 = back.get("vm.a", "8", "64", Blend { load: 1.0, io: 1.0 }).unwrap();
    let e16 = back.get("vm.a", "8", "16", Blend { load: 1.0, io: 1.0 }).unwrap();
    let eb = back.get("vm.b", "0", "1", Blend { load: 1.0, io: 1.0 }).unwrap();
    assert!(e64.lat.unwrap() > e16.lat.unwrap() && e16.lat.unwrap() > 0.02, "dose-response {e16:?} {e64:?}");
    assert!(e64.lat.unwrap() > 0.07 && eb.lat.unwrap().abs() < 0.03, "{e64:?} {eb:?}");
    assert!(e64.thr.is_none() && e64.n > 1.0);
    assert!(back.has_key("vm.a") && back.key_names().contains(&"vm.b".to_string()) && back.values("vm.a", "8").unwrap().1.len() == 2);
    assert!(back.get("vm.a", "999", "64", Blend { load: 1.0, io: 1.0 }).is_none(), "another reference: not comparable");
    // A changed reference invalidates the rows that used it.
    let mut c2 = back.clone();
    c2.forget_key("vm.a");
    assert!(c2.rows.iter().all(|r| !r.cfg.iter().any(|(k, _)| k == "vm.a")));
}

#[test]
fn io_phase_is_separate_and_scaled_by_storage_weight() {
    let mut c = Calibration::default();
    let mut rng = crate::model::Rng::new(9);
    let mut rows = Vec::new();
    for i in 0..40usize {
        let cfg: Cfg = match i % 4 { 0 => vec![], 1 | 2 => vec![("blk.read_ahead_kb".into(), "512".into())], _ => vec![("blk.nomerges".into(), "2".into())] };
        let ra = cfg.iter().any(|(k, _)| k == "blk.read_ahead_kb");
        let noise = ((rng.unit() + rng.unit()) - 1.0) * 0.02;
        rows.push(Row { phase: Phase::Io, sess: 3, pos: i as f64 / 40.0, t: i as u64, kernel: String::new(), cfg,
                        y: [0.0 + noise, if ra { 0.2 } else { 0.0 } + noise, 0.0, if ra { -0.1 } else { 0.0 }], w: 1.0, bv: BENCH_VERSION, ..Default::default() });
    }
    c.put_session(Phase::Io, 3, rows);
    c.refs.insert("blk.read_ahead_kb".into(), "128".into());
    c.refs.insert("blk.nomerges".into(), "0".into());
    // An old idle row that changed an I/O knob stays out of the idle model.
    c.rows.push(Row { phase: Phase::Idle, sess: 1, pos: 0.0, t: 0, kernel: String::new(), cfg: vec![("blk.nomerges".into(), "2".into())],
                      y: [0.5, 0.5, 0.5, 0.5], w: 1.0, bv: 2, ..Default::default() });
    assert!(c.phase_fit(Phase::Idle).is_none());
    let full = c.get("blk.read_ahead_kb", "128", "512", Blend { load: 0.5, io: 1.0 }).unwrap();
    let half = c.get("blk.read_ahead_kb", "128", "512", Blend { load: 0.5, io: 0.5 }).unwrap();
    assert!(full.thr.unwrap() > 0.12 && (half.thr.unwrap() - full.thr.unwrap() * 0.5).abs() < 1e-9, "{full:?} {half:?}");
    let j = c.joint([0.0, 1.0, 0.0, 0.0], Blend { load: 0.5, io: 0.5 }).unwrap();
    assert!(j.io.is_some() && j.idle.is_none());
    let (mu, _) = j.eval(&[("blk.read_ahead_kb".into(), "512".into())]);
    assert!((mu - half.thr.unwrap()).abs() < 0.03, "joint io term weighs like the per-knob effect: {mu}");
    assert!(c.joint([1.0; 4], Blend { load: 0.5, io: 0.0 }).is_none(), "storage weight 0: no IO model");
    let back = Calibration::from_json(&c.to_json());
    assert_eq!(back.rows.iter().filter(|r| r.phase == Phase::Io).count(), 40);
}

#[test]
fn calibration_fits_serve_autotune_for_a_day() {
    // A calibration's retune, later read by an autotune process: same input key while the day
    // after the phase's newest row lasts (whatever the clock said when each process started),
    // and the kept build is the same model as a fresh fit.
    let mut c = Calibration::default();
    synthetic(&mut c);
    c.now = 100; // the calibration process started before its rows were written
    c.retune(Phase::Load, 1);
    let pf = c.cache.0[pidx(Phase::Load)].borrow().clone().flatten().unwrap();
    let key = c.store_input(Phase::Load).unwrap().3;
    let entry = store_entry(&key, Phase::Load, &pf);
    let mut a = Calibration::from_json(&c.to_json());
    a.invalidate();
    a.now = 295 + 20 * 3600;
    assert_eq!(a.store_input(Phase::Load).unwrap().3, key, "same day: the calibration's input");
    a.fits.0.borrow_mut().on = true;
    a.fits.0.borrow_mut().file = Some(vec![entry]);
    let kept = a.phase_fit(Phase::Load).unwrap();
    assert_eq!(a.fits.0.borrow().log.get(&pidx(Phase::Load)).map(|x| x.0), Some(true), "taken from the store");
    let mut f = Calibration::from_json(&c.to_json());
    f.invalidate();
    f.now = a.now;
    let fresh = f.phase_fit(Phase::Load).unwrap();
    for o in 0..4 {
        assert_eq!(kept.fits[o].as_ref().map(|x| x.meta()), fresh.fits[o].as_ref().map(|x| x.meta()));
    }
    // Scales kept by another version of the model are searched for again, not used as they are.
    let mut older = c.to_json();
    assert!(!Calibration::from_json(&older).hyp.is_empty());
    older["hyp_model"] = json!(model::MODEL_VERSION - 1);
    assert!(Calibration::from_json(&older).hyp.is_empty());
    a.now = 295 + 30 * 3600;
    assert_ne!(a.store_input(Phase::Load).unwrap().3, key, "a day later the rows have aged");
}
/// Over the cap of 50 the largest (least restrictive) combinations go, oldest first among equals;
/// single values and freeze sets stay whatever their age. The cap used to drop the oldest set.
#[test]
fn the_unsafe_cap_keeps_single_values_and_freezes() {
    let mut c = Calibration::default();
    let kv = |k: String, v: &str| (k, v.to_string());
    c.add_unsafe_set(vec![kv("vm.single".into(), "1")]);
    c.add_freeze_set(vec![kv("pm.x".into(), "1"), kv("pm.y".into(), "2"), kv("pm.z".into(), "3"), kv("pm.w".into(), "4")]);
    for i in 0..60 { c.add_unsafe_set((0..2 + i % 3).map(|j| kv(format!("vm.k{i}_{j}"), "1")).collect()); }
    assert_eq!(c.unsafe_sets.len(), 50);
    assert!(c.unsafe_cfg(&[kv("vm.single".into(), "1")]), "the oldest set, a single value, stays");
    assert!(c.unsafe_sets.iter().any(|u| u.len() == 4), "the freeze set stays (and it is the largest)");
    // 62 sets: 12 go, all of them 4-value ones (20 such), the oldest first.
    assert_eq!(c.unsafe_sets.iter().filter(|u| u.len() == 4).count(), 1 + 20 - 12, "the largest went first");
    assert!(c.unsafe_sets.iter().filter(|u| u.len() == 2).count() == 20 && c.unsafe_sets.iter().filter(|u| u.len() == 3).count() == 20);
    assert!(!c.unsafe_cfg(&(0..4).map(|j| kv(format!("vm.k2_{j}"), "1")).collect::<Vec<_>>()), "the oldest 4-value set went");
    assert!(c.unsafe_cfg(&(0..4).map(|j| kv(format!("vm.k59_{j}"), "1")).collect::<Vec<_>>()), "the newest stays");
    // A freeze covered by a smaller set later keeps its pin through it; the pin survives a round trip.
    c.add_unsafe_set(vec![kv("pm.x".into(), "1")]);
    assert!(c.unsafe_pinned == vec![vec![kv("pm.x".into(), "1")]]);
    let back = Calibration::from_json(&c.to_json());
    assert_eq!((back.unsafe_sets.len(), back.unsafe_pinned.len()), (c.unsafe_sets.len(), 1));
}
/// The brake stopping a configuration once is noted; the same configuration (or one that contains
/// it / is contained by it) a second time makes the smaller one soft-unsafe; reference runs and
/// heat do not count; both lists round-trip.
#[test]
fn two_brakes_make_a_combination_soft_unsafe() {
    let kv = |k: &str, v: &str| (k.to_string(), v.to_string());
    let mut c = Calibration::default();
    assert_eq!(c.note_brake(&[kv("ctx.heat", "hot")]), None);
    assert_eq!(c.note_brake(&[kv("vm.a", "1"), kv("vm.b", "2"), kv("vm.c", "1")]), None);
    assert_eq!(c.note_brake(&[kv("vm.x", "1")]), None, "an unrelated run");
    let s = c.note_brake(&[kv("vm.b", "2"), kv("vm.a", "1"), kv("ctx.heat", "hot")]).expect("a and b were there both times");
    assert_eq!(s, vec![kv("vm.a", "1"), kv("vm.b", "2")]);
    assert!(c.soft_unsafe_cfg(&[kv("vm.a", "1"), kv("vm.b", "2"), kv("cpu.z", "0")]) && !c.soft_unsafe_cfg(&[kv("vm.a", "1")]));
    assert!(c.avoid_cfg(&[kv("vm.a", "1"), kv("vm.b", "2")]) && !c.unsafe_cfg(&[kv("vm.a", "1"), kv("vm.b", "2")]), "soft, not hard");
    assert_eq!(c.note_brake(&[kv("vm.a", "1"), kv("vm.b", "2")]), None, "already marked");
    let back = Calibration::from_json(&c.to_json());
    assert_eq!((back.brakes.len(), back.soft_unsafe), (4, c.soft_unsafe.clone()));
}
/// The screening's scales are kept per objective ("loadh0".."loadh3"); the single summed key of an
/// older signature only starts each objective's search, and such a build is keyed apart in the store.
#[test]
fn screening_scales_are_kept_per_objective() {
    let mut c = Calibration::default();
    synthetic(&mut c);
    c.hyp.insert("loadh".into(), Hyper::START.to_vec());
    let (init, passes, legacy) = c.screen_inits(Phase::Load, None);
    assert!(init.iter().all(|h| *h == Some(Hyper::START)) && passes == [1; 4] && legacy == [true; 4]);
    let k_legacy = c.store_input(Phase::Load).unwrap().3;
    c.retune(Phase::Load, 1);
    assert!(c.hyp.contains_key("loadh0") && c.hyp.contains_key("loadh3") && !c.hyp.contains_key("loadh1"), "objectives with rows: lat, mem");
    let (_, passes, legacy) = c.screen_inits(Phase::Load, None);
    assert_eq!((passes[0], legacy[0], passes[1], legacy[1]), (0, false, 1, true));
    let mut fresh = c.clone();
    fresh.hyp.remove("loadh");
    assert_ne!(fresh.store_input(Phase::Load).unwrap().3, k_legacy);
    let entry = store_entry("k", Phase::Load, &c.phase_fit(Phase::Load).unwrap());
    assert_eq!(entry["screen"].as_array().map(|a| a.len()), Some(4));
}
#[test]
fn joint_blends_phases_by_share() {
    let mut c = Calibration::default();
    synthetic(&mut c);
    let j = c.joint([1.0, 0.0, 0.0, 0.0], Blend { load: 0.5, io: 1.0 }).unwrap();
    assert!(j.idle.is_none() && j.load.is_some());
    let with_a = vec![("vm.a".to_string(), "64".to_string())];
    let (mu, var) = j.eval(&with_a);
    assert!(mu > 0.07 && var > 0.0 && var.sqrt() < 0.05, "{mu} {var}");
    assert!(!c.unsafe_cfg(&[]));
}

/// `save`'s body as it was made before `file_body`: Value trees of a trimmed clone.
fn file_body_by_clone(c: &Calibration) -> Result<Vec<u8>, String> {
    let mut body = serde_json::to_vec(&c.to_json()).unwrap();
    if body.len() as u64 > MAX_FILE * 3 / 4 {
        let mut c = c.clone();
        let mut cap = PHASE_ROWS;
        while body.len() as u64 > MAX_FILE * 3 / 4 && cap.iter().any(|x| *x > 50) {
            cap = cap.map(|x| (x * 4 / 5).max(50));
            c.trim_rows(cap);
            body.clear();
            serde_json::to_writer(&mut body, &c.to_json()).unwrap();
        }
    }
    if body.len() as u64 > MAX_FILE { return Err("too large".into()); }
    Ok(body)
}

/// A signature with every kind of field the file holds; `pad` makes each row's configuration longer.
fn varied_calibration(rows: usize, pad: usize) -> Calibration {
    let mut c = Calibration::default();
    c.refs.insert("vm.a".into(), "0".into());
    let cx = c.add_context(json!({"profile": "performance", "power": "ac", "limits": {"ppt_pl1_spl": 120}}));
    c.add("vm.a", "0", "1", Phase::Idle, Some(Measured { lat: Some(0.1), thr: None, pwr: Some(f64::NAN), mem: Some(-0.0), n: 1.0, ns: [1.0; 4] }), (false, 5, "6.18 çekirdek"));
    c.add("vm.a", "0", "2", Phase::Load, Some(Measured { lat: None, thr: Some(1e-300), pwr: Some(3.0), mem: None, n: 2.0, ns: [2.0; 4] }), (true, 7, ""));
    c.add("blk.\"q\"", "mq-deadline", "none", Phase::Io, None, (true, 9, "k"));
    c.unsafe_sets.push(vec![("vm.a".into(), "9".into())]);
    let long = "x".repeat(pad);
    let phases = [Phase::Idle, Phase::Load, Phase::Io, Phase::Dev];
    for i in 0..rows {
        c.rows.push(Row { phase: phases[i % 4], sess: (i / 50) as u64, pos: i as f64 / 7.0, t: (i as u64 * 37) % 1000, kernel: if i % 3 == 0 { "6.18".into() } else { String::new() },
            cfg: vec![("vm.a".into(), format!("{}{long}", i % 5))], y: [0.01 * i as f64, f64::NAN, f64::INFINITY, -0.5],
            w: 1.0 / (1 + i % 3) as f64, bv: BENCH_VERSION, src: if i % 2 == 0 { PowerSrc::Rapl } else { PowerSrc::Battery },
            cx: if i % 4 == 1 { cx.clone() } else { String::new() }, tc: [f64::NAN, 0.0, 41.27, 63.0][i % 4], budget: (i % 3 == 0).then_some(0.2), field: i % 11 == 0 });
    }
    c
}

#[test]
fn signature_bytes_match_the_value_tree() {
    for c in [Calibration::default(), varied_calibration(0, 0), varied_calibration(97, 3)] {
        let mut body = Vec::new();
        c.write_body(&c.meta_json(), None, &mut body).unwrap();
        assert_eq!(String::from_utf8(body.clone()).unwrap(), String::from_utf8(serde_json::to_vec(&c.to_json()).unwrap()).unwrap());
        assert_eq!(c.file_body().unwrap(), body);
    }
}

#[test]
fn optional_budget_round_trips_and_legacy_remains_missing() {
    let mut c=Calibration::default();
    c.rows.push(Row{budget:Some(-0.237), ..Default::default()});
    c.rows.push(Row{..Default::default()});
    let v=c.to_json();
    assert_eq!(Calibration::from_json(&v).rows[0].budget,Some(-0.237));
    assert_eq!(Calibration::from_json(&v).rows[1].budget,None);
    assert!(v["rows"][1].get("budget").is_none());
}

#[test]
fn trimming_drops_the_oldest_design_rows_of_a_full_phase() {
    let row = |phase, t, field| Row { phase, t, field, ..Default::default() };
    let rows = vec![row(Phase::Idle, 5, false), row(Phase::Load, 1, false), row(Phase::Idle, 2, false), row(Phase::Idle, 1, true), row(Phase::Idle, 3, false)];
    let mut c = Calibration { rows, ..Default::default() };
    assert!(!c.trim_rows([3; 4]));
    assert_eq!(c.rows.iter().map(|r| r.t).collect::<Vec<_>>(), [5, 1, 2, 1, 3], "nothing over: the order stays");
    assert!(c.trim_rows([2; 4]));
    assert_eq!(c.rows.iter().map(|r| (r.phase, r.t, r.field)).collect::<Vec<_>>(),
        [(Phase::Load, 1, false), (Phase::Idle, 1, true), (Phase::Idle, 3, false), (Phase::Idle, 5, false)]);
}

#[test]
fn trimmed_rows_match_trim_rows() {
    let c = varied_calibration(3000, 0);
    for cap in [PHASE_ROWS, [700, 700, 700, 700], [700, 800, 600, 900], [100, 50, 50, 60], [50; 4], [0; 4]] {
        let mut trimmed = c.clone();
        let changed = trimmed.trim_rows(cap);
        let kept = trimmed_rows(&c.rows, cap);
        assert_eq!(kept.is_some(), changed);
        let mut body = Vec::new();
        c.write_body(&c.meta_json(), kept.as_deref(), &mut body).unwrap();
        assert_eq!(body, serde_json::to_vec(&trimmed.to_json()).unwrap(), "cap {cap:?}");
    }
}

#[test]
fn large_signatures_are_cut_like_before() {
    // Under 6 MiB, just over it, well over it, and so large that cutting rows cannot save it.
    let mut huge = varied_calibration(400, 100);
    for i in 0..3000 { huge.add(&format!("key{i}"), "0", &"v".repeat(3000), Phase::Idle, None, (false, 1, "")); }
    for c in [varied_calibration(2000, 1000), varied_calibration(2400, 2300), varied_calibration(4400, 2400), huge.clone()] {
        let rows = c.rows.len();
        let size = serde_json::to_vec(&c.to_json()).unwrap().len() as u64;
        let new = c.file_body();
        assert_eq!(new, file_body_by_clone(&c).map_err(|_| "signature exceeds readable size limit; previous file preserved".to_string()), "{rows} rows, {size} bytes");
        match &new {
            Ok(body) if size <= MAX_FILE * 3 / 4 => assert_eq!(body.len() as u64, size),
            Ok(body) => assert!((body.len() as u64) < size && body.len() as u64 <= MAX_FILE, "{rows} rows, {size} bytes"),
            Err(_) => assert!(size > MAX_FILE),
        }
    }
    assert!(huge.file_body().is_err());
}

/// Rows of one phase: `f(i, cfg) -> y` with a fresh session per `per` rows.
fn mk_rows(phase: Phase, n: usize, per: usize, cfgs: &[Cfg], mut f: impl FnMut(usize, &Cfg) -> ([f64; 4], PowerSrc, String, f64)) -> Vec<Row> {
    (0..n).map(|i| {
        let cfg = cfgs[i % cfgs.len()].clone();
        let (y, src, cx, tc) = f(i, &cfg);
        Row { phase, sess: 100 + (i / per) as u64, pos: (i % per) as f64 / per as f64, t: i as u64 * 7, kernel: String::new(), cfg, y, w: 1.0,
              bv: BENCH_VERSION, src, cx, tc, budget: None, field: false }
    }).collect()
}
fn kv(k: &str, v: &str) -> (String, String) { (k.into(), v.into()) }
fn noise(rng: &mut crate::model::Rng, sd: f64) -> f64 { ((rng.unit() + rng.unit() + rng.unit()) - 1.5) * sd * 2.0 }

#[test]
fn power_models_never_mix_sources() {
    let mut c = Calibration::default();
    c.refs.insert("vm.a".into(), "0".into());
    let cfgs = vec![vec![], vec![kv("vm.a", "1")]];
    let mut rng = crate::model::Rng::new(3);
    let mut rows = mk_rows(Phase::Idle, 40, 20, &cfgs, |_, cf| { let a = !cf.is_empty(); ([0.0, 0.0, if a { 0.10 } else { 0.0 }, f64::NAN], PowerSrc::Rapl, String::new(), f64::NAN) });
    for r in rows.iter_mut() { r.y[2] += noise(&mut rng, 0.004); }
    let bat = mk_rows(Phase::Idle, 30, 15, &cfgs, |_, cf| { let a = !cf.is_empty(); ([0.0, 0.0, if a { 0.03 } else { 0.0 }, f64::NAN], PowerSrc::Battery, String::new(), f64::NAN) });
    for (i, mut r) in bat.into_iter().enumerate() { r.sess += 50; r.y[2] += noise(&mut rng, 0.004); r.t += 10_000 + i as u64; rows.push(r); }
    c.rows = rows;
    let b = Blend { load: 0.0, io: 1.0 };
    c.set_power_pref(PowerSrc::Rapl);
    assert_eq!(c.pwr_source(Phase::Idle), Some(PowerSrc::Rapl));
    let rapl = c.get("vm.a", "0", "1", b).unwrap().pwr.unwrap();
    c.set_power_pref(PowerSrc::Battery);
    assert_eq!(c.pwr_source(Phase::Idle), Some(PowerSrc::Battery));
    let batt = c.get("vm.a", "0", "1", b).unwrap().pwr.unwrap();
    assert!((rapl - 0.10).abs() < 0.02 && (batt - 0.03).abs() < 0.015, "rapl {rapl} battery {batt}");
    // Too few battery rows: the RAPL rows stand in, never a mixture.
    c.rows.retain(|r| r.src == PowerSrc::Rapl || r.t < 10_005);
    c.invalidate();
    assert_eq!(c.pwr_source(Phase::Idle), Some(PowerSrc::Rapl));
    let back = Calibration::from_json(&c.to_json());
    assert!(back.rows.iter().any(|r| r.src == PowerSrc::Battery) && back.rows.iter().any(|r| r.src == PowerSrc::Rapl));
}

#[test]
fn effects_are_read_in_their_context_and_heat_mixture() {
    let mut c = Calibration::default();
    c.refs.insert("cpu.k".into(), "0".into());
    let perf = c.add_context(json!({"profile": "performance", "power": "ac", "limits": {"ppt_pl1_spl": 120}}));
    let quiet = c.add_context(json!({"profile": "quiet", "power": "ac", "limits": {"ppt_pl1_spl": 45}}));
    let cfgs = vec![vec![], vec![kv("cpu.k", "1")], vec![kv("ctx.heat", "hot")], vec![kv("cpu.k", "1"), kv("ctx.heat", "hot")]];
    let mut rng = crate::model::Rng::new(11);
    // Under Performance cpu.k gains 10 % cool and loses 4 % heat-soaked; under Quiet it does nothing.
    let mut rows = Vec::new();
    for (cx, gain, sess0) in [(&perf, true, 0u64), (&quiet, false, 10)] {
        let mut rs = mk_rows(Phase::Load, 96, 24, &cfgs, |_, cf| {
            let k = cf.iter().any(|(a, _)| a == "cpu.k");
            let hot = cf.iter().any(|(a, _)| a == "ctx.heat");
            let y = if gain && k { if hot { -0.04 } else { 0.10 } } else { 0.0 } + if hot { -0.05 } else { 0.0 };
            ([f64::NAN, y, f64::NAN, f64::NAN], PowerSrc::Rapl, cx.clone(), f64::NAN)
        });
        for r in rs.iter_mut() { r.sess += sess0; r.y[1] += noise(&mut rng, 0.006); }
        rows.extend(rs);
    }
    c.rows = rows;
    let b = Blend { load: 1.0, io: 1.0 };
    let eff = |c: &Calibration| c.get("cpu.k", "0", "1", b).unwrap().thr.unwrap();
    let dims = |id: &str| Calibration::ctx_dims(&c.contexts[id]);
    c.set_target(vec![(1.0, dims(&perf))]);
    let p_cool = eff(&c);
    c.set_target(vec![(1.0, dims(&quiet))]);
    let q_cool = eff(&c);
    let mut hot = dims(&perf);
    hot.push(kv("ctx.heat", "hot"));
    c.set_target(vec![(0.5, dims(&perf)), (0.5, hot)]);
    let p_mix = eff(&c);
    assert!((p_cool - 0.10).abs() < 0.025, "performance, cool: {p_cool}");
    assert!(q_cool.abs() < 0.025, "quiet: {q_cool}");
    assert!((p_mix - 0.03).abs() < 0.03, "half heat-soaked: {p_mix}");
    // The joint model agrees and never offers a context pseudo-knob as a decision.
    let j = c.joint([0.0, 1.0, 0.0, 0.0], b).unwrap();
    assert!(j.keys().iter().all(|k| !crate::model::is_ctx(k)) && j.keys().contains(&"cpu.k".to_string()));
    assert!((j.eval(&[kv("cpu.k", "1")]).0 - p_mix).abs() < 0.01);
    assert_eq!(c.ctx_cfg(Phase::Load, &quiet).len() + c.ctx_cfg(Phase::Load, &perf).len(), 2, "one context is the reference (profile + limits differ)");
    let back = Calibration::from_json(&c.to_json());
    assert_eq!(back.contexts.len(), 2);
    assert_eq!(back.rows.iter().filter(|r| r.cx == perf).count(), 96);
}

/// The reference context of a phase stays where it was first fixed: more sessions in another
/// profile do not move it (they did: the most rows won, and every row's coding changed with it);
/// it moves only when its own rows are gone. Files without the record compute it as before.
#[test]
fn context_reference_is_stable() {
    let mut c = Calibration::default();
    let perf = c.add_context(json!({"profile": "performance", "power": "ac"}));
    let quiet = c.add_context(json!({"profile": "quiet", "power": "ac"}));
    let rows = |cx: &str, sess: u64, n: usize| -> Vec<Row> { (0..n).map(|i| Row { phase: Phase::Load, sess, t: sess * 1000 + i as u64, cx: cx.into(), y: [0.0; 4], w: 1.0,
                                                                               bv: BENCH_VERSION, ..Default::default() }).collect() };
    c.put_session(Phase::Load, 1, rows(&perf, 1, 60));
    assert!(c.ctx_cfg(Phase::Load, &quiet).is_empty() && c.ctx_ref.is_empty(), "one context: nothing to fix yet");
    c.put_session(Phase::Load, 2, rows(&quiet, 2, 30));
    assert_eq!(c.ctx_refs(Phase::Load).get("ctx.profile").map(String::as_str), Some("performance"));
    for s in 3..8 { c.put_session(Phase::Load, s, rows(&quiet, s, 40)); }
    assert_eq!(c.ctx_refs(Phase::Load).get("ctx.profile").map(String::as_str), Some("performance"), "230 quiet rows against 60 do not move it");
    assert_eq!(c.ctx_cfg(Phase::Load, &quiet), vec![("ctx.profile".to_string(), "quiet".to_string())]);
    let back = Calibration::from_json(&c.to_json());
    assert_eq!(back.ctx_refs(Phase::Load), c.ctx_refs(Phase::Load));
    let mut old = c.clone();
    old.ctx_ref.clear();
    assert_eq!(old.ctx_refs(Phase::Load).get("ctx.profile").map(String::as_str), Some("quiet"), "without the record: most rows (the old rule)");
    // Its rows gone: chosen again.
    let mut gone = c.clone();
    gone.rows.retain(|r| r.cx != perf);
    gone.put_session(Phase::Load, 9, rows(&perf, 9, 0));
    let third = gone.add_context(json!({"profile": "balanced", "power": "ac"}));
    gone.put_session(Phase::Load, 10, rows(&third, 10, 5));
    assert_eq!(gone.ctx_refs(Phase::Load).get("ctx.profile").map(String::as_str), Some("quiet"));
}
#[test]
fn a_usb_c_charger_is_its_own_context_and_the_barrel_one_comes_first() {
    let barrel = json!({"profile": "performance", "power": "ac", "limits": {"ppt_pl1_spl": 115}, "fan": "full", "co": "reset"});
    let mut usb = barrel.clone();
    usb["adapter"] = json!("usb-c 140 W");
    let lim = |d: &Value| Calibration::ctx_dims(d).into_iter().find(|(k, _)| k == "ctx.limits").map(|x| x.1);
    assert_ne!(lim(&barrel), lim(&usb));
    // Barrel contexts keep the id they had before the adapter was recorded.
    assert_eq!(lim(&barrel).unwrap(), format!("L{:06x}", crate::model::fnv(json!({"limits": {"ppt_pl1_spl": 115}, "fan": "full", "co": "reset"}).to_string().as_bytes()) & 0xFF_FFFF));
    let mut c = Calibration::default();
    let (a, b) = (c.add_context(barrel.clone()), c.add_context(usb.clone()));
    c.rows.push(Row { cx: a, t: 10, ..Default::default() });
    c.rows.push(Row { cx: b, t: 20, ..Default::default() });
    assert_eq!(c.context_like(Some("performance"), "ac"), Some(barrel), "the newer USB-C session does not stand for AC");
}

#[test]
fn start_temperature_is_a_nuisance_not_a_knob_effect() {
    let mut c = Calibration::default();
    c.refs.insert("cpu.a".into(), "0".into());
    let cfgs = vec![vec![], vec![kv("cpu.a", "1")]];
    let mut rng = crate::model::Rng::new(5);
    // cpu.a does nothing, but its runs start 6 °C warmer: leakage reads as -0.012 per °C.
    let mut rows = mk_rows(Phase::Idle, 80, 20, &cfgs, |_, _| ([f64::NAN, f64::NAN, 0.0, f64::NAN], PowerSrc::Rapl, String::new(), 0.0));
    for r in rows.iter_mut() {
        let tc = noise(&mut rng, 3.0) + if r.cfg.is_empty() { -3.0 } else { 3.0 };
        r.tc = tc;
        r.y[2] = -0.012 * tc + noise(&mut rng, 0.004);
    }
    c.rows = rows.clone();
    let with = c.get("cpu.a", "0", "1", Blend { load: 0.0, io: 1.0 }).unwrap().pwr.unwrap();
    for r in rows.iter_mut() { r.tc = f64::NAN; }
    c.rows = rows;
    c.invalidate();
    let without = c.get("cpu.a", "0", "1", Blend { load: 0.0, io: 1.0 }).unwrap().pwr.unwrap();
    assert!(with.abs() < 0.03 && without < -0.05, "with the temperature term {with}, without {without}");
}

#[test]
fn io_written_per_day_round_trips_and_ages_out() {
    let mut c = Calibration::default();
    c.note_io(100, 5 << 30);
    c.note_io(100, 1 << 30);
    assert_eq!(c.io_written(100), 6 << 30);
    c.note_io(113, 1);
    assert_eq!(c.io_days.len(), 2);
    c.note_io(114, 1);
    assert_eq!(c.io_written(100), 0, "older than 14 days");
    assert_eq!(Calibration::from_json(&c.to_json()).io_days, c.io_days);
    assert_eq!(crate::bench::parse_block_stat_written("  100 0 2000 10 50 0 4000 20 0 30 30"), Some(4000 * 512));
}

/// One kernel series later a calibration still says more than half of what it said.
#[test]
fn a_kernel_series_later_most_of_a_calibration_still_counts() {
    let day = 86_400;
    let row = |t: u64, kernel: &str| Row { phase: Phase::Load, sess: t, t, kernel: kernel.into(), cfg: vec![("vm.a".into(), "1".into())],
                                           y: [0.1, 0.1, f64::NAN, f64::NAN], w: 1.0, bv: BENCH_VERSION, ..Default::default() };
    let mut c = Calibration { kernel: "7.3.0".into(), now: 1070 * day, ..Default::default() };
    c.rows = vec![row(1000 * day, "7.2.8"), row(1070 * day, "7.3.0")];
    let w: Vec<f64> = c.pre_rows(Phase::Load).iter().map(|r| r.w).collect();
    assert!(w.len() == 2 && w[0] > 0.55 && w[0] < 0.7 && w[1] == 1.0, "{w:?}");
    // The kernel's share does not add up over the series: only the age goes on.
    c.kernel = "7.4.0".into();
    assert_eq!(c.pre_rows(Phase::Load)[0].w, w[0]);
    assert_eq!((c.row_say(&c.rows[0]), c.coverage("vm.a", Phase::Load)), (OTHER_KERNEL, 2.0 * OTHER_KERNEL));
}

/// Rows weakened by rules that were wrong count in full again when they are read; the file stays as it is.
#[test]
fn rows_weakened_by_earlier_rules_are_recovered() {
    let row = |t: u64, w: f64, src: PowerSrc, budget: Option<f64>| Row { phase: Phase::Load, sess: 7, t, w, src, budget, cfg: vec![("vm.a".into(), "1".into())],
                                                                       y: [0.1; 4], bv: BENCH_VERSION, ..Default::default() };
    let (ac, bat) = (PowerSrc::Rapl, PowerSrc::Battery);
    // (row, its causes, what it counts now, its segment)
    type Case<'a> = (Row, &'a [(&'a str, f64)], f64, u32);
    let cases: Vec<Case> = vec![
        (row(1, 1.0, ac, None), &[], 1.0, 0),
        (row(2, 0.2, ac, None), &[("display", 0.2)], 1.0, 1),
        (row(3, 0.1, ac, None), &[("display", 0.2), ("irq", 0.5)], 0.5, 1),
        (row(4, 0.2, ac, None), &[], 1.0, 1),                                 // from before the causes were kept
        (row(5, 0.25, ac, None), &[], 0.25, 0),                               // some other cause
        (row(6, 0.2, bat, None), &[("display", 0.2)], 0.2, 0),                // the whole machine was read
        (row(7, 0.2, bat, None), &[], 0.2, 0),
        (row(8, 0.5, ac, Some(0.1)), &[("power-budget", 0.5)], 1.0, 0),
        (row(9, 0.5, ac, None), &[("power-budget", 0.5)], 0.5, 0),            // no budget for the model to correct with
        (row(10, 0.5, ac, Some(0.1)), &[("power-or-thermal-limit", 0.5)], 0.5, 0),
        (Row { field: true, ..row(11, 0.2, ac, None) }, &[], 0.2, 0),
    ];
    let mut c = Calibration { rows: cases.iter().map(|x| x.0.clone()).collect(), ..Default::default() };
    for (r, why, ..) in &cases { if !why.is_empty() { c.row_why.insert((7, r.t), why.iter().map(|(k, w)| (k.to_string(), *w)).collect()); } }
    for (r, _, w, seg) in &cases {
        assert!((c.run_weight(r) - w).abs() < 1e-12 && (c.row_say(r) - w).abs() < 1e-12 && c.segment_of(r) == *seg, "row {}: {} {}", r.t, c.run_weight(r), c.segment_of(r));
    }
    assert_eq!(c.recovered(Phase::Load), 4);
    let mut causes = c.weight_causes(Phase::Load);
    causes.sort_by(|a, b| a.0.cmp(&b.0));
    let n = |k: &str, n: usize| (k.to_owned(), n);
    assert_eq!(causes.into_iter().map(|(k, n, _)| (k, n)).collect::<Vec<_>>(), [n("display", 1), n("irq", 1), n("power-budget", 1), n("power-or-thermal-limit", 1), n("unknown", 2)]);
    // One session for every count, and the stored weights are untouched.
    assert_eq!(c.sessions_with("vm.a", "1", Phase::Load).0, 1);
    let saved: serde_json::Value = serde_json::from_str(&c.to_json().to_string()).unwrap();
    let rows = saved["rows"].as_array().unwrap();
    assert_eq!(rows.len(), cases.len());
    for (stored, (r, ..)) in rows.iter().zip(&cases) {
        assert_eq!(stored["t"], r.t);
        assert_eq!(stored["w"].as_f64(), Some(r.w));
    }
    // The loader deliberately excludes legacy field rows from benchmark evidence.
    let back = Calibration::from_json(&saved);
    assert_eq!(back.rows.iter().map(|r| (r.t, r.w)).collect::<Vec<_>>(),
               cases.iter().filter(|(r, ..)| !r.field).map(|(r, ..)| (r.t, r.w)).collect::<Vec<_>>());
    // An older run's segment, where the file holds one, stands.
    c.row_seg.insert((7, 2), 3);
    assert_eq!(c.segment_of(&c.rows[1]), 3);
}

/// A session whose panel went off holds two segments: two offsets for the model, one session for every count.
#[test]
fn segments_of_a_session_reach_the_model_and_the_file() {
    let row = |t: u64| Row { phase: Phase::Load, sess: 1_798_341_510, t, cfg: vec![("vm.a".into(), "1".into())], y: [0.1, 0.1, f64::NAN, f64::NAN], w: 1.0,
                             bv: BENCH_VERSION, ..Default::default() };
    let mut c = Calibration { rows: vec![row(10), row(20)], ..Default::default() };
    assert!(c.to_json().get("row_seg").is_none(), "nothing is written while there is one segment");
    c.row_seg.insert((1_798_341_510, 20), 1);
    let back = Calibration::from_json(&serde_json::from_str(&c.to_json().to_string()).unwrap());
    assert_eq!(back.row_seg, c.row_seg);
    let ids: Vec<u64> = back.pre_rows(Phase::Load).iter().map(|r| r.sess).collect();
    assert!(ids[0] == 1_798_341_510 && ids[1] != ids[0] && ids.iter().all(|i| model::session_of(*i) == ids[0]), "{ids:?}");
    assert_eq!(back.sessions_with("vm.a", "1", Phase::Load), (1, 2));
    let mut v = c.to_json();
    v["rows"] = json!([]);
    assert!(Calibration::from_json(&v).row_seg.is_empty(), "a row that left the log takes its segment with it");
}

#[test]
fn environments_weigh_rows_and_round_trip() {
    let (h1, e1) = env_record("N0CN30WW", "0xa20120a", "7.2.8", "mitigations=auto", "");
    let (h2, e2) = env_record("N0CN32WW", "0xa20120a", "7.2.8", "mitigations=auto", "");
    let (_, e3) = env_record("N0CN30WW", "0xa20120a", "7.2.8", "mitigations=off preempt=full", "");
    assert_ne!(h1, h2);
    assert_eq!(env_record("N0CN30WW", "0xa20120a", "7.2.8", "mitigations=auto", "").0, h1, "stable hash");
    assert_eq!(env_weight(&e1, &e1), 1.0);
    assert_eq!(env_weight(&e1, &e2), OTHER_FIRMWARE);
    assert_eq!(env_weight(&e1, &e3), 0.5);
    let (_, e4) = env_record("N0CN32WW", "0xa20120a", "7.2.8", "mitigations=off", "");
    assert!((env_weight(&e1, &e4) - OTHER_FIRMWARE * 0.5).abs() < 1e-12, "multiplicative");
    assert_eq!(env_weight(&Value::Null, &e2), 1.0, "unknown environment");
    let mut c = Calibration::default();
    c.note_env(1, &h1, e1.clone());
    c.note_env(2, &h2, e2);
    c.env = h1.clone();
    assert_eq!(c.row_env_weight(1), 1.0);
    assert_eq!(c.row_env_weight(2), OTHER_FIRMWARE);
    assert_eq!(c.row_env_weight(3), 1.0, "a session from before environments");
    let back = Calibration::from_json(&c.to_json());
    assert_eq!((back.envs.clone(), back.sess_env.clone()), (c.envs.clone(), c.sess_env.clone()));
    c.note_env(2, &h1, e1);
    assert_eq!(c.envs.len(), 1, "unreferenced environments are dropped");
}

#[test]
fn baseline_shift_is_flagged_against_history() {
    let mut c = Calibration::default();
    let b = |sess: u64, single: f64| json!({"sess": sess, "phase": "idle", "cx": "", "src": "rapl", "bv": BENCH_VERSION, "m": {"cpu_single": [single, 1.0], "idle_w": [5.0, null]}});
    assert!(c.baseline_shift(&b(1, 100.0)).is_empty(), "no history: nothing to compare");
    for (i, v) in [100.0, 101.0, 99.5, 100.5].into_iter().enumerate() { c.note_baseline(b(i as u64, v)); }
    assert!(c.baseline_shift(&b(9, 100.8)).is_empty(), "an ordinary session");
    let sh = c.baseline_shift(&b(9, 93.0));
    assert_eq!(sh.len(), 1);
    assert_eq!(sh[0].0, "cpu_single");
    assert!((sh[0].1 + 0.07).abs() < 0.005);
    assert!(c.baseline_note().is_none());
    c.note_baseline(b(9, 93.0));
    c.note_baseline(b(9, 93.0));
    assert_eq!(c.baselines.len(), 5, "rewritten per session and phase");
    assert!(c.baseline_note().unwrap().contains("cpu_single -7.2 %"));
    let other = json!({"sess": 9, "phase": "load", "cx": "", "src": "rapl", "bv": BENCH_VERSION, "m": {"cpu_single": [50.0, null]}});
    assert!(c.baseline_shift(&other).is_empty(), "another phase has its own history");
    let back = Calibration::from_json(&c.to_json());
    assert_eq!(back.baselines, c.baselines);
    let mut v = c.to_json();
    v.as_object_mut().unwrap().remove("baselines");
    assert!(Calibration::from_json(&v).baselines.is_empty(), "older files without baselines");
}

#[test]
fn rare_phases_survive_long_idle_logs_and_quality_round_trips() {
    let mut c = Calibration::default();
    let row = |phase: Phase, t: u64| Row { phase, sess: t / 100, t, y: [0.0; 4], w: 1.0, bv: BENCH_VERSION, ..Default::default() };
    c.put_session(Phase::Io, 1, (0..50).map(|i| row(Phase::Io, i)).collect());
    c.put_session(Phase::Dev, 2, (0..20).map(|i| row(Phase::Dev, 100 + i)).collect());
    for s in 0..30u64 { c.put_session(Phase::Idle, 10 + s, (0..80).map(|i| row(Phase::Idle, 1000 + s * 100 + i)).collect()); }
    let n = |p: Phase| c.rows.iter().filter(|r| r.phase == p).count();
    assert_eq!((n(Phase::Io), n(Phase::Dev), n(Phase::Idle)), (50, 20, PHASE_ROWS[0]), "one shared cap used to push the storage and device runs out");
    // 2400 idle rows, 1300 too many: sessions 0..15 (1280 rows) and the first 20 of session 16 went.
    assert_eq!(c.rows.iter().filter(|r| r.phase == Phase::Idle).map(|r| r.t).min(), Some(1000 + 16 * 100 + 20), "the oldest idle rows went");
    c.note_quality(json!({"sess": 1, "phase": "io", "runs": 50}));
    for i in 0..80 { c.note_quality(json!({"sess": 100 + i})); }
    let back = Calibration::from_json(&c.to_json());
    assert_eq!(back.quality.len(), KEEP_QUALITY);
    assert_eq!(back.quality.last().unwrap()["sess"], json!(179));
}

/// Damaged file -> backup; other hardware -> set aside; nothing -> missing. (Root only: the reader
/// accepts root-owned files alone.)
#[test]
fn load_tells_damage_from_other_hardware() {
    if unsafe { libc::geteuid() } != 0 { return; }
    let d = std::env::temp_dir().join(format!("centurion-sig-{}", std::process::id()));
    let _ = std::fs::create_dir_all(&d);
    let (f, o, b) = (d.join("s.json"), d.join("old.json"), d.join("s.json.bak"));
    let ps = |p: &std::path::Path| p.to_string_lossy().into_owned();
    let me = Fingerprint { product: "Legion".into(), cpu: "X3D".into(), ram_mib: 32000, bios: String::new() };
    let load = || Calibration::load_checked_at(&ps(&f), &ps(&o), &ps(&b), &me);
    assert!(matches!(load(), Loaded::Missing));
    let mut c = Calibration::new(me.clone());
    c.refs.insert("vm.a".into(), "1".into());
    std::fs::write(&b, c.to_json().to_string()).unwrap();
    std::fs::write(&f, "{\"version\": 8, \"rows\": [").unwrap();
    match load() { Loaded::FromBackup(x, why) => assert!(x.refs.contains_key("vm.a") && why.contains("s.json"), "{why}"), _ => panic!("damaged file must fall back to the backup") }
    let _ = std::fs::remove_file(&b);
    assert!(matches!(load(), Loaded::Damaged(_)));
    let other = Calibration::new(Fingerprint { product: "ThinkPad".into(), ..me.clone() });
    std::fs::write(&f, other.to_json().to_string()).unwrap();
    assert!(matches!(load(), Loaded::OtherHardware));
    std::fs::write(&f, c.to_json().to_string()).unwrap();
    assert!(matches!(load(), Loaded::Ok(_)));
    let _ = std::fs::remove_dir_all(&d);
}

/// WK-IO: every way the signature can be unreadable, each on its own. Each one falls back to a
/// usable backup, and reads as Damaged (never Missing, which would start a new signature) when
/// the backup is absent, damaged or of other hardware. A missing file reads as Missing (or as
/// the old file), and a valid empty object is accepted. (Root only, as above.)
#[test]
fn load_handles_each_unreadable_case_on_its_own() {
    use std::os::unix::fs::{symlink, PermissionsExt};
    if unsafe { libc::geteuid() } != 0 { return; }
    let d = std::env::temp_dir().join(format!("centurion-sig-io-{}", std::process::id()));
    let _ = std::fs::remove_dir_all(&d);
    std::fs::create_dir_all(&d).unwrap();
    let ps = |p: &std::path::Path| p.to_string_lossy().into_owned();
    let me = Fingerprint { product: "Legion".into(), cpu: "X3D".into(), ram_mib: 32000, bios: String::new() };
    let mut good = Calibration::new(me.clone());
    good.refs.insert("vm.a".into(), "1".into());
    let (o, b, other) = (d.join("old.json"), d.join("s.json.bak"), d.join("other.json"));
    std::fs::write(&other, good.to_json().to_string()).unwrap();

    // ENOENT: nothing, then only the old file name.
    let missing = d.join("none.json");
    assert!(matches!(Calibration::load_checked_at(&ps(&missing), &ps(&o), &ps(&b), &me), Loaded::Missing));
    std::fs::write(&o, good.to_json().to_string()).unwrap();
    assert!(matches!(Calibration::load_checked_at(&ps(&missing), &ps(&o), &ps(&b), &me), Loaded::Ok(x) if x.refs.contains_key("vm.a")));
    std::fs::remove_file(&o).unwrap();
    // A valid empty object is a signature, not damage.
    let empty = d.join("empty.json");
    std::fs::write(&empty, "{}").unwrap();
    assert!(matches!(Calibration::load_checked_at(&ps(&empty), &ps(&o), &ps(&b), &me), Loaded::Ok(_)));

    let notdir = d.join("plain");
    std::fs::write(&notdir, "x").unwrap();
    type Make = Box<dyn Fn(&std::path::Path)>;
    let cases: Vec<(&str, Make)> = vec![
        ("one byte", Box::new(|p| std::fs::write(p, "{").unwrap())),
        ("two bytes", Box::new(|p| std::fs::write(p, "{\"").unwrap())),
        ("empty file", Box::new(|p| std::fs::write(p, "").unwrap())),
        ("not an object", Box::new(|p| std::fs::write(p, "[1, 2]").unwrap())),
        ("not utf-8", Box::new(|p| std::fs::write(p, b"{\"a\": \"\xff\xfe\"}").unwrap())),
        ("oversize", Box::new(|p| { let f = std::fs::File::create(p).unwrap(); f.set_len(MAX_FILE + 1).unwrap(); })),
        ("not root's", Box::new(|p| { std::fs::write(p, "{}").unwrap(); std::os::unix::fs::chown(p, Some(1000), None).unwrap(); })),
        ("world writable", Box::new(|p| { std::fs::write(p, "{}").unwrap(); std::fs::set_permissions(p, std::fs::Permissions::from_mode(0o666)).unwrap(); })),
        ("symlink", Box::new({ let other = other.clone(); move |p| symlink(&other, p).unwrap() })),
        ("fifo", Box::new(|p| { let c = std::ffi::CString::new(p.to_string_lossy().into_owned()).unwrap(); assert_eq!(unsafe { libc::mkfifo(c.as_ptr(), 0o644) }, 0); })),
    ];
    let mut n = 0;
    for (name, make) in &cases {
        n += 1;
        let f = d.join(format!("case{n}.json"));
        make(&f);
        let load = || Calibration::load_checked_at(&ps(&f), &ps(&o), &ps(&b), &me);
        std::fs::write(&b, good.to_json().to_string()).unwrap();
        match load() {
            Loaded::FromBackup(x, why) => assert!(x.refs.contains_key("vm.a") && why.contains(&format!("case{n}.json")), "{name}: {why}"),
            _ => panic!("{name}: an unreadable file must fall back to the backup"),
        }
        std::fs::remove_file(&b).unwrap();
        assert!(matches!(load(), Loaded::Damaged(_)), "{name}: no backup");
        std::fs::write(&b, "{").unwrap();
        assert!(matches!(load(), Loaded::Damaged(_)), "{name}: damaged backup");
        std::fs::write(&b, Calibration::new(Fingerprint { product: "ThinkPad".into(), ..me.clone() }).to_json().to_string()).unwrap();
        assert!(matches!(load(), Loaded::Damaged(_)), "{name}: other hardware's backup");
        std::fs::remove_file(&b).unwrap();
    }
    // A lookup error other than ENOENT (ENOTDIR here; EACCES takes the same branch, but root
    // cannot be refused): damage, not a missing signature.
    let below = notdir.join("s.json");
    std::fs::write(&b, good.to_json().to_string()).unwrap();
    assert!(matches!(Calibration::load_checked_at(&ps(&below), &ps(&o), &ps(&b), &me), Loaded::FromBackup(..)));
    std::fs::remove_file(&b).unwrap();
    assert!(matches!(Calibration::load_checked_at(&ps(&below), &ps(&o), &ps(&b), &me), Loaded::Damaged(_)));
    let _ = std::fs::remove_dir_all(&d);
}

#[test]
fn a_moved_reference_recodes_rows_instead_of_dropping_them() {
    let mut c = Calibration::default();
    synthetic(&mut c);
    let n0 = c.rows.len();
    let before = c.get("vm.a", "8", "64", Blend { load: 1.0, io: 1.0 }).unwrap().lat.unwrap();
    let before16 = c.get("vm.a", "8", "16", Blend { load: 1.0, io: 1.0 }).unwrap().lat.unwrap();
    // The live value moved to 16 (another context): nothing is lost, 8 becomes a level.
    c.rebase_key("vm.a", "", "8", "16");
    assert_eq!(c.rows.len(), n0);
    assert!(c.rows.iter().filter(|r| r.phase == Phase::Load).all(|r| r.cfg.iter().all(|(k, v)| k != "vm.a" || v != "16")));
    assert!(c.rows.iter().any(|r| r.cfg.contains(&("vm.a".to_string(), "8".to_string()))));
    let after = c.get("vm.a", "16", "64", Blend { load: 1.0, io: 1.0 }).unwrap().lat.unwrap();
    let back = c.get("vm.a", "16", "8", Blend { load: 1.0, io: 1.0 }).unwrap().lat.unwrap();
    assert!((after - (before - before16)).abs() < 0.02 && (back + before16).abs() < 0.02, "{before} {before16} -> {after} {back}");
}
/// A knob whose reference follows the context (EPP: "balance" under one profile, "performance"
/// under another): each context's rows are read against their own reference, nothing is re-coded
/// when a session runs in the other context, effects are asked for against the target context's
/// reference, and only a move inside one context re-codes that context's rows.
#[test]
fn references_are_kept_per_context() {
    let mut c = Calibration::default();
    let a = c.add_context(json!({"profile": "balanced", "power": "ac"}));
    let b = c.add_context(json!({"profile": "performance", "power": "ac"}));
    let lvl = |v: &str| match v { "performance" => 0.10, "power" => -0.05, _ => 0.0 };
    let mut rng = crate::model::Rng::new(4);
    let mut rows_of = |cx: &str, own: &str, vals: &[&str], sess: u64| -> Vec<Row> {
        (0..48).map(|i| {
            let v = vals[i % vals.len()];
            let cfg: Cfg = if v == own { Vec::new() } else { vec![kv("cpu.epp", v)] };
            Row { phase: Phase::Load, sess, pos: i as f64 / 48.0, t: sess * 1000 + i as u64, cx: cx.into(), cfg,
                  y: [lvl(v) + noise(&mut rng, 0.005), f64::NAN, f64::NAN, f64::NAN], w: 1.0, bv: BENCH_VERSION, ..Default::default() }
        }).collect()
    };
    assert_eq!(c.set_reference("cpu.epp", &a, "balance"), None);
    c.put_session(Phase::Load, 1, rows_of(&a, "balance", &["balance", "power", "performance"], 1));
    let before: Vec<Cfg> = c.rows.iter().map(|r| r.cfg.clone()).collect();
    assert_eq!(c.set_reference("cpu.epp", &b, "performance"), None, "another context: not a move");
    assert_eq!(c.rows.iter().map(|r| r.cfg.clone()).collect::<Vec<_>>(), before, "context A's rows keep their coding");
    c.put_session(Phase::Load, 2, rows_of(&b, "performance", &["performance", "balance"], 2));
    let bl = Blend { load: 1.0, io: 1.0 };
    let eff = |c: &Calibration, r: &str, v: &str| c.get("cpu.epp", r, v, bl).and_then(|m| m.lat);
    // Newest reference (B's) when no target context is set.
    assert!((eff(&c, "performance", "balance").unwrap() + 0.10).abs() < 0.02);
    assert!((eff(&c, "performance", "power").unwrap() + 0.15).abs() < 0.02, "A's rows say what power does");
    c.set_target_cx(Some(a.clone()));
    assert_eq!(c.model_ref("cpu.epp").as_deref(), Some("balance"));
    assert!((eff(&c, "balance", "performance").unwrap() - 0.10).abs() < 0.02, "{:?}", eff(&c, "balance", "performance"));
    // Asked against another reference than the target's: the difference, when that value was measured.
    assert!((eff(&c, "performance", "balance").unwrap() + 0.10).abs() < 0.02);
    assert!(eff(&c, "balance_power", "balance").is_none(), "asked against a value that was never measured");
    let vals = c.values("cpu.epp", "balance").unwrap().1;
    assert!(vals.contains(&"performance".to_string()) && !vals.contains(&"balance".to_string()), "{vals:?}");
    // A move inside A (a new kernel default) re-codes A's rows only.
    c.set_target_cx(None);
    assert_eq!(c.set_reference("cpu.epp", &a, "power").as_deref(), Some("balance"));
    assert!(c.rows.iter().filter(|r| r.cx == a).all(|r| !r.cfg.contains(&kv("cpu.epp", "power"))));
    assert!(c.rows.iter().filter(|r| r.cx == b).all(|r| !r.cfg.contains(&kv("cpu.epp", "power"))));
    let back = Calibration::from_json(&c.to_json());
    assert_eq!(back.refs_cx, c.refs_cx);
    assert_eq!(back.ref_for("cpu.epp", &b).as_deref(), Some("performance"));
    // An older file (one reference) reads as before: every context shares it.
    let mut v = c.to_json();
    v.as_object_mut().unwrap().remove("refs_cx");
    let old = Calibration::from_json(&v);
    assert!(old.refs_cx.is_empty() && old.ref_for("cpu.epp", &a) == old.refs.get("cpu.epp").cloned());
}
#[test]
fn prediction_checks_are_logged_capped_and_summarised() {
    let mut c = Calibration::default();
    assert!(c.predcheck_summary(50).is_none());
    // Honest: |z| ≤ 2 except one; one bad input is ignored.
    for i in 0..20 { c.note_predcheck("confirm", "idle", "gaming", 0.05, 0.01, 0.05 + 0.01 * (i % 5) as f64 * 0.4); }
    c.note_predcheck("verify", "idle", "gaming", 0.05, 0.01, 0.10);
    c.note_predcheck("verify", "idle", "gaming", 0.05, 0.0, 0.10);
    let (n, cov, pit) = c.predcheck_summary(50).unwrap();
    assert_eq!(n, 21);
    assert!((cov - 20.0 / 21.0).abs() < 1e-9);
    assert_eq!(pit.iter().sum::<usize>(), 21);
    let back = Calibration::from_json(&c.to_json());
    assert_eq!(back.predcheck, c.predcheck);
    for _ in 0..300 { c.note_predcheck("confirm", "load", "desktop", 0.0, 0.01, 0.05); }
    assert_eq!(c.predcheck.len(), KEEP_PREDCHECK);
    assert!(c.predcheck_summary(50).unwrap().1 < 0.7);
}
#[test]
fn optimistic_predictions_are_told_from_honest_scatter() {
    // Honest: the measurements scatter around the predictions.
    let mut c = Calibration::default();
    for i in 0..8u64 { c.now = i; c.note_predcheck("confirm", "idle", "gaming", 0.05, 0.01, if i % 2 == 0 { 0.058 } else { 0.042 }); }
    assert!(c.predcheck_optimism(50).is_none());
    // Every session most of an sd short: inside ±2 sd every time, biased all the same.
    let mut c = Calibration::default();
    for i in 0..8u64 { c.now = i; c.note_predcheck("confirm", "idle", "gaming", 0.05, 0.01, 0.04 + 0.002 * (i % 3) as f64); }
    assert_eq!(c.predcheck_summary(50).unwrap().1, 1.0);
    let (z, n) = c.predcheck_optimism(50).unwrap();
    assert!(n == 8 && (-1.0..-0.6).contains(&z), "{z} {n}");
    // The goals of one calibration run and phase share their runs: one piece of evidence, not eight.
    let mut c = Calibration::default();
    for _ in 0..8 { c.note_predcheck("confirm", "idle", "gaming", 0.05, 0.01, 0.03); }
    assert!(c.predcheck_optimism(50).is_none());
    // Sessions run back to back in one process (`--sessions N`) share the load time, not the group.
    let mut c = Calibration::default();
    for sess in 0..8u64 { for g in ["gaming", "desktop"] { c.note_predcheck_in(100 + sess, "confirm", "idle", g, 0.05, 0.01, 0.04); } }
    assert_eq!(c.predcheck_optimism(50).map(|x| x.1), Some(8));
    // The session id survives the file.
    assert_eq!(Calibration::from_json(&c.to_json()).predcheck_optimism(50).map(|x| x.1), Some(8));
}
#[test]
fn optimism_guard_uses_only_matching_distinct_confirmation_sessions() {
    let mut c = Calibration { kernel: "7.2".into(), env: "current".into(), ..Default::default() };
    for sess in 1..=10 { c.sess_env.insert(sess, c.env.clone()); }
    c.set_target_cx(Some("ac".into()));
    let row = |sess, cx: &str, kernel: &str| Row { phase: Phase::Load, sess, cx: cx.into(), kernel: kernel.into(), bv: BENCH_VERSION, ..Default::default() };
    for sess in 1..=5 {
        c.rows.push(row(sess, "ac", "7.2"));
        // Duplicate goal checks must count once.
        for _ in 0..4 { c.note_predcheck_in(sess, "confirm", "load", "gaming", 0.05, 0.01, 0.03); }
    }
    c.rows.push(row(6, "battery", "7.2"));
    c.note_predcheck_in(6, "confirm", "load", "gaming", 0.05, 0.01, 0.03);
    c.rows.push(row(7, "ac", "7.1"));
    c.note_predcheck_in(7, "confirm", "load", "gaming", 0.05, 0.01, 0.03);
    c.rows.push(row(8, "ac", "7.2"));
    c.note_predcheck_in(8, "verify", "load", "gaming", 0.05, 0.01, 0.03);
    c.note_predcheck_in(8, "confirm", "load", "desktop", 0.05, 0.01, 0.03);
    c.note_predcheck_in(9, "confirm", "load", "gaming", 0.05, 0.01, 0.03); // no matching rows
    assert!(c.predcheck_penalty(Phase::Load, "gaming").is_none());
    c.rows.push(row(10, "ac", "7.2"));
    c.note_predcheck_in(10, "confirm", "load", "gaming", 0.05, 0.01, 0.03);
    c.sess_env.insert(10, "other".into());
    assert!(c.predcheck_penalty(Phase::Load, "gaming").is_none());
    c.sess_env.insert(10, c.env.clone());
    assert_eq!(c.predcheck_penalty(Phase::Load, "gaming"), Some((0.50, 6)));
    assert!(c.predcheck_penalty(Phase::Idle, "gaming").is_none());
    assert!(c.predcheck_penalty(Phase::Load, "desktop").is_none());
    c.set_target_cx(Some("battery".into()));
    assert!(c.predcheck_penalty(Phase::Load, "gaming").is_none());
}

#[test]
fn device_phase_adds_whole_machine_power() {
    let mut c = Calibration::default();
    c.refs.insert("snd.hda_power_save".into(), "0".into());
    let cfgs = vec![vec![], vec![kv("snd.hda_power_save", "1")]];
    let mut rng = crate::model::Rng::new(8);
    let mut rows = mk_rows(Phase::Dev, 24, 12, &cfgs, |_, cf| ([f64::NAN, f64::NAN, if cf.is_empty() { 0.0 } else { 0.06 }, f64::NAN], PowerSrc::Battery, String::new(), f64::NAN));
    for r in rows.iter_mut() { r.y[2] += noise(&mut rng, 0.004); }
    c.rows = rows;
    assert!(dev_key("snd.hda_power_save") && !dev_key("pci.aspm") && !dev_key("rf.bluetooth"));
    assert_eq!(phases_for("pm.pci_runtime", "Power")[0].0, Phase::Dev);
    let m = c.get("snd.hda_power_save", "0", "1", Blend { load: 0.5, io: 1.0 }).unwrap();
    assert!((m.pwr.unwrap() - 0.06).abs() < 0.015);
    let j = c.joint([1.0, 1.0, 0.7, 0.5], Blend { load: 0.5, io: 1.0 }).unwrap();
    assert!(j.dev.is_some() && j.idle.is_none());
    assert!((j.eval(&[kv("snd.hda_power_save", "1")]).0 - 0.7 * 0.06).abs() < 0.015);
    assert!(c.joint([1.0, 1.0, 0.0, 0.5], Blend { load: 0.5, io: 1.0 }).is_none(), "power weight 0: devices do not count");
}

#[test]
fn objectives_count_scenarios_not_probes() {
    // Every idle metric 2 % better: each objective counts its scenarios (families), not its probes.
    let ms = SET5_METRICS[0];
    assert_eq!(family_counts(ms.iter().copied()), [4, 4, 2, 1]);
    let fx: BTreeMap<Metric, f64> = ms.iter().map(|m| (*m, 0.02)).collect();
    let f = fold(&fx);
    assert!((f.lat.unwrap() - 0.04).abs() < 1e-12 && (f.thr.unwrap() - 0.04).abs() < 1e-12 && (f.pwr.unwrap() - 0.02).abs() < 1e-12, "{f:?}");
    // One metric of a family alone still counts whole when it is that family's only probe.
    let one: BTreeMap<Metric, f64> = ms.iter().map(|m| (*m, if *m == Metric::BurstJobTailMs { 0.1 } else { 0.0 })).collect();
    assert!((fold(&one).lat.unwrap() - 0.1 / 2.0 / 4.0 * 2.0).abs() < 1e-12);
    // Set-5 rows (sum over 11 latency and 3 power metrics) come back to that scale.
    let r = rescale_families(ms);
    assert!((r[0] - 2.0 / 5.5).abs() < 1e-12 && (r[2] - 1.0 / 1.5).abs() < 1e-12 && r[3] == 1.0);
    assert!((5.5 * 0.02 * r[0] - 0.04).abs() < 1e-12 && (1.5 * 0.02 * r[2] - 0.02).abs() < 1e-12);
}

#[test]
fn format_9_rows_are_rescaled_and_their_scales_dropped() {
    let row = |ph: u64, s: u64, bv: u64| json!({"ph": ph, "s": s, "p": 0.5, "t": 1, "k": "7.2", "w": 1.0, "bv": bv, "c": [["cpu.epp", "performance"]], "y": [0.11, 0.11, 0.03, 0.01]});
    // Session 2 recorded a baseline without the memory probe: its own metric list decides.
    let b2 = json!({"sess": 2, "phase": "idle", "src": "rapl", "m": {"wake p99": [50.0, 2.0], "frame tail": [400.0, 8.0], "idle power": [3.0, 0.1]}});
    let v9 = json!({"version": 9, "rows": [row(0, 1, 5), row(0, 2, 5), row(3, 1, 5)], "baselines": [b2],
                    "hyp": {"idle0": [0.03, 0.03, 0.012, 0.004, 0.004, 0.01]}});
    let c = Calibration::from_json(&v9);
    assert_eq!(c.rows.len(), 3);
    assert!((c.rows[0].y[0] - 0.11 * 2.0 / 5.5).abs() < 1e-12 && (c.rows[0].y[2] - 0.03 / 1.5).abs() < 1e-12, "{:?}", c.rows[0].y);
    // 2 latency metrics of one family: gain 1 both ways; power: 1 metric, 1 family.
    assert!((c.rows[1].y[0] - 0.11).abs() < 1e-12 && (c.rows[1].y[2] - 0.03).abs() < 1e-12, "{:?}", c.rows[1].y);
    assert_eq!((c.rows[0].bv, c.rows[2].bv), (5, BENCH_VERSION), "idle rows count as an older set, device rows (one metric) stay current");
    assert!(c.rows[2].y == [0.11, 0.11, 0.03, 0.01] && c.hyp.is_empty());
    // Written again as format 10: read back unchanged.
    let back = Calibration::from_json(&c.to_json());
    assert_eq!(back.rows.iter().map(|r| r.y).collect::<Vec<_>>(), c.rows.iter().map(|r| r.y).collect::<Vec<_>>());
}

#[test]
fn incompatible_io_cache_protocols_do_not_share_a_fit() {
    let (active, alternate) = (IO_BENCH_VERSION, IO_BENCH_VERSION + 1);
    assert!(protocol_compatible(Phase::Io, active, false, active));
    assert!(!protocol_compatible(Phase::Io, alternate, false, active));
    assert!(!protocol_compatible(Phase::Idle, BENCH_VERSION + 1, false, BENCH_VERSION));
    assert!(protocol_compatible(Phase::Io, alternate, true, active), "field rows use their own source metadata");
    assert!(!protocol_compatible(Phase::Io, 5, false, alternate), "legacy global rows cannot enter scoped fits");
    assert!(protocol_compatible(Phase::Io, 5, false, active), "pre-7 rows keep their standard-set migration");
}

#[test]
fn feature_protocol_rows_and_power_sources_are_isolated_on_rollback() {
    let mut c = Calibration::default();
    let row = |sess, bv, src| Row { phase: Phase::Idle, sess, t: sess, bv, src, y: [0.1, 0.2, 0.3, 0.4], w: 1.0, ..Default::default() };
    c.rows = vec![row(1, BENCH_VERSION, PowerSrc::Rapl), row(2, BENCH_VERSION + 1, PowerSrc::Battery)];
    assert_eq!(c.active_bv(Phase::Idle), BENCH_VERSION + 1);
    assert_eq!(c.pre_rows(Phase::Idle).len(), 1);
    assert_eq!(c.pwr_source(Phase::Idle), Some(PowerSrc::Battery));
    let alt_key = c.protocol_key(Phase::Idle, "idle0".into());
    c.put_session(Phase::Idle, 3, vec![row(3, BENCH_VERSION, PowerSrc::Rapl)]);
    assert_eq!(c.active_bv(Phase::Idle), BENCH_VERSION);
    assert_eq!(c.pre_rows(Phase::Idle).len(), 2);
    assert_eq!(c.pwr_source(Phase::Idle), Some(PowerSrc::Rapl));
    assert_ne!(alt_key, c.protocol_key(Phase::Idle, "idle0".into()));
    c.rows.push(row(4, 255, PowerSrc::Battery));
    assert_eq!(c.active_bv(Phase::Idle), BENCH_VERSION);
    assert_eq!(c.pre_rows(Phase::Idle).len(), 2);
    assert_eq!(Calibration::from_json(&c.to_json()).rows.len(), 4);
}

#[test]
fn feature_protocol_versions_and_baseline_provenance() {
    let base = BENCH_VERSION;
    assert_eq!(protocol_version(Phase::Idle, false, false, false), base);
    assert_eq!(protocol_version(Phase::Idle, true, false, false), base + 1);
    assert_eq!(protocol_version(Phase::Idle, false, false, true), base + COLD_IDLE_OFFSET);
    assert_eq!(protocol_version(Phase::Idle, true, false, true), base + COLD_IDLE_OFFSET + 1);
    assert_eq!(protocol_version(Phase::Load, false, true, true), base);
    assert_eq!(protocol_version(Phase::Io, true, true, true), IO_BENCH_VERSION + 1);
    assert_eq!(protocol_version(Phase::Dev, true, true, true), base);
    let mut c = Calibration::default();
    let b = |sess, bv, v| json!({"sess": sess, "phase": "idle", "cx": "", "src": "rapl", "bv": bv, "m": {"wake p99": [v, 2.0]}});
    for sess in 1..=3 { c.note_baseline(b(sess, base + 1, 200.0)); }
    assert!(c.baseline_shift(&b(4, base, 100.0)).is_empty());
    assert!(c.ref_log_sd_for(Phase::Idle, PowerSrc::Rapl, base).is_empty());
    for sess in 5..=7 { c.note_baseline(b(sess, base, 100.0)); }
    assert_eq!(c.baseline_shift(&b(8, base, 200.0)).len(), 1);
    assert_eq!(c.ref_log_sd_for(Phase::Idle, PowerSrc::Rapl, base)[&Metric::WakeP99Us], 0.02);
    let old = json!({"sess": 9, "phase": "idle", "src": "rapl"});
    assert_eq!(c.record_bench_version(&old), None);
    c.rows.push(Row { phase: Phase::Idle, sess: 9, bv: base + 1, ..Default::default() });
    assert_eq!(c.record_bench_version(&old), Some(base + 1));
    c.rows.push(Row { phase: Phase::Idle, sess: 9, bv: base, ..Default::default() });
    assert_eq!(c.record_bench_version(&old), None);
}

#[test]
fn active_benchmark_set_comes_from_the_rows_not_the_environment() {
    let row = |phase: Phase, sess: u64, bv: u8| Row { phase, sess, t: sess, y: [0.0; 4], w: 1.0, bv, ..Default::default() };
    let mut c = Calibration::default();
    assert_eq!(c.active_bv(Phase::Io), IO_BENCH_VERSION, "no rows: the established set");
    c.rows = vec![row(Phase::Io, 1, IO_BENCH_VERSION), row(Phase::Io, 2, IO_BENCH_VERSION + 1)];
    assert_eq!(c.active_bv(Phase::Io), IO_BENCH_VERSION + 1, "newest session measured the scoped protocol");
    c.rows.push(row(Phase::Io, 3, IO_BENCH_VERSION));
    assert_eq!(c.active_bv(Phase::Io), IO_BENCH_VERSION, "flag turned off again: back to the global protocol");
    c.rows = vec![row(Phase::Idle, 1, 5)];
    assert_eq!(c.active_bv(Phase::Idle), BENCH_VERSION, "an older set never becomes the active one");
    c.rows.push(row(Phase::Idle, 2, BENCH_VERSION + 1));
    assert_eq!(c.active_bv(Phase::Idle), BENCH_VERSION + 1);
}

/// Settings no benchmark here can judge, one of which (strict overcommit) can stop programs from starting.
#[test]
fn settings_the_benchmarks_cannot_judge_are_never_tested() {
    for k in ["vm.overcommit_memory", "vm.overcommit_ratio", "vm.user_reserve_kbytes", "vm.admin_reserve_kbytes", "vm.lowmem_reserve_ratio_dma32",
              "kernel.sched_rr_timeslice_ms", "kernel.watchdog_thresh", "kernel.watchdog_cpumask", "net.tcp_ecn_option", "kernel.split_lock_mitigate", "fs.fuse_max_pages_limit"] {
        assert!(crate::tune::find(k).is_some(), "{k}");
        assert!(why_excluded(k).is_some_and(|w| !w.is_empty()), "{k}");
    }
}

#[test]
fn nvme_interrupts_are_a_storage_row_and_the_throttle_floor_a_load_row() {
    for k in NVME_IRQ_KEYS {
        let ph = phases_for(k, "Scheduler");
        assert!(ph.len() == 1 && ph[0].0 == Phase::Io && ph[0].1.io && !ph[0].1.files, "{k}");
        assert_eq!((why_excluded(k), group_of(k, "Scheduler")), (None, "storage"), "{k}");
    }
    let ph = phases_for("cpu.floor_freq", "CPU");
    assert!(ph.len() == 1 && ph[0].0 == Phase::Load && ph[0].1.cpu);
    assert_eq!(why_excluded("cpu.floor_freq"), None);
}

#[test]
fn the_frequency_floor_is_measured_on_a_quiet_machine_only() {
    assert_eq!(why_excluded("cpu.min_freq"), None);
    let ph = phases_for("cpu.min_freq", "CPU");
    assert_eq!(ph.len(), 1);
    assert!(ph[0].0 == Phase::Idle && ph[0].1.idle && ph[0].1.cpu, "idle power, frame time and game-loop power");
}

/// Rows the existing benchmarks see: at most two values each, none of them the live one, in a phase that fits.
#[test]
fn newly_measured_rows_have_few_values_and_a_phase() {
    let vals = |k: &str, live: &str| override_values(k, live, 32 << 20).unwrap_or_else(|| {
        let t = crate::tune::find(k).unwrap();
        generic_values(&t.kind, live, &[])
    });
    let more = ["cpu.wake_latency_ccd1", "cpu.min_perf_pct", "cpu.max_perf_pct", "cpu.epp_pcore", "cpu.epp_ecore", "kernel.yield_type",
                "kernel.sched_schedstats", "sched.feat_attach_age_load", "sched.feat_nontask_capacity", "sched.feat_lb_min", "sched.feat_ni_rate", "sched.feat_paranoid_avg"];
    for k in crate::effects::MEASURED.iter().chain(&more) {
        let t = crate::tune::find(k).unwrap();
        assert_eq!(why_excluded(k), None, "{k}");
        assert_eq!(crate::tune::home(k), "", "{k}: autotune drops the rows of the System tools pages");
        let live = crate::effects::of(k).and_then(|e| e.stock).unwrap_or("1");
        let v = vals(k, live);
        assert!(!v.is_empty() && v.len() <= 2 && !v.iter().any(|x| x == live), "{k}: {v:?}");
        assert!(!phases_for(k, t.group).is_empty(), "{k}");
        assert_eq!(phases_for(k, t.group)[0].0 == Phase::Io, io_key(k), "{k}");
    }
    assert_eq!(vals("thp.shmem_16k", "never"), ["within_size"], "always wastes memory this measurement does not see");
    for k in ["cpu.max_freq_ccd0", "cpu.max_freq_ccd1", "cpu.wake_latency_ccd1", "cpu.min_perf_pct"] {
        let ph = phases_for(k, "CPU");
        assert!(ph.len() == 1 && ph[0].0 == Phase::Idle, "{k}");
    }
    for k in ["wq.cpumask", "irq.affinity", "cpu.uncore_max_khz", "cpu.uncore_min_khz"] { assert_eq!(why_excluded(k), None, "{k}"); }
}

/// The grace-period wait and the small-file benchmarks join a session only for the rows that need them.
#[test]
fn rcu_and_small_file_rows_bring_their_own_benchmark() {
    for k in RCU_KEYS.iter().chain(FILE_KEYS) {
        let t = crate::tune::find(k).unwrap();
        assert_eq!(why_excluded(k), None, "{k}");
        let ph = phases_for(k, t.group);
        assert_eq!(ph.len(), 1, "{k}");
        let (phase, b) = ph[0];
        assert_eq!((phase, b.rcu, b.files, b.io), if rcu_key(k) { (Phase::Idle, true, false, false) } else { (Phase::Io, false, true, true) }, "{k}");
    }
    assert!(TUNABLES_WITHOUT_THEM.iter().all(|k| phases_for(k, "Storage").iter().all(|(_, b)| !b.rcu && !b.files)));
    assert_eq!(override_values("kernel.rcu_first_fqs", "3", 0).unwrap(), ["1", "6"]);
    assert_eq!(override_values("kernel.rcu_first_fqs", "0", 0).unwrap(), ["2"]);
    assert_eq!(override_values("kernel.rcu_next_fqs", "1", 0).unwrap(), ["2"], "0 is refused by the row");
    assert_eq!(override_values("fs.ext4_inode_readahead", "32", 0).unwrap(), ["128", "8"]);
}
/// The probe's heap has 64 or 448 empty, 192 shared and 32 swapped pages of 512 in a range: every tested value
/// decides at least one part differently from the live one.
#[test]
fn khugepaged_limits_are_measured_by_the_collapse_probe() {
    for k in COLLAPSE_KEYS {
        assert_eq!(why_excluded(k), None, "{k}");
        assert!(stepped(k), "{k}");
        let ph = phases_for(k, crate::tune::find(k).unwrap().group);
        assert_eq!((ph.len(), ph[0].0, ph[0].1.collapse), (1, Phase::Idle, true), "{k}");
    }
    for k in ["thp.khugepaged_defrag", "thp.khp_pages_to_scan", "thp.khp_scan_sleep_ms", "thp.khp_alloc_sleep_ms", "mm.ksm_run"] { assert!(excluded(k), "{k}"); }
    let v = |k: &str, live: &str| override_values(k, live, 0).unwrap();
    assert_eq!(v("thp.khp_max_ptes_none", "511"), ["0", "64"]);
    assert_eq!(v("thp.khp_max_ptes_none", "0"), ["64", "511"]);
    assert_eq!((v("thp.khp_max_ptes_shared", "256"), v("thp.khp_max_ptes_shared", "0")), (vec!["0".to_owned()], vec!["256".to_owned()]));
    assert_eq!((v("thp.khp_max_ptes_swap", "64"), v("thp.khp_max_ptes_swap", "0")), (vec!["0".to_owned()], vec!["64".to_owned()]));
}
/// The whole-machine switches, the real-time limit and the NVIDIA interrupts: few values, none of them risky.
#[test]
fn switches_and_the_real_time_limit_have_safe_values() {
    for k in SWITCH_KEYS.iter().chain(&["kernel.sched_rt_runtime_us", "irq.nvidia"]) {
        assert_eq!(why_excluded(k), None, "{k}");
        assert!(!phases_for(k, crate::tune::find(k).unwrap().group).is_empty(), "{k}");
    }
    assert!(excluded("sched.ext_mode") && excluded("cpu.ccd_park"));
    let v = |k: &str, live: &str| override_values(k, live, 0).unwrap();
    assert_eq!(v("kernel.sched_rt_runtime_us", "950000"), ["-1"]);
    assert_eq!((v("kernel.sched_rt_runtime_us", "-1"), v("kernel.sched_rt_runtime_us", "1000000")), (vec!["950000".to_owned()], vec!["950000".to_owned()]));
    assert!(v("kernel.sched_rt_runtime_us", "500000").is_empty(), "a limit of the user's own");
    assert_eq!(v("cpu.smt", "on"), ["off"]);
    assert!(v("cpu.smt", "off").is_empty(), "never switched on");
    let ph = phases_for("irq.nvidia", "Scheduler");
    assert_eq!((ph.len(), ph[0].0, ph[0].1.gpu), (1, Phase::Idle, true));
    assert!(stepped("kernel.sched_rt_runtime_us"), "no value between the limit and none");
}
const TUNABLES_WITHOUT_THEM: &[&str] = &["vm.dirty", "blk.scheduler", "disk.bdi_max_ratio", "vm.swappiness"];

/// 8 ms less in an action is a small gain, not a thousandfold one; and a session with these benchmarks puts
/// every other row on the same scale as one without.
#[test]
fn new_families_do_not_move_the_scale_of_other_rows() {
    let wait = |ms| s(&[(Metric::RcuWaitMs, ms)]);
    let e = metric_effects(&[wait(8.0), wait(8.1), wait(7.9)], &[wait(0.02), wait(0.03)])[&Metric::RcuWaitMs];
    assert!((0.06..0.09).contains(&e), "{e}");
    let load = |ns| s(&[(Metric::CollapseNs, ns)]);
    let e = metric_effects(&[load(10.0), load(10.1), load(9.9)], &[load(6.4), load(6.5)])[&Metric::CollapseNs];
    assert!((0.02..0.05).contains(&e), "a shorter page walk is a few percent of a load from memory: {e}");
    let mut fx: BTreeMap<Metric, f64> = [(Metric::WakeP99Us, 0.1), (Metric::GameTailMs, 0.0), (Metric::ReadMbs, 0.1), (Metric::WriteMbs, 0.0)].into();
    let before = fold(&fx);
    fx.extend([(Metric::RcuWaitMs, 0.0), (Metric::FileScanMs, 0.0), (Metric::SmallFilesMs, 0.0), (Metric::CollapseNs, 0.0)]);
    let after = fold(&fx);
    for (a, b) in [(before.lat, after.lat), (before.thr, after.thr)] { assert!((a.unwrap() - b.unwrap()).abs() < 1e-12, "{a:?} {b:?}"); }
}

/// Under load the ballast's spinners take the preferred die, so the probes would measure the other one.
#[test]
fn the_v_cache_preference_is_measured_on_a_quiet_machine_only() {
    assert_eq!(why_excluded("cpu.x3d_mode"), None);
    let ph = phases_for("cpu.x3d_mode", "CPU");
    assert_eq!(ph.len(), 1);
    assert!(ph[0].0 == Phase::Idle && ph[0].1.idle && ph[0].1.cpu, "power, game loop and cache loop");
    assert!(why_excluded("sched.itmt").is_some());
    for k in ["cpu.boost_ccd0", "cpu.boost_ccd1"] {
        assert_eq!(why_excluded(k), None);
        assert_eq!(phases_for(k, "CPU"), ph, "one die's boost: the spinners would fill both dies");
    }
}

/// Device rows with a power and a drive wake-up effect per value of the NVMe sleep limit.
fn nvme_rows(lat: f64) -> Vec<Row> {
    let cfgs: Vec<Cfg> = vec![vec![], vec![kv("pm.nvme_latency_us", "0")]];
    mk_rows(Phase::Dev, 24, 12, &cfgs, |_, cf| (if cf.is_empty() { [0.0, f64::NAN, 0.0, f64::NAN] } else { [lat, f64::NAN, -0.06, f64::NAN] }, PowerSrc::Battery, String::new(), f64::NAN))
}

#[test]
fn a_drives_wake_up_counts_next_to_its_power_by_the_storage_weight() {
    let mut c = Calibration { rows: nvme_rows(0.4), ..Default::default() };
    c.refs.insert("pm.nvme_latency_us".into(), "100000".into());
    let gain = |c: &Calibration, w: [f64; 4], io: f64| c.joint(w, Blend { load: 0.5, io })
        .map(|j| j.eval_diff(&[kv("pm.nvme_latency_us", "0")], &[kv("pm.nvme_latency_us", "100000")]).0);
    assert!(gain(&c, [1.0, 0.0, 1.0, 0.0], 1.0).unwrap() > 0.2, "a faster first read outweighs the watts");
    assert!(gain(&c, [1.0, 0.0, 1.0, 0.0], 0.0).unwrap() < 0.0, "storage does not matter: only the watts are left");
    assert!(gain(&c, [1.0, 0.0, 0.0, 0.0], 1.0).unwrap() > 0.2, "also for weights without power");
    let m = |io| c.get("pm.nvme_latency_us", "100000", "0", Blend { load: 0.5, io }).unwrap();
    assert!((m(0.5).lat.unwrap() - 0.5 * m(1.0).lat.unwrap()).abs() < 1e-9 && m(1.0).lat.unwrap() > 0.2);
    assert_eq!(m(0.5).pwr, m(1.0).pwr);
    // Rows of a version without the reading still give their power.
    c.rows.iter_mut().for_each(|r| r.y[0] = f64::NAN);
    c.invalidate();
    assert!(gain(&c, [1.0, 0.0, 1.0, 0.0], 1.0).unwrap() < 0.0);
}

#[test]
fn unattended_nvme_doses_never_let_a_drive_sleep_deeper_than_it_booted() {
    let v = |live: &str| override_values("pm.nvme_latency_us", live, 16 << 20).unwrap();
    assert_eq!(v("100000"), ["0", "10000"]);
    assert_eq!(v("500"), ["0"]);
    assert!(v("0").is_empty(), "sleep switched off at boot may be a workaround for a drive that fails to wake");
    assert!(v("mixed").is_empty() && v("any").is_empty());
}

#[test]
fn a_wifi_probe_is_kept_and_old_signatures_read_without_one() {
    let old = json!({"version": 11, "coupling": {"c": 0.5}, "rows": [], "keys": {}});
    let c = Calibration::from_json(&old);
    assert!(c.wifi.is_none() && c.coupling.is_some());
    let mut c = c;
    c.wifi = Some(json!({"adapter": "mt7925e", "lat": 0.4}));
    c.wifi_rows.insert("net.iwlwifi_uapsd".into(), json!({"adapter": "iwlwifi", "lat": 0.1}));
    assert_eq!(Calibration::from_json(&c.to_json()).wifi_rows, c.wifi_rows);
    assert_eq!(Calibration::from_json(&c.to_json()).wifi, c.wifi);
    assert_eq!(serde_json::from_slice::<Value>(&c.file_body().unwrap()).unwrap()["wifi"]["lat"], json!(0.4), "the file too");
}

#[test]
fn every_tunable_has_one_of_the_groups() {
    let mut seen = std::collections::BTreeSet::new();
    for t in crate::tune::TUNABLES { let g = group_of(t.key, t.group); assert!(GROUPS.contains(&g), "{}: {g}", t.key); seen.insert(g); }
    assert_eq!(seen.len(), GROUPS.len(), "a group no setting belongs to: {seen:?}");
    for (key, table, g) in [("kernel.sched_bore", "Scheduler", "bore"), ("cpu.idle_governor", "CPU", "idle"), ("vm.swappiness", "Memory", "memory"),
                            ("sched.migration_cost_ns", "Scheduler", "balance"), ("thp", "Memory", "thp"), ("cpu.boost", "CPU", "cpu")] { assert_eq!(group_of(key, table), g, "{key}"); }
}
#[test]
fn reference_scatter_pools_earlier_sessions_of_the_same_phase_and_source() {
    let mut c = Calibration::default();
    for (s, sd) in [(1, 2.0), (2, 4.0), (3, 6.0)] {
        c.note_baseline(json!({"sess": s, "phase": "idle", "src": "rapl", "bv": BENCH_VERSION, "m": {"wake p99": [100.0, sd], "alloc stalls": [0.0, 0.5]}}));
    }
    c.note_baseline(json!({"sess": 4, "phase": "idle", "src": "battery", "bv": BENCH_VERSION, "m": {"wake p99": [100.0, 50.0]}}));
    c.note_baseline(json!({"sess": 5, "phase": "load", "src": "rapl", "bv": BENCH_VERSION, "m": {"wake p99": [100.0, 50.0]}}));
    let sd = c.ref_log_sd_for(Phase::Idle, PowerSrc::Rapl, BENCH_VERSION);
    assert!((sd[&Metric::WakeP99Us] - 0.04).abs() < 1e-12, "median of the three rapl idle sessions: {sd:?}");
    assert!((sd[&Metric::StallsPerSec] - 0.5).abs() < 1e-12, "a counter at 0 is read against its offset");
    assert!(c.ref_log_sd_for(Phase::Io, PowerSrc::Rapl, IO_BENCH_VERSION).is_empty());
}
