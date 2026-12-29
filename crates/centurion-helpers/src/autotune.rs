//! Autotune: profiles the machine and derives an Optimizations preset for one
//! of four goals (power saving, gaming, throughput, optimal desktop).
//!
//! Stages (pure where it matters, so every rule is testable without sysfs):
//!   1. [`Profile::gather`]  hardware / kernel facts, live values, evidence
//!    (vmstat, PSI) and the disk's sustained write rate.
//!   2. [`decide_weighted`]  two kinds of rules:
//!        * structural rules: topology/driver facts that have one right answer
//!          (pstate mode, CCD roles, amdgpu DPM auto, bring a parked CCD back);
//!        * scored knobs: every knob with a real trade-off is a set of candidate
//!          values, each with an effect vector over five objectives
//!          (latency, throughput, power, memory footprint, stability risk);
//!          the storage weight says how much the I/O objectives measured by
//!          centurion-calibrate's IO phase count for the goal.
//!          U = sum(w_o * effect_o) - MODESTY * deviation; the reference
//!          ("leave it", or the kernel default) wins unless a candidate beats
//!          it by MARGIN. Effects are ordinal estimates from kernel docs and
//!          measured evidence, never "bigger is better": every non-reference
//!          candidate carries a documented cost.
//!   3. [`enforce`]          hard constraints no weight can buy: dirty pair
//!    ordering, THP/mTHP/max_ptes_none, watermark and
//!    reserve envelopes, EPP vs governor, boot params.
//!   4. [`autotune_with`]    tune::validate + [`audit`] + availability filter.
//!
//! [`audit`] also checks presets/scenes written by older versions (int32-
//! wrapped dirty limits etc.); tune-helper refuses values it rejects, and
//! [`guard_verdict`] is the rollback rule of the post-apply pressure guard.
//! Reasoning per knob: docs/AUTOTUNE.md.

use crate::calib;
use crate::model;
use crate::defaults;
use crate::iorate;
use crate::tune;
use crate::workload::{self, Relation};
use serde_json::{json, Map, Value};
use std::cell::RefCell;
use std::collections::{BTreeMap, BTreeSet};
use std::path::Path;

const MIB: u64 = 1 << 20;
const GIB: u64 = 1 << 30;
/// Cost per unit of deviation from the reference ("be modest").
const MODESTY: f64 = 0.10;
/// A candidate must beat the reference by this much to be written.
pub const MARGIN: f64 = 0.016;
/// MARGIN and MODESTY of the joint pass, which weighs measured values instead of estimates. With the
/// two above, a measured knob needed a gain of about 6 % and many small ones were lost one by one.
/// Chosen on calsim (`joint_thresholds`). 0.016 against 0.02 on its four machines: 198 changes instead of
/// 183, 2.4 % more true gain, 2 of the changes harmful instead of none, none where nothing had an effect.
pub const JOINT_MARGIN: f64 = 0.016;
/// Bounds shared by the request, CLI, calibration options and GUI. A positive
/// floor avoids treating a tie as a win; the upper bound is a conservative opt-out.
pub const MIN_MARGIN: f64 = 0.001;
pub const MAX_MARGIN: f64 = 0.200;

pub fn valid_margin(n: f64) -> bool { n.is_finite() && (MIN_MARGIN..=MAX_MARGIN).contains(&n) }

/// Request-local decision thresholds. They are intentionally not part of the
/// model fit or calibration acquisition settings (SEARCH_AT).
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct DecisionMargins { estimate: f64, measured: f64 }

impl Default for DecisionMargins {
    fn default() -> Self { Self { estimate: MARGIN, measured: JOINT_MARGIN } }
}

impl DecisionMargins {
    pub fn parse(v: &Value) -> Result<Self, String> {
        if v.is_null() { return Ok(Self::default()); }
        let o = v.as_object().ok_or("margins must be an object")?;
        let mut m = Self::default();
        for (key, value) in o {
            let n = value.as_f64().filter(|x| valid_margin(*x))
                .ok_or_else(|| format!("invalid {key} margin: expected a number from {MIN_MARGIN} to {MAX_MARGIN}"))?;
            match key.as_str() {
                "estimate" => m.estimate = n,
                "measured" => m.measured = n,
                _ => return Err(format!("unknown decision margin {key}")),
            }
        }
        Ok(m)
    }
    pub fn to_json(self) -> Value { json!({"estimate": self.estimate, "measured": self.measured}) }
    fn for_measurement(self, measured: bool) -> f64 { if measured { self.measured } else { self.estimate } }
}
pub const JOINT_MODESTY: f64 = 0.05;
/// How many times the margin a setting has to win by when the goal's workloads touch it only on the side
/// (`workload::Relation::Indirect`). Chosen by judgement, not fitted.
pub const INDIRECT_FACTOR: f64 = 2.0;
/// A single-setting measurement speaks against the workload table from this much evidence on (runs, see `Measured::evidence`).
const RELIABLE_RUNS: f64 = 2.0;
/// Stability cost (x the stability weight) of a configuration holding a soft-unsafe combination: the
/// calibration's memory brake stopped its load twice under it (`calib::Calibration::note_brake`). Half the
/// largest field-stability charge: a warning sign under artificial pressure, not a crash.
const SOFT_UNSAFE_COST: f64 = -0.25;
/// Family-wise entry threshold for the value × objective contrasts of one knob.
/// Keep the existing 3 % level and count insufficient modelled contrasts in the family.
const SEEN_ALPHA: f64 = 0.03;
/// A well-supported knob can retain a matching previous verdict just below the entry threshold.
const SEEN_HYST: f64 = 0.3;
const SEEN_METHOD: &str = "conditional_contrast_v1";
/// Head start of a change in effect in the joint pass (`model::favour_incumbent`): it does not pay
/// the margin again on every run.
pub const INCUMBENT: f64 = JOINT_MARGIN;
/// A value a rule chose leaves the joint decision only when the model puts it this many
/// standard deviations below the reference.
const KEEP_Z: f64 = 1.0;
/// Largest integer the GUI's JSON layer (double) carries exactly.
pub const JSON_SAFE_INT: i64 = 1 << 53;

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum Goal { PowerSave, Gaming, Throughput, Desktop }

impl Goal {
    pub const ALL: [Goal; 4] = [Goal::PowerSave, Goal::Gaming, Goal::Throughput, Goal::Desktop];
    pub fn parse(s: &str) -> Option<Goal> {
        match s.to_ascii_lowercase().replace(['-', '_', ' '], "").as_str() {
            "powersave" | "powersaving" | "power" | "battery" => Some(Goal::PowerSave),
            "gaming" | "game" | "latency" => Some(Goal::Gaming),
            "throughput" | "barethroughput" | "compute" => Some(Goal::Throughput),
            "desktop" | "optimaldesktop" | "balanced" => Some(Goal::Desktop),
            _ => None,
        }
    }
    pub fn key(self) -> &'static str {
        match self { Goal::PowerSave => "powersave", Goal::Gaming => "gaming", Goal::Throughput => "throughput", Goal::Desktop => "desktop" }
    }
    pub fn label(self) -> &'static str {
        match self {
            Goal::PowerSave => "Power saving",
            Goal::Gaming => "Gaming (latency + throughput)",
            Goal::Throughput => "Bare throughput",
            Goal::Desktop => "Optimal desktop",
        }
    }
    /// Preset name (valid for centurion-gamemode / the GUI: letters, digits, space _ - .).
    pub fn preset_name(self) -> &'static str {
        match self { Goal::PowerSave => "Auto Power saving", Goal::Gaming => "Auto Gaming",
                     Goal::Throughput => "Auto Throughput", Goal::Desktop => "Auto Desktop" }
    }
}

/// A preset name Autotune writes ("Auto Gaming", …).
pub fn is_auto_preset(name: &str) -> bool { Goal::ALL.iter().any(|g| g.preset_name() == name) }

/// Objective weights. The goal gives the defaults; the user (GUI / CLI /
/// scene) may override each one. Stability never drops below 0.5: weights
/// shift trade-offs, hard constraints are not for sale.
///
/// `storage` is a relevance, not an objective: the calibrated I/O knobs (Storage rows, dirty
/// window) are measured by their own benchmark suite, whose latency / throughput / power /
/// footprint are weighed with the four weights above times `storage`. 0 = storage does not
/// matter for this goal (the I/O knobs keep their rule-based values), 1 = an I/O effect counts
/// as much as the same CPU/memory effect. The defaults follow what each goal waits on: a game
/// streams assets but is mostly CPU/GPU-bound, a desktop waits on saves and launches, bulk work
/// moves data.
///
/// `load` is the other relevance: the share (0..1) the loaded-machine measurements (memory
/// held down and fragmented, half the CPUs busy) get against the quiet-machine ones when a
/// knob was calibrated in both phases. 0 = judge every knob by what it does on an idle
/// machine, 1 = only by what it does when memory and CPUs are short. Per goal by default
/// (throughput 0.7, gaming 0.6, desktop 0.4, power saving 0.2).
///
/// `heat` (0..1) is the share of the time the goal runs heat-soaked: how much the calibration's
/// pre-heated runs (every CPU busy for a while first: boost headroom spent, leakage up, fans
/// spun up) count against the cool ones. A game or a build runs for an hour; a desktop rarely
/// heats up. Only knobs whose effect the calibration measured in both states are moved by it.
///
/// `budget` (0..1) is the relevance of the CPU-GPU power budget: on a laptop whose GPU takes
/// what the CPU leaves (NVIDIA Dynamic Boost), a watt the CPU saves in a GPU-bound game becomes
/// GPU clock. At 1 the CPU's power objective is credited as throughput by the measured (or, until
/// `centurion-calibrate --gpu-coupling` ran, the firmware-derived) coupling; 0 = power is only heat and
/// battery. Used by the gaming goal, and only when the machine has a dGPU with Dynamic Boost.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Weights { pub latency: f64, pub throughput: f64, pub power: f64, pub footprint: f64, pub stability: f64, pub storage: f64, pub load: f64,
                     pub heat: f64, pub budget: f64 }

impl Weights {
    pub const KEYS: [&'static str; 9] = ["latency", "throughput", "power", "footprint", "stability", "storage", "load", "heat", "budget"];
    pub fn for_goal(g: Goal) -> Weights {
        let load = calib::load_share(g.key());
        let w = |latency, throughput, power, footprint, storage, heat, budget| Weights { latency, throughput, power, footprint, stability: 1.0, storage, load, heat, budget };
        match g {
            Goal::Gaming => w(1.0, 0.6, 0.15, 0.4, 0.5, 0.5, 1.0),
            Goal::Desktop => w(0.7, 0.3, 0.7, 0.6, 0.6, 0.15, 0.0),
            Goal::Throughput => w(0.2, 1.0, 0.2, 0.5, 0.7, 0.6, 0.0),
            Goal::PowerSave => w(0.2, 0.1, 1.0, 0.5, 0.4, 0.0, 0.0),
        }
    }
    /// {"latency": 1.2, ...}; unknown keys and non-numbers are ignored.
    pub fn with_overrides(mut self, v: &Value) -> Weights {
        let Some(o) = v.as_object() else { return self };
        for (k, x) in o {
            let Some(n) = x.as_f64().filter(|n| n.is_finite()) else { continue };
            let n = n.clamp(0.0, 3.0);
            match k.as_str() {
                "latency" => self.latency = n, "throughput" => self.throughput = n, "power" => self.power = n,
                "footprint" => self.footprint = n, "stability" => self.stability = n.max(0.5), "storage" => self.storage = n,
                "load" => self.load = n.min(1.0), "heat" => self.heat = n.min(1.0), "budget" => self.budget = n.min(1.0), _ => {}
            }
        }
        self
    }
    pub fn to_json(&self) -> Value {
        json!({"latency": self.latency, "throughput": self.throughput, "power": self.power,
               "footprint": self.footprint, "stability": self.stability, "storage": self.storage, "load": self.load,
               "heat": self.heat, "budget": self.budget})
    }
    /// The goal's weights leaned towards what this machine's own history shows (`Evidence`
    /// long-run stall shares, kept across boots): a machine that regularly stalls on memory
    /// values footprint more, one that waits on its disk values the storage measurements more,
    /// one whose tasks often wait for a CPU is judged more by the loaded-machine phase. Each
    /// moves by at most half, only upwards, and only with at least five hours of history;
    /// a weight the user sets (see `with_overrides`) replaces the adapted one. Returns the
    /// weights and one note per change.
    pub fn adapted(mut self, e: &Evidence) -> (Weights, Vec<(&'static str, String)>) {
        let mut notes = Vec::new();
        if e.history_hours() < 5.0 { return (self, notes); }
        let h = e.history_hours();
        let lean = |share: Option<f64>, full: f64| share.map_or(0.0, |s| (s / full).min(1.0) * 0.5);
        let m = lean(e.mem_stall_share, 1.0);
        if m >= 0.05 {
            let old = self.footprint;
            self.footprint = round2((old * (1.0 + m)).min(3.0));
            notes.push(("footprint", format!("Weights: footprint {old:.2} -> {:.2}: tasks on this machine stalled on memory {:.2} % of {h:.0} h of recorded uptime.", self.footprint, e.mem_stall_share.unwrap_or(0.0))));
        }
        let i = lean(e.io_stall_share, 4.0);
        if i >= 0.05 {
            let old = self.storage;
            self.storage = round2((old * (1.0 + i)).min(3.0));
            notes.push(("storage", format!("Weights: storage relevance {old:.2} -> {:.2}: tasks waited on I/O {:.2} % of {h:.0} h of recorded uptime.", self.storage, e.io_stall_share.unwrap_or(0.0))));
        }
        let c = lean(e.cpu_stall_share, 20.0);
        if c >= 0.05 {
            let old = self.load;
            self.load = round2(old + (1.0 - old) * c);
            notes.push(("load", format!("Weights: load share {old:.2} -> {:.2}: runnable tasks waited for a CPU {:.1} % of {h:.0} h of recorded uptime.", self.load, e.cpu_stall_share.unwrap_or(0.0))));
        }
        (self, notes)
    }
    /// The gaming goal's heat share leaned towards how this machine is actually played
    /// (`game_heat_share`: the share of recorded game time past the heat-soak ramp), half the
    /// distance at most. The default 0.5 assumes hour-long sessions; quick matches between other
    /// work run mostly cool, long evenings mostly heat-soaked. Other goals keep theirs.
    pub fn adapted_heat(mut self, goal: Goal, share: Option<GameHeat>) -> (Weights, Option<String>) {
        let Some(h) = share.filter(|_| goal == Goal::Gaming) else { return (self, None) };
        let old = self.heat;
        let new = round2((old + (h.share - old) * 0.5).clamp(0.0, 1.0));
        if (new - old).abs() < 0.05 { return (self, None); }
        self.heat = new;
        (self, Some(format!("Weights: heat {old:.2} -> {new:.2}: {:.0} % of {:.0} h of recorded play ({} game sessions) ran past the {} min heat-soak ramp.",
                            h.share * 100.0, h.hours, h.sessions, HEAT_RAMP_S / 60)))
    }
}

/// A die and its heat pipes take minutes to soak: the first part of a game session runs cool.
const HEAT_RAMP_S: u64 = 300;

/// How heat-soaked this machine's games run (see `game_heat_share`).
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct GameHeat { pub share: f64, pub sessions: usize, pub hours: f64 }

/// Share of recorded game time past the heat-soak ramp, from centurion-gamemode's session log
/// (`field::sessions`): the newest 40 finished sessions, launches shorter than a minute left out,
/// a session counted at most 12 h. None below 5 sessions or 2 h of play.
pub fn game_heat_share(sessions: &[Value]) -> Option<GameHeat> {
    let mut d: Vec<(u64, u64)> = sessions.iter().filter_map(|s| {
        let (a, b) = (s["start"].as_u64()?, s["end"].as_u64()?);
        (b > a + 60).then(|| (a, (b - a).min(12 * 3600)))
    }).collect();
    d.sort();
    let d = &d[d.len().saturating_sub(40)..];
    let total: u64 = d.iter().map(|x| x.1).sum();
    if d.len() < 5 || total < 2 * 3600 { return None; }
    let hot: u64 = d.iter().map(|x| x.1.saturating_sub(HEAT_RAMP_S)).sum();
    Some(GameHeat { share: hot as f64 / total as f64, sessions: d.len(), hours: total as f64 / 3600.0 })
}

/// Project C (BMQ/PDS) kernel: its only live knob, kernel.yield_type, exists under `root`.
fn project_c_under(root: &Path) -> bool { root.join("proc/sys/kernel/yield_type").is_file() }

/// The goal's weights leaned towards this machine's recorded history (footprint, storage, load,
/// heat) with one note per change; what autotune uses where the user set nothing.
pub fn effective_weights(goal: Goal, e: &Evidence) -> (Weights, Vec<(&'static str, String)>) {
    let (w, mut notes) = Weights::for_goal(goal).adapted(e);
    let heat = if goal == Goal::Gaming { game_heat_share(&game_sessions()) } else { None };
    let (w, hn) = w.adapted_heat(goal, heat);
    if let Some(n) = hn { notes.push(("heat", n)); }
    (w, notes)
}

/// The game-session log of the user autotune runs for (pkexec caller, sudo user, else the caller).
fn game_sessions() -> Vec<Value> {
    let home = std::env::var("PKEXEC_UID").ok().or_else(|| std::env::var("SUDO_USER").ok()).filter(|u| !u.is_empty())
        .and_then(|u| crate::calctx::home_of(&u))
        .or_else(|| (unsafe { libc::geteuid() } != 0).then(|| std::env::var("HOME").ok()).flatten());
    let Some(home) = home else { return Vec::new() };
    read_regular(&crate::field::session_log(Path::new(&home)), 8 << 20).map_or_else(Vec::new, |t| crate::field::sessions(&t))
}

/// A user-owned file read by a process that may run as root (pkexec): a regular file only, at most
/// `cap` bytes. Opened with O_NONBLOCK (a FIFO planted there would block a plain open until a writer
/// appears), O_NOFOLLOW (no symlink to a device or another user's file) and O_CLOEXEC; the type is
/// checked on the open descriptor (fstat), not on the path, so nothing can be swapped in between.
fn read_regular(path: &Path, cap: u64) -> Option<String> {
    use std::io::Read;
    use std::os::unix::fs::OpenOptionsExt;
    let f = std::fs::OpenOptions::new().read(true).custom_flags(libc::O_NONBLOCK | libc::O_NOFOLLOW | libc::O_CLOEXEC).open(path).ok()?;
    if !f.metadata().ok()?.is_file() { return None; }
    let mut text = String::new();
    f.take(cap).read_to_string(&mut text).ok()?;
    Some(text)
}

/// Effect of one candidate relative to the reference, per objective. Positive
/// = better for that objective; `risk` is a stability cost (<= 0).
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct Fx { pub lat: f64, pub thr: f64, pub pwr: f64, pub mem: f64, pub risk: f64 }

impl Fx {
    /// Per-objective effects for the report's score trace (GUI: trade-off row and weight what-if).
    fn to_json(self) -> Value {
        json!({"latency": round2(self.lat), "throughput": round2(self.thr), "power": round2(self.pwr), "footprint": round2(self.mem), "stability": round2(self.risk)})
    }
    fn score_json(self) -> Value {
        json!({"latency": self.lat, "throughput": self.thr, "power": self.pwr, "footprint": self.mem, "stability": self.risk})
    }
    fn u(&self, w: &Weights) -> f64 {
        w.latency * self.lat + w.throughput * self.thr + w.power * self.pwr + w.footprint * self.mem + w.stability * self.risk
    }
    fn explain(&self, w: &Weights, dev: f64) -> String {
        let mut p = Vec::new();
        for (n, e, wt) in [("latency", self.lat, w.latency), ("throughput", self.thr, w.throughput), ("power", self.pwr, w.power),
                           ("memory", self.mem, w.footprint), ("stability", self.risk, w.stability)] {
            if e.abs() >= 0.005 { p.push(format!("{n} {:+.2}×{wt:.1}", e)); }
        }
        if dev > 0.0 { p.push(format!("modesty {:+.2}", -MODESTY * dev)); }
        if dev < 0.0 { p.push(format!("already set {:+.2}", -MODESTY * dev)); }
        format!("[U {:+.2}: {}]", self.u(w) - MODESTY * dev, p.join(", "))
    }
}

fn fx(lat: f64, thr: f64, pwr: f64, mem: f64, risk: f64) -> Fx { Fx { lat, thr, pwr, mem, risk } }

/// One candidate value of a scored knob. `value` Null = do not write.
pub struct Cand { value: Value, fx: Fx, dev: f64, why: String }

fn cand(value: impl Into<Value>, fx: Fx, dev: f64, why: impl Into<String>) -> Cand {
    Cand { value: value.into(), fx, dev, why: why.into() }
}
/// "Leave it as it is" (the reference for knobs whose kernel default varies).
fn leave() -> Cand { Cand { value: Value::Null, fx: Fx::default(), dev: 0.0, why: String::new() } }

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum SwapKind { None, Zram, ZswapDisk, Ssd, Hdd }

impl SwapKind {
    fn as_str(self) -> &'static str {
        match self { SwapKind::None => "none", SwapKind::Zram => "zram", SwapKind::ZswapDisk => "disk + zswap",
                     SwapKind::Ssd => "disk (SSD/NVMe)", SwapKind::Hdd => "disk (HDD)" }
    }
}

#[derive(Clone, Debug)]
pub struct CState { pub name: String, pub latency_us: u64 }


/// What the machine has actually been through: reclaim / compaction / swap counters and
/// stall time, plus the pressure averages of this moment. Rules use it to scale the *benefit*
/// of a knob (a knob that fixes a problem this machine does not have earns nothing) and to
/// raise safety margins.
///
/// The counters are those of this boot plus the earlier boots centurion-boot-guard recorded at
/// shutdown (`EVIDENCE_HISTORY`, faded with a 30-day half-life), minus what centurion-calibrate's own
/// runs caused in this boot (`EVIDENCE_TAINT`). Before, they were this boot's only - a machine
/// that had just booted (the clean state a calibration asks for) showed no history at all - and
/// they counted the calibration's load phase, whose ballast is hours' worth of allocation stalls
/// and direct reclaim: autotune run after a calibration read its own test load as the machine's
/// habit. Counters without enough history still carry no weight.
#[derive(Clone, Debug, Default)]
pub struct Evidence {
    pub uptime_s: u64,
    pub pgscan_direct: u64,
    pub pgscan_kswapd: u64,
    pub allocstall: u64,
    pub compact_stall: u64,
    pub thp_fault_alloc: u64,
    pub thp_fault_fallback: u64,
    pub pswpout: u64,
    pub kswapd_low_wmark_quick: u64,
    pub workingset_refault_file: u64,
    /// Stall time (the `some` line's total of /proc/pressure/*), microseconds.
    pub psi_mem_us: u64,
    pub psi_io_us: u64,
    pub psi_cpu_us: u64,
    /// PSI 5-minute averages in percent (this moment; None right after a calibration).
    pub psi_mem_some: Option<f64>,
    pub psi_mem_full: Option<f64>,
    pub psi_cpu_some: Option<f64>,
    pub psi_io_some: Option<f64>,
    pub psi_io_full: Option<f64>,
    /// Share of the recorded uptime (percent) during which some task stalled on memory / I/O /
    /// waited for a CPU: the machine's habit, not its state right now.
    pub mem_stall_share: Option<f64>,
    pub io_stall_share: Option<f64>,
    pub cpu_stall_share: Option<f64>,
    /// Earlier boots merged in, and seconds of this boot that were calibration (left out).
    pub history_boots: usize,
    pub calibrated_s: u64,
}

/// Earlier boots' counters (root-owned, world-readable).
pub const EVIDENCE_HISTORY: &str = "/var/lib/centurion/evidence.json";
/// What centurion-calibrate did to this boot's counters (tmpfs: gone with the boot).
pub const EVIDENCE_TAINT: &str = "/run/centurion/calib-evidence.json";
const HISTORY_BOOTS: usize = 40;
const HISTORY_HALF_LIFE_DAYS: f64 = 30.0;
/// A boot shorter than this says nothing about how the machine is used.
const HISTORY_MIN_UPTIME_S: u64 = 600;
/// The 5-minute pressure averages still show a calibration this long after it ended.
const TAINT_QUIET_S: u64 = 600;
const COUNTER_KEYS: [&str; 13] = ["uptime_s", "pgscan_direct", "pgscan_kswapd", "allocstall", "compact_stall", "thp_fault_alloc", "thp_fault_fallback",
                                  "pswpout", "kswapd_low_wmark_quick", "workingset_refault_file", "psi_mem_us", "psi_io_us", "psi_cpu_us"];

fn boot_id() -> String { rd("/proc/sys/kernel/random/boot_id").unwrap_or_default() }
fn unix_now() -> u64 { std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map(|d| d.as_secs()).unwrap_or(0) }

fn load_taint(boot: &str) -> Option<(Evidence, u64)> {
    let v: Value = serde_json::from_str(&crate::read_root_file(EVIDENCE_TAINT, 16 * 1024)?).ok()?;
    (!boot.is_empty() && v["boot_id"].as_str() == Some(boot)).then(|| (Evidence::from_counters_json(&v["counters"]), v["until"].as_u64().unwrap_or(0)))
}

fn load_history() -> Vec<(String, u64, Evidence)> {
    let v: Value = crate::read_root_file(EVIDENCE_HISTORY, 256 * 1024).and_then(|s| serde_json::from_str(&s).ok()).unwrap_or(Value::Null);
    v["boots"].as_array().into_iter().flatten().filter_map(|b| {
        Some((b["boot_id"].as_str()?.to_owned(), b["t"].as_u64()?, Evidence::from_counters_json(&b["counters"])))
    }).collect()
}

/// centurion-calibrate, when a session ends: everything the counters gained since `before` was the
/// calibration's own load, not the machine's use. Adds it to this boot's taint record.
pub fn evidence_taint(before: &Evidence) {
    let boot = boot_id();
    if boot.is_empty() { return; }
    let d = Evidence::live().minus(before);
    let mut c = load_taint(&boot).map(|(e, _)| e).unwrap_or_default().counters();
    for (a, b) in c.iter_mut().zip(d.counters()) { *a = a.saturating_add(b); }
    let mut e = Evidence::default();
    e.set_counters(c);
    let body = json!({"boot_id": boot, "until": unix_now(), "counters": e.counters_json()});
    if crate::secure_dir("/run/centurion").is_ok() { let _ = crate::write_root_file(EVIDENCE_TAINT, &serde_json::to_vec(&body).unwrap()); }
}

/// centurion-boot-guard at a clean shutdown (root): this boot's counters, without the calibration's
/// share, join the history autotune reads on later boots. Costs nothing while the machine runs.
pub fn evidence_record_boot() -> Result<(), String> {
    let boot = boot_id();
    if boot.is_empty() { return Err("no boot_id".into()); }
    let mut e = Evidence::live();
    if let Some((off, _)) = load_taint(&boot) { e = e.minus(&off); }
    if e.uptime_s < HISTORY_MIN_UPTIME_S { return Ok(()); }
    let mut boots = load_history();
    boots.retain(|b| b.0 != boot);
    boots.push((boot, unix_now(), e));
    let drop = boots.len().saturating_sub(HISTORY_BOOTS);
    boots.drain(..drop);
    let body = json!({"boots": boots.iter().map(|(id, t, e)| json!({"boot_id": id, "t": t, "counters": e.counters_json()})).collect::<Vec<_>>()});
    crate::secure_dir(crate::defaults::DIR)?;
    crate::write_root_file(EVIDENCE_HISTORY, &serde_json::to_vec(&body).map_err(|e| e.to_string())?)
}

impl Evidence {
    fn counters(&self) -> [u64; 13] {
        [self.uptime_s, self.pgscan_direct, self.pgscan_kswapd, self.allocstall, self.compact_stall, self.thp_fault_alloc, self.thp_fault_fallback,
         self.pswpout, self.kswapd_low_wmark_quick, self.workingset_refault_file, self.psi_mem_us, self.psi_io_us, self.psi_cpu_us]
    }
    fn set_counters(&mut self, c: [u64; 13]) {
        [self.uptime_s, self.pgscan_direct, self.pgscan_kswapd, self.allocstall, self.compact_stall, self.thp_fault_alloc, self.thp_fault_fallback,
         self.pswpout, self.kswapd_low_wmark_quick, self.workingset_refault_file, self.psi_mem_us, self.psi_io_us, self.psi_cpu_us] = c;
    }
    pub fn counters_json(&self) -> Value {
        Value::Object(COUNTER_KEYS.iter().zip(self.counters()).map(|(k, v)| ((*k).to_owned(), json!(v))).collect())
    }
    pub fn from_counters_json(v: &Value) -> Evidence {
        let mut e = Evidence::default();
        let mut c = [0u64; 13];
        for (x, k) in c.iter_mut().zip(COUNTER_KEYS) { *x = v[k].as_u64().unwrap_or(0); }
        e.set_counters(c);
        e
    }
    /// The same evidence without `o`'s counters (never below zero); averages are kept.
    pub fn minus(&self, o: &Evidence) -> Evidence {
        let mut e = self.clone();
        let (a, b) = (self.counters(), o.counters());
        e.set_counters(std::array::from_fn(|i| a[i].saturating_sub(b[i])));
        e
    }
    /// Hours of uptime behind the counters (this boot and the merged earlier ones).
    pub fn history_hours(&self) -> f64 { self.uptime_s as f64 / 3600.0 }
    /// This boot as the kernel reports it: counters since boot and the pressure averages.
    pub fn live() -> Evidence {
        let mut e = Evidence { uptime_s: rd("/proc/uptime").and_then(|s| s.split('.').next().and_then(|n| n.parse().ok())).unwrap_or(0), ..Default::default() };
        e.parse_vmstat(&std::fs::read_to_string("/proc/vmstat").unwrap_or_default());
        let mem = rd("/proc/pressure/memory").unwrap_or_default();
        let io = rd("/proc/pressure/io").unwrap_or_default();
        let cpu = rd("/proc/pressure/cpu").unwrap_or_default();
        e.psi_mem_some = psi_avg300(&mem, "some");
        e.psi_mem_full = psi_avg300(&mem, "full");
        e.psi_cpu_some = psi_avg300(&cpu, "some");
        e.psi_io_some = psi_avg300(&io, "some");
        e.psi_io_full = psi_avg300(&io, "full");
        let total = |t: &str| psi_field(t, "some", "total=").map_or(0, |v| v as u64);
        (e.psi_mem_us, e.psi_io_us, e.psi_cpu_us) = (total(&mem), total(&io), total(&cpu));
        e
    }
    /// What autotune judges by: this boot without centurion-calibrate's own load, plus the recorded
    /// earlier boots.
    pub fn gather() -> Evidence {
        let boot = boot_id();
        let mut e = Evidence::live();
        if let Some((off, until)) = load_taint(&boot) {
            e = e.minus(&off);
            e.calibrated_s = off.uptime_s;
            if unix_now().saturating_sub(until) < TAINT_QUIET_S {
                (e.psi_mem_some, e.psi_mem_full, e.psi_cpu_some, e.psi_io_some, e.psi_io_full) = (None, None, None, None, None);
            }
        }
        e.merge_history(&load_history(), &boot, unix_now());
        e
    }
    /// Adds the recorded boots (not this one, none shorter than ten minutes), each faded by its
    /// age, and derives the long-run stall shares.
    pub fn merge_history(&mut self, boots: &[(String, u64, Evidence)], boot: &str, now: u64) {
        let mut c = self.counters().map(|x| x as f64);
        for (id, t, h) in boots {
            if id == boot || h.uptime_s < HISTORY_MIN_UPTIME_S { continue; }
            let w = 0.5f64.powf(now.saturating_sub(*t) as f64 / 86_400.0 / HISTORY_HALF_LIFE_DAYS);
            for (a, b) in c.iter_mut().zip(h.counters()) { *a += w * b as f64; }
            self.history_boots += 1;
        }
        self.set_counters(c.map(|x| x.round() as u64));
        let up = self.uptime_s;
        let share = |us: u64| (up >= HISTORY_MIN_UPTIME_S).then(|| (us as f64 / (up as f64 * 1e6) * 100.0).min(100.0));
        (self.mem_stall_share, self.io_stall_share, self.cpu_stall_share) = (share(self.psi_mem_us), share(self.psi_io_us), share(self.psi_cpu_us));
    }

    pub fn parse_vmstat(&mut self, text: &str) {
        for l in text.lines() {
            let Some((k, v)) = l.split_once(' ') else { continue };
            let Ok(n) = v.trim().parse::<u64>() else { continue };
            match k {
                "pgscan_direct" => self.pgscan_direct = n,
                "pgscan_kswapd" => self.pgscan_kswapd = n,
                "compact_stall" => self.compact_stall = n,
                "thp_fault_alloc" => self.thp_fault_alloc = n,
                "thp_fault_fallback" => self.thp_fault_fallback = n,
                "pswpout" => self.pswpout = n,
                "kswapd_low_wmark_hit_quickly" => self.kswapd_low_wmark_quick = n,
                "workingset_refault_file" => self.workingset_refault_file = n,
                _ if k.starts_with("allocstall_") => self.allocstall += n,
                _ => {}
            }
        }
    }

    /// Share of scanned pages that the allocating thread itself had to reclaim
    /// (direct reclaim = a stall on that thread). None without enough history.
    pub fn direct_reclaim_share(&self) -> Option<f64> {
        let total = self.pgscan_direct + self.pgscan_kswapd;
        (self.uptime_s >= 3600 && total >= 200_000).then_some(self.pgscan_direct as f64 / total as f64)
    }
    /// Direct reclaim is a regular event, not a one-off.
    pub fn reclaim_stalls(&self) -> bool {
        self.direct_reclaim_share().is_some_and(|s| s >= 0.10) && self.allocstall >= 1000
    }
    /// 0..1: how strongly this machine's history says kswapd starts too late
    /// (direct reclaim share, or kswapd hitting the low watermark right after
    /// going to sleep - the kernel doc's two symptoms).
    pub fn reclaim_strength(&self) -> f64 {
        let share = self.direct_reclaim_share().map_or(0.0, |s| (s / 0.20).min(1.0));
        let stalls = if self.allocstall >= 1000 { 1.0 } else { self.allocstall as f64 / 1000.0 };
        let quick = if self.uptime_s >= 3600 { (self.kswapd_low_wmark_quick as f64 / (self.uptime_s as f64 / 60.0)).min(1.0) } else { 0.0 };
        (share * stalls).max(quick * 0.5)
    }
    /// Memory is short right now (tasks are stalling on it).
    pub fn mem_pressure_now(&self) -> bool {
        self.psi_mem_full.is_some_and(|v| v >= 1.0) || self.psi_mem_some.is_some_and(|v| v >= 10.0)
    }
    /// Huge pages are being used a lot (THP fault volume since boot).
    pub fn thp_heavy(&self) -> bool { self.thp_fault_alloc + self.thp_fault_fallback >= 50_000 }
    /// One line for the report header; empty without any signal.
    pub fn summary(&self) -> String {
        let mut p = Vec::new();
        if let Some(s) = self.direct_reclaim_share() {
            p.push(format!("direct reclaim {:.0}% of scanned pages ({} stalls)", s * 100.0, self.allocstall));
        }
        if let (Some(a), Some(f)) = (self.psi_mem_some, self.psi_mem_full) { p.push(format!("memory pressure {a:.1}% some / {f:.1}% full (5 min)")); }
        if let (Some(a), Some(f)) = (self.psi_io_some, self.psi_io_full) { p.push(format!("I/O pressure {a:.1}% some / {f:.1}% full (5 min)")); }
        if let Some(c) = self.psi_cpu_some { p.push(format!("CPU pressure {c:.1}% (5 min)")); }
        let faults = self.thp_fault_alloc + self.thp_fault_fallback;
        if faults >= 1000 { p.push(format!("THP fault success {:.0}%", self.thp_fault_alloc as f64 * 100.0 / faults as f64)); }
        if let (Some(m), Some(i), Some(c)) = (self.mem_stall_share, self.io_stall_share, self.cpu_stall_share) {
            if self.history_hours() >= 1.0 { p.push(format!("stalled {m:.2}% on memory / {i:.2}% on I/O / {c:.1}% waiting for a CPU over {:.0} h ({} earlier boot(s))", self.history_hours(), self.history_boots)); }
        }
        if self.calibrated_s > 0 { p.push(format!("{} min of calibration in this boot left out", (self.calibrated_s + 30) / 60)); }
        p.join(" · ")
    }
}

/// avg300 (percent) of the `some` / `full` line of a /proc/pressure file.
pub fn psi_avg300(text: &str, kind: &str) -> Option<f64> { psi_field(text, kind, "avg300=") }
pub fn psi_avg10(text: &str, kind: &str) -> Option<f64> { psi_field(text, kind, "avg10=") }
fn psi_field(text: &str, kind: &str, field: &str) -> Option<f64> {
    text.lines().find(|l| l.starts_with(kind))?.split_whitespace()
        .find_map(|w| w.strip_prefix(field)).and_then(|v| v.parse().ok())
}

// ── post-apply guard ─────────────────────────────────────────────────────────

/// One 1 Hz sample for the post-apply guard (tune-helper samples, this decides).
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct Pressure { pub io_full10: f64, pub mem_full10: f64, pub allocstall: u64 }

impl Pressure {
    pub fn sample() -> Pressure {
        Pressure {
            io_full10: psi_avg10(&rd("/proc/pressure/io").unwrap_or_default(), "full").unwrap_or(0.0),
            mem_full10: psi_avg10(&rd("/proc/pressure/memory").unwrap_or_default(), "full").unwrap_or(0.0),
            allocstall: allocstall_total(&std::fs::read_to_string("/proc/vmstat").unwrap_or_default()),
        }
    }
}

/// Sum of the `allocstall_*` counters: all the 1 Hz guard needs from /proc/vmstat
/// (`Evidence::parse_vmstat` fills a dozen more fields).
fn allocstall_total(vmstat: &str) -> u64 {
    vmstat.lines().filter_map(|l| l.strip_prefix("allocstall_")?.split_once(' ')?.1.trim().parse::<u64>().ok()).sum()
}

/// Samples the guard watches after an apply, and the streaks that trip it.
pub const GUARD_SECS: usize = 120;
const GUARD_IO_STREAK: usize = 15;
const GUARD_MEM_STREAK: usize = 10;
const GUARD_STALL_STREAK: usize = 10;

/// Keys the guard protects (those that can stall writers or reclaim).
pub fn guarded(key: &str) -> bool {
    ["vm.", "thp.", "mm.", "zswap."].iter().any(|p| key.starts_with(p)) || key == "blk.wbt_lat_usec"
}

/// Rollback rule. `base` is taken right before the apply, `window` holds the
/// 1 Hz samples since. Sustained "full" stalls (every non-idle task waiting)
/// well above what the machine showed before trip it; a busy build alone
/// shows "some", not tens of percent "full" for 10-15 s.
pub fn guard_verdict(base: &Pressure, window: &[Pressure]) -> Option<String> {
    let io_lim = (base.io_full10 * 2.0 + 10.0).max(25.0);
    let mem_lim = (base.mem_full10 + 5.0).max(10.0);
    let streak = |f: &dyn Fn(usize) -> bool, n: usize| {
        let mut run = 0;
        for i in 0..window.len() { if f(i) { run += 1; if run >= n { return true; } } else { run = 0; } }
        false
    };
    if streak(&|i| window[i].io_full10 >= io_lim, GUARD_IO_STREAK) {
        return Some(format!("I/O stall: PSI io full avg10 stayed >= {io_lim:.0}% for {GUARD_IO_STREAK} s after the apply (before: {:.1}%)", base.io_full10));
    }
    if streak(&|i| window[i].mem_full10 >= mem_lim, GUARD_MEM_STREAK) {
        return Some(format!("memory stall: PSI memory full avg10 stayed >= {mem_lim:.0}% for {GUARD_MEM_STREAK} s (before: {:.1}%)", base.mem_full10));
    }
    if streak(&|i| {
        let prev = if i == 0 { base.allocstall } else { window[i - 1].allocstall };
        window[i].allocstall.saturating_sub(prev) >= 500
    }, GUARD_STALL_STREAK) {
        return Some(format!("direct reclaim storm: >= 500 allocation stalls/s for {GUARD_STALL_STREAK} s"));
    }
    None
}

#[derive(Clone, Debug)]
pub struct Profile {
    pub margins: DecisionMargins,
    pub vendor: tune::Vendor,
    pub model: String,
    pub logical: usize,
    pub cores: usize,
    pub smt_active: bool,
    /// L3 domains of online CPUs (index, cpus, l3 KiB, max kHz).
    pub ccds: Vec<tune::Ccx>,
    pub cache_ccd: Option<usize>,
    pub freq_ccd: Option<usize>,
    pub x3d_driver: bool,
    pub hybrid: bool,
    pub driver: String,
    pub epp: bool,
    pub governors: Vec<String>,
    pub idle_governors: Vec<String>,
    pub cstates: Vec<CState>,
    pub ram_kb: u64,
    pub swap: SwapKind,
    pub nvme: bool,
    pub rotational: bool,
    pub sata_hosts: bool,
    pub battery: bool,
    pub on_ac: Option<bool>,
    pub nvidia_dgpu: bool,
    pub amd_igpu: bool,
    pub intel_igpu: bool,
    pub wifi: bool,
    /// The Wi-Fi/Bluetooth power-management master switch holds power save off: nothing to decide there.
    pub wireless_pm_locked: bool,
    /// Wi-Fi adapters present (`bench::wifi_adapter`): a probe of another adapter does not count.
    pub wifi_adapters: Vec<String>,
    pub kernel: (u32, u32),
    pub mglru_ttl_step_ms: i64,
    pub numa_nodes: usize,
    pub scx: Vec<String>,
    /// Project C (BMQ/PDS) scheduler in place of EEVDF: kernel.yield_type exists only there.
    pub project_c: bool,
    pub dynamic_epp: bool,
    pub uncore: Option<(u64, u64)>,
    /// Clocksources the kernel still trusts (available_clocksource).
    pub clocksources: Vec<String>,
    pub evidence: Evidence,
    /// Sustained write rate of the disk(s) that take ordinary writes.
    pub io: iorate::IoRate,
    /// /proc/cmdline: boot parameters the user chose are hard constraints.
    pub cmdline: String,
    /// Tunable values captured early in boot (kernel + distro + user sysctl,
    /// before TLP/Centurion): the anchor scored knobs adapt from.
    pub defaults: Option<defaults::Defaults>,
    /// Per key: applies / guard rollbacks on this machine.
    pub outcomes: BTreeMap<String, defaults::Outcome>,
    /// Measured effects from centurion-calibrate (replace the estimated ones).
    pub calibration: Option<calib::Calibration>,
    /// Field stability per knob (centurion_helpers::stability): event rates while changed vs at the boot value.
    pub field_risk: BTreeMap<String, crate::stability::KeyRisk>,
    /// The power profile the preset will run under (a scene's; None = the live one).
    pub target_profile: Option<String>,
    /// The live profile as read once at the start of a request (`resolve_live_profile`): every part of
    /// one decision (prefit, main decision, variants, prediction, history) reads this value instead of
    /// the platform profile again. None = not resolved: read live (tests, older callers).
    pub live_profile: Option<Option<String>>,
    /// "Seen" verdicts of the previous autotune run for this goal (hysteresis, see SEEN_HYST).
    pub seen_prev: BTreeMap<String, bool>,
    /// Live values of the rows whose rule depends on the current state.
    pub current: BTreeMap<String, String>,
    /// Knobs this machine or kernel does not have; true = worth a line in the report's "skipped"
    /// list (false: another vendor's row). Known before the decision: such a knob is no part of the
    /// search, the counts, the alternatives or the prediction.
    pub unusable: BTreeMap<String, bool>,
    /// (key, value) -> why the row refuses the value (None: accepted), filled as candidates come up.
    pub refused: RefCell<BTreeMap<(String, String), Option<String>>>,
    /// Gathered from the running machine: its rows can be asked whether they take a value.
    pub host: bool,
    /// Whether the plan may hold settings chosen on a researched estimate (`estimate_pass`).
    pub estimates: bool,
    /// Live values of the rows such an estimate exists for (effects_research.rs).
    pub researched: BTreeMap<String, String>,
    /// Values earlier Autotune plans on this machine held, for any goal (`past_values`).
    pub past: BTreeMap<String, BTreeSet<String>>,
}

fn rd(p: impl AsRef<Path>) -> Option<String> { crate::read_trimmed(p.as_ref()).ok() }

fn kernel_release() -> (u32, u32) {
    let mut u: libc::utsname = unsafe { std::mem::zeroed() };
    if unsafe { libc::uname(&mut u) } != 0 { return (0, 0); }
    let rel = unsafe { std::ffi::CStr::from_ptr(u.release.as_ptr()) }.to_string_lossy().into_owned();
    parse_release(&rel)
}

pub fn parse_release(rel: &str) -> (u32, u32) {
    let mut it = rel.split(|c: char| !c.is_ascii_digit()).filter(|x| !x.is_empty()).map(|x| x.parse().unwrap_or(0));
    (it.next().unwrap_or(0), it.next().unwrap_or(0))
}

/// "/dev/nvme0n1p3" -> rotational flag of the whole disk (None if unknown).
fn dev_rotational(dev: &str) -> Option<bool> {
    let name = Path::new(dev).file_name()?.to_string_lossy().into_owned();
    let node = std::fs::canonicalize(Path::new("/sys/class/block").join(&name)).ok()?;
    let disk = if node.join("partition").is_file() { node.parent()?.to_path_buf() } else { node };
    rd(disk.join("queue/rotational")).map(|r| r == "1")
}

/// Swap devices from /proc/swaps; the most important one decides the kind.
fn swap_kind(zswap_on: bool) -> SwapKind {
    let text = std::fs::read_to_string("/proc/swaps").unwrap_or_default();
    let mut kinds = Vec::new();
    for l in text.lines().skip(1) {
        let mut f = l.split_whitespace();
        let (Some(name), Some(ty)) = (f.next(), f.next()) else { continue };
        if name.contains("/zram") { kinds.push(SwapKind::Zram); continue; }
        let rot = if ty == "partition" { dev_rotational(name) } else {
            // Swap file: judge by the disk holding the root file system.
            let mounts = std::fs::read_to_string("/proc/self/mounts").unwrap_or_default();
            mounts.lines().find(|m| m.split_whitespace().nth(1) == Some("/"))
                .and_then(|m| m.split_whitespace().next().map(str::to_owned))
                .and_then(|d| dev_rotational(&d))
        };
        kinds.push(match (zswap_on, rot) { (true, _) => SwapKind::ZswapDisk, (_, Some(true)) => SwapKind::Hdd, _ => SwapKind::Ssd });
    }
    if kinds.contains(&SwapKind::Zram) { SwapKind::Zram } else { kinds.first().copied().unwrap_or(SwapKind::None) }
}

impl Profile {
    pub fn gather() -> Profile {
        let cpu = Path::new(tune::CPU_DIR);
        let online = tune::online_cpus();
        let mut cores = std::collections::BTreeSet::new();
        for c in &online {
            if let Some(s) = rd(cpu.join(format!("cpu{c}/topology/thread_siblings_list"))) { cores.insert(s); }
        }
        let ccds = tune::ccx_groups();
        let pol0 = cpu.join("cpufreq/policy0");
        let pol = tune::policies().into_iter().next().unwrap_or(pol0);
        let list = |p: &Path| rd(p).map(|s| s.split_whitespace().map(str::to_owned).collect::<Vec<_>>()).unwrap_or_default();
        let cstates: Vec<CState> = tune::cstate_names().into_iter().enumerate().map(|(i, name)| CState {
            name,
            latency_us: rd(cpu.join(format!("cpu0/cpuidle/state{i}/latency"))).and_then(|s| s.parse().ok()).unwrap_or(0),
        }).collect();
        let ram_kb = std::fs::read_to_string("/proc/meminfo").unwrap_or_default().lines()
            .find_map(|l| l.strip_prefix("MemTotal:").and_then(|v| v.trim().trim_end_matches("kB").trim().parse().ok()))
            .unwrap_or(0);
        let zswap_on = matches!(rd("/sys/module/zswap/parameters/enabled").as_deref(), Some("Y") | Some("1"));
        let disks = tune::block_devs();
        let rot = |d: &Path| rd(d.join("queue/rotational")).as_deref() == Some("1");
        let (on_ac, battery) = crate::power::inventory();
        let (mut nvidia, mut amd_i, mut intel_i) = (false, false, false);
        for e in std::fs::read_dir("/sys/bus/pci/devices").into_iter().flatten().flatten() {
            let d = e.path();
            if !rd(d.join("class")).is_some_and(|c| c.starts_with("0x03")) { continue; }
            match rd(d.join("vendor")).as_deref() {
                Some("0x10de") => nvidia = true,
                Some("0x1002") => amd_i = true,
                Some("0x8086") => intel_i = true,
                _ => {}
            }
        }
        let wifi = std::fs::read_dir("/sys/class/net").into_iter().flatten().flatten()
            .any(|e| e.path().join("wireless").is_dir() || e.path().join("phy80211").exists());
        let numa_nodes = rd("/sys/devices/system/node/possible").map(|s| tune::cpu_list(&s).len()).unwrap_or(1).max(1);
        let scx = tune::find("sched.ext").map(|t| tune::options(t).into_iter().map(|o| o.0).filter(|n| n != "none").collect())
            .unwrap_or_default();
        let mut current = BTreeMap::new();
        for k in LIVE_KEYS {
            if let Some(v) = tune::find(k).and_then(tune::current) { current.insert((*k).to_owned(), v); }
        }
        if crate::scx::active() {
            current.insert("sched.ext".into(), crate::scx::current().filter(|s| s != "none").unwrap_or_else(|| "unknown".into()));
        }
        let mglru_ttl_step_ms = if current.contains_key(tune::MGLRU_MIN_TTL) { tune::mglru_ttl_step_ms() } else { 1000 };
        Profile {
            margins: DecisionMargins::default(),
            vendor: tune::cpu_vendor(),
            model: crate::cpuinfo_head().lines().find_map(|l| l.split_once(':').filter(|(k, _)| k.trim() == "model name").map(|(_, v)| v.trim().to_owned()))
                .unwrap_or_default(),
            logical: online.len(),
            cores: cores.len().max(1),
            smt_active: rd(cpu.join("smt/active")).as_deref() == Some("1"),
            cache_ccd: tune::resolve_ccd(&ccds, "cache").map(|g| g.index),
            freq_ccd: tune::resolve_ccd(&ccds, "frequency").map(|g| g.index),
            ccds,
            x3d_driver: tune::x3d_mode_path().is_some(),
            hybrid: tune::hybrid().is_some(),
            driver: rd(pol.join("scaling_driver")).unwrap_or_default(),
            epp: pol.join("energy_performance_preference").is_file(),
            governors: list(&pol.join("scaling_available_governors")),
            idle_governors: list(&cpu.join("cpuidle/available_governors")),
            cstates,
            ram_kb,
            swap: swap_kind(zswap_on),
            nvme: disks.iter().any(|d| d.file_name().is_some_and(|n| n.to_string_lossy().starts_with("nvme"))),
            rotational: disks.iter().any(|d| rot(d)),
            sata_hosts: std::fs::read_dir("/sys/class/scsi_host").into_iter().flatten().flatten()
                .any(|e| e.path().join("link_power_management_policy").is_file()),
            battery,
            on_ac,
            nvidia_dgpu: nvidia,
            amd_igpu: amd_i,
            intel_igpu: intel_i,
            wifi,
            wireless_pm_locked: tune::wireless_pm_locked(),
            wifi_adapters: crate::bench::wifi_adapters(),
            kernel: kernel_release(),
            numa_nodes,
            scx,
            project_c: project_c_under(Path::new("/")),
            dynamic_epp: cpu.join("amd_pstate/dynamic_epp").is_file(),
            uncore: uncore_range(),
            clocksources: tune::find("clock.source").map(|t| tune::options(t).into_iter().map(|o| o.0).collect()).unwrap_or_default(),
            evidence: Evidence::gather(),
            io: iorate::gather(),
            cmdline: rd("/proc/cmdline").unwrap_or_default(),
            defaults: defaults::load(),
            outcomes: defaults::load_outcomes(),
            calibration: calib::Calibration::load(),
            field_risk: BTreeMap::new(),
            seen_prev: BTreeMap::new(),
            target_profile: None,
            live_profile: None,
            mglru_ttl_step_ms,
            current,
            unusable: tune::TUNABLES.iter().filter_map(|t| {
                if !tune::vendor_ok(t) { return Some((t.key.to_owned(), false)); }
                tune::missing(t).then(|| (t.key.to_owned(), true))
            }).collect(),
            refused: RefCell::default(),
            host: true,
            estimates: true,
            researched: crate::effects_research::RESEARCH.iter().filter(|r| !crate::effects::MEASURED.contains(&r.key))
                .filter_map(|r| Some((r.key.to_owned(), tune::reading(tune::find(r.key)?)?))).collect(),
            past: BTreeMap::new(),
        }
    }

    /// Field stability from the exposure record, judged against the boot defaults (falls back to
    /// the live value as "boot value" when no snapshot exists). Called by `gather`'s callers that decide.
    pub fn load_field_risk(&mut self) {
        let defaults = self.defaults.clone();
        let current = self.current.clone();
        let bv = move |k: &str| defaults.as_ref().and_then(|d| d.values.get(k).cloned()).or_else(|| current.get(k).cloned());
        let now = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map(|d| d.as_secs()).unwrap_or(0);
        let boot = crate::bootguard::boot_id();
        self.field_risk = crate::stability::field_risk(&crate::stability::load(), now, &boot, &bv).into_iter().map(|k| (k.key.clone(), k)).collect();
    }

    pub fn ram_gb(&self) -> u64 { (self.ram_kb + 512 * 1024) / (1024 * 1024) }
    fn amd(&self) -> bool { self.vendor == tune::Vendor::Amd }
    fn intel(&self) -> bool { self.vendor == tune::Vendor::Intel }
    fn multi_ccd(&self) -> bool { self.ccds.len() > 1 }
    /// Asymmetric two-die X3D part (V-Cache die and frequency die both resolvable).
    fn x3d(&self) -> bool { self.multi_ccd() && self.cache_ccd.is_some() && self.freq_ccd.is_some() && self.cache_ccd != self.freq_ccd }
    fn kernel_at_least(&self, maj: u32, min: u32) -> bool { self.kernel >= (maj, min) }
    /// Frequency is chosen by the scheduler (schedutil), not by CPPC/HWP.
    fn schedutil(&self) -> bool { !self.epp && self.governors.iter().any(|g| g == "schedutil") }
    fn cur(&self, k: &str) -> Option<&str> { self.current.get(k).map(String::as_str) }
    /// Replaces a candidate's estimated latency/throughput/power/memory effects
    /// with calibrated ones (stability risk stays the model's).
    fn apply_measured(&self, b: calib::Blend, key: &str, reference: &str, value: &str, c: &mut Cand) {
        let Some(m) = self.calibration.as_ref().and_then(|cal| cal.get(key, reference, value, b)) else { return };
        overlay(&mut c.fx, m);
        c.why.push_str(" (effects measured on this machine)");
    }
    /// The Wi-Fi probe of an adapter this machine has now (`centurion-calibrate --wifi-probe`).
    fn wifi_probe(&self, key: &str) -> Option<&Value> {
        let c = self.calibration.as_ref()?;
        if key == "net.wifi_power_save" { c.wifi.as_ref() } else { c.wifi_rows.get(key) }
            .filter(|w| w["lat"].is_number() && w["adapter"].as_str().is_some_and(|a| self.wifi_adapters.iter().any(|x| x == a)))
    }
    /// Whether this machine has the knob (see `unusable`).
    fn usable(&self, key: &str) -> bool { !self.unusable.contains_key(key) }
    /// Why the knob's row does not take `value` here (an option this kernel does not offer), if it does not.
    fn refusal(&self, key: &str, value: &str) -> Option<String> {
        let k = (key.to_owned(), value.to_owned());
        if let Some(r) = self.refused.borrow().get(&k) { return r.clone(); }
        if !self.host { return None; }
        let r = tune::find(key).and_then(|t| tune::validate(t, &json_value(value)).err());
        self.refused.borrow_mut().insert(k, r.clone());
        r
    }
    /// A candidate that caused an OOM kill during the calibration load phase.
    fn measured_unsafe(&self, key: &str, value: &str) -> bool {
        self.calibration.as_ref().is_some_and(|c| c.is_unsafe(key, value))
    }
    fn audit_ctx(&self) -> AuditCtx { AuditCtx { ram_kb: self.ram_kb, cmdline: self.cmdline.clone(), numa_nodes: self.numa_nodes } }
    /// The value in effect now, also of a row no rule reads (not in `current`).
    fn live(&self, k: &str) -> Option<String> {
        self.cur(k).map(str::to_owned).or_else(|| if self.host { tune::find(k).and_then(tune::current) } else { None })
    }
    /// Boot-time value of a tunable, when a snapshot exists.
    pub fn boot_default(&self, k: &str) -> Option<&str> { self.defaults.as_ref()?.values.get(k).map(String::as_str) }
    /// Stability cost learned from guard rollbacks: None = key retired (>= 2 rollbacks).
    /// Field stability (crashes, Xid, lockups, D3cold failures while the key was changed) adds its
    /// cost here too; it never retires a key on its own - the evidence is shared by every knob that
    /// was changed at the same time.
    fn learned_risk(&self, k: &str) -> Option<f64> {
        let o = self.outcomes.get(k).copied().unwrap_or_default();
        if o.rollbacks >= 2 { return None; }
        let field = self.field_risk.get(k).map_or(0.0, |r| r.risk);
        Some(-0.6 * o.rollbacks as f64 / (o.applies as f64 + 1.0) + field)
    }
    /// Value of a boot parameter (`name=value`), or "" for a bare flag.
    pub fn boot_param(&self, name: &str) -> Option<&str> {
        self.cmdline.split_whitespace().find_map(|w| {
            if w == name { return Some(""); }
            w.strip_prefix(name).and_then(|r| r.strip_prefix('='))
        })
    }

    pub fn to_json(&self) -> Value {
        json!({
            "vendor": self.vendor.as_str(), "model": self.model, "logical_cpus": self.logical, "cores": self.cores,
            "smt": self.smt_active,
            "ccds": self.ccds.iter().map(|c| json!({"index": c.index, "cpus": tune::fmt_cpu_list(&c.cpus),
                                                     "l3_mb": c.l3_kib / 1024, "max_mhz": c.max_khz / 1000})).collect::<Vec<_>>(),
            "cache_ccd": self.cache_ccd, "frequency_ccd": self.freq_ccd, "x3d": self.x3d(), "hybrid": self.hybrid,
            "cpufreq_driver": self.driver, "epp": self.epp, "governors": self.governors,
            "idle_governors": self.idle_governors,
            "cstates": self.cstates.iter().map(|c| json!({"name": c.name, "latency_us": c.latency_us})).collect::<Vec<_>>(),
            "ram_gb": self.ram_gb(), "swap": self.swap.as_str(), "nvme": self.nvme, "rotational_disk": self.rotational,
            "sata": self.sata_hosts, "battery": self.battery, "on_ac": self.on_ac,
            "gpu": {"nvidia": self.nvidia_dgpu, "amd": self.amd_igpu, "intel": self.intel_igpu},
            "wifi": self.wifi, "kernel": format!("{}.{}", self.kernel.0, self.kernel.1), "numa_nodes": self.numa_nodes,
            "sched_ext": self.scx, "dynamic_epp": self.dynamic_epp,
            "evidence": {"uptime_s": self.evidence.uptime_s, "direct_reclaim_share": self.evidence.direct_reclaim_share(),
                         "allocstall": self.evidence.allocstall, "compact_stall": self.evidence.compact_stall,
                         "psi_mem_some": self.evidence.psi_mem_some, "psi_mem_full": self.evidence.psi_mem_full,
                         "psi_cpu_some": self.evidence.psi_cpu_some, "psi_io_some": self.evidence.psi_io_some,
                         "psi_io_full": self.evidence.psi_io_full},
            "storage_write": self.io.to_json(),
            "boot_defaults": self.defaults.as_ref().map(|d| json!({"clean": d.clean, "unclean": d.unclean, "kernel": d.kernel, "keys": d.values.len()})),
        })
    }

    /// One line for the GUI / CLI header.
    pub fn summary(&self) -> String {
        let mut p = vec![if self.model.is_empty() { self.vendor.as_str().to_uppercase() } else { self.model.clone() }];
        p.push(format!("{}C/{}T", self.cores, self.logical));
        if self.x3d() {
            p.push(format!("{} CCDs, V-Cache on CCD{}", self.ccds.len(), self.cache_ccd.unwrap_or(0)));
        } else if self.multi_ccd() {
            p.push(format!("{} CCDs", self.ccds.len()));
        }
        if self.hybrid { p.push("hybrid P/E".into()); }
        p.push(format!("{} ({})", if self.driver.is_empty() { "no cpufreq" } else { &self.driver }, if self.epp { "EPP" } else { "no EPP" }));
        p.push(format!("{} GB RAM", self.ram_gb()));
        p.push(format!("swap: {}", self.swap.as_str()));
        p.push(self.io.summary());
        p.push(match &self.defaults {
            Some(d) if d.clean => "anchored at boot defaults".into(),
            Some(d) => format!("anchored at early boot values (not a clean record: {} had already run)",
                               if d.unclean.is_empty() { "TLP or Centurion".to_owned() } else { d.unclean.iter().map(|u| if u == "tlp" { "TLP" } else { "Centurion" }).collect::<Vec<_>>().join(" and ") }),
            None => "no boot-default snapshot (enable centurion-boot-guard)".into(),
        });
        let mut g = Vec::new();
        if self.nvidia_dgpu { g.push("NVIDIA"); }
        if self.amd_igpu { g.push("AMD"); }
        if self.intel_igpu { g.push("Intel"); }
        if !g.is_empty() { p.push(format!("GPU: {}", g.join(" + "))); }
        p.push(if self.battery { match self.on_ac { Some(true) => "laptop (on AC)", Some(false) => "laptop (on battery)", None => "laptop" } }
               else { "desktop (no battery)" }.into());
        p.push(format!("kernel {}.{}", self.kernel.0, self.kernel.1));
        if self.project_c { p.push("scheduler: Project C (BMQ/PDS)".into()); }
        p.join(" · ")
    }
}


/// Rows read live for rules that depend on the current state, for repairs
/// ([`audit`] on live values) and to skip writes that change nothing.
pub const LIVE_KEYS: &[&str] = &[
    "sched.ext",
    "vm.min_free_kbytes", "cpu.ccd_park", "kernel.sched_schedstats", "wq.affinity_scope", "mm.lru_gen",
    "pm.nvme_latency_us", "mm.ksm_run", "cpu.smt", "thp.enabled", "thp.defrag", "thp.khp_max_ptes_none",
    "thp.khp_pages_to_scan", "thp.khp_scan_sleep_ms", "thp.mthp_16k", "thp.mthp_32k", "thp.mthp_64k",
    "thp.mthp_128k", "thp.mthp_256k", "thp.mthp_512k", "thp.mthp_1m", "vm.swappiness", "vm.page_cluster",
    "vm.watermark_scale_factor", "vm.watermark_boost_factor", "vm.compaction_proactiveness",
    "vm.zone_reclaim_mode", "vm.vfs_cache_pressure", "vm.max_map_count", tune::MGLRU_MIN_TTL,
    "zswap.enabled", "vm.dirty_bytes", "vm.dirty_background_bytes", "kernel.watchdog",
    "blk.scheduler", "blk.wbt_lat_usec", "blk.read_ahead_kb", "blk.rq_affinity", "blk.nomerges", "blk.iostats",
    "blk.add_random", "blk.nr_requests", "kernel.nmi_watchdog", "clock.source", "kernel.rcu_expedited",
];

const MTHP: [(&str, u32); 7] = [("thp.mthp_16k", 16), ("thp.mthp_32k", 32), ("thp.mthp_64k", 64), ("thp.mthp_128k", 128),
                                ("thp.mthp_256k", 256), ("thp.mthp_512k", 512), ("thp.mthp_1m", 1024)];

/// One rule outcome. `source`: how it was decided (structural, estimate, measured, joint,
/// pinned, evidence, audit, retired); `seen`: whether the benchmarks can see the key (None: no verdict);
/// `alone` / `in_context`: joint-model gain [mean, sd] alone and next to the other choices;
/// `n`: measurement evidence behind the value; `risk`: stability cost a rule priced in (<= 0).
#[derive(Clone, Debug, PartialEq)]
pub struct Decision { pub key: &'static str, pub value: Value, pub why: String, pub source: &'static str, pub seen: Option<bool>,
                      pub alone: Option<[f64; 2]>, pub in_context: Option<[f64; 2]>, pub n: Option<f64>, pub risk: f64 }

impl Decision {
    fn new(key: &'static str, value: Value, why: String, source: &'static str) -> Self {
        Decision { key, value, why, source, seen: None, alone: None, in_context: None, n: None, risk: 0.0 }
    }
}

/// Why a decided setting is not in the plan. `code`: left out for the goal's workloads (`irrelevant`, `indirect_small`,
/// `uncertain`), None where the machine is the reason. `value`: what would have been set.
struct Left { why: String, code: Option<&'static str>, value: Value }

impl From<String> for Left { fn from(why: String) -> Self { Left { why, code: None, value: Value::Null } } }

const WHY_IRRELEVANT: &str = "Nothing this goal is for notices this setting.";
const WHY_INDIRECT: &str = "This goal touches the setting only on the side, and the expected gain is too small for that.";
const WHY_UNCERTAIN: &str = "Whether this goal gains from it cannot be told here, so it is left to you.";

struct Rules<'a> {
    p: &'a Profile,
    g: Goal,
    w: Weights,
    out: Vec<Decision>,
    /// key -> [{value, U}] for the report / log.
    scores: Map<String, Value>,
    /// Messages of the joint pass (shown with the constraint notes).
    notes: Vec<String>,
    /// The signature's joint model for this goal's weights (None: no design rows yet).
    joint: Option<model::Joint>,
    jkeys: BTreeSet<String>,
    /// key -> (verdict, whether it was retained by hysteresis).
    seen: RefCell<BTreeMap<String, (Option<bool>, bool)>>,
    /// Key -> the value picked for it from the measurements alone, whether the signature pass or a
    /// rule's place in the order asked for it. The value has that standing, not the knob.
    measured_only: BTreeMap<&'static str, String>,
    /// Stability cost a rule gave a candidate, (key, value) -> risk (<= 0), relative to the
    /// key's reference and without the learned rollback risk. The joint pass charges it too:
    /// a benchmark measures what a value gains, never what it risks.
    risk: BTreeMap<(String, String), f64>,
    /// Decided keys this machine cannot take or this goal has no use for, with the reason (the report's "skipped" list).
    left_out: BTreeMap<&'static str, Left>,
    /// What this goal has to do with a setting, measurements included (`relation`).
    relations: RefCell<BTreeMap<String, Relation>>,
    /// The joint search's trace for the report (see `joint_pass`).
    search: Value,
    /// Source stamped on the next `set` (see [`Decision`]).
    src: &'static str,
    /// Joint-pass gains per key: (alone, in context), each [mean, sd].
    jstat: BTreeMap<&'static str, ([f64; 2], [f64; 2])>,
}

fn vstr(v: &Value) -> String { match v { Value::String(s) => s.clone(), x => x.to_string() } }
/// The inverse of [`vstr`]: whole numbers as JSON integers.
fn json_value(v: &str) -> Value { v.parse::<i64>().map(Value::from).unwrap_or_else(|_| json!(v)) }

const DIRTY_WINDOWS: [f64; 4] = [1.0, 0.25, 0.5, 2.0];

/// Value of a model knob in the calibration's terms, from the settings a plan holds (`eff`). Three model
/// knobs are no rows of their own: "thp" (mode + mTHP), "vm.dirty" (the window, in seconds of
/// writeback, whose limits the two byte rows hold; None for limits no window gives) and EPP_DIES_KEY
/// (one EPP on both CCDs; None while they differ). The one place
/// that knows it: the joint pass's context, and the plan and the boot state of the prediction.
fn model_value(key: &str, eff: &dyn Fn(&str) -> Option<String>, rate_bps: u64, ram_bytes: u64) -> Option<String> {
    match key {
        "vm.dirty" => {
            let n = |k: &str| eff(k).and_then(|v| v.parse::<u64>().ok());
            let pair = (n("vm.dirty_background_bytes")?, n("vm.dirty_bytes")?);
            DIRTY_WINDOWS.iter().find(|t| dirty_pair(rate_bps.max(1), ram_bytes, **t) == pair).map(|t| t.to_string())
        }
        "thp" => {
            let m = eff("thp.enabled")?;
            if m != "always" && m != "madvise" { return None; }
            let mthp = ["thp.mthp_16k", "thp.mthp_32k", "thp.mthp_64k"].iter().any(|k| eff(k).is_some_and(|v| v != "never"));
            Some(if mthp { format!("{m}+mthp") } else { m })
        }
        EPP_DIES_KEY => eff(EPP_DIES[0]).filter(|v| eff(EPP_DIES[1]).as_ref() == Some(v)),
        _ => tune::find(key).and_then(|t| eff(t.key)),
    }
}

/// The rows a grouped model knob stands for.
fn group_rows(key: &str) -> &'static [&'static str] {
    match key {
        "vm.dirty" => &["vm.dirty_background_bytes", "vm.dirty_bytes"],
        "thp" => &["thp.enabled", "thp.mthp_16k", "thp.mthp_32k", "thp.mthp_64k"],
        EPP_DIES_KEY => &EPP_DIES,
        _ => &[],
    }
}

impl<'a> Rules<'a> {
    fn set(&mut self, key: &'static str, value: impl Into<Value>, why: impl Into<String>) {
        self.out.retain(|d| d.key != key);
        let value = value.into();
        if !self.available(key) { return; }
        if let Some(e) = self.p.refusal(key, &vstr(&value)) { self.left_out.insert(key, e.into()); return; }
        self.left_out.remove(key);
        let seen = self.seen_verdict(key);
        self.out.push(Decision { seen, ..Decision::new(key, value, why.into(), self.src) });
    }
    /// Like `set`, but skipped when the live value already matches. Only for a preset meant for the
    /// live context: one for another scene's profile must carry the value, since the live value is
    /// whatever the current scene set and is gone once the target scene is active.
    fn set_live(&mut self, key: &'static str, value: impl Into<Value>, why: impl Into<String>) {
        let value = value.into();
        // A value that is only live because an earlier plan set it has to be named again, or it would go back to the boot value.
        let v = vstr(&value);
        let ours = self.p.past.get(key).is_some_and(|p| p.contains(&v)) && self.p.boot_default(key).is_some_and(|b| b != v);
        if self.p.target_profile.is_none() && !ours && self.p.cur(key) == Some(v.as_str()) { self.out.retain(|d| d.key != key); return; }
        self.set(key, value, why);
    }
    /// Whether the machine has the knob; one it lacks goes to the skipped list once a rule asks for it.
    fn available(&mut self, key: &'static str) -> bool {
        if self.p.unusable.get(key) == Some(&true) { self.left_out.insert(key, "not available on this machine/kernel".to_owned().into()); }
        self.p.usable(key)
    }
    fn is(&self, g: Goal) -> bool { self.g == g }
    /// Whether the benchmarks can see `key` on this machine at all (see SEEN_ALPHA, SEEN_HYST). Keys
    /// the joint model does not hold (one-at-a-time records only) count as seen, as before.
    fn seen(&self, key: &str) -> bool {
        !self.jkeys.contains(key) || self.seen_verdict(key) == Some(true)
    }
    fn seen_verdict(&self, key: &str) -> Option<bool> {
        if let Some(v) = self.seen.borrow().get(key) { return v.0; }
        let j = self.joint.as_ref().filter(|_| self.jkeys.contains(key))?;
        let assessment = assess_seen(j, key);
        let v = assessment.with_previous(self.p.seen_prev.get(key).copied());
        self.seen.borrow_mut().insert(key.to_owned(), (v, v == Some(true) && assessment.verdict() != v));
        v
    }
    /// How this goal combines the calibration phases (load share, storage weight).
    fn blend(&self) -> calib::Blend { calib::Blend { load: self.w.load, io: self.w.storage } }
    /// Evidence behind a measurement for this goal: its weakest weighted objective's.
    fn evidence(&self, m: &calib::Measured) -> f64 { m.evidence([self.w.latency, self.w.throughput, self.w.power, self.w.footprint]) }
    fn u(&self, c: &Cand) -> f64 { c.fx.u(&self.w) - MODESTY * c.dev }
    /// Which kind of evidence a scored candidate uses. Grouped settings have
    /// a different score key from the calibration model's key.
    fn measured_score(&self, key: &str) -> bool {
        let key = if key == "vm.dirty_bytes" { "vm.dirty" } else { key };
        self.p.calibration.as_ref().is_some_and(|c| c.has_key(key)) && self.seen(key)
            || self.p.wifi_probe(key).is_some_and(|w| w["lat"] != json!(0.0))
    }
    fn pick_margin(&self, key: &str) -> f64 { self.p.margins.for_measurement(self.measured_score(key)) * self.factor(key) }
    /// Whether the goal's plan may hold `key` at all.
    fn admits(&self, key: &str) -> bool { matches!(self.relation(key), Relation::Direct | Relation::Indirect) }
    fn factor(&self, key: &str) -> f64 { if self.relation(key) == Relation::Indirect { INDIRECT_FACTOR } else { 1.0 } }
    /// What the goal has to do with `key`: the workload table's word, unless this machine's own measurement speaks
    /// against it. A reliable gain of a setting the table calls irrelevant or uncertain makes it an indirect one.
    fn relation(&self, key: &str) -> Relation {
        if let Some(r) = self.relations.borrow().get(key) { return *r; }
        let table = workload::relation(self.g, key);
        let r = if matches!(table, Relation::Irrelevant | Relation::Uncertain) && self.reliable_gain(key) { Relation::Indirect } else { table };
        self.relations.borrow_mut().insert(key.to_owned(), r);
        r
    }
    /// Whether the measurements on this machine show, beyond their noise, that some value of `key` wins by the margin of
    /// an indirect setting under this goal's weights.
    fn reliable_gain(&self, key: &str) -> bool {
        let Some(cal) = self.p.calibration.as_ref() else { return false };
        if calib::excluded(key) || self.goal_role(key) { return false; }
        let need = self.p.margins.measured * INDIRECT_FACTOR;
        let base = self.p.boot_default(key).or_else(|| self.p.cur(key)).map(str::to_owned);
        if self.jkeys.contains(key) {
            let (Some(j), Some(reference)) = (self.joint.as_ref(), cal.model_ref(key)) else { return false };
            if self.seen_verdict(key) != Some(true) { return false; }
            let base = base.filter(|b| j.holds(key, b)).unwrap_or(reference.to_string());
            let from = [(key.to_owned(), base.clone())];
            return j.values(key).into_iter().chain([reference.to_string()]).any(|v| v != base && !self.p.measured_unsafe(key, &v) && {
                let (mean, var) = j.eval_diff(&[(key.to_owned(), v)], &from);
                mean - model::RISK_Z * var.max(0.0).sqrt() >= need
            });
        }
        let Some((stored, values)) = cal.values(key, base.as_deref().unwrap_or("")) else { return false };
        let base = base.unwrap_or(stored);
        values.iter().filter(|v| **v != base && !self.p.measured_unsafe(key, v)).filter_map(|v| cal.get(key, &base, v, self.blend())).any(|m| {
            let gain: f64 = m.objectives().iter().zip([self.w.latency, self.w.throughput, self.w.power, self.w.footprint]).map(|(y, w)| y.unwrap_or(0.0) * w).sum();
            self.evidence(&m) >= RELIABLE_RUNS && gain >= need
        })
    }
    /// Of two values that win by about the same, the one in effect stays: it saves a change. Not for another scene's
    /// preset, whose live values belong to the current scene.
    fn favour_live(&self, key: &str, reference: &Cand, alts: &mut [Cand]) {
        if self.p.target_profile.is_some() { return; }
        let (Some(live), margin) = (self.p.cur(key), self.pick_margin(key)) else { return };
        let base = self.u(reference);
        if let Some(c) = alts.iter_mut().find(|c| vstr(&c.value) == live) {
            if self.u(c) - base >= margin { c.dev -= self.p.margins.for_measurement(self.measured_score(key)) / MODESTY; }
        }
    }
    /// Index of the winning alternative, None = the reference stays.
    fn pick(&mut self, key: &str, reference: &Cand, alts: &mut [Cand]) -> Option<usize> {
        self.favour_live(key, reference, alts);
        let base = self.u(reference);
        let margin = self.pick_margin(key);
        let mut trace = vec![json!({"value": if reference.value.is_null() { json!("(leave)") } else { reference.value.clone() }, "u": round2(base),
                                    "fx": reference.fx.to_json(), "modesty": round2(MODESTY * reference.dev), "score_fx": reference.fx.score_json(), "score_modesty": MODESTY * reference.dev, "margin": margin})];
        let mut best: Option<(f64, usize)> = None;
        for (i, c) in alts.iter().enumerate() {
            let u = self.u(c);
            trace.push(json!({"value": c.value, "u": round2(u), "fx": c.fx.to_json(), "modesty": round2(MODESTY * c.dev), "score_fx": c.fx.score_json(), "score_modesty": MODESTY * c.dev}));
            if best.map_or(true, |(b, _)| u > b) { best = Some((u, i)); }
        }
        self.scores.insert(key.to_owned(), Value::Array(trace));
        best.filter(|(u, _)| u - base >= margin).map(|(_, i)| i)
    }
    /// Scored knob: writes the winner, or the reference if it is a real value.
    /// Returns the value in effect afterwards (live value when left alone).
    /// Scored knob anchored at the boot default (when captured):
    /// * the boot value is the reference; an alternative equal to it lends it its effects;
    /// * distance from the anchor costs modesty (log2 for numbers), and numbers may
    ///   move at most 2x from it (x 2^(2*evidence) for evidence-driven knobs);
    /// * guard rollbacks add stability cost; two rollbacks retire the key's alternatives.
    fn choose(&mut self, key: &'static str, reference: Cand, alts: Vec<Cand>) -> Option<String> {
        if !self.available(key) { return None; }
        let (reference, mut alts) = self.anchor(key, reference, alts);
        // Reference for the measurements: anchor, else live value, else what was live while calibrating.
        let ref_str = if !reference.value.is_null() { Some(vstr(&reference.value)) } else {
            self.p.cur(key).map(str::to_owned).or_else(|| self.p.calibration.as_ref().and_then(|c| c.values(key, "")).map(|(r, _)| r))
        };
        alts.retain(|c| !self.p.measured_unsafe(key, &vstr(&c.value)) && self.p.refusal(key, &vstr(&c.value)).is_none());
        // The POLL-only C-state cap is never a candidate (not benchmarked, not tuned).
        if key == "cpu.cstate_max" { let names = self.poll_names(); alts.retain(|c| !tune::poll_only_cstate(&names, &vstr(&c.value))); }
        // Costs no calibration run can see (sustained idle power and heat of capped C-states): every
        // candidate pays them, whether its effects are estimates or measurements.
        for c in alts.iter_mut() { c.fx.risk += unseen_cost(self.p, key, &vstr(&c.value)); }
        let learned = self.p.learned_risk(key).unwrap_or(0.0);
        for c in &alts { if c.fx.risk - learned < -1e-9 { self.risk.insert((key.to_owned(), vstr(&c.value)), c.fx.risk - learned); } }
        // Measurements replace the estimates only where the benchmarks can see the knob.
        if let (Some(r), true) = (ref_str, self.seen(key)) { let b = self.blend(); for c in alts.iter_mut() { self.p.apply_measured(b, key, &r, &vstr(&c.value), c); } }
        self.choose_raw(key, reference, alts)
    }

    fn anchor(&self, key: &str, mut reference: Cand, mut alts: Vec<Cand>) -> (Cand, Vec<Cand>) {
        let learned = self.p.learned_risk(key);
        let Some(d0) = self.p.boot_default(key).map(str::to_owned) else {
            match learned { Some(l) => for c in alts.iter_mut() { c.fx.risk += l; }, None => alts.clear() }
            return (reference, alts);
        };
        let strength = if key == "vm.watermark_scale_factor" { self.p.evidence.reclaim_strength() } else { 0.0 };
        let max_dist = 1.0 + 2.0 * strength;
        let fx0 = alts.iter().find(|c| vstr(&c.value) == d0).map(|c| c.fx).unwrap_or_default();
        alts.retain(|c| vstr(&c.value) != d0);
        match learned { Some(l) => for c in alts.iter_mut() { c.fx.risk += l; }, None => alts.clear() }
        let cal = self.p.calibration.as_ref();
        let share = self.blend();
        let seen = |v: &str| cal.and_then(|c| c.get(key, &d0, v, share)).map_or(0.0, |m| self.evidence(&m));
        alts.retain_mut(|c| match dose_dist(key, &vstr(&c.value), &d0) {
            // Measured twice or more: one more doubling is allowed.
            Some(d) if d > max_dist && !(d <= max_dist + 1.0 && seen(&vstr(&c.value)) >= 2.0) => false,
            Some(d) => { c.dev += 0.1 * d; c.fx = sub(c.fx, fx0); true }
            None => { c.dev += 0.1; c.fx = sub(c.fx, fx0); true }
        });
        let v = d0.parse::<i64>().map(Value::from).unwrap_or_else(|_| json!(d0));
        reference = Cand { value: v, fx: Fx::default(), dev: 0.0, why: self.p.defaults.as_ref().map_or("", |d| d.describe(key)).into() };
        (reference, alts)
    }

    fn choose_raw(&mut self, key: &'static str, reference: Cand, alts: Vec<Cand>) -> Option<String> {
        let measured = self.measured_score(key);
        let prev = std::mem::replace(&mut self.src, if self.p.learned_risk(key).is_none() { "retired" } else if measured { "measured" }
            else if key == "vm.watermark_scale_factor" && self.p.evidence.reclaim_strength() > 0.0 { "evidence" } else { "estimate" });
        let r = self.choose_pick(key, reference, alts);
        self.src = prev;
        r
    }
    fn choose_pick(&mut self, key: &'static str, reference: Cand, mut alts: Vec<Cand>) -> Option<String> {
        let picked = self.pick(key, &reference, &mut alts);
        // What would have won for a setting this goal is about.
        let need = self.u(&reference) + self.pick_margin(key) / self.factor(key);
        let missed = if picked.is_some() { None } else {
            alts.iter().filter(|c| self.u(c) >= need).max_by(|a, b| self.u(a).total_cmp(&self.u(b))).map(|c| c.value.clone())
        };
        let effect = self.settle_pick(key, reference, alts, picked);
        if let Some(value) = missed { self.left_out.insert(key, Left { why: WHY_INDIRECT.into(), code: Some("indirect_small"), value }); }
        effect
    }
    fn settle_pick(&mut self, key: &'static str, reference: Cand, alts: Vec<Cand>, picked: Option<usize>) -> Option<String> {
        match picked {
            Some(i) => {
                let c = &alts[i];
                let why = format!("{} {}", c.why, c.fx.explain(&self.w, c.dev));
                let v = c.value.clone();
                self.set_live(key, v.clone(), why);
                Some(vstr(&v))
            }
            None if !reference.value.is_null() => {
                let v = reference.value.clone();
                let margin = self.pick_margin(key);
                self.set_live(key, v.clone(), format!("{} No candidate beats it by {margin} for these weights.", reference.why));
                Some(vstr(&v))
            }
            None => self.p.cur(key).map(str::to_owned),
        }
    }
    /// When centurion-calibrate measured `key`, choose among the measured values by
    /// score (reference = boot/live value) instead of the structural rule.
    /// Numeric keys also get interpolated doses between measured values (see calib::curve).
    fn calibrated_choice(&mut self, key: &'static str) -> bool {
        let Some(cal) = self.p.calibration.as_ref() else { return false };
        let reference = self.p.boot_default(key).or_else(|| self.p.cur(key)).map(str::to_owned).unwrap_or_default();
        let Some((stored_ref, mut vals)) = cal.values(key, &reference) else { return false };
        // Measurements of the POLL-only cap (older runs) are context only, never a choice.
        if key == "cpu.cstate_max" { let names = self.poll_names(); vals.retain(|v| !tune::poll_only_cstate(&names, v)); }
        let reference = if reference.is_empty() { stored_ref } else { reference };
        let share = self.blend();
        // Only values that were found unsafe are on record (nothing measured): the rule stands.
        if !vals.iter().any(|v| *v != reference && cal.get(key, &reference, v, share).is_some()) { return false; }
        let mut alts: Vec<Cand> = vals.iter().filter(|v| **v != reference).map(|v| {
            let val = v.parse::<i64>().map(Value::from).unwrap_or_else(|_| json!(v));
            cand(val, Fx::default(), 0.2, format!("{key} = {v}."))
        }).collect();
        if let Ok(r) = reference.parse::<i64>() {
            let mut pts: Vec<(i64, calib::Measured)> = vals.iter().filter_map(|v| {
                let n = v.parse::<i64>().ok()?;
                Some((n, if n == r { calib::Measured::zero() }
                         else { cal.get(key, &reference, v, share)? }))
            }).collect();
            if !pts.iter().any(|(n, _)| *n == r) { pts.push((r, calib::Measured::zero())); }
            if pts.len() >= 3 && !cal.in_unsafe_set(key) && !calib::stepped(key) {
                for (v, m) in calib::curve(&pts) {
                    if vals.iter().any(|x| x.parse::<i64>().ok() == Some(v)) { continue; }
                    let mut c = cand(v, Fx::default(), 0.2, format!("{key} = {v} (dose interpolated between measured values)."));
                    overlay(&mut c.fx, m);
                    alts.push(c);
                }
            }
        }
        self.choose(key, leave(), alts);
        if let Some(v) = self.out.iter().find(|d| d.key == key).map(|d| vstr(&d.value)) { self.measured_only.insert(key, v); }
        true
    }
    /// `calibrated_choice` for a knob a rule knows (swappiness, page_cluster, elevator,
    /// read-ahead, preemption, defrag): the measurements decide only where the benchmarks can see
    /// the knob. On a blind knob every measured value scores zero, so the boot value won and the
    /// rule was skipped - "measured: no effect" overturned the rule, the opposite of what
    /// `SEEN_ALPHA` promises. The rule decides then; the joint pass still takes its value back on
    /// credible contrary evidence.
    fn measured_rule(&mut self, key: &'static str) -> bool { !self.goal_role(key) && self.seen(key) && self.calibrated_choice(key) }
    /// A part a row plays in this goal, which no measurement changes: on an X3D chip a game runs on the V-Cache die
    /// only, while the benchmark loops may land on either die; power saving has turbo off on both.
    fn goal_role(&self, key: &str) -> bool {
        match key {
            "cpu.x3d_mode" => self.p.x3d() && self.is(Goal::Gaming),
            "cpu.boost_ccd0" | "cpu.boost_ccd1" => self.p.x3d() && (self.is(Goal::Gaming) || self.is(Goal::PowerSave)),
            // Caps are measured on the quiet machine, one die or a light load at a time. That says nothing about a
            // game that shares the power limit with the graphics card, nor about a build on every core.
            "cpu.max_freq_ccd0" | "cpu.max_freq_ccd1" => !(self.p.x3d() && self.is(Goal::Desktop)),
            "cpu.max_perf_pct" => self.is(Goal::Gaming) || self.is(Goal::Throughput),
            // What stays off the game's cores, and which core type the game runs on.
            "wq.cpumask" | "irq.affinity" | "irq.nvme" | "irq.nvidia" | "cpu.epp_pcore" | "cpu.epp_ecore" => self.is(Goal::Gaming),
            // A game shares the power limit with the graphics card, which no benchmark loads.
            "cpu.floor_freq" => self.is(Goal::Gaming),
            // A numbered slot may name another drive or volume later: measured for the report, chosen by hand.
            "irq.nvme1" | "irq.nvme2" => true,
            // What a runaway real-time thread may take: a protection, chosen by hand.
            "kernel.sched_rt_runtime_us" => true,
            // Schedulers, driver modes and SMT change the whole machine: measured for the report, chosen by hand.
            k if calib::switch_key(k) => true,
            k => calib::file_key(k) && tune::find(k).is_some_and(tune::bound_storage),
        }
    }
    /// Value in effect after this rule set: decided, else live.
    fn eff(&self, key: &str) -> Option<String> {
        self.out.iter().find(|d| d.key == key).map(|d| vstr(&d.value)).or_else(|| self.p.cur(key).map(str::to_owned))
    }
}

fn round2(x: f64) -> f64 { (x * 100.0).round() / 100.0 }

pub struct SeenAssessment {
    pub z: Option<f64>,
    pub tests: usize,
    pub threshold: f64,
    incomplete: bool,
}

impl SeenAssessment {
    pub fn verdict(&self) -> Option<bool> { self.with_previous(None) }

    fn with_previous(&self, previous: Option<bool>) -> Option<bool> {
        let z = self.z?;
        if z >= self.threshold { return Some(true); }
        if self.incomplete { return None; }
        Some(seen_state(previous, z, self.threshold))
    }
}

/// Assess values separately on each weighted objective so a trade-off across
/// objectives remains observable even if its net utility is zero.
pub fn assess_seen(j: &model::Joint, key: &str) -> SeenAssessment {
    let (mut z, mut tests, mut incomplete) = (None::<f64>, 0, false);
    for val in j.values(key) {
        let alternative = (key.to_owned(), val);
        for objective in 0..4 {
            match j.seen_contrast(&alternative, objective) {
                model::SeenContrast::Score(score) => {
                    tests += 1;
                    z = Some(z.map_or(score, |best| best.max(score)));
                }
                model::SeenContrast::Insufficient => {
                    tests += 1;
                    incomplete = true;
                }
                model::SeenContrast::Unmodelled => {}
            }
        }
    }
    SeenAssessment { z, tests, threshold: seen_enter(tests), incomplete }
}

/// Bonferroni-corrected threshold for `m` tests: Φ⁻¹(1 − SEEN_ALPHA / (2m)) (Šidák's exact
/// Φ⁻¹(1 − (1 − (1 − α)^(1/m))/2) is within 0.01 of it for every m used here).
pub fn seen_enter(m: usize) -> f64 { seen_enter_at(m, SEEN_ALPHA) }

/// The same threshold at another family-wise `alpha` (the simulations compare with the old 5 %).
pub fn seen_enter_at(m: usize, alpha: f64) -> f64 {
    let target = 1.0 - alpha / (2.0 * m.max(1) as f64);
    let (mut lo, mut hi) = (0.0, 10.0);
    for _ in 0..80 { let mid = 0.5 * (lo + hi); if model::norm_cdf(mid) < target { lo = mid } else { hi = mid } }
    0.5 * (lo + hi)
}

/// With hysteresis: a knob seen before leaves "seen" only below `enter - SEEN_HYST`.
fn seen_state(prev: Option<bool>, z: f64, enter: f64) -> bool { z >= if prev == Some(true) { enter - SEEN_HYST } else { enter } }

/// Whether the benchmarks see `key` (no history).
pub fn seen_in(j: &model::Joint, key: &str) -> bool { assess_seen(j, key).verdict() == Some(true) }

/// Stability-objective cost of a value whose real price no calibration run can see (<= 0).
///
/// Capping C-states: every calibration window is shorter than a second and starts from a cooled die,
/// so it sees the faster wake-up and none of what follows - cores that never sleep burn idle power all
/// day, heat the package and leave the busy cores less boost headroom under a sustained load (on a
/// laptop the shared power limit is reached sooner; the fans run more). `≤ POLL` is the extreme: no
/// idle state at all, every idle CPU spins. It is priced so that only an overwhelming, measured gain
/// can buy it; shallower caps pay less, more the more states they take away.
/// `cpu.wake_latency_us` below the shallowest real C-state's exit latency is the same POLL-only
/// state reached through PM QoS, and pays the same.
fn unseen_cost(p: &Profile, key: &str, value: &str) -> f64 {
    const POLL_DESKTOP: f64 = -0.9;
    const POLL_LAPTOP: f64 = -1.2;
    let laptop = if p.battery { 1.5 } else { 1.0 };
    let poll = if p.battery { POLL_LAPTOP } else { POLL_DESKTOP };
    match key {
        "cpu.cstate_max" => {
            let Ok(i) = value.trim().parse::<usize>() else { return 0.0 };  // "all" = no cap
            let n = p.cstates.len();
            if n == 0 || i + 1 >= n { return 0.0; }
            if p.cstates[..=i].iter().all(|c| c.name.eq_ignore_ascii_case("POLL")) { return poll; }
            let cut = (n - 1 - i) as f64;
            -(0.10 + 0.08 * (cut - 1.0)) * laptop
        }
        "cpu.wake_latency_us" | "cpu.wake_latency_ccd1" => {
            let Ok(us) = value.trim().parse::<i64>() else { return 0.0 };
            if us <= 0 { return 0.0; }  // 0 = no constraint
            let shallowest = p.cstates.iter().filter(|c| !c.name.eq_ignore_ascii_case("POLL")).map(|c| c.latency_us).min();
            match shallowest { Some(s) if (us as u64) < s => poll, _ => 0.0 }
        }
        _ => 0.0,
    }
}

/// `anchor_dist` for a knob: None where the numbers are no doses (`calib::stepped`).
fn dose_dist(key: &str, a: &str, b: &str) -> Option<f64> { if calib::stepped(key) { None } else { anchor_dist(a, b) } }

/// log2 distance of two numeric values; None for text and for 0 against a non-zero value:
/// 0 switches the feature off (writeback throttling, boosted reclaim, background compaction,
/// APST, codec power-down), a mode change that costs like a choice. As a dose it sat ten or
/// more doublings away from any boot value, so the 2x trust region silently dropped every
/// "off" candidate whenever a boot snapshot existed.
fn anchor_dist(a: &str, b: &str) -> Option<f64> {
    let (x, y) = (a.parse::<f64>().ok()?, b.parse::<f64>().ok()?);
    if (x == 0.0) != (y == 0.0) { return None; }
    Some(((x.abs() + 1.0) / (y.abs() + 1.0)).log2().abs() + if x.signum() != y.signum() && x != 0.0 && y != 0.0 { 1.0 } else { 0.0 })
}

/// Measured effects replace the estimates in proportion to the evidence:
/// (n·measured + K·estimate) / (n + K), K = 1 run. One run halves the
/// estimate's say, five runs leave it a sixth. Every objective by its own
/// evidence: a noisy memory reading says nothing about the throughput one.
fn overlay(f: &mut Fx, m: calib::Measured) {
    const K: f64 = calib::ESTIMATE_RUNS;
    let mix = |est: &mut f64, i: usize, meas: Option<f64>| {
        let n = m.ns[i].max(0.0);
        if let Some(v) = meas { *est = (n * v + K * *est) / (n + K); }
    };
    mix(&mut f.lat, 0, m.lat);
    mix(&mut f.thr, 1, m.thr);
    mix(&mut f.pwr, 2, m.pwr);
    mix(&mut f.mem, 3, m.mem);
}

fn sub(a: Fx, b: Fx) -> Fx { fx(a.lat - b.lat, a.thr - b.thr, a.pwr - b.pwr, a.mem - b.mem, a.risk - b.risk) }

/// Pure rule set with the goal's default weights. Keys that do not exist on this machine are filtered later.
pub fn decide(goal: Goal, p: &Profile) -> Vec<Decision> { decide_weighted(goal, p, Weights::for_goal(goal)).0 }

/// Decisions plus the score trace and the notes, the hard-constraint messages last.
pub fn decide_weighted(goal: Goal, p: &Profile, w: Weights) -> (Vec<Decision>, Map<String, Value>, Vec<String>) {
    let Decided { decisions, scores, mut notes, constraints, .. } = decide_full(goal, p, w);
    notes.extend(constraints);
    (decisions, scores, notes)
}

/// [`decide_weighted`] with the notes (context, joint model, warnings) apart from the hard constraints.
fn decide_full(goal: Goal, p: &Profile, w: Weights) -> Decided {
    let mut pre = Vec::new();
    let w = measurement_frame(goal, p, w, &mut pre);
    let mut r = Rules { p, g: goal, w, out: Vec::new(), scores: Map::new(), notes: pre, joint: None, jkeys: BTreeSet::new(), seen: RefCell::new(BTreeMap::new()),
                          measured_only: BTreeMap::new(), risk: BTreeMap::new(), left_out: BTreeMap::new(), relations: RefCell::default(), search: Value::Null, src: "structural", jstat: BTreeMap::new() };
    r.joint = p.calibration.as_ref().and_then(|c| c.joint([w.latency, w.throughput, w.power, w.footprint], r.blend()));
    for k in p.field_risk.values().filter(|k| k.risk < 0.0) { r.notes.push(k.note()); }
    r.jkeys = r.joint.as_ref().map(|j| j.keys().into_iter().filter(|k| p.usable(k)).collect()).unwrap_or_default();
    cpu_rules(&mut r);
    memory_rules(&mut r);
    sched_rules(&mut r);
    // EEVDF / BORE / sched_ext rules mean nothing under Project C (their files are absent anyway).
    if p.project_c {
        r.out.retain(|d| !(d.key.starts_with("sched.") || d.key.starts_with("kernel.sched_")));
        r.notes.push("Project C (BMQ/PDS) kernel: scheduler rules skipped; the sched_timeslice= boot parameter is manual.".into());
    }
    io_rules(&mut r);
    device_rules(&mut r);
    r.src = "measured";
    signature_pass(&mut r);
    scope_pass(&mut r);
    r.src = "joint";
    joint_pass(&mut r);
    settle_dies(&mut r.out);
    settle_irqs(&mut r.out);
    r.src = "researched";
    let weighed = estimate_pass(&mut r);
    r.src = "structural";
    leftover_pass(&mut r);
    settle_dies(&mut r.out);
    settle_irqs(&mut r.out);
    r.src = "audit";
    repair_live(&mut r);
    if p.cur("sched.ext").is_some_and(|s|s!="none") {
        r.out.retain(|d| !crate::scx::fair_key(d.key));
        r.scores.retain(|k,_| !crate::scx::fair_key(k));
        r.notes.push("sched_ext active: fair-class scheduler tuning omitted.".into());
    }
    let mut notes = std::mem::take(&mut r.notes);
    let seen: BTreeMap<String, Option<bool>> = r.seen.borrow().iter().map(|(k, v)| (k.clone(), v.0)).collect();
    if !seen.is_empty() {
        let held = r.seen.borrow().values().filter(|v| v.1).count();
        let unknown = seen.values().filter(|v| v.is_none()).count();
        notes.push(format!("Seen: the benchmarks see {} of {} modelled knob(s){}; {unknown} unknown.",
                           seen.values().filter(|v| **v == Some(true)).count(), seen.len(),
                           if held > 0 { format!(" ({held} kept from the last matching run)") } else { String::new() }));
    }
    let constraints = enforce(&mut r.out, p);
    let skipped = finalize(goal, &mut r.out, p, std::mem::take(&mut r.left_out));
    let share = r.blend();
    for d in r.out.iter_mut() {
        let v = vstr(&d.value);
        d.risk = r.risk.get(&(d.key.to_owned(), v.clone())).copied().unwrap_or(0.0);
        if let Some((a, c)) = r.jstat.get(d.key) { (d.alone, d.in_context) = (Some(*a), Some(*c)); }
        if let (Some(cal), Some(rf)) = (p.calibration.as_ref(), p.boot_default(d.key).or_else(|| p.cur(d.key))) {
            if rf != v { d.n = cal.get(d.key, rf, &v, share).map(|m| m.evidence([r.w.latency, r.w.throughput, r.w.power, r.w.footprint])); }
        }
    }
    let relations = r.out.iter().map(|d| (d.key, r.relation(d.key))).collect();
    Decided { decisions: r.out, relations, scores: r.scores, notes, constraints, seen, skipped, used: r.w, search: r.search, weighed }
}

/// The last word on a decision set, before anything is predicted, compared or reported from it: values
/// as their rows store them, and nothing the machine cannot take or autotune's own audit rejects.
/// Returns the report's "skipped" list.
fn finalize(goal: Goal, out: &mut Vec<Decision>, p: &Profile, left_out: BTreeMap<&'static str, Left>) -> Vec<Value> {
    let mut skipped: Vec<Value> = left_out.into_iter().filter(|(k, _)| !out.iter().any(|d| d.key == *k)).map(|(k, e)| match e.code {
        None => json!({"key": k, "why": e.why}),
        Some(code) => json!({"key": k, "why": e.why, "code": code, "value": e.value, "workloads": workload::keys(goal, k), "note": workload::of(k).map(|s| s.note)}),
    }).collect();
    let mut drop = |k: &str, why: String| skipped.push(json!({"key": k, "why": why}));
    out.retain_mut(|d| {
        // The launch block's slice is no row (see `assemble`).
        let Some(t) = tune::find(d.key) else { return d.key == SLICE_KEY };
        if !p.usable(d.key) {
            if p.unusable.get(d.key) == Some(&true) { drop(d.key, "not available on this machine/kernel".into()); }
            return false;
        }
        match validate_static(t, &d.value) {
            Ok(v) => {
                d.value = match t.kind { tune::Kind::Int { .. } => json_value(&v), _ => Value::String(v) };
                true
            }
            Err(e) => { drop(d.key, e); false }
        }
    });
    // Invariant: nothing autotune emits may fail its own audit.
    let values: Map<String, Value> = out.iter().filter(|d| d.key != SLICE_KEY).map(|d| (d.key.to_owned(), d.value.clone())).collect();
    for is in audit(&values, &p.audit_ctx()).into_iter().filter(|i| i.reject) {
        out.retain(|d| d.key != is.key);
        drop(&is.key, format!("safety audit: {}", is.msg));
    }
    skipped
}

/// The power context the preset will run in: a power profile (the scene's, else the live one) on AC,
/// or on battery for the power-saving goal. Its firmware limits are those of the newest calibration
/// session in that profile and source.
pub fn target_context(goal: Goal, p: &Profile) -> Value {
    let power = if goal == Goal::PowerSave { "battery" } else { "ac" };
    let profile = p.target_profile.clone().or_else(|| match &p.live_profile { Some(l) => l.clone(), None => crate::calctx::current_profile() });
    let like = p.calibration.as_ref().and_then(|c| c.context_like(profile.as_deref(), power));
    like.unwrap_or_else(|| json!({"profile": profile, "power": power}))
}

/// The decision's power profile, resolved once per request: the scene's when one is targeted (the
/// provider is not asked), else the live one read now. The prefit, the weight variants, the prediction and the
/// history all read the profile through `target_context`; each used to read the platform profile
/// again, so a profile switched mid-request put parts of one decision in different contexts.
fn resolve_live_profile(target: &Option<String>, read: impl FnOnce() -> Option<String>) -> Option<Option<String>> {
    if target.is_some() { return None; }
    Some(read())
}

/// The live profile moved away from the one the decision was made for: (decided for, live now).
fn profile_drift(p: &Profile, now: impl FnOnce() -> Option<String>) -> Option<(Option<String>, Option<String>)> {
    if p.target_profile.is_some() { return None; }
    let decided = p.live_profile.clone()?;
    let live = now();
    (live != decided).then_some((decided, live))
}

/// Sets up how the signature is read for this goal - which power source the power models use,
/// the context mixture (the target context, cool and heat-soaked by the heat weight) - and returns
/// the weights with the CPU-GPU budget credit. One note per adjustment.
fn measurement_frame(goal: Goal, p: &Profile, mut w: Weights, notes: &mut Vec<String>) -> Weights {
    let Some(cal) = p.calibration.as_ref() else { return w };
    let src = if goal == Goal::PowerSave { calib::PowerSrc::Battery } else { calib::PowerSrc::Rapl };
    cal.set_power_pref(src);
    for ph in [calib::Phase::Idle, calib::Phase::Load] {
        if let Some(used) = cal.pwr_source(ph) {
            if used != src { notes.push(format!("Power ({}): no {} measurements yet, the {} ones stand in (a calibration session {} measures what this goal sees).",
                                                ph.name(), src.label(), used.label(), if src == calib::PowerSrc::Battery { "on battery" } else { "on AC" })); }
        }
    }
    let desc = target_context(goal, p);
    // The models are coded against this context's knob references (a no-op after `prefit`).
    cal.set_target_cx(Some(calib::Calibration::context_id(&desc)));
    let dims = calib::Calibration::ctx_dims(&desc);
    let heat_known = cal.rows.iter().any(|r| r.cfg.iter().any(|(k, v)| k == "ctx.heat" && v == "hot"));
    let hot: model::Cfg = dims.iter().cloned().chain(std::iter::once(("ctx.heat".to_owned(), "hot".to_owned()))).collect();
    let t = if heat_known && w.heat > 0.0 { vec![(1.0 - w.heat, dims), (w.heat, hot)] } else { vec![(1.0, dims)] };
    cal.set_target(t);
    if let Some((n, cov, _)) = cal.predcheck_summary(50).filter(|x| x.0 >= 10 && x.1 < 0.7) {
        notes.push(format!("Warning: only {:.0} % of the last {n} confirmation/verify measurements fell inside the predicted ±2 sd: the model's intervals are too narrow, treat its gains with caution.", cov * 100.0));
    }
    if let Some((z, n)) = cal.predcheck_optimism(50) {
        notes.push(format!("Warning: over the last {n} confirmed session phase(s) the measured gain fell {:.1} sd short of the prediction on average: the predicted gains are optimistic (the configuration checked is the one predicted best, which favours lucky estimates) - expect less than predicted.", -z));
    }
    if cal.contexts.len() > 1 { notes.push(format!("Context: decided for {} (the calibration measured {} context(s)).", crate::calctx::describe(&desc), cal.contexts.len())); }
    if heat_known && w.heat > 0.0 { notes.push(format!("Heat: {:.0} % of the weight on heat-soaked running (pre-heated calibration runs).", w.heat * 100.0)); }
    // CPU-GPU budget: what the GPU makes of a watt the CPU leaves it.
    if w.budget > 0.0 && p.nvidia_dgpu && p.on_ac != Some(false) && goal != Goal::PowerSave {
        let lim = &desc["limits"];
        let ppab = lim["gpu_nv_ppab"].as_f64().unwrap_or(0.0);
        let ctgp = lim["gpu_nv_ctgp"].as_f64();
        // Only a coupling measured in this decision's context (profile, power source, limits, adapter) counts.
        let here = crate::calctx::coupling_context(&desc);
        let measured = cal.coupling.as_ref().filter(|c| c["reliable"] == true && c["c"].is_number() && c["context"] == here);
        if measured.is_none() && cal.coupling.as_ref().is_some_and(|c| c["reliable"] == true && c["c"].is_number()) {
            notes.push("CPU-GPU budget: the measured coupling belongs to another profile, power source, power limit or adapter (or predates context recording): the firmware estimate stands in.".into());
        }
        let cpu_w = measured.and_then(|c| c["cpu_w"].as_f64()).or_else(|| cal.ref_w.get("game_w").copied()).or_else(|| cal.ref_w.get("pkg_w").copied());
        let gpu_w = measured.and_then(|c| c["gpu_w"].as_f64()).or_else(|| ctgp.map(|c| c + ppab));
        match (cpu_w, gpu_w) {
            _ if measured.is_none() && ppab <= 0.0 => notes.push("CPU-GPU budget: no Dynamic Boost recorded for this context (or the dGPU was off while calibrating): power is weighed as heat and battery only.".into()),
            (Some(cw), Some(gw)) if cw > 0.0 && gw > 0.0 => {
                let (c, eps, how) = match measured {
                    Some(m) => (m["c"].as_f64().unwrap_or(0.0), m["eps"].as_f64().unwrap_or(0.35), "measured (centurion-calibrate --gpu-coupling)"),
                    // Dynamic Boost moves at most its ceiling: a 30 % CPU saving is the size the credit is sized for.
                    None => ((ppab / (0.3 * cw)).min(1.0), 0.35, "from the firmware's Dynamic Boost ceiling and an assumed GPU clock elasticity of 0.35 - run centurion-calibrate --gpu-coupling for the real figure"),
                };
                let k = (c * eps * cw / gw).clamp(0.0, 0.5);
                // A weight never exceeds 3 (`with_overrides`): a verification could not repeat it.
                let add = (w.budget * w.throughput * k).min(3.0 - w.power);
                if add >= 0.005 {
                    notes.push(format!("CPU-GPU budget: the GPU gets {:.0} % of a watt the CPU saves, a GPU watt buys {eps:.2} of its share in clock (CPU {cw:.0} W, GPU {gw:.0} W; {how}): power weight {:.2} -> {:.2}.",
                                       c * 100.0, w.power, w.power + add));
                    w.power += add;
                }
            }
            _ => notes.push("CPU-GPU budget: no CPU/GPU power levels known yet (calibrate once): no credit.".into()),
        }
    }
    w
}

// ── joint decision (interactions between knobs) ──────────────────────────────

impl<'a> Rules<'a> {
    fn poll_names(&self) -> Vec<&str> { self.p.cstates.iter().map(|c| c.name.as_str()).collect() }
    /// Candidate values of a calibrated knob with their cost, index 0 = `reference`. Same
    /// constraints as `anchor`: boot-default trust region, unsafe values, retired keys, learned risk.
    fn level_costs(&self, key: &str, reference: &str, values: &[String]) -> Vec<(String, f64)> {
        let mut out = vec![(reference.to_owned(), 0.0)];
        let Some(learned) = self.p.learned_risk(key) else { return out };
        let d0 = self.p.boot_default(key).map(str::to_owned);
        let cal = self.p.calibration.as_ref();
        let share = self.blend();
        let strength = if key == "vm.watermark_scale_factor" { self.p.evidence.reclaim_strength() } else { 0.0 };
        let max_dist = 1.0 + 2.0 * strength;
        for v in values {
            if v == reference || self.p.measured_unsafe(key, v) || self.p.refusal(key, v).is_some() { continue; }
            if key == tune::MGLRU_MIN_TTL && !tune::mglru_ttl_supported(v, self.p.mglru_ttl_step_ms) { continue; }
            if key == "cpu.cstate_max" && tune::poll_only_cstate(&self.poll_names(), v) { continue; }
            let mut dev = 0.2;
            if let Some(d0) = &d0 {
                let seen = cal.and_then(|c| c.get(key, d0, v, share)).map_or(0.0, |m| self.evidence(&m));
                match dose_dist(key, v, d0) {
                    Some(d) if d > max_dist && !(d <= max_dist + 1.0 && seen >= 2.0) => continue,
                    Some(d) => dev += 0.1 * d,
                    None => dev += 0.1,
                }
            }
            out.push((v.clone(), -JOINT_MODESTY * dev + self.w.stability * (learned + self.intrinsic_risk(key, v))));
        }
        out
    }
    /// Stability cost the rules gave `key` = `value`; without a rule's price, the cost no benchmark
    /// sees ([`unseen_cost`], 0 for most keys). A price set by `choose` already holds that cost.
    fn intrinsic_risk(&self, key: &str, value: &str) -> f64 {
        self.risk.get(&(key.to_owned(), value.to_owned())).copied().unwrap_or_else(|| unseen_cost(self.p, key, value))
    }
    /// Value in effect for a model knob that the rules already decided (context for the joint search).
    fn context_value(&self, key: &str) -> Option<String> {
        model_value(key, &|k| self.eff(k), self.p.io.bps, self.p.ram_kb * 1024)
    }
}

/// The last check of a joint choice: the whole configuration (the fixed context included) against the
/// unsafe sets. A change of the search that completes one goes back to its starting value, one at a
/// time, until none is complete or nothing of the search's own is left in it. Returns how many went back.
fn revert_unsafe(prob: &model::Problem, sel: &mut [usize], start: &[usize]) -> usize {
    let mut n = 0;
    while prob.violates(&prob.cfg(sel)) {
        let cfg = prob.cfg(sel);
        let hit: Vec<&model::Cfg> = prob.bad.iter().filter(|b| b.iter().all(|kv| cfg.contains(kv))).collect();
        let Some(i) = (0..sel.len()).find(|&i| sel[i] != start[i] && sel[i] > 0
            && hit.iter().any(|b| b.iter().any(|(k, v)| *k == prob.keys[i] && *v == prob.cands[i][sel[i]].0))) else { break };
        sel[i] = start[i];
        n += 1;
    }
    n
}

/// The measured joint model decides the calibrated knobs together: it searches the best
/// combination for this goal's weights (posterior mean minus a risk term, minus modesty and
/// learned risk), then drops every change whose in-context gain does not clear the margin with
/// confidence. The rules' and the per-knob choices made before are the starting point (the
/// outcome is never worse than them under the model); THP and the dirty window, which are
/// not single knobs, and per-CCD role variants stay as fixed context.
fn joint_pass(r: &mut Rules) {
    let margin = r.p.margins.measured;
    let Some(cal) = r.p.calibration.as_ref() else { return };
    // Later decisions still report observability after this pass takes the model.
    for key in &r.jkeys { r.seen(key); r.relation(key); }
    let Some(joint) = r.joint.take() else { return };
    let (mut keys, mut cands, mut fixed) = (Vec::new(), Vec::new(), Vec::new());
    // Per searched knob, whether index 0 is a boot value other than the model's reference.
    let mut anchored: Vec<bool> = Vec::new();
    let mut unmeasured_boot: Vec<String> = Vec::new();
    for key in joint.keys() {
        // A knob this machine lacks holds no value: neither searched nor context.
        if !r.p.usable(&key) { continue; }
        // The target context's reference (references are kept per measurement context).
        let Some(reference) = cal.model_ref(&key) else { continue };
        if tune::find(&key).is_none() || calib::excluded(&key) || r.goal_role(&key) || !r.admits(&key) || covered(&r.out, &key) {
            if let Some(v) = r.context_value(&key) { if v != reference { fixed.push((key.clone(), v)); } }
            continue;
        }
        // Not searched (the boot default was never measured, or a rule chose a value never measured):
        // the key still holds a value in the final profile. A value the model measured is
        // a known constant of the search (its interactions and unsafe combinations count); an
        // unmeasured one cannot be modelled and no level is made up for it.
        let known_fixed = |v: Option<String>| v.filter(|v| *v != reference && joint.values(&key).contains(v));
        // The machine boots with another value than the calibration started from: decided against the
        // boot value when that was measured too.
        let boot = r.p.boot_default(&key).filter(|d| *d != reference).map(str::to_owned);
        if let Some(d) = boot.as_ref().filter(|d| !joint.holds(&key, d)) {
            unmeasured_boot.push(format!("{key} = {d}"));
            if let Some(v) = known_fixed(r.context_value(&key)) { fixed.push((key.clone(), v)); }
            continue;
        }
        let step = if key == tune::MGLRU_MIN_TTL { r.p.mglru_ttl_step_ms } else { 1 };
        let mut values = joint.values(&key);
        if boot.is_some() { values.push(reference.clone()); }
        let zero = boot.as_ref().unwrap_or(&reference);
        let values = if cal.in_unsafe_set(&key) || calib::stepped(&key) { values } else { model::with_mids(zero, &values, step) };
        let c = r.level_costs(&key, zero, &values);
        // A rule chose a value that was never measured: nothing to weigh it against, it stays.
        let ruled = r.out.iter().find(|d| d.key == key.as_str()).map(|d| vstr(&d.value));
        if ruled.as_ref().is_some_and(|v| !c.iter().any(|(x, _)| x == v)) {
            if let Some(v) = known_fixed(ruled) { fixed.push((key.clone(), v)); }
            continue;
        }
        if c.len() > 1 { keys.push(key); cands.push(c); anchored.push(boot.is_some()); }
        else if let Some(b) = boot { fixed.push((key, b)); }
    }
    if !unmeasured_boot.is_empty() {
        r.notes.push(format!("Joint model: {} knob(s) not weighed, their boot value was never measured ({}): a calibration from this boot state measures them.",
                             unmeasured_boot.len(), unmeasured_boot.join(", ")));
    }
    if keys.is_empty() { return; }
    let start: Vec<usize> = keys.iter().zip(&cands).map(|(k, c)| {
        r.out.iter().find(|d| d.key == k.as_str()).and_then(|d| c.iter().position(|(v, _)| *v == vstr(&d.value))).unwrap_or(0)
    }).collect();
    // A value a rule chose is prior knowledge (kernel documentation, this machine's evidence), not
    // a candidate that has to prove itself again: it pays neither margin nor modesty, and it goes
    // back to the reference only when the measurements put it below the reference with
    // confidence (KEEP_Z) - not when the benchmarks merely fail to see what it does. Learned
    // rollback risk still counts in full. A value picked from the measurements alone (no rule
    // behind it) has no such standing: it must pay in context like any other change.
    let ruled: Vec<bool> = keys.iter().zip(&cands).zip(&start).map(|((k, c), s)| *s > 0 && r.measured_only.get(k.as_str()) != Some(&c[*s].0)).collect();
    for (i, c) in cands.iter_mut().enumerate() {
        if !ruled[i] { continue; }
        // (The stability cost the rule itself gave its value is not charged again here: the rule chose
        // the value with that cost already paid by its expected benefit. `level_costs` charges it to
        // every other value, i.e. to changes only the measurements propose.)
        let learned = r.w.stability * r.p.learned_risk(&keys[i]).unwrap_or(0.0);
        let zero = [(keys[i].clone(), c[0].0.clone())];
        let sd = joint.eval_diff(&[(keys[i].clone(), c[start[i]].0.clone())], &zero).1.max(0.0).sqrt();
        c[start[i]].1 = learned + margin + (KEEP_Z + model::RISK_Z) * sd;
    }
    // A setting the goal touches only on the side has to win by more.
    for (i, c) in cands.iter_mut().enumerate() {
        if ruled[i] { continue; }
        for level in c.iter_mut().skip(1) { level.1 -= margin * (r.factor(&keys[i]) - 1.0); }
    }
    // Stability between runs: a change in effect now (the applied preset's) keeps a head start
    // (INCUMBENT). Not for another scene's preset: the live value belongs to the current scene.
    if r.p.target_profile.is_none() {
        for (i, c) in cands.iter_mut().enumerate() {
            if ruled[i] { continue; }
            if let Some(live) = r.p.cur(&keys[i]) { model::favour_incumbent(c, live, margin); }
        }
    }
    let mut prob = model::Problem::new(&joint, keys.clone(), cands.clone(), fixed, model::RISK_Z, margin, cal.unsafe_sets.clone());
    prob.anchor(anchored);
    // Soft-unsafe combinations (the calibration's memory brake fired twice under them): allowed, at a
    // stability cost.
    prob.soft = cal.soft_unsafe.clone();
    prob.soft_cost = r.w.stability * SOFT_UNSAFE_COST;
    let mut rng = model::Rng::new(0x5EED);
    let mut sel = prob.optimize(&start, &mut rng, 8);
    if prob.score(&sel, 0.0) < prob.score(&start, 0.0) - 1e-9 { sel = start.clone(); }
    let found = sel.clone();
    let mut dropped = prob.prune(&mut sel, model::RISK_Z, margin);
    let pruned = sel.clone();
    let reverted = revert_unsafe(&prob, &mut sel, &start);
    // Historical checks use phase utilities, not the joint preset's marginal
    // gains. Treat sustained optimism as bounded *extra risk*, not a literal
    // subtraction from every predicted effect. No extra risk for a rule's value.
    let penalties = calib::Phase::ALL.map(|phase| {
        joint.model(phase.idx()).and_then(|_| cal.predcheck_penalty(phase, r.g.key()))
    });
    let extra: Vec<f64> = keys.iter().map(|k| penalties.iter().enumerate().filter_map(|(i, p)| {
        joint.model(i).filter(|m| m.space.has(k)).and_then(|_| p.map(|(z, _)| z))
    }).fold(0.0f64, f64::max)).collect();
    // The search's trace for the report: the start, what the search found and every elimination in order,
    // each with the margin it had to clear.
    let round3 = |x: f64| (x * 1000.0).round() / 1000.0;
    let picks = |s: &[usize]| -> Map<String, Value> { (0..keys.len()).filter(|&i| s[i] > 0).map(|i| (keys[i].clone(), json!(cands[i][s[i]].0))).collect() };
    let step = |stage: &str, from: &[usize], (i, m, sd): &(usize, f64, f64), z: f64| json!({"stage": stage, "key": keys[*i], "value": cands[*i][from[*i]].0,
        "gain": round3(*m), "sd": round3(*sd), "z": round3(z), "lower": round3(m - z * sd), "margin": margin, "rule": ruled[*i]});
    let mut steps: Vec<Value> = dropped.iter().map(|d| step("margin", &found, d, model::RISK_Z)).collect();
    steps.extend((0..keys.len()).filter(|&i| sel[i] != pruned[i]).map(|i| json!({"stage": "unsafe", "key": keys[i], "value": cands[i][pruned[i]].0, "back_to": cands[i][sel[i]].0})));
    let before_guard = sel.clone();
    let mut optimism_dropped = BTreeSet::new();
    if extra.iter().any(|&z| z > 0.0) {
        let corrected = prob.prune_optimism(&mut sel, margin, |i, _| {
            // Even an alternative selected on a rule-governed key must not
            // make this extra guard undo the independently justified choice.
            if ruled[i] { 0.0 } else { extra[i] }
        });
        optimism_dropped.extend(corrected.iter().map(|d| d.0));
        steps.extend(corrected.iter().map(|d| step("optimism", &before_guard, d, model::RISK_Z + extra[d.0])));
        let evidence = calib::Phase::ALL.into_iter().zip(penalties).filter_map(|(phase, p)|
            p.map(|(z, n)| format!("{} +{z:.2} sd ({n} sessions)", phase.name()))).collect::<Vec<_>>().join(", ");
        r.notes.push(format!("Historical optimism guard: {evidence}; {} measurement-selected change(s) dropped by the extra confidence margin. Raw predictions are unchanged.", corrected.len()));
        dropped.extend(corrected);
    }
    if reverted > 0 { r.notes.push(format!("Joint model: {reverted} change(s) went back to the per-knob choice: with the settings held fixed they formed a combination found unsafe.")); }
    r.search = json!({"searched": keys.len(), "margin": margin, "risk_z": model::RISK_Z, "modesty": JOINT_MODESTY, "incumbent": margin,
                      "start": picks(&start), "found": picks(&found), "eliminated": steps, "final": picks(&sel)});
    let cfg0 = prob.cfg(&start);
    let marg = prob.marginals(&sel);
    let mut kept = 0usize;
    for (i, key) in keys.iter().enumerate() {
        if sel[i] == start[i] { if ruled[i] { kept += 1; } continue; }
        let value = cands[i][sel[i]].0.clone();
        let zero = [(key.clone(), cands[i][0].0.clone())];
        let mut stat = None;
        let why = if sel[i] == 0 && ruled[i] {
            let (m, v) = joint.eval_diff(&[(key.clone(), cands[i][start[i]].0.clone())], &zero);
            let sd = v.max(0.0).sqrt();
            // The benchmarks' verdict and the stability record's price are two things: say which one it was.
            let price = r.w.stability * r.p.learned_risk(key).unwrap_or(0.0);
            let reason = if price < 0.0 && m + KEEP_Z * sd >= 0.0 { format!("the benchmarks do not find it worse; its stability record (guard rollbacks, events in use) costs {price:+.3}, and that decides: the rule's choice goes back to the reference.") }
                else if price < 0.0 { format!("worse with confidence (its stability record costs another {price:+.3}), so the rule's choice goes back to the reference.") }
                else { "worse with confidence, so the rule's choice goes back to the reference.".to_owned() };
            format!("Joint model: {} = {} measured {:+.3} (±{:.3}) against the reference on this machine - {reason}", key, cands[i][start[i]].0, m, sd)
        } else if sel[i] == 0 && optimism_dropped.contains(&i) {
            let d = dropped.iter().find(|d| d.0 == i);
            format!("Historical optimism guard: a candidate for {} adds {:+.3} (±{:.3}) in context, but does not clear the extra +{:.2} sd confidence margin; back to the reference.",
                    key, d.map_or(0.0, |d| d.1), d.map_or(0.0, |d| d.2), extra[i])
        } else if sel[i] == 0 {
            let d = dropped.iter().find(|d| d.0 == i);
            format!("Joint model: {} = {} looked good alone but next to the other chosen settings it adds {:+.3} (±{:.3}); back to the reference.",
                    key, cands[i][start[i]].0, d.map_or(0.0, |d| d.1), d.map_or(0.0, |d| d.2))
        } else {
            let m = marg.iter().find(|m| m.0 == i);
            let (alone, av) = joint.eval_diff(&[(key.clone(), value.clone())], &zero);
            stat = m.map(|m| ([alone, av.max(0.0).sqrt()], [m.1, m.2]));
            format!("Joint model: {} = {}: {:+.3} alone, {:+.3} (±{:.3}) next to the other chosen settings.", key, value, alone, m.map_or(0.0, |m| m.1), m.map_or(0.0, |m| m.2))
        };
        let Some(t) = tune::find(key) else { continue };
        let v = value.parse::<i64>().map(Value::from).unwrap_or_else(|_| json!(value));
        r.set_live(t.key, v, why);
        if let Some(st) = stat { r.jstat.insert(t.key, st); }
    }
    let cfg = prob.cfg(&sel);
    let base = prob.base();
    let (mu, var) = joint.eval_diff(&cfg, &base);
    let mu0 = joint.eval_diff(&cfg0, &base).0;
    r.notes.push(format!("Joint model: {} calibrated change(s) predicted {:+.3} ± {:.3} weighted gain for this goal (per-knob choices alone: {:+.3}).",
                         sel.iter().filter(|s| **s > 0).count(), mu, var.sqrt(), mu0));
    let blind = keys.iter().enumerate().filter(|(i, k)| ruled[*i] && sel[*i] == start[*i] && !seen_in(&joint, k)).count();
    if kept > 0 {
        r.notes.push(format!("Joint model: {kept} rule-based choice(s) kept{}; a rule's choice is dropped only when the measurements put it below the reference with confidence.",
                             if blind > 0 { format!(" ({blind} of them on knobs the benchmarks cannot see on this machine)") } else { String::new() }));
    }
}

// ── memory ───────────────────────────────────────────────────────────────────

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
enum Pace { Slow, Default, Fast }

/// Effects of one THP configuration relative to (madvise, no mTHP, max_ptes_none 511, default pace).
/// Memory costs come from two mechanisms the kernel docs describe: with
/// enabled=always a page fault in any 2 MB-aligned anonymous range may take a
/// whole huge page (RSS bloat of sparse heaps), and khugepaged fills up to
/// max_ptes_none empty slots per collapsed range. The deferred-split shrinker
/// only gives that back under memory pressure, so at idle it stays "used".
fn thp_fx(always: bool, mthp: bool, ptes: u32, pace: Pace) -> (Fx, f64) {
    let scope = if always { 1.0 } else { 0.25 };
    let pf = ptes as f64 / 511.0;
    let (mut f, mut dev) = (Fx::default(), 0.0);
    if always { f.thr += 0.20; f.lat += 0.05; f.mem -= 0.45; f.risk -= 0.05; dev += 0.5; }
    f.mem += 0.35 * scope * (1.0 - pf);
    f.thr -= 0.10 * scope * (1.0 - pf);
    dev += 0.1 * (1.0 - pf);
    if mthp { let g = if always { 1.0 } else { 0.4 }; f.thr += 0.06 * g; f.lat += 0.03 * g; f.mem -= 0.08 * g; dev += 0.3; }
    match pace {
        Pace::Fast => { f.thr += 0.05 * scope; f.mem -= 0.08 * scope * pf; f.pwr -= 0.05; f.lat -= 0.03; dev += 0.3; }
        Pace::Slow => { f.thr -= 0.03 * scope; f.mem += 0.04 * scope * pf; f.pwr += 0.04; f.lat += 0.01; dev += 0.15; }
        Pace::Default => {}
    }
    (f, dev)
}

type Combo = (bool, bool, u32, Pace);

/// Blends the measurements into the fault-time part of a THP combination (mode + mTHP), by their
/// evidence against the estimate of that part ([`overlay`]); khugepaged's slow effects
/// (max_ptes_none, pace) stay modelled. The estimate used to be removed first and the measurement
/// shrunk towards zero instead: with weak evidence the combination then had no effect at all.
fn thp_measured(p: &Profile, b: calib::Blend, c: Combo, f: &mut Fx) {
    let Some(cal) = p.calibration.as_ref() else { return };
    let label = format!("{}{}", if c.0 { "always" } else { "madvise" }, if c.1 { "+mthp" } else { "" });
    // Every effect is relative to plain madvise, whose own estimate is zero.
    if label == "madvise" { return; }
    let Some(m) = cal.get("thp", "madvise", &label, b) else { return };
    let (est, _) = thp_fx(c.0, c.1, 511, Pace::Default);
    let mut part = est;
    overlay(&mut part, m);
    f.lat += part.lat - est.lat;
    f.thr += part.thr - est.thr;
    f.pwr += part.pwr - est.pwr;
    f.mem += part.mem - est.mem;
}

fn combo_dist(a: Combo, b: Combo) -> f64 {
    0.5 * (a.0 != b.0) as u8 as f64 + 0.3 * (a.1 != b.1) as u8 as f64
        + 0.2 * (a.2 as f64 - b.2 as f64).abs() / 511.0 + 0.15 * (a.3 != b.3) as u8 as f64
}

/// The boot snapshot's THP configuration, if it is one the search can express
/// and the kernel honours (mTHP on needs max_ptes_none 0 or 511).
fn thp_anchor(p: &Profile, mthp_ok: bool) -> Option<Combo> {
    let e = p.boot_default("thp.enabled")?;
    let always = match e { "always" => true, "madvise" => false, _ => return None };
    let ptes: u32 = p.boot_default("thp.khp_max_ptes_none")?.parse().ok().filter(|n| *n <= 511)?;
    let scan: u32 = p.boot_default("thp.khp_pages_to_scan").and_then(|v| v.parse().ok()).unwrap_or(4096);
    let sleep: u32 = p.boot_default("thp.khp_scan_sleep_ms").and_then(|v| v.parse().ok()).unwrap_or(10_000);
    let pace = if scan <= 2048 || sleep >= 20_000 { Pace::Slow } else if scan >= 8192 || sleep <= 5000 { Pace::Fast } else { Pace::Default };
    let mthp = mthp_ok && MTHP.iter().filter(|(_, kb)| *kb <= 64).any(|(k, _)| p.boot_default(k).is_some_and(|v| v != "never"));
    if mthp && ptes != 0 && ptes != 511 { return None; }
    if ![511, 255, 64, 0].contains(&ptes) { return None; }
    Some((always, mthp, ptes, pace))
}

fn thp_rules(r: &mut Rules) {
    let p = r.p;
    if !r.available("thp.enabled") { return; }
    // A transparent_hugepage= boot parameter is the user's own decision.
    let boot = p.boot_param("transparent_hugepage").map(str::to_owned);
    let mthp_ok = p.kernel_at_least(6, 8) && MTHP.iter().any(|(k, kb)| *kb <= 64 && p.usable(k));
    // Reference: the boot-time THP configuration when it is valid, else the kernel default.
    let anchor = thp_anchor(p, mthp_ok).filter(|a| boot.as_deref().map_or(true, |b| (b == "always") == a.0));
    let refc: Combo = anchor.unwrap_or((boot.as_deref() == Some("always"), false, 511, Pace::Default));
    let label = |c: Combo| json!(format!("{}{}/{}/{:?}", if c.0 { "always" } else { "madvise" }, if c.1 { "+mthp" } else { "" }, c.2, c.3));
    let (mut rf, rd0) = thp_fx(refc.0, refc.1, refc.2, refc.3);
    let thp_seen = r.seen("thp");
    if thp_seen { thp_measured(p, r.blend(), refc, &mut rf); }
    let reference = Cand { value: label(refc), fx: rf, dev: if anchor.is_some() { 0.0 } else { rd0 }, why: String::new() };
    let keys = ["thp.enabled", "thp.khp_max_ptes_none", "thp.khp_pages_to_scan", "thp.khp_scan_sleep_ms", "thp.mthp_16k", "thp.mthp_32k", "thp.mthp_64k"];
    let learned: Option<f64> = keys.iter().map(|k| p.learned_risk(k)).sum();
    let mut alts = Vec::new();
    let mut combos = Vec::new();
    for always in [false, true] {
        if let Some(b) = boot.as_deref() { if (b == "always") != always { continue; } }
        for mthp in [false, true] {
            if mthp && !mthp_ok { continue; }
            // Kernel 7.x: mTHP collapse only honours max_ptes_none 0 or 511.
            let ptes: &[u32] = if mthp { &[511, 0] } else { &[511, 255, 64, 0] };
            for &pt in ptes {
                for pace in [Pace::Slow, Pace::Default, Pace::Fast] {
                    let c: Combo = (always, mthp, pt, pace);
                    if c == refc { continue; }
                    let Some(risk) = learned else { continue };
                    let (mut f, d) = thp_fx(always, mthp, pt, pace);
                    if p.measured_unsafe("thp", &format!("{}{}", if always { "always" } else { "madvise" }, if mthp { "+mthp" } else { "" })) { continue; }
                    if thp_seen { thp_measured(p, r.blend(), c, &mut f); }
                    f.risk += risk;
                    let dev = if anchor.is_some() { combo_dist(c, refc) } else { d };
                    alts.push(Cand { value: label(c), fx: f, dev, why: String::new() });
                    combos.push((always, mthp, pt, pace));
                }
            }
        }
    }
    let win = r.pick("thp", &reference, &mut alts);
    let (always, mthp, ptes, pace) = win.map(|i| combos[i]).unwrap_or(refc);
    // The chosen candidate's own score, measurements included.
    let chosen = win.map_or(&reference, |i| &alts[i]);
    let score = chosen.fx.explain(&r.w, chosen.dev);
    if boot.is_none() {
        r.set_live("thp.enabled", if always { "always" } else { "madvise" }, if always {
            format!("THP everywhere: fewer TLB misses for large heaps; costs RSS bloat (a touched 2 MB range takes a whole huge page, returned only under pressure). {score}")
        } else {
            format!("Huge pages only where a program asks (madvise): no silent RSS growth at idle; Proton/DXVK, JVMs and databases already opt in. {score}")
        });
    }
    r.set_live("thp.khp_max_ptes_none", ptes as i64, match ptes {
        511 => format!("Kernel default: khugepaged collapses opted-in ranges even when mostly empty (bounded here because THP is {}). {score}", if always { "on everywhere" } else { "madvise-only" }),
        0 => format!("khugepaged only collapses ranges that are fully populated: it never fills in memory a program did not touch. {score}"),
        n => format!("khugepaged accepts at most {n} empty slots of 512 per collapse: bounded fill-in, huge pages still form in dense ranges. {score}"),
    });
    let (scan, sleep) = match pace { Pace::Slow => (1024, 30_000), Pace::Default => (4096, 10_000), Pace::Fast => (8192, 10_000) };
    let pw = match pace {
        Pace::Slow => "khugepaged scans a quarter as much, every 30 s: less background CPU/mmap-lock work; huge pages form more slowly.",
        Pace::Default => "khugepaged at the kernel's pace (4096 pages every 10 s).",
        Pace::Fast => "khugepaged scans twice as much per pass: long jobs get huge pages sooner, at more background work and fill-in.",
    };
    r.set_live("thp.khp_pages_to_scan", scan, pw);
    r.set_live("thp.khp_scan_sleep_ms", sleep, pw);
    if mthp_ok {
        for (k, kb) in MTHP {
            let on = mthp && kb <= 64;
            // Only touch sizes that are on, or that must go off.
            if !on && p.cur(k).map_or(true, |v| v == "never") { continue; }
            r.set_live(k, if on { "inherit" } else { "never" }, if on {
                format!("{kb} KB folios follow THP ({}): fewer faults for mid-size allocations at a small memory cost. {score}", if always { "always" } else { "madvise" })
            } else { format!("{kb} KB folios off (kernel default): no partially used large folios.") });
        }
    }
    // Synchronous compaction on every fault stalls the faulting thread.
    if r.measured_rule("thp.defrag") {
    } else if p.cur("thp.defrag") == Some("always") {
        r.set("thp.defrag", "madvise", "defrag=always stalls every faulting thread on compaction; madvise (kernel default) limits that to opted-in ranges.");
    }
    if !matches!(p.swap, SwapKind::None) {
        r.choose("thp.khp_max_ptes_swap", leave(), vec![
            cand(0, fx(0.03, -0.01, 0.0, 0.0, 0.0), 0.2, "khugepaged only collapses fully resident ranges: no swap-in / decompression behind a running program."),
        ]);
    }
}

/// Dirty limits in seconds of writeback at the measured rate, bounded by RAM.
pub fn dirty_pair(rate_bps: u64, ram_bytes: u64, window_s: f64) -> (u64, u64) {
    let lo = 32 * MIB;
    let hi = (ram_bytes / 50).min(GIB).max(lo);
    let d = ((rate_bps as f64 * window_s) as u64).clamp(lo, hi) / MIB * MIB;
    let bg = (d / 4).max(8 * MIB).min(d / 2) / MIB * MIB;
    (bg, d)
}

fn dirty_rules(r: &mut Rules) {
    let p = r.p;
    if ["vm.dirty_background_bytes", "vm.dirty_bytes"].map(|k| r.available(k)).contains(&false) { return; }
    let ram = p.ram_kb * 1024;
    let rate = p.io.bps.max(1);
    let frac = |t: f64| dirty_pair(rate, ram, t).1 as f64 / ram as f64;
    // Window -> effects. Longer: bursts absorbed at RAM speed and batched (power),
    // but a bigger backlog to flush (fsync / compositor stalls) and more data at risk.
    let mk = |t: f64, lat: f64, thr: f64, pwr: f64, risk: f64, dev: f64| -> Cand {
        cand(t, fx(lat, thr, pwr, -frac(t) * 2.0, risk), dev, String::new())
    };
    let reference = mk(1.0, 0.0, 0.0, 0.0, 0.0, 0.0);
    let mut alts = vec![
        mk(0.25, 0.15, -0.15, -0.05, 0.0, 0.4),
        mk(0.5, 0.10, -0.05, -0.02, 0.0, 0.2),
        mk(2.0, -0.15, 0.08, 0.10, -0.05, 0.3),
    ];
    // Windows clamped to the same limits (fast disk) are the reference itself, not a dose with an effect.
    let mut seen = vec![dirty_pair(rate, ram, 1.0)];
    alts.retain(|c| { let b = dirty_pair(rate, ram, c.value.as_f64().unwrap_or(1.0)); if seen.contains(&b) { false } else { seen.push(b); true } });
    for c in alts.iter_mut() {
        let t = format!("{}", c.value.as_f64().unwrap_or(1.0));
        if r.seen("vm.dirty") { p.apply_measured(r.blend(), "vm.dirty", "1", &t, c); }
    }
    let win = r.pick("vm.dirty_bytes", &reference, &mut alts);
    let (t, c) = match win { Some(i) => (alts[i].value.as_f64().unwrap_or(1.0), &alts[i]), None => (1.0, &reference) };
    let (bg, d) = dirty_pair(rate, ram, t);
    let score = format!("{}{}", c.fx.explain(&r.w, c.dev), c.why);
    let src = p.io.summary();
    r.set("vm.dirty_background_bytes", bg as i64,
          format!("Background writeback starts at {} MiB (~{:.2} s of writes at {src}). {score}", bg >> 20, bg as f64 / rate as f64));
    r.set("vm.dirty_bytes", d as i64,
          format!("Writers are throttled at {} MiB (~{:.2} s of writes, capped at 2% of RAM / 1 GiB): the backlog a flush or fsync() has to wait for stays short. {score}",
                  d >> 20, d as f64 / rate as f64));
}

fn memory_rules(r: &mut Rules) {
    use Goal::*;
    let p = r.p;
    let ram = p.ram_kb * 1024;
    let gb = p.ram_gb();
    let ev = p.evidence.clone();
    thp_rules(r);
    dirty_rules(r);
    let thp_scope = if r.eff("thp.enabled").as_deref() == Some("always") { 1.0 } else { 0.3 };

    // watermark_scale_factor: distance between min/low/high watermarks (default
    // 0.1% of RAM). Kernel doc: raise it when allocstall / kswapd_low_wmark_hit_quickly
    // show kswapd starts too late. The benefit therefore scales with that evidence;
    // the cost is the RAM kswapd keeps free (it leaves MemAvailable).
    let e = ev.reclaim_strength();
    let def = (ram / 1000).max(1);
    let cap = (ram / 50).min(GIB);
    let span = ((512 * MIB) as f64 / def as f64).log2().max(1.0);
    let mut alts = Vec::new();
    for h in [128 * MIB, 256 * MIB, 512 * MIB] {
        if h > cap || h <= def * 2 { continue; }
        let f = wsf_for(h, ram);
        let g = ((h as f64 / def as f64).log2() / span).clamp(0.0, 1.0);
        alts.push(cand(f, fx((0.06 + 0.30 * e) * g, 0.02 * e * g, -0.02 * g, -(h as f64 / ram as f64) * 8.0, 0.0), 0.5 * g,
            format!("kswapd keeps ~{} MiB free (factor {f}) instead of 0.1% of RAM: fewer direct-reclaim stalls (reclaim evidence {:.0}%); that RAM leaves MemAvailable.", h >> 20, e * 100.0)));
    }
    r.choose("vm.watermark_scale_factor", leave(), alts);

    // watermark_boost_factor: after a fragmentation event kswapd reclaims up to
    // factor/10000 of the high watermark *extra* (default 15000 = 150%). It frees
    // page cache - it never holds memory. 0 = no such reclaim bursts, fewer free
    // pageblocks for huge pages. File refaults are the visible cost of the bursts.
    let refault = if ev.uptime_s >= 3600 { (ev.workingset_refault_file as f64 / ev.uptime_s as f64 / 2000.0).min(1.0) } else { 0.0 };
    r.choose("vm.watermark_boost_factor", leave(), vec![
        cand(0, fx(0.04 + 0.10 * refault, -0.05 * thp_scope, 0.01, 0.0, 0.0), 0.3,
             "No boosted reclaim after fragmentation events: page cache is not dropped in bursts; huge-page allocations find fewer free pageblocks."),
    ]);
    r.choose("vm.compaction_proactiveness", leave(), vec![
        cand(0, fx(0.04, -0.06 * thp_scope, 0.02, 0.0, 0.0), 0.3,
             "kcompactd does not compact in the background: no page-migration bursts; huge pages then rely on on-demand compaction."),
    ]);
    r.choose("vm.vfs_cache_pressure", leave(), vec![
        cand(50, fx(0.05, 0.02, 0.0, -0.03, 0.0), 0.3, "Dentry/inode cache kept twice as long: faster file dialogs, library and shader-cache scans; that metadata stays in RAM."),
    ]);
    // MGLRU min_ttl: thrash protection that turns memory pressure into an OOM kill.
    let tight = gb < 16 || ev.mem_pressure_now() || ev.reclaim_stalls();
    r.choose(tune::MGLRU_MIN_TTL, leave(), vec![
        cand(1000, fx(0.25, 0.0, 0.0, 0.0, if tight { -0.6 } else { -0.25 }), 0.4,
             "The last second's working set is never evicted: no thrashing stutter, but real pressure ends in an OOM kill instead of slowness."),
    ]);

    if p.cur("mm.lru_gen").is_some_and(|v| v != "7") { r.set("mm.lru_gen", 7, "All MGLRU features (kernel default)."); }
    if !r.is(Desktop) && p.cur("mm.ksm_run").is_some_and(|v| v != "0") { r.set("mm.ksm_run", 0, "Stop the KSM scanner: pure background cost without VMs."); }
    if matches!(r.g, Gaming | Desktop) && p.cur("vm.max_map_count").and_then(|v| v.parse::<u64>().ok()).map_or(true, |v| v < 1_048_576) {
        r.set("vm.max_map_count", 1_048_576, "Arch/Fedora value: some Proton games exceed the old 65530 mapping limit; only a per-process count, no memory is reserved.");
    }

    // Swap cost model (kernel doc: swappiness = relative I/O cost, > 100 for in-memory swap).
    match p.swap {
        SwapKind::Zram => {
            if !r.measured_rule("vm.swappiness") {
                r.set_live("vm.swappiness", 150, "zram swap costs a compression, not I/O: cold anonymous pages go there before hot page cache (kernel doc: > 100 for in-memory swap).");
            }
            if !r.measured_rule("vm.page_cluster") { r.set_live("vm.page_cluster", 0, "zram has no seek cost: no swap readahead."); }
            r.set_live("zswap.enabled", "0", "zram is the swap device: zswap in front of it would compress twice.");
        }
        SwapKind::None => {}
        k => {
            let hdd = k == SwapKind::Hdd;
            if !r.measured_rule("vm.swappiness") { r.set_live("vm.swappiness", if hdd { 60 } else { 100 }, if hdd { "Swap on a spinning disk: keep swap-outs rarer than cache drops (kernel default)." }
                       else { "zswap absorbs swap-outs in RAM: equal cost for anon and file pages." }); }
            if !r.measured_rule("vm.page_cluster") { r.set_live("vm.page_cluster", if hdd { 3 } else { 1 }, "Swap readahead sized for the device (8 pages on HDD, 2 on flash)."); }
            r.set_live("zswap.enabled", "1", "Disk swap present: zswap keeps most swapped pages compressed in RAM.");
            r.set_live("zswap.shrinker_enabled", "1", "Cold pool pages move on to disk proactively.");
            if r.is(Gaming) { r.set_live("zswap.compressor", "lz4", "lz4: fastest decompression when a swapped page is touched again."); }
        }
    }
    let _ = (ram, gb);
}

/// watermark_scale_factor giving about `headroom` bytes between watermarks.
pub fn wsf_for(headroom: u64, ram_bytes: u64) -> i64 {
    ((headroom as u128 * 10_000 / ram_bytes.max(1) as u128) as i64).clamp(10, 300)
}

// ── I/O and devices ──────────────────────────────────────────────────────────

fn io_rules(r: &mut Rules) {
    use Goal::*;
    let p = r.p;
    // Measured on this machine: pick by score instead of by rule.
    if r.measured_rule("blk.scheduler") {
    } else if p.rotational {
        r.set_live("blk.scheduler", if matches!(r.g, Gaming | Desktop) { "bfq" } else { "mq-deadline" },
              if matches!(r.g, Gaming | Desktop) { "A spinning disk is present: bfq keeps interactive reads responsive under competing I/O." }
              else { "A spinning disk is present: mq-deadline bounds latency while merging for throughput." });
    } else {
        r.set_live("blk.scheduler", "none", "Flash only: no reordering, lowest per-request latency and CPU cost.");
    }
    if !r.measured_rule("blk.read_ahead_kb") {
        match r.g {
            Throughput => r.set("blk.read_ahead_kb", if p.rotational { 2048 } else { 512 }, "Larger read-ahead for sequential reads (sources, archives); costs page cache on random access."),
            Gaming => r.set("blk.read_ahead_kb", 256, "Games stream assets sequentially from large packs: 256 KiB read-ahead."),
            _ => {}
        }
    }
    r.choose("blk.wbt_lat_usec", leave(), vec![
        cand(0, fx(-0.15, 0.05, 0.0, 0.0, -0.05), 0.3, "No writeback throttling: writes flush at full device speed, but reads queue behind them."),
    ]);
    if r.is(PowerSave) {
        r.set("fs.f2fs_cp_interval_s", 120, "F2FS checkpoints every 2 min instead of every minute: fewer background writes, longer NVMe sleep (estimate, not measured). A crash or power cut can then lose up to about 2 min of work no program synced.");
        r.set("fs.f2fs_wb_interval_ms", 15_000, "F2FS writes cached metadata back every 15 s instead of every 5 s: fewer wake-ups (estimate, not measured).");
    }
    if matches!(r.g, Gaming | Desktop | Throughput) {
        r.set_live("net.tcp_congestion", "bbr", "BBR models bandwidth/RTT instead of reacting to loss: steadier latency on Wi-Fi and long routes.");
        r.set_live("net.default_qdisc", "fq", "fq pacing, the qdisc BBR was designed for.");
    }
    if p.wifi && !p.wireless_pm_locked {
        // A probe on this adapter replaces the estimated latency; the radio's power stays an estimate.
        let (off, on, seen) = match p.wifi_probe("net.wifi_power_save") {
            Some(w) => {
                let half = w["lat"].as_f64().unwrap_or(0.0).clamp(-1.0, 1.0) / 2.0;
                let ms = |k: &str| format!("{:.0} ms", w[k][1].as_f64().unwrap_or(f64::NAN));
                (half, -half, format!(" Measured here: 9 of 10 answers of the gateway within {} with power save and {} without (the power figure is an estimate).", ms("on_ms"), ms("off_ms")))
            }
            None => (0.12, -0.08, String::new()),
        };
        if seen.is_empty() && p.calibration.as_ref().is_some_and(|c| c.wifi.is_some()) {
            r.notes.push("Wi-Fi power save: the stored probe belongs to another adapter, the estimate stands in (centurion-calibrate --wifi-probe measures this one).".into());
        }
        r.choose("net.wifi_power_save", leave(), vec![
            cand("0", fx(off, 0.0, -0.10, 0.0, 0.0), 0.2, format!("Radio never dozes between beacons: no 802.11 power-save ping spikes; ~0.5 W more.{seen}")),
            cand("1", fx(on, 0.0, 0.08, 0.0, 0.0), 0.2, format!("802.11 power save: radio dozes between beacons; ping jitter under light traffic.{seen}")),
        ]);
        // The adapter's own sleep switches are the user's until a probe has shown what they cost here.
        for key in calib::WIFI_KEYS {
            let Some(w) = p.wifi_probe(key) else { continue };
            let (Some(awake), Some(asleep)) = (w["awake"].as_str(), w["asleep"].as_str()) else { continue };
            let half = w["lat"].as_f64().unwrap_or(0.0).clamp(-1.0, 1.0) / 2.0;
            let ms = |k: &str| w[k][1].as_f64().unwrap_or(f64::NAN);
            let seen = format!("Measured here: 9 of 10 answers of the gateway within {:.0} ms with this sleep and {:.0} ms without (the power figure is an estimate). Counts once Wi-Fi has been restarted.", ms("on_ms"), ms("off_ms"));
            r.choose(key, leave(), vec![
                cand(awake, fx(half, 0.0, -0.06, 0.0, 0.0), 0.2, seen.clone()),
                cand(asleep, fx(-half, 0.0, 0.05, 0.0, 0.0), 0.2, seen),
            ]);
        }
        match r.g {
            Gaming => {
                r.set("net.mt76_runtime_pm", "0", "The Wi-Fi adapter stays awake: no wake-up delay on the first packet after a quiet moment (estimate, not measured).");
                r.set("net.mt76_deep_sleep", "0", "No firmware deep sleep: no wake-up delay on the first packet after a quiet moment (estimate, not measured).");
            }
            PowerSave => {
                r.set("net.mt76_runtime_pm", "1", "The Wi-Fi adapter may sleep between bursts of traffic (estimate, not measured).");
                r.set("net.mt76_deep_sleep", "1", "The Wi-Fi adapter may use firmware deep sleep between bursts of traffic (estimate, not measured).");
            }
            Desktop | Throughput => {}
        }
    }
}

fn device_rules(r: &mut Rules) {
    use Goal::*;
    let p = r.p;
    let force_aspm = p.boot_param("pcie_aspm") == Some("force");
    // pcie_aspm=force enables ASPM on links whose devices never advertised it:
    // every deeper link state is then a larger stability bet.
    if p.boot_param("pcie_aspm") != Some("off") {
        r.choose("pci.aspm", leave(), vec![
            cand("powersave", fx(-0.04, 0.0, 0.25, 0.0, if force_aspm { -0.20 } else { -0.08 }), 0.3,
                 "Idle PCIe links enter L0s/L1: less idle power; µs wake-up on each burst."),
            cand("performance", fx(0.06, 0.01, -0.20, 0.0, 0.0), 0.3, "PCIe links never drop to a power state: no wake-up jitter; more idle power and heat."),
        ]);
        r.choose("pci.aspm_links", leave(), vec![
            cand("l1ss", fx(-0.03, 0.0, 0.30, 0.0, if force_aspm { -0.45 } else { -0.30 }), 0.5,
                 "L1.1/L1.2 on every link: lowest idle power; some NVMe/Wi-Fi/GPU links misbehave or fail to resume."),
        ]);
    }
    r.choose("pm.pci_runtime", leave(), vec![
        cand("auto", fx(-0.03, 0.0, 0.30, 0.0, -0.10), 0.3, "Idle PCI devices drop to D3 (display devices and their bridges excluded); resume costs a few ms."),
        cand("on", fx(0.03, 0.0, -0.10, 0.0, 0.0), 0.2, "PCI devices stay in D0: no resume latency; more idle power."),
    ]);
    r.choose("pm.usb_runtime", leave(), vec![
        cand("auto", fx(-0.02, 0.0, 0.12, 0.0, -0.15), 0.3, "Idle USB devices suspend (HID/audio skipped); receivers and hubs behind them can drop input briefly."),
        cand("on", fx(0.02, 0.0, -0.05, 0.0, 0.0), 0.2, "Connected USB devices never suspend."),
    ]);
    // usbcore.autosuspend on the kernel command line is the user's own decision.
    if p.boot_param("usbcore.autosuspend").is_none() {
        r.choose("usb.autosuspend", leave(), vec![
            cand(2, fx(-0.02, 0.0, 0.08, 0.0, -0.15), 0.3, "Newly plugged USB devices suspend after 2 s idle."),
            cand(-1, fx(0.02, 0.0, -0.04, 0.0, 0.0), 0.2, "Newly plugged USB devices never autosuspend."),
        ]);
    }
    let hda = r.choose("snd.hda_power_save", leave(), vec![
        cand(1, fx(-0.04, 0.0, 0.10, 0.0, -0.02), 0.3, "Codec powers down after 1 s idle: lowest power; pops and a short delay on the next sound."),
        cand(10, fx(-0.01, 0.0, 0.08, 0.0, 0.0), 0.2, "Codec powers down after 10 s idle."),
        cand(0, fx(0.03, 0.0, -0.05, 0.0, 0.0), 0.2, "Codec always powered: no pop, no wake delay."),
    ]);
    if r.out.iter().any(|d| d.key == "snd.hda_power_save") {
        let on = hda.as_deref() != Some("0");
        r.set_live("snd.hda_power_save_controller", if on { "1" } else { "0" }, "Controller follows the codec's power saving.");
    }
    if p.nvme && !r.measured_rule("pm.nvme_latency_us") {
        r.choose("pm.nvme_latency_us", leave(), vec![
            cand(0, fx(0.03, 0.0, -0.25, 0.0, 0.0), 0.3, "APST off: an idle NVMe never needs to wake from a deep state; ~0.5-1 W more at idle."),
            cand(100_000, fx(-0.02, 0.0, 0.15, 0.0, -0.03), 0.3, "Every APST state allowed: deepest NVMe idle; wake cost mostly hidden by the page cache."),
        ]);
    }
    // Suspend mode leans towards s2idle: it is the path current laptop firmware and drivers are
    // validated on (Windows ships modern standby only), it resumes in about a second and it needs no
    // firmware S3 code that may never have been tested. Both values carry their effects against a
    // neutral point, so whichever the boot default is, the other is weighed against it: from a deep
    // boot default every goal but power saving moves to s2idle; from an s2idle boot default deep
    // only wins under power weights well above the defaults.
    if p.battery {
        r.choose("pm.mem_sleep", leave(), vec![
            cand("s2idle", fx(0.08, 0.0, 0.0, 0.0, 0.0), 0.3,
                 "s2idle (modern standby): resumes in about a second, the suspend path current laptops and their drivers are validated on; drains more overnight than S3."),
            cand("deep", fx(0.0, 0.0, 0.12, 0.0, if force_aspm { -0.22 } else { -0.12 }), 0.3,
                 "S3 suspend where firmware offers it: lowest drain in the bag; slower resume, and on recent laptops a rarely tested firmware path (devices lost, black screen, failed resume)."),
        ]);
    }
    match r.g {
        PowerSave => {
            r.set_live("net.wol", "0", "Wake-on-LAN off (TLP default): the wired NIC can power down fully in suspend.");
            r.set_live("gpu.amdgpu_abm", 3, "Panel power savings level 3 (TLP's battery level): lower backlight, compensated pixels.");
        }
        Desktop => r.set_live("net.wol", "0", "Wake-on-LAN off: the wired NIC can power down fully in suspend."),
        Gaming | Throughput => r.set_live("gpu.amdgpu_abm", 0, "Panel power savings off: no backlight/contrast modulation, accurate colour."),
    }
    if p.sata_hosts {
        match r.g {
            PowerSave => {
                for k in ["disk.apm_0", "disk.apm_1", "disk.apm_2", "disk.apm_3"] { r.set(k, 128, "APM 128 (TLP battery level): saving without spin-down on every start-stop cycle."); }
                r.set("pm.ahci_runtime_timeout", 15_000, "Idle ATA disks suspend after 15 s (TLP default).");
                r.set("pm.ahci_disk_runtime", "auto", "Idle ATA disks may suspend.");
            }
            Gaming | Throughput => {
                for k in ["disk.apm_0", "disk.apm_1", "disk.apm_2", "disk.apm_3"] { r.set(k, 254, "APM 254 (TLP AC level): no power-saving stalls."); }
                r.set("pm.ahci_disk_runtime", "on", "ATA disks never suspend: no spin-up delay mid-session.");
            }
            Desktop => {}
        }
        r.set("pm.sata_alpm", match r.g { Gaming | Throughput => "max_performance", _ => "med_power_with_dipm" },
              match r.g { Gaming | Throughput => "SATA link always active.", _ => "Modern default: partial/slumber with device-initiated PM." });
    }
    // iGPU: always driver-managed - forcing 'low' is unstable on amdgpu.
    if p.amd() && p.amd_igpu { r.set_live("gpu.amdgpu_dpm", "auto", "Driver-managed iGPU clocks ('low' is not stable on this iGPU)."); }
    if p.intel() && p.intel_igpu && (r.is(PowerSave) || (r.is(Gaming) && p.nvidia_dgpu)) {
        r.set("gpu.intel_slpc_profile", "power_saving", "iGPU clocks ramp gently: it only composites or idles here.");
    }
}

/// Whether a decision already made covers the row `key`, so measurements leave it alone: a per-CCD or
/// per-core-class row of the same knob (cpu.epp_ccd0, cpu.epp_pcore for cpu.epp: the roles stay
/// structural), or dynamic EPP handed to the kernel, which owns every EPP row. A longer name that only
/// shares the prefix is another knob (cpu.epp_boost, pci.aspm_links).
fn covered(out: &[Decision], key: &str) -> bool {
    out.iter().any(|d| {
        let role = d.key.strip_prefix(key).is_some_and(|s| ["_ccd", "_pcore", "_ecore"].iter().any(|r| s.starts_with(r)));
        let kernel_epp = d.key == "cpu.dynamic_epp" && d.value.as_str() == Some("enabled")
            && tune::SHADOWS.iter().any(|(g, _, owned)| *g == d.key && owned.contains(&key));
        role || kernel_epp
    })
}

/// Every key the machine signature measured and no rule handled yet is decided
/// from the measurements. A key a structural rule decided keeps the rule's value
/// here: the joint pass weighs it against the model's posterior and takes it back
/// only on credible evidence (one-at-a-time records, which carry no posterior,
/// still replace it). A global key is left alone when a rule already set a scoped
/// variant of it (cpu.epp vs cpu.epp_ccd0: CCD roles stay structural).
fn signature_pass(r: &mut Rules) {
    let Some(cal) = r.p.calibration.as_ref() else { return };
    let keys: Vec<&'static str> = cal.key_names().iter().filter_map(|k| tune::find(k).map(|t| t.key)).filter(|k| r.p.usable(k)).collect();
    for key in keys {
        if r.scores.contains_key(key) { continue; }
        // Measured by an older version and no longer part of the plan (frequency caps, dynamic EPP):
        // the rule's value stands, the old rows only serve the model as context.
        if calib::excluded(key) || r.goal_role(key) || !r.admits(key) { continue; }
        if covered(&r.out, key) { continue; }
        let before: Vec<Decision> = r.out.iter().filter(|d| d.key == key).cloned().collect();
        if !before.is_empty() && r.jkeys.contains(key) { continue; }
        r.out.retain(|d| d.key != key);
        if !r.calibrated_choice(key) { r.out.extend(before); }
    }
}

/// Takes out what the goal's workloads do not notice, before the joint search, so that such a setting cannot sway the
/// choice of the others. A setting they touch only on the side stays when it won by the larger margin; a rule, which has
/// no score of its own, is held against the researched estimate of its value. Repairs and the goal's roles are not judged.
fn scope_pass(r: &mut Rules) {
    let margin = r.p.margins.for_measurement(false) * INDIRECT_FACTOR;
    // What speaks for a decision on an indirect setting: Some(true) enough, Some(false) too little, None nothing known.
    let enough = |r: &Rules, d: &Decision| -> Option<bool> {
        let v = vstr(&d.value);
        // Back to the boot value: no gain, but a change that has to be made.
        if r.p.boot_default(d.key) == Some(v.as_str()) { return Some(r.p.live(d.key).is_some_and(|l| l != v)); }
        if d.source != "structural" { return Some(true); }
        let e = crate::effects::of(d.key)?;
        if e.stock == Some(v.as_str()) { return Some(false); }
        let m = e.moves.iter().find(|m| m.to == v)?;
        let sure = if e.evidence.is_some_and(|(b, _)| b == crate::effects::Basis::Published) { 1.0 } else { 0.75 };
        Some(m.utility([r.w.latency, r.w.throughput, r.w.power, r.w.footprint, r.w.stability, r.w.storage]) * sure >= margin)
    };
    let mut out = Vec::new();
    for d in &r.out {
        if workload::REPAIRS.contains(&d.key) || r.goal_role(d.key) { continue; }
        let (code, why) = match r.relation(d.key) {
            Relation::Direct => continue,
            Relation::Irrelevant => ("irrelevant", WHY_IRRELEVANT),
            Relation::Uncertain => ("uncertain", WHY_UNCERTAIN),
            Relation::Indirect => {
                let group = workload::together(d.key);
                if r.out.iter().any(|x| group.contains(&x.key) && enough(r, x) == Some(true)) { continue; }
                match enough(r, d) { None => ("uncertain", WHY_UNCERTAIN), _ => ("indirect_small", WHY_INDIRECT) }
            }
        };
        // The boot value is no proposal that has to be explained away.
        if r.p.boot_default(d.key) == Some(vstr(&d.value).as_str()) { out.push((d.key, None)); continue; }
        out.push((d.key, Some(Left { why: why.into(), code: Some(code), value: d.value.clone() })));
    }
    r.out.retain(|d| !out.iter().any(|(k, _)| *k == d.key));
    for (k, left) in out { if let Some(left) = left { r.left_out.entry(k).or_insert(left); } }
}

/// A value that an earlier Autotune plan set and this one has no use for goes back to its boot value, so that the last
/// goal's choice does not stay in effect. A value no plan ever held is the user's and is left alone. Without a boot value
/// the one this goal's rule would have set replaces it.
fn leftover_pass(r: &mut Rules) {
    // Another scene's preset is applied whole: the helper takes back what it does not name.
    if r.p.target_profile.is_some() { return; }
    for (key, values) in &r.p.past {
        let Some(t) = tune::find(key) else { continue };
        if !tune::home(t.key).is_empty() || !r.p.usable(t.key) || r.out.iter().any(|d| d.key == t.key) { continue; }
        // A wider or narrower row of the plan sets the same thing.
        if r.out.iter().any(|d| tune::nested(d.key, t.key)) || covered(&r.out, t.key) || moot(r, t.key) { continue; }
        let Some(live) = r.p.live(t.key).filter(|l| values.contains(l)) else { continue };
        let back = r.p.boot_default(t.key).map(json_value).or_else(|| r.left_out.get(t.key).map(|l| l.value.clone()).filter(|v| !v.is_null()));
        if let Some(v) = back.filter(|v| vstr(v) != live) {
            r.set(t.key, v, "An earlier Autotune plan set this. This goal has no use for that value, so it is taken back.");
        }
    }
}

/// Whether what the plan does to another row leaves this one without any effect.
fn moot(r: &Rules, key: &str) -> bool {
    let planned = |k: &str, need: &str| r.out.iter().any(|d| d.key == k && vstr(&d.value) != need);
    if key.starts_with("nvme.apst_") { return r.eff("pm.nvme_latency_us").as_deref() == Some("0"); }
    key.starts_with("disk.bfq_") && planned("blk.scheduler", "bfq") || key.starts_with("disk.dl_") && planned("blk.scheduler", "mq-deadline")
        || key == "cpu.ondemand_powersave_bias" && planned("cpu.governor", "ondemand")
}

/// The rows no benchmark can see are decided from what is known about them (effects.rs, effects_research.rs): the best
/// move under this goal's weights, counted less the more seldom its effect shows and where no one measured it. It has to
/// clear the margin of an estimate and may not cost stability, which nothing here could notice. A row that no longer has
/// its stock value is the user's or the distribution's and is left alone. Returns every row it looked at, the best
/// first, with what came of it.
fn estimate_pass(r: &mut Rules) -> Vec<Value> {
    let w = [r.w.latency, r.w.throughput, r.w.power, r.w.footprint, r.w.stability, r.w.storage];
    let margin = r.p.margins.for_measurement(false);
    // Better protection adds to a gain, it is no reason on its own.
    let score = |m: &crate::effects::Move| {
        let bare = m.utility([w[0], w[1], w[2], w[3], 0.0, w[5]]);
        if bare > 0.0 { m.utility(w) } else { bare }
    };
    let mut rows = Vec::new();
    for research in crate::effects_research::RESEARCH.iter().filter(|x| !crate::effects::MEASURED.contains(&x.key)) {
        let (Some(t), Some(e)) = (tune::find(research.key), crate::effects::of(research.key)) else { continue };
        // Only rows this machine has; a scene's preset starts from the boot state.
        let Some(live) = r.p.researched.get(t.key) else { continue };
        let boot = r.p.boot_default(t.key);
        let start = if r.p.target_profile.is_some() { boot.unwrap_or(live) } else { live.as_str() };
        if !r.p.usable(t.key) || r.out.iter().any(|d| d.key == t.key) { continue; }
        let Some((u, m)) = e.moves.iter().map(|m| (score(m) * research.weight(), m)).max_by(|a, b| a.0.total_cmp(&b.0)) else { continue };
        let Some(stock) = e.stock.or(boot) else { continue };
        let safe = |m: &&crate::effects::Move| m.fx[4] >= 0;
        let best = if safe(&m) { Some((u, m)) } else { e.moves.iter().filter(safe).map(|m| (score(m) * research.weight(), m)).max_by(|a, b| a.0.total_cmp(&b.0)) };
        // The plan already holds the value: it stays in the plan, or applying the plan would take it back.
        let kept = |to: &str| start == to && boot != Some(to);
        let relation = r.relation(t.key);
        let base = margin;
        let margin = if relation == Relation::Indirect { base * INDIRECT_FACTOR } else { base };
        let verdict = if start != stock && !kept(m.to) && !best.is_some_and(|b| kept(b.1.to)) { "yours" }
            else if u < base { "small" }
            else if relation == Relation::Irrelevant { "irrelevant" }
            else if u < margin { "indirect_small" }
            else if t.risky() || research.by_hand.is_some() { "by_hand" }
            else if relation == Relation::Uncertain { "uncertain" }
            else if best.map_or(true, |b| b.0 < margin) { "stability" }
            else { "chosen" };
        let (u, m) = if verdict == "chosen" { best.unwrap_or((u, m)) } else { (u, m) };
        rows.push((u, t, e, m, research, verdict));
    }
    rows.sort_by(|a, b| b.0.total_cmp(&a.0));
    let mut families = BTreeSet::new();
    rows.into_iter().map(|(u, t, e, m, research, mut verdict)| {
        if verdict == "chosen" {
            let shadowed = tune::SHADOWS.iter().any(|(global, when, keys)| keys.contains(&t.key)
                && (r.eff(global).or_else(|| r.p.researched.get(*global).cloned()).is_some_and(|v| *when == Some(v.as_str()))
                || when.is_none() && r.out.iter().any(|d| d.key == *global)));
            let learned = r.p.learned_risk(t.key);
            verdict = if shadowed || moot(r, t.key) { "moot" }
                else if learned.map_or(true, |l| u + l * r.w.stability < margin) { "retired" }
                else if r.p.wifi_probe(t.key).is_some() || (r.p.host && tune::wireless_pm_blocks(t.key, m.to)) || r.p.refusal(t.key, m.to).is_some() { "refused" }
                else if !families.insert(crate::effects_research::family(t.key)) { "family" }
                else { verdict };
        }
        if verdict == "chosen" && r.p.estimates {
            r.scores.insert(t.key.to_owned(), json!([{"value": e.stock.or(r.p.boot_default(t.key)).unwrap_or("(leave)"), "u": 0.0, "margin": margin}, {"value": m.to, "u": round3(u)}]));
            let how = if research.basis == crate::effects::Basis::Published { "a published measurement" } else { "documentation" };
            r.set(t.key, json_value(m.to), format!("No benchmark sees this setting, so its effect is an estimate from {how}: {} {}", research.note, research.source));
        }
        let left = match verdict { "irrelevant" => Some(WHY_IRRELEVANT), "indirect_small" => Some(WHY_INDIRECT), "uncertain" => Some(WHY_UNCERTAIN), _ => None };
        if let Some(why) = left.filter(|_| r.p.estimates) {
            r.left_out.insert(t.key, Left { why: why.into(), code: Some(verdict), value: json_value(m.to) });
        }
        // The page knows neither word yet: too small it is, and what cannot be told is the user's to try.
        let (verdict, by_hand) = match verdict { "indirect_small" => ("small", None), "uncertain" => ("by_hand", Some(WHY_UNCERTAIN)), v => (v, research.by_hand) };
        json!({"key": t.key, "to": m.to, "dir": m.dir.key(), "u": round3(u), "relation": r.relation(t.key).key(), "workloads": workload::keys(r.g, t.key), "effects": m.effects_json(), "reach": research.reach.key(), "counts": research.weight(),
               "basis": research.basis.key(), "source": research.source, "by_hand": by_hand, "verdict": verdict})
    }).collect()
}

/// Clock cap of the V-Cache die on the desktop: the cache, not the last boost steps, makes it quick.
pub const CACHE_DIE_CAP_KHZ: u64 = 4_400_000;

/// The uncore clock range the firmware starts with (Intel).
pub fn uncore_range() -> Option<(u64, u64)> {
    let d = std::fs::read_dir("/sys/devices/system/cpu/intel_uncore_frequency").into_iter().flatten().flatten().next()?.path();
    let rd = |f: &str| std::fs::read_to_string(d.join(f)).ok()?.trim().parse().ok();
    Some((rd("initial_min_freq_khz")?, rd("initial_max_freq_khz")?))
}
/// 40 % of the uncore's range.
pub fn uncore_low(lo: u64, hi: u64) -> u64 { lo + hi.saturating_sub(lo) * 2 / 5 }

/// Rows chosen one by one that cannot stand together: a clock cap on a die without boost (its base clock is lower, so
/// the write does not hold), and one die's sleep limit next to the limit of the whole chip, which hides it.
fn settle_dies(out: &mut Vec<Decision>) {
    let val = |out: &[Decision], k: &str| out.iter().find(|d| d.key == k).map(|d| vstr(&d.value));
    for (boost, cap) in [("cpu.boost_ccd0", "cpu.max_freq_ccd0"), ("cpu.boost_ccd1", "cpu.max_freq_ccd1")] {
        if val(out, boost).as_deref() == Some("0") { out.retain(|d| d.key != cap); }
    }
    let (chip, die) = ("cpu.wake_latency_us", "cpu.wake_latency_ccd1");
    let Some(limit) = val(out, die) else { return };
    let hidden = limit == "0" || val(out, chip).is_some_and(|v| v != "0");
    out.retain(|d| d.key != if hidden { die } else { chip });
}

/// The row of every interrupt hides the one of the drives. Where it only repeats the stock spread, a measured place for
/// the drives' interrupts takes its turn; anywhere else it stands.
fn settle_irqs(out: &mut Vec<Decision>) {
    let val = |k: &str| out.iter().find(|d| d.key == k).map(|d| vstr(&d.value));
    let (Some(every), Some(drives)) = (val("irq.affinity"), val("irq.nvme")) else { return };
    let hidden = if every == "all" && drives != "all" { "irq.affinity" } else { "irq.nvme" };
    out.retain(|d| d.key != hidden);
}

/// Live values that fail [`audit`] get their fix, unless a rule already decided the key.
fn repair_live(r: &mut Rules) {
    let live: Map<String, Value> = r.p.current.iter().map(|(k, v)| {
        (k.clone(), v.parse::<i64>().map(Value::from).unwrap_or_else(|_| Value::String(v.clone())))
    }).collect();
    let ctx = r.p.audit_ctx();
    for is in audit(&live, &ctx) {
        let (Some(fix), Some(t)) = (is.fix, tune::find(&is.key)) else { continue };
        if r.out.iter().any(|d| d.key == t.key) { continue; }
        r.set(t.key, fix, format!("Repair of the live value: {}", is.msg));
    }
}

// ── CPU and scheduler (structural rules) ─────────────────────────────────────

/// The measured EPP (EPP_DIES_KEY) that beats the rule's value for this goal, with the reason. None without a
/// measurement of the rule's own value: there is nothing to compare with then, and the rule stands.
fn epp_dose(r: &mut Rules, rule: &str) -> Option<(String, String)> {
    let p = r.p;
    let cal = p.calibration.as_ref()?;
    if !r.seen(EPP_DIES_KEY) || EPP_DIES.iter().any(|k| p.learned_risk(k).is_none()) { return None; }
    let (stored_ref, mut vals) = cal.values(EPP_DIES_KEY, "")?;
    if !vals.contains(&stored_ref) { vals.push(stored_ref.clone()); }
    let blend = r.blend();
    if rule != stored_ref && cal.get(EPP_DIES_KEY, &stored_ref, rule, blend).is_none() { return None; }
    let measured = |v: &str, dev: f64| {
        let mut c = cand(v, Fx::default(), dev, format!("EPP {v} on both CCDs."));
        if v != stored_ref { p.apply_measured(blend, EPP_DIES_KEY, &stored_ref, v, &mut c); }
        c
    };
    let reference = measured(rule, 0.0);
    let mut alts: Vec<Cand> = vals.iter()
        .filter(|v| *v != rule && (**v == stored_ref || cal.get(EPP_DIES_KEY, &stored_ref, v, blend).is_some()))
        .filter(|v| !p.measured_unsafe(EPP_DIES_KEY, v) && EPP_DIES.iter().all(|k| p.refusal(k, v).is_none()))
        .map(|v| measured(v, 0.2)).collect();
    let i = r.pick(EPP_DIES_KEY, &reference, &mut alts)?;
    let c = &alts[i];
    Some((vstr(&c.value), format!("{} It beats the rule's {rule}. {}", c.why, c.fx.explain(&r.w, c.dev))))
}

fn cpu_rules(r: &mut Rules) {
    use Goal::*;
    let p = r.p;
    // Driver mode: EPP/CPPC (active) is the only mode where the per-core
    // hardware controller reacts within microseconds; every goal wants it.
    // The clock every timestamp is read from. A machine whose kernel fell back from the TSC at boot
    // (or that a tool switched) pays a device read on every clock_gettime(): no goal wants that, and
    // no benchmark is needed to know it. "tsc" is only in the list while the kernel trusts it.
    if p.cur("clock.source").is_some_and(|c| c != "tsc") && p.clocksources.iter().any(|c| c == "tsc") {
        r.set("clock.source", "tsc", format!("The clock is read from '{}': every time query costs a slow device read. The TSC is listed as usable, so it is switched back (a clock the kernel has ruled out would not be offered).",
                                               p.cur("clock.source").unwrap_or("?")));
    }
    if p.amd() { r.set("cpu.pstate_status", "active", "amd-pstate active (EPP): CPPC firmware picks the clock per core in µs; every goal below is expressed through EPP."); }
    if p.intel() { r.set("cpu.intel_pstate_status", "active", "intel_pstate active (HWP): the core's own P-state logic, steered by EPP."); }

    // Dynamic EPP (kernel switches EPP with the power source) - only the
    // desktop goal hands EPP to the kernel; the others set it explicitly.
    if p.dynamic_epp {
        if r.is(Desktop) && p.battery {
            r.set("cpu.dynamic_epp", "enabled", "Laptop desktop use: let amd-pstate follow AC/battery on its own; EPP rows are left to it.");
        } else {
            r.set("cpu.dynamic_epp", "disabled", "This goal sets EPP explicitly; with dynamic EPP on the kernel would refuse or override it.");
        }
    }
    let desktop_dyn = r.is(Desktop) && p.battery && p.dynamic_epp;

    // EPP per goal. Under a laptop's package power limit, sustained all-core
    // throughput is power-bound, so balance_performance (better perf/W)
    // matches or beats performance there; without a battery it is not.
    let t_epp = if p.battery { "balance_performance" } else { "performance" };
    let (epp, why): (&str, String) = match r.g {
        PowerSave => ("power", "Most efficient EPP: lowest sustained clocks and ramp-up, biggest idle/light-load saving.".into()),
        Gaming => ("performance", "Game threads get the most aggressive boost and the fastest ramp after a stall.".into()),
        Throughput => (t_epp, if p.battery {
            "Laptop: sustained all-core load is package-power-bound, so the efficient boost curve of balance_performance gives the same or more work per second at lower heat.".into()
        } else { "No battery (no tight package limit): maximum boost for throughput.".into() }),
        Desktop => ("balance_performance", "Snappy boost for interactive bursts with much lower idle/light-load power than performance.".into()),
    };
    if p.epp && !desktop_dyn {
        if p.multi_ccd() {
            let dose = epp_dose(r, epp);
            for ccd in 0..p.ccds.len().min(2) {
                let (gk, ek) = if ccd == 0 { ("cpu.governor_ccd0", "cpu.epp_ccd0") } else { ("cpu.governor_ccd1", "cpu.epp_ccd1") };
                r.set(gk, "powersave", "Governor 'powersave' hands the decision to EPP (performance would pin EPP to 0 and make the EPP row moot).");
                let (v, w) = if r.is(Gaming) && p.x3d() && Some(ccd) == p.freq_ccd {
                    ("balance_power", format!("CCD{ccd} is the frequency die: during a game it only runs IRQs, kernel work and background tasks, so it gets an efficient EPP and leaves package power to the V-Cache die."))
                } else if r.is(Gaming) && p.x3d() && Some(ccd) == p.cache_ccd {
                    ("performance", format!("CCD{ccd} carries the 3D V-Cache and hosts the game (see launch affinity): most aggressive boost."))
                } else { (epp, why.clone()) };
                // The frequency die's EPP during a game is a role, not a dose: only the rule's own value gives way.
                match dose.as_ref().filter(|_| v == epp) {
                    Some((v, w)) => {
                        let prev = std::mem::replace(&mut r.src, "measured");
                        r.set(ek, v.clone(), w.clone());
                        r.src = prev;
                    }
                    None => r.set(ek, v, w),
                }
            }
        } else {
            r.set("cpu.governor", "powersave", "Governor 'powersave' hands the decision to EPP.");
            r.set("cpu.epp", epp, why);
        }
        if p.hybrid {
            let (pc, ec, w) = match r.g {
                PowerSave => ("balance_power", "power", "P-cores stay usable for bursts, E-cores run at the most efficient point."),
                Gaming => ("performance", "balance_power", "Game threads on the P-cores boost hardest; E-cores (background, IRQs) stay efficient and leave package power to the P-cores and the dGPU."),
                Throughput => (t_epp, t_epp, "Every core contributes to a parallel build; same EPP on both classes."),
                Desktop => ("balance_performance", "balance_performance", "Uniform, responsive EPP on both core classes."),
            };
            r.set("cpu.epp_pcore", pc, w);
            r.set("cpu.epp_ecore", ec, w);
        }
    } else if !p.epp && !p.governors.is_empty() {
        // Legacy cpufreq driver: pick a governor.
        let gov = match r.g {
            Throughput if !p.battery => "performance",
            _ if p.governors.iter().any(|g| g == "schedutil") => "schedutil",
            _ => "ondemand",
        };
        if p.governors.iter().any(|g| g == gov) {
            let key = if p.multi_ccd() { None } else { Some("cpu.governor") };
            if let Some(k) = key { r.set(k, gov, "No EPP on this driver: the governor decides the clock; schedutil follows scheduler load directly."); }
            else {
                r.set("cpu.governor_ccd0", gov, "No EPP on this driver: the governor decides the clock.");
                r.set("cpu.governor_ccd1", gov, "No EPP on this driver: the governor decides the clock.");
            }
        }
    }

    // EPP boost (patched amd-pstate): EPP reacts to load bursts faster -
    // the ramp after a stall is exactly what frame time and short compile
    // jobs pay for. Off only for power saving. The row is n/a (skipped) on
    // kernels without the patch.
    match r.g {
        PowerSave => r.set("cpu.epp_boost", "0", "No EPP boost: no short clock spikes on light loads."),
        Gaming => r.set("cpu.epp_boost", "1", "EPP boost: cores leave the efficient EPP point the moment a frame's work arrives - shorter ramp, steadier frame times."),
        Throughput => r.set("cpu.epp_boost", "1", "EPP boost: every job start (compiler, encoder chunk) runs at full clock immediately instead of after the EPP ramp."),
        Desktop => r.set("cpu.epp_boost", "1", "EPP boost: interactive bursts get full clock at once, idle stays at the efficient EPP."),
    }
    // X3D laptop gaming: the frequency die only runs IRQs / kernel work /
    // background tasks; capping it hands its share of the package limit to
    // the V-Cache die that runs the game.
    if r.is(Gaming) && p.x3d() && p.battery {
        if let Some(f) = p.freq_ccd.filter(|&f| f < 2) {
            if let Some(c) = p.ccds.iter().find(|c| c.index == f).filter(|c| c.max_khz > 0) {
                let cap = (c.max_khz * 7 / 10) as i64;
                r.set(if f == 0 { "cpu.max_freq_ccd0" } else { "cpu.max_freq_ccd1" }, cap,
                      format!("CCD{f} (frequency die) capped at {} MHz: it only serves IRQs and background work while the game runs on the V-Cache die, which gets the freed package power.", cap / 1000));
            }
        }
    }
    // X3D desktop: V-Cache die boosts (capped at 4.4 GHz - the cache, not
    // the clock, makes it snappy), frequency die runs without boost: less
    // heat and fan noise, lower power draw.
    if r.is(Desktop) && p.x3d() {
        if let (Some(c), Some(f)) = (p.cache_ccd.filter(|&c| c < 2), p.freq_ccd.filter(|&f| f < 2)) {
            let k = |i: usize, a: &'static str, b: &'static str| if i == 0 { a } else { b };
            r.set(k(c, "cpu.boost_ccd0", "cpu.boost_ccd1"), "1", format!("CCD{c} (V-Cache) keeps boost: interactive bursts stay snappy."));
            let cap = k(c, "cpu.max_freq_ccd0", "cpu.max_freq_ccd1");
            if !r.measured_rule(cap) { r.set(cap, CACHE_DIE_CAP_KHZ as i64, format!("CCD{c} capped at 4.4 GHz: the 3D V-Cache carries desktop responsiveness; the top bins only add heat and fan noise.")); }
            let fb = k(f, "cpu.boost_ccd0", "cpu.boost_ccd1");
            if !r.measured_rule(fb) { r.set(fb, "0", format!("CCD{f} (frequency die) without boost: background work at base clock, less heat and power.")); }
        }
        if p.x3d_driver && !r.measured_rule("cpu.x3d_mode") { r.set("cpu.x3d_mode", "cache", "New threads prefer the boosted V-Cache die."); }
    }
    // A cap or a die without boost that another goal or a profile left behind stays until a preset says otherwise:
    // every goal but power saving names the full clock of the dies it does not hold back itself.
    if p.amd() && p.multi_ccd() && !r.is(PowerSave) {
        for c in p.ccds.iter().filter(|c| c.index < 2) {
            let (boost, cap) = [("cpu.boost_ccd0", "cpu.max_freq_ccd0"), ("cpu.boost_ccd1", "cpu.max_freq_ccd1")][c.index];
            // The desktop goal decides the boost of both and the cap of the V-Cache die above; `settle_dies` drops the cap of a die without boost.
            let desktop = r.is(Desktop) && p.x3d();
            if desktop && Some(c.index) != p.freq_ccd { continue; }
            if !desktop { r.set(boost, "1", format!("CCD{} runs with boost, also when an earlier preset had turned it off.", c.index)); }
            if c.max_khz > 0 && !r.out.iter().any(|d| d.key == cap) {
                r.set(cap, c.max_khz as i64, format!("CCD{} may use its full clock of {} MHz: a lower cap left by another profile is lifted.", c.index, c.max_khz / 1000));
            }
        }
    }
    // schedutil only: how soon the clock follows a load change.
    if p.schedutil() {
        r.set("cpu.schedutil_rate_limit_us", match r.g { PowerSave => 10_000, Throughput => 2_000, _ => 500 },
              match r.g { PowerSave => "Fewer frequency changes: the clock does not chase every short burst.",
                          Throughput => "Moderate: sustained load, few changes needed.",
                          _ => "Clock follows a wake-up burst within 0.5 ms." });
    }

    // Floor frequency (kernel 7.1+, CPPC Performance Priority): what firmware
    // throttles to first under a power/thermal limit. Absent on most CPUs (row
    // is then filtered). Nominal is the kernel default and the right sustained
    // floor for anything that wants performance; power saving lets it fall.
    if p.amd() && !r.measured_rule("cpu.floor_freq") {
        if r.is(PowerSave) {
            r.set("cpu.floor_freq", "cpuinfo_min", "Under a power or thermal limit firmware may throttle all the way to the hardware minimum: lowest package power, and there is no sustained-performance goal to protect.");
        } else {
            r.set("cpu.floor_freq", "nominal", "Under a power or thermal limit firmware sheds boost first and holds the nominal clock (kernel default): sustained games and builds keep their base performance instead of collapsing to the idle floor.");
        }
    }

    // Turbo: the single biggest power lever; everything but power saving wants it.
    match r.g {
        PowerSave => r.set("cpu.boost", "0", "Turbo off removes the least efficient (highest-voltage) bins - the largest single power/heat saving; base clock remains."),
        _ => r.set("cpu.boost", "1", "Turbo on: full single- and multi-thread clock range."),
    }

    // Idle floor: below amd_pstate_lowest_nonlinear_freq the CPU is less
    // efficient per unit of work; power saving still wants the hardware minimum
    // for trickle loads, where absolute power matters more than efficiency.
    // lowest_nonlinear exists on amd-pstate only (intel_pstate offers cpuinfo_min alone; HWP stays out of
    // the inefficient range by itself): on Intel the non-power goals leave the floor as it is instead of
    // emitting a value the row refuses (it ended up in the report's "not offered" list).
    // Which floor saves power differs between machines: a measurement on this one decides where it sees an effect.
    if r.measured_rule("cpu.min_freq") {
    } else if r.is(PowerSave) {
        r.set("cpu.min_freq", "cpuinfo_min", "Hardware minimum floor: lowest absolute power for trickle loads.");
    } else if p.amd() {
        r.set("cpu.min_freq", "lowest_nonlinear", "Efficient floor: frequencies below lowest_nonlinear cost wake-up latency for almost no saving.");
    }

    if p.intel() {
        match r.g {
            PowerSave => { r.set("cpu.hwp_dynamic_boost", "0", "No I/O-wait boost: fewer short clock spikes."); r.set("cpu.epb", 12, "EPB towards power saving (uncore/package decisions)."); }
            Gaming => { r.set("cpu.hwp_dynamic_boost", "1", "Threads waking from I/O (asset streaming, shader compiles) start at a high clock."); r.set("cpu.epb", 4, "EPB balance-performance."); }
            Throughput => r.set("cpu.epb", 4, "EPB balance-performance."),
            Desktop => { r.set("cpu.hwp_dynamic_boost", "1", "Faster ramp after I/O waits in interactive apps."); r.set("cpu.epb", 6, "EPB normal (stock)."); }
        }
        if let Some((lo, hi)) = p.uncore {
            match r.g {
                Gaming => r.set("cpu.uncore_min_khz", hi as i64, "Uncore floor raised to its maximum: no ring/L3/memory ramp-up after idle - steadier frame times."),
                PowerSave => r.set("cpu.uncore_max_khz", uncore_low(lo, hi) as i64, "Uncore capped at 40% of its range: several watts less package power; costs memory latency, irrelevant on battery."),
                _ => {}
            }
        }
    }

    // X3D scheduler preference.
    if p.x3d() && p.x3d_driver && !r.measured_rule("cpu.x3d_mode") {
        match r.g {
            Gaming => r.set("cpu.x3d_mode", "cache", "Games have large working sets: new threads prefer the V-Cache die."),
            Throughput => r.set("cpu.x3d_mode", "frequency", "Parallel compute (builds, encoders) benefits more from the higher-clocked die first."),
            _ => {}
        }
    }

    // cpuidle: teo matches modern short C-state tables better than menu.
    if p.idle_governors.iter().any(|g| g == "teo") && !r.is(Throughput) {
        r.set("cpu.idle_governor", "teo", "teo (timer events oriented) picks the right C-state more often on CPUs with few states: fewer too-deep entries under light load, fewer too-shallow ones at idle.");
    }
    r.set("cpu.cstate_max", "all", "All C-states enabled: sleeping cores give their share of the power budget to the busy ones (boost headroom).");

    // Wake latency. On a laptop deep idle *is* boost headroom, so no cap; on a
    // desktop gaming box the deepest state's exit latency can be traded away.
    let deep = p.cstates.iter().filter(|c| c.name != "POLL").map(|c| c.latency_us).max().unwrap_or(0);
    let second = p.cstates.iter().filter(|c| c.name != "POLL" && c.latency_us < deep).map(|c| c.latency_us).max();
    match (r.g, second) {
        (Gaming, Some(s)) if !p.battery && deep >= 50 => r.set("cpu.wake_latency_us", s as i64,
            format!("Desktop (no battery): cores may use every C-state that wakes within {s} µs, the deepest ({deep} µs) is skipped - lower worst-case wake jitter.")),
        _ => r.set("cpu.wake_latency_us", 0, if p.battery && r.is(Gaming) {
            "Laptop: no wake-latency cap - capping deep idle would steal boost headroom from the game's cores and add heat.".to_string()
        } else { "No wake-latency constraint (kernel default).".to_string() }),
    }

    // Hot-plug: autotune never parks a CCD; it brings a parked one back.
    if p.cur("cpu.ccd_park").is_some_and(|v| v != "none") {
        r.set("cpu.ccd_park", "none", "A CCD is parked: all CPUs back online (autotune isolates with affinity/steering instead; parking breaks Wine/Proton CPU numbering and nvidia-powerd).");
    }
    if r.is(Throughput) && (p.cur("cpu.smt") == Some("off")) {
        r.set("cpu.smt", "on", "SMT on: +20-30% throughput for parallel builds.");
    }
}

fn sched_rules(r: &mut Rules) {
    use Goal::*;
    let p = r.p;
    if matches!(r.g, Gaming | Desktop | Throughput) {
        r.set("kernel.split_lock_mitigate", 0, "No 1000x throttle for split-lock accesses (some Windows games and emulators trigger it).");
    }
    // kernel.watchdog is never turned off: without the lockup detector a hang
    // leaves no trace in the log (the Health tab and post-mortems go blind),
    // for a saving of a few timer interrupts per second.
    // The hard-lockup half alone: its saving is small and so is the estimate - without a measured
    // idle-power gain on this machine (centurion-calibrate, idle phase) the detector stays as booted.
    // A watchdog boot parameter is the user's own decision.
    if !["nowatchdog", "nmi_watchdog"].iter().any(|b| p.boot_param(b).is_some()) {
        r.choose("kernel.nmi_watchdog", leave(), vec![
            cand(0, fx(0.0, 0.0, 0.04, 0.0, -0.03), 0.2, "Hard-lockup detector off (TLP / powertop default): one performance counter per CPU and its NMIs are freed; the soft-lockup detector keeps running, a CPU stuck with interrupts off would leave no trace."),
        ]);
    }
    if p.numa_nodes <= 1 { r.set("kernel.numa_balancing", 0, "Single NUMA node: balancing would only sample page faults for nothing."); }
    if r.is(Gaming) && !p.battery {
        r.set("kernel.timer_migration", 0, "Desktop (no battery): timers fire on the CPU that armed them - no cross-CPU timer jitter.");
    } else {
        r.set("kernel.timer_migration", 1, "Timers of idle CPUs move to awake ones: idle cores stay in deep C-states (their headroom feeds boost).");
    }
    if matches!(r.g, Gaming | Desktop) { r.set("kernel.sched_autogroup", 1, "Per-session scheduling groups: a background build cannot starve the desktop/game."); }
    if p.cur("kernel.sched_schedstats") == Some("1") && r.g != Desktop {
        r.set("kernel.sched_schedstats", "0", "Schedstats were left on by some tool: per-switch accounting cost removed.");
    }
    if p.cur("kernel.rcu_expedited") == Some("1") {
        if p.boot_param("rcupdate.rcu_expedited").is_some() {
            r.notes.push("RCU expedited grace periods are on because of rcupdate.rcu_expedited on the kernel command line; left as you set them.".into());
        } else {
            r.set("kernel.rcu_expedited", "0", "Expedited RCU was left on by some tool: every grace period interrupted all busy CPUs (kernel default restored).");
        }
    }
    // Scheduler feature bits (debugfs). RUN_TO_PARITY (default on) is kept for goals that value fewer
    // preemptions. NEXT_BUDDY has no rule: releases ship with it off, only a measurement may turn it on.
    match r.g {
        Gaming | Desktop => {}
        Throughput | PowerSave => r.set("sched.feat_run_to_parity", "1", "A running task is not preempted by wakeups before its slice or lag point: fewer context switches, more work per slice (kernel default, pinned in case a tool turned it off)."),
    }
    r.set("sched.itmt", "1", "Preferred cores first: light loads run on the best-binned cores.");

    // Preemption and EEVDF slice. lazy (6.13+) = full's latency, voluntary's throughput.
    let lazy = p.kernel_at_least(6, 13);
    let (pre, pw) = match r.g {
        Gaming => ("full", "Full preemption: a woken game/audio/input thread runs almost immediately."),
        Desktop => (if lazy { "lazy" } else { "full" }, "Lazy preemption keeps full's wake-up latency for RT/interactive work with fewer forced switches."),
        Throughput | PowerSave => (if lazy { "lazy" } else { "voluntary" }, "Fewer involuntary context switches: more work per slice."),
    };
    if !r.measured_rule("sched.preempt") { r.set("sched.preempt", pre, pw); }
    // EEVDF base slice stays at the kernel default: EEVDF already gives
    // latency-sensitive tasks earlier deadlines, and no measured source backs
    // a fixed shorter/longer global slice for these goals.
    if r.is(Throughput) {
        r.set("sched.migration_cost_ns", 5_000_000, "Tasks count as cache-hot for 5 ms (TuneD throughput value): fewer cache-destroying migrations.");
    }
    // The kernel default is cache_shard since 7.1, cache before.
    let scope = if p.kernel_at_least(7, 1) || p.cur("wq.affinity_scope") == Some("cache_shard") { "cache_shard" } else { "cache" };
    if p.cur("wq.affinity_scope").is_some_and(|v| v != scope) {
        r.set("wq.affinity_scope", scope, "Unbound kernel work stays inside the L3 domain that queued it (kernel default).");
    }
    // Steering: keep IRQs and unbound kernel work off the game's cores.
    if r.is(Gaming) {
        if p.x3d() {
            let f = format!("ccd{}", p.freq_ccd.unwrap_or(1));
            r.set("wq.cpumask", f.clone(), "Unbound kernel work (writeback, crypto, fs) runs on the frequency die, not beside the game.");
            r.set("irq.affinity", f, "Device interrupts land on the frequency die, not on the game's cores.");
        } else if p.hybrid {
            r.set("wq.cpumask", "ecore", "Unbound kernel work on the E-cores, P-cores stay free for the game.");
            r.set("irq.affinity", "ecore", "Device interrupts on the E-cores.");
        }
    } else if r.is(Throughput) && (p.multi_ccd() || p.hybrid) {
        r.set("wq.cpumask", "all", "Every CPU may run kernel work.");
        r.set("irq.affinity", "all", "Interrupts spread over every CPU.");
    }
    // sched_ext is not chosen automatically: scx_lavd is still in development
    // and has open reports of large fps regressions on some CPUs, so it stays a
    // per-game, user-tested choice (Scheduler tab).
    // RT boost only matters where schedutil sets the clock.
    if p.schedutil() {
        match r.g {
            PowerSave => r.set("kernel.sched_util_clamp_min_rt_default", 0, "RT threads (audio, IRQ threads) no longer force the maximum frequency."),
            Desktop => r.set("kernel.sched_util_clamp_min_rt_default", 256, "RT threads get a moderate boost instead of max clock on every wake-up."),
            _ => r.set("kernel.sched_util_clamp_min_rt_default", 1024, "RT threads run at max clock (stock)."),
        }
    }
    match r.g {
        PowerSave => r.set("kernel.sched_energy_aware", "1", "Energy-model placement (only where EAS can run)."),
        Gaming | Throughput => r.set("kernel.sched_energy_aware", "0", "Classic load balancing: spread for performance instead of packing on efficient cores."),
        Desktop => {}
    }
    // EEVDF slice request for the game's threads (launch block, not a table row): only on measured
    // evidence - the probes request it for their own threads (centurion-calibrate, launch.slice_us).
    if r.is(Gaming) && r.seen(SLICE_KEY) {
        let reference = cand(0, Fx::default(), 0.0, String::new());
        let mut alts: Vec<Cand> = [1000, 2000, 3000].iter()
            .map(|us| cand(*us, Fx::default(), 0.2, format!("EEVDF slice {us} µs for the game's threads (measured by the game and cache loops)."))).collect();
        let b = r.blend();
        for c in alts.iter_mut() { r.p.apply_measured(b, SLICE_KEY, "0", &vstr(&c.value), c); }
        if let Some(i) = r.pick(SLICE_KEY, &reference, &mut alts) {
            let why = format!("{}{}", alts[i].fx.explain(&r.w, alts[i].dev), alts[i].why);
            r.set(SLICE_KEY, alts[i].value.clone(), why);
        }
    }
}

/// Calibration pseudo-knob for the launch block's `slice_us` (see sched_rules / assemble).
pub const SLICE_KEY: &str = "launch.slice_us";

/// Calibration pseudo-knob: one EPP value written to both CCDs (the CCD rows are roles and are not measured).
pub const EPP_DIES_KEY: &str = "cpu.epp_dies";
/// The rows it stands for.
pub const EPP_DIES: [&str; 2] = ["cpu.epp_ccd0", "cpu.epp_ccd1"];

const SLACK_WHY: &str = "Timer slack 1 ns for the game's process tree: the kernel may deliver a normal thread's sleep or wait time-out up to 50 µs late (the default slack, used to batch wake-ups); frame limiters, audio and Wine's waits then wake when they asked to.";

fn run_block(goal: Goal, p: &Profile) -> (Value, Option<String>) {
    match goal {
        Goal::Gaming if p.x3d() => {
            let c = p.cache_ccd.unwrap_or(0);
            (json!({"nice": -5, "autogroup": true, "affinity": format!("ccd{c}"), "timerslack_ns": 1}),
             Some(format!("Game pinned to CCD{c} (V-Cache), nice -5 for the game's autogroup. {SLACK_WHY}")))
        }
        Goal::Gaming => (json!({"nice": -5, "autogroup": true, "affinity": "none", "timerslack_ns": 1}),
                         Some(format!("nice -5 for the game's autogroup; the scheduler places threads. {SLACK_WHY}"))),
        _ => (json!({"nice": 0, "autogroup": true, "affinity": "none"}), None),
    }
}


// ── hard constraints ─────────────────────────────────────────────────────────

/// Invariants no weight can override. Fixes the decision list in place and
/// returns one note per intervention.
pub fn enforce(out: &mut Vec<Decision>, p: &Profile) -> Vec<String> {
    let mut notes = Vec::new();
    let get = |out: &Vec<Decision>, k: &str| out.iter().find(|d| d.key == k).map(|d| vstr(&d.value));
    let eff = |out: &Vec<Decision>, k: &str| get(out, k).or_else(|| p.cur(k).map(str::to_owned));
    let num = |s: Option<String>| s.and_then(|v| v.parse::<i64>().ok());

    // 1. Dirty pair: background below the throttle point, both above the floors.
    if let (Some(bg), Some(d)) = (num(get(out, "vm.dirty_background_bytes")), num(get(out, "vm.dirty_bytes"))) {
        let d2 = d.max(32 * MIB as i64);
        let bg2 = bg.clamp(8 * MIB as i64, d2 / 2);
        if (bg2, d2) != (bg, d) {
            notes.push(format!("dirty limits adjusted to bg {} / {} bytes (bg < dirty, floors 8/32 MiB)", bg2, d2));
            for x in out.iter_mut() {
                if x.key == "vm.dirty_bytes" { x.value = json!(d2); }
                if x.key == "vm.dirty_background_bytes" { x.value = json!(bg2); }
            }
        }
    }
    // 2. mTHP collapse honours max_ptes_none only at 0 or 511 (kernel 7.x warns and falls back).
    let mthp_on = MTHP.iter().any(|(k, _)| eff(out, k).is_some_and(|v| v != "never"));
    if mthp_on {
        if let Some(n) = num(eff(out, "thp.khp_max_ptes_none")).filter(|n| *n != 0 && *n != 511) {
            out.retain(|d| d.key != "thp.khp_max_ptes_none");
            out.push(Decision::new("thp.khp_max_ptes_none", json!(0),
                format!("mTHP is enabled: the kernel only supports max_ptes_none 0 or 511 for mTHP collapse (live {n} would be ignored with a warning); 0 = no fill-in."), "structural"));
            notes.push("max_ptes_none forced to 0 (mTHP on)".into());
        }
    }
    // 3. THP everywhere needs at least one defragmentation path.
    if eff(out, "thp.enabled").as_deref() == Some("always")
        && num(eff(out, "vm.watermark_boost_factor")) == Some(0) && num(eff(out, "vm.compaction_proactiveness")) == Some(0) {
        out.retain(|d| d.key != "vm.compaction_proactiveness");
        if p.cur("vm.compaction_proactiveness") == Some("0") {
            out.push(Decision::new("vm.compaction_proactiveness", json!(20), "THP is on everywhere and boost reclaim is off: proactive compaction (kernel default 20) is the only path left that keeps huge pages available.".into(), "structural"));
        }
        notes.push("proactive compaction kept on (THP always + boost 0)".into());
    }
    // 4. EPP is meaningless (pinned) under the performance governor.
    for (g, e) in [("cpu.governor", "cpu.epp"), ("cpu.governor_ccd0", "cpu.epp_ccd0"), ("cpu.governor_ccd1", "cpu.epp_ccd1")] {
        if get(out, g).as_deref() == Some("performance") && out.iter().any(|d| d.key == e) {
            out.retain(|d| d.key != e);
            notes.push(format!("{e} dropped: governor performance pins EPP"));
        }
    }
    // 5. Boot parameters the user chose.
    if p.boot_param("usbcore.autosuspend").is_some() && out.iter().any(|d| d.key == "usb.autosuspend") {
        out.retain(|d| d.key != "usb.autosuspend");
        notes.push("usb.autosuspend left to the usbcore.autosuspend boot parameter".into());
    }
    if ["nowatchdog", "nmi_watchdog"].iter().any(|b| p.boot_param(b).is_some()) && out.iter().any(|d| d.key == "kernel.nmi_watchdog") {
        out.retain(|d| d.key != "kernel.nmi_watchdog");
        notes.push("kernel.nmi_watchdog left to the watchdog boot parameter".into());
    }
    out.retain(|d| !(d.key == "kernel.watchdog" && vstr(&d.value) == "0"));
    // The model and the boot snapshot can carry values from another kernel's tick grid.
    out.retain(|d| {
        if d.key != tune::MGLRU_MIN_TTL { return true; }
        let value = vstr(&d.value);
        if tune::mglru_ttl_supported(&value, p.mglru_ttl_step_ms) { return true; }
        notes.push(format!("MGLRU min_ttl_ms {value} omitted: expected a multiple of {} ms in the tunable's range", p.mglru_ttl_step_ms));
        false
    });
    // 6. Integers must survive every JSON layer exactly (GUI numbers are doubles).
    out.retain(|d| match d.value.as_i64() {
        Some(n) if n.abs() > JSON_SAFE_INT => { notes.push(format!("{} dropped: {n} exceeds 2^53", d.key)); false }
        _ => true,
    });
    notes
}

// ── audit (old presets / scenes / live values) ──────────────────────────────

pub struct AuditCtx { pub ram_kb: u64, pub cmdline: String, pub numa_nodes: usize }

impl AuditCtx {
    pub fn live() -> AuditCtx {
        let ram_kb = std::fs::read_to_string("/proc/meminfo").unwrap_or_default().lines()
            .find_map(|l| l.strip_prefix("MemTotal:").and_then(|v| v.trim().trim_end_matches("kB").trim().parse().ok())).unwrap_or(0);
        let numa_nodes = rd("/sys/devices/system/node/possible").map(|s| tune::cpu_list(&s).len()).unwrap_or(1).max(1);
        AuditCtx { ram_kb, cmdline: rd("/proc/cmdline").unwrap_or_default(), numa_nodes }
    }
}

#[derive(Clone, Debug, PartialEq)]
pub struct Issue { pub key: String, pub reject: bool, pub msg: String, pub fix: Option<Value> }

impl Issue {
    pub fn to_json(&self) -> Value { json!({"key": self.key, "reject": self.reject, "message": self.msg, "fix": self.fix}) }
}

/// Checks a value map (a preset, a scene's tuning block, or live values)
/// against the safe envelope. `reject` = must never be written; the rest are
/// warnings with a suggested fix. Values the map does not contain are not judged.
pub fn audit(values: &Map<String, Value>, ctx: &AuditCtx) -> Vec<Issue> {
    let ram_b = ctx.ram_kb.saturating_mul(1024);
    let n = |k: &str| values.get(k).and_then(|v| v.as_i64().or_else(|| v.as_str().and_then(|s| s.trim().parse().ok())));
    let s = |k: &str| values.get(k).map(vstr);
    let mut out = Vec::new();
    let mut add = |key: &str, reject: bool, msg: String, fix: Option<Value>| out.push(Issue { key: key.into(), reject, msg, fix });

    if let Some(error)=crate::scx::conflict(values,false){add("sched.ext",true,error,None);}

    // 0 = the byte form is not in use (the system runs dirty_ratio / dirty_background_ratio): not a limit.
    let bg = n("vm.dirty_background_bytes").filter(|v| *v != 0);
    let d = n("vm.dirty_bytes").filter(|v| *v != 0);
    if let Some(b) = bg {
        if b < MIB as i64 { add("vm.dirty_background_bytes", true, format!("{b} bytes: background writeback would start after a few pages (int32-wrapped value from an older Centurion?)"), None); }
        else if ram_b > 0 && b as u64 > ram_b / 10 { add("vm.dirty_background_bytes", false, format!("{} MiB is more than 10% of RAM", b >> 20), None); }
    }
    if let Some(x) = d {
        if x < 4 * MIB as i64 { add("vm.dirty_bytes", true, format!("{x} bytes: every buffered writer would be throttled almost immediately (system-wide stalls)"), None); }
        else if x < 32 * MIB as i64 { add("vm.dirty_bytes", false, format!("{} MiB throttles writers very early", x >> 20), None); }
        else if ram_b > 0 && x as u64 > ram_b / 5 { add("vm.dirty_bytes", false, format!("{} MiB is more than 20% of RAM: multi-second flush stalls", x >> 20), None); }
    }
    if let (Some(b), Some(x)) = (bg, d) {
        if x <= b { add("vm.dirty_bytes", true, format!("dirty_bytes {x} <= dirty_background_bytes {b}"), None); }
    }
    let mthp_on = MTHP.iter().any(|(k, _)| s(k).is_some_and(|v| v != "never"));
    if let Some(pn) = n("thp.khp_max_ptes_none") {
        if pn != 0 && pn != 511 && mthp_on {
            add("thp.khp_max_ptes_none", false, format!("{pn} with mTHP on: the kernel ignores it for mTHP collapse (only 0 or 511)"), Some(json!(0)));
        }
    }
    if let Some(v) = n("thp.khp_pages_to_scan").filter(|v| *v > 8192) { add("thp.khp_pages_to_scan", false, format!("{v} pages per pass (default 4096): heavy background collapsing and RSS growth"), Some(json!(4096))); }
    if let Some(v) = n("thp.khp_scan_sleep_ms").filter(|v| *v < 5000) { add("thp.khp_scan_sleep_ms", false, format!("{v} ms between passes (default 10000)"), Some(json!(10_000))); }
    if let Some(v) = n("vm.watermark_scale_factor") {
        if v > 1000 { add("vm.watermark_scale_factor", true, format!("{v}: kswapd would keep {}% of RAM free", v / 100), Some(json!(10))); }
        else if v > 300 { add("vm.watermark_scale_factor", false, format!("{v}: {:.1}% of RAM held free by kswapd", v as f64 / 100.0), Some(json!(10))); }
    }
    if let Some(v) = n("vm.watermark_boost_factor").filter(|v| *v > 15_000) {
        add("vm.watermark_boost_factor", false, format!("{v}: boosted reclaim above the kernel default (15000)"), Some(json!(15_000)));
    }
    if let Some(v) = n("vm.min_free_kbytes") {
        let kb = ctx.ram_kb as i64;
        let fix = json!((kb / 400).clamp(16_384, 131_072));
        if kb > 0 && v > kb * 3 / 100 { add("vm.min_free_kbytes", true, format!("{v} KiB is over 3% of RAM (kernel doc: too high OOMs the machine)"), Some(fix)); }
        else if kb > 0 && (v > kb / 100 || v > 262_144) { add("vm.min_free_kbytes", false, format!("{v} KiB reserve is above 1% of RAM / 256 MiB"), Some(fix)); }
    }
    if let Some(v) = n("mm.lru_gen_min_ttl") {
        if v > 5000 { add("mm.lru_gen_min_ttl", false, format!("{v} ms of protected working set: pressure ends in OOM kills"), Some(json!(0))); }
        else if v > 0 && ctx.ram_kb > 0 && ctx.ram_kb < 12 << 20 { add("mm.lru_gen_min_ttl", false, "working-set protection on < 12 GB RAM trades stutter for OOM kills".into(), Some(json!(0))); }
    }
    // Reserved huge pages are taken from everything else, at every boot when the value is in the boot preset.
    let huge_b = |k: &str, size: u64| n(k).map_or(0, |v| (v.max(0) as u64).saturating_mul(size));
    let (huge_2m, huge_1g) = (huge_b("vm.nr_hugepages", 2 * MIB), huge_b("vm.nr_hugepages_1g", 1024 * MIB));
    let huge = huge_2m.saturating_add(huge_1g);
    if ram_b > 0 && huge > ram_b / 10 {
        let reject = huge > ram_b / 2;
        for (k, size) in [("vm.nr_hugepages", huge_2m), ("vm.nr_hugepages_1g", huge_1g)] {
            if size > 0 { add(k, reject, format!("reserved huge pages take {} MiB of RAM", huge >> 20), None); }
        }
    }
    if n("vm.overcommit_memory") == Some(2) && n("vm.overcommit_ratio").is_some_and(|v| v < 50) {
        add("vm.overcommit_memory", true, "strict overcommit with overcommit_ratio below 50: programs fail to get memory that is free".into(), Some(json!(0)));
    }
    // The pressure is vfs_cache_pressure / vfs_cache_pressure_denom (stock 100 / 100).
    let denom = n("vm.vfs_cache_pressure_denom").filter(|v| *v > 0);
    if let (Some(v), Some(d)) = (n("vm.vfs_cache_pressure").or(denom.map(|_| 100)), denom) {
        if v.saturating_mul(10) < d { add("vm.vfs_cache_pressure_denom", true, format!("{v}/{d}: dentry/inode caches practically never reclaimed (kernel doc: OOM risk)"), Some(json!(100))); }
    } else if let Some(v) = n("vm.vfs_cache_pressure") {
        if v < 10 { add("vm.vfs_cache_pressure", true, format!("{v}: dentry/inode caches practically never reclaimed (kernel doc: OOM risk)"), Some(json!(100))); }
    }
    if let Some(v) = n("vm.percpu_pagelist_high_fraction").filter(|v| (1..8).contains(v)) {
        add("vm.percpu_pagelist_high_fraction", true, format!("{v}: the kernel only accepts 0 (automatic) or 8 and above"), Some(json!(8)));
    }
    if let Some(v) = n("vm.zone_reclaim_mode").filter(|v| *v != 0 && ctx.numa_nodes <= 1) {
        add("vm.zone_reclaim_mode", false, format!("{v} on a single-node machine only adds reclaim"), Some(json!(0)));
    }
    if values.contains_key("usb.autosuspend") && ctx.cmdline.split_whitespace().any(|w| w.starts_with("usbcore.autosuspend=")) {
        add("usb.autosuspend", false, "overrides the usbcore.autosuspend boot parameter".into(), None);
    }
    if s("kernel.watchdog").as_deref() == Some("0") {
        add("kernel.watchdog", false, "lockup detector off: hangs leave no trace in the log".into(), None);
    }
    out
}

/// Walks any JSON (scene file, preset, preset store) and audits every object
/// that holds tunable keys. Returns (json-path, issue).
pub fn audit_tree(v: &Value, ctx: &AuditCtx) -> Vec<(String, Issue)> {
    fn walk(v: &Value, path: String, ctx: &AuditCtx, out: &mut Vec<(String, Issue)>) {
        match v {
            Value::Object(m) => {
                if m.keys().any(|k| tune::find(k).is_some()) {
                    for i in audit(m, ctx) { out.push((path.clone(), i)); }
                }
                for (k, x) in m { walk(x, format!("{path}/{k}"), ctx, out); }
            }
            Value::Array(a) => for (i, x) in a.iter().enumerate() { walk(x, format!("{path}/{i}"), ctx, out); },
            _ => {}
        }
    }
    let mut out = Vec::new();
    walk(v, String::new(), ctx, &mut out);
    out
}

/// Repairs every audited object in place: rejected dirty pairs are replaced
/// by the pair derived for this machine, other issues take their fix (or the
/// key is dropped when there is none and it was rejected). Returns the changes.
pub fn repair_tree(v: &mut Value, ctx: &AuditCtx, p: &Profile) -> Vec<String> {
    fn walk(v: &mut Value, path: String, ctx: &AuditCtx, p: &Profile, log: &mut Vec<String>) {
        match v {
            Value::Object(m) => {
                if m.keys().any(|k| tune::find(k).is_some()) {
                    let issues = audit(m, ctx);
                    let dirty_bad = issues.iter().any(|i| i.key.starts_with("vm.dirty_") && i.reject);
                    if dirty_bad {
                        let (bg, d) = dirty_pair(p.io.bps, ctx.ram_kb * 1024, 1.0);
                        m.insert("vm.dirty_background_bytes".into(), json!(bg));
                        m.insert("vm.dirty_bytes".into(), json!(d));
                        log.push(format!("{path}: dirty limits -> {} / {} MiB ({})", bg >> 20, d >> 20, p.io.summary()));
                    }
                    for i in issues {
                        if i.key.starts_with("vm.dirty_") && dirty_bad { continue; }
                        match (i.fix, i.reject) {
                            (Some(f), _) => { log.push(format!("{path}: {} {} -> {} ({})", i.key, vstr(&m[&i.key]), vstr(&f), i.msg)); m.insert(i.key, f); }
                            (None, true) => { log.push(format!("{path}: {} removed ({})", i.key, i.msg)); m.remove(&i.key); }
                            (None, false) => log.push(format!("{path}: {} kept, note: {}", i.key, i.msg)),
                        }
                    }
                }
                for (k, x) in m.iter_mut() { walk(x, format!("{path}/{k}"), ctx, p, log); }
            }
            Value::Array(a) => for (i, x) in a.iter_mut().enumerate() { walk(x, format!("{path}/{i}"), ctx, p, log); },
            _ => {}
        }
    }
    let mut log = Vec::new();
    walk(v, String::new(), ctx, p, &mut log);
    log
}

/// Full autotune: profile, rules, availability filter. Unprivileged.
pub fn autotune(goal: Goal) -> Value { autotune_with(goal, &Profile::gather()) }

// Progress remains opt-in and on stderr. The run identifier is a bounded,
// printable token supplied by the caller, not inferred from a running process.
fn progress_event(run: &Value, sequence: u32, phase: &str) -> Option<Value> {
    let id = run.as_str()?;
    if id.is_empty() || id.len() > 64 || !id.bytes().all(|b| b.is_ascii_alphanumeric() || b == b'-' || b == b'_') {
        return None;
    }
    Some(json!({"version": 1, "run_id": id, "sequence": sequence, "phase": phase}))
}

/// With user weight overrides ({"latency": 1.2, ...}; null = goal defaults).
/// Without overrides the goal's weights lean towards the machine's recorded history
/// (`Weights::adapted`); a weight the caller sets is used as given.
/// `opts`: {"profile": power profile the preset is for (a scene's), "explore": false to skip the
/// alternatives and sensitivity, "margins": {"estimate": N, "measured": N}, "estimates": false to leave out what only a
/// researched estimate speaks for}.
pub fn autotune_req(goal: Goal, weights: &Value, opts: &Value) -> Value {
    let total_started = std::time::Instant::now();
    let margins = match DecisionMargins::parse(&opts["margins"]) { Ok(m) => m, Err(e) => return json!({"ok": false, "error": e}) };
    let mode = match explore_mode(opts) { Ok(m) => m, Err(e) => return json!({"ok": false, "error": e}) };
    let report_progress = opts["progress"] == true;
    if report_progress {
        if let Some(event) = progress_event(&opts["progress_run_id"], 1, "inputs") { eprintln!("CENTURION_EVENT {event}"); }
        else { eprintln!("CENTURION_STAGE inputs"); }
    }
    let mut p = Profile::gather();
    p.margins = margins;
    p.load_field_risk();
    p.estimates = opts["estimates"] != false;
    p.target_profile = opts["profile"].as_str().filter(|s| !s.is_empty() && s.len() <= 32).map(str::to_owned);
    p.live_profile = resolve_live_profile(&p.target_profile, crate::calctx::current_profile);
    let seen_path = crate::overview::state_dir().join("autotune-seen.json");
    p.past = past_values(&crate::overview::state_dir().join("autotune-history.jsonl"));
    let (w, notes) = effective_weights(goal, &p.evidence);
    let w = w.with_overrides(weights);
    if p.target_profile.is_none() {
        p.seen_prev = seen_history(&read_seen(&seen_path)[goal.key()], &target_context(goal, &p), &w.to_json());
    }
    let inputs_ms = total_started.elapsed().as_millis();
    let want_explore = mode != "fast" && opts["explore"] != false && p.calibration.as_ref().is_some_and(|c| !c.rows.is_empty());
    if report_progress {
        if let Some(event) = progress_event(&opts["progress_run_id"], 2, "model") { eprintln!("CENTURION_EVENT {event}"); }
        else { eprintln!("CENTURION_STAGE model"); }
    }
    let fit_started = std::time::Instant::now();
    // The models depend on the rows, never on the weights: fitted once (every CPU), then the main
    // decision and the explored trade-offs all read them in parallel.
    if let Some(c) = p.calibration.as_mut() { c.merge_hyp_cache(); c.use_fit_store(); }
    let fit_context = prefit(goal, &p);
    if let Some(c) = p.calibration.as_ref() { c.save_hyp_cache(); c.save_fit_store(); }
    let model_ms = fit_started.elapsed().as_millis();
    if report_progress {
        if let Some(event) = progress_event(&opts["progress_run_id"], 3, "decision") { eprintln!("CENTURION_EVENT {event}"); }
        else { eprintln!("CENTURION_STAGE decision"); }
    }
    let t_decide = std::time::Instant::now();
    let mut setup = VariantSetup::default();
    let (main, ex) = if want_explore { let (m, e, st) = explore_with(goal, &p, w, mode == "deep"); setup = st; (m, Some(e)) } else { (decide_full(goal, &p, w), None) };
    let decision_time = t_decide.elapsed();
    let decision_ms = decision_time.as_millis();
    if report_progress {
        if let Some(event) = progress_event(&opts["progress_run_id"], 4, "validation") { eprintln!("CENTURION_EVENT {event}"); }
        else { eprintln!("CENTURION_STAGE validation"); }
    }
    let mut out = assemble(goal, &p, w, main);
    // What the caller set, before the machine's history and the budget credit.
    let requested = if weights.is_object() { weights.clone() } else { json!({}) };
    out["weights_requested"] = requested.clone();
    out["preset"]["autotune"]["weights_requested"] = requested;
    // A setting that is live already is not a change. For another scene's preset the live values belong
    // to the current scene: that scene starts from the boot state.
    let against = if p.target_profile.is_none() { "differs_from_live" } else { "differs_from_boot" };
    let advice = application_advice(out["decisions"].as_array().map_or(&[][..], Vec::as_slice), against);
    out["application_advice"] = advice;
    // Record the context actually passed to prefit, not a later live-profile query.
    // Later decisions may observe changed conditions; this is not proof of a controlled run.
    out["prefit_context"] = json!(fit_context);
    out["calibration_evidence"] = match p.calibration.as_ref() {
        Some(c) => json!({"loaded": true, "kernel": c.kernel, "rows": c.rows.len(),
            "masked_battery_power_rows": c.masked_battery_power_rows,
            "newest": c.rows.iter().map(|r| r.t).max(),
            "product": c.fingerprint.product, "cpu": c.fingerprint.cpu,
            "ram_mib": c.fingerprint.ram_mib, "bios": c.fingerprint.bios}),
        None => json!({"loaded": false}),
    };
    out["explore_mode"] = json!(mode);
    out["explore_available"] = json!(!want_explore && p.calibration.as_ref().is_some_and(|c| !c.rows.is_empty()));
    out["timings_ms"] = json!({"inputs": inputs_ms, "model": model_ms, "decision": decision_ms, "total": total_started.elapsed().as_millis(),
                               "variant_jobs": setup.jobs, "variant_lock_wait": setup.lock_wait_us as f64 / 1000.0, "variant_clone": setup.clone_us as f64 / 1000.0});
    let mut notes: Vec<Value> = notes.into_iter().filter(|(k, _)| weights.get(k).is_none()).map(|(_, n)| Value::String(n)).collect();
    // What the measured part of the decision rests on (rows, sessions, fit quality, widened
    // uncertainty, age): a decision is only as good as its evidence, and the report says so.
    if let Some(cal) = p.calibration.as_ref() {
        for l in cal.evidence_lines() { notes.push(Value::String(format!("Signature: {l}."))); }
        if let Some(l) = cal.fit_store_line() {
            notes.push(Value::String(format!("Signature: {l}; decisions {:.1} s.", decision_time.as_secs_f64())));
        }
    }
    if let Some(n) = crate::bench::forced_idle_cpus().filter(|n| *n > 0) {
        notes.push(Value::String(format!("Firmware is forcing {n} CPU(s) idle right now (ACPI processor aggregator, a platform power-capping request): while it lasts it overrules the CPU settings here - check the power adapter and the firmware power limits.")));
    }
    if let (false, Some(c)) = (notes.is_empty(), out["notes"].as_array_mut()) { c.splice(0..0, notes); }
    if let Some(Explored { alternatives: alts, sensitivity: sens, predicted: pred }) = ex {
        out["alternatives"] = Value::Array(alts);
        out["sensitivity"] = Value::Array(sens);
        // Weights the -30 % / +30 % steps leave alone: "no close call" says nothing about them.
        out["sensitivity_untried"] = json!(["stability", "storage", "budget"]);
        if !pred.is_null() { out["predicted"] = pred; }
    }
    // What changed since the last run for this goal, and why (B4). Skipped for a scene's preset:
    // its context is another profile, the history is about the live one.
    // `"record": false` (the GUI's Explore… on a result it already has): read, but leave no second
    // history entry and no second "seen" verdict for the same state.
    // The live profile changed while this request decided: the result is for the profile it started in.
    // Checked before anything is stored: such a run must not feed the next decision.
    let drift = profile_drift(&p, crate::calctx::current_profile);
    if p.target_profile.is_none() {
        let entry = history_entry(goal, &p, w, &out);
        let path = crate::overview::state_dir().join("autotune-history.jsonl");
        if let Some(prev) = history_last(&path, goal) { out["diff_vs_last"] = Value::Array(diff_vs_last(&prev, &entry)); }
        if opts["record"] != false {
            persist_run(&path, &seen_path, goal, entry, &out["seen"], drift.is_none());
        }
    }
    if let Some((decided, live)) = drift {
        out["context_changed"] = json!({"decided_for": decided, "live_now": live});
        out["application_advice"]["revalidate"] = json!(true);
        if let Some(n) = out["notes"].as_array_mut() {
            n.insert(0, Value::String(format!("Context: the power profile changed from {} to {} while this decision was made: it holds for {} - run autotune again before applying it.",
                decided.as_deref().unwrap_or("unknown"), live.as_deref().unwrap_or("unknown"), decided.as_deref().unwrap_or("unknown"))));
        }
    }
    out["timings_ms"]["total"] = json!(total_started.elapsed().as_millis());
    if report_progress {
        if let Some(event) = progress_event(&opts["progress_run_id"], 5, "finished") { eprintln!("CENTURION_EVENT {event}"); }
        else { eprintln!("CENTURION_STAGE finished"); }
    }
    out
}

/// Exploration depth of a request: `mode` ("fast", "balanced", "deep"); without one, legacy CLI
/// requests keep their historical deep exploration unless `explore` is false. Any other `mode` is an
/// error (it fell back to deep, the most expensive, silently).
fn explore_mode(opts: &Value) -> Result<&'static str, String> {
    match &opts["mode"] {
        Value::Null => Ok(if opts["explore"] == false { "fast" } else { "deep" }),
        Value::String(m) if m == "fast" => Ok("fast"),
        Value::String(m) if m == "balanced" => Ok("balanced"),
        Value::String(m) if m == "deep" => Ok("deep"),
        m => Err(format!("mode must be fast, balanced or deep (got {m})")),
    }
}

/// Writes `path` whole through a temporary file and a rename. Best effort.
fn write_replace(path: &std::path::Path, data: &[u8]) {
    if let Some(dir) = path.parent() { let _ = std::fs::create_dir_all(dir); }
    let tmp = path.with_extension(format!("tmp{}", std::process::id()));
    if std::fs::write(&tmp, data).is_err() || std::fs::rename(&tmp, path).is_err() { let _ = std::fs::remove_file(&tmp); }
}

/// What to do with a decision set before applying it. Advice is conservative: absence of
/// calibration evidence cannot be presented as a verified gain, and an uncertain predicted effect
/// is not an instruction to apply privileged settings.
///
/// Judged on the settings that would change something (`against`: the decision field that says so,
/// null when the value it is compared with is not known). It used to count every decided setting:
/// the structural rules alone decide dozens, nearly all of them live already on a tuned machine and
/// none of them "seen" by a benchmark, so every report said "high-impact" (12 settings or more) and
/// the two milder verdicts could not be reached - while the GUI's own gate before an apply counts
/// changed rows. A setting that cannot be compared is counted apart (`unknown_changes`), and as a
/// possible change for the verdict. What the benchmarks say is told apart as well: no effect seen,
/// too little data to tell, and not measured at all.
fn application_advice(decisions: &[Value], against: &str) -> Value {
    let no_effect = |d: &Value| d["seen"] == false;
    let undecided = |d: &Value| d["seen"].is_null() && d["seen_unknown"] == true;
    let unmeasured = |d: &Value| d["seen"].is_null() && d["seen_unknown"] != true;
    let risky = |d: &Value| d["risk"].as_f64().is_some_and(|r| r < -0.05);
    let doubtful = |d: &Value| d["in_context"].as_array().is_some_and(|a| {
        a.len() == 2 && a[0].as_f64().zip(a[1].as_f64()).is_some_and(|(m, sd)| sd > 0.0 && m.abs() < 2.0 * sd)
    });
    let count = |ds: &[&Value], f: &dyn Fn(&Value) -> bool| ds.iter().filter(|d| f(d)).count();
    let all: Vec<&Value> = decisions.iter().collect();
    let possible: Vec<&Value> = decisions.iter().filter(|d| d[against] != false).collect();
    let unknown = count(&all, &|d| d[against].is_null());
    let high_risk = possible.len() >= 12 || count(&possible, &risky) > 0;
    let advice = if possible.is_empty() { "Nothing to apply: every decided setting has that value already." }
        else if high_risk { "High-impact suggestion: save a named preset and validate with paired ABBA measurements before applying." }
        else if count(&possible, &doubtful) > 0 || count(&possible, &|d| d["seen"] != true) > possible.len() / 2 { "Limited or uncertain evidence: run additional calibration or matched game A/B sessions before relying on predicted gains." }
        else { "Review every selected setting; calibrated estimates are predictions, not proof of a real-workload improvement." };
    json!({"text": advice, "high_risk": high_risk, "settings": all.len(), "changes": possible.len() - unknown, "unknown_changes": unknown,
           "compared_with": if against == "differs_from_live" { "live" } else { "boot" },
           "differs_from_boot": count(&all, &|d| d["differs_from_boot"] == true), "differs_from_live": count(&all, &|d| d["differs_from_live"] == true),
           "no_effect_seen": count(&all, &no_effect), "effect_unknown": count(&all, &undecided), "not_modelled": count(&all, &unmeasured),
           "uncertain_effects": count(&all, &doubtful), "risk_flags": count(&all, &risky)})
}

/// One autotune run as kept in the history: what decided it (weights, context, how many
/// calibration rows) and what it decided.
fn history_entry(goal: Goal, p: &Profile, w: Weights, out: &Value) -> Value {
    let t = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map_or(0, |d| d.as_secs());
    json!({"t": t, "goal": goal.key(), "weights": w.to_json(), "weights_used": out["weights_used"], "margins": p.margins.to_json(), "context": target_context(goal, p),
           "rows": p.calibration.as_ref().map_or(0, |c| c.rows.len()),
           "newest": p.calibration.as_ref().and_then(|c| c.rows.iter().map(|r| r.t).max()).unwrap_or(0), "values": out["preset"]["values"]})
}

/// Keys whose value differs from the previous run, with the likely cause: new calibration data,
/// other weights, another context - none of these: the machine's live state (rules).
fn diff_vs_last(prev: &Value, cur: &Value) -> Vec<Value> {
    let mut why = Vec::new();
    // The row count alone misses a session on a signature at its row cap (new runs push out as many
    // old ones): the newest run's time tells. Entries written before `newest` existed say nothing.
    if prev["rows"] != cur["rows"] || (prev["newest"].is_number() && prev["newest"] != cur["newest"]) { why.push("new data"); }
    if prev["weights"] != cur["weights"] { why.push("weights"); }
    if prev["margins"].is_object() && prev["margins"] != cur["margins"] { why.push("decision margins"); }
    if prev["context"] != cur["context"] { why.push("context"); }
    if why.is_empty() { why.push("rule"); }
    let empty = Map::new();
    let (a, b) = (prev["values"].as_object().unwrap_or(&empty), cur["values"].as_object().unwrap_or(&empty));
    let keys: BTreeSet<&String> = a.keys().chain(b.keys()).collect();
    keys.into_iter().filter(|k| a.get(*k) != b.get(*k))
        .map(|k| json!({"key": k, "from": a.get(k), "value": b.get(k), "why": why.join(", ")})).collect()
}

const HISTORY_PER_GOAL: usize = 20;

fn history_last(path: &std::path::Path, goal: Goal) -> Option<Value> {
    std::fs::read_to_string(path).ok()?.lines().rev()
        .filter_map(|l| serde_json::from_str::<Value>(l).ok()).find(|v| v["goal"] == goal.key() && v["invalid"].is_null())
}

/// Every value the stored plans hold, key by key. Runs that decided in a changing context count too: they were shown and may
/// have been applied.
fn past_values(path: &std::path::Path) -> BTreeMap<String, BTreeSet<String>> {
    let mut past: BTreeMap<String, BTreeSet<String>> = BTreeMap::new();
    for v in std::fs::read_to_string(path).unwrap_or_default().lines().filter_map(|l| serde_json::from_str::<Value>(l).ok()) {
        for (k, x) in v["values"].as_object().into_iter().flatten() { past.entry(k.clone()).or_default().insert(vstr(x)); }
    }
    past
}

fn seen_history(saved: &Value, context: &Value, weights: &Value) -> BTreeMap<String, bool> {
    if saved["method"] != SEEN_METHOD || saved["context"] != *context || saved["weights"] != *weights {
        return BTreeMap::new();
    }
    saved["verdicts"].as_object().into_iter().flatten()
        .filter_map(|(key, value)| Some((key.clone(), value.as_bool()?))).collect()
}

/// Stores a finished run. A run whose context changed while it decided (`valid` false) stays in the
/// history for the audit trail, marked `"invalid": "context_changed"`, but it is never the previous run
/// a later decision is compared with and it never updates the "seen" hysteresis.
///
/// Two autotunes may finish together (GUI and CLI): both files are read, changed and replaced under
/// one lock, from what they hold now. The verdicts used to be written from the copy read before the
/// decision, so the later run threw away what the other had stored for its goal meanwhile.
fn persist_run(history: &std::path::Path, seen_path: &std::path::Path, goal: Goal, mut entry: Value, seen: &Value, valid: bool) {
    let _lock = state_lock(history);
    if !valid { entry["invalid"] = json!("context_changed"); }
    history_push(history, &entry);
    if valid && seen.as_object().is_some_and(|m| !m.is_empty()) {
        let mut all = read_seen(seen_path);
        all[goal.key()] = json!({"method": SEEN_METHOD, "context": entry["context"],
                                 "weights": entry["weights"], "verdicts": seen});
        // Replaced whole (tmp + rename), like the history: a torn write left a file that did not
        // parse, and every goal's hysteresis was lost with it.
        write_replace(seen_path, all.to_string().as_bytes());
    }
}

/// Every goal's stored "seen" verdicts; an empty object when there are none.
fn read_seen(path: &std::path::Path) -> Value {
    std::fs::read_to_string(path).ok().and_then(|t| serde_json::from_str::<Value>(&t).ok()).filter(Value::is_object).unwrap_or_else(|| json!({}))
}

/// Exclusive lock next to the history file, released when dropped. Best effort like the files it
/// guards: a state directory without locking still gets its record.
fn state_lock(history: &std::path::Path) -> Option<std::fs::File> {
    use std::os::fd::AsRawFd;
    if let Some(dir) = history.parent() { let _ = std::fs::create_dir_all(dir); }
    let f = std::fs::OpenOptions::new().create(true).truncate(false).write(true).open(history.with_extension("lock")).ok()?;
    (unsafe { libc::flock(f.as_raw_fd(), libc::LOCK_EX) } == 0).then_some(f)
}

/// Appends `entry`, keeping the last [`HISTORY_PER_GOAL`] runs per goal. Best effort.
fn history_push(path: &std::path::Path, entry: &Value) {
    let mut lines: Vec<Value> = std::fs::read_to_string(path).unwrap_or_default().lines()
        .filter_map(|l| serde_json::from_str(l).ok()).collect();
    lines.push(entry.clone());
    let goal = &entry["goal"];
    let n = lines.iter().filter(|v| v["goal"] == *goal).count();
    let mut drop = n.saturating_sub(HISTORY_PER_GOAL);
    lines.retain(|v| if drop > 0 && v["goal"] == *goal { drop -= 1; false } else { true });
    let text: String = lines.iter().map(|v| format!("{v}\n")).collect();
    // Per-process temporary file (`write_replace`): a shared "jsonl.tmp" let a GUI and a CLI autotune
    // running together write into the same file, and a failed rename left it behind.
    write_replace(path, text.as_bytes());
}

/// The calibrated part of a decision set, in the model's terms (`model_value`): the knobs the joint
/// model holds, at their decided values. A grouped knob counts once the plan holds one of its rows;
/// the rows a plan leaves out are live already (`set_live`), else at their boot value.
fn calibrated_cfg(d: &[Decision], p: &Profile, cal: &calib::Calibration) -> model::Cfg {
    let plan = |k: &str| d.iter().find(|x| x.key == k).map(|x| vstr(&x.value));
    let eff = |k: &str| plan(k).or_else(|| p.cur(k).filter(|_| p.target_profile.is_none()).or_else(|| p.boot_default(k)).map(str::to_owned));
    cal.key_names().into_iter().filter_map(|k| {
        let rows = group_rows(&k);
        let v = if rows.is_empty() { plan(&k) } else if rows.iter().any(|r| plan(r).is_some()) { model_value(&k, &eff, p.io.bps, p.ram_kb * 1024) } else { None };
        v.map(|v| (k, v))
    }).collect()
}

/// Predicted gain per objective (latency, throughput, power, memory) of a decision set's calibrated
/// part, in the goal's measurement frame: {name: [mean, sd]}. Against the boot values where those were
/// measured, else the model's reference.
fn predict(goal: Goal, p: &Profile, w: Weights, d: &[Decision]) -> Value {
    let Some(cal) = p.calibration.as_ref() else { return Value::Null };
    let mut cfg = calibrated_cfg(d, p, cal);
    let b = calib::Blend { load: w.load, io: w.storage };
    let mut o = Map::new();
    let base: model::Cfg = cal.joint([1.0; 4], b).map_or_else(Vec::new, |j| j.keys().into_iter().filter_map(|k| {
        if !p.usable(&k) { return None; }
        let d = model_value(&k, &|k| p.boot_default(k).map(str::to_owned), p.io.bps, p.ram_kb * 1024)?;
        (cal.model_ref(&k)? != d && j.holds(&k, &d)).then_some((k, d))
    }).collect());
    for kv in &base { if !cfg.iter().any(|(k, _)| *k == kv.0) { cfg.push(kv.clone()); } }
    for (i, n) in ["latency", "throughput", "power", "memory"].iter().enumerate() {
        let mut u = [0.0; 4];
        u[i] = 1.0;
        let Some(j) = cal.joint(u, b) else { continue };
        let (m, v) = j.eval_diff(&cfg, &base);
        if v > 0.0 || m != 0.0 { o.insert((*n).into(), json!([round3(m), round3(v.max(0.0).sqrt())])); }
    }
    let _ = goal;
    Value::Object(o)
}

fn round3(x: f64) -> f64 { (x * 1000.0).round() / 1000.0 }

/// What a set of values is expected to do on this machine, from the calibration alone. `values`: row key -> value,
/// everything else stays as it is now. Nothing is decided and nothing is stored. All numbers are model units
/// (positive is better) as [mean, sd], per objective:
///   change   the asked set against the live values
///   now      the live values against the boot values
///   then     the live values with the asked set in place, against the boot values
///   per_key  one key's own part of the change, the rest of the set in place
///   table    (only with `table`) every measured value of every key alone, against its boot value
/// `unknown` lists the asked keys no objective's model can place.
pub fn forecast(goal: Goal, p: &Profile, values: &Map<String, Value>, table: bool) -> Value {
    let Some(cal) = p.calibration.as_ref() else { return json!({"ok": true, "calibrated": false}) };
    let w = effective_weights(goal, &p.evidence).0;
    let b = calib::Blend { load: w.load, io: w.storage };
    let bytes = p.ram_kb * 1024;
    let names: Vec<String> = cal.key_names().into_iter().filter(|k| p.usable(k)).collect();
    let place = |k: &str, eff: &dyn Fn(&str) -> Option<String>| if group_rows(k).is_empty() { eff(k) } else { model_value(k, eff, p.io.bps, bytes) };
    let cfg = |eff: &dyn Fn(&str) -> Option<String>| -> model::Cfg {
        names.iter().filter_map(|k| place(k, eff).filter(|v| cal.model_ref(k).is_some_and(|r| r != *v)).map(|v| (k.clone(), v))).collect()
    };
    let boot = |k: &str| p.boot_default(k).map(str::to_owned);
    let live = |k: &str| p.cur(k).map(str::to_owned).or_else(|| boot(k));
    let want = |k: &str| values.get(k).map(vstr).or_else(|| live(k));
    let changed: Vec<&String> = values.keys().filter(|k| want(k) != live(k)).collect();
    let owner = |k: &str| names.iter().find(|m| *m == k || group_rows(m).contains(&k)).cloned();
    let (now, then, stock) = (cfg(&live), cfg(&want), cfg(&boot));
    let (mut change, mut total, mut after) = (Map::new(), Map::new(), Map::new());
    let mut per: BTreeMap<String, Map<String, Value>> = BTreeMap::new();
    let mut all: BTreeMap<String, BTreeMap<String, Map<String, Value>>> = BTreeMap::new();
    let mut placed: std::collections::BTreeSet<String> = Default::default();
    let pair = |(m, v): (f64, f64)| json!([round3(m), round3(v.max(0.0).sqrt())]);
    for (i, n) in ["latency", "throughput", "power", "memory"].iter().enumerate() {
        let mut u = [0.0; 4];
        u[i] = 1.0;
        let Some(j) = cal.joint(u, b) else { continue };
        let known = j.keys();
        let keep = |c: &model::Cfg| -> model::Cfg { c.iter().filter(|(k, v)| j.holds(k, v)).cloned().collect() };
        let (then, now, stock) = (keep(&then), keep(&now), keep(&stock));
        change.insert((*n).into(), pair(j.eval_diff(&then, &now)));
        total.insert((*n).into(), pair(j.eval_diff(&now, &stock)));
        after.insert((*n).into(), pair(j.eval_diff(&then, &stock)));
        for k in &changed {
            let Some(m) = owner(k).filter(|m| known.contains(m)) else { continue };
            let Some(v) = place(&m, &want) else { continue };
            if !j.holds(&m, &v) { continue; }
            placed.insert(m.clone());
            let without: model::Cfg = then.iter().filter(|(x, _)| *x != m).cloned().chain(now.iter().filter(|(x, _)| *x == m).cloned()).collect();
            per.entry(m).or_default().insert((*n).into(), pair(j.eval_diff(&then, &without)));
        }
        if !table { continue; }
        for k in known.iter().filter(|k| names.contains(k)) {
            let base: model::Cfg = stock.iter().filter(|(x, _)| x == k).cloned().collect();
            for v in j.values(k).into_iter().filter(|v| j.holds(k, v)) {
                all.entry(k.clone()).or_default().entry(v.clone()).or_default().insert((*n).into(), pair(j.eval_diff(&[(k.clone(), v)], &base)));
            }
        }
    }
    let unknown: Vec<&&String> = changed.iter().filter(|k| owner(k).map_or(true, |m| !placed.contains(&m))).collect();
    let mut out = json!({"ok": true, "calibrated": true, "changed": changed.len(), "change": change, "now": total, "then": after, "per_key": per, "unknown": unknown});
    // A model row that stands for several settings, so a reader of the reply needs no list of its own.
    let groups: Map<String, Value> = names.iter().filter(|m| !group_rows(m).is_empty()).map(|m| (m.clone(), json!(group_rows(m)))).collect();
    if !groups.is_empty() { out["groups"] = json!(groups); }
    if table {
        out["table"] = json!(all);
        out["kernel"] = json!(cal.kernel);
        out["rows"] = json!(cal.rows.len());
    }
    out
}

/// The `forecast` op: `forecast` on this machine as it is now. Shares autotune's fit store, so only the first call
/// after a calibration fits anything.
pub fn forecast_req(req: &Value) -> Value {
    let Some(goal) = req["goal"].as_str().and_then(Goal::parse) else {
        return json!({"ok": false, "error": "goal must be one of powersave, gaming, throughput, desktop"});
    };
    let values: Map<String, Value> = match &req["values"] {
        Value::Null => Map::new(),
        Value::Object(m) if m.len() <= tune::TUNABLES.len() => m.iter().filter(|(k, _)| tune::find(k).is_some()).map(|(k, v)| (k.clone(), v.clone())).collect(),
        _ => return json!({"ok": false, "error": "values must be an object of known settings"}),
    };
    let mut p = Profile::gather();
    if p.calibration.as_ref().map_or(true, |c| c.rows.is_empty()) { return json!({"ok": true, "calibrated": false}); }
    p.live_profile = resolve_live_profile(&p.target_profile, crate::calctx::current_profile);
    if let Some(c) = p.calibration.as_mut() { c.merge_hyp_cache(); c.use_fit_store(); }
    let _ = prefit(goal, &p);
    if let Some(c) = p.calibration.as_ref() { c.save_hyp_cache(); c.save_fit_store(); }
    forecast(goal, &p, &values, req["table"] == true)
}

/// Puts the goal's measurement frame (power source) on the signature and fits every phase model
/// once (one phase after another), so parallel decisions share the fits instead of each refitting.
/// Every phase is fitted here, in Fast mode too: the decision reads all of them, and only fits made
/// before `save_fit_store` are kept for the next autotune.
fn prefit(goal: Goal, p: &Profile) -> Option<Value> {
    let cal = p.calibration.as_ref()?;
    cal.set_power_pref(if goal == Goal::PowerSave { calib::PowerSrc::Battery } else { calib::PowerSrc::Rapl });
    let context = target_context(goal, p);
    cal.set_target_cx(Some(calib::Calibration::context_id(&context)));
    cal.prefit();
    Some(context)
}

/// A copy for one parallel decision: same data, fitted models shared.
fn share(p: &Profile) -> Profile {
    let q = p.clone();
    if let (Some(dst), Some(src)) = (&q.calibration, &p.calibration) {
        dst.copy_fits_from(src);
    }
    q
}

struct Decided {
    decisions: Vec<Decision>,
    /// What the goal has to do with each decided setting (`Rules::relation`).
    relations: BTreeMap<&'static str, Relation>,
    scores: Map<String, Value>,
    notes: Vec<String>,
    constraints: Vec<String>,
    seen: BTreeMap<String, Option<bool>>,
    /// Decided but not part of the plan, with the reason.
    skipped: Vec<Value>,
    /// The weights the candidates were scored with: the caller's plus the CPU-GPU budget credit
    /// (`measurement_frame`). What a verification of this plan has to judge it by.
    used: Weights,
    /// How the joint search got to its choices (`joint_pass`); null without a joint model.
    search: Value,
    /// The researched estimates of this machine's rows and what came of each (`estimate_pass`).
    weighed: Vec<Value>,
}

struct Explored {
    alternatives: Vec<Value>,
    sensitivity: Vec<Value>,
    predicted: Value,
}

type VariantValues = BTreeMap<&'static str, String>;

fn variant_values(decisions: &[Decision]) -> VariantValues {
    let mut values = VariantValues::new();
    for d in decisions { values.entry(d.key).or_insert_with(|| vstr(&d.value)); }
    values
}

// Merge the two ordered maps. Removed settings are meaningful ("leave"),
// and the GUI expects the same key order for additions and removals.
fn changes<'a>(base: &'a VariantValues, other: &'a VariantValues)
    -> impl Iterator<Item = (&'static str, Option<&'a str>, Option<&'a str>)> + 'a
{
    let mut left = base.iter().peekable();
    let mut right = other.iter().peekable();
    std::iter::from_fn(move || loop {
        let key = match (left.peek(), right.peek()) {
            (Some((a, _)), Some((b, _))) => **a.min(b),
            (Some((k, _)), None) | (None, Some((k, _))) => **k,
            (None, None) => return None,
        };
        let from = left.next_if(|(k, _)| **k == key).map(|(_, v)| v.as_str());
        let to = right.next_if(|(k, _)| **k == key).map(|(_, v)| v.as_str());
        if from != to { return Some((key, from, to)); }
    })
}

// Only the main job needs the full score trace, explanations and audit notes.
enum VariantResult {
    Main(Box<Decided>, Value),
    Other(VariantValues, Value),
}

/// The main decision, plus the alternatives (the same machine data under other trade-offs) and the
/// decisions that depend on a weight: every weight 30 % down and up, and three labelled trade-offs.
/// All of them re-decide from the same fitted models (no refit) and run in parallel, one decision
/// per CPU: the wall time is about that of the main decision alone.
#[cfg(test)]
fn explore(goal: Goal, p: &Profile, w: Weights) -> (Decided, Explored) { let (d, e, _) = explore_with(goal, p, w, true); (d, e) }

/// What setting up the parallel decisions cost (`explore_with`): jobs, and summed over them the time
/// spent waiting for the template's lock and cloning a Profile from it (µs). Measured first, before
/// any change of how the template is shared (handover item 17): reported in `timings_ms`.
#[derive(Default, Debug)]
struct VariantSetup { jobs: usize, lock_wait_us: u64, clone_us: u64 }

fn explore_with(goal: Goal, p: &Profile, w: Weights, sensitivity: bool) -> (Decided, Explored, VariantSetup) {
    let variants: [(&str, Weights); 3] = [
        ("Cooler and quieter (power x2.5)", Weights { power: (w.power * 2.5).min(3.0), ..w }),
        ("More performance (latency, throughput x1.3; power x0.4)", Weights { latency: (w.latency * 1.3).min(3.0), throughput: (w.throughput * 1.3).min(3.0), power: w.power * 0.4, ..w }),
        ("Leaner memory (footprint x2)", Weights { footprint: (w.footprint * 2.0).min(3.0), ..w }),
    ];
    type WeightField = (&'static str, fn(&mut Weights) -> &mut f64, f64);
    let fields: [WeightField; 6] = [
        ("latency", |w| &mut w.latency, 3.0), ("throughput", |w| &mut w.throughput, 3.0), ("power", |w| &mut w.power, 3.0),
        ("footprint", |w| &mut w.footprint, 3.0), ("load", |w| &mut w.load, 1.0), ("heat", |w| &mut w.heat, 1.0)];
    // Jobs: 0 = main, then the trade-offs, then the sensitivity steps (name, -30 % / +30 %).
    let mut jobs: Vec<(Weights, Option<(&str, bool)>)> = vec![(w, None)];
    for (_, wv) in &variants { jobs.push((*wv, None)); }
    for (name, f, max) in fields {
        if !sensitivity { break; }
        for m in [0.7, 1.3] {
            let mut wv = w;
            let x = f(&mut wv);
            if *x == 0.0 { continue; }
            *x = (*x * m).min(max);
            jobs.push((wv, Some((name, m < 1.0))));
        }
    }
    // When a weight is zero or already clamped at its maximum, a -/+30%
    // sensitivity variant can duplicate the main or another variant exactly.
    // Reuse that exact decision; approximate utility screening is deliberately
    // avoided because interactions can flip distant knobs unexpectedly.
    let mut unique: Vec<Weights> = Vec::new();
    let mut job_index: Vec<usize> = Vec::new();
    for (weight, _) in &jobs {
        let index = unique.iter().position(|x| x == weight).unwrap_or_else(|| {
            let i = unique.len(); unique.push(*weight); i
        });
        job_index.push(index);
    }
    // Profile contains RefCell-backed caches and is Send but not Sync. A single
    // guarded template provides isolated clones on demand. Heavy fitted GP
    // models are shared as Arc values inside each profile clone.
    let template = std::sync::Mutex::new(share(p));
    let (lock_wait, clone_t) = (std::sync::atomic::AtomicU64::new(0), std::sync::atomic::AtomicU64::new(0));
    let main_index = job_index[0];
    let mut decisions = crate::par::map(unique.len(), |i| {
        let t0 = std::time::Instant::now();
        let source = template.lock().ok()?;
        let t1 = std::time::Instant::now();
        let mut q = share(&source);
        drop(source);
        if i != main_index { q.seen_prev.clear(); }
        lock_wait.fetch_add((t1 - t0).as_micros() as u64, std::sync::atomic::Ordering::Relaxed);
        clone_t.fetch_add(t1.elapsed().as_micros() as u64, std::sync::atomic::Ordering::Relaxed);
        let d = decide_full(goal, &q, unique[i]);
        let with_prediction = job_index.iter().enumerate().any(|(j, &x)| x == i && jobs[j].1.is_none());
        let pred = if with_prediction { predict(goal, &q, unique[i], &d.decisions) } else { Value::Null };
        Some(if i == main_index {
            VariantResult::Main(Box::new(d), pred)
        } else {
            VariantResult::Other(variant_values(&d.decisions), pred)
        })
    });
    // Jobs sharing the main weights map to the now-empty slot and cannot flip any keys.
    let (main, predicted) = match decisions[main_index].take() {
        Some(VariantResult::Main(main, pred)) => (*main, pred),
        _ => (decide_full(goal, p, w), Value::Null),
    };
    let base = variant_values(&main.decisions);
    let mut alts = Vec::new();
    for (i, (label, wv)) in variants.iter().enumerate() {
        let Some(VariantResult::Other(values, pr)) = &decisions[job_index[1 + i]] else { continue };
        let ch: Vec<_> = changes(&base, values)
            .map(|(key, from, value)| json!({"key": key, "value": value, "from": from})).collect();
        if ch.is_empty() { continue; }
        alts.push(json!({"label": label, "weights": wv.to_json(), "changes": ch, "predicted": pr}));
    }
    let mut flips: BTreeMap<&str, Vec<String>> = BTreeMap::new();
    for (i, job) in jobs.iter().enumerate().skip(1 + variants.len()) {
        let (Some((name, down)), Some(VariantResult::Other(values, _))) = (job.1, &decisions[job_index[i]]) else { continue };
        for (key, _, value) in changes(&base, values) {
            flips.entry(key).or_default().push(format!("{name} {} -> {}", if down { "-30 %" } else { "+30 %" },
                                                      value.unwrap_or("(leave)")));
        }
    }
    let sens = flips.into_iter().map(|(k, f)| json!({"key": k, "value": base.get(k), "flips": f})).collect();
    let setup = VariantSetup { jobs: unique.len(), lock_wait_us: lock_wait.into_inner(), clone_us: clone_t.into_inner() };
    (main, Explored { alternatives: alts, sensitivity: sens, predicted }, setup)
}

pub fn autotune_with(goal: Goal, p: &Profile) -> Value { autotune_weighted(goal, p, Weights::for_goal(goal)) }

pub fn autotune_weighted(goal: Goal, p: &Profile, w: Weights) -> Value { assemble(goal, p, w, decide_full(goal, p, w)) }

/// The reply for a decision set: availability filter, audit, rationale.
fn assemble(goal: Goal, p: &Profile, w: Weights, Decided { decisions, relations, scores, notes, constraints, seen, skipped, used, search, weighed }: Decided) -> Value {
    let mut values = Map::new();
    let mut why = Map::new();
    let mut structured = Vec::new();
    let slice = decisions.iter().find(|d| d.key == SLICE_KEY).map(|d| (d.value.as_u64(), d.why.clone()));
    for d in decisions.into_iter().filter(|d| d.key != SLICE_KEY) {
        let v = vstr(&d.value);
        let live = p.live(d.key);
        structured.push(json!({"key": d.key, "value": d.value, "source": d.source, "seen": d.seen,
                               // "restore": no workload of this goal needs it; it undoes what something else left behind.
                               "workloads": workload::keys(goal, d.key), "relation": match relations.get(d.key) {
                                   Some(r @ (Relation::Direct | Relation::Indirect)) => r.key(), _ => "restore" },
                               "seen_unknown": seen.get(d.key).is_some_and(|verdict| verdict.is_none()),
                               // null: not known what the machine booted with / has now.
                               "differs_from_boot": p.boot_default(d.key).map(|b| b != v), "differs_from_live": live.map(|l| l != v),
                               "alone": d.alone, "in_context": d.in_context, "n": d.n.map(round2), "risk": round2(d.risk),
                               // What an estimate rests on; null for the other sources.
                               "estimate": weighed.iter().find(|e| d.source == "researched" && e["key"] == d.key)}));
        values.insert(d.key.to_owned(), d.value);
        why.insert(d.key.to_owned(), Value::String(d.why));
    }
    let ctx = p.audit_ctx();
    let live: Map<String, Value> = p.current.iter().map(|(k, v)| (k.clone(), v.parse::<i64>().map(Value::from).unwrap_or_else(|_| json!(v)))).collect();
    let live_issues: Vec<Value> = audit(&live, &ctx).iter().map(Issue::to_json).collect();
    let (mut run, mut run_why) = run_block(goal, p);
    if let (Some((Some(us), sw)), Some(o)) = (slice, run.as_object_mut()) {
        o.insert("slice_us".into(), json!(us));
        run_why = Some(format!("{} {sw}", run_why.unwrap_or_default()));
    }
    if let Some(rw) = run_why { why.insert("run".into(), Value::String(rw)); }
    let by_hand = hand_advice(&used, &weighed, &skipped, &values);
    let summary = format!("Autotuned for {} on {}.", goal.label().to_lowercase(), p.summary());
    json!({
        "ok": true, "goal": goal.key(), "goal_label": goal.label(), "workloads": workload::goal_json(goal), "name": goal.preset_name(),
        "profile": p.to_json(), "profile_summary": p.summary(), "evidence_summary": p.evidence.summary(),
        "weights": w.to_json(), "weights_used": used.to_json(), "margins": p.margins.to_json(), "scores": scores, "notes": notes, "constraints": constraints, "live_issues": live_issues,
        "preset": {"values": values, "run": run, "summary": summary,
                   "autotune": {"goal": goal.key(), "kernel": format!("{}.{}", p.kernel.0, p.kernel.1),
                                // The weights the plan was decided with: its verification is judged by them.
                                // The credit is in them already; `weights_adapted` is what a new
                                // decision starts from (it adds its own credit).
                                "weights": used.to_json(), "weights_adapted": w.to_json(), "margins": p.margins.to_json(), "storage_write": p.io.to_json()}},
        "rationale": why, "decisions": structured, "seen": seen, "skipped": skipped, "joint_search": search,
        "advice": by_hand, "estimates": {"used": p.estimates, "rows": weighed},
    })
}

/// At most this many rows are proposed for trying by hand.
const HAND_ADVICE_MAX: usize = 12;
/// What an effect that shows too seldom for the plan has to be worth when it does: one small step on a weight of 1.
const HAND_ADVICE_MIN: f64 = 0.03;

/// The weighed estimates (`estimate_pass`) the plan does not hold and that may still be worth a try, the best first:
/// what is the user's to decide, what costs stability, and what helps only in some set-ups. After them the rules left out
/// because their gain for this goal cannot be told (`skipped`). `values`: the plan.
fn hand_advice(w: &Weights, weighed: &[Value], skipped: &[Value], values: &Map<String, Value>) -> Vec<Value> {
    let weights = [w.latency, w.throughput, w.power, w.footprint, w.stability, w.storage];
    weighed.iter().filter(|a| {
        let Some((t, e)) = a["key"].as_str().and_then(|k| Some((tune::find(k)?, crate::effects::of(k)?))) else { return false };
        !t.risky() && a["relation"] != "irrelevant" && !values.contains_key(t.key) && match a["verdict"].as_str() {
            Some("by_hand" | "stability" | "chosen") => true,
            Some("small") => e.advise && e.moves.iter().any(|m| a["to"] == m.to && m.utility(weights) >= HAND_ADVICE_MIN - 1e-9),
            _ => false,
        }
    }).cloned().chain(skipped.iter().filter(|s| s["code"] == "uncertain" && !weighed.iter().any(|a| a["key"] == s["key"])
        && s["key"].as_str().and_then(tune::find).is_some_and(|t| !t.risky())).map(|s| {
        // A rule whose gain for this goal nothing known can put a size to.
        json!({"key": s["key"], "to": vstr(&s["value"]), "dir": "to", "u": 0.0, "effects": {}, "relation": "uncertain", "workloads": s["workloads"],
               "by_hand": s["why"], "verdict": "by_hand"})
    })).take(HAND_ADVICE_MAX).collect()
}

/// tune::validate for Int/Bool rows; Choice rows are checked against the live
/// option list only outside tests (the list comes from sysfs).
fn validate_static(t: &tune::Tunable, v: &Value) -> Result<String, String> {
    if cfg!(test) && t.kind == tune::Kind::Choice {
        let s = vstr(v);
        return if s.is_empty() || s.len() > 64 { Err("bad choice".into()) } else { Ok(s) };
    }
    tune::validate(t, v)
}

#[cfg(test)]
mod tests {
    #[test]
    fn structured_progress_preserves_run_and_phase() {
        let event = super::progress_event(&serde_json::json!("run-123"), 2, "model").unwrap();
        assert_eq!(event["version"], 1);
        assert_eq!(event["run_id"], "run-123");
        assert_eq!(event["sequence"], 2);
        assert_eq!(event["phase"], "model");
        assert!(event.get("total").is_none());
        assert!(super::progress_event(&serde_json::json!("bad\nrun"), 1, "inputs").is_none());
        assert!(super::progress_event(&serde_json::json!("x".repeat(65)), 1, "inputs").is_none());
        assert!(super::progress_event(&serde_json::Value::Null, 1, "inputs").is_none());
    }

    use super::*;

    #[test]
    fn hand_advice_is_what_the_plan_leaves_to_the_user() {
        let list = |g: Goal, p: &Profile| autotune_with(g, p);
        let keys = |v: &Value| v["advice"].as_array().unwrap().iter().map(|a| a["key"].as_str().unwrap().to_owned()).collect::<Vec<_>>();
        for g in Goal::ALL {
            let out = list(g, &researched_legion());
            assert!(keys(&out).len() <= HAND_ADVICE_MAX);
            for k in keys(&out) {
                assert!(out["preset"]["values"].get(&k).is_none() && !tune::find(&k).unwrap().risky() && tune::home(&k).is_empty(), "{g:?}: {k}");
            }
        }
        assert_eq!(keys(&list(Goal::Desktop, &researched_legion()))[0], "bat.cache_ms");
        // Without estimates in the plan, what it would have chosen is proposed instead.
        let mut p = researched_legion();
        p.estimates = false;
        let with = chosen(&list(Goal::PowerSave, &researched_legion()));
        let without = keys(&list(Goal::PowerSave, &p));
        assert!(!with.is_empty() && with.iter().all(|c| without.contains(&c.0)), "{with:?} {without:?}");
        // The user's own value is not argued with.
        let mut p = researched_legion();
        p.researched.insert("bat.cache_ms".into(), "3000".into());
        assert!(!keys(&list(Goal::Desktop, &p)).contains(&"bat.cache_ms".to_owned()));
    }

    /// `legion` with every researched row present at its stock value.
    pub(super) fn researched_legion() -> Profile {
        let mut p = legion();
        p.researched = crate::effects_research::RESEARCH.iter().filter(|r| !crate::effects::MEASURED.contains(&r.key))
            .filter_map(|r| Some((r.key.to_owned(), crate::effects::of(r.key)?.stock?.to_owned()))).collect();
        p
    }
    fn chosen(out: &Value) -> Vec<(String, String)> {
        out["decisions"].as_array().unwrap().iter().filter(|d| d["source"] == "researched")
            .map(|d| (d["key"].as_str().unwrap().to_owned(), vstr(&d["value"]))).collect()
    }

    #[test]
    fn a_row_no_benchmark_sees_is_only_set_on_a_researched_estimate() {
        for goal in Goal::ALL {
            let bare = autotune_with(goal, &legion());
            assert!(bare["advice"].as_array().unwrap().iter().all(|a| a["relation"] == "uncertain"), "another machine's rows are unknown here");
            for k in bare["preset"]["values"].as_object().unwrap().keys() { assert!(!crate::effects::hand_only(k), "{goal:?}: {k}"); }
            let out = autotune_with(goal, &researched_legion());
            let picks = chosen(&out);
            // The best estimate for a desktop is about the drives, which it touches only on the side.
            assert!(!picks.is_empty() || goal == Goal::Desktop, "{goal:?}: nothing chosen");
            for d in out["decisions"].as_array().unwrap() {
                let key = d["key"].as_str().unwrap();
                assert_eq!(d["source"] == "researched", crate::effects::hand_only(key), "{goal:?}: {key}");
                if d["source"] != "researched" { assert!(d["estimate"].is_null()); continue; }
                let e = &d["estimate"];
                assert!(e["u"].as_f64().unwrap() >= MARGIN - 1e-3 && e["effects"]["stability"].as_i64().unwrap_or(0) >= 0, "{e}");
                assert!(e["source"].as_str().unwrap().starts_with("https://") && e["by_hand"].is_null(), "{e}");
                assert!(!tune::find(key).unwrap().risky(), "{key}");
                assert!(out["rationale"][key].as_str().unwrap().contains(e["source"].as_str().unwrap()));
            }
            // The rest of the plan does not change.
            let (mut a, mut b) = (bare["preset"]["values"].clone(), out["preset"]["values"].clone());
            for (k, _) in &picks { b.as_object_mut().unwrap().remove(k); }
            assert_eq!(a.as_object_mut().unwrap(), b.as_object_mut().unwrap(), "{goal:?}");
        }
    }

    #[test]
    fn an_estimate_leaves_the_users_values_and_moot_rows_alone() {
        let verdict = |goal: Goal, p: &Profile, k: &str| {
            let out = autotune_with(goal, p);
            let row = out["estimates"]["rows"].as_array().unwrap().iter().find(|e| e["key"] == k).cloned().unwrap_or(Value::Null);
            (row["verdict"].as_str().unwrap_or("").to_owned(), chosen(&out).into_iter().find(|c| c.0 == k).map(|c| c.1))
        };
        let key = "nvme.apst_primary_ms";
        let mut p = researched_legion();
        assert_eq!(verdict(Goal::PowerSave, &p, key), ("chosen".into(), Some("50".into())));
        // The plan's own value stays in the plan; another one is the user's.
        p.researched.insert(key.into(), "50".into());
        assert_eq!(verdict(Goal::PowerSave, &p, key), ("chosen".into(), Some("50".into())));
        p.researched.insert(key.into(), "300".into());
        assert_eq!(verdict(Goal::PowerSave, &p, key), ("yours".into(), None));
        // One row of a family is enough.
        let p = researched_legion();
        assert_eq!(chosen(&autotune_with(Goal::PowerSave, &p)).iter().filter(|c| c.0.starts_with("nvme.apst_")).count(), 1);
        // Without automatic sleep its timers do nothing.
        let mut off = researched_legion();
        off.defaults = Some(defaults::Defaults { values: [("pm.nvme_latency_us".to_owned(), "0".to_owned())].into(), ..Default::default() });
        off.current.insert("pm.nvme_latency_us".into(), "0".into());
        if autotune_with(Goal::PowerSave, &off)["preset"]["values"].get("pm.nvme_latency_us").map_or(true, |v| *v == 0) {
            assert_eq!(verdict(Goal::PowerSave, &off, key).1, None);
        }
        // Two rollbacks retire a row, a rule of the user's keeps it, and the switch leaves all of them out.
        let mut p = researched_legion();
        p.outcomes.insert(key.into(), defaults::Outcome { rollbacks: 2, applies: 2, ..Default::default() });
        assert_eq!(verdict(Goal::PowerSave, &p, key), ("retired".into(), None));
        let mut p = researched_legion();
        p.estimates = false;
        let out = autotune_with(Goal::PowerSave, &p);
        assert!(chosen(&out).is_empty() && out["estimates"]["used"] == false);
        assert_eq!(verdict(Goal::Desktop, &researched_legion(), "bat.cache_ms").1, None, "autotune reads the battery through it");
    }

    #[test]
    fn a_smaller_margin_lets_more_estimates_in() {
        let count = |m: f64| { let mut p = researched_legion(); p.margins = DecisionMargins { estimate: m, measured: JOINT_MARGIN }; chosen(&autotune_with(Goal::Gaming, &p)).len() };
        assert!(count(0.004) > count(MARGIN) && count(MARGIN) > count(0.1), "{} {} {}", count(0.004), count(MARGIN), count(0.1));
    }

    #[test]
    fn active_or_unknown_sched_ext_drops_fair_class_tuning() {
        assert!(LIVE_KEYS.contains(&"sched.ext"));
        let fair = |v: &Value| v["preset"]["values"].as_object().unwrap().keys().filter(|k| crate::scx::fair_key(k)).count();
        for goal in Goal::ALL {
            // Disabled: fair-class tuning stays possible (the live map has no sched.ext entry then).
            let disabled = autotune_with(goal, &legion());
            assert!(disabled["preset"]["values"].get("sched.ext").is_none(), "{goal:?}: SCX is never chosen automatically");
            // Active, recovery / unknown scheduler: no fair-class key, no SCX suggestion, and the plan passes the conflict check.
            for state in ["scx_lavd", "unknown"] {
                let mut p = legion();
                p.current.insert("sched.ext".into(), state.into());
                let v = autotune_with(goal, &p);
                let values = v["preset"]["values"].as_object().unwrap();
                assert_eq!(fair(&v), 0, "{goal:?}/{state}");
                assert!(values.get("sched.ext").is_none(), "{goal:?}/{state}");
                assert!(crate::scx::conflict(values, true).is_none(), "{goal:?}/{state}");
                assert!(v.to_string().contains("sched_ext active: fair-class scheduler tuning omitted."), "{goal:?}/{state}");
            }
        }
        assert!(fair(&autotune_with(Goal::Gaming, &legion())) > 0, "the fixture must have fair-class decisions to drop");
    }

    pub(super) fn legion() -> Profile {
        Profile {
            margins: DecisionMargins::default(),
            vendor: tune::Vendor::Amd, model: "AMD Ryzen 9 9955HX3D 16-Core Processor".into(), logical: 32, cores: 16, smt_active: true,
            ccds: vec![
                tune::Ccx { index: 0, cpus: (0..8).chain(16..24).collect(), l3_kib: 98304, max_khz: 5_200_000 },
                tune::Ccx { index: 1, cpus: (8..16).chain(24..32).collect(), l3_kib: 32768, max_khz: 5_450_000 },
            ],
            cache_ccd: Some(0), freq_ccd: Some(1), x3d_driver: true, hybrid: false,
            driver: "amd-pstate-epp".into(), epp: true, governors: vec!["performance".into(), "powersave".into()],
            idle_governors: vec!["menu".into(), "teo".into()],
            cstates: vec![CState { name: "POLL".into(), latency_us: 0 }, CState { name: "C1".into(), latency_us: 1 },
                          CState { name: "C2".into(), latency_us: 18 }, CState { name: "C3".into(), latency_us: 350 }],
            ram_kb: 32_166_484, swap: SwapKind::Zram, nvme: true, rotational: false, sata_hosts: false,
            battery: true, on_ac: Some(true), nvidia_dgpu: true, amd_igpu: true, intel_igpu: false, wifi: true, wireless_pm_locked: false, wifi_adapters: vec!["mt7925e 14c3:7925".into()],
            kernel: (7, 2), mglru_ttl_step_ms: 1, numa_nodes: 1, scx: vec!["lavd".into()], project_c: false, dynamic_epp: true, uncore: None,
            clocksources: vec!["tsc".into(), "hpet".into(), "acpi_pm".into()],
            evidence: Evidence::default(),
            io: iorate::IoRate { bps: 1500 * MIB, source: iorate::Source::Probe, device: "nvme0n1".into(), class: iorate::DevClass::Nvme },
            cmdline: "root=/dev/nvme0n1p2 nowatchdog pcie_aspm=force usbcore.autosuspend=-1 processor.max_cstate=9".into(),
            defaults: None, outcomes: BTreeMap::new(), calibration: None, field_risk: BTreeMap::new(), seen_prev: BTreeMap::new(), target_profile: None, live_profile: None,
            unusable: BTreeMap::new(), refused: RefCell::default(), host: false, estimates: true, researched: BTreeMap::new(), past: BTreeMap::new(),
            current: BTreeMap::from([
                ("vm.min_free_kbytes".into(), "67584".into()), ("cpu.ccd_park".into(), "none".into()),
                ("thp.enabled".into(), "always".into()), ("thp.khp_max_ptes_none".into(), "409".into()),
                ("thp.mthp_64k".into(), "inherit".into()), ("thp.mthp_16k".into(), "never".into()),
            ]),
        }
    }
    fn get<'a>(d: &'a [Decision], k: &str) -> Option<&'a Value> { d.iter().find(|x| x.key == k).map(|x| &x.value) }
    fn int(d: &[Decision], k: &str) -> i64 { get(d, k).and_then(Value::as_i64).unwrap_or_else(|| panic!("{k} missing")) }
    fn ctx(p: &Profile) -> AuditCtx { AuditCtx { ram_kb: p.ram_kb, cmdline: p.cmdline.clone(), numa_nodes: 1 } }

    #[test]
    fn dirty_limits_are_sane_for_every_ram_size_and_goal() {
        for gb in [8u64, 16, 32, 64, 128] {
            for g in Goal::ALL {
                for bps in [60 * MIB, 120 * MIB, 500 * MIB, 3000 * MIB] {
                    let mut p = legion();
                    p.ram_kb = gb << 20;
                    p.io.bps = bps;
                    let d = decide(g, &p);
                    let (bg, full) = (int(&d, "vm.dirty_background_bytes"), int(&d, "vm.dirty_bytes"));
                    assert!(full > bg, "{gb} GB {g:?}: {bg} !< {full}");
                    assert!(bg >= 8 << 20 && full >= 32 << 20, "{gb} GB {g:?} floors");
                    assert!(full as u64 <= ((gb << 30) / 50).clamp(32 << 20, 1 << 30), "{gb} GB {g:?}: {full} over 2% of RAM / 1 GiB");
                    assert!(full.abs() < JSON_SAFE_INT);
                    for x in [bg, full] {
                        assert!(tune::validate(tune::find("vm.dirty_bytes").unwrap(), &json!(x)).is_ok());
                    }
                }
            }
        }
    }

    #[test]
    fn never_reproduces_the_wrapped_scene_values() {
        let p = legion();
        for g in Goal::ALL {
            let v = autotune_with(g, &p);
            let vals = &v["preset"]["values"];
            for k in ["vm.dirty_bytes", "vm.dirty_background_bytes"] {
                let x = vals[k].as_i64().unwrap();
                assert!(x != 8192 && x != 290_489_958 && x >= 8 << 20, "{g:?} {k} = {x}");
                // Survives a double (Qt JSON) round trip exactly.
                assert_eq!(x as f64 as i64, x);
            }
            // Every emitted int is exact through JSON.
            for (_, x) in vals.as_object().unwrap() { if let Some(n) = x.as_i64() { assert!(n.abs() <= JSON_SAFE_INT); } }
        }
    }

    #[test]
    fn dirty_follows_device_speed() {
        let mut p = legion();
        p.io = iorate::IoRate::class_default(iorate::DevClass::Hdd, "sda");
        let slow = decide(Goal::Desktop, &p);
        p.io = iorate::IoRate { bps: 2000 * MIB, source: iorate::Source::Probe, device: "nvme0n1".into(), class: iorate::DevClass::Nvme };
        let fast = decide(Goal::Desktop, &p);
        let (s, f) = (int(&slow, "vm.dirty_bytes"), int(&fast, "vm.dirty_bytes"));
        assert!(s < f, "HDD {s} vs NVMe {f}");
        assert!(s <= 128 << 20, "HDD dirty limit {s} should be about one second of 100 MiB/s");
        assert!(f >= 512 << 20);
    }

    #[test]
    fn thp_is_modest_and_kernel_consistent() {
        let p = legion();
        for g in Goal::ALL {
            let d = decide(g, &p);
            // Nobody gets THP=always or aggressive khugepaged by default.
            assert_eq!(get(&d, "thp.enabled"), Some(&json!("madvise")), "{g:?}");
            assert!(int(&d, "thp.khp_pages_to_scan") <= 8192 || get(&d, "thp.khp_pages_to_scan").is_none());
            // Live 409 with live mTHP on: resolved to a value the kernel accepts.
            let ptes = get(&d, "thp.khp_max_ptes_none").and_then(Value::as_i64).unwrap_or(409);
            let mthp_on = MTHP.iter().any(|(k, _)| get(&d, k).map(vstr).or_else(|| p.cur(k).map(str::to_owned)).is_some_and(|v| v != "never"));
            assert!(!mthp_on || ptes == 0 || ptes == 511, "{g:?}: mTHP on with max_ptes_none {ptes}");
        }
        // The combination search itself never offers an invalid pair.
        let mut p2 = legion();
        p2.current.clear();
        let w = Weights { throughput: 3.0, footprint: 0.0, ..Weights::for_goal(Goal::Throughput) };
        let (d, _, _) = decide_weighted(Goal::Throughput, &p2, w);
        assert_eq!(get(&d, "thp.enabled"), Some(&json!("always")), "weights must be able to buy THP=always");
        let ptes = get(&d, "thp.khp_max_ptes_none").and_then(Value::as_i64).unwrap_or(511);
        let on = MTHP.iter().any(|(k, _)| get(&d, k).is_some_and(|v| v != "never"));
        assert!(!on || ptes == 0 || ptes == 511);
    }

    #[test]
    fn boot_param_thp_is_respected() {
        let mut p = legion();
        p.cmdline.push_str(" transparent_hugepage=always");
        assert!(get(&decide(Goal::PowerSave, &p), "thp.enabled").is_none());
    }

    #[test]
    fn watermarks_need_evidence_and_stay_bounded() {
        let p = legion();
        for g in Goal::ALL {
            let d = decide(g, &p);
            assert!(get(&d, "vm.watermark_scale_factor").is_none(), "{g:?} raised watermarks without evidence");
            assert!(get(&d, "vm.min_free_kbytes").is_none(), "{g:?} touched min_free_kbytes");
            assert!(get(&d, "vm.watermark_boost_factor").map_or(true, |v| v.as_i64().unwrap() <= 15_000));
        }
        for gb in [8u64, 16, 32, 64, 128] {
            let mut p = legion();
            p.ram_kb = gb << 20;
            p.evidence = Evidence { uptime_s: 86_400, pgscan_direct: 400_000, pgscan_kswapd: 1_000_000, allocstall: 5_000, ..Default::default() };
            let d = decide(Goal::Gaming, &p);
            let f = int(&d, "vm.watermark_scale_factor");
            assert!(f > 10 && f <= 300, "{gb} GB: {f}");
            let headroom = (gb << 30) as f64 * f as f64 / 10_000.0;
            assert!(headroom <= ((gb << 30) / 50).min(1 << 30) as f64 * 1.01, "{gb} GB: {headroom}");
        }
    }

    #[test]
    fn oversized_reserve_is_repaired() {
        let mut p = legion();
        p.current.insert("vm.min_free_kbytes".into(), "4194304".into());
        p.current.insert("vm.watermark_scale_factor".into(), "3000".into());
        let d = decide(Goal::Throughput, &p);
        assert!(int(&d, "vm.min_free_kbytes") <= 131_072);
        assert_eq!(int(&d, "vm.watermark_scale_factor"), 10);
    }

    #[test]
    fn device_pm_respects_boot_params_and_risk() {
        let p = legion();
        for g in Goal::ALL {
            let d = decide(g, &p);
            assert!(get(&d, "usb.autosuspend").is_none(), "{g:?}: usbcore.autosuspend is on the cmdline");
            assert!(get(&d, "pm.usb_runtime") != Some(&json!("auto")), "{g:?}: USB runtime PM is a stability bet");
            assert!(get(&d, "pci.aspm_links").is_none(), "{g:?}");
            assert!(get(&d, "pci.aspm") != Some(&json!("powersave")), "{g:?}: pcie_aspm=force makes powersave risky");
            assert!(get(&d, "kernel.watchdog").is_none(), "{g:?}");
        }
        assert_eq!(get(&decide(Goal::PowerSave, &p), "pm.pci_runtime"), Some(&json!("auto")));
        assert_eq!(get(&decide(Goal::Desktop, &p), "pm.pci_runtime"), Some(&json!("auto")));
        assert!(get(&decide(Goal::Gaming, &p), "pm.pci_runtime").is_none());
        let mut q = legion();
        q.cmdline = "root=/dev/nvme0n1p2".into();
        assert_eq!(get(&decide(Goal::Desktop, &q), "pci.aspm"), Some(&json!("powersave")));
    }

    #[test]
    fn audit_refuses_allocations_that_starve_the_machine() {
        let c = AuditCtx { ram_kb: 16 << 20, cmdline: String::new(), numa_nodes: 1 };
        let rejected = |v: Value| audit(v.as_object().unwrap(), &c).iter().any(|i| i.reject);
        assert!(rejected(json!({"vm.nr_hugepages": 65_536})));
        assert!(rejected(json!({"vm.nr_hugepages": 3000, "vm.nr_hugepages_1g": 4})));
        assert!(!rejected(json!({"vm.nr_hugepages": 512})));
        assert!(rejected(json!({"vm.overcommit_memory": "2", "vm.overcommit_ratio": 10})));
        assert!(!rejected(json!({"vm.overcommit_memory": "2", "vm.overcommit_ratio": 80})));
        assert!(rejected(json!({"vm.vfs_cache_pressure": 10, "vm.vfs_cache_pressure_denom": 100_000})));
        assert!(!rejected(json!({"vm.vfs_cache_pressure": 100, "vm.vfs_cache_pressure_denom": 100})));
    }

    #[test]
    fn audit_catches_the_broken_scenes() {
        let p = legion();
        let c = ctx(&p);
        let power: Map<String, Value> = serde_json::from_value(json!({"vm.dirty_bytes": 8192, "vm.dirty_background_bytes": 8192})).unwrap();
        let thr: Map<String, Value> = serde_json::from_value(json!({"vm.dirty_bytes": 290_489_958, "vm.dirty_background_bytes": 8192,
            "thp.khp_max_ptes_none": 409, "thp.mthp_64k": "inherit", "thp.khp_pages_to_scan": 16384})).unwrap();
        let a = audit(&power, &c);
        assert!(a.iter().any(|i| i.key == "vm.dirty_bytes" && i.reject));
        assert!(a.iter().any(|i| i.key == "vm.dirty_background_bytes" && i.reject));
        let b = audit(&thr, &c);
        assert!(b.iter().any(|i| i.key == "vm.dirty_background_bytes" && i.reject));
        assert!(b.iter().any(|i| i.key == "thp.khp_max_ptes_none" && i.fix == Some(json!(0))));
        assert!(b.iter().any(|i| i.key == "thp.khp_pages_to_scan"));
        // A scene file: nested objects are found and repaired.
        let mut scene = json!({"name": "Daily", "optimizations": {"values": power}});
        assert!(audit_tree(&scene, &c).len() >= 2);
        let log = repair_tree(&mut scene, &c, &p);
        assert!(!log.is_empty());
        assert!(audit_tree(&scene, &c).iter().all(|(_, i)| !i.reject));
        let v = &scene["optimizations"]["values"];
        assert!(v["vm.dirty_bytes"].as_i64().unwrap() > v["vm.dirty_background_bytes"].as_i64().unwrap());
        // Autotune output passes its own audit on every RAM size.
        for gb in [8u64, 16, 32, 64, 128] {
            let mut q = legion();
            q.ram_kb = gb << 20;
            for g in Goal::ALL {
                let out = autotune_with(g, &q);
                let vals: Map<String, Value> = out["preset"]["values"].as_object().unwrap().clone();
                assert!(audit(&vals, &ctx(&q)).iter().all(|i| !i.reject), "{gb} GB {g:?}");
                assert!(out["skipped"].as_array().unwrap().iter().all(|s| !s["why"].as_str().unwrap().starts_with("safety")));
            }
        }
    }


    pub(super) fn with_defaults(mut p: Profile, kv: &[(&str, &str)]) -> Profile {
        p.defaults = Some(defaults::Defaults { values: kv.iter().map(|(k, v)| (k.to_string(), v.to_string())).collect(), clean: true, kernel: "7.2.8".into(), ..Default::default() });
        p
    }

    #[test]
    fn anchored_thp_keeps_boot_mode_but_bounds_fill_in() {
        let mut p = with_defaults(legion(), &[("thp.enabled", "always"), ("thp.khp_max_ptes_none", "511"),
            ("thp.khp_pages_to_scan", "4096"), ("thp.khp_scan_sleep_ms", "10000"), ("thp.mthp_16k", "never"),
            ("thp.mthp_32k", "never"), ("thp.mthp_64k", "never")]);
        p.current.clear();
        p.current.insert("thp.enabled".into(), "always".into());
        let g = decide(Goal::Gaming, &p);
        assert!(get(&g, "thp.enabled").is_none(), "gaming stays on the boot THP mode");
        assert_eq!(get(&g, "thp.khp_max_ptes_none"), Some(&json!(0)), "but khugepaged stops filling in");
        assert_eq!(get(&decide(Goal::Desktop, &p), "thp.enabled"), Some(&json!("madvise")), "footprint weight moves desktop");
    }

    #[test]
    fn trust_region_and_return_to_boot_default() {
        let mut p = with_defaults(legion(), &[("vm.watermark_scale_factor", "10"), ("vm.vfs_cache_pressure", "100")]);
        p.ram_kb = 32 << 20;
        p.evidence = Evidence { uptime_s: 86_400, pgscan_direct: 30_000, pgscan_kswapd: 1_000_000, allocstall: 1_000, ..Default::default() };
        // Weak evidence: 128 MiB (factor ~39) is > 2x from the boot 10 -> outside the trust region.
        let (d, sc, _) = decide_weighted(Goal::Gaming, &p, Weights::for_goal(Goal::Gaming));
        assert!(get(&d, "vm.watermark_scale_factor").map_or(true, |v| v == &json!(10)), "{:?}", sc.get("vm.watermark_scale_factor"));
        p.evidence = Evidence { uptime_s: 86_400, pgscan_direct: 400_000, pgscan_kswapd: 1_000_000, allocstall: 5_000, ..Default::default() };
        assert!(int(&decide(Goal::Gaming, &p), "vm.watermark_scale_factor") > 10);
        // A drifted live value goes back to the boot default when nothing beats it.
        p.evidence = Evidence::default();
        p.current.insert("vm.vfs_cache_pressure".into(), "50".into());
        assert_eq!(get(&decide(Goal::Throughput, &p), "vm.vfs_cache_pressure"), Some(&json!(100)));
    }

    #[test]
    fn off_is_a_mode_not_a_dose_for_the_trust_region() {
        assert_eq!(anchor_dist("0", "15000"), None);
        assert!((anchor_dist("7500", "15000").unwrap() - 1.0).abs() < 1e-3);
        // Boot snapshot with boosted reclaim on, heavy file refaults: "off" must stay reachable
        // (as a dose it was 14 doublings away and silently dropped by the 2x region).
        let mut p = with_defaults(legion(), &[("vm.watermark_boost_factor", "15000")]);
        p.evidence = Evidence { uptime_s: 86_400, workingset_refault_file: 86_400 * 4000, ..Default::default() };
        let (d, sc, _) = decide_weighted(Goal::Gaming, &p, Weights::for_goal(Goal::Gaming));
        assert_eq!(get(&d, "vm.watermark_boost_factor"), Some(&json!(0)), "{:?}", sc.get("vm.watermark_boost_factor"));
    }

    #[test]
    fn storage_weight_scales_calibrated_io_knobs() {
        let mut p = legion();
        let mut cal = calib::Calibration::default();
        let mut rng = model::Rng::new(4);
        let rows: Vec<calib::Row> = (0..48).map(|i| {
            let cfg: model::Cfg = if i % 3 == 0 { vec![] } else { vec![("blk.nomerges".into(), "2".into())] };
            let on = !cfg.is_empty();
            let n = ((rng.unit() + rng.unit()) - 1.0) * 0.01;
            calib::Row { phase: calib::Phase::Io, sess: 2, pos: i as f64 / 48.0, t: i, kernel: String::new(), cfg,
                         y: [n, if on { 0.12 } else { 0.0 } + n, n, n], w: 1.0, bv: calib::BENCH_VERSION, ..Default::default() }
        }).collect();
        cal.put_session(calib::Phase::Io, 2, rows);
        cal.refs.insert("blk.nomerges".into(), "0".into());
        p.calibration = Some(cal);
        p.current.insert("blk.nomerges".into(), "0".into());
        let w = Weights::for_goal(Goal::Throughput);
        assert_eq!(get(&decide_weighted(Goal::Throughput, &p, w).0, "blk.nomerges"), Some(&json!(2)), "measured +12 % I/O throughput");
        let off = Weights { storage: 0.0, ..w };
        assert!(get(&decide_weighted(Goal::Throughput, &p, off).0, "blk.nomerges").is_none(), "storage weight 0: the I/O gain counts for nothing");
        assert_eq!(Weights::for_goal(Goal::Gaming).with_overrides(&json!({"storage": 2.5})).storage, 2.5);
    }

    #[test]
    fn suspend_mode_leans_to_s2idle() {
        let deep_boot = |cmdline: &str| {
            let mut p = with_defaults(legion(), &[("pm.mem_sleep", "deep")]);
            p.cmdline = cmdline.into();
            p.current.insert("pm.mem_sleep".into(), "deep".into());
            p
        };
        let p = deep_boot("root=/dev/nvme0n1p2");
        let (d, sc, _) = decide_weighted(Goal::Desktop, &p, Weights::for_goal(Goal::Desktop));
        assert_eq!(get(&d, "pm.mem_sleep"), Some(&json!("s2idle")), "{:?}", sc.get("pm.mem_sleep"));
        // Neither a game nor a build notices how the computer sleeps, however well the change scores.
        for g in [Goal::Gaming, Goal::Throughput] { assert!(get(&decide(g, &p), "pm.mem_sleep").is_none(), "{g:?}"); }
        // Power saving keeps a deep boot default (lowest drain is its goal)...
        assert!(get(&decide(Goal::PowerSave, &p), "pm.mem_sleep").map_or(true, |v| v == "deep"));
        // ...unless pcie_aspm=force makes the S3 resume path riskier still.
        assert_eq!(get(&decide(Goal::PowerSave, &deep_boot("pcie_aspm=force")), "pm.mem_sleep"), Some(&json!("s2idle")));
        // From an s2idle boot default no goal moves to deep with its default weights.
        let mut q = with_defaults(legion(), &[("pm.mem_sleep", "s2idle")]);
        q.cmdline = "root=/dev/nvme0n1p2".into();
        q.current.insert("pm.mem_sleep".into(), "s2idle".into());
        for g in Goal::ALL {
            let (d, sc, _) = decide_weighted(g, &q, Weights::for_goal(g));
            assert!(get(&d, "pm.mem_sleep").map_or(true, |v| v == "s2idle"), "{g:?}: {:?}", sc.get("pm.mem_sleep"));
        }
        // A user who weighs power far above the default still can get deep.
        let w = Weights { power: 2.5, ..Weights::for_goal(Goal::PowerSave) };
        assert_eq!(get(&decide_weighted(Goal::PowerSave, &q, w).0, "pm.mem_sleep"), Some(&json!("deep")));
    }

    #[test]
    fn poll_only_c_state_needs_an_overwhelming_gain() {
        // legion(): POLL, C1, C2, C3. "0" = only POLL left (no idle state at all), "2" = C3 disabled.
        let p = legion();
        assert!(unseen_cost(&p, "cpu.cstate_max", "0") <= -1.0);
        assert!(unseen_cost(&p, "cpu.cstate_max", "2") > -0.2 && unseen_cost(&p, "cpu.cstate_max", "2") < 0.0);
        assert!(unseen_cost(&p, "cpu.cstate_max", "1") < unseen_cost(&p, "cpu.cstate_max", "2"), "more states cut, more cost");
        assert_eq!(unseen_cost(&p, "cpu.cstate_max", "all"), 0.0);
        assert_eq!(unseen_cost(&p, "cpu.wake_latency_us", "0"), 0.0);
        assert_eq!(unseen_cost(&p, "cpu.wake_latency_us", "20"), 0.0, "C1 and C2 still wake within 20 µs");
        let mut q = legion();
        q.cstates[1].latency_us = 2;
        assert!(unseen_cost(&q, "cpu.wake_latency_us", "1") <= -1.0, "below C1's exit latency only POLL is left");

        // A calibration in which POLL measured a large latency gain and the C3 cap a smaller one.
        let mut p = legion();
        p.current.insert("cpu.cstate_max".into(), "all".into());
        let mut cal = calib::Calibration::default();
        let mut rng = model::Rng::new(9);
        let rows: Vec<calib::Row> = (0..90).map(|i| {
            let v = ["", "0", "2"][i % 3];
            let cfg: model::Cfg = if v.is_empty() { vec![] } else { vec![("cpu.cstate_max".into(), v.into())] };
            let lat = match v { "0" => 0.45, "2" => 0.30, _ => 0.0 };
            let n = |rng: &mut model::Rng| ((rng.unit() + rng.unit()) - 1.0) * 0.01;
            calib::Row { phase: calib::Phase::Idle, sess: 1, pos: i as f64 / 90.0, t: i as u64, kernel: String::new(), cfg,
                         y: [lat + n(&mut rng), n(&mut rng), n(&mut rng), f64::NAN], w: 1.0, bv: calib::BENCH_VERSION, ..Default::default() }
        }).collect();
        cal.put_session(calib::Phase::Idle, 1, rows);
        cal.refs.insert("cpu.cstate_max".into(), "all".into());
        p.calibration = Some(cal);
        for g in Goal::ALL {
            let (d, _, _) = decide_weighted(g, &p, Weights::for_goal(g));
            assert_ne!(get(&d, "cpu.cstate_max").map(vstr).as_deref(), Some("0"), "{g:?}: POLL only: {d:?}");
        }
        // The shallower cap's measured gain is large enough for gaming to buy it.
        let (d, _, _) = decide_weighted(Goal::Gaming, &p, Weights::for_goal(Goal::Gaming));
        assert_eq!(get(&d, "cpu.cstate_max").map(vstr).as_deref(), Some("2"), "{d:?}");
    }

    #[test]
    fn poll_only_cap_detection() {
        let names = ["POLL", "C1", "C2", "C3"];
        assert!(tune::poll_only_cstate(&names, "0"));
        assert!(!tune::poll_only_cstate(&names, "1") && !tune::poll_only_cstate(&names, "all"));
        assert!(!tune::poll_only_cstate(&["C1", "C2"], "0"), "no POLL state: index 0 is a real C-state");
    }

    #[test]
    fn rollbacks_retire_a_key() {
        let mut p = with_defaults(legion(), &[("pm.pci_runtime", "on")]);
        p.current.insert("pm.pci_runtime".into(), "on".into());
        assert_eq!(get(&decide(Goal::Desktop, &p), "pm.pci_runtime"), Some(&json!("auto")));
        p.outcomes.insert("pm.pci_runtime".into(), defaults::Outcome { applies: 3, rollbacks: 1, ..Default::default() });
        let one = decide(Goal::Desktop, &p);
        assert!(get(&one, "pm.pci_runtime").is_none(), "one rollback in four applies already costs more than the gain");
        p.outcomes.insert("pm.pci_runtime".into(), defaults::Outcome { applies: 50, rollbacks: 2, ..Default::default() });
        assert!(get(&decide(Goal::PowerSave, &p), "pm.pci_runtime").is_none(), "two rollbacks retire it");
        let mut q = p.clone();
        q.current.insert("pm.pci_runtime".into(), "auto".into());
        let back = decide(Goal::PowerSave, &q).into_iter().find(|d| d.key == "pm.pci_runtime").unwrap();
        assert_eq!((back.value, back.source), (json!("on"), "retired"), "a retired key goes back to its boot default, and says why");
        let d = defaults::parse_defaults(&json!({"clean": true, "kernel": "7.2", "values": {"vm.swappiness": "60"}})).unwrap();
        assert_eq!(d.values["vm.swappiness"], "60");
        let o = defaults::parse_outcomes(&json!({"vm.dirty_bytes": {"applies": 4, "rollbacks": 1}}));
        assert_eq!(o["vm.dirty_bytes"], defaults::Outcome { applies: 4, rollbacks: 1, ..Default::default() });
    }


    pub(super) fn meas(lat: f64, thr: f64, mem: Option<f64>) -> calib::Measured { calib::Measured { lat: Some(lat), thr: Some(thr), pwr: None, mem, n: 1.0, ns: [1.0; 4] } }
    /// n runs of the same result, idle or load.
    pub(super) fn sig(c: &mut calib::Calibration, key: &str, r: &str, v: &str, load: bool, m: calib::Measured, runs: usize) {
        for _ in 0..runs { c.add(key, r, v, if load { calib::Phase::Load } else { calib::Phase::Idle }, Some(m), ( false, 0, "")); }
    }

    #[test]
    fn measured_slice_goes_to_the_launch_block() {
        let mut p = legion();
        assert!(autotune_with(Goal::Gaming, &p)["preset"]["run"]["slice_us"].is_null(), "no measurement: no slice request");
        let mut cal = calib::Calibration::default();
        sig(&mut cal, SLICE_KEY, "0", "1000", false, meas(-0.05, -0.01, None), 6);
        sig(&mut cal, SLICE_KEY, "0", "2000", false, meas(0.20, 0.0, None), 6);
        sig(&mut cal, SLICE_KEY, "0", "3000", false, meas(0.05, 0.0, None), 6);
        p.calibration = Some(cal);
        let v = autotune_with(Goal::Gaming, &p);
        assert_eq!(v["preset"]["run"]["slice_us"], json!(2000), "{}", v["scores"][SLICE_KEY]);
        assert!(v["preset"]["values"].get(SLICE_KEY).is_none(), "a launch-block setting, never a table value");
        assert!(autotune_with(Goal::Desktop, &p)["preset"]["run"]["slice_us"].is_null());
        assert_eq!(calib::phases_for(SLICE_KEY, "Scheduler").len(), 2);
        assert_eq!(calib::override_values(SLICE_KEY, "0", 0).unwrap(), vec!["1000", "2000", "3000"]);
    }
    #[test]
    fn measured_epp_replaces_the_rule_only_with_a_clear_gain() {
        let epp = |p: &Profile, g: Goal| {
            let d = decide(g, p);
            EPP_DIES.map(|k| d.iter().find(|x| x.key == k).map(|x| (vstr(&x.value), x.source)))
        };
        let with = |gain: f64| {
            let mut p = legion();
            let mut cal = calib::Calibration::default();
            sig(&mut cal, EPP_DIES_KEY, "balance_performance", "performance", false, meas(0.0, 0.0, None), 6);
            sig(&mut cal, EPP_DIES_KEY, "balance_performance", "64", false, meas(gain, gain, None), 6);
            p.calibration = Some(cal);
            p
        };
        let rule = |v: &str| Some((v.to_owned(), "structural"));
        assert_eq!(epp(&legion(), Goal::Gaming), [rule("performance"), rule("balance_power")]);
        assert_eq!(epp(&with(0.3), Goal::Gaming), [Some(("64".into(), "measured")), rule("balance_power")]);
        assert_eq!(epp(&with(0.01), Goal::Gaming), [rule("performance"), rule("balance_power")]);
        // Without a die role the dose holds for both; a rule's value that was never measured stands.
        assert_eq!(epp(&with(0.3), Goal::Throughput), [Some(("64".into(), "measured")), Some(("64".into(), "measured"))]);
        assert_eq!(epp(&with(0.3), Goal::PowerSave), [rule("power"), rule("power")]);
    }

    #[test]
    fn one_epp_for_both_dies_is_a_model_value() {
        let at = |a: &'static str, b: &'static str| model_value(EPP_DIES_KEY, &move |k| Some(if k == EPP_DIES[0] { a } else { b }.to_owned()), 0, 0);
        assert_eq!(at("64", "64").as_deref(), Some("64"));
        assert_eq!(at("performance", "balance_power"), None);
        assert_eq!(model_value(EPP_DIES_KEY, &|_| None, 0, 0), None);
        assert_eq!(group_rows(EPP_DIES_KEY), EPP_DIES);
    }

    #[test]
    fn workqueue_scope_goes_back_to_the_kernels_own_default() {
        let scope = |kernel, live: &str| {
            let mut p = legion();
            p.kernel = kernel;
            p.current.insert("wq.affinity_scope".into(), live.into());
            Goal::ALL.map(|g| get(&decide(g, &p), "wq.affinity_scope").map(vstr))
        };
        let all = |v: Option<&str>| [(); Goal::ALL.len()].map(|_| v.map(str::to_owned));
        assert_eq!(scope((7, 1), "cache_shard"), all(None));
        assert_eq!(scope((7, 1), "system"), all(Some("cache_shard")));
        assert_eq!(scope((7, 0), "system"), all(Some("cache")));
        assert_eq!(scope((7, 0), "cache"), all(None));
    }

    #[test]
    fn next_buddy_needs_a_measurement() {
        for g in Goal::ALL { assert!(get(&decide(g, &legion()), "sched.feat_next_buddy").is_none(), "{g:?}"); }
    }

    #[test]
    fn wifi_adapter_sleep_follows_the_goal() {
        let sleep = |p: &Profile, g: Goal| ["net.mt76_runtime_pm", "net.mt76_deep_sleep"].map(|k| get(&decide(g, p), k).map(vstr));
        let p = legion();
        assert_eq!(sleep(&p, Goal::Gaming), [Some("0".to_owned()), Some("0".to_owned())]);
        assert_eq!(sleep(&p, Goal::PowerSave), [Some("1".to_owned()), Some("1".to_owned())]);
        assert_eq!(sleep(&p, Goal::Desktop), [None, None]);
        assert_eq!(sleep(&p, Goal::Throughput), [None, None]);
        let mut wired = legion();
        wired.wifi = false;
        for g in Goal::ALL { assert_eq!(sleep(&wired, g), [None, None], "{g:?}"); }
        let mut locked = legion();
        locked.wireless_pm_locked = true;
        for g in Goal::ALL {
            assert_eq!(sleep(&locked, g), [None, None], "{g:?}");
            assert!(get(&decide(g, &locked), "net.wifi_power_save").is_none(), "{g:?}");
        }
    }

    #[test]
    fn f2fs_writes_less_often_only_to_save_power() {
        for g in Goal::ALL {
            let d = decide(g, &legion());
            let want = (g == Goal::PowerSave).then(|| (json!(120), json!(15_000)));
            assert_eq!(get(&d, "fs.f2fs_cp_interval_s").cloned().zip(get(&d, "fs.f2fs_wb_interval_ms").cloned()), want, "{g:?}");
        }
    }

    #[test]
    fn expedited_rcu_is_repaired_unless_the_command_line_asks_for_it() {
        for g in Goal::ALL {
            let mut p = legion();
            assert!(get(&decide(g, &p), "kernel.rcu_expedited").is_none(), "{g:?}");
            p.current.insert("kernel.rcu_expedited".into(), "1".into());
            assert_eq!(get(&decide(g, &p), "kernel.rcu_expedited"), Some(&json!("0")), "{g:?}");
            p.cmdline.push_str(" rcupdate.rcu_expedited=1");
            let (d, _, notes) = decide_weighted(g, &p, Weights::for_goal(g));
            assert!(get(&d, "kernel.rcu_expedited").is_none(), "{g:?}");
            assert!(notes.iter().any(|n| n.contains("rcupdate.rcu_expedited")), "{g:?}: {notes:?}");
        }
    }

    #[test]
    fn calibration_replaces_estimates() {
        let mut p = legion();
        p.current.clear();
        let mut cal = calib::Calibration::default();
        sig(&mut cal, "thp", "madvise", "always", false, meas(0.0, 0.01, Some(-0.6)), 5);
        sig(&mut cal, "thp", "madvise", "madvise+mthp", false, meas(0.0, 0.0, Some(0.0)), 5);
        sig(&mut cal, "thp", "madvise", "always+mthp", false, meas(0.0, 0.01, Some(-0.7)), 5);
        sig(&mut cal, "blk.read_ahead_kb", "128", "1024", false, meas(0.0, 0.30, None), 5);
        sig(&mut cal, "vm.dirty", "1", "0.5", false, meas(0.40, 0.0, None), 5);
        p.current.insert("blk.read_ahead_kb".into(), "128".into());
        p.io.bps = 400 * MIB; // windows 0.5 and 1 are different limits here (on a fast disk both clamp to the same)
        p.calibration = Some(cal);
        let w = Weights { throughput: 3.0, footprint: 0.0, ..Weights::for_goal(Goal::Throughput) };
        let (d, _, _) = decide_weighted(Goal::Throughput, &p, w);
        let u_of = |sc: &Map<String, Value>| sc["thp"].as_array().unwrap().iter()
            .find(|x| x["value"] == json!("always/511/Default")).unwrap()["u"].as_f64().unwrap();
        let (_, measured, _) = decide_weighted(Goal::Throughput, &p, w);
        let mut q = p.clone();
        q.calibration = None;
        let (_, modelled, _) = decide_weighted(Goal::Throughput, &q, w);
        // Five runs against an estimate worth one: a sixth of the estimate is left, next to the measured 1 %.
        assert!(u_of(&measured) < 0.15 && u_of(&modelled) > 0.3, "measured: THP=always buys ~nothing here ({} / {})", u_of(&measured), u_of(&modelled));
        assert_eq!(get(&d, "blk.read_ahead_kb"), Some(&json!(1024)));
        let de = decide(Goal::Desktop, &p);
        assert_eq!(int(&de, "vm.dirty_bytes") as u64, dirty_pair(p.io.bps, p.ram_kb * 1024, 0.5).1);
        assert!(de.iter().find(|x| x.key == "vm.dirty_bytes").unwrap().why.contains("measured"));
    }

    /// Two rows the joint model groups, with a known effect: `thp` and `vm.dirty` (one phase each).
    fn grouped_signature(boot: &[(&str, &str)]) -> Profile {
        let mut p = with_defaults(legion(), boot);
        p.current.clear();
        p.io.bps = 400 * MIB;
        let mut cal = calib::Calibration::default();
        for (phase, key, reference, value, gain) in [(calib::Phase::Load, "thp", "madvise", "always", 0.12), (calib::Phase::Io, "vm.dirty", "1", "0.5", 0.10)] {
            let facs = [model::Factor { key: key.into(), reference: reference.into(), values: vec![value.into()] }];
            let mut rng = model::Rng::new(4);
            let rows: Vec<calib::Row> = (0..40).map(|i| {
                let on = i % 2 == 1;
                calib::Row { phase, sess: 1, pos: i as f64 / 40.0, t: 0, kernel: String::new(), cfg: if on { vec![(key.into(), value.into())] } else { Vec::new() },
                             y: [if on { gain } else { 0.0 } + ((rng.unit() + rng.unit()) - 1.0) * 0.01, f64::NAN, f64::NAN, f64::NAN],
                             w: 1.0, bv: calib::bench_version(phase), ..Default::default() }
            }).collect();
            cal.put_session(phase, 1, rows);
            for f in &facs { cal.refs.insert(f.key.clone(), f.reference.clone()); }
        }
        p.calibration = Some(cal);
        p
    }

    #[test]
    fn prediction_reads_thp_and_the_dirty_window_from_the_rows_that_hold_them() {
        let ram = legion().ram_kb * 1024;
        let (bg, d) = dirty_pair(400 * MIB, ram, 1.0);
        let boot = [("thp.enabled", "madvise".to_owned()), ("vm.dirty_background_bytes", bg.to_string()), ("vm.dirty_bytes", d.to_string())];
        let boot: Vec<(&str, &str)> = boot.iter().map(|(k, v)| (*k, v.as_str())).collect();
        let p = grouped_signature(&boot);
        let w = Weights { storage: 1.0, ..Weights::for_goal(Goal::Throughput) };
        measurement_frame(Goal::Throughput, &p, w, &mut Vec::new());
        let gain = |plan: &[(&'static str, Value)]| {
            let d: Vec<Decision> = plan.iter().map(|(k, v)| Decision::new(k, v.clone(), String::new(), "structural")).collect();
            predict(Goal::Throughput, &p, w, &d)["latency"][0].as_f64().unwrap_or(0.0)
        };
        let same = [("thp.enabled", json!("madvise")), ("vm.dirty_background_bytes", json!(bg)), ("vm.dirty_bytes", json!(d))];
        assert_eq!(gain(&same), 0.0, "the plan the machine booted with changes nothing");
        assert_eq!(gain(&[]), 0.0);
        let thp = gain(&[("thp.enabled", json!("always"))]);
        assert!(thp > 0.02, "{thp}");
        let (bg2, d2) = dirty_pair(400 * MIB, ram, 0.5);
        let dirty = gain(&[("vm.dirty_background_bytes", json!(bg2)), ("vm.dirty_bytes", json!(d2))]);
        assert!(dirty > 0.05, "{dirty}");
        // Booted with THP on everywhere: keeping it is no gain, going back is a loss.
        let mut q = p.clone();
        q.defaults.as_mut().unwrap().values.insert("thp.enabled".into(), "always".into());
        let at = |v: &str| predict(Goal::Throughput, &q, w, &[Decision::new("thp.enabled", json!(v), String::new(), "structural")])["latency"][0].as_f64().unwrap_or(0.0);
        assert!(at("always") == 0.0 && at("madvise") < -0.02, "{} {}", at("always"), at("madvise"));
    }

    #[test]
    fn a_knob_the_machine_lacks_is_no_part_of_the_decision() {
        let p = gaining_signature(&[("sched.itmt", "0", "1"), ("vm.page_lock_unfairness", "5", "3"), ("cpu.epp_boost", "0", "1")], 0.15);
        let w = Weights::for_goal(Goal::Gaming);
        let mut q = p.clone();
        q.unusable.insert("vm.page_lock_unfairness".into(), true);
        q.unusable.insert("cpu.epp_boost".into(), true);
        q.unusable.insert("cpu.intel_pstate_status".into(), false);
        let (a, ea) = explore(Goal::Gaming, &p, w);
        let (b, eb) = explore(Goal::Gaming, &q, w);
        let gone = ["vm.page_lock_unfairness", "cpu.epp_boost"];
        assert!(gone.iter().all(|k| get(&a.decisions, k).is_some()));
        // Everything else is decided the same.
        let rest = |d: &[Decision]| d.iter().filter(|d| !gone.contains(&d.key)).map(|d| (d.key, vstr(&d.value))).collect::<BTreeMap<_, _>>();
        assert_eq!(rest(&a.decisions), rest(&b.decisions));
        assert_eq!(b.decisions.len() + 2, a.decisions.len());
        // Not in the counts, the scores, the alternatives; and the prediction is that of what is left.
        assert!(gone.iter().all(|k| !b.seen.contains_key(*k) && !b.scores.contains_key(*k)));
        let text = json!([eb.alternatives, eb.sensitivity]).to_string();
        assert!(gone.iter().all(|k| !text.contains(k)), "{text}");
        let lat = |e: &Explored| e.predicted["latency"][0].as_f64().unwrap();
        assert!(lat(&ea) > 0.35 && lat(&eb) < 0.2, "{} {}", ea.predicted, eb.predicted);
        // The report says which rule had something to say about a missing knob.
        let out = assemble(Goal::Gaming, &q, w, b);
        assert!(out["skipped"].as_array().unwrap().iter().any(|s| s["key"] == "cpu.epp_boost" && s["why"].as_str().unwrap().contains("not available")), "{}", out["skipped"]);
        assert!(!out["skipped"].to_string().contains("intel_pstate"));
    }

    #[test]
    fn a_value_the_row_refuses_is_neither_chosen_nor_predicted() {
        let p = gaining_signature(&[("vm.page_lock_unfairness", "5", "3")], 0.15);
        let w = Weights::for_goal(Goal::Gaming);
        assert_eq!(get(&decide_weighted(Goal::Gaming, &p, w).0, "vm.page_lock_unfairness"), Some(&json!(3)));
        for v in ["3", "4"] { p.refused.borrow_mut().insert(("vm.page_lock_unfairness".into(), v.into()), Some("not offered here".into())); }
        let (d, e) = explore(Goal::Gaming, &p, w);
        assert!(get(&d.decisions, "vm.page_lock_unfairness").map_or(true, |v| *v == json!(5)));
        assert_eq!(e.predicted["latency"][0].as_f64().unwrap_or(0.0), 0.0, "{}", e.predicted);
    }

    #[test]
    fn a_noisy_unweighted_objective_does_not_dilute_a_weighted_one() {
        let mk = |mem_runs: usize| {
            let mut p = legion();
            p.current.clear();
            let mut cal = calib::Calibration::default();
            sig(&mut cal, "blk.read_ahead_kb", "128", "1024", false, meas(0.0, 0.30, None), 5);
            sig(&mut cal, "blk.read_ahead_kb", "128", "1024", false, meas(0.0, 0.30, Some(-0.4)), mem_runs);
            p.current.insert("blk.read_ahead_kb".into(), "128".into());
            p.calibration = Some(cal);
            p
        };
        let b = calib::Blend { load: 0.5, io: 1.0 };
        let effect = |p: &Profile| { let mut c = cand(1024, fx(0.0, -0.1, 0.0, 0.0, 0.0), 0.2, ""); p.apply_measured(b, "blk.read_ahead_kb", "128", "1024", &mut c); c.fx };
        let (clean, noisy) = (effect(&mk(0)), effect(&mk(1)));
        assert!((clean.thr - (5.0 * 0.30 - 0.1) / 6.0).abs() < 1e-9 && noisy.thr >= clean.thr, "{} {}", clean.thr, noisy.thr);
        assert!((noisy.mem + 0.2).abs() < 1e-9, "one memory reading halves the estimate's say, five throughput ones do not help it: {}", noisy.mem);
    }

    #[test]
    fn thp_effects_go_back_to_the_rule_as_the_evidence_goes() {
        let c: Combo = (true, false, 511, Pace::Default);
        let rule = thp_fx(c.0, c.1, c.2, c.3).0;
        let at = |n: f64| {
            let mut p = legion();
            let mut cal = calib::Calibration::default();
            // One record of age `n` half-lives carries 2^-n runs.
            cal.now = (n * calib::HALF_LIFE_DAYS * 86_400.0) as u64;
            sig(&mut cal, "thp", "madvise", "always", false, meas(0.0, -0.30, Some(0.0)), 1);
            p.calibration = Some(cal);
            let mut f = rule;
            thp_measured(&p, calib::Blend { load: 0.0, io: 0.0 }, c, &mut f);
            f
        };
        assert!((at(0.0).thr - (rule.thr - 0.30) / 2.0).abs() < 1e-6, "one run: halfway");
        assert!((at(12.0).thr - rule.thr).abs() < 1e-3 && (at(12.0).mem - rule.mem).abs() < 1e-3, "no evidence left: the rule ({:?})", at(12.0));
        assert_eq!(at(0.0).pwr, rule.pwr, "not measured: the estimate stands");
    }

    #[test]
    fn the_thp_rationale_quotes_the_chosen_candidate() {
        let mut p = legion();
        p.current.clear();
        let mut cal = calib::Calibration::default();
        sig(&mut cal, "thp", "madvise", "always", false, meas(0.40, 0.40, Some(0.0)), 9);
        p.calibration = Some(cal);
        let w = Weights::for_goal(Goal::Throughput);
        let (d, sc, _) = decide_weighted(Goal::Throughput, &p, w);
        let t = d.iter().find(|x| x.key == "thp.enabled").unwrap();
        assert_eq!(t.value, json!("always"));
        let trace = sc["thp"].as_array().unwrap();
        let best = trace.iter().max_by(|a, b| a["u"].as_f64().unwrap().total_cmp(&b["u"].as_f64().unwrap())).unwrap();
        assert!(best["fx"]["throughput"].as_f64().unwrap() > 0.3);
        let quoted = format!("throughput {:+.2}", best["fx"]["throughput"].as_f64().unwrap());
        assert!(t.why.contains(&quoted), "{quoted} not in {}", t.why);
    }

    #[test]
    fn custom_decision_margins_are_independent_and_validated() {
        assert_eq!(DecisionMargins::parse(&Value::Null).unwrap(), DecisionMargins::default());
        assert_eq!(DecisionMargins::parse(&json!({"estimate":0.025})).unwrap().measured, JOINT_MARGIN);
        for bad in [json!([]), json!({"estimate":0}), json!({"measured":0.201}), json!({"measured":"0.02"}), json!({"estimate":null}), json!({"unknown":0.02})] {
            assert!(DecisionMargins::parse(&bad).is_err(), "{bad}");
        }
        let mut p = gaining_signature(&[("sched.preempt", "voluntary", "full")], 0.15);
        p.margins = DecisionMargins::parse(&json!({"estimate":0.01,"measured":0.10})).unwrap();
        let w = Weights::for_goal(Goal::Desktop);
        let mut r = Rules { p: &p, g: Goal::Desktop, w, out: Vec::new(), scores: Map::new(), notes: Vec::new(), joint: None,
            jkeys: BTreeSet::new(), seen: RefCell::new(BTreeMap::new()), measured_only: BTreeMap::new(), risk: BTreeMap::new(), left_out: BTreeMap::new(), relations: RefCell::default(), search: Value::Null, src: "structural", jstat: BTreeMap::new() };
        let mut alts = [cand("full", fx(0.05 / w.latency, 0.0, 0.0, 0.0, 0.0), 0.0, "")];
        assert_eq!(r.pick("sched.preempt", &leave(), &mut alts), None);
        assert_eq!(r.pick("unmeasured", &leave(), &mut alts), Some(0));
        assert_eq!(r.scores["sched.preempt"][0]["margin"], json!(0.10));
        assert_eq!(r.scores["unmeasured"][0]["margin"], json!(0.01));
    }

    #[test]
    fn a_measured_candidate_is_judged_the_same_whoever_asked_for_it() {
        // sched.preempt is picked from the measurements by a rule's place in the order, page_lock_unfairness
        // by the signature pass: neither has a rule behind its value.
        let p = gaining_signature(&[("sched.preempt", "voluntary", "full"), ("vm.page_lock_unfairness", "5", "3")], 0.15);
        let w = Weights::for_goal(Goal::Desktop);
        let mut r = Rules { p: &p, g: Goal::Desktop, w, out: Vec::new(), scores: Map::new(), notes: Vec::new(), joint: None,
                            jkeys: BTreeSet::new(), seen: RefCell::new(BTreeMap::new()), measured_only: BTreeMap::new(), risk: BTreeMap::new(), left_out: BTreeMap::new(), relations: RefCell::default(), search: Value::Null, src: "structural", jstat: BTreeMap::new() };
        assert!(r.measured_rule("sched.preempt") && r.calibrated_choice("vm.page_lock_unfairness"));
        for key in ["sched.preempt", "vm.page_lock_unfairness"] {
            assert_eq!(r.measured_only.get(key).cloned(), r.out.iter().find(|d| d.key == key).map(|d| vstr(&d.value)), "{key}");
        }
        // A rule that sets the knob afterwards is a rule: the standing belongs to the value.
        r.set("sched.preempt", "lazy", "");
        assert_ne!(r.measured_only.get("sched.preempt").map(String::as_str), Some("lazy"));
    }

    #[test]
    fn requested_adapted_and_used_weights_are_told_apart() {
        let mut p = legion();
        let mut cal = calib::Calibration::default();
        cal.ref_w.insert("game_w".into(), 60.0);
        cal.coupling = Some(json!({"reliable": true, "c": 0.8, "eps": 0.4, "cpu_w": 60.0, "gpu_w": 120.0, "context": crate::calctx::coupling_context(&json!({"profile": "performance", "power": "ac"}))}));
        p.target_profile = Some("performance".into());
        p.calibration = Some(cal);
        let w = Weights { budget: 1.0, ..Weights::for_goal(Goal::Gaming) };
        let out = autotune_weighted(Goal::Gaming, &p, w);
        let (adapted, used) = (out["weights"]["power"].as_f64().unwrap(), out["weights_used"]["power"].as_f64().unwrap());
        assert!(adapted == w.power && used > adapted, "{adapted} {used}: {}", out["notes"]);
        let a = &out["preset"]["autotune"];
        assert_eq!((&a["weights"], &a["weights_adapted"]), (&out["weights_used"], &out["weights"]));
        // Deciding again from what the report calls its weights adds the credit once, not twice.
        let again = autotune_weighted(Goal::Gaming, &p, Weights::for_goal(Goal::Gaming).with_overrides(&out["weights"]));
        assert_eq!(again["weights_used"], out["weights_used"]);
        // A verification repeats the used weights exactly, also next to the upper bound.
        assert_eq!(Weights::for_goal(Goal::Gaming).with_overrides(&a["weights"]).to_json(), a["weights"]);
        let top = autotune_weighted(Goal::Gaming, &p, Weights { power: 3.0, ..w });
        assert_eq!(Weights::for_goal(Goal::Gaming).with_overrides(&top["weights_used"]).to_json(), top["weights_used"]);
    }

    #[test]
    fn seen_threshold_is_corrected_and_hysteretic() {
        assert!((seen_enter_at(1, 0.05) - 1.96).abs() < 0.01, "one test: the plain two-sided 5 %");
        assert!((seen_enter_at(16, 0.05) - 2.95).abs() < 0.01, "4 values x 4 objectives");
        assert!((seen_enter(1) - 2.17).abs() < 0.01, "one test at SEEN_ALPHA (3 %)");
        assert!(seen_enter(4) > 2.4 && seen_enter(4) < seen_enter(8));
        let enter = 2.0;
        // A knob whose z swings between 2.1 and 1.9 keeps the state it had.
        let mut st = None;
        for z in [2.1, 1.9, 2.1, 1.9, 1.9] { st = Some(seen_state(st, z, enter)); assert_eq!(st, Some(true), "seen stays seen at z {z}"); }
        let mut st = Some(false);
        for z in [1.9, 1.95, 1.9] { st = Some(seen_state(st, z, enter)); assert_eq!(st, Some(false), "unseen stays unseen at z {z}"); }
        assert!(!seen_state(Some(true), 1.6, enter), "a clear drop below the exit threshold leaves seen");
    }

    #[test]
    fn incomplete_seen_evidence_cannot_keep_a_previous_verdict() {
        let mut assessment = SeenAssessment { z: Some(2.8), tests: 4, threshold: 3.0, incomplete: true };
        assert_eq!(assessment.with_previous(Some(true)), None);
        assert_eq!(assessment.verdict(), None);
        assessment.incomplete = false;
        assert_eq!(assessment.with_previous(Some(true)), Some(true));
        assert_eq!(assessment.verdict(), Some(false));
        assessment.incomplete = true;
        assessment.z = Some(3.2);
        assert_eq!(assessment.verdict(), Some(true), "one clear effect establishes observability");
    }

    #[test]
    fn project_c_is_detected_from_a_fake_proc_tree() {
        let root = std::env::temp_dir().join(format!("centurion-pc-{}", std::process::id()));
        std::fs::create_dir_all(root.join("proc/sys/kernel")).unwrap();
        assert!(!project_c_under(&root), "EEVDF kernel: no yield_type");
        std::fs::write(root.join("proc/sys/kernel/yield_type"), "1\n").unwrap();
        assert!(project_c_under(&root));
        let _ = std::fs::remove_dir_all(&root);
    }

    #[test]
    fn effective_weights_without_history_are_the_defaults() {
        let (w, notes) = effective_weights(Goal::Desktop, &Evidence::default());
        assert_eq!(w.to_json(), Weights::for_goal(Goal::Desktop).to_json());
        assert!(notes.is_empty());
    }

    #[test]
    fn advice_is_judged_on_what_would_change() {
        let d = |live: Value, seen: Value, risk: f64, ctx: Value| json!({"key": "k", "value": "x", "seen": seen, "seen_unknown": false, "risk": risk, "in_context": ctx,
                                                                          "differs_from_live": live, "differs_from_boot": false});
        let advice = |ds: &[Value]| application_advice(ds, "differs_from_live");
        // Forty structural settings, all live already, and two measured changes the model is sure of.
        let mut ds: Vec<Value> = (0..40).map(|_| d(json!(false), Value::Null, 0.0, Value::Null)).collect();
        ds.push(d(json!(true), json!(true), 0.0, json!([0.08, 0.01])));
        ds.push(d(json!(true), json!(true), 0.0, json!([0.05, 0.01])));
        let a = advice(&ds);
        assert_eq!((a["settings"].as_u64(), a["changes"].as_u64(), a["high_risk"].as_bool()), (Some(42), Some(2), Some(false)), "{a}");
        assert!(a["text"].as_str().unwrap().starts_with("Review every"), "{a}");
        // The counts next to the verdict are still those of the whole set.
        assert_eq!((a["not_modelled"].as_u64(), a["uncertain_effects"].as_u64(), a["risk_flags"].as_u64()), (Some(40), Some(0), Some(0)));
        // An uncertain change asks for more evidence; a risky one, or a dozen changes, for ABBA.
        ds.push(d(json!(true), json!(true), 0.0, json!([0.01, 0.02])));
        assert!(advice(&ds)["text"].as_str().unwrap().starts_with("Limited"));
        ds.push(d(json!(true), json!(true), -0.2, Value::Null));
        assert_eq!(advice(&ds)["high_risk"], true);
        // Another scene's preset is compared with the boot state: rows that boot that way are no changes.
        let boot = application_advice(&ds, "differs_from_boot");
        assert_eq!((boot["changes"].as_u64(), boot["compared_with"].as_str(), boot["high_risk"].as_bool()), (Some(0), Some("boot"), Some(false)));
        // A value that cannot be compared is no reported change, but may be one: the verdict stays careful.
        let unknown: Vec<Value> = (0..12).map(|_| d(Value::Null, Value::Null, 0.0, Value::Null)).collect();
        let u = advice(&unknown);
        assert_eq!((u["changes"].as_u64(), u["unknown_changes"].as_u64(), u["high_risk"].as_bool()), (Some(0), Some(12), Some(true)));
        assert_eq!(advice(&[])["high_risk"], false);
        // Nothing would change: no "review every selected setting" for a set that is live already.
        let none = advice(&ds[..40]);
        assert!(none["text"].as_str().unwrap().starts_with("Nothing to apply"), "{none}");
        assert_eq!((none["changes"].as_u64(), none["high_risk"].as_bool()), (Some(0), Some(false)));
        // "No effect seen", "cannot tell yet" and "not measured" are three different things.
        let mut undecided = d(json!(false), Value::Null, 0.0, Value::Null);
        undecided["seen_unknown"] = json!(true);
        let c = advice(&[undecided, d(json!(false), json!(false), 0.0, Value::Null), d(json!(false), Value::Null, 0.0, Value::Null)]);
        assert_eq!((c["effect_unknown"].as_u64(), c["no_effect_seen"].as_u64(), c["not_modelled"].as_u64()), (Some(1), Some(1), Some(1)));
    }
    /// A mode the helper does not know is an error: a typo ("Fast") ran the most expensive mode, deep.
    #[test]
    fn unknown_mode_is_refused() {
        for bad in [json!("Fast"), json!("quick"), json!(1)] {
            let v = autotune_req(Goal::Gaming, &Value::Null, &json!({"mode": bad}));
            assert_eq!(v["ok"], false, "{bad}: {v}");
            assert!(v["error"].as_str().unwrap().contains("fast, balanced or deep"));
        }
        assert_eq!(explore_mode(&json!({})), Ok("deep"));
        assert_eq!(explore_mode(&json!({"explore": false})), Ok("fast"));
        assert_eq!(explore_mode(&json!({"mode": "balanced"})), Ok("balanced"));
        assert_eq!(explore_mode(&json!({"mode": null})), Ok("deep"));
    }
    #[test]
    fn diff_vs_last_names_the_cause() {
        let prev = json!({"rows": 10, "weights": {"latency": 1.0}, "context": {"power": "ac"}, "values": {"a": 1, "b": "x", "gone": 3}});
        let same = json!({"rows": 10, "weights": {"latency": 1.0}, "context": {"power": "ac"}, "values": {"a": 1, "b": "y", "new": 4}});
        let d = diff_vs_last(&prev, &same);
        let keys: Vec<&str> = d.iter().map(|x| x["key"].as_str().unwrap()).collect();
        assert_eq!(keys, ["b", "gone", "new"]);
        assert_eq!(d[0], json!({"key": "b", "from": "x", "value": "y", "why": "rule"}));
        assert_eq!(d[1]["value"], Value::Null);
        let more = json!({"rows": 12, "weights": {"latency": 1.2}, "context": {"power": "ac"}, "values": {"a": 2}});
        assert_eq!(diff_vs_last(&prev, &more)[0]["why"], "new data, weights");
        assert!(diff_vs_last(&prev, &prev).is_empty());
        // A signature at its row cap keeps its row count when a session replaces old runs: the newest run's time tells.
        let at = |t: u64, a: i64| json!({"rows": 10, "newest": t, "weights": {"latency": 1.0}, "context": {"power": "ac"}, "values": {"a": a}});
        assert_eq!(diff_vs_last(&at(100, 1), &at(200, 2))[0]["why"], "new data");
        assert_eq!(diff_vs_last(&at(100, 1), &at(100, 2))[0]["why"], "rule");
        // An entry written before `newest` existed says nothing about it.
        assert_eq!(diff_vs_last(&prev, &at(200, 2))[0]["why"], "rule");
    }

    #[test]
    fn history_keeps_the_last_runs_per_goal() {
        let dir = std::env::temp_dir().join(format!("centurion-hist-{}", std::process::id()));
        let path = dir.join("h.jsonl");
        let _ = std::fs::remove_file(&path);
        for i in 0..25 { history_push(&path, &json!({"goal": "gaming", "rows": i})); }
        history_push(&path, &json!({"goal": "desktop", "rows": 99}));
        let lines = std::fs::read_to_string(&path).unwrap().lines().count();
        assert_eq!(lines, HISTORY_PER_GOAL + 1);
        assert_eq!(history_last(&path, Goal::Gaming).unwrap()["rows"], 24);
        assert_eq!(history_last(&path, Goal::Desktop).unwrap()["rows"], 99);
        assert!(history_last(&path, Goal::PowerSave).is_none());
        let _ = std::fs::remove_dir_all(&dir);
    }

    /// No goal ever writes a System tools row (network / storage / kernel tuning pages), and the stored
    /// "Auto …" names are recognised so an older preset can have such rows taken out before it is applied.
    #[test]
    fn autotune_never_sets_system_tools_rows() {
        let p = legion();
        for g in Goal::ALL {
            let w = Weights::for_goal(g);
            let out = assemble(g, &p, w, decide_full(g, &p, w));
            let values = out["preset"]["values"].as_object().unwrap();
            assert!(!values.is_empty(), "{g:?}");
            for k in values.keys() { assert_eq!(tune::home(k), "", "{g:?} sets {k}"); }
            assert!(is_auto_preset(g.preset_name()));
        }
        assert!(!is_auto_preset("Gaming") && !is_auto_preset("auto gaming"));
        let mut old = serde_json::Map::new();
        old.insert("net.busy_poll".into(), json!(50));
        old.insert("vm.swappiness".into(), json!(10));
        assert_eq!(tune::strip_home(&mut old), vec!["net.busy_poll".to_string()]);
        assert!(old.contains_key("vm.swappiness") && !old.contains_key("net.busy_poll"));
    }

    #[test]
    fn every_decision_has_a_source() {
        let mut p = legion();
        let mut cal = calib::Calibration::default();
        sig(&mut cal, "blk.read_ahead_kb", "128", "1024", false, meas(0.0, 0.30, None), 5);
        sig(&mut cal, "vm.dirty", "1", "0.5", false, meas(0.40, 0.0, None), 5);
        p.current.insert("blk.read_ahead_kb".into(), "128".into());
        p.calibration = Some(cal);
        const KNOWN: [&str; 9] = ["structural", "estimate", "measured", "joint", "pinned", "evidence", "audit", "retired", "researched"];
        for g in Goal::ALL {
            let w = Weights::for_goal(g);
            let out = assemble(g, &p, w, decide_full(g, &p, w));
            let ds = out["decisions"].as_array().unwrap();
            assert_eq!(ds.len(), out["rationale"].as_object().unwrap().len() - out["rationale"].get("run").map_or(0, |_| 1), "{g:?}: one decision per rationale entry");
            for d in ds { assert!(KNOWN.contains(&d["source"].as_str().unwrap()), "{g:?}: {d}"); }
        }
        let w = Weights::for_goal(Goal::Throughput);
        let out = assemble(Goal::Throughput, &p, w, decide_full(Goal::Throughput, &p, w));
        let src = |k: &str| out["decisions"].as_array().unwrap().iter().find(|d| d["key"] == k).map(|d| d["source"].clone());
        assert!(matches!(src("blk.read_ahead_kb").as_ref().and_then(Value::as_str), Some("measured" | "joint")), "{:?}", src("blk.read_ahead_kb"));
        let ra = out["decisions"].as_array().unwrap().iter().find(|d| d["key"] == "blk.read_ahead_kb").unwrap();
        assert!(ra["n"].as_f64().is_some_and(|n| n > 0.0), "measured value carries its evidence: {ra}");
        assert!(out["notes"].is_array() && out["constraints"].is_array());
        for c in out["constraints"].as_array().unwrap() {
            let c = c.as_str().unwrap();
            assert!(!c.starts_with("Joint model") && !c.starts_with("Context") && !c.starts_with("Weights"), "a note among the constraints: {c}");
        }
    }

    #[test]
    fn load_phase_measurements_drive_pressure_knobs() {
        let mut p = legion();
        let wsf = wsf_for(256 << 20, p.ram_kb * 1024).to_string();
        let mut cal = calib::Calibration::default();
        sig(&mut cal, "vm.watermark_scale_factor", "10", &wsf, true, meas(0.30, 0.0, None), 3);
        cal.add("mm.lru_gen_min_ttl", "0", "1000", calib::Phase::Load, Some(meas(0.9, 0.0, None)), ( true, 0, ""));
        sig(&mut cal, "sched.preempt", "full", "lazy", true, meas(-0.25, 0.0, None), 3);
        sig(&mut cal, "sched.preempt", "full", "voluntary", true, meas(-0.4, 0.0, None), 3);
        sig(&mut cal, "vm.swappiness", "150", "60", true, meas(-0.2, 0.0, None), 3);
        sig(&mut cal, "vm.swappiness", "150", "100", true, meas(0.0, 0.0, None), 3);
        p.calibration = Some(cal);
        let g = decide(Goal::Gaming, &p);
        assert_eq!(get(&g, "vm.watermark_scale_factor").map(vstr), Some(wsf));
        assert!(get(&g, "mm.lru_gen_min_ttl").is_none(), "unsafe candidate never picked");
        assert!(get(&decide(Goal::Throughput, &p), "sched.preempt").map_or(true, |v| v == "full"));
        assert!(get(&g, "vm.swappiness").map_or(true, |v| v == 150));
    }

    #[test]
    fn signature_doses_numeric_knobs_and_respects_roles() {
        let mut p = with_defaults(legion(), &[("sched.migration_cost_ns", "500000"), ("cpu.epp", "balance_performance")]);
        let mut cal = calib::Calibration::default();
        // Measured: 250 µs slightly better, 1 ms clearly better, 5 ms worse -> the optimum lies in between.
        sig(&mut cal, "sched.migration_cost_ns", "500000", "250000", true, meas(-0.05, 0.0, None), 4);
        sig(&mut cal, "sched.migration_cost_ns", "500000", "1000000", true, meas(0.20, 0.05, None), 4);
        sig(&mut cal, "sched.migration_cost_ns", "500000", "5000000", true, meas(-0.10, 0.10, None), 4);
        // Global EPP measured: must not override the per-CCD roles on an X3D part.
        sig(&mut cal, "cpu.epp", "balance_performance", "performance", false, meas(0.3, 0.3, None), 4);
        p.calibration = Some(cal);
        let (d, sc, _) = decide_weighted(Goal::Gaming, &p, Weights::for_goal(Goal::Gaming));
        let v = int(&d, "sched.migration_cost_ns");
        assert!((700_000..=2_300_000).contains(&v), "dose between the measured points: {v}");
        assert!(sc["sched.migration_cost_ns"].as_array().unwrap().len() > 4, "interpolated doses were scored");
        assert!(get(&d, "cpu.epp").is_none() && get(&d, "cpu.epp_ccd0").is_some());
    }

    #[test]
    fn single_ccd_global_epp_is_decided_from_measurements() {
        // One CCD, not hybrid: cpu.epp is the only EPP row. cpu.epp_boost shares its name prefix but is
        // a different knob, so it must not make the global row look like a CCD/core-class role.
        let mut p = with_defaults(legion(), &[("cpu.epp", "balance_performance")]);
        p.ccds.truncate(1);
        p.cache_ccd = None;
        p.freq_ccd = None;
        p.x3d_driver = false;
        p.battery = false;
        p.dynamic_epp = false;
        let mut cal = calib::Calibration::default();
        sig(&mut cal, "cpu.epp", "balance_performance", "performance", false, meas(0.3, 0.3, None), 4);
        sig(&mut cal, "cpu.epp", "balance_performance", "performance", true, meas(0.3, 0.3, None), 4);
        p.calibration = Some(cal);
        let (d, sc, _) = decide_weighted(Goal::Desktop, &p, Weights::for_goal(Goal::Desktop));
        assert_eq!(get(&d, "cpu.epp"), Some(&json!("performance")), "{:?}", sc.get("cpu.epp"));
    }

    #[test]
    fn dynamic_epp_keeps_measurements_off_the_epp_rows() {
        // Desktop on a laptop hands EPP to the kernel: a measured EPP must not be decided beside it
        // (the apply skips every EPP row while dynamic EPP is enabled).
        let mut p = with_defaults(legion(), &[("cpu.epp", "balance_performance")]);
        p.ccds.truncate(1);
        p.cache_ccd = None;
        p.freq_ccd = None;
        p.x3d_driver = false;
        p.battery = true;
        p.dynamic_epp = true;
        let mut cal = calib::Calibration::default();
        sig(&mut cal, "cpu.epp", "balance_performance", "performance", false, meas(0.3, 0.3, None), 4);
        sig(&mut cal, "cpu.epp", "balance_performance", "performance", true, meas(0.3, 0.3, None), 4);
        p.calibration = Some(cal);
        let (d, _, _) = decide_weighted(Goal::Desktop, &p, Weights::for_goal(Goal::Desktop));
        assert_eq!(get(&d, "cpu.dynamic_epp"), Some(&json!("enabled")));
        assert!(get(&d, "cpu.epp").is_none(), "{d:?}");
    }

    #[test]
    fn guard_rolls_back_on_sustained_stalls_only() {
        let base = Pressure { io_full10: 1.0, mem_full10: 0.0, allocstall: 100 };
        let calm: Vec<Pressure> = (0..60).map(|i| Pressure { io_full10: 3.0 + (i % 5) as f64, mem_full10: 0.5, allocstall: 100 }).collect();
        assert!(guard_verdict(&base, &calm).is_none());
        // A short burst (a build starting) is not a stall.
        let mut burst = calm.clone();
        for s in burst.iter_mut().take(8) { s.io_full10 = 60.0; }
        assert!(guard_verdict(&base, &burst).is_none());
        // dirty_bytes = 8192: writers throttled, io full stays high.
        let mut stall = calm.clone();
        for s in stall.iter_mut().skip(5).take(20) { s.io_full10 = 70.0; }
        assert!(guard_verdict(&base, &stall).unwrap().starts_with("I/O stall"));
        let mut mem = calm.clone();
        for s in mem.iter_mut().skip(10).take(12) { s.mem_full10 = 25.0; }
        assert!(guard_verdict(&base, &mem).unwrap().starts_with("memory stall"));
        let storm: Vec<Pressure> = (0..20).map(|i| Pressure { allocstall: 100 + 1000 * (i as u64 + 1), ..Default::default() }).collect();
        assert!(guard_verdict(&base, &storm).unwrap().starts_with("direct reclaim"));
        assert!(guarded("vm.dirty_bytes") && guarded("thp.enabled") && !guarded("cpu.epp"));
    }

    #[test]
    fn weights_override_and_clamp() {
        let w = Weights::for_goal(Goal::Gaming).with_overrides(&json!({"latency": 9, "stability": 0.0, "bogus": 1, "power": "x"}));
        assert_eq!(w.latency, 3.0);
        assert_eq!(w.stability, 0.5);
        assert_eq!(w.power, Weights::for_goal(Goal::Gaming).power);
        // More power weight buys power-saving knobs in a desktop profile.
        let p = legion();
        let (d, scores, _) = decide_weighted(Goal::Desktop, &p, Weights::for_goal(Goal::Desktop).with_overrides(&json!({"power": 2.0})));
        assert_eq!(get(&d, "pm.nvme_latency_us"), Some(&json!(100_000)));
        assert!(scores.contains_key("vm.dirty_bytes") && scores.contains_key("thp"));
    }

    #[test]
    fn structural_rules_kept() {
        let p = legion();
        let d = decide(Goal::Gaming, &p);
        assert_eq!(get(&d, "cpu.epp_ccd0"), Some(&json!("performance")));
        assert_eq!(get(&d, "cpu.epp_ccd1"), Some(&json!("balance_power")));
        assert_eq!(get(&d, "irq.affinity"), Some(&json!("ccd1")));
        assert_eq!(get(&d, "gpu.amdgpu_dpm"), Some(&json!("auto")));
        assert_eq!(get(&d, "cpu.epp_boost"), Some(&json!("1")));
        assert_eq!(get(&d, "vm.swappiness"), Some(&json!(150)));
        let de = decide(Goal::Desktop, &p);
        assert_eq!(get(&de, "cpu.max_freq_ccd0"), Some(&json!(4_400_000)));
        assert_eq!(get(&de, "cpu.boost_ccd1"), Some(&json!("0")));
        let mut q = legion();
        q.current.insert("cpu.ccd_park".into(), "ccd1".into());
        assert_eq!(get(&decide(Goal::Gaming, &q), "cpu.ccd_park"), Some(&json!("none")));
        for g in Goal::ALL {
            let d = decide(g, &p);
            let mut keys: Vec<_> = d.iter().map(|x| x.key).collect();
            keys.sort();
            let n = keys.len();
            keys.dedup();
            assert_eq!(n, keys.len(), "{g:?}: duplicate keys");
            assert!(d.iter().all(|x| tune::find(x.key).is_some()), "{g:?}: unknown key");
        }
        assert_eq!(parse_release("7.2.8-cachyos"), (7, 2));
        assert_eq!(Goal::parse("bare-throughput"), Some(Goal::Throughput));
    }

    #[test]
    fn allocstall_total_matches_parse_vmstat() {
        let text = "allocstall_dma 1\nallocstall_normal 10\nallocstall_movable 5\nallocstall_x notanumber\nallocstall_nospace\npgscan_direct 7\nfoo bar\n";
        let mut e = Evidence::default();
        e.parse_vmstat(text);
        assert_eq!((allocstall_total(text), e.allocstall), (16, 16));
        assert_eq!(allocstall_total(""), 0);
    }

    #[test]
    fn parses_vmstat_and_psi() {
        let mut e = Evidence::default();
        e.parse_vmstat("allocstall_normal 10\nallocstall_movable 5\npgscan_direct 7\npgscan_kswapd 93\nkswapd_low_wmark_hit_quickly 4\nfoo bar\n");
        assert_eq!((e.allocstall, e.pgscan_direct, e.pgscan_kswapd, e.kswapd_low_wmark_quick), (15, 7, 93, 4));
        let psi = "some avg10=0.50 avg60=1.50 avg300=3.25 total=99\nfull avg10=0.20 avg60=0.10 avg300=0.40 total=9\n";
        assert_eq!(psi_avg300(psi, "some"), Some(3.25));
        assert_eq!(psi_avg10(psi, "full"), Some(0.20));
    }

    #[test]
    fn intel_hybrid() {
        let mut p = legion();
        p.vendor = tune::Vendor::Intel;
        p.ccds.truncate(1);
        p.cache_ccd = None; p.freq_ccd = None; p.hybrid = true; p.x3d_driver = false; p.dynamic_epp = false;
        p.amd_igpu = false; p.intel_igpu = true; p.uncore = Some((800_000, 3_800_000));
        let g = decide(Goal::Gaming, &p);
        assert_eq!(get(&g, "cpu.epp_pcore"), Some(&json!("performance")));
        assert_eq!(get(&g, "irq.affinity"), Some(&json!("ecore")));
        assert!(get(&g, "cpu.pstate_status").is_none());
    }

    /// Live run: `cargo test -p centurion-helpers live_autotune -- --ignored --nocapture`.
    #[test]
    #[ignore]
    fn live_autotune() {
        for g in Goal::ALL {
            let v = autotune(g);
            println!("{}", serde_json::to_string_pretty(&v).unwrap());
            assert!(v["ok"].as_bool().unwrap());
        }
    }

    /// Signature with two knobs a rule decides: timer migration (structural) and EPP boost.
    /// `harm`: latency effect of the rule's value of each on the synthetic machine.
    fn ruled_signature(harm_timer: f64, harm_boost: f64) -> Profile {
        let kv = [("kernel.timer_migration", "0"), ("cpu.epp_boost", "0")];
        let mut p = with_defaults(legion(), &kv);
        for (k, v) in kv { p.current.insert(k.into(), v.into()); }
        let facs = vec![model::Factor { key: "kernel.timer_migration".into(), reference: "0".into(), values: vec!["1".into()] },
                        model::Factor { key: "cpu.epp_boost".into(), reference: "0".into(), values: vec!["1".into()] }];
        let mut rng = model::Rng::new(5);
        let mut design = model::initial_design(&facs, 60, &mut rng);
        for _ in 0..12 { design.push(Vec::new()); }
        let n = design.len();
        let rows: Vec<calib::Row> = design.iter().enumerate().map(|(i, c)| {
            let has = |k: &str| c.iter().any(|(a, _)| a == k);
            let y = if has("kernel.timer_migration") { harm_timer } else { 0.0 } + if has("cpu.epp_boost") { harm_boost } else { 0.0 };
            calib::Row { phase: calib::Phase::Load, sess: 1, pos: i as f64 / n as f64, t: 0, kernel: String::new(), cfg: c.clone(),
                         y: [y + ((rng.unit() + rng.unit()) - 1.0) * 0.04, f64::NAN, f64::NAN, f64::NAN], w: 1.0, bv: calib::BENCH_VERSION, ..Default::default() }
        }).collect();
        let mut cal = calib::Calibration::default();
        cal.put_session(calib::Phase::Load, 1, rows);
        for f in &facs { cal.refs.insert(f.key.clone(), f.reference.clone()); }
        p.calibration = Some(cal);
        p
    }

    #[test]
    fn blind_benchmarks_do_not_overturn_rules_but_credible_harm_does() {
        // The benchmarks see nothing (noise around zero): the rules' choices stay. Before, "no measured
        // effect" sent every calibrated knob back to its boot default.
        let p = ruled_signature(0.0, 0.0);
        let (d, _, notes) = decide_weighted(Goal::Gaming, &p, Weights::for_goal(Goal::Gaming));
        assert_eq!(get(&d, "kernel.timer_migration"), Some(&json!("1")), "{notes:?}");
        assert!(notes.iter().any(|n| n.contains("rule-based choice(s) kept")), "{notes:?}");
        let (d, _, _) = decide_weighted(Goal::Desktop, &p, Weights::for_goal(Goal::Desktop));
        assert_eq!(get(&d, "cpu.epp_boost"), Some(&json!("1")), "desktop keeps the rule's EPP boost when nothing speaks against it");
        // Measured clearly worse than the reference on this machine: the rule's choice goes.
        let p = ruled_signature(-0.15, -0.15);
        let (d, _, _) = decide_weighted(Goal::Gaming, &p, Weights::for_goal(Goal::Gaming));
        assert_ne!(get(&d, "kernel.timer_migration"), Some(&json!("1")), "{d:?}");
        // EPP boost is a rule like any other: every goal follows credible harm.
        for g in [Goal::Gaming, Goal::Throughput, Goal::Desktop] {
            let (d, _, _) = decide_weighted(g, &p, Weights::for_goal(g));
            assert_ne!(get(&d, "cpu.epp_boost"), Some(&json!("1")), "{g:?}: {d:?}");
        }
        // Blind benchmarks leave the rule's EPP boost on for gaming too.
        let (d, _, _) = decide_weighted(Goal::Gaming, &ruled_signature(0.0, 0.0), Weights::for_goal(Goal::Gaming));
        assert_eq!(get(&d, "cpu.epp_boost"), Some(&json!("1")));
    }

    /// Keys that left the calibration keep their rule: what an older signature measured of them (here a clear
    /// harm of the rule's value) decides nothing any more.
    #[test]
    fn an_old_signature_of_an_excluded_key_does_not_overturn_its_rule() {
        let p = gaining_signature(&[("kernel.split_lock_mitigate", "1", "0"), ("vm.overcommit_memory", "0", "2"), ("vm.page_lock_unfairness", "5", "3")], 0.15);
        let (d, _, _) = decide_weighted(Goal::Desktop, &p, Weights::for_goal(Goal::Desktop));
        assert_eq!(get(&d, "vm.overcommit_memory"), None, "a measured gain of strict overcommit is never applied");
        assert_eq!(get(&d, "vm.page_lock_unfairness"), Some(&json!(3)), "the signature itself is read");
        let p = gaining_signature(&[("kernel.split_lock_mitigate", "1", "0")], -0.15);
        let (d, _, _) = decide_weighted(Goal::Gaming, &p, Weights::for_goal(Goal::Gaming));
        assert_eq!(get(&d, "kernel.split_lock_mitigate"), Some(&json!("0")));
    }

    /// A device signature: per value of the NVMe sleep limit its effect on the first read and on the machine's power.
    fn nvme_signature(effects: &[(&str, f64, f64)]) -> Profile {
        let key = "pm.nvme_latency_us";
        let mut p = with_defaults(legion(), &[(key, "100000")]);
        p.current.insert(key.into(), "100000".into());
        let mut rng = model::Rng::new(3);
        let mut noise = || ((rng.unit() + rng.unit()) - 1.0) * 0.02;
        let rows: Vec<calib::Row> = (0..60).map(|i| {
            let e = effects.get(i % (effects.len() + 1));
            calib::Row { phase: calib::Phase::Dev, sess: 1, pos: i as f64 / 60.0, cfg: e.map(|e| vec![(key.to_owned(), e.0.to_owned())]).unwrap_or_default(),
                         y: [e.map_or(0.0, |e| e.1) + noise(), f64::NAN, e.map_or(0.0, |e| e.2) + noise(), f64::NAN],
                         w: 1.0, bv: calib::BENCH_VERSION, src: calib::PowerSrc::Battery, ..Default::default() }
        }).collect();
        let mut cal = calib::Calibration::default();
        cal.put_session(calib::Phase::Dev, 1, rows);
        cal.refs.insert(key.into(), "100000".into());
        p.calibration = Some(cal);
        p
    }

    #[test]
    fn nvme_sleep_is_chosen_by_wake_up_and_power_together() {
        let limit = |p: &Profile, g: Goal| get(&decide_weighted(g, p, Weights::for_goal(g)).0, "pm.nvme_latency_us").cloned();
        // A slow wake-up from the deepest state, which the middle limit avoids at almost no cost in power.
        let p = nvme_signature(&[("0", 0.40, -0.25), ("10000", 0.38, -0.01)]);
        assert_eq!(limit(&p, Goal::Gaming), Some(json!(10_000)), "a measured limit, not a value in between");
        // Hardly any wake-up cost: the watts decide, also for gaming, and the drive keeps its deepest state.
        let p = nvme_signature(&[("0", 0.02, -0.25), ("10000", 0.01, -0.15)]);
        for g in [Goal::Gaming, Goal::PowerSave] { assert!(limit(&p, g).is_none_or(|v| v == json!(100_000)), "{g:?}"); }
        // The same slow drive on battery life: the watts outweigh it.
        let p = nvme_signature(&[("0", 0.40, -0.25), ("10000", 0.38, -0.20)]);
        assert!(limit(&p, Goal::PowerSave).is_none_or(|v| v == json!(100_000)));
    }

    #[test]
    fn a_wifi_probe_replaces_the_estimated_latency_of_power_save() {
        let decide_with = |wifi: Value, g: Goal| {
            let mut p = with_defaults(legion(), &[("net.wifi_power_save", "1")]);
            let mut cal = calib::Calibration::default();
            cal.wifi = Some(wifi);
            p.calibration = Some(cal);
            decide_weighted(g, &p, Weights::for_goal(g))
        };
        let probe = |lat: f64, adapter: &str| json!({"adapter": adapter, "lat": lat, "on_ms": [90.0, 250.0], "off_ms": [2.0, 5.0]});
        let here = "mt7925e 14c3:7925";
        let (d, scores, _) = decide_with(probe(0.9, here), Goal::Gaming);
        let row = d.iter().find(|x| x.key == "net.wifi_power_save").unwrap();
        assert_eq!((&row.value, row.source), (&json!("0"), "measured"));
        assert!(row.why.contains("250"), "the figure behind the choice: {}", row.why);
        let off = scores["net.wifi_power_save"].as_array().unwrap().iter().find(|c| c["value"] == "0").unwrap();
        assert_eq!(off["fx"]["latency"], json!(0.9));
        assert!(off["fx"]["power"].as_f64().unwrap() < 0.0, "the radio's power stays an estimate");
        // No measurable delay on this machine: nothing speaks for a radio that never sleeps.
        let (d, _, _) = decide_with(probe(0.0, here), Goal::Gaming);
        assert!(get(&d, "net.wifi_power_save").is_none_or(|v| v == &json!("1")), "{:?}", get(&d, "net.wifi_power_save"));
        // The radio's estimated power decides then, and the row says estimate.
        let mut p = with_defaults(legion(), &[("net.wifi_power_save", "0")]);
        let mut cal = calib::Calibration::default();
        cal.wifi = Some(probe(0.0, here));
        p.calibration = Some(cal);
        let (d, _, _) = decide_weighted(Goal::PowerSave, &p, Weights::for_goal(Goal::PowerSave));
        let row = d.iter().find(|x| x.key == "net.wifi_power_save").unwrap();
        assert_eq!((&row.value, row.source), (&json!("1"), "estimate"));
        // Another adapter's probe says nothing here: the estimate decides and says so.
        let (d, _, _) = decide_with(probe(0.0, "iwlwifi 8086:2725"), Goal::Gaming);
        let row = d.iter().find(|x| x.key == "net.wifi_power_save").unwrap();
        assert_eq!((&row.value, row.source), (&json!("0"), "estimate"));
    }

    #[test]
    fn the_frequency_floor_follows_the_measurement_and_else_the_rule() {
        let floor = |p: &Profile, g: Goal| get(&decide_weighted(g, p, Weights::for_goal(g)).0, "cpu.min_freq").cloned();
        // Never measured, or measured without a visible effect: the rule.
        assert_eq!(floor(&legion(), Goal::Gaming), Some(json!("lowest_nonlinear")));
        let blind = gaining_signature(&[("cpu.min_freq", "cpuinfo_min", "lowest_nonlinear")], 0.0);
        assert_eq!(floor(&blind, Goal::Gaming), Some(json!("lowest_nonlinear")));
        assert_eq!(floor(&blind, Goal::PowerSave), Some(json!("cpuinfo_min")));
        // Measured: the better floor of this machine, whichever the rule prefers. A preset leaves out a value that is live.
        let gains = gaining_signature(&[("cpu.min_freq", "lowest_nonlinear", "cpuinfo_min")], 0.15);
        assert_eq!(floor(&gains, Goal::Gaming), Some(json!("cpuinfo_min")));
        let harms = gaining_signature(&[("cpu.min_freq", "cpuinfo_min", "lowest_nonlinear")], -0.15);
        assert_ne!(floor(&harms, Goal::Gaming), Some(json!("lowest_nonlinear")));
    }

    #[test]
    fn the_v_cache_preference_follows_the_measurement_and_else_the_rule() {
        let mode = |p: &Profile, g: Goal| get(&decide_weighted(g, p, Weights::for_goal(g)).0, "cpu.x3d_mode").cloned();
        let blind = gaining_signature(&[("cpu.x3d_mode", "frequency", "cache")], 0.0);
        for p in [legion(), blind] {
            assert_eq!(mode(&p, Goal::Gaming), Some(json!("cache")));
            assert_ne!(mode(&p, Goal::Throughput), Some(json!("cache")));
        }
        let cache = gaining_signature(&[("cpu.x3d_mode", "frequency", "cache")], 0.15);
        assert_eq!(mode(&cache, Goal::Throughput), Some(json!("cache")));
        let clock = gaining_signature(&[("cpu.x3d_mode", "cache", "frequency")], 0.15);
        assert_eq!(mode(&clock, Goal::Gaming), Some(json!("cache")), "a game stays on the V-Cache die whatever the benchmarks say");
        assert_eq!(mode(&clock, Goal::Desktop), Some(json!("frequency")));
    }

    /// The desktop rule turns the frequency die's boost off; a measured loss takes that back. A game never
    /// runs on that die, and power saving has all turbo off: the benchmarks decide neither.
    #[test]
    fn the_frequency_dies_boost_follows_the_measurement_except_where_it_is_a_role() {
        let boost = |p: &Profile, g: Goal| get(&decide_weighted(g, p, Weights::for_goal(g)).0, "cpu.boost_ccd1").cloned();
        for gain in [0.0, 0.15] {
            let p = gaining_signature(&[("cpu.boost_ccd1", "1", "0")], gain);
            assert_eq!(boost(&p, Goal::Desktop).as_ref().map(vstr).as_deref(), Some("0"));
        }
        let harm = gaining_signature(&[("cpu.boost_ccd1", "1", "0")], -0.15);
        assert!(boost(&harm, Goal::Desktop).is_none_or(|v| vstr(&v) == "1"), "measured loss");
        for (from, to) in [("1", "0"), ("0", "1")] {
            let p = gaining_signature(&[("cpu.boost_ccd1", from, to)], 0.15);
            assert_eq!(boost(&p, Goal::Gaming), Some(json!("1")));
            assert_eq!(boost(&p, Goal::PowerSave), None);
        }
    }

    /// The desktop's cap of the V-Cache die goes back on a measured loss; the other goals keep their own rule.
    #[test]
    fn measured_caps_and_steering_leave_the_roles_of_a_game_alone() {
        let of = |p: &Profile, g: Goal, k: &str| get(&decide_weighted(g, p, Weights::for_goal(g)).0, k).map(vstr);
        let cap = "cpu.max_freq_ccd0";
        let harm = gaining_signature(&[(cap, "5450000", "4400000")], -0.15);
        assert_eq!(of(&gaining_signature(&[(cap, "5450000", "4400000")], 0.15), Goal::Desktop, cap).as_deref(), Some("4400000"));
        assert!(of(&harm, Goal::Desktop, cap).is_none_or(|v| v == "5450000"), "measured loss");
        let gain = gaining_signature(&[(cap, "5450000", "4400000"), ("irq.affinity", "ccd1", "all"), ("wq.cpumask", "ccd1", "all")], 0.15);
        for g in [Goal::Gaming, Goal::Throughput] { assert_eq!(of(&gain, g, cap).as_deref(), Some("5200000"), "{g:?}"); }
        assert_eq!(of(&gain, Goal::PowerSave, cap), None);
        for k in ["irq.affinity", "wq.cpumask"] { assert_eq!(of(&gain, Goal::Gaming, k).as_deref(), Some("ccd1"), "{k}"); }
    }

    /// The slot's number may name another volume later, and a preset with such a row needs the user's review.
    #[test]
    fn a_measured_f2fs_slot_is_never_chosen() {
        let p = gaining_signature(&[("f2fs.fs1.live.iostat_enable", "1", "0"), ("kernel.rcu_wake_from_gp", "0", "1")], 0.15);
        for g in Goal::ALL {
            let d = decide_weighted(g, &p, Weights::for_goal(g)).0;
            assert!(get(&d, "f2fs.fs1.live.iostat_enable").is_none(), "{g:?}");
        }
        let d = decide_weighted(Goal::Desktop, &p, Weights::for_goal(Goal::Desktop)).0;
        assert_eq!(get(&d, "kernel.rcu_wake_from_gp").map(vstr).as_deref(), Some("1"));
    }

    #[test]
    fn drive_interrupts_follow_the_measurement_only_beside_the_stock_spread() {
        let left = |every: &str, drives: &str| {
            let mut out = vec![Decision::new("irq.affinity", json!(every), String::new(), "rule"), Decision::new("irq.nvme", json!(drives), String::new(), "joint")];
            settle_irqs(&mut out);
            out.iter().map(|d| d.key).collect::<Vec<_>>()
        };
        assert_eq!(left("all", "ccd1"), ["irq.nvme"]);
        assert_eq!(left("all", "all"), ["irq.affinity"]);
        assert_eq!(left("ccd1", "all"), ["irq.affinity"]);
        let p = gaining_signature(&[("irq.nvme", "all", "ccd1"), ("irq.nvme1", "all", "ccd1")], 0.15);
        for g in Goal::ALL {
            let d = decide_weighted(g, &p, Weights::for_goal(g)).0;
            assert!(get(&d, "irq.nvme1").is_none(), "{g:?}: a numbered drive is chosen by hand");
            assert!(!(get(&d, "irq.nvme").is_some() && get(&d, "irq.affinity").is_some()), "{g:?}");
            if g == Goal::Gaming { assert!(get(&d, "irq.nvme").is_none()); }
        }
    }

    #[test]
    fn an_adapters_sleep_switch_is_decided_only_after_its_probe() {
        const KEY: &str = "net.rtw88_no_deep_sleep";
        let decided = |adapter: &str, lat: Option<f64>, locked: bool| {
            let mut p = with_defaults(legion(), &[(KEY, "0")]);
            p.wifi_adapters = vec!["rtw_8822ce 10ec:c822".into()];
            p.wireless_pm_locked = locked;
            let mut cal = calib::Calibration::default();
            if let Some(lat) = lat { cal.wifi_rows.insert(KEY.into(), json!({"adapter": adapter, "lat": lat, "awake": "1", "asleep": "0", "on_ms": [20.0, 60.0], "off_ms": [2.0, 5.0]})); }
            p.calibration = Some(cal);
            let d = decide_weighted(Goal::Gaming, &p, Weights::for_goal(Goal::Gaming)).0;
            d.into_iter().find(|x| x.key == KEY).map(|x| (vstr(&x.value), x.source))
        };
        let here = "rtw_8822ce 10ec:c822";
        assert_eq!(decided(here, Some(0.5), false), Some(("1".into(), "measured")));
        assert_eq!(decided(here, Some(0.0), false).map(|x| x.0).as_deref(), Some("0"), "no delay: nothing speaks for a radio that stays awake");
        for none in [decided(here, None, false), decided("iwlwifi 8086:2725", Some(0.5), false), decided(here, Some(0.5), true)] { assert_eq!(none, None); }
    }

    #[test]
    fn rows_of_one_die_that_exclude_each_other_are_settled() {
        let left = |rows: &[(&'static str, &str)]| {
            let mut out: Vec<Decision> = rows.iter().map(|(k, v)| Decision::new(k, json!(v), String::new(), "joint")).collect();
            settle_dies(&mut out);
            out.iter().map(|d| d.key).collect::<Vec<_>>()
        };
        assert_eq!(left(&[("cpu.boost_ccd1", "0"), ("cpu.max_freq_ccd1", "3815000"), ("cpu.max_freq_ccd0", "4400000")]), ["cpu.boost_ccd1", "cpu.max_freq_ccd0"]);
        assert_eq!(left(&[("cpu.boost_ccd1", "1"), ("cpu.max_freq_ccd1", "3815000")]).len(), 2);
        let (chip, die) = ("cpu.wake_latency_us", "cpu.wake_latency_ccd1");
        assert_eq!(left(&[(chip, "0"), (die, "20")]), [die]);
        assert_eq!(left(&[(chip, "20"), (die, "200")]), [chip]);
        assert_eq!(left(&[(chip, "0"), (die, "0")]), [chip]);
    }

    /// A load-phase signature in which every listed knob (key, boot value, tested value) measured
    /// `gain` better on latency and throughput.
    pub(super) fn gaining_signature(knobs: &[(&str, &str, &str)], gain: f64) -> Profile { gaining_signature_of(11, knobs, gain) }
    /// `gaining_signature` with another draw of the design and the noise.
    fn gaining_signature_of(seed: u64, knobs: &[(&str, &str, &str)], gain: f64) -> Profile {
        let kv: Vec<(&str, &str)> = knobs.iter().map(|(k, r, _)| (*k, *r)).collect();
        let mut p = with_defaults(legion(), &kv);
        for (k, v) in &kv { p.current.insert(k.to_string(), v.to_string()); }
        let facs: Vec<model::Factor> = knobs.iter().map(|(k, r, v)| model::Factor { key: k.to_string(), reference: r.to_string(), values: vec![v.to_string()] }).collect();
        let mut rng = model::Rng::new(seed);
        let mut design = model::initial_design(&facs, 70, &mut rng);
        for _ in 0..12 { design.push(Vec::new()); }
        let n = design.len();
        let rows: Vec<calib::Row> = design.iter().enumerate().map(|(i, c)| {
            let y = c.len() as f64 * gain + ((rng.unit() + rng.unit()) - 1.0) * 0.03;
            calib::Row { phase: calib::Phase::Load, sess: 1, pos: i as f64 / n as f64, t: 0, kernel: String::new(), cfg: c.clone(),
                         y: [y, y, f64::NAN, f64::NAN], w: 1.0, bv: calib::BENCH_VERSION, ..Default::default() }
        }).collect();
        let mut cal = calib::Calibration::default();
        cal.put_session(calib::Phase::Load, 1, rows);
        for f in &facs { cal.refs.insert(f.key.clone(), f.reference.clone()); }
        p.calibration = Some(cal);
        p
    }

    #[test]
    fn mglru_ttl_omits_unrepresentable_legacy_doses() {
        let key = tune::MGLRU_MIN_TTL;
        let mut p = gaining_signature(&[(key, "0", "337")], 0.45);
        let w = Weights::for_goal(Goal::Gaming);
        assert_eq!(get(&decide_weighted(Goal::Gaming, &p, w).0, key), Some(&json!(337)));
        p.mglru_ttl_step_ms = 4;
        assert!(get(&decide_weighted(Goal::Gaming, &p, w).0, key).is_none());

        let mut p = with_defaults(legion(), &[(key, "337")]);
        p.mglru_ttl_step_ms = 4;
        let (decisions, _, notes) = decide_weighted(Goal::Desktop, &p, Weights::for_goal(Goal::Desktop));
        assert!(get(&decisions, key).is_none());
        assert!(notes.iter().any(|n| n.contains("min_ttl_ms 337 omitted")), "{notes:?}");
    }

    #[test]
    fn measurements_do_not_buy_off_a_rules_stability_cost() {
        // Both knobs measure +0.1 on latency and throughput (+0.16 for gaming). The plain one is taken;
        // working-set protection carries the rule's OOM risk (-0.25), which no benchmark can see: the
        // joint pass used to weigh modesty only and took it.
        let p = gaining_signature(&[("mm.lru_gen_min_ttl", "0", "1000"), ("vm.page_lock_unfairness", "5", "3")], 0.1);
        let (d, _, notes) = decide_weighted(Goal::Gaming, &p, Weights::for_goal(Goal::Gaming));
        assert_eq!(get(&d, "vm.page_lock_unfairness"), Some(&json!(3)), "{notes:?}");
        assert_ne!(get(&d, "mm.lru_gen_min_ttl"), Some(&json!(1000)), "{notes:?}");
        // A gain that does exceed the risk still wins: the cost is a price, not a ban.
        let p = gaining_signature(&[("mm.lru_gen_min_ttl", "0", "1000"), ("vm.page_lock_unfairness", "5", "3")], 0.45);
        let (d, _, notes) = decide_weighted(Goal::Gaming, &p, Weights::for_goal(Goal::Gaming));
        assert_eq!(get(&d, "mm.lru_gen_min_ttl"), Some(&json!(1000)), "{notes:?}");
    }

    /// A combination the calibration's memory brake stopped twice is soft-unsafe: a modest measured
    /// gain no longer buys it, a large one still does (a price, not a ban like an OOM kill).
    #[test]
    fn soft_unsafe_combinations_pay_a_stability_cost() {
        let knob = [("vm.page_lock_unfairness", "5", "3")];
        let soft = vec![("vm.page_lock_unfairness".to_string(), "3".to_string())];
        let mut p = gaining_signature(&knob, 0.1);
        let (d, _, _) = decide_weighted(Goal::Gaming, &p, Weights::for_goal(Goal::Gaming));
        assert_eq!(get(&d, "vm.page_lock_unfairness"), Some(&json!(3)));
        p.calibration.as_mut().unwrap().soft_unsafe = vec![soft.clone()];
        let (d, _, notes) = decide_weighted(Goal::Gaming, &p, Weights::for_goal(Goal::Gaming));
        assert_ne!(get(&d, "vm.page_lock_unfairness"), Some(&json!(3)), "{notes:?}");
        let mut p = gaining_signature(&knob, 0.4);
        p.calibration.as_mut().unwrap().soft_unsafe = vec![soft];
        let (d, _, notes) = decide_weighted(Goal::Gaming, &p, Weights::for_goal(Goal::Gaming));
        assert_eq!(get(&d, "vm.page_lock_unfairness"), Some(&json!(3)), "{notes:?}");
    }

    #[test]
    fn blind_benchmarks_do_not_overturn_a_rule_backed_knob() {
        // zram swap: the rule wants swappiness 150; the calibration measured 150 against the boot 60
        // and saw nothing (noise only). Before, the zero-effect candidates lost to the boot value and
        // the rule was skipped: swappiness went back to 60.
        // Over many draws of the noise: KEEP_Z gives the rule up on a chance result worse than one
        // standard deviation, about one draw in six, so a single draw says little.
        let kept = (1..=100).filter(|seed| {
            let p = gaining_signature_of(*seed, &[("vm.swappiness", "60", "150"), ("vm.page_lock_unfairness", "5", "3")], 0.0);
            get(&decide_weighted(Goal::Gaming, &p, Weights::for_goal(Goal::Gaming)).0, "vm.swappiness") == Some(&json!(150))
        }).count();
        assert!(kept >= 75, "the rule's value kept in {kept} of 100 draws of pure noise");
        // Seen and credibly harmful: the measurement decides.
        let p = gaining_signature(&[("vm.swappiness", "60", "150"), ("vm.page_lock_unfairness", "5", "3")], -0.2);
        let (d, _, _) = decide_weighted(Goal::Gaming, &p, Weights::for_goal(Goal::Gaming));
        assert_ne!(get(&d, "vm.swappiness"), Some(&json!(150)), "{d:?}");
    }

    #[test]
    fn joint_model_keeps_observability_for_previously_unhandled_keys() {
        let key = "vm.page_lock_unfairness";
        let p = gaining_signature(&[(key, "5", "3"), ("vm.swappiness", "60", "150")], 0.0);
        let Decided { seen, .. } = decide_full(Goal::Gaming, &p, Weights::for_goal(Goal::Gaming));
        assert!(seen.get(key).is_some_and(|verdict| *verdict != Some(true)));
    }

    #[test]
    fn preferred_core_scheduling_is_not_overturned_by_the_ballast_bias() {
        // Load-phase rows logged before sched.itmt left the plan: the ballast's spinners took the
        // preferred cores, so "0" measured better. Such rows must not switch preferred cores off.
        let p = gaining_signature(&[("sched.itmt", "1", "0"), ("vm.page_lock_unfairness", "5", "3")], 0.15);
        for g in [Goal::Gaming, Goal::Throughput, Goal::Desktop] {
            let (d, _, notes) = decide_weighted(g, &p, Weights::for_goal(g));
            assert_eq!(get(&d, "sched.itmt"), Some(&json!("1")), "{g:?}: {notes:?}");
        }
    }

    #[test]
    fn the_chosen_dirty_window_is_context_of_the_joint_pass() {
        let p = legion();
        let mut r = Rules { p: &p, g: Goal::Gaming, w: Weights::for_goal(Goal::Gaming), out: Vec::new(), scores: Map::new(), notes: Vec::new(), joint: None,
                            jkeys: BTreeSet::new(), seen: RefCell::new(BTreeMap::new()), measured_only: BTreeMap::new(), risk: BTreeMap::new(), left_out: BTreeMap::new(), relations: RefCell::default(), search: Value::Null, src: "structural", jstat: BTreeMap::new() };
        assert_eq!(r.context_value("vm.dirty"), None);
        dirty_rules(&mut r);
        let w = r.context_value("vm.dirty").expect("window recorded");
        assert!(["0.25", "0.5", "1", "2"].contains(&w.as_str()), "{w}");
    }
    /// The game-session log is read only when it is a regular file: a FIFO there returns at once (a
    /// plain open blocked until a writer came - forever, under pkexec), a symlink is not followed.
    #[test]
    fn session_log_reader_refuses_fifos_and_symlinks() {
        let d = std::env::temp_dir().join(format!("centurion-rr-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&d);
        std::fs::create_dir_all(&d).unwrap();
        let (reg, fifo, link) = (d.join("log"), d.join("fifo"), d.join("link"));
        std::fs::write(&reg, "0123456789").unwrap();
        assert_eq!(read_regular(&reg, 4).as_deref(), Some("0123"), "capped");
        let c = std::ffi::CString::new(fifo.to_string_lossy().as_bytes()).unwrap();
        assert_eq!(unsafe { libc::mkfifo(c.as_ptr(), 0o600) }, 0);
        let t = std::time::Instant::now();
        let (tx, rx) = std::sync::mpsc::channel();
        let f2 = fifo.clone();
        std::thread::spawn(move || { let _ = tx.send(read_regular(&f2, 1024)); });
        assert_eq!(rx.recv_timeout(std::time::Duration::from_secs(5)).expect("must not block on a FIFO"), None);
        assert!(t.elapsed() < std::time::Duration::from_secs(5));
        std::os::unix::fs::symlink(&reg, &link).unwrap();
        assert_eq!(read_regular(&link, 1024), None, "symlinks are not followed");
        let _ = std::fs::remove_dir_all(&d);
    }
    #[test]
    fn game_sessions_set_the_gaming_heat_share() {
        let s = |start: u64, mins: u64| json!({"id": format!("s{start}"), "start": start, "end": start + mins * 60, "game": "g"});
        // Ten two-hour evenings: almost all of it heat-soaked.
        let long: Vec<Value> = (0..10).map(|i| s(i * 86_400, 120)).collect();
        let h = game_heat_share(&long).unwrap();
        assert!((h.share - 115.0 / 120.0).abs() < 1e-9 && h.sessions == 10 && (h.hours - 20.0).abs() < 1e-9);
        let (w, n) = Weights::for_goal(Goal::Gaming).adapted_heat(Goal::Gaming, Some(h));
        assert!(w.heat > 0.7 && w.heat < 0.75 && n.is_some(), "{w:?}");
        // Only the gaming goal; too little play says nothing.
        assert_eq!(Weights::for_goal(Goal::Desktop).adapted_heat(Goal::Desktop, Some(h)).0, Weights::for_goal(Goal::Desktop));
        assert!(game_heat_share(&long[..4]).is_none());
        // Quick 8-minute matches: mostly cool. Launches under a minute and open sessions are left out.
        let mut quick: Vec<Value> = (0..30).map(|i| s(i * 3600, 8)).collect();
        quick.push(json!({"id": "open", "start": 1}));
        quick.push(s(5, 0));
        let q = game_heat_share(&quick).unwrap();
        assert!((q.share - 3.0 / 8.0).abs() < 1e-9 && q.sessions == 30);
        assert!(Weights::for_goal(Goal::Gaming).adapted_heat(Goal::Gaming, Some(q)).0.heat < 0.5);
    }

    #[test]
    fn keys_out_of_the_plan_are_context_not_decisions() {
        // Rows an older version logged for a frequency cap and for dynamic EPP: never a decision of their own.
        let p = gaining_signature(&[("cpu.max_freq_ccd1", "5450000", "3800000"), ("cpu.dynamic_epp", "disabled", "enabled"), ("vm.page_lock_unfairness", "5", "3")], 0.2);
        let (d, _, notes) = decide_weighted(Goal::Throughput, &p, Weights::for_goal(Goal::Throughput));
        assert_eq!(get(&d, "vm.page_lock_unfairness"), Some(&json!(3)), "{notes:?}");
        assert_eq!(int(&d, "cpu.max_freq_ccd1"), 5_450_000, "no rule caps the frequency die for throughput, and no measurement may");
        assert_eq!(get(&d, "cpu.dynamic_epp"), Some(&json!("disabled")), "the goal sets EPP itself");
        // The gaming rule's cap stays the rule's (70 % of the die's maximum), whatever the old rows say.
        let (d, _, _) = decide_weighted(Goal::Gaming, &p, Weights::for_goal(Goal::Gaming));
        assert_eq!(int(&d, "cpu.max_freq_ccd1"), 3_815_000);
    }

    #[test]
    fn evidence_leaves_the_calibration_out_and_keeps_earlier_boots() {
        let mut live = Evidence::default();
        (live.uptime_s, live.allocstall, live.pgscan_direct, live.pgscan_kswapd, live.psi_mem_us) = (4000, 50_000, 900_000, 100_000, 400_000_000);
        assert!(live.reclaim_stalls(), "an hour of ballast looks like a machine that lives in direct reclaim");
        let mut off = Evidence::default();
        (off.uptime_s, off.allocstall, off.pgscan_direct, off.pgscan_kswapd, off.psi_mem_us) = (3600, 49_990, 899_000, 50_000, 399_000_000);
        let mut e = live.minus(&off);
        assert!(!e.reclaim_stalls() && e.direct_reclaim_share().is_none() && e.uptime_s == 400);
        assert_eq!(off.minus(&live).counters(), [0; 13], "never below zero");
        // Earlier boots: 20 h with kswapd doing the work and 1 % of the time stalled on memory.
        let mut h = Evidence::default();
        (h.uptime_s, h.pgscan_kswapd, h.pgscan_direct, h.psi_mem_us) = (72_000, 5_000_000, 100_000, 720_000_000);
        let short = Evidence { uptime_s: 60, ..Default::default() };
        let now = 1_800_000_000;
        e.merge_history(&[("a".into(), now, h.clone()), ("this".into(), now, h.clone()), ("s".into(), now, short)], "this", now);
        assert_eq!((e.history_boots, e.uptime_s), (1, 72_400));
        assert!(e.direct_reclaim_share().is_some_and(|s| s < 0.05) && e.history_hours() > 20.0);
        assert!((e.mem_stall_share.unwrap() - 1.0).abs() < 0.02, "{:?}", e.mem_stall_share);
        // A month-old boot counts half; counters survive the file format.
        let mut old = Evidence::default();
        old.merge_history(&[("a".into(), now - 30 * 86_400, h.clone())], "this", now);
        assert_eq!(old.uptime_s, 36_000);
        assert_eq!(Evidence::from_counters_json(&h.counters_json()).counters(), h.counters());
    }

    #[test]
    fn weights_lean_towards_the_machines_history() {
        let base = Weights::for_goal(Goal::Gaming);
        assert_eq!((Weights::KEYS.len(), base.load, base.heat, base.budget), (9, 0.6, 0.5, 1.0));
        let mut e = Evidence::default();
        (e.uptime_s, e.mem_stall_share, e.io_stall_share, e.cpu_stall_share) = (36_000, Some(1.0), Some(0.0), Some(10.0));
        let (w, notes) = base.adapted(&e);
        assert_eq!((w.footprint, w.storage, w.load), (0.6, base.storage, 0.7), "{notes:?}");
        assert_eq!(notes.iter().map(|n| n.0).collect::<Vec<_>>(), ["footprint", "load"]);
        // Too little history: the goal's own weights. The user's word replaces an adapted weight.
        e.uptime_s = 3600;
        assert_eq!(base.adapted(&e).0, base);
        let o = w.with_overrides(&json!({"footprint": 0.4, "load": 5}));
        assert_eq!((o.footprint, o.load), (0.4, 1.0));
    }

    #[test]
    fn clocksource_watchdog_slack_and_new_audit_bound() {
        let mut p = legion();
        p.cmdline = "root=/dev/nvme0n1p2".into();
        p.current.insert("clock.source".into(), "hpet".into());
        p.current.insert("kernel.nmi_watchdog".into(), "1".into());
        for g in Goal::ALL {
            let d = decide(g, &p);
            assert_eq!(get(&d, "clock.source"), Some(&json!("tsc")), "{g:?}");
            assert_eq!(get(&d, "kernel.nmi_watchdog"), None, "{g:?}: the estimate alone never turns the hard-lockup detector off");
        }
        // Measured idle-power gain on this machine: power saving takes it, gaming (power weight 0.15) does not.
        let mut cal = calib::Calibration::default();
        sig(&mut cal, "kernel.nmi_watchdog", "1", "0", false, calib::Measured { lat: Some(0.0), thr: Some(0.0), pwr: Some(0.12), mem: None, n: 1.0, ns: [1.0; 4] }, 5);
        p.calibration = Some(cal);
        assert_eq!(get(&decide(Goal::PowerSave, &p), "kernel.nmi_watchdog"), Some(&json!("0")));
        assert_eq!(get(&decide(Goal::Gaming, &p), "kernel.nmi_watchdog"), None);
        // A clock the kernel no longer offers is not picked; a watchdog boot parameter is the user's.
        p.clocksources = vec!["hpet".into()];
        p.cmdline = "nmi_watchdog=1".into();
        let d = decide(Goal::PowerSave, &p);
        assert_eq!((get(&d, "clock.source"), get(&d, "kernel.nmi_watchdog")), (None, None));
        assert_eq!(autotune_with(Goal::Gaming, &legion())["preset"]["run"]["timerslack_ns"], json!(1));
        assert!(autotune_with(Goal::Desktop, &legion())["preset"]["run"]["timerslack_ns"].is_null());
        let sched = |v: &Value| v["preset"]["values"].as_object().unwrap().keys().filter(|k| k.starts_with("sched.") || k.starts_with("kernel.sched_")).count();
        assert!(sched(&autotune_with(Goal::Gaming, &legion())) > 0);
        let mut pc = legion();
        pc.project_c = true;
        let v = autotune_with(Goal::Gaming, &pc);
        assert_eq!(sched(&v), 0, "Project C: no EEVDF/BORE/sched_ext decisions");
        assert!(v.to_string().contains("Project C (BMQ/PDS) kernel"));
        let c = ctx(&legion());
        let bad = audit(json!({"vm.percpu_pagelist_high_fraction": 4}).as_object().unwrap(), &c);
        assert!(bad.len() == 1 && bad[0].reject && bad[0].fix == Some(json!(8)));
        assert!(audit(json!({"vm.percpu_pagelist_high_fraction": 0, "vm.extfrag_threshold": 250}).as_object().unwrap(), &c).is_empty());
    }

    #[test]
    fn h15_one_request_reads_the_profile_once() {
        let calls = std::cell::Cell::new(0);
        let provider = || { calls.set(calls.get() + 1); Some(if calls.get() == 1 { "quiet" } else { "performance" }.to_string()) };
        let mut p = legion();
        p.live_profile = resolve_live_profile(&p.target_profile, provider);
        assert_eq!(p.live_profile, Some(Some("quiet".into())));
        let first = target_context(Goal::Gaming, &p);
        assert_eq!(first["profile"], json!("quiet"));
        // Main decision, every variant (shared clones) and the history read the same context.
        for _ in 0..3 { assert_eq!(target_context(Goal::Gaming, &share(&p)), first); }
        assert_eq!(history_entry(Goal::Gaming, &p, Weights::for_goal(Goal::Gaming), &json!({}))["context"], first);
        // The live profile has moved on since: the result says so.
        assert_eq!(profile_drift(&p, provider), Some((Some("quiet".into()), Some("performance".into()))));
        assert_eq!(profile_drift(&p, || Some("quiet".into())), None);
        // A scene's target profile is kept and the provider is not asked.
        let n = calls.get();
        let mut q = legion();
        q.target_profile = Some("balanced".into());
        q.live_profile = resolve_live_profile(&q.target_profile, provider);
        assert_eq!(calls.get(), n);
        assert_eq!(target_context(Goal::Gaming, &q)["profile"], json!("balanced"));
        assert_eq!(profile_drift(&q, provider), None);
    }

    #[test]
    fn h16_a_fixed_knob_takes_part_in_the_unsafe_check() {
        // A (vm.swappiness) boots with 100, not the model's reference 60, and nothing pays for moving it;
        // B (vm.page_cluster 3 -> 1) pays alone; A=100 with B=1 was found unsafe.
        let kv = [("vm.swappiness", "100"), ("vm.page_cluster", "3")];
        let mut p = with_defaults(legion(), &kv);
        for (k, v) in kv { p.current.insert(k.into(), v.into()); }
        p.swap = SwapKind::None;
        let facs = vec![model::Factor { key: "vm.swappiness".into(), reference: "60".into(), values: vec!["100".into()] },
                        model::Factor { key: "vm.page_cluster".into(), reference: "3".into(), values: vec!["1".into()] }];
        let truth = |c: &model::Cfg| if c.iter().any(|(a, _)| a == "vm.page_cluster") { 0.12 } else { 0.0 };
        let mut rng = model::Rng::new(5);
        let mut design = model::initial_design(&facs, 40, &mut rng);
        for _ in 0..10 { design.push(Vec::new()); }
        let n = design.len();
        let rows: Vec<calib::Row> = design.iter().enumerate().map(|(i, c)| calib::Row {
            phase: calib::Phase::Load, sess: 1, pos: i as f64 / n as f64, t: 0, kernel: String::new(), cfg: c.clone(),
            y: [truth(c) + ((rng.unit() + rng.unit()) - 1.0) * 0.02, f64::NAN, f64::NAN, f64::NAN], w: 1.0, bv: calib::BENCH_VERSION, ..Default::default() }).collect();
        let mut cal = calib::Calibration::default();
        cal.put_session(calib::Phase::Load, 1, rows);
        for f in &facs { cal.refs.insert(f.key.clone(), f.reference.clone()); }
        p.calibration = Some(cal);
        let (d, _, _) = decide_weighted(Goal::Gaming, &p, Weights::for_goal(Goal::Gaming));
        assert_eq!(get(&d, "vm.page_cluster").map(vstr).as_deref(), Some("1"), "B alone pays: {d:?}");
        p.calibration.as_mut().unwrap().add_unsafe_set(vec![("vm.swappiness".into(), "100".into()), ("vm.page_cluster".into(), "1".into())]);
        let (d, _, _) = decide_weighted(Goal::Gaming, &p, Weights::for_goal(Goal::Gaming));
        let swap = get(&d, "vm.swappiness").map(vstr).unwrap_or_else(|| "100".into());
        assert!(["100", "60"].contains(&swap.as_str()), "a value that was never run, next to an unsafe one: {swap}");
        assert!(!(swap == "100" && get(&d, "vm.page_cluster").map(vstr).as_deref() == Some("1")), "the unsafe combination came back: {d:?}");
    }

    /// Knobs calibrated from `facs`' references, booted with `boot`; `truth` is the latency gain.
    fn latency_signature(boot: &[(&str, &str)], facs: &[model::Factor], n: usize, noise: f64, truth: impl Fn(&str, &str) -> f64) -> Profile {
        let mut p = with_defaults(legion(), boot);
        for (k, v) in boot { p.current.insert(k.to_string(), v.to_string()); }
        let mut rng = model::Rng::new(3);
        let mut design = model::initial_design(facs, n, &mut rng);
        for _ in 0..n / 6 { design.push(Vec::new()); }
        let n = design.len();
        let rows: Vec<calib::Row> = design.iter().enumerate().map(|(i, c)| calib::Row {
            phase: calib::Phase::Load, sess: 1, pos: i as f64 / n as f64, t: 0, kernel: String::new(), cfg: c.clone(),
            y: [c.iter().map(|(k, v)| truth(k, v)).sum::<f64>() + ((rng.unit() + rng.unit()) - 1.0) * noise, f64::NAN, f64::NAN, f64::NAN],
            w: 1.0, bv: calib::BENCH_VERSION, ..Default::default() }).collect();
        let mut cal = calib::Calibration::default();
        cal.put_session(calib::Phase::Load, 1, rows);
        for f in facs { cal.refs.insert(f.key.clone(), f.reference.clone()); }
        p.calibration = Some(cal);
        p
    }
    fn factor(k: &str, r: &str, v: &[&str]) -> model::Factor { model::Factor { key: k.into(), reference: r.into(), values: v.iter().map(|s| s.to_string()).collect() } }

    /// AT-08: the machine boots with another value than the calibration started from.
    #[test]
    fn a_boot_value_other_than_the_calibrations_is_weighed() {
        let facs = [factor("vm.page_lock_unfairness", "5", &["3", "8"]), factor("vm.extfrag_threshold", "500", &["250", "750"])];
        // Truth: 3 is 12 % better than the calibration's 5 and 20 % better than the boot value 8.
        let truth = |k: &str, v: &str| match (k, v) { ("vm.page_lock_unfairness", "3") => 0.12, ("vm.page_lock_unfairness", "8") => -0.08, _ => 0.0 };
        let w = Weights::for_goal(Goal::Gaming);
        let run = |boot: &str, truth: &dyn Fn(&str, &str) -> f64| {
            let p = latency_signature(&[("vm.page_lock_unfairness", boot), ("vm.extfrag_threshold", "500")], &facs, 60, 0.02, truth);
            let d = decide_full(Goal::Gaming, &p, w);
            let gain = predict(Goal::Gaming, &p, w, &d.decisions)["latency"][0].as_f64().unwrap_or(0.0);
            let effect = |r: &str, v: &str| p.calibration.as_ref().unwrap().get("vm.page_lock_unfairness", r, v, calib::Blend { load: w.load, io: 0.0 }).and_then(|m| m.lat);
            (get(&d.decisions, "vm.page_lock_unfairness").map(vstr), gain, effect("8", "3"), effect("8", "5"), d.notes)
        };
        let (value, gain, best, back, _) = run("8", &truth);
        assert_eq!(value.as_deref(), Some("3"));
        assert!((gain - 0.20).abs() < 0.03, "counted from the boot value, not from the calibration's: {gain}");
        assert!((best.unwrap() - 0.20).abs() < 0.03 && (back.unwrap() - 0.08).abs() < 0.03, "{best:?} {back:?}");
        // The calibration's own reference is a candidate too, and the best value stays when it is the boot value.
        let (value, gain, ..) = run("8", &|k, v| if (k, v) == ("vm.page_lock_unfairness", "8") { -0.15 } else { 0.0 });
        assert!(matches!(value.as_deref(), Some("3" | "5")), "{value:?}");
        assert!((gain - 0.15).abs() < 0.04, "{gain}");
        let (value, gain, ..) = run("3", &truth);
        assert!(value.map_or(true, |v| v == "3"));
        assert_eq!(gain, 0.0, "nothing changes: nothing is gained");
        // Never measured: no effect is made up, the knob is left alone and the notes say so.
        let (value, _, best, _, notes) = run("16", &truth);
        assert!(value.map_or(true, |v| v == "16"));
        assert!(best.is_some());
        assert!(notes.iter().any(|n| n.contains("never measured") && n.contains("vm.page_lock_unfairness = 16")), "{notes:?}");
    }

    /// Small measured gains count; knobs without an effect stay alone.
    #[test]
    fn small_measured_gains_are_taken_and_null_knobs_left_alone() {
        let facs = [factor("vm.page_lock_unfairness", "5", &["3"]), factor("vm.extfrag_threshold", "500", &["250"]),
                    factor("sched.nr_migrate", "32", &["16"]), factor("vm.stat_interval", "1", &["2"])];
        let boot = [("vm.page_lock_unfairness", "5"), ("vm.extfrag_threshold", "500"), ("sched.nr_migrate", "32"), ("vm.stat_interval", "1")];
        let truth = |k: &str, _: &str| if matches!(k, "vm.page_lock_unfairness" | "vm.extfrag_threshold") { 0.04 } else { 0.0 };
        let p = latency_signature(&boot, &facs, 160, 0.02, truth);
        let d = decide(Goal::Gaming, &p);
        let changed: Vec<&str> = boot.iter().filter(|(k, v)| get(&d, k).is_some_and(|x| vstr(x) != *v)).map(|(k, _)| *k).collect();
        assert_eq!(changed, ["vm.page_lock_unfairness", "vm.extfrag_threshold"]);
    }

    #[test]
    fn joint_model_keeps_synergy_and_drops_redundancy() {
        let kv = [("vm.swappiness", "60"), ("vm.page_cluster", "3"), ("vm.vfs_cache_pressure", "100"), ("vm.page_lock_unfairness", "5")];
        let mut p = with_defaults(legion(), &kv);
        for (k, v) in kv { p.current.insert(k.into(), v.into()); }
        // Disk swap without a swap rule in play: the swap rules' own values (zram: 150 / 0) are not in
        // this synthetic log, and a rule's unmeasured value is never searched over.
        p.swap = SwapKind::None;
        let facs = vec![model::Factor { key: "vm.swappiness".into(), reference: "60".into(), values: vec!["100".into()] },
                        model::Factor { key: "vm.page_cluster".into(), reference: "3".into(), values: vec!["1".into()] },
                        model::Factor { key: "vm.vfs_cache_pressure".into(), reference: "100".into(), values: vec!["50".into()] },
                        model::Factor { key: "vm.page_lock_unfairness".into(), reference: "5".into(), values: vec!["3".into()] }];
        // Truth (latency): swappiness and page_cluster only pay together; vfs_cache_pressure and compaction do the same job (redundant).
        let truth = |c: &model::Cfg| {
            let has = |k: &str| c.iter().any(|(a, _)| a == k);
            let mut y = 0.0;
            if has("vm.swappiness") { y += 0.02; }
            if has("vm.page_cluster") { y += 0.02; }
            if has("vm.swappiness") && has("vm.page_cluster") { y += 0.12; }
            if has("vm.vfs_cache_pressure") { y += 0.10; }
            if has("vm.page_lock_unfairness") { y += 0.10; }
            if has("vm.vfs_cache_pressure") && has("vm.page_lock_unfairness") { y -= 0.10; }
            y
        };
        let mut rng = model::Rng::new(11);
        let mut design = model::initial_design(&facs, 70, &mut rng);
        for _ in 0..12 { design.push(Vec::new()); }
        let n = design.len();
        let rows: Vec<calib::Row> = design.iter().enumerate().map(|(i, c)| calib::Row {
            phase: calib::Phase::Load, sess: 1, pos: i as f64 / n as f64, t: 0, kernel: String::new(), cfg: c.clone(),
            y: [truth(c) + ((rng.unit() + rng.unit()) - 1.0) * 0.04, f64::NAN, f64::NAN, f64::NAN], w: 1.0, bv: calib::BENCH_VERSION, ..Default::default() }).collect();
        let mut cal = calib::Calibration::default();
        cal.put_session(calib::Phase::Load, 1, rows);
        for f in &facs { cal.refs.insert(f.key.clone(), f.reference.clone()); }
        let joint = cal.joint([1.0; 4], calib::Blend { load: 0.5, io: 1.0 }).unwrap();
        assert_eq!(assess_seen(&joint, "vm.swappiness").tests, 1, "only latency has observations");
        p.calibration = Some(cal);
        let (d, _, notes) = decide_weighted(Goal::Gaming, &p, Weights::for_goal(Goal::Gaming));
        assert_eq!((get(&d, "vm.swappiness").map(vstr), get(&d, "vm.page_cluster").map(vstr)), (Some("100".into()), Some("1".into())), "synergy kept: {d:?}");
        let redundant = [get(&d, "vm.vfs_cache_pressure").is_some(), get(&d, "vm.page_lock_unfairness").is_some()];
        assert_eq!(redundant.iter().filter(|x| **x).count(), 1, "exactly one of the redundant pair: {d:?}");
        assert!(notes.iter().any(|n| n.starts_with("Joint model")), "{notes:?}");
        // An unsafe combination is never picked.
        let mut q = p.clone();
        q.calibration.as_mut().unwrap().add_unsafe_set(vec![("vm.swappiness".into(), "100".into()), ("vm.page_cluster".into(), "1".into())]);
        let (d2, _, _) = decide_weighted(Goal::Gaming, &q, Weights::for_goal(Goal::Gaming));
        assert!(!(get(&d2, "vm.swappiness").is_some() && get(&d2, "vm.page_cluster").is_some()), "{d2:?}");
    }

    /// One knob ("vm.page_lock_unfairness" 5 -> 3) that buys throughput with power, measured in a
    /// recorded context (Performance on AC, Dynamic Boost 25 W on a 150 W GPU).
    fn tradeoff_signature(thr: f64, pwr: f64) -> Profile {
        let mut p = with_defaults(legion(), &[("vm.page_lock_unfairness", "5")]);
        p.current.insert("vm.page_lock_unfairness".into(), "5".into());
        p.target_profile = Some("performance".into());
        let mut cal = calib::Calibration::default();
        let cx = cal.add_context(json!({"profile": "performance", "power": "ac", "limits": {"gpu_nv_ctgp": 150, "gpu_nv_ppab": 25}}));
        let mut rng = model::Rng::new(4);
        let rows: Vec<calib::Row> = (0..60).map(|i| {
            let on = i % 2 == 1;
            let n = |rng: &mut model::Rng| ((rng.unit() + rng.unit()) - 1.0) * 0.01;
            calib::Row { phase: calib::Phase::Load, sess: 1, pos: i as f64 / 60.0, t: i, kernel: String::new(),
                         cfg: if on { vec![("vm.page_lock_unfairness".into(), "3".into())] } else { vec![] },
                         y: [n(&mut rng), if on { thr } else { 0.0 } + n(&mut rng), if on { pwr } else { 0.0 } + n(&mut rng), f64::NAN], w: 1.0,
                         bv: calib::BENCH_VERSION, cx: cx.clone(), ..Default::default() }
        }).collect();
        cal.put_session(calib::Phase::Load, 1, rows);
        cal.refs.insert("vm.page_lock_unfairness".into(), "5".into());
        cal.ref_w.insert("game_w".into(), 40.0);
        p.calibration = Some(cal);
        p
    }

    #[test]
    fn cpu_gpu_budget_credits_power_only_where_it_applies() {
        let p = tradeoff_signature(0.15, -0.25);
        let w = Weights::for_goal(Goal::Gaming);
        let mut notes = Vec::new();
        let assumed = measurement_frame(Goal::Gaming, &p, w, &mut notes);
        // Firmware-derived: c = min(1, 25 / (0.3 * 40)) = 1, eps 0.35, k = 0.35 * 40 / 175 = 0.08 -> +0.6 * 0.08.
        assert!((assumed.power - (w.power + 0.6 * 0.35 * 40.0 / 175.0)).abs() < 1e-9, "{assumed:?} {notes:?}");
        assert!(notes.iter().any(|n| n.contains("assumed")));
        // A coupling measured in this context replaces the firmware estimate.
        let coupled = |context: Value| {
            let mut p = tradeoff_signature(0.15, -0.25);
            p.calibration.as_mut().unwrap().coupling = Some(json!({"c": 0.8, "eps": 0.5, "cpu_w": 50.0, "gpu_w": 170.0, "reliable": true, "context": context}));
            let mut notes = Vec::new();
            (measurement_frame(Goal::Gaming, &p, w, &mut notes).power, notes)
        };
        let here = |profile: &str, ppab: i64, adapter: Value| json!({"profile": profile, "power": "ac",
            "limits": {"gpu_nv_ctgp": 150, "gpu_nv_ppab": ppab}, "adapter": adapter});
        let (measured, _) = coupled(here("performance", 25, Value::Null));
        assert!((measured - (w.power + 0.6 * 0.8 * 0.5 * 50.0 / 170.0)).abs() < 1e-9);
        // Measured in another profile, with another Dynamic Boost, on a USB-C adapter, or before contexts were
        // recorded: the firmware estimate stands, with a note why.
        for other in [here("quiet", 25, Value::Null), here("performance", 10, Value::Null), here("performance", 25, json!("usb-c 100 W")), Value::Null] {
            let (power, notes) = coupled(other.clone());
            assert!((power - assumed.power).abs() < 1e-9, "{other}");
            assert!(notes.iter().any(|n| n.contains("another profile")), "{other} {notes:?}");
        }
        // No credit: desktop (budget 0), on battery, without an NVIDIA dGPU.
        assert_eq!(measurement_frame(Goal::Desktop, &p, Weights::for_goal(Goal::Desktop), &mut Vec::new()).power, Weights::for_goal(Goal::Desktop).power);
        let mut p3 = tradeoff_signature(0.15, -0.25);
        p3.on_ac = Some(false);
        assert_eq!(measurement_frame(Goal::Gaming, &p3, w, &mut Vec::new()).power, w.power);
        p3.on_ac = Some(true);
        p3.nvidia_dgpu = false;
        assert_eq!(measurement_frame(Goal::Gaming, &p3, w, &mut Vec::new()).power, w.power);
    }

    #[test]
    fn field_stability_cost_reaches_the_decision() {
        let mut p = legion();
        assert_eq!(p.learned_risk("vm.swappiness"), Some(0.0));
        p.field_risk.insert("vm.swappiness".into(), crate::stability::KeyRisk { key: "vm.swappiness".into(), h_on: 10.0, e_on: 6.0, h_off: 20.0, e_off: 0.0, p: 0.99, risk: -0.45 });
        assert_eq!(p.learned_risk("vm.swappiness"), Some(-0.45));
        p.outcomes.insert("vm.swappiness".into(), defaults::Outcome { applies: 1, rollbacks: 2, ..Default::default() });
        assert_eq!(p.learned_risk("vm.swappiness"), None, "two guard rollbacks still retire the key");
    }

    #[test]
    fn variant_changes_keep_sorted_additions_removals_and_edits() {
        let base = VariantValues::from([("b", "1".into()), ("c", "2".into()), ("d", "3".into()), ("f", "4".into())]);
        let other = VariantValues::from([("a", "0".into()), ("c", "2".into()), ("d", "5".into()), ("e", "6".into())]);
        assert_eq!(changes(&base, &other).collect::<Vec<_>>(), vec![
            ("a", None, Some("0")), ("b", Some("1"), None), ("d", Some("3"), Some("5")),
            ("e", None, Some("6")), ("f", Some("4"), None),
        ]);
        assert_eq!(changes(&base, &base).count(), 0);
        assert_eq!(changes(&base, &VariantValues::new()).count(), base.len());
    }

    #[test]
    fn alternatives_and_sensitivity_show_the_trade_off() {
        let p = tradeoff_signature(0.30, -0.40);
        let w = Weights::for_goal(Goal::Gaming);
        let (d, _, _) = decide_weighted(Goal::Gaming, &p, w);
        assert_eq!(get(&d, "vm.page_lock_unfairness"), Some(&json!(3)), "gaming takes the throughput");
        let (_, Explored { alternatives: alts, sensitivity: sens, predicted: pred }) = explore(Goal::Gaming, &p, w);
        let cool = alts.iter().find(|a| a["label"].as_str().unwrap().starts_with("Cooler")).expect("a cooler alternative");
        assert!(cool["changes"].as_array().unwrap().iter().any(|c| c["key"] == "vm.page_lock_unfairness" && c["from"] == "3"), "{cool}");
        assert!(pred["throughput"][0].as_f64().unwrap() > 0.2 && pred["power"][0].as_f64().unwrap() < -0.3, "{pred}");
        assert!(sens.iter().all(|s| s["flips"].as_array().is_some_and(|f| !f.is_empty())));
        // The main decision's frame is back in place after exploring.
        let (d2, _, _) = decide_weighted(Goal::Gaming, &p, w);
        assert_eq!(d, d2);
    }
}

#[cfg(test)]
mod perf_bench {
    use super::*;

    /// A full-size signature (every phase at its row cap, ~30 knobs, every objective measured).
    pub(crate) fn big_profile(retuned: bool) -> Profile { sized_profile(retuned, 1) }

    /// The same with `part` times fewer runs, for tests that only need a model.
    pub(crate) fn sized_profile(retuned: bool, part: usize) -> Profile {
        let idle_load: &[(&str, &str, &[&str])] = &[
            ("vm.swappiness", "60", &["100", "133", "150", "180"]), ("vm.page_cluster", "3", &["0", "1"]),
            ("vm.vfs_cache_pressure", "100", &["50", "200"]), ("vm.watermark_boost_factor", "15000", &["0", "5000"]),
            ("vm.compaction_proactiveness", "20", &["0", "10", "40"]), ("vm.min_free_kbytes", "67584", &["33792", "135168"]),
            ("mm.lru_gen_min_ttl", "0", &["1000"]), ("vm.stat_interval", "1", &["10"]), ("vm.page_lock_unfairness", "5", &["1", "20"]),
            ("zswap.max_pool_percent", "20", &["10", "30"]), ("sched.migration_cost_ns", "500000", &["250000", "1000000", "5000000"]),
            ("sched.nr_migrate", "32", &["8", "128"]), ("vm.percpu_pagelist_high_fraction", "0", &["8", "32", "128"]),
            ("vm.extfrag_threshold", "500", &["250", "750"]), ("kernel.split_lock_mitigate", "1", &["0"]),
            ("kernel.nmi_watchdog", "1", &["0"]), ("kernel.sched_autogroup_enabled", "1", &["0"]),
            ("vm.max_map_count", "65530", &["131060", "1048576"]), ("vm.dirty_expire_centisecs", "3000", &["1500", "6000"]),
            ("vm.dirty_writeback_centisecs", "500", &["250", "1000"]),
        ];
        let io: &[(&str, &str, &[&str])] = &[
            ("blk.read_ahead_kb", "128", &["32", "64", "256", "512"]), ("blk.wbt_lat_usec", "2000", &["0", "1000", "4000", "8000"]),
            ("blk.nomerges", "0", &["1", "2"]), ("blk.rq_affinity", "1", &["0", "2"]), ("blk.nr_requests", "256", &["64", "128"]),
            ("blk.max_sectors_kb", "1280", &["320", "640"]),
        ];
        let dev: &[(&str, &str, &[&str])] = &[
            ("snd.hda_power_save", "1", &["0", "10"]), ("usb.autosuspend_ms", "2000", &["-1", "500", "10000"]),
            ("pm.nvme_latency_us", "100000", &["0", "10000"]), ("gpu.amdgpu_abm", "0", &["1", "3"]),
        ];
        let all: Vec<(&str, &str, &[&str])> = idle_load.iter().chain(io).chain(dev).copied().filter(|(k, _, _)| tune::find(k).is_some()).collect();
        let kv: Vec<(&str, &str)> = all.iter().map(|(k, r, _)| (*k, *r)).collect();
        let mut p = super::tests::with_defaults(super::tests::legion(), &kv);
        for (k, v) in &kv { p.current.insert(k.to_string(), v.to_string()); }
        let mut cal = calib::Calibration::default();
        let mut rng = model::Rng::new(77);
        let mut t = 1_000u64;
        for (phase, set, n, per) in [(calib::Phase::Idle, idle_load, 1100usize, 100usize), (calib::Phase::Load, idle_load, 1100, 100),
                                     (calib::Phase::Io, io, 600, 100), (calib::Phase::Dev, dev, 300, 60)] {
            let n = n / part;
            let facs: Vec<model::Factor> = set.iter().filter(|(k, _, _)| tune::find(k).is_some())
                .map(|(k, r, v)| model::Factor { key: k.to_string(), reference: r.to_string(), values: v.iter().map(|s| s.to_string()).collect() }).collect();
            let eff: BTreeMap<(String, String), [f64; 4]> = facs.iter().flat_map(|f| f.values.iter().map(|v| (f.key.clone(), v.clone()))).map(|kv| {
                let e = [(rng.unit() - 0.5) * 0.08, (rng.unit() - 0.5) * 0.08, (rng.unit() - 0.5) * 0.08, (rng.unit() - 0.5) * 0.08];
                (kv, e)
            }).collect();
            let design = model::initial_design(&facs, n, &mut rng);
            let mut rows = Vec::new();
            for (i, c) in design.iter().enumerate() {
                let c = if i % 8 == 0 { Vec::new() } else { c.clone() };
                let mut y = [0.0; 4];
                for kv in &c { if let Some(e) = eff.get(kv) { for (out, effect) in y.iter_mut().zip(e.iter()) { *out += *effect; } } }
                for v in &mut y { *v += ((rng.unit() + rng.unit() + rng.unit()) - 1.5) * 0.04; }
                if phase == calib::Phase::Dev { y[0] = f64::NAN; y[1] = f64::NAN; y[3] = f64::NAN; }
                t += 7;
                rows.push(calib::Row { phase, sess: (phase.idx() * 1000 + i / per) as u64, pos: (i % per) as f64 / per as f64, t, kernel: String::new(), cfg: c,
                                       y, w: 1.0, bv: calib::BENCH_VERSION, ..Default::default() });
            }
            let mut by: BTreeMap<u64, Vec<calib::Row>> = BTreeMap::new();
            for r in rows { by.entry(r.sess).or_default().push(r); }
            for (s, r) in by { cal.put_session(phase, s, r); }
            for f in &facs { cal.refs.insert(f.key.clone(), f.reference.clone()); }
        }
        cal.now = t;
        if retuned { for ph in [calib::Phase::Idle, calib::Phase::Load, calib::Phase::Io, calib::Phase::Dev] { cal.retune(ph, 1); } }
        // Like a file read back: no cached fits.
        let mut cal = calib::Calibration::from_json(&cal.to_json());
        cal.invalidate();
        p.calibration = Some(cal);
        p
    }

    #[test]
    #[ignore]
    fn bench_big_signature() {
        for retuned in [true, false] {
            let t = std::time::Instant::now();
            let p = big_profile(retuned);
            eprintln!("build (retuned={retuned}): {:?}", t.elapsed());
            {
                let c = p.calibration.as_ref().unwrap();
                for ph in [calib::Phase::Idle, calib::Phase::Load, calib::Phase::Io, calib::Phase::Dev] {
                    let t = std::time::Instant::now();
                    let pf = c.phase_fit(ph);
                    eprintln!("  fit {:?}: {:?} ({} rows)", ph, t.elapsed(), pf.map_or(0, |f| f.set.nrows()));
                }
                let w = Weights::for_goal(Goal::Gaming);
                let t = std::time::Instant::now();
                let _ = decide_weighted(Goal::Gaming, &p, w);
                eprintln!("  warm decide: {:?}", t.elapsed());
            }
            for (label, w) in [("default", Weights::for_goal(Goal::Gaming)),
                               ("custom", Weights::for_goal(Goal::Gaming).with_overrides(&json!({"power": 0.8, "storage": 1.0, "heat": 0.3, "footprint": 0.7})))] {
                let p = { let mut q = p.clone(); if let Some(c) = q.calibration.as_mut() { c.invalidate(); } q };
                let t = std::time::Instant::now();
                let _ = prefit(Goal::Gaming, &p);
                let t1 = t.elapsed();
                let (main, _) = explore(Goal::Gaming, &p, w);
                let out = assemble(Goal::Gaming, &p, w, main);
                eprintln!("  {label}: fit {:?}, decide + explore {:?}, {} values", t1, t.elapsed(), out["preset"]["values"].as_object().map_or(0, |m| m.len()));
            }
            // Two autotune runs in a row (separate processes): the second takes the kept fits.
            let dir = std::env::temp_dir().join(format!("ct-fitstore-{}", std::process::id()));
            std::env::set_var("XDG_CACHE_HOME", &dir);
            let mut outs = Vec::new();
            for (label, w) in [("store: first", Weights::for_goal(Goal::Gaming)),
                               ("store: custom weights", Weights::for_goal(Goal::Gaming).with_overrides(&json!({"power": 0.8, "storage": 1.0})))] {
                let p = { let mut q = p.clone(); if let Some(c) = q.calibration.as_mut() { c.invalidate(); c.use_fit_store(); } q };
                let t = std::time::Instant::now();
                let _ = prefit(Goal::Gaming, &p);
                p.calibration.as_ref().unwrap().save_fit_store();
                let t1 = t.elapsed();
                let out = assemble(Goal::Gaming, &p, w, decide_full(Goal::Gaming, &p, w));
                eprintln!("  {label}: fit {:?} [{}], total {:?}", t1, p.calibration.as_ref().unwrap().fit_store_line().unwrap_or_default(), t.elapsed());
                outs.push((w, p));
                let _ = out;
            }
            // The kept fits decide exactly as fresh ones.
            let (w, kept) = (outs[1].0, &outs[1].1);
            let fresh = { let mut q = p.clone(); if let Some(c) = q.calibration.as_mut() { c.invalidate(); } q };
            let _ = prefit(Goal::Gaming, &fresh);
            assert_eq!(assemble(Goal::Gaming, kept, w, decide_full(Goal::Gaming, kept, w))["preset"],
                       assemble(Goal::Gaming, &fresh, w, decide_full(Goal::Gaming, &fresh, w))["preset"]);
            let _ = std::fs::remove_dir_all(&dir);
            std::env::remove_var("XDG_CACHE_HOME");
        }
    }
}

#[cfg(test)]
mod persist_tests {
    use super::*;

    #[test]
    fn seen_history_requires_the_same_method_context_and_weights() {
        let context = json!({"profile": "quiet", "power": "ac"});
        let weights = Weights::for_goal(Goal::Gaming).to_json();
        let saved = json!({"method": SEEN_METHOD, "context": context, "weights": weights,
                           "verdicts": {"seen": true, "unknown": null}});
        assert_eq!(seen_history(&saved, &context, &weights), BTreeMap::from([("seen".to_owned(), true)]));
        assert!(seen_history(&saved, &json!({"profile": "custom"}), &weights).is_empty());
        assert!(seen_history(&saved, &context, &Weights::for_goal(Goal::Desktop).to_json()).is_empty());
        assert!(seen_history(&json!({"seen": true}), &context, &weights).is_empty());
    }

    /// Review 98a6bee, finding 19: started under profile A, finished under B.
    #[test]
    fn a_run_whose_context_changed_does_not_feed_the_next_decision() {
        let dir = std::env::temp_dir().join(format!("autotune-persist-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        let (hist, seen_path) = (dir.join("autotune-history.jsonl"), dir.join("autotune-seen.json"));
        let entry = |v: i64| json!({"t": v, "goal": Goal::Gaming.key(), "values": {"x": v}});
        // Another goal's run stored its verdicts after this one had started: they stay.
        std::fs::write(&seen_path, json!({"desktop": {"verdicts": {"other": true}}}).to_string()).unwrap();
        // A steady run is recorded normally.
        persist_run(&hist, &seen_path, Goal::Gaming, entry(1), &json!({"k": true}), true);
        let seen_before = std::fs::read_to_string(&seen_path).unwrap();
        assert_eq!(history_last(&hist, Goal::Gaming).unwrap()["t"], 1);
        // The profile changed during the decision: audit line only.
        persist_run(&hist, &seen_path, Goal::Gaming, entry(2), &json!({"k": false}), false);
        assert_eq!(std::fs::read_to_string(&seen_path).unwrap(), seen_before);
        assert_eq!(history_last(&hist, Goal::Gaming).unwrap()["t"], 1);
        let text = std::fs::read_to_string(&hist).unwrap();
        assert!(text.lines().any(|l| l.contains("\"invalid\":\"context_changed\"")));
        // The next steady run is compared with the last valid one and recorded.
        persist_run(&hist, &seen_path, Goal::Gaming, entry(3), &json!({"k": false}), true);
        assert_eq!(history_last(&hist, Goal::Gaming).unwrap()["t"], 3);
        assert_eq!(read_seen(&seen_path)[Goal::Gaming.key()]["verdicts"]["k"], false);
        assert_eq!(read_seen(&seen_path)["desktop"]["verdicts"]["other"], true);
        let _ = std::fs::remove_dir_all(&dir);
    }
}

#[cfg(test)]
mod forecast_tests {
    use super::*;

    fn ask(p: &Profile, values: Value, table: bool) -> Value { forecast(Goal::Gaming, p, values.as_object().unwrap(), table) }

    #[test]
    fn without_a_calibration_nothing_is_claimed() {
        let mut p = super::perf_bench::sized_profile(true, 8);
        p.calibration = None;
        assert_eq!(ask(&p, json!({"vm.swappiness": 100}), true), json!({"ok": true, "calibrated": false}));
    }

    #[test]
    fn a_plan_adds_up_and_names_what_it_cannot_place() {
        let p = super::perf_bench::sized_profile(true, 8);
        let none = ask(&p, json!({}), false);
        assert_eq!(none["changed"], 0);
        assert!(none["change"].as_object().unwrap().values().all(|v| v[0] == 0.0), "{none}");
        let out = ask(&p, json!({"vm.swappiness": "100", "vm.page_cluster": "0", "kernel.split_lock_mitigate": "9"}), true);
        for (n, now) in out["now"].as_object().unwrap() {
            let mean = |v: &Value| v[0].as_f64().unwrap();
            assert!((mean(now) + mean(&out["change"][n]) - mean(&out["then"][n])).abs() < 0.0021, "{n}: {out}");
        }
        let table = out["table"].as_object().unwrap();
        assert!(!table.is_empty());
        for key in out["per_key"].as_object().unwrap().keys() { assert!(table.contains_key(key), "{key}"); }
        let unknown: Vec<&str> = out["unknown"].as_array().unwrap().iter().filter_map(Value::as_str).collect();
        assert!(!unknown.contains(&"vm.swappiness"), "{unknown:?}");
        // Grouped model rows come with the settings they stand for.
        for (model, rows) in out["groups"].as_object().into_iter().flatten() { assert_eq!(rows, &json!(group_rows(model))); }
    }
}
#[cfg(test)]
mod workload_tests {
    use super::tests::{gaining_signature, legion, meas, researched_legion, sig, with_defaults};
    use super::*;

    fn plan(g: Goal, p: &Profile) -> Value { autotune_with(g, p) }
    fn value(out: &Value, k: &str) -> Option<String> { out["preset"]["values"].get(k).map(vstr) }
    fn row<'a>(out: &'a Value, list: &str, k: &str) -> Option<&'a Value> { out[list].as_array().unwrap().iter().find(|d| d["key"] == k) }
    fn code(out: &Value, k: &str) -> Option<String> { row(out, "skipped", k).and_then(|s| s["code"].as_str()).map(str::to_owned) }

    #[test]
    fn a_plan_holds_only_what_its_goal_is_for() {
        for g in Goal::ALL {
            for p in [legion(), researched_legion()] {
                let out = plan(g, &p);
                assert_eq!(out["workloads"], workload::goal_json(g));
                for d in out["decisions"].as_array().unwrap() {
                    let key = d["key"].as_str().unwrap();
                    let table = workload::relation(g, key);
                    assert!(matches!(table, Relation::Direct | Relation::Indirect), "{g:?}: {key} is {table:?}");
                    assert_eq!(d["relation"], table.key(), "{g:?}: {key}");
                    assert!(!d["workloads"].as_array().unwrap().is_empty(), "{g:?}: {key}");
                }
                for s in out["skipped"].as_array().unwrap() {
                    let key = s["key"].as_str().unwrap();
                    // Never for its workloads when it is what the goal is about.
                    assert!(s["code"].is_string() && workload::relation(g, key) != Relation::Direct, "{g:?}: {s}");
                    assert!(value(&out, key).is_none() && s["why"].as_str().is_some_and(|w| w.ends_with('.')), "{g:?}: {s}");
                }
            }
        }
        let out = Goal::ALL.map(|g| plan(g, &legion()));
        let [save, game, bulk, desk] = &out;
        assert_eq!((value(game, "vm.max_map_count").as_deref(), value(desk, "vm.max_map_count")), (Some("1048576"), None));
        assert_eq!((value(game, "kernel.split_lock_mitigate").as_deref(), code(bulk, "kernel.split_lock_mitigate").as_deref()), (Some("0"), Some("irrelevant")));
        assert_eq!((value(desk, "net.tcp_congestion").as_deref(), code(bulk, "net.tcp_congestion").as_deref()), (Some("bbr"), Some("indirect_small")));
        assert_eq!((value(save, "net.wifi_power_save").as_deref(), value(game, "net.wifi_power_save").as_deref()), (Some("1"), Some("0")));
        assert_eq!((value(bulk, "blk.read_ahead_kb").as_deref(), value(bulk, "sched.migration_cost_ns").as_deref()), (Some("512"), Some("5000000")));
    }

    #[test]
    fn a_high_score_does_not_buy_an_irrelevant_setting_in() {
        let mut p = researched_legion();
        p.margins = DecisionMargins { estimate: MIN_MARGIN, measured: MIN_MARGIN };
        for g in Goal::ALL {
            let out = plan(g, &p);
            for d in out["decisions"].as_array().unwrap() {
                assert!(matches!(workload::relation(g, d["key"].as_str().unwrap()), Relation::Direct | Relation::Indirect), "{g:?}: {d}");
            }
            for a in out["advice"].as_array().unwrap() { assert_ne!(a["relation"], "irrelevant", "{g:?}: {a}"); }
        }
        // Suspend scores far above the margin for a game, which never sees it.
        let out = plan(Goal::Gaming, &p);
        let u = out["scores"]["pm.mem_sleep"].as_array().unwrap().iter().filter_map(|c| c["u"].as_f64()).fold(f64::MIN, f64::max);
        assert!(u > 2.0 * MARGIN, "{u}");
        assert_eq!(code(&out, "pm.mem_sleep").as_deref(), Some("irrelevant"));
        // What cannot be told is left to the user, with the reason.
        let vm = row(&out, "advice", "kvm.halt_poll_ns").or_else(|| row(&out, "skipped", "kvm.halt_poll_ns")).expect("named");
        assert!(vm["why"] == WHY_UNCERTAIN || vm["by_hand"] == WHY_UNCERTAIN, "{vm}");
    }

    #[test]
    fn an_indirect_setting_has_to_win_by_more() {
        let p = legion();
        let out = plan(Goal::Gaming, &p);
        assert_eq!(out["scores"]["vm.vfs_cache_pressure"][0]["margin"], json!(MARGIN * INDIRECT_FACTOR));
        assert!(value(&out, "vm.vfs_cache_pressure").is_none());
        let left = row(&out, "skipped", "vm.vfs_cache_pressure").unwrap();
        assert_eq!((left["code"].as_str(), left["value"].as_i64()), (Some("indirect_small"), Some(50)));
        let mut q = p.clone();
        q.margins = DecisionMargins { estimate: MARGIN / INDIRECT_FACTOR, measured: JOINT_MARGIN };
        assert_eq!(value(&plan(Goal::Gaming, &q), "vm.vfs_cache_pressure").as_deref(), Some("50"));
    }

    /// The table is a judgement; a reliable gain on this machine is not.
    #[test]
    fn a_reliable_measurement_overrules_the_table() {
        let key = "kernel.rcu_normal";
        assert_eq!(workload::relation(Goal::Throughput, key), Relation::Irrelevant);
        let run = |gain: f64| plan(Goal::Throughput, &gaining_signature(&[(key, "0", "1"), ("vm.page_lock_unfairness", "5", "3")], gain));
        let out = run(0.1);
        assert_eq!(value(&out, key).as_deref(), Some("1"), "{}", out["notes"]);
        assert_eq!(row(&out, "decisions", key).unwrap()["relation"], "indirect");
        // Noise is no reason, and the search never sees the setting then.
        let out = run(0.0);
        assert!(value(&out, key).is_none());
        assert_eq!(out["joint_search"]["searched"], 1, "{}", out["joint_search"]);
        // Records of one setting at a time: one run is not enough.
        let single = |runs: usize| {
            let mut p = with_defaults(legion(), &[(key, "0")]);
            let mut cal = calib::Calibration::default();
            sig(&mut cal, key, "0", "1", false, meas(0.0, 0.2, None), runs);
            p.calibration = Some(cal);
            value(&plan(Goal::Throughput, &p), key)
        };
        assert_eq!((single(1), single(6).as_deref()), (None, Some("1")));
    }

    #[test]
    fn repairs_are_kept_for_every_goal() {
        for g in Goal::ALL {
            let mut p = legion();
            for (k, v) in [("clock.source", "hpet"), ("cpu.ccd_park", "ccd1"), ("kernel.rcu_expedited", "1"), ("mm.lru_gen", "0"), ("vm.min_free_kbytes", "4194304"),
                           ("vm.watermark_scale_factor", "3000"), ("wq.affinity_scope", "system")] { p.current.insert(k.into(), v.into()); }
            let out = plan(g, &p);
            for (k, v) in [("clock.source", "tsc"), ("cpu.ccd_park", "none"), ("kernel.rcu_expedited", "0"), ("mm.lru_gen", "7"), ("vm.watermark_scale_factor", "10"),
                           ("wq.affinity_scope", "cache_shard")] { assert_eq!(value(&out, k).as_deref(), Some(v), "{g:?}: {k}"); }
            assert!(value(&out, "vm.min_free_kbytes").unwrap().parse::<u64>().unwrap() <= 131_072, "{g:?}");
        }
    }

    #[test]
    fn the_last_goals_values_do_not_outlive_a_change_of_goal() {
        let boot = [("vm.max_map_count", "65530"), ("kernel.split_lock_mitigate", "1"), ("net.mt76_runtime_pm", "1"), ("net.mt76_deep_sleep", "1"),
                    ("net.wol", "1"), ("gpu.amdgpu_abm", "1"), ("pm.mem_sleep", "s2idle"), ("fs.f2fs_cp_interval_s", "60"), ("sched.migration_cost_ns", "500000"),
                    ("vm.swappiness", "60"), ("vm.page_cluster", "3"), ("snd.hda_power_save", "1"), ("snd.hda_power_save_controller", "1"), ("sched.preempt", "voluntary")];
        for from in Goal::ALL { for to in Goal::ALL {
            if from == to { continue; }
            let mut p = with_defaults(legion(), &boot);
            for (k, v) in boot { p.current.insert(k.into(), v.into()); }
            let start = p.clone();
            let old = plan(from, &p);
            for (k, v) in old["preset"]["values"].as_object().unwrap() {
                p.current.insert(k.clone(), vstr(v));
                p.past.insert(k.clone(), BTreeSet::from([vstr(v)]));
            }
            // The same state in the end as from a fresh boot.
            let (switched, fresh) = (plan(to, &p), plan(to, &start));
            for (k, b) in boot {
                let live = p.current[k].clone();
                assert_eq!(value(&switched, k).unwrap_or(live), value(&fresh, k).unwrap_or(b.to_owned()), "{from:?} -> {to:?}: {k}");
            }
        } }
        let gone = |past: &[&str], boot: bool| {
            let mut p = if boot { with_defaults(legion(), &[("kernel.split_lock_mitigate", "1")]) } else { legion() };
            p.current.insert("kernel.split_lock_mitigate".into(), "0".into());
            p.past.insert("kernel.split_lock_mitigate".into(), past.iter().map(|s| (*s).to_owned()).collect());
            let out = plan(Goal::Desktop, &p);
            row(&out, "decisions", "kernel.split_lock_mitigate").map(|d| (vstr(&d["value"]), vstr(&d["relation"])))
        };
        assert_eq!(gone(&["0"], true), Some(("1".into(), "restore".into())));
        // No plan ever held it: the value is the user's.
        assert_eq!(gone(&[], true), None);
        // The boot value is unknown, and the rule wants what is there: nothing to go back to.
        assert_eq!(gone(&["0"], false), None);
    }

    #[test]
    fn of_two_equal_values_the_one_in_effect_stays() {
        let pick = |live: Option<&str>, near: f64| {
            let mut p = legion();
            if let Some(v) = live { p.current.insert("sched.preempt".into(), v.into()); }
            let mut r = Rules { p: &p, g: Goal::Gaming, w: Weights::for_goal(Goal::Gaming), out: Vec::new(), scores: Map::new(), notes: Vec::new(), joint: None,
                                jkeys: BTreeSet::new(), seen: RefCell::default(), measured_only: BTreeMap::new(), risk: BTreeMap::new(), left_out: BTreeMap::new(),
                                relations: RefCell::default(), search: Value::Null, src: "structural", jstat: BTreeMap::new() };
            let mut alts = [cand("full", fx(0.10, 0.0, 0.0, 0.0, 0.0), 0.0, ""), cand("lazy", fx(near, 0.0, 0.0, 0.0, 0.0), 0.0, "")];
            r.pick("sched.preempt", &leave(), &mut alts)
        };
        assert_eq!(pick(None, 0.09), Some(0));
        assert_eq!(pick(Some("lazy"), 0.09), Some(1));
        assert_eq!(pick(Some("lazy"), 0.05), Some(0), "a clearly better value is worth the change");
        assert_eq!(pick(Some("none"), 0.09), Some(0));
    }
}
