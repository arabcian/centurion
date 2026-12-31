//! Whole-preset A/B check: what a preset changes together, against what was in effect before.

use super::*;

/// Settings a verification never writes: CPUs offlined, driver switches, firmware limits, radios.
const NOT_IN_VERIFY: &[&str] = &["cpu.smt", "cpu.ccd_park", "cpu.pstate_status", "cpu.intel_pstate_status", "sched.ext", "sched.ext_mode", "irq.affinity", "wq.cpumask",
    "rf.wlan", "rf.bluetooth", "rf.wwan", "pm.mem_sleep", "cpu.rapl_pl1", "cpu.rapl_pl2", "cpu.tcc_offset", "net.wol"];

fn validate_verify_name(name: &str) -> Result<(), String> {
    if name.is_empty() || name.len() > 64 || !name.chars().all(|c| c.is_ascii_alphanumeric() || " _-.".contains(c)) || name.starts_with('.') { return Err(format!("invalid preset name '{name}'")); }
    Ok(())
}

fn read_verify_preset(name: &str) -> Result<Value, String> {
    validate_verify_name(name)?;
    let text = centurion_helpers::read_root_file(&format!("/etc/centurion/presets/{name}.json"), 256 * 1024)
        .ok_or_else(|| format!("preset \"{name}\" is not in the approved store (/etc/centurion/presets): save it in the GUI first"))?;
    serde_json::from_str(&text).map_err(|e| e.to_string())
}

/// How a preset's value stands against the machine now.
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub(super) enum Standing { InEffect, Differs, Unknown }

/// A value the verification may not write counts as in effect only when every target it would be
/// written to already reads as it: a summary of several files is not enough where nothing gets tested.
fn standing(t: &'static tune::Tunable, val: &str) -> Standing {
    if tune::missing(t) { return Standing::Unknown; }
    let live = tune::current(t);
    if !NOT_IN_VERIFY.contains(&t.key) { return if live.as_deref() == Some(val) { Standing::InEffect } else { Standing::Differs }; }
    if live.is_none() { return Standing::Unknown; }
    match tune::plan(t, val) {
        Ok(plan) if !plan.is_empty() => {
            let read: Vec<Option<bool>> = plan.iter().map(|(f, data)| tune::baseline_value(t, f).map(|x| tune::same_value(t, &x, data))).collect();
            if read.iter().any(Option::is_none) { Standing::Unknown } else if read.iter().all(|r| *r == Some(true)) { Standing::InEffect } else { Standing::Differs }
        }
        _ => Standing::Unknown,
    }
}

/// Resolve the same tunables, live-value differences and scope restrictions for both verify modes.
fn verification_cfg(name: &str, values: &serde_json::Map<String, Value>, with_io: bool) -> Result<(Cfg, Vec<String>), String> {
    verification_cfg_with(name, values, with_io, &standing)
}
pub(super) fn verification_cfg_with(name: &str, values: &serde_json::Map<String, Value>, with_io: bool,
                         standing: &dyn Fn(&'static tune::Tunable, &str) -> Standing) -> Result<(Cfg, Vec<String>), String> {
    let mut cfg: Cfg = Vec::new();
    let mut skipped = Vec::new();
    for (k, x) in values {
        let val = match x { Value::String(s) => s.clone(), o => o.to_string() };
        let Some(t) = tune::find(k) else { skipped.push(k.clone()); continue };
        // A value already in effect changes nothing, so nothing about it is left unverified, also
        // when the verification may not write that setting.
        match standing(t, &val) {
            Standing::InEffect => {}
            Standing::Differs if !NOT_IN_VERIFY.contains(&k.as_str()) => cfg.push((k.clone(), val)),
            _ => skipped.push(k.clone()),
        }
    }
    if cfg.is_empty() {
        return Err(if skipped.is_empty() { format!("\"{name}\" changes nothing here (all its values are live already)") }
                   else { format!("\"{name}\" changes nothing a verification can measure; not verifiable here: {}", skipped.join(", ")) });
    }
    if cfg.iter().any(|(k, _)| tune::find(k).is_some_and(tune::scoped_storage)) {
        return Err("per-device workload binding is not implemented; storage target Apply authorization unavailable".into());
    }
    if cfg.iter().any(|(k, _)| calib::dev_key(k)) {
        return Err("device workload verification is not implemented; no Apply authorization can be issued".into());
    }
    if cfg.iter().any(|(k, _)| calib::io_key(k)) && !with_io {
        return Err("storage/dirty settings require explicit --io verification".into());
    }
    Ok((cfg, skipped))
}

/// Whether a configuration changes a row of the given kind: its own benchmark joins the runs.
pub(super) fn measures(cfg: &[(String, String)], kind: fn(&str) -> bool) -> bool { cfg.iter().any(|(k, _)| kind(k)) }

/// The settings of a verified preset that also act in a phase the verification did not measure (memory
/// settings under load, the dirty window on the disk): its verdict says nothing about that part.
/// `phases` is empty for a setting no benchmark phase covers at all.
pub(super) fn unmeasured_effects(cfg: &Cfg, measured: &[Phase]) -> Vec<Value> {
    cfg.iter().filter_map(|(k, _)| {
        let key = if k.starts_with("vm.dirty_") { "vm.dirty" } else if k == "thp.enabled" { "thp" } else { k.as_str() };
        let acts: Vec<Phase> = calib::phases_for(key, tune::find(k).map_or("", |t| t.group)).into_iter().map(|p| p.0).collect();
        let missing: Vec<&str> = acts.iter().filter(|p| !measured.contains(p)).map(|p| p.name()).collect();
        (acts.is_empty() || !missing.is_empty()).then(|| json!({"key": k, "phases": missing}))
    }).collect()
}

/// A separate, deliberately narrow CLI: no managed, storage, load, Apply or calibration options.
pub(super) fn race_options(args: &[String]) -> Result<(Vec<String>, Goal, usize), String> {
    let mut opts = BTreeMap::new();
    if args.len() % 2 != 0 { return Err("race requires option/value pairs".into()); }
    for pair in args.chunks_exact(2) {
        if !["--verify-race", "--goal", "--rounds"].contains(&pair[0].as_str())
            || opts.insert(pair[0].as_str(), pair[1].as_str()).is_some() {
            return Err("race accepts only --verify-race, --goal and optional --rounds, once each".into());
        }
    }
    let names: Vec<String> = opts.get("--verify-race").ok_or("missing race candidates")?
        .split(',').map(str::to_owned).collect();
    if !(2..=4).contains(&names.len()) { return Err("race needs 2 to 4 distinct preset names".into()); }
    for (i, name) in names.iter().enumerate() {
        validate_verify_name(name)?;
        if names[..i].contains(name) { return Err("duplicate race candidate".into()); }
    }
    let goal = opts.get("--goal").and_then(|g| Goal::parse(g)).ok_or("race needs one explicit goal (not all)")?;
    let rounds = match opts.get("--rounds") {
        Some(n) => n.parse::<usize>().map_err(|_| "race rounds must be 3..12")?,
        None => 6,
    };
    if !(SEQ_MIN..=12).contains(&rounds) { return Err("race rounds must be 3..12".into()); }
    Ok((names, goal, rounds))
}

/// Rotate starting candidates and reverse every second round. Each candidate still gets its own
/// ABBA/BAAB block against the live reference; no reference from another candidate fills a slot.
pub(super) fn race_order(active: &[usize], round: usize) -> Vec<usize> {
    let mut order = active.to_vec();
    if !order.is_empty() { let k = (round / 2) % order.len(); order.rotate_left(k); }
    if round % 2 != 0 { order.reverse(); }
    order
}

pub(super) fn race_alpha(candidates: usize, rounds: usize) -> f64 {
    // Every original candidate vs reference, plus every original candidate pair, at every look
    // (including the last). Keep the denominator fixed after an elimination.
    SEQ_ALPHA / ((candidates * (candidates + 1) / 2) * (rounds - SEQ_MIN + 1)) as f64
}

pub(super) fn race_ci(d: &[f64], alpha: f64) -> Option<(f64, f64)> {
    if d.len() < SEQ_MIN { return None; }
    let p = paired_stats(d)?;
    let h = t_crit(p.n - 1, alpha) * p.se;
    (h.is_finite() && (p.mean - h).is_finite() && (p.mean + h).is_finite())
        .then_some((p.mean - h, p.mean + h))
}

/// Compute all eliminations from the same look. None as the reason means worse than reference.
/// A contender can eliminate another only with a positive reference CI and a positive paired
/// head-to-head CI on the very same rounds. A tie or incomplete contrast never eliminates.
pub(super) fn race_eliminations(d: &[Vec<f64>], active: &[usize], alpha: f64) -> Vec<(usize, Option<usize>)> {
    let mut out = Vec::new();
    for &i in active {
        if race_ci(&d[i], alpha).is_some_and(|(_, hi)| hi < 0.0) {
            out.push((i, None));
            continue;
        }
        for &j in active {
            if i == j || d[i].len() != d[j].len()
                || !race_ci(&d[j], alpha).is_some_and(|(lo, _)| lo > 0.0) { continue; }
            let delta: Vec<f64> = d[j].iter().zip(&d[i]).map(|(b, a)| b - a).collect();
            if race_ci(&delta, alpha).is_some_and(|(lo, _)| lo > 0.0) {
                out.push((i, Some(j)));
                break;
            }
        }
    }
    out
}

fn race_vocabulary(r: &Run) -> Vec<Metric> {
    Metric::ALL.into_iter().filter(|m| r.s.get(m).is_some_and(|v| v.is_finite() && *v + m.eps() > 0.0)).collect()
}

/// Diagnostic race, not a verification receipt. The usual Runner owns all writes and recovery.
/// Work is capped at 4 * candidates * rounds full idle runs; no race-level retry or incomplete block.
pub(super) fn verify_race(cal: &Calibration, ctx: &Ctx, names: &[String], goal: Goal, rounds: usize,
               rate: u64, ram: u64, kernel: &str) -> Result<String, String> {
    let mut candidates: Vec<(Cfg, serde_json::Map<String, Value>, Value)> = Vec::new();
    for name in names {
        let preset = read_verify_preset(name)?;
        let values = preset["values"].as_object().ok_or("preset has no values object")?;
        let (mut cfg, skipped) = verification_cfg(name, values, false)?;
        if !skipped.is_empty() { return Err(format!("{name}: unsupported keys: {}", skipped.join(", "))); }
        cfg.sort();
        if candidates.iter().any(|(c, _, _)| c == &cfg) { return Err("race candidates have identical live changes".into()); }
        if let Some((first, _, _)) = candidates.first() {
            if !first.iter().map(|(k, _)| k).eq(cfg.iter().map(|(k, _)| k)) {
                return Err("race candidates must change the same tunable keys".into());
            }
        }
        let baseline = centurion_helpers::abverify::baseline(values)?;
        candidates.push((cfg, values.clone(), baseline));
    }
    let measured_context = centurion_helpers::calctx::capture(None);
    let boot = centurion_helpers::bootguard::boot_id();
    let check_context = || -> Result<(), String> {
        if boot.is_empty() || centurion_helpers::bootguard::boot_id() != boot
            || measured_context["power"] != (if ctx.battery { "battery" } else { "ac" })
            || centurion_helpers::calctx::capture(None) != measured_context {
            return Err("race measurement context changed or is unknown".into());
        }
        for (_, values, baseline) in &candidates {
            if centurion_helpers::abverify::baseline(values)? != *baseline { return Err("race baseline changed".into()); }
        }
        Ok(())
    };
    check_context()?;
    let ph = Phase::Idle;
    let weights = Weights::for_goal(goal);
    let wts = phase_weights(weights, ph);
    let meta = Meta::new(cal, if ctx.battery { calib::PowerSrc::Battery } else { calib::PowerSrc::Rapl }, ctx.cx.clone());
    let bs = Benches { cpu_mem: true, cpu: true, idle: true, rcu: candidates.iter().any(|(c, ..)| measures(c, calib::rcu_key)),
                       collapse: candidates.iter().any(|(c, ..)| measures(c, calib::collapse_key)),
                       gpu: candidates.iter().any(|(c, ..)| measures(c, calib::gpu_key)), ..Default::default() };
    let mut rn = Runner::new(ctx, rate, ram);
    let none: Cfg = Vec::new();
    let sess = now() + 7;
    let alpha = race_alpha(names.len(), rounds);
    let mut active: Vec<usize> = (0..names.len()).collect();
    let mut diffs = vec![Vec::new(); names.len()];
    let mut scale = None;
    let mut vocabulary = None;
    let mut completed = 0;
    let result = (|| -> Result<(), String> {
        for round in 0..rounds {
            check_context()?;
            let order = race_order(&active, round);
            let mut runs = Vec::new();
            for &i in &order {
                let cfg = &candidates[i].0;
                let block = if round % 2 == 0 { [&none, cfg, cfg, &none] } else { [cfg, &none, &none, cfg] };
                for c in block {
                    if STOP.load(Ordering::SeqCst) { return Err("interrupted".into()); }
                    let done = rn.run(ph, bs, c, "(verify race)").map_err(|e| e.text)?;
                    let Some(Done { s, oom: false, w, t, temp, budget }) = done else {
                        return Err("race stopped: dropped, refused or OOM run".into());
                    };
                    if !rn.oom_uncertain.is_empty() || rn.power_waits != 0 || rn.power_lost {
                        return Err("race stopped: OOM uncertainty or power transition".into());
                    }
                    let run = Run { cfg: c.clone(), s, order: runs.len(), t, w, temp, budget, full: true };
                    let v = race_vocabulary(&run);
                    if v.is_empty() || vocabulary.as_ref().is_some_and(|first| first != &v) {
                        return Err("race stopped: inconsistent metric coverage".into());
                    }
                    vocabulary.get_or_insert(v);
                    runs.push(run);
                }
                check_context()?;
            }
            // A common scale for all candidates, frozen at the first complete round so that
            // eliminating candidates cannot change utility weights, clipping or metric coverage.
            let scale = scale.get_or_insert_with(|| row_scale(&runs, ph, &meta));
            for (&i, block) in order.iter().zip(runs.chunks_exact(4)) {
                let rows = rows_on(scale, block, ph, sess, kernel, runs.len(), &meta);
                if rows.iter().any(|r| (0..4).any(|o| wts[o] != 0.0 && !r.y[o].is_finite())) {
                    return Err("race stopped: weighted objective missing".into());
                }
                let tags = (0..4).map(|pos| (round, pos)).collect();
                let utility = vruns(&[(ph, rows, tags)], weights);
                let d = block_diffs(joint_utility(&utility).into_iter());
                if d.len() != 1 { return Err("race stopped: incomplete paired block".into()); }
                diffs[i].push(d[0]);
            }
            completed += 1;
            if completed < SEQ_MIN { continue; }
            for (i, by) in race_eliminations(&diffs, &active, alpha) {
                let reason = by.map_or("reference", |j| names[j].as_str());
                eprintln!("race round {completed}: eliminated {:?} (worse than {reason})", names[i]);
                active.retain(|&j| j != i);
            }
            if active.is_empty() || (active.len() == 1 && race_ci(&diffs[active[0]], alpha).is_some_and(|(lo, _)| lo > 0.0)) { break; }
        }
        Ok(())
    })();
    let restoration = rn.restore_settled();
    reset_probe_state();
    if let Some(b) = rn.ballast.take() { b.stop(); }
    restoration.map_err(|e| e.text)?;
    result?;
    if STOP.load(Ordering::SeqCst) { return Err("interrupted".into()); }
    check_context()?;
    let runs = rn.runs;
    let mut summary = format!("race: {completed}/{rounds} rounds, {runs}/{} full idle runs (fixed schedule), per-contrast alpha {alpha:.6}\n",
        4 * names.len() * rounds);
    for (i, name) in names.iter().enumerate() {
        let state = if active.contains(&i) { "remaining" } else { "eliminated" };
        let ci = race_ci(&diffs[i], alpha).map_or("unavailable".to_owned(), |(lo, hi)| format!("[{lo:+.4}, {hi:+.4}]"));
        summary.push_str(&format!("  {name}: {} blocks, {state}, reference decision CI {ci}\n", diffs[i].len()));
    }
    if active.len() == 1 && race_ci(&diffs[active[0]], alpha).is_some_and(|(lo, _)| lo > 0.0) {
        summary.push_str(&format!("Recommended survivor: {:?}\n", names[active[0]]));
    } else {
        summary.push_str("No uniquely supported positive survivor.\n");
    }
    summary.push_str("Diagnostic only: no Apply authorization, verify the selected preset separately.");
    Ok(summary)
}

/// The goal a preset is verified for when none is given: the one its name says, else desktop use.
fn goal_of_name(name: &str) -> Goal {
    let n = name.to_lowercase();
    [("gam", Goal::Gaming), ("throughput", Goal::Throughput), ("compile", Goal::Throughput), ("power", Goal::PowerSave), ("battery", Goal::PowerSave)]
        .iter().find(|(p, _)| n.contains(p)).map_or(Goal::Desktop, |x| x.1)
}

/// The reference runs are the live state. Their rows may join the design log only when that state
/// is the calibration's reference for every knob the idle model holds: a knob whose live value
/// drifted from it (a new kernel default, a tool) would turn every row into a measurement against
/// another baseline under the old labels.
fn drifted_references(cal: &Calibration, ctx: &Ctx) -> Vec<String> {
    cal.refs.keys().filter(|k| !calib::io_key(k) && !calib::dev_key(k))
        .filter(|k| match (live_label(k, ctx.disk.as_deref()), cal.ref_for(k, &ctx.cx)) { (Some(v), Some(r)) => v != r, _ => false }
            // Here the reference runs are the live state: CCDs that differ are no single value.
            || (*k == EPP_DIES_KEY && dies_epp().is_some_and(|[a, b]| a != b)))
        .cloned().collect()
}

type RowsOf = Vec<(Phase, Vec<Row>, Vec<(usize, usize)>)>;

/// What a verification measures: `cfg` against the boot state in ABBA blocks, `phases[0]` being the main phase.
struct Verification<'a> { cfg: &'a Cfg, phases: &'a [Phase], weights: Weights, rounds: usize, sequential: bool, sess: u64, kernel: &'a str, meta: &'a Meta }

struct Blocks {
    runs: BTreeMap<usize, Vec<Run>>,
    /// (round, ABBA position) of every run kept, per phase: a run that drops out must not shift the pairing.
    tags: BTreeMap<usize, Vec<(usize, usize)>>,
    /// An error that ended the runs (the power source gone, the ballast braked for good, the write
    /// budget, runs thrown away in a row): the blocks measured so far are still reported and kept.
    /// It used to leave through `?`: twenty minutes of complete ABBA blocks went without a word.
    ended: Option<PhaseError>,
    /// OOM kills per side [boot state, preset]: the run is not kept (its figures are the kill's), but
    /// the kill is evidence - it used to vanish without a word, and the preset could still pass.
    ooms: [usize; 2],
    decided_at: Option<usize>,
}

impl Verification<'_> {
    /// How often the sequential rule looks at the result.
    fn looks(&self) -> usize { self.rounds.saturating_sub(SEQ_MIN - 1).max(1) }

    /// Rows of every phase with their (round, position) tags.
    fn rows(&self, runs: &BTreeMap<usize, Vec<Run>>, tags: &BTreeMap<usize, Vec<(usize, usize)>>) -> RowsOf {
        self.phases.iter().map(|&ph| {
            let rs = runs.get(&ph.idx()).map(Vec::as_slice).unwrap_or_default();
            (ph, compute_rows(rs, ph, self.sess, self.kernel, rs.len(), self.meta), tags_of(tags, ph.idx()))
        }).collect()
    }

    fn measure(&self, rn: &mut Runner, bs: Benches) -> Blocks {
        let none: Cfg = Vec::new();
        let mut runs: BTreeMap<usize, Vec<Run>> = BTreeMap::new();
        let mut tags: BTreeMap<usize, Vec<(usize, usize)>> = BTreeMap::new();
        let mut decided_at = None;
        let mut ended: Option<PhaseError> = None;
        let mut ooms = [0usize; 2];
        'r: for r in 0..self.rounds {
            centurion_helpers::caljob::session((r + 1) as u64);
            let order: [&Cfg; 4] = if r % 2 == 0 { [&none, self.cfg, self.cfg, &none] } else { [self.cfg, &none, &none, self.cfg] };
            for (pos, c) in order.into_iter().enumerate() {
                for ph in self.phases {
                    // Interrupted is interrupted wherever the key press lands: between runs it used to leave
                    // `ended` empty, and a verification stopped there could be recorded as passed.
                    if STOP.load(Ordering::SeqCst) { ended = Some(PhaseError::interrupted()); break 'r; }
                    centurion_helpers::caljob::phase(ph.name());
                    let done = match rn.run(*ph, bs, c, "(verify)") {
                        Ok(d) => d,
                        Err(e) => { eprintln!("\nverify ended early: {e}"); ended = Some(e); break 'r; }
                    };
                    if let Some(Done { oom: true, .. }) = done {
                        let side = usize::from(!c.is_empty());
                        ooms[side] += 1;
                        eprintln!("\nOOM kill during a {} run ({} phase): run not kept{}", if side == 1 { "preset" } else { "boot-state" }, ph.name(),
                                  if side == 1 { " - the verification cannot pass" } else { "" });
                    }
                    if let Some(Done { s, oom: false, w, t, temp, budget }) = done {
                        let e = runs.entry(ph.idx()).or_default();
                        let order = e.len();
                        e.push(Run { cfg: c.clone(), s, order, t, w, temp, budget, full: true });
                        tags.entry(ph.idx()).or_default().push((r, pos));
                    }
                }
            }
            // Sequential: after every block from the third, stop once the goal's interval at the per-look
            // level (Bonferroni over the looks the rounds allow) excludes 0.
            if self.sequential && r + 1 >= SEQ_MIN && r + 1 < self.rounds {
                if !verification_coverage(&runs, self.phases, self.weights, r + 1) { continue; }
                let observed = self.rows(&runs, &tags);
                let d = block_diffs(joint_utility(&vruns(&observed, self.weights)).into_iter());
                if d.len() == r + 1 && seq_decided(&d, self.looks()) { decided_at = Some(r + 1); eprintln!("\ndecided after {} ABBA block(s): stopping", r + 1); break; }
            }
        }
        Blocks { runs, tags, ended, ooms, decided_at }
    }
}

/// `looks`: the sequential rule's number of looks, None when every round was measured.
fn print_gains(name: &str, goal: Goal, objectives: &serde_json::Map<String, Value>, gain: Option<&Paired>, (lo, hi): (f64, f64), others: &[(Goal, Option<Paired>)], looks: Option<usize>) {
    println!("\nverify \"{name}\" for {}: {} ABBA block(s), gains as paired B-A differences per block:", goal.label(), gain.map_or(0, |g| g.n));
    for (k, x) in objectives { println!("  {k:<16} {:+6.1} % ± {:.1}", x[0].as_f64().unwrap_or(0.0) * 100.0, x[1].as_f64().unwrap_or(0.0) * 100.0); }
    match gain {
        Some(g) => println!("  weighted gain    {:+.3} ± {:.3} ({} CI {lo:+.3} .. {hi:+.3}, t with {} df)  -> {}",
                            g.mean, g.se, looks.map_or("95 %".into(), |n| format!("sequential, {n} look(s) at {:.2} %", 100.0 * SEQ_ALPHA / n as f64)), g.n - 1,
                            if lo > 0.0 { "better than the boot state" } else if hi < 0.0 { "WORSE than the boot state" } else { "no credible difference" }),
        None => println!("  weighted gain    not measurable: fewer than two complete ABBA blocks"),
    }
    for (g, p) in others {
        match p { Some(p) => println!("  {:<16} {:+.3} ± {:.3} (95 % CI {:+.3} .. {:+.3})", g.key(), p.mean, p.se, p.lo, p.hi),
                  None => println!("  {:<16} not measurable", g.key()) }
    }
}

fn print_unmeasured(unmeasured: &[Value], changes: usize) {
    if !unmeasured.is_empty() {
        println!("  not covered      {} of {} change(s) also act where nothing was measured: {}", unmeasured.len(), changes,
                 unmeasured.iter().map(|u| format!("{} ({})", u["key"].as_str().unwrap_or("?"),
                     match u["phases"].as_array() { Some(p) if !p.is_empty() => p.iter().filter_map(Value::as_str).collect::<Vec<_>>().join(", "), _ => "no benchmark".into() })).collect::<Vec<_>>().join(", "));
    }
}

/// `--verify PRESET`: the whole preset against the boot state, ABBA-interleaved (drift cancels),
/// on the idle benchmarks (and the storage suite with --io). Reports the measured gain per
/// objective and for the goal, next to what the joint model predicted for the preset's
/// calibrated part; keeps the result in the signature, and the runs as design rows when every
/// change is a calibrated knob.
#[allow(clippy::too_many_arguments)]
pub(super) fn verify_main(cal: &mut Calibration, ctx: &Ctx, name: &str, rounds: usize, with_io: bool, goal: Option<String>, overrides: &Value, rate: u64, ram: u64, kernel: &str,
               load: bool, sequential: bool, require_improvement: bool) -> Result<(), PhaseError> {
    validate_verify_name(name)?;
    let v: Value = if centurion_helpers::caljob::managed_child() {
        let snapshot = centurion_helpers::caljob::verification_preset(name)?;
        if goal.as_deref() != snapshot["goal"].as_str() || overrides != &snapshot["weights"]
            || rounds != 4 || with_io || load || sequential || require_improvement {
            return Err("managed verification options differ from the authorized snapshot".into());
        }
        snapshot
    } else {
        read_verify_preset(name)?
    };
    let preset_values = v["values"].as_object().ok_or_else(|| "preset has no values object".to_string())?;
    let (cfg, skipped) = verification_cfg(name, preset_values, with_io)?;
    let measured_context = centurion_helpers::calctx::capture(None);
    let verification_baseline = if skipped.is_empty() { centurion_helpers::abverify::baseline(preset_values).ok() } else { None };

    // `--goal all`: every goal's gain from the same runs; the preset's own goal (from its name) decides
    // the sequential stop and the model check.
    let all_goals = goal.as_deref() == Some("all");
    if let Some(g) = goal.as_deref() {
        if g != "all" && Goal::parse(g).is_none() { return Err(format!("unknown verification goal {g}").into()); }
    }
    let goal = goal.as_deref().and_then(Goal::parse).unwrap_or_else(|| goal_of_name(name));
    if with_io && ctx.disk.is_none() { return Err("IO verification requested but no eligible disk is available".into()); }
    let boot = centurion_helpers::bootguard::boot_id();
    if boot.is_empty() { return Err("verification requires a known boot identity".into()); }
    let weights = Weights::for_goal(goal).with_overrides(overrides);
    let mut rounds = rounds.clamp(2, 12);
    // Every round holds four storage runs: known before the first one whether today's write limit allows them.
    if with_io {
        let mut probe = Runner::new(ctx, rate, ram);
        probe.io_legacy = cal.io_days.clone();
        let fit = probe.io_left() / 4;
        if fit < rounds.min(SEQ_MIN) {
            return Err(format!("the daily write limit leaves room for {fit} round(s) with storage runs ({} written today): raise --io-budget, leave out --io, or verify tomorrow", io_used(probe.io_written_today(), ctx.io_budget)).into());
        }
        if fit < rounds { eprintln!("the daily write limit allows {fit} of {rounds} round(s)"); rounds = fit; }
    }
    let drifted = drifted_references(cal, ctx);
    // The main phase: idle, or load (under the memory ballast, like the design's load phase).
    let main = if load { Phase::Load } else { Phase::Idle };
    eprintln!("verify \"{name}\" ({} change(s){}) against the boot state for {}, {} phase: {} ABBA round(s)",
              cfg.len(), if skipped.is_empty() { String::new() } else { format!("; not written: {}", skipped.join(", ")) }, goal.label(), main.name(),
              if sequential { format!("up to {rounds}, stopping once decided") } else { rounds.to_string() });
    let mut rn = Runner::new(ctx, rate, ram);
    rn.io_legacy = cal.io_days.clone();
    let bs = if load { Benches { cpu_mem: true, cpu: true, ..Default::default() } } else { Benches { cpu_mem: true, cpu: true, idle: true, rcu: measures(&cfg, calib::rcu_key), collapse: measures(&cfg, calib::collapse_key), gpu: measures(&cfg, calib::gpu_key), ..Default::default() } };
    let bs = Benches { files: measures(&cfg, calib::file_key), ..bs };
    let phases: Vec<Phase> = if with_io { vec![main, Phase::Io] } else { vec![main] };
    let meta = Meta::new(cal, if ctx.battery { calib::PowerSrc::Battery } else { calib::PowerSrc::Rapl }, ctx.cx.clone());
    let sess = now() + 7;
    let vf = Verification { cfg: &cfg, phases: &phases, weights, rounds, sequential, sess, kernel, meta: &meta };
    let looks = vf.looks();
    let Blocks { runs, tags, mut ended, ooms, decided_at } = vf.measure(&mut rn, bs);
    centurion_helpers::caljob::phase("restoring");
    let restore_errors = rn.j.restore();
    for e in &restore_errors { eprintln!("\nrestore: {e}"); }
    if !restore_errors.is_empty() { ended = Some("verification restoration incomplete".into()); }
    // OOM observations no kept run carries (a thrown-away run, an error, an unreadable counter):
    // the machine was safe-restored above; they invalidate the verification whatever the gain.
    let oom_unknown = rn.oom_uncertain.len();
    let oom_events = ooms[0] + ooms[1] + oom_unknown;
    if STOP.load(Ordering::SeqCst) { ended = Some(PhaseError::interrupted()); }
    if let Some(b) = rn.ballast.take() { b.stop(); }
    if restore_errors.is_empty() { centurion_helpers::stability::inflight_clear(); }
    let coverage_confirmed = verification_coverage(&runs, &phases, weights, decided_at.unwrap_or(rounds));
    let context_confirmed = measured_context["power"] != "?" && rn.power_waits == 0 && !rn.power_lost
        && measured_context == centurion_helpers::calctx::capture(None)
        && verification_baseline.is_some() && verification_baseline == centurion_helpers::abverify::baseline(preset_values).ok();
    eprintln!();
    let mut objectives = serde_json::Map::new();
    let mut objective_intervals = serde_json::Map::new();
    let mut stored = false;
    let names = ["latency", "throughput", "power", "memory"];
    // Every kept run of every phase as (round, position, is B, goal utility of the phase, objectives).
    let prows = vf.rows(&runs, &tags);
    let tagged = vruns(&prows, weights);
    // Predict before these verification rows enter the design log.
    // What the model predicts for the calibrated part of the preset (main phase, the session's context).
    cal.set_target(vec![(1.0, cal.ctx_cfg(main, &ctx.cx))]);
    let prediction_benchmark_match = cal.model_bench_version(main) == calib::bench_version(main);
    if !prediction_benchmark_match { eprintln!("verify: model benchmark differs from the measurement protocol; no prediction comparison"); }
    let pred = prediction_benchmark_match.then(|| cal.phase_model(main, phase_weights(weights, main))).flatten().map(|m| {
        let keys: Vec<(String, String)> = cfg.iter().filter(|(k, _)| m.space.has(k)).cloned().collect();
        let mut j = Joint::new(Some(m), None, None, 0.5);
        j.ctxs = cal.target.borrow().clone();
        let (mu, var) = j.eval(&keys);
        (keys.len(), mu, var.sqrt())
    });
    for ((ph, rows, _), vr) in prows.iter().zip(&tagged) {
        let ph = *ph;
        // Per objective: one B-A difference per ABBA block (drift inside the block cancels).
        for (o, name) in names.iter().enumerate() {
            let d = block_diffs(vr.iter().filter(|x| x.y[o].is_finite()).map(|x| (x.round, x.b, x.y[o])));
            let key = format!("{}{}", if ph == Phase::Io { "io " } else { "" }, name);
            let stats = paired_stats(&d);
            if let Some(st) = &stats { objectives.insert(key.clone(), json!([round3(st.mean), round3(st.se)])); }
            objective_intervals.insert(key, paired_interval(stats.as_ref(), if sequential { SEQ_ALPHA / looks as f64 } else { 0.05 }));
        }
        // The runs join the design log when every change is a knob the model calibrates from the same reference.
        if coverage_confirmed && context_confirmed && ended.is_none() && oom_events == 0 && skipped.is_empty() && ph == Phase::Idle && drifted.is_empty() && cfg.iter().all(|(k, _)| cal.refs.contains_key(k) && calib::phases_for(k, tune::find(k).map_or("", |t| t.group)).iter().any(|p| p.0 == Phase::Idle)) {
            rn.keep_segments(cal, rows);
            cal.put_session(ph, sess, rows.clone());
            stored = true;
        }
    }
    let gain = if tagged.len() == phases.len() { paired_stats(&block_diffs(joint_utility(&tagged).into_iter())) } else { None };
    let (um, use_) = gain.as_ref().map_or((f64::NAN, f64::NAN), |g| (g.mean, g.se));
    let blocks = gain.as_ref().map_or(0, |g| g.n);
    // Every other goal's gain from the same runs (`--goal all`).
    let others: Vec<(Goal, Option<Paired>)> = if all_goals {
        Goal::ALL.into_iter().filter(|g| *g != goal).map(|g| (g, paired_stats(&block_diffs(joint_utility(&vruns(&prows, Weights::for_goal(g))).into_iter())))).collect()
    } else { Vec::new() };
    // Sequential: the verdict is read at the per-look level, as the stopping rule was (else repeated looks inflate it).
    let (lo, hi) = match (&gain, sequential) {
        (Some(g), true) => { let h = t_crit(g.n - 1, SEQ_ALPHA / looks as f64) * g.se; (g.mean - h, g.mean + h) }
        (Some(g), false) => (g.lo, g.hi),
        _ => (f64::NAN, f64::NAN),
    };
    print_gains(name, goal, &objectives, gain.as_ref(), (lo, hi), &others, sequential.then_some(looks));
    if oom_events > 0 { println!("  OOM events       {} under the preset, {} under the boot state, {} uncertain (thrown-away run, error or unreadable counter): verification FAILED whatever the gain", ooms[1], ooms[0], oom_unknown); }
    // The prediction covers the main phase. Compare it to that phase alone
    // even when the overall verification also measured storage.
    let main_gain = paired_stats(&block_diffs(tagged[0].iter().map(|r| (r.round, r.b, r.u))));
    let full = blocks == decided_at.unwrap_or(rounds) && tagged.len() == phases.len();
    let complete = full && coverage_confirmed && context_confirmed && skipped.is_empty() && blocks >= 3 && ended.is_none() && oom_events == 0;
    let mut prediction_check = Value::Null;
    if let (Some((k, mu, sd)), Some(observed)) = (pred, main_gain) {
        let uncertainty = observed.se.hypot(sd);
        let comparison = verification_prediction(complete, restore_errors.is_empty(), &drifted, k, cfg.len(), mu, sd, &observed, main);
        let comparable = comparison["state"] != "incomparable";
        let agree = comparison["state"] == "as_predicted";
        // Into the model's quality history only when it compares like with like (`predcheck_eligible`);
        // the report line stays either way.
        if comparable { cal.note_predcheck_in(sess, "verify", main.name(), goal.key(), mu, uncertainty, observed.mean); }
        prediction_check = comparison;
        println!("  model predicted  {mu:+.3} ± {sd:.3} for its {k} calibrated change(s) of {} in {} -> {}{}",
                 cfg.len(), main.name(), if !comparable { "not comparable" } else if agree { "as predicted" } else { "outside the predicted interval" },
                 if comparable { "" } else { " (not kept as a prediction check: incomplete, another reference or changes the model does not hold)" });
    }
    let unmeasured = unmeasured_effects(&cfg, &phases);
    print_unmeasured(&unmeasured, cfg.len());
    if stored { println!("  the runs joined the design log (every change is a calibrated knob)"); }
    else if !drifted.is_empty() { println!("  the runs stay out of the design log: {} differ(s) from the calibration's reference now", drifted.join(", ")); }
    cal.verify.push(json!({"t": now(), "preset": name, "goal": goal.key(), "changes": cfg.len(), "rounds": blocks, "paired": true, "objectives": objectives,
                           "objective_intervals": objective_intervals, "prediction_check": prediction_check,
                           "prediction_benchmark_match": prediction_benchmark_match, "bv": calib::bench_version(main),
                           "run_id": centurion_helpers::caljob::run_id(),
                           "gain": [round3(um), round3(use_)], "ci95": gain.as_ref().map(|g| json!([round3(g.lo), round3(g.hi)])),
                           "phase": main.name(), "phases": phases.iter().map(|p| p.name()).collect::<Vec<_>>(), "unmeasured_effects": unmeasured, "verification_v": centurion_helpers::abverify::VERSION, "weight_overrides": overrides, "weights": weights.to_json(), "verified_values": preset_values,
                           "coverage_confirmed": coverage_confirmed, "context_confirmed": context_confirmed,
                           "baseline": verification_baseline, "measured_context": measured_context,
                           "boot_id": boot, "kernel": kernel, "planned_rounds": rounds, "restore_confirmed": restore_errors.is_empty(),
                           "skipped": skipped, "complete": complete,
                           "ended_early": ended.as_ref().map(|e| &e.text),
                           "decision_ci": if lo.is_finite() && hi.is_finite() { json!([lo, hi]) } else { Value::Null },
                           "passed": complete && verification_passes(blocks, &skipped, lo, oom_events),
                           "oom_kills": {"boot": ooms[0], "preset": ooms[1], "uncertain": oom_unknown},
                           "run_telemetry": phases.iter().map(|p|(p.name(),rn.run_history[p.idx()].report())).collect::<BTreeMap<_,_>>(),
                           "sequential": sequential.then(|| json!({"looks": looks, "decided_at": decided_at})),
                           "gains": (!others.is_empty()).then(|| others.iter().map(|(g, p)| (g.key().to_owned(), p.as_ref().map_or(Value::Null, |p| json!([round3(p.mean), round3(p.se)])))).collect::<serde_json::Map<_, _>>()),
                           "predicted": pred.map(|p| json!([p.0, round3(p.1), round3(p.2)])), "cx": ctx.cx}));
    let drop = cal.verify.len().saturating_sub(20);
    cal.verify.drain(..drop);
    if !cfg!(test) { cal.save()?; cal.keep_system_fits(); }
    // Fail closed, as before: a verification that could not run to its end is not a pass.
    if let Some(e) = ended { return Err(PhaseError { why: e.why, text: format!("{e} ({blocks} complete ABBA block(s) reported above and kept)") }); }
    if centurion_helpers::caljob::managed_child() && !complete {
        return Err(format!("verification incomplete: {blocks} complete ABBA block(s), coverage {coverage_confirmed}, context {context_confirmed}, {} skipped, {oom_events} OOM event(s); partial history retained", skipped.len()).into());
    }
    if require_improvement && !(complete && verification_passes(blocks, &skipped, lo, oom_events)) {
        return Err(format!("ABBA did not verify a positive improvement (metric coverage {coverage_confirmed}, context {context_confirmed}): {blocks} blocks, decision CI [{lo:+.4}, {hi:+.4}], {} skipped, {oom_events} OOM event(s)", skipped.len()).into());
    }
    Ok(())
}

/// Fail closed: an incomplete ABBA, unverified key or a confidence interval
/// touching zero is not evidence to apply a high-risk preset.
/// Whether a verification's model check joins the prediction-check history (`predcheck`): the
/// verification is complete (every block, same context, nothing skipped, no OOM event, not ended
/// early), the machine was restored, the live references are the calibration's (`drifted` empty) and
/// the model holds every change the preset makes (the prediction covered `modelled` of `changes`;
/// the measurement always covers all of them). A negative result that meets all this is kept.
pub(super) fn predcheck_eligible(complete: bool, restored: bool, drifted: &[String], modelled: usize, changes: usize) -> bool {
    complete && restored && drifted.is_empty() && modelled == changes && changes > 0
}

/// Prediction comparison uses only compatible complete measurements, unlike
/// the descriptive objective intervals which can show partial evidence.
#[allow(clippy::too_many_arguments)]
pub(super) fn verification_prediction(complete: bool, restored: bool, drifted: &[String], modelled: usize, changes: usize,
                           mu: f64, sd: f64, observed: &Paired, phase: Phase) -> Value {
    let combined = observed.se.hypot(sd);
    let comparable = predcheck_eligible(complete, restored, drifted, modelled, changes)
        && mu.is_finite() && sd.is_finite() && sd >= 0.0 && combined.is_finite()
        && observed.mean.is_finite() && observed.se.is_finite() && observed.se >= 0.0;
    let state = if !comparable { "incomparable" } else if (observed.mean - mu).abs() <= 2.0 * combined { "as_predicted" } else { "surprise" };
    json!({"state":state,"modelled":modelled,"changes":changes,"predicted":mu,"posterior_sd":sd,
        "measured":observed.mean,"combined_sd":combined,"phase":phase.name()})
}

/// `oom_events`: OOM kills on either side and uncertain OOM observations (`Runner::oom_uncertain`).
pub(super) fn verification_passes(blocks: usize, skipped: &[String], lower_bound: f64, oom_events: usize) -> bool {
    blocks >= 3 && skipped.is_empty() && lower_bound.is_finite() && lower_bound > 0.0 && oom_events == 0
}

/// (round, position) tags of one phase's kept verify runs.
fn tags_of(tags: &BTreeMap<usize, Vec<(usize, usize)>>, pi: usize) -> Vec<(usize, usize)> { tags.get(&pi).cloned().unwrap_or_default() }

/// All scheduled slots must use the same actual finite metric vocabulary in
/// each phase. The normal model's 80% coverage is useful for learning but not
/// sufficient for an authorization receipt. Each weighted objective must exist.
pub(super) fn verification_coverage(runs: &BTreeMap<usize, Vec<Run>>, phases: &[Phase], weights: Weights, blocks: usize) -> bool {
    if blocks < 3 { return false; }
    phases.iter().all(|ph| {
        let Some(rs) = runs.get(&ph.idx()).filter(|rs| rs.len() == blocks * 4) else { return false };
        let valid = |m: Metric, s: &Sample| s.get(&m).is_some_and(|v| v.is_finite() && *v + m.eps() > 0.0);
        let vocabulary: Vec<Metric> = Metric::ALL.into_iter().filter(|m| valid(*m, &rs[0].s)).collect();
        let w = phase_weights(weights, *ph);
        if (0..4).any(|o| w[o] != 0.0 && !vocabulary.iter().any(|m| obj_index(*m) == o)) { return false; }
        !vocabulary.is_empty() && rs.iter().all(|r| r.full && Metric::ALL.into_iter().all(|m| valid(m,&r.s) == vocabulary.contains(&m)))
    })
}

/// Every phase's kept runs with goal `g`'s utility in that phase.
pub(super) fn vruns(prows: &[(Phase, Vec<Row>, Vec<(usize, usize)>)], weights: Weights) -> Vec<Vec<VRun>> {
    prows.iter().map(|(ph, rows, tg)| {
        let wts = phase_weights(weights, *ph);
        // Use one objective set throughout the phase. A sporadically missing
        // weighted outcome invalidates that slot instead of contributing zero.
        let measured: Vec<usize> = (0..4).filter(|&o| wts[o] > 0.0 && rows.iter().any(|r| r.y[o].is_finite())).collect();
        rows.iter().zip(tg).map(|(r, &(round, pos))| VRun { round, pos, b: !r.cfg.is_empty(), y: r.y,
            u: if measured.is_empty() && wts.iter().any(|&w| w > 0.0) { f64::NAN }
               else { measured.iter().map(|&o| wts[o] * r.y[o]).sum() } }).collect()
    }).collect()
}

/// Sequential verify: first look after SEQ_MIN blocks; family-wise error SEQ_ALPHA split evenly
/// over the looks (Bonferroni: <= 5 % false "better/worse" however many looks are taken).
pub(super) const SEQ_MIN: usize = 3;
pub(super) const SEQ_ALPHA: f64 = 0.05;

/// Whether the block differences `d` already decide: their t interval at SEQ_ALPHA / looks excludes 0.
pub(super) fn seq_decided(d: &[f64], looks: usize) -> bool {
    let Some(p) = paired_stats(d) else { return false };
    d.len() >= SEQ_MIN && p.mean.abs() > t_crit(p.n - 1, SEQ_ALPHA / looks.max(1) as f64) * p.se
}

pub(super) fn round3(x: f64) -> f64 { if x.is_finite() { (x * 1000.0).round() / 1000.0 } else { f64::NAN } }

/// One kept verify run of one phase: its ABBA round and position (0..4), the side (B = the preset),
/// its objectives and its goal utility in that phase.
pub(super) struct VRun { pub(super) round: usize, pub(super) pos: usize, pub(super) b: bool, pub(super) y: [f64; 4], pub(super) u: f64 }

/// The goal utility of every run slot (round, position) summed over the phases - only slots every
/// phase measured: summing by index paired one phase's run with another round's run of the next
/// once a run dropped out.
pub(super) fn joint_utility(phases: &[Vec<VRun>]) -> Vec<(usize, bool, f64)> {
    let mut by: BTreeMap<(usize, usize), (bool, f64, usize)> = BTreeMap::new();
    let mut invalid = std::collections::BTreeSet::new();
    for ph in phases {
        let mut seen = std::collections::BTreeSet::new();
        for r in ph {
            let key = (r.round, r.pos);
            let b = (r.pos == 1 || r.pos == 2) == (r.round % 2 == 0);
            if r.pos >= 4 || r.b != b || !r.u.is_finite() || !seen.insert(key) { invalid.insert(key); continue; }
            let e = by.entry(key).or_insert((b, 0.0, 0)); e.1 += r.u; e.2 += 1;
        }
    }
    by.into_iter().filter(|(k, v)| !invalid.contains(k) && v.2 == phases.len() && v.1.is_finite())
        .map(|((round, _), (b, u, _))| (round, b, u)).collect()
}

/// One B-A difference per ABBA block (round): mean of its B runs minus mean of its A runs; a block
/// missing any of its four measurements gives none.
pub(super) fn block_diffs(xs: impl Iterator<Item = (usize, bool, f64)>) -> Vec<f64> {
    let mut by: BTreeMap<usize, [(f64, usize); 2]> = BTreeMap::new();
    for (r, b, v) in xs { let e = &mut by.entry(r).or_insert([(0.0, 0); 2])[b as usize]; e.0 += v; e.1 += 1; }
    by.values().filter(|s| s[0].1 == 2 && s[1].1 == 2 && s.iter().all(|x| x.0.is_finite())).map(|s| (s[1].0 - s[0].0) / 2.0).filter(|x| x.is_finite()).collect()
}

/// Mean of paired differences, its standard error and a 95 % t interval. None with fewer than 2.
pub(super) struct Paired { pub(super) mean: f64, pub(super) se: f64, pub(super) lo: f64, pub(super) hi: f64, pub(super) n: usize }
pub(super) fn paired_stats(d: &[f64]) -> Option<Paired> {
    let n = d.len();
    if n < 2 || d.iter().any(|v| !v.is_finite()) { return None; }
    let mean = d.iter().sum::<f64>() / n as f64;
    let se = (d.iter().map(|x| (x - mean).powi(2)).sum::<f64>() / (n - 1) as f64).sqrt() / (n as f64).sqrt();
    let h = t975(n - 1) * se;
    [mean, se, mean - h, mean + h].iter().all(|v| v.is_finite()).then_some(Paired { mean, se, lo: mean - h, hi: mean + h, n })
}

/// Descriptive per-objective interval, not the weighted Apply decision.
/// Sequential CLI runs use the per-look alpha correction; managed GUI runs
/// are fixed-size. No interval is synthesized for an unmeasured objective.
pub(super) fn paired_interval(p: Option<&Paired>, alpha: f64) -> Value {
    let Some(p) = p else { return Value::Null };
    let h = t_crit(p.n - 1, alpha) * p.se;
    if !h.is_finite() || !(p.mean - h).is_finite() || !(p.mean + h).is_finite() { return Value::Null; }
    json!({"mean":p.mean, "se":p.se, "blocks":p.n, "ci":[p.mean-h,p.mean+h], "level":1.0-alpha})
}

/// Two-sided 95 % quantile of Student's t with `df` degrees of freedom.
pub(super) fn t975(df: usize) -> f64 {
    const T: [f64; 30] = [12.706, 4.303, 3.182, 2.776, 2.571, 2.447, 2.365, 2.306, 2.262, 2.228, 2.201, 2.179, 2.160, 2.145, 2.131,
                          2.120, 2.110, 2.101, 2.093, 2.086, 2.080, 2.074, 2.069, 2.064, 2.060, 2.056, 2.052, 2.048, 2.045, 2.042];
    if df == 0 { f64::INFINITY } else if df <= 30 { T[df - 1] } else { 1.96 + 2.4 / df as f64 }
}
