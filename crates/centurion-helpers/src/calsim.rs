//! Decision-quality regression on synthetic machines (roadmap B1).
//!
//! A scenario is a machine with known truth: per knob value an effect vector over the four
//! objectives (latency, throughput, power, memory), pair interactions, dose-response ladders with
//! a peak, and "blind" effects the benchmarks cannot see. Runs are observed through session
//! offsets, OU drift, Student-t (ν = 3) noise with 2 % outliers, a start temperature that rises
//! with the design order, an observed power-budget state and a periodic parasite.
//!
//! The design and the decisions go through the production code: `model::initial_design`,
//! `PhaseSet` fits, `analyse` (doubt-driven picks, per-goal optima) and autotune's `seen_in`.
//!
//! `cargo test --release -p centurion-helpers sim_regression -- --ignored --nocapture` compares the
//! metrics with `tests/sim-baseline.json` (±0.03 absolute each); `CENTURION_SIM_BASELINE=write`
//! rewrites the file (after a deliberate change to the statistics).
#![allow(dead_code)]

use super::*;
use centurion_helpers::autotune::{INCUMBENT, JOINT_MARGIN, JOINT_MODESTY};
use centurion_helpers::model::PhaseSet;

/// Value-level effect: (key, value) -> effect per objective (relative, + = better).
type Eff = BTreeMap<(String, String), [f64; 4]>;

pub struct Noise {
    /// Per-objective run noise (sd).
    pub sd: [f64; 4],
    /// Heavy tails: Student-t with ν = 3 instead of normal, and this share of outlier runs (± 6 sd).
    pub heavy: bool,
    pub outliers: f64,
    /// Per-session offset (sd) and within-session OU drift (mean reversion per run, step sd).
    pub sess_sd: f64,
    pub ou: (f64, f64),
    /// Effect of the start temperature (0 cool .. 1 hot, rises with the design order) per objective;
    /// the temperature itself is recorded in the row (`tc`), as the real runner does.
    pub temp: [f64; 4],
    /// Power-budget exhaustion: effect on throughput and power when the budget is spent;
    /// it drains with every run and refills at a reference run (PL1 tau / STAPM-like).
    pub budget: f64,
    /// Periodic parasite: every `period` runs, two runs lose `amp` on latency and throughput.
    pub parasite: Option<(usize, f64)>,
}

impl Noise {
    fn iid(sd: f64) -> Noise { Noise { sd: [sd; 4], heavy: false, outliers: 0.0, sess_sd: 0.0, ou: (0.0, 0.0), temp: [0.0; 4], budget: 0.0, parasite: None } }
}

pub struct Scenario {
    pub name: &'static str,
    pub factors: Vec<Factor>,
    pub main: Eff,
    pub pairs: Vec<((String, String), (String, String), [f64; 4])>,
    /// Effects the benchmarks cannot see (they count in the truth, never in a row).
    pub blind: Eff,
    /// Objectives the benchmarks measure (others are NaN in the rows).
    pub measured: [bool; 4],
    pub noise: Noise,
    pub budget: usize,
    pub sessions: usize,
}

fn fac(k: &str, r: &str, v: &[&str]) -> Factor { Factor { key: k.into(), reference: r.into(), values: v.iter().map(|s| s.to_string()).collect() } }
fn kv(k: &str, v: &str) -> (String, String) { (k.into(), v.into()) }

impl Scenario {
    /// The original 16-knob, single-objective, iid machine of `sim` (same truth, x2 as in `sim::noisy`).
    pub fn classic() -> Scenario {
        let o = |x: f64| [2.0 * x, 0.0, 0.0, 0.0];
        let main: Eff = [(kv("vm.a", "1"), 0.05), (kv("vm.b", "1"), 0.04), (kv("vm.c", "2"), 0.03), (kv("vm.c", "4"), 0.06), (kv("cpu.a", "1"), 0.05),
                         (kv("cpu.b", "1"), 0.03), (kv("vm.d", "1"), 0.06), (kv("vm.e", "1"), 0.06), (kv("cpu.d", "1"), -0.05), (kv("vm.f", "1"), -0.04),
                         (kv("cpu.e", "1"), 0.03)].into_iter().map(|(k, x)| (k, o(x))).collect();
        let pairs = vec![(kv("vm.a", "1"), kv("vm.b", "1"), o(0.08)), (kv("cpu.a", "1"), kv("cpu.c", "1"), o(0.06)), (kv("vm.c", "4"), kv("cpu.a", "1"), o(0.05)),
                         (kv("vm.d", "1"), kv("vm.e", "1"), o(-0.06)), (kv("cpu.b", "1"), kv("cpu.e", "1"), o(-0.08))];
        Scenario { name: "classic", factors: super::sim::factors(), main, pairs, blind: Eff::new(), measured: [true, false, false, false],
                   noise: Noise::iid(0.05), budget: 100, sessions: 1 }
    }

    /// 48 knobs (binary, unordered choices, numeric ladders with a peaked dose response), four
    /// objectives with trade-offs, interactions, blind effects and every disturbance of `Noise`.
    pub fn realistic(seed: u64) -> Scenario {
        let mut rng = Rng::new(seed);
        let gauss = |rng: &mut Rng| normal(rng);
        let mut factors = Vec::new();
        let mut main = Eff::new();
        let vec_for = |rng: &mut Rng| -> [f64; 4] {
            let mut e = [0.0; 4];
            if rng.unit() < 0.4 { return e; } // null knob
            let p = rng.below(4);
            e[p] = 0.08 * gauss(rng); // the scale of `classic` (effects x2)
            if rng.unit() < 0.3 { let q = (p + 1 + rng.below(3)) % 4; e[q] = -0.5 * e[p]; } // trade-off
            e
        };
        for i in 0..30 {
            let k = format!("b{i:02}");
            main.insert((k.clone(), "1".into()), vec_for(&mut rng));
            factors.push(fac(&k, "0", &["1"]));
        }
        for i in 0..10 {
            let k = format!("c{i:02}");
            for v in ["b", "c"] { main.insert((k.clone(), v.into()), vec_for(&mut rng)); }
            factors.push(fac(&k, "a", &["b", "c"]));
        }
        let ladder = ["1", "2", "8", "16", "32"];
        for i in 0..8 {
            let k = format!("n{i:02}");
            let shape = vec_for(&mut rng);
            let peak = rng.unit() * 5.0;
            let g = |v: f64| (-(v.log2() - peak).powi(2) / 2.0).exp();
            for v in ladder { main.insert((k.clone(), v.into()), shape.map(|x| 2.0 * x * (g(v.parse().unwrap()) - g(4.0)))); }
            factors.push(fac(&k, "4", &ladder));
        }
        let live: Vec<(String, String)> = main.iter().filter(|(_, e)| e.iter().any(|x| *x != 0.0)).map(|(k, _)| k.clone()).collect();
        let mut pairs = Vec::new();
        for _ in 0..8 {
            let (a, b) = (live[rng.below(live.len())].clone(), live[rng.below(live.len())].clone());
            if a.0 == b.0 { continue; }
            let mut e = [0.0; 4];
            e[rng.below(4)] = if rng.unit() < 0.5 { 0.06 } else { -0.06 };
            pairs.push((a, b, e));
        }
        let mut blind = Eff::new();
        for _ in 0..4 {
            let k = live[rng.below(live.len())].clone();
            let mut e = [0.0; 4];
            e[2] = -0.08; // e.g. a power cost no sub-second benchmark sees
            blind.insert(k, e);
        }
        Scenario { name: "realistic", factors, main, pairs, blind, measured: [true; 4],
                   noise: Noise { sd: [0.04, 0.02, 0.03, 0.02], heavy: true, outliers: 0.02, sess_sd: 0.03, ou: (0.1, 0.01),
                                  temp: [0.02, -0.03, -0.02, 0.0], budget: 0.03, parasite: Some((17, 0.08)) },
                   budget: 240, sessions: 3 }
    }

    /// The realistic machine with every effect removed: pure noise (all disturbances kept).
    pub fn noise(seed: u64) -> Scenario {
        Scenario { name: "noise", main: Eff::new(), pairs: Vec::new(), blind: Eff::new(), ..Scenario::realistic(seed) }
    }

    fn sum(&self, eff: &Eff, cfg: &Cfg) -> [f64; 4] {
        let mut y = [0.0; 4];
        for kv in cfg { if let Some(e) = eff.get(kv) { for o in 0..4 { y[o] += e[o]; } } }
        y
    }
    /// What the benchmarks can see of `cfg` (per objective, relative to the reference).
    pub fn visible(&self, cfg: &Cfg) -> [f64; 4] {
        let mut y = self.sum(&self.main, cfg);
        for (a, b, e) in &self.pairs { if cfg.contains(a) && cfg.contains(b) { for o in 0..4 { y[o] += e[o]; } } }
        y
    }
    /// The truth: visible plus blind effects.
    pub fn truth(&self, cfg: &Cfg) -> [f64; 4] {
        let (v, b) = (self.visible(cfg), self.sum(&self.blind, cfg));
        std::array::from_fn(|o| v[o] + b[o])
    }
    /// A goal's true net utility: its weights over the truth, plus the modesty cost of the changes.
    pub fn net(&self, g: Goal, cfg: &Cfg) -> f64 {
        let (w, t) = (goal_wts(g, Phase::Load), self.truth(cfg));
        (0..4).map(|o| w[o] * t[o]).sum::<f64>() + self.modesty(cfg)
    }
    fn modesty(&self, cfg: &Cfg) -> f64 {
        cfg.iter().map(|(k, v)| self.factors.iter().find(|f| f.key == *k).map_or(0.0, |f| model::modest_cost(&f.reference, v))).sum()
    }
    /// Best configuration of the truth for goal `g`: coordinate search with restarts.
    pub fn optimum(&self, g: Goal) -> Cfg {
        let mut rng = Rng::new(1);
        let mut best: (f64, Cfg) = (f64::MIN, Vec::new());
        for r in 0..24 {
            let mut c: Cfg = Vec::new();
            if r > 0 { for f in &self.factors { if rng.unit() < 0.3 { c.push((f.key.clone(), f.values[rng.below(f.values.len())].clone())); } } }
            loop {
                let mut imp = false;
                for f in &self.factors {
                    for v in std::iter::once(f.reference.clone()).chain(f.values.iter().cloned()) {
                        let mut d: Cfg = c.iter().filter(|(k, _)| *k != f.key).cloned().collect();
                        if v != f.reference { d.push((f.key.clone(), v)); }
                        if self.net(g, &d) > self.net(g, &c) + 1e-12 { c = d; imp = true; }
                    }
                }
                if !imp { break; }
            }
            let u = self.net(g, &c);
            if u > best.0 { best = (u, c); }
        }
        best.1
    }
    /// The same machine with every effect `f` times as large (small effects make borderline choices).
    fn scaled(mut self, f: f64) -> Scenario {
        for e in self.main.values_mut().chain(self.blind.values_mut()).chain(self.pairs.iter_mut().map(|p| &mut p.2)) { for x in e { *x *= f; } }
        self
    }
    /// Knobs with no effect at all (truth and interactions): what a "seen" verdict must not flag.
    pub fn null_keys(&self) -> Vec<String> {
        self.factors.iter().filter(|f| {
            let touch = |(k, _): &(String, String)| *k == f.key;
            !self.main.iter().any(|(kv, e)| touch(kv) && e.iter().any(|x| *x != 0.0)) && !self.blind.keys().any(touch)
                && !self.pairs.iter().any(|(a, b, _)| touch(a) || touch(b))
        }).map(|f| f.key.clone()).collect()
    }
}

fn normal(rng: &mut Rng) -> f64 { (-2.0 * (1.0 - rng.unit()).ln()).sqrt() * (std::f64::consts::TAU * rng.unit()).cos() }
/// Student-t with ν = 3, scaled to unit sd (the sd of t3 is √3).
fn t3(rng: &mut Rng) -> f64 { let chi = (0..3).map(|_| normal(rng).powi(2)).sum::<f64>(); normal(rng) / (chi / 3.0).sqrt() / 3f64.sqrt() }

/// The observation process of one design (sessions, drift, temperature, budget, parasite).
struct Bench<'a> { sc: &'a Scenario, rng: Rng, rows: Vec<model::Row>, sess: u64, off: [f64; 4], ou: [f64; 4], budget: f64, n: usize, in_sess: usize }

impl<'a> Bench<'a> {
    fn new(sc: &'a Scenario, seed: u64) -> Bench<'a> { Bench { sc, rng: Rng::new(seed), rows: Vec::new(), sess: 0, off: [0.0; 4], ou: [0.0; 4], budget: 1.0, n: 0, in_sess: 0 } }
    fn session(&mut self) {
        self.sess += 1;
        self.in_sess = 0;
        let sd = self.sc.noise.sess_sd;
        self.off = std::array::from_fn(|_| sd * normal(&mut self.rng));
        self.ou = [0.0; 4];
        self.budget = 1.0;
    }
    fn run(&mut self, cfg: &Cfg) {
        let nz = &self.sc.noise;
        let per = (self.sc.budget / self.sc.sessions).max(1);
        let tc = (self.in_sess as f64 / per as f64).min(1.0) * 0.8 + 0.2 * self.rng.unit();
        let parasite = nz.parasite.is_some_and(|(p, _)| self.n % p < 2);
        let outlier = self.rng.unit() < nz.outliers;
        let vis = self.sc.visible(cfg);
        let mut y = [f64::NAN; 4];
        for o in 0..4 {
            self.ou[o] += -nz.ou.0 * self.ou[o] + nz.ou.1 * normal(&mut self.rng);
            let e = if nz.heavy { t3(&mut self.rng) } else { normal(&mut self.rng) };
            let mut v = vis[o] + self.off[o] + self.ou[o] + nz.temp[o] * tc + nz.sd[o] * e;
            if o == 1 || o == 2 { v -= nz.budget * (1.0 - self.budget); }
            if parasite && o < 2 { v -= nz.parasite.map_or(0.0, |(_, a)| a); }
            if outlier { v += 6.0 * nz.sd[o] * if self.rng.unit() < 0.5 { 1.0 } else { -1.0 }; }
            if self.sc.measured[o] { y[o] = v; }
        }
        let budget = 1.0 - self.budget; // observed exhaustion before this probe
        self.budget = if cfg.is_empty() { 1.0 } else { self.budget * 0.85 };
        self.rows.push(model::Row { cfg: cfg.clone(), y, w: 1.0, sess: self.sess, pos: (self.in_sess as f64 / per as f64).min(1.0), t: self.n as f64 * 6.0, tc, budget });
        self.n += 1;
        self.in_sess += 1;
    }
}

/// Fits of the rows so far (the production path).
fn fit(fs: &[Factor], rows: &[model::Row]) -> Option<(PhaseSet, [Option<Arc<model::Fit>>; 4])> {
    // The runner records the power budget relative to its session's median (rows_on), not raw.
    let mut rows = rows.to_vec();
    let sessions: std::collections::BTreeSet<u64> = rows.iter().map(|r| r.sess).collect();
    for s in sessions {
        let mut v: Vec<f64> = rows.iter().filter(|r| r.sess == s).map(|r| r.budget).collect();
        let m = calib::median(&mut v).unwrap_or(0.0);
        for r in rows.iter_mut().filter(|r| r.sess == s) { r.budget -= m; }
    }
    let ps = PhaseSet::build(fs.to_vec(), rows)?;
    let fits = std::array::from_fn(|o| ps.fit_obj(o, None, 1));
    Some((ps, fits))
}

/// How the simulated session chooses its runs: the margin and modesty of the search, and the opt-in
/// flags `CENTURION_LOCAL_SENSITIVITY`, `CENTURION_FAST_SCAN` and `CENTURION_DEPENDENCY_CHECK`.
#[derive(Clone, Copy)]
struct Search { at: (f64, f64), local: bool, fast: bool, dependency: bool, by: Pick, cover: usize }
const PLAIN: Search = Search { at: SEARCH_AT, local: false, fast: false, dependency: false, by: BATCH_BY, cover: 2 };

fn analysis(fs: &[Factor], rows: &[model::Row], want: usize, rng: &mut Rng) -> Option<(Analysis, PhaseSet, [Option<Arc<model::Fit>>; 4])> {
    analysis_with(fs, rows, want, rng, PLAIN)
}
fn analysis_with(fs: &[Factor], rows: &[model::Row], want: usize, rng: &mut Rng, how: Search) -> Option<(Analysis, PhaseSet, [Option<Arc<model::Fit>>; 4])> {
    let (ps, fits) = fit(fs, rows)?;
    let an = analyse(goal_models(&ps.space, &fits, Phase::Load), Phase::Load, fs, &[], want, 0, 6, rng, &Vec::new(), &Choice { cost: &|_| 1.0, heat: false, local_sensitivity: how.local, at: how.at, own: None, by: how.by })?;
    Some((an, ps, fits))
}

/// One calibration: per session reference runs (one every 6), a space-filling start in the first
/// session, doubt-driven picks after; then the final decisions.
fn calibrate(sc: &Scenario, seed: u64) -> Option<(Analysis, PhaseSet, [Option<Arc<model::Fit>>; 4])> { calibrate_with(sc, seed, PLAIN) }
/// The budget is time in units of a full run: a fast run costs its share of one (`est_secs` of the idle
/// suite). A dependency check repeats a single-knob run of the session in a coverage slot, on the
/// runner's schedule; it always finds one here, so its cost is an upper bound.
fn calibrate_with(sc: &Scenario, seed: u64, how: Search) -> Option<(Analysis, PhaseSet, [Option<Arc<model::Fit>>; 4])> {
    let suite = |cpu_mem: bool| est_secs(Phase::Idle, Benches { idle: true, cpu: true, cpu_mem, settle: true, ..Benches::default() }, 1.0);
    let fast_cost = suite(false) / suite(true);
    let mut b = Bench::new(sc, seed);
    let mut rng = Rng::new(seed ^ 0xD5);
    let per = sc.budget / sc.sessions;
    let mut spent = 0.0;
    let mut tries = 0;
    let mut design_run = |b: &mut Bench, c: &Cfg, decision: bool| {
        tries += 1;
        let full = full_design_probe(how.fast, false, decision, tries);
        b.run(c);
        if !full { for (o, y) in b.rows.last_mut().expect("just measured").y.iter_mut().enumerate() { if o != 2 { *y = f64::NAN; } } }
        if full { 1.0 } else { fast_cost }
    };
    for s in 0..sc.sessions {
        b.session();
        let first = b.rows.len();
        b.run(&Vec::new());
        spent += 1.0;
        let end = spent + (per - 1) as f64;
        if s == 0 {
            for (i, c) in model::initial_design(&sc.factors, (per as f64 * 0.8) as usize, &mut rng).into_iter().enumerate() {
                spent += design_run(&mut b, &c, false);
                if ref_due(i) { b.run(&Vec::new()); spent += 1.0; }
            }
        }
        let (mut batches, mut used): (usize, Vec<Cfg>) = (0, Vec::new());
        while spent + 6.0 <= end {
            let Some((an, _, _)) = analysis_with(&sc.factors, &b.rows, 5, &mut rng, how) else { break };
            let decision = an.picks.clone();
            let mut picks = if an.picks.is_empty() { model::initial_design(&sc.factors, 5, &mut rng) } else {
                cover_with(an.picks, 5, how.cover, &sc.factors, &Mix::lean(), b.rows.iter().map(|r| r.cfg.clone()).collect(), &mut rng)
            };
            let mut repeat = None;
            if dependency_due(how.dependency, false, used.len(), batches, picks.len() == 5) {
                repeat = b.rows[first..].iter().map(|r| &r.cfg).find(|c| c.len() == 1 && !used.contains(c)).cloned();
                if let Some(c) = &repeat { used.push(c.clone()); *picks.last_mut().expect("a full batch") = c.clone(); }
            }
            for c in picks { spent += design_run(&mut b, &c, decision.contains(&c) || repeat.as_ref() == Some(&c)); }
            b.run(&Vec::new());
            spent += 1.0;
            batches += 1;
        }
    }
    analysis_with(&sc.factors, &b.rows, 0, &mut rng, how)
}

/// Per goal: wrong-decision rate over the knobs and regret; overall: 90 % interval coverage of the
/// optima's predicted gain (against what the benchmarks can see) and the false "seen" rate.
#[derive(Debug, Default)]
pub struct Metrics { pub wrong: [f64; 4], pub regret: [f64; 4], pub cover: f64, pub false_seen: f64 }

fn value_of(cfg: &Cfg, k: &str) -> Option<String> { cfg.iter().find(|(a, _)| a == k).map(|(_, v)| v.clone()) }

pub fn evaluate(sc: &Scenario, seeds: &[u64]) -> Metrics {
    let mut m = Metrics::default();
    let (mut cov, mut cov_n, mut seen, mut seen_n) = (0.0, 0.0, 0.0, 0.0);
    let nulls = sc.null_keys();
    let opt: Vec<Cfg> = Goal::ALL.iter().map(|g| sc.optimum(*g)).collect();
    for &seed in seeds {
        let Some((an, ps, fits)) = calibrate(sc, seed) else { continue };
        for (gi, g) in Goal::ALL.iter().enumerate() {
            let Some((_, cfg, mu, sd)) = an.optima.iter().find(|o| o.0 == *g) else { continue };
            let wrong = sc.factors.iter().filter(|f| value_of(cfg, &f.key) != value_of(&opt[gi], &f.key)).count();
            m.wrong[gi] += wrong as f64 / sc.factors.len() as f64 / seeds.len() as f64;
            m.regret[gi] += (sc.net(*g, &opt[gi]) - sc.net(*g, cfg)) / seeds.len() as f64;
            let (w, v) = (goal_wts(*g, Phase::Load), sc.visible(cfg));
            let gain: f64 = (0..4).filter(|o| sc.measured[*o]).map(|o| w[o] * v[o]).sum();
            if *sd > 0.0 { cov += f64::from((gain - mu).abs() <= 1.645 * sd); cov_n += 1.0; }
        }
        if let Some(model) = Model::new(ps.space.clone(), fits.clone(), [1.0; 4]) {
            let j = Joint::new(None, Some(model), None, 1.0);
            for k in &nulls { seen += f64::from(centurion_helpers::autotune::seen_in(&j, k)); seen_n += 1.0; }
        }
    }
    m.cover = if cov_n > 0.0 { cov / cov_n } else { f64::NAN };
    m.false_seen = if seen_n > 0.0 { seen / seen_n } else { 0.0 };
    m
}

impl Metrics {
    fn to_json(&self) -> Value {
        let r = |x: f64| (x * 1000.0).round() / 1000.0;
        json!({"wrong": self.wrong.map(r), "regret": self.regret.map(r), "cover": r(self.cover), "false_seen": r(self.false_seen)})
    }
}

const TOL: f64 = 0.03;

#[test]
#[ignore]
fn sim_regression() {
    let path = std::path::Path::new(env!("CARGO_MANIFEST_DIR")).join("tests/sim-baseline.json");
    // Twelve seeds: with three, one calibration moved the mean regret by more than TOL.
    let scenarios = [(Scenario::classic(), (100..112).collect::<Vec<u64>>()), (Scenario::realistic(7), (1..=12).collect())];
    let mut out = serde_json::Map::new();
    // One null knob called seen moves false_seen by a whole step, which can be more
    // than TOL: within one step it is the 5 % the seen test allows, and the floating-point rounding
    // of another machine's libm flips such a borderline verdict.
    let step: std::collections::HashMap<&str, f64> = scenarios.iter()
        .map(|(sc, seeds)| (sc.name, 1.0 / (sc.null_keys().len() * seeds.len()).max(1) as f64)).collect();
    // The same for cover90: one optimum's interval per goal and seed, and one interval may move.
    let cover_step: std::collections::HashMap<&str, f64> = scenarios.iter()
        .map(|(sc, seeds)| (sc.name, 1.0 / (Goal::ALL.len() * seeds.len()).max(1) as f64)).collect();
    eprintln!("{:<10} {:<10} {:>8} {:>8} {:>8} {:>8}", "scenario", "goal", "wrong", "regret", "cover90", "false seen");
    for (sc, seeds) in &scenarios {
        let m = evaluate(sc, seeds);
        for (gi, g) in Goal::ALL.iter().enumerate() {
            eprintln!("{:<10} {:<10} {:>8.3} {:>8.3} {:>8.3} {:>8.3}", sc.name, g.key(), m.wrong[gi], m.regret[gi], m.cover, m.false_seen);
        }
        out.insert(sc.name.into(), m.to_json());
    }
    let now = Value::Object(out);
    if std::env::var("CENTURION_SIM_BASELINE").as_deref() == Ok("write") || !path.exists() {
        std::fs::write(&path, serde_json::to_string_pretty(&now).unwrap() + "\n").unwrap();
        eprintln!("baseline written to {}", path.display());
        return;
    }
    let base: Value = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).unwrap();
    let mut bad = Vec::new();
    for (sc, m) in now.as_object().unwrap() {
        for (k, v) in m.as_object().unwrap() {
            let (a, b) = (v.as_array().cloned().unwrap_or_else(|| vec![v.clone()]), base[sc][k].as_array().cloned().unwrap_or_else(|| vec![base[sc][k].clone()]));
            for (i, (x, y)) in a.iter().zip(&b).enumerate() {
                let (x, y) = (x.as_f64().unwrap_or(f64::NAN), y.as_f64().unwrap_or(f64::NAN));
                let tol = match k.as_str() {
                    "false_seen" => TOL.max(step[sc.as_str()] + 1e-3), // metrics are rounded to 3 decimals
                    "cover" => TOL.max(cover_step[sc.as_str()] + 1e-3),
                    _ => TOL,
                };
                if !((x - y).abs() <= tol || x.is_nan() && y.is_nan()) { bad.push(format!("{sc}.{k}[{i}]: {x:.3} vs baseline {y:.3}")); }
            }
        }
    }
    assert!(bad.is_empty(), "decision quality moved beyond ±{TOL} (false_seen: one null knob; cover: one interval) (CENTURION_SIM_BASELINE=write to accept):\n{}", bad.join("\n"));
}

#[test]
fn scenarios_are_well_formed() {
    let sc = Scenario::realistic(7);
    assert_eq!(sc.factors.len(), 48);
    assert!(sc.null_keys().len() >= 5, "null knobs exist for the false-seen rate");
    assert!(!sc.blind.is_empty() && sc.pairs.len() >= 4);
    // A ladder has a peak somewhere: not every value moves the same way.
    let lad = &sc.factors[40];
    assert_eq!(lad.values.len(), 5);
    // Truth = visible + blind; the classic scenario reproduces `sim::truth` (x2 on latency).
    let c = Scenario::classic();
    for cfg in [vec![kv("vm.a", "1"), kv("vm.b", "1")], vec![kv("vm.c", "4"), kv("cpu.a", "1"), kv("cpu.c", "1")], vec![kv("cpu.b", "1"), kv("cpu.e", "1")]] {
        assert!((c.truth(&cfg)[0] - 2.0 * super::sim::truth(&cfg)).abs() < 1e-12, "{cfg:?}");
    }
    let opt = c.optimum(Goal::Gaming);
    assert!(c.net(Goal::Gaming, &opt) > c.net(Goal::Gaming, &Vec::new()));
    // The observation process is deterministic per seed.
    let (mut a, mut b) = (Bench::new(&sc, 5), Bench::new(&sc, 5));
    a.session(); b.session();
    for _ in 0..20 { a.run(&vec![kv("b00", "1")]); b.run(&vec![kv("b00", "1")]); }
    assert_eq!(a.rows.iter().map(|r| r.y[0].to_bits()).collect::<Vec<_>>(), b.rows.iter().map(|r| r.y[0].to_bits()).collect::<Vec<_>>());
    let ys: Vec<f64> = a.rows.iter().map(|r| r.y[1]).collect();
    assert!(ys.windows(2).any(|w| w[0] != w[1]), "noise present");
}

#[test]
fn a_batch_keeps_the_best_picks_and_measures_what_the_log_lacks() {
    let fs = [fac("a", "0", &["1"]), fac("b", "0", &["1"]), fac("c", "0", &["1", "2"])];
    let picks: Vec<Cfg> = (0..5).map(|_| vec![kv("a", "1")]).collect();
    let seen: Vec<Cfg> = (0..20).map(|_| vec![kv("a", "1"), kv("b", "1"), kv("c", "1")]).collect();
    let mix = Mix { cluster: 0.0, spread_k: (1, 1), ..Mix::lean() };
    let got = with_coverage(picks.clone(), 5, &fs, &mix, seen, &mut Rng::new(1));
    assert_eq!(got.len(), 5, "the batch size does not change");
    assert_eq!(got[..3], picks[..3]);
    assert!(got[3..].contains(&vec![kv("c", "2")]), "the value the log lacks: {got:?}");
}

/// "Seen" verdicts against the truth: the share of no-effect knobs called seen, and the share of
/// knobs with a visible effect of >= 3 posterior sd (one value alone, one objective) called seen.
#[derive(Debug)]
struct SeenRates {
    false_seen: f64, detect: f64, old_false: f64, old_detect: f64,
    null_count: usize, strong_count: usize, unknown_null: usize, unknown_strong: usize,
}

fn seen_rates(sc: &Scenario, seeds: &[u64]) -> SeenRates {
    let nulls = sc.null_keys();
    let (mut f, mut old_f, mut fn_, mut d, mut old_d, mut dn) = (0.0, 0.0, 0.0, 0.0, 0.0, 0.0);
    let (mut unknown_null, mut unknown_strong) = (0, 0);
    for &seed in seeds {
        let (_, ps, fits) = calibrate(sc, seed).expect("simulation calibration failed");
        let model = Model::new(ps.space.clone(), fits.clone(), [1.0; 4]).expect("simulation model failed");
        let j = Joint::new(None, Some(model), None, 1.0);
        for fct in &sc.factors {
            let verdict = centurion_helpers::autotune::assess_seen(&j, &fct.key).verdict();
            let seen = f64::from(verdict == Some(true));
            // Same fits, same posterior-defined strong cohort, same multiplicity.
            // Compare with the old posterior z without refitting or shifting truth.
            let (mut z, mut n) = (0.0f64, 0usize);
            for v in &fct.values {
                let a = [(fct.key.clone(), v.clone())];
                for o in 0..4 {
                    if let Some((mu,var))=j.eval_diff_obj(&a,&[],o).filter(|(m,v)|m.is_finite()&&v.is_finite()&&*v>0.0){
                        z=z.max(mu.abs()/var.sqrt());n+=1;
                    }
                }
            }
            let old=f64::from(n>0 && z>=centurion_helpers::autotune::seen_enter_at(n,0.05)); // the old method at its own 5 %
            if nulls.contains(&fct.key) {
                f += seen; old_f += old; fn_ += 1.0;
                unknown_null += verdict.is_none() as usize;
                continue;
            }
            let strong = fct.values.iter().any(|v| {
                let a = [(fct.key.clone(), v.clone())];
                let truth = sc.visible(&a.to_vec());
                (0..4).any(|o| j.eval_diff_obj(&a, &[], o).is_some_and(|(_, var)| var > 0.0 && truth[o].abs() >= 3.0 * var.sqrt()))
            });
            if strong {
                d += seen; old_d += old; dn += 1.0;
                unknown_strong += verdict.is_none() as usize;
            }
        }
    }
    let frac=|x:f64,n:f64|if n>0.0{x/n}else{f64::NAN};
    SeenRates { false_seen: frac(f, fn_), detect: frac(d, dn), old_false: frac(old_f, fn_), old_detect: frac(old_d, dn),
                null_count: fn_ as usize, strong_count: dn as usize, unknown_null, unknown_strong }
}

/// `seen_rates` over many machine and seed pairs, counted together (one worker per core).
fn pooled_seen_rates(jobs: &[(u64, u64)], machine: fn(u64) -> Scenario) -> SeenRates {
    let next = std::sync::atomic::AtomicUsize::new(0);
    let all = std::sync::Mutex::new(Vec::new());
    std::thread::scope(|s| for _ in 0..std::thread::available_parallelism().map_or(1, |n| n.get()) {
        s.spawn(|| while let Some((m, seed)) = jobs.get(next.fetch_add(1, std::sync::atomic::Ordering::Relaxed)) {
            let r = seen_rates(&machine(*m), &[*seed]);
            all.lock().unwrap().push(r);
        });
    });
    let all = all.into_inner().unwrap();
    assert_eq!(all.len(), jobs.len());
    let (nulls, strongs) = (all.iter().map(|r| r.null_count).sum::<usize>(), all.iter().map(|r| r.strong_count).sum::<usize>());
    let rate = |x: fn(&SeenRates) -> f64, n: fn(&SeenRates) -> usize, total: usize|
        all.iter().filter(|r| n(r) > 0).map(|r| x(r) * n(r) as f64).sum::<f64>() / total as f64;
    SeenRates { false_seen: rate(|r| r.false_seen, |r| r.null_count, nulls), detect: rate(|r| r.detect, |r| r.strong_count, strongs),
                old_false: rate(|r| r.old_false, |r| r.null_count, nulls), old_detect: rate(|r| r.old_detect, |r| r.strong_count, strongs),
                null_count: nulls, strong_count: strongs,
                unknown_null: all.iter().map(|r| r.unknown_null).sum(), unknown_strong: all.iter().map(|r| r.unknown_strong).sum() }
}

/// The acceptance of the "seen" test: at most 5 % of the no-effect knobs seen, on real machines and in pure
/// noise, and at least 90 % of the strong effects. The rates are of all machines together: a test that holds
/// its 3 % (`SEEN_ALPHA`) exceeds 2 of one machine's 42 no-effect knobs in one case of eight, and how many
/// strong effects sit right at the threshold differs from machine to machine.
fn accept_seen(name: &str, jobs: &[(u64, u64)]) {
    let noise = pooled_seen_rates(jobs, Scenario::noise);
    let real = pooled_seen_rates(jobs, Scenario::realistic);
    eprintln!("{name}: noise FPR {:.3} ({} null, {} unknown); realistic FPR {:.3} ({} null, {} unknown), detection {:.3} ({} strong, {} unknown); posterior z at 5 %: FPR {:.3}, detection {:.3}",
              noise.false_seen, noise.null_count, noise.unknown_null, real.false_seen, real.null_count, real.unknown_null,
              real.detect, real.strong_count, real.unknown_strong, real.old_false, real.old_detect);
    assert!(noise.false_seen <= 0.05 && real.false_seen <= 0.05 && real.detect >= 0.90, "{name}: {noise:?} {real:?}");
    assert!(real.detect >= real.old_detect, "{name}: detection below the plain posterior z: {real:?}");
}

/// A3 on the development machines.
#[test]
#[ignore]
fn seen_test_rates() {
    let jobs: Vec<(u64, u64)> = [7, 19, 43].iter().flat_map(|m| (1..=8).map(|s| (*m, s))).collect();
    accept_seen("development machines", &jobs);
}

/// A3 on machines nothing is chosen on: the three of the first version with their seeds, and forty that
/// had never been simulated when this list was fixed. Never tune on them.
#[test]
#[ignore]
fn seen_independent_holdout() {
    let mut jobs: Vec<(u64, u64)> = [(71, 1011), (113, 2011), (181, 3011)].iter().flat_map(|(m, s)| (0..4).map(move |i| (*m, s + i))).collect();
    jobs.extend((1001..=1040).map(|m| (m, m)));
    accept_seen("independent machines", &jobs);
}

/// B2: row-wise leave-one-out against leave-one-session-out on a machine with large session
/// offsets (rows of one session share them, so row-wise LOO is optimistic).
#[test]
#[ignore]
fn loso_against_loo() {
    let mut big = Scenario::realistic(7);
    big.noise.sess_sd = 0.10;
    for sc in [Scenario::realistic(7), big] {
        let (_, ps, fits) = calibrate(&sc, 1).unwrap();
        let m = Model::new(ps.space.clone(), fits, [1.0; 4]).unwrap();
        eprintln!("session sd {:.2}: LOO R² {:.2} cover {:.2} | LOSO R² {:.2} cover {:.2}", sc.noise.sess_sd, m.r2(), m.cover90(), m.loso_r2(), m.loso_cover());
        assert!(m.loso_cover().is_finite(), "three sessions: LOSO measured");
    }
}

/// One goal's decision from the fits, as autotune's joint pass takes it (`Problem`: optimise, then
/// prune what does not clear the margin with confidence), with the incumbent's head start.
fn decide_like_autotune(sc: &Scenario, ps: &PhaseSet, fits: &[Option<Arc<model::Fit>>; 4], g: Goal, incumbent: &Cfg, delta: f64, rng: &mut Rng) -> Cfg {
    decide_with_optimism(sc, ps, fits, g, incumbent, delta, rng, 0.0)
}

fn decide_with_optimism(sc: &Scenario, ps: &PhaseSet, fits: &[Option<Arc<model::Fit>>; 4], g: Goal, incumbent: &Cfg, delta: f64, rng: &mut Rng, extra: f64) -> Cfg {
    decide_at(sc, ps, fits, g, incumbent, delta, rng, extra, (JOINT_MARGIN, JOINT_MODESTY))
}

/// `at` = (margin, modesty).
#[allow(clippy::too_many_arguments)]
fn decide_at(sc: &Scenario, ps: &PhaseSet, fits: &[Option<Arc<model::Fit>>; 4], g: Goal, incumbent: &Cfg, delta: f64, rng: &mut Rng, extra: f64, at: (f64, f64)) -> Cfg {
    let (margin, modesty) = at;
    let Some(m) = Model::new(ps.space.clone(), fits.clone(), goal_wts(g, Phase::Load)) else { return Vec::new() };
    let j = Joint::new(None, Some(m), None, 1.0);
    let keys: Vec<String> = sc.factors.iter().map(|f| f.key.clone()).collect();
    let cands: Vec<Vec<(String, f64)>> = sc.factors.iter().map(|f| {
        let mut c: Vec<(String, f64)> = std::iter::once((f.reference.clone(), 0.0)).chain(f.values.iter().map(|v| (v.clone(), model::modest_cost_at(modesty, &f.reference, v)))).collect();
        if let Some(inc) = value_of(incumbent, &f.key) { model::favour_incumbent(&mut c, &inc, delta); }
        c
    }).collect();
    let p = Problem::new(&j, keys, cands, Vec::new(), model::RISK_Z, margin, Vec::new());
    let mut sel = p.optimize(&vec![0; sc.factors.len()], rng, 8);
    p.prune(&mut sel, model::RISK_Z, margin);
    p.prune_optimism(&mut sel, margin, |_, _| extra);
    p.cfg(&sel)
}

/// Stress the decision path at the largest allowed correction (deliberately
/// sustained optimism from independent synthetic checks). The same fits and
/// RNG are used for both decisions, including unseen machine/seed combinations.
/// Net regret includes the simulator's unobservable power cost.
#[test]
#[ignore]
fn optimism_sim_regression() {
    let extra = model::optimism_penalty(&[2.0; 20]).unwrap();
    assert_eq!(extra, 0.50);
    let mut removed_nonpositive = 0;
    for (sc, seeds) in [(Scenario::classic(), [100,101,102]), (Scenario::realistic(7), [1,2,3]), (Scenario::realistic(19), [4,5,6]),
                        (Scenario::realistic(19).scaled(0.4), [191,192,193])] {
        let mut regret = [[0.0; 2]; 4];
        let mut removed = [[0usize; 2]; 4];
        for seed in seeds {
            let (_, ps, fits) = calibrate(&sc, seed).unwrap();
            for (i, g) in Goal::ALL.into_iter().enumerate() {
                let opt = sc.optimum(g);
                let a = decide_with_optimism(&sc, &ps, &fits, g, &vec![], 0.0, &mut Rng::new(seed), 0.0);
                let b = decide_with_optimism(&sc, &ps, &fits, g, &vec![], 0.0, &mut Rng::new(seed), extra);
                regret[i][0] += (sc.net(g, &opt) - sc.net(g, &a)) / 3.0;
                regret[i][1] += (sc.net(g, &opt) - sc.net(g, &b)) / 3.0;
                for kv in a.iter().filter(|kv| !b.contains(kv)) {
                    let mut off = a.clone();
                    off.retain(|v| v != kv);
                    removed[i][usize::from(sc.net(g, &a) > sc.net(g, &off))] += 1;
                }
            }
        }
        for (i, g) in Goal::ALL.into_iter().enumerate() {
            eprintln!("{} {} regret {:.4} -> {:.4}; removed true nonpositive/positive: {:?}", sc.name, g.key(), regret[i][0], regret[i][1], removed[i]);
            assert!(regret[i][1] <= regret[i][0] + TOL, "excess regret: {} {}", sc.name, g.key());
            removed_nonpositive += removed[i][0];
        }
    }
    assert!(removed_nonpositive > 0, "guard must eliminate at least one nonpositive choice");
}

/// The joint pass's thresholds against the former ones (margin 0.03, modesty 0.10) on the same fits:
/// more true gain, (almost) no change on a machine where nothing has an effect, no goal made worse.
/// Machines not used to choose the thresholds (those were 7, 19, 43, 101, 211 ... 229, 307 ... 349).
/// One machine per process with `CENTURION_SIM_MACHINE`.
#[test]
#[ignore]
fn joint_thresholds() {
    let machines: Vec<u64> = match std::env::var("CENTURION_SIM_MACHINE") { Ok(m) => vec![m.parse().unwrap()], _ => vec![401, 409, 419, 421] };
    for mach in machines {
        for (kind, sc) in [("noise", Scenario::noise(mach)), ("small", Scenario::realistic(mach).scaled(0.4)), ("realistic", Scenario::realistic(mach))] {
            let gain = |g: Goal, c: &Cfg| sc.net(g, c) - sc.modesty(c);
            // [former, now]: changes, changes that make the truth worse, summed gain, worst goal.
            let mut n = [0usize; 2]; let mut harm = [0usize; 2]; let mut sum = [0.0; 2]; let mut worst = [0.0f64; 2];
            for seed in [mach * 10 + 1, mach * 10 + 2] {
                let (_, ps, fits) = calibrate(&sc, seed).unwrap();
                for g in Goal::ALL {
                    for (i, at) in [(0.03, 0.10), (JOINT_MARGIN, JOINT_MODESTY)].into_iter().enumerate() {
                        let c = decide_at(&sc, &ps, &fits, g, &Vec::new(), 0.0, &mut Rng::new(seed), 0.0, at);
                        n[i] += c.len();
                        harm[i] += c.iter().filter(|kv| { let mut o = c.clone(); o.retain(|x| x != *kv); gain(g, &c) < gain(g, &o) - 1e-12 }).count();
                        sum[i] += gain(g, &c);
                        worst[i] = worst[i].min(gain(g, &c));
                    }
                }
            }
            eprintln!("THRESHOLDS {mach} {kind}: changes {n:?}, harmful {harm:?}, gain [{:.4}, {:.4}], worst goal [{:.4}, {:.4}]", sum[0], sum[1], worst[0], worst[1]);
            if kind == "noise" { assert!(n[1] <= n[0] + 2, "{mach}: changes out of pure noise {n:?}"); }
            assert!(sum[1] >= sum[0] - TOL, "{mach} {kind}: less true gain {sum:?}");
            assert!(worst[1] >= worst[0] - TOL, "{mach} {kind}: a goal made worse {worst:?}");
        }
    }
}

/// A-2: the runs as the search chooses them (`SEARCH_AT`) against a search with the decision's own margin
/// and modesty, at the same budget and decided the same way. Not adopted (see `SEARCH_AT`); kept to repeat
/// the comparison. One machine per process with `CENTURION_SIM_MACHINE`; the machines of
/// `joint_thresholds`, the `seen_*` holdout and the baseline stay out while anything here is being chosen.
#[test]
#[ignore]
fn search_thresholds() {
    compare_searches(&[19, 43, 211, 307], |m| vec![m * 10 + 3, m * 10 + 4, m * 10 + 5],
                     &[("search's own", PLAIN), ("the decision's", Search { at: (JOINT_MARGIN, JOINT_MODESTY), ..PLAIN })]);
}

/// The opt-in search flags against the default search in equal time (CAL-A03, CAL-K01, CAL-K09), on the
/// development machines and seeds set for it. The load-phase weights stand in for the idle phase, where
/// two of the flags work.
#[test]
#[ignore]
fn search_flags() {
    compare_searches(&[7, 19, 43], |_| (201..=206).collect(), &[("default", PLAIN), ("local", Search { local: true, ..PLAIN }),
                     ("fast", Search { fast: true, ..PLAIN }), ("dependency", Search { dependency: true, ..PLAIN })]);
}

/// How a batch is chosen: what a run is worth and what the batch already teaches (`Pick`), and how many
/// of its five runs only cover. Development machines; `batch_choice_holdout` has its own.
#[test]
#[ignore]
fn batch_choice() {
    use model::Worth::{Calls, Gain};
    let by = |worth, exact, cover| Search { by: Pick { worth, exact }, cover, ..PLAIN };
    compare_searches(&[19, 43, 211, 307], |m| (0..4).map(|s| m * 10 + 20 + s).collect(),
                     &[("halving", by(Calls, false, 2)), ("calls-exact", by(Calls, true, 2)), ("gain-halving", by(Gain, false, 2)),
                       ("gain-exact", by(Gain, true, 2)), ("gain-exact-cover1", by(Gain, true, 1))]);
}

/// The variant `batch_choice` picked against the one before it, on machines and seeds that had no say in the choice.
#[test]
#[ignore]
fn batch_choice_holdout() {
    use model::Worth::{Calls, Gain};
    let by = |worth, exact, cover| Search { by: Pick { worth, exact }, cover, ..PLAIN };
    compare_searches(&[503, 521, 547, 569, 587, 601, 617, 631], |m| (0..4).map(|s| m * 10 + 40 + s).collect(),
                     &[("halving", by(Calls, false, 2)), ("gain-exact", by(Gain, true, 2))]);
}

/// Every variant's runs decided the way autotune decides: number of changes, those that make the truth
/// worse, summed true gain. Fails when the first variant changes anything on a machine without effects.
fn compare_searches(machines: &[u64], seeds: impl Fn(u64) -> Vec<u64>, variants: &[(&str, Search)]) {
    let machines: Vec<u64> = match std::env::var("CENTURION_SIM_MACHINE") { Ok(m) => vec![m.parse().unwrap()], _ => machines.to_vec() };
    let mut invented = Vec::new();
    for mach in machines {
        for (kind, sc) in [("noise", Scenario::noise(mach)), ("small", Scenario::realistic(mach).scaled(0.4)), ("realistic", Scenario::realistic(mach))] {
            let gain = |g: Goal, c: &Cfg| sc.net(g, c) - sc.modesty(c);
            for (i, (name, how)) in variants.iter().enumerate() {
                let (mut n, mut harm, mut sum) = (0usize, 0usize, 0.0);
                let mut each = Vec::new();
                for seed in seeds(mach) {
                    let (_, ps, fits) = calibrate_with(&sc, seed, *how).unwrap();
                    for g in Goal::ALL {
                        let c = decide_like_autotune(&sc, &ps, &fits, g, &Vec::new(), 0.0, &mut Rng::new(seed));
                        n += c.len();
                        harm += c.iter().filter(|kv| { let mut o = c.clone(); o.retain(|x| x != *kv); gain(g, &c) < gain(g, &o) - 1e-12 }).count();
                        sum += gain(g, &c);
                    }
                    each.push(format!("{:.4}", sum));
                }
                eprintln!("SEARCH {mach} {kind} {name}: changes {n}, harmful {harm}, gain {sum:.4} (running sum per seed: {})", each.join(" "));
                if i == 0 && kind == "noise" && n > 0 { invented.push((mach, n)); }
            }
        }
    }
    assert!(invented.is_empty(), "changes out of pure noise {invented:?}");
}

/// CAL-A03: how often the local screening calls two configurations one knob apart alike although an
/// objective truly differs by the margin or more.
#[test]
#[ignore]
fn local_screening_errors() {
    let machines: Vec<u64> = match std::env::var("CENTURION_SIM_MACHINE") { Ok(m) => vec![m.parse().unwrap()], _ => vec![7, 19, 43] };
    for mach in machines {
        let sc = Scenario::realistic(mach);
        let (mut asked, mut alike, mut wrong) = (0, 0, 0);
        for seed in [201, 202] {
            let (_, ps, fits) = calibrate(&sc, seed).unwrap();
            let m = Model::new(ps.space.clone(), fits, [1.0; 4]).unwrap();
            let mut rng = Rng::new(seed);
            for _ in 0..400 {
                let mut a = ps.rows()[rng.below(ps.rows().len())].cfg.clone();
                if a.is_empty() { continue; }
                let i = rng.below(a.len());
                let b = a.clone();
                let f = sc.factors.iter().find(|f| f.key == a[i].0).unwrap();
                match f.values.iter().find(|v| **v != a[i].1) { Some(v) => a[i].1 = v.clone(), None => { a.remove(i); } }
                asked += 1;
                if !m.local_sensitivity_negligible(&a, &b, SEARCH_AT.0) { continue; }
                alike += 1;
                let (x, y) = (sc.visible(&a), sc.visible(&b));
                wrong += usize::from((0..4).any(|o| (x[o] - y[o]).abs() >= SEARCH_AT.0));
            }
        }
        eprintln!("LOCAL {mach}: {asked} pairs, {alike} called alike, {wrong} of them wrongly");
        assert!(wrong * 20 <= alike, "{mach}: more than 5 % of the screened pairs differ");
    }
}

/// S04-2: cool-first against alternating thermal blocks with what the unit test leaves out - a drift that
/// levels off, hot runs that take longer, runs lost at random and session offsets: the error of the heat
/// effect the model learns, and of the knobs' effects.
#[test]
#[ignore]
fn heat_order_in_the_model() {
    let mut factors: Vec<Factor> = (0..8).map(|i| fac(&format!("vm.h{i}"), "0", &["1"])).collect();
    let heat = kv("ctx.heat", "hot");
    factors.push(fac("ctx.heat", "cool", &["hot"]));
    let truth = |c: &Cfg| c.iter().map(|(k, _)| if k == "ctx.heat" { -0.03 } else if k == "vm.h0" || k == "vm.h1" { 0.05 } else { 0.0 }).sum::<f64>();
    for amp in [-0.04, 0.04] {
        // [cool first, alternating]: bias and rms error of the heat effect, rms error of the knobs' effects.
        let mut out = [[0.0; 3]; 2];
        const SEEDS: u64 = 24;
        for seed in 1..=SEEDS {
            for (mode, alternate) in [false, true].into_iter().enumerate() {
                let mut rng = Rng::new(seed);
                let (mut rows, mut hot_first) = (Vec::new(), false);
                for sess in 0..2u64 {
                    let off = 0.03 * normal(&mut rng);
                    let mut t = 0.0;
                    let runs = model::design(&factors, 60, &mut rng, &Mix::lean(), &[]);
                    for block in runs.chunks(6) {
                        for c in std::iter::once(Vec::new()).chain(thermal_block(block.to_vec(), alternate, &mut hot_first)) {
                            let hot = is_hot(&c);
                            let y = truth(&c) + off + amp * (1.0 - (-t / 150.0_f64).exp()) + 0.02 * t3(&mut rng);
                            let lost = rng.unit() < 0.1;
                            if !lost { rows.push(model::Row { cfg: c, y: [y, f64::NAN, f64::NAN, f64::NAN], w: 1.0, sess, pos: t / 900.0, t, tc: 0.0, budget: 0.0 }); }
                            t += if hot { 18.0 } else { 9.0 };
                        }
                    }
                }
                let (ps, fits) = fit(&factors, &rows).unwrap();
                let j = Joint::new(None, Model::new(ps.space.clone(), fits, [1.0, 0.0, 0.0, 0.0]), None, 1.0);
                let e = j.mean(std::slice::from_ref(&heat)) + 0.03;
                out[mode][0] += e / SEEDS as f64;
                out[mode][1] += e * e / SEEDS as f64;
                out[mode][2] += (0..8).map(|i| { let c: Cfg = vec![kv(&format!("vm.h{i}"), "1")]; (j.mean(&c) - truth(&c)).powi(2) }).sum::<f64>() / 8.0 / SEEDS as f64;
            }
        }
        for (name, o) in ["cool first", "alternating"].iter().zip(out) {
            eprintln!("HEAT drift {amp:+.2} {name}: heat effect bias {:+.4}, rms error {:.4}; knob effects rms error {:.4}", o[0], o[1].sqrt(), o[2].sqrt());
        }
    }
}

/// B4: ten consecutive sessions on the same machine, a decision after each from session 2 on:
/// how many knobs flip between consecutive decisions, and the mean regret - without and with the
/// head start of the changes in effect (autotune's INCUMBENT).
fn flips_and_regret(sc: &Scenario, seed: u64, delta: f64) -> (f64, f64) {
    let g = Goal::Gaming;
    let opt = sc.optimum(g);
    let mut b = Bench::new(sc, seed);
    let mut rng = Rng::new(seed ^ 0x51);
    let (mut flips, mut regret, mut n) = (0.0, 0.0, 0.0f64);
    let mut prev: Option<Cfg> = None;
    for s in 0..10 {
        b.session();
        b.run(&Vec::new());
        let design = if s == 0 { model::initial_design(&sc.factors, 60, &mut rng) } else {
            analysis(&sc.factors, &b.rows, 24, &mut rng).map(|a| a.0.picks).filter(|p| !p.is_empty()).unwrap_or_else(|| model::initial_design(&sc.factors, 24, &mut rng))
        };
        for (i, c) in design.into_iter().enumerate() { b.run(&c); if i % 6 == 5 { b.run(&Vec::new()); } }
        if s == 0 { continue; }
        let Some((ps, fits)) = fit(&sc.factors, &b.rows) else { continue };
        let inc = prev.clone().unwrap_or_default();
        let cfg = decide_like_autotune(sc, &ps, &fits, g, &inc, delta, &mut Rng::new(seed + s as u64));
        if let Some(p) = &prev { flips += sc.factors.iter().filter(|f| value_of(p, &f.key) != value_of(&cfg, &f.key)).count() as f64; }
        regret += sc.net(g, &opt) - sc.net(g, &cfg);
        n += 1.0;
        prev = Some(cfg);
    }
    (flips, regret / n.max(1.0))
}

#[test]
#[ignore]
fn incumbent_head_start_steadies_decisions() {
    let sc = Scenario::realistic(7);
    let (mut f0, mut r0, mut f1, mut r1) = (0.0, 0.0, 0.0, 0.0);
    for seed in [1u64, 2, 3] {
        let (f, r) = flips_and_regret(&sc, seed, 0.0); f0 += f; r0 += r / 3.0;
        let (f, r) = flips_and_regret(&sc, seed, INCUMBENT); f1 += f; r1 += r / 3.0;
    }
    eprintln!("10 sessions x 3 seeds: flips {f0} -> {f1} with the head start; mean regret {r0:.4} -> {r1:.4}");
    assert!(f1 < f0, "fewer flips: {f0} -> {f1}");
    assert!(r1 <= r0 + 0.01, "regret not worse by more than 1 %: {r0:.4} -> {r1:.4}");
}

/// A3 diagnosis: every value x objective effect of every knob, with the posterior and the
/// shrinkage-adjusted evidence, to compare seen rules offline (scripts/seen_rules.py). CENTURION_SEEN_DUMP=<path>.
#[test]
#[ignore]
fn seen_dump() {
    use std::io::Write;
    let path = std::env::var("CENTURION_SEEN_DUMP").expect("CENTURION_SEEN_DUMP");
    let mut out = std::fs::File::create(path).unwrap();
    let mut runs: Vec<(String, Scenario, Vec<u64>)> = vec![("classic".into(), Scenario::classic(), vec![100, 101, 102])];
    for s in [7u64, 19, 43] {
        let seeds: Vec<u64> = match s { 7 => vec![1, 2, 3], 19 => vec![4, 5, 6], _ => vec![10, 11, 12] };
        runs.push((format!("realistic{s}"), Scenario::realistic(s), seeds.clone()));
        runs.push((format!("noise{s}"), Scenario::noise(s), seeds));
    }
    for (name, sc, seeds) in &runs {
        let nulls = sc.null_keys();
        for &seed in seeds {
            let Some((_, ps, fits)) = calibrate(sc, seed) else { writeln!(out, "{}", json!({"run": name, "seed": seed, "failed": true})).unwrap(); continue };
            let Some(model) = Model::new(ps.space.clone(), fits.clone(), [1.0; 4]) else { continue };
            let j = Joint::new(None, Some(model), None, 1.0);
            for fct in &sc.factors {
                for v in &fct.values {
                    let a = [(fct.key.clone(), v.clone())];
                    let truth = sc.visible(&a.to_vec());
                    for (o, t) in truth.iter().enumerate() {
                        let old = j.eval_diff_obj(&a, &[], o);
                        let new = j.eval_seen_obj(&a, &[], o);
                        writeln!(out, "{}", json!({"run": name, "seed": seed, "key": fct.key, "val": v, "o": o, "null": nulls.contains(&fct.key),
                            "truth": t, "old": old.map(|(m, v)| [m, v]), "new": new.map(|(m, v)| [m, v])})).unwrap();
                    }
                }
            }
        }
    }
}

/// What `park` leaves out, against the truth, over twelve sessions of 78 runs with a look after every
/// fourth: settings with an effect of the margin or more (alone or on top of a goal's true optimum, for any
/// goal) must stay, and most of those without any effect should go. Machines that had no say in the rule
/// (it was chosen on 7, 19, 43, 101, 211, 307 and 503 ... 617). One per process with `CENTURION_SIM_MACHINE`.
#[test]
#[ignore]
fn parking_rates() {
    use centurion_helpers::autotune::JOINT_MARGIN;
    let machines: Vec<u64> = match std::env::var("CENTURION_SIM_MACHINE") { Ok(m) => vec![m.parse().unwrap()], _ => vec![701, 709, 719, 727, 733, 739, 743, 751] };
    let put = |b: &Cfg, k: &str, v: &str| -> Cfg { b.iter().filter(|(a, _)| a != k).cloned().chain([kv(k, v)]).collect() };
    let one = |sc: &Scenario, seed: u64| -> ([usize; 2], [usize; 2]) {
        let opt: Vec<Cfg> = Goal::ALL.iter().map(|g| sc.optimum(*g)).collect();
        let truth = |f: &Factor| Goal::ALL.iter().zip(&opt).flat_map(|(g, o)| [(g, Cfg::new()), (g, o.clone())]).flat_map(|(g, b)| f.values.iter().map(move |v| (g, b.clone(), v)))
            .map(|(g, b, v)| { let (w, x, y) = (goal_wts(*g, Phase::Load), sc.visible(&put(&b, &f.key, v)), sc.visible(&put(&b, &f.key, &f.reference)));
                               (0..4).map(|o| w[o] * (x[o] - y[o])).sum::<f64>().abs() }).fold(0.0, f64::max);
        let (mut b, mut rng, mut left) = (Bench::new(sc, seed), Rng::new(seed ^ 0x77), sc.factors.clone());
        for sess in 1..=12 {
            b.session();
            b.run(&Cfg::new());
            let prior: Vec<Cfg> = b.rows.iter().map(|r| r.cfg.clone()).collect();
            for (i, c) in model::design(&left, 67, &mut rng, &Mix::lean(), &prior).into_iter().enumerate() { b.run(&c); if ref_due(i) { b.run(&Cfg::new()); } }
            if sess % 4 != 0 { continue; }
            let (ps, fits) = fit(&sc.factors, &b.rows).expect("simulation fit failed");
            let goals: Vec<_> = goal_models(&ps.space, &fits, Phase::Load).into_iter().map(|(g, m)| {
                let j = phase_joint(Phase::Load, m, Cfg::new());
                let best = park::best_of(&j, &sc.factors, &[], JOINT_MARGIN);
                (g.key(), vec![j], best)
            }).collect();
            left.retain(|f| !matches!(park::judge_values(&goals, Phase::Load, f, JOINT_MARGIN), park::Verdict::Nothing(_)));
        }
        let (mut effect, mut none) = ([0; 2], [0; 2]);
        for f in &sc.factors {
            let (t, gone) = (truth(f), usize::from(!left.contains(f)));
            if t >= JOINT_MARGIN { effect[0] += gone; effect[1] += 1; } else if t == 0.0 { none[0] += gone; none[1] += 1; }
        }
        (effect, none)
    };
    let jobs: Vec<(u64, bool)> = machines.iter().flat_map(|m| [(*m, false), (*m, true)]).collect();
    let (next, sum) = (std::sync::atomic::AtomicUsize::new(0), std::sync::Mutex::new([[0usize; 2]; 2]));
    std::thread::scope(|s| for _ in 0..std::thread::available_parallelism().map_or(1, |n| n.get()) {
        s.spawn(|| while let Some((m, small)) = jobs.get(next.fetch_add(1, std::sync::atomic::Ordering::Relaxed)) {
            let sc = if *small { Scenario::realistic(*m).scaled(0.4) } else { Scenario::realistic(*m) };
            let (effect, none) = one(&sc, m * 10 + 1);
            eprintln!("PARK {m}{}: with an effect {}/{} left out, without {}/{}", if *small { " small" } else { "" }, effect[0], effect[1], none[0], none[1]);
            let mut t = sum.lock().unwrap();
            for i in 0..2 { t[0][i] += effect[i]; t[1][i] += none[i]; }
        });
    });
    let [effect, none] = sum.into_inner().unwrap();
    eprintln!("PARK all: with an effect {}/{} left out, without {}/{}", effect[0], effect[1], none[0], none[1]);
    assert!(effect[0] * 50 <= effect[1], "more than 2 % of the settings with an effect left out");
    // A smaller margin takes more runs to prove: 156 of 286 at 0.02, 85 of 286 at 0.016 (and 3 of 299, 0 of 323 wrongly).
    assert!(std::env::var("CENTURION_SIM_MACHINE").is_ok() || none[0] * 5 >= none[1], "too few settings without an effect found");
}

/// Paired: the same runs under the weight rules that were taken back and the ones in their place
/// (`Calibration::run_weight`), one fit per rule. Not measured on a machine: the shift of the power after the
/// fifth run (display) and the strength of the budget's effect are assumptions.
#[test]
#[ignore]
fn weight_rules() {
    #[derive(Clone, Copy, PartialEq)]
    enum Rule { Clean, Display { shift: f64, w: f64, own: bool }, Budget { w: f64 } }
    let display = |shift, w, own| Rule::Display { shift, w, own };
    // (name, strength of the budget's effect, rule)
    let jobs = [("clean", 0.03, Rule::Clean), ("display x0.2, no shift", 0.03, display(0.0, 0.2, false)), ("display x0.2, 9 %", 0.03, display(-0.09, 0.2, false)),
        ("display segment, 9 %", 0.03, display(-0.09, 1.0, true)), ("budget 3 %, x0.5", 0.03, Rule::Budget { w: 0.5 }),
        ("budget 10 %, x0.5", 0.10, Rule::Budget { w: 0.5 }), ("budget 10 %, full", 0.10, Rule::Clean)];
    let tasks: Vec<(usize, u64, u64)> = [7, 21, 33, 45, 58, 71].into_iter().flat_map(|m| (1..=5).map(move |s| (m, s)))
        .flat_map(|(m, s)| (0..jobs.len()).map(move |j| (j, m, s))).collect();
    let next = std::sync::atomic::AtomicUsize::new(0);
    let out = std::sync::Mutex::new(vec![BTreeMap::<(u64, u64), f64>::new(); jobs.len()]);
    std::thread::scope(|sc| for _ in 0..4 { sc.spawn(|| while let Some(&(j, m, s)) = tasks.get(next.fetch_add(1, std::sync::atomic::Ordering::SeqCst)) {
        let (_, strength, rule) = jobs[j];
        let mut machine = Scenario::realistic(m);
        (machine.budget, machine.sessions, machine.noise.budget) = (240, 4, strength);
        let mut b = Bench::new(&machine, s);
        let mut design = model::initial_design(&machine.factors, machine.budget, &mut Rng::new(s ^ 0xD5)).into_iter();
        for _ in 0..machine.sessions {
            b.session();
            b.run(&Cfg::new());
            for i in 0..machine.budget / machine.sessions {
                if let Some(c) = design.next() { b.run(&c); }
                if ref_due(i) { b.run(&Cfg::new()); }
            }
        }
        let per = b.rows.len() / machine.sessions;
        for (i, r) in b.rows.iter_mut().enumerate() {
            match rule {
                Rule::Display { shift, w, own } if i % per >= 4 && r.sess > 1 => { r.y[2] += shift; r.w = w; if own { r.sess = model::segment_id(r.sess, 1); } }
                Rule::Budget { w } if r.budget >= 0.4 => r.w = w,
                _ => {}
            }
        }
        let Some((an, _, _)) = analysis(&machine.factors, &b.rows, 0, &mut Rng::new(s)) else { continue };
        let regret: Vec<f64> = an.optima.iter().map(|(g, cfg, ..)| machine.net(*g, &machine.optimum(*g)) - machine.net(*g, cfg)).collect();
        out.lock().unwrap()[j].insert((m, s), regret.iter().sum::<f64>() / regret.len().max(1) as f64);
    }); });
    let out = out.into_inner().unwrap();
    let stat = |v: Vec<f64>| { let (n, m) = (v.len() as f64, v.iter().sum::<f64>() / v.len() as f64); (m, (v.iter().map(|x| (x - m).powi(2)).sum::<f64>() / (n - 1.0) / n).sqrt()) };
    let less = |a: usize, b: usize| stat(out[a].iter().filter_map(|(k, x)| Some(x - out[b].get(k)?)).collect());
    for (j, (name, ..)) in jobs.iter().enumerate() { let (m, se) = stat(out[j].values().copied().collect()); println!("{name:<24} n {:>2}  regret {m:.4} +- {se:.4}", out[j].len()); }
    for (what, old, new) in [("display, no shift", 1, 0), ("display, 9 %", 2, 3), ("budget 3 %", 4, 0), ("budget 10 %", 5, 6)] {
        let (m, se) = less(new, old);
        println!("{what:<20} new rule minus old {m:+.4} +- {se:.4}");
        assert!(m < TOL, "{what}: the rule in place is worse by {m:.4}");
    }
}
