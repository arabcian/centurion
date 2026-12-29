//! Settings a calibration no longer measures, because their data show no effect or because the user said so.
//!
//! "No effect" needs evidence, not its absence. Every planned value must have been measured in
//! `MIN_SESSIONS` sessions, and in every phase, context and goal the interval of what the runs alone say
//! (`Joint::eval_diff_data`) must lie inside the margin autotune asks of a change: for the setting alone and
//! on top of the goal's best configuration, where a combination would show. The model's own interval is not
//! enough: its prior expects small effects, so a setting that was hardly measured looks like one without any
//! (`calsim::parking_rates`). Anything else stays in, and the verdict says what is missing.
//!
//! Only measuring stops: the rows stay in the log, and autotune keeps its rule and its model.
use super::*;
use centurion_helpers::autotune::JOINT_MODESTY;
#[cfg(test)]
use centurion_helpers::autotune::JOINT_MARGIN;

pub(super) const MIN_SESSIONS: usize = 3;
/// Two-sided 80 % interval (10 % beyond each end). Every value, goal and base has to stay inside, so the whole
/// verdict errs far less often; the 90 % interval found a third fewer settings without erring less.
const Z: f64 = 1.281_551_565_544_600_4;
const INTERVAL: f64 = 0.8;

/// The effect of one value on one goal's utility in one phase (+ = better).
#[derive(Clone, Debug)]
pub(super) struct Effect { value: String, phase: Phase, goal: &'static str, mean: f64, sd: f64 }

impl Effect {
    fn bound(&self) -> f64 { self.mean.abs() + Z * self.sd }
    fn json(&self) -> Value {
        let r = |x: f64| (x * 1e4).round() / 1e4;
        json!({"value": self.value, "phase": self.phase.name(), "goal": self.goal, "mean": r(self.mean), "lo": r(self.mean - Z * self.sd), "hi": r(self.mean + Z * self.sd)})
    }
}

#[derive(Clone, Debug)]
pub(super) enum Verdict {
    /// Inside the margin everywhere; the widest interval.
    Nothing(Effect),
    /// Beyond the margin somewhere.
    Seen(Effect),
    /// Not decided: "sessions" (too few), "objective" (one that counts has no model yet), "precision" (the
    /// interval reaches over the margin), "combination" (it does so only on top of a goal's best configuration).
    Open(&'static str, Option<Effect>),
}

pub(super) struct Judged { key: String, values: Vec<String>, reference: String, sessions: usize, runs: usize, phases: Vec<Phase>, unmeasured: BTreeSet<&'static str>, pub(super) verdict: Verdict }

fn change(base: &Cfg, key: &str, value: &str) -> Cfg {
    base.iter().filter(|(k, _)| k != key).cloned().chain([(key.to_owned(), value.to_owned())]).collect()
}

/// One setting in one phase. `goals`: each goal's model of the phase in every context it was measured in,
/// and the goal's best configuration.
pub(super) fn judge_values(goals: &[(&'static str, Vec<Joint>, Cfg)], phase: Phase, f: &Factor, margin: f64) -> Verdict {
    // Widest interval alone and on top of the goal's best configuration; the clearest effect in either.
    let (mut widest, mut seen): ([Option<Effect>; 2], Option<Effect>) = ([None, None], None);
    let alone = Cfg::new();
    for (goal, joints, best) in goals {
        let best = if calib::switch_key(&f.key) { &alone } else { best };
        for j in joints {
            for v in &f.values {
                for (n, base) in [&alone, best].into_iter().enumerate() {
                    let Some((mean, sd)) = j.eval_diff_data(&change(base, &f.key, v), &change(base, &f.key, &f.reference)) else { return Verdict::Open("precision", None) };
                    let e = Effect { value: v.clone(), phase, goal, mean, sd };
                    if mean.abs() - Z * sd >= margin && seen.as_ref().map_or(true, |s| mean.abs() > s.mean.abs()) { seen = Some(e.clone()); }
                    if widest[n].as_ref().map_or(true, |w| e.bound() > w.bound()) { widest[n] = Some(e); }
                }
            }
        }
    }
    match (seen, widest) {
        (Some(e), _) => Verdict::Seen(e),
        (_, [Some(w), _]) if w.bound() >= margin => Verdict::Open("precision", Some(w)),
        (_, [_, Some(w)]) if w.bound() >= margin => Verdict::Open("combination", Some(w)),
        (_, [Some(w), _]) => Verdict::Nothing(w),
        _ => Verdict::Open("precision", None),
    }
}

/// The configuration autotune would choose from this model, by its joint pass's margin and modesty.
pub(super) fn best_of(j: &Joint, factors: &[Factor], bad: &[Cfg], margin: f64) -> Cfg {
    let cands = factors.iter().map(|f| std::iter::once((f.reference.clone(), 0.0))
        .chain(f.values.iter().map(|v| (v.clone(), model::modest_cost_at(JOINT_MODESTY, &f.reference, v)))).collect()).collect();
    let p = Problem::new(j, factors.iter().map(|f| f.key.clone()).collect(), cands, Vec::new(), model::RISK_Z, margin, bad.to_vec());
    let mut sel = p.optimize(&vec![0; factors.len()], &mut Rng::new(7), 2);
    p.prune(&mut sel, model::RISK_Z, margin);
    p.cfg(&sel)
}

/// Every setting of a whole plan (`items` of all groups and phases) that is not parked already. `cx`: the
/// context the best configurations are chosen in; `own`: the user's own weights, judged like a fifth goal.
pub(super) fn judge(cal: &Calibration, items: &[Item], cx: &str, own: Option<Weights>, margin: f64) -> Vec<Judged> {
    let mut out: BTreeMap<&str, Judged> = BTreeMap::new();
    for i in items.iter().filter(|i| !cal.parked_here(&i.key, margin, cal.on_battery, Some(&i.reference))) {
        // A value no session may run (unsafe on its own) is not waited for.
        let values: Vec<String> = i.values.iter().filter(|v| !cal.avoid_cfg(&[(i.key.clone(), (*v).clone())])).cloned().collect();
        let counts: Vec<(usize, usize)> = values.iter().map(|v| cal.sessions_with(&i.key, v, i.phase)).collect();
        let sessions = counts.iter().map(|c| c.0).min().unwrap_or(0);
        let e = out.entry(&i.key).or_insert_with(|| Judged { key: i.key.clone(), values, reference: i.reference.clone(), sessions, runs: 0, phases: Vec::new(),
                                                             unmeasured: BTreeSet::new(), verdict: Verdict::Open("sessions", None) });
        e.sessions = e.sessions.min(sessions);
        e.runs += counts.iter().map(|c| c.1).sum::<usize>();
        e.phases.push(i.phase);
    }
    for ph in Phase::ALL {
        let factors: Vec<Factor> = out.values().filter(|j| j.sessions >= MIN_SESSIONS && j.phases.contains(&ph))
            .map(|j| Factor { key: j.key.clone(), reference: j.reference.clone(), values: j.values.clone() }).collect();
        if factors.is_empty() { continue; }
        let Some(pf) = cal.phase_fit(ph) else { continue };
        let bv = cal.model_bench_version(ph);
        let rows: Vec<&Row> = cal.rows.iter().filter(|r| r.phase == ph && !r.field && r.bv == bv).collect();
        let contexts: BTreeSet<Cfg> = rows.iter().map(|r| cal.ctx_cfg(ph, &r.cx)).collect();
        let weights: Vec<(&'static str, [f64; 4])> = Goal::ALL.iter().map(|g| (g.key(), goal_wts(*g, ph)))
            .chain(own.map(|w| ("own", phase_weights(w, ph)))).collect();
        // An objective without a model: measured by some run, it only needs more of them; by none, this machine
        // or this phase cannot measure it, and more sessions would not change that.
        let (waiting, missing): (Vec<usize>, Vec<usize>) = (0..4).filter(|&o| pf.fits[o].is_none() && weights.iter().any(|w| w.1[o] != 0.0))
            .partition(|&o| rows.iter().any(|r| r.y[o].is_finite()));
        let known: Vec<Factor> = factors.iter().filter(|f| pf.set.space.has(&f.key)).cloned().collect();
        // The switches are only measured alone: no best configuration holds one.
        let mixed: Vec<Factor> = known.iter().filter(|f| !calib::switch_key(&f.key)).cloned().collect();
        let goals: Vec<(&'static str, Vec<Joint>, Cfg)> = if !waiting.is_empty() { Vec::new() } else {
            weights.iter().filter_map(|(name, w)| {
                let m = Model::new(pf.set.space.clone(), pf.fits.clone(), *w)?;
                let best = best_of(&phase_joint(ph, m.clone(), cal.ctx_cfg(ph, cx)), &mixed, &cal.unsafe_sets, margin);
                Some((*name, contexts.iter().map(|c| phase_joint(ph, m.clone(), c.clone())).collect(), best))
            }).collect()
        };
        for f in &factors {
            let Some(j) = out.get_mut(f.key.as_str()) else { continue };
            j.unmeasured.extend(missing.iter().map(|&o| calib::OBJECTIVES[o]));
            let v = if !waiting.is_empty() { Verdict::Open("objective", None) } else if !known.contains(f) { Verdict::Open("precision", None) } else { judge_values(&goals, ph, f, margin) };
            let first = j.phases.iter().all(|p| p.idx() >= ph.idx());
            j.verdict = if first { v } else { both(j.verdict.clone(), v) };
        }
    }
    out.into_values().collect()
}

/// Two phases' verdicts on one setting: an effect in either counts, and "nothing" takes both.
fn both(a: Verdict, b: Verdict) -> Verdict {
    match (a, b) {
        (Verdict::Seen(e), _) | (_, Verdict::Seen(e)) => Verdict::Seen(e),
        (Verdict::Open(w, e), _) | (_, Verdict::Open(w, e)) => Verdict::Open(w, e),
        (Verdict::Nothing(a), Verdict::Nothing(b)) => Verdict::Nothing(if a.bound() >= b.bound() { a } else { b }),
    }
}

/// Parks what the data showed to have no effect; the keys. A phase whose newest runs used another benchmark set
/// than this process says nothing about this one, and `is_parked_at` would not honour the record.
pub(super) fn apply(cal: &mut Calibration, judged: &[Judged], now: u64, margin: f64) -> Vec<String> {
    let mut out = Vec::new();
    for j in judged {
        let Verdict::Nothing(e) = &j.verdict else { continue };
        if j.phases.iter().any(|p| cal.model_bench_version(*p) != calib::bench_version(*p)) { continue; }
        let bv: serde_json::Map<String, Value> = j.phases.iter().map(|p| (p.name().to_owned(), json!(cal.model_bench_version(*p)))).collect();
        let sources: BTreeSet<&str> = cal.rows.iter().filter(|r| !r.field && j.phases.contains(&r.phase) && r.cfg.iter().any(|(k, _)| *k == j.key))
            .map(|r| r.src.name()).collect();
        cal.parked.insert(j.key.clone(), json!({"sources": sources, "by": "data", "t": now, "kernel": cal.kernel, "bv": bv, "reference": j.reference, "values": j.values,
            "sessions": j.sessions, "runs": j.runs, "effect": e.json(), "margin": margin, "unmeasured": j.unmeasured}));
        cal.unparked.remove(&j.key);
        out.push(j.key.clone());
    }
    out
}

/// `--park`: only what a calibration here would measure can be left out of it.
pub(super) fn by_user(cal: &mut Calibration, keys: &[String], items: &[Item], now: u64) -> Result<(), String> {
    if let Some(k) = keys.iter().find(|k| !cal.parked.contains_key(*k) && !calib::dev_key(k) && !items.iter().any(|i| i.key == **k)) {
        return Err(format!("{k}: not a setting this calibration measures here (centurion-calibrate --list)"));
    }
    for k in keys {
        cal.unparked.remove(k);
        cal.parked.insert(k.clone(), json!({"by": "user", "t": now, "kernel": cal.kernel}));
    }
    Ok(())
}

/// `--unpark`: all of the keys or none.
pub(super) fn take_back(cal: &mut Calibration, keys: &[String], now: u64) -> Result<(), String> {
    if let Some(k) = keys.iter().find(|k| !cal.parked.contains_key(*k)) { return Err(format!("{k}: not left out of calibration")); }
    for k in keys { cal.unpark(k, now); }
    Ok(())
}

/// `--parked --json`; the contract is in docs/AUTOTUNE.md ("Settings left out of calibration").
pub(super) fn data(cal: &Calibration, status: &str, judged: Option<&[Judged]>, margin: f64) -> Value {
    let named = |key: &str, mut v: Value| { v["key"] = json!(key); v["label"] = json!(tune::find(key).map(|t| t.label)); v };
    let parked: Vec<Value> = cal.parked.iter().map(|(k, p)| {
        let mut v = named(k, p.clone());
        v["active"] = json!(cal.is_parked_at(k, margin));
        v["other_kernel"] = json!(!cal.this_kernel(p["kernel"].as_str().unwrap_or("")));
        v
    }).collect();
    let verdicts = judged.map(|js| js.iter().map(|j| {
        let (verdict, why, e) = match &j.verdict { Verdict::Nothing(e) => ("no_effect", None, Some(e)), Verdict::Seen(e) => ("effect", None, Some(e)), Verdict::Open(w, e) => ("open", Some(*w), e.as_ref()) };
        named(&j.key, json!({"verdict": verdict, "why": why, "sessions": j.sessions, "runs": j.runs, "effect": e.map(Effect::json), "unmeasured": j.unmeasured}))
    }).collect::<Vec<_>>());
    json!({"schema": 1, "kind": "calibration_parked", "signature_status": status, "generated_at": now(), "kernel": cal.kernel,
           "margin": margin, "interval": INTERVAL, "min_sessions": MIN_SESSIONS, "parked": parked,
           "taken_back": cal.unparked.iter().map(|(k, t)| named(k, json!({"t": t}))).collect::<Vec<_>>(), "verdicts": verdicts})
}

/// The same as text.
pub(super) fn print(d: &Value) {
    let s = |v: &Value| v.as_str().unwrap_or("").to_owned();
    let effect = |e: &Value| if e.is_object() { format!("{:+.3} ({:+.3} .. {:+.3}) for {} at {}, {}", e["mean"].as_f64().unwrap_or(0.0), e["lo"].as_f64().unwrap_or(0.0),
                                                       e["hi"].as_f64().unwrap_or(0.0), s(&e["goal"]), s(&e["value"]), s(&e["phase"])) } else { "-".into() };
    let list = |k: &str| d[k].as_array().cloned().unwrap_or_default();
    if list("parked").is_empty() { println!("no setting is left out of calibration"); }
    for p in list("parked") {
        let why = if p["by"] == "user" { "left out by you".to_owned() } else { format!("no effect in {} session(s), {} run(s); largest {}", p["sessions"], p["runs"], effect(&p["effect"])) };
        println!("  {:<32} {why}{}", s(&p["key"]), if p["active"] == true { "" } else { " - eligible again: benchmark version or decision margin changed" });
    }
    for v in list("verdicts") {
        println!("  {:<32} {:<10} {:<12} {:>2} session(s) {:>4} run(s)  {}", s(&v["key"]), s(&v["verdict"]), s(&v["why"]), v["sessions"], v["runs"], effect(&v["effect"]));
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn item(key: &str) -> Item {
        Item { key: key.into(), phase: Phase::Load, benches: Benches::default(), reference: "0".into(), values: vec!["1".into()], secs: 10.0 }
    }
    /// `n` sessions of 60 runs of two settings: `vm.swappiness` does nothing, `kernel.sched_autogroup` gains 10 %.
    fn log(n: u64) -> Calibration {
        let mut c = Calibration::default();
        c.kernel = "7.4.0".into();
        for k in ["kernel.sched_autogroup", "vm.swappiness"] { c.refs.insert(k.into(), "0".into()); }
        let mut rng = Rng::new(5);
        for i in 0..n * 60 {
            let on = [rng.unit() < 0.5, rng.unit() < 0.5];
            let cfg: Cfg = ["kernel.sched_autogroup", "vm.swappiness"].iter().zip(on).filter(|x| x.1).map(|(k, _)| (k.to_string(), "1".to_string())).collect();
            let y = std::array::from_fn(|_| if on[0] { 0.1 } else { 0.0 } + 0.02 * (rng.unit() - 0.5));
            c.rows.push(Row { phase: Phase::Load, sess: 1 + i / 60, pos: (i % 60) as f64 / 60.0, t: 1000 + i, kernel: c.kernel.clone(), cfg, y, w: 1.0,
                              bv: calib::bench_version(Phase::Load), tc: f64::NAN, ..Default::default() });
        }
        c
    }
    fn verdict(c: &Calibration, key: &str) -> Verdict {
        judge(c, &[item("kernel.sched_autogroup"), item("vm.swappiness"), item("cpu.boost")], "", None, JOINT_MARGIN).into_iter().find(|j| j.key == key).unwrap().verdict
    }

    #[test]
    fn only_a_measured_nothing_is_parked() {
        assert!(matches!(verdict(&log(2), "vm.swappiness"), Verdict::Open("sessions", _)));
        let mut c = log(3);
        assert!(matches!(verdict(&c, "vm.swappiness"), Verdict::Nothing(_)), "{:?}", verdict(&c, "vm.swappiness"));
        assert!(matches!(verdict(&c, "kernel.sched_autogroup"), Verdict::Seen(_)));
        assert!(matches!(verdict(&c, "cpu.boost"), Verdict::Open("sessions", _)));
        // Measured in one of its two phases only.
        let idle = Item { phase: Phase::Idle, ..item("vm.swappiness") };
        assert!(matches!(judge(&c, &[item("vm.swappiness"), idle], "", None, JOINT_MARGIN)[0].verdict, Verdict::Open("sessions", _)));
        // The same runs too noisy to tell: open, not "nothing".
        let mut rng = Rng::new(9);
        for r in &mut c.rows { for y in &mut r.y { *y += rng.unit() - 0.5; } }
        c.invalidate();
        assert!(matches!(verdict(&c, "vm.swappiness"), Verdict::Open("precision", _)));
    }

    #[test]
    fn runs_of_another_benchmark_set_park_nothing() {
        let mut c = log(3);
        for r in &mut c.rows { r.bv += 1; }
        c.invalidate();
        assert_ne!(c.model_bench_version(Phase::Load), calib::bench_version(Phase::Load));
        let judged = judge(&c, &[item("vm.swappiness")], "", None, JOINT_MARGIN);
        assert!(matches!(judged[0].verdict, Verdict::Nothing(_)));
        assert!(apply(&mut c, &judged, 5000, JOINT_MARGIN).is_empty() && c.parked.is_empty());
    }

    #[test]
    fn the_users_word_holds_until_there_are_new_sessions() {
        let mut c = log(3);
        let items = [item("kernel.sched_autogroup"), item("vm.swappiness")];
        let judged = judge(&c, &items, "", None, JOINT_MARGIN);
        assert_eq!(apply(&mut c, &judged, 5000, JOINT_MARGIN), ["vm.swappiness"]);
        assert!(c.is_parked("vm.swappiness") && judge(&c, &items, "", None, JOINT_MARGIN).len() == 1);
        assert!(!c.is_parked_at("vm.swappiness", 0.001));
        assert!(c.is_parked_at("vm.swappiness", 0.04));
        assert_eq!(judge(&c, &items, "", None, 0.001).len(), 2);
        // It survives the file; another benchmark set does not see it as settled.
        let mut back = Calibration::from_json(&c.to_json());
        assert_eq!(back.parked, c.parked);
        back.parked.get_mut("vm.swappiness").unwrap()["bv"]["load"] = json!(1);
        assert!(!back.is_parked("vm.swappiness"));
        // Taken back: the sessions it was judged on do not count again, new ones do.
        let one = |k: &str| vec![k.to_owned()];
        take_back(&mut c, &one("vm.swappiness"), 5000).unwrap();
        assert!(take_back(&mut c, &one("vm.swappiness"), 5000).is_err());
        c = Calibration::from_json(&c.to_json());
        c.kernel = "7.4.0".into();
        assert!(matches!(verdict(&c, "vm.swappiness"), Verdict::Open("sessions", _)));
        let more: Vec<Row> = c.rows.iter().cloned().map(|mut r| { r.sess += 3; r.t += 10_000; r }).collect();
        c.rows.extend(more);
        c.invalidate();
        assert!(matches!(verdict(&c, "vm.swappiness"), Verdict::Nothing(_)));
        // By hand: any benchmark set, and only what is measured here.
        by_user(&mut c, &one("kernel.sched_autogroup"), &items, 6000).unwrap();
        assert!(c.is_parked("kernel.sched_autogroup") && by_user(&mut c, &one("cpu.smt"), &items, 6000).is_err());
        assert!(c.is_parked_at("kernel.sched_autogroup", 0.001));
        let d = data(&c, "current", Some(&judge(&c, &items, "", None, JOINT_MARGIN)), JOINT_MARGIN);
        assert_eq!((d["parked"][0]["by"].as_str(), d["parked"][0]["active"].as_bool(), d["taken_back"][0]["key"].as_str()), (Some("user"), Some(true), Some("vm.swappiness")));
        assert_eq!(d["verdicts"][0]["verdict"], "no_effect");
    }
}
