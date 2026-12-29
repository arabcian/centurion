//! Joint response model of one machine: what every calibrated knob does alone
//! (with a smooth dose-response for numeric ladders), next to every other knob,
//! and - once the data can carry it - in threes.
//!
//! * Data: rows = (configuration of the knobs a run changed, measured effect per
//!   objective). centurion-calibrate runs randomised multi-knob designs (sparse at small
//!   budgets, crowded at large ones), so every run informs every knob, pair and
//!   triple it touched.
//! * Model: one additive Gaussian process per objective (Duvenaud, Nickisch &
//!   Rasmussen, "Additive Gaussian Processes", 2011):
//!    f(x) = sum of main effects + sum over pairs + sum over triples
//!   For knob f, m_f / u_f are the dot products of its features in x and x'
//!   (thermometer coding for numeric ladders, so neighbouring doses share strength
//!   and doses in between are interpolated; one feature per value for choices),
//!   zero when either configuration leaves the knob at its reference. With
//!   z_f = h_f * u_f:
//!    k(x,x') = s_main^2 sum m_f
//!    + s_pin^2 sum_{a<b same cluster} z_a z_b + s_px^2 sum_{a<b other} z_a z_b
//!    + s_tri^2 (sum_{in-cluster triples} + (s_px/s_pin)^2 sum_{mixed}) z_a z_b z_c
//!   evaluated through elementary symmetric polynomials of the knobs both runs
//!   changed: EVERY pair and triple of ALL knobs is in the model at a cost linear in
//!   the number of changed knobs. The coupled clusters (memory/reclaim/THP/writeback
//!   vs CPU/scheduler) only set prior scales; h_f is a heredity weight (a knob with a
//!   strong main effect is a priori likelier to interact). Triples switch on once
//!   there are enough rows (max(150, 4 x knobs)).
//! * Nuisance: every session has its own offset, linear trend and an
//!   Ornstein-Uhlenbeck drift in wall-clock time (thermals, background work), so the
//!   interleaved reference runs absorb drift instead of the knobs. Prior scales, noise
//!   and drift come from evidence maximisation. The noise of a run is Student-t, so
//!   outlier runs are down-weighted, and so is the prior of the main terms, so a large
//!   effect is not shrunk like the many that are nil.
//! * Everything is a posterior of a linear functional (`Func`): a configuration, the
//!   difference of two, a 2x2 or 2x2x2 interaction contrast. Decisions are risk-aware
//!   and the next experiment goes where it changes a decision - or the verdict on an
//!   interaction - the most. The posterior mean is also kept as explicit sparse
//!   coefficients, so the search evaluates a configuration in O(changes^3) whatever
//!   the number of rows.
//! * Search: coordinate ascent with joint moves of the pairs that interact, restarts,
//!   then pruning of changes whose in-context gain misses the margin.

use std::collections::{BTreeSet, HashMap, HashSet, VecDeque};
use std::hash::{BuildHasherDefault, Hasher};
use std::sync::Arc;

pub type Cfg = Vec<(String, String)>;
/// Prior sd of a session's offset and trend (objective units; an objective is the gain summed
/// over its metrics since benchmark set 4, hence twice the earlier 0.03).
const DRIFT_SD: f64 = 0.06;
/// Correlation time of the within-session drift (seconds).
const OU_TAU: f64 = 150.0;
/// Risk aversion of decisions: gain must exceed the margin by this many posterior sds.
pub const RISK_Z: f64 = 0.5;
/// Share of a contrast's prior variance the runs must have resolved before `Joint::eval_diff_data` reads
/// anything from them (below it the division blows rounding up).
const DATA_INFO_MIN: f64 = 0.02;
/// Conservative extra risk, in posterior SD units, from independent, held-out
/// confirmation errors (prediction minus observation, divided by total check SD).
/// Winsorise outliers, require sustained optimism, and shrink the lower confidence
/// estimate; never loosen the ordinary decision margin or add more than 0.50 SD.
pub fn optimism_penalty(errors: &[f64]) -> Option<f64> {
    let z: Vec<f64> = errors.iter().copied().filter(|x| x.is_finite()).map(|x| x.clamp(-3.0, 3.0)).collect();
    if z.len() < 6 { return None; }
    let n = z.len() as f64;
    let mean = z.iter().sum::<f64>() / n;
    let se = (z.iter().map(|x| (x - mean).powi(2)).sum::<f64>() / (n - 1.0) / n).sqrt();
    let lower = mean - 2.0 * se;
    (mean > 0.5 && lower > 0.0).then(|| (lower * n / (n + 6.0)).min(0.50))
}
/// Steps (values) per knob that the coefficient keys can address.
const MAX_STEPS: usize = 60;
/// Rows one fit uses at most (highest weight first): the Cholesky factor is O(n^3).
pub const MAX_FIT_ROWS: usize = 1100;
/// Kernel classes: main, pair in-cluster, pair cross-cluster, triple in-cluster, triple mixed.
const NC: usize = 5;
/// Prior sd of the start-temperature nuisance term, objective units per °C of deviation from the
/// session's typical start temperature (same heat state). Leakage power and boost headroom move with
/// the die temperature: a run that starts 8 °C warmer than its neighbours reads a few percent worse
/// whatever its knobs do. Wide on purpose: the data decide how much of it is real.
const TEMP_SD: f64 = 0.01;
const BUDGET_SD: f64 = 0.10; // log-objective prior per unit of centered power budget
/// Degrees of freedom of the Student-t noise of a run: the usual robust choice (Lange et al. 1989). A
/// benchmark run is mostly quiet and now and then hit by something else on the machine.
const NOISE_NU: f64 = 4.0;
/// Where a metric's score is cut (`Scale` in centurion-calibrate clamps every log ratio to ±0.5). An
/// objective read from one family of metrics is cut there as a whole: its runs pile up on exactly ±0.5,
/// and two changes that each reach it together still show 0.5. Such a run is fitted as "at least
/// this much" (`cut_site`) and a prediction shows no more than the limit (`cut`).
const CUT: f64 = 0.5;
/// How close to the limit a prediction starts to bend towards it.
const CUT_SOFT: f64 = 0.03;
/// Weight share kept by a run whose effect is far beyond the limit.
const CUT_IDLE: f64 = 1e-6;
/// Degrees of freedom of the Student-t prior of the main coefficients (a Cauchy prior, the usual weakly
/// informative one): most knobs do next to nothing and a few do a lot, which one common scale cannot say.
const MAIN_NU: f64 = 1.0;
/// Rounds the noise weights and prior scales are updated at most, and the largest relative change that ends
/// them. Fewer where the result is only a step on the way: before the second search, and in the screening fit.
const EM_ROUNDS: usize = 12;
const EM_ROUNDS_FIRST: usize = 6;
const EM_ROUNDS_SCREEN: usize = 4;
const EM_TOL: f64 = 0.05;
/// Version of the model code: part of every kept fit's key (`input_hash`), with the constants above.
/// Bump it whenever a change alters what a fit of the same rows is - the kernel, the nuisance terms,
/// the outlier reweighting, the `var_scale` formula, the screening - so fits kept by an older build
/// are refitted instead of read back as if nothing had changed.
/// 2 = per-objective screening (`PhaseSet::build_screened`).
/// 3 = leave-one-session-out check (`loso`) in `var_scale`.
/// 4 = optional coarse-search/coreset selection; kept fit keys include rollout flags.
/// 5 = shared immutable feature/kernel matrices and optional progressive validation.
/// 6 = rows of signature format 11 (power objective of one power source only; older battery
///     idle/load power objectives masked): fits kept from older inputs are not read back.
/// 8 = outlier weights that hold, and the noise searched again under them.
/// 9 = Student-t noise, a heavy-tailed prior of the main coefficients (`Fit::wide`) and a main scale
///     that cannot collapse to zero.
/// 10 = runs whose score was cut at its limit are fitted as "at least this much" (`CUT`).
pub const MODEL_VERSION: u32 = 10;
/// Sessions the leave-one-session-out check leaves out in turn (the newest; bounds its cost).
const LOSO_SESSIONS: usize = 8;

// ── small helpers ────────────────────────────────────────────────────────────

pub struct Rng(u64);
impl Rng {
    pub fn new(seed: u64) -> Rng { Rng(seed.wrapping_mul(0x9E37_79B9_7F4A_7C15) | 1) }
    pub fn next_u64(&mut self) -> u64 {
        let mut x = self.0;
        x ^= x >> 12; x ^= x << 25; x ^= x >> 27;
        self.0 = x;
        x.wrapping_mul(0x2545_F491_4F6C_DD1D)
    }
    pub fn below(&mut self, n: usize) -> usize { if n <= 1 { 0 } else { (self.next_u64() % n as u64) as usize } }
    pub fn unit(&mut self) -> f64 { (self.next_u64() >> 11) as f64 / (1u64 << 53) as f64 }
    pub fn shuffle<T>(&mut self, v: &mut [T]) { for i in (1..v.len()).rev() { let j = self.below(i + 1); v.swap(i, j); } }
    /// Uniform in lo..=hi.
    pub fn range(&mut self, lo: usize, hi: usize) -> usize { if hi <= lo { lo } else { lo + self.below(hi - lo + 1) } }
}

pub fn norm_cdf(x: f64) -> f64 {
    let t = 1.0 / (1.0 + 0.327_591_1 * (x / std::f64::consts::SQRT_2).abs());
    let y = 1.0 - (((((1.061_405_429 * t - 1.453_152_027) * t) + 1.421_413_741) * t - 0.284_496_736) * t + 0.254_829_592) * t
        * (-(x * x) / 2.0).exp();
    0.5 * (1.0 + if x < 0.0 { -y } else { y })
}

/// Knobs that physically interact: memory/reclaim/THP/writeback, and CPU frequency + scheduler.
pub fn cluster(key: &str) -> u8 {
    if key == "thp" || key.starts_with("vm.") || key.starts_with("mm.") || key.starts_with("thp.") || key.starts_with("zswap.") { 0 } else { 1 }
}

/// Position of a number on the dose axis (log2, symmetric around 0).
fn pos(x: f64) -> f64 { (x.abs() + 1.0).log2() * if x < 0.0 { -1.0 } else { 1.0 } }

/// log2 distance of two values on the dose axis (None for text).
/// 0 against a non-zero value is no distance at all (None): 0 switches the feature off
/// (writeback throttling, boosted reclaim, background compaction, APST, ...), a mode change
/// costed like a choice, not a dose ten doublings away.
pub fn dose_dist(a: &str, b: &str) -> Option<f64> {
    let (x, y) = (a.trim().parse::<f64>().ok()?, b.trim().parse::<f64>().ok()?);
    if (x == 0.0) != (y == 0.0) { return None; }
    Some((pos(x) - pos(y)).abs())
}

/// 64-bit FNV-1a (stable short ids for measurement contexts).
pub fn fnv(b: &[u8]) -> u64 { b.iter().fold(0xcbf2_9ce4_8422_2325u64, |h, x| (h ^ *x as u64).wrapping_mul(0x100_0000_01b3)) }

/// A configuration's effect in a context mixture, as one functional of `space`: sum over the
/// contexts of w * (f(cfg + context) - f(context)). The configuration's own knobs must be known
/// (`None` otherwise); context pseudo-knobs this space does not model are skipped.
pub fn ctx_func(space: &Space, cfg: &[(String, String)], ctxs: &[(f64, Cfg)]) -> Option<Func> {
    let own = space.parse(cfg, true)?;
    if ctxs.is_empty() { return Some(Func::of(own)); }
    let mut out = Func::default();
    for (w, c) in ctxs {
        if *w == 0.0 { continue; }
        let with: Cfg = cfg.iter().cloned().chain(c.iter().cloned()).collect();
        let (a, b) = (space.parse(&with, false)?, space.parse(c, false)?);
        if !a.is_empty() { out.0.push((a, *w)); }
        if !b.is_empty() { out.0.push((b, -*w)); }
    }
    Some(out)
}

/// Utility cost of leaving the reference (same modesty as autotune's default).
pub fn modest_cost(reference: &str, value: &str) -> f64 { modest_cost_at(0.1, reference, value) }
/// The same at another modesty (the joint decision uses autotune's JOINT_MODESTY).
pub fn modest_cost_at(modesty: f64, reference: &str, value: &str) -> f64 { -modesty * (0.2 + 0.1 * dose_dist(reference, value).unwrap_or(1.0)) }

/// Measured values plus geometric midpoints snapped to multiples of `step`.
pub fn with_mids(reference: &str, values: &[String], step: i64) -> Vec<String> {
    let Ok(r) = reference.trim().parse::<i64>() else { return values.to_vec() };
    let mut nums: Vec<i64> = vec![r];
    for v in values { match v.trim().parse::<i64>() { Ok(x) => nums.push(x), Err(_) => return values.to_vec() } }
    nums.sort(); nums.dedup();
    let mut out: Vec<String> = values.to_vec();
    for w in nums.windows(2) {
        let (a, b) = (w[0], w[1]);
        // No dose between "off" (0) and a setting: 0 is a mode, not the end of the ladder.
        if a <= 0 || b - a < 2 { continue; }
        let mid = ((a as f64 + 1.0) * (b as f64 + 1.0)).sqrt() - 1.0;
        let mid = ((mid / step as f64).round() * step as f64) as i64;
        let s = mid.to_string();
        if mid > a && mid < b && !out.contains(&s) { out.push(s); }
    }
    out
}

#[derive(Default, Clone, Copy)]
struct Fx(u64);
impl Hasher for Fx {
    fn finish(&self) -> u64 { self.0 }
    fn write(&mut self, b: &[u8]) { for x in b { self.write_u64(*x as u64); } }
    fn write_u64(&mut self, x: u64) { self.0 = (self.0.rotate_left(5) ^ x).wrapping_mul(0x51_7c_c1_b7_27_22_0a_95); }
}
type FxMap<V> = HashMap<u64, V, BuildHasherDefault<Fx>>;

/// Coefficient key of one (knob, step): 13 + 6 bits.
fn k1(f: u16, s: u8) -> u64 { ((f as u64) << 6) | s as u64 }
fn k2(a: u64, b: u64) -> u64 { (a << 19) | b }
fn k3(a: u64, b: u64, c: u64) -> u64 { (a << 38) | (b << 19) | c }
fn unk(k: u64) -> (u16, u8) { ((k >> 6) as u16, (k & 63) as u8) }

// ── the space: factors, features, kernel ─────────────────────────────────────

#[derive(Clone, Debug, PartialEq)]
pub struct Factor { pub key: String, pub reference: String, pub values: Vec<String> }

/// Ordered values above/below the reference, each ordered away from it.
#[derive(Clone, Debug, PartialEq)]
struct Geo { r: f64, up: Vec<f64>, down: Vec<f64> }

impl Geo {
    fn new(reference: &str, values: &[String]) -> Option<Geo> {
        let r: f64 = reference.trim().parse().ok()?;
        let (mut up, mut down) = (Vec::new(), Vec::new());
        for v in values {
            let x: f64 = v.trim().parse().ok()?;
            if x > r { up.push(x) } else if x < r { down.push(x) }
        }
        up.sort_by(|a, b| a.total_cmp(b)); up.dedup();
        down.sort_by(|a, b| b.total_cmp(a)); down.dedup();
        (up.len() + down.len() <= MAX_STEPS).then_some(Geo { r, up, down })
    }
}

/// A configuration in feature form: changed knobs (ascending index), each with its
/// active steps (ascending) and their weights.
#[derive(Clone, Debug, Default, PartialEq)]
pub struct PCfg(Vec<(u16, Vec<(u8, f64)>)>);

impl PCfg {
    pub fn is_empty(&self) -> bool { self.0.is_empty() }
    pub fn knobs(&self) -> usize { self.0.len() }
    fn keep(&self, f: impl Fn(u16) -> bool) -> PCfg { PCfg(self.0.iter().filter(|e| f(e.0)).cloned().collect()) }
}

/// A linear functional of the response surface: sum of coef * f(configuration).
#[derive(Clone, Debug, Default)]
pub struct Func(pub Vec<(PCfg, f64)>);

impl Func {
    pub fn of(p: PCfg) -> Func { Func(vec![(p, 1.0)]) }
}

/// a - b.
pub fn sub(a: &Func, b: &Func) -> Func {
    let mut v = a.0.clone();
    v.extend(b.0.iter().map(|(p, c)| (p.clone(), -c)));
    Func(v)
}

#[derive(Clone, Debug, PartialEq)]
pub struct Space {
    pub factors: Vec<Factor>,
    geo: Vec<Option<Geo>>,
    /// Prior length of every step (main terms): log2 distance to the previous dose.
    len: Vec<Vec<f64>>,
    clu: Vec<u8>,
    /// Interaction prior scale per knob (effect heredity).
    pub heredity: Vec<f64>,
    /// Highest interaction order in the model (1 = mains only, 2 = pairs, 3 = triples).
    pub order: u8,
    by_key: HashMap<String, usize>,
}

impl Space {
    pub fn new(factors: Vec<Factor>, heredity: Option<Vec<f64>>, order: u8) -> Space {
        let geo: Vec<Option<Geo>> = factors.iter().map(|f| Geo::new(&f.reference, &f.values)).collect();
        let len = factors.iter().zip(&geo).map(|(f, g)| match g {
            Some(g) => {
                let mut v = Vec::new();
                for list in [&g.up, &g.down] {
                    let mut prev = g.r;
                    for x in list.iter() { v.push((pos(*x) - pos(prev)).abs().clamp(0.25, 3.0)); prev = *x; }
                }
                v
            }
            None => vec![1.0; f.values.len().min(MAX_STEPS)],
        }).collect();
        let clu = factors.iter().map(|f| cluster(&f.key)).collect();
        let h = heredity.filter(|h| h.len() == factors.len()).unwrap_or_else(|| vec![1.0; factors.len()]);
        let by_key = factors.iter().enumerate().map(|(i, f)| (f.key.clone(), i)).collect();
        Space { factors, geo, len, clu, heredity: h, order: order.clamp(1, 3), by_key }
    }
    pub fn has(&self, key: &str) -> bool { self.by_key.contains_key(key) }
    pub fn fidx(&self, key: &str) -> Option<usize> { self.by_key.get(key).copied() }
    /// Features of one value (thermometer coding; a value between two measured ones
    /// takes a fraction of the next step). None = not representable.
    fn level(&self, f: usize, value: &str) -> Option<Vec<(u8, f64)>> {
        let fac = &self.factors[f];
        if value == fac.reference { return Some(Vec::new()); }
        let Some(g) = &self.geo[f] else {
            let j = fac.values.iter().position(|v| v == value)?;
            return (j < MAX_STEPS).then(|| vec![(j as u8, 1.0)]);
        };
        let x: f64 = value.trim().parse().ok()?;
        if x == g.r { return Some(Vec::new()); }
        let (up, list, base) = if x > g.r { (true, &g.up, 0) } else { (false, &g.down, g.up.len()) };
        let (mut out, mut prev) = (Vec::new(), g.r);
        for (i, v) in list.iter().enumerate() {
            let past = if up { x >= *v - 1e-9 } else { x <= *v + 1e-9 };
            if past { out.push(((base + i) as u8, 1.0)); prev = *v; } else {
                let t = (pos(x) - pos(prev)) / (pos(*v) - pos(prev));
                if t > 1e-9 { out.push(((base + i) as u8, t.min(1.0))); }
                return Some(out);
            }
        }
        ((x - prev).abs() < 1e-9).then_some(out)
    }
    /// Feature form of a configuration. `strict`: every knob must be known here (training
    /// rows); otherwise unknown knobs are skipped (a phase that does not model them).
    pub fn parse(&self, cfg: &[(String, String)], strict: bool) -> Option<PCfg> { self.parse_kv(cfg, strict) }
    /// `parse` of owned or borrowed pairs.
    fn parse_kv<K: AsRef<str>, V: AsRef<str>>(&self, cfg: &[(K, V)], strict: bool) -> Option<PCfg> {
        let mut out: Vec<(u16, Vec<(u8, f64)>)> = Vec::new();
        for (k, v) in cfg {
            match self.fidx(k.as_ref()).map(|f| (f, self.level(f, v.as_ref()))) {
                Some((f, Some(t))) => {
                    if t.is_empty() { continue; }
                    if out.iter().any(|e| e.0 == f as u16) { if strict { return None; } continue; }
                    out.push((f as u16, t));
                }
                _ => if strict { return None; },
            }
        }
        out.sort_by_key(|e| e.0);
        Some(PCfg(out))
    }
    pub fn func(&self, cfg: &[(String, String)], strict: bool) -> Option<Func> { Some(Func::of(self.parse(cfg, strict)?)) }
    /// Value label of one step.
    pub fn step_value(&self, f: usize, s: u8) -> String {
        let fac = &self.factors[f];
        match &self.geo[f] {
            Some(g) => {
                let s = s as usize;
                let x = if s < g.up.len() { g.up.get(s) } else { g.down.get(s - g.up.len()) };
                x.map(|x| format!("{x}")).unwrap_or_default()
            }
            None => fac.values.get(s as usize).cloned().unwrap_or_default(),
        }
    }
    /// Kernel between two configurations, split by class (structural terms only).
    fn kparts(&self, a: &PCfg, b: &PCfg) -> [f64; NC] {
        let mut out = [0.0; NC];
        // Power sums of z per cluster (0, 1) and in total (2).
        let mut p = [[0.0f64; 3]; 3];
        let mut cnt = 0usize;
        let (mut i, mut j) = (0, 0);
        while i < a.0.len() && j < b.0.len() {
            let (fa, fb) = (a.0[i].0, b.0[j].0);
            if fa < fb { i += 1; continue; }
            if fb < fa { j += 1; continue; }
            let f = fa as usize;
            let (sa, sb) = (&a.0[i].1, &b.0[j].1);
            let (mut m, mut u, mut x, mut y) = (0.0, 0.0, 0, 0);
            while x < sa.len() && y < sb.len() {
                if sa[x].0 < sb[y].0 { x += 1 } else if sb[y].0 < sa[x].0 { y += 1 } else {
                    let pr = sa[x].1 * sb[y].1;
                    m += pr * self.len[f][sa[x].0 as usize];
                    u += pr;
                    x += 1; y += 1;
                }
            }
            out[0] += m;
            if u != 0.0 && self.order >= 2 {
                let z = self.heredity[f] * u;
                for idx in [(self.clu[f] as usize).min(1), 2] { p[idx][0] += z; p[idx][1] += z * z; p[idx][2] += z * z * z; }
                cnt += 1;
            }
            i += 1; j += 1;
        }
        if cnt >= 2 {
            let e2 = |q: &[f64; 3]| 0.5 * (q[0] * q[0] - q[1]);
            let pin = e2(&p[0]) + e2(&p[1]);
            out[1] = pin;
            out[2] = e2(&p[2]) - pin;
            if cnt >= 3 && self.order >= 3 {
                let e3 = |q: &[f64; 3]| (q[0] * q[0] * q[0] - 3.0 * q[0] * q[1] + 2.0 * q[2]) / 6.0;
                let tin = e3(&p[0]) + e3(&p[1]);
                out[3] = tin;
                out[4] = e3(&p[2]) - tin;
            }
        }
        out
    }
    fn same_cluster(&self, fs: &[u16]) -> bool { fs.iter().all(|f| self.clu[*f as usize] == self.clu[fs[0] as usize]) }
}

// ── regression ───────────────────────────────────────────────────────────────

#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Hyper { pub sigma: f64, pub main: f64, pub pin: f64, pub px: f64, pub tri: f64, pub ou: f64 }

impl Hyper {
    pub const START: Hyper = Hyper { sigma: 0.03, main: 0.03, pin: 0.012, px: 0.004, tri: 0.004, ou: 0.01 };
    fn clamp(mut self) -> Hyper {
        self.sigma = self.sigma.clamp(0.003, 0.6); self.main = self.main.clamp(0.003, 0.5);
        self.pin = self.pin.clamp(0.001, 0.2); self.px = self.px.clamp(0.0005, 0.1);
        self.tri = self.tri.clamp(0.0003, 0.1); self.ou = self.ou.clamp(0.001, 0.2);
        self
    }
    fn scales(&self) -> [f64; NC] {
        let r = (self.px / self.pin).powi(2).min(4.0);
        [self.main * self.main, self.pin * self.pin, self.px * self.px, self.tri * self.tri, self.tri * self.tri * r]
    }
    pub fn to_vec(&self) -> Vec<f64> { vec![self.sigma, self.main, self.pin, self.px, self.tri, self.ou] }
    pub fn from_slice(v: &[f64]) -> Option<Hyper> {
        (v.len() == 6 && v.iter().all(|x| x.is_finite() && *x > 0.0))
            .then(|| Hyper { sigma: v[0], main: v[1], pin: v[2], px: v[3], tri: v[4], ou: v[5] }.clamp())
    }
}

/// One training observation: configuration, session (index), position in the
/// session (0..1), wall-clock time (s), weight, the measured value and the start-temperature
/// deviation `tc` (°C from the session's typical start, same heat state; 0 = unknown).
/// `sess` numbers the segments (`segment_id`), each with an offset of its own; `whole` the sessions they belong to.
#[derive(Clone, Debug)]
pub struct Obs { pub x: PCfg, pub sess: usize, pub whole: usize, pub pos: f64, pub t: f64, pub w: f64, pub y: f64, pub tc: f64, pub budget: f64,
                 /// The limit (±) the value was cut at: the effect is at least that large. 0 = as measured.
                 pub lim: f64 }

#[derive(Clone, Debug)]
pub struct Fit {
    pub space: Arc<Space>,
    pub nobs: usize,
    x: Vec<PCfg>,
    /// Cholesky factor, lower triangle packed by rows (row i at i(i+1)/2): half the memory of the
    /// square matrix, and every projection (`term_proj`) streams it contiguously.
    l: Vec<f64>,
    #[allow(dead_code)]
    alpha: Vec<f64>,
    scales: [f64; NC],
    pub hyper: Hyper,
    pub loglik: f64,
    pub loo_rmse: f64,
    pub loo_r2: f64,
    pub cover90: f64,
    /// Calibration of the posterior variance (>= 1): how much wider the leave-one-out residuals
    /// are than the model's own predictive spread says (median z² against that of a standard
    /// normal, shrunk towards 1 for small fits). Every posterior variance is multiplied by it, so a
    /// misspecified model (an interaction it has no term for, a drift it cannot see) does not
    /// make decisions with confidence it has not earned.
    pub var_scale: f64,
    /// Largest effect this objective's scores can show (`CUT`; infinite: no run stands on a limit).
    bound: f64,
    /// Prior variance of each measured main step in units of the common one (`main_steps` order, >= 1).
    wide: Vec<f64>,
    /// The hyperparameters to keep for the next fit: it starts its weights and scales from them, and from
    /// `hyper` (the noise after them) it would not come back to this fit.
    pub start: Hyper,
    /// Leave-one-session-out R² and 90 % coverage (`loso`; NaN with fewer than two sessions): what
    /// the model is worth in a session it has not seen - rows of one session share its offset and
    /// drift, so the row-wise leave-one-out above is optimistic.
    pub loso_r2: f64,
    pub loso_cover: f64,
    /// Final observation weights (after the outlier reweighting): with `hyper` and `wide` they fix the
    /// factorisation, so a kept fit is rebuilt by one evaluation (`FitMeta`, `refit`).
    w: Vec<f64>,
    /// The fitted values (`cut_site`); empty when no run stands on a limit.
    y: Vec<f64>,
    /// Posterior-mean coefficients of every term the data touched.
    main: Vec<Vec<f64>>,
    pair: FxMap<f64>,
    tri: FxMap<f64>,
    /// `tri` indexed by its first two terms (k2): the third terms and their coefficients.
    tri_ix: FxMap<Vec<(u64, f64)>>,
    /// Posterior mean/variance of functionals already evaluated. A fit's posterior never changes and
    /// does not depend on the objective weights, so the many decisions of one autotune run (main,
    /// trade-offs, sensitivity, each search step) share exact values while cached.
    memo: Arc<Memo>,
    /// L^-1 k(X, p) of every configuration term p already projected (`proj`). A functional is a
    /// short sum of terms and the decisions keep reusing the same few (the context mixture, the
    /// configuration a contrast is taken against): one autotune decision solved ~1800 triangular
    /// systems for ~150 distinct terms. Shared like `memo`.
    tproj: Arc<TermProj>,
}

/// Bound the retained key/value payload, with an allowance for map and queue overhead.
/// FIFO eviction keeps hits read-only and shares the key between the map and eviction queue.
struct CacheShard<V> {
    values: HashMap<Arc<[u64]>, V>,
    insertion_order: VecDeque<(Arc<[u64]>, usize)>,
    bytes: usize,
}

impl<V> Default for CacheShard<V> {
    fn default() -> Self {
        Self { values: HashMap::new(), insertion_order: VecDeque::new(), bytes: 0 }
    }
}

impl<V> CacheShard<V> {
    fn get(&self, key: &[u64]) -> Option<&V> { self.values.get(key) }

    fn get_or_insert(&mut self, key: Vec<u64>, value: V, value_bytes: usize, budget: usize) -> Option<&mut V> {
        if self.values.contains_key(key.as_slice()) {
            return self.values.get_mut(key.as_slice());
        }
        const ENTRY_OVERHEAD: usize = 96;
        let size = std::mem::size_of_val(key.as_slice()) + value_bytes + ENTRY_OVERHEAD;
        if size > budget { return None; }
        while self.bytes > budget - size {
            let (old_key, old_size) = self.insertion_order.pop_front().expect("every cached entry is queued");
            self.values.remove(old_key.as_ref());
            self.bytes -= old_size;
        }
        let key: Arc<[u64]> = key.into();
        self.bytes += size;
        self.insertion_order.push_back((key.clone(), size));
        Some(self.values.entry(key).or_insert(value))
    }
}

/// Per-term projections, sharded for parallel readers (`Fit::tproj`).
type ProjectionShard = std::sync::Mutex<CacheShard<Arc<Vec<f64>>>>;
#[derive(Default)]
pub struct TermProj { shards: [ProjectionShard; 16] }
impl std::fmt::Debug for TermProj { fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result { f.write_str("TermProj") } }
/// Budget per shard (8 MiB across a fit's projection cache).
const TPROJ_SHARD_BYTES: usize = 512 << 10;
impl TermProj {
    fn key(p: &PCfg) -> Vec<u64> {
        let mut k = Vec::with_capacity(8);
        for (fi, st) in &p.0 {
            k.push(((*fi as u64) << 32) | st.len() as u64);
            for (s, v) in st { k.push(*s as u64); k.push(v.to_bits()); }
        }
        k
    }
}

/// Exact-key memo (the key is the functional's full bit pattern), sharded for parallel readers.
type MemoShard = std::sync::Mutex<CacheShard<(f64, f64)>>;
#[derive(Default)]
pub struct Memo { shards: [MemoShard; 16] }
impl std::fmt::Debug for Memo { fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result { f.write_str("Memo") } }
/// Budget per shard (4 MiB across a fit's functional cache).
const MEMO_SHARD_BYTES: usize = 256 << 10;
impl Memo {
    fn key(f: &Func) -> Vec<u64> {
        let mut k = Vec::with_capacity(16);
        for (p, c) in &f.0 {
            k.push(c.to_bits());
            k.push(p.0.len() as u64);
            for (fi, st) in &p.0 {
                k.push(((*fi as u64) << 32) | st.len() as u64);
                for (s, v) in st { k.push(*s as u64); k.push(v.to_bits()); }
            }
        }
        k
    }
    fn shard(k: &[u64]) -> usize { (k.iter().fold(0xcbf2_9ce4_8422_2325u64, |h, x| (h ^ x).wrapping_mul(0x100_0000_01b3)) >> 60) as usize }
    /// slot 0 = mean, 1 = variance (NaN = not computed yet).
    fn get_or(&self, f: &Func, slot: usize, calc: impl FnOnce() -> f64) -> f64 {
        let k = Memo::key(f);
        let sh = &self.shards[Memo::shard(&k)];
        if let Some(v) = sh.lock().ok().and_then(|m| m.get(&k).map(|e| if slot == 0 { e.0 } else { e.1 })) { if !v.is_nan() { return v; } }
        let v = calc();
        if let Ok(mut m) = sh.lock() {
            if let Some(e) = m.get_or_insert(k, (f64::NAN, f64::NAN), std::mem::size_of::<(f64, f64)>(), MEMO_SHARD_BYTES) {
                if slot == 0 { e.0 = v } else { e.1 = v }
            }
        }
        v
    }
}

// ── dense linear algebra (lower triangle, row-major; the upper triangle is never read) ──
//
// The fit is O(n^3) in the rows of a phase (up to MAX_FIT_ROWS): the factorisation, the
// leave-one-out diagonal and the kernel matrix are spread over every CPU (`crate::par`), and the
// inner products run on eight independent accumulators so the compiler vectorises them.

/// Inner product, 8 independent partial sums (vectorisable; the order of the additions differs
/// from a running sum only in rounding).
#[inline]
fn dot(a: &[f64], b: &[f64]) -> f64 {
    let n = a.len().min(b.len());
    let (a, b) = (&a[..n], &b[..n]);
    let (ca, cb) = (a.chunks_exact(8), b.chunks_exact(8));
    let (ra, rb) = (ca.remainder(), cb.remainder());
    let mut acc = [0.0f64; 8];
    for (x, y) in ca.zip(cb) { for k in 0..8 { acc[k] += x[k] * y[k]; } }
    let mut s = ((acc[0] + acc[4]) + (acc[1] + acc[5])) + ((acc[2] + acc[6]) + (acc[3] + acc[7]));
    for (x, y) in ra.iter().zip(rb) { s += x * y; }
    s
}

/// Raw pointer shared by the workers of one factorisation. Every worker writes only the rows it
/// owns (row i belongs to worker i % w) and reads other rows only in column ranges no one writes
/// before the next barrier.
#[derive(Clone, Copy)]
struct Shared(*mut f64);
unsafe impl Send for Shared {}
unsafe impl Sync for Shared {}

unsafe fn sl<'a>(p: Shared, off: usize, len: usize) -> &'a [f64] { std::slice::from_raw_parts(p.0.add(off), len) }
unsafe fn sl_mut<'a>(p: Shared, off: usize, len: usize) -> &'a mut [f64] { std::slice::from_raw_parts_mut(p.0.add(off), len) }

/// Column block of the factorisation.
const CHOL_BS: usize = 48;

/// In-place Cholesky factor (lower) of the SPD matrix in `a`. false = not positive definite.
/// Right-looking, blocked: factor the diagonal block, solve the panel below it, update the
/// trailing matrix; rows are dealt out cyclically so the triangular work stays balanced.
fn chol(a: &mut [f64], n: usize) -> bool {
    let w = if n >= 160 { crate::par::threads_for(n / 32) } else { 1 };
    let ptr = Shared(a.as_mut_ptr());
    let ok = std::sync::atomic::AtomicBool::new(true);
    let barrier = std::sync::Barrier::new(w);
    let work = |t: usize| {
        // SAFETY: see `Shared`; all accesses stay inside a[..n*n].
        let row = |i: usize, c0: usize, c1: usize| -> &[f64] { unsafe { sl(ptr, i * n + c0, c1 - c0) } };
        // Writes never go through a `&mut` of a whole row: that slice would overlap the `&` slices of
        // the same row (and the column ranges other workers read), which is undefined behaviour even
        // when no element is touched twice. Single elements go through the raw pointer; the trailing
        // update borrows exactly the columns it writes (k1..=i), disjoint from every range read then.
        let put = |i: usize, j: usize, v: f64| unsafe { *ptr.0.add(i * n + j) = v };
        let cols_mut = |i: usize, c0: usize, c1: usize| -> &mut [f64] { unsafe { sl_mut(ptr, i * n + c0, c1 - c0) } };
        let mut panel = [0.0_f64; CHOL_BS];  // this worker's copy of one panel row (step 3)
        let mut k0 = 0;
        while k0 < n {
            let k1 = (k0 + CHOL_BS).min(n);
            // 1. Diagonal block (one worker; earlier columns were subtracted by the trailing updates).
            if t == 0 {
                'diag: for i in k0..k1 {
                    for j in k0..=i {
                        let s = row(i, j, j + 1)[0] - dot(row(i, k0, j), row(j, k0, j));
                        if i == j {
                            if s <= 1e-12 { ok.store(false, std::sync::atomic::Ordering::Relaxed); break 'diag; }
                            put(i, i, s.sqrt());
                        } else {
                            let d = row(j, j, j + 1)[0];
                            put(i, j, s / d);
                        }
                    }
                }
            }
            if w > 1 { barrier.wait(); }
            if !ok.load(std::sync::atomic::Ordering::Relaxed) || k1 == n { return; }
            // 2. Panel below the block: own rows, columns k0..k1.
            let mut i = k1 + (t + w - k1 % w) % w;
            while i < n {
                for j in k0..k1 {
                    let s = row(i, j, j + 1)[0] - dot(row(i, k0, j), row(j, k0, j));
                    let d = row(j, j, j + 1)[0];
                    put(i, j, s / d);
                }
                i += w;
            }
            if w > 1 { barrier.wait(); }
            // 3. Trailing update: own rows, columns k1..=i, from the finished panel.
            let mut i = k1 + (t + w - k1 % w) % w;
            while i < n {
                let pi = &mut panel[..k1 - k0];
                pi.copy_from_slice(row(i, k0, k1));
                let pi = &*pi;
                let r = cols_mut(i, k1, i + 1);
                for j in k1..=i { r[j - k1] -= dot(pi, row(j, k0, k1)); }
                i += w;
            }
            if w > 1 { barrier.wait(); }
            k0 = k1;
        }
    };
    if w <= 1 { work(0); } else {
        std::thread::scope(|s| {
            let hs: Vec<_> = (1..w).map(|t| { let work = &work; s.spawn(move || crate::par::as_worker(|| work(t))) }).collect();
            crate::par::as_worker(|| work(0));
            for h in hs { if let Err(e) = h.join() { std::panic::resume_unwind(e); } }
        });
    }
    ok.load(std::sync::atomic::Ordering::Relaxed)
}
fn fwd(l: &[f64], n: usize, b: &mut [f64]) {
    for i in 0..n { let s = b[i] - dot(&l[i * n..i * n + i], &b[..i]); b[i] = s / l[i * n + i]; }
}
/// `fwd` on a factor packed by rows (`Fit::l`): the same arithmetic, the same result.
fn fwd_packed(l: &[f64], n: usize, b: &mut [f64]) {
    let mut o = 0;
    for i in 0..n { let s = b[i] - dot(&l[o..o + i], &b[..i]); b[i] = s / l[o + i]; o += i + 1; }
}
fn lower_offset(row: usize) -> usize { row * (row + 1) / 2 }

fn pack_lower(mut matrix: Vec<f64>, n: usize) -> Vec<f64> {
    for i in 1..n { matrix.copy_within(i * n..i * n + i + 1, lower_offset(i)); }
    matrix.truncate(lower_offset(n));
    matrix.shrink_to_fit();
    matrix
}
fn bwd(l: &[f64], n: usize, b: &mut [f64]) {
    for i in (0..n).rev() { let mut s = b[i]; for k in i + 1..n { s -= l[k * n + i] * b[k]; } b[i] = s / l[i * n + i]; }
}
/// diag(K^-1) from K's Cholesky factor: column j of L^-1 by forward substitution. Columns go in
/// blocks of 16 per task, so each row of L is read once per block instead of once per column (the
/// sweep was memory-bound); every column's arithmetic is the same as solving it alone.
fn inv_diag(l: &[f64], n: usize) -> Vec<f64> {
    const CB: usize = 16;
    let blocks = n.div_ceil(CB);
    let parts = crate::par::map(blocks, |b| {
        let (j0, j1) = (b * CB, ((b + 1) * CB).min(n));
        let mut u: Vec<Vec<f64>> = (j0..j1).map(|j| vec![0.0; n - j]).collect();
        for i in j0..n {
            let row = &l[i * n..i * n + i + 1];
            let lii = row[i];
            for (c, j) in (j0..j1.min(i + 1)).enumerate() {
                let uc = &mut u[c];
                if i == j { uc[0] = 1.0 / lii; } else { let v = -dot(&row[j..i], &uc[..i - j]) / lii; uc[i - j] = v; }
            }
        }
        u.into_iter().map(|c| c.iter().map(|x| x * x).sum::<f64>()).collect::<Vec<f64>>()
    });
    parts.into_iter().flatten().collect()
}

/// (K^-1)_BB for the rows `b` from K's Cholesky factor: X = L^-1 E_B by forward substitution
/// (column c is zero above row b[c]), then X^T X. It used to solve K e = e_i forwards and backwards
/// for every row of the block (the backward sweep reads L by columns, n strided loads per row):
/// several factorisations' worth of time per fit, more than the fit itself when its
/// hyperparameters are kept. Same matrix up to rounding.
fn inv_block(l: &[f64], n: usize, b: &[usize]) -> Vec<f64> {
    let m = b.len();
    let cols: Vec<Vec<f64>> = crate::par::map(m, |c| {
        let j = b[c];
        let mut u = vec![0.0; n - j];
        for i in j..n {
            let row = &l[i * n..i * n + i + 1];
            u[i - j] = if i == j { 1.0 / row[i] } else { -dot(&row[j..i], &u[..i - j]) / row[i] };
        }
        u
    });
    let mut a = vec![0.0; m * m];
    for r in 0..m {
        for c in r..m {
            let s = b[r].max(b[c]);
            let v = dot(&cols[r][s - b[r]..], &cols[c][s - b[c]..]);
            a[r * m + c] = v;
            a[c * m + r] = v;
        }
    }
    a
}

/// What a fit is besides its data: the hyperparameters, the final observation weights, prior scales and the
/// leave-one-out statistics. The search and the outlier reweighting (a factorisation per
/// trial and per round) depend only on the rows, never on the objective weights; with this kept,
/// a fit of the same rows is rebuilt by one factorisation and is the same fit, bit for bit (every
/// step is deterministic).
#[derive(Clone, Debug)]
pub struct FitMeta { pub hyper: Hyper, pub w: Vec<f64>, pub wide: Vec<f64>, pub loo_rmse: f64, pub loo_r2: f64, pub cover90: f64, pub var_scale: f64,
                     pub loso_r2: f64, pub loso_cover: f64, pub y: Vec<f64> }

/// Field by field; the leave-one-session-out values by bits (NaN = not measured, equal to itself).
impl PartialEq for FitMeta {
    fn eq(&self, o: &Self) -> bool {
        self.hyper == o.hyper && self.w == o.w && self.y == o.y && self.wide == o.wide && self.loo_rmse == o.loo_rmse && self.loo_r2 == o.loo_r2 && self.cover90 == o.cover90
            && self.var_scale == o.var_scale && self.loso_r2.to_bits() == o.loso_r2.to_bits() && self.loso_cover.to_bits() == o.loso_cover.to_bits()
    }
}

impl Fit {
    pub fn meta(&self) -> FitMeta {
        FitMeta { hyper: self.hyper, w: self.w.clone(), wide: self.wide.clone(), loo_rmse: self.loo_rmse, loo_r2: self.loo_r2, cover90: self.cover90, var_scale: self.var_scale,
                  loso_r2: self.loso_r2, loso_cover: self.loso_cover, y: self.y.clone() }
    }
}

/// Fits one objective. `init`: starting (or, with `passes` = 0, final) hyperparameters.
/// Experimental, bounded coarse-to-fine hyperparameter search. The last factorisation,
/// outlier reweighting, LOSO and uncertainty checks always use ALL observations.
/// Off by default until the virtual lab confirms comparable coverage/regret.
pub fn fit(space: Arc<Space>, obs: &[Obs], init: Option<Hyper>, passes: usize) -> Option<Fit> {
    if passes > 0 && obs.len() > 384 && feature_flag("CENTURION_GP_COARSE") {
        let sample = coarse_observations(obs, 384);
        if let Some(coarse) = fit_core(space.clone(), &sample, init, passes, None) {
            if let Some(full) = fit_core(space.clone(), obs, Some(coarse.start), 0, None) {
                // Bad cold-start coverage is a reason to use the established full search.
                if full.cover90 >= 0.70 && (!full.loso_cover.is_finite() || full.loso_cover >= 0.65) { return Some(full); }
            }
        }
    }
    fit_core(space, obs, init, passes, None)
}

/// The value the scores show for an effect `x` when they are cut at ±`b`, smoothed over `CUT_SOFT`
/// (infinite `b`: as it is).
fn cut(x: f64, b: f64) -> f64 {
    if !b.is_finite() || x == 0.0 { return x; }
    let (p, q) = ((b - x) / CUT_SOFT, (-b - x) / CUT_SOFT);
    let (cp, cq) = (norm_cdf(p), norm_cdf(q));
    b * (1.0 - cp - cq) + x * (cp - cq) + CUT_SOFT * (phi(q) - phi(p))
}
/// Its slope: the share of a small change of the effect that the scores still show.
fn cut_slope(x: f64, b: f64) -> f64 {
    if !b.is_finite() { return 1.0; }
    (norm_cdf((b - x) / CUT_SOFT) - norm_cdf((-b - x) / CUT_SOFT)).max(0.0)
}
fn phi(x: f64) -> f64 { (-0.5 * x * x).exp() / (2.0 * std::f64::consts::PI).sqrt() }

/// What a run at the limit `lim` says when the fit puts its effect at `f` (`sd`: the run's noise): the
/// weight, as a share of the run's own, and the value to fit. Laplace approximation of the probability
/// that the effect lies beyond the limit: below it the run counts in full and asks for the limit, far
/// beyond it the run has nothing left to say.
fn cut_site(f: f64, lim: f64, sd: f64) -> (f64, f64) {
    let side = lim.signum();
    let t = (side * f - lim.abs()) / sd;
    if t < -6.0 { return (1.0, lim); }
    if t > 6.0 { return (CUT_IDLE, f); }
    let r = phi(t) / norm_cdf(t).max(1e-12);
    let w = (r * (r + t)).clamp(CUT_IDLE, 1.0);
    (w, f + side * sd * r / w)
}
/// The error of a prediction that missed the fitted value `target` by `r`, as the scores show it, and
/// whether it may be held against the predicted spread: a run at the limit is no error when the
/// prediction lies beyond the limit, nor proof of a good one.
fn shown_error(o: &Obs, target: f64, r: f64) -> (f64, bool) {
    if o.lim == 0.0 { return (r, true); }
    let p = target - r;
    if p * o.lim.signum() >= o.lim.abs() { (0.0, false) } else { (o.lim - p, true) }
}

fn feature_flag(name: &str) -> bool {
    matches!(std::env::var(name).as_deref(), Ok("1" | "true" | "yes"))
}

/// Evenly represent sessions and references before filling remaining slots by weight.
/// Selection is deterministic; the full fit retains its original session indices.
fn coarse_observations(obs: &[Obs], cap: usize) -> Vec<Obs> {
    if obs.len() <= cap { return obs.to_vec(); }
    let mut groups: std::collections::BTreeMap<(usize, bool), Vec<usize>> = std::collections::BTreeMap::new();
    for (i, r) in obs.iter().enumerate() { groups.entry((r.sess, r.x.is_empty())).or_default().push(i); }
    for group in groups.values_mut() {
        group.sort_by(|&a, &b| obs[b].w.total_cmp(&obs[a].w).then(obs[b].t.total_cmp(&obs[a].t)));
    }
    let mut chosen = Vec::with_capacity(cap);
    let mut taken = vec![false; obs.len()];
    let mut depth = 0;
    while chosen.len() < cap {
        let mut added = false;
        for group in groups.values() {
            if let Some(&i) = group.get(depth) {
                chosen.push(i); taken[i] = true; added = true;
                if chosen.len() == cap { break; }
            }
        }
        if !added { break; }
        depth += 1;
    }
    if chosen.len() < cap {
        let mut remaining: Vec<usize> = (0..obs.len()).filter(|i| !taken[*i]).collect();
        remaining.sort_by(|&a, &b| obs[b].w.total_cmp(&obs[a].w));
        chosen.extend(remaining.into_iter().take(cap - chosen.len()));
    }
    chosen.sort_unstable();
    chosen.into_iter().map(|i| obs[i].clone()).collect()
}

/// Rebuilds a kept fit of the same observations (None when they do not match it).
pub fn refit(space: Arc<Space>, obs: &[Obs], meta: &FitMeta) -> Option<Fit> {
    if meta.w.len() != obs.len() { return None; }
    fit_core(space, obs, Some(meta.hyper), 0, Some(meta))
}

/// Kernel arrays are keyed to the *same Arc<Space>* and an exact ordered
/// immutable observation design. The global cache holds at most one phase's
/// packed lower triangles (at most 37 MiB); no response or fit-specific data is cached.
struct KernelParts { kc: Vec<Option<Vec<f64>>>, kn: Vec<f64>, ko: Vec<f64>, kt: Vec<f64>, temp: bool }
type KernelShape = (PCfg, usize, u64, u64, u64, u64);
struct KernelCache {
    space: std::sync::Weak<Space>, shape: Vec<KernelShape>, parts: Arc<KernelParts>,
}

fn kernel_shape(obs: &[Obs]) -> Vec<KernelShape> {
    obs.iter().map(|o| (o.x.clone(), o.sess, o.pos.to_bits(), o.t.to_bits(), o.tc.to_bits(), o.budget.to_bits())).collect()
}

/// `shape == kernel_shape(obs)` without building (cloning) the observations' shape.
fn same_shape(shape: &[KernelShape], obs: &[Obs]) -> bool {
    shape.len() == obs.len() && shape.iter().zip(obs).all(|((x, sess, pos, t, tc, budget), o)| {
        *sess == o.sess && *pos == o.pos.to_bits() && *t == o.t.to_bits() && *tc == o.tc.to_bits() && *budget == o.budget.to_bits() && *x == o.x
    })
}

fn kernel_parts(space: &Arc<Space>, obs: &[Obs]) -> Arc<KernelParts> {
    static LAST: std::sync::Mutex<Option<KernelCache>> = std::sync::Mutex::new(None);
    let use_cache = feature_flag("CENTURION_GP_SHARED_KERNEL") && obs.len() >= 32 && obs.len() <= MAX_FIT_ROWS;
    kernel_parts_in(space, obs, use_cache.then_some(&LAST))
}

/// The kernels of `obs`, from and into `cache` when one is given. A cached entry is dropped
/// outside the lock, and an entry whose Space is gone before the new matrices are allocated.
fn kernel_parts_in(space: &Arc<Space>, obs: &[Obs], cache: Option<&std::sync::Mutex<Option<KernelCache>>>) -> Arc<KernelParts> {
    if let Some(cache) = cache {
        let dead = match cache.lock() {
            Ok(mut g) => match g.as_ref().map(|c| (c.space.upgrade(), c)) {
                Some((Some(sp), c)) => {
                    if Arc::ptr_eq(&sp, space) && same_shape(&c.shape, obs) { return c.parts.clone(); }
                    None
                }
                Some((None, _)) => g.take(),
                None => None,
            },
            Err(_) => None,
        };
        drop(dead);
    }
    let n = obs.len();
    let packed_len = lower_offset(n);
    let active = |c: usize| match c { 0 => true, 1 | 2 => space.order >= 2, _ => space.order >= 3 };
    let temp = obs.iter().any(|o| o.tc != 0.0);
    let mut kc: Vec<Option<Vec<f64>>> = (0..NC).map(|c| active(c).then(|| vec![0.0; packed_len])).collect();
    let (mut kn, mut ko) = (vec![0.0; packed_len], vec![0.0; packed_len]);
    let mut kt = if temp { vec![0.0; packed_len] } else { Vec::new() };
    {
        let pc: Vec<Option<Shared>> = kc.iter_mut().map(|m| m.as_mut().map(|m| Shared(m.as_mut_ptr()))).collect();
        let (pn, po) = (Shared(kn.as_mut_ptr()), Shared(ko.as_mut_ptr()));
        let pt = temp.then_some(Shared(kt.as_mut_ptr()));
        let space = &**space;
        crate::par::map(n, |i| {
            let offset = lower_offset(i);
            // SAFETY: task i writes only its disjoint packed row in each matrix.
            let put = |p: Shared, j: usize, v: f64| unsafe { *p.0.add(offset + j) = v };
            for j in 0..=i {
                let p = space.kparts(&obs[i].x, &obs[j].x);
                for c in 0..NC { if let Some(m) = pc[c] { put(m, j, p[c]); } }
                if let Some(t) = pt { put(t, j, obs[i].tc * obs[j].tc); }
                if obs[i].sess == obs[j].sess {
                    put(pn, j, 1.0 + (obs[i].pos - 0.5) * (obs[j].pos - 0.5));
                    put(po, j, (-(obs[i].t - obs[j].t).abs() / OU_TAU).exp());
                }
            }
        });
    }
    let parts = Arc::new(KernelParts { kc, kn, ko, kt, temp });
    if let Some(cache) = cache {
        let entry = KernelCache { space: Arc::downgrade(space), shape: kernel_shape(obs), parts: parts.clone() };
        let replaced = cache.lock().ok().and_then(|mut g| g.replace(entry));
        drop(replaced);
    }
    parts
}

/// A fit's noise weights and main prior scales with the hyperparameters and evaluation they belong to.
struct Mixture { h: Hyper, w: Vec<f64>, y: Vec<f64>, wide: Vec<f64>, res: (f64, Vec<f64>, Vec<f64>) }

/// One main coefficient (a step of a knob): its prior length and the rows that contain it.
struct Step { f: usize, st: usize, len: f64, rows: Vec<(usize, f64)> }

impl Step {
    /// Posterior mean and variance of the coefficient under prior variance `prior`, from the Cholesky
    /// factor `l` of K and `alpha` = K⁻¹ y.
    fn posterior(&self, prior: f64, l: &[f64], alpha: &[f64], n: usize) -> (f64, f64) {
        let mean = prior * self.rows.iter().map(|(i, x)| x * alpha[*i]).sum::<f64>();
        let mut u = vec![0.0; n];
        for (i, x) in &self.rows { u[*i] = *x; }
        fwd(l, n, &mut u);
        (mean, (prior - prior * prior * dot(&u, &u)).max(0.0))
    }
}

/// The main steps some row contains, in the order of the space.
fn main_steps(space: &Space, obs: &[Obs]) -> Vec<Step> {
    let mut rows: std::collections::BTreeMap<(usize, usize), Vec<(usize, f64)>> = std::collections::BTreeMap::new();
    for (i, o) in obs.iter().enumerate() {
        for (f, st) in &o.x.0 { for (s, v) in st { rows.entry((*f as usize, *s as usize)).or_default().push((i, *v)); } }
    }
    rows.into_iter().filter_map(|((f, st), rows)| Some(Step { f, st, len: *space.len[f].get(st)?, rows })).collect()
}

/// The space with every main step's prior length times its own scale.
fn widened(space: &Space, steps: &[Step], wide: &[f64]) -> Arc<Space> {
    let mut s = space.clone();
    for (st, l) in steps.iter().zip(wide) { s.len[st.f][st.st] *= l; }
    Arc::new(s)
}

fn fit_core(space: Arc<Space>, obs: &[Obs], init: Option<Hyper>, passes: usize, known: Option<&FitMeta>) -> Option<Fit> {
    let n = obs.len();
    if n < 6 { return None; }
    let order = space.order;
    // Cache only immutable design-dependent matrices. Objective-specific response,
    // Student-t weights, sigma and Cholesky factors are deliberately NEVER shared.
    // An exact feature/session/temperature/time match is required; objectives with
    // missing observations have different keys and get their own kernels.
    let parts = kernel_parts(&space, obs);
    let temp = parts.temp;
    let kc = &parts.kc;
    let kn = &parts.kn;
    let ko = &parts.ko;
    let kt = &parts.kt;
    let y: Vec<f64> = obs.iter().map(|o| o.y).collect();
    let cut_rows = obs.iter().any(|o| o.lim != 0.0);
    let w0: Vec<f64> = obs.iter().map(|o| o.w.max(1e-3)).collect();
    let steps = main_steps(&space, obs);
    let ones = vec![1.0; steps.len()];
    // `k`: an n x n buffer to factorise in (a fresh one when empty). Only its lower triangle is
    // written, and every entry of it before the factorisation, so a buffer of an earlier evaluation
    // gives the same factor; nothing reads the upper triangle. A failed factorisation hands it back.
    // `wide`: prior variance of each main step in units of the common one (`steps`).
    let eval = |h: &Hyper, y: &[f64], w: &[f64], wide: &[f64], mut k: Vec<f64>| -> Result<(f64, Vec<f64>, Vec<f64>), Vec<f64>> {
        let s = h.scales();
        let d2 = DRIFT_SD * DRIFT_SD;
        let o2 = h.ou * h.ou;
        let t2 = TEMP_SD * TEMP_SD;
        if k.len() != n * n { k = vec![0.0; n * n]; }
        crate::par::rows(&mut k, n, |i| i as f64 + 1.0, |r0, blk| for (q, row) in blk.chunks_mut(n).enumerate() {
            let i = r0 + q;
            let (lo, hi) = (lower_offset(i), lower_offset(i + 1));
            let row = &mut row[..=i];
            for (a, (x, y)) in row.iter_mut().zip(kn[lo..hi].iter().zip(&ko[lo..hi])) { *a = d2 * x + o2 * y; }
            if temp { for (a, b) in row.iter_mut().zip(&kt[lo..hi]) { *a += t2 * b; } }
            // Separate rank-one nuisance covariance. No extra packed matrix and no
            // budget term in predictions of knob effects at the reference state.
            if obs[i].budget != 0.0 { for (j, a) in row.iter_mut().enumerate() { *a += BUDGET_SD*BUDGET_SD*obs[i].budget*obs[j].budget; } }
            for c in 0..NC { if let Some(m) = &kc[c] { if s[c] != 0.0 { for (a, b) in row.iter_mut().zip(&m[lo..hi]) { *a += s[c] * b; } } } }
            row[i] += h.sigma * h.sigma / w[i];
        });
        for (st, lambda) in steps.iter().zip(wide) {
            let c = s[0] * st.len * (lambda - 1.0);
            if c == 0.0 { continue; }
            for (q, (i, a)) in st.rows.iter().enumerate() { for (j, b) in &st.rows[..=q] { k[i * n + j] += c * a * b; } }
        }
        if !chol(&mut k, n) { return Err(k); }
        let mut a = y.to_vec();
        fwd(&k, n, &mut a); bwd(&k, n, &mut a);
        let quad: f64 = y.iter().zip(&a).map(|(p, q)| p * q).sum();
        let logdet: f64 = (0..n).map(|i| k[i * n + i].ln()).sum();
        // The main scale is estimated from few visible effects, and the likelihood alone often has its maximum
        // at zero: every effect then reads as certainly nil. ln(main) is the boundary-avoiding
        // Gamma(2, 0) prior of Chung et al. (2013): worth one unit of likelihood per factor e, no more.
        Ok((-0.5 * quad - logdet - 0.5 * n as f64 * (2.0 * std::f64::consts::PI).ln() + h.main.ln(), k, a))
    };
    let mean_y = y.iter().sum::<f64>() / n as f64;
    let sd_y = (y.iter().map(|v| (v - mean_y).powi(2)).sum::<f64>() / n as f64).sqrt();
    let refs: Vec<f64> = obs.iter().filter(|o| o.x.is_empty()).map(|o| o.y).collect();
    let sigma0 = if refs.len() >= 3 {
        let m = refs.iter().sum::<f64>() / refs.len() as f64;
        (refs.iter().map(|v| (v - m).powi(2)).sum::<f64>() / (refs.len() - 1) as f64).sqrt()
    } else { 0.6 * sd_y };
    if let Some(m) = known {
        if m.wide.len() != steps.len() || (cut_rows && m.y.len() != n) { return None; }
        let res = eval(&m.hyper, if m.y.len() == n { &m.y } else { &y }, &m.w, &m.wide, Vec::new()).ok()?;
        let mut f = finish(widened(&space, &steps, &m.wide), obs, m.hyper, m.w.clone(), res, m.loo_rmse, m.loo_r2, m.cover90, m.var_scale);
        (f.loso_r2, f.loso_cover) = (m.loso_r2, m.loso_cover);
        (f.wide, f.start) = (m.wide.clone(), m.hyper);
        f.y = m.y.clone();
        return Some(f);
    }
    let mut h = init.unwrap_or(Hyper { sigma: sigma0.max(0.005), ..Hyper::START }).clamp();
    let mut res = eval(&h, &y, &w0, &ones, Vec::new());
    if let Err(k) = res { h = Hyper { sigma: (sigma0.max(0.005)).max(h.sigma * 2.0), ..h }.clamp(); res = eval(&h, &y, &w0, &ones, k); }
    let mut res = res.ok()?;
    // Coordinate search of the hyperparameters under given weights and prior scales. The search holds two
    // n x n matrices at a time (the best and the trial) without allocating one per trial.
    let search = |h: &mut Hyper, res: &mut (f64, Vec<f64>, Vec<f64>), y: &[f64], w: &[f64], wide: &[f64]| {
        let mut spare: Vec<f64> = Vec::new();
        for which in 0..6 {
            match which { 2 | 3 if order < 2 => continue, 4 if order < 3 => continue, _ => {} }
            let base = *h;
            for m in [0.35, 0.6, 1.7, 3.0] {
                let mut c = base;
                match which { 0 => c.sigma *= m, 1 => c.main *= m, 2 => c.pin *= m, 3 => c.px *= m, 4 => c.tri *= m, _ => c.ou *= m }
                let c = c.clamp();
                match eval(&c, y, w, wide, std::mem::take(&mut spare)) {
                    Ok(r) if r.0 > res.0 => { *h = c; spare = std::mem::replace(res, r).1; }
                    Ok(r) => spare = r.1,
                    Err(k) => spare = k,
                }
            }
        }
    };
    // Student-t noise and the heavy-tailed main prior, both as scale mixtures of normals: every run gets a
    // weight from its own expected squared residual, every main step a prior scale from its own expected
    // squared coefficient (EM; each round is one factorisation), and the noise follows the weights. It
    // starts from the hyperparameters alone, so a kept start gives the same fit again, bit for bit.
    let mix = |start: Hyper, k: Vec<f64>, rounds: usize| -> Option<Mixture> {
        let (mut h, mut ys, mut w, mut wide) = (start, y.clone(), w0.clone(), ones.clone());
        let mut res = eval(&h, &ys, &w, &wide, k).ok()?;
        for round in 0..rounds {
            let mut moved = 0.0f64;
            let d = inv_diag(&res.1, n);
            let (s2, mut sum, mut free) = (h.sigma * h.sigma, 0.0, 0usize);
            for i in 0..n {
                if obs[i].lim != 0.0 {
                    // Its noise is not seen: the scale comes from the other runs.
                    let (u, target) = cut_site(ys[i] - s2 / w[i] * res.2[i], obs[i].lim, (s2 / w0[i]).sqrt());
                    let u = w0[i] * u;
                    if u.max(w[i]) > 1e-3 * w0[i] { moved = moved.max((u / w[i]).ln().abs().min(1.0)); }
                    (w[i], ys[i]) = (u, target);
                    continue;
                }
                free += 1;
                let v = s2 / w[i];
                let e2 = (v * res.2[i]).powi(2) + (v - v * v * d[i]).max(0.0);
                let u = w0[i] * (NOISE_NU + 1.0) / (NOISE_NU + e2 * w0[i] / s2);
                moved = moved.max((u / w[i]).ln().abs());
                w[i] = u;
                sum += u * e2;
            }
            h.sigma = (sum / free.max(1) as f64).sqrt();
            h = h.clamp();
            let main = h.main * h.main;
            let post = crate::par::map(steps.len(), |i| steps[i].posterior(main * steps[i].len * wide[i], &res.1, &res.2, n));
            for ((st, l), (b, v)) in steps.iter().zip(wide.iter_mut()).zip(post) {
                let unit = main * st.len;
                // The first look is at the estimate without shrinkage: from the shrunk one, a large effect
                // under a narrow prior never shows that the prior is too narrow for it.
                let e2 = if round == 0 { (b / (1.0 - v / (unit * *l)).max(0.02)).powi(2) } else { b * b + v };
                // Never narrower than the common scale: a small estimate is no proof of a small effect.
                let u = ((MAIN_NU + e2 / unit) / (MAIN_NU + 1.0)).max(1.0);
                moved = moved.max((u / *l).ln().abs());
                *l = u;
            }
            res = eval(&h, &ys, &w, &wide, std::mem::take(&mut res.1)).ok()?;
            if moved < EM_TOL { break; }
        }
        Some(Mixture { h, w, y: ys, wide, res })
    };
    // Without kept hyperparameters the search first runs at plain weights; `start.sigma` is the scale of
    // the t, under plain weights it was a standard deviation.
    let mut start = h;
    if init.is_none() {
        for _ in 0..passes { search(&mut h, &mut res, &y, &w0, &ones); }
        start = Hyper { sigma: h.sigma * ((NOISE_NU - 2.0) / NOISE_NU).sqrt(), ..h }.clamp();
    }
    // The screening fit (mains only) just ranks the knobs: a fresh one is searched once.
    let screening = order == 1;
    // From a kept start there was no search yet: one more, should the first one move.
    let again = match init { None if screening => 0, Some(_) if passes > 0 => passes + 1, _ => passes };
    let rounds = if screening { EM_ROUNDS_SCREEN } else { EM_ROUNDS };
    let mut m = mix(start, res.1, if again > 0 { rounds.min(EM_ROUNDS_FIRST) } else { rounds })?;
    // Searched again under the weights and scales the mixture found. A search that moves nothing leaves the
    // start as it was: the next one from it then settles at once.
    for _ in 0..again {
        let before = m.h;
        search(&mut m.h, &mut m.res, &m.y, &m.w, &m.wide);
        let moved = m.h != before;
        if moved { start = m.h; }
        m = mix(start, m.res.1, rounds)?;
        if !moved { break; }
    }
    let Mixture { mut h, w, y: ys, wide, mut res } = m;
    // The weights carry the full precision of the runs they trust; a location under t noise is known with
    // the Fisher information (nu + 1) / (nu + 3) of it.
    h.sigma *= ((NOISE_NU + 3.0) / (NOISE_NU + 1.0)).sqrt();
    res = eval(&h.clamp(), &ys, &w, &wide, std::mem::take(&mut res.1)).ok()?;
    h = h.clamp();
    let d = inv_diag(&res.1, n);
    let (mut sse, mut cover) = (0.0, 0.0);
    let mut z2: Vec<f64> = Vec::with_capacity(n);
    for (i, diag) in d.iter().enumerate().take(n) {
        let (r, held) = shown_error(&obs[i], ys[i], res.2[i] / *diag);
        sse += r * r;
        let z = r * diag.sqrt();
        if z.abs() < 1.645 { cover += 1.0; }
        if held && z.is_finite() { z2.push(z * z); }
    }
    // Median of chi-square(1) = 0.4549. Robust to the outliers the reweighting already handled;
    // shrunk towards 1 with few rows (a median of 20 squares is itself noisy). Never below 1:
    // a model that is more accurate than it claims keeps its intervals.
    let var_scale = {
        z2.sort_by(|a, b| a.total_cmp(b));
        let med = if z2.is_empty() { 0.4549 } else { z2[z2.len() / 2] };
        let raw = (med / 0.4549).clamp(1.0, 4.0);
        1.0 + (raw - 1.0) * n as f64 / (n as f64 + 60.0)
    };
    // A new session is what the model is used for: its calibration must hold there too.
    let (loso_r2, loso_cover, loso_scale) = loso(&res.1, n, &res.2, obs, &ys, mean_y);
    let var_scale = var_scale.max(loso_scale);
    let sst: f64 = y.iter().map(|v| (v - mean_y).powi(2)).sum::<f64>().max(1e-12);
    let mut f = finish(widened(&space, &steps, &wide), obs, h, w, res, (sse / n as f64).sqrt(), 1.0 - sse / sst, cover / n as f64, var_scale);
    (f.loso_r2, f.loso_cover) = (loso_r2, loso_cover);
    (f.wide, f.start) = (wide, start);
    if cut_rows { f.y = ys; }
    Some(f)
}

/// Leave-one-session-out check over the newest `LOSO_SESSIONS` sessions: each session's rows are
/// predicted from all others by the GP's block leave-out (residuals e_B = [(K⁻¹)_BB]⁻¹ α_B, their
/// covariance [(K⁻¹)_BB]⁻¹; `l` = Cholesky factor of K, `alpha` = K⁻¹ y). Returns R², 90 % coverage
/// and the variance scale its z² ask for (median against χ²(1), as `var_scale`); (NaN, NaN, 1)
/// with fewer than two sessions.
fn loso(l: &[f64], n: usize, alpha: &[f64], obs: &[Obs], ys: &[f64], mean_y: f64) -> (f64, f64, f64) {
    let mut newest: HashMap<usize, f64> = HashMap::new();
    for o in obs { let t = newest.entry(o.whole).or_insert(f64::MIN); *t = t.max(o.t); }
    if newest.len() < 2 { return (f64::NAN, f64::NAN, 1.0); }
    let mut sess: Vec<(usize, f64)> = newest.into_iter().collect();
    sess.sort_by(|a, b| b.1.total_cmp(&a.1).then(a.0.cmp(&b.0)));
    let (mut sse, mut sst, mut cover, mut z2) = (0.0, 0.0, 0.0, Vec::new());
    for &(s, _) in sess.iter().take(LOSO_SESSIONS) {
        let b: Vec<usize> = (0..n).filter(|i| obs[*i].whole == s).collect();
        let m = b.len();
        let mut a = inv_block(l, n, &b);
        if !chol(&mut a, m) { continue; }
        let mut r: Vec<f64> = b.iter().map(|&i| alpha[i]).collect();
        fwd(&a, m, &mut r); bwd(&a, m, &mut r);
        let d = inv_diag(&a, m);
        for (q, &i) in b.iter().enumerate() {
            let (e, held) = shown_error(&obs[i], ys[i], r[q]);
            sse += e * e;
            sst += (obs[i].y - mean_y).powi(2);
            let z = e / d[q].max(1e-300).sqrt();
            if z.abs() < 1.645 { cover += 1.0; }
            if held && z.is_finite() { z2.push(z * z); }
        }
    }
    if z2.is_empty() { return (f64::NAN, f64::NAN, 1.0); }
    let k = z2.len() as f64;
    z2.sort_by(|a, b| a.total_cmp(b));
    let raw = (z2[z2.len() / 2] / 0.4549).clamp(1.0, 4.0);
    (1.0 - sse / sst.max(1e-12), cover / k, 1.0 + (raw - 1.0) * k / (k + 60.0))
}

/// The fit from its factorisation: explicit posterior-mean coefficients and the statistics.
#[allow(clippy::too_many_arguments)]
fn finish(space: Arc<Space>, obs: &[Obs], h: Hyper, w: Vec<f64>, res: (f64, Vec<f64>, Vec<f64>), loo_rmse: f64, loo_r2: f64, cover90: f64, var_scale: f64) -> Fit {
    let n = obs.len();
    let order = space.order;
    let s = h.scales();
    let (loglik, factor, alpha) = res;
    let l = pack_lower(factor, n);
    // Explicit posterior-mean coefficients: beta_term = prior_var(term) * sum_i phi_term(x_i) alpha_i.
    let mut main: Vec<Vec<f64>> = space.len.iter().map(|l| vec![0.0; l.len()]).collect();
    let (mut pair, mut tri): (FxMap<f64>, FxMap<f64>) = (FxMap::default(), FxMap::default());
    for (i, o) in obs.iter().enumerate() {
        let a = alpha[i];
        let e = &o.x.0;
        for (f, st) in e { for (st, v) in st { if let Some(m) = main[*f as usize].get_mut(*st as usize) { *m += a * v; } } }
        if order >= 2 {
            for p in 0..e.len() { for q in p + 1..e.len() {
                for (sa, va) in &e[p].1 { for (sb, vb) in &e[q].1 {
                    *pair.entry(k2(k1(e[p].0, *sa), k1(e[q].0, *sb))).or_insert(0.0) += a * va * vb;
                } }
            } }
        }
        if order >= 3 {
            for p in 0..e.len() { for q in p + 1..e.len() { for r in q + 1..e.len() {
                for (sa, va) in &e[p].1 { for (sb, vb) in &e[q].1 { for (sc, vc) in &e[r].1 {
                    *tri.entry(k3(k1(e[p].0, *sa), k1(e[q].0, *sb), k1(e[r].0, *sc))).or_insert(0.0) += a * va * vb * vc;
                } } }
            } } }
        }
    }
    for (f, m) in main.iter_mut().enumerate() { for (st, b) in m.iter_mut().enumerate() { *b *= s[0] * space.len[f][st]; } }
    for (k, b) in pair.iter_mut() {
        let ((fa, _), (fb, _)) = (unk(k >> 19), unk(k & 0x7FFFF));
        *b *= if space.same_cluster(&[fa, fb]) { s[1] } else { s[2] } * space.heredity[fa as usize] * space.heredity[fb as usize];
    }
    for (k, b) in tri.iter_mut() {
        let (fa, fb, fc) = (unk(k >> 38).0, unk((k >> 19) & 0x7FFFF).0, unk(k & 0x7FFFF).0);
        *b *= if space.same_cluster(&[fa, fb, fc]) { s[3] } else { s[4] }
            * space.heredity[fa as usize] * space.heredity[fb as usize] * space.heredity[fc as usize];
    }
    pair.retain(|_, b| *b != 0.0);
    tri.retain(|_, b| *b != 0.0);
    let mut tri_ix: FxMap<Vec<(u64, f64)>> = FxMap::default();
    for (k, b) in &tri { tri_ix.entry(k >> 19).or_default().push((k & 0x7FFFF, *b)); }
    Fit { space, nobs: n, x: obs.iter().map(|o| o.x.clone()).collect(), l, alpha, scales: s, hyper: h, loglik,
          loo_rmse, loo_r2, cover90, var_scale, bound: obs.iter().map(|o| o.lim.abs()).find(|l| *l > 0.0).unwrap_or(f64::INFINITY), y: Vec::new(), loso_r2: f64::NAN, loso_cover: f64::NAN, w, wide: Vec::new(), start: h, main, pair, tri, tri_ix, memo: Arc::new(Memo::default()), tproj: Arc::new(TermProj::default()) }
}

impl Fit {
    fn k(&self, a: &PCfg, b: &PCfg) -> f64 { self.space.kparts(a, b).iter().zip(&self.scales).map(|(p, s)| p * s).sum() }
    /// Posterior mean of one configuration from the explicit coefficients.
    fn mean_pc(&self, x: &PCfg) -> f64 {
        let e = &x.0;
        let mut s = 0.0;
        for (f, st) in e { let m = &self.main[*f as usize]; for (k, v) in st { s += v * m.get(*k as usize).copied().unwrap_or(0.0); } }
        if !self.pair.is_empty() {
            for p in 0..e.len() { for q in p + 1..e.len() {
                for (sa, va) in &e[p].1 { for (sb, vb) in &e[q].1 {
                    if let Some(b) = self.pair.get(&k2(k1(e[p].0, *sa), k1(e[q].0, *sb))) { s += va * vb * b; }
                } }
            } }
        }
        // Triples through the index of their first two terms: only the triples the data touched are
        // visited, not every triple of the configuration (that was cubic in the number of changed
        // knobs and made each search step of a many-change configuration up to ~20x slower).
        // Terms are stored with ascending factors, the order `e` is sorted in.
        if !self.tri_ix.is_empty() && e.len() >= 3 {
            let val: FxMap<f64> = e.iter().flat_map(|(f, st)| st.iter().map(move |(k, v)| (k1(*f, *k), *v))).collect();
            for p in 0..e.len() { for q in p + 1..e.len() {
                for (sa, va) in &e[p].1 { for (sb, vb) in &e[q].1 {
                    let Some(l) = self.tri_ix.get(&k2(k1(e[p].0, *sa), k1(e[q].0, *sb))) else { continue };
                    for (c, b) in l { if let Some(vc) = val.get(c) { s += va * vb * vc * b; } }
                } }
            } }
        }
        s
    }
    pub fn mean(&self, f: &Func) -> f64 { self.memo.get_or(f, 0, || f.0.iter().map(|(p, c)| c * cut(self.mean_pc(p), self.bound)).sum()) }
    /// How much of a small change at this configuration the scores still show (`cut_slope`): variances and
    /// projections are taken on the functional linearised there.
    fn slope_at(&self, p: &PCfg) -> f64 { if self.bound.is_finite() { cut_slope(self.mean_pc(p), self.bound) } else { 1.0 } }
    /// Prior covariance of two functionals.
    pub fn prior(&self, a: &Func, b: &Func) -> f64 {
        let mut s = 0.0;
        let bs: Vec<f64> = b.0.iter().map(|(q, d)| d * self.slope_at(q)).collect();
        for (p, c) in &a.0 {
            let c = c * self.slope_at(p);
            for ((q, _), d) in b.0.iter().zip(&bs) { if c != 0.0 && *d != 0.0 { s += c * d * self.k(p, q); } }
        }
        s
    }
    /// L^-1 k(X, f): what the data already explain of this functional.
    /// The projection is linear in the functional: sum the projections of its terms, reusing the cache.
    pub fn proj(&self, f: &Func) -> Vec<f64> {
        let mut u = vec![0.0; self.nobs];
        for (p, c) in &f.0 {
            if *c == 0.0 { continue; }
            let v = self.term_proj(p);
            let c = c * self.slope_at(p);
            for (a, b) in u.iter_mut().zip(v.iter()) { *a += c * b; }
        }
        u
    }
    /// L^-1 k(X, p) of one term, from the cache or solved and kept.
    fn term_proj(&self, p: &PCfg) -> Arc<Vec<f64>> {
        let k = TermProj::key(p);
        let sh = &self.tproj.shards[Memo::shard(&k)];
        if let Some(v) = sh.lock().ok().and_then(|m| m.get(&k).cloned()) { return v; }
        let mut u: Vec<f64> = self.x.iter().map(|x| self.k(x, p)).collect();
        fwd_packed(&self.l, self.nobs, &mut u);
        let v = Arc::new(u);
        if let Ok(mut m) = sh.lock() {
            let value_bytes = std::mem::size_of_val(v.as_slice()) + std::mem::size_of::<Vec<f64>>();
            if let Some(known) = m.get_or_insert(k, v.clone(), value_bytes, TPROJ_SHARD_BYTES) {
                return known.clone();
            }
        }
        v
    }
    /// Posterior variance, calibrated (`var_scale`).
    pub fn var(&self, f: &Func) -> f64 {
        self.memo.get_or(f, 1, || {
            let p = self.proj(f);
            (self.prior(f, f) - p.iter().map(|v| v * v).sum::<f64>()).max(0.0) * self.var_scale
        })
    }
    pub fn sigma(&self) -> f64 { self.hyper.sigma }
    /// Sum of |coefficients| per knob pair (triples count towards each of their pairs).
    fn pair_strength(&self) -> HashMap<(u16, u16), f64> {
        let mut out: HashMap<(u16, u16), f64> = HashMap::new();
        for (k, b) in &self.pair { let (fa, fb) = (unk(k >> 19).0, unk(k & 0x7FFFF).0); *out.entry((fa, fb)).or_insert(0.0) += b.abs(); }
        for (k, b) in &self.tri {
            let (fa, fb, fc) = (unk(k >> 38).0, unk((k >> 19) & 0x7FFFF).0, unk(k & 0x7FFFF).0);
            for pr in [(fa, fb), (fa, fc), (fb, fc)] { *out.entry(pr).or_insert(0.0) += b.abs() / 2.0; }
        }
        out
    }
    fn triple_strength(&self) -> HashMap<(u16, u16, u16), f64> {
        let mut out: HashMap<(u16, u16, u16), f64> = HashMap::new();
        for (k, b) in &self.tri {
            *out.entry((unk(k >> 38).0, unk((k >> 19) & 0x7FFFF).0, unk(k & 0x7FFFF).0)).or_insert(0.0) += b.abs();
        }
        out
    }
    /// Stand-alone effect size of every knob (sum of squared main coefficients per prior length).
    fn main_strength(&self, common: &Space) -> Vec<f64> {
        self.main.iter().enumerate().map(|(f, m)| m.iter().enumerate().map(|(s, b)| b * b / common.len[f][s].max(1e-9)).sum()).collect()
    }
}

// ── phases, per-objective fits, joint prediction ─────────────────────────────

/// Bits of a model session id that hold the session (its start in seconds); the segment stands above them.
const SESSION_BITS: u32 = 40;
/// The id of segment `seg` of session `sess`: the session's own for the first one.
pub fn segment_id(sess: u64, seg: u32) -> u64 { sess | u64::from(seg) << SESSION_BITS }
/// The session a segment belongs to.
pub fn session_of(id: u64) -> u64 { id & ((1 << SESSION_BITS) - 1) }

#[derive(Clone, Debug, Default)]
pub struct Row { pub cfg: Cfg, pub y: [f64; 4], pub w: f64, pub sess: u64, pub pos: f64, pub t: f64, pub tc: f64, pub budget: f64 }

/// Screening hyperparameters per objective (latency, throughput, power, footprint; None = none kept
/// or the objective was not measured).
pub type Screen = [Option<Hyper>; 4];

/// All rows of one phase with their space (heredity and interaction order decided on build).
#[derive(Clone, Debug)]
pub struct PhaseSet { pub space: Arc<Space>, rows: Vec<Row>,
                      /// Hyperparameters of the per-objective screening fits that set the heredity weights
                      /// (kept by `Calibration::retune`, so a later build skips the screening search).
                      pub screen: Screen }

impl PhaseSet {
    pub fn build(factors: Vec<Factor>, rows: Vec<Row>) -> Option<PhaseSet> { PhaseSet::build_with(factors, rows, None) }
    /// `order`: None = decided by the amount of data (pairs always, triples from max(150, 4 x knobs) rows).
    pub fn build_with(factors: Vec<Factor>, rows: Vec<Row>, order: Option<u8>) -> Option<PhaseSet> { PhaseSet::build_screened(factors, rows, order, [None; 4], [1; 4]) }
    /// `screen`: kept screening hyperparameters per objective; `passes`: their search passes (0 = use
    /// as they are; an objective without kept ones always searches at least once).
    ///
    /// Screening: one mains-only fit per objective. A knob's heredity (its prior share of the
    /// interactions) follows the strongest of its per-objective effects, each in units of that
    /// objective's noise (sum of squared main coefficients per prior length over sigma²), relative to
    /// the mean over the knobs. The screening used to fit the objectives' sum: a knob that trades
    /// latency for throughput summed to nothing and got the heredity of a knob that does nothing.
    pub fn build_screened(factors: Vec<Factor>, mut rows: Vec<Row>, order: Option<u8>, screen: Screen, passes: [usize; 4]) -> Option<PhaseSet> {
        if factors.is_empty() || rows.len() < 6 { return None; }
        trim_fit_rows(&mut rows);
        let nf = factors.len();
        let order = order.unwrap_or(if rows.len() >= 150.max(4 * nf) { 3 } else { 2 });
        let sspace = Arc::new(Space::new(factors.clone(), None, 1));
        let tmp = PhaseSet { space: sspace.clone(), rows, screen: [None; 4] };
        let sfits: [Option<Fit>; 4] = std::array::from_fn(|o| {
            let h = screen[o];
            fit(sspace.clone(), &tmp.obs(Some(o)), h, if h.is_some() { passes[o] } else { passes[o].max(1) })
        });
        let screen_h: Screen = std::array::from_fn(|o| sfits[o].as_ref().map(|m| m.start));
        let heredity = heredity_of(&sfits, &sspace, nf);
        Some(PhaseSet { space: Arc::new(Space::new(factors, heredity, order)), rows: tmp.rows, screen: screen_h })
    }
    /// The same set from a kept build of the same input (`heredity` and `order` of that build): the
    /// screening fits are skipped.
    pub fn build_kept(factors: Vec<Factor>, mut rows: Vec<Row>, heredity: Vec<f64>, order: u8, screen: Screen) -> Option<PhaseSet> {
        if factors.is_empty() || rows.len() < 6 || heredity.len() != factors.len() || !(1..=3).contains(&order) { return None; }
        trim_fit_rows(&mut rows);
        Some(PhaseSet { space: Arc::new(Space::new(factors, Some(heredity), order)), rows, screen })
    }
    /// One objective rebuilt from a kept fit of the same rows.
    pub fn refit_obj(&self, o: usize, meta: &FitMeta) -> Option<Arc<Fit>> { refit(self.space.clone(), &self.obs(Some(o)), meta).map(Arc::new) }
    /// The limit objective `o`'s scores are cut at: `CUT` when several runs stand on it and none beyond
    /// (an objective of several families can exceed it and is cut nowhere in particular).
    fn bound(&self, o: usize) -> f64 {
        let at = self.rows.iter().filter(|r| (r.y[o].abs() - CUT).abs() < 1e-9).count();
        if at >= 3 && !self.rows.iter().any(|r| r.y[o].abs() > CUT + 1e-9) { CUT } else { f64::INFINITY }
    }
    pub fn nrows(&self) -> usize { self.rows.len() }
    pub fn rows(&self) -> &[Row] { &self.rows }
    /// Observations of one objective (None = the sum of the objectives a row measured).
    ///
    /// Heteroscedastic sessions: one noise level is fitted for all rows, but a session measured
    /// with a busy background, a thermal event or a flaky sensor scatters far more than a quiet
    /// one, and at equal weight its rows pull the effects (or inflate the noise every other
    /// session is judged with). A session's own scatter is read from its reference runs (robust
    /// sd, at least 4 of them); a session noisier than the typical one counts by the variance
    /// ratio (down to a fifth). Never more than its weight: a quiet session is not promoted.
    fn obs(&self, o: Option<usize>) -> Vec<Obs> {
        let mut sess: Vec<u64> = self.rows.iter().map(|r| r.sess).collect();
        sess.sort(); sess.dedup();
        let yv = |r: &Row| -> f64 {
            match o {
                Some(o) => r.y[o],
                None => { let v: Vec<f64> = r.y.iter().copied().filter(|x| !x.is_nan()).collect(); if v.is_empty() { f64::NAN } else { v.iter().sum() } }
            }
        };
        // A session's reference runs: no knob changed (its context pseudo-knobs are the same for all of
        // its runs), cool start - a heat-soaked reference sits at another level, not at another noise.
        let is_ref = |r: &Row| r.cfg.iter().all(|(k, v)| is_ctx(k) && !(k == "ctx.heat" && v == "hot"));
        let factor = session_noise_factors(self.rows.iter().filter(|r| is_ref(r)).map(|r| (r.sess, yv(r))));
        let session_index: HashMap<u64, usize> = sess.iter().copied().enumerate().map(|(i, s)| (s, i)).collect();
        // Every segment of a session under one number, also when its first rows have left the log.
        let bound = o.map_or(f64::INFINITY, |o| self.bound(o));
        let whole_index: HashMap<u64, usize> = sess.iter().copied().enumerate().map(|(i, s)| (session_of(s), i)).collect();
        self.rows.iter().filter_map(|r| {
            let y = yv(r);
            if y.is_nan() { return None; }
            let tc = if r.tc.is_finite() { r.tc.clamp(-25.0, 25.0) } else { 0.0 };
            let budget = if r.budget.is_finite(){r.budget.clamp(-2.0,2.0)}else{0.0};
            let w = r.w * factor.get(&r.sess).copied().unwrap_or(1.0);
            let lim = if (y.abs() - bound).abs() < 1e-9 { y } else { 0.0 };
            Some(Obs { x: self.space.parse(&r.cfg, true)?, sess: *session_index.get(&r.sess)?, whole: *whole_index.get(&session_of(r.sess))?, pos: r.pos, t: r.t, w, y, tc, budget, lim })
        }).collect()
    }
    /// One objective on its own (rows that did not measure it are left out).
    pub fn fit_obj(&self, o: usize, init: Option<Hyper>, passes: usize) -> Option<Arc<Fit>> {
        fit(self.space.clone(), &self.obs(Some(o)), init, passes).map(Arc::new)
    }
    /// Utility model for objective weights (latency, throughput, power, footprint).
    pub fn fit(&self, wts: [f64; 4]) -> Option<Model> {
        let fits: [Option<Arc<Fit>>; 4] = std::array::from_fn(|o| if wts[o] != 0.0 { self.fit_obj(o, None, 2) } else { None });
        Model::new(self.space.clone(), fits, wts)
    }
}

/// Heredity weights from the per-objective screening fits (see `PhaseSet::build_screened`). None when
/// no objective could be fitted.
fn heredity_of(sfits: &[Option<Fit>; 4], common: &Space, nf: usize) -> Option<Vec<f64>> {
    let mut c = vec![0.0f64; nf];
    let mut any = false;
    for m in sfits.iter().flatten() {
        let s2 = m.sigma().powi(2).max(1e-12);
        for (x, st) in c.iter_mut().zip(m.main_strength(common)) { *x = x.max(st / s2); }
        any = true;
    }
    if !any { return None; }
    let mean = c.iter().sum::<f64>() / nf.max(1) as f64;
    Some(c.iter().map(|x| if mean > 1e-12 { (0.2 + 0.8 * x / mean).sqrt().clamp(0.35, 2.5) } else { 1.0 }).collect())
}

/// Experimental caps (default remains 1100). Kept fit hashes include the cap.
/// Selecting a cap smaller than 1100 is opt-in until cross-session coverage and
/// interaction recovery have been checked on the user's own calibration history.
fn fit_row_cap() -> usize {
    std::env::var("CENTURION_FIT_ROW_CAP").ok().and_then(|s| s.parse::<usize>().ok())
        .filter(|n| matches!(n, 256 | 512 | 768 | 1100)).unwrap_or(MAX_FIT_ROWS)
}

fn take_fit_row(i: usize, picked: &mut Vec<usize>, marks: &mut [bool], cap: usize) {
    if picked.len() < cap && !marks[i] { marks[i] = true; picked.push(i); }
}

/// Preserve each session's reference/configuration evidence and rare knob doses
/// before using the remaining capacity for the most reliable, recent measurements.
fn trim_fit_rows(rows: &mut Vec<Row>) {
    let cap = fit_row_cap();
    if rows.len() <= cap { return; }
    rows.sort_by(|a, b| b.w.total_cmp(&a.w).then(b.t.total_cmp(&a.t)));
    if cap == MAX_FIT_ROWS && !feature_flag("CENTURION_FIT_CORESET") {
        // Preserve the known-good highest-weight selection by default.
        rows.truncate(cap);
        return;
    }
    let mut picked = Vec::with_capacity(cap);
    let mut marks = vec![false; rows.len()];
    let mut sessions = HashSet::new();
    for (i, r) in rows.iter().enumerate() {
        if sessions.insert((r.sess, r.cfg.iter().all(|(k, _)| is_ctx(k)))) {
            take_fit_row(i, &mut picked, &mut marks, cap);
        }
    }
    let mut doses = HashSet::new();
    for (i, r) in rows.iter().enumerate() {
        if picked.len() == cap { break; }
        let novel = r.cfg.iter().any(|kv| !doses.contains(kv));
        if novel { take_fit_row(i, &mut picked, &mut marks, cap); }
        if marks[i] { for kv in &r.cfg { doses.insert(kv.clone()); } }
    }
    for i in 0..rows.len() { if picked.len() == cap { break; } take_fit_row(i, &mut picked, &mut marks, cap); }
    let before = std::mem::take(rows);
    *rows = before.into_iter().enumerate().filter_map(|(i, r)| marks[i].then_some(r)).collect();
}

/// Fingerprint of a model input (factors, rows, starting hyperparameters): two builds with the same
/// fingerprint are the same build. Exact bit patterns, so nothing that changes the fit is lost.
/// The model's own version and constants are part of it (`model_stamp`): a fit kept by another
/// version of the model code is never read back.
pub fn input_hash(factors: &[Factor], rows: &[Row], inits: &[Option<Hyper>]) -> u64 { input_hash_at(&model_stamp(), factors, rows, inits) }

/// What a fit depends on besides its input: the model code's version and its fixed constants.
fn model_stamp() -> Vec<u8> {
    let mut v: Vec<u8> = MODEL_VERSION.to_le_bytes().to_vec();
    for x in [DRIFT_SD, OU_TAU, TEMP_SD, BUDGET_SD, RISK_Z, NOISE_NU, MAIN_NU, EM_ROUNDS as f64, EM_ROUNDS_FIRST as f64, EM_ROUNDS_SCREEN as f64, EM_TOL, CUT, CUT_SOFT, CUT_IDLE] { v.extend_from_slice(&x.to_bits().to_le_bytes()); }
    v.extend_from_slice(&(fit_row_cap() as u32).to_le_bytes());
    v.push(feature_flag("CENTURION_GP_COARSE") as u8);
    // A rollback must not silently reuse a fit built in the alternate path.
    v.push(feature_flag("CENTURION_GP_SHARED_KERNEL") as u8);
    v.push(feature_flag("CENTURION_FIT_CORESET") as u8);
    v
}

fn input_hash_at(stamp: &[u8], factors: &[Factor], rows: &[Row], inits: &[Option<Hyper>]) -> u64 {
    let mut b: Vec<u8> = Vec::with_capacity(64 * rows.len() + 64);
    let mut put = |x: &[u8]| { b.extend_from_slice(&(x.len() as u32).to_le_bytes()); b.extend_from_slice(x); };
    put(&[MAX_FIT_ROWS as u8, (MAX_FIT_ROWS >> 8) as u8, NC as u8]);
    put(stamp);
    for f in factors { put(f.key.as_bytes()); put(f.reference.as_bytes()); for v in &f.values { put(v.as_bytes()); } put(b"|"); }
    for r in rows {
        for (k, v) in &r.cfg { put(k.as_bytes()); put(v.as_bytes()); }
        let mut n: Vec<u8> = Vec::with_capacity(72);
        for x in r.y.iter().chain([r.w, r.pos, r.t, r.tc, r.budget].iter()) { n.extend_from_slice(&x.to_bits().to_le_bytes()); }
        n.extend_from_slice(&r.sess.to_le_bytes());
        put(&n);
    }
    for h in inits {
        match h { Some(h) => { let v: Vec<u8> = h.to_vec().iter().flat_map(|x| x.to_bits().to_le_bytes()).collect(); put(&v); } None => put(b"-") }
    }
    fnv(&b)
}

/// Per session: the weight factor from its reference runs' scatter (see `PhaseSet::obs`).
/// `refs` = (session, value) of reference runs; sessions with fewer than 4 get no factor (1).
pub fn session_noise_factors(refs: impl Iterator<Item = (u64, f64)>) -> HashMap<u64, f64> {
    let mut by: HashMap<u64, Vec<f64>> = HashMap::new();
    for (s, y) in refs { if y.is_finite() { by.entry(s).or_default().push(y); } }
    let robust_sd = |v: &[f64]| -> f64 {
        let mut a = v.to_vec();
        a.sort_by(|x, y| x.total_cmp(y));
        let med = a[a.len() / 2];
        let mut d: Vec<f64> = a.iter().map(|x| (x - med).abs()).collect();
        d.sort_by(|x, y| x.total_cmp(y));
        1.4826 * d[d.len() / 2]
    };
    let sds: Vec<(u64, f64, usize)> = by.iter().filter(|(_, v)| v.len() >= 4).map(|(s, v)| (*s, robust_sd(v), v.len())).collect();
    if sds.len() < 2 { return HashMap::new(); }
    let mut pool: Vec<f64> = sds.iter().map(|x| x.1).collect();
    pool.sort_by(|a, b| a.total_cmp(b));
    let typical = pool[pool.len() / 2];
    if typical <= 1e-9 { return HashMap::new(); }
    // A scatter read from a handful of reference runs is itself noisy (the MAD of 6 values easily
    // differs 2x by chance): the session's variance is shrunk towards the typical one with the
    // degrees of freedom the MAD really carries (~37 % efficiency) against a prior worth 8. Only a
    // session whose references credibly scatter more is weighed down.
    const PRIOR_DF: f64 = 8.0;
    sds.into_iter().map(|(s, sd, n)| {
        let df = 0.37 * (n as f64 - 1.0);
        let var = (df * sd * sd + PRIOR_DF * typical * typical) / (df + PRIOR_DF);
        (s, (typical * typical / var).clamp(0.2, 1.0))
    }).collect()
}

/// Weighted sum of per-objective fits (independent outputs): mean = sum w_o mu_o, var = sum w_o^2 var_o.
#[derive(Clone, Debug)]
pub struct Model { pub space: Arc<Space>, pub fits: [Option<Arc<Fit>>; 4], pub wts: [f64; 4] }

/// A measured interaction: the knobs (with values), the contrast's posterior (utility units),
/// the stand-alone effects of its knobs and the contrast per objective.
#[derive(Clone, Debug)]
pub struct Interaction { pub knobs: Cfg, pub mean: f64, pub sd: f64, pub alone: Vec<f64>, pub per_obj: [Option<f64>; 4] }

impl Interaction {
    /// Plain-language class of a pair: synergy, overlap (both help, less together) or conflict.
    pub fn kind(&self) -> &'static str {
        let best_alone = self.alone.iter().cloned().fold(f64::MIN, f64::max);
        let together: f64 = self.alone.iter().sum::<f64>() + self.mean;
        // Conflict only when together is credibly worse than the better knob alone.
        if self.mean > 0.0 { "synergy" } else if self.alone.iter().all(|a| *a > 0.0) && together >= best_alone - 2.0 * self.sd { "overlap" } else { "conflict" }
    }
    pub fn label(&self) -> String { self.knobs.iter().map(|(k, v)| format!("{k}={v}")).collect::<Vec<_>>().join(" + ") }
}

impl Model {
    pub fn new(space: Arc<Space>, fits: [Option<Arc<Fit>>; 4], wts: [f64; 4]) -> Option<Model> {
        (0..4).any(|o| wts[o] != 0.0 && fits[o].is_some()).then_some(Model { space, fits, wts })
    }
    fn parts(&self) -> impl Iterator<Item = (usize, f64, &Fit)> + '_ {
        (0..4).filter_map(move |o| Some((o, self.wts[o], self.fits[o].as_deref()?))).filter(|(_, w, _)| *w != 0.0)
    }
    pub fn mean(&self, f: &Func) -> f64 { self.parts().map(|(_, w, m)| w * m.mean(f)).sum() }
    pub fn var(&self, f: &Func) -> f64 { self.parts().map(|(_, w, m)| w * w * m.var(f)).sum() }
    /// Mean, variance and the per-objective projections (for acquisition).
    pub fn post(&self, f: &Func) -> (f64, f64, Vec<(usize, Vec<f64>)>) {
        let (mut mu, mut var, mut pr) = (0.0, 0.0, Vec::new());
        for (o, w, m) in self.parts() {
            let p = m.proj(f);
            mu += w * m.mean(f);
            var += w * w * (m.prior(f, f) - p.iter().map(|v| v * v).sum::<f64>()).max(0.0) * m.var_scale;
            pr.push((o, p));
        }
        (mu, var, pr)
    }
    fn avg(&self, g: impl Fn(&Fit) -> f64) -> f64 {
        let (mut s, mut ws) = (0.0, 0.0);
        for (_, w, m) in self.parts() { s += w.abs() * g(m); ws += w.abs(); }
        if ws > 0.0 { s / ws } else { f64::NAN }
    }
    /// Leave-one-out R² and 90 % interval coverage, averaged over the objectives by weight.
    pub fn r2(&self) -> f64 { self.avg(|m| m.loo_r2) }
    pub fn cover90(&self) -> f64 { self.avg(|m| m.cover90) }
    /// Leave-one-session-out R² and coverage (NaN with one session).
    pub fn loso_r2(&self) -> f64 { self.avg(|m| m.loso_r2) }
    pub fn loso_cover(&self) -> f64 { self.avg(|m| m.loso_cover) }
    /// Run-to-run noise of the utility.
    pub fn noise(&self) -> f64 { self.parts().map(|(_, w, m)| (w * m.sigma()).powi(2)).sum::<f64>().sqrt() }
    pub fn nobs(&self) -> usize { self.parts().map(|(_, _, m)| m.nobs).max().unwrap_or(0) }
    /// Conservative local equivalence for experiment screening only. The
    /// caller supplies two configurations in the actual measurement context.
    /// A missing objective, unmeasured level or unreliable fit cannot justify
    /// dropping an experiment. No goal weighting or cancellation across
    /// objectives, and no change to the optimizer's decision risk.
    pub fn local_sensitivity_negligible(&self, a: &Cfg, b: &Cfg, margin: f64) -> bool {
        let exact = |cfg: &Cfg| cfg.iter().all(|(k, v)| self.space.fidx(k).is_some_and(|i| {
            let f = &self.space.factors[i];
            &f.reference == v || f.values.contains(v)
        }));
        if !exact(a) || !exact(b) { return false; }
        let (Some(a), Some(b)) = (self.space.func(a, true), self.space.func(b, true)) else { return false };
        let contrast = sub(&a, &b);
        self.fits.iter().all(|f| {
            let Some(f) = f else { return false };
            if f.nobs < 16 || !f.loso_cover.is_finite() || f.loso_cover < 0.8 { return false; }
            local_sensitivity_bound(f.mean(&contrast), f.var(&contrast), f.prior(&contrast, &contrast) * f.var_scale, margin)
        })
    }

    /// Interaction strength per knob pair (by key), weighted like the utility.
    pub fn pair_strength(&self) -> HashMap<(String, String), f64> {
        let mut out: HashMap<(String, String), f64> = HashMap::new();
        for (_, w, m) in self.parts() {
            for ((a, b), s) in m.pair_strength() {
                let (ka, kb) = (self.space.factors[a as usize].key.clone(), self.space.factors[b as usize].key.clone());
                *out.entry((ka.clone(), kb.clone())).or_insert(0.0) += w.abs() * s;
                *out.entry((kb, ka)).or_insert(0.0) += w.abs() * s;
            }
        }
        out
    }
    /// 2^k interaction contrast of `knobs` (empty context): sum over subsets T of (-1)^(k-|T|) f(T).
    fn contrast(&self, knobs: &[(String, String)]) -> Option<Func> {
        let k = knobs.len();
        let mut f = Func::default();
        for mask in 0..(1usize << k) {
            let sub: Cfg = (0..k).filter(|i| mask & (1 << i) != 0).map(|i| knobs[i].clone()).collect();
            let sign = if (k - sub.len()) % 2 == 0 { 1.0 } else { -1.0 };
            f.0.push((self.space.parse(&sub, true)?, sign));
        }
        Some(f)
    }
    /// The strongest credible interactions of `order` (2 or 3) knobs: ranked by the lower bound
    /// of their magnitude (|mean| - sd), then by |mean| / sd.
    pub fn interactions(&self, order: usize, k: usize) -> Vec<Interaction> {
        let nf = self.space.factors.len();
        let vals = |f: usize| -> Vec<String> { self.space.factors[f].values.clone() };
        let mut cand: Vec<(f64, Cfg)> = Vec::new();
        let push = |cfg: Cfg, cand: &mut Vec<(f64, Cfg)>| {
            if let Some(f) = self.contrast(&cfg) { let m = self.mean(&f); if m.abs() > 1e-5 { cand.push((m.abs(), cfg)); } }
        };
        if order == 2 {
            let mut strength: HashMap<(u16, u16), f64> = HashMap::new();
            for (_, w, m) in self.parts() { for (p, s) in m.pair_strength() { *strength.entry(p).or_insert(0.0) += w.abs() * s; } }
            let mut pairs: Vec<((u16, u16), f64)> = strength.into_iter().collect();
            pairs.sort_by(|a, b| b.1.total_cmp(&a.1));
            for ((a, b), _) in pairs.into_iter().take(400) {
                let (a, b) = (a as usize, b as usize);
                if a >= nf || b >= nf { continue; }
                for va in vals(a) { for vb in vals(b) {
                    push(vec![(self.space.factors[a].key.clone(), va.clone()), (self.space.factors[b].key.clone(), vb)], &mut cand);
                } }
            }
        } else {
            let mut strength: HashMap<(u16, u16, u16), f64> = HashMap::new();
            for (_, w, m) in self.parts() { for (t, s) in m.triple_strength() { *strength.entry(t).or_insert(0.0) += w.abs() * s; } }
            let mut tris: Vec<((u16, u16, u16), f64)> = strength.into_iter().collect();
            tris.sort_by(|a, b| b.1.total_cmp(&a.1));
            for ((a, b, c), _) in tris.into_iter().take(150) {
                let (a, b, c) = (a as usize, b as usize, c as usize);
                for va in vals(a) { for vb in vals(b) { for vc in vals(c) {
                    push(vec![(self.space.factors[a].key.clone(), va.clone()), (self.space.factors[b].key.clone(), vb.clone()),
                              (self.space.factors[c].key.clone(), vc)], &mut cand);
                } } }
            }
        }
        cand.sort_by(|a, b| b.0.total_cmp(&a.0));
        let mut seen: HashSet<Vec<String>> = HashSet::new();
        let mut out: Vec<Interaction> = Vec::new();
        for (_, cfg) in cand.into_iter() {
            if out.len() >= k * 4 { break; }
            // One value combination per knob set: the strongest.
            let ks: Vec<String> = cfg.iter().map(|(k, _)| k.clone()).collect();
            if !seen.insert(ks) { continue; }
            let Some(f) = self.contrast(&cfg) else { continue };
            let (mean, var) = (self.mean(&f), self.var(&f));
            let alone = cfg.iter().map(|kv| self.space.func(std::slice::from_ref(kv), true).map_or(0.0, |g| self.mean(&g))).collect();
            let per_obj = std::array::from_fn(|o| self.fits[o].as_ref().map(|m| m.mean(&f)));
            out.push(Interaction { knobs: cfg, mean, sd: var.sqrt(), alone, per_obj });
        }
        out.sort_by(|a, b| (b.mean.abs() - b.sd).max(0.0).total_cmp(&(a.mean.abs() - a.sd).max(0.0))
            .then((b.mean.abs() / b.sd.max(1e-9)).total_cmp(&(a.mean.abs() / a.sd.max(1e-9)))));
        out.truncate(k);
        out
    }
    /// Pair terms with the largest posterior |mean| / sd: (label, mean, sd).
    pub fn top_pairs(&self, k: usize) -> Vec<(String, f64, f64)> {
        self.interactions(2, k).into_iter().map(|i| (i.label(), i.mean, i.sd)).collect()
    }
}

/// Idle and load models blended by the goal's load share (a knob only one of them models
/// keeps its full weight there), plus the IO and the devices model, whose knobs no other phase
/// models: their objective weights already carry the goal's relevance, so they simply add.
///
/// `ctxs`: the measurement context the decision is for, as a weighted mixture (weights sum to 1).
/// A context is a set of pseudo-knobs (`ctx.*`: power profile, firmware limits, heat-soaked or
/// cool start) that the calibration recorded with every run; a configuration's effect is read
/// *in* that context: sum_c w_c (f(cfg + c) - f(c)). Empty = the reference context (as before).
pub struct Joint { pub idle: Option<Model>, pub load: Option<Model>, pub io: Option<Model>, pub dev: Option<Model>, pub share: f64,
                   pub ctxs: Vec<(f64, Cfg)> }

/// A tightly bounded contrast with at least half its prior variance resolved.
/// Correct for shrinkage before testing the absolute effect envelope; this
/// is a screening heuristic, not a simultaneous confidence interval.
fn local_sensitivity_bound(mean: f64, post: f64, prior: f64, margin: f64) -> bool {
    if !mean.is_finite() || !post.is_finite() || !prior.is_finite() || !margin.is_finite()
        || post <= 0.0 || prior <= 0.0 || margin <= 0.0 { return false; }
    let info = 1.0 - post / prior;
    info >= 0.5 && mean.abs() / info + 3.0 * (post / info).sqrt() < margin
}

/// A measurement-context pseudo-knob (never a decision).
pub fn is_ctx(key: &str) -> bool { key.starts_with("ctx.") }

/// A contrast may have no fitted objective, or a fit with too little information for a verdict.
pub(crate) enum SeenContrast {
    Unmodelled,
    Insufficient,
    Score(f64),
}

/// Under a fixed Gaussian fit, the sampling variance of the posterior mean
/// conditional on the true contrast being zero is V * (1 - V/P),
/// where P is the contrast prior variance and V its posterior variance.
fn seen_contrast(mean: f64, prior: f64, posterior: f64) -> SeenContrast {
    if prior == 0.0 && posterior == 0.0 && mean == 0.0 { return SeenContrast::Unmodelled; }
    if !mean.is_finite() || !prior.is_finite() || !posterior.is_finite()
        || prior <= 0.0 || posterior <= 0.0 {
        return SeenContrast::Insufficient;
    }
    let information = 1.0 - posterior / prior;
    // Require at least a quarter of the prior contrast variance to be resolved.
    // This also caps the correction to the posterior z at 2x.
    if information < 0.25 { return SeenContrast::Insufficient; }
    let score = mean.abs() / (posterior * information).sqrt();
    if score.is_finite() { SeenContrast::Score(score) } else { SeenContrast::Insufficient }
}

impl Joint {
    pub fn new(idle: Option<Model>, load: Option<Model>, io: Option<Model>, share: f64) -> Joint {
        Joint { idle, load, io, dev: None, share, ctxs: Vec::new() }
    }
    pub fn model(&self, which: usize) -> Option<&Model> {
        match which { 0 => self.idle.as_ref(), 1 => self.load.as_ref(), 2 => self.io.as_ref(), _ => self.dev.as_ref() }
    }
    pub fn single_phase(&self) -> Option<usize> {
        let have: Vec<usize> = (0..4).filter(|w| self.model(*w).is_some()).collect();
        (have.len() == 1).then(|| have[0])
    }
    fn models(&self) -> impl Iterator<Item = &Model> + '_ { [&self.idle, &self.load, &self.io, &self.dev].into_iter().filter_map(|m| m.as_ref()) }
    /// Decision knobs (context pseudo-knobs are not decisions).
    pub fn keys(&self) -> Vec<String> {
        let mut k: Vec<String> = self.models().flat_map(|m| m.space.factors.iter().map(|f| f.key.clone())).filter(|k| !is_ctx(k)).collect();
        k.sort(); k.dedup();
        k
    }
    pub fn values(&self, key: &str) -> Vec<String> {
        let mut v: Vec<String> = self.models().filter_map(|m| m.space.fidx(key).map(|i| m.space.factors[i].values.clone())).flatten().collect();
        v.sort(); v.dedup();
        v
    }
    /// Whether `value` was measured and every model of `key` can place it (a model that cannot would
    /// silently read it as its reference).
    pub fn holds(&self, key: &str, value: &str) -> bool {
        self.values(key).iter().any(|v| v == value)
            && self.models().all(|m| m.space.fidx(key).map_or(true, |f| m.space.level(f, value).is_some()))
    }
    /// Values of a context pseudo-knob some model knows (for reports).
    pub fn ctx_values(&self, key: &str) -> Vec<String> { self.values(key) }
    /// The configuration as a functional of one phase's model, without context: terms made only of
    /// knobs both idle and load model count with the phase's blend share, all others in full.
    fn feats_raw<K: AsRef<str>, V: AsRef<str>>(&self, cfg: &[(K, V)], which: usize) -> Func {
        let Some(m) = self.model(which) else { return Func::default() };
        let Some(p) = m.space.parse_kv(cfg, false) else { return Func::default() };
        if which >= 2 { return Func::of(p); }
        let Some(other) = self.model(1 - which) else { return Func::of(p) };
        let f = if which == 1 { self.share } else { 1.0 - self.share };
        let shared = p.keep(|i| other.space.has(&m.space.factors[i as usize].key));
        if shared.is_empty() || (f - 1.0).abs() < 1e-12 { return Func::of(p); }
        Func(vec![(p, 1.0), (shared, f - 1.0)])
    }
    /// The configuration's effect in this joint's context mixture, as a functional of one phase's model.
    pub fn feats(&self, cfg: &[(String, String)], which: usize) -> Func { self.feats_in(cfg, which, None) }
    /// `feats` with the contexts' own functionals (`ctx_bases`) already worked out.
    fn feats_in<K: AsRef<str>, V: AsRef<str>>(&self, cfg: &[(K, V)], which: usize, bases: Option<&[Func]>) -> Func {
        if self.ctxs.is_empty() { return self.feats_raw(cfg, which); }
        let mut out = Func::default();
        let mut with: Vec<(&str, &str)> = Vec::new();
        for (i, (w, c)) in self.ctxs.iter().enumerate() {
            if *w == 0.0 { continue; }
            with.clear();
            with.extend(cfg.iter().map(|(k, v)| (k.as_ref(), v.as_ref())).filter(|(k, _)| !is_ctx(k)));
            with.extend(c.iter().map(|(k, v)| (k.as_str(), v.as_str())));
            for (p, k) in self.feats_raw(&with, which).0 { if !p.is_empty() { out.0.push((p, w * k)); } }
            match bases {
                Some(b) => for (p, k) in &b[i].0 { if !p.is_empty() { out.0.push((p.clone(), -w * k)); } },
                None => for (p, k) in self.feats_raw(c, which).0 { if !p.is_empty() { out.0.push((p, -w * k)); } },
            }
        }
        out
    }
    /// Per phase, the functional of each context on its own (the part of `feats` no configuration changes).
    fn ctx_bases(&self) -> [Vec<Func>; 4] {
        std::array::from_fn(|w| if self.model(w).is_none() { Vec::new() } else { self.ctxs.iter().map(|(_, c)| self.feats_raw(c, w)).collect() })
    }
    pub fn mean(&self, cfg: &[(String, String)]) -> f64 { self.mean_in(cfg, None) }
    fn mean_in<K: AsRef<str>, V: AsRef<str>>(&self, cfg: &[(K, V)], bases: Option<&[Vec<Func>; 4]>) -> f64 {
        (0..4).filter_map(|w| self.model(w).map(|m| m.mean(&self.feats_in(cfg, w, bases.map(|b| b[w].as_slice()))))).sum()
    }
    pub fn eval(&self, cfg: &[(String, String)]) -> (f64, f64) { self.eval_in(cfg, None) }
    fn eval_in<K: AsRef<str>, V: AsRef<str>>(&self, cfg: &[(K, V)], bases: Option<&[Vec<Func>; 4]>) -> (f64, f64) {
        let (mut mu, mut var) = (0.0, 0.0);
        for w in 0..4 { if let Some(m) = self.model(w) { let f = self.feats_in(cfg, w, bases.map(|b| b[w].as_slice())); mu += m.mean(&f); var += m.var(&f); } }
        (mu, var)
    }
    /// Effect of `a` minus effect of `b`: (mean, variance) of the difference.
    pub fn eval_diff(&self, a: &[(String, String)], b: &[(String, String)]) -> (f64, f64) {
        let (mut mu, mut var) = (0.0, 0.0);
        for w in 0..4 { if let Some(m) = self.model(w) { let f = sub(&self.feats(a, w), &self.feats(b, w)); mu += m.mean(&f); var += m.var(&f); } }
        (mu, var)
    }
    /// The utility of `a` over `b` as the runs alone tell it: (mean, sd) with the prior's pull taken out of
    /// every objective (mean / information, variance / information; see `seen_contrast`). A tight prior makes
    /// an unmeasured knob look like one without effect, this does not. None where an objective that counts
    /// learned next to nothing about it.
    pub fn eval_diff_data(&self, a: &[(String, String)], b: &[(String, String)]) -> Option<(f64, f64)> {
        let (mut mu, mut var, mut any) = (0.0, 0.0, false);
        for w in 0..4 {
            let Some(m) = self.model(w) else { continue };
            let f = sub(&self.feats(a, w), &self.feats(b, w));
            for (_, wt, fit) in m.parts() {
                let (post, prior) = (fit.var(&f), fit.prior(&f, &f) * fit.var_scale);
                let info = 1.0 - post / prior;
                if !(post > 0.0 && info >= DATA_INFO_MIN) { return None; }
                mu += wt * fit.mean(&f) / info;
                var += wt * wt * post / info;
                any = true;
            }
        }
        (any && mu.is_finite() && var.is_finite()).then(|| (mu, var.sqrt()))
    }
    /// `eval_diff` on one objective alone (its own scale, no goal weight), over the phases whose model
    /// weighs that objective for this goal. None = no such model measured it.
    pub fn eval_diff_obj(&self, a: &[(String, String)], b: &[(String, String)], o: usize) -> Option<(f64, f64)> {
        let (mut mu, mut var, mut any) = (0.0, 0.0, false);
        for w in 0..4 {
            let Some(m) = self.model(w) else { continue };
            if m.wts[o] == 0.0 { continue; }
            let Some(fit) = m.fits[o].as_deref() else { continue };
            let f = sub(&self.feats(a, w), &self.feats(b, w));
            mu += fit.mean(&f);
            var += fit.var(&f);
            any = true;
        }
        any.then_some((mu, var))
    }

    /// Evidence for one target-context contrast on one objective. Build the
    /// functional first so correlated terms within a phase are evaluated together.
    /// Aggregate the phase variances using the same independent-phase model as
    /// predictions before correcting for shrinkage of the combined contrast.
    pub(crate) fn seen_contrast(&self, alternative: &(String, String), objective: usize) -> SeenContrast {
        let (mut mean, mut prior, mut posterior) = (0.0, 0.0, 0.0);
        for phase in 0..4 {
            let Some(model) = self.model(phase) else { continue };
            if model.wts[objective] <= 0.0 { continue; }
            let Some(fit) = model.fits[objective].as_deref() else { continue };
            let Some(index) = model.space.fidx(&alternative.0) else { continue };
            if !model.space.factors[index].values.contains(&alternative.1) { continue; }
            // feats is already relative to the reference in each target context.
            let f = self.feats(std::slice::from_ref(alternative), phase);
            mean += fit.mean(&f);
            prior += fit.prior(&f, &f) * fit.var_scale;
            posterior += fit.var(&f);
        }
        seen_contrast(mean, prior, posterior)
    }

    /// Evidence-only contrast with bounded correction for shrinkage. Under the
    /// Gaussian model posterior precision = prior precision + data precision.
    /// For a scalar contrast the likelihood estimate is mu/information, with
    /// variance V/information, where information = 1 - V_raw/V_prior.
    /// Keep calibration of the variance and limit the correction to at most 2x
    /// in variance/mean (no unbounded extrapolation with weak observations).
    /// Predictions, risk checks and the normal posterior remain unchanged.
    pub fn eval_seen_obj(&self, a: &[(String,String)], b: &[(String,String)], o:usize)->Option<(f64,f64)>{
        let (mut mu,mut var,mut any)=(0.0,0.0,false);
        for w in 0..4 {
            let Some(m)=self.model(w) else{continue;};
            if m.wts[o]==0.0{continue;}
            let Some(fit)=m.fits[o].as_deref() else{continue;};
            let f=sub(&self.feats(a,w),&self.feats(b,w));
            let post=fit.var(&f);
            let prior=fit.prior(&f,&f)*fit.var_scale;
            let info=if prior.is_finite() && prior>0.0 && post.is_finite() && post>=0.0 {
                (1.0-post/prior).clamp(0.5,1.0)
            }else{1.0};
            mu+=fit.mean(&f)/info;
            var+=post/info;
            any=true;
        }
        any.then_some((mu,var))
    }
    fn pair_strength(&self) -> HashMap<(String, String), f64> {
        let mut out = HashMap::new();
        for w in 0..4 { if let Some(m) = self.model(w) { for (k, s) in m.pair_strength() { *out.entry(k).or_insert(0.0) += s; } } }
        out
    }
}

// ── decisions ────────────────────────────────────────────────────────────────

/// Every pair of `set` is in `cfg`.
fn contains_all<K: AsRef<str>, V: AsRef<str>>(cfg: &[(K, V)], set: &[(String, String)]) -> bool {
    set.iter().all(|(k, v)| cfg.iter().any(|(a, b)| a.as_ref() == k && b.as_ref() == v))
}

/// One decision problem: free knobs with candidate values (index 0 = reference)
/// and their cost, a fixed context, and configurations known to be unsafe.
pub struct Problem<'a> {
    pub joint: &'a Joint,
    pub keys: Vec<String>,
    pub cands: Vec<Vec<(String, f64)>>,
    pub fixed: Cfg,
    pub kappa: f64,
    /// Every change must pay this much on its own: counted as a cost in the search.
    pub margin: f64,
    pub bad: Vec<Cfg>,
    /// Largest number of changes in a random candidate experiment (the design's crowd size).
    pub crowd: usize,
    /// The context a candidate experiment would really be measured in (the session's context
    /// pseudo-knobs, cool start). A run observes f(cfg + context), not the context-mixture contrast
    /// the decisions are read in (see `acquisition`).
    pub obs_ctx: Cfg,
    /// Soft-unsafe configurations (the memory brake stopped the load ballast twice while they ran):
    /// allowed, but a configuration that contains one pays `soft_cost` (<= 0) once.
    pub soft: Vec<Cfg>,
    pub soft_cost: f64,
    /// Knobs whose index 0 is another measured value than the model's reference (the machine boots
    /// with it): index 0 is then named in every configuration. Set by `anchor`.
    anchored: Vec<bool>,
    pairs: Vec<(usize, usize)>,
    /// `joint.ctx_bases()`, fixed for the problem's lifetime.
    ctx_bases: [Vec<Func>; 4],
}

/// A contrast whose sign/size is still in doubt: a decision (knob `i`: level `alt` vs the
/// selection) or, with `pair`, an interaction of knobs i and j at levels (alt, pair.1).
pub struct Target { pub i: usize, pub alt: usize, pub pair: Option<(usize, usize)>, pub mean: f64, pub sd: f64, pub pwrong: f64,
                    /// The margin the decision (or the interaction's size) is judged against.
                    pub margin: f64,
                    func: Func, proj: Vec<(usize, Vec<f64>)> }

impl Target {
    /// Probability that the call on this contrast is wrong at posterior (mean, sd): a decision is
    /// "worth changing" when mean > margin, an interaction "matters" when |mean| > margin.
    pub fn pwrong_at(&self, mean: f64, sd: f64) -> f64 {
        let d = if self.pair.is_some() { mean.abs() - self.margin } else { mean - self.margin };
        norm_cdf(-d.abs() / sd.max(1e-9))
    }
    /// Expected probability of a wrong call once the posterior variance is `var1` (from `t.sd²`): the
    /// mean moves too, by N(0, sd² - var1) before the run (preposterior), so a contrast sitting right on
    /// its margin gains as much as it can from the run instead of nothing.
    pub fn pwrong_after(&self, var1: f64) -> f64 {
        let var0 = self.sd * self.sd;
        let var1 = var1.clamp(1e-14, var0.max(1e-14));
        let move_sd = (var0 - var1).max(0.0).sqrt();
        if move_sd <= 1e-12 { return self.pwrong_at(self.mean, var1.sqrt()); }
        // Expectation over the move on a fixed grid of +-4 sd (normal weights, normalised).
        let (mut acc, mut ws) = (0.0, 0.0);
        for k in -16..=16 {
            let z = k as f64 * 0.25;
            let w = (-0.5 * z * z).exp();
            acc += w * self.pwrong_at(self.mean + move_sd * z, var1.sqrt());
            ws += w;
        }
        acc / ws
    }
}

/// What an experiment is worth: the expected drop in the chance of a wrong call, or the expected gain of
/// deciding after the run instead of now (the knowledge gradient: a doubt between two equals is worth little).
#[derive(Clone, Copy, Debug, PartialEq)]
pub enum Worth { Calls, Gain }

/// E[max(X, 0)] - max(E[X], 0) for X ~ N(d, s²): what learning X before choosing between X and 0 is worth.
pub fn gain_of_knowing(d: f64, s: f64) -> f64 {
    if !d.is_finite() || !s.is_finite() || s <= 1e-12 { return 0.0; }
    let z = d.abs() / s;
    (s * ((-0.5 * z * z).exp() / std::f64::consts::TAU.sqrt() - z * norm_cdf(-z))).max(0.0)
}

impl Target {
    /// Distance of the posterior mean from the point where the call flips.
    fn distance(&self) -> f64 { if self.pair.is_some() { self.mean.abs() - self.margin } else { self.mean - self.margin } }
    /// The utility a wrong call on this contrast is expected to cost now: what perfect knowledge would save.
    pub fn regret(&self) -> f64 { gain_of_knowing(self.distance(), self.sd) }
    /// Worth of runs that take `red` off the posterior variance. An interaction counts half, as in `analyse`'s risk.
    pub fn worth(&self, red: f64, how: Worth) -> f64 {
        let red = red.clamp(0.0, self.sd * self.sd);
        match how {
            Worth::Calls => (self.pwrong - self.pwrong_after(self.sd * self.sd - red)).max(0.0),
            Worth::Gain => gain_of_knowing(self.distance(), red.sqrt()) * if self.pair.is_some() { 0.5 } else { 1.0 },
        }
    }
}

/// The next `want` runs out of `pool`, chosen one after the other by worth per `cost`. What a chosen run
/// teaches is taken off before the next one is judged. A Gaussian posterior's variance does not depend on
/// the outcome, so the batch is planned as if every earlier run of it had been made already. The problems
/// are goals over the same single-phase fits. Returns indices into `pool`.
pub fn plan_batch(problems: &[(&Problem, &[Target])], pool: &[Cfg], cost: &[f64], want: usize, how: Worth) -> Vec<usize> {
    struct Obj { o: usize, s2: f64, scale: f64, fit: Arc<Fit>, p: Vec<Vec<f64>>, v: Vec<f64>, learned: Vec<Vec<f64>> }
    struct Goal<'a> { t: &'a Target, red: f64, parts: Vec<(usize, f64, Vec<f64>)> }
    let Some((first, model)) = problems.first().and_then(|(p, _)| Some((*p, p.joint.model(p.joint.single_phase()?)?))) else { return Vec::new() };
    let Some(which) = first.joint.single_phase() else { return Vec::new() };
    let funcs: Vec<Func> = pool.iter().map(|c| {
        let mut with: Cfg = c.clone();
        for kv in &first.obs_ctx { if !with.iter().any(|(k, _)| *k == kv.0) { with.push(kv.clone()); } }
        first.joint.feats_raw(&with, which)
    }).collect();
    let dot = |a: &[f64], b: &[f64]| a.iter().zip(b).map(|(x, y)| x * y).sum::<f64>();
    let mut objs: Vec<Obj> = (0..4).filter(|&o| problems.iter().any(|(p, _)| p.joint.model(which).is_some_and(|m| m.wts[o] != 0.0)))
        .filter_map(|o| {
            let fit = model.fits[o].clone()?;
            let p: Vec<Vec<f64>> = funcs.iter().map(|f| fit.proj(f)).collect();
            let v = funcs.iter().zip(&p).map(|(f, p)| (fit.prior(f, f) - dot(p, p)).max(0.0) * fit.var_scale).collect();
            Some(Obj { o, s2: fit.sigma().powi(2), scale: fit.var_scale, fit, p, v, learned: Vec::new() })
        }).collect();
    let mut goals: Vec<Goal> = problems.iter().flat_map(|(p, ts)| {
        let wts = p.joint.model(which).map_or([0.0; 4], |m| m.wts);
        let (objs, funcs) = (&objs, &funcs);
        ts.iter().map(move |t| Goal { t, red: 0.0, parts: t.proj.iter().filter_map(|(o, tp)| {
            let i = objs.iter().position(|x| x.o == *o)?;
            let ob = &objs[i];
            Some((i, wts[*o], funcs.iter().zip(&ob.p).map(|(f, p)| (ob.fit.prior(&t.func, f) - dot(tp, p)) * ob.scale).collect()))
        }).collect() })
    }).collect();
    let mut open = vec![true; pool.len()];
    let mut picks = Vec::new();
    while picks.len() < want {
        let mut best: Option<(f64, usize)> = None;
        for c in (0..pool.len()).filter(|&c| open[c]) {
            let score = goals.iter().map(|g| {
                let more: f64 = g.parts.iter().map(|(i, w, cov)| w * w * cov[c] * cov[c] / (objs[*i].s2 + objs[*i].v[c]).max(1e-14)).sum();
                (g.t.worth(g.red + more, how) - g.t.worth(g.red, how)).max(0.0)
            }).sum::<f64>() / cost[c].max(0.1);
            if score.is_finite() && score > best.map_or(0.0, |b| b.0) { best = Some((score, c)); }
        }
        let Some((_, c)) = best else { break };
        open[c] = false;
        picks.push(c);
        for (i, ob) in objs.iter_mut().enumerate() {
            let sd = (ob.s2 + ob.v[c]).max(1e-14).sqrt();
            let u: Vec<f64> = (0..pool.len()).map(|x| {
                let now = (ob.fit.prior(&funcs[x], &funcs[c]) - dot(&ob.p[x], &ob.p[c])) * ob.scale - ob.learned.iter().map(|l| l[x] * l[c]).sum::<f64>();
                now / sd
            }).collect();
            for (v, u) in ob.v.iter_mut().zip(&u) { *v = (*v - u * u).max(0.0); }
            for g in goals.iter_mut() { for (j, w, cov) in g.parts.iter_mut().filter(|p| p.0 == i) {
                debug_assert_eq!(*j, i);
                let k = cov[c] / sd;
                g.red += *w * *w * k * k;
                for (x, u) in cov.iter_mut().zip(&u) { *x -= k * u; }
            } }
            ob.learned.push(u);
        }
    }
    picks
}

/// A change already in effect (`incumbent`, not the reference at index 0) earns `delta` among its
/// knob's candidates: it paid for the switch once, so it is kept unless it falls below
/// margin - delta, where a new change must clear the margin. The reference gets no head start -
/// that locked good new changes out (B1 simulator, 10 sessions: flips 23 -> 19 and regret
/// 0.204 -> 0.244 with it; keeping changes alone, delta = margin: flips 7, regret 0.169).
/// No-op when the incumbent is the reference or not a candidate.
pub fn favour_incumbent(c: &mut [(String, f64)], incumbent: &str, delta: f64) {
    if let Some(i) = c.iter().position(|(v, _)| v == incumbent).filter(|i| *i > 0) { c[i].1 += delta; }
}

impl<'a> Problem<'a> {
    pub fn new(joint: &'a Joint, keys: Vec<String>, cands: Vec<Vec<(String, f64)>>, fixed: Cfg, kappa: f64, margin: f64, bad: Vec<Cfg>) -> Problem<'a> {
        // Joint moves for the pairs the model says interact (and, in small problems, every coupled pair).
        let strength = joint.pair_strength();
        let mut scored: Vec<(f64, usize, usize)> = Vec::new();
        for a in 0..keys.len() { for b in a + 1..keys.len() {
            if cands[a].len() < 2 || cands[b].len() < 2 { continue; }
            let s = strength.get(&(keys[a].clone(), keys[b].clone())).copied().unwrap_or(0.0);
            let small = keys.len() <= 14 && cluster(&keys[a]) == cluster(&keys[b]);
            if s > 1e-5 || small { scored.push((s + if small { 1.0 } else { 0.0 }, a, b)); }
        } }
        scored.sort_by(|x, y| y.0.total_cmp(&x.0));
        scored.truncate(60);
        let pairs = scored.into_iter().map(|(_, a, b)| (a, b)).collect();
        let anchored = vec![false; keys.len()];
        Problem { joint, keys, cands, fixed, kappa, margin, bad, crowd: 6, obs_ctx: Vec::new(), soft: Vec::new(), soft_cost: 0.0, anchored, pairs, ctx_bases: joint.ctx_bases() }
    }
    /// Marks the knobs whose index 0 is not the model's reference (see `anchored`).
    pub fn anchor(&mut self, anchored: Vec<bool>) { self.anchored = anchored; }
    /// The anchored knobs at index 0: what gains are counted against (empty = the model's reference).
    pub fn base(&self) -> Cfg {
        self.anchored.iter().enumerate().filter(|(_, a)| **a).map(|(i, _)| (self.keys[i].clone(), self.cands[i][0].0.clone())).collect()
    }
    pub fn cfg(&self, sel: &[usize]) -> Cfg {
        let mut c = self.fixed.clone();
        for (i, &s) in sel.iter().enumerate() { if s > 0 || self.anchored[i] { c.push((self.keys[i].clone(), self.cands[i][s].0.clone())); } }
        c
    }
    /// `cfg` borrowing the problem's keys and values (for scoring; the same pairs in the same order).
    fn cfg_ref(&self, sel: &[usize]) -> Vec<(&str, &str)> {
        let mut c: Vec<(&str, &str)> = Vec::with_capacity(self.fixed.len() + sel.len());
        c.extend(self.fixed.iter().map(|(k, v)| (k.as_str(), v.as_str())));
        for (i, &s) in sel.iter().enumerate() { if s > 0 || self.anchored[i] { c.push((&self.keys[i], &self.cands[i][s].0)); } }
        c
    }
    fn cost(&self, sel: &[usize]) -> f64 { sel.iter().enumerate().map(|(i, &s)| self.cands[i][s].1 - if s > 0 { self.margin } else { 0.0 }).sum() }
    /// The soft-unsafe charge of a configuration (`soft`, `soft_cost`).
    pub fn soft_of(&self, cfg: &[(String, String)]) -> f64 { self.soft_kv(cfg) }
    fn soft_kv<K: AsRef<str>, V: AsRef<str>>(&self, cfg: &[(K, V)]) -> f64 {
        if self.soft.iter().any(|b| contains_all(cfg, b)) { self.soft_cost } else { 0.0 }
    }
    pub fn violates(&self, cfg: &[(String, String)]) -> bool { self.violates_kv(cfg) }
    fn violates_kv<K: AsRef<str>, V: AsRef<str>>(&self, cfg: &[(K, V)]) -> bool { self.bad.iter().any(|b| contains_all(cfg, b)) }
    pub fn score(&self, sel: &[usize], kappa: f64) -> f64 {
        let cfg = self.cfg_ref(sel);
        if self.violates_kv(&cfg) { return f64::NEG_INFINITY; }
        let (m, v) = if kappa == 0.0 { (self.joint.mean_in(&cfg, Some(&self.ctx_bases)), 0.0) }
            // The boot values' own uncertainty is no risk of a change.
            else if self.anchored.contains(&true) { self.joint.eval_diff(&self.cfg(sel), &self.base()) }
            else { self.joint.eval_in(&cfg, Some(&self.ctx_bases)) };
        m - kappa * v.sqrt() + self.cost(sel) + self.soft_kv(&cfg)
    }
    /// Best selection: coordinate ascent + joint moves of interacting pairs on the posterior mean (restarts),
    /// then a risk-aware polish (mean - kappa * sd).
    pub fn optimize(&self, start: &[usize], rng: &mut Rng, restarts: usize) -> Vec<usize> {
        let n = self.keys.len();
        let (mut best, mut bs) = (start.to_vec(), self.score(start, 0.0));
        for r in 0..=restarts {
            let mut cur: Vec<usize> = match r {
                0 => start.to_vec(),
                1 => vec![0; n],
                _ => (0..n).map(|i| if rng.unit() < 0.2 && self.cands[i].len() > 1 { 1 + rng.below(self.cands[i].len() - 1) } else { 0 }).collect(),
            };
            for (i, c) in cur.iter_mut().enumerate() { if *c >= self.cands[i].len() { *c = 0; } }
            let mut cs = self.score(&cur, 0.0);
            for _ in 0..8 {
                let mut improved = false;
                for i in 0..n { for c in 0..self.cands[i].len() {
                    if c == cur[i] { continue; }
                    let old = cur[i]; cur[i] = c;
                    let s = self.score(&cur, 0.0);
                    if s > cs + 1e-12 { cs = s; improved = true; } else { cur[i] = old; }
                } }
                for &(a, b) in &self.pairs { for ca in 0..self.cands[a].len() { for cb in 0..self.cands[b].len() {
                    if (ca, cb) == (cur[a], cur[b]) { continue; }
                    let (oa, ob) = (cur[a], cur[b]); cur[a] = ca; cur[b] = cb;
                    let s = self.score(&cur, 0.0);
                    if s > cs + 1e-12 { cs = s; improved = true; } else { cur[a] = oa; cur[b] = ob; }
                } } }
                if !improved { break; }
            }
            if cs > bs { bs = cs; best = cur; }
        }
        if self.kappa > 0.0 {
            let mut cs = self.score(&best, self.kappa);
            for _ in 0..4 {
                let mut improved = false;
                for i in 0..n { for c in 0..self.cands[i].len() {
                    if c == best[i] { continue; }
                    let old = best[i]; best[i] = c;
                    let s = self.score(&best, self.kappa);
                    if s > cs + 1e-12 { cs = s; improved = true; } else { best[i] = old; }
                } }
                if !improved { break; }
            }
        }
        best
    }
    /// In-context gain of every changed knob: (index, mean, sd) of "config" minus "config with the knob back at its reference".
    pub fn marginals(&self, sel: &[usize]) -> Vec<(usize, f64, f64)> {
        let cfg = self.cfg(sel);
        sel.iter().enumerate().filter(|(_, &s)| s > 0).map(|(i, &s)| {
            let mut off = sel.to_vec(); off[i] = 0;
            let cfg_off = self.cfg(&off);
            let (m, v) = self.joint.eval_diff(&cfg, &cfg_off);
            (i, m + self.cands[i][s].1 + self.soft_of(&cfg) - self.soft_of(&cfg_off), v.sqrt())
        }).collect()
    }
    /// Backward elimination inside the model. Returns the dropped changes (index, mean, sd).
    pub fn prune(&self, sel: &mut [usize], z: f64, margin: f64) -> Vec<(usize, f64, f64)> {
        let mut dropped = Vec::new();
        loop {
            // Back to a boot value can be the unsafe direction (`anchored`): such a change stays.
            let unsafe_back = |i: usize| self.anchored[i] && { let mut t = sel.to_vec(); t[i] = 0; self.violates(&self.cfg(&t)) };
            let worst = self.marginals(sel).into_iter().filter(|(i, m, sd)| m - z * sd < margin && !unsafe_back(*i))
                .min_by(|a, b| (a.1 - z * a.2).total_cmp(&(b.1 - z * b.2)));
            let Some(w) = worst else { break };
            sel[w.0] = 0;
            dropped.push(w);
        }
        dropped
    }
    /// Additional, one-way guard for selections subject to historical optimism.
    /// Run after the ordinary prune/unsafe repair. A zero extra risk is an exact
    /// no-op, and a removal that creates a known unsafe configuration is refused.
    /// The caller exempts independently justified rule choices.
    pub fn prune_optimism(&self, sel: &mut [usize], margin: f64, extra: impl Fn(usize, usize) -> f64) -> Vec<(usize, f64, f64)> {
        let mut dropped = Vec::new();
        loop {
            let worst = self.marginals(sel).into_iter().filter_map(|(i, m, sd)| {
                let penalty = extra(i, sel[i]);
                // Do not let whole-optimum history veto a marginal with >=90%
                // posterior probability of a positive cost-adjusted effect.
                if !penalty.is_finite() || penalty <= 0.0 || sd <= 0.0 || m >= 1.28 * sd { return None; }
                let lower = m - (RISK_Z + penalty) * sd;
                if lower >= margin || !lower.is_finite() { return None; }
                let mut trial = sel.to_vec();
                trial[i] = 0;
                if self.violates(&self.cfg(&trial)) { return None; }
                Some((i, m, sd, lower))
            }).min_by(|a, b| a.3.total_cmp(&b.3));
            let Some((i, m, sd, _)) = worst else { break };
            sel[i] = 0;
            dropped.push((i, m, sd));
        }
        dropped
    }
    // ── which experiment next ──
    /// The decisions still in doubt (single-phase joint only): for every knob, the
    /// contrast "change it / leave it", its posterior and the probability that the decision is wrong.
    pub fn targets(&self, sel: &[usize], margin: f64) -> Vec<Target> {
        let Some(which) = self.joint.single_phase() else { return Vec::new() };
        let Some(model) = self.joint.model(which) else { return Vec::new() };
        let mut out = Vec::new();
        for i in 0..self.keys.len() {
            let levels: Vec<usize> = if sel[i] > 0 { vec![sel[i]] } else { (1..self.cands[i].len()).collect() };
            let mut best: Option<Target> = None;
            for la in levels {
                let (mut a, mut b) = (sel.to_vec(), sel.to_vec());
                a[i] = la; b[i] = 0;
                let ca = self.cfg(&a);
                if self.violates(&ca) { continue; }
                let func = sub(&self.joint.feats(&ca, which), &self.joint.feats(&self.cfg(&b), which));
                let (mu, var, proj) = model.post(&func);
                let mean = mu + self.cands[i][la].1;
                let sd = var.sqrt().max(1e-6);
                if best.as_ref().map_or(true, |t| mean + sd > t.mean + t.sd) {
                    best = Some(Target { i, alt: if sel[i] > 0 { 0 } else { la }, pair: None, mean, sd,
                                         pwrong: norm_cdf(-(mean - margin).abs() / sd), margin, func, proj });
                }
            }
            if let Some(t) = best { out.push(t); }
        }
        out
    }
    /// How uncertain a target's contrast was before any run (sd of the model's prior).
    pub fn prior_sd(&self, t: &Target) -> f64 {
        let Some(m) = self.joint.single_phase().and_then(|w| self.joint.model(w)) else { return 0.0 };
        m.parts().map(|(_, w, f)| w * w * f.prior(&t.func, &t.func) * f.var_scale).sum::<f64>().sqrt()
    }
    /// Interactions still in doubt among the knobs that matter here (changed in `sel`, or the
    /// strongest alternatives): the 2x2 contrast of knobs i and j in the context of `sel`, and
    /// the probability of misjudging whether it exceeds the margin. At most `k`, most doubtful first.
    pub fn pair_targets(&self, sel: &[usize], margin: f64, k: usize) -> Vec<Target> {
        if k == 0 { return Vec::new(); }
        let Some(which) = self.joint.single_phase() else { return Vec::new() };
        let Some(model) = self.joint.model(which) else { return Vec::new() };
        // Level per knob: the selected one, else the best alternative on its own.
        let mut lv: Vec<(f64, usize, usize)> = Vec::new();
        for i in 0..self.keys.len() {
            if self.cands[i].len() < 2 { continue; }
            if sel[i] > 0 { lv.push((f64::MAX, i, sel[i])); continue; }
            let best = (1..self.cands[i].len()).map(|l| {
                let mut a = sel.to_vec(); a[i] = l;
                (self.joint.eval_diff(&self.cfg(&a), &self.cfg(sel)).0 + self.cands[i][l].1, l)
            }).max_by(|a, b| a.0.total_cmp(&b.0));
            if let Some((g, l)) = best { lv.push((g, i, l)); }
        }
        lv.sort_by(|a, b| b.0.total_cmp(&a.0));
        lv.truncate(12);
        let mut out: Vec<Target> = Vec::new();
        for x in 0..lv.len() { for y in x + 1..lv.len() {
            let ((_, i, li), (_, j, lj)) = (lv[x], lv[y]);
            let mut ctx = sel.to_vec(); ctx[i] = 0; ctx[j] = 0;
            let corner = |a: usize, b: usize| { let mut s = ctx.clone(); s[i] = a; s[j] = b; self.cfg(&s) };
            let c11 = corner(li, lj);
            if self.violates(&c11) { continue; }
            let f = |c: &Cfg| self.joint.feats(c, which);
            let func = sub(&sub(&f(&c11), &f(&corner(li, 0))), &sub(&f(&corner(0, lj)), &f(&corner(0, 0))));
            let (mean, var, proj) = model.post(&func);
            let sd = var.sqrt().max(1e-6);
            out.push(Target { i, alt: li, pair: Some((j, lj)), mean, sd, pwrong: norm_cdf(-(mean.abs() - margin).abs() / sd), margin, func, proj });
        } }
        out.sort_by(|a, b| b.pwrong.total_cmp(&a.pwrong));
        out.truncate(k);
        out
    }
    /// Variance every target's contrast loses when the configuration `c` is run once: a one-step
    /// Gaussian update per objective (a run measures all of them, independently), the run's
    /// predictive variance and its covariance with the contrast calibrated by `var_scale` like the
    /// contrast's own variance (`Fit::var`; before, only the latter was widened, so a misspecified fit
    /// overstated what a run would teach). Single-phase joint only (zeros otherwise).
    pub fn shrink(&self, targets: &[Target], c: &Cfg) -> Vec<f64> {
        let mut red = vec![0.0; targets.len()];
        let Some(which) = self.joint.single_phase() else { return red };
        let Some(model) = self.joint.model(which) else { return red };
        // What the run would observe: the configuration as written (its own heat state included) in
        // the session's context. The context-mixture contrast `feats` is what a decision is read in,
        // not what one run measures: it dropped the run's heat state (a heat-soaked and a cool run of
        // the same knobs scored the same) and subtracted a context term the run never sees.
        let mut with: Cfg = c.clone();
        for kv in &self.obs_ctx { if !with.iter().any(|(k, _)| *k == kv.0) { with.push(kv.clone()); } }
        let func = self.joint.feats_raw(&with, which);
        for (o, w, m) in model.parts() {
            let p = m.proj(&func);
            let vc = (m.prior(&func, &func) - p.iter().map(|v| v * v).sum::<f64>()).max(0.0) * m.var_scale;
            let s2 = m.sigma().powi(2);
            for (t, r) in targets.iter().zip(red.iter_mut()) {
                let Some((_, tp)) = t.proj.iter().find(|(to, _)| *to == o) else { continue };
                let cov = (m.prior(&t.func, &func) - tp.iter().zip(&p).map(|(a, b)| a * b).sum::<f64>()) * m.var_scale;
                *r += w * w * cov * cov / (s2 + vc);
            }
        }
        red
    }
    /// Value of running each candidate configuration: the expected drop in the probability of a wrong
    /// call, summed over the doubtful contrasts (decisions and interactions). Each contrast's posterior
    /// variance after the run comes from `shrink`; its expected probability of a wrong call then from
    /// `Target::pwrong_after`. The caller divides by what the run costs (`analyse`).
    pub fn acquisition(&self, targets: &[Target], pool: &[Cfg], how: Worth) -> Vec<f64> {
        pool.iter().map(|c| {
            let red = self.shrink(targets, c);
            targets.iter().zip(&red).map(|(t, r)| t.worth(*r, how)).sum()
        }).collect()
    }
    /// Candidate experiments: each doubtful decision toggled (alone and with a companion), the
    /// corners of each doubtful interaction, random configurations of 2..=crowd changes, and the
    /// current optimum itself (a confirmation).
    pub fn pool(&self, sel: &[usize], targets: &[Target], n: usize, rng: &mut Rng) -> Vec<Cfg> {
        self.pool_inner(sel, targets, n, rng, None)
    }

    /// Same candidate pool and random draws, retaining the exact identity of
    /// optima and target-derived experiments before the optional random ones.
    pub fn pool_protected(&self, sel: &[usize], targets: &[Target], n: usize, rng: &mut Rng, protected: &mut BTreeSet<Cfg>) -> Vec<Cfg> {
        self.pool_inner(sel, targets, n, rng, Some(protected))
    }

    fn pool_inner(&self, sel: &[usize], targets: &[Target], n: usize, rng: &mut Rng, mut protected: Option<&mut BTreeSet<Cfg>>) -> Vec<Cfg> {
        let k = self.keys.len();
        if k == 0 { return Vec::new(); }
        let mut sels: Vec<Vec<usize>> = vec![sel.to_vec()];
        let mut doubt: Vec<&Target> = targets.iter().filter(|t| t.pwrong > 0.05).collect();
        doubt.sort_by(|a, b| b.pwrong.total_cmp(&a.pwrong));
        for t in doubt.iter().take(14) {
            if let Some((j, lj)) = t.pair {
                let mut ctx = sel.to_vec(); ctx[t.i] = 0; ctx[j] = 0;
                for (a, b) in [(t.alt, lj), (t.alt, 0), (0, lj), (0, 0)] { let mut s = ctx.clone(); s[t.i] = a; s[j] = b; sels.push(s); }
                continue;
            }
            let mut s = sel.to_vec(); s[t.i] = t.alt;
            sels.push(s.clone());
            for _ in 0..2 {
                let mut s2 = s.clone();
                for _ in 0..1 + rng.below(2) { let j = rng.below(k); if self.cands[j].len() > 1 { s2[j] = 1 + rng.below(self.cands[j].len() - 1); } }
                sels.push(s2);
            }
        }
        let protected_len = sels.len();
        let hi = self.crowd.max(2).min(k.max(2));
        for _ in 0..n {
            let mut s = vec![0; k];
            for _ in 0..rng.range(2, hi) { let j = rng.below(k); if self.cands[j].len() > 1 { s[j] = 1 + rng.below(self.cands[j].len() - 1); } }
            sels.push(s);
        }
        let mut seen: HashSet<Vec<usize>> = HashSet::new();
        sels.into_iter().enumerate().filter_map(|(i, s)| {
            if !seen.insert(s.clone()) { return None; }
            let c = self.cfg(&s);
            if self.violates(&c) { return None; }
            if i < protected_len { if let Some(p) = protected.as_deref_mut() { p.insert(c.clone()); } }
            Some(c)
        }).collect()
    }
}

// ── space-filling designs ────────────────────────────────────────────────────

/// Shape of a space-filling design: the share of runs that change several knobs of one
/// coupled cluster, the share of crowded runs (many knobs at once: saturation and higher-order
/// effects, the region where an optimum usually lives), and the size ranges.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Mix { pub cluster: f64, pub cluster_k: (usize, usize), pub spread_k: (usize, usize), pub crowd: f64, pub crowd_k: (usize, usize) }

impl Mix {
    pub fn lean() -> Mix { Mix { cluster: 0.45, cluster_k: (2, 4), spread_k: (3, 7), crowd: 0.0, crowd_k: (8, 12) } }
}

/// Balanced random design: every knob, every value and - greedily - every PAIR of knobs is
/// drawn about equally often, counting what `prior` (earlier runs) already covered, so a new
/// session fills the gaps of the old ones. Values too: a knob's value deck holds only its
/// least-measured values (earlier runs counted), so a value the log lacks is drawn until it has
/// caught up; with equal counts the deck is every value, shuffled.
pub fn design(factors: &[Factor], n: usize, rng: &mut Rng, mix: &Mix, prior: &[Cfg]) -> Vec<Cfg> {
    let f = factors.len();
    if f == 0 { return Vec::new(); }
    let idx: HashMap<&str, usize> = factors.iter().enumerate().map(|(i, x)| (x.key.as_str(), i)).collect();
    let (mut used, mut co) = (vec![0.0f64; f], vec![0.0f64; f * f]);
    // Runs per value of every knob (earlier runs and this design's accepted ones).
    let mut vcount: Vec<Vec<usize>> = factors.iter().map(|x| vec![0; x.values.len()]).collect();
    for c in prior {
        let ids: Vec<usize> = c.iter().filter_map(|(k, _)| idx.get(k.as_str()).copied()).collect();
        for &a in &ids { used[a] += 0.5; for &b in &ids { if a != b { co[a * f + b] += 0.5; } } }
        for (k, v) in c {
            let Some(&i) = idx.get(k.as_str()) else { continue };
            if let Some(j) = factors[i].values.iter().position(|x| x == v) { vcount[i][j] += 1; }
        }
    }
    let mut vdecks: Vec<Vec<usize>> = vec![Vec::new(); f];
    let mut out: Vec<Cfg> = Vec::new();
    let mut seen: HashSet<Cfg> = HashSet::new();
    let mut tries = 0;
    while out.len() < n && tries < n * 20 {
        tries += 1;
        let r = rng.unit();
        let (pool, k): (Vec<usize>, usize) = if r < mix.cluster {
            let c = rng.below(2) as u8;
            let p: Vec<usize> = (0..f).filter(|&i| cluster(&factors[i].key) == c).collect();
            if p.len() >= 2 { let k = rng.range(mix.cluster_k.0, mix.cluster_k.1); (p, k) } else { ((0..f).collect(), rng.range(1, 3.min(f))) }
        } else if r < mix.cluster + mix.crowd {
            ((0..f).collect(), rng.range(mix.crowd_k.0, mix.crowd_k.1))
        } else {
            let lo = if f < 6 { 1 } else { mix.spread_k.0 };
            ((0..f).collect(), rng.range(lo, mix.spread_k.1))
        };
        let k = k.clamp(1, pool.len());
        let mut set: Vec<usize> = Vec::with_capacity(k);
        while set.len() < k {
            let mut best: Option<(f64, usize)> = None;
            for &x in &pool {
                if set.contains(&x) { continue; }
                let s = used[x] + 0.5 * set.iter().map(|&y| co[x * f + y]).sum::<f64>() + 1.5 * rng.unit();
                if best.map_or(true, |b| s < b.0) { best = Some((s, x)); }
            }
            let Some((_, x)) = best else { break };
            set.push(x);
        }
        let mut cfg: Cfg = Vec::new();
        let mut drawn: Vec<(usize, usize)> = Vec::with_capacity(set.len());
        for &i in &set {
            if factors[i].values.is_empty() { continue; }
            if vdecks[i].is_empty() {
                let lo = vcount[i].iter().copied().min().unwrap_or(0);
                vdecks[i] = (0..factors[i].values.len()).filter(|&j| vcount[i][j] == lo).collect();
                rng.shuffle(&mut vdecks[i]);
            }
            let v = vdecks[i].pop().unwrap();
            drawn.push((i, v));
            cfg.push((factors[i].key.clone(), factors[i].values[v].clone()));
        }
        cfg.sort();
        if cfg.is_empty() || !seen.insert(cfg.clone()) {
            // A repeat is not run: its values go back to the bottom of their decks (they used to be
            // lost, and a value that kept landing in repeats fell behind the others).
            for (i, v) in drawn { vdecks[i].insert(0, v); }
            continue;
        }
        for &a in &set { used[a] += 1.0; for &b in &set { if a != b { co[a * f + b] += 1.0; } } }
        for (i, v) in drawn { vcount[i][v] += 1; }
        out.push(cfg);
    }
    // Few knobs: fewer distinct combinations than runs, so the rest are replicates.
    while out.len() < n && !out.is_empty() { let i = rng.below(out.len()); out.push(out[i].clone()); }
    out
}

/// The lean design (sparse runs, 45 % of them inside one cluster), nothing measured before.
pub fn initial_design(factors: &[Factor], n: usize, rng: &mut Rng) -> Vec<Cfg> { design(factors, n, rng, &Mix::lean(), &[]) }

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn local_sensitivity_missing_objective_and_protected_pool_fall_back() {
        let fs = vec![fac("vm.a", "0", &["1"]), fac("vm.b", "0", &["1"])];
        let mut rng = Rng::new(9);
        let mut d = design(&fs, 24, &mut rng, &Mix::lean(), &[]);
        for _ in 0..8 { d.push(Vec::new()); }
        let rows = rows_of(&d, |_| 0.0, &mut rng, 0.02);
        let m = PhaseSet::build(fs, rows).unwrap().fit([1.0, 0.0, 0.0, 0.0]).unwrap();
        assert!(!m.local_sensitivity_negligible(&vec![c("vm.a", "1")], &vec![], 0.03));
        assert!(!m.local_sensitivity_negligible(&vec![c("vm.a", "9")], &vec![], 0.03));
        let j = joint_of(m);
        let p = Problem::new(&j, vec!["vm.a".into(), "vm.b".into()],
            vec![vec![("0".into(), 0.0), ("1".into(), 0.0)]; 2], vec![], RISK_Z, 0.03, vec![]);
        let sel = vec![1, 0];
        let targets = p.targets(&sel, 0.03);
        let (mut a, mut b) = (Rng::new(31), Rng::new(31));
        let mut protected = BTreeSet::new();
        let ordinary = p.pool(&sel, &targets, 40, &mut a);
        let tagged = p.pool_protected(&sel, &targets, 40, &mut b, &mut protected);
        assert_eq!(tagged, ordinary);
        assert!(protected.contains(&p.cfg(&sel)));
        assert!(protected.iter().all(|c| tagged.contains(c)));
        assert_eq!(a.below(1000), b.below(1000));
    }

    #[test]
    fn local_sensitivity_bound_needs_tight_identified_contrasts() {
        assert!(local_sensitivity_bound(0.0, 0.000001, 0.01, 0.02));
        assert!(local_sensitivity_bound(-0.002, 0.000001, 0.01, 0.02));
        assert!(!local_sensitivity_bound(0.0, 0.000001, 0.0000011, 0.02), "prior-dominated");
        assert!(!local_sensitivity_bound(0.0, 0.001, 0.01, 0.02), "wide interval");
        assert!(!local_sensitivity_bound(0.05, 0.000001, 0.01, 0.02), "strong effect");
        assert!(!local_sensitivity_bound(-0.05, 0.000001, 0.01, 0.02), "strong negative effect");
        assert!(!local_sensitivity_bound(0.0, 0.0, 0.01, 0.02), "degenerate variance");
        assert!(!local_sensitivity_bound(f64::NAN, 0.000001, 0.01, 0.02));
    }

    #[test]
    fn seen_contrast_requires_information_and_keeps_the_calibrated_scale() {
        assert!(matches!(seen_contrast(0.0, 0.0, 0.0), SeenContrast::Unmodelled));
        assert!(matches!(seen_contrast(1.0, 4.0, 3.5), SeenContrast::Insufficient));
        assert!(matches!(seen_contrast(1.0, 4.0, f64::NAN), SeenContrast::Insufficient));
        let SeenContrast::Score(score) = seen_contrast(3.0, 4.0, 3.0) else { panic!("enough information") };
        let SeenContrast::Score(wide) = seen_contrast(3.0, 16.0, 12.0) else { panic!("same information") };
        assert!((score - 3.0 / 0.75_f64.sqrt()).abs() < 1e-12);
        assert!((wide - score / 2.0).abs() < 1e-12);
    }

    #[test]
    fn optimism_requires_independent_consistent_errors_and_is_bounded() {
        assert!(optimism_penalty(&[2.0; 5]).is_none());
        assert!(optimism_penalty(&[-2.0; 20]).is_none());
        assert!(optimism_penalty(&[-1.0, 1.0, -1.0, 1.0, -1.0, 1.0]).is_none());
        assert!(optimism_penalty(&[0.0, 0.0, 0.0, 0.0, 0.0, 1000.0]).is_none());
        assert!(optimism_penalty(&[1.0, 1.0, f64::NAN, 1.0, 1.0, 1.0]).is_none());
        assert_eq!(optimism_penalty(&[2.0; 20]), Some(0.50));
        assert!((optimism_penalty(&[0.6; 6]).unwrap() - 0.3).abs() < 1e-12);
    }

    #[test]
    fn optimism_prune_is_one_way_and_protects_strong_or_exempt_choices() {
        let fs = vec![fac("vm.a", "0", &["1"])];
        let mut rng = Rng::new(14);
        let mut d = design(&fs, 28, &mut rng, &Mix::lean(), &[]);
        for _ in 0..10 { d.push(Vec::new()); }
        let rows = rows_of(&d, |cf| if cf.is_empty() { 0.0 } else { 0.08 }, &mut rng, 0.02);
        let j = joint_of(PhaseSet::build(fs, rows).unwrap().fit([1.0, 0.0, 0.0, 0.0]).unwrap());
        let (mu, var) = j.eval_diff(&[c("vm.a", "1")], &[]);
        let sd = var.sqrt();
        assert!(sd > 0.0);
        // Controlled borderline net marginal: use candidate cost to place it at 1.1 SD.
        let mk = |z: f64| Problem::new(&j, vec!["vm.a".into()], vec![vec![("0".into(), 0.0), ("1".into(), z * sd - mu)]], vec![], RISK_Z, 0.55 * sd, vec![]);
        let p = mk(1.1);
        let mut sel = vec![1];
        assert!(p.prune(&mut sel, RISK_Z, p.margin).is_empty());
        assert!(p.prune_optimism(&mut sel, p.margin, |_, _| 0.0).is_empty());
        assert_eq!(sel, vec![1]);
        assert_eq!(p.prune_optimism(&mut sel, p.margin, |_, _| 0.5).len(), 1);
        assert_eq!(sel, vec![0]);
        let strong = mk(2.0);
        let mut sel = vec![1];
        assert!(strong.prune_optimism(&mut sel, 1.4 * sd, |_, _| 0.5).is_empty());
        assert_eq!(sel, vec![1]);
    }

    #[test]
    fn cache_evicts_by_bytes_and_preserves_an_existing_entry() {
        let mut shard = CacheShard::default();
        let limit = 256;
        assert_eq!(shard.get_or_insert(vec![1], 1, 8, limit).copied(), Some(1));
        assert_eq!(shard.get_or_insert(vec![2], 2, 8, limit).copied(), Some(2));
        assert_eq!(shard.get_or_insert(vec![2], 20, 8, limit).copied(), Some(2));
        assert!(shard.get_or_insert(vec![0; limit], 0, 8, limit).is_none());
        assert_eq!(shard.get(&[1]), Some(&1));
        // This entry needs enough room to evict both old entries, even though there are only two.
        assert_eq!(shard.get_or_insert(vec![3; 16], 3, 8, limit).copied(), Some(3));
        assert!(shard.get(&[1]).is_none());
        assert!(shard.get(&[2]).is_none());
        assert!(shard.bytes <= limit);
        assert_eq!(shard.insertion_order.len(), 1);
    }

    #[test]
    fn kernel_cache_reuses_exact_design_but_not_changed_session_or_temperature() {
        // All values are artificial; never touches hardware or privileged helpers.
        let s = Arc::new(Space::new(vec![Factor { key: "test.k".into(), reference: "0".into(), values: vec!["1".into()] }], None, 1));
        let x = s.parse(&[("test.k".into(), "1".into())], true).unwrap();
        let mut v = (0..6).map(|i| Obs { x: x.clone(), sess: i / 3, whole: i / 3, pos: i as f64 / 6.0, t: i as f64, w: 1.0, y: 0.0, tc: 0.0, budget: 0.0, lim: 0.0 }).collect::<Vec<_>>();
        // The cache itself is opt-in and process-global (other tests may replace its entry), so the
        // test checks its key: what may hit it (a changed response) and what must miss (session, temperature).
        let key0 = kernel_shape(&v);
        let a = kernel_parts(&s, &v);
        v[0].y = 999.0;
        assert_eq!(kernel_shape(&v), key0, "a changed response reuses the kernels");
        let b = kernel_parts(&s, &v);
        assert_eq!(a.kn, b.kn, "response values never enter immutable kernels");
        v[0].sess += 1;
        assert_ne!(kernel_shape(&v), key0, "a changed session misses the cache");
        let c = kernel_parts(&s, &v);
        assert_ne!(a.kn, c.kn, "session offset enters nuisance kernel");
        v[0].sess -= 1;
        v[0].tc = 3.0;
        assert_ne!(kernel_shape(&v), key0, "a changed start temperature misses the cache");
        assert!(kernel_parts(&s, &v).temp && !a.temp);
    }
    #[test]
    fn kernel_cache_hits_only_the_same_space_and_shape() {
        let space = || Arc::new(Space::new(vec![Factor { key: "test.k".into(), reference: "0".into(), values: vec!["1".into(), "2".into()] }], None, 1));
        let s = space();
        let x1 = s.parse(&[("test.k".into(), "1".into())], true).unwrap();
        let x2 = s.parse(&[("test.k".into(), "2".into())], true).unwrap();
        let v: Vec<Obs> = (0..8).map(|i| Obs { x: x1.clone(), sess: i / 4, whole: i / 4, pos: i as f64 / 8.0, t: i as f64, w: 1.0, y: i as f64, tc: 0.0, budget: 0.0, lim: 0.0 }).collect();
        // Flag off: nothing is kept.
        assert!(!Arc::ptr_eq(&kernel_parts_in(&s, &v, None), &kernel_parts_in(&s, &v, None)));
        let cache = std::sync::Mutex::new(None);
        let a = kernel_parts_in(&s, &v, Some(&cache));
        let mut same = v.clone();
        same[3].y = -1.0; same[3].w = 9.0;  // response and weight are not part of the kernels
        assert!(same_shape(&kernel_shape(&v), &same));
        assert!(Arc::ptr_eq(&a, &kernel_parts_in(&s, &same, Some(&cache))));
        let changes: [fn(&mut Obs, &PCfg); 6] = [|o, x2| o.x = x2.clone(), |o, _| o.sess += 1, |o, _| o.pos = -0.0,
                                                 |o, _| o.t += 1e-9, |o, _| o.tc = 1.0, |o,_|o.budget=0.5];
        for (k, change) in changes.iter().enumerate() {
            let mut other = v.clone();
            change(&mut other[k], &x2);
            assert_eq!(same_shape(&kernel_shape(&v), &other), kernel_shape(&v) == kernel_shape(&other), "{k}");
            assert!(!same_shape(&kernel_shape(&v), &other), "{k}");
            let b = kernel_parts_in(&s, &other, Some(&cache));
            assert!(!Arc::ptr_eq(&a, &b), "{k}");
            assert!(Arc::ptr_eq(&b, &kernel_parts_in(&s, &other, Some(&cache))), "{k}");
            let back = kernel_parts_in(&s, &v, Some(&cache));  // one entry: the first design is computed again
            assert!(!Arc::ptr_eq(&b, &back) && back.kn == a.kn && back.ko == a.ko, "{k}");
        }
        assert!(!same_shape(&kernel_shape(&v), &v[..7]));
        // Two objectives at once: each gets the same kernels.
        let (p, q) = std::thread::scope(|t| {
            let h = t.spawn(|| kernel_parts_in(&s, &v, Some(&cache)));
            (kernel_parts_in(&s, &v, Some(&cache)), h.join().unwrap())
        });
        assert_eq!((&p.kn, &p.ko, &p.kc), (&q.kn, &q.ko, &q.kc));
        // A new phase: the old Space is gone, its entry with it; kernels still held stay valid.
        let held = kernel_parts_in(&s, &v, Some(&cache));
        let kept = held.kn.clone();
        let old = Arc::downgrade(&held);
        drop((a, p, q, s));
        let s2 = space();
        let x = s2.parse(&[("test.k".into(), "1".into())], true).unwrap();
        let w: Vec<Obs> = v.iter().map(|o| Obs { x: x.clone(), ..o.clone() }).collect();
        let fresh = kernel_parts_in(&s2, &w, Some(&cache));
        assert!(!Arc::ptr_eq(&fresh, &held) && held.kn == kept);
        drop(held);
        assert!(old.upgrade().is_none(), "the cache no longer holds the old phase's kernels");
        assert!(Arc::ptr_eq(&fresh, &kernel_parts_in(&s2, &w, Some(&cache))));
    }

    /// The block of K^-1 the leave-one-session-out check reads equals solving K e = e_i for every
    /// row of the block (the former computation), whatever rows the block holds.
    #[test]
    fn inverse_block_matches_full_solves() {
        let n = 70;
        let mut rng = Rng::new(5);
        let g: Vec<f64> = (0..n * n).map(|_| rng.unit() - 0.5).collect();
        let mut k = vec![0.0; n * n];
        for i in 0..n { for j in 0..n { k[i * n + j] = dot(&g[i * n..(i + 1) * n], &g[j * n..(j + 1) * n]) + if i == j { 0.5 } else { 0.0 }; } }
        assert!(chol(&mut k, n));
        for b in [vec![0, 1, 2], vec![3, 17, 40, 69], (50..70).collect::<Vec<_>>(), vec![69], (0..n).step_by(7).collect()] {
            let m = b.len();
            let fast = inv_block(&k, n, &b);
            for (c, &i) in b.iter().enumerate() {
                let mut e = vec![0.0; n];
                e[i] = 1.0;
                fwd(&k, n, &mut e); bwd(&k, n, &mut e);
                for (r, &j) in b.iter().enumerate() {
                    assert!((fast[r * m + c] - e[j]).abs() <= 1e-9 * e[j].abs().max(1.0), "{b:?} [{r},{c}]: {} vs {}", fast[r * m + c], e[j]);
                }
            }
        }
    }

    #[test]
    fn only_a_change_in_effect_gets_the_head_start() {
        let base = vec![("0".to_owned(), 0.0), ("1".to_owned(), -0.02), ("2".to_owned(), -0.03)];
        let mut c = base.clone();
        favour_incumbent(&mut c, "2", 0.03);
        assert_eq!(c[2].1, 0.0);
        assert_eq!((c[0].1, c[1].1), (0.0, -0.02));
        let mut c = base.clone();
        favour_incumbent(&mut c, "0", 0.03);
        assert_eq!(c, base, "the reference gets no head start");
        favour_incumbent(&mut c, "7", 0.03);
        assert_eq!(c, base, "an unmeasured live value: nothing");
    }

    /// The block leave-out equals conditioning the Gaussian on the other sessions directly.
    #[test]
    fn loso_block_formula_matches_direct_conditioning() {
        let n = 9;
        let mut rng = Rng::new(3);
        // SPD matrix: A Aᵀ + I, rows in three sessions of three.
        let a: Vec<f64> = (0..n * n).map(|_| rng.unit() - 0.5).collect();
        let kf: Vec<f64> = (0..n * n).map(|ij| { let (i, j) = (ij / n, ij % n); (0..n).map(|q| a[i * n + q] * a[j * n + q]).sum::<f64>() + if i == j { 1.0 } else { 0.0 } }).collect();
        let y: Vec<f64> = (0..n).map(|_| rng.unit() - 0.5).collect();
        let obs: Vec<Obs> = (0..n).map(|i| Obs { x: PCfg::default(), sess: i / 3, whole: i / 3, pos: 0.5, t: i as f64, w: 1.0, y: y[i], tc: 0.0, budget: 0.0, lim: 0.0 }).collect();
        let mut l = kf.clone();
        assert!(chol(&mut l, n));
        let mut alpha = y.clone();
        fwd(&l, n, &mut alpha); bwd(&l, n, &mut alpha);
        let mean_y = y.iter().sum::<f64>() / n as f64;
        let (r2, cover, scale) = loso(&l, n, &alpha, &obs, &obs.iter().map(|o| o.y).collect::<Vec<_>>(), mean_y);
        // Direct: for each session B, mu_B = K_BR K_RR⁻¹ y_R, var_B = diag(K_BB - K_BR K_RR⁻¹ K_RB).
        let (mut sse, mut sst, mut cov, mut z2) = (0.0, 0.0, 0.0, Vec::new());
        for s in 0..3 {
            let rest: Vec<usize> = (0..n).filter(|i| i / 3 != s).collect();
            let m = rest.len();
            let mut krr: Vec<f64> = rest.iter().flat_map(|&i| rest.iter().map(move |&j| (i, j))).map(|(i, j)| kf[i * n + j]).collect();
            assert!(chol(&mut krr, m));
            for i in (0..n).filter(|i| i / 3 == s) {
                let mut v: Vec<f64> = rest.iter().map(|&j| kf[i * n + j]).collect();
                let kb = v.clone();
                fwd(&krr, m, &mut v); bwd(&krr, m, &mut v);
                let mu: f64 = v.iter().zip(&rest).map(|(a, &j)| a * y[j]).sum();
                let var = kf[i * n + i] - v.iter().zip(&kb).map(|(a, b)| a * b).sum::<f64>();
                let e = y[i] - mu;
                sse += e * e; sst += (y[i] - mean_y).powi(2);
                let z = e / var.sqrt();
                if z.abs() < 1.645 { cov += 1.0; }
                z2.push(z * z);
            }
        }
        assert!((r2 - (1.0 - sse / sst)).abs() < 1e-9, "R² {r2} vs {}", 1.0 - sse / sst);
        assert!((cover - cov / n as f64).abs() < 1e-12);
        z2.sort_by(|a, b| a.total_cmp(b));
        let raw = (z2[n / 2] / 0.4549).clamp(1.0, 4.0);
        assert!((scale - (1.0 + (raw - 1.0) * n as f64 / (n as f64 + 60.0))).abs() < 1e-9);
        let one: Vec<Obs> = obs.iter().map(|o| Obs { sess: 0, whole: 0, ..o.clone() }).collect();
        let (r, c, sc) = loso(&l, n, &alpha, &one, &one.iter().map(|o| o.y).collect::<Vec<_>>(), mean_y);
        assert!(r.is_nan() && c.is_nan() && sc == 1.0, "one session: nothing to leave out");
    }

    /// The blocked, threaded factorisation and LOO diagonal agree with the textbook versions.
    #[test]
    fn parallel_linear_algebra_matches_reference() {
        fn chol_ref(a: &mut [f64], n: usize) -> bool {
            for i in 0..n { for j in 0..=i {
                let mut s = a[i * n + j];
                for k in 0..j { s -= a[i * n + k] * a[j * n + k]; }
                if i == j { if s <= 1e-12 { return false; } a[i * n + i] = s.sqrt(); } else { a[i * n + j] = s / a[j * n + j]; }
            } }
            true
        }
        let mut rng = Rng::new(3);
        for n in [7usize, 161, 333] {
            let g: Vec<f64> = (0..n * n).map(|_| rng.unit() - 0.5).collect();
            let mut a = vec![0.0; n * n];
            for i in 0..n { for j in 0..n { a[i * n + j] = (0..n).map(|k| g[i * n + k] * g[j * n + k]).sum::<f64>() + if i == j { 0.5 } else { 0.0 }; } }
            let (mut x, mut y) = (a.clone(), a.clone());
            assert!(chol(&mut x, n) && chol_ref(&mut y, n));
            for i in 0..n { for j in 0..=i { assert!((x[i * n + j] - y[i * n + j]).abs() < 1e-9 * (1.0 + y[i * n + j].abs()), "{n} {i} {j}"); } }
            let d = inv_diag(&x, n);
            // diag(K^-1) by solving K z = e_j.
            for j in [0, n / 2, n - 1] {
                let mut e = vec![0.0; n]; e[j] = 1.0;
                fwd(&y, n, &mut e); bwd(&y, n, &mut e);
                assert!((d[j] - e[j]).abs() < 1e-8 * e[j].abs().max(1.0), "{n} {j}: {} vs {}", d[j], e[j]);
            }
        }
        // Not positive definite: refused.
        let mut z = vec![0.0; 200 * 200];
        for i in 0..200 { z[i * 200 + i] = if i == 150 { -1.0 } else { 1.0 }; }
        assert!(!chol(&mut z, 200));
    }

    /// The factorisation writes through raw pointers / column-disjoint slices (no `&mut` row overlapping
    /// a row another reference reads): the result is the same, bit for bit, as the code it replaced
    /// (fingerprints taken from that code), on one worker and on many.
    #[test]
    fn chol_writes_do_not_alias_and_keep_every_bit() {
        let mut rng = Rng::new(29);
        let mut prints = Vec::new();
        for n in [7usize, 161, 333] {
            let g: Vec<f64> = (0..n * n).map(|_| rng.unit() - 0.5).collect();
            let mut a = vec![0.0; n * n];
            for i in 0..n { for j in 0..n { a[i * n + j] = (0..n).map(|k| g[i * n + k] * g[j * n + k]).sum::<f64>() + if i == j { 0.5 } else { 0.0 }; } }
            assert!(chol(&mut a, n));
            let bits: Vec<u8> = (0..n).flat_map(|i| (0..=i).map(move |j| (i, j))).flat_map(|(i, j)| a[i * n + j].to_bits().to_le_bytes()).collect();
            prints.push(fnv(&bits));
        }
        eprintln!("chol fingerprints {prints:x?}");
        assert_eq!(prints, CHOL_PRINTS.to_vec());
    }
    const CHOL_PRINTS: [u64; 3] = [0xb13974b8e3875a99, 0x520644747ab6c0a2, 0xb52db45ef60e3fa2];

    /// Sizes around the column block and the parallel threshold: one worker and many give the same
    /// bits, and the same bits as before the panel row moved to a per-worker buffer (fingerprints
    /// taken from the code with the per-row Vec).
    #[test]
    fn chol_block_edges_keep_every_bit_on_one_worker_and_many() {
        let mut rng = Rng::new(31);
        let mut prints = Vec::new();
        for n in [47usize, 48, 49, 159, 160, 161, 1100] {
            let g: Vec<f64> = (0..n * n).map(|_| rng.unit() - 0.5).collect();
            let mut a = vec![0.0; n * n];
            for i in 0..n { for j in 0..=i {
                let v = dot(&g[i * n..i * n + n], &g[j * n..j * n + n]) + if i == j { 0.5 } else { 0.0 };
                a[i * n + j] = v; a[j * n + i] = v;
            } }
            let mut one = a.clone();
            assert!(crate::par::as_worker(|| chol(&mut one, n)));
            assert!(chol(&mut a, n));
            let bits = |m: &[f64]| -> Vec<u8> { (0..n).flat_map(|i| (0..=i).map(move |j| (i, j))).flat_map(|(i, j)| m[i * n + j].to_bits().to_le_bytes()).collect() };
            assert_eq!(bits(&one), bits(&a), "{n}");
            prints.push(fnv(&bits(&a)));
        }
        eprintln!("chol edge fingerprints {prints:x?}");
        assert_eq!(prints, CHOL_EDGE_PRINTS.to_vec());
    }
    const CHOL_EDGE_PRINTS: [u64; 7] = [0x808f012818949eb3, 0x30a7b65d4b364c21, 0x4a72c8f0835e40c5, 0xeecf8c908882e1cd,
                                        0xb73c590e67612273, 0x8045e80bda60c852, 0xe74c1030c874419a];

    fn fac(key: &str, r: &str, v: &[&str]) -> Factor { Factor { key: key.into(), reference: r.into(), values: v.iter().map(|s| s.to_string()).collect() } }
    fn c(k: &str, v: &str) -> (String, String) { (k.into(), v.into()) }
    fn rows_of(design: &[Cfg], truth: impl Fn(&Cfg) -> f64, rng: &mut Rng, sd: f64) -> Vec<Row> {
        design.iter().enumerate().map(|(i, cfg)| Row {
            cfg: cfg.clone(), y: [truth(cfg) + ((rng.unit() + rng.unit() + rng.unit()) - 1.5) * sd, f64::NAN, f64::NAN, f64::NAN],
            w: 1.0, sess: 1, pos: i as f64 / design.len() as f64, t: i as f64 * 5.0, tc: 0.0, budget: 0.0 }).collect()
    }
    fn joint_of(m: Model) -> Joint { Joint::new(Some(m), None, None, 0.5) }

    /// Synthetic machine: a synergy (a+b), a redundancy (c or d), a dose-response (e), a harmful knob (f), noise.
    fn truth(cfg: &Cfg) -> f64 {
        let has = |k: &str, v: &str| cfg.iter().any(|(a, b)| a == k && b == v);
        let val = |k: &str| cfg.iter().find(|(a, _)| a == k).map(|(_, b)| b.parse::<f64>().unwrap_or(0.0));
        let mut y = 0.0;
        if has("vm.a", "1") { y += 0.02; }
        if has("vm.b", "1") { y += 0.02; }
        // Sizes clear the decision cost (margin 0.03 + modesty ~0.03 per change) by a real amount.
        if has("vm.a", "1") && has("vm.b", "1") { y += 0.14; }
        if has("vm.c", "1") { y += 0.09; }
        if has("vm.d", "1") { y += 0.09; }
        if has("vm.c", "1") && has("vm.d", "1") { y -= 0.09; }
        if let Some(e) = val("cpu.e") {
            let pts = [(8.0f64, 0.0f64), (16.0, 0.06), (32.0, 0.11), (64.0, 0.06)];
            for w in pts.windows(2) {
                if e >= w[0].0 && e <= w[1].0 { let t = (e.ln() - w[0].0.ln()) / (w[1].0.ln() - w[0].0.ln()); y += w[0].1 + t * (w[1].1 - w[0].1); }
            }
        }
        if has("cpu.f", "1") { y -= 0.06; }
        y
    }

    /// A kept build (heredity, order, per objective hyperparameters + final weights + LOO stats)
    /// rebuilds the very same fit with one factorisation, and the input fingerprint sees every change.
    #[test]
    fn kept_fit_is_the_same_fit() {
        let factors = vec![fac("vm.a", "0", &["1"]), fac("vm.b", "0", &["1"]), fac("vm.c", "0", &["1"]), fac("cpu.e", "8", &["16", "32", "64"])];
        let mut rng = Rng::new(11);
        let design = initial_design(&factors, 160, &mut rng);
        let mut rows = rows_of(&design, truth, &mut rng, 0.02);
        for (i, r) in rows.iter_mut().enumerate() { r.tc = (i % 7) as f64 - 3.0; if i == 5 { r.y[0] += 0.4; } }
        let set = PhaseSet::build_screened(factors.clone(), rows.clone(), None, [None; 4], [1; 4]).unwrap();
        let a = set.fit_obj(0, None, 1).unwrap();
        let kept = PhaseSet::build_kept(factors.clone(), rows.clone(), set.space.heredity.clone(), set.space.order, set.screen).unwrap();
        assert_eq!(kept.space, set.space);
        let b = kept.refit_obj(0, &a.meta()).unwrap();
        assert_eq!(a.loglik.to_bits(), b.loglik.to_bits());
        assert_eq!(a.meta(), b.meta());
        for cfg in [vec![c("vm.a", "1"), c("vm.b", "1")], vec![c("cpu.e", "32")], vec![c("vm.c", "1"), c("cpu.e", "64"), c("vm.a", "1")]] {
            let f = Func::of(set.space.parse(&cfg, false).unwrap());
            assert_eq!(a.mean(&f).to_bits(), b.mean(&f).to_bits());
            assert_eq!(a.var(&f).to_bits(), b.var(&f).to_bits());
        }
        // Another number of observations: refused, not misread.
        let mut m = a.meta(); m.w.pop();
        assert!(kept.refit_obj(0, &m).is_none());
        let h0 = input_hash(&factors, &rows, &[None]);
        assert_eq!(h0, input_hash(&factors, &rows.clone(), &[None]));
        let mut r2 = rows.clone(); r2[3].w *= 1.0 + 1e-12;
        assert_ne!(h0, input_hash(&factors, &r2, &[None]));
        assert_ne!(h0, input_hash(&factors, &rows, &[Some(Hyper::START)]));
    }

    /// A kept fit is bound to the model code that made it: another model version or another value of
    /// one of its constants (drift, OU time, temperature prior, risk) is another key.
    #[test]
    fn kept_fit_key_carries_the_model_version_and_constants() {
        let factors = vec![fac("vm.a", "0", &["1"])];
        let rows: Vec<Row> = (0..8).map(|i| Row { cfg: if i % 2 == 0 { vec![c("vm.a", "1")] } else { Vec::new() }, y: [0.01 * i as f64, f64::NAN, f64::NAN, f64::NAN],
                                                  w: 1.0, sess: 1, pos: 0.1 * i as f64, t: i as f64, tc: 0.0, budget: 0.0 }).collect();
        let now = input_hash(&factors, &rows, &[None]);
        assert_eq!(now, input_hash_at(&model_stamp(), &factors, &rows, &[None]));
        let mut older = model_stamp(); older[..4].copy_from_slice(&(MODEL_VERSION - 1).to_le_bytes());
        assert_ne!(now, input_hash_at(&older, &factors, &rows, &[None]), "another model version");
        for at in 0..5 {
            let mut st = model_stamp();
            let o = 4 + 8 * at;
            let x = f64::from_bits(u64::from_le_bytes(st[o..o + 8].try_into().unwrap()));
            st[o..o + 8].copy_from_slice(&(x * 1.5).to_bits().to_le_bytes());
            assert_ne!(now, input_hash_at(&st, &factors, &rows, &[None]), "constant {at}");
        }
        // Before the stamp a fit of the old code read back under the new one.
        let no_stamp = input_hash_at(&[], &factors, &rows, &[None]);
        assert_ne!(now, no_stamp);
    }

    #[test]
    fn observed_budget_reduces_confounded_knob_bias() {
        let fs=vec![fac("vm.a","0",&["1"])];
        let rows:Vec<Row>=(0..60).map(|i|{
            let on=i%2==1;
            let budget=(if on{0.5}else{0.0})+(i/2%10) as f64*0.05;
            let y=if on{0.04}else{0.0};
            Row {cfg:if on{vec![c("vm.a","1")]}else{vec![]},y:[y-0.12*budget,f64::NAN,f64::NAN,f64::NAN],
                w:1.0,sess:1,pos:i as f64/60.0,t:i as f64*5.0,tc:0.0,budget}
        }).collect();
        let space=Arc::new(Space::new(fs.clone(),None,1));
        let set=PhaseSet{space:space.clone(),rows:rows.clone(),screen:[None;4]};
        let estimate=|set:&PhaseSet| {
            let f=fit(space.clone(),&set.obs(Some(0)),Some(Hyper::START),1).unwrap();
            f.mean(&Func::of(space.parse(&[c("vm.a","1")],false).unwrap()))
                - f.mean(&Func::of(space.parse(&[],false).unwrap()))
        };
        let corrected=estimate(&set);
        let mut absent=set;for row in &mut absent.rows{row.budget=0.0;}
        let naive=estimate(&absent);
        eprintln!("budget bias: corrected={:.5}, naive={:.5}",(corrected-0.04).abs(),(naive-0.04).abs());
        assert!((corrected-0.04).abs()<(naive-0.04).abs(),"corrected={corrected}, naive={naive}");
        assert_ne!(input_hash(&fs,&rows,&[None]),input_hash(&fs,&absent.rows,&[None]));
    }

    /// Heredity follows what a knob does to each objective: a knob that trades latency for throughput
    /// (+0.10 / -0.10) is as active as one that moves latency alone, and far from an inert one. The
    /// screening of the summed objectives gave the trade-off knob the inert knob's weight (both 0.45,
    /// the latency knob 1.61).
    #[test]
    fn screening_sees_trade_offs_per_objective() {
        let fs: Vec<Factor> = ["vm.trade", "vm.none", "vm.lat", "cpu.x", "cpu.y"].iter().map(|k| fac(k, "0", &["1"])).collect();
        let mut rng = Rng::new(5);
        let mut d = initial_design(&fs, 120, &mut rng);
        for _ in 0..12 { d.push(Vec::new()); }
        let rows: Vec<Row> = d.iter().enumerate().map(|(i, cf)| {
            let on = |k: &str| cf.iter().any(|(a, _)| a == k);
            let mut n = || ((rng.unit() + rng.unit() + rng.unit()) - 1.5) * 0.02;
            let lat = if on("vm.trade") { 0.10 } else { 0.0 } + if on("vm.lat") { 0.10 } else { 0.0 } + n();
            let thr = if on("vm.trade") { -0.10 } else { 0.0 } + n();
            Row { cfg: cf.clone(), y: [lat, thr, f64::NAN, f64::NAN], w: 1.0, sess: 1, pos: i as f64 / d.len() as f64, t: i as f64 * 5.0, tc: 0.0, budget: 0.0 }
        }).collect();
        let set = PhaseSet::build(fs.clone(), rows.clone()).unwrap();
        let h = &set.space.heredity;
        eprintln!("heredity per objective: {h:?}");
        assert!(h[0] > 1.0 && h[2] > 1.0, "both active knobs carry interaction prior: {h:?}");
        assert!(h[1] < 0.6 && h[0] > 2.0 * h[1], "the inert knob does not: {h:?}");
        assert!((h[0] / h[2]).max(h[2] / h[0]) < 1.7, "trade-off and single-objective knob alike: {h:?}");
        assert!(set.screen[0].is_some() && set.screen[1].is_some() && set.screen[2].is_none(), "one screening fit per measured objective");
        // The summed screening (the old one) could not tell the trade-off from nothing.
        let sp = Arc::new(Space::new(fs.clone(), None, 1));
        let tmp = PhaseSet { space: sp.clone(), rows, screen: [None; 4] };
        let sum = fit(sp.clone(), &tmp.obs(None), None, 1).unwrap().main_strength(&sp);
        let mean = sum.iter().sum::<f64>() / sum.len() as f64;
        let old: Vec<f64> = sum.iter().map(|x| (0.2 + 0.8 * x / mean).sqrt().clamp(0.35, 2.5)).collect();
        eprintln!("heredity of the summed screening: {old:?}");
        assert!(old[0] < 0.7 && old[2] > 1.4, "{old:?}");
    }

    #[test]
    fn recovers_synergy_redundancy_dose_and_harm() {
        let factors = vec![fac("vm.a", "0", &["1"]), fac("vm.b", "0", &["1"]), fac("vm.c", "0", &["1"]), fac("vm.d", "0", &["1"]),
                           fac("cpu.e", "8", &["16", "32", "64"]), fac("cpu.f", "0", &["1"]), fac("cpu.g", "0", &["1"]), fac("vm.h", "0", &["1"]),
                           fac("cpu.i", "0", &["1", "2"]), fac("vm.j", "0", &["1"])];
        let mut rng = Rng::new(7);
        let mut design = initial_design(&factors, 90, &mut rng);
        for _ in 0..12 { design.push(Vec::new()); }
        let rows = rows_of(&design, truth, &mut rng, 0.04);
        let ps = PhaseSet::build(factors.clone(), rows).unwrap();
        let m = ps.fit([1.0, 0.0, 0.0, 0.0]).unwrap();
        assert!(m.r2() > 0.3, "model explains the data: {}", m.r2());
        assert!(m.cover90() > 0.75, "calibrated intervals: {}", m.cover90());
        let joint = joint_of(m);
        let keys: Vec<String> = factors.iter().map(|f| f.key.clone()).collect();
        let cands: Vec<Vec<(String, f64)>> = factors.iter().map(|f| {
            let mut v = vec![(f.reference.clone(), 0.0)];
            for x in with_mids(&f.reference, &f.values, 1) { let cst = modest_cost(&f.reference, &x); v.push((x, cst)); }
            v
        }).collect();
        let prob = Problem::new(&joint, keys, cands, Vec::new(), RISK_Z, 0.03, Vec::new());
        let mut sel = prob.optimize(&[0; 10], &mut rng, 6);
        prob.prune(&mut sel, RISK_Z, 0.03);
        let cfg = prob.cfg(&sel);
        let on = |k: &str| cfg.iter().any(|(a, _)| a == k);
        assert!(on("vm.a") && on("vm.b"), "synergy found: {cfg:?}");
        assert!(on("vm.c") != on("vm.d"), "redundant pair keeps exactly one: {cfg:?}");
        assert!(!on("cpu.f"), "harmful knob stays off: {cfg:?}");
        assert!(!on("cpu.g") && !on("vm.h") && !on("vm.j"), "no-effect knobs stay off: {cfg:?}");
        let e: f64 = cfg.iter().find(|(k, _)| k == "cpu.e").map_or(0.0, |(_, v)| v.parse().unwrap());
        assert!((16.0..=45.0).contains(&e), "dose-response knob lands near its optimum: {cfg:?}");
        let (mu, var) = joint.eval(&cfg);
        assert!((mu - truth(&cfg)).abs() < 0.05 && var.sqrt() > 0.0 && var.sqrt() < 0.05, "mu {mu} truth {} sd {}", truth(&cfg), var.sqrt());
        // Doubt targets (decisions and interactions) and acquisition stay finite.
        let mut t = prob.targets(&sel, 0.03);
        t.extend(prob.pair_targets(&sel, 0.03, 6));
        assert!(t.iter().any(|x| x.pair.is_some()));
        let pool = prob.pool(&sel, &t, 40, &mut rng);
        let a = prob.acquisition(&t, &pool, Worth::Calls);
        assert!(!pool.is_empty() && a.iter().all(|x| x.is_finite() && *x >= 0.0));
        // A planned batch: each run once, and the first one is among the best on their own.
        for how in [Worth::Calls, Worth::Gain] {
            let one = prob.acquisition(&t, &pool, how);
            let b = plan_batch(&[(&prob, &t)], &pool, &vec![1.0; pool.len()], 3, how);
            assert!(!b.is_empty() && b.len() <= 3 && b.iter().collect::<std::collections::BTreeSet<_>>().len() == b.len(), "{b:?}");
            assert!(one[b[0]] >= 0.7 * one.iter().copied().fold(0.0, f64::max), "{how:?}: {} of {:?}", one[b[0]], one.iter().copied().fold(0.0, f64::max));
        }
        // Knowing is worth most on the edge of the call, and nothing once it is settled.
        assert!((gain_of_knowing(0.0, 1.0) - 0.39894).abs() < 1e-4 && gain_of_knowing(1.0, 1.0) < gain_of_knowing(0.5, 1.0) && gain_of_knowing(9.0, 1.0) < 1e-9);
        assert!((gain_of_knowing(-0.5, 1.0) - gain_of_knowing(0.5, 1.0)).abs() < 1e-12 && gain_of_knowing(f64::NAN, 1.0) == 0.0);
        // The report names the synergy and the overlap.
        let top = joint.idle.as_ref().unwrap().interactions(2, 6);
        let ab = top.iter().find(|i| i.label() == "vm.a=1 + vm.b=1").expect("a+b reported");
        assert!(ab.mean > 0.04 && ab.kind() == "synergy", "{ab:?}");
        let cd = top.iter().find(|i| i.label() == "vm.c=1 + vm.d=1").expect("c+d reported");
        assert!(cd.mean < -0.03 && cd.kind() == "overlap", "{cd:?}");
    }

    /// A soft-unsafe set (the memory brake stopped the ballast twice under it) is still allowed, but it
    /// pays its stability charge: a combination that gains less than the charge is left out, one that
    /// gains more is kept, and the marginal gain of its knobs carries the charge.
    #[test]
    fn soft_unsafe_sets_pay_their_charge() {
        let fs = vec![fac("vm.a", "0", &["1"]), fac("vm.b", "0", &["1"])];
        let mut rng = Rng::new(8);
        let mut d = design(&fs, 60, &mut rng, &Mix::lean(), &[]);
        for _ in 0..10 { d.push(Vec::new()); }
        let tru = |cf: &Cfg| cf.iter().map(|(k, _)| if k == "vm.a" { 0.12 } else { 0.10 }).sum::<f64>();
        let rows = rows_of(&d, tru, &mut rng, 0.01);
        let j = joint_of(PhaseSet::build(fs.clone(), rows).unwrap().fit([1.0, 0.0, 0.0, 0.0]).unwrap());
        let keys: Vec<String> = fs.iter().map(|f| f.key.clone()).collect();
        let cands = vec![vec![("0".to_string(), 0.0), ("1".to_string(), 0.0)]; 2];
        let mut p = Problem::new(&j, keys, cands, Vec::new(), RISK_Z, 0.03, Vec::new());
        let free = p.optimize(&[0, 0], &mut rng, 2);
        assert_eq!(free, vec![1, 1]);
        p.soft = vec![vec![c("vm.b", "1")]];
        p.soft_cost = -0.2;
        let sel = p.optimize(&[0, 0], &mut rng, 2);
        assert_eq!(sel, vec![1, 0], "b gains 0.10, less than its charge");
        p.soft_cost = -0.02;
        let mut sel = p.optimize(&[0, 0], &mut rng, 2);
        assert_eq!(sel, vec![1, 1], "a small charge is paid");
        let m = p.marginals(&sel);
        assert!((m[1].1 - (j.eval_diff(&p.cfg(&sel), &p.cfg(&[1, 0])).0 - 0.02)).abs() < 1e-12, "{m:?}");
        p.prune(&mut sel, RISK_Z, 0.03);
        assert_eq!(sel, vec![1, 1]);
    }

    #[test]
    fn features_interpolate_and_functionals_subtract() {
        let s = Space::new(vec![fac("cpu.x", "10", &["5", "40", "160"]), fac("cpu.y", "a", &["b", "c"])], None, 2);
        let p = |cfg: Cfg| s.parse(&cfg, true).unwrap();
        assert!(p(vec![c("cpu.x", "10")]).is_empty());
        let (p40, p160) = (p(vec![c("cpu.x", "40")]), p(vec![c("cpu.x", "160")]));
        assert_eq!((p40.0[0].1.len(), p160.0[0].1.len()), (1, 2), "thermometer coding: 160 includes the step to 40");
        let mid = p(vec![c("cpu.x", "80")]);
        assert!(mid.0[0].1[1].1 > 0.0 && mid.0[0].1[1].1 < 1.0, "a dose between measured values takes a fraction of the next step");
        assert!(s.parse(&[c("cpu.x", "500")], true).is_none() && s.parse(&[c("nope", "1")], true).is_none() && s.parse(&[c("nope", "1")], false).is_some());
        let d = sub(&Func::of(p160.clone()), &Func::of(p40));
        assert_eq!((d.0.len(), d.0[1].1), (2, -1.0));
        assert_eq!(with_mids("128", &["256".into(), "1024".into()], 1).len(), 4);
        assert_eq!(with_mids("2000", &["0".into(), "1000".into()], 1), vec!["0", "1000", "1414"], "nothing between off and a dose");
        assert_eq!(dose_dist("0", "15000"), None);
        assert!((dose_dist("64", "128").unwrap() - (129f64 / 65.0).log2()).abs() < 1e-9);
        assert!(norm_cdf(0.0) - 0.5 < 1e-6 && norm_cdf(3.0) > 0.99);
        assert!(modest_cost("1", "8") < modest_cost("1", "2"));
        assert_eq!(s.step_value(0, 1), "160");
        assert_eq!(s.step_value(0, 2), "5");
    }

    #[test]
    fn dose_midpoints_follow_the_requested_grid() {
        let levels = ["400".into()];
        assert_eq!(with_mids("284", &levels, 1), ["400", "337"]);
        assert_eq!(with_mids("284", &levels, 4), ["400", "336"]);
        assert_eq!(with_mids("284", &levels, 1000), ["400"]);
    }

    /// The symmetric-polynomial kernel equals the sum over explicit pairs and triples.
    #[test]
    fn kernel_matches_explicit_pairs_and_triples() {
        let fs: Vec<Factor> = (0..7).map(|i| fac(&format!("{}.k{i}", if i % 2 == 0 { "vm" } else { "cpu" }), "1", &["2", "4"])).collect();
        let h: Vec<f64> = (0..7).map(|i| 0.5 + 0.2 * i as f64).collect();
        let s = Space::new(fs.clone(), Some(h.clone()), 3);
        let a = s.parse(&(0..6).map(|i| (fs[i].key.clone(), if i % 3 == 0 { "4".into() } else { "2".into() })).collect::<Cfg>(), true).unwrap();
        let b = s.parse(&(1..7).map(|i| (fs[i].key.clone(), if i % 2 == 0 { "4".into() } else { "3".into() })).collect::<Cfg>(), true).unwrap();
        let k = s.kparts(&a, &b);
        // Brute force: z per shared knob.
        let mut z: Vec<(f64, u8)> = Vec::new();
        for (fa, sa) in &a.0 { if let Some((_, sb)) = b.0.iter().find(|e| e.0 == *fa) {
            let u: f64 = sa.iter().filter_map(|(st, va)| sb.iter().find(|x| x.0 == *st).map(|x| va * x.1)).sum();
            if u != 0.0 { z.push((h[*fa as usize] * u, cluster(&fs[*fa as usize].key))); }
        } }
        let (mut pin, mut px, mut tin, mut tx) = (0.0, 0.0, 0.0, 0.0);
        for i in 0..z.len() { for j in i + 1..z.len() {
            if z[i].1 == z[j].1 { pin += z[i].0 * z[j].0 } else { px += z[i].0 * z[j].0 }
            for l in j + 1..z.len() { let v = z[i].0 * z[j].0 * z[l].0; if z[i].1 == z[j].1 && z[j].1 == z[l].1 { tin += v } else { tx += v } }
        } }
        for (got, want) in [(k[1], pin), (k[2], px), (k[3], tin), (k[4], tx)] { assert!((got - want).abs() < 1e-9, "{k:?} vs {pin} {px} {tin} {tx}"); }
    }

    /// The explicit coefficients reproduce the kernel posterior mean exactly.
    #[test]
    fn coefficients_equal_kernel_mean() {
        let fs: Vec<Factor> = (0..8).map(|i| fac(&format!("{}.k{i}", if i < 4 { "vm" } else { "cpu" }), "10", &["5", "20", "40"])).collect();
        let mut rng = Rng::new(4);
        let mix = Mix { crowd: 0.4, crowd_k: (4, 7), ..Mix::lean() };
        let mut d = design(&fs, 150, &mut rng, &mix, &[]);
        for _ in 0..10 { d.push(Vec::new()); }
        let rows = rows_of(&d, |c| c.len() as f64 * 0.01, &mut rng, 0.02);
        let ps = PhaseSet::build_with(fs.clone(), rows, Some(3)).unwrap();
        let f = ps.fit_obj(0, None, 1).unwrap();
        assert!(!f.pair.is_empty() && !f.tri.is_empty());
        for cfg in [vec![c("vm.k0", "20"), c("vm.k1", "40"), c("cpu.k5", "5"), c("cpu.k6", "30")], vec![c("vm.k2", "7")]] {
            let func = ps.space.func(&cfg, true).unwrap();
            let kern: f64 = f.x.iter().zip(&f.alpha).map(|(x, a)| a * f.prior(&Func::of(x.clone()), &func)).sum();
            assert!((f.mean(&func) - kern).abs() < 1e-9, "{} vs {kern}", f.mean(&func));
        }
    }

    /// A pure three-way effect (only a+b+c together) is found once triples are in the model.
    #[test]
    fn finds_a_three_way_interaction() {
        let fs: Vec<Factor> = ["vm.a", "vm.b", "vm.c", "vm.d", "cpu.e", "cpu.f", "cpu.g", "vm.h"].iter().map(|k| fac(k, "0", &["1"])).collect();
        let tru = |c: &Cfg| { let on = |k: &str| c.iter().any(|(a, _)| a == k); (if on("vm.a") && on("vm.b") && on("vm.c") { 0.12 } else { 0.0 }) + (if on("cpu.e") { 0.03 } else { 0.0 }) };
        let mut rng = Rng::new(21);
        let mix = Mix { cluster: 0.3, cluster_k: (2, 4), spread_k: (2, 5), crowd: 0.3, crowd_k: (4, 7) };
        let mut d = design(&fs, 200, &mut rng, &mix, &[]);
        for _ in 0..16 { d.push(Vec::new()); }
        let rows = rows_of(&d, tru, &mut rng, 0.03);
        let ps = PhaseSet::build(fs.clone(), rows).unwrap();
        assert_eq!(ps.space.order, 3, "enough rows for triples");
        let m = ps.fit([1.0, 0.0, 0.0, 0.0]).unwrap();
        let tri = m.interactions(3, 3);
        assert_eq!(tri.first().map(|i| i.label()), Some("vm.a=1 + vm.b=1 + vm.c=1".to_string()), "{tri:?}");
        let j = joint_of(m);
        let all3 = vec![c("vm.a", "1"), c("vm.b", "1"), c("vm.c", "1")];
        assert!((j.mean(&all3) - 0.12).abs() < 0.04, "prediction of the triple {}", j.mean(&all3));
        assert!(j.mean(&all3[..2]).abs() < 0.05, "a pair alone is not the effect: {}", j.mean(&all3[..2]));
    }

    /// Values the log lacks come first: a knob whose value "1" ran 20 times before gets its other
    /// values until they catch up. A repeat configuration (dropped by `seen`) gives its values back,
    /// so the values stay balanced even when most draws are repeats.
    #[test]
    fn designs_fill_value_gaps_and_repeats_keep_values_balanced() {
        let fs = vec![fac("vm.a", "0", &["1", "2", "3"]), fac("vm.b", "0", &["1"]), fac("cpu.c", "0", &["1"]), fac("cpu.d", "0", &["1"])];
        let prior: Vec<Cfg> = (0..20).map(|_| vec![c("vm.a", "1")]).collect();
        let d = design(&fs, 24, &mut Rng::new(4), &Mix::lean(), &prior);
        let n = |v: &str| d.iter().filter(|cf| cf.contains(&c("vm.a", v))).count();
        assert!(n("1") * 3 < n("2").min(n("3")), "the measured value waits: 1:{} 2:{} 3:{}", n("1"), n("2"), n("3"));
        // Two knobs, few distinct configurations, many repeats: every value of the ladder still runs alike.
        let fs = vec![fac("vm.a", "0", &["1", "2", "3", "4", "5", "6"]), fac("vm.b", "0", &["1", "2"])];
        for seed in 0..12 {
            let d = design(&fs, 18, &mut Rng::new(seed), &Mix::lean(), &[]);
            let cnt: Vec<usize> = ["1", "2", "3", "4", "5", "6"].iter().map(|v| d[..d.len().min(18)].iter().filter(|cf| cf.contains(&c("vm.a", v))).count()).collect();
            let (lo, hi) = (*cnt.iter().min().unwrap(), *cnt.iter().max().unwrap());
            assert!(hi - lo <= 1, "seed {seed}: value counts {cnt:?}");
        }
    }
    #[test]
    fn designs_balance_knobs_pairs_and_grow_with_the_mix() {
        let factors: Vec<Factor> = (0..12).map(|i| fac(&format!("{}.k{i}", if i % 2 == 0 { "vm" } else { "cpu" }), "0", &["1", "2"])).collect();
        let d = initial_design(&factors, 60, &mut Rng::new(3));
        assert_eq!(d.len(), 60);
        let count = |d: &[Cfg], k: &str| d.iter().filter(|c| c.iter().any(|(a, _)| a == k)).count();
        assert!(factors.iter().all(|f| count(&d, &f.key) >= 8), "every knob gets its share");
        assert!(d.iter().any(|c| c.len() >= 2 && c.iter().all(|(k, _)| cluster(k) == 0)), "in-cluster combinations exist");
        assert!(d.iter().all(|c| c.len() <= 7));
        // Crowded mix: larger runs, and every pair of knobs meets.
        let mix = Mix { cluster: 0.25, cluster_k: (2, 6), spread_k: (4, 8), crowd: 0.35, crowd_k: (8, 10) };
        let d2 = design(&factors, 80, &mut Rng::new(5), &mix, &[]);
        assert!(d2.iter().filter(|c| c.len() >= 8).count() >= 15, "crowded runs present");
        let mut co = vec![0usize; 144];
        for c in &d2 { let ids: Vec<usize> = c.iter().map(|(k, _)| k[k.find('k').unwrap() + 1..].parse().unwrap()).collect();
                       for &a in &ids { for &b in &ids { co[a * 12 + b] += 1; } } }
        let pairs: Vec<usize> = (0..12).flat_map(|a| (a + 1..12).map(move |b| (a, b))).map(|(a, b)| co[a * 12 + b]).collect();
        assert!(*pairs.iter().min().unwrap() >= 5, "every pair co-occurs: {pairs:?}");
        // A prior that covered knob 0 heavily shifts the new design to the others.
        let prior: Vec<Cfg> = (0..40).map(|_| vec![(factors[0].key.clone(), "1".into())]).collect();
        let d3 = design(&factors, 40, &mut Rng::new(9), &Mix::lean(), &prior);
        assert!(count(&d3, &factors[0].key) < count(&d3, &factors[1].key), "gaps of earlier runs are filled first");
    }

    #[test]
    fn a_cut_score_bends_at_its_limit_only() {
        assert_eq!(cut(3.0, f64::INFINITY), 3.0);
        assert_eq!(cut_slope(3.0, f64::INFINITY), 1.0);
        for x in [0.0, 0.1, -0.3] { assert!((cut(x, CUT) - x).abs() < 1e-6 && (cut_slope(x, CUT) - 1.0).abs() < 1e-6, "{x}"); }
        for x in [0.7, 5.0] { assert!((cut(x, CUT) - CUT).abs() < 1e-6 && (cut(-x, CUT) + CUT).abs() < 1e-6 && cut_slope(x, CUT) < 1e-6, "{x}"); }
        for x in [0.44, 0.5, 0.53, -0.48] {
            let d = (cut(x + 1e-3, CUT) - cut(x - 1e-3, CUT)) / 2e-3;
            assert!((d - cut_slope(x, CUT)).abs() < 1e-3, "{x}: {d} {}", cut_slope(x, CUT));
        }
        // Short of the limit a run asks for it in full; far beyond it has nothing left to say.
        assert_eq!(cut_site(0.2, -0.5, 0.01), (1.0, -0.5));
        assert_eq!(cut_site(-0.9, -0.5, 0.01), (CUT_IDLE, -0.9));
        let (w, y) = cut_site(0.5, 0.5, 0.01);
        assert!(w > 0.3 && w < 1.0 && y > 0.5, "{w} {y}");
    }

    /// Three knobs that each reach the limit of the score or nearly do, and a small one: what they do
    /// together is the limit, not the sum, also in combinations that were never measured, and the
    /// small one keeps its size where the score can show it.
    #[test]
    fn effects_that_reach_the_limit_of_the_score_do_not_add_up_beyond_it() {
        let fs: Vec<Factor> = (0..14).map(|i| fac(&format!("vm.k{i:02}"), "0", &["1"])).collect();
        let truth = |c: &Cfg| -> f64 {
            c.iter().map(|(k, _)| match k.as_str() { "vm.k00" => -0.9, "vm.k01" => -0.6, "vm.k02" => -0.4, "vm.k03" => 0.1, _ => 0.0 }).sum::<f64>().clamp(-CUT, CUT)
        };
        let mut rng = Rng::new(11);
        let mut d = design(&fs, 90, &mut rng, &Mix::lean(), &[]);
        d.retain(|c| c.iter().filter(|(k, _)| k.as_str() < "vm.k03").count() < 3);
        for _ in 0..16 { d.push(Vec::new()); }
        rng.shuffle(&mut d);
        let rows: Vec<Row> = d.iter().enumerate().map(|(i, c)| {
            let y = (truth(c) + (rng.unit() + rng.unit() - 1.0) * 0.02).clamp(-CUT, CUT);
            let y = if truth(c) <= -CUT { -CUT } else { y };
            Row { cfg: c.clone(), y: [f64::NAN, f64::NAN, f64::NAN, y], w: 1.0, sess: 1 + i as u64 % 2, pos: i as f64 / d.len() as f64, t: i as f64 * 6.0, tc: 0.0, budget: 0.0 }
        }).collect();
        let ps = PhaseSet::build(fs.clone(), rows).unwrap();
        let f = ps.fit_obj(3, None, 1).unwrap();
        assert_eq!(f.bound, CUT);
        let func = |ks: &[usize]| ps.space.func(&ks.iter().map(|i| c(&fs[*i].key, "1")).collect::<Vec<_>>(), true).unwrap();
        for ks in [&[0][..], &[1], &[0, 1], &[0, 1, 2], &[0, 1, 2, 5, 6], &[2], &[3], &[2, 3], &[4], &[0, 3]] {
            let want = truth(&ks.iter().map(|i| c(&fs[*i].key, "1")).collect());
            assert!((f.mean(&func(ks)) - want).abs() < 0.03, "{ks:?}: {} instead of {want}", f.mean(&func(ks)));
        }
        // Between two configurations far beyond the limit there is nothing to see, and no doubt about it.
        let far = sub(&func(&[0, 1, 2]), &func(&[0, 1]));
        assert!(f.mean(&far).abs() < 1e-3 && f.var(&far).sqrt() < 0.01, "{} {}", f.mean(&far), f.var(&far).sqrt());
        // A kept fit is rebuilt bit for bit, and not without its fitted values.
        let meta = f.meta();
        let g = ps.refit_obj(3, &meta).unwrap();
        for ks in [&[1][..], &[0, 2, 3], &[3, 7]] {
            assert_eq!(f.mean(&func(ks)).to_bits(), g.mean(&func(ks)).to_bits());
            assert_eq!(f.var(&func(ks)).to_bits(), g.var(&func(ks)).to_bits());
        }
        assert!(ps.refit_obj(3, &FitMeta { y: Vec::new(), ..meta }).is_none());
    }

    /// Forty knobs, two of which do something, a few runs hit by something else: the large effect is read
    /// at nearly its size, the nil ones stay near nil, and a fit from the kept start is the same fit.
    #[test]
    fn a_large_effect_among_nil_ones_is_not_shrunk() {
        let fs: Vec<Factor> = (0..40).map(|i| fac(&format!("vm.k{i:02}"), "0", &["1"])).collect();
        let mut rng = Rng::new(5);
        let mut d = design(&fs, 160, &mut rng, &Mix::lean(), &[]);
        for _ in 0..24 { d.push(Vec::new()); }
        rng.shuffle(&mut d);
        let rows: Vec<Row> = d.iter().enumerate().map(|(i, c)| {
            let on = |k: &str| c.iter().any(|(x, _)| x == k);
            let hit = if i % 23 == 7 { -0.25 } else { 0.0 };
            let y = if on("vm.k00") { 0.15 } else { 0.0 } + if on("vm.k01") { -0.05 } else { 0.0 } + (rng.unit() + rng.unit() - 1.0) * 0.05 + hit;
            Row { cfg: c.clone(), y: [y, f64::NAN, f64::NAN, f64::NAN], w: 1.0, sess: 1, pos: i as f64 / d.len() as f64, t: i as f64 * 6.0, tc: 0.0, budget: 0.0 }
        }).collect();
        let ps = PhaseSet::build(fs.clone(), rows).unwrap();
        let f = ps.fit_obj(0, None, 1).unwrap();
        let effect = |i: usize| f.mean(&ps.space.func(&[c(&fs[i].key, "1")], true).unwrap());
        assert!((effect(0) - 0.15).abs() < 0.015, "{}", effect(0));
        assert!((effect(1) + 0.05).abs() < 0.02, "{}", effect(1));
        let nil = ((2..40).map(|i| effect(i).powi(2)).sum::<f64>() / 38.0).sqrt();
        assert!(nil < 0.006, "{nil}");
        let hit = f.w.iter().enumerate().filter(|(i, _)| i % 23 == 7).map(|(_, w)| *w).fold(0.0, f64::max);
        assert!(hit < 0.25, "a run that was hit counts little: {hit}");
        assert_eq!(ps.fit_obj(0, Some(f.start), 0).unwrap().meta(), f.meta());
    }

    /// Two segments of one session have two offsets and are left out together.
    #[test]
    fn segments_share_their_session_in_the_leave_out() {
        let s = 1_798_341_510;
        assert_eq!((segment_id(s, 0), session_of(segment_id(s, 3))), (s, s));
        let rows: Vec<Row> = [segment_id(s, 1), segment_id(s, 2), s + 900, s + 900, s + 900, s + 900].into_iter().enumerate()
            .map(|(i, sess)| Row { cfg: if i % 2 == 0 { vec![("vm.a".into(), "1".into())] } else { Vec::new() }, y: [0.1, f64::NAN, f64::NAN, f64::NAN], w: 1.0, sess, ..Default::default() }).collect();
        let set = PhaseSet::build_screened(vec![Factor { key: "vm.a".into(), reference: "0".into(), values: vec!["1".into()] }], rows, None, [None; 4], [0; 4]).unwrap();
        let obs = set.obs(Some(0));
        assert!(obs[0].sess != obs[1].sess && obs[0].whole == obs[1].whole, "{obs:?}");
        assert!(obs[2].sess == obs[3].sess && obs[2].whole != obs[0].whole);
    }

    /// A session whose reference runs credibly scatter more counts less; a handful of references
    /// that differ by chance do not; a misspecified model widens its own intervals.
    /// The acquisition scores what a run would observe: a heat-soaked run of the same knobs is another
    /// experiment than a cool one, and per-objective effects of a trade-off knob are visible on their own.
    #[test]
    fn acquisition_sees_the_runs_heat_state_and_objectives_stand_alone() {
        let fs = vec![fac("cpu.a", "0", &["1"]), fac("cpu.b", "0", &["1"]), fac("ctx.heat", "cool", &["hot"])];
        let mut rng = Rng::new(3);
        let mut d = design(&fs, 60, &mut rng, &Mix::lean(), &[]);
        for _ in 0..10 { d.push(Vec::new()); }
        let rows: Vec<Row> = d.iter().enumerate().map(|(i, c)| {
            let on = |k: &str| c.iter().any(|(x, _)| x == k);
            let mut n = || (rng.unit() - 0.5) * 0.02;
            Row { cfg: c.clone(), y: [if on("cpu.a") { 0.10 } else { 0.0 } + n(), if on("cpu.a") { -0.10 } else { 0.0 } + if on("ctx.heat") { -0.05 } else { 0.0 } + n(), f64::NAN, f64::NAN],
                  w: 1.0, sess: 1, pos: i as f64 / d.len() as f64, t: i as f64 * 7.0, tc: 0.0, budget: 0.0 }
        }).collect();
        let m = PhaseSet::build(fs, rows).unwrap().fit([1.0, 1.0, 0.0, 0.0]).unwrap();
        let mut j = joint_of(m);
        let a = vec![c("cpu.a", "1")];
        // The weighted utility of the trade-off is ~0; each objective on its own is measured clearly.
        let (mu, var) = j.eval_diff(&a, &[]);
        let (ml, vl) = j.eval_diff_obj(&a, &[], 0).unwrap();
        assert!(mu.abs() < 2.0 * var.sqrt() && ml > 5.0 * vl.sqrt(), "{mu} {var} {ml} {vl}");
        let (em,ev)=j.eval_seen_obj(&a,&[],0).unwrap();
        assert!(em>=ml && em<=2.0*ml+1e-12 && ev>=vl && ev<=2.0*vl+1e-12);
        assert!((em/ml-ev/vl).abs()<1e-9, "coherent mean and variance correction");
        assert_eq!(j.eval_diff_obj(&a,&[],0),Some((ml,vl)), "posterior unchanged");
        assert!(j.eval_seen_obj(&a,&[],2).is_none(), "missing objective stays missing");
        assert_eq!(j.eval_seen_obj(&a,&a,0),Some((0.0,0.0)));
        j.ctxs = vec![(0.5, Vec::new()), (0.5, vec![c("ctx.heat", "hot")])];
        let keys = vec!["cpu.a".to_string(), "cpu.b".to_string()];
        let cands = vec![vec![("0".to_string(), 0.0), ("1".to_string(), -0.02)]; 2];
        let p = Problem::new(&j, keys, cands, Vec::new(), RISK_Z, 0.03, Vec::new());
        // A doubt target with a real spread (an interaction of a and b nobody measured much).
        let t = p.pair_targets(&[0, 0], 0.0, 1);
        let s = p.acquisition(&t, &[vec![c("cpu.a", "1"), c("cpu.b", "1")], vec![c("cpu.a", "1"), c("cpu.b", "1"), c("ctx.heat", "hot")]], Worth::Calls);
        assert!(s.iter().all(|x| x.is_finite() && *x >= 0.0), "{s:?}");
        // What the two runs would teach differs. (Read from the variance they take away: the interaction is
        // nil and the fit knows it well, so the chance of a wrong call moves by less than its integration grid.)
        let learned = |heat: Cfg| p.shrink(&t, &[vec![c("cpu.a", "1"), c("cpu.b", "1")], heat].concat())[0];
        let (cool, hot) = (learned(Vec::new()), learned(vec![c("ctx.heat", "hot")]));
        assert!(cool > 0.0 && hot > 0.0 && (cool / hot - 1.0).abs() > 1e-3, "{cool} {hot}");
    }
    /// The search scores on borrowed keys and precomputed context terms: the same bits as scoring
    /// the owned configuration through the public functionals, with and without a context mixture,
    /// a fixed context knob, an unsafe pair and a soft-unsafe value.
    #[test]
    fn borrowed_scores_match_the_owned_configuration() {
        let fs = vec![fac("cpu.a", "0", &["1", "2"]), fac("cpu.b", "0", &["1"]), fac("ctx.heat", "cool", &["hot"])];
        let mut rng = Rng::new(5);
        let d = design(&fs, 60, &mut rng, &Mix::lean(), &[]);
        let rows: Vec<Row> = d.iter().enumerate().map(|(i, c)| {
            let on = |k: &str| c.iter().any(|(x, _)| x == k);
            let mut n = || (rng.unit() - 0.5) * 0.02;
            Row { cfg: c.clone(), y: [if on("cpu.a") { 0.10 } else { 0.0 } + if on("cpu.b") && on("ctx.heat") { -0.04 } else { 0.0 } + n(), n(), f64::NAN, f64::NAN],
                  w: 1.0, sess: 1, pos: i as f64 / d.len() as f64, t: i as f64 * 7.0, tc: 0.0, budget: 0.0 }
        }).collect();
        let m = PhaseSet::build(fs, rows).unwrap().fit([1.0, 1.0, 0.0, 0.0]).unwrap();
        let mut j = joint_of(m);
        for ctxs in [Vec::new(), vec![(0.5, Vec::new()), (0.0, vec![c("ctx.heat", "hot")]), (0.5, vec![c("ctx.heat", "hot")])]] {
            j.ctxs = ctxs;
            let keys = vec!["cpu.a".to_string(), "cpu.b".to_string()];
            let cands = vec![vec![("0".to_string(), 0.0), ("1".to_string(), -0.02), ("2".to_string(), -0.03)], vec![("0".to_string(), 0.0), ("1".to_string(), -0.02)]];
            let mut p = Problem::new(&j, keys, cands, vec![c("ctx.heat", "hot")], RISK_Z, 0.03, vec![vec![c("cpu.a", "2"), c("cpu.b", "1")]]);
            p.soft = vec![vec![c("cpu.a", "1")]];
            p.soft_cost = -0.01;
            for sel in [[0, 0], [1, 0], [2, 0], [0, 1], [1, 1], [2, 1]] {
                for kappa in [0.0, RISK_Z] {
                    let cfg = p.cfg(&sel);
                    let owned = if p.violates(&cfg) { f64::NEG_INFINITY } else {
                        let (m, v) = if kappa == 0.0 { (j.mean(&cfg), 0.0) } else { j.eval(&cfg) };
                        m - kappa * v.sqrt() + p.cost(&sel) + p.soft_of(&cfg)
                    };
                    assert_eq!(p.score(&sel, kappa).to_bits(), owned.to_bits(), "{sel:?} {kappa} {}", j.ctxs.len());
                }
            }
            assert_eq!(p.score(&[2, 1], 0.0), f64::NEG_INFINITY);
        }
    }
    /// A stray run keeps its low weight and does not set the noise. The second round used to judge it
    /// by the variance its own low weight had widened, and gave the full weight back.
    #[test]
    fn a_stray_run_stays_down_weighted() {
        let mut rng = Rng::new(23);
        let fs: Vec<Factor> = ["vm.a", "vm.b", "cpu.c", "cpu.d"].iter().map(|k| fac(k, "0", &["1"])).collect();
        let d = design(&fs, 100, &mut rng, &Mix::lean(), &[]);
        let tru = |c: &Cfg| if c.iter().any(|(k, _)| k == "vm.a") { 0.1 } else { 0.0 };
        let mut rows = rows_of(&d, tru, &mut rng, 0.01);
        let stray = |i: usize| i % 20 == 7;
        for (i, r) in rows.iter_mut().enumerate() { if stray(i) { r.y[0] += if i % 40 == 7 { 0.15 } else { -0.15 }; } }
        let fit = PhaseSet::build(fs, rows.clone()).unwrap().fit_obj(0, None, 1).unwrap();
        assert_eq!(fit.w.len(), rows.len());
        for (i, w) in fit.w.iter().enumerate() { assert!(if stray(i) { *w < 0.2 } else { *w > 0.3 }, "run {i}: weight {w}"); }
        assert!(fit.sigma() < 0.015, "the noise of the other runs: {}", fit.sigma());
    }
    /// A misspecified fit widens its variances by `var_scale`; what one more run would teach must be
    /// widened the same way. Running the target configuration itself is the textbook case: the
    /// variance after one observation is var * s² / (s² + var). With only the target's own variance
    /// scaled (the run's predictive variance and the covariance not), the shrink was wrong by the
    /// scale; and the expected drop in the chance of a wrong call is positive, largest for the run that
    /// measures the contrast, and never more than the chance itself.
    #[test]
    fn one_more_run_is_judged_with_the_fits_own_calibration() {
        let mut rng = Rng::new(17);
        // Same stream as `noisy_sessions_weigh_less_and_misfit_widens_intervals` (its misfit case).
        for _ in 0..(4 * 40 + 5) * 6 { rng.unit(); }
        let fs: Vec<Factor> = ["vm.a", "vm.b", "cpu.c", "cpu.d"].iter().map(|k| fac(k, "0", &["1"])).collect();
        let tru = |c: &Cfg| { let on = |k: &str| c.iter().any(|(a, _)| a == k); if on("vm.a") && on("vm.b") { 0.3 } else { 0.0 } };
        let mut d = design(&fs, 160, &mut rng, &Mix { cluster: 0.5, cluster_k: (2, 3), spread_k: (1, 3), crowd: 0.0, crowd_k: (2, 3) }, &[]);
        for _ in 0..20 { d.push(Vec::new()); }
        let rows = rows_of(&d, tru, &mut rng, 0.01);
        let ps = PhaseSet::build_with(fs.clone(), rows, Some(1)).unwrap();
        let mut fit = Arc::try_unwrap(ps.fit_obj(0, None, 2).unwrap()).expect("one owner");
        fit.var_scale = 1.5; // the calibration a fit can ask for, whatever this one did
        let fit = Arc::new(fit);
        let m = Model::new(ps.space.clone(), [Some(fit.clone()), None, None, None], [1.0, 0.0, 0.0, 0.0]).unwrap();
        let j = joint_of(m.clone());
        let keys: Vec<String> = fs.iter().map(|f| f.key.clone()).collect();
        let cands = vec![vec![("0".to_string(), 0.0), ("1".to_string(), 0.0)]; 4];
        let p = Problem::new(&j, keys, cands, Vec::new(), RISK_Z, 0.03, Vec::new());
        let cfg = vec![c("vm.a", "1"), c("cpu.c", "1")];
        let func = j.feats_raw(&cfg, 0);
        let (mean, var, proj) = m.post(&func);
        let sd = var.sqrt();
        let t = Target { i: 0, alt: 1, pair: None, mean, sd, pwrong: norm_cdf(-(mean - 0.03).abs() / sd), margin: 0.03, func, proj };
        let s2 = fit.sigma().powi(2);
        let after = var - p.shrink(std::slice::from_ref(&t), &cfg)[0];
        let want = var * s2 / (s2 + var);
        assert!((after - want).abs() < 1e-9 * (1.0 + want), "after {after} want {want} (var {var}, scale {})", fit.var_scale);
        // The unscaled run terms gave another answer: the bug this replaces.
        let raw = var / fit.var_scale;
        let old_after = var - raw * raw / (s2 + raw);
        assert!((old_after - want).abs() > 1e-3 * want, "{old_after} vs {want}");
        // Expected drop of a wrong call: positive, at most the chance itself; a run that measures
        // the contrast is worth more than one that does not touch it.
        let a = p.acquisition(std::slice::from_ref(&t), &[cfg.clone(), vec![c("cpu.d", "1")]], Worth::Calls);
        assert!(a[0] > 0.0 && a[0] <= t.pwrong + 1e-12 && a[0] > a[1], "{a:?} (pwrong {})", t.pwrong);
        // A contrast right on its margin (pwrong 0.5) still gains from a run (preposterior mean move).
        let on = Target { mean: 0.03, pwrong: 0.5, ..t };
        assert!(on.pwrong_after(on.sd * on.sd * 0.25) < 0.45);
    }
    #[test]
    fn noisy_sessions_weigh_less_and_misfit_widens_intervals() {
        let mut rng = Rng::new(17);
        let gauss = |rng: &mut Rng| (0..6).map(|_| rng.unit()).sum::<f64>() - 3.0;
        let mut refs: Vec<(u64, f64)> = Vec::new();
        for s in 0..4u64 { for _ in 0..40 { refs.push((s, 0.01 * gauss(&mut rng) * if s == 3 { 3.0 } else { 1.0 })); } }
        for _ in 0..5 { refs.push((9, 0.02 * gauss(&mut rng))); }
        let f = session_noise_factors(refs.into_iter());
        assert!(f[&3] < 0.3, "40 references at 3x the scatter: {f:?}");
        assert!((0..3).all(|s| f[&s] > 0.8), "typical sessions keep their weight: {f:?}");
        assert!(f[&9] > 0.6, "5 references are not enough to condemn a session: {f:?}");
        assert!(session_noise_factors([(1u64, 0.1), (1, 0.2)].into_iter()).is_empty());
        // Truth has a pure pair effect; a mains-only model cannot express it and must say so.
        let fs: Vec<Factor> = ["vm.a", "vm.b", "cpu.c", "cpu.d"].iter().map(|k| fac(k, "0", &["1"])).collect();
        let tru = |c: &Cfg| { let on = |k: &str| c.iter().any(|(a, _)| a == k); if on("vm.a") && on("vm.b") { 0.3 } else { 0.0 } };
        let mut d = design(&fs, 160, &mut rng, &Mix { cluster: 0.5, cluster_k: (2, 3), spread_k: (1, 3), crowd: 0.0, crowd_k: (2, 3) }, &[]);
        for _ in 0..20 { d.push(Vec::new()); }
        let rows = rows_of(&d, tru, &mut rng, 0.01);
        let mains = PhaseSet::build_with(fs.clone(), rows.clone(), Some(1)).unwrap().fit_obj(0, None, 2).unwrap();
        let pairs = PhaseSet::build_with(fs, rows, Some(2)).unwrap().fit_obj(0, None, 2).unwrap();
        // The misfit shows in the noise or in the scale; both widen the intervals, which then hold.
        let spread = |f: &Fit| f.sigma() * f.var_scale.sqrt();
        assert!(spread(&mains) > 0.05 && spread(&mains) > 8.0 * spread(&pairs), "misspecified: {} vs {}", spread(&mains), spread(&pairs));
        assert!(mains.cover90 > 0.85, "misspecified: {}", mains.cover90);
        assert!(pairs.var_scale < 1.15, "well specified: {}", pairs.var_scale);
    }

    /// Experimental sample must remain stable and retain both reference and changed runs.
    #[test]
    fn coarse_search_sampling_keeps_sessions_and_references_deterministically() {
        let obs: Vec<Obs> = (0..600).map(|i| Obs {
            x: if i % 3 == 0 { PCfg::default() } else { PCfg(vec![(0, vec![(0, 1.0)])]) },
            sess: i % 8, whole: i % 8, pos: i as f64 / 600.0, t: i as f64,
            w: 1.0 + (i % 7) as f64 / 10.0, y: 0.01 * i as f64, tc: 0.0, budget: 0.0, lim: 0.0 }).collect();
        let first = coarse_observations(&obs, 80);
        let second = coarse_observations(&obs, 80);
        assert_eq!(first.len(), 80);
        assert_eq!(first.iter().map(|r| r.t).collect::<Vec<_>>(), second.iter().map(|r| r.t).collect::<Vec<_>>());
        for session in 0..8 {
            assert!(first.iter().any(|r| r.sess == session && r.x.is_empty()));
            assert!(first.iter().any(|r| r.sess == session && !r.x.is_empty()));
        }
    }

    /// Fit time at the size of a large calibration (`cargo test --release -- --ignored --nocapture perf`).
    #[test]
    #[ignore]
    fn perf_realistic_size() {
        let factors: Vec<Factor> = (0..46).map(|i| {
            let key = format!("{}.k{i}", if i % 2 == 0 { "vm" } else { "cpu" });
            if i % 3 == 0 { fac(&key, "10", &["5", "20", "40", "80"]) } else { fac(&key, "a", &["b", "c"]) }
        }).collect();
        for (n, mix) in [(240, Mix::lean()), (600, Mix { cluster: 0.3, cluster_k: (2, 5), spread_k: (4, 9), crowd: 0.25, crowd_k: (8, 16) }),
                         (1000, Mix { cluster: 0.25, cluster_k: (2, 6), spread_k: (4, 10), crowd: 0.35, crowd_k: (10, 23) })] {
            let mut rng = Rng::new(9);
            let d = design(&factors, n, &mut rng, &mix, &[]);
            let rows: Vec<Row> = d.iter().enumerate().map(|(i, c)| Row { cfg: c.clone(), y: [rng.unit() * 0.1, rng.unit() * 0.1, f64::NAN, 0.0], w: 1.0,
                sess: (i / 200) as u64, pos: (i % 200) as f64 / 200.0, t: i as f64 * 6.0, tc: 0.0, budget: 0.0 }).collect();
            let t = std::time::Instant::now();
            let ps = PhaseSet::build(factors.clone(), rows).unwrap();
            let t1 = t.elapsed();
            let f0 = ps.fit_obj(0, None, 1).unwrap();
            let t2 = t.elapsed();
            let f1 = ps.fit_obj(1, Some(f0.start), 0).unwrap();
            let t3 = t.elapsed();
            let m = Model::new(ps.space.clone(), [Some(f0), Some(f1), None, None], [1.0, 0.6, 0.0, 0.0]).unwrap();
            let j = Joint::new(None, Some(m), None, 0.5);
            let cfg: Cfg = d[3].clone();
            let t4 = std::time::Instant::now();
            let mut acc = 0.0;
            for _ in 0..2000 { acc += j.mean(&cfg); }
            let t5 = t4.elapsed();
            for _ in 0..50 { acc += j.eval(&cfg).1; }
            eprintln!("rows {n} order {} | build {t1:?} | fit+search {:?} | refit fixed {:?} | 2000 means {t5:?} | 50 vars {:?} ({acc:.3})",
                      ps.space.order, t2 - t1, t3 - t2, t4.elapsed() - t5);
        }
    }

    /// Where a phase fit's time goes, and what a cache or a worker pool could save at most.
    #[test]
    #[ignore]
    fn perf_shares() {
        let factors: Vec<Factor> = (0..46).map(|i| fac(&format!("{}.k{i}", if i % 2 == 0 { "vm" } else { "cpu" }), "a", &["b", "c"])).collect();
        for n in [240, 600, 1000] {
            let mut rng = Rng::new(9);
            let rows: Vec<Row> = design(&factors, n, &mut rng, &Mix::lean(), &[]).into_iter().enumerate().map(|(i, cfg)| Row { cfg,
                y: std::array::from_fn(|_| rng.unit() * 0.1), w: 1.0, sess: (i * 8 / n) as u64, pos: 0.5, t: i as f64 * 6.0, tc: 0.0, budget: 0.0 }).collect();
            let ps = PhaseSet::build(factors.clone(), rows).unwrap();
            let obs = ps.obs(Some(0));
            // The best of three: what the step costs, not what else the machine did.
            let best = |f: &dyn Fn()| (0..3).map(|_| { let t = std::time::Instant::now(); f(); t.elapsed().as_secs_f64() * 1e3 }).fold(f64::MAX, f64::min);
            let full = ps.fit_obj(0, None, 1).unwrap();
            let t_full = best(&|| { ps.fit_obj(0, None, 1); });
            let t_known = best(&|| { fit_core(ps.space.clone(), &obs, None, 0, Some(&full.meta())); });
            let t_kernel = best(&|| { kernel_parts_in(&ps.space, &obs, None); });
            let mut k = vec![0.0; obs.len() * obs.len()];
            for i in 0..obs.len() { for j in 0..=i { k[i * obs.len() + j] = full.l[lower_offset(i) + j]; } }
            let alpha: Vec<f64> = obs.iter().map(|o| o.y).collect();
            let t_loso = best(&|| { loso(&k, obs.len(), &alpha, &obs, &obs.iter().map(|o| o.y).collect::<Vec<_>>(), 0.0); });
            // A positive definite matrix of the same size, factorised from scratch.
            let spd: Vec<f64> = (0..k.len()).map(|q| { let (i, j) = (q / obs.len(), q % obs.len()); if i == j { 2.0 } else { 1.0 / (1.0 + i.abs_diff(j) as f64) } }).collect();
            let t_chol = best(&|| { assert!(chol(&mut spd.clone(), obs.len())); });
            eprintln!("rows {n}: full fit {t_full:.1} ms (kernels {t_kernel:.1}, one factorisation {t_chol:.1}, left-out sessions {t_loso:.1}), kept hyperparameters {t_known:.1} ms");
        }
        let t = std::time::Instant::now();
        for _ in 0..1000 { crate::par::map(crate::par::threads(), |i| i); }
        eprintln!("an empty parallel section on {} threads: {:.0} us", crate::par::threads(), t.elapsed().as_secs_f64() * 1e3);
    }
}
