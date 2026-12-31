//! centurion-calibrate — build this machine's signature: what every CPU, scheduler,
//! memory and storage knob does here, idle, under load and on the disk,
//! accumulated across runs.
//!
//!   sudo centurion-calibrate [--budget MIN] [--depth lean|deep|max] [--all] [--phase both|idle,load,io,dev]
//!                           [--measured-margin N]  measured decision/parking margin (default 0.016), not the acquisition margin
//!                           [--io-budget GiB]   daily write budget of the storage suite (default 20)
//!                           [--strict]          end the session cleanly when its first reference runs leave the history
//!                           [--goal G --own-weights JSON]  plan the runs for these autotune weights too, not only the four goals
//!                      [--groups cpu,idle,sched,balance,bore,memory,thp,storage,devices]   only these groups of knobs
//!                      [--only KEY|@thp|@mem|@cpu|@sched|@io,..] [--sessions N] [--thorough] [--dir PATH] [--seed N] [--no-confirm]
//!   sudo centurion-calibrate --oat [...]        legacy: one knob at a time (ref, every candidate, ref)
//!   centurion-calibrate --list [--json [--need]] the plan: keys, values, depth, estimated time, coverage; --need: which
//!                                               groups lack data most, judged by the model (calibrate/need.rs)
//!   centurion-calibrate --show [--json]         the signature (weighted estimates per value, interactions)
//!   centurion-calibrate --verify-history --json  read-only ABBA history without model fitting
//!   centurion-calibrate --parked [--verdicts] [--json]  settings left out of calibration (calibrate/park.rs);
//!                                               --verdicts: also what the data say about every other one
//!   sudo centurion-calibrate --park KEY[,KEY] | --unpark KEY[,KEY]   leave settings out, or measure them again
//!   sudo centurion-calibrate --restore          put back what an interrupted run changed
//!   sudo centurion-calibrate --restore --drop   same, and give up originals that cannot be written back
//!   sudo centurion-calibrate --scene NAME [...] measure in a scene's power context (profile, limits, fan)
//!   sudo centurion-calibrate --verify NAME [--rounds N] [--io] [--phase load] [--goal G|all] [--verify-weights JSON] [--sequential] [--require-improvement]
//!                                               whole preset vs the boot state (ABBA); --sequential stops once decided
//!   sudo centurion-calibrate --verify-race NAME1,NAME2[,NAME3,NAME4] --goal G [--rounds N]
//!                                               diagnostic idle ABBA race, no Apply receipt
//!   sudo centurion-calibrate --gpu-coupling [--secs S]   CPU-GPU power coupling while a GPU-bound load runs
//!   sudo centurion-calibrate --wifi-probe [--only KEY] [--secs S]     what Wi-Fi power save, or the adapter's own
//!                                               sleep switch KEY (calib::WIFI_KEYS), adds to the way to the gateway
//!   sudo centurion-calibrate --field LOG... [--game NAME] import game sessions' frame-time logs (FLM / MangoHud)
//!   sudo centurion-calibrate --schedule-boot [--sessions N] [--budget MIN] [--scene NAME] | --cancel-boot
//!   centurion-calibrate --status                boot calibration status
//!   centurion-calibrate --boot-run              (centurion-calibrate-boot service) run a scheduled boot calibration
//!
//! Measurement conditions (docs/AUTOTUNE.md): every row carries its power source (RAPL on AC,
//! battery), the session's context (profile, firmware limits, fan, curve) and its start temperature;
//! the session holds the power context (calibration hold), the fan at full speed on AC when
//! asked (--fan-max; by default the fans follow their own curve, as in use), waits for the die between runs, reads the battery at its own cadence, and from
//! the "crowd" stage on varies heat as a design factor (--heat / --no-heat). On battery the DEV
//! phase measures device power states (whole-machine idle power; the NVMe limit also by its wake-up).
//!
//! Default mode = sequential experimental design. Every run changes a balanced random set
//! of knobs together; a Bayesian model (src/model.rs) learns each knob's effect (dose-response
//! for numeric ladders) and the interactions of ALL knob pairs and, with enough data, triples,
//! from ALL runs. Depth grows with the budget (lean <= 20 min, deep <= 50, max beyond): more
//! runs, crowded runs that change many knobs at once, interaction doubts chased on purpose,
//! dose refinement between measured levels. Short sessions without --depth are progressive:
//! each spends its time on what the log still lacks (see Stage), so repeated 15-minute
//! sessions (or --sessions N, back to back) add up to a deep calibration. After the space-filling start each next batch is
//! placed where it most reduces the chance that a per-goal decision (change / leave a knob)
//! or an interaction among the chosen knobs is misjudged; it stops early when both are
//! settled. The predicted best configuration per goal is then measured (confirmation) and
//! its result feeds back. Latency, throughput, power and memory are measured on every run
//! (log-ratio to the session's reference runs, robust to outliers and drift), so any goal
//! weights can be decided from the same data. THP is measured as a family (enabled, mTHP,
//! defrag, shmem) with TLB-reach and huge-fault probes. A run that OOM-kills is bisected to
//! the smallest culprit set, which is stored as unsafe; a run disturbed by other programs
//! counts less.
//!
//! The plan comes from the tunable table itself (CPU, Scheduler, Memory, Storage),
//! minus keys that are structural or unsafe to flip (calib::EXCLUDED). The
//! budget (--budget, default 15 min) is kept by wall clock; repeated sessions
//! fill the gaps of earlier ones and refine the estimates.
//! Results accumulate in /var/lib/centurion/signature.json
//! (recency- and kernel-weighted); autotune doses every knob from it.
//!
//! Phase IO: the storage suite (bench::io) on the disk holding --dir (default: /var/tmp or
//! the first of /var/cache, /home, / that is on a local disk) for the Storage rows and the
//! dirty window - their effects are measured and weighed there only (storage weight).
//! Phase 1 (idle): quiet machine. Phase 2 (load): a ballast child holds memory
//! down to max(1 GiB, 5 % RAM) free, re-faults 64 MiB blocks and keeps half the
//! CPUs busy; part of its memory is perforated (free, but no free 2 MiB block). Brakes: the ballast dies at once if MemAvailable < 256 MiB or PSI
//! memory full > 40 %, is the OOM killer's first target and dies with this
//! process; a candidate that caused an OOM kill is stored as unsafe.
//! Every original is journaled before it is written and restored after each
//! knob, on Ctrl-C, or with --restore after a crash. Needs a clean state:
//! Optimizations → Restore originals first.
#![allow(clippy::type_complexity, clippy::too_many_arguments)]

use centurion_helpers::autotune::{Goal, Weights, EPP_DIES, EPP_DIES_KEY, JOINT_MARGIN, valid_margin};
#[cfg(test)]
use centurion_helpers::autotune::MARGIN;
use centurion_helpers::field::t_crit;
use centurion_helpers::bench;
use centurion_helpers::calib::{self, Benches, Calibration, Metric, Objective, Phase, Row, Sample};
use centurion_helpers::model::{self, Cfg, Factor, Joint, Mix, Model, Problem, Rng};
use centurion_helpers::tune;
use serde_json::{json, Value};
use std::collections::{BTreeMap, BTreeSet};
use std::io::Write;
use std::os::unix::fs::OpenOptionsExt;
use std::path::PathBuf;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::Arc;
use std::time::{Duration, Instant};

#[path = "calibrate/report.rs"]
mod report;
#[path = "calibrate/need.rs"]
mod need;
#[path = "calibrate/park.rs"]
mod park;

const JOURNAL: &str = "/run/centurion/calibrate.json";
use centurion_helpers::calctx::WIFI_JOURNAL;
/// Exit status of a session that ended because its power source went away (EX_TEMPFAIL).
const EXIT_POWER: i32 = 75;

/// The signature file found at start: kept, or set aside (other hardware / damaged) before the first write.
enum Prior { Kept, SetAside(&'static str) }
const TUNE_LOCK: &str = "/run/centurion/tune/lock";
const TUNE_STATE: &str = "/run/centurion/tune/state.json";
static STOP: AtomicBool = AtomicBool::new(false);

extern "C" fn on_signal(_: libc::c_int) { STOP.store(true, Ordering::SeqCst); }
/// Ctrl-C, Ctrl-\, a closed terminal and a service stop all end the session cleanly (everything restored).
fn catch_stop_signals() {
    let stop = on_signal as *const () as libc::sighandler_t;
    unsafe {
        for sig in [libc::SIGINT, libc::SIGTERM, libc::SIGQUIT] { libc::signal(sig, stop); }
        // `nohup` ignores SIGHUP on purpose: the session goes on without its terminal.
        if libc::signal(libc::SIGHUP, stop) == libc::SIG_IGN { libc::signal(libc::SIGHUP, libc::SIG_IGN); }
    }
}
/// The knobs, then the fan, then (only when both are back) the scene's power context, and last the Wi-Fi adapter,
/// which takes the settings it starts with. Whatever is not confirmed keeps its journal.
fn restore_all(j: &mut Journal) -> Vec<String> {
    let mut errs = j.restore();
    if let Err(e) = fan_unlock() { errs.push(e); }
    if errs.is_empty() { errs.extend(centurion_helpers::calctx::restore_scene_power()); }
    // Whatever else failed: without it the computer may have no network.
    if let Err(e) = wifi_back() { errs.push(e); }
    errs
}
/// A panic aborts the release build before any destructor runs - printing to a closed terminal or a
/// broken pipe is enough. Put back what the journals on disk hold first; `--restore` stays the fallback.
/// Installed under the calibration lock, once no older journal is left.
fn restore_on_panic() {
    let report = std::panic::take_hook();
    std::panic::set_hook(Box::new(move |info| {
        unsafe { libc::alarm(60); } // a lock the panicking code still holds must not hang the exit
        report(info);
        if Journal::load().is_ok_and(|mut j| restore_all(&mut j).is_empty()) {
            centurion_helpers::stability::inflight_clear();
            centurion_helpers::stability::record_calibration(false);
        }
    }));
}

fn die(msg: &str) -> ! { eprintln!("centurion-calibrate: {msg}"); std::process::exit(1) }
/// A numeric option's value; None when the option is not given. A value that is missing, does not
/// parse or is negative is an error (`>=` is false for NaN, so that is refused too): it used to fall
/// back to the default silently - `--budget 30m` ran 15 minutes, `--budget nan` ran without a limit.
/// "inf" / "infinity" / "1e400" parse as an infinite f64 and passed the `>=` test: `--io-budget inf`
/// turned the drive's daily write budget off. Every value must be finite.
fn num_opt<T: std::str::FromStr + PartialOrd + Default>(args: &[String], name: &str) -> Result<Option<T>, String> {
    let Some(i) = args.iter().position(|a| a == name) else { return Ok(None) };
    args.get(i + 1).filter(|s| s.parse::<f64>().is_ok_and(f64::is_finite))
        .and_then(|s| s.parse::<T>().ok()).filter(|v| *v >= T::default()).map(Some)
        .ok_or_else(|| format!("{name} needs a finite number (not negative)"))
}
/// `--budget` minutes as seconds; a value too large to be a time limit is an error, not "no limit".
fn budget_secs(min: f64) -> Result<f64, String> {
    let s = min * 60.0;
    if s.is_finite() && s < 1e9 { Ok(s) } else { Err("--budget: too large (use --all for no time limit)".into()) }
}
/// `--io-budget` GiB as bytes; a value that does not fit is an error (it saturated to u64::MAX: no budget).
fn io_budget_bytes(gib: f64) -> Result<u64, String> {
    let b = gib * (1u64 << 30) as f64;
    if b.is_finite() && b < 1e18 { Ok(b as u64) } else { Err("--io-budget: too large".into()) }
}
/// `num_opt`, ending the run on a bad value.
fn num<T: std::str::FromStr + PartialOrd + Default>(args: &[String], name: &str) -> Option<T> { num_opt(args, name).unwrap_or_else(|e| die(&e)) }
fn now() -> u64 { std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map(|d| d.as_secs()).unwrap_or(0) }

struct JournalEntry {
    key: String,
    path: PathBuf,
    original: String,
    stamp: Option<Value>,
}

impl JournalEntry {
    fn restore(&self) -> Result<(), String> {
        let t = tune::find(&self.key).ok_or("unknown restore key")?;
        Journal::write(t, &self.path, &self.original, self.stamp.as_ref()).or_else(|e| if self.moot(t) { Ok(()) } else { Err(e) })
    }

    fn confirmed(&self) -> bool {
        tune::find(&self.key).is_some_and(|t|
            Journal::confirmed(t, &self.path, &self.original, self.stamp.as_ref()) || self.moot(t))
    }

    /// Nothing is left to put back, on the very device the entry was made for.
    fn moot(&self, t: &tune::Tunable) -> bool { Journal::identity(t, &self.path, self.stamp.as_ref()) && tune::restore_moot(t, &self.path) }
    /// What makes an entry the only one of its kind: the file, and for keys that own a part of one also the key.
    fn slot<'a>(key: &'a str, path: &'a std::path::Path) -> (&'a std::path::Path, &'a str) {
        (path, if tune::find(key).is_some_and(tune::part_of_file) { key } else { "" })
    }
}

/// Originals of every file written, persisted before each write. A legacy
/// three-column entry remains recoverable for static targets, never for storage
/// whose name can be reused by a different device.
#[derive(Default)]
struct Journal { entries: Vec<JournalEntry> }

/// How long a written value may take to show (ms between the readings, 1 s in all). cpufreq passes
/// `scaling_min_freq` / `scaling_max_freq` to a kernel worker, so the file shows the old value for a moment
/// after the write returned.
const SETTLE_MS: [u64; 7] = [2, 8, 20, 70, 200, 300, 400];

/// Which of `n` written values are not in effect. All are read again in each round, so that the last round
/// saw every one of them right at the same time; a value that never arrives is still an error.
fn unsettled(n: usize, mut confirm: impl FnMut(usize) -> bool, mut pause: impl FnMut(Duration)) -> Vec<usize> {
    let mut waits = SETTLE_MS.iter();
    loop {
        let bad: Vec<usize> = (0..n).filter(|i| !confirm(*i)).collect();
        if bad.is_empty() { return bad; }
        let Some(ms) = waits.next() else { return bad };
        pause(Duration::from_millis(*ms));
    }
}

/// Why a run or a phase ended, for the callers that go on differently after some reasons.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum Ended {
    /// A value did not read back in `restore_settled`.
    RestoreIncomplete,
    /// The page cache could not be dropped: `Runner::run_once` ends the storage phase on it.
    CacheDrop,
    /// A stop signal.
    Interrupted,
    Other,
}
#[derive(Debug, Clone, PartialEq, Eq)]
struct PhaseError { why: Ended, text: String }

impl PhaseError {
    fn interrupted() -> PhaseError { PhaseError { why: Ended::Interrupted, text: "interrupted".into() } }
    fn restore_incomplete() -> PhaseError { PhaseError { why: Ended::RestoreIncomplete, text: "calibration restore incomplete; stop measurements".into() } }
}
impl From<String> for PhaseError { fn from(text: String) -> PhaseError { PhaseError { why: Ended::Other, text } } }
impl From<&str> for PhaseError { fn from(text: &str) -> PhaseError { text.to_owned().into() } }
impl std::fmt::Display for PhaseError { fn fmt(&self, f: &mut std::fmt::Formatter) -> std::fmt::Result { f.write_str(&self.text) } }

/// The phase errors once the session's last restore confirmed every value: "incomplete" is over by then.
fn after_final_restore(errors: &[(Phase, PhaseError)]) -> Vec<String> {
    errors.iter().map(|(phase, e)| match e.why {
        Ended::RestoreIncomplete => format!("{}: a restored value could not be confirmed at once, so the phase ended early; everything is back now", phase.name()),
        _ => format!("{}: {e}", phase.name()),
    }).collect()
}

impl Journal {
    fn load() -> Result<Journal, String> {
        let text = match centurion_helpers::read_root_file(JOURNAL, 8 << 20) {
            Some(s) => s,
            None => match std::fs::symlink_metadata(JOURNAL) {
                Err(e) if e.kind() == std::io::ErrorKind::NotFound => return Ok(Journal::default()),
                _ => return Err("calibration journal unreadable; preserved".into()),
            },
        };
        Self::decode(&text)
    }
    fn decode(text: &str) -> Result<Journal, String> {
        let v: Value = serde_json::from_str(text).map_err(|_| "calibration journal invalid; preserved")?;
        let rows = v.as_array().ok_or("calibration journal not an array")?;
        let mut entries = Vec::new();
        let mut paths = std::collections::BTreeSet::new();
        for e in rows {
            let row = e.as_array().filter(|a| a.len() == 3 || a.len() == 4).ok_or("invalid journal entry")?;
            let key = row[0].as_str().filter(|k| tune::find(k).is_some()).ok_or("invalid journal key")?;
            let path = row[1].as_str().filter(|p| std::path::Path::new(p).is_absolute()).ok_or("invalid journal path")?;
            let orig = row[2].as_str().ok_or("invalid original value")?;
            let stamp = match row.get(3) {
                None | Some(Value::Null) => None,
                Some(v) if v.is_object() => Some(v.clone()),
                _ => return Err("invalid journal target identity".into()),
            };
            if !paths.insert(JournalEntry::slot(key, std::path::Path::new(path))) { return Err("duplicate journal path; preserved".into()); }
            entries.push(JournalEntry { key: key.to_owned(), path: path.into(), original: orig.to_owned(), stamp });
        }
        Ok(Journal { entries })
    }
    fn encode(&self) -> Result<Vec<u8>, String> {
        // Keep the array format used by older recovery binaries. Serialize
        // borrowed rows directly instead of cloning all strings into JSON.
        let rows: Vec<_> = self.entries.iter().map(|e| (&e.key, &e.path, &e.original, &e.stamp)).collect();
        let body = serde_json::to_vec(&rows).map_err(|e| e.to_string())?;
        if body.len() > (8 << 20) { return Err("calibration journal exceeds recovery limit".into()); }
        Ok(body)
    }
    fn save(&self) -> Result<(), String> {
        let body = self.encode()?;
        centurion_helpers::secure_dir("/run/centurion")?;
        centurion_helpers::write_root_file(JOURNAL, &body)
    }
    fn identity(t: &tune::Tunable, path: &std::path::Path, stamp: Option<&Value>) -> bool {
        !tune::scoped_storage(t) || (stamp.is_some() && tune::storage_stamp(t, path).as_ref() == stamp)
    }
    fn confirmed(t: &tune::Tunable, path: &std::path::Path, expected: &str, stamp: Option<&Value>) -> bool {
        Self::identity(t, path, stamp)
            && tune::baseline_value(t, path).is_some_and(|v| tune::same_value(t, &v, expected))
            && Self::identity(t, path, stamp)
    }
    fn write(t: &tune::Tunable, path: &std::path::Path, data: &str, stamp: Option<&Value>) -> Result<(), String> {
        if !tune::files(t).iter().any(|p| p == path) { return Err("journal target no longer belongs to key".into()); }
        if tune::scoped_storage(t) {
            tune::write_scoped_storage(t, path, data, stamp.ok_or("missing storage target identity")?)
        } else { tune::write_value(t, path, data) }
    }
    /// Preflight every concrete target before the first write. Persist the
    /// entire set of originals before a partial application can occur.
    fn set(&mut self, key: &str, value: &str) -> Result<(), String> {
        let t = tune::find(key).ok_or_else(|| format!("{key}: unknown"))?;
        let v = tune::validate(t, &Value::String(value.to_owned())).or_else(|_| {
            value.parse::<i64>().map_err(|e| e.to_string()).and_then(|n| tune::validate(t, &json!(n)))
        })?;
        let plan = tune::plan(t, &v)?;
        if plan.is_empty() { return Err(format!("{key}: no target")); }
        let recorded: BTreeMap<_, _> = self.entries.iter().map(|e| (JournalEntry::slot(&e.key, &e.path), e)).collect();
        let mut planned = std::collections::BTreeSet::new();
        let mut pending = Vec::new();
        let mut writes = Vec::with_capacity(plan.len());
        for (f, data) in plan {
            if !planned.insert(f.clone()) { return Err("duplicate planned target".into()); }
            let stamp = if tune::scoped_storage(t) { Some(tune::storage_stamp(t, &f).ok_or("storage target identity unavailable")?) } else { None };
            let orig = tune::baseline_value(t, &f).ok_or_else(|| format!("{key}: original unavailable for {}", f.display()))?;
            if !Self::identity(t, &f, stamp.as_ref()) { return Err("target changed while reading original".into()); }
            if let Some(entry) = recorded.get(&JournalEntry::slot(key, &f)) {
                // A row next to the wider one it refines: whichever wrote first recorded the original.
                if !(entry.key == key || tune::nested(&entry.key, key)) || entry.stamp != stamp { return Err("journal alias or target identity changed".into()); }
            } else {
                pending.push(JournalEntry { key: key.to_owned(), path: f.clone(), original: orig, stamp: stamp.clone() });
            }
            writes.push((f, data, stamp));
        }
        let old_len = self.entries.len();
        self.entries.extend(pending);
        if let Err(e) = self.save() { self.entries.truncate(old_len); return Err(e); }
        let mut held = Vec::new();
        for (f, data, stamp) in &writes {
            if let Err(e) = Self::write(t, f, data, stamp.as_ref()) {
                if !tune::irq_held(f, &e) { return Err(e); }
                held.push(f.clone());
            }
        }
        // Interrupts the kernel places itself took nothing, so there is nothing to put back.
        if !held.is_empty() {
            tune::remember_held_irqs(&held);
            writes.retain(|(f, ..)| !held.contains(f));
            self.entries.retain(|e| e.key != key || !held.contains(&e.path));
            self.save()?;
            if writes.is_empty() { return Err(format!("{key}: the kernel places every interrupt itself")); }
        }
        let late = unsettled(writes.len(), |i| { let (f, data, stamp) = &writes[i]; Self::confirmed(t, f, data, stamp.as_ref()) }, std::thread::sleep);
        late.first().map_or(Ok(()), |i| {
            let (f, data, _) = &writes[*i];
            Err(format!("{key} {}: candidate readback not confirmed (set {data}, reads {})", f.display(),
                        tune::baseline_value(t, f).as_deref().unwrap_or("nothing")))
        })
    }
    /// Records the originals of everything a switch (`calib::SWITCH_KEYS`) resets behind the journal's back, before it
    /// is written: a clock driver starts over with its own governor, limits and EPP, and a CPU that comes back
    /// online with fresh scheduler domains. Nothing is written here, and the restore writes only what differs.
    fn remember_resets(&mut self, key: &str) {
        let irqs = key == "cpu.smt" && !tune::irqbalance_running();
        let mut have: BTreeSet<(PathBuf, String)> = self.entries.iter().map(|e| { let (p, k) = JournalEntry::slot(&e.key, &e.path); (p.to_owned(), k.to_owned()) }).collect();
        // The restore goes backwards, and in the table each row stands behind those it depends on (governor before EPP).
        for t in tune::TUNABLES.iter().rev() {
            if !["CPU", "Scheduler"].contains(&t.group) || !tune::vendor_ok(t) || tune::is_hotplug(t.key) || calib::switch_key(t.key) || tune::scoped_storage(t) { continue; }
            for f in tune::files(t).into_iter().filter(|f| reset_by_switch(f, irqs)) {
                let (p, k) = JournalEntry::slot(t.key, &f);
                if have.contains(&(p.to_owned(), k.to_owned())) { continue; }
                let Some(original) = tune::baseline_value(t, &f) else { continue };
                have.insert((p.to_owned(), k.to_owned()));
                self.entries.push(JournalEntry { key: t.key.to_owned(), path: f, original, stamp: None });
            }
        }
    }
    fn restore(&mut self) -> Vec<String> {
        let (had, resets) = (!self.entries.is_empty(), self.entries.iter().any(|e| resets_others(&e.key)));
        let mut errs = self.restore_once(resets);
        // What one row refused because another was not back yet (EPP under the driver's own governor) goes in now.
        if resets && !errs.is_empty() { errs = self.restore_once(resets); }
        // Only when `switch` stopped it and every CPU is back; one that does not start keeps its mark.
        if had { if let Err(e) = tune::powerd_resume() { eprintln!("\n{e}"); } }
        errs
    }
    /// `resets`: the journal holds a switch and, with it, every value the switch may have reset. The switch was
    /// recorded last and goes back first; of the others only those that differ are written.
    fn restore_once(&mut self, resets: bool) -> Vec<String> {
        let write = |e: &JournalEntry| {
            if !resets { return e.restore(); }
            if !resets_others(&e.key) { return if e.confirmed() { Ok(()) } else { e.restore() }; }
            let r = e.restore();
            std::thread::sleep(tune::HOTPLUG_SETTLE);
            tune::invalidate_topology();
            r
        };
        self.restore_with(write, JournalEntry::confirmed, |journal| journal.save(), || {
            match std::fs::remove_file(JOURNAL) {
                Ok(()) => Ok(()),
                Err(e) if e.kind() == std::io::ErrorKind::NotFound => Ok(()),
                Err(e) => Err(e.to_string()),
            }
        }, std::thread::sleep)
    }

    // A later scheduler restore can reset queue values that succeeded this
    // time. Retry the whole transaction until every readback and unlink succeeds.
    fn restore_with(
        &mut self,
        mut write: impl FnMut(&JournalEntry) -> Result<(), String>,
        mut confirm: impl FnMut(&JournalEntry) -> bool,
        persist: impl FnOnce(&Self) -> Result<(), String>,
        unlink: impl FnOnce() -> Result<(), String>,
        pause: impl FnMut(Duration),
    ) -> Vec<String> {
        let mut errs = Vec::new();
        let mut written = vec![false; self.entries.len()];
        // Schedulers first, then unwind the remaining writes in reverse order.
        let rows = self.entries.iter().enumerate();
        let order = rows.clone().filter(|(_, e)| e.key == "blk.scheduler")
            .chain(rows.rev().filter(|(_, e)| e.key != "blk.scheduler"));
        for (i, entry) in order {
            match write(entry) {
                Ok(()) => written[i] = true,
                Err(e) => errs.push(format!("{} {}: {e}", entry.key, entry.path.display())),
            }
        }
        // A later write may have reset an earlier one. Verify only after the batch.
        let wrote: Vec<&JournalEntry> = self.entries.iter().zip(written).filter(|(_, w)| *w).map(|(e, _)| e).collect();
        for i in unsettled(wrote.len(), |i| confirm(wrote[i]), pause) {
            errs.push(format!("{} {}: restore readback not confirmed", wrote[i].key, wrote[i].path.display()));
        }
        if errs.is_empty() {
            match unlink() {
                Ok(()) => self.entries.clear(),
                Err(e) => errs.push(format!("journal: {e}")),
            }
        } else if let Err(e) = persist(self) {
            errs.push(format!("journal: {e}"));
        }
        errs
    }
}

/// The switches that reset the values of other rows.
fn resets_others(key: &str) -> bool { key != "sched.ext" && calib::switch_key(key) }

/// The files such a switch may reset. `irqs`: also the interrupts, which leave a CPU that goes offline.
fn reset_by_switch(path: &std::path::Path, irqs: bool) -> bool {
    path.starts_with("/sys/devices/system/cpu") || path.starts_with("/sys/kernel/debug/sched/domains") || irqs && path.starts_with("/proc/irq")
}

/// Writes one switch, with what it resets on record.
fn switch(j: &mut Journal, key: &str, value: &str) -> Result<(), String> {
    j.remember_resets(key);
    j.save()?;
    // nvidia-powerd must be gone before a CPU is: it can hang the card's firmware otherwise.
    if tune::offlines_cpus(key, value) { tune::powerd_pause()?; }
    let r = j.set(key, value);
    std::thread::sleep(tune::HOTPLUG_SETTLE);
    tune::invalidate_topology();
    if r.is_err() { let _ = tune::powerd_resume(); }  // does nothing while a CPU is still offline: then the restore does
    r
}

/// Knob group -> writes for one value.
fn apply(j: &mut Journal, key: &str, value: &str, rate: u64, ram: u64) -> Result<(), String> {
    if centurion_helpers::scx::fair_key(key) && centurion_helpers::scx::active(){return Err("fair-class calibration unavailable while sched_ext is active".into());}
    match key {
        "vm.dirty" => {
            let w: f64 = value.parse().map_err(|_| "bad window")?;
            let (bg, d) = centurion_helpers::autotune::dirty_pair(rate, ram, w);
            // Background first when shrinking, limit first when growing: bg < dirty at every step.
            let cur: u64 = tune::find("vm.dirty_bytes").and_then(tune::current).and_then(|s| s.parse().ok()).unwrap_or(0);
            if d >= cur { j.set("vm.dirty_bytes", &d.to_string())?; j.set("vm.dirty_background_bytes", &bg.to_string()) }
            else { j.set("vm.dirty_background_bytes", &bg.to_string())?; j.set("vm.dirty_bytes", &d.to_string()) }
        }
        // Nothing system-wide: the game and cache loops request this slice for their own threads.
        "launch.slice_us" => {
            bench::PROBE_SLICE_US.store(value.parse().map_err(|_| "bad slice")?, Ordering::SeqCst);
            Ok(())
        }
        EPP_DIES_KEY => EPP_DIES.iter().try_for_each(|k| j.set(k, value)),
        "thp" => {
            let (mode, mthp) = value.split_once('+').map_or((value, false), |(m, _)| (m, true));
            j.set("thp.enabled", mode)?;
            for k in ["thp.mthp_16k", "thp.mthp_32k", "thp.mthp_64k"] {
                if tune::find(k).is_some_and(|t| !tune::files(t).is_empty()) { j.set(k, if mthp { "inherit" } else { "never" })?; }
            }
            Ok(())
        }
        k if resets_others(k) => switch(j, k, value),
        _ => j.set(key, value),
    }
}

/// Order of a run's writes; the restore goes backwards.
/// First what another row resets or takes away: the elevator resets nr_requests and (bfq) writeback throttling, and
/// the files of ondemand / conservative go with their governor. Last the rows that refine a wider one, which would
/// overwrite them. That also puts a die's clock cap before its boost: with boost off the cap's file reads the base
/// clock, which would be recorded as the original.
fn write_rank(key: &str) -> u8 {
    // A switch comes last, so that the restore, which goes backwards, puts it back first.
    if calib::switch_key(key) { u8::MAX } else if key == "blk.scheduler" || key.starts_with("cpu.ondemand_") || key.starts_with("cpu.conservative_") { 0 }
    // One step later for every wider row: a drive's interrupts come after those of all drives, and those after all.
    else { 1 + (tune::REFINES.iter().filter(|(_, k)| k.contains(&key)).count() + tune::SHADOWS.iter().filter(|(_, when, k)| when.is_none() && k.contains(&key)).count()) as u8 }
}

/// Puts what `apply` sets outside the journal back to its reference before a run's writes: the
/// probes' slice request (`launch.slice_us`) is process state that no restore touches. It used to
/// stay at the last tried value, so every later run of the process - reference runs included - was
/// measured with it, and the slice's effect leaked into the reference level and into other knobs.
fn reset_probe_state() {
    bench::PROBE_SLICE_US.store(0, Ordering::SeqCst);
}

/// Live EPP of both CCDs.
fn dies_epp() -> Option<[String; 2]> {
    let cur = |k: &str| tune::find(k).and_then(tune::current);
    Some([cur(EPP_DIES[0])?, cur(EPP_DIES[1])?])
}

/// Why one EPP for both CCDs cannot be measured now (None = it can). `governors`: of the two CCD rows.
fn dies_epp_blocked(governors: [Option<String>; 2], dynamic_epp: Option<String>) -> Option<&'static str> {
    if governors.iter().any(|g| g.as_deref() == Some("performance")) { return Some("governor 'performance' pins EPP: set powersave first"); }
    if dynamic_epp.as_deref() == Some("enabled") { return Some("dynamic EPP is on: the kernel owns EPP"); }
    None
}

/// Why the frequency floor cannot be measured from its live value (None = it can).
fn floor_blocked(live: &str) -> Option<&'static str> {
    (!["lowest_nonlinear", "cpuinfo_min"].contains(&live)).then_some("the live floor is neither of the two settings (another tool set it, or the cores differ): choose one first")
}

/// Live value of a group, as one of its labels. A Storage row whose disks disagree ("mixed",
/// e.g. a USB stick next to the NVMe drives) takes the value of the disk the suite measures.
fn live_label(key: &str, disk: Option<&str>) -> Option<String> {
    let cur = |k: &str| tune::find(k).and_then(tune::current);
    if let (Some(attr), Some(d)) = (key.strip_prefix("blk."), disk) {
        let v = cur(key)?;
        if v != "mixed" { return Some(v); }
        let raw = std::fs::read_to_string(format!("/sys/block/{d}/queue/{attr}")).ok()?;
        let raw = raw.trim();
        return Some(match (raw.find('['), raw.find(']')) { (Some(a), Some(b)) if b > a => raw[a + 1..b].to_owned(), _ => raw.to_owned() });
    }
    // FUSE mounts have limits of their own: the disk the suite measures speaks for the row.
    if let (Some(attr), Some(d)) = (key.strip_prefix("disk.bdi_"), disk) {
        if let Ok(v) = std::fs::read_to_string(format!("/sys/block/{d}/bdi/{attr}")) { return Some(v.trim().to_owned()); }
    }
    match key {
        "vm.dirty" => Some("1".into()),
        "launch.slice_us" => Some("0".into()),
        // CCDs that differ have no value of their own: the runs start from this one (`Runner::base`).
        EPP_DIES_KEY => Some(match dies_epp()? { [a, b] if a == b && a != "mixed" => a, _ => "balance_performance".into() }),
        "thp" => {
            let m = cur("thp.enabled")?;
            if m != "always" && m != "madvise" && m != "never" { return None; }
            let mthp = ["thp.mthp_16k", "thp.mthp_32k", "thp.mthp_64k"].iter().any(|k| cur(k).is_some_and(|v| v != "never"));
            if m == "never" && mthp { return None; }
            Some(if mthp { format!("{m}+mthp") } else { m })
        }
        _ => cur(key),
    }
}

/// The ballast child plus a brake thread that kills it when memory gets tight.
struct Ballast { child: Arc<std::sync::Mutex<std::process::Child>>, pid: u32, braked: Arc<AtomicBool>, stop: Arc<AtomicBool>, held_mib: usize }

impl Ballast {
    fn start(exe: &std::path::Path) -> Result<Ballast, String> {
        use std::io::BufRead;
        let ram_mib = bench::meminfo_kb("MemTotal:").unwrap_or(0) / 1024;
        let avail = bench::meminfo_kb("MemAvailable:").unwrap_or(0) / 1024;
        let headroom = (ram_mib * 5 / 100).max(1024);
        // Leave the headroom plus room for the probe (sparse + dense heap).
        let target = avail.saturating_sub(headroom + 768).min(ram_mib * 85 / 100);
        if target < 1024 { return Err(format!("only {avail} MiB available: not enough to build pressure safely")); }
        let threads = (std::thread::available_parallelism().map_or(2, |n| n.get()) / 2).max(1);
        let mut child = std::process::Command::new(exe).arg("__ballast").arg(target.to_string()).arg(threads.to_string())
            .arg(headroom.to_string()).arg("1").stdout(std::process::Stdio::piped()).spawn().map_err(|e| format!("ballast: {e}"))?;
        let mut line = String::new();
        let out = child.stdout.take().ok_or("ballast: no stdout")?;
        let (tx, rx) = std::sync::mpsc::channel();
        std::thread::spawn(move || { let mut r = std::io::BufReader::new(out); let mut l = String::new(); let _ = r.read_line(&mut l); let _ = tx.send(l); });
        if let Ok(l) = rx.recv_timeout(Duration::from_secs(120)) { line = l }
        let held_mib = line.trim().strip_prefix("ready ").and_then(|n| n.parse().ok()).unwrap_or(0);
        if held_mib == 0 { let _ = child.kill(); return Err("ballast did not come up".into()); }
        let (braked, stop) = (Arc::new(AtomicBool::new(false)), Arc::new(AtomicBool::new(false)));
        // The watcher kills through the Child handle, under the lock shared with alive()/stop(): it used
        // to kill a bare pid, which could already have been reaped and handed to another process.
        let pid = child.id();
        let child = Arc::new(std::sync::Mutex::new(child));
        let (b2, s2, c2) = (braked.clone(), stop.clone(), child.clone());
        std::thread::spawn(move || while !s2.load(Ordering::Relaxed) {
            let avail = bench::meminfo_kb("MemAvailable:").unwrap_or(u64::MAX) / 1024;
            let full = centurion_helpers::autotune::psi_avg10(&std::fs::read_to_string("/proc/pressure/memory").unwrap_or_default(), "full").unwrap_or(0.0);
            if avail < 256 || full > 40.0 {
                let mut c = c2.lock().unwrap_or_else(|e| e.into_inner());
                if matches!(c.try_wait(), Ok(None)) { let _ = c.kill(); }  // std never signals a reaped child
                b2.store(true, Ordering::SeqCst);
                break;
            }
            std::thread::sleep(Duration::from_millis(250));
        });
        Ok(Ballast { child, pid, braked, stop, held_mib })
    }
    fn alive(&mut self) -> bool {
        !self.braked.load(Ordering::SeqCst) && matches!(self.child.lock().unwrap_or_else(|e| e.into_inner()).try_wait(), Ok(None))
    }
    fn stop(self) {
        self.stop.store(true, Ordering::Relaxed);
        let mut c = self.child.lock().unwrap_or_else(|e| e.into_inner());
        let _ = c.kill();
        let _ = c.wait();
    }
}


/// `scale` stretches every measurement window (1.0 default, 1.6 with --thorough).
/// `battery`: power source chosen at session start (whole machine) instead of RAPL.
/// `disk`: whole disk holding `dir` (None: not a local disk - no IO phase).
/// `bat_period`: measured update period of the battery's discharge reading (s); `heat_secs`: heat
/// soak before a "hot" run; `cx`: id of the session's measurement context; `heat`: the design
/// varies the heat state (None = by depth, see Depth::heat).
struct Ctx { exe: PathBuf, dir: String, disk: Option<String>, io_size: usize, scale: f64, battery: bool, bat_period: Option<f64>,
             heat_secs: f64, cx: String, heat: Option<bool>,
             /// Daily write budget of the storage suite (bytes; `--io-budget GiB`, default IO_BUDGET_GIB).
             io_budget: u64,
             /// `--strict`: a session whose first two reference runs left the history ends (rows kept, restored).
             strict: bool,
             /// `--goal` with `--own-weights`: the user's own weights, which the design plans for as well.
             own: Option<Weights> }

/// Default daily write budget of the storage suite: an IO run writes ~1.5 x its size (256 MiB), so
/// a phase of hundreds of runs would otherwise write hundreds of GB.
const IO_BUDGET_GIB: f64 = 20.0;

/// Fewer storage runs than this are not worth a phase: a reference at each end and three designs.
const IO_MIN_RUNS: usize = 5;

fn today() -> u64 { now() / 86_400 }

/// File size of a storage run (`--thorough` doubles it).
const IO_SIZE: usize = 256 << 20;

/// What one storage run writes, before it is measured.
fn io_run_bytes(io_size: usize) -> u64 { (io_size as f64 * 1.5) as u64 }

/// How many runs of `per_run` bytes today's write limit still allows.
fn io_runs_within(written: u64, limit: u64, per_run: u64) -> usize {
    usize::try_from(limit.saturating_sub(written) / per_run.max(1)).unwrap_or(usize::MAX)
}

/// "7.6 of 8.0 GiB".
fn io_used(written: u64, limit: u64) -> String { format!("{:.1} of {:.1} GiB", written as f64 / (1u64 << 30) as f64, limit as f64 / (1u64 << 30) as f64) }

fn ms(c: &Ctx, base: u64) -> Duration { Duration::from_millis((base as f64 * c.scale) as u64) }

/// Latency side of the CPU benchmarks, the same on a quiet and on a loaded machine: thread
/// ping-pong, the light frame loop (tail and median), the game loop (frame time, tail, pacing)
/// and the cache-bound game loop (frame time and tail over a working set of half the largest L3).
/// `quiet`: the game loop's package power is the loop's own (under load the ballast's spinners
/// draw most of it, and the whole run's package power is recorded instead).
fn cpu_suite(c: &Ctx, s: &mut Sample, quiet: bool) {
    if let Some(p) = bench::pingpong_p99_us(2000) { s.insert(Metric::PingPongP99Us, p); }
    if let Some((t, m)) = bench::frame_us(ms(c, 600)) {
        if let Some(t) = t { s.insert(Metric::FrameP99Us, t); }
        s.insert(Metric::FrameMedUs, m);
    }
    if let Some(g) = bench::game_loop(ms(c, 720)) {
        s.insert(Metric::GameFrameMs, g.med_ms); s.insert(Metric::GameJitterUs, g.jitter_us);
        if let Some(t) = g.tail_ms { s.insert(Metric::GameTailMs, t); }
        if let (true, Some(w)) = (quiet, g.watts) { s.insert(Metric::GameW, w); }
    }
    if let Some((m, t)) = bench::cache_loop(ms(c, 600)) {
        s.insert(Metric::CacheFrameMs, m);
        if let Some(t) = t { s.insert(Metric::CacheTailMs, t); }
    }
}

fn run_idle(b: Benches, c: &Ctx) -> Result<Sample, PhaseError> {
    // Page cache and fragmentation only matter to the heap and I/O probes.
    if b.io || b.cpu_mem || b.settle { bench::settle(); } else { std::thread::sleep(Duration::from_millis(300)); }
    let mut s = Sample::new();
    if b.idle {
        std::thread::sleep(ms(c, 800));
        if let Some(w) = bench::idle_w_with(ms(c, 2000), c.battery, c.bat_period) { s.insert(Metric::IdleW, w); }
    }
    if b.cpu || b.cpu_mem {
        if let Some(w) = bench::wake_p99_us(ms(c, 600)) { s.insert(Metric::WakeP99Us, w); }
    }
    if b.cpu {
        cpu_suite(c, &mut s, true);
        s.insert(Metric::CpuSingle, bench::cpu_single(ms(c, 400)));
        let k = bench::contended(ms(c, 600));
        s.insert(Metric::CpuMulti, k.rate);
        if let Some(e) = k.eff { s.insert(Metric::CpuEff, e); }
        if let Some(f) = k.frame_tail { s.insert(Metric::BusyFrameP99Us, f); }
        if let Some(t) = bench::burst_job_tail_ms(&c.exe, ms(c, 450)) { s.insert(Metric::BurstJobTailMs, t); }
    }
    if b.cpu || b.cpu_mem { if let Some(j) = bench::jobs_per_sec(&c.exe, ms(c, 450)) { s.insert(Metric::JobsPerSec, j); } }
    if b.cpu_mem { bench::probe_child(&c.exe, 512, &mut s)?; }
    if b.io { bench::io(&c.dir, c.io_size, &mut s)?; }
    if b.rcu { if let Some(w) = bench::rcu_wait_ms(ms(c, 350)) { s.insert(Metric::RcuWaitMs, w); } }
    if b.collapse { bench::collapse_child(&c.exe, &mut s)?; }
    if b.gpu { if let Some(us) = bench::gpu_wait_us() { s.insert(Metric::GpuWaitUs, us); } }
    Ok(s)
}

/// One loaded run (memory is compacted once per knob, not per run): the sample or the probe's
/// error, and what the OOM counter saw (`load_measured`).
fn run_load(b: Benches, c: &Ctx) -> (Result<Sample, PhaseError>, bench::Oom) {
    std::thread::sleep(ms(c, 800));  // kswapd settles on the new values
    load_measured(bench::vm_counters, || -> Result<Sample, PhaseError> {
        let mut s = Sample::new();
        if let Some(w) = bench::wake_p99_us(ms(c, 600)) { s.insert(Metric::WakeP99Us, w); }
        if b.cpu {
            cpu_suite(c, &mut s, false);
            s.insert(Metric::CpuSingle, bench::cpu_single(ms(c, 400)));
            // The ballast's spinners hold half the CPUs already: 1.5 threads per CPU on top of them.
            let k = bench::contended(ms(c, 450));
            s.insert(Metric::CpuMulti, k.rate);
            if let Some(f) = k.frame_tail { s.insert(Metric::BusyFrameP99Us, f); }
            if let Some(t) = bench::burst_job_tail_ms(&c.exe, ms(c, 450)) { s.insert(Metric::BurstJobTailMs, t); }
        }
        // Short jobs under memory pressure: every fresh heap is paid for by reclaim.
        if let Some(j) = bench::jobs_per_sec(&c.exe, ms(c, 450)) { s.insert(Metric::JobsPerSec, j); }
        if b.cpu_mem { bench::probe_child(&c.exe, 256, &mut s)?; }
        if b.io { bench::io(&c.dir, c.io_size / 4, &mut s)?; }
        Ok(s)
    })
}

/// The loaded run's frame: both vmstat counters before and after `body` (one read each), the
/// package power over it. The end of the OOM counter is read whatever `body` returned: a probe that
/// failed used to return before it, and the kill went unseen. Stalls go in only when both reads
/// worked and the counter did not go backwards (an unknown is neither 0 nor 2^64 stalls).
/// `PkgW` is the CPU package's draw: kept in the sample whatever the power source, its row's power
/// objective takes it only on RAPL (`power_metric_ok`).
fn load_measured(mut counters: impl FnMut() -> Result<bench::VmCounters, String>, body: impl FnOnce() -> Result<Sample, PhaseError>) -> (Result<Sample, PhaseError>, bench::Oom) {
    let (c0, t0) = (counters(), Instant::now());
    let (res, w) = bench::with_pkg_power(body);
    let c1 = counters();
    let secs = t0.elapsed().as_secs_f64();
    let (oom, stalls) = bench::vm_delta(&c0, &c1);
    let res = res.map(|mut s| {
        if let (Some(n), true) = (stalls, secs > 0.0) { s.insert(Metric::StallsPerSec, n as f64 / secs); }
        if let Some(w) = w.filter(|w| *w > 0.0) { s.insert(Metric::PkgW, w); }
        s
    });
    (res, oom)
}

/// One run of the IO phase: page cache dropped (the previous run's file pages must not serve
/// this one's reads), then the storage suite on the measured disk.
/// With `b.files` a cold listing comes first, straight after the drop, and the small writes last.
fn run_io(b: Benches, c: &Ctx) -> Result<Sample, PhaseError> {
    if b.files { bench::file_tree(&c.dir)?; }
    cold_cache(calib::scoped_io_enabled(), || {
        unsafe { libc::sync(); }
        std::fs::write("/proc/sys/vm/drop_caches", "3").map_err(|e| e.to_string())
    })?;
    // Scoped benchmark 8: bench::io already uses posix_fadvise(DONTNEED)
    // for the benchmark's own file and O_DIRECT for random reads. No global
    // cache eviction; benchmark version 8 prevents merging with old rows.
    let mut s = Sample::new();
    if b.files { s.insert(Metric::FileScanMs, bench::file_scan_ms()?); }
    bench::io(&c.dir, c.io_size, &mut s)?;
    if b.files { s.insert(Metric::SmallFilesMs, bench::small_files_ms()?); }
    Ok(s)
}

/// The storage run's cold start. Benchmark 7 (global): the whole page cache is dropped first, and a
/// drop that fails ends the run with an error - it used to be ignored, and a warm-cache run was
/// recorded as a benchmark-7 row. Benchmark 8 (scoped, its own version and sessions): no global drop.
fn cold_cache(scoped: bool, drop_all: impl FnOnce() -> Result<(), String>) -> Result<(), PhaseError> {
    if scoped { return Ok(()); }
    drop_all().map_err(|e| PhaseError { why: Ended::CacheDrop, text: format!("the page cache could not be dropped ({e}): the global cold-cache storage benchmark cannot run") })?;
    std::thread::sleep(Duration::from_millis(400));
    Ok(())
}

fn written_bytes(before: Option<u64>, after: Option<u64>, estimate: u64) -> u64 {
    before.zip(after).and_then(|(a, b)| b.checked_sub(a)).unwrap_or(estimate)
}

/// Settle the write reservation before a restore can fail. A failed global
/// cache drop stops the storage phase once settings have been restored.
fn finish_probe<S>(state: &mut S, phase: Phase, error: Option<&PhaseError>,
                   settle: impl FnOnce(&mut S), restore: impl FnOnce(&mut S) -> Result<(), PhaseError>) -> Result<Option<String>, PhaseError> {
    settle(state);
    restore(state)?;
    Ok(error.filter(|e| phase == Phase::Io && e.why == Ended::CacheDrop)
        .map(|e| format!("storage phase stopped: {e}")))
}

/// One run of the DEV phase (battery): the devices settle into their idle power states, then the
/// whole machine's idle power over at least ten seconds and four fresh battery readings. The drive's
/// wake-up reads (`b.io`) come after that window: they would wake what the window measures asleep.
fn run_dev(b: Benches, c: &Ctx) -> Result<Sample, PhaseError> {
    std::thread::sleep(ms(c, 3000));
    let mut s = Sample::new();
    let (e0, t0) = (bench::battery_energy_uwh(), Instant::now());
    let w = bench::idle_w_with(ms(c, 10_000), true, c.bat_period).ok_or("no battery power reading")?;
    // Second estimate from the energy counter over the same window: a power_now in the wrong
    // unit or averaged by the firmware shows up as a disagreement.
    if let Some(we) = e0.zip(bench::battery_energy_uwh()).and_then(|(a, b)| bench::energy_watts(a, b, t0.elapsed().as_secs_f64())) {
        if bench::battery_estimates_disagree(w, we) { eprintln!("\nbattery: power reading {w:.1} W, energy counter {we:.1} W (> 20 % apart)"); }
    }
    s.insert(Metric::IdleW, w);
    if b.io { if let Some(us) = bench::dev_wake_us() { s.insert(Metric::DevWakeUs, us); } }
    Ok(s)
}

/// Seconds per run (default windows; --thorough scales them).
fn est_secs(ph: Phase, b: Benches, scale: f64) -> f64 {
    let s = match ph {
        // Two wake-up reads after 2.5 s each, now and then a third wait.
        Phase::Dev => 13.5 + if b.io { 6.0 } else { 0.0 },
        Phase::Idle => 0.3 + if b.io || b.cpu_mem { 0.8 } else { 0.0 } + if b.idle { 2.8 } else { 0.0 } + if b.cpu || b.cpu_mem { 1.1 } else { 0.0 }
            + if b.cpu { 3.7 } else { 0.0 } + if b.cpu_mem { 1.8 } else { 0.0 } + if b.io { 4.0 } else { 0.0 } + if b.rcu { 0.4 } else { 0.0 } + if b.collapse { 0.3 } else { 0.0 } + if b.gpu { 0.3 } else { 0.0 },
        Phase::Load => 1.9 + if b.cpu { 3.5 } else { 0.0 } + if b.cpu_mem { 1.0 } else { 0.0 } + if b.io { 2.0 } else { 0.0 },
        Phase::Io => 0.6 + 4.0 + if b.files { 0.3 } else { 0.0 },
    };
    s * scale
}

/// Runs for one knob: the reference opens and closes each round (drift shows
/// up as reference noise), every candidate once per round.
fn runs_for(values: usize, rounds: usize) -> usize { rounds * (values + 1) + 1 }

/// Run order: [ref, c1..cn, ref] per round, candidates rotated between rounds.
fn order(reference: &str, cands: &[String], rounds: usize) -> Vec<String> {
    let mut out = Vec::new();
    for r in 0..rounds {
        out.push(reference.to_owned());
        let mut c = cands.to_vec();
        let n = c.len();
        if n > 0 { c.rotate_left(r % n); }
        out.extend(c);
    }
    out.push(reference.to_owned());
    out
}

/// One planned measurement: a key in one phase.
struct Item { key: String, phase: Phase, benches: Benches, reference: String, values: Vec<String>, secs: f64 }

/// `--only` entry: a key, or a group alias (@thp, @mem, @cpu, @sched, @io = Storage rows + dirty window).
fn selects(x: &str, key: &str, group: &str) -> bool {
    match x {
        "@io" | "@storage" => calib::io_key(key),
        "@thp" => key == "thp" || key.starts_with("thp."),
        "@mem" => group == "Memory",
        "@cpu" => group == "CPU",
        "@sched" => group == "Scheduler",
        "@bore" => key == "kernel.sched_bore" || key.starts_with("kernel.sched_burst_"),
        "@dev" | "@devices" => calib::dev_key(key),
        _ => x.strip_prefix("group:").map_or(x == key, |g| calib::group_of(key, group) == g),
    }
}

/// Why a boost row is not measured, by the dies' roles. The global row writes both dies: next to the frequency
/// die's own row it would overwrite that one on every change and every restore.
fn boost_blocked(key: &str, cache_ccd: Option<usize>, freq_ccd: Option<usize>) -> Option<&'static str> {
    let freq = freq_ccd.filter(|_| cache_ccd.is_some() && cache_ccd != freq_ccd);
    let die = match key { "cpu.boost" => return freq.map(|_| "X3D: the frequency die's boost is measured instead"), "cpu.boost_ccd0" => 0, "cpu.boost_ccd1" => 1, _ => return None };
    (freq != Some(die)).then_some("CCD role (structural): only the frequency die of an X3D chip is measured")
}

/// The values of a row that depend on this machine's dies, core types or uncore range (None = not such a row).
/// Clock caps: the Desktop rule's cap for the V-Cache die, 70 % of its maximum for the frequency die. Kernel work and
/// interrupts: every CPU, or the cores a game does not use.
fn topology_values(key: &str, live: &str, dies: &[tune::Ccx], ecores: bool, uncore: Option<(u64, u64)>) -> Option<Vec<String>> {
    let die = |r: &str| tune::resolve_ccd(dies, r);
    let x3d = die("cache").zip(die("frequency")).filter(|(c, f)| c.index != f.index);
    let below = |khz: u64| if live.parse::<u64>().is_ok_and(|l| khz > 0 && khz < l) { vec![khz.to_string()] } else { Vec::new() };
    Some(match key {
        "cpu.max_freq_ccd0" | "cpu.max_freq_ccd1" => {
            let Some((cache, freq)) = x3d else { return Some(Vec::new()) };
            let i = usize::from(key.ends_with('1'));
            if i == cache.index { below(centurion_helpers::autotune::CACHE_DIE_CAP_KHZ) } else if i == freq.index { below(freq.max_khz * 7 / 10) } else { Vec::new() }
        }
        "wq.cpumask" | "irq.affinity" | "irq.nvidia" | "irq.nvme" | "irq.nvme1" | "irq.nvme2" => {
            let Some(aside) = x3d.map(|(_, f)| format!("ccd{}", f.index)).or_else(|| ecores.then(|| "ecore".into())) else { return Some(Vec::new()) };
            // "mixed" or a set of CPUs of its own is no value a run could go back to as its reference.
            if live == "all" { vec![aside] } else if live == aside { vec!["all".into()] } else { Vec::new() }
        }
        // One point for both limits, so that a run with both never asks for a floor above the ceiling.
        "cpu.uncore_max_khz" | "cpu.uncore_min_khz" => uncore.map(|(lo, hi)| centurion_helpers::autotune::uncore_low(lo, hi).to_string()).into_iter().collect(),
        _ => return None,
    })
}

/// Why a small-file row is not measured: its file system must be the one the storage suite writes to, and a cold
/// listing needs the global cache drop.
fn file_row_blocked(key: &str, volume: Option<&(String, String)>, files: &[PathBuf], scoped: bool) -> Option<&'static str> {
    if scoped { return Some("a cold listing needs the global page-cache drop (CENTURION_IO_SCOPED_CACHE is on)"); }
    let on = |fs: &str| volume.is_some_and(|(t, _)| t == fs);
    if key.starts_with("fs.ext4_") { return (!on("ext4")).then_some("the storage suite's directory is not on ext4 (--dir PATH)"); }
    if !on("f2fs") { return Some("the storage suite's directory is not on F2FS (--dir PATH)"); }
    let here = |f: &PathBuf| f.parent().and_then(|d| d.file_name()).is_some_and(|n| volume.is_some_and(|(_, dev)| n.to_string_lossy() == *dev));
    (key.starts_with("f2fs.fs") && !files.iter().any(here)).then_some("another F2FS volume than the storage suite's (--dir PATH)")
}

/// Why a drive interrupt row is not measured: the storage suite must read from the drive it moves. `drives` in the
/// order of the numbered rows.
fn nvme_irq_blocked(key: &str, disk: &str, drives: &[String]) -> Option<&'static str> {
    let Some(at) = drives.iter().position(|d| d == disk) else { return Some("the storage suite's disk is not an NVMe drive (--dir PATH)") };
    let slot = match key { "irq.nvme1" => 0, "irq.nvme2" => 1, _ => return None };
    if drives.len() == 1 { return Some("the only drive: irq.nvme is measured instead"); }
    (at != slot).then_some("another drive than the storage suite's (--dir PATH)")
}

fn plan(rounds: usize, scale: f64, ram: u64, only: &Option<Vec<String>>, phase: &str, cal: &Calibration, dir: &str, disk: &Result<String, String>, battery: bool, margin: f64) -> (Vec<Item>, Vec<(String, String)>) {
    let swap = bench::meminfo_kb("SwapTotal:").unwrap_or(0) > 0;
    let zram = std::fs::read_to_string("/proc/swaps").unwrap_or_default().contains("/dev/zram");
    let numa = std::fs::read_dir("/sys/devices/system/node").map(|d| d.flatten().filter(|e| e.file_name().to_string_lossy().starts_with("node")).count()).unwrap_or(1);
    let mut items = Vec::new();
    let mut skipped = Vec::new();
    let mut keys: Vec<(String, &'static str)> = vec![("vm.dirty".into(), "Memory"), ("thp".into(), "Memory")];
    if tune::slice_supported() { keys.push((centurion_helpers::autotune::SLICE_KEY.into(), "Scheduler")); }
    else { skipped.push((centurion_helpers::autotune::SLICE_KEY.into(), "slice request needs EEVDF on 6.12+ (not sched_ext / Project C)".into())); }
    // One chip-wide EPP on a multi-CCD CPU: the global row is hidden there and the CCD rows are roles.
    if tune::ccx_groups().len() > 1 && EPP_DIES.iter().all(|k| tune::find(k).is_some_and(|t| !tune::files(t).is_empty())) {
        let cur = |k: &str| tune::find(k).and_then(tune::current);
        match dies_epp_blocked([cur("cpu.governor_ccd0"), cur("cpu.governor_ccd1")], cur("cpu.dynamic_epp")) {
            Some(why) => skipped.push((EPP_DIES_KEY.into(), why.into())),
            None => keys.push((EPP_DIES_KEY.into(), "CPU")),
        }
    }
    let scx_active = centurion_helpers::scx::active();
    let uncore = centurion_helpers::autotune::uncore_range();
    // The dies' roles, where each die has a boost file of its own (kernel 6.11+).
    let dies = tune::ccx_groups();
    let per_die = ["cpu.boost_ccd0", "cpu.boost_ccd1"].iter().all(|k| tune::find(k).is_some_and(|t| !tune::files(t).is_empty()));
    let role = |r: &str| tune::resolve_ccd(&dies, r).map(|c| c.index).filter(|_| per_die);
    let (cache_ccd, freq_ccd) = (role("cache"), role("frequency"));
    let hybrid = tune::hybrid().is_some();
    let (volume, rcu_ok) = (bench::volume_of(dir), bench::rcu_wait_supported());
    let nvme_drives = tune::nvme_slots();
    for t in tune::TUNABLES {
        if scx_active && centurion_helpers::scx::fair_key(t.key) {
            skipped.push((t.key.into(), "sched_ext active: fair-class scheduler knob excluded".into()));
            continue;
        }
        // These hardware-targeted controls are manual: the calibration runner must not
        // churn one drive's sleep limit, garbage collection, zram limits or network interrupts.
        // Even --only KEY cannot override this safety policy.
        const MANUAL: &[&str] = &["blk.nvme", "pm.nvme1", "pm.nvme2", "f2fs.fs", "zram.",
            "cpu.wake_latency_ccd0", "irq.network",
            "net.rps_cpus", "net.xps_cpus"];
        if !calib::file_key(t.key) && (tune::bound_storage(t) || MANUAL.iter().any(|prefix| t.key.starts_with(prefix))) {
            skipped.push((t.key.to_owned(), "manual hardware control: excluded from unattended calibration".into()));
            continue;
        }
        if calib::dev_key(t.key) {
            if !battery { skipped.push((t.key.to_owned(), "device power state: measured on battery only (RAPL cannot see it)".into())); continue; }
            if tune::missing(t) { skipped.push((t.key.to_owned(), "not on this machine/kernel".into())); continue; }
            keys.push((t.key.to_owned(), "Devices"));
            continue;
        }
        if calib::WIFI_KEYS.contains(&t.key) && !tune::missing(t) { skipped.push((t.key.to_owned(), "a probe of its own: --wifi-probe --only KEY".into())); }
        if !["CPU", "Scheduler", "Memory", "Storage"].contains(&t.group) { continue; }
        if let Some(why) = calib::why_excluded(t.key) { skipped.push((t.key.to_owned(), why.to_string())); continue; }
        if let Some(why) = boost_blocked(t.key, cache_ccd, freq_ccd) { skipped.push((t.key.to_owned(), why.into())); continue; }
        let why = if !tune::vendor_ok(t) { Some("other CPU vendor") }
            else if t.key == "cpu.epp" && hybrid { Some("P- and E-cores have an EPP of their own, which is measured instead") }
            else if t.key == "sched.ext" && scx_active { Some("a sched_ext scheduler is running: set it to none first") }
            else if t.key == "sched.ext" && tune::missing(t) { Some("no sched_ext scheduler is installed (or the kernel has no sched_ext)") }
            else if t.key == "cpu.smt" && tune::current(t).as_deref() != Some("on") { Some("SMT is not on: it is only ever switched off for a run") }
            else if t.key == "kernel.sched_rt_runtime_us" && tune::kernel_version() < (6, 12) { Some("before kernel 6.12 nothing else protects the machine from a runaway real-time thread") }
            else if (["irq.affinity", "irq.nvidia"].contains(&t.key) || calib::NVME_IRQ_KEYS.contains(&t.key)) && tune::irqbalance_running() { Some("irqbalance is running: it would move the interrupts back during a run") }
            else if tune::missing(t) { Some("not on this machine/kernel") }
            else if calib::gpu_key(t.key) && battery { Some("measured on AC only: the benchmark keeps the NVIDIA card awake") }
            else if calib::gpu_key(t.key) && bench::nvidia_asleep() { Some("the NVIDIA card is asleep: the benchmark would wake it") }
            else if calib::gpu_key(t.key) && centurion_helpers::intel_uv_search::gpustress().is_none() { Some("centurion-gpustress is not installed") }
            else if calib::rcu_key(t.key) && !rcu_ok { Some("this kernel refuses the call that waits for a grace period (nohz_full)") }
            else if calib::file_key(t.key) { file_row_blocked(t.key, volume.as_ref(), &tune::files(t), calib::scoped_io_enabled()) }
            else if let (true, Ok(d)) = (calib::NVME_IRQ_KEYS.contains(&t.key), disk) { nvme_irq_blocked(t.key, d, &nvme_drives) }
            else if t.key.starts_with("zswap.") && (zram || !swap) { Some("zram / no swap: zswap unused") }
            else if ["vm.swappiness", "vm.page_cluster", "thp.khp_max_ptes_swap"].contains(&t.key) && !swap { Some("no swap") }
            else if calib::collapse_key(t.key) && !bench::khugepaged_on() { Some("huge pages are off: khugepaged does not run") }
            else if (t.key == "kernel.numa_balancing" || t.key == "vm.zone_reclaim_mode") && numa <= 1 { Some("single NUMA node") }
            else { None };
        if let Some(w) = why { skipped.push((t.key.to_owned(), w.to_owned())); continue; }
        keys.push((t.key.to_owned(), t.group));
    }
    for (key, group) in keys {
        if only.as_ref().is_some_and(|o| !o.iter().any(|x| selects(x, &key, group))) { continue; }
        // Named on its own by --only, it is measured all the same.
        if cal.parked_here(&key, margin, battery, live_label(&key, disk.as_ref().ok().map(String::as_str)).as_deref())
            && !only.as_ref().is_some_and(|o| o.contains(&key)) {
            skipped.push((key, "left out of calibration (centurion-calibrate --parked; --unpark KEY measures it again)".into())); continue;
        }
        if calib::io_key(&key) { if let Err(e) = disk { skipped.push((key, format!("no storage suite: {e} (--dir PATH on a local disk)"))); continue; } }
        if key.starts_with("kernel.sched_burst_") && live_label("kernel.sched_bore", None).as_deref() == Some("0") {
            skipped.push((key, "BORE is off (kernel.sched_bore 0): its tunables change nothing".into())); continue;
        }
        let Some(reference) = live_label(&key, disk.as_ref().ok().map(String::as_str)) else {
            let root_only = tune::find(&key).is_some_and(tune::needs_root) && unsafe { libc::geteuid() } != 0;
            skipped.push((key, if root_only { "readable by root only: refresh the Optimize page once, then try again" } else { "live value unreadable" }.into()));
            continue;
        };
        if key == tune::MGLRU_MIN_TTL && !tune::mglru_ttl_supported(&reference, tune::mglru_ttl_step_ms()) {
            skipped.push((key, "live TTL cannot be confirmed as restorable at this kernel's tick resolution".into()));
            continue;
        }
        if let Some(why) = (key == "cpu.min_freq").then(|| floor_blocked(&reference)).flatten() { skipped.push((key, why.into())); continue; }
        let t = tune::find(&key);
        let mut opts: Vec<String> = t.map(|t| tune::options(t).into_iter().map(|(v, _)| v).collect()).unwrap_or_default();
        // "≤ POLL" (no real idle state) is never benchmarked.
        if key == "cpu.cstate_max" { let names = tune::cstate_names(); opts.retain(|o| !tune::poll_only_cstate(&names, o)); }
        let raw = match key.as_str() {
            "vm.dirty" => vec!["0.25".into(), "0.5".into(), "2".into()],
            "thp" => vec!["never".into(), "madvise".into(), "always".into(), "madvise+mthp".into(), "always+mthp".into()],
            "sched.ext" => centurion_helpers::scx::trials(&centurion_helpers::scx::available()),
            _ => topology_values(&key, &reference, &dies, hybrid, uncore).or_else(|| calib::override_values(&key, &reference, ram / 1024)).or_else(|| t.map(|t| calib::generic_values(&t.kind, &reference, &opts))).unwrap_or_default(),
        };
        // No row of its own: what both CCD rows offer.
        if key == EPP_DIES_KEY {
            let mut both = EPP_DIES.iter().filter_map(|k| tune::find(k)).map(|t| tune::options(t).into_iter().map(|(v, _)| v).collect::<Vec<_>>());
            opts = both.next().unwrap_or_default();
            for other in both { opts.retain(|o| other.contains(o)); }
        }
        let mut values = Vec::new();
        for v in raw {
            let vs = if v == "@wsf" {
                [128u64, 256, 512].iter().map(|h| h << 20).filter(|h| *h <= (ram / 50).min(1 << 30))
                    .map(|h| centurion_helpers::autotune::wsf_for(h, ram).to_string()).collect()
            } else { vec![v] };
            for x in vs {
                if key != "sched.ext" && t.is_some_and(|t| t.kind == tune::Kind::Choice) && !opts.is_empty() && !opts.contains(&x) { continue; }
                if key == EPP_DIES_KEY && !opts.contains(&x) { continue; }
                // Outside the key's own range: refused later, in the middle of a run.
                if let (Some(tune::Kind::Int { min, max }), Ok(n)) = (t.map(|t| &t.kind), x.parse::<i64>()) { if !(*min..=*max).contains(&n) { continue; } }
                if x != reference && !values.contains(&x) { values.push(x); }
            }
        }
        if key == "vm.dirty" {
            // Windows are clamped to [32 MiB, min(RAM/50, 1 GiB)]: on a fast disk several become the same limits,
            // which would be measured as different doses (or as the reference itself).
            let rate = centurion_helpers::iorate::gather().bps;
            let bytes = |w: &str| w.parse::<f64>().ok().map(|w| centurion_helpers::autotune::dirty_pair(rate, ram, w));
            let mut seen = vec![bytes(&reference)];
            values.retain(|v| { let b = bytes(v); if seen.contains(&b) { false } else { seen.push(b); true } });
        }
        if values.is_empty() { skipped.push((key, "no alternative values".into())); continue; }
        for (ph, b) in calib::phases_for(&key, group) {
            if phase != "both" && !phase.split(',').any(|p| p == ph.name()) { continue; }
            let secs = est_secs(ph, b, scale) * runs_for(values.len(), rounds) as f64;
            items.push(Item { key: key.clone(), phase: ph, benches: b, reference: reference.clone(), values: values.clone(), secs });
        }
    }
    // Least measured first; phases stay together (one ballast for the whole load phase).
    items.sort_by(|a, b| {
        let of = |i: &Item| cal.coverage_for(&i.key, i.phase, calib::bench_version(i.phase));
        a.phase.idx().cmp(&b.phase.idx()).then(of(a).total_cmp(&of(b)))
    });
    (items, skipped)
}

// ── sequential design ────────────────────────────────────────────────────────

/// How deep a session digs, from its time budget: the shape of the space-filling runs (how
/// many knobs change together), the run cap, the share spent space-filling, the batch size,
/// confirmation repeats, how many doubtful interactions are chased on purpose, the largest
/// random experiment, and how many dose refinements (midpoints of numeric ladders) are tried.
#[derive(Clone, Copy, Debug, PartialEq)]
struct Depth { name: &'static str, mix: Mix, cap: usize, init: f64, batch: usize, reps: usize, pairs: usize, crowd: usize, ladder: usize, explore: bool }

impl Depth {
    /// Whether the design varies the heat state: once every knob has its basic coverage (a hot run
    /// costs a heat soak), i.e. deep/max sessions and progressive stages from "crowd" on.
    fn heat(&self) -> bool { !matches!(self.name, "lean" | "lean/base" | "lean/pairs") }
}

impl Depth {
    /// `minutes`: the whole session (infinite = --all); `nf`: most knobs in one phase.
    fn pick(minutes: f64, nf: usize, name: Option<&str>) -> Depth {
        let n = name.unwrap_or(if minutes <= 20.0 { "lean" } else if minutes <= 50.0 { "deep" } else { "max" });
        let f = nf.max(4);
        match n {
            "deep" => Depth { name: "deep", mix: Mix { cluster: 0.35, cluster_k: (2, 5), spread_k: (4, 9), crowd: 0.2, crowd_k: (8, 14.min(f)) },
                              cap: 520, init: 0.5, batch: 6, reps: 3, pairs: 8, crowd: 10, ladder: 4, explore: false },
            "max" => Depth { name: "max", mix: Mix { cluster: 0.25, cluster_k: (2, 6), spread_k: (4, 10), crowd: 0.35, crowd_k: (10.min(f), (f / 2).max(12).min(f)) },
                             cap: 1000, init: 0.45, batch: 8, reps: 4, pairs: 16, crowd: 14, ladder: 8, explore: false },
            _ => Depth { name: "lean", mix: Mix::lean(), cap: 240, init: 0.55, batch: 5, reps: 2, pairs: 0, crowd: 6, ladder: 0, explore: false },
        }
    }
}

/// Progressive lean sessions: a short session builds on what the log already holds and
/// spends its time on the next thing the data lacks, so sessions left running while the
/// machine is free add up to a deep calibration. Stages per phase, derived from the log
/// itself (no counters to go stale; runs of deep/max sessions count too):
///   base   - until every value of every knob was in >= 6 runs
///   pairs  - until 90 % of knob pairs were changed together in >= 2 runs (gap-filling)
///   crowd  - until max(24, knobs) runs changed >= 8 knobs at once
///   refine - one session of dose refinement (or a deep/max session, or refined doses in the log)
///   polish - then rotating: doubt (interactions, triples), crowd, refine - the one done least
/// Every session's strategy is noted in the signature, so the next one knows what ran.
#[derive(Clone, Copy, Debug, PartialEq, PartialOrd)]
enum Stage { Base, Pairs, Crowd, Refine, Polish }

impl Stage {
    fn what(self) -> &'static str {
        match self {
            Stage::Base => "every value of every knob measured (>= 6 runs each)",
            Stage::Pairs => "every knob pair seen together (>= 2 runs), gaps first",
            Stage::Crowd => "crowded runs (many knobs at once: saturation, higher-order effects)",
            Stage::Refine => "dose refinement between measured levels",
            Stage::Polish => "rotating per session: interaction doubt, crowd, dose refinement",
        }
    }
}

/// Share of the phase's recent confirmation checks (the last `SURPRISE_SESSIONS` sessions that ran
/// any) whose measurement missed the prediction (SURPRISE). None with fewer than 3 checks.
fn surprise_rate(cal: &Calibration, phase: Phase) -> Option<f64> {
    let bv = calib::bench_version(phase);
    let recent: Vec<&Value> = cal.quality.iter().rev().filter(|q| q["phase"] == json!(phase.name())
        && cal.record_bench_version(q) == Some(bv) && q["checks"].as_u64().unwrap_or(0) > 0)
        .take(SURPRISE_SESSIONS).collect();
    let checks: u64 = recent.iter().map(|q| q["checks"].as_u64().unwrap_or(0)).sum();
    let hits: u64 = recent.iter().map(|q| q["surprises"].as_u64().unwrap_or(0)).sum();
    (checks >= 3).then_some(hits as f64 / checks as f64)
}
const SURPRISE_SESSIONS: usize = 4;
/// Surprise rate above which progressive sessions chase doubt first (`Depth::progressive`).
const SURPRISE_HIGH: f64 = 0.3;

/// What the log holds for one phase's knobs.
struct Progress { runs: usize, sessions: usize, main_min: f64, pairs2: f64, crowded: usize, crowd_need: usize, refined: usize, numeric: usize,
                  refine_done: bool, polish: [usize; 3] }

fn is_numeric(f: &Factor) -> bool { f.reference.parse::<f64>().is_ok() && !f.values.is_empty() && f.values.iter().all(|v| v.parse::<f64>().is_ok()) }

/// A numeric value strictly between the knob's planned levels that is not one of them.
fn is_mid(f: &Factor, v: &str) -> bool {
    let Ok(x) = v.parse::<f64>() else { return false };
    let lv: Vec<f64> = std::iter::once(&f.reference).chain(&f.values).filter_map(|s| s.parse().ok()).collect();
    let (lo, hi) = lv.iter().fold((f64::MAX, f64::MIN), |(a, b), l| (a.min(*l), b.max(*l)));
    lv.len() >= 2 && x > lo && x < hi && !lv.iter().any(|l| (l - x).abs() < 1e-9)
}

/// Values of `phase`'s knobs that the kernel refused to take in the phase's newest session
/// (`quality["refused_values"]`; a kernel that takes one again clears it there).
fn refused_last(cal: &Calibration, phase: Phase) -> Vec<(String, String)> {
    cal.quality.iter().rev().find(|q| q["phase"] == json!(phase.name())).and_then(|q| q["refused_values"].as_array())
        .map(|a| a.iter().filter_map(|kv| Some((kv[0].as_str()?.to_owned(), kv[1].as_str()?.to_owned()))).collect()).unwrap_or_default()
}

/// What the log holds for `factors`. A value no run can hold is left out of the count: one that is
/// unsafe on its own (an OOM kill, a freeze, the memory brake twice - every design leaves it out) or
/// that the kernel refuses to take. Such a value stayed below 6 runs for good, so `main_min` never
/// reached the base stage's end and every progressive session after one OOM kill was a base session
/// again: no pairs, no crowding, no heat, no dose refinement. A knob left without any measurable
/// value is out of the pair count for the same reason.
///
/// Runs count as they do in the model (`Calibration::row_say`): a disturbed run or one of another
/// kernel is part of a measurement. Runs of other kernels bring a value all but one run of the way: every
/// value is still tried on a new kernel, and the old kernel's measurements are not paid for again.
fn progress(cal: &Calibration, phase: Phase, factors: &[Factor]) -> Progress {
    progress_for(cal, phase, factors, calib::bench_version(phase))
}

/// Full runs per value that end the base stage.
const BASE_RUNS: f64 = 6.0;

fn progress_for(cal: &Calibration, phase: Phase, factors: &[Factor], bv: u8) -> Progress {
    let refused = refused_last(cal, phase);
    let factors: Vec<Factor> = factors.iter().filter_map(|f| {
        let values: Vec<String> = f.values.iter().filter(|v| {
            let kv = (f.key.clone(), (*v).clone());
            !cal.avoid_cfg(std::slice::from_ref(&kv)) && !refused.contains(&kv)
        }).cloned().collect();
        (!values.is_empty()).then(|| Factor { values, ..f.clone() })
    }).collect();
    let factors = &factors[..];
    let nf = factors.len();
    let idx: BTreeMap<&str, usize> = factors.iter().enumerate().map(|(i, f)| (f.key.as_str(), i)).collect();
    let mut vc: Vec<Vec<(f64, f64)>> = factors.iter().map(|f| vec![(0.0f64, 0.0f64); f.values.len()]).collect(); // (this kernel, others)
    let (mut co, mut refined, mut sess) = (vec![0.0f64; nf * nf], vec![false; nf], std::collections::BTreeSet::new());
    let (mut runs, mut crowded) = (0, 0.0f64);
    let big = 8.min(nf.saturating_sub(1)).max(2);
    for r in cal.rows.iter().filter(|r| r.phase == phase && !r.field && r.bv == bv) {
        runs += 1;
        sess.insert(r.sess);
        let (say, here) = (cal.row_say(r), cal.this_kernel(&r.kernel));
        let ids: Vec<usize> = r.cfg.iter().filter_map(|(k, v)| {
            let i = *idx.get(k.as_str())?;
            match factors[i].values.iter().position(|x| x == v) { Some(j) => if here { vc[i][j].0 += say } else { vc[i][j].1 += say }, None => if is_mid(&factors[i], v) { refined[i] = true } }
            Some(i)
        }).collect();
        if ids.len() >= big { crowded += say; }
        for &a in &ids { for &b in &ids { if a < b { co[a * nf + b] += say; } } }
    }
    let total = nf * nf.saturating_sub(1) / 2;
    let seen2 = (0..nf).flat_map(|a| (a + 1..nf).map(move |b| (a, b))).filter(|(a, b)| co[a * nf + b] >= 1.5).count();
    Progress {
        runs, sessions: sess.len(), main_min: vc.iter().flatten().map(|(here, other)| here + other.min(BASE_RUNS - 1.0)).min_by(f64::total_cmp).unwrap_or(0.0),
        pairs2: if total == 0 { 1.0 } else { seen2 as f64 / total as f64 }, crowded: crowded.round() as usize,
        crowd_need: if nf < 10 { 0 } else { 24.max(nf) }, refined: refined.iter().filter(|x| **x).count(),
        numeric: factors.iter().filter(|f| is_numeric(f)).count(),
        refine_done: cal.strategies_for(phase, bv).iter().any(|s| matches!(s.as_str(), "lean/refine" | "lean/polish-refine" | "deep" | "max")),
        polish: ["lean/polish-doubt", "lean/polish-crowd", "lean/polish-refine"].map(|n| cal.strategies_for(phase, bv).iter().filter(|s| *s == n).count()),
    }
}

impl Progress {
    fn stage(&self) -> Stage {
        if self.main_min < BASE_RUNS - 0.5 { Stage::Base } // half a run: light disturbances do not repeat the stage
        else if self.pairs2 < 0.9 { Stage::Pairs }
        else if self.crowded < self.crowd_need { Stage::Crowd }
        else if !self.refine_done && self.refined == 0 && self.numeric > 0 { Stage::Refine }
        else { Stage::Polish }
    }
    fn line(&self) -> String {
        format!("{} run(s) in {} session(s); least-measured value {:.1}/6 full runs, knob pairs seen twice {:.0} %/90 %, crowded runs {}/{}, refined doses {}",
                self.runs, self.sessions, self.main_min, self.pairs2 * 100.0, self.crowded, self.crowd_need, self.refined)
    }
}

impl Depth {
    /// A lean session's shape for its stage (time decides the run count). `explore`: once the
    /// decisions are settled the rest of the time keeps gathering coverage instead of stopping.
    /// `polish`: how often each polish strategy ran (the least-run one goes next). `surprising`: the
    /// phase's recent confirmations missed their predictions too often (`surprise_rate`): once every
    /// value is covered and the pairs are seen (from the crowd stage on), the session chases doubt
    /// (polish-doubt: doubtful interactions and triples) instead of following the rotation.
    fn progressive(stage: Stage, nf: usize, polish: [usize; 3], surprising: bool) -> Depth {
        let f = nf.max(4);
        let deep = Mix { cluster: 0.35, cluster_k: (2, 5), spread_k: (4, 9), crowd: 0.2, crowd_k: (8.min(f), 14.min(f)) };
        let crowd = Mix { cluster: 0.2, cluster_k: (2, 5), spread_k: (4, 9), crowd: 0.5, crowd_k: (8.min(f), 14.min(f)) };
        let d = |name, mix, init, batch, reps, pairs, crowd, ladder| Depth { name, mix, cap: 240, init, batch, reps, pairs, crowd, ladder, explore: true };
        if surprising && stage >= Stage::Crowd { return d("lean/polish-doubt", deep, 0.15, 6, 3, 16, 14, 2); }
        match stage {
            Stage::Base => d("lean/base", Mix::lean(), 0.55, 5, 2, 0, 6, 0),
            Stage::Pairs => d("lean/pairs", Mix { cluster: 0.3, cluster_k: (2, 5), spread_k: (4, 9), crowd: 0.0, crowd_k: (8, 12) }, 0.6, 5, 2, 6, 8, 0),
            Stage::Crowd => d("lean/crowd", crowd, 0.5, 6, 2, 8, 12, 0),
            Stage::Refine => d("lean/refine", deep, 0.2, 6, 3, 8, 10, 4),
            Stage::Polish => match (0..3).min_by_key(|&i| (polish[i], i)).unwrap_or(0) {
                0 => d("lean/polish-doubt", deep, 0.15, 6, 3, 16, 14, 2),
                1 => d("lean/polish-crowd", crowd, 0.4, 6, 2, 12, 14, 0),
                _ => d("lean/polish-refine", deep, 0.15, 6, 4, 8, 10, 6),
            },
        }
    }
}

/// One executed design point (empty cfg = reference run): wall-clock time, evidence weight, die
/// temperature at its start and whether it ran heat-soaked (cfg holds ("ctx.heat", "hot")).
struct Run { cfg: Cfg, s: Sample, order: usize, t: u64, w: f64, temp: Option<f64>, budget: Option<f64>, full: bool }

fn is_hot(cfg: &[(String, String)]) -> bool { cfg.iter().any(|(k, v)| k == "ctx.heat" && v == "hot") }

/// What every row of a session shares: the power source, the measurement context and, per phase,
/// this machine's reference-run scatter from earlier sessions (`Calibration::ref_log_sd`).
#[derive(Clone)]
struct Meta { src: calib::PowerSrc, cx: String, sd: [BTreeMap<Metric, f64>; 4] }

impl Meta {
    fn new(cal: &Calibration, src: calib::PowerSrc, cx: String) -> Meta {
        Meta { src, cx, sd: Phase::ALL.map(|ph| cal.ref_log_sd(ph, if ph == Phase::Dev { calib::PowerSrc::Battery } else { src })) }
    }
}

fn obj_index(m: Metric) -> usize { match m.objective() { Objective::Lat => 0, Objective::Thr => 1, Objective::Pwr => 2, Objective::Mem => 3 } }

/// Reference runs of this machine's earlier sessions that the pooled scatter (`Meta::sd`) is worth
/// next to the session's own.
const PRIOR_REFS: f64 = 6.0;

/// Weight of every metric inside its family (`Metric::family`), from the scatter of the session's
/// reference runs (robust sd of the log values) pooled with this machine's earlier sessions
/// (`prior`, worth `PRIOR_REFS` runs): w = 1 / (sd^2 + mean sd^2 of the family), i.e. halfway
/// between equal weights and inverse variance, then kept within 1/3..3x of the equal share. A
/// tail that jumps 30 % between identical runs no longer drowns a bandwidth that moves 1 %, and
/// no single metric can take a family over. A session with fewer than 4 reference runs takes the
/// pooled scatter alone (equal weights only on a machine without any), so short and long sessions
/// put a knob on the same scale.
fn metric_weights(refs: &[&Run], ms: &[Metric], prior: &BTreeMap<Metric, f64>) -> BTreeMap<Metric, f64> {
    let var = |m: Metric| -> Option<f64> {
        let v: Vec<f64> = refs.iter().filter_map(|r| r.s.get(&m)).filter(|x| x.is_finite() && **x + m.eps() > 0.0).map(|x| (x + m.eps()).ln()).collect();
        let own = robust_sd(&v).map(|s| (v.len() as f64, s * s));
        match (own, prior.get(&m).map(|p| p * p)) {
            (Some((n, s)), Some(p)) => Some((n * s + PRIOR_REFS * p) / (n + PRIOR_REFS)),
            (Some((_, s)), None) => Some(s),
            (None, p) => p,
        }
    };
    let mut fams: BTreeMap<&str, Vec<Metric>> = BTreeMap::new();
    for m in ms { fams.entry(m.family()).or_default().push(*m); }
    let mut out = BTreeMap::new();
    for mo in fams.values() {
        let measured: Vec<_> = mo.iter().filter_map(|&m| var(m).map(|v| (m, v))).collect();
        // An unmeasured metric keeps its equal share. Normalize measured siblings
        // among themselves so a missing sensor cannot erase their noise estimates.
        for m in mo { out.insert(*m, 1.0); }
        if measured.is_empty() { continue; }
        let mean = (measured.iter().map(|(_, v)| v).sum::<f64>() / measured.len() as f64).max(1e-6);
        let raw: Vec<_> = measured.iter().map(|&(m, v)| (m, 1.0 / (v + mean))).collect();
        let avg = raw.iter().map(|(_, w)| w).sum::<f64>() / raw.len() as f64;
        for (m, w) in raw { out.insert(m, (w / avg).clamp(1.0 / 3.0, 3.0)); }
    }
    out
}

/// Runs -> rows: per metric the log-ratio to the session's reference runs (all runs when there
/// are fewer than 3), sign so that + is better, each clipped to +-0.5 (a stray outlier cannot
/// dominate), averaged per family with the metric's noise weight (`metric_weights`), the families
/// averaged per objective and brought to the objective's scale (`calib::objective_gain`: the gain
/// summed over the objective's families, not diluted by the ones a knob does not touch). A metric
/// counts only if at least 80 % of the runs have it, so every run is judged on the same set.
/// Each row keeps its run's time (drift model) and weight.
fn compute_rows(runs: &[Run], phase: Phase, sess: u64, kernel: &str, n_total: usize, meta: &Meta) -> Vec<Row> {
    if runs.len() < 4 { return Vec::new(); }
    rows_on(&row_scale(runs, phase, meta), runs, phase, sess, kernel, n_total, meta)
}

/// What turns runs into rows (`compute_rows`): the metric vocabulary with each metric's reference
/// level, its noise weight inside its family, and each objective's family gain. Frozen before a
/// confirmation (`design_phase`), so the check reads its runs on the scale the model was trained
/// on: recomputed over the whole session, the confirmation's own runs moved the weights and could
/// push a metric under the 80 % gate, and the check compared another objective than the prediction.
struct Scale { base: BTreeMap<Metric, f64>, wts: BTreeMap<Metric, f64>, gain: [f64; 4] }

fn row_scale(runs: &[Run], phase: Phase, meta: &Meta) -> Scale {
    let row_src = if phase == Phase::Dev { calib::PowerSrc::Battery } else { meta.src };
    let refs: Vec<&Run> = runs.iter().filter(|r| r.cfg.is_empty()).collect();
    let base_runs: Vec<&Run> = if refs.len() >= 3 { refs.clone() } else { runs.iter().collect() };
    let mut base: BTreeMap<Metric, f64> = BTreeMap::new();
    let full_count = runs.iter().filter(|r| r.full).count();
    for m in Metric::ALL {
        // Fast probes intentionally omit heap/THP metrics. Establish the objective's
        // metric vocabulary ONLY from full-suite runs, never an 80%-of-all-runs gate
        // that would silently eliminate entire objectives when many candidates are fast.
        let sample = |r: &Run| r.s.get(&m).copied().filter(|v| v.is_finite() && v + m.eps() > 0.0);
        if full_count == 0 || runs.iter().filter(|r| r.full && sample(r).is_some()).count() * 5 < full_count * 4 { continue; }
        // The power objective holds only readings of the row's own power source (RAPL readings never
        // stand in for the battery's whole-machine discharge).
        if !calib::power_metric_ok(m, row_src) { continue; }
        let mut v: Vec<f64> = base_runs.iter().filter_map(|r| sample(r)).collect();
        if let Some(b) = calib::median(&mut v) { base.insert(m, b); }
    }
    // Weights over the metrics this phase actually measured (the others are not in any row).
    let wts = metric_weights(&refs, &base.keys().copied().collect::<Vec<_>>(), &meta.sd[phase.idx()]);
    let gain = calib::family_counts(base.keys().copied()).map(calib::objective_gain);
    Scale { base, wts, gain }
}

/// `runs` as rows on `scale`.
fn rows_on(scale: &Scale, runs: &[Run], phase: Phase, sess: u64, kernel: &str, n_total: usize, meta: &Meta) -> Vec<Row> {
    let Scale { base, wts, gain } = scale;
    // Start temperature relative to the session's typical start in the same heat state.
    let typical = |hot: bool| { let mut v: Vec<f64> = runs.iter().filter(|r| is_hot(&r.cfg) == hot).filter_map(|r| r.temp).collect(); calib::median(&mut v) };
    let (t_cool, t_hot) = (typical(false), typical(true));
    let typical_budget = |hot: bool| { let mut v:Vec<f64>=runs.iter().filter(|r|is_hot(&r.cfg)==hot).filter_map(|r|r.budget).collect();calib::median(&mut v) };
    let (b_cool,b_hot)=(typical_budget(false),typical_budget(true));
    let row_src = if phase == Phase::Dev { calib::PowerSrc::Battery } else { meta.src };
    runs.iter().map(|r| {
        let mut complete = [true; 4];
        let mut fam: BTreeMap<(usize, &str), (f64, f64)> = BTreeMap::new();
        for (m, b) in base {
            let e = m.eps();
            let Some(&v) = r.s.get(m).filter(|v| v.is_finite() && **v + e > 0.0 && b + e > 0.0) else {
                complete[obj_index(*m)] = false;
                continue;
            };
            let mut d = ((v + e) / (b + e)).ln();
            if !m.higher_better() { d = -d; }
            let w = wts.get(m).copied().unwrap_or(1.0);
            let a = fam.entry((obj_index(*m), m.family())).or_default();
            a.0 += w * d.clamp(-0.5, 0.5); a.1 += w;
        }
        let mut acc = [(0.0f64, 0usize); 4];
        for ((i, _), (s, w)) in &fam { acc[*i].0 += s / w; acc[*i].1 += 1; }
        let mut y = [f64::NAN; 4];
        for i in 0..4 {
            // A fast CPU run has a complete power objective, but its memory, throughput
            // and latency metric families are NOT the same suite as the reference.
            // Missing objectives stay NaN, so GP::obs(Some(i)) excludes them.
            if complete[i] && acc[i].1 > 0 && (r.full || i == 2) { y[i] = acc[i].0 / acc[i].1 as f64 * gain[i]; }
        }
        let tc = match (r.temp, if is_hot(&r.cfg) { t_hot } else { t_cool }) { (Some(t), Some(m)) => t - m, _ => f64::NAN };
        Row { phase, sess, pos: (r.order as f64 / n_total.max(runs.len()) as f64).min(1.0), t: r.t, kernel: kernel.into(), cfg: r.cfg.clone(), y, w: r.w,
              bv: calib::bench_version(phase), src: row_src, cx: meta.cx.clone(), tc, budget: if matches!(phase,Phase::Idle|Phase::Load){r.budget.zip(if is_hot(&r.cfg){b_hot}else{b_cool}).map(|(v,b)|v-b)}else{None}, field: false }
    }).collect()
}

/// Reference levels of a session's reference runs (watts): what the relative effects are relative to.
fn ref_levels(runs: &[Run], phase: Phase, src: calib::PowerSrc) -> Vec<(String, f64)> {
    let med = |m: Metric| { let mut v: Vec<f64> = runs.iter().filter(|r| r.cfg.is_empty()).filter_map(|r| r.s.get(&m).copied()).collect(); calib::median(&mut v) };
    let mut out = Vec::new();
    match phase {
        Phase::Idle => {
            if let Some(w) = med(Metric::IdleW) { out.push((format!("idle_w_{}", src.name()), w)); }
            if let (Some(w), calib::PowerSrc::Rapl) = (med(Metric::GameW), src) { out.push(("game_w".into(), w)); }
        }
        Phase::Load => if let (Some(w), calib::PowerSrc::Rapl) = (med(Metric::PkgW), src) { out.push(("pkg_w".into(), w)); },
        Phase::Dev => if let Some(w) = med(Metric::IdleW) { out.push(("idle_w_battery".into(), w)); },
        Phase::Io => {}
    }
    out
}

/// A session's reference level: per metric the median and robust sd of its reference runs.
fn baseline(runs: &[Run], phase: Phase, sess: u64, meta: &Meta) -> Value {
    let mut m = serde_json::Map::new();
    for metric in calib::Metric::ALL {
        let v: Vec<f64> = runs.iter().filter(|r| r.cfg.is_empty()).filter_map(|r| r.s.get(&metric).copied()).filter(|x| x.is_finite()).collect();
        let Some(med) = calib::median(&mut v.clone()) else { continue };
        m.insert(metric.name().into(), json!([round3(med), robust_sd(&v).map(round3)]));
    }
    json!({"t": now(), "sess": sess, "phase": phase.name(), "cx": meta.cx, "src": meta.src.name(), "bv": calib::bench_version(phase), "m": m})
}

/// The causes a run counts less for, each with its factor.
#[derive(Default)]
struct Causes(BTreeMap<String, f64>);
impl Causes {
    /// Whether the run is no measurement at all: forced idle, or more than about 3 CPUs of other programs. Smaller
    /// causes that come together leave a weak row the robust fit can judge; their product used to decide.
    fn invalid(&self) -> bool { self.0.contains_key("forced-idle") || self.0.get("busy").is_some_and(|w| *w < 0.2) }
    /// Notes `w` under `cause` when it takes anything, and hands it back.
    fn take(&mut self, cause: &str, w: f64) -> f64 {
        if w < 1.0 { self.0.insert(cause.to_owned(), round3(w)); }
        w
    }
    fn line(&self) -> String { self.0.iter().map(|(k, w)| format!("{k} x{w}")).collect::<Vec<_>>().join(", ") }
}

/// A finished run: sample, OOM kill, evidence weight (a busy machine counts less), time, start temperature.
struct Done { s: Sample, oom: bool, w: f64, t: u64, temp: Option<f64>, budget: Option<f64> }

struct Runner<'a> { j: Journal, c: &'a Ctx, rate: u64, ram: u64, ballast: Option<Ballast>, restarts: u32, runs: usize, t0: Instant, busy: usize,
                    /// Settings every run starts from (a run that changes the same key overrides them).
                    base: Cfg,
                    /// Per phase: the die temperature a cool run starts from (set by the phase's first cool run).
                    cool: [Option<f64>; 4],
                    /// When the last heat soak ended (consecutive hot runs only top it up).
                    last_hot: Option<Instant>,
                    /// Display state of the phase's first run, and how many runs differed from it.
                    /// The display state the current segment runs under, the segment's number, the segments of
                    /// the runs after the first one by the run's time (`Calibration::row_seg`), and whether
                    /// the segment still waits for its reference run.
                    disp0: Option<bench::DisplayState>, segment: u32, seg: BTreeMap<u64, u32>, need_ref: bool, disp_off: usize,
                    /// Seconds spent waiting for the die (or, in the IO phase, the drive) to cool.
                    gate_s: f64,
                    /// Runs measured while the firmware forced CPUs idle / while the drive was at its warning temperature.
                    forced: usize, disk_hot: usize,
                    /// Storage runs whose write speed fell mid-write (`bench::slc_drop`).
                    slc: usize,
                    /// Interrupt rates of each phase's reference runs (the yardstick of `bench::disturbances`),
                    /// and runs disturbed by outside activity, per kind ("irq", "disk", "net", "gpu").
                    irq_ref: [Vec<f64>; 4], parasites: BTreeMap<&'static str, usize>,
                    /// Causes of the runs that count less, by the run's time (`Calibration::row_why`).
                    why: BTreeMap<u64, BTreeMap<String, f64>>,
                    runtel: centurion_helpers::runtel::Monitor,
                    budget_meter: centurion_helpers::runtel::BudgetMeter,
                    run_history: [centurion_helpers::runtel::History; 4],
                    /// Bytes the storage suite wrote per day as older versions recorded them in the signature,
                    /// and the write ledger every storage run reserves in before it starts (None in tests: not saved).
                    io_legacy: BTreeMap<u64, u64>, io: calib::IoLedger, io_path: Option<&'static str>, io_runs: u64,
                    /// Measured bytes of this session's storage runs and their number; and whether the daily
                    /// write limit cut the storage phase short (its time then goes to the other phases).
                    io_seen: (u64, u64), io_limited: bool,
                    /// Power source the session runs on (true = AC; None = unknown, not watched), and whether it
                    /// went away for good (the session ends; the boot calibration waits for it and resumes).
                    ac0: Option<bool>, power_lost: bool, power_waits: usize,
                    /// Values the kernel refused to take this session (never designed or picked again in it),
                    /// and runs thrown away because a value could not be written or the power source changed mid-run.
                    unwritable: Vec<(String, String)>, dropped: usize,
                    /// Configurations of loaded runs the memory brake stopped, not yet noted in the signature
                    /// (`Design::exec` hands them to `Calibration::note_brake`).
                    braked: Vec<Cfg>,
                    /// Bounded preflight observations, before touching any tunable.
                    preflight_retries: usize, preflight_skips: usize, preflight_secs: f64,
                    /// `--strict` ended the session: its reference level left the history.
                    shifted: bool,
                    /// Runs in a row that were attempted and gave no measurement (`BARREN_MAX`).
                    barren: usize,
                    /// Seconds the heat soaks really took (a top-up after a hot run is shorter than a full soak).
                    soak_s: f64,
                    /// What the OOM counter saw in the last run (reset when a run starts), and the OOM
                    /// observations no measured run carries: a kill in a run that was thrown away or ended in an
                    /// error, or a counter that could not be read. Kept as events, never pinned on a setting.
                    last_oom: bench::Oom, oom_uncertain: Vec<Value>,
                    /// Seconds spent putting settings back (a phase's overrun past its deadline is reported
                    /// apart from this: `overrun_s` and `restore_s` in its quality record).
                    restore_s: f64,
                    /// Seconds the machine had been suspended since its start, when last looked at (`slept`).
                    asleep: f64 }

/// Attempted runs in a row without a measurement after which a phase ends. Every one of them was
/// thrown away for a reason that lasts (a machine kept busy by other programs, a drive that stays at
/// its warning temperature, firmware power capping, `CENTURION_PREFLIGHT_STRICT` on a machine that
/// never gets quiet): the designs kept offering runs, each was dropped, and the phase went on spending
/// its time budget - without end under `--all`, which has none - while nothing was measured.
const BARREN_MAX: usize = 8;

/// How long a session waits for its power source to come back before it ends.
const POWER_WAIT: Duration = Duration::from_secs(120);

impl Runner<'_> {
    fn new<'a>(c: &'a Ctx, rate: u64, ram: u64) -> Runner<'a> {
        let mut runner = Runner { j: Journal::default(), c, rate, ram, ballast: None, restarts: 0, runs: 0, t0: Instant::now(), busy: 0, base: Vec::new(),
                 cool: [None; 4], last_hot: None, disp0: None, segment: 0, seg: BTreeMap::new(), need_ref: false, disp_off: 0, gate_s: 0.0, forced: 0, disk_hot: 0, slc: 0, irq_ref: Default::default(), parasites: BTreeMap::new(), why: BTreeMap::new(),
                 runtel: if cfg!(test) { centurion_helpers::runtel::Monitor::disabled() } else { centurion_helpers::runtel::Monitor::new() }, run_history: Default::default(),
                 budget_meter: if cfg!(test) { centurion_helpers::runtel::BudgetMeter::disabled() } else { centurion_helpers::runtel::BudgetMeter::new() },
                 io_legacy: BTreeMap::new(), io: calib::IoLedger::default(),
                 io_path: (!cfg!(test)).then_some(calib::IO_LEDGER), io_runs: 0, io_seen: (0, 0), io_limited: false,
                 ac0: centurion_helpers::power::on_ac_settled(), power_lost: false, power_waits: 0, unwritable: Vec::new(), dropped: 0, braked: Vec::new(), preflight_retries: 0, preflight_skips: 0, preflight_secs: 0.0, shifted: false, barren: 0, soak_s: 0.0,
                 last_oom: bench::Oom::None, oom_uncertain: Vec::new(), restore_s: 0.0, asleep: suspended_s() };
        if !cfg!(test) {
            match calib::IoLedger::load(calib::IO_LEDGER) {
                Ok(ledger) => runner.io = ledger,
                // How much was written today is unknown: count the whole budget as used.
                Err(e) => {
                    eprintln!("storage phase off for today: {e}");
                    runner.io.days.insert(today(), c.io_budget);
                }
            }
        }
        runner
    }
    /// Bytes the storage suite wrote today, every session counted.
    fn io_written_today(&self) -> u64 {
        let day = today();
        self.io_legacy.get(&day).copied().unwrap_or(0) + self.io.written(day)
    }
    /// Storage runs today's write limit still allows, at what a run of this session really writes.
    fn io_left(&self) -> usize {
        let measured = self.io_seen.0.checked_div(self.io_seen.1).unwrap_or(0);
        io_runs_within(self.io_written_today(), self.c.io_budget, io_run_bytes(self.c.io_size).max(measured))
    }
    /// The session's power source must still be there: a charger pulled on AC (or plugged in on
    /// battery) moves the firmware limits, the power reading's source and the context every row is
    /// recorded under. Waits for it to come back (POWER_WAIT, then settles 5 s), else the session ends.
    fn power_check(&mut self) -> Result<(), PhaseError> {
        let Some(want) = self.ac0 else { return Ok(()) };
        if self.power_lost { return Err("the session's power source is gone: session ended".into()); }
        if centurion_helpers::power::on_ac_settled().map_or(true, |v| v == want) { return Ok(()); }
        if let Some(b) = self.ballast.take() { b.stop(); }
        let what = if want { "the charger was unplugged" } else { "a charger was plugged in" };
        eprintln!("\n{what}: the session waits up to {} s for its power source (AC: {want}) - every run in another power context would be recorded in this one",
                  POWER_WAIT.as_secs());
        self.power_waits += 1;
        let t0 = Instant::now();
        while t0.elapsed() < POWER_WAIT {
            if STOP.load(Ordering::SeqCst) { return Err(PhaseError::interrupted()); }
            std::thread::sleep(Duration::from_secs(2));
            if centurion_helpers::power::on_ac_settled() == Some(want) {
                eprintln!("power source back: settling 5 s, then the session continues");
                std::thread::sleep(Duration::from_secs(5));
                // The die cooled (or heated) meanwhile: the next cool run waits for the phase's start again.
                self.last_hot = None;
                return Ok(());
            }
        }
        self.power_lost = true;
        Err(format!("{what} and it did not come back within {} s: the session ends here (what it measured is kept)", POWER_WAIT.as_secs()).into())
    }
    /// Configurations to leave out of this session's designs and picks: the signature's unsafe
    /// sets and the values the kernel refused to take.
    fn bad(&self, cal: &Calibration) -> Vec<Cfg> {
        cal.unsafe_sets.iter().chain(&cal.soft_unsafe).cloned().chain(self.unwritable.iter().map(|kv| vec![kv.clone()])).collect()
    }
    fn refused(&self, cfg: &[(String, String)]) -> bool { cfg.iter().any(|kv| self.unwritable.contains(kv)) }
    fn need_ballast(&mut self) -> Result<(), PhaseError> {
        let dead = match self.ballast.as_mut() { None => true, Some(b) => !b.alive() };
        if !dead { return Ok(()); }
        if self.ballast.is_some() {
            self.restarts += 1;
            self.restore_settled()?;
            if self.restarts > 2 { return Err("ballast stopped by the brakes repeatedly: load phase ends here".into()); }
        } else { eprintln!("\nbuilding memory pressure (with fragmented free memory) ..."); }
        let b = Ballast::start(&self.c.exe)?;
        eprintln!("ballast holds {} MiB; {} MiB left available", b.held_mib, bench::meminfo_kb("MemAvailable:").unwrap_or(0) / 1024);
        self.ballast = Some(b);
        Ok(())
    }
    /// Optional bounded quiet gate. Every probe sees FOREIGN CPU work and machine
    /// disk/network/GPU counters, without writes or a privileged system-wide action.
    /// On expiry the default is fail-open with post-run downweighting intact.
    /// Strict opt-in drops the run; this never waits indefinitely.
    fn preflight(&mut self) -> bool {
        if !calibrate_flag("CENTURION_PREFLIGHT") { return true; }
        let begun = Instant::now();
        for attempt in 0..=2 {
            if STOP.load(Ordering::SeqCst) { return false; }
            // The load phase's pressure ballast is Centurion's own child: left out, as in `run`.
            let skip: Vec<u32> = self.ballast.as_ref().map(|b| b.pid).into_iter().collect();
            let fg = bench::Foreign::snapshot(&skip);
            let sys = bench::SysCounters::read();
            let sample_start = Instant::now();
            std::thread::sleep(Duration::from_millis(300));
            let secs = sample_start.elapsed().as_secs_f64();
            let act = sys.activity(&bench::SysCounters::read(), secs);
            let others = fg.busy_cpus(&skip, secs);
            let quiet = preflight_quiet(others, &act);
            if quiet { self.preflight_secs += begun.elapsed().as_secs_f64(); return true; }
            if attempt < 2 { self.preflight_retries += 1; std::thread::sleep(Duration::from_millis(200)); }
        }
        self.preflight_secs += begun.elapsed().as_secs_f64();
        eprintln!("\npreflight: machine remained busy after a bounded quiet wait");
        if calibrate_flag("CENTURION_PREFLIGHT_STRICT") {
            self.preflight_skips += 1;
            self.dropped += 1;
            return false;
        }
        true
    }
    /// Puts every original back. Once that fully succeeded, the run's knobs are no longer in effect:
    /// the in-flight record goes too. It used to stay until the next run's own record replaced it, so
    /// a hang in between (model fitting, building the ballast, a cool-down gate) was blamed on knobs
    /// that had already been restored and made them a permanent unsafe set. A failed restore keeps it.
    fn restore_settled(&mut self) -> Result<(), PhaseError> {
        let t = Instant::now();
        let errs = self.j.restore();
        self.restore_s += t.elapsed().as_secs_f64();
        for e in &errs { eprintln!("\nrestore: {e}"); }
        if errs.is_empty() { centurion_helpers::stability::inflight_clear(); Ok(()) } else { Err(PhaseError::restore_incomplete()) }
    }
    /// One run of `cfg` (all other knobs at their reference). None = a value could not be written,
    /// or the run was thrown away. `BARREN_MAX` thrown-away runs in a row end the phase (Err).
    fn run(&mut self, phase: Phase, b: Benches, cfg: &Cfg, note: &str) -> Result<Option<Done>, PhaseError> {
        let (dropped, refused) = (self.dropped, self.unwritable.len());
        self.last_oom = bench::Oom::None;
        let r = self.run_once(phase, b, cfg, note);
        if uncertain_oom(&r, self.last_oom) {
            eprintln!("\nOOM counter {} during a run that gave no measurement: recorded as an uncertain event (not blamed on {})",
                      if self.last_oom == bench::Oom::Killed { "rose" } else { "unreadable" }, if cfg.is_empty() { "the reference".into() } else { format!("{} change(s)", cfg.len()) });
            self.oom_uncertain.push(json!({"t": now(), "phase": phase.name(), "cfg": cfg.iter().map(|(k, v)| json!([k, v])).collect::<Vec<_>>(),
                                           "kill": self.last_oom == bench::Oom::Killed, "error": r.as_ref().err().map(|e| &e.text)}));
        }
        let r = r?;
        // A value the kernel refuses is not a run thrown away: it leaves the session's designs, and
        // a design of many such values must not end the phase for the values that can be written.
        let thrown_away = r.is_none() && self.dropped > dropped && self.unwritable.len() == refused;
        self.tally(phase, r.is_some(), thrown_away)?;
        Ok(r)
    }
    /// The display before a run: the run's weight for it, 1 but for another brightness on battery, where the
    /// whole machine's power is read. A panel that went off or on starts a new segment instead: its runs are
    /// good runs with another zero, which the model gives every segment of its own.
    fn note_display(&mut self, now: &bench::DisplayState, reference: bool) -> f64 {
        let change = self.disp0.as_ref().map_or(bench::DisplayChange::None, |d0| d0.change(now));
        if self.disp0.is_none() { self.disp0 = Some(now.clone()); }
        match change {
            bench::DisplayChange::Power => {
                self.disp0 = Some(now.clone());
                self.segment += 1;
                self.need_ref = !reference;
                eprintln!("\nthe internal display went off or on: the runs from here on are compared with a reference run of their own");
                1.0
            }
            bench::DisplayChange::Brightness if self.c.battery => {
                self.disp_off += 1;
                if self.disp_off <= 2 { eprintln!("\nthe brightness changed during a session on battery: such runs count 20 % - leave the brightness alone while calibrating on battery"); }
                0.2
            }
            _ => 1.0,
        }
    }
    /// The segments of `rows` go into the signature beside them.
    fn keep_segments(&self, cal: &mut Calibration, rows: &[Row]) {
        for r in rows { if let Some(n) = self.seg.get(&r.t) { cal.row_seg.insert((r.sess, r.t), *n); } }
    }
    /// Whether the machine was suspended since the last look, `now` being what `suspended_s` reads. The next run
    /// is then a reference: the die is cold and what the resume started is still running.
    fn slept(&mut self, now: f64) -> bool {
        let s = now - self.asleep;
        self.asleep = now;
        if s < 0.1 { return false; }
        eprintln!("\nthe machine was suspended for {s:.0} s: a run it interrupted is thrown away and the next one is a reference run");
        (self.need_ref, self.last_hot) = (true, None);
        true
    }
    /// Whether the next run should be a reference: the panel went off or on, and the segment that starts
    /// with it has none yet.
    fn segment_wants_reference(&self) -> bool {
        self.need_ref || self.disp0.as_ref().is_some_and(|d0| d0.change(&bench::display_state()) == bench::DisplayChange::Power)
    }
    /// Counts thrown-away runs in a row (`BARREN_MAX`); a measured run starts the count again.
    fn tally(&mut self, phase: Phase, measured: bool, thrown_away: bool) -> Result<(), String> {
        if measured { self.barren = 0; }
        if !thrown_away { return Ok(()); }
        self.barren += 1;
        if self.barren < BARREN_MAX { return Ok(()); }
        self.barren = 0;
        Err(format!("{} phase: {BARREN_MAX} runs in a row gave no measurement (each was thrown away, see above): the phase ends here - what it measured is kept", phase.name()))
    }
    fn run_once(&mut self, phase: Phase, b: Benches, cfg: &Cfg, note: &str) -> Result<Option<Done>, PhaseError> {
        // The last guard of the daily write limit. The design plans within it (`Runner::io_left`) and never gets here.
        let io_est = io_run_bytes(self.c.io_size);
        let day = today();
        let io_today = self.io_written_today();
        if phase == Phase::Io && io_today + io_est > self.c.io_budget {
            return Err(format!("storage suite stopped: {} written today (--io-budget GiB raises the daily limit; it protects the drive's endurance)", io_used(io_today, self.c.io_budget)).into());
        }
        let written0 = if phase == Phase::Io { self.c.disk.as_deref().and_then(bench::disk_written_bytes) } else { None };
        if STOP.load(Ordering::SeqCst) { let _ = self.j.restore(); return Err(PhaseError::interrupted()); }
        // Reserved on disk before the run writes anything: a session that dies mid-run still counts it.
        let io_id = (phase == Phase::Io).then(|| format!("{}-{}-{}", std::process::id(), now(), self.io_runs));
        self.power_check()?;
        // A value the kernel refused earlier in this session is refused again: no point in another try.
        if self.refused(cfg) { return Ok(None); }
        if !self.preflight() { return Ok(None); }
        if phase == Phase::Load { self.need_ballast()?; }
        // No memory pressure behind the storage suite: the ballast would turn it into a swap test.
        if phase != Phase::Load { if let Some(b) = self.ballast.take() { b.stop(); } }
        self.runs += 1;
        let names: Vec<String> = cfg.iter().take(3).map(|(k, v)| format!("{k}={v}")).collect();
        eprint!("\r[{:>3} runs {:>4.1} min] {:<4} {:<64}", self.runs, self.t0.elapsed().as_secs_f64() / 60.0, phase.name(),
                if cfg.is_empty() { format!("reference {note}") } else { format!("{} change(s): {}{}", cfg.len(), names.join(" "), if cfg.len() > 3 { " ..." } else { "" }) });
        let _ = std::io::stderr().flush();
        let mut todo: Vec<(String, String)> = self.base.iter().filter(|(k, _)| !cfg.iter().any(|(c, _)| c == k)).cloned().collect();
        // Context pseudo-knobs (the heat state) are conditions of the run, never written.
        let knobs: Vec<(String, String)> = cfg.iter().filter(|(k, _)| !model::is_ctx(k)).cloned().collect();
        todo.extend(knobs.iter().cloned());
        todo.sort_by_key(|(k, _)| write_rank(k));
        // The run in flight survives a hard hang: centurion-boot-guard turns it into an unsafe set on the
        // next boot. Recorded *before* the writes (a write itself can hang the machine - runtime PM, link
        // power) and only with the run's own changes: the session's starting point (the dirty window's
        // reference label) is not a change, and an unsafe set holding it would never match a decision.
        // Before, it was written after the writes, so a hang during them blamed the previous run.
        centurion_helpers::stability::inflight_set(phase.name(), &knobs);
        reset_probe_state();
        for (k, v) in &todo {
            if let Err(e) = apply(&mut self.j, k, v, self.rate, self.ram) {
                // Remembered for the session: designs and picks leave it out from now on (it used to be
                // tried again and again, and with --all a design made only of refused values never ended).
                if !self.unwritable.contains(&(k.clone(), v.clone())) {
                    eprintln!("\n{k} = {v}: {e} — refused by the kernel: left out of this session");
                    self.unwritable.push((k.clone(), v.clone()));
                }
                // Counted as refused, not also as a run thrown away (the report counted it twice).
                // The session's own starting point (the dirty window's reference) cannot be set: runs go on without it.
                self.base.retain(|(bk, bv)| !(bk == k && bv == v));
                self.restore_settled()?;
                return Ok(None);
            }
        }
        // Sample before thermal conditioning so elapsed cooling contributes to the EWMA.
        let _ = self.budget_meter.sample();
        let temp = self.conditions(phase, is_hot(cfg));
        let (budget, budget_wait_s) = if matches!(phase,Phase::Idle|Phase::Load) && !is_hot(cfg) {
            self.budget_meter.cool(|| STOP.load(Ordering::SeqCst))
        } else { (self.budget_meter.sample(),0.0) };
        let budget_source=self.budget_meter.source();
        self.gate_s += budget_wait_s;
        let temp = if budget_wait_s>=0.25 && matches!(phase,Phase::Idle|Phase::Load) {bench::cpu_temp_c()} else {temp};
        // Stop during an extra wait must not start a new benchmark.
        if STOP.load(Ordering::SeqCst) { self.restore_settled()?;return Err(PhaseError::interrupted()); }
        // The thermal gate is a measurement stabilizer, not a hard safety interlock.
        // Storage is different: never start a new intensive IO run at the drive's
        // warning temperature, even when the bounded cool-down gate timed out.
        if phase == Phase::Io {
            if let Some(d) = self.c.disk.as_deref() {
                match (bench::disk_temp_c(d), bench::disk_temp_warn(d)) {
                    (Some(t), Some(limit)) if t >= limit => {
                        eprintln!("\nstorage run skipped: drive at {t:.0} °C (warning {limit:.0} °C)");
                        self.dropped += 1;
                        self.restore_settled()?;
                        return Ok(None);
                    }
                    (None, _) | (_, None) => {
                        eprintln!("\nstorage run skipped: NVMe temperature or warning limit unavailable");
                        self.dropped += 1;
                        self.restore_settled()?;
                        return Ok(None);
                    }
                    _ => {}
                }
            }
        }
        let disp = bench::display_state();
        let disp_w = self.note_display(&disp, cfg.is_empty());
        let segment = self.segment;
        let skip: Vec<u32> = self.ballast.as_ref().map(|b| b.pid).into_iter().collect();
        let (fg, t1) = (bench::Foreign::snapshot(&skip), Instant::now());
        let sys0 = bench::SysCounters::read();
        let idle0 = bench::forced_idle_cpus().unwrap_or(0);
        if let Some(id) = &io_id {
            self.io_runs += 1;
            self.io.reserve(id, day, io_est);
            if let Some(path) = self.io_path { self.io.save(path).map_err(|e| format!("storage suite stopped: the write budget could not be recorded ({e})"))?; }
        }
        let tele0 = self.runtel.snapshot();
        let tele_t = Instant::now();
        let (r, oom_seen) = match phase { Phase::Idle => (run_idle(b, self.c), bench::Oom::None), Phase::Load => run_load(b, self.c),
                                          Phase::Io => (run_io(b, self.c), bench::Oom::None), Phase::Dev => (run_dev(b, self.c), bench::Oom::None) };
        let mut tele = self.runtel.finish(tele0, tele_t.elapsed().as_secs_f64());
        let measured_at = now();
        let _ = self.budget_meter.sample();
        tele["budget_start"] = json!(budget);
        tele["budget_source"] = json!(budget_source);
        tele["budget_wait_s"] = json!(budget_wait_s);
        tele["t"] = json!(measured_at);
        tele["run"] = json!(self.runs);
        tele["reference"] = json!(cfg.is_empty());
        tele["display"] = disp.to_json();
        tele["segment"] = json!(segment);
        tele["cfg_count"] = json!(cfg.len());
        tele["cfg_preview"] = json!(cfg.iter().take(8).collect::<Vec<_>>());
        if let Ok(s) = &r {
            tele["cpu_single"] = json!(s.get(&Metric::CpuSingle));
            tele["cpu_multi"] = json!(s.get(&Metric::CpuMulti));
        }
        let telemetry_weight = centurion_helpers::runtel::weight(&tele);
        self.run_history[phase.idx()].push(tele);
        // Carried apart from the sample: every way out below (restore, power change, brake, interference,
        // a probe's error) still leaves it for `run` to see.
        self.last_oom = oom_seen;
        let busy = fg.busy_cpus(&skip, t1.elapsed().as_secs_f64());
        let act = sys0.activity(&bench::SysCounters::read(), t1.elapsed().as_secs_f64());
        let forced = idle0.max(bench::forced_idle_cpus().unwrap_or(0));
        // Read before the restore: what the drive reached during the storage suite.
        let disk_hot = match (phase, self.c.disk.as_deref()) {
            (Phase::Io, Some(d)) => bench::disk_temp_c(d).zip(bench::disk_temp_warn(d)).filter(|(t, w)| t >= w),
            _ => None,
        };
        let stop = finish_probe(self, phase, r.as_ref().err(), |rn| {
            if let Some(id) = &io_id {
                let w1 = rn.c.disk.as_deref().and_then(bench::disk_written_bytes);
                let wrote = written_bytes(written0, w1, io_est);
                rn.io.settle(id, wrote);
                rn.io_seen = (rn.io_seen.0 + wrote, rn.io_seen.1 + 1);
                if let Some(path) = rn.io_path {
                    if let Err(e) = rn.io.save(path) { eprintln!("\nwrite budget: {e} (the run's estimate stays charged)"); }
                }
            }
        }, Self::restore_settled)?;
        if let Some(e) = stop { self.dropped += 1; return Err(e.into()); }
        // The power source changed while the run measured: part of it ran in another power context.
        // Thrown away; the next run waits for the source to come back (power_check).
        if let (Some(want), Some(now)) = (self.ac0, centurion_helpers::power::on_ac()) {
            if now != want { self.dropped += 1; return Ok(None); }
        }
        if self.slept(suspended_s()) { self.dropped += 1; return Ok(None); }
        // The brakes stopped the ballast while this loaded run measured: part of it ran without the memory
        // pressure the load phase is about (its knobs would read as having relieved it). Thrown away; the
        // next run builds the ballast again (need_ballast). An OOM kill is kept: that is the knob's doing.
        let oom = oom_seen == bench::Oom::Killed;
        if phase == Phase::Load && !oom && !self.ballast.as_mut().is_some_and(|b| b.alive()) {
            eprintln!("\nthe ballast stopped during the run (memory brake): run thrown away");
            self.dropped += 1;
            // Evidence all the same: the brake fired while these knobs held memory short.
            self.braked.push(cfg.clone());
            return Ok(None);
        }
        // Other programs keeping more than 0.6 CPU busy disturb the figures: such a run counts less.
        // `why`: every factor below 1 by its cause, kept with the row (their product alone cannot be read back).
        let mut why = Causes::default();
        let mut w = why.take("busy", if busy > 0.6 { (0.6 / busy).clamp(0.1, 1.0) } else { 1.0 });
        if w < 1.0 { self.busy += 1; if self.busy <= 3 || self.busy % 10 == 0 { eprintln!("\nother programs kept {busy:.1} CPU(s) busy: run counted at {:.0} % ({} such run(s))", w * 100.0, self.busy); } }
        // Outside activity the process count above does not see: interrupt storms, others' disk and
        // network traffic, a busy GPU. Each kind halves the run's weight.
        {
            let refs = &self.irq_ref[phase.idx()];
            let ref_irq = (refs.len() >= 2).then(|| { let mut v = refs.clone(); calib::median(&mut v) }).flatten();
            let kinds = bench::disturbances(&act, ref_irq, phase != Phase::Io);
            for k in &kinds {
                w *= why.take(k, 0.5);
                let n = self.parasites.entry(k).or_default();
                *n += 1;
                if *n <= 2 || *n % 10 == 0 { eprintln!("\noutside activity during the run ({k}: {:.0} irq/s, others' disk {:.1} MB/s, network {:.1} MB/s, GPU {}): run counted at half ({n} such run(s))",
                    act.irq_per_s, act.disk_mb_s, act.net_mb_s, act.gpu_busy.map_or("-".into(), |g| format!("{g:.0} %"))); }
            }
            if cfg.is_empty() && kinds.is_empty() { self.irq_ref[phase.idx()].push(act.irq_per_s); }
        }
        // The firmware parked CPUs in forced idle (ACPI processor aggregator) during the run: its
        // clock and throughput figures are the platform's power capping, not the knobs'.
        if forced > 0 {
            w *= why.take("forced-idle", 0.1);
            self.forced += 1;
            if self.forced <= 2 || self.forced % 10 == 0 { eprintln!("\nthe firmware forced {forced} CPU(s) idle during the run (ACPI processor aggregator): run discarded ({} such run(s)) - check the power adapter and the firmware power limits", self.forced); }
        }
        // Package/thermal limits can confound the CPU results; keep missing data neutral.
        // A budget that was already spent before the run costs no weight: the model has a term for the budget
        // kept with the row, and under load a full one is the normal state.
        w *= why.take("power-or-thermal-limit", telemetry_weight);
        // The drive reached its warning temperature: it may have throttled mid-suite.
        if let Some((t, lim)) = disk_hot {
            self.disk_hot += 1;
            self.dropped += 1;
            if self.disk_hot <= 2 || self.disk_hot % 10 == 0 { eprintln!("\nthe drive reached {t:.0} °C (warning {lim:.0} °C); invalid measurement discarded ({} such run(s))", self.disk_hot); }
            return Ok(None);
        }
        // The write speed fell by more than half between its first and last parts: the drive's SLC
        // cache ran out mid-write, a state of the drive, not of the knobs.
        if bench::slc_drop_taken() {
            w *= why.take("slc-cache", 0.3);
            self.slc += 1;
            if self.slc <= 2 || self.slc % 10 == 0 { eprintln!("\nthe write speed fell by more than half mid-write (SLC cache exhausted): run counted at 30 % ({} such run(s))", self.slc); }
        }
        w *= why.take("display", disp_w);
        // Runs with severe external interference are not representative samples. The
        // regression already has reference drift correction, but down-weighting a run
        // cannot undo systematic bias from forced idle or competing workloads.
        if why.invalid() {
            self.dropped += 1;
            eprintln!("\ncalibration sample discarded: forced idle or severe external interference (weight {w:.2}: {})", why.line());
            return Ok(None);
        }
        // An OOM counter that could not be read: no measurement can say it ran without a kill.
        if oom_seen == bench::Oom::Unknown { self.dropped += 1; return Ok(None); }
        if !why.0.is_empty() { self.why.insert(measured_at, why.0); }
        if segment > 0 { self.seg.insert(measured_at, segment); }
        match r { Ok(s) => Ok(Some(Done { s, oom, w, t: measured_at, temp, budget })), Err(e) => { eprintln!("\n{e}"); self.dropped += 1; Ok(None) } }
    }
    /// Thermal conditions before a run. Hot: heat soak (every CPU busy; a top-up when the previous run
    /// was hot as well). Cool: wait until the die is back near the phase's cool start or has stopped
    /// cooling; the phase's first cool run sets that start. Returns the die temperature the run starts at.
    fn conditions(&mut self, phase: Phase, hot: bool) -> Option<f64> {
        // The storage suite heats the drive, not the die: a PCIe 4/5 NVMe drive warms by tens of °C over a
        // few runs and throttles near its warning temperature. Its start temperature is what the IO rows
        // carry (it was the CPU's, which says nothing about a drive), and every run waits for the drive to
        // come back near the phase's first start, below its warning temperature.
        if phase == Phase::Io {
            let disk = self.c.disk.clone()?;
            let read = || bench::disk_temp_c(&disk);
            let warn = bench::disk_temp_warn(&disk).unwrap_or(70.0);
            let pi = phase.idx();
            let (t, w) = match self.cool[pi] {
                None => {
                    let r = bench::gate_on(&read, warn - 10.0, Duration::from_secs(20));
                    self.cool[pi] = r.0;
                    r
                }
                Some(base) => bench::gate_on(&read, (base + 5.0).min(warn - 8.0), Duration::from_secs_f64(20.0 * self.c.scale)),
            };
            self.gate_s += w;
            return t;
        }
        if hot {
            let top_up = self.last_hot.is_some_and(|t| t.elapsed() < Duration::from_secs(8));
            let t0 = Instant::now();
            bench::preheat(if top_up { ms(self.c, 4000) } else { Duration::from_secs_f64(self.c.heat_secs) });
            self.soak_s += t0.elapsed().as_secs_f64();
            self.last_hot = Some(Instant::now());
            return bench::cpu_temp_c();
        }
        let pi = phase.idx();
        match self.cool[pi] {
            None => {
                let (t, w) = bench::thermal_gate(f64::NEG_INFINITY, Duration::from_secs(20));
                self.gate_s += w;
                self.cool[pi] = t;
                t
            }
            Some(base) => {
                let just_hot = calibrate_flag("CENTURION_HEAT_BLOCK_AB") && self.last_hot.is_some_and(|t| t.elapsed() < Duration::from_secs(30));
                let (margin, max) = cool_gate(phase, just_hot);
                let (t, w) = bench::thermal_gate(base + margin, Duration::from_secs_f64(max * self.c.scale));
                self.gate_s += w;
                t
            }
        }
    }
}

/// Whether a run's OOM observation is one no measured run carries: a kill (or an unreadable
/// counter) in a run that was thrown away or ended in an error. Only a measured run with a kill goes
/// to the halving search (`oom_cull`), which attributes it by experiment.
fn uncertain_oom(r: &Result<Option<Done>, PhaseError>, seen: bench::Oom) -> bool {
    seen != bench::Oom::None && !matches!(r, Ok(Some(Done { oom: true, .. })))
}

/// A run that caused an OOM kill: halve its changes until the smallest set that still does is found.
/// `run` measures one half. Every half run is an attempt (`tries`: the design's cost per run counts it);
/// a half that ran without an OOM kill is an ordinary measured run and is handed back in `kept` (it
/// used to be thrown away, its time still charged to the session).
#[allow(clippy::too_many_arguments)]
fn oom_cull(cal: &mut Calibration, run: &mut dyn FnMut(&Cfg) -> Result<Option<Done>, PhaseError>, phase: Phase, cfg: &Cfg, left: &mut usize,
            refs: &BTreeMap<String, String>, kernel: &str, kept: &mut Vec<(Cfg, Done)>, tries: &mut usize) -> Result<(), PhaseError> {
    if cfg.len() == 1 {
        let (k, v) = &cfg[0];
        cal.add(k, refs.get(k).map_or("", String::as_str), v, phase, None, ( true, now(), kernel));
        cal.add_unsafe_set(cfg.clone());
        eprintln!("\n{k} = {v} caused an OOM kill: never picked");
        return Ok(());
    }
    let mid = cfg.len() / 2;
    let mut found = false;
    for half in [cfg[..mid].to_vec(), cfg[mid..].to_vec()] {
        if *left == 0 { break; }
        *left -= 1;
        *tries += 1;
        match run(&half)? {
            Some(Done { oom: true, .. }) => { found = true; oom_cull(cal, run, phase, &half, left, refs, kernel, kept, tries)?; }
            Some(d) => kept.push((half, d)),
            None => {}
        }
    }
    if !found { cal.add_unsafe_set(cfg.clone()); eprintln!("\n{} changes together caused an OOM kill: that combination is never picked", cfg.len()); }
    Ok(())
}

struct Analysis { risk: f64, doubt_pairs: usize, optima: Vec<(Goal, Cfg, f64, f64)>, picks: Vec<Cfg>, r2: f64, cover: f64, local: LocalScreen }

/// A goal's objective weights in one phase: the IO phase's objectives count with the storage
/// weight, exactly as autotune weighs them, so the margin means the same in both.
fn goal_wts(g: Goal, phase: Phase) -> [f64; 4] {
    phase_weights(Weights::for_goal(g), phase)
}

fn phase_weights(w: Weights, phase: Phase) -> [f64; 4] {
    if phase == Phase::Dev { return calib::dev_weights([w.latency, w.throughput, w.power, w.footprint], w.storage); }
    let k = if phase == Phase::Io { w.storage } else { 1.0 };
    [w.latency * k, w.throughput * k, w.power * k, w.footprint * k]
}

/// Every goal's utility over one phase's per-objective fits (no refit per goal).
fn goal_models(space: &Arc<model::Space>, fits: &[Option<Arc<model::Fit>>; 4], phase: Phase) -> Vec<(Goal, Model)> {
    Goal::ALL.iter().filter_map(|&g| Model::new(space.clone(), fits.clone(), goal_wts(g, phase)).map(|m| (g, m))).collect()
}

/// One phase's model on its own, read in the context `cx` (`Calibration::ctx_cfg`).
fn phase_joint(phase: Phase, m: Model, cx: Cfg) -> Joint {
    let mut j = Joint { idle: None, load: None, io: None, dev: None, share: 0.5, ctxs: if cx.is_empty() { Vec::new() } else { vec![(1.0, cx)] } };
    match phase { Phase::Idle => j.idle = Some(m), Phase::Load => j.load = Some(m), Phase::Io => j.io = Some(m), Phase::Dev => j.dev = Some(m) }
    j
}

/// How one candidate run is chosen: its expected cost in seconds (`cost`), and whether the design varies
/// heat (`heat`: every candidate also enters heat-soaked, and the choice decides which state is run).
/// `at`: the margin and modesty a change has to pay for (`SEARCH_AT`; the simulations compare others).
struct Choice<'a> { cost: &'a dyn Fn(&Cfg) -> f64, heat: bool, local_sensitivity: bool, at: (f64, f64),
                   /// The user's own weights: runs are also chosen for the decision they lead to.
                   own: Option<Weights>,
                   /// How a batch is chosen (`BATCH_BY`; the simulations compare others).
                   by: Pick }
/// One batch: what a run is worth, and whether what the batch already teaches is counted exactly
/// (`model::plan_batch`) or by halving the score of runs that share a change.
#[derive(Clone, Copy, Debug, PartialEq)]
struct Pick { worth: model::Worth, exact: bool }
const BATCH_BY: Pick = Pick { worth: model::Worth::Calls, exact: false };
/// The search weighs a change harder than the joint pass that decides (autotune's JOINT_MARGIN and
/// JOINT_MODESTY; 0.02 and 0.05 when this was simulated). Aligning the two was simulated at equal budgets (`search_thresholds`,
/// A-2) and not adopted: three changes out of pure noise on one machine where this search made none, and
/// less true gain wherever the effects were small, though more on some machines with large ones. The local
/// screening (`local_sensitivity_negligible`) uses the same margin.
const SEARCH_AT: (f64, f64) = (0.03, 0.10);

#[derive(Default)]
struct LocalScreen { checks: usize, screened: usize }

/// Only one real key may differ (including a return to reference); heat
/// and all other context dimensions must match exactly.
fn local_neighbours(a: &Cfg, b: &Cfg) -> bool {
    let same_ctx = |a: &Cfg, b: &Cfg| a.iter().filter(|(k, _)| model::is_ctx(k)).all(|kv| b.contains(kv));
    if !same_ctx(a, b) || !same_ctx(b, a) { return false; }
    let changed = a.iter().filter(|(k, v)| !model::is_ctx(k) && !b.iter().any(|(bk, bv)| bk == k && bv == v)).count();
    let added = b.iter().filter(|(k, _)| !model::is_ctx(k) && !a.iter().any(|(ak, _)| ak == k)).count();
    changed + added == 1
}

/// Keep the original acquisition order and diversity penalty. Optional
/// screening may skip at most two random candidates, each with a previously
/// picked local neighbour in this batch and enough remaining positive picks
/// to fill the requested batch. No persistent exclusions or new measurements.
fn select_acquisitions(pool: &[Cfg], mut score: Vec<f64>, protected: &BTreeSet<Cfg>, want: usize, enabled: bool,
                       mut negligible: impl FnMut(&Cfg, &Cfg) -> bool) -> (Vec<Cfg>, LocalScreen) {
    let mut picks: Vec<Cfg> = Vec::new();
    let mut stats = LocalScreen::default();
    while picks.len() < want {
        let Some((bi, &bv)) = score.iter().enumerate().max_by(|a, b| a.1.total_cmp(b.1)) else { break };
        if bv <= 0.0 { break; }
        let c = &pool[bi];
        if enabled && bv.is_finite() && stats.screened < 2 && stats.checks < 24 && !protected.contains(c)
            && score.iter().filter(|s| s.is_finite() && **s > 0.0).count() > want - picks.len() {
            if let Some(neighbour) = picks.iter().find(|p| local_neighbours(c, p)) {
                stats.checks += 1;
                if negligible(c, neighbour) {
                    score[bi] = -1.0;
                    stats.screened += 1;
                    continue;
                }
            }
        }
        for (i, p) in pool.iter().enumerate() { let sh = p.iter().filter(|kv| c.contains(kv)).count(); if sh > 0 { score[i] *= 0.5f64.powi(sh as i32); } }
        score[bi] = -1.0;
        picks.push(c.clone());
    }
    (picks, stats)
}

/// Per goal: the best combination, how much doubt is left in its decisions (and, with
/// `pair_k`, in the interactions among the knobs that matter), and which experiments would
/// remove the most of it per second of run time: the expected drop in the chance of a wrong call
/// (`Problem::acquisition`) over the run's expected duration (a heat-soaked run pays its soak).
/// `crowd`: largest random experiment in the candidate pool.
#[allow(clippy::too_many_arguments)]
fn analyse(models: Vec<(Goal, Model)>, phase: Phase, factors: &[Factor], bad: &[Cfg], want: usize, pair_k: usize, crowd: usize, rng: &mut Rng, base: &Cfg,
           ch: &Choice) -> Option<Analysis> {
    let (r2, cover) = (models.first()?.1.r2(), models.first()?.1.cover90());
    let (margin, modesty) = ch.at;
    let heat_cfg: Cfg = base.iter().cloned().chain(std::iter::once(("ctx.heat".to_owned(), "hot".to_owned()))).collect();
    let single = |m: Model, ctxs: Vec<(f64, Cfg)>| {
        let (mut idle, mut load, mut io, mut dev) = (None, None, None, None);
        match phase { Phase::Idle => idle = Some(m), Phase::Load => load = Some(m), Phase::Io => io = Some(m), Phase::Dev => dev = Some(m) }
        Joint { idle, load, io, dev, share: 0.5, ctxs }
    };
    // Decisions are judged in the session's context, as a mixture of cool and heat-soaked running by
    // the goal's heat share once the log holds hot runs; the optima are reported (and confirmed) cool.
    let reported = models.len();
    let own = ch.own.filter(|_| want > 0).and_then(|w| {
        let (g, m) = models.first()?;
        Some((*g, Model::new(m.space.clone(), m.fits.clone(), phase_weights(w, phase))?, w.heat))
    });
    let joints: Vec<(Goal, Joint, Joint)> = models.into_iter().map(|(g, m)| (g, m, Weights::for_goal(g).heat)).chain(own).map(|(g, m, heat)| {
        let h = if m.space.has("ctx.heat") { heat } else { 0.0 };
        let cool: Vec<(f64, Cfg)> = if base.is_empty() { Vec::new() } else { vec![(1.0, base.clone())] };
        let mix = if h > 0.0 { vec![(1.0 - h, base.clone()), (h, heat_cfg.clone())] } else { cool.clone() };
        (g, single(m.clone(), mix), single(m, cool))
    }).collect();
    let keys: Vec<String> = factors.iter().filter(|f| !model::is_ctx(&f.key)).map(|f| f.key.clone()).collect();
    // Every value of every knob refused by the kernel this session: nothing left to decide or to try.
    if keys.is_empty() { return None; }
    let cands: Vec<Vec<(String, f64)>> = factors.iter().filter(|f| !model::is_ctx(&f.key)).map(|f| {
        let mut v = vec![(f.reference.clone(), 0.0)];
        for x in &f.values { v.push((x.clone(), model::modest_cost_at(modesty, &f.reference, x))); }
        v
    }).collect();
    let probs: Vec<Problem> = joints.iter().map(|(_, j, _)| {
        let mut p = Problem::new(j, keys.clone(), cands.clone(), Vec::new(), model::RISK_Z, margin, bad.to_vec());
        p.crowd = crowd;
        p.obs_ctx = base.clone();
        p
    }).collect();
    let (mut risk, mut doubt_pairs, mut optima, mut targets, mut pool) = (0.0, 0, Vec::new(), Vec::new(), Vec::<Cfg>::new());
    let screen = want > 0 && ch.local_sensitivity && matches!(phase, Phase::Idle | Phase::Load);
    let mut protected = BTreeSet::new();
    for (i, ((g, _, cool), p)) in joints.iter().zip(&probs).enumerate() {
        let mut sel = p.optimize(&vec![0; keys.len()], rng, 6);
        p.prune(&mut sel, model::RISK_Z, margin);
        let mut t = p.targets(&sel, margin);
        risk += t.iter().map(|t| t.pwrong).sum::<f64>();
        let pt = p.pair_targets(&sel, margin, pair_k);
        risk += 0.5 * pt.iter().map(|t| t.pwrong).sum::<f64>();
        doubt_pairs += pt.iter().filter(|t| t.pwrong > 0.2).count();
        t.extend(pt);
        if screen { pool.extend(p.pool_protected(&sel, &t, 40, rng, &mut protected)); }
        else { pool.extend(p.pool(&sel, &t, 40, rng)); }
        targets.push(t);
        if i >= reported { continue; } // the user's own weights ask for runs; the optima stay the goals'
        let cfg = p.cfg(&sel);
        let (mu, var) = cool.eval(&cfg);
        optima.push((*g, cfg, mu, var.sqrt()));
    }
    // Keep the optimizer's seeded pool draws above identical across callers. Reports,
    // dose refinement and confirmation need the optima but never consume acquisition scores.
    if want == 0 { return Some(Analysis { risk, doubt_pairs, optima, picks: Vec::new(), r2, cover, local: LocalScreen::default() }); }
    pool.retain(|c| !c.is_empty());
    // Heat as a design factor: every candidate is also offered heat-soaked; the value per second
    // decides the state (it used to be a coin flip, 30 % of the picks heated).
    if ch.heat {
        let hot: Vec<Cfg> = pool.iter().filter(|c| !is_hot(c)).map(|c| {
            let mut h = c.clone(); h.push(("ctx.heat".into(), "hot".into()));
            if screen && protected.contains(c) { protected.insert(h.clone()); }
            h
        }).collect();
        pool.extend(hot);
    }
    pool.sort(); pool.dedup();
    if ch.by.exact && !screen {
        let cost: Vec<f64> = pool.iter().map(|c| (ch.cost)(c)).collect();
        let open: Vec<(&Problem, &[model::Target])> = probs.iter().zip(&targets).map(|(p, t)| (p, t.as_slice())).collect();
        let picks = model::plan_batch(&open, &pool, &cost, want, ch.by.worth).into_iter().map(|i| pool[i].clone()).collect();
        return Some(Analysis { risk, doubt_pairs, optima, picks, r2, cover, local: LocalScreen::default() });
    }
    let mut score = vec![0.0; pool.len()];
    for (p, t) in probs.iter().zip(&targets) { for (i, a) in p.acquisition(t, &pool, ch.by.worth).into_iter().enumerate() { score[i] += a; } }
    for (s, c) in score.iter_mut().zip(&pool) { *s /= (ch.cost)(c).max(0.1); }
    let (picks, local) = select_acquisitions(&pool, score, &protected, want, screen, |a, b| {
        let Some(m) = joints.first().and_then(|(_, j, _)| j.model(phase.idx())) else { return false };
        // A run observes the actual context/heat state, not the goal mixture.
        let with_context = |c: &Cfg| {
            let mut out = c.clone();
            for kv in base { if !out.iter().any(|(k, _)| k == &kv.0) { out.push(kv.clone()); } }
            out
        };
        m.local_sensitivity_negligible(&with_context(a), &with_context(b), margin)
    });
    Some(Analysis { risk, doubt_pairs, optima, picks, r2, cover, local })
}

/// Two fifths of a sequential batch go to the knobs and values measured least so far. Doubt alone
/// never returns to an effect that no goal's decision hangs on, and too few runs leave a strong
/// one below what the "seen" test can resolve. The best doubt-driven picks keep the rest.
fn with_coverage(picks: Vec<Cfg>, batch: usize, factors: &[Factor], mix: &Mix, seen: Vec<Cfg>, rng: &mut Rng) -> Vec<Cfg> {
    cover_with(picks, batch, batch * 2 / 5, factors, mix, seen, rng)
}
fn cover_with(mut picks: Vec<Cfg>, batch: usize, cover: usize, factors: &[Factor], mix: &Mix, mut seen: Vec<Cfg>, rng: &mut Rng) -> Vec<Cfg> {
    picks.truncate(batch - cover);
    seen.extend(picks.iter().cloned());
    picks.extend(model::design(factors, cover, rng, mix, &seen));
    picks
}

/// Hot runs of a batch go last, so the cool ones are not measured right after a heat soak.
fn cool_first(v: Vec<Cfg>) -> Vec<Cfg> {
    let (mut cool, hot): (Vec<Cfg>, Vec<Cfg>) = v.into_iter().partition(|c| !is_hot(c));
    cool.extend(hot);
    cool
}

/// Preflight verdict. The threshold is in CPU cores, not percent. Disk traffic is always checked:
/// `run` skips the disk check in the storage phase only because its own suite writes then; no suite
/// runs during preflight, so disk traffic here is foreign (or the last run's writeback) - exactly
/// what disturbs the next storage run.
fn preflight_quiet(others: f64, act: &bench::Activity) -> bool {
    others <= 0.6 && bench::disturbances(act, None, true).is_empty()
}

/// Cool-start gate for a non-IO run: (margin above the phase's cool start in °C, longest wait in s).
/// With the alternating heat blocks a cool run often follows a heat soak directly; the established
/// 8 s cap then ended the gate while the die was still cooling fast, and the run was recorded as
/// "cool" from a warm die. Such a run may wait up to 30 s (the gate still stops once cooling stalls).
fn cool_gate(phase: Phase, just_hot: bool) -> (f64, f64) {
    let (margin, max): (f64, f64) = if phase == Phase::Dev { (2.0, 15.0) } else { (4.0, 8.0) };
    (margin, if just_hot { max.max(30.0) } else { max })
}

fn calibrate_flag(name: &str) -> bool {
    matches!(std::env::var(name).as_deref(), Ok("1" | "true" | "yes"))
}

/// The same alternation state spans both design stages. Only mixed blocks
/// consume an orientation; a cool-only or hot-only block cannot balance order.
fn thermal_block(v: Vec<Cfg>, alternate: bool, hot_first: &mut bool) -> Vec<Cfg> {
    if !alternate { return cool_first(v); }
    let (mut cool, mut hot): (Vec<Cfg>, Vec<Cfg>) = v.into_iter().partition(|c| !is_hot(c));
    if !cool.is_empty() && !hot.is_empty() {
        let reverse = *hot_first;
        *hot_first = !*hot_first;
        if reverse { hot.extend(cool); return hot; }
    }
    cool.extend(hot);
    cool
}

/// Descriptive balance of observed mixed segments bracketed by references.
/// An unfinished trailing segment is not counted. This is not a causal heat
/// contrast: candidates may differ, and refused/dropped probes may be absent.
fn thermal_order_summary(runs: &[Run]) -> Option<Value> {
    let (mut start, mut hot_first, mut cool_first, mut position_delta) = (None, 0usize, 0usize, 0.0);
    let (mut timed, mut time_delta, mut sensed, mut temp_delta) = (0usize, 0.0, 0usize, 0.0);
    for (end, _) in runs.iter().enumerate().filter(|(_, r)| r.cfg.is_empty()) {
        if let Some(from) = start {
            let block = &runs[from + 1..end];
            let mut sides = [(0usize, 0usize); 2];
            for (pos, run) in block.iter().enumerate() {
                let side = &mut sides[usize::from(is_hot(&run.cfg))];
                side.0 += 1; side.1 += pos;
            }
            if sides.iter().all(|(n, _)| *n > 0) {
                if is_hot(&block[0].cfg) { hot_first += 1; } else { cool_first += 1; }
                let mean_pos = |(n, sum): (usize, usize)| sum as f64 / n as f64;
                position_delta += mean_pos(sides[1]) - mean_pos(sides[0]);
                // Run::t is the measured wall-clock end time; a clock jump or missing
                // timestamp must not become a zero duration. Temperature is the start reading.
                if block[0].t > 0 && block.windows(2).all(|w| w[0].t <= w[1].t) {
                    let mean_time = |hot: bool| block.iter().filter(|r| is_hot(&r.cfg) == hot)
                        .map(|r| (r.t - block[0].t) as f64).sum::<f64>() / sides[usize::from(hot)].0 as f64;
                    time_delta += mean_time(true) - mean_time(false); timed += 1;
                }
                if block.iter().all(|r| r.temp.is_some_and(f64::is_finite)) {
                    let mean_temp = |hot: bool| block.iter().filter(|r| is_hot(&r.cfg) == hot)
                        .filter_map(|r| r.temp).sum::<f64>() / sides[usize::from(hot)].0 as f64;
                    temp_delta += mean_temp(true) - mean_temp(false); sensed += 1;
                }
            }
        }
        start = Some(end);
    }
    let mixed = hot_first + cool_first;
    (mixed > 0).then(|| json!({"observed_mixed_segments": mixed, "hot_first": hot_first, "cool_first": cool_first,
                              "mean_hot_minus_cool_position": round3(position_delta / mixed as f64),
                              "timed_segments": timed, "mean_hot_minus_cool_end_s": (timed > 0).then(|| round3(time_delta / timed as f64)),
                              "temperature_segments": sensed, "mean_hot_minus_cool_start_c": (sensed > 0).then(|| round3(temp_delta / sensed as f64))}))
}

/// Previous sessions' measured cost; bounded to prevent one interrupted session
/// or a thermal spike from distorting acquisition and time allocation.
fn run_cost_hint(cal: &Calibration, phase: Phase, cx: &str, fallback: f64) -> f64 {
    let bv = calib::bench_version(phase);
    let observed = cal.quality.iter().rev().find(|q| q["phase"] == phase.name() && q["cx"] == cx && q["runs"].as_u64().unwrap_or(0) >= 4
        && cal.record_bench_version(q) == Some(bv))
        .and_then(|q| q["run_secs"].as_f64()).filter(|t| t.is_finite() && *t > 0.0);
    observed.map_or(fallback, |t| 0.5 * fallback + 0.5 * t.clamp(fallback * 0.5, fallback * 2.0))
}

/// Repeated calibrations need fewer initial space-filling runs only if prior
/// measurements cover most factor/value doses. A new machine keeps Depth.init.
/// `prior`: the earlier runs and what each counts (`Calibration::row_say`); a dose is covered from one
/// full run's worth on.
fn initial_design_count(total: usize, fraction: f64, factors: &[Factor], prior: &[(Cfg, f64)]) -> usize {
    let base = ((total as f64 * fraction) as usize).clamp(8.min(total), total);
    if factors.is_empty() || prior.iter().map(|p| p.1).sum::<f64>() < (factors.len() * 3) as f64 { return base; }
    let mut doses: std::collections::HashMap<(&str, &str), f64> = std::collections::HashMap::new();
    for (cfg, say) in prior { for (k, v) in cfg { *doses.entry((k, v)).or_default() += say; } }
    let wanted = factors.iter().map(|f| f.values.len()).sum::<usize>();
    if wanted == 0 { return base; }
    let seen = factors.iter().flat_map(|f| f.values.iter().map(move |v| (f.key.as_str(), v.as_str()))).filter(|kv| doses.get(kv).is_some_and(|n| *n >= 0.95)).count();
    let fraction_seen = seen as f64 / wanted as f64;
    let target = if fraction_seen >= 0.85 { 0.25 } else if fraction_seen >= 0.60 { 0.35 } else { fraction };
    let floor = factors.len().min(total).max(8);
    base.min(((total as f64 * target) as usize).max(floor).min(total))
}

/// Seconds this machine has been suspended since its start: the boot clock runs on in a sleep, the monotonic one
/// stands still. The smallest of three readings, since the two clocks are not read in one step.
fn suspended_s() -> f64 {
    let read = |id| {
        let mut t = libc::timespec { tv_sec: 0, tv_nsec: 0 };
        unsafe { libc::clock_gettime(id, &mut t) };
        t.tv_sec as f64 + t.tv_nsec as f64 / 1e9
    };
    (0..3).map(|_| { let awake = read(libc::CLOCK_MONOTONIC); read(libc::CLOCK_BOOTTIME) - awake }).fold(f64::INFINITY, f64::min)
}

/// Keeps the machine from suspending by itself for as long as it lives: logind's (or elogind's) own tool holds the
/// lock while the program under it runs, a `cat` on a pipe that only this process holds open. However the
/// calibration ends, SIGKILL included, the pipe closes and the lock goes with it.
struct Awake(std::process::Child);

impl Awake {
    /// On battery the screen stays on as well: the whole machine's power is read there. On AC it may go off, which
    /// costs one reference run and saves energy. The lid is left to the user's settings.
    fn hold(battery: bool) -> Option<Awake> {
        let a = Self::hold_with(&[&["systemd-inhibit"], &["elogind-inhibit"]], if battery { "sleep:idle" } else { "sleep" });
        if a.is_none() { eprintln!("note: automatic sleep could not be blocked (no systemd-inhibit or elogind-inhibit, or it was refused): a run that a sleep interrupts is measured again later"); }
        a
    }
    fn hold_with(tools: &[&[&str]], what: &str) -> Option<Awake> {
        use std::io::{Read, Write};
        use std::os::unix::process::CommandExt;
        use std::process::Stdio;
        tools.iter().find_map(|tool| {
            // A process group of its own: Ctrl-C must not end the lock before everything is put back.
            let mut child = std::process::Command::new(tool[0]).args(&tool[1..])
                .args([&format!("--what={what}"), "--who=Centurion", "--why=Calibration is running", "--mode=block", "cat"])
                .env_clear().env("PATH", "/usr/sbin:/usr/bin:/sbin:/bin").env("LC_ALL", "C").process_group(0)
                .stdin(Stdio::piped()).stdout(Stdio::piped()).stderr(Stdio::null()).spawn().ok()?;
            // The tool starts `cat` only once it has the lock: an echo proves it.
            let held = child.stdin.as_mut().is_some_and(|i| i.write_all(b"\n").is_ok()) && child.stdout.as_mut().is_some_and(|o| o.read_exact(&mut [0]).is_ok());
            let a = Awake(child);
            held.then_some(a)
        })
    }
}

impl Drop for Awake {
    fn drop(&mut self) {
        drop(self.0.stdin.take());
        let _ = self.0.wait();
    }
}

/// Saves the signature. A failure stops the session (STOP: the runs end and everything is put back)
/// and is returned, so no session reports results it could not store.
fn save(cal: &Calibration) -> Result<(), String> {
    // A test never writes this machine's signature.
    let r = save_with(cal, |cal| if cfg!(test) { Ok(()) } else { cal.save() });
    if r.is_err() { STOP.store(true, Ordering::SeqCst); }
    r
}

fn save_with(cal: &Calibration, write: impl FnOnce(&Calibration) -> Result<(), String>) -> Result<(), String> {
    if let Err(e) = write(cal) { eprintln!("\nsignature not saved: {e}"); return Err(format!("signature not saved: {e}")); }
    // The fits the retunes just made, for the next autotune (it then skips fitting).
    if !cfg!(test) { cal.keep_system_fits(); }
    Ok(())
}

/// Benchmarks of a phase's runs: idle/load measure CPU, memory and (idle) power on every run,
/// whatever the knobs, so every goal is decided from the same data; the IO phase runs the
/// storage suite alone.
fn union_benches(phase: Phase, its: &[&Item]) -> Benches {
    if phase == Phase::Io { return Benches { io: true, files: its.iter().any(|i| i.benches.files), ..Default::default() }; }
    let mut b = Benches { cpu_mem: true, cpu: true, ..Default::default() };
    for i in its { b.io |= i.benches.io; b.idle |= i.benches.idle; b.rcu |= i.benches.rcu; b.collapse |= i.benches.collapse; b.gpu |= i.benches.gpu; }
    b
}

/// A numeric value on a knob's own grid: kHz caps in 100 MHz steps, big counts in thousands,
/// the dirty window in hundredths; None = not a numeric knob.
fn round_dose(key: &str, x: f64) -> Option<String> {
    if key == "vm.dirty" { return Some(format!("{:.2}", x).trim_end_matches('0').trim_end_matches('.').to_owned()); }
    let t = tune::find(key)?;
    let tune::Kind::Int { min, max } = &t.kind else { return None };
    let step = if key == tune::MGLRU_MIN_TTL { tune::mglru_ttl_step_ms() as f64 }
        else if x >= 1e6 { 100_000.0 } else if x >= 1e4 { 1000.0 } else if x >= 200.0 { 10.0 } else { 1.0 };
    Some((((x / step).round() * step) as i64).clamp(*min, *max).to_string())
}

/// Dose refinement: for the numeric knobs of the predicted optima, the midpoints (geometric
/// where both ends are positive) between the chosen dose and its measured neighbours become
/// new levels, each tried inside that optimum. At most `max` experiments; `factors` grow.
fn ladder(factors: &mut [Factor], optima: &[(Goal, Cfg, f64, f64)], bad: &[Cfg], max: usize) -> Vec<Cfg> {
    let mut out: Vec<Cfg> = Vec::new();
    for (_, cfg, _, _) in optima {
        for (k, v) in cfg {
            if out.len() >= max { return out; }
            let Some(f) = factors.iter_mut().find(|f| f.key == *k) else { continue };
            if calib::stepped(k) { continue; }
            let Ok(x) = v.parse::<f64>() else { continue };
            let mut lv: Vec<f64> = std::iter::once(&f.reference).chain(&f.values).filter_map(|s| s.parse().ok()).collect();
            if lv.len() < 2 { continue; }
            lv.sort_by(|a, b| a.total_cmp(b)); lv.dedup();
            let Some(i) = lv.iter().position(|l| (l - x).abs() < 1e-9) else { continue };
            for n in [i.checked_sub(1), Some(i + 1)].into_iter().flatten().filter(|&n| n < lv.len()) {
                let (a, b) = (lv[n].min(x), lv[n].max(x));
                // 0 (and -1) switch a feature off: a mode, not the end of a dose ladder (model::with_mids,
                // calib::curve and autotune's trust region treat it so). A "midpoint" between off and a
                // setting is just another setting the design never asked for (or one the kernel refuses:
                // percpu_pagelist_high_fraction 4).
                if a <= 0.0 { continue; }
                let m = (a * b).sqrt();
                let Some(mv) = round_dose(k, m) else { continue };
                let Ok(mx) = mv.parse::<f64>() else { continue };
                if !(a < mx && mx < b) { continue; }
                if lv.iter().any(|l| (l - mx).abs() < 1e-9) || f.values.contains(&mv) || mv == f.reference { continue; }
                let c: Cfg = cfg.iter().map(|(kk, vv)| (kk.clone(), if kk == k { mv.clone() } else { vv.clone() })).collect();
                if bad.iter().any(|u| u.iter().all(|kv| c.contains(kv))) || out.contains(&c) { continue; }
                f.values.push(mv);
                out.push(c);
                if out.len() >= max { return out; }
            }
        }
    }
    out
}

/// Interactions the model is sure about, pairs and (when modelled) triples.
fn report_interactions(m: &Model, k: usize, indent: &str) {
    let orders: Vec<usize> = if m.space.order >= 3 { vec![2, 3] } else { vec![2] };
    for ord in orders {
        for i in m.interactions(ord, k).into_iter().filter(|i| i.mean.abs() > 1.5 * i.sd) {
            let po: Vec<String> = ["lat", "thr", "pwr", "mem"].iter().zip(i.per_obj).filter_map(|(n, x)| x.filter(|x| x.abs() >= 0.002).map(|x| format!("{n} {:+.1}%", x * 100.0))).collect();
            println!("{indent}{} {:<64} {:+.3} ± {:.3} {:<8} {}", if ord == 2 { "pair  " } else { "triple" }, i.label(), i.mean, i.sd, i.kind(), po.join(" "));
        }
    }
}

struct Design<'a> { phase: Phase, bs: Benches, fast_scan: bool, sess: u64, n_total: usize, kernel: &'a str, refs: &'a BTreeMap<String, String>, runs: Vec<Run>, oom_left: usize,
                    t0: Instant, secs: f64, spent: f64, meta: Meta, strategy: &'static str,
                    /// Runs attempted (measured, OOM-bisected, refused or thrown away): what `spent` was spent on.
                    tries: usize,
                    /// The early baseline check (A4) ran: once, right after the second reference run.
                    checked: bool,
                    /// `Runner::soak_s` when the design started: its own heat soaks are the difference.
                    soak0: f64,
                    /// The Runner's session-long counters when the design started: its quality record counts the difference.
                    q0: QualityBase,
                    /// The seed of the design's random stream (`design_seed`), kept in its quality record.
                    seed: u64,
                    /// What the runs cost, for the phase's deadline (`Design::may_start`).
                    clock: Clock, retune: Retune, dependency: DependencyChecks, local: LocalScreen,
                    /// Runs written to the signature by the last commit.
                    saved: std::cell::Cell<usize> }

/// Opt-in diagnostic classification, not a new model feature or Verify/Apply path.
const DEPENDENCY_LIMIT: usize = 3;

#[derive(Default)]
struct DependencyChecks { enabled: bool, used: Vec<Cfg>, records: Vec<Value>, stale: bool }

struct DependencyCandidate { cfg: Cfg, before: usize, probe: usize, after: usize, effects: BTreeMap<Metric, f64> }

fn dependency_clean(r: &Run) -> bool { r.full && r.w.is_finite() && r.w >= 0.999 && !is_hot(&r.cfg) }

fn dependency_log(r: &Run, m: Metric) -> Option<f64> {
    let v = *r.s.get(&m)? + m.eps();
    (v.is_finite() && v > 0.0).then(|| v.ln())
}

// A conservative diagnostic threshold, not a confidence interval. Prior scatter
// and the metric's own noise floor both constrain a reported change.
fn dependency_threshold(m: Metric, meta: &Meta) -> f64 {
    let sd = meta.sd[Phase::Idle.idx()].get(&m).copied().filter(|x| x.is_finite() && *x >= 0.0).unwrap_or(0.0);
    3.0 * m.noise_floor().max(sd)
}

fn dependency_drift(before: &Run, after: &Run, meta: &Meta) -> BTreeMap<&'static str, f64> {
    let mut drift = BTreeMap::new();
    for m in Metric::ALL.into_iter().filter(|m| calib::power_metric_ok(*m, meta.src)) {
        if let (Some(a), Some(b)) = (dependency_log(before, m), dependency_log(after, m)) {
            if (b - a).abs() > dependency_threshold(m, meta) { drift.insert(m.name(), round3(b - a)); }
        }
    }
    drift
}

fn dependency_effects(before: &Run, probe: &Run, after: &Run, meta: &Meta) -> BTreeMap<Metric, f64> {
    if !before.cfg.is_empty() || !after.cfg.is_empty() || probe.cfg.len() != 1
        || model::is_ctx(&probe.cfg[0].0) || ![before, probe, after].into_iter().all(dependency_clean) { return BTreeMap::new(); }
    Metric::ALL.into_iter().filter(|m| calib::power_metric_ok(*m, meta.src)).filter_map(|m| {
        let (a, v, b) = (dependency_log(before, m)?, dependency_log(probe, m)?, dependency_log(after, m)?);
        Some((m, v - (a + b) * 0.5))
    }).collect()
}

/// Revisit an already measured, currently writable cool singleton with a strong
/// metric contrast. Multiple changed metrics take priority over a single one.
fn dependency_candidate(runs: &[Run], meta: &Meta, allowed: impl Fn(&Cfg) -> bool) -> Option<DependencyCandidate> {
    let refs: Vec<_> = runs.iter().enumerate().filter(|(_, r)| r.cfg.is_empty()).map(|(i, _)| i).collect();
    let mut best: Option<DependencyCandidate> = None;
    let mut score = (0, 0.0);
    for pair in refs.windows(2) {
        let (before, after) = (pair[0], pair[1]);
        if !dependency_clean(&runs[before]) || !dependency_clean(&runs[after])
            || !dependency_drift(&runs[before], &runs[after], meta).is_empty() { continue; }
        for probe in before + 1..after {
            let r = &runs[probe];
            if r.cfg.len() != 1 || model::is_ctx(&r.cfg[0].0) || !dependency_clean(r) || !allowed(&r.cfg) { continue; }
            let mut effects = dependency_effects(&runs[before], r, &runs[after], meta);
            effects.retain(|m, v| v.abs() > dependency_threshold(*m, meta));
            let strength = effects.values().map(|v| v.abs()).fold(0.0_f64, f64::max);
            if !effects.is_empty() && (effects.len(), strength) > score {
                score = (effects.len(), strength);
                best = Some(DependencyCandidate { cfg: r.cfg.clone(), before, probe, after, effects });
            }
        }
    }
    best
}

fn dependency_due(enabled: bool, stale: bool, used: usize, batches: usize, coverage: bool) -> bool {
    enabled && !stale && used < DEPENDENCY_LIMIT && batches % 2 == 1 && coverage
}

fn dependency_result(c: &DependencyCandidate, runs: &[Run], before: usize, probe: Option<usize>, after: Option<usize>, meta: &Meta) -> Value {
    let mut out = json!({"cfg": c.cfg, "state": "incomplete", "prior": [c.before, c.probe, c.after],
                        "current": [Some(before), probe, after]});
    let Some(after) = after else { return out };
    let (a, b) = (&runs[before], &runs[after]);
    if !a.cfg.is_empty() || !b.cfg.is_empty() || !dependency_clean(a) || !dependency_clean(b) { return out; }
    let drift = dependency_drift(a, b, meta);
    let between = dependency_drift(&runs[c.after], a, meta);
    if !drift.is_empty() || !between.is_empty() {
        out["state"] = json!("reference_shift");
        out["block_drift_log"] = json!(drift);
        out["between_drift_log"] = json!(between);
        return out;
    }
    let Some(probe) = probe.filter(|p| before < *p && *p < after) else { return out };
    if runs[probe].cfg != c.cfg || !dependency_clean(&runs[probe]) { return out; }
    let effects = dependency_effects(a, &runs[probe], b, meta);
    let metrics: Vec<_> = c.effects.iter().map(|(&m, &old)| {
        let threshold = dependency_threshold(m, meta);
        let current = effects.get(&m).copied();
        let state = match current {
            None => "missing",
            Some(v) if v.signum() == old.signum() && v.abs() > threshold && (v - old).abs() <= threshold => "reproduced",
            Some(_) => "changed",
        };
        json!({"metric": m.name(), "previous_log": round3(old), "current_log": current.map(round3),
               "threshold_log": round3(threshold), "state": state})
    }).collect();
    out["state"] = json!("compared");
    out["metrics"] = json!(metrics);
    out
}

/// The phase's run costs by kind and what its deadline left out (`Design::may_start`).
#[derive(Default)]
struct Clock {
    /// Seconds per run before any of a kind was timed (`run_cost_hint`), and a heat soak's seconds.
    hint: f64, heat_s: f64,
    /// Seconds and count of the timed runs per kind: [full cool, full hot, fast cool, fast hot].
    kinds: [(f64, usize); 4],
    /// Runs not started because they (and the closing reference) no longer fit the phase's time.
    late: usize,
}

impl Clock {
    fn kind(full: bool, hot: bool) -> usize { usize::from(!full) * 2 + usize::from(hot) }
    fn record(&mut self, full: bool, hot: bool, elapsed: f64) {
        let (seconds, count) = &mut self.kinds[Self::kind(full, hot)];
        *seconds += elapsed;
        *count += 1;
    }
    fn fits(&self, left_s: f64, full: bool, hot: bool, is_ref: bool) -> bool {
        may_start(left_s, self.est(full, hot), self.est(true, false), is_ref)
    }
    /// A run's expected seconds: its kind's measured mean, else the full kind's, else the hint (with the soak when hot).
    fn est(&self, full: bool, hot: bool) -> f64 {
        let mean = |k: usize| { let (s, n) = self.kinds[k]; (n > 0).then_some(s / n as f64) };
        mean(Clock::kind(full, hot)).or_else(|| mean(Clock::kind(true, hot))).unwrap_or(self.hint + if hot { self.heat_s } else { 0.0 })
    }
}

/// Whether a run may start with `left_s` seconds left in the phase: a design run only when it and the
/// closing reference after it both fit (a phase always ends on a reference), a reference when it fits.
/// Unbounded phases (`--all`) have infinite time.
fn may_start(left_s: f64, run_s: f64, ref_s: f64, is_ref: bool) -> bool {
    if is_ref { left_s >= run_s } else { left_s >= run_s + ref_s }
}

/// The session-long `Runner` counters a phase's quality record is counted from (`QualityBase::of` at its start).
#[derive(Clone, Default)]
struct QualityBase { dropped: usize, refused: usize, power_waits: usize, parasites: BTreeMap<&'static str, usize>, oom_uncertain: usize, restore_s: f64 }

impl QualityBase {
    fn of(rn: &Runner) -> QualityBase {
        QualityBase { dropped: rn.dropped, refused: rn.unwritable.len(), power_waits: rn.power_waits, parasites: rn.parasites.clone(), oom_uncertain: rn.oom_uncertain.len(), restore_s: rn.restore_s }
    }
}

/// Whether a reference run is due after the space-filling stage's design run `i` (0-based): one
/// every 6. Shared with the simulator (calsim), so it measures this schedule. A7 measured random
/// placement and random 5-7 blocks there: no gain over a fixed gap (classic coverage fell).
fn ref_due(i: usize) -> bool { i % 6 == 5 }

/// Measured runs after which a phase writes them down (`Design::save_often`).
const SAVE_EVERY: usize = 6;

/// Whether a phase may shorten exploratory design runs (`CENTURION_FAST_SCAN`: a short run
/// keeps only its power objective). Idle only: in the load phase the
/// shorter workload took the memory work out of the package-power window, so the shortened run's
/// power was not the full runs' power. Never without a power reading for the session's source: a
/// shortened run would then carry no objective at all and still count as a run.
fn fast_scan_ok(phase: Phase, enabled: bool, power_sensor: bool) -> bool { enabled && phase == Phase::Idle && power_sensor }

/// Keep full measurements for decision-driven candidates, references and the periodic coverage floor.
fn full_design_probe(fast_scan: bool, is_ref: bool, decision_probe: bool, next_try: usize) -> bool {
    !fast_scan || is_ref || decision_probe || next_try % 3 == 0
}

/// Baseline shift once the session has exactly two reference runs (None before and after: the
/// check runs once, as early as it can; `Design::commit` repeats it with every later reference).
fn early_shift(cal: &Calibration, runs: &[Run], phase: Phase, sess: u64, meta: &Meta) -> Option<Vec<(String, f64)>> {
    (runs.iter().filter(|r| r.cfg.is_empty()).count() == 2).then(|| cal.baseline_shift(&baseline(runs, phase, sess, meta)))
}

impl Design<'_> {
    /// Seconds left before the phase's deadline (infinite without one).
    fn left_s(&self) -> f64 { if self.secs.is_finite() { self.secs - self.t0.elapsed().as_secs_f64() } else { f64::INFINITY } }
    /// Whether `cfg` (a full or fast run) and, for a design run, the closing reference still fit.
    fn may_start(&self, cfg: &Cfg, full: bool) -> bool {
        self.clock.fits(self.left_s(), full, is_hot(cfg), cfg.is_empty())
    }
    fn exec(&mut self, cal: &mut Calibration, rn: &mut Runner, cfg: &Cfg, decision_probe: bool) -> Result<(), PhaseError> {
        rn.slept(suspended_s());
        if !cfg.is_empty() && !rn.refused(cfg) && rn.segment_wants_reference() {
            // Asked for once: a reference that could not be measured does not hold the design up.
            rn.need_ref = false;
            self.exec(cal, rn, &Cfg::new(), false)?;
        }
        let t = Instant::now();
        let refused = rn.refused(cfg);
        // Decision-driven probes always measure every objective in the established suite;
        // exploratory probes may be shortened, retaining the periodic full coverage.
        let full = full_design_probe(self.fast_scan, cfg.is_empty(), decision_probe, self.tries + usize::from(!refused));
        // The phase's time is checked before every run, with that run's own cost: a design run
        // started near the end used to run on, and the closing reference after it, past the budget.
        if !refused && !self.may_start(cfg, full) { self.clock.late += 1; return Ok(()); }
        // The daily write limit likewise: a design run only starts while its closing reference still fits.
        if !refused && self.phase == Phase::Io && rn.io_left() < 1 + usize::from(!cfg.is_empty()) { rn.io_limited = true; return Ok(()); }
        // A value already refused this session is skipped at once: not an attempt that costs run time.
        if !refused { self.tries += 1; }
        let b = if full { self.bs } else { Benches { cpu_mem: false, rcu: false, collapse: false, gpu: false, settle: self.bs.io || self.bs.cpu_mem || self.bs.settle, ..self.bs } };
        let done = rn.run(self.phase, b, cfg, if full { "" } else { "(fast probe)" });
        match self.kept_on_error(cal, rn, done)? {
            Some(Done { s, oom: false, w, t: tt, temp, budget }) => {
                self.clock.record(full, is_hot(cfg), t.elapsed().as_secs_f64());
                let order = self.runs.len(); self.runs.push(Run { cfg: cfg.clone(), s, order, t: tt, w, temp, budget, full });
            }
            Some(Done { oom: true, .. }) => {
                let start = self.oom_left.min(6);
                let mut left = start;
                // Heat is a condition, not a cause of an OOM kill: the knobs alone are bisected.
                let knobs: Cfg = cfg.iter().filter(|(k, _)| !model::is_ctx(k)).cloned().collect();
                let mut kept: Vec<(Cfg, Done)> = Vec::new();
                let (phase, bs) = (self.phase, self.bs);
                let mut run = |c: &Cfg| rn.run(phase, bs, c, "(OOM search)");
                let culled = if knobs.is_empty() { Ok(()) } else { oom_cull(cal, &mut run, self.phase, &knobs, &mut left, self.refs, self.kernel, &mut kept, &mut self.tries) };
                self.oom_left -= start - left;
                self.keep_runs(kept);
                self.kept_on_error(cal, rn, culled)?;
            }
            None => {}
        }
        if cfg.is_empty() && !self.checked {
            if let Some(sh) = early_shift(cal, &self.runs, self.phase, self.sess, &self.meta) {
                self.checked = true;
                // Committed now: the warning is printed and recorded at once, not after the space-filling stage.
                if !sh.is_empty() {
                    self.commit(cal, rn);
                    if rn.c.strict { rn.shifted = true; return Err("--strict: the reference runs left this machine's history: session ended (measured runs are kept)".into()); }
                }
            }
        }
        // Brake events: twice under the same configuration (or one inside the other) makes it soft-unsafe.
        for c in std::mem::take(&mut rn.braked) {
            if let Some(u) = cal.note_brake(&c) {
                eprintln!("\nthe memory brake fired twice under {}: soft-unsafe (left out of designs, a stability cost in autotune)",
                          u.iter().map(|(k, v)| format!("{k}={v}")).collect::<Vec<_>>().join(" "));
            }
        }
        self.save_often(cal, rn);
        self.spent += t.elapsed().as_secs_f64();
        Ok(())
    }
    /// Commits once `SAVE_EVERY` runs were measured since the last commit, so that a crash, a freeze or a power
    /// cut costs no more than those. The models are not refitted for it.
    fn save_often(&self, cal: &mut Calibration, rn: &Runner) {
        if self.runs.len() >= self.saved.get() + SAVE_EVERY { self.commit(cal, rn); }
    }
    /// An error ends the phase (interrupted, the power source gone, the ballast braked, the write
    /// budget): the runs measured since the last commit are committed first, when there are enough
    /// to make rows (`compute_rows`: 4). They used to be dropped - most of a session when a key
    /// press stopped a boot calibration in its space-filling stage, which commits only at its end.
    fn kept_on_error<T>(&self, cal: &mut Calibration, rn: &Runner, r: Result<T, PhaseError>) -> Result<T, PhaseError> {
        if r.is_err() && self.runs.len() >= 4 { self.commit(cal, rn); }
        r
    }
    /// Measured runs from outside the design's own list (the OOM search's halves): ordinary runs.
    fn keep_runs(&mut self, kept: Vec<(Cfg, Done)>) {
        for (cfg, Done { s, w, t, temp, budget, .. }) in kept { let order = self.runs.len(); self.runs.push(Run { cfg, s, order, t, w, temp, budget, full: true }); }
    }
    /// Runs that still fit in the phase's time and, for storage, in today's write limit.
    fn left(&self, rn: &Runner) -> usize {
        if self.phase == Phase::Io { self.left_in_time().min(rn.io_left()) } else { self.left_in_time() }
    }
    /// Runs that still fit in the phase's time (measured cost per run, not the estimate).
    fn left_in_time(&self) -> usize {
        if !self.secs.is_finite() { return usize::MAX; }
        // Per attempt, not per kept run: time spent on OOM bisection, refused values and runs thrown away
        // used to be charged to the kept runs, which overstated the cost and ended phases early.
        let per = if self.runs.len() >= 4 { self.spent / self.tries.max(1) as f64 } else { self.secs / self.n_total as f64 };
        ((self.secs - self.t0.elapsed().as_secs_f64()).max(0.0) / per.max(0.5)) as usize
    }
    fn record_completion(&self, quality: &mut Value, rn: &Runner) {
        quality["late_skips"] = json!(self.clock.late);
        quality["overrun_s"] = json!(round3((-self.left_s()).max(0.0)));
        quality["restore_s"] = json!(round3(rn.restore_s - self.q0.restore_s));
        self.retune.record_quality(quality);
        if calibrate_flag("CENTURION_LOCAL_SENSITIVITY") && matches!(self.phase, Phase::Idle | Phase::Load) {
            quality["local_sensitivity"] = json!({"checks": self.local.checks, "screened": self.local.screened});
        }
        if self.dependency.enabled {
            quality["dependency_control"] = json!({"limit": DEPENDENCY_LIMIT, "stale": self.dependency.stale, "checks": self.dependency.records});
        }
    }
    fn commit(&self, cal: &mut Calibration, rn: &Runner) {
        let rows = compute_rows(&self.runs, self.phase, self.sess, self.kernel, self.n_total, &self.meta);
        self.commit_rows(cal, rn, rows);
    }
    fn commit_rows(&self, cal: &mut Calibration, rn: &Runner, rows: Vec<Row>) {
        self.saved.set(self.runs.len());
        let mut q = session_quality(&rows, self, rn);
        // Per attempt, without the heat soaks: `run_cost_hint` adds `heat_secs` to hot runs itself.
        // The soaks as timed: hot runs of a batch follow each other and only the first pays a full
        // soak (the others a top-up), so "hot runs x heat_secs" took out more than was spent and the
        // next session read its runs as cheaper than they are (more runs planned than fit).
        let soak = (rn.soak_s - self.soak0).max(0.0);
        q["run_secs"] = json!(((self.spent - soak) / self.tries.max(1) as f64).max(0.0));
        for r in &rows { if let Some(why) = rn.why.get(&r.t) { cal.row_why.insert((r.sess, r.t), why.clone()); } }
        rn.keep_segments(cal, &rows);
        cal.put_session(self.phase, self.sess, rows);
        // The environment this session ran in (BIOS, microcode, boot parameters): rows of another one count less.
        let (h, e) = calib::env_current();
        cal.note_env(self.sess, &h, e);
        cal.env = h;
        for (k, w) in ref_levels(&self.runs, self.phase, self.meta.src) { cal.ref_w.insert(k, (w * 100.0).round() / 100.0); }
        // The session's absolute reference level against earlier sessions (from 2 reference runs on).
        let b = baseline(&self.runs, self.phase, self.sess, &self.meta);
        let shift = if q["refs"].as_u64().unwrap_or(0) >= 2 { cal.baseline_shift(&b) } else { Vec::new() };
        cal.note_baseline(b);
        let mine = |x: &Value| x["sess"] == json!(self.sess) && x["phase"] == json!(self.phase.name());
        if !shift.is_empty() {
            let warned = cal.quality.iter().any(|x| mine(x) && x.get("baseline_shift").is_some());
            let list: Vec<String> = shift.iter().map(|(m, r)| format!("{m} {:+.1} %", r * 100.0)).collect();
            if !warned { eprintln!("\nwarning: the reference runs left this machine's history ({}): is it in its usual state (power mode, background services, firmware)?", list.join(", ")); }
            q["baseline_shift"] = shift.iter().map(|(m, r)| json!({"metric": m, "rel": round3(*r)})).collect();
        }
        // One record per session and phase, rewritten at every commit: an interrupted session keeps its last one.
        cal.quality.retain(|x| !mine(x));
        cal.note_quality(q);
        let _ = save(cal);
    }
}

#[allow(clippy::too_many_arguments)]
fn phase_analysis(cal: &Calibration, phase: Phase, factors: &[Factor], dp: &Depth, want: usize, rng: &mut Rng, cx: &str, bad: &[Cfg], ch: &Choice) -> Option<Analysis> {
    let pf = cal.phase_fit(phase)?;
    let base = cal.ctx_cfg(phase, cx);
    analyse(goal_models(&pf.set.space, &pf.fits, phase), phase, factors, bad, want, dp.pairs, dp.crowd, rng, &base, ch)
}

/// The factors without the values the kernel refused this session (a factor left without values goes).
fn writable(fs: &[Factor], refused: &[(String, String)]) -> Vec<Factor> {
    fs.iter().filter_map(|f| {
        let values: Vec<String> = f.values.iter().filter(|v| !refused.iter().any(|(k, x)| *k == f.key && x == *v)).cloned().collect();
        (!values.is_empty()).then(|| Factor { values, ..f.clone() })
    }).collect()
}

fn design_phase(cal: &mut Calibration, rn: &mut Runner, phase: Phase, its: &[&Item], budget: f64, dp: &Depth, kernel: &str, seed: u64, explicit_seed: bool, confirm: bool,
                refs: &BTreeMap<String, String>) -> Result<(), PhaseError> {
    let name = phase.name();
    let mut factors = mixed_factors(its);
    let bs = union_benches(phase, its);
    // Heat as a design factor: heat-soaked runs, balanced against every knob like a knob itself, so
    // the model learns which knob effects change once boost headroom is spent and leakage is up.
    let heat = matches!(phase, Phase::Idle | Phase::Load) && rn.c.heat.unwrap_or_else(|| dp.heat());
    let heat_f = Factor { key: "ctx.heat".into(), reference: "cool".into(), values: vec!["hot".into()] };
    let design_factors = |fs: &[Factor], refused: &[(String, String)]| -> Vec<Factor> { let mut v = writable(fs, refused); if heat { v.push(heat_f.clone()); } v };
    // vm.dirty's reference is window "1" (what autotune reads it as), not the live limits: every run of
    // this phase starts from it, so the reference runs are what the label says. The same for one EPP on both
    // CCDs, whose live values may differ.
    let dirty_ok = tune::find("vm.dirty_bytes").is_some_and(|t| !tune::files(t).is_empty());
    rn.base = factors.iter().filter(|f| (f.key == "vm.dirty" && dirty_ok) || f.key == EPP_DIES_KEY).map(|f| (f.key.clone(), f.reference.clone())).collect();
    let cost = run_cost_hint(cal, phase, &rn.c.cx, est_secs(phase, bs, rn.c.scale).max(1.0));
    let heat_secs = rn.c.heat_secs;
    let run_cost = move |c: &Cfg| cost + if is_hot(c) { heat_secs } else { 0.0 };
    let ch = Choice { cost: &run_cost, heat, local_sensitivity: calibrate_flag("CENTURION_LOCAL_SENSITIVITY"), at: SEARCH_AT, own: rn.c.own, by: BATCH_BY };
    // Within today's write limit the storage phase is planned as a shorter one, with its confirmation, not cut off.
    let mut dp = *dp;
    if phase == Phase::Io && rn.io_left() < dp.cap.min(((budget / cost) as usize).max(12)) {
        dp.cap = rn.io_left();
        rn.io_limited = true;
        eprintln!("\n{name}: the daily write limit allows {} more run(s) ({} written today)", dp.cap, io_used(rn.io_written_today(), rn.c.io_budget));
        if dp.cap < IO_MIN_RUNS { return Ok(()); }
    }
    let dp = &dp;
    let n_total = ((budget / cost) as usize).clamp(12.min(dp.cap), dp.cap);
    let prior: Vec<Cfg> = cal.rows.iter().filter(|r| covers(r, phase, &rn.c.cx, rn.c.battery)).map(|r| r.cfg.clone()).collect();
    // A new kernel's first session starts from its own space-filling runs: the old kernel's do not stand in for them.
    let counted: Vec<(Cfg, f64)> = cal.rows.iter().filter(|r| covers(r, phase, &rn.c.cx, rn.c.battery) && cal.this_kernel(&r.kernel)).map(|r| (r.cfg.clone(), cal.row_say(r))).collect();
    let n_init = initial_design_count(n_total, dp.init, &factors, &counted);
    let sess = now() + phase.idx() as u64;
    let seed = design_seed(seed, explicit_seed, phase, sess);
    let mut rng = Rng::new(seed);
    rn.run_history[phase.idx()].clear();
    let mut d = Design { phase, bs, fast_scan: fast_scan_ok(phase, calibrate_flag("CENTURION_FAST_SCAN"), if rn.c.battery { bench::battery_uw().is_some() } else { bench::rapl_available() }), sess, n_total, kernel, refs, runs: Vec::new(), oom_left: 12, t0: Instant::now(), secs: budget, spent: 0.0,
                         meta: Meta::new(cal, if phase == Phase::Dev || rn.c.battery { calib::PowerSrc::Battery } else { calib::PowerSrc::Rapl }, rn.c.cx.clone()),
                         strategy: dp.name, tries: 0, checked: false, soak0: rn.soak_s, q0: QualityBase::of(rn), seed,
                         clock: Clock { hint: cost, heat_s: heat_secs, ..Default::default() }, retune: Retune::default(),
                         dependency: DependencyChecks { enabled: phase == Phase::Idle && calibrate_flag("CENTURION_DEPENDENCY_CHECK"), ..Default::default() }, local: LocalScreen::default(), saved: Default::default() };
    rn.disp0 = None;
    (rn.segment, rn.need_ref) = (0, false);
    rn.barren = 0;
    // Quality metadata belongs to this phase rather than previous phases.
    rn.preflight_retries = 0;
    rn.preflight_skips = 0;
    rn.preflight_secs = 0.0;
    if heat { eprintln!("{name}: heat is a design factor (heat-soaked runs: {:.0} s of every CPU busy first)", rn.c.heat_secs); }
    eprintln!("\n{name} design ({}): {} knob(s), up to {n_total} runs of ~{cost:.0} s ({n_init} space-filling{}, then chosen by decision doubt{})",
              dp.name, factors.len(), if dp.mix.crowd > 0.0 { format!(", {:.0} % crowded ({}-{} changes)", dp.mix.crowd * 100.0, dp.mix.crowd_k.0, dp.mix.crowd_k.1) } else { String::new() },
              if dp.pairs > 0 { " and interaction doubt" } else { "" });
    if !prior.is_empty() { eprintln!("{name}: {} earlier run(s) of this phase are in the log: the new runs fill their gaps", prior.len()); }
    let none: Cfg = Vec::new();
    if !d.may_start(&none, true) || !may_start(d.left_s(), cost, cost, false) {
        eprintln!("{name}: the phase's time ({budget:.0} s) does not fit a reference and one run (~{cost:.0} s each): skipped");
        return Ok(());
    }

    // 1. Space-filling: balanced over knobs, values and knob pairs, crowded runs with the depth.
    let alternate_heat = heat && calibrate_flag("CENTURION_HEAT_BLOCK_AB");
    let mut hot_first = false;
    d.exec(cal, rn, &none, false)?;
    let mut n = 0;
    let init: Vec<Cfg> = model::design(&design_factors(&factors, &rn.unwritable), n_init, &mut rng, &dp.mix, &prior).into_iter().filter(|c| !cal.avoid_cfg(c)).collect();
    'init: for chunk in init.chunks(6) {
        for cfg in thermal_block(chunk.to_vec(), alternate_heat, &mut hot_first) {
            if d.secs.is_finite() && d.t0.elapsed().as_secs_f64() > d.secs * (n_init as f64 / n_total as f64 + 0.1) { break 'init; }
            d.exec(cal, rn, &cfg, false)?;
            if ref_due(n) { d.exec(cal, rn, &none, false)?; }
            n += 1;
        }
    }
    switch_runs(&mut d, cal, rn, its, if factors.is_empty() { 1.0 } else { SWITCH_SHARE })?;
    let ref_start = d.runs.len();
    d.exec(cal, rn, &none, false)?;
    let mut anchor = (d.runs.len() == ref_start + 1 && d.runs[ref_start].cfg.is_empty() && dependency_clean(&d.runs[ref_start])).then_some(ref_start);
    d.commit(cal, rn);
    d.retune.run(cal, phase, 2);
    save(cal)?;
    if factors.is_empty() { return Ok(()); }  // switches only: nothing to combine

    // 2. Sequential: each batch where it removes the most decision (and interaction) doubt.
    // The confirmation's reserve: the smallest confirmation (reference, one candidate, reference) until
    // an analysis says how many distinct optima there are; it used to assume one per goal, and goals
    // that agree on one configuration held runs back for candidates that were never measured.
    let mut confirm_runs = if confirm { confirmation_cost(1, 1) } else { 0 };
    let refinement_cost = |n: usize| if n == 0 { 0 } else { n * (1 + usize::from(dp.reps >= 3)) + n / 3 + 1 };
    let mut reserve = confirm_runs + refinement_cost(dp.ladder);
    let (mut batches, mut exploring) = (0, false);
    let mut last_retune_rows = d.runs.len();
    while d.runs.len() + dp.batch + 1 + reserve <= dp.cap && d.left(rn) >= dp.batch + 1 + reserve {
        // No reuse across contexts: require current-protocol, same-source,
        // clean full evidence in this context and turn screening off on
        // observed reference/power instability. Normal acquisition remains.
        let local_enabled = ch.local_sensitivity && matches!(phase, Phase::Idle | Phase::Load) && !d.dependency.stale
            && rn.power_waits == d.q0.power_waits && !rn.shifted
            && !cal.quality.iter().rev().find(|q| q["sess"] == json!(sess) && q["phase"] == name).is_some_and(|q| q.get("baseline_shift").is_some())
            && {
                let bv = calib::bench_version(phase);
                cal.rows.iter().filter(|r| r.phase == phase && r.cx == rn.c.cx && r.bv == bv
                    && r.src == d.meta.src && r.kernel == d.kernel && !cal.env.is_empty()
                    && cal.sess_env.get(&r.sess) == Some(&cal.env) && !r.field && r.w.is_finite() && r.w >= 0.999
                    && r.y.iter().all(|y| y.is_finite())).take(16).count() == 16
            };
        let batch_choice = Choice { cost: ch.cost, heat: ch.heat, local_sensitivity: local_enabled, at: ch.at, own: ch.own, by: ch.by };
        let Some(an) = phase_analysis(cal, phase, &writable(&factors, &rn.unwritable), dp, dp.batch, &mut rng, &rn.c.cx, &rn.bad(cal), &batch_choice) else { break };
        if confirm {
            confirm_runs = confirmation_reserve(&an.optima, dp.reps);
            reserve = confirm_runs + refinement_cost(dp.ladder);
            if d.runs.len() + dp.batch + 1 + reserve > dp.cap || d.left(rn) < dp.batch + 1 + reserve { break; }
        }
        eprintln!("\n{name}: {} runs, decision doubt {:.2}{}, model R² {:.2}, 90 % interval coverage {:.0} %", d.runs.len(), an.risk,
                  if dp.pairs > 0 { format!(" ({} doubtful interaction(s))", an.doubt_pairs) } else { String::new() }, an.r2, an.cover * 100.0);
        let settled = an.risk < 0.35 && an.doubt_pairs == 0;
        if settled && !dp.explore { eprintln!("{name}: decisions are settled, stopping early"); break; }
        // Settled (progressive) or nothing to ask: the time goes to coverage the log still lacks.
        let seen: Vec<Cfg> = prior.iter().cloned().chain(d.runs.iter().map(|r| r.cfg.clone())).collect();
        let open = design_factors(&factors, &rn.unwritable);
        // Preserve the identity of uncertainty-driven picks through thermal reordering.
        // Coverage picks that also occur in this set are conservatively measured in full.
        let decision_picks = if d.fast_scan && !settled { an.picks.clone() } else { Vec::new() };
        let coverage_only = settled || an.picks.is_empty();
        if !coverage_only {
            d.local.checks += an.local.checks;
            d.local.screened += an.local.screened;
            if an.local.screened > 0 { eprintln!("{name}: locally screened {} optional acquisition candidate(s)", an.local.screened); }
        }
        let mut picks = if coverage_only {
            if settled && !exploring { eprintln!("{name}: decisions are settled; the rest of the session fills gaps ({})", dp.name); exploring = true; }
            model::design(&open, dp.batch, &mut rng, &dp.mix, &seen).into_iter().filter(|c| !cal.avoid_cfg(c)).collect()
        } else {
            // Doubt-driven runs, heat-soaked where that state is worth its soak (`analyse`), plus coverage.
            with_coverage(an.picks, dp.batch, &open, &dp.mix, seen, &mut rng)
        };
        // Replace at most one coverage slot, never a doubt-driven pick. Keep the
        // existing reference cadence, cap, confirmation reserve and per-run gates.
        let mut control = None;
        if let Some(before) = anchor.filter(|_| dependency_due(d.dependency.enabled, d.dependency.stale,
                d.dependency.used.len(), batches, picks.len() == dp.batch && (coverage_only || dp.batch * 2 / 5 > 0))) {
            let candidate = dependency_candidate(&d.runs, &d.meta, |cfg| {
                let (k, v) = &cfg[0];
                open.iter().any(|f| &f.key == k && &f.reference != v && f.values.contains(v))
                    && !picks.contains(cfg) && !d.dependency.used.iter().any(|c| &c[0].0 == k)
                    && !cal.avoid_cfg(cfg) && !rn.refused(cfg)
            });
            if let Some(c) = candidate {
                // Estimate every remaining slot as a full probe, including the
                // closing reference and the reserve, before replacing a pick.
                let cool = d.clock.est(true, false);
                let need = picks[..picks.len()-1].iter().map(|cfg| d.clock.est(true, is_hot(cfg))).sum::<f64>()
                    + (reserve + 2) as f64 * cool;
                if d.left_s() >= need {
                    let between = dependency_drift(&d.runs[c.after], &d.runs[before], &d.meta);
                    d.dependency.used.push(c.cfg.clone());
                    if !between.is_empty() {
                        d.dependency.stale = true;
                        d.dependency.records.push(json!({"cfg": c.cfg, "state": "reference_shift", "prior": [c.before,c.probe,c.after],
                            "current": [Some(before), None::<usize>, None::<usize>], "between_drift_log": between}));
                    } else {
                        *picks.last_mut().expect("nonempty coverage batch") = c.cfg.clone();
                        // An interrupted attempt must not look like a completed comparison.
                        d.dependency.records.push(json!({"cfg": c.cfg, "state": "incomplete", "prior": [c.before,c.probe,c.after]}));
                        control = Some((c, before));
                    }
                }
            }
        }
        let mut control_probe = None;
        let mut attempted = false;
        let power_waits = rn.power_waits;
        for cfg in thermal_block(picks, alternate_heat, &mut hot_first) {
            if cal.avoid_cfg(&cfg) || rn.refused(&cfg) { continue; }
            attempted = true;
            let targeted = control.as_ref().is_some_and(|(c, _)| c.cfg == cfg);
            let (start, tries) = (d.runs.len(), d.tries);
            d.exec(cal, rn, &cfg, targeted || decision_picks.contains(&cfg))?;
            if targeted && d.runs.len() == start + 1 && d.tries == tries + 1 && d.runs[start].cfg == cfg
                && !cal.avoid_cfg(&cfg) && !rn.refused(&cfg) { control_probe = Some(start); }
        }
        if !attempted { break; }
        let ref_start = d.runs.len();
        d.exec(cal, rn, &none, false)?;
        anchor = (d.runs.len() == ref_start + 1 && d.runs[ref_start].cfg.is_empty() && dependency_clean(&d.runs[ref_start])).then_some(ref_start);
        if let Some((c, before)) = control {
            let after = anchor.filter(|_| rn.power_waits == power_waits);
            let result = dependency_result(&c, &d.runs, before, control_probe, after, &d.meta);
            d.dependency.stale |= result["state"] == "reference_shift";
            if let Some(last) = d.dependency.records.last_mut() { *last = result; }
        }
        d.commit(cal, rn);
        batches += 1;
        if batches % 4 == 0 && (d.runs.len().saturating_sub(last_retune_rows) >= 8 || batches % 12 == 0) {
            d.retune.run(cal, phase, 1);
            last_retune_rows = d.runs.len();
            save(cal)?;
        }
    }

    // Never validate a recommendation using a reduced suite.
    d.fast_scan = false;
    // 3. Dose refinement: midpoints of numeric ladders around the chosen doses.
    let room = d.left(rn).min(dp.cap.saturating_sub(d.runs.len())).saturating_sub(confirm_runs);
    let levels = (1..=dp.ladder).rev().find(|&n| refinement_cost(n) <= room).unwrap_or(0);
    if levels > 0 {
        if let Some(an) = phase_analysis(cal, phase, &writable(&factors, &rn.unwritable), dp, 0, &mut rng, &rn.c.cx, &rn.bad(cal), &ch) {
            let tries = ladder(&mut factors, &an.optima, &rn.bad(cal), levels);
            if !tries.is_empty() {
                eprintln!("\n{name}: refining {} dose(s) between measured levels", tries.len());
                for (i, cfg) in tries.iter().enumerate() {
                    d.exec(cal, rn, cfg, false)?;
                    if dp.reps >= 3 { d.exec(cal, rn, cfg, false)?; }
                    if i % 3 == 2 { d.exec(cal, rn, &none, false)?; }
                }
                d.exec(cal, rn, &none, false)?;
                d.commit(cal, rn);
            }
        }
    }

    // 4. Confirmation: measure what the models believe is best, per goal.
    if confirm && (d.left(rn) >= confirmation_cost(1, 1) || !d.secs.is_finite()) {
        d.retune.run(cal, phase, 1);
        if let Some(an) = phase_analysis(cal, phase, &writable(&factors, &rn.unwritable), dp, 0, &mut rng, &rn.c.cx, &rn.bad(cal), &ch) {
            let uniq = unique_optima(&an.optima);
            let remaining = d.left(rn).min(dp.cap.saturating_sub(d.runs.len()));
            let reps = confirmation_reps(uniq.len(), dp.reps, remaining);
            if !uniq.is_empty() && reps > 0 {
                eprintln!("\n{name}: confirming {} predicted optimum(s), {reps} run(s) each", uniq.len());
                let first = d.runs.len();
                let models: Vec<_> = Goal::ALL.into_iter().filter_map(|g|
                    cal.phase_model(phase, goal_wts(g, phase)).map(|model| (g, model))).collect();
                // The scale the model was trained on, frozen before the confirmation runs (`Scale`).
                let scale = row_scale(&d.runs, phase, &d.meta);
                let oom0 = rn.oom_uncertain.len();
                d.exec(cal, rn, &none, false)?;
                let segment = rn.segment;
                for (r, ord) in confirm_order(uniq.len(), reps, seed).into_iter().enumerate() {
                    for i in ord { d.exec(cal, rn, &uniq[i].0, false)?; }
                    if r % 2 == 1 && r + 1 < reps { d.exec(cal, rn, &none, false)?; }
                }
                d.exec(cal, rn, &none, false)?;
                // Training: every run of the session on its own scale, as before. The check: the
                // confirmation's runs on the frozen scale, against their own references.
                let rows = compute_rows(&d.runs, phase, sess, kernel, n_total, &d.meta);
                let held = rows_on(&scale, d.runs.get(first..).unwrap_or_default(), phase, sess, kernel, n_total, &d.meta);
                // Nor one the panel went off or on in: its references would stand for two zeros.
                let clean = rn.oom_uncertain.len() == oom0 && rn.segment == segment;
                let (mut checks, mut surprises) = (0u64, 0u64);
                for (cfg, gs) in &uniq {
                    for (g, mu, sd) in gs {
                        let Some((_, model)) = models.iter().find(|(goal, _)| goal == g) else { continue };
                        let weights = std::array::from_fn(|o| if model.fits[o].is_some() { model.wts[o] } else { 0.0 });
                        // A check only of a complete confirmation (every repeat of the candidate and both
                        // bookend references measured, no OOM observation) of changes the model holds.
                        let modelled = cfg.iter().all(|(k, _)| model.space.has(k));
                        let Some((m, cand, refs)) = confirmation_contrast(&held, cfg, weights).filter(|(_, c, _)| clean && modelled && confirmation_complete(&held, cfg, reps, c.n)) else { continue };
                        let n = cand.n;
                        // A noisy session's runs scatter more than the model's typical ones.
                        let scatter = robust_sd(&rows.iter().filter(|r| r.cfg.is_empty()).map(|r| utility(r, weights)).collect::<Vec<_>>());
                        let sampling_var = model.noise().max(scatter.unwrap_or(0.0)).powi(2) * (1.0 / cand.worth + 1.0 / refs.worth);
                        let tol = 2.0 * (sd * sd + sampling_var).sqrt();
                        checks += 1;
                        if (m - mu).abs() > tol { surprises += 1; }
                        cal.note_predcheck_in(sess, "confirm", name, g.key(), *mu, tol / 2.0, m);
                        eprintln!("  {:<30} {} change(s): predicted {:+.3} ± {:.3}, measured {:+.3} ({} runs) {}", g.label(), cfg.len(), mu, sd, m, n,
                                  if (m - mu).abs() <= tol { "as predicted" } else { "SURPRISE (now part of the data)" });
                    }
                }
                // Into the session's quality record: the next progressive sessions read it (`surprise_rate`).
                d.commit_rows(cal, rn, rows);
                note_surprises(cal, sess, phase, checks, surprises);
            }
        }
    }
    d.retune.run(cal, phase, 2);
    if d.retune.skipped > 0 { eprintln!("{name}: {} of {} hyperparameter search(es) skipped (same rows as a search that had settled)", d.retune.skipped, d.retune.skipped + d.retune.fits); }
    if d.runs.len() >= 10 { cal.note_strategy(phase, dp.name); }
    if let Some(q) = cal.quality.iter_mut().rev().find(|x| x["sess"] == json!(sess) && x["phase"] == json!(name)) {
        // The final fit has no row commit. Keep its counters and the final deadline accounting.
        d.record_completion(q, rn);
    }
    if phase == Phase::Idle && rn.c.battery {
        cal.refresh_battery_power_warning(sess);
    }
    save(cal)?;
    if let Some(q) = cal.quality.iter().rev().find(|x| x["sess"] == json!(sess) && x["phase"] == json!(name)) { eprintln!("\n{}", quality_line(q)); }
    Ok(())
}

/// The seed of a design phase's random stream. With `--seed` (`explicit`): from the seed (already
/// offset by the session's place in this run, `main`) and the phase only - it was XORed with the
/// session id, which is the clock, so the same seed gave other candidates at another time. Without:
/// the session id as before, so unseeded sessions keep their variety. The session id stays the
/// session's identity either way.
fn design_seed(seed: u64, explicit: bool, phase: Phase, sess: u64) -> u64 {
    if !explicit { return seed ^ sess; }
    // splitmix64 of the seed and the phase: distinct, well-mixed streams per phase.
    let mut z = seed.wrapping_add(0x9E37_79B9_7F4A_7C15u64.wrapping_mul(phase.idx() as u64 + 1));
    z = (z ^ (z >> 30)).wrapping_mul(0xBF58_476D_1CE4_E5B9);
    z = (z ^ (z >> 27)).wrapping_mul(0x94D0_49BB_1331_11EB);
    z ^ (z >> 31)
}

/// A phase's hyperparameter searches within one design (`Calibration::retune`). A search is skipped
/// only when the phase's model input is exactly that of the previous search and that search had
/// settled (warm-started from its own result it gave the same hyperparameters back): it could only
/// repeat itself. New rows, another source, context, version or weight all change the input and are
/// searched. `CENTURION_RETUNE_ALWAYS=1` searches every time (the comparison switch for item 18).
#[derive(Default)]
struct Retune { last: Option<(u64, bool)>, fits: usize, skipped: usize }

impl Retune {
    fn record_quality(&self, quality: &mut Value) {
        quality["retune_fits"] = json!(self.fits);
        quality["retune_skipped"] = json!(self.skipped);
    }

    fn run(&mut self, cal: &mut Calibration, phase: Phase, passes: usize) {
        let input = retune_input(cal, phase);
        if self.last == Some((input, true)) && !calibrate_flag("CENTURION_RETUNE_ALWAYS") { self.skipped += 1; return; }
        let before = phase_hyp(cal, phase);
        cal.retune(phase, passes);
        self.fits += 1;
        self.last = Some((input, phase_hyp(cal, phase) == before));
    }
}

/// The kept hyperparameters of a phase's models (`Calibration::hyp`, keys start with the phase name).
fn phase_hyp(cal: &Calibration, phase: Phase) -> Vec<(String, Vec<u64>)> {
    cal.hyp.iter().filter(|(k, _)| k.starts_with(phase.name())).map(|(k, v)| (k.clone(), v.iter().map(|x| x.to_bits()).collect())).collect()
}

/// Fingerprint of what a phase's refit reads: every row of the phase (configuration, objectives,
/// weight, time, session and segment, source, context, version, field flag) and the power source its model uses.
fn retune_input(cal: &Calibration, phase: Phase) -> u64 {
    use std::hash::{Hash, Hasher};
    let mut h = std::collections::hash_map::DefaultHasher::new();
    for r in cal.rows.iter().filter(|r| r.phase == phase) {
        cal.row_seg.get(&(r.sess, r.t)).hash(&mut h);
        (&r.cfg, r.sess, r.t, cal.run_weight(r).to_bits(), r.y.map(f64::to_bits), r.src.name(), &r.cx, r.bv, r.field, r.pos.to_bits()).hash(&mut h);
    }
    cal.pwr_source(phase).map(|s| s.name()).hash(&mut h);
    h.finish()
}

/// The distinct non-empty configurations the goals' optima name, each with the goals (and their
/// predictions) that chose it: four goals agreeing on one configuration are one candidate.
fn unique_optima(optima: &[(Goal, Cfg, f64, f64)]) -> Vec<(Cfg, Vec<(Goal, f64, f64)>)> {
    let mut uniq: Vec<(Cfg, Vec<(Goal, f64, f64)>)> = Vec::new();
    for (g, cfg, mu, sd) in optima.iter().filter(|o| !o.1.is_empty()) {
        match uniq.iter_mut().find(|(c, _)| c == cfg) { Some(u) => u.1.push((*g, *mu, *sd)), None => uniq.push((cfg.clone(), vec![(*g, *mu, *sd)])) }
    }
    uniq
}

/// The candidates' order in each confirmation repeat: forward, then reversed, so over a pair of repeats
/// every candidate sits at the same mean position and a steady drift (the die warming through the
/// block) favours none - the order used to be the same every repeat. An unpaired last repeat starts
/// at a seeded rotation. The references stay where they are.
fn confirm_order(n: usize, reps: usize, seed: u64) -> Vec<Vec<usize>> {
    (0..reps).map(|r| {
        let fwd: Vec<usize> = (0..n).collect();
        if r % 2 == 1 { fwd.into_iter().rev().collect() }
        else if r + 1 == reps && reps % 2 == 1 && reps > 1 && n > 0 { let k = (seed % n as u64) as usize; (0..n).map(|i| (i + k) % n).collect() }
        else { fwd }
    }).collect()
}

/// Two bookend references and one interior reference after every second repeat.
fn confirmation_cost(configs: usize, reps: usize) -> usize {
    2 + configs * reps + reps.saturating_sub(1) / 2
}

fn confirmation_reserve(optima: &[(Goal, Cfg, f64, f64)], reps: usize) -> usize {
    confirmation_cost(unique_optima(optima).len().max(1), reps.min(2))
}

fn confirmation_reps(configs: usize, max_reps: usize, room: usize) -> usize {
    (1..=max_reps).rev().find(|&n| confirmation_cost(configs, n) <= room).unwrap_or(0)
}

/// Whether a confirmation block is complete for `cfg`: its first and last runs are measured
/// references and `cfg` was measured in every one of its `reps` repeats (`measured`: its runs with a
/// finite utility). An interruption, a run thrown away or a missing objective leaves it incomplete:
/// no prediction check is recorded from it.
fn confirmation_complete(held: &[Row], cfg: &Cfg, reps: usize, measured: usize) -> bool {
    held.first().is_some_and(|r| r.cfg.is_empty()) && held.last().is_some_and(|r| r.cfg.is_empty())
        && held.iter().filter(|r| &r.cfg == cfg).count() == reps && measured == reps
}

/// One side of a confirmation contrast: its quality-weighted mean and how many runs it is worth.
#[derive(Clone, Copy, Debug, PartialEq)]
struct Side { mean: f64, n: usize, worth: f64 }

/// A run's score under objective weights (NaN when an objective that counts was not measured).
fn utility(row: &Row, weights: [f64; 4]) -> f64 { weights.iter().zip(row.y).filter(|(w, _)| **w != 0.0).map(|(w, y)| w * y).sum() }

/// Compare only held-out measurements of the candidate and its contemporary reference. Each side is
/// the mean weighted by the runs' quality (`Row::w`: a disturbed run counts less); it was the plain
/// mean, so a run kept at 20 % moved the check as much as a clean one. A side's `worth` is what its
/// sampling variance is divided by: the effective count (Σw)²/Σw², but never more than Σw - one run
/// at 0.2 has an effective count of 1 and would otherwise look as certain as a clean run. With every
/// weight 1 both are the run count, as before.
fn confirmation_contrast(rows: &[Row], cfg: &Cfg, weights: [f64; 4]) -> Option<(f64, Side, Side)> {
    let mut acc = [(0.0f64, 0.0f64, 0.0f64, 0usize); 2];
    for row in rows {
        let side = if row.cfg.is_empty() { 0 } else if &row.cfg == cfg { 1 } else { continue };
        let utility = utility(row, weights);
        let w = if row.w.is_finite() { row.w.max(0.0) } else { 0.0 };
        if utility.is_finite() && w > 0.0 {
            let a = &mut acc[side];
            a.0 += w * utility; a.1 += w; a.2 += w * w; a.3 += 1;
        }
    }
    let side = |(s, w, w2, n): (f64, f64, f64, usize)| Side { mean: s / w, n, worth: (w * w / w2).min(w) };
    let (refs, cand) = (side(acc[0]), side(acc[1]));
    (refs.n >= 2 && cand.n > 0).then_some((cand.mean - refs.mean, cand, refs))
}

/// Record held-out prediction checks for subsequent progressive sessions.
fn note_surprises(cal: &mut Calibration, sess: u64, phase: Phase, checks: u64, surprises: u64) {
    if let Some(q) = cal.quality.iter_mut().rev().find(|x| x["sess"] == json!(sess) && x["phase"] == json!(phase.name())) {
        q["checks"] = json!(checks);
        q["surprises"] = json!(surprises);
    }
}

/// Robust sd (MAD x 1.4826) of finite values; None with fewer than 4.
fn robust_sd(v: &[f64]) -> Option<f64> {
    let mut a: Vec<f64> = v.iter().copied().filter(|x| x.is_finite()).collect();
    if a.len() < 4 { return None; }
    let med = calib::median(&mut a)?;
    let mut d: Vec<f64> = a.iter().map(|x| (x - med).abs()).collect();
    Some(1.4826 * calib::median(&mut d)?)
}

/// What a design session's data are worth: runs and reference runs, the reference runs' scatter
/// per objective (the noise every effect of this session is read against - the model weighs a
/// noisy session down by it), runs that counted less (busy machine, forced idle, display or drive
/// state), values the kernel refused, runs thrown away, and power-source interruptions.
fn session_quality(rows: &[Row], d: &Design, rn: &Runner) -> Value {
    let refs: Vec<&Row> = rows.iter().filter(|r| r.cfg.is_empty()).collect();
    // This phase's share of the session-long counters. `refused_values` stays the session's whole list:
    // what the kernel refuses is its state, not the phase's, and progressive sessions design around it.
    let b = &d.q0;
    let parasites: BTreeMap<&str, usize> = rn.parasites.iter()
        .map(|(k, n)| (*k, n.saturating_sub(b.parasites.get(k).copied().unwrap_or(0)))).filter(|(_, n)| *n > 0).collect();
    let noise: Vec<Value> = (0..4).map(|o| robust_sd(&refs.iter().map(|r| r.y[o]).collect::<Vec<_>>()).map_or(Value::Null, |x| json!(round3(x)))).collect();
    let mut quality = json!({"t": now(), "sess": d.sess, "phase": d.phase.name(), "strategy": d.strategy, "runs": d.runs.len(), "refs": refs.len(), "noise": noise,
           "weak": d.runs.iter().filter(|r| r.w < 0.999).count(), "refused": rn.unwritable.len().saturating_sub(b.refused), "dropped": rn.dropped.saturating_sub(b.dropped),
           "refused_values": rn.unwritable.iter().map(|(k, v)| json!([k, v])).collect::<Vec<_>>(),
           "power_waits": rn.power_waits.saturating_sub(b.power_waits), "ended_early": rn.power_lost, "cx": d.meta.cx, "parasites": parasites,
           "preflight_retries": rn.preflight_retries, "preflight_skips": rn.preflight_skips, "preflight_secs": round3(rn.preflight_secs), "seed": d.seed,
           "oom_uncertain": rn.oom_uncertain.get(b.oom_uncertain..).unwrap_or_default()});
    quality["bv"] = json!(calib::bench_version(d.phase));
    // Record effective flag requests, not the GUI environment or a hardware
    // success claim. No paths, arbitrary environment strings or user data.
    quality["feature_flags"] = json!({
        "fast_scan": calibrate_flag("CENTURION_FAST_SCAN"),
        "adaptive_probes": calibrate_flag("CENTURION_ADAPTIVE_PROBES"),
        "io_scoped_cache": calib::scoped_io_enabled(),
        "cold_cache": std::env::var_os("CENTURION_COLD_CACHE").as_deref() == Some(std::ffi::OsStr::new("1")),
        "heat_block_ab": calibrate_flag("CENTURION_HEAT_BLOCK_AB"),
        "dependency_check": calibrate_flag("CENTURION_DEPENDENCY_CHECK"),
        "local_sensitivity": calibrate_flag("CENTURION_LOCAL_SENSITIVITY"),
        "preflight": calibrate_flag("CENTURION_PREFLIGHT"),
        "preflight_strict": calibrate_flag("CENTURION_PREFLIGHT_STRICT"),
        "adaptive_budget": calibrate_flag("CENTURION_ADAPTIVE_BUDGET"),
        "retune_always": calibrate_flag("CENTURION_RETUNE_ALWAYS"),
        "gp_shared_kernel": calibrate_flag("CENTURION_GP_SHARED_KERNEL"),
        "gp_coarse": calibrate_flag("CENTURION_GP_COARSE"),
        "fit_coreset": calibrate_flag("CENTURION_FIT_CORESET"),
        "fit_row_cap_request": std::env::var("CENTURION_FIT_ROW_CAP").ok().and_then(|v| v.parse::<usize>().ok()),
        "par_min_items_request": std::env::var("CENTURION_PAR_MIN_ITEMS").ok().and_then(|v| v.parse::<usize>().ok()),
    });
    quality["fast_runs"] = json!(d.runs.iter().filter(|r| !r.full).count());
    quality["run_telemetry"] = rn.run_history[d.phase.idx()].report();
    if let Some(order) = thermal_order_summary(&d.runs) { quality["thermal_order"] = order; }
    d.record_completion(&mut quality, rn);
    quality
}

fn quality_line(q: &Value) -> String {
    let names = ["latency", "throughput", "power", "memory"];
    let noise: Vec<String> = q["noise"].as_array().into_iter().flatten().zip(names).filter_map(|(x, n)| x.as_f64().map(|v| format!("{n} ±{:.1} %", v * 100.0))).collect();
    let mut s = format!("{} session quality: {} run(s), {} reference run(s){}", q["phase"].as_str().unwrap_or("?"), q["runs"], q["refs"],
                        if noise.is_empty() { String::new() } else { format!("; reference scatter {}", noise.join(", ")) });
    let weak = q["weak"].as_u64().unwrap_or(0);
    if weak > 0 { s.push_str(&format!("; {weak} disturbed run(s) counted less")); }
    let (refused, dropped) = (q["refused"].as_u64().unwrap_or(0), q["dropped"].as_u64().unwrap_or(0));
    if refused > 0 || dropped > 0 { s.push_str(&format!("; {refused} value(s) refused by the kernel, {dropped} run(s) thrown away")); }
    if let Some(p) = q["parasites"].as_object().filter(|p| !p.is_empty()) {
        s.push_str(&format!("; outside activity: {}", p.iter().map(|(k, n)| format!("{n} run(s) {k}")).collect::<Vec<_>>().join(", ")));
    }
    if q["preflight_retries"].as_u64().unwrap_or(0) > 0 { s.push_str(&format!("; {} quiet-gate retries", q["preflight_retries"])); }
    if q["late_skips"].as_u64().unwrap_or(0) > 0 { s.push_str(&format!("; {} run(s) not started: the phase's time was up", q["late_skips"])); }
    if q["overrun_s"].as_f64().unwrap_or(0.0) > 0.5 { s.push_str(&format!("; ended {:.0} s past its time ({:.0} s of the phase went to restoring settings)", q["overrun_s"].as_f64().unwrap_or(0.0), q["restore_s"].as_f64().unwrap_or(0.0))); }
    if let Some(n) = q["oom_uncertain"].as_array().map(Vec::len).filter(|n| *n > 0) { s.push_str(&format!("; {n} uncertain OOM observation(s) (recorded, not blamed on a setting)")); }
    if q["preflight_skips"].as_u64().unwrap_or(0) > 0 { s.push_str(&format!("; {} preflight skips", q["preflight_skips"])); }
    if q["power_waits"].as_u64().unwrap_or(0) > 0 { s.push_str(&format!("; waited {} time(s) for the power source", q["power_waits"])); }
    if let Some(b) = q["baseline_shift"].as_array() {
        let l: Vec<String> = b.iter().map(|x| format!("{} {:+.1} %", x["metric"].as_str().unwrap_or("?"), x["rel"].as_f64().unwrap_or(0.0) * 100.0)).collect();
        s.push_str(&format!("; reference level off its history: {}", l.join(", ")));
    }
    if let Some(n) = q["run_telemetry"]["total"].as_u64().filter(|n|*n>0) {
        s.push_str(&format!("; telemetry: {n} probe(s), {} capped/throttled, {} low-confidence clock", q["run_telemetry"]["limited"], q["run_telemetry"]["low_clock_confidence"]));
        if let Some(last) = q["run_telemetry"]["samples"].as_array().and_then(|v|v.last()) {
            if let Some(ratio) = last["clock_ratio"].as_f64() { s.push_str(&format!("; last clock/reference {ratio:.2}x")); }
            else if let Some(khz) = last["endpoint_khz"].as_f64() { s.push_str(&format!("; last endpoint clock {:.0} MHz (low confidence)",khz/1000.0)); }
            if let Some(w) = last["package_w"].as_f64() { s.push_str(&format!("; last package {w:.1} W")); }
            if let Some(b) = last["budget_start"].as_f64() {s.push_str(&format!("; start budget {:.0}% ({})",b*100.0,last["budget_source"].as_str().unwrap_or("?")));}
        }
    }
    if let Some(o) = q.get("thermal_order") {
        if let (Some(h), Some(c), Some(delta)) = (o["hot_first"].as_u64(), o["cool_first"].as_u64(), o["mean_hot_minus_cool_position"].as_f64()) {
            s.push_str(&format!("; observed mixed thermal segments: {h} hot-first, {c} cool-first, hot-minus-cool mean position {delta:+.2}"));
        }
    }
    if let Some(checks) = q["dependency_control"]["checks"].as_array() {
        s.push_str(&format!("; {} dependency control(s), reference shift: {}", checks.len(), q["dependency_control"]["stale"]));
    }
    if q["ended_early"] == true { s.push_str("; ended early: the power source did not come back"); }
    if let (Some(c), Some(n)) = (q["checks"].as_u64().filter(|c| *c > 0), q["surprises"].as_u64()) { s.push_str(&format!("; {n} of {c} confirmation(s) SURPRISE")); }
    s
}

/// Phases with a testable knob and their share of the time budget (each knob gets a similar number of runs).
fn split(items: &[Item], scale: f64, budget: f64) -> Vec<(Phase, Vec<&Item>, f64)> {
    let mut v: Vec<(Phase, Vec<&Item>, f64)> = Phase::ALL.into_iter()
        .map(|ph| (ph, items.iter().filter(|i| i.phase == ph).collect::<Vec<_>>(), 0.0)).filter(|(_, its, _)| !its.is_empty()).collect();
    let w: Vec<f64> = v.iter().map(|(ph, its, _)| its.len() as f64 * est_secs(*ph, union_benches(*ph, its), scale)).collect();
    let sum: f64 = w.iter().sum();
    for (e, w) in v.iter_mut().zip(&w) { e.2 = if budget.is_finite() { budget * w / sum } else { f64::INFINITY }; }
    v
}

/// Baseline phase floors first, then spend the rest where evidence is sparse
/// relative to factors and typical cost. Use only the active measurement context
/// and power source; a battery run must not make RAPL appear well-covered.
fn split_adaptive<'a>(items: &'a [Item], ctx: &Ctx, budget: f64, cal: &Calibration) -> Vec<(Phase, Vec<&'a Item>, f64)> {
    let mut v = split(items, ctx.scale, budget);
    if !calibrate_flag("CENTURION_ADAPTIVE_BUDGET") || !budget.is_finite() || v.is_empty() { return v; }
    let floors: Vec<f64> = v.iter().map(|(ph, its, _)| 12.0 * est_secs(*ph, union_benches(*ph, its), ctx.scale).max(1.0)).collect();
    let needed: f64 = floors.iter().sum();
    if budget <= needed { return v; }
    let remaining = budget - needed;
    let scores: Vec<f64> = v.iter().map(|(ph, its, _)| {
        let evidence = cal.rows.iter().filter(|r| covers(r, *ph, &ctx.cx, ctx.battery)).map(|r| cal.row_say(r)).sum::<f64>();
        // What a run of this phase really took in this context (`run_cost_hint`), not the estimate alone.
        let cost = run_cost_hint(cal, *ph, &ctx.cx, est_secs(*ph, union_benches(*ph, its), ctx.scale).max(1.0));
        // An additional useful run buys less information once factor coverage is good.
        (its.len() as f64).sqrt() * cost.sqrt() / (1.0 + evidence / (its.len() * 4).max(1) as f64).sqrt()
    }).collect();
    let sum = scores.iter().sum::<f64>().max(f64::EPSILON);
    for ((e, floor), score) in v.iter_mut().zip(floors).zip(scores) { e.2 = floor + remaining * score / sum; }
    v
}

/// Whether a row counts as design coverage of `phase` in this session's frame (the design's `prior`,
/// the adaptive budget split): the same phase and measurement context, the session's power source
/// (except IO), the benchmark set the phase measures now (an IO row of the other cache protocol or an
/// older set is no coverage of this one - the model leaves those out too), a designed run (field
/// sessions are kept apart) and an objective the design is about: a power-only row (a shortened
/// fast-scan run, or one without its sensor) covers no latency or throughput. Raw counts used to make
/// a hundred unusable IO rows shrink the new protocol's first design and its share of the time.
fn covers(r: &Row, phase: Phase, cx: &str, battery: bool) -> bool {
    let src = if battery || phase == Phase::Dev { calib::PowerSrc::Battery } else { calib::PowerSrc::Rapl };
    r.phase == phase && r.cx == cx && !r.field && r.bv == calib::bench_version(phase) && (phase == Phase::Io || r.src == src)
        && match phase {
            Phase::Dev => r.y[2].is_finite(),
            Phase::Io => r.y.iter().any(|y| y.is_finite()),
            Phase::Idle | Phase::Load => [0, 1, 3].iter().any(|&o| r.y[o].is_finite()),
        }
}

/// The phase split with at most `most` seconds of storage; 0 leaves that phase out (no temperature
/// sensor, today's write limit used up). What it gives up of a finite budget goes to the other
/// phases in proportion to theirs.
fn limit_io(mut v: Vec<(Phase, Vec<&Item>, f64)>, most: f64) -> Vec<(Phase, Vec<&Item>, f64)> {
    let Some(i) = v.iter().position(|e| e.0 == Phase::Io && (e.2 > most || most <= 0.0)) else { return v };
    let freed = v[i].2 - most;
    if most > 0.0 { if freed.is_finite() { v[i].2 = most; } } else { v.remove(i); }
    let sum: f64 = v.iter().filter(|e| e.0 != Phase::Io).map(|e| e.2).sum();
    if freed.is_finite() && sum.is_finite() && sum > 0.0 { for e in v.iter_mut().filter(|e| e.0 != Phase::Io) { e.2 += freed * e.2 / sum; } }
    v
}

/// The phase that takes over `left` seconds the storage phase could not use: the one with the largest
/// share, when a whole small design (12 runs) of it fits.
fn after_io(phases: &[(Phase, Vec<&Item>, f64)], left: f64, scale: f64) -> Option<usize> {
    if !left.is_finite() { return None; }
    phases.iter().enumerate().filter(|(_, (ph, its, _))| *ph != Phase::Io && left >= 12.0 * est_secs(*ph, union_benches(*ph, its), scale).max(1.0))
        .max_by(|a, b| a.1.2.total_cmp(&b.1.2)).map(|(i, _)| i)
}

/// Share of a phase's time for the switches (`calib::SWITCH_KEYS`), which take a run of their own each.
const SWITCH_SHARE: f64 = 0.15;

/// The switches' runs: each value alone, the least measured first, a reference after every third. They stand next to the
/// space-filling runs and share the session's references. Within `share` of the phase's time, but one at least;
/// a value with `BASE_RUNS` runs waits until a session has nothing else to measure (`share` 1).
fn switch_runs(d: &mut Design, cal: &mut Calibration, rn: &mut Runner, its: &[&Item], share: f64) -> Result<(), PhaseError> {
    let t = Instant::now();
    let (mut done, mut round) = (0, 0);
    loop {
        let todo = switch_order(cal, d.phase, its, share >= 1.0);
        let before = done;
        for cfg in todo {
            if cal.avoid_cfg(&cfg) || rn.refused(&cfg) { continue; }
            if done > 0 && d.secs.is_finite() && t.elapsed().as_secs_f64() > d.secs * share { return Ok(()); }
            let kept = d.runs.len();
            d.exec(cal, rn, &cfg, true)?;
            if d.runs.len() == kept { continue; }
            done += 1;
            if done % 3 == 0 { d.exec(cal, rn, &Cfg::new(), false)?; }
        }
        round += 1;
        if share < 1.0 || done == before || round >= BASE_RUNS as usize { return Ok(()); }
    }
}

/// Every value of the switches as a configuration of its own, the least measured first.
fn switch_order(cal: &Calibration, phase: Phase, its: &[&Item], all: bool) -> Vec<Cfg> {
    let runs = need::value_runs(cal, phase);
    let mut v: Vec<(f64, Cfg)> = its.iter().filter(|i| calib::switch_key(&i.key)).flat_map(|i| i.values.iter().map(|x| (i.key.as_str(), x.as_str())))
        .map(|(k, x)| (runs.get(&(k, x)).copied().unwrap_or(0.0), vec![(k.to_owned(), x.to_owned())]))
        .filter(|(n, _)| all || *n < BASE_RUNS).collect();
    v.sort_by(|a, b| a.0.total_cmp(&b.0));
    v.into_iter().map(|(_, c)| c).collect()
}

/// What a design combines: every setting but the switches.
fn mixed_factors(its: &[&Item]) -> Vec<Factor> { let mut f = phase_factors(its); f.retain(|f| !calib::switch_key(&f.key)); f }

fn phase_factors(its: &[&Item]) -> Vec<Factor> { its.iter().map(|i| Factor { key: i.key.clone(), reference: i.reference.clone(), values: i.values.clone() }).collect() }

/// One design session over every phase. Returns false when the session's power source went away
/// and did not come back (the caller ends; the boot calibration waits for it and resumes).
fn design_main(cal: &mut Calibration, items: &[Item], ctx: &Ctx, rate: u64, ram: u64, kernel: &str, budget: f64, dp: &Depth, progressive: bool, seed: u64, explicit_seed: bool, confirm: bool,
               incomplete: &mut Vec<String>) -> Result<bool, String> {
    let refs: BTreeMap<String, String> = items.iter().map(|i| (i.key.clone(), i.reference.clone())).collect();
    for (k, r) in &refs {
        // References are kept per measurement context: a knob whose live value follows the power
        // context (EPP under another profile) has another reference there, and each session's rows are
        // read against their own. Only a move inside the same context (a new kernel default) re-codes
        // that context's earlier rows: they ran with the knob at the old reference, which becomes one
        // more level of it (rows that set the new reference now leave the knob alone).
        if let Some(old) = cal.set_reference(k, &ctx.cx, r) {
            eprintln!("{k}: reference changed in this context ({old} -> {r}): its earlier design rows are re-coded against the new reference");
        }
    }
    // No storage run is ever started on a drive whose temperature cannot be read (`Runner::run`): the
    // phase used to be planned all the same, every one of its runs was skipped, and it spent its share
    // of the session - without end under --all - on nothing.
    let io_ok = ctx.disk.as_deref().map_or(true, |d| bench::disk_temp_c(d).is_some());
    if !io_ok && items.iter().any(|i| i.phase == Phase::Io) {
        eprintln!("storage phase skipped: {} has no readable temperature sensor (NVMe hwmon, or the drivetemp module for a SATA drive) and no storage run starts without one; its time goes to the other phases",
                  ctx.disk.as_deref().unwrap_or("the drive"));
    }
    let mut rn = Runner::new(ctx, rate, ram);
    rn.io_legacy = cal.io_days.clone();
    let mut phases = split_adaptive(items, ctx, budget, cal);
    if !io_ok { phases = limit_io(phases, 0.0); }
    // The daily write limit is part of the plan: storage gets the time its remaining runs take, the other
    // phases the rest. It used to be met in the middle of the phase, which ended the whole calibration as failed.
    let mut write_limited = false;
    if let Some((_, its, secs)) = phases.iter().find(|e| e.0 == Phase::Io) {
        let cost = run_cost_hint(cal, Phase::Io, &ctx.cx, est_secs(Phase::Io, union_benches(Phase::Io, its), ctx.scale).max(1.0));
        let runs = rn.io_left();
        let most = if runs < IO_MIN_RUNS { 0.0 } else { runs as f64 * cost };
        if *secs > most {
            write_limited = true;
            let used = io_used(rn.io_written_today(), ctx.io_budget);
            if most > 0.0 { eprintln!("daily write limit: {used} written today, room for {runs} storage run(s); the other phases get the rest of the time"); }
            else { eprintln!("daily write limit: {used} written today, too little left for a storage phase; its time goes to the other phases"); }
            centurion_helpers::caljob::write_limited();
            phases = limit_io(phases, most);
        }
    }
    if phases.is_empty() && write_limited {
        let why = format!("today's disk write limit is used up ({} written) and only storage settings were chosen: choose other groups too, raise the limit, or go on tomorrow", io_used(rn.io_written_today(), ctx.io_budget));
        // A later session of the same calibration: the earlier ones measured what the limit allowed.
        if centurion_helpers::caljob::managed_child() && centurion_helpers::caljob::session_number() <= 1 { return Err(why); }
        eprintln!("{why}"); return Ok(true);
    }
    if phases.is_empty() {
        let why = "nothing to measure: none of the chosen settings can be tested on this machine now";
        if centurion_helpers::caljob::managed_child() { return Err(why.into()); }
        eprintln!("{why}"); return Ok(true);
    }
    let mut phase_errors = Vec::new();
    let mut queue: std::collections::VecDeque<(usize, f64)> = phases.iter().enumerate().map(|(i, p)| (i, p.2)).collect();
    while let Some((i, secs)) = queue.pop_front() {
        let (ph, its, _) = &phases[i];
        let began = Instant::now();
        if STOP.load(Ordering::SeqCst) { break; }
        centurion_helpers::caljob::phase(ph.name());
        let pdp = if progressive {
            let p = progress(cal, *ph, &mixed_factors(its));
            eprintln!("\n{}: progressive stage {:?} - {}\n  log: {}", ph.name(), p.stage(), p.stage().what(), p.line());
            let sr = surprise_rate(cal, *ph);
            let surprising = sr.is_some_and(|r| r > SURPRISE_HIGH);
            if surprising { eprintln!("{}: {:.0} % of the recent confirmations were SURPRISES: this session chases doubt first", ph.name(), sr.unwrap_or(0.0) * 100.0); }
            Depth::progressive(p.stage(), its.len(), p.polish, surprising)
        } else { *dp };
        if let Err(e) = design_phase(cal, &mut rn, *ph, its, secs, &pdp, kernel, seed, explicit_seed, confirm, &refs) {
            eprintln!("\n{e}");
            phase_errors.push((*ph, e));
            if STOP.load(Ordering::SeqCst) || rn.power_lost || rn.shifted || !rn.j.entries.is_empty() { break; }
        }
        // The write limit ended storage before its time: runs that wrote more than expected.
        if *ph == Phase::Io && rn.io_limited {
            centurion_helpers::caljob::write_limited();
            let left = secs - began.elapsed().as_secs_f64();
            if let Some(next) = after_io(&phases, left, ctx.scale) {
                eprintln!("\ndaily write limit reached ({} written today): the remaining {:.0} min go to the {} phase", io_used(rn.io_written_today(), ctx.io_budget), left / 60.0, phases[next].0.name());
                queue.push_back((next, left));
            }
        }
    }
    // Keeps the in-flight record when a value could not be put back (it is still in effect).
    centurion_helpers::caljob::phase("restoring");
    let restore_error = rn.restore_settled().err();
    if let Some(b) = rn.ballast.take() { b.stop(); }
    if let Some(e) = restore_error { return Err(e.text); }
    let ended = after_final_restore(&phase_errors);
    for (line, _) in ended.iter().zip(&phase_errors).filter(|(_, (_, e))| e.why == Ended::RestoreIncomplete) { eprintln!("\n{line}"); }
    cal.prune_contexts(&ctx.cx);
    if rn.gate_s >= 10.0 { eprintln!("\nwaited {:.0} s in all for the die (and the drive in the IO phase) to cool back to its starting temperature between runs", rn.gate_s); }
    // Everything is restored here: a signature that cannot be stored is a failed session, not a success.
    save(cal).map_err(|e| format!("{e}: the {} design run(s) of this session were measured but are not stored", cal.rows.len()))?;
    eprintln!();
    if STOP.load(Ordering::SeqCst) { println!("interrupted: measured runs are saved, everything is restored"); }
    for ph in Phase::ALL {
        let its: Vec<&Item> = items.iter().filter(|i| i.phase == ph).collect();
        let Some(pf) = cal.phase_fit(ph) else { continue };
        let factors = mixed_factors(&its);
        if factors.is_empty() { continue; }
        let Some(an) = analyse(goal_models(&pf.set.space, &pf.fits, ph), ph, &factors, &cal.unsafe_sets, 0, dp.pairs, dp.crowd, &mut Rng::new(seed), &cal.ctx_cfg(ph, &ctx.cx),
                               &Choice { cost: &|_| 1.0, heat: false, local_sensitivity: false, at: SEARCH_AT, own: None, by: BATCH_BY }) else { continue };
        println!("{}: {} run(s), model R² {:.2}, 90 % interval coverage {:.0} %, decision doubt {:.2}, interactions up to {}", ph.name(),
                 pf.set.nrows(), an.r2, an.cover * 100.0, an.risk, if pf.set.space.order >= 3 { "triples" } else { "pairs" });
        for (g, cfg, mu, sd) in &an.optima { println!("  {:<30} {} change(s), predicted {:+.3} ± {:.3}", g.label(), cfg.len(), mu, sd); }
        if let Some(m) = cal.phase_model(ph, [1.0; 4]) { report_interactions(&m, 5, "  "); }
    }
    if progressive {
        for (ph, its, _) in &phases {
            let p = progress(cal, *ph, &mixed_factors(its));
            println!("{}: next lean session: stage {:?} ({})", ph.name(), p.stage(), p.line());
        }
    }
    println!("signature: {} design run(s) stored. `centurion-calibrate --show` for effects and interactions; run again to add evidence.", cal.rows.len());
    println!("autotune decides all calibrated knobs jointly from it on its next run (GUI Autotune or centurion-autotune <goal>).");
    if rn.power_lost { println!("the session ended early: its power source went away (the measured runs are kept)"); }
    if centurion_helpers::caljob::managed_child() && !rn.power_lost && !STOP.load(Ordering::SeqCst) {
        incomplete.extend(ended);
    }
    Ok(!rn.power_lost)
}

fn show_model(c: &Calibration) {
    if c.rows.is_empty() { return; }
    println!("\nexperiment log: {} run(s), {} unsafe combination(s)", c.rows.len(), c.unsafe_sets.len());
    for ph in Phase::ALL {
        let Some(m) = c.phase_model(ph, [1.0; 4]) else { continue };
        println!("  {:<5} {} knob(s), {} run(s), noise {:.3}, model R² {:.2}, 90 % interval coverage {:.0} %{}, interactions up to {}", ph.name(),
                 m.space.factors.len(), m.nobs(), m.noise(), m.r2(), m.cover90() * 100.0,
                 if m.loso_r2().is_finite() { format!(" (leave-one-session-out: R² {:.2}, {:.0} %)", m.loso_r2(), m.loso_cover() * 100.0) } else { String::new() },
                 if m.space.order >= 3 { "triples" } else { "pairs" });
        report_interactions(&m, 8, "        ");
    }
}

fn pct(x: Option<f64>) -> String { x.map_or("    n/a".into(), |v| format!("{:+6.1}%", v * 100.0)) }

fn show(c: &Calibration) {
    let fp = &c.fingerprint;
    println!("signature of {} · {} · {} MiB · BIOS {}\npower {}\n", fp.product, fp.cpu, fp.ram_mib, fp.bios,
             if c.on_battery { "last measured on battery (whole machine)" } else { "measured on AC (RAPL: CPU package only)" });
    let spread = c.env_spread();
    if !spread.is_empty() {
        let l: Vec<String> = spread.iter().map(|(w, n)| format!("{n} run(s) x{w:.2}")).collect();
        println!("environments: {} session(s) in {} environment(s); from another BIOS/microcode/boot parameters: {}\n", c.sess_env.len(), c.envs.len(), l.join(", "));
    }
    println!("  {:<30} {:<24} {:<5} {:>8} {:>8} {:>8} {:>8} {:>5}", "knob", "value vs ref", "phase", "latency", "thruput", "power", "memory", "n");
    for (k, gs) in &c.keys {
        for g in gs {
            for (v, s) in &g.values {
                for ph in Phase::ALL {
                    let Some(m) = c.get_phase(k, &g.reference, v, ph) else { continue };
                    println!("  {k:<30} {:<24} {:<5} {} {} {} {} {:>5.1}{}", format!("{v} vs {}", g.reference),
                             ph.name(), pct(m.lat), pct(m.thr), pct(m.pwr), pct(m.mem), m.n,
                             if s.unsafe_ { "  UNSAFE (OOM kill)" } else { "" });
                }
            }
        }
    }
    for (what, w) in c.wifi.iter().map(|w| ("Wi-Fi power save", w)).chain(c.wifi_rows.iter().map(|(k, w)| (k.as_str(), w))) {
        let ms = |k: &str, i: usize| w[k][i].as_f64().unwrap_or(f64::NAN);
        println!("\n{what} ({}): gateway answers typical / 9 of 10 within {:.1} / {:.1} ms with the sleep, {:.1} / {:.1} ms without",
                 w["adapter"].as_str().unwrap_or("?"), ms("on_ms", 0), ms("on_ms", 1), ms("off_ms", 0), ms("off_ms", 1));
    }
    show_model(c);
    let ev = c.evidence_lines();
    if !ev.is_empty() { println!("\nwhat the model rests on:"); for l in ev { println!("  {l}"); } }
    if !c.quality.is_empty() {
        println!("\nlast sessions:");
        for q in c.quality.iter().rev().take(8).rev() { println!("  {}", quality_line(q)); }
    }
    if let Some((n, cov, pit)) = c.predcheck_summary(50) {
        println!("\npredictions vs measurements (last {n} confirmation/verify checks): {:.0} % inside ±2 sd (≈95 % if honest); PIT {:?} (flat = calibrated, U = too narrow)",
                 cov * 100.0, pit);
    }
    if let Some((z, n)) = c.predcheck_optimism(50) {
        println!("  the predictions run optimistic: over {n} confirmed session phase(s) the measured gain fell {:.1} sd short of the predicted one on average", -z);
    }
}

/// Starts the guard: a process of its own session that waits for this one to end. The pipe it reads is held open by
/// this process alone (close-on-exec), so it closes however the process ends, SIGKILL included.
fn start_guard() -> Result<(), String> {
    use std::os::unix::process::CommandExt;
    let mut c = std::process::Command::new("/proc/self/exe");
    c.arg("__guard").env_remove("CENTURION_CALIBRATE_RUN_ID").env_remove("CENTURION_CALIBRATE_OWNER").stdin(std::process::Stdio::piped()).stdout(std::process::Stdio::null()).stderr(std::process::Stdio::null());
    unsafe { c.pre_exec(|| if libc::setsid() < 0 { Err(std::io::Error::last_os_error()) } else { Ok(()) }); }
    let mut child = c.spawn().map_err(|e| format!("the guard that restores after a kill did not start: {e}"))?;
    std::mem::forget(child.stdin.take());
    Ok(())
}

/// Puts back what the calibration left changed when it ended without doing so itself. Tried for 20 s: the killed process
/// may still hold its lock for a moment.
fn guard_main() {
    unsafe { for s in [libc::SIGINT, libc::SIGTERM, libc::SIGHUP, libc::SIGQUIT] { libc::signal(s, libc::SIG_IGN); } }
    let _ = std::io::copy(&mut std::io::stdin().lock(), &mut std::io::sink());
    for _ in 0..20 {
        if !recovery_left() { return; }
        let done = std::process::Command::new("/proc/self/exe").arg("--restore").stdin(std::process::Stdio::null()).stdout(std::process::Stdio::null())
            .stderr(std::process::Stdio::null()).status();
        if done.is_ok_and(|s| s.success()) { return; }
        std::thread::sleep(Duration::from_secs(1));
    }
}

/// Shared with tune-helper, also held by manual recovery and field import.
fn calibration_lock() -> Result<std::fs::File, String> {
    use std::os::unix::fs::MetadataExt;
    use std::os::unix::io::AsRawFd;
    centurion_helpers::secure_dir("/run/centurion")?;
    centurion_helpers::secure_dir("/run/centurion/tune")?;
    let lock = std::fs::OpenOptions::new().create(true).truncate(false).read(true).write(true).mode(0o600)
        .custom_flags(libc::O_NOFOLLOW | libc::O_CLOEXEC | libc::O_NONBLOCK).open(TUNE_LOCK).map_err(|e| e.to_string())?;
    let m = lock.metadata().map_err(|e| e.to_string())?;
    if !m.is_file() || m.uid() != 0 || m.mode() & 0o022 != 0 { return Err("unsafe calibration lock file".into()); }
    if unsafe { libc::flock(lock.as_raw_fd(), libc::LOCK_EX | libc::LOCK_NB) } != 0 { return Err("Centurion is applying something; try again".into()); }
    lock.set_len(0).map_err(|e| e.to_string())?;
    (&lock).write_all(format!("calibrate {}\n", std::process::id()).as_bytes()).map_err(|e| e.to_string())?;
    Ok(lock)
}

fn main() {
    let args: Vec<String> = std::env::args().skip(1).collect();
    // Disposable children: no machine checks, just measure / hold memory.
    if args.first().map(String::as_str) == Some("__probe") {
        println!("{}", bench::probe_main(args.get(1).and_then(|s| s.parse().ok()).unwrap_or(512)));
        return;
    }
    if args.first().map(String::as_str) == Some("__collapse") {
        println!("{}", bench::collapse_main());
        return;
    }
    if args.first().map(String::as_str) == Some("__job") {
        bench::job_main(args.get(1).and_then(|s| s.parse().ok()).unwrap_or(1_000_000));
        return;
    }
    if args.first().map(String::as_str) == Some("__guard") { guard_main(); return; }
    if args.first().map(String::as_str) == Some("__ballast") {
        let n = |i: usize, d: u64| args.get(i).and_then(|s| s.parse().ok()).unwrap_or(d);
        bench::ballast_main(n(1, 0) as usize, n(2, 1) as usize, n(3, 1024), n(4, 0) == 1);
    }
    // A managed Stop can arrive during initialization, before the normal
    // signal setup; install handlers before any hardware change.
    if centurion_helpers::caljob::managed_child() {
        catch_stop_signals();
    }
    centurion_helpers::init();
    if centurion_helpers::caljob::managed_child() && STOP.load(Ordering::SeqCst) { std::process::exit(centurion_helpers::caljob::INTERRUPTED); }
    if args.first().map(String::as_str) == Some("--managed-supervisor") {
        if args.len() != 2 { die("invalid supervisor request"); }
        match centurion_helpers::caljob::supervise(&args[1]) {
            Ok(code) => std::process::exit(code),
            Err(e) => die(&e),
        }
    }
    let flag = |f: &str| args.iter().any(|a| a == f);
    let opt = |f: &str| args.iter().position(|a| a == f).and_then(|i| args.get(i + 1)).cloned();
    let margin = if flag("--measured-margin") {
        opt("--measured-margin").and_then(|v| v.parse::<f64>().ok()).filter(|v| valid_margin(*v))
            .unwrap_or_else(|| die("--measured-margin requires a finite number from 0.001 to 0.200"))
    } else { JOINT_MARGIN };
    let race = if flag("--verify-race") {
        if centurion_helpers::caljob::managed_child() { die("preset race is not a managed verification option"); }
        Some(race_options(&args).unwrap_or_else(|e| die(&e)))
    } else { None };
    if flag("--json") && ["--show", "--list", "--verify-history", "--parked"].iter().filter(|f| flag(f)).count() != 1 {
        die("--json requires exactly one read-only command: --show, --list, --parked or --verify-history");
    }
    if flag("--verify-history") && !flag("--json") { die("--verify-history requires --json"); }
    if flag("--status") {
        let mut status: Value = serde_json::from_str(&boot_status()).ok().filter(Value::is_object)
            .unwrap_or_else(|| json!({"state": "none"}));
        status["immediate"] = centurion_helpers::caljob::status();
        status["masked_battery_power_rows"] = json!(Calibration::load().map_or(0, |c| c.masked_battery_power_rows));
        println!("{status}");
        return;
    }
    // The signature must be loaded AFTER acquiring the lock, not before. Read-only
    // commands and the boot supervisor never hold a lock across a child run.
    let _lock = if flag("--show") || flag("--list") || flag("--parked") || flag("--verify-history") || (!flag("--restore") && ["--boot-run", "--schedule-boot", "--cancel-boot"].iter().any(|f| flag(f))) {
        None
    } else {
        if unsafe { libc::geteuid() } != 0 { die("needs root (sudo centurion-calibrate)"); }
        Some(calibration_lock().unwrap_or_else(|e| die(&e)))
    };
    // What is on disk decides what a session may do with the file: another machine's signature is set
    // aside, a damaged one too (continuing from its backup when that is this machine's) - before, a
    // damaged file read as "other hardware" and the calibration silently started from nothing.
    let loaded = calib::Calibration::load_checked();
    let (signature_status, signature_reason) = report::signature_state(&loaded);
    if flag("--verify-history") || (flag("--show") && flag("--json")) {
        let empty=Calibration::default();
        let c=match &loaded {calib::Loaded::Ok(c)|calib::Loaded::FromBackup(c,_)=>c,_=>&empty};
        let data = if flag("--verify-history") { report::verify_data(c,signature_status,signature_reason) }
                   else { report::show_data(c,signature_status,signature_reason) };
        println!("{data}");
        return;
    }
    let (mut cal, prior) = match loaded {
        calib::Loaded::Ok(c) => (c, Prior::Kept),
        calib::Loaded::Missing => (Calibration::new(calib::Fingerprint::current()), Prior::Kept),
        calib::Loaded::OtherHardware => (Calibration::new(calib::Fingerprint::current()), Prior::SetAside("other")),
        calib::Loaded::FromBackup(c, why) => { eprintln!("signature damaged ({why}): continuing from its backup ({})", calib::BACKUP); (c, Prior::SetAside("damaged")) }
        calib::Loaded::Damaged(why) => { eprintln!("signature damaged ({why}) and no usable backup: a new one starts (the damaged file is kept)"); (Calibration::new(calib::Fingerprint::current()), Prior::SetAside("damaged")) }
    };
    if flag("--show") {
        if nothing_measured(&cal) { println!("no signature yet (sudo centurion-calibrate)"); } else { show(&cal); }
        return;
    }
    let thorough = flag("--thorough");
    let (rounds, scale) = if thorough { (2, 1.6) } else { (1, 1.0) };
    let mut only: Option<Vec<String>> = opt("--only").map(|s| s.split(',').map(str::to_owned).collect());
    if flag("--groups") {
        let groups = opt("--groups").unwrap_or_default();
        if let Some(bad) = groups.split(',').find(|g| !calib::GROUPS.contains(g)) { die(&format!("--groups: unknown group \"{bad}\" (one or more of {})", calib::GROUPS.join(", "))); }
        only.get_or_insert_with(Vec::new).extend(groups.split(',').map(|g| format!("group:{g}")));
    }
    let phase = opt("--phase").unwrap_or_else(|| "both".into());
    if phase != "both" && !phase.split(',').all(|p| Phase::ALL.iter().any(|ph| ph.name() == p)) { die("--phase: both, or one or more of idle, load, io, dev"); }
    // Every numeric option is read here, before anything is locked or held: a bad value ends the run
    // through die(), which skips the teardown.
    let verify_weights: Value = if flag("--verify-weights") {
        opt("--verify-weights").and_then(|s| serde_json::from_str::<Value>(&s).ok())
            .filter(|v| v.as_object().is_some_and(|o| o.iter().all(|(k, x)| Weights::KEYS.contains(&k.as_str()) && x.is_number())))
            .unwrap_or_else(|| die("--verify-weights expects a JSON object of numeric autotune weights"))
    } else { json!({}) };
    let own_weights: Option<Weights> = flag("--own-weights").then(|| {
        let v = opt("--own-weights").and_then(|s| serde_json::from_str::<Value>(&s).ok()).filter(centurion_helpers::caljob::valid_weights)
            .unwrap_or_else(|| die("--own-weights expects a JSON object of autotune weights (0..3)"));
        let goal = opt("--goal").and_then(|g| Goal::ALL.into_iter().find(|x| x.key() == g)).unwrap_or_else(|| die("--own-weights needs --goal"));
        Weights::for_goal(goal).with_overrides(&v)
    });
    let budget_min: Option<f64> = num(&args, "--budget");
    let budget = if flag("--all") { f64::INFINITY } else { budget_secs(budget_min.unwrap_or(15.0)).unwrap_or_else(|e| die(&e)) };
    let (sessions, rounds_max, seed, secs): (Option<u64>, Option<usize>, Option<u64>, Option<u64>) =
        (num(&args, "--sessions"), num(&args, "--rounds"), num(&args, "--seed"), num(&args, "--secs"));
    let io_budget_gib: f64 = num(&args, "--io-budget").unwrap_or(IO_BUDGET_GIB);
    let io_budget = io_budget_bytes(io_budget_gib).unwrap_or_else(|e| die(&e));
    let ram = bench::meminfo_kb("MemTotal:").unwrap_or(0) * 1024;
    // The storage suite's disk: --dir, else the first of these on a local disk (not tmpfs).
    let dir = opt("--dir").unwrap_or_else(|| ["/var/tmp", "/var/cache", "/home", "/"].iter()
        .find(|d| bench::disk_of(d).is_ok()).unwrap_or(&"/var/tmp").to_string());
    let disk = bench::disk_of(&dir);
    let battery_now = bench::power_source() == "battery";
    // The scheduler's knobs live there; a run on a system that does not mount it would leave them all out.
    if !flag("--list") && unsafe { libc::geteuid() } == 0 { tune::ensure_debugfs(); }
    let (items, skipped) = plan(rounds, scale, ram, &only, &phase, &cal, &dir, &disk, battery_now, margin);
    if flag("--parked") {
        let d = if flag("--verdicts") {
            cal.use_fit_store();
            let judged = park::judge(&cal, &items, &report::live_context(&cal), own_weights, margin);
            cal.save_fit_store();
            park::data(&cal, signature_status, Some(&judged), margin)
        } else { park::data(&cal, signature_status, None, margin) };
        if flag("--json") { println!("{d}"); } else { park::print(&d); }
        return;
    }
    if flag("--park") || flag("--unpark") {
        // Without a signature of this machine there is nothing to change in; a session sets the other file aside.
        if matches!(prior, Prior::SetAside(_)) { die("the stored signature is not this machine's or is damaged: run a calibration first"); }
        let keys = |f: &str| opt(f).filter(|s| !s.starts_with('-')).unwrap_or_else(|| die(&format!("{f} KEY[,KEY]"))).split(',').map(str::to_owned).collect::<Vec<_>>();
        let done = if flag("--park") { park::by_user(&mut cal, &keys("--park"), &items, now()) } else { park::take_back(&mut cal, &keys("--unpark"), now()) };
        if let Err(e) = done.and_then(|()| save(&cal)) { die(&e); }
        park::print(&park::data(&cal, signature_status, None, margin));
        return;
    }
    let total_secs: f64 = items.iter().map(|i| i.secs).sum();
    let depth_opt = opt("--depth");
    if let Some(d) = &depth_opt { if !["lean", "deep", "max"].contains(&d.as_str()) { die("--depth: lean, deep or max"); } }
    let nf = Phase::ALL.iter().map(|ph| items.iter().filter(|i| i.phase == *ph).count()).max().unwrap_or(0);
    let dp = Depth::pick(budget / 60.0, nf, depth_opt.as_deref());
    // Short sessions without an explicit depth build on each other (see Stage).
    let progressive = depth_opt.is_none() && dp.name == "lean";
    if flag("--list") {
        if flag("--json") {
            println!("{}",report::plan_data(&cal,&items,&skipped,scale,budget,&dp,progressive,flag("--oat"),&dir,&disk,signature_status,flag("--need")));
            return;
        }
        for i in &items {
            println!("  {:<5} {:<30} ref {:<20} try {:<40} ~{:>4.0} s  measured {:.1}x", i.phase.name(),
                     i.key, i.reference, i.values.join(","), i.secs, cal.coverage_for(&i.key, i.phase, calib::bench_version(i.phase)));
        }
        if flag("--oat") {
            println!("\n{} measurements, ~{:.0} min in total; not tested:", items.len(), total_secs / 60.0);
        } else {
            println!();
            if progressive {
                for (ph, its, _) in split(&items, scale, budget) {
                    let p = progress(&cal, ph, &mixed_factors(&its));
                    let d = Depth::progressive(p.stage(), its.len(), p.polish, surprise_rate(&cal, ph).is_some_and(|r| r > SURPRISE_HIGH));
                    println!("  {:<5} progressive stage {:?} ({}): {}\n        log: {}", ph.name(), p.stage(), d.name, p.stage().what(), p.line());
                }
                println!("  (lean sessions build on each other; --depth lean runs the fixed lean shape)");
            }
            if !progressive { println!("depth {}: space-filling {:.0} % of the runs ({:.0} % inside one cluster, {}-{} changes elsewhere{}), batches of {}, {} confirmation run(s) per optimum{}{}",
                     dp.name, dp.init * 100.0, dp.mix.cluster * 100.0, dp.mix.spread_k.0, dp.mix.spread_k.1,
                     if dp.mix.crowd > 0.0 { format!(", {:.0} % crowded with {}-{}", dp.mix.crowd * 100.0, dp.mix.crowd_k.0, dp.mix.crowd_k.1) } else { String::new() },
                     dp.batch, dp.reps, if dp.pairs > 0 { format!(", up to {} doubtful interactions chased", dp.pairs) } else { String::new() },
                     if dp.ladder > 0 { format!(", up to {} dose refinements", dp.ladder) } else { String::new() }); }
            for (ph, its, secs) in split(&items, scale, budget) {
                let cost = est_secs(ph, union_benches(ph, &its), scale).max(1.0);
                let logged = cal.rows.iter().filter(|r| r.phase == ph).count();
                println!("  {:<5} {} knob(s), ~{:.0} s per run, up to {} runs in {:.0} min ({} logged; interactions: all pairs, all triples from {} runs)", ph.name(), its.len(), cost,
                         ((secs / cost) as usize).clamp(12, dp.cap), secs.min(1e6) / 60.0, logged,
                         150.max(4 * its.len()));
            }
            match &disk { Ok(d) => println!("storage suite on {dir} ({d}); --dir PATH measures another disk"), Err(e) => println!("storage suite off: {e}") }
            println!("sequential design: every run changes several knobs; the runs stop early once the decisions are settled. Not tested:");
        }
        for (k, w) in &skipped { println!("  {k:<32} {w}"); }
        return;
    }
    if unsafe { libc::geteuid() } != 0 { die("needs root (sudo centurion-calibrate)"); }
    if flag("--restore") {
        if centurion_helpers::calibration_hold().is_some() { die("live calibration hold: stop it before manual recovery"); }
        let mut j = Journal::load().unwrap_or_else(|e| die(&e));
        let (n, wifi) = (j.entries.len(), centurion_helpers::calctx::recovery_exists(WIFI_JOURNAL));
        let errs = restore_all(&mut j);
        let left = j.entries.len();
        println!("restored {} of {n} file(s)", n - left);
        if left > 0 && flag("--drop") {
            std::fs::remove_file(JOURNAL).unwrap_or_else(|e| die(&format!("journal: {e}")));
            println!("{left} original(s) explicitly dropped; live values may remain changed");
        } else if left > 0 { eprintln!("{left} original(s) retained; run --restore again"); }
        if wifi && !centurion_helpers::calctx::recovery_exists(WIFI_JOURNAL) { println!("the interrupted Wi-Fi probe is cleaned up"); }
        else if wifi && flag("--drop") {
            std::fs::remove_file(WIFI_JOURNAL).unwrap_or_else(|e| die(&format!("Wi-Fi journal: {e}")));
            println!("the Wi-Fi adapter's record explicitly dropped; Wi-Fi may stay off until the next start of the computer");
        }
        if !errs.is_empty() { die(&format!("restoration incomplete: {}", errs.join("; "))); }
        centurion_helpers::stability::inflight_clear();
        if centurion_helpers::calibration_hold().is_none() { let _ = std::fs::remove_file(centurion_helpers::CALIBRATION_HOLD); centurion_helpers::stability::record_calibration(false); }
        return;
    }
    if flag("--schedule-boot") || flag("--cancel-boot") {
        let user = std::env::var("SUDO_USER").ok().filter(|u| !u.is_empty() && u != "root");
        match centurion_helpers::calctx::schedule_boot(!flag("--cancel-boot"), sessions.unwrap_or(2),
                            budget_min.unwrap_or(15.0), opt("--scene").as_deref(), user.as_deref(), &json!({"measured_margin": margin})) {
            Ok(m) => println!("{m}"),
            Err(e) => die(&e),
        }
        return;
    }
    if flag("--boot-run") { std::process::exit(boot_run()); }
    if !Journal::load().unwrap_or_else(|e| die(&e)).entries.is_empty()
        || centurion_helpers::calctx::recovery_exists(FAN_JOURNAL)
        || centurion_helpers::calctx::recovery_exists(WIFI_JOURNAL)
        || centurion_helpers::calctx::recovery_exists(centurion_helpers::calctx::SCENE_JOURNAL) {
        die("an interrupted run left changes: sudo centurion-calibrate --restore first");
    }
    // Before anything below writes the signature (--field too): a signature of other hardware (or a damaged file) is set aside,
    // not merged or overwritten.
    if let (None, Prior::SetAside(why)) = (&race, prior) {
        if std::path::Path::new(calib::FILE).exists() {
            let to = format!("{}.{why}-{}", calib::FILE, now());
            match std::fs::rename(calib::FILE, &to) { Ok(()) => eprintln!("the previous signature file is kept as {to}"), Err(e) => die(&format!("{}: {e}", calib::FILE)) }
        }
    }
    if let Some(i) = args.iter().position(|a| a == "--field") {
        let files: Vec<String> = args[i + 1..].iter().take_while(|a| !a.starts_with("--")).cloned().collect();
        match field_import(&mut cal, &files, opt("--game")) { Ok(m) => println!("{m}"), Err(e) => die(&e) }
        return;
    }
    let state_active = match centurion_helpers::read_root_file(TUNE_STATE, 8 << 20) {
        Some(text) => {
            let v: Value = serde_json::from_str(&text).unwrap_or_else(|_| die("optimization state invalid; restore originals first"));
            if !v["baseline"].is_array() || v.get("version").is_some_and(|x| x.as_u64() != Some(2)) { die("optimization state schema invalid"); }
            preset_baseline(&v) || !v["game"].is_null() || v["sessions"].as_array().is_some_and(|a| !a.is_empty())
                || v["refcount"].as_u64().unwrap_or(0) > 0
        }
        None => match std::fs::symlink_metadata(TUNE_STATE) {
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => false,
            _ => die("optimization state unreadable; restore originals first"),
        },
    };
    if state_active { die("an Optimizations preset is active: Restore originals first, so every knob is measured from the boot state"); }
    catch_stop_signals();
    restore_on_panic();
    start_guard().unwrap_or_else(|e| die(&e));
    // Session conditions: nothing else changes the power context while this runs (calibration hold),
    // a scene's power context if asked, the fan held at full speed if asked, the battery reading's cadence.
    // Before the teardown exists: die() skips destructors, and a failure after this point must not
    // leave the hold, the fan lock or a scene's power context behind.
    if centurion_helpers::caljob::managed_child() && STOP.load(Ordering::SeqCst) { std::process::exit(centurion_helpers::caljob::INTERRUPTED); }
    let exe = std::env::current_exe().unwrap_or_else(|_| die("cannot find own executable"));
    let mut td = Teardown { hold: take_hold("calibrating"), ..Teardown::default() };
    centurion_helpers::stability::record_calibration(true);
    td.exposure = true;
    let scene = opt("--scene");
    if let Some(sc) = &scene {
        // Boot run: the power part stored root-side when the calibration was scheduled.
        let v = if centurion_helpers::caljob::managed_child() {
            centurion_helpers::caljob::scene(sc)
        } else if flag("--boot-scene") {
            centurion_helpers::read_root_file(BOOT_TAKEN, centurion_helpers::calctx::BOOT_FLAG_MAX)
                .and_then(|s| serde_json::from_str::<Value>(&s).ok())
                .filter(|t| t["scene"].as_str() == Some(sc.as_str()) && t["scene_power"].is_object())
                .map(|t| t["scene_power"].clone())
                .ok_or_else(|| "the scheduled scene's stored power context is missing (schedule the calibration again)".to_string())
        } else {
            std::env::var("SUDO_USER").ok().filter(|u| !u.is_empty() && u != "root")
                .ok_or_else(|| "--scene needs the scene owner's account: run it with sudo from that account".to_string())
                .and_then(|u| centurion_helpers::calctx::read_scene_for(&u, sc))
        };
        match v {
            Ok(v) => {
                td.scene = true;
                let errs = centurion_helpers::calctx::apply_scene_power(&v);
                if !errs.is_empty() { drop(td); die(&format!("scene {sc}: {}", errs.join("; "))); }
                eprintln!("measuring in scene \"{sc}\"'s power context (its Optimizations preset is not applied: those knobs are what is measured)");
                std::thread::sleep(Duration::from_secs(3));
            }
            Err(e) => { drop(td); die(&format!("--scene: {e}")); }
        }
    }
    let src = bench::power_source();
    if src != "battery" && flag("--fan-max") {
        match fan_lock() { Ok(fan) => td.fan = fan, Err(e) => { drop(td); die(&e); } }
    }
    let bat_period = if src == "battery" {
        eprint!("battery: measuring how often the discharge reading updates ... ");
        let p = bench::battery_cadence(Duration::from_secs(14));
        eprintln!("{}", p.map_or("no change seen in 14 s: assuming 5 s".to_owned(), |p| format!("every {p:.2} s")));
        Some(p.unwrap_or(5.0))
    } else { None };
    let cdesc = centurion_helpers::calctx::capture(scene.as_deref());
    eprintln!("context: {}", centurion_helpers::calctx::describe(&cdesc));
    let cx = cal.add_context(cdesc);
    // The plan above read every knob's reference (its live value) before the scene's power context was
    // written. A profile change can move live values (EPP follows the platform profile under dynamic EPP or
    // power-profiles-daemon): the references must be those of the context the session measures in, or a
    // "change" to the value that is live now would be measured as an effect of nothing.
    let items = if scene.is_some() { plan(rounds, scale, ram, &only, &phase, &cal, &dir, &disk, src == "battery", margin).0 } else { items };
    let heat_opt = if flag("--heat") { Some(true) } else if flag("--no-heat") { Some(false) } else { None };
    let ctx = Ctx {
        exe,
        dir: dir.clone(),
        disk: disk.clone().ok(),
        io_size: if thorough { 2 * IO_SIZE } else { IO_SIZE },
        scale,
        battery: src == "battery",
        bat_period, heat_secs: 15.0 * scale, cx, heat: heat_opt,
        io_budget,
        strict: flag("--strict"),
        own: own_weights,
    };
    let rate = centurion_helpers::iorate::gather().bps;
    // Precise timers for the probes: with the default 50 µs timer slack the kernel may deliver every
    // sleep and deadline of the wake-up, frame and game loops that much late, which buried what the
    // idle governor, C-state and timer knobs do to a wake-up under a constant of the same size.
    // Threads and children started from here on inherit it.
    unsafe { libc::prctl(libc::PR_SET_TIMERSLACK, 1 as libc::c_ulong); }
    // From here on the reclaim / stall / pressure counters are this calibration's doing, not the
    // machine's use: the difference is recorded when the session ends, so autotune leaves it out.
    let ev0 = centurion_helpers::autotune::Evidence::live();
    // Fixed work of the game loop and the short jobs, sized once, before any knob is touched.
    eprintln!("work unit: {} k iterations/ms at full clock (game loop: 4.8 ms main thread + 3 x 2.4 ms jobs per 8 ms frame)", bench::unit() / 1000);
    eprintln!("cache unit: {} k dependent loads/ms over a {} MiB shared set, half the largest L3 (cache-bound loop: 2.4 ms main thread + 3 x 1.2 ms jobs where the set is cached)",
              bench::cache_unit() / 1000, bench::cache_set_bytes() >> 20);
    if cal.migrated { eprintln!("note: the stored idle/load measurements came from an older benchmark set that could not see most CPU and scheduler knobs; those phases start over (storage rows and unsafe values are kept)"); }
    if src != "battery" { eprintln!("note: on AC — power is RAPL (CPU package) only; device power states (the DEV phase) and whole-machine power need a session on battery"); }
    match &ctx.disk {
        Some(d) => eprintln!("storage suite: {} on {d} ({} MiB written per IO run, unlinked temp files){}", ctx.dir, (ctx.io_size * 3 / 2) >> 20,
                             match (bench::disk_temp_c(d), bench::disk_temp_warn(d)) {
                                 (Some(t), Some(w)) => format!("; drive at {t:.0} °C, warning temperature {w:.0} °C: IO runs wait for it to cool"),
                                 _ => "; no drive temperature sensor".to_owned(),
                             }),
        None => eprintln!("storage suite off: {}", disk.as_ref().err().map_or("", String::as_str)),
    }
    // Disturbances the run meter cannot see: kernel-side samplers, firmware idle injection.
    for s in bench::kernel_samplers() { eprintln!("note: {s}: it wakes every CPU from kernel timers, which no run meter sees - idle power and wake-up figures are disturbed"); }
    if let Some(n) = bench::forced_idle_cpus().filter(|n| *n > 0) {
        eprintln!("note: the firmware is forcing {n} CPU(s) idle right now (ACPI processor aggregator): runs measured while it does are discarded");
    }
    // The probe measures no phase: the power source on record stays that of the calibration.
    if !flag("--wifi-probe") { cal.on_battery = src == "battery"; }
    let kernel = std::fs::read_to_string("/proc/sys/kernel/osrelease").unwrap_or_default().trim().to_owned();
    let _awake = Awake::hold(ctx.battery);
    if let Some((names, goal, rounds)) = race {
        let r = verify_race(&cal, &ctx, &names, goal, rounds, rate, ram, &kernel);
        centurion_helpers::autotune::evidence_taint(&ev0);
        centurion_helpers::caljob::phase("restoring");
        drop(td);
        ensure_recovery_clear();
        match r { Ok(summary) => println!("{summary}"), Err(e) => die(&format!("--verify-race: {e}")) }
        return;
    }
    if let Some(name) = opt("--verify") {
        let r = verify_main(&mut cal, &ctx, &name, rounds_max.unwrap_or(4), flag("--io"), opt("--goal"), &verify_weights, rate, ram, &kernel,
                            phase == "load", flag("--sequential"), flag("--require-improvement"));
        centurion_helpers::autotune::evidence_taint(&ev0);
        centurion_helpers::caljob::phase("restoring");
        drop(td); // restore fan, power context and calibration hold before failing
        ensure_recovery_clear();
        if centurion_helpers::caljob::managed_child() && STOP.load(Ordering::SeqCst) {
            // A saved partial result is retained; a save error is NOT a clean stop.
            if r.is_ok() || r.as_ref().is_err_and(|e| e.why == Ended::Interrupted) {
                std::process::exit(centurion_helpers::caljob::INTERRUPTED);
            }
        }
        if let Err(e) = r { die(&format!("--verify: {e}")); }
        return;
    }
    if flag("--gpu-coupling") {
        if let Err(e) = coupling_main(&mut cal, secs.unwrap_or(120)) { drop(td); die(&format!("--gpu-coupling: {e}")); }
        drop(td); ensure_recovery_clear();
        return;
    }

    if flag("--wifi-probe") {
        let key = opt("--only");
        if let Err(e) = wifi_main(&mut cal, secs.unwrap_or(180), key.as_deref().unwrap_or(WIFI_PS)) { drop(td); die(&format!("--wifi-probe: {e}")); }
        drop(td); ensure_recovery_clear();
        return;
    }

    if !flag("--oat") {
        let explicit_seed = seed.is_some();
        let seed = seed.unwrap_or(0x1B_5EED);
        // --sessions N: N sessions back to back (walk away; progressive ones build on each other).
        let n = sessions.unwrap_or(1).clamp(1, 48);
        let mut power_ok = true;
        let mut incomplete = Vec::new();
        for i in 0..n {
            if STOP.load(Ordering::SeqCst) { break; }
            centurion_helpers::caljob::session(i + 1);
            if n > 1 { eprintln!("\n══ session {} of {n} ══", i + 1); }
            power_ok = match design_main(&mut cal, &items, &ctx, rate, ram, &kernel, budget, &dp, progressive, seed.wrapping_add(i * 0x9E37), explicit_seed, !flag("--no-confirm"), &mut incomplete) {
                Ok(ok) => ok,
                Err(e) => { drop(td); die(&e); }
            };
            if !power_ok { break; }
        }
        centurion_helpers::autotune::evidence_taint(&ev0);
        // EX_TEMPFAIL: the boot calibration takes it as "try again once the machine is back on AC".
        // The teardown runs first (process::exit skips destructors).
        centurion_helpers::caljob::phase("restoring");
        drop(td); ensure_recovery_clear();
        // Everything is measured, stored and put back: what the data show to have no effect is left out from
        // the next session on. The whole plan is judged, whatever this session was told to measure.
        if power_ok && !STOP.load(Ordering::SeqCst) {
            let (all, _) = plan(rounds, scale, ram, &None, "both", &cal, &dir, &disk, battery_now, margin);
            let judged = park::judge(&cal, &all, &ctx.cx, own_weights, margin);
            let out = park::apply(&mut cal, &judged, now(), margin);
            if !out.is_empty() {
                if let Err(e) = save(&cal) { die(&e); }
                println!("no effect found, left out of the next calibrations: {} (centurion-calibrate --parked shows why, --unpark KEY takes one back)", out.join(", "));
            }
        }
        if !power_ok { std::process::exit(EXIT_POWER); }
        if centurion_helpers::caljob::managed_child() && STOP.load(Ordering::SeqCst) { std::process::exit(centurion_helpers::caljob::INTERRUPTED); }
        // Told at the end, after every session had its turn.
        if !incomplete.is_empty() { die(&format!("calibration phase incomplete: {}", incomplete.join("; "))); }
        return;
    }
    // Budget: least-measured first until the time is used.
    let mut chosen = Vec::new();
    let mut spent = 0.0;
    for i in items {
        // The legacy flow keeps idle/load records only; storage is calibrated by the design.
        if matches!(i.phase, Phase::Io | Phase::Dev) { continue; }
        if spent > 0.0 && spent + i.secs > budget { continue; }
        spent += i.secs;
        chosen.push(i);
    }
    let runs: usize = chosen.iter().map(|i| runs_for(i.values.len(), rounds)).sum();
    eprintln!("{} measurement(s), {runs} runs, ~{:.0} of ~{:.0} min for the full signature · Ctrl-C restores and stops",
              chosen.len(), spent / 60.0, total_secs / 60.0);

    let mut j = Journal::default();
    let mut done = 0usize;
    let mut ballast: Option<Ballast> = None;
    let mut restarts = 0;
    let t_start = Instant::now();
    'items: for it in chosen {
        if it.phase == Phase::Load && ballast.is_none() {
            eprintln!("\nphase 2: building memory pressure ...");
            match Ballast::start(&ctx.exe) {
                Ok(b) => { eprintln!("ballast holds {} MiB; {} MiB left available", b.held_mib, bench::meminfo_kb("MemAvailable:").unwrap_or(0) / 1024); ballast = Some(b); }
                Err(e) => { eprintln!("load phase skipped: {e}"); break; }
            }
        }
        let mut samples: BTreeMap<String, Vec<Sample>> = BTreeMap::new();
        let mut unsafe_vals: Vec<String> = Vec::new();
        if it.phase == Phase::Load { let _ = std::fs::write("/proc/sys/vm/compact_memory", "1"); }
        {
            for v in &order(&it.reference, &it.values, rounds) {
                if STOP.load(Ordering::SeqCst) { break 'items; }
                if let Some(b) = ballast.as_mut() {
                    if !b.alive() {
                        restarts += 1;
                        if !j.restore().is_empty() { break 'items; }
                        if restarts > 2 { eprintln!("\nballast stopped by the brakes repeatedly: load phase ends here"); break 'items; }
                        match Ballast::start(&ctx.exe) { Ok(nb) => *b = nb, Err(e) => { eprintln!("\n{e}"); break 'items; } }
                    }
                }
                done += 1;
                eprint!("\r[{done}/{runs} {:>3.0} min] {:<4} {:<30} = {v:<20}", t_start.elapsed().as_secs_f64() / 60.0,
                        if it.phase == Phase::Idle { "idle" } else { "load" }, it.key);
                let _ = std::io::stderr().flush();
                if let Err(e) = apply(&mut j, &it.key, v, rate, ram) {
                    eprintln!("\n{}: {v}: {e} — value skipped", it.key);
                    if !j.restore().is_empty() { break 'items; }
                    continue;
                }
                let (r, oom) = match it.phase { Phase::Idle => (run_idle(it.benches, &ctx), bench::Oom::None), Phase::Load => run_load(it.benches, &ctx),
                                                Phase::Io => (run_io(it.benches, &ctx), bench::Oom::None), Phase::Dev => (run_dev(it.benches, &ctx), bench::Oom::None) };
                // A run with a kill (or an unreadable OOM counter) leaves no sample. Only a kill in a
                // run that measured is laid on the value it changed; the others are reported, not pinned.
                match (r, oom) {
                    (Ok(_), bench::Oom::Killed) => { if *v != it.reference { unsafe_vals.push(v.clone()); } }
                    (Ok(s), bench::Oom::None) => samples.entry(v.clone()).or_default().push(s),
                    (r, o) => eprintln!("\n{}: {v}: {}{}", it.key, r.err().map_or_else(String::new, |e| e.text),
                                        match o { bench::Oom::Killed => " (OOM counter rose: uncertain event, not blamed on the value)", bench::Oom::Unknown => " (OOM counter unreadable: run not kept)", bench::Oom::None => "" }),
                }
            }
        }
        let errs = j.restore();
        if !errs.is_empty() { eprintln!("restore: {}", errs.join("; ")); break 'items; }
        let refs = samples.remove(&it.reference).unwrap_or_default();
        let t = now();
        for v in &unsafe_vals { cal.add(&it.key, &it.reference, v, it.phase, None, ( true, t, &kernel)); }
        if refs.len() < 2 { continue; }
        for (v, s) in &samples {
            let m = calib::fold(&calib::metric_effects(&refs, s));
            cal.add(&it.key, &it.reference, v, it.phase, Some(m), ( false, t, &kernel));
        }
        // Saved after every knob: an interrupted run keeps what it measured.
        let _ = cal.save();
    }
    let restore_errors = j.restore();
    if let Some(b) = ballast { b.stop(); }
    centurion_helpers::autotune::evidence_taint(&ev0);
    eprintln!();
    // die() skips destructors: the teardown (fan lock, scene power context, hold) runs first.
    if let Err(e) = cal.save() { drop(td); die(&format!("save: {e}")); }
    if !restore_errors.is_empty() { drop(td); die(&format!("restoration incomplete: {}", restore_errors.join("; "))); }
    if STOP.load(Ordering::SeqCst) { println!("interrupted: measured knobs are saved, everything is restored"); }
    let (left, _) = plan(rounds, scale, ram, &None, "both", &cal, &dir, &disk, battery_now, margin);
    let uncovered = left.iter().filter(|i| i.phase != Phase::Io && cal.coverage_for(&i.key, i.phase, calib::bench_version(i.phase)) == 0.0).count();
    println!("signature: {} key(s) measured; {uncovered} measurement(s) never run yet. `centurion-calibrate --show` for details; run again to extend/refine it.",
             cal.keys.len());
    println!("autotune uses it on its next run (GUI Autotune or centurion-autotune <goal>).");
    drop(td); ensure_recovery_clear();
}

// ── session conditions ───────────────────────────────────────────────────────

/// What a session changed outside the knobs, put back when main() ends (every return path; a
/// crash leaves it to `--restore` and the next boot).
#[derive(Default)]
struct Teardown { hold: bool, scene: bool, fan: Option<bool>, exposure: bool }

impl Drop for Teardown {
    fn drop(&mut self) {
        // Reverse order of setup: the fan lock (taken on top of the scene) first, then the scene's
        // originals — the other way round the lock's journal (the scene's fan state) won.
        let fan_ok = if self.fan.is_some() { match fan_unlock() { Ok(()) => true, Err(e) => { eprintln!("{e}"); false } } } else { !centurion_helpers::calctx::recovery_exists(FAN_JOURNAL) };
        if self.scene && fan_ok { for e in centurion_helpers::calctx::restore_scene_power() { eprintln!("scene power context: {e}"); } }
        if !centurion_helpers::calctx::recovery_exists(JOURNAL) && !centurion_helpers::calctx::recovery_exists(FAN_JOURNAL)
            && !centurion_helpers::calctx::recovery_exists(centurion_helpers::calctx::SCENE_JOURNAL) { centurion_helpers::stability::inflight_clear(); }
        if self.exposure { centurion_helpers::stability::record_calibration(false); }
        bench::drop_file_tree();
        if self.hold { let _ = std::fs::remove_file(centurion_helpers::CALIBRATION_HOLD); }
    }
}

/// Takes the calibration hold (see centurion_helpers::CALIBRATION_HOLD). Returns false when the boot
/// calibration that started this process already holds it.
fn take_hold(why: &str) -> bool {
    if let Some(p) = centurion_helpers::calibration_hold() {
        if std::env::var("CENTURION_CALIBRATE_OWNER").ok().and_then(|s| s.parse::<i64>().ok()) == Some(p) { return false; }
        if p != std::process::id() as i64 { die(&format!("another calibration (pid {p}) is running")); }
    }
    use centurion_helpers::calctx::{CO_LOCK, CO_TRIAL};
    let _co_lock = centurion_helpers::helper_lock(CO_LOCK).unwrap_or_else(|error| die(&error));
    if centurion_helpers::calctx::recovery_exists(CO_TRIAL) {
        let completed = centurion_helpers::read_root_file(CO_TRIAL, 64 * 1024)
            .and_then(|data| serde_json::from_str::<Value>(&data).ok())
            .is_some_and(|trial| trial["restored"]["state"] == "original");
        if !completed {
            die("confirm or resolve the Ryzen CO trial before calibration");
        }
    }
    let me = std::process::id() as i32;
    let body = json!({"pid": me, "start": centurion_helpers::proc_start_time(me), "why": why, "t": now()});
    if let Err(e) = centurion_helpers::secure_dir("/run/centurion").and_then(|_| centurion_helpers::write_root_file(centurion_helpers::CALIBRATION_HOLD, body.to_string().as_bytes())) {
        die(&format!("calibration hold not written: {e}"));
    }
    true
}

const FAN_JOURNAL: &str = "/run/centurion/calibrate-fan.json";
/// Whether anything a calibration changed is still on record.
fn recovery_left() -> bool {
    [JOURNAL, FAN_JOURNAL, centurion_helpers::calctx::SCENE_JOURNAL, WIFI_JOURNAL].iter().any(|p| centurion_helpers::calctx::recovery_exists(p))
}
fn ensure_recovery_clear() {
    if recovery_left() {
        die("calibration restoration incomplete; run --restore before another session");
    }
}

/// With `--fan-max` the EC fan is held at full speed for the session (on AC): its curve has hysteresis and follows the
/// die temperature, so two identical runs met different cooling depending on what ran before.
/// Returns the original state when it was changed.
fn fan_lock() -> Result<Option<bool>, String> {
    let Ok(orig) = centurion_helpers::legion_wmi::fan_fullspeed_get() else { return Ok(None) };
    if orig { return Ok(None); }
    if centurion_helpers::calctx::recovery_exists(FAN_JOURNAL) { return Err("fan recovery pending".into()); }
    centurion_helpers::write_root_file(FAN_JOURNAL, json!({"orig": orig}).to_string().as_bytes())?;
    centurion_helpers::legion_wmi::fan_fullspeed_set(true).map_err(|e| format!("fan lock failed; journal retained: {e}"))?;
    if centurion_helpers::legion_wmi::fan_fullspeed_get().ok() != Some(true) { return Err("fan lock readback mismatch; journal retained".into()); }
    eprintln!("fans held at full speed for the session (--fan-max: constant cooling)");
    std::thread::sleep(Duration::from_secs(4));
    Ok(Some(orig))
}

fn fan_unlock() -> Result<(), String> {
    if !centurion_helpers::calctx::recovery_exists(FAN_JOURNAL) { return Ok(()); }
    let v = centurion_helpers::read_root_file(FAN_JOURNAL, 4096).and_then(|s| serde_json::from_str::<Value>(&s).ok()).ok_or("fan journal unreadable; retained")?;
    let orig = v["orig"].as_bool().ok_or("fan journal invalid; retained")?;
    centurion_helpers::legion_wmi::fan_fullspeed_set(orig).map_err(|e| format!("fan mode not restored: {e}"))?;
    if centurion_helpers::legion_wmi::fan_fullspeed_get().ok() != Some(orig) { return Err("fan restore readback mismatch; journal retained".into()); }
    std::fs::remove_file(FAN_JOURNAL).map_err(|e| format!("fan journal: {e}"))
}

// ── calibration at the next boot ─────────────────────────────────────────────

use centurion_helpers::calctx::{BOOT_FLAG, BOOT_STATUS, BOOT_TAKEN};
const BOOT_LOG: &str = "/var/log/centurion/calibrate-boot.log";
/// The boot calibration gives up after this long without finishing (the machine stays in use).
const BOOT_DEADLINE_S: u64 = 4 * 3600;
/// Quiet time (no keyboard/mouse/touchpad event) before a session starts.
const BOOT_IDLE_S: u64 = 300;

/// A preset's saved originals that could bias a measurement. pci.latency_timer stays out: PCIe
/// functions hardwire the register to 0, the knob is never measured, and its restore is refused
/// while the device is suspended (GPU tree / runtime PM), which left the entry behind for good.
fn preset_baseline(st: &Value) -> bool {
    st["baseline"].as_array().is_some_and(|a| a.iter().any(|e| e[0] != "pci.latency_timer"))
}

fn boot_status() -> String {
    if let Some(s) = std::fs::read_to_string(BOOT_STATUS).ok().filter(|s| !s.trim().is_empty()) { return s.trim().to_owned(); }
    match centurion_helpers::read_root_file(BOOT_FLAG, centurion_helpers::calctx::BOOT_FLAG_MAX).and_then(|s| serde_json::from_str::<Value>(&s).ok()) {
        Some(v) => json!({"state": "scheduled", "sessions": v["sessions"], "budget": v["budget"], "scene": v["scene"]}).to_string(),
        None => json!({"state": "none"}).to_string(),
    }
}

fn set_status(v: Value) {
    let mut v = v;
    v["t"] = json!(now());
    if centurion_helpers::secure_dir("/run/centurion").is_ok() { let _ = centurion_helpers::write_root_file(BOOT_STATUS, v.to_string().as_bytes()); }
}

/// Unix time of the last keyboard / mouse / touchpad event, watched on every /dev/input/event*
/// (plain reads: nothing is grabbed, the desktop still gets every event).
static LAST_INPUT: std::sync::atomic::AtomicU64 = std::sync::atomic::AtomicU64::new(0);

fn watch_input() {
    LAST_INPUT.store(now(), Ordering::SeqCst);
    std::thread::spawn(|| loop {
        let mut files: Vec<std::fs::File> = std::fs::read_dir("/dev/input").into_iter().flatten().flatten()
            .filter(|e| e.file_name().to_string_lossy().starts_with("event"))
            .filter_map(|e| std::fs::OpenOptions::new().read(true).custom_flags(libc::O_NONBLOCK | libc::O_CLOEXEC).open(e.path()).ok()).collect();
        let rescan = Instant::now();
        while rescan.elapsed() < Duration::from_secs(30) {
            let mut fds: Vec<libc::pollfd> = files.iter().map(|f| libc::pollfd { fd: std::os::unix::io::AsRawFd::as_raw_fd(f), events: libc::POLLIN, revents: 0 }).collect();
            if fds.is_empty() { std::thread::sleep(Duration::from_secs(5)); break; }
            let n = unsafe { libc::poll(fds.as_mut_ptr(), fds.len() as libc::nfds_t, 1000) };
            if n <= 0 { continue; }
            let mut buf = [0u8; 4096];
            let mut any = false;
            for (f, p) in files.iter_mut().zip(&fds) {
                if p.revents & libc::POLLIN != 0 { while matches!(std::io::Read::read(f, &mut buf), Ok(n) if n > 0) {} any = true; }
            }
            if any { LAST_INPUT.store(now(), Ordering::SeqCst); }
        }
    });
}

/// Why a boot session cannot start now (None = go).
fn boot_blocker() -> Option<String> {
    if centurion_helpers::power::on_ac() != Some(true) { return Some("waiting for AC power".into()); }
    let idle = now().saturating_sub(LAST_INPUT.load(Ordering::SeqCst));
    if idle < BOOT_IDLE_S { return Some(format!("waiting for {} min without keyboard/mouse use ({} s so far)", BOOT_IDLE_S / 60, idle)); }
    let psi = centurion_helpers::autotune::psi_avg10(&std::fs::read_to_string("/proc/pressure/cpu").unwrap_or_default(), "some").unwrap_or(0.0);
    if psi > 10.0 { return Some(format!("waiting for a quiet machine (CPU pressure {psi:.0} %)")); }
    let st: Value = std::fs::read_to_string(TUNE_STATE).ok().and_then(|s| serde_json::from_str(&s).ok()).unwrap_or(Value::Null);
    if centurion_helpers::live_game_sessions(&st) > 0 { return Some("waiting: a game is running".into()); }
    if preset_baseline(&st) { return Some("waiting: an Optimizations preset is active (Restore originals)".into()); }
    None
}

/// `centurion-calibrate --boot-run` (the centurion-calibrate-boot service): when a boot calibration is
/// scheduled, holds scenes from boot on (the calibration hold), waits for AC and an idle machine,
/// runs the sessions as children (a key press or mouse move stops the running one cleanly; it
/// resumes after the next quiet stretch), then applies the boot preset and releases the hold.
fn boot_run() -> i32 {
    let Some(v) = centurion_helpers::read_root_file(BOOT_FLAG, centurion_helpers::calctx::BOOT_FLAG_MAX).and_then(|s| serde_json::from_str::<Value>(&s).ok()) else { return 0 };
    // Consumed at once: a crash during it must not start it again at every boot. The taken copy
    // carries this boot's id, so it holds the boot preset during this boot only.
    let mut taken = v.clone();
    taken["boot_id"] = json!(centurion_helpers::bootguard::boot_id());
    if centurion_helpers::write_root_file(BOOT_TAKEN, taken.to_string().as_bytes()).is_err() || std::fs::remove_file(BOOT_FLAG).is_err() { return 1; }
    // One-shot: out of the boot again as soon as the schedule is taken (a crash or shutdown mid-run
    // must not leave it enabled; the next "Calibrate at next boot" adds it back).
    let unlinked = centurion_helpers::tune::service_boot(centurion_helpers::calctx::BOOT_SERVICE, false);
    // Service stop / shutdown (SIGINT from both init systems, SIGTERM): end the wait or the running
    // session cleanly instead of being killed with the hold and the taken flag left behind.
    catch_stop_signals();
    let sessions = v["sessions"].as_u64().unwrap_or(2).clamp(1, 12);
    let budget = v["budget"].as_f64().unwrap_or(15.0).clamp(5.0, 60.0);
    let scene = v["scene"].as_str().map(str::to_owned);
    let options = match centurion_helpers::caljob::option_args(&v["options"]) {
        Ok(options) => options,
        Err(e) => { eprintln!("invalid scheduled calibration options: {e}"); return 1; }
    };
    let hold = take_hold("boot calibration");
    let me = std::process::id().to_string();
    watch_input();
    let t0 = now();
    let (mut done, mut stopped) = (0u64, 0u32);
    let _ = std::fs::create_dir_all("/var/log/centurion");
    let log = |m: &str| {
        if let Ok(mut f) = std::fs::OpenOptions::new().create(true).append(true).open(BOOT_LOG) { let _ = writeln!(f, "[{}] {m}", now()); }
    };
    log(&format!("boot calibration: {sessions} session(s) of {budget:.0} min{}", scene.as_deref().map(|s| format!(" in scene \"{s}\"")).unwrap_or_default()));
    if !unlinked { log("could not remove the boot service from the boot (rc-update / systemctl): remove it by hand"); }
    let note_rest = |done: u64| centurion_helpers::caljob::note_rest(&format!("boot-{t0}"), &v, (sessions - done) * budget as u64);
    while done < sessions && now() - t0 < BOOT_DEADLINE_S {
        if STOP.load(Ordering::SeqCst) { break; }
        if let Some(why) = boot_blocker() {
            set_status(json!({"state": "waiting", "why": why, "done": done, "sessions": sessions, "stopped": stopped}));
            std::thread::sleep(Duration::from_secs(10));
            continue;
        }
        set_status(json!({"state": "running", "session": done + 1, "sessions": sessions, "stopped": stopped}));
        log(&format!("session {} of {sessions} starts", done + 1));
        // What stays undone if this boot does not get to it: the calibration window offers to go on.
        note_rest(done);
        let out = std::fs::OpenOptions::new().create(true).append(true).open(BOOT_LOG);
        let mut cmd = std::process::Command::new(std::env::current_exe().unwrap_or_else(|_| PathBuf::from("/usr/bin/centurion-calibrate")));
        cmd.args(["--sessions", "1", "--budget", &format!("{budget}")]).args(&options).env("CENTURION_CALIBRATE_OWNER", &me);
        if let Some(sc) = &scene { cmd.args(["--scene", sc, "--boot-scene"]); }
        if let Ok(f) = out { if let Ok(f2) = f.try_clone() { cmd.stdout(f).stderr(f2); } }
        let started = now();
        let Ok(mut child) = cmd.spawn() else { log("could not start a session"); break };
        let mut interrupted = false;
        loop {
            if let Ok(Some(_)) = child.try_wait() { break; }
            if !interrupted && LAST_INPUT.load(Ordering::SeqCst) > started {
                // Someone is using the machine: stop cleanly (the child restores and keeps what it measured).
                unsafe { libc::kill(child.id() as i32, libc::SIGINT); }
                interrupted = true;
                log("input seen: session stopped (what it measured is kept)");
            }
            if STOP.load(Ordering::SeqCst) && !interrupted { unsafe { libc::kill(child.id() as i32, libc::SIGINT); } interrupted = true; }
            std::thread::sleep(Duration::from_millis(500));
        }
        let status = child.wait().ok();
        let ok = status.is_some_and(|s| s.success());
        if STOP.load(Ordering::SeqCst) { break; }
        // Unplugged mid-session: not a failure - wait for AC (boot_blocker) and run the session again.
        if status.and_then(|s| s.code()) == Some(EXIT_POWER) { log("the power source went away during the session: waiting for AC to resume"); interrupted = true; }
        if interrupted { stopped += 1; if stopped >= 6 { log("stopped six times: giving up for this boot"); break; } continue; }
        if !ok { log("session failed (see above): giving up"); break; }
        done += 1;
        note_rest(done);
    }
    let _ = std::fs::remove_file(BOOT_TAKEN);
    // Back to the normal state: the boot preset (held this boot whether or not a session ran — the
    // deadline can pass while waiting, a session can fail), then scenes (the GUI re-applies its
    // scene when the hold goes away). Not while the service is being stopped (shutdown).
    // Same gate as the centurion-tune service: presets paused by centurion-boot-guard stay paused.
    let guard = centurion_helpers::bootguard::should_skip();
    if let Some(why) = &guard { log(&format!("boot preset not applied: boot presets are paused ({why})")); }
    if !STOP.load(Ordering::SeqCst) && guard.is_none() {
        match centurion_helpers::calctx::run_helper("tune-helper", &json!({"op": "boot"})) {
            Ok(v) => log(&format!("boot preset: {}", v["note"].as_str().or(v["error"].as_str()).unwrap_or(if v["ok"] == true { "applied" } else { "failed" }))),
            Err(e) => log(&format!("boot preset not applied: {e}")),
        }
    }
    let state = if done >= sessions { "done" } else if STOP.load(Ordering::SeqCst) { "stopped" } else { "incomplete" };
    log(&format!("boot calibration {state}: {done} of {sessions} session(s), {stopped} interrupted"));
    set_status(json!({"state": state, "done": done, "sessions": sessions, "stopped": stopped}));
    if hold { let _ = std::fs::remove_file(centurion_helpers::CALIBRATION_HOLD); }
    0
}

// ── field evidence ───────────────────────────────────────────────────────────

/// `--field LOG...`: retain measured launches and link comparisons to applicable load-model predictions.
fn field_import(cal: &mut Calibration, files: &[String], game: Option<String>) -> Result<String, String> {
    use centurion_helpers::field;
    if files.is_empty() { return Err("--field needs one or more frame-time logs (FLM or MangoHud CSV)".into()); }
    if centurion_helpers::calibration_hold().is_some() { return Err("a calibration is running: import afterwards".into()); }
    // pkexec supplies the invoking UID, sudo supplies the invoking name.
    // Never use root's game-session log as the user's log.
    let uid = std::env::var("PKEXEC_UID").ok().and_then(|s| s.parse::<u32>().ok());
    let user = std::env::var("SUDO_USER").ok().filter(|u| !u.is_empty() && u != "root");
    let (home, caller_uid) = centurion_helpers::calctx::passwd_find(|f| {
        let id = if f.len() >= 6 { f[2].parse::<u32>().ok()? } else { return None };
        ((uid == Some(id) || user.as_deref() == Some(f[0])) && id != 0).then(|| (f[5].to_owned(), id))
    }).ok_or("run from the account that plays the games (pkexec or sudo)")?;
    use std::io::Read;
    use std::os::unix::fs::{MetadataExt, OpenOptionsExt};
    let session_path = field::session_log(std::path::Path::new(&home));
    let session_text = std::fs::OpenOptions::new().read(true)
        .custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK | libc::O_CLOEXEC)
        .open(session_path)
        .ok()
        .filter(|file| file.metadata().is_ok_and(|m| m.is_file() && m.uid() == caller_uid))
        .and_then(|file| {
            const LIMIT: u64 = 16 << 20;
            let mut text = String::new();
            file.take(LIMIT + 1).read_to_string(&mut text).ok()?;
            (text.len() as u64 <= LIMIT).then_some(text)
        }).unwrap_or_default();
    let sessions = field::sessions(&session_text);
    let defaults = centurion_helpers::defaults::load();
    let refs = cal.refs.clone();
    let boot = |k: &str| defaults.as_ref().and_then(|d| d.values.get(k).cloned()).or_else(|| refs.get(k).cloned());
    let (mut recs, mut msgs) = (Vec::new(), Vec::new());
    for f in files {
        let file = std::fs::OpenOptions::new().read(true)
            .custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK | libc::O_CLOEXEC).open(f)
            .map_err(|e| format!("{f}: {e}"))?;
        let meta = file.metadata().map_err(|e| format!("{f}: {e}"))?;
        if !meta.is_file() || meta.uid() != caller_uid {
            msgs.push(format!("{f}: not a regular file owned by the calling user; skipped")); continue;
        }
        if meta.len() > 256 << 20 { msgs.push(format!("{f}: larger than 256 MiB, skipped")); continue; }
        let mtime = meta.modified().ok().and_then(|t| t.duration_since(std::time::UNIX_EPOCH).ok()).map_or(0, |d| d.as_secs());
        let mut raw = Vec::new();
        file.take((256u64 << 20) + 1).read_to_end(&mut raw).map_err(|e| format!("{f}: {e}"))?;
        if raw.len() as u64 > (256u64 << 20) { msgs.push(format!("{f}: grew past 256 MiB during read; skipped")); continue; }
        let content = std::str::from_utf8(&raw).map_err(|e| format!("{f}: invalid UTF-8: {e}"))?;
        let Some(ft) = field::parse_log(content) else { msgs.push(format!("{f}: no frame times found")); continue };
        let Some(fr) = field::frames(&ft) else { msgs.push(format!("{f}: too short ({} frames)", ft.len())); continue };
        let unknown = Value::Null;
        let session = field::match_session(&sessions, mtime).unwrap_or(&unknown);
        let recorded_game = session["game"].as_str().unwrap_or("unknown");
        let game = game.as_deref().unwrap_or(recorded_game);
        let cfg = session.is_object().then(|| field::session_cfg(session, &boot));
        let session_id = session["id"].as_str();
        let id = match session_id {
            Some(id) => format!("{caller_uid}:{id}"),
            None => format!("{caller_uid}:log:{:016x}", centurion_helpers::model::fnv(&raw)),
        };
        let context = if game == recorded_game && session["end"].is_u64() && session["comparison"].is_object() {
            let mut context = session["comparison"].clone();
            context["uid"] = json!(caller_uid);
            context
        } else { Value::Null };
        let prediction = if session["ab"] == "B" {
            field::historical_prediction(&cal.verify, &context, session["start"].as_u64().unwrap_or(0))
        } else { None };
        msgs.push(format!("{f}: {game} - median {:.2} ms, tail {:.2} ms, pacing {:.3} ms, {} frames{}",
                          fr.med, fr.tail, fr.pacing, fr.n, if session_id.is_none() { " (launch unmatched)" } else { "" }));
        recs.push(json!({"id": id, "game": game, "start": session["start"], "log_time": mtime, "ab": session["ab"],
                         "cfg": cfg, "comparison": context, "prediction": prediction,
                         "med": fr.med, "tail": fr.tail, "pacing": fr.pacing, "n": fr.n}));
    }
    cal.add_field_sessions(recs);
    if !cfg!(test) { cal.save()?; }
    let n = field::comparisons(&cal.field_sessions).len();
    msgs.push(format!("Matched game comparisons: {n}. Two distinct reference launches and matching recorded conditions are required."));
    Ok(msgs.join("\n"))
}

// ── whole-preset A/B check ───────────────────────────────────────────────────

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
enum Standing { InEffect, Differs, Unknown }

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
fn verification_cfg_with(name: &str, values: &serde_json::Map<String, Value>, with_io: bool,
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
fn measures(cfg: &[(String, String)], kind: fn(&str) -> bool) -> bool { cfg.iter().any(|(k, _)| kind(k)) }

/// The settings of a verified preset that also act in a phase the verification did not measure (memory
/// settings under load, the dirty window on the disk): its verdict says nothing about that part.
/// `phases` is empty for a setting no benchmark phase covers at all.
fn unmeasured_effects(cfg: &Cfg, measured: &[Phase]) -> Vec<Value> {
    cfg.iter().filter_map(|(k, _)| {
        let key = if k.starts_with("vm.dirty_") { "vm.dirty" } else if k == "thp.enabled" { "thp" } else { k.as_str() };
        let acts: Vec<Phase> = calib::phases_for(key, tune::find(k).map_or("", |t| t.group)).into_iter().map(|p| p.0).collect();
        let missing: Vec<&str> = acts.iter().filter(|p| !measured.contains(p)).map(|p| p.name()).collect();
        (acts.is_empty() || !missing.is_empty()).then(|| json!({"key": k, "phases": missing}))
    }).collect()
}

/// A separate, deliberately narrow CLI: no managed, storage, load, Apply or calibration options.
fn race_options(args: &[String]) -> Result<(Vec<String>, Goal, usize), String> {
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
fn race_order(active: &[usize], round: usize) -> Vec<usize> {
    let mut order = active.to_vec();
    if !order.is_empty() { let k = (round / 2) % order.len(); order.rotate_left(k); }
    if round % 2 != 0 { order.reverse(); }
    order
}

fn race_alpha(candidates: usize, rounds: usize) -> f64 {
    // Every original candidate vs reference, plus every original candidate pair, at every look
    // (including the last). Keep the denominator fixed after an elimination.
    SEQ_ALPHA / ((candidates * (candidates + 1) / 2) * (rounds - SEQ_MIN + 1)) as f64
}

fn race_ci(d: &[f64], alpha: f64) -> Option<(f64, f64)> {
    if d.len() < SEQ_MIN { return None; }
    let p = paired_stats(d)?;
    let h = t_crit(p.n - 1, alpha) * p.se;
    (h.is_finite() && (p.mean - h).is_finite() && (p.mean + h).is_finite())
        .then_some((p.mean - h, p.mean + h))
}

/// Compute all eliminations from the same look. None as the reason means worse than reference.
/// A contender can eliminate another only with a positive reference CI and a positive paired
/// head-to-head CI on the very same rounds. A tie or incomplete contrast never eliminates.
fn race_eliminations(d: &[Vec<f64>], active: &[usize], alpha: f64) -> Vec<(usize, Option<usize>)> {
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
fn verify_race(cal: &Calibration, ctx: &Ctx, names: &[String], goal: Goal, rounds: usize,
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

/// `--verify PRESET`: the whole preset against the boot state, ABBA-interleaved (drift cancels),
/// on the idle benchmarks (and the storage suite with --io). Reports the measured gain per
/// objective and for the goal, next to what the joint model predicted for the preset's
/// calibrated part; keeps the result in the signature, and the runs as design rows when every
/// change is a calibrated knob.
#[allow(clippy::too_many_arguments)]
fn verify_main(cal: &mut Calibration, ctx: &Ctx, name: &str, rounds: usize, with_io: bool, goal: Option<String>, overrides: &Value, rate: u64, ram: u64, kernel: &str,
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
    let goal = goal.as_deref().and_then(Goal::parse).or_else(|| {
        let n = name.to_lowercase();
        [("gam", Goal::Gaming), ("throughput", Goal::Throughput), ("compile", Goal::Throughput), ("power", Goal::PowerSave), ("battery", Goal::PowerSave)]
            .iter().find(|(p, _)| n.contains(p)).map(|x| x.1)
    }).unwrap_or(Goal::Desktop);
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
    // The reference runs are the live state. Their rows may join the design log only when that state
    // is the calibration's reference for every knob the idle model holds: a knob whose live value
    // drifted from it (a new kernel default, a tool) would turn every row into a measurement against
    // another baseline under the old labels.
    let drifted: Vec<String> = cal.refs.keys().filter(|k| !calib::io_key(k) && !calib::dev_key(k))
        .filter(|k| match (live_label(k, ctx.disk.as_deref()), cal.ref_for(k, &ctx.cx)) { (Some(v), Some(r)) => v != r, _ => false }
            // Here the reference runs are the live state: CCDs that differ are no single value.
            || (*k == EPP_DIES_KEY && dies_epp().is_some_and(|[a, b]| a != b)))
        .cloned().collect();
    // The main phase: idle, or load (under the memory ballast, like the design's load phase).
    let main = if load { Phase::Load } else { Phase::Idle };
    eprintln!("verify \"{name}\" ({} change(s){}) against the boot state for {}, {} phase: {} ABBA round(s)",
              cfg.len(), if skipped.is_empty() { String::new() } else { format!("; not written: {}", skipped.join(", ")) }, goal.label(), main.name(),
              if sequential { format!("up to {rounds}, stopping once decided") } else { rounds.to_string() });
    let mut rn = Runner::new(ctx, rate, ram);
    rn.io_legacy = cal.io_days.clone();
    let bs = if load { Benches { cpu_mem: true, cpu: true, ..Default::default() } } else { Benches { cpu_mem: true, cpu: true, idle: true, rcu: measures(&cfg, calib::rcu_key), collapse: measures(&cfg, calib::collapse_key), gpu: measures(&cfg, calib::gpu_key), ..Default::default() } };
    let bs = Benches { files: measures(&cfg, calib::file_key), ..bs };
    let none: Cfg = Vec::new();
    let mut runs: BTreeMap<usize, Vec<Run>> = BTreeMap::new();
    // (round, ABBA position) of every run kept, per phase: a run that drops out must not shift the pairing.
    let mut tags: BTreeMap<usize, Vec<(usize, usize)>> = BTreeMap::new();
    let phases: Vec<Phase> = if with_io { vec![main, Phase::Io] } else { vec![main] };
    let meta = Meta::new(cal, if ctx.battery { calib::PowerSrc::Battery } else { calib::PowerSrc::Rapl }, ctx.cx.clone());
    let sess = now() + 7;
    // Rows of every phase with their (round, position) tags, and a goal's utility per kept run of each phase.
    let rows_of = |runs: &BTreeMap<usize, Vec<Run>>, tags: &BTreeMap<usize, Vec<(usize, usize)>>| -> Vec<(Phase, Vec<Row>, Vec<(usize, usize)>)> {
        phases.iter().map(|&ph| {
            let rs = runs.get(&ph.idx()).map(Vec::as_slice).unwrap_or_default();
            (ph, compute_rows(rs, ph, sess, kernel, rs.len(), &meta), tags_of(tags, ph.idx()))
        }).collect()
    };
    let looks = rounds.saturating_sub(SEQ_MIN - 1).max(1);
    let mut decided_at = None;
    // An error that ends the runs (the power source gone, the ballast braked for good, the write
    // budget, runs thrown away in a row): the blocks measured so far are still reported and kept.
    // It used to leave through `?`: twenty minutes of complete ABBA blocks went without a word.
    let mut ended: Option<PhaseError> = None;
    // OOM kills per side [boot state, preset]: the run is not kept (its figures are the kill's), but
    // the kill is evidence - it used to vanish without a word, and the preset could still pass.
    let mut ooms = [0usize; 2];
    'r: for r in 0..rounds {
        centurion_helpers::caljob::session((r + 1) as u64);
        let order: [&Cfg; 4] = if r % 2 == 0 { [&none, &cfg, &cfg, &none] } else { [&cfg, &none, &none, &cfg] };
        for (pos, c) in order.into_iter().enumerate() {
            for ph in &phases {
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
        if sequential && r + 1 >= SEQ_MIN && r + 1 < rounds {
            if !verification_coverage(&runs, &phases, weights, r + 1) { continue; }
            let observed = rows_of(&runs, &tags);
            let d = block_diffs(joint_utility(&vruns(&observed, weights)).into_iter());
            if d.len() == r + 1 && seq_decided(&d, looks) { decided_at = Some(r + 1); eprintln!("\ndecided after {} ABBA block(s): stopping", r + 1); break; }
        }
    }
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
    let prows = rows_of(&runs, &tags);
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
    println!("\nverify \"{name}\" for {}: {blocks} ABBA block(s), gains as paired B-A differences per block:", goal.label());
    for (k, x) in &objectives { println!("  {k:<16} {:+6.1} % ± {:.1}", x[0].as_f64().unwrap_or(0.0) * 100.0, x[1].as_f64().unwrap_or(0.0) * 100.0); }
    // Sequential: the verdict is read at the per-look level, as the stopping rule was (else repeated looks inflate it).
    let (lo, hi) = match (&gain, sequential) {
        (Some(g), true) => { let h = t_crit(g.n - 1, SEQ_ALPHA / looks as f64) * g.se; (g.mean - h, g.mean + h) }
        (Some(g), false) => (g.lo, g.hi),
        _ => (f64::NAN, f64::NAN),
    };
    match &gain {
        Some(g) => println!("  weighted gain    {um:+.3} ± {use_:.3} ({} CI {lo:+.3} .. {hi:+.3}, t with {} df)  -> {}",
                            if sequential { format!("sequential, {looks} look(s) at {:.2} %", 100.0 * SEQ_ALPHA / looks as f64) } else { "95 %".into() }, g.n - 1,
                            if lo > 0.0 { "better than the boot state" } else if hi < 0.0 { "WORSE than the boot state" } else { "no credible difference" }),
        None => println!("  weighted gain    not measurable: fewer than two complete ABBA blocks"),
    }
    for (g, p) in &others {
        match p { Some(p) => println!("  {:<16} {:+.3} ± {:.3} (95 % CI {:+.3} .. {:+.3})", g.key(), p.mean, p.se, p.lo, p.hi),
                  None => println!("  {:<16} not measurable", g.key()) }
    }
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
    if !unmeasured.is_empty() {
        println!("  not covered      {} of {} change(s) also act where nothing was measured: {}", unmeasured.len(), cfg.len(),
                 unmeasured.iter().map(|u| format!("{} ({})", u["key"].as_str().unwrap_or("?"),
                     match u["phases"].as_array() { Some(p) if !p.is_empty() => p.iter().filter_map(Value::as_str).collect::<Vec<_>>().join(", "), _ => "no benchmark".into() })).collect::<Vec<_>>().join(", "));
    }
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
fn predcheck_eligible(complete: bool, restored: bool, drifted: &[String], modelled: usize, changes: usize) -> bool {
    complete && restored && drifted.is_empty() && modelled == changes && changes > 0
}

/// Prediction comparison uses only compatible complete measurements, unlike
/// the descriptive objective intervals which can show partial evidence.
#[allow(clippy::too_many_arguments)]
fn verification_prediction(complete: bool, restored: bool, drifted: &[String], modelled: usize, changes: usize,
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
fn verification_passes(blocks: usize, skipped: &[String], lower_bound: f64, oom_events: usize) -> bool {
    blocks >= 3 && skipped.is_empty() && lower_bound.is_finite() && lower_bound > 0.0 && oom_events == 0
}

/// (round, position) tags of one phase's kept verify runs.
fn tags_of(tags: &BTreeMap<usize, Vec<(usize, usize)>>, pi: usize) -> Vec<(usize, usize)> { tags.get(&pi).cloned().unwrap_or_default() }

/// All scheduled slots must use the same actual finite metric vocabulary in
/// each phase. The normal model's 80% coverage is useful for learning but not
/// sufficient for an authorization receipt. Each weighted objective must exist.
fn verification_coverage(runs: &BTreeMap<usize, Vec<Run>>, phases: &[Phase], weights: Weights, blocks: usize) -> bool {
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
fn vruns(prows: &[(Phase, Vec<Row>, Vec<(usize, usize)>)], weights: Weights) -> Vec<Vec<VRun>> {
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
const SEQ_MIN: usize = 3;
const SEQ_ALPHA: f64 = 0.05;

/// Whether the block differences `d` already decide: their t interval at SEQ_ALPHA / looks excludes 0.
fn seq_decided(d: &[f64], looks: usize) -> bool {
    let Some(p) = paired_stats(d) else { return false };
    d.len() >= SEQ_MIN && p.mean.abs() > t_crit(p.n - 1, SEQ_ALPHA / looks.max(1) as f64) * p.se
}

fn round3(x: f64) -> f64 { if x.is_finite() { (x * 1000.0).round() / 1000.0 } else { f64::NAN } }

/// One kept verify run of one phase: its ABBA round and position (0..4), the side (B = the preset),
/// its objectives and its goal utility in that phase.
struct VRun { round: usize, pos: usize, b: bool, y: [f64; 4], u: f64 }

/// The goal utility of every run slot (round, position) summed over the phases - only slots every
/// phase measured: summing by index paired one phase's run with another round's run of the next
/// once a run dropped out.
fn joint_utility(phases: &[Vec<VRun>]) -> Vec<(usize, bool, f64)> {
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
fn block_diffs(xs: impl Iterator<Item = (usize, bool, f64)>) -> Vec<f64> {
    let mut by: BTreeMap<usize, [(f64, usize); 2]> = BTreeMap::new();
    for (r, b, v) in xs { let e = &mut by.entry(r).or_insert([(0.0, 0); 2])[b as usize]; e.0 += v; e.1 += 1; }
    by.values().filter(|s| s[0].1 == 2 && s[1].1 == 2 && s.iter().all(|x| x.0.is_finite())).map(|s| (s[1].0 - s[0].0) / 2.0).filter(|x| x.is_finite()).collect()
}

/// Mean of paired differences, its standard error and a 95 % t interval. None with fewer than 2.
struct Paired { mean: f64, se: f64, lo: f64, hi: f64, n: usize }
fn paired_stats(d: &[f64]) -> Option<Paired> {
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
fn paired_interval(p: Option<&Paired>, alpha: f64) -> Value {
    let Some(p) = p else { return Value::Null };
    let h = t_crit(p.n - 1, alpha) * p.se;
    if !h.is_finite() || !(p.mean - h).is_finite() || !(p.mean + h).is_finite() { return Value::Null; }
    json!({"mean":p.mean, "se":p.se, "blocks":p.n, "ci":[p.mean-h,p.mean+h], "level":1.0-alpha})
}

/// Two-sided 95 % quantile of Student's t with `df` degrees of freedom.
fn t975(df: usize) -> f64 {
    const T: [f64; 30] = [12.706, 4.303, 3.182, 2.776, 2.571, 2.447, 2.365, 2.306, 2.262, 2.228, 2.201, 2.179, 2.160, 2.145, 2.131,
                          2.120, 2.110, 2.101, 2.093, 2.086, 2.080, 2.074, 2.069, 2.064, 2.060, 2.056, 2.052, 2.048, 2.045, 2.042];
    if df == 0 { f64::INFINITY } else if df <= 30 { T[df - 1] } else { 1.96 + 2.4 / df as f64 }
}

// ── CPU-GPU power coupling ───────────────────────────────────────────────────

fn nvidia_smi() -> Option<&'static std::path::Path> {
    ["/usr/bin/nvidia-smi", "/bin/nvidia-smi", "/opt/bin/nvidia-smi"].into_iter().map(std::path::Path::new).find(|p| centurion_helpers::trusted_path(p))
}

/// One nvidia-smi query, bounded in time and output: a driver that stops answering must not hold the
/// restore of the CPU setting the coupling measurement changed.
fn nvidia_query(exe: &std::path::Path, query: &str) -> Option<String> {
    let out = centurion_helpers::child_output::run(exe, &[format!("--query-gpu={query}"), "--format=csv,noheader,nounits".to_owned()],
                                                   Duration::from_secs(2), 4096).ok()?;
    (out.code == Some(0)).then_some(out.stdout)
}

fn nvidia_sample_from(exe: &std::path::Path) -> Option<(f64, f64, f64)> {
    let t = nvidia_query(exe, "power.draw,clocks.gr,utilization.gpu")?;
    let v: Vec<f64> = t.lines().next()?.split(',').filter_map(|x| x.trim().parse().ok()).collect();
    (v.len() == 3).then(|| (v[0], v[1], v[2]))
}

fn nvidia_sample() -> Option<(f64, f64, f64)> { nvidia_sample_from(nvidia_smi()?) }

/// The GPU the coupling measures (bus id and name): the same one must answer at the start and the end.
fn nvidia_identity() -> Option<String> {
    nvidia_query(nvidia_smi()?, "pci.bus_id,name").and_then(|t| t.lines().next().map(str::to_owned))
}

/// CPU, GPU and GPU-clock readings of each CPU state, each pair low -> high CPU power.
fn coupling_line(c: [f64; 2], g: [f64; 2], k: [f64; 2], util_min: f64) -> String {
    format!("CPU {:.1} -> {:.1} W, GPU {:.1} -> {:.1} W, GPU clock {:.0} -> {:.0} MHz, GPU busy >= {util_min:.0} %", c[0], c[1], g[0], g[1], k[0], k[1])
}

/// `--gpu-coupling`: while a GPU-bound game or benchmark runs, the CPU's power is switched between
/// two levels (EPP performance / power, else boost on / off) in 15 s blocks, and what the GPU's
/// power and clock do in response is read: how many of the watts the CPU saves the GPU really gets
/// (Dynamic Boost), and how much clock a GPU watt buys. Autotune's gaming goal uses it to credit CPU
/// power savings as GPU throughput.
fn coupling_main(cal: &mut Calibration, secs: u64) -> Result<(), String> {
    if !centurion_helpers::dgpu_usable() { return Err("the NVIDIA dGPU is off or not usable".into()); }
    let (_, _, util) = nvidia_sample().ok_or("nvidia-smi gives no reading")?;
    if util < 70.0 { return Err(format!("GPU utilisation {util:.0} %: start a GPU-bound game or benchmark first (windowed is fine), then run this")); }
    // While dynamic EPP is on the kernel owns EPP (writes are refused or undone at the next power event):
    // the boost switch is the lever then.
    let epp_ok = tune::find("cpu.epp").is_some_and(|t| !tune::files(t).is_empty())
        && tune::find("cpu.dynamic_epp").and_then(tune::current).as_deref() != Some("enabled");
    let (key, hi, lo) = if epp_ok { ("cpu.epp", "performance", "power") } else { ("cpu.boost", "1", "0") };
    // The coupling holds for one profile, power source, set of limits, adapter and GPU: recorded with the
    // result, and the same at the end (CPU EPP / boost, which this run switches itself, are not part of it).
    let context0 = centurion_helpers::calctx::coupling_context(&centurion_helpers::calctx::capture(None));
    let gpu0 = nvidia_identity();
    let mut j = Journal::default();
    let blocks = ((secs / 15).max(4) / 2 * 2) as usize;
    eprintln!("coupling: {blocks} blocks of 15 s, {key} {hi} / {lo} alternating; keep the game running");
    let mut acc: [Vec<(f64, f64, f64, f64)>; 2] = [Vec::new(), Vec::new()];
    for b in 0..blocks {
        if STOP.load(Ordering::SeqCst) { break; }
        let high = b % 2 == 0;
        if let Err(e) = j.set(key, if high { hi } else { lo }) {
            let errs = j.restore();
            return Err(if errs.is_empty() { format!("{key}: {e}") } else { format!("{key}: {e}; restoration incomplete: {}", errs.join("; ")) });
        }
        std::thread::sleep(Duration::from_secs(3));
        for _ in 0..12 {
            if STOP.load(Ordering::SeqCst) { break; }
            let ((), cpu) = bench::with_pkg_power(|| std::thread::sleep(Duration::from_millis(800)));
            if let (Some(c), Some((g, clk, u))) = (cpu, nvidia_sample()) { acc[high as usize].push((c, g, clk, u)); }
        }
        eprint!("\r  block {}/{blocks}", b + 1);
    }
    let errs = j.restore();
    if !errs.is_empty() { return Err(format!("restoration incomplete: {}", errs.join("; "))); }
    if STOP.load(Ordering::SeqCst) { return Err("coupling interrupted".into()); }
    eprintln!();
    let context1 = centurion_helpers::calctx::coupling_context(&centurion_helpers::calctx::capture(None));
    if context1 != context0 || nvidia_identity() != gpu0 {
        return Err("the power context (profile, power source, limits, adapter) or the GPU changed during the measurement: nothing stored".into());
    }
    let mean = |v: &[(f64, f64, f64, f64)], f: fn(&(f64, f64, f64, f64)) -> f64| v.iter().map(f).sum::<f64>() / v.len().max(1) as f64;
    let (lo_s, hi_s) = (&acc[0], &acc[1]);
    if lo_s.len() < 10 || hi_s.len() < 10 { return Err("too few readings".into()); }
    let (c_hi, c_lo) = (mean(hi_s, |x| x.0), mean(lo_s, |x| x.0));
    let (g_hi, g_lo) = (mean(hi_s, |x| x.1), mean(lo_s, |x| x.1));
    let (k_hi, k_lo) = (mean(hi_s, |x| x.2), mean(lo_s, |x| x.2));
    let util_min = mean(hi_s, |x| x.3).min(mean(lo_s, |x| x.3));
    let dc = c_hi - c_lo;
    if dc < 3.0 { return Err(format!("the CPU power hardly moved ({dc:.1} W): the game does not load the CPU enough to measure this")); }
    let c = (-(g_hi - g_lo) / dc).clamp(0.0, 1.5);
    let eps = ((g_lo / g_hi).ln().abs() > 0.02).then(|| ((k_lo / k_hi).ln() / (g_lo / g_hi).ln()).clamp(0.0, 1.0));
    let reliable = util_min >= 85.0;
    println!("{}", coupling_line([c_lo, c_hi], [g_lo, g_hi], [k_lo, k_hi], util_min));
    println!("coupling: the GPU gets {:.0} % of a watt the CPU saves; clock per GPU power (elasticity) {}{}", c * 100.0,
             eps.map_or("not measurable (GPU power hardly moved)".into(), |e| format!("{e:.2}")),
             if reliable { "" } else { " - the GPU was not fully busy in both states (CPU-bound moments): treat as a rough figure" });
    cal.coupling = Some(json!({"c": round3(c), "eps": eps.map(round3), "cpu_w": round3(c_hi), "gpu_w": round3(g_hi), "util_min": util_min.round(),
                               "lever": key, "reliable": reliable, "t": now(), "context": context0, "gpu": gpu0}));
    save(cal)
}

/// Whether the signature holds no result at all, the side measurements (coupling, Wi-Fi) included.
fn nothing_measured(c: &Calibration) -> bool {
    c.keys.is_empty() && c.rows.is_empty() && c.coupling.is_none() && c.wifi.is_none() && c.wifi_rows.is_empty()
}

// ── Wi-Fi power save ────────────────────────────────────────────────────────

/// What a probe measured: `lat` = how much shorter the answers are without power save (log-ratio against a
/// frame, + = better without; 0 = no difference the probe can tell); per state the typical answer and
/// the one 9 of 10 stay under (ms).
struct WifiEffect { lat: f64, on: [f64; 2], off: [f64; 2], sent: usize, lost: usize }

/// How long an answer is waited for; a lost one counts as this long.
const PING_WAIT_MS: f64 = 1000.0;
/// How long a restarted adapter may take to connect again.
const WIFI_BACK: Duration = Duration::from_secs(45);
/// Share of lost answers in a state above which the gateway or the radio link is no measure of power save.
const WIFI_MAX_LOSS: f64 = 0.10;
/// How far from zero a 95 % interval may reach and still show that power save makes no difference (log-ratio).
const WIFI_NONE: f64 = 0.1;
/// Blocks of one probe per four: off, on, on, off, so a slow drift hits both states alike.
fn wifi_block_on(b: usize) -> bool { b % 4 == 1 || b % 4 == 2 }

/// Typical and 90 % answer time of `v` (sorted here).
fn ping_levels(v: &mut [f64]) -> [f64; 2] {
    v.sort_by(|a, b| a.total_cmp(b));
    let at = |q: f64| v.get(((v.len() as f64 - 1.0) * q).round() as usize).copied().unwrap_or(f64::NAN);
    [at(0.5), at(0.9)]
}

/// The effect of a probe's blocks (power save on?, answer times). Neighbouring blocks are compared in pairs;
/// a 95 % interval that holds zero says "none" only when it is narrow, and nothing at all when it is wide.
fn wifi_effect(blocks: &[(bool, Vec<Option<f64>>)]) -> Result<WifiEffect, String> {
    if blocks.len() < 8 { return Err(format!("only {} block(s) measured", blocks.len())); }
    let (mut all, mut sent, mut lost) = ([Vec::new(), Vec::new()], [0usize; 2], [0usize; 2]);
    let mut level = Vec::with_capacity(blocks.len());
    for (on, pings) in blocks {
        let i = usize::from(*on);
        sent[i] += pings.len();
        lost[i] += pings.iter().filter(|p| p.is_none()).count();
        let mut ms: Vec<f64> = pings.iter().map(|p| p.unwrap_or(PING_WAIT_MS)).collect();
        if ms.is_empty() { return Err("a block without pings".into()); }
        let frame = calib::FRAME_US / 1000.0;
        level.push(ping_levels(&mut ms).iter().map(|x| (x + frame).ln()).sum::<f64>() / 2.0);
        all[i].extend(ms);
    }
    for i in 0..2 {
        if sent[i] == 0 || lost[i] as f64 > WIFI_MAX_LOSS * sent[i] as f64 {
            return Err(format!("the gateway left {} of {} pings unanswered {} the sleep", lost[i], sent[i], if i == 1 { "with" } else { "without" }));
        }
    }
    let diffs: Vec<f64> = blocks.chunks_exact(2).zip(level.chunks_exact(2)).filter(|(b, _)| b[0].0 != b[1].0)
        .map(|(b, l)| if b[0].0 { l[0] - l[1] } else { l[1] - l[0] }).collect();
    let p = paired_stats(&diffs).ok_or("too few pairs of blocks")?;
    let lat = if p.lo > 0.0 || p.hi < 0.0 { p.mean.clamp(-1.0, 1.0) }
        else if p.lo >= -WIFI_NONE && p.hi <= WIFI_NONE { 0.0 }
        else { return Err("the answer times were too noisy to tell (keep the network idle, or measure longer with --secs)".into()) };
    let [mut off, mut on] = all;
    Ok(WifiEffect { lat, on: ping_levels(&mut on), off: ping_levels(&mut off), sent: sent[0] + sent[1], lost: lost[0] + lost[1] })
}

const WIFI_PS: &str = "net.wifi_power_save";

/// What makes a changed setting count: nothing more, a new start of the interface (it connects again), or of the driver.
#[derive(Clone, Copy, Debug, PartialEq)]
enum WifiRestart { No, Interface, Driver }

/// The two values a probe compares, [sleep off, sleep on], and what makes them count. `adapter` as `bench::wifi_adapter`
/// names it: driver, and on PCI the model.
fn wifi_states(key: &str, adapter: &str, live: &str) -> Result<([String; 2], WifiRestart), String> {
    let (driver, pci) = (adapter.split(' ').next().unwrap_or(""), adapter.contains(' '));
    let two = |off: &str, on: &str| [off.to_owned(), on.to_owned()];
    match key {
        WIFI_PS => Ok((two("0", "1"), WifiRestart::No)),
        "net.rtw88_no_deep_sleep" if driver.starts_with("rtw_") => Ok((two("1", "0"), WifiRestart::Interface)),
        // The driver has this sleep on PCI cards only, and settles it once, when it takes the card over.
        "net.rtw89_no_sleep" if driver.starts_with("rtw89_") && pci => Ok((two("1", "0"), WifiRestart::Driver)),
        "net.iwlwifi_uapsd" if driver == "iwlwifi" => {
            // Bit 0: not towards an access point. The other bit is about direct links and stays as it is.
            let bits: u8 = live.parse().ok().filter(|b| *b <= 3).ok_or("its live value cannot be read")?;
            Ok((two(&(bits | 1).to_string(), &(bits & !1).to_string()), WifiRestart::Interface))
        }
        k if calib::WIFI_KEYS.contains(&k) => Err(format!("{k} does nothing for this adapter ({adapter})")),
        k => Err(format!("{k} is no Wi-Fi sleep setting (one of {})", calib::WIFI_KEYS.join(", "))),
    }
}

/// Starts the interface, or the driver on its card, again. The network manager connects as it does after a wake-up.
fn wifi_restart(iface: &str, how: WifiRestart, card: &std::path::Path, driver: &std::path::Path) -> Result<(), String> {
    match how {
        WifiRestart::No => Ok(()),
        WifiRestart::Interface => {
            bench::set_link_up(iface, false)?;
            std::thread::sleep(Duration::from_millis(500));
            bench::set_link_up(iface, true)
        }
        WifiRestart::Driver => {
            let id = card.file_name().and_then(|n| n.to_str()).ok_or("no device name")?;
            let bound = || card.join("driver").exists();
            if bound() { std::fs::write(driver.join("unbind"), id).map_err(|e| format!("{id}: cannot let go of the driver: {e}"))?; }
            for _ in 0..3 {
                std::thread::sleep(Duration::from_millis(500));
                let _ = std::fs::write(driver.join("bind"), id);
                if bound() { return Ok(()); }
            }
            Err(format!("{id}: the driver did not take the card back; Wi-Fi returns with the next start of the computer"))
        }
    }
}

/// The adapter a probe restarts. A process killed between "off" and "on" leaves no Wi-Fi behind, so this is written
/// before the first restart and removed after the last one, with the original setting back in place.
#[derive(Clone, Debug, PartialEq)]
struct WifiCard { iface: String, how: WifiRestart, card: PathBuf, driver: PathBuf }

impl WifiCard {
    fn encode(&self) -> String {
        json!({"iface": self.iface, "restart": if self.how == WifiRestart::Driver { "driver" } else { "interface" }, "card": self.card, "driver": self.driver}).to_string()
    }
    fn decode(text: &str) -> Option<WifiCard> {
        let v: Value = serde_json::from_str(text).ok()?;
        let path = |k: &str, root: &str| v[k].as_str().map(PathBuf::from)
            .filter(|p| p.starts_with(root) && p.components().all(|c| c != std::path::Component::ParentDir));
        Some(WifiCard {
            iface: v["iface"].as_str().filter(|i| !i.is_empty() && !i.contains('/') && *i != "." && *i != "..")?.to_owned(),
            how: match v["restart"].as_str()? { "driver" => WifiRestart::Driver, "interface" => WifiRestart::Interface, _ => return None },
            card: path("card", "/sys/devices")?, driver: path("driver", "/sys/bus")?,
        })
    }
    /// Starts the adapter again. One that was taken out meanwhile has nothing to go back to; a name that
    /// belongs to another adapter by now is left alone.
    fn back(&self, restart: impl FnOnce(&WifiCard) -> Result<(), String>) -> Result<(), String> {
        if !self.card.exists() { return Ok(()); }
        if self.how == WifiRestart::Interface && !self.card.join("net").join(&self.iface).exists() {
            return Err(format!("{}: the Wi-Fi interface is gone from its adapter", self.iface));
        }
        restart(self)
    }
}

/// Brings back the adapter of an unfinished probe; nothing to do without a record.
fn wifi_back() -> Result<(), String> {
    if !centurion_helpers::calctx::recovery_exists(WIFI_JOURNAL) { return Ok(()); }
    let w = centurion_helpers::read_root_file(WIFI_JOURNAL, 4096).as_deref().and_then(WifiCard::decode).ok_or("Wi-Fi journal unreadable; retained")?;
    w.back(|w| wifi_restart(&w.iface, w.how, &w.card, &w.driver))?;
    std::fs::remove_file(WIFI_JOURNAL).map_err(|e| format!("Wi-Fi journal: {e}"))
}

/// `--wifi-probe`: 802.11 power save off and on in 15 s blocks, while the local gateway (and nothing else) is
/// pinged about twice a second: what a packet after a quiet moment waits for the radio. Autotune takes it in place
/// of its estimate. The setting goes back whatever happens; the network's name and addresses are not stored.
/// With one of `calib::WIFI_KEYS` the same for the adapter's own sleep, which needs a new connection at every change.
fn wifi_main(cal: &mut Calibration, secs: u64, key: &str) -> Result<(), String> {
    let t = tune::find(WIFI_PS).ok_or("no Wi-Fi power save setting")?;
    let row = tune::find(key).ok_or_else(|| format!("{key}: no such setting"))?;
    if tune::wireless_pm_locked() { return Err("the wireless power management switch holds power save off: turn the switch off first".into()); }
    let live = tune::current(t).ok_or("power save cannot be read (is iw installed, and Wi-Fi on?)")?;
    if live != "0" && live != "1" { return Err("the Wi-Fi interfaces differ in power save: set one value first".into()); }
    if key != WIFI_PS && live != "1" { return Err("Wi-Fi power save is off, and the adapter sleeps only while it is on: turn it on first".into()); }
    let route = || std::fs::read_to_string("/proc/net/route").ok().and_then(|r| bench::wireless_gateway(&r, &bench::is_wireless));
    let (iface, gw) = route().ok_or("no IPv4 gateway behind a Wi-Fi interface: connect to a Wi-Fi network first")?;
    let adapter = bench::wifi_adapter(&iface).ok_or("the Wi-Fi adapter's driver cannot be read")?;
    let (values, restart) = wifi_states(key, &adapter, &tune::current(row).ok_or_else(|| format!("{key} is not on this machine"))?)?;
    let card = std::fs::canonicalize(format!("/sys/class/net/{iface}/device")).map_err(|e| format!("{iface}: {e}"))?;
    let driver = std::fs::canonicalize(card.join("driver")).map_err(|e| format!("{iface}: {e}"))?;
    // Counts every loss and return of the link: a reconnect in between compares two different links.
    let link = || std::fs::read_to_string(format!("/sys/class/net/{iface}/carrier_changes")).ok();
    let mut link0 = link();
    let wait = Duration::from_millis(PING_WAIT_MS as u64);
    let mut pinger = bench::Pinger::new(&iface, gw)?;
    if (0..5).filter(|_| pinger.ping(wait).is_some()).count() < 3 { return Err("the gateway does not answer pings: nothing can be measured on this network".into()); }
    let n = ((secs / 15).max(8) / 4 * 4) as usize;
    eprintln!("wifi: {n} blocks of 15 s, {} off / on alternating on {iface}; only the gateway is pinged. Leave the network idle", if key == WIFI_PS { "power save" } else { "the adapter's sleep" });
    if restart != WifiRestart::No { eprintln!("wifi: the connection drops for some seconds at every change, {} times in all", n / 2 + 2); }
    let connected = || -> Option<bench::Pinger> {
        let t0 = Instant::now();
        while t0.elapsed() < WIFI_BACK && !STOP.load(Ordering::SeqCst) {
            std::thread::sleep(Duration::from_millis(500));
            if route() != Some((iface.clone(), gw)) { continue; }
            if let Some(p) = bench::Pinger::new(&iface, gw).ok().and_then(|mut p| p.ping(wait).map(|_| p)) { return Some(p); }
        }
        None
    };
    // The value the adapter runs with; what it started with is not known.
    let mut running: Option<&str> = None;
    let mut rng = Rng::new(now());
    let mut j = Journal::default();
    let mut blocks = Vec::with_capacity(n);
    let mut failed = None;
    for b in 0..n {
        if STOP.load(Ordering::SeqCst) { failed = Some("interrupted: nothing stored".to_owned()); break; }
        let (on, t0) = (wifi_block_on(b), Instant::now());
        let v = values[usize::from(on)].as_str();
        if let Err(e) = j.set(key, v) { failed = Some(format!("{key}: {e}")); break; }
        let mut t0 = t0;
        if restart != WifiRestart::No && running != Some(v) {
            if running.is_none() {
                let w = WifiCard { iface: iface.clone(), how: restart, card: card.clone(), driver: driver.clone() };
                if let Err(e) = centurion_helpers::write_root_file(WIFI_JOURNAL, w.encode().as_bytes()) { failed = Some(e); break; }
            }
            running = Some(v);
            if let Err(e) = wifi_restart(&iface, restart, &card, &driver) { failed = Some(e); break; }
            let Some(p) = connected() else { failed = Some(format!("Wi-Fi did not connect again within {} s: nothing stored", WIFI_BACK.as_secs())); break };
            pinger = p;
            link0 = link();
            t0 = Instant::now();
        }
        std::thread::sleep(Duration::from_secs(2));
        let mut pings = Vec::new();
        while t0.elapsed() < Duration::from_secs(15) && !STOP.load(Ordering::SeqCst) {
            pings.push(pinger.ping(wait));
            // Uneven gaps: an even one could always meet the same point between two beacons.
            std::thread::sleep(Duration::from_millis(400 + (rng.unit() * 200.0) as u64));
        }
        if tune::current(row).as_deref() != Some(v) || (key != WIFI_PS && tune::current(t).as_deref() != Some("1")) {
            failed = Some("another program changed power save during the probe: nothing stored".into()); break;
        }
        if link() != link0 || route().as_ref() != Some(&(iface.clone(), gw)) { failed = Some("the Wi-Fi connection changed during the probe: nothing stored".into()); break; }
        blocks.push((on, pings));
        eprint!("\r  block {}/{n}", b + 1);
    }
    eprintln!();
    let errs = j.restore();
    // The adapter still runs with the last value tried.
    let back = wifi_back();
    if !errs.is_empty() { return Err(format!("restoration incomplete: {}", errs.join("; "))); }
    back?;
    if let Some(e) = failed { return Err(e); }
    if STOP.load(Ordering::SeqCst) { return Err("interrupted: nothing stored".into()); }
    let e = wifi_effect(&blocks).map_err(|e| format!("{e}: nothing stored"))?;
    println!("gateway answers, typical / 9 of 10 within: with the sleep {:.1} / {:.1} ms, without {:.1} / {:.1} ms ({} pings, {} lost)", e.on[0], e.on[1], e.off[0], e.off[1], e.sent, e.lost);
    println!("{}", if e.lat > 0.0 { "the sleep makes the first packet after a quiet moment wait; autotune weighs that against the radio's power (an estimate)" }
             else if e.lat < 0.0 { "answers were faster with the sleep on" } else { "no difference this probe can tell" });
    let mut found = json!({"adapter": adapter, "lat": round3(e.lat), "on_ms": e.on.map(round3), "off_ms": e.off.map(round3), "sent": e.sent, "lost": e.lost, "t": now()});
    if key == WIFI_PS { cal.wifi = Some(found); } else {
        found["awake"] = json!(values[0]);
        found["asleep"] = json!(values[1]);
        cal.wifi_rows.insert(key.to_owned(), found);
    }
    save(cal)
}

#[cfg(test)]
mod tests {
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
}

/// Decision-quality regression on synthetic machines (roadmap B1); kept outside `src/bin` so cargo
/// does not take it for a binary.
#[cfg(test)]
#[path = "../calsim.rs"]
mod calsim;

#[cfg(test)]
mod sim {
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
}
