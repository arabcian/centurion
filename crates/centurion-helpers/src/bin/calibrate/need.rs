//! Which groups of knobs lack data, for `--list --json`.
//!
//! Two questions per knob. Coverage: how many full runs did its least-measured values get, against the six
//! that end the base stage. Expected loss: how much a goal would gain on average if the call on this knob
//! were made with perfect knowledge instead of with today's model (`Target::regret`). A knob measured a
//! hundred times can still sit on its margin, and one measured six times can be settled, so the loss ranks
//! the groups and the coverage says how much of a group was seen at all.
use super::*;

/// A call that is wrong with at least this chance is still open.
const OPEN: f64 = 0.2;
/// Knobs an ordinary run changes at once: how many values one run adds to the coverage.
const CHANGES_PER_RUN: f64 = 4.5;

/// One knob in one phase: its coverage (0..1), the full runs its values still lack, and with a model the
/// expected loss (mean over the goals) and the chance of a wrong call (the worst goal).
pub(super) struct Knob { pub(super) covered: f64, pub(super) lacking: f64, pub(super) loss: Option<f64>, pub(super) wrong: Option<f64> }

/// Full runs per (knob, value), counted as `progress` counts them: other kernels bring a value half way.
fn value_runs(cal: &Calibration, phase: Phase) -> BTreeMap<(&str, &str), f64> {
    let bv = calib::bench_version(phase);
    let mut n: BTreeMap<(&str, &str), (f64, f64)> = BTreeMap::new();
    for r in cal.rows.iter().filter(|r| r.phase == phase && !r.field && r.bv == bv) {
        let (say, here) = (cal.row_say(r), cal.this_kernel(&r.kernel));
        for (k, v) in &r.cfg { let e = n.entry((k, v)).or_default(); if here { e.0 += say } else { e.1 += say } }
    }
    n.into_iter().map(|(k, (here, other))| (k, here + other.min(BASE_RUNS / 2.0))).collect()
}

/// (expected loss, worst chance of a wrong call) per knob of one phase, from the phase's model. A knob the
/// model has never seen is as open as a typical knob was before its first run.
fn losses(cal: &Calibration, phase: Phase, factors: &[Factor], base: &Cfg) -> BTreeMap<String, (f64, f64)> {
    let mut out: BTreeMap<String, (f64, f64)> = BTreeMap::new();
    let Some(pf) = cal.phase_fit(phase) else { return out };
    let models = goal_models(&pf.set.space, &pf.fits, phase);
    let goals = models.len().max(1) as f64;
    for (_, m) in models {
        let (known, new): (Vec<&Factor>, Vec<&Factor>) = factors.iter().partition(|f| pf.set.space.has(&f.key));
        let mut j = Joint { idle: None, load: None, io: None, dev: None, share: 0.5, ctxs: if base.is_empty() { Vec::new() } else { vec![(1.0, base.clone())] } };
        match phase { Phase::Idle => j.idle = Some(m), Phase::Load => j.load = Some(m), Phase::Io => j.io = Some(m), Phase::Dev => j.dev = Some(m) }
        let cands = known.iter().map(|f| std::iter::once((f.reference.clone(), 0.0))
            .chain(f.values.iter().map(|v| (v.clone(), model::modest_cost_at(SEARCH_AT.1, &f.reference, v)))).collect()).collect();
        let p = Problem::new(&j, known.iter().map(|f| f.key.clone()).collect(), cands, Vec::new(), model::RISK_Z, SEARCH_AT.0, cal.unsafe_sets.clone());
        let mut sel = p.optimize(&vec![0; known.len()], &mut Rng::new(7), 2);
        p.prune(&mut sel, model::RISK_Z, SEARCH_AT.0);
        let targets = p.targets(&sel, SEARCH_AT.0);
        let mut before: Vec<f64> = targets.iter().map(|t| p.prior_sd(t)).filter(|s| s.is_finite() && *s > 0.0).collect();
        let typical = calib::median(&mut before).unwrap_or(0.0);
        let mut note = |k: &str, loss: f64, wrong: f64| { let e = out.entry(k.to_owned()).or_default(); e.0 += loss / goals; e.1 = e.1.max(wrong); };
        for t in &targets { note(&known[t.i].key, t.regret(), t.pwrong); }
        if typical > 0.0 { for f in new { note(&f.key, model::gain_of_knowing(SEARCH_AT.0, typical), 0.5); } }
    }
    out
}

/// Every planned knob. `models`: also fit the phases' models (seconds on a long log).
pub(super) fn knobs(cal: &Calibration, items: &[Item], cx: &str, models: bool) -> BTreeMap<(usize, String), Knob> {
    let mut out = BTreeMap::new();
    for ph in Phase::ALL {
        let its: Vec<&Item> = items.iter().filter(|i| i.phase == ph).collect();
        if its.is_empty() { continue; }
        let runs = value_runs(cal, ph);
        let loss = if models { losses(cal, ph, &phase_factors(&its), &cal.ctx_cfg(ph, cx)) } else { BTreeMap::new() };
        for i in its {
            // A value that is never run (unsafe on its own) is nothing the group lacks.
            let counts: Vec<f64> = i.values.iter().filter(|v| !cal.avoid_cfg(&[(i.key.clone(), (*v).clone())]))
                .map(|v| runs.get(&(i.key.as_str(), v.as_str())).copied().unwrap_or(0.0).min(BASE_RUNS)).collect();
            let covered = if counts.is_empty() { 1.0 } else { counts.iter().sum::<f64>() / (counts.len() as f64 * BASE_RUNS) };
            let l = loss.get(&i.key);
            out.insert((ph.idx(), i.key.clone()), Knob { covered, lacking: counts.iter().map(|c| BASE_RUNS - c).sum(), loss: l.map(|l| l.0), wrong: l.map(|l| l.1) });
        }
    }
    out
}

/// The groups that have something to measure here, in the table's order, each with its `need` (0..1, the
/// neediest is 1) and what it is made of. Second: whether a model judged them; a log too young for one is
/// judged by its coverage. Where only some phases have a model, a knob of the others counts like the most
/// doubtful one that was judged.
pub(super) fn groups(cal: &Calibration, items: &[Item], cx: &str, models: bool, scale: f64) -> (Value, bool) {
    let all = knobs(cal, items, cx, models);
    let worst = all.values().filter_map(|k| k.loss).fold(0.0, f64::max);
    let judged = worst > 0.0;
    let table = |k: &str| tune::find(k).map_or(match k { centurion_helpers::autotune::SLICE_KEY => "Scheduler", EPP_DIES_KEY => "CPU", _ => "Memory" }, |t| t.group);
    let round = |x: f64| (x * 1e4).round() / 1e4;
    let mut out: Vec<(f64, Value)> = Vec::new();
    for g in calib::GROUPS {
        let its: Vec<&Item> = items.iter().filter(|i| calib::group_of(&i.key, table(&i.key)) == g).collect();
        if its.is_empty() { continue; }
        let mut keys: BTreeMap<&str, (f64, f64, bool, Vec<&str>)> = BTreeMap::new();
        let (mut covered, mut minutes, mut loss, mut modelled) = (0.0, 0.0, 0.0, false);
        for i in &its {
            let Some(k) = all.get(&(i.phase.idx(), i.key.clone())) else { continue };
            covered += k.covered / its.len() as f64;
            minutes += k.lacking / CHANGES_PER_RUN * est_secs(i.phase, union_benches(i.phase, &[i]), scale) / 60.0;
            let l = k.loss.unwrap_or(worst);
            modelled |= k.loss.is_some();
            loss += l;
            let e = keys.entry(&i.key).or_insert((1.0, 0.0, false, Vec::new()));
            e.0 = e.0.min(k.covered);
            e.1 += l;
            e.2 |= k.covered < 0.9 || k.wrong.is_some_and(|w| w >= OPEN);
            e.3.push(i.phase.name());
        }
        let phases: BTreeSet<&str> = its.iter().map(|i| i.phase.name()).collect();
        let open = keys.values().filter(|k| k.2).count();
        let weight = if judged { loss } else { its.iter().filter_map(|i| all.get(&(i.phase.idx(), i.key.clone()))).map(|k| 1.0 - k.covered).sum() };
        out.push((weight, json!({"id": g, "knobs": keys.len(), "open": open, "coverage": round(covered), "minutes_to_cover": (minutes * 10.0).round() / 10.0,
            "expected_loss": modelled.then(|| round(loss)), "phases": phases,
            "keys": keys.iter().map(|(k, (c, l, open, ph))| json!({"key": k, "label": tune::find(k).map(|t| t.label), "coverage": round(*c),
                "expected_loss": modelled.then(|| round(*l)), "open": open, "phases": ph})).collect::<Vec<_>>()})));
    }
    let top = out.iter().map(|(w, _)| *w).fold(0.0, f64::max);
    (Value::Array(out.into_iter().map(|(w, mut v)| { v["need"] = json!(if top > 0.0 { round(w / top) } else { 0.0 }); v }).collect()), judged)
}

#[cfg(test)]
mod tests {
    use super::*;
    fn item(key: &str, phase: Phase, values: &[&str]) -> Item {
        Item { key: key.into(), phase, benches: Benches::default(), reference: "0".into(), values: values.iter().map(|v| v.to_string()).collect(), secs: 10.0 }
    }
    fn row(i: u64, cfg: Cfg, y: f64) -> Row {
        Row { phase: Phase::Load, sess: 1 + i / 24, pos: (i % 24) as f64 / 24.0, t: 100 + i, kernel: "6.18.0".into(), cfg, y: [y, y * 0.1, f64::NAN, f64::NAN], w: 1.0,
              bv: calib::bench_version(Phase::Load), tc: f64::NAN, ..Default::default() }
    }
    #[test]
    fn a_group_without_runs_needs_them_most() {
        let items = [item("kernel.sched_autogroup", Phase::Load, &["1"]), item("vm.swappiness", Phase::Load, &["10", "100"])];
        let mut c = Calibration::default();
        c.kernel = "6.18.0".into();
        for i in 0..12 { c.rows.push(row(i, vec![("kernel.sched_autogroup".into(), "1".into())], 0.0)); }
        let (g, judged) = groups(&c, &items, "", false, 1.0);
        assert!(!judged);
        // Twelve runs of one knob make no model: the coverage still ranks the groups.
        let (young, _) = groups(&Calibration::default(), &items, "", true, 1.0);
        assert!(young.as_array().unwrap().iter().any(|x| x["need"] == json!(1.0)), "{young}");
        let find = |id: &str| g.as_array().unwrap().iter().find(|x| x["id"] == id).cloned().unwrap();
        assert_eq!(g.as_array().unwrap().len(), 2); // groups with nothing to test are left out
        assert_eq!((find("sched")["coverage"].as_f64(), find("sched")["open"].as_u64()), (Some(1.0), Some(0)));
        assert_eq!((find("memory")["coverage"].as_f64(), find("memory")["need"].as_f64()), (Some(0.0), Some(1.0)));
        assert!(find("memory")["minutes_to_cover"].as_f64().unwrap() > 0.0 && find("sched")["minutes_to_cover"] == json!(0.0));
        assert!(find("memory")["expected_loss"].is_null()); // nothing invented without a model
    }
    #[test]
    fn a_clear_effect_is_settled_and_a_new_knob_is_not() {
        let mut c = Calibration::default();
        c.kernel = "6.18.0".into();
        for k in ["kernel.sched_autogroup", "vm.swappiness"] { c.refs.insert(k.into(), "0".into()); }
        let mut rng = Rng::new(3);
        for i in 0..72u64 {
            let (a, b) = (rng.unit() < 0.5, rng.unit() < 0.5);
            let mut cfg: Cfg = Vec::new();
            if a { cfg.push(("kernel.sched_autogroup".into(), "1".into())); }
            if b { cfg.push(("vm.swappiness".into(), "10".into())); }
            c.rows.push(row(i, cfg, if a { 0.3 } else { 0.0 } - if b { 0.3 } else { 0.0 } + 0.01 * (rng.unit() - 0.5)));
        }
        let items = [item("kernel.sched_autogroup", Phase::Load, &["1"]), item("vm.swappiness", Phase::Load, &["10"]), item("cpu.boost", Phase::Load, &["1"])];
        let k = knobs(&c, &items, "", true);
        let loss = |key: &str| k[&(Phase::Load.idx(), key.to_owned())].loss.unwrap();
        assert!(loss("cpu.boost") > 3.0 * loss("kernel.sched_autogroup") && loss("cpu.boost") > 3.0 * loss("vm.swappiness"),
                "new {} settled {} {}", loss("cpu.boost"), loss("kernel.sched_autogroup"), loss("vm.swappiness"));
        let (g, judged) = groups(&c, &items, "", true, 1.0);
        assert!(judged);
        assert_eq!(g.as_array().unwrap().iter().find(|x| x["id"] == "cpu").unwrap()["need"], json!(1.0));
    }
}
