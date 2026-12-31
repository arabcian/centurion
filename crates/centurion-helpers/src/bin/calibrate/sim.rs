//! Offline comparison on a synthetic, noisy machine: the same number of runs spent
//! (a) one knob at a time (reference vs candidate, keep what beats the margin) and
//! (b) by the sequential design (space-filling start, then runs chosen by decision doubt).
use super::*;
fn meta() -> Meta { Meta { src: calib::PowerSrc::Rapl, cx: String::new(), sd: Default::default() } }
use centurion_helpers::model::PhaseSet;

fn fac(k: &str, r: &str, v: &[&str]) -> Factor { Factor { key: k.into(), reference: r.into(), values: v.iter().map(|s| s.to_string()).collect() } }

/// True utility of a configuration: mains, a synergy, a cross-cluster synergy, a redundancy, an antagonism and harmful knobs.
/// Net utility of a configuration on a machine whose knobs matter (effects x2), minus the modesty cost of its changes.
pub fn net(cfg: &Cfg, fs: &[Factor]) -> f64 {
    2.0 * truth(cfg) + cfg.iter().map(|(k, v)| model::modest_cost(&fs.iter().find(|f| f.key == *k).unwrap().reference, v)).sum::<f64>()
}
pub fn truth(cfg: &Cfg) -> f64 {
    let on = |k: &str| cfg.iter().any(|(a, _)| a == k);
    let is = |k: &str, v: &str| cfg.iter().any(|(a, b)| a == k && b == v);
    let mut y = 0.0;
    if on("vm.a") { y += 0.05 }
    if on("vm.b") { y += 0.04 }
    if on("vm.a") && on("vm.b") { y += 0.08 }
    if is("vm.c", "2") { y += 0.03 }
    if is("vm.c", "4") { y += 0.06 }
    if on("cpu.a") { y += 0.05 }
    if on("cpu.b") { y += 0.03 }
    if on("cpu.a") && on("cpu.c") { y += 0.06 }
    if is("vm.c", "4") && on("cpu.a") { y += 0.05 }
    if on("vm.d") { y += 0.06 }
    if on("vm.e") { y += 0.06 }
    if on("vm.d") && on("vm.e") { y -= 0.06 }
    if on("cpu.d") { y -= 0.05 }
    if on("vm.f") { y -= 0.04 }
    if on("cpu.b") && on("cpu.e") { y -= 0.08 }
    if on("cpu.e") { y += 0.03 }
    y
}
pub fn factors() -> Vec<Factor> {
    vec![fac("vm.a", "0", &["1"]), fac("vm.b", "0", &["1"]), fac("vm.c", "1", &["2", "4"]), fac("vm.d", "0", &["1"]), fac("vm.e", "0", &["1"]), fac("vm.f", "0", &["1"]),
         fac("vm.g", "0", &["1"]), fac("vm.h", "0", &["1"]), fac("cpu.a", "0", &["1"]), fac("cpu.b", "0", &["1"]), fac("cpu.c", "0", &["1"]), fac("cpu.d", "0", &["1"]),
         fac("cpu.e", "0", &["1"]), fac("cpu.f", "0", &["1"]), fac("cpu.g", "0", &["1"]), fac("cpu.h", "0", &["1"])]
}
pub fn noisy(cfg: &Cfg, rng: &mut Rng, sd: f64) -> f64 { 2.0 * truth(cfg) + ((rng.unit() + rng.unit() + rng.unit() + rng.unit()) - 2.0) * sd * 1.7 }

fn one_at_a_time(fs: &[Factor], budget: usize, rng: &mut Rng, sd: f64, drift: f64) -> Cfg {
    let per = (budget / fs.len()).max(3);
    let mut cfg: Cfg = Vec::new();
    let mut n = 0usize;
    let mut run = |c: &Cfg, rng: &mut Rng| { n += 1; noisy(c, rng, sd) + drift * n as f64 };
    for f in fs {
        let nref = (per / (f.values.len() + 1)).max(1);
        let r: f64 = (0..nref + 1).map(|_| run(&Vec::new(), rng)).sum::<f64>() / (nref + 1) as f64;
        let mut best: Option<(f64, String)> = None;
        for v in &f.values {
            let c: Cfg = vec![(f.key.clone(), v.clone())];
            let m = (0..nref + 1).map(|_| run(&c, rng)).sum::<f64>() / (nref + 1) as f64 - r;
            if m + model::modest_cost(&f.reference, v) >= MARGIN && best.as_ref().map_or(true, |b| m > b.0) { best = Some((m, v.clone())); }
        }
        if let Some((_, v)) = best { cfg.push((f.key.clone(), v)); }
    }
    cfg
}

fn sequential(fs: &[Factor], budget: usize, rng: &mut Rng, sd: f64, drift: f64) -> (Cfg, usize) {
    let n_init = (budget as f64 * 0.55) as usize;
    // `drift` is a slow session trend per run (thermal or background load creeping up).
    let at = |runs: &[(Cfg, f64)]| drift * (runs.len() + 1) as f64;
    let mut runs: Vec<(Cfg, f64)> = vec![(Vec::new(), noisy(&Vec::new(), rng, sd) + drift)];
    for (i, c) in model::initial_design(fs, n_init, rng).into_iter().enumerate() {
        let y = noisy(&c, rng, sd) + at(&runs);
        runs.push((c, y));
        if i % 6 == 5 { let y = noisy(&Vec::new(), rng, sd) + at(&runs); runs.push((Vec::new(), y)); }
    }
    let rows = |runs: &[(Cfg, f64)]| -> Vec<model::Row> { runs.iter().enumerate().map(|(i, (c, y))| model::Row { cfg: c.clone(), y: [*y, f64::NAN, f64::NAN, f64::NAN], w: 1.0, sess: 1, pos: i as f64 / budget as f64, t: i as f64 * 6.0, tc: 0.0, budget: 0.0 }).collect() };
    let an_of = |runs: &[(Cfg, f64)], want: usize, rng: &mut Rng| -> Option<Analysis> {
        let ps = PhaseSet::build(fs.to_vec(), rows(runs))?;
        let fits = std::array::from_fn(|o| ps.fit_obj(o, None, 1));
        analyse(goal_models(&ps.space, &fits, Phase::Load), Phase::Load, fs, &[], want, 0, 6, rng, &Vec::new(), &Choice { cost: &|_| 1.0, heat: false, local_sensitivity: calibrate_flag("CENTURION_LOCAL_SENSITIVITY"), at: SEARCH_AT, own: None, by: BATCH_BY })
    };
    let mut last: Option<Cfg> = None;
    while runs.len() + 6 <= budget {
        let Some(an) = an_of(&runs, 5, rng) else { break };
        last = an.optima.iter().find(|o| o.0 == Goal::Gaming).map(|o| o.1.clone());
        if an.risk < 0.35 { break; }
        let picks = if an.picks.is_empty() { model::initial_design(fs, 5, rng) } else { an.picks };
        for c in picks { let y = noisy(&c, rng, sd) + at(&runs); runs.push((c, y)); }
        let y = noisy(&Vec::new(), rng, sd) + at(&runs);
        runs.push((Vec::new(), y));
    }
    let an = an_of(&runs, 0, rng).unwrap();
    (an.optima.iter().find(|o| o.0 == Goal::Gaming).map(|o| o.1.clone()).or(last).unwrap_or_default(), runs.len())
}

#[test]
fn sequential_design_beats_one_at_a_time_at_equal_runs() {
    let fs = factors();
    let best = {
        // exhaustive optimum of the truth (2^15 * 3 configurations is too many to matter: coordinate search with restarts)
        let mut rng = Rng::new(1);
        let mut top = f64::MIN;
        for _ in 0..60 {
            let mut c: Cfg = Vec::new();
            for f in &fs { if rng.unit() < 0.4 { c.push((f.key.clone(), f.values[rng.below(f.values.len())].clone())); } }
            loop {
                let mut imp = false;
                for f in &fs { for v in std::iter::once(f.reference.clone()).chain(f.values.iter().cloned()) {
                    let mut d: Cfg = c.iter().filter(|(k, _)| *k != f.key).cloned().collect();
                    if v != f.reference { d.push((f.key.clone(), v)); }
                    if net(&d, &fs) > net(&c, &fs) + 1e-12 { c = d; imp = true; }
                } }
                if !imp { break; }
            }
            top = top.max(net(&c, &fs));
        }
        top
    };
    let (mut new, mut old, mut used) = (0.0, 0.0, 0);
    let seeds = 4;
    for s in 0..seeds {
        let (c, n) = sequential(&fs, 100, &mut Rng::new(100 + s), 0.05, 0.0);
        new += net(&c, &fs) / seeds as f64; used += n;
        old += net(&one_at_a_time(&fs, n, &mut Rng::new(200 + s), 0.05, 0.0), &fs) / seeds as f64;
    }
    eprintln!("true optimum {best:.3} | sequential design {new:.3} | one at a time {old:.3} | runs {}", used / seeds as usize);
    assert!(new > old + 0.01, "design {new:.3} vs one-at-a-time {old:.3}");
    assert!(new > 0.5 * best, "design reaches at least half of the achievable gain: {new:.3} of {best:.3}");
}

/// Sensitivity to noise and budget (slow: `cargo test -- --ignored --nocapture sweep`).
#[test]
#[ignore]
fn sweep() {
    let fs = factors();
    for (sd, budget) in [(0.02, 60), (0.05, 60), (0.05, 100), (0.05, 160), (0.10, 100), (0.10, 160)] {
        let (mut new, mut old, mut nothing) = (0.0, 0.0, 0.0);
        let seeds = 3;
        for s in 0..seeds {
            let (c, n) = sequential(&fs, budget, &mut Rng::new(300 + s), sd, 0.0);
            new += net(&c, &fs) / seeds as f64;
            old += net(&one_at_a_time(&fs, n, &mut Rng::new(400 + s), sd, 0.0), &fs) / seeds as f64;
            nothing += net(&Vec::new(), &fs) / seeds as f64;
        }
        eprintln!("noise {sd:.2} budget {budget:>3}: design {new:+.3} | one at a time {old:+.3} | nothing {nothing:+.3}");
    }
}

#[test]
fn confirmation_order_sweep() {
    const SEEDS: u64 = 64;
    for n in [3, 4] {
        let candidates: Vec<Cfg> = (0..n).map(|i| vec![("vm.test".into(), i.to_string())]).collect();
        let truth = |i| MARGIN + if i < n / 2 { 0.0015 } else { -0.0015 };
        for reps in [2, 3] {
            for drift in [0.0, 0.001, 0.003] {
                let mut absolute_bias = [0.0; 2];
                let mut false_passes = [0; 2];
                for seed in 1..=SEEDS {
                    let orders = [vec![(0..n).collect::<Vec<_>>(); reps], confirm_order(n, reps, seed)];
                    for (mode, order) in orders.into_iter().enumerate() {
                        let mut rng = Rng::new(seed);
                        let mut rows = Vec::new();
                        let mut push = |cfg: &Cfg, effect: f64| {
                            let y = effect + drift * rows.len() as f64 + (rng.unit() - 0.5) * 0.0005;
                            rows.push(Row { cfg: cfg.clone(), y: [y, f64::NAN, f64::NAN, f64::NAN], w: 1.0, ..Default::default() });
                        };
                        let reference = Cfg::new();
                        push(&reference, 0.0);
                        for (r, repeat) in order.into_iter().enumerate() {
                            for i in repeat { push(&candidates[i], truth(i)); }
                            if r % 2 == 1 && r + 1 < reps { push(&reference, 0.0); }
                        }
                        push(&reference, 0.0);
                        for (i, cfg) in candidates.iter().enumerate() {
                            let (measured, cand, _) = confirmation_contrast(&rows, cfg, [1.0, 0.0, 0.0, 0.0]).unwrap();
                            assert!(confirmation_complete(&rows, cfg, reps, cand.n));
                            absolute_bias[mode] += (measured - truth(i)).abs();
                            false_passes[mode] += usize::from(truth(i) < MARGIN && measured >= MARGIN);
                        }
                    }
                }
                let comparisons = (SEEDS as usize * n) as f64;
                let negatives = (SEEDS as usize * (n - n / 2)) as f64;
                eprintln!("{n} candidates, {reps} repeats, drift {drift:.3}: fixed/alternating mean absolute bias {:?}, false pass rates {:?}",
                          absolute_bias.map(|x| x / comparisons), false_passes.map(|x| x as f64 / negatives));
                if reps == 2 && drift > 0.0 {
                    assert!(absolute_bias[1] < absolute_bias[0]);
                    assert_eq!(false_passes[1], 0);
                    if drift == 0.003 { assert!(false_passes[0] > 0); }
                }
            }
        }
    }
}

#[test]
fn confirmation_reserve_sweep() {
    const REPS: usize = 2;
    // Costs are in expected runs. The noisy estimate costs one more run per batch on average.
    for noisy_cost in [false, true] {
        let (mut cuts, mut unused) = ([0; 2], [0; 2]);
        let mut rng = Rng::new(71);
        for sample in 0..64 {
            let n = 1 + sample % Goal::ALL.len();
            let optima: Vec<_> = Goal::ALL.into_iter().enumerate().map(|(i, goal)|
                (goal, vec![("vm.test".into(), (i % n).to_string())], 0.05, 0.01)).collect();
            let mut batch_costs = [4; 8];
            if noisy_cost {
                for cost in &mut batch_costs { *cost += (3.0 * rng.unit()) as usize; }
            }
            let reserves = [confirmation_cost(Goal::ALL.len(), REPS), confirmation_reserve(&optima, REPS)];
            for (mode, reserve) in reserves.into_iter().enumerate() {
                let mut room: usize = 14 + sample % 10;
                for cost in batch_costs {
                    if room < 4 + reserve { break; }
                    room = room.saturating_sub(cost);
                }
                let reps = confirmation_reps(n, REPS, room);
                cuts[mode] += usize::from(reps < REPS);
                let used = if reps == 0 { 0 } else { confirmation_cost(n, reps) };
                unused[mode] += reserve.min(room).saturating_sub(used);
            }
        }
        eprintln!("noisy costs {noisy_cost}: fixed/adaptive confirmation cuts {:?}, unused reserved runs {unused:?}",
                  cuts.map(|x| x as f64 / 64.0));
        assert!(unused[1] < unused[0]);
        if !noisy_cost { assert_eq!(cuts, [0, 0]); }
    }
}

/// More seeds and a slow session drift (slow: `cargo test --release -- --ignored --nocapture drift_sweep`).
/// Prints the mean gain and the share of seeds where the design beats one at a time.
#[test]
#[ignore]
fn drift_sweep() {
    let fs = factors();
    let seeds = 12;
    for drift in [0.0, 0.001, 0.003] {
        let (mut new, mut old, mut wins) = (0.0, 0.0, 0);
        for s in 0..seeds {
            let (c, n) = sequential(&fs, 100, &mut Rng::new(500 + s), 0.05, drift);
            let (a, b) = (net(&c, &fs), net(&one_at_a_time(&fs, n, &mut Rng::new(600 + s), 0.05, drift), &fs));
            new += a / seeds as f64;
            old += b / seeds as f64;
            if a > b { wins += 1; }
        }
        eprintln!("drift {drift:.3}/run over {seeds} seeds: design {new:+.3} | one at a time {old:+.3} | design ahead in {wins}/{seeds}");
    }
}

#[test]
fn repeated_calibration_reduces_initial_design_only_with_coverage() {
    let fs = vec![fac("cpu.x", "base", &["1", "2"]), fac("vm.y", "off", &["on", "auto"])];
    assert_eq!(initial_design_count(40, 0.55, &fs, &[]), 22);
    let prior: Vec<Cfg> = (0..8).map(|i| vec![
        ("cpu.x".into(), if i % 2 == 0 { "1" } else { "2" }.into()),
        ("vm.y".into(), if i / 2 % 2 == 0 { "on" } else { "auto" }.into()),
    ]).collect();
    let prior: Vec<(Cfg, f64)> = prior.into_iter().map(|c| (c, 1.0)).collect();
    assert_eq!(initial_design_count(40, 0.55, &fs, &prior), 10);
    assert!(initial_design_count(40, 0.55, &fs, &prior[..4]) >= 10);
}

#[test]
fn preflight_checks_disk_traffic_in_every_phase() {
    let quiet = bench::Activity { irq_per_s: 100.0, disk_mb_s: 0.0, net_mb_s: 0.0, gpu_busy: None };
    assert!(preflight_quiet(0.2, &quiet));
    assert!(!preflight_quiet(0.8, &quiet), "foreign CPU above 0.6 cores");
    // No suite runs during preflight: foreign disk traffic is a disturbance, the storage phase included.
    let disk = bench::Activity { disk_mb_s: bench::DISK_MB_S * 2.0, ..quiet };
    assert!(!preflight_quiet(0.0, &disk));
}

#[test]
fn thermal_mixed_blocks_alternate_across_stages_and_skip_single_states() {
    let cool = vec![("vm.a".into(), "1".into())];
    let hot = vec![("vm.a".into(), "1".into()), ("ctx.heat".into(), "hot".into())];
    let input = vec![hot.clone(), cool.clone()];
    let mut next_hot = false;
    assert_eq!(thermal_block(input.clone(), false, &mut next_hot), vec![cool.clone(), hot.clone()]);
    assert!(!next_hot);
    assert_eq!(thermal_block(input.clone(), true, &mut next_hot), vec![cool.clone(), hot.clone()]);
    assert!(next_hot);
    assert_eq!(thermal_block(vec![cool.clone()], true, &mut next_hot), vec![cool.clone()]);
    assert_eq!(thermal_block(vec![hot.clone()], true, &mut next_hot), vec![hot.clone()]);
    assert!(next_hot, "single-state blocks cannot consume the opposite orientation");
    assert_eq!(thermal_block(input, true, &mut next_hot), vec![hot, cool]);
    assert!(!next_hot);
}

#[test]
fn thermal_order_summary_counts_only_bracketed_mixed_segments() {
    let cool = vec![("vm.a".into(), "1".into())];
    let hot = vec![("vm.a".into(), "1".into()), ("ctx.heat".into(), "hot".into())];
    let cfgs = [Vec::new(), cool.clone(), hot.clone(), Vec::new(), hot.clone(), cool.clone(),
                Vec::new(), cool.clone(), Vec::new(), hot, cool];
    let runs: Vec<_> = cfgs.into_iter().enumerate().map(|(i, cfg)| Run {
        cfg, s: Sample::new(), order: i, t: i as u64, w: 1.0, temp: None, budget: None, full: true
    }).collect();
    let q = thermal_order_summary(&runs).unwrap();
    assert_eq!(q["observed_mixed_segments"], json!(2));
    assert_eq!(q["hot_first"], json!(1));
    assert_eq!(q["cool_first"], json!(1));
    assert_eq!(q["mean_hot_minus_cool_position"], json!(0.0));
    assert_eq!(q["timed_segments"], json!(2));
    assert_eq!(q["mean_hot_minus_cool_end_s"], json!(0.0));
    assert!(q["mean_hot_minus_cool_start_c"].is_null());
    assert!(thermal_order_summary(&runs[..3]).is_none(), "no trailing reference");
}

/// Prespecified synthetic acceptance: equal configurations in both thermal states,
/// linear order drift, per-block offsets and bounded independent noise. Every two
/// opposite blocks form ONE contrast for the existing paired t interval.
#[test]
fn thermal_order_bias_acceptance() {
    const TRUTH: f64 = 0.02;
    const SEEDS: u64 = 64;
    const PAIRS: usize = 8;
    const NOISE: f64 = 0.0005;
    for drift in [-0.003, 0.0, 0.003] {
        let mut covered = 0;
        let mut bias = [0.0; 2];
        for seed in 1..=SEEDS {
            for (mode, alternate) in [false, true].into_iter().enumerate() {
                let mut rng = Rng::new(seed);
                let mut hot_first = false;
                let mut contrasts = Vec::new();
                for _ in 0..PAIRS {
                    let mut pair = 0.0;
                    for _ in 0..2 {
                        let mut configs: Vec<Cfg> = ["1", "2"].into_iter().flat_map(|v| {
                            let cool = vec![("vm.a".into(), v.into())];
                            let mut hot = cool.clone(); hot.push(("ctx.heat".into(), "hot".into()));
                            [cool, hot]
                        }).collect();
                        rng.shuffle(&mut configs);
                        let offset = (rng.unit() - 0.5) * 0.1;
                        let mut means = [0.0; 2];
                        for (pos, cfg) in thermal_block(configs, alternate, &mut hot_first).iter().enumerate() {
                            let hot = is_hot(cfg);
                            let effect = if cfg[0].1 == "1" { -0.04 } else { 0.04 };
                            let y = effect + if hot { TRUTH } else { 0.0 };
                            means[usize::from(hot)] += (y + offset + drift * pos as f64 + (rng.unit() - 0.5) * NOISE) / 2.0;
                        }
                        pair += (means[1] - means[0]) / 2.0;
                    }
                    contrasts.push(pair);
                }
                let p = paired_stats(&contrasts).unwrap();
                assert_eq!(p.n, PAIRS);
                let err = (p.mean - TRUTH).abs();
                bias[mode] += err / SEEDS as f64;
                if alternate {
                    assert!(err <= NOISE + 1e-12, "seed {seed}, drift {drift}: {err}");
                    covered += usize::from(p.lo <= TRUTH && TRUTH <= p.hi);
                } else if drift != 0.0 {
                    assert!(err >= 2.0 * drift.abs() - NOISE - 1e-12);
                }
            }
        }
        let cover = covered as f64 / SEEDS as f64;
        eprintln!("thermal order drift {drift:+.3}: fixed/alternating mean absolute bias {bias:?}, alternating 95% CI coverage {cover:.3}");
        // Fixed before execution; no threshold tune to fit realized seeds.
        assert!(cover >= 0.85, "95% CI coverage fell below 0.85 at drift {drift}: {cover}");
        if drift != 0.0 { assert!(bias[1] < bias[0]); }
    }
}

#[test]
fn cool_gate_waits_longer_only_right_after_a_heat_soak() {
    assert_eq!(cool_gate(Phase::Load, false), (4.0, 8.0));
    assert_eq!(cool_gate(Phase::Dev, false), (2.0, 15.0));
    assert_eq!(cool_gate(Phase::Idle, true), (4.0, 30.0));
    assert_eq!(cool_gate(Phase::Dev, true), (2.0, 30.0));
}

#[test]
fn rows_from_runs_are_signed_clipped_and_robust() {
    let s = |wake: f64, bw: f64, w: f64| -> Sample { [(Metric::WakeP99Us, wake), (Metric::MemBwGbs, bw), (Metric::PkgW, w)].into_iter().collect() };
    let mut runs: Vec<Run> = (0..3).map(|i| Run { cfg: Vec::new(), s: s(100.0, 50.0, 10.0), order: i, t: 100 + i as u64, w: 1.0, temp: None, budget: None, full: true }).collect();
    runs.push(Run { cfg: vec![("k".into(), "1".into())], s: s(80.0, 55.0, 9.0), order: 3, t: 110, w: 1.0, temp: None, budget: None, full: true });     // all better
    runs.push(Run { cfg: vec![("k".into(), "2".into())], s: s(100.0, 500.0, 10.0), order: 4, t: 120, w: 0.4, temp: None, budget: None, full: true });  // absurd outlier on bandwidth, busy machine
    let rows = compute_rows(&runs, Phase::Load, 7, "7.0", 10, &meta());
    assert_eq!(rows.len(), 5);
    let ok = &rows[3];
    assert!(ok.y[0] > 0.2 && ok.y[1] > 0.05 && ok.y[2] > 0.05, "lower latency/power and higher bandwidth are +: {:?}", ok.y);
    assert!((rows[4].y[1] - 0.5).abs() < 1e-9, "one wild metric is clipped, not allowed to dominate: {:?}", rows[4].y);
    assert!(rows[0].y[0].abs() < 1e-9 && rows[3].pos > rows[0].pos);
    assert!(rows[4].t == 120 && rows[4].w == 0.4 && rows[4].bv == calib::BENCH_VERSION, "each row keeps its run's time, weight and bench version");
    assert!(compute_rows(&runs[..3], Phase::Load, 7, "", 10, &meta()).is_empty(), "too few runs: nothing stored");
}
