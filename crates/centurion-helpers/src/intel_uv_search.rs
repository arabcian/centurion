//! Automatic Intel undervolt search (XTU Speed Optimizer / AI Assist counterpart, conservative).
//!
//! Core + cache (one plane since Skylake) are lowered together in `step` mV steps. Each step runs
//! centurion-cpustress core by core (AVX2, SSE when the CPU has none) and fails on a wrong result,
//! a machine check or a lockup in the kernel log. A light phase follows (`idle` seconds: short bursts
//! hopping between the cores, then nothing at all), because low offsets often fail at idle voltage only.
//! The iGPU plane is searched the same way with centurion-gpustress (computed values checked) on the
//! Intel GPU; there a GPU hang in the kernel log fails the step too. The value under test is written to disk (and
//! synced) before it is applied: if the machine dies, the next run sees a test left over from an
//! earlier boot and counts that value as failed. The result is the last passing value plus a
//! MARGIN_MV safety margin; it is applied, never stored as the boot profile by itself. Every other
//! voltage plane keeps the offset it had when the run started.
//!
//! Limits: a corrected machine check reaches the kernel log at once through CMCI, but where the
//! kernel polls instead (mce check_interval, 300 s by default) it can show up during a later step
//! and fail that one; MARGIN_MV covers the step in between. A kernel log that cannot be read
//! fails the step (and stops a run before it starts).
//!
//!   /var/lib/centurion/intel-uv-search.json  (root-owned)
//!   {"plane", "step", "floor", "seconds", "idle", "good", "testing"?, "failed"?, "boot"}

use crate::intel_uv::{self, Profile};
use serde_json::{json, Value};
use std::sync::atomic::{AtomicBool, Ordering};

pub const STATE_FILE: &str = "/var/lib/centurion/intel-uv-search.json";
/// Added back (towards 0 mV) to the last passing offset.
pub const MARGIN_MV: f64 = 10.0;

/// What is searched: the planes written together.
#[derive(Debug, Clone, Copy, PartialEq)]
pub enum Target { Core, Gpu }

impl Target {
    pub fn parse(s: &str) -> Option<Target> { match s { "core" => Some(Target::Core), "gpu" => Some(Target::Gpu), _ => None } }
    fn key(self) -> &'static str { match self { Target::Core => "core", Target::Gpu => "gpu" } }
    fn planes(self) -> &'static [(&'static str, u64)] { match self { Target::Core => &[("core", 0), ("cache", 2)], Target::Gpu => &[("gpu", 1)] } }
    fn label(self) -> &'static str { match self { Target::Core => "core and cache", Target::Gpu => "the iGPU" } }
}

#[derive(Debug, Clone, PartialEq)]
pub struct Search {
    pub target: Target,
    /// Seconds of light load and idle after each step's stress run; 0 = none.
    pub idle: u64,
    pub step: f64, pub floor: f64, pub seconds: u64, pub good: f64, pub testing: Option<f64>, pub failed: Option<f64>, pub boot: String,
    /// A return to `good` that could not be verified: the next run restores it before anything else.
    pub recovery: Option<f64>,
}

#[derive(Debug, PartialEq)]
pub enum Next { Test(f64), Done(String) }

impl Search {
    pub fn new(step: f64, floor: f64, seconds: u64) -> Result<Search, String> {
        if !(1.0..=25.0).contains(&step) { return Err("step must be 1..25 mV".into()); }
        let lo = crate::intel_uv::uv_floor_mv();
        if !(lo..=-5.0).contains(&floor) { return Err(format!("floor must be {lo}..-5 mV on this CPU")); }
        if !(5..=600).contains(&seconds) { return Err("seconds per core must be 5..600".into()); }
        Ok(Search { target: Target::Core, idle: 0, step, floor, seconds, good: 0.0, testing: None, failed: None, boot: String::new(), recovery: None })
    }

    pub fn with(mut self, target: Target, idle: u64) -> Result<Search, String> {
        if idle != 0 && !(10..=600).contains(&idle) { return Err("idle must be 0 or 10..600 seconds".into()); }
        (self.target, self.idle) = (target, idle);
        Ok(self)
    }

    /// What to do now. A test still marked in the state belongs either to an earlier boot (the
    /// machine died under it: failed) or to this one (the run was killed: test it again).
    pub fn next(&mut self, boot_now: &str) -> Next {
        if let Some(t) = self.testing {
            if self.boot != boot_now {
                self.testing = None;
                self.failed = Some(t);
                return Next::Done(format!("the machine went down while testing {t} mV — counted as failed"));
            }
            return Next::Test(t);
        }
        if let Some(f) = self.failed { return Next::Done(format!("{f} mV failed")); }
        let cand = self.good - self.step;
        if cand < self.floor { return Next::Done(format!("reached the floor {} mV", self.floor)); }
        Next::Test(cand)
    }

    pub fn record(&mut self, mv: f64, pass: bool) {
        self.testing = None;
        if pass { self.good = mv } else { self.failed = Some(mv) }
    }

    /// The offset to use: the last passing one plus the margin, never positive.
    pub fn result(&self) -> f64 { (self.good + MARGIN_MV).min(0.0) }

    pub fn to_json(&self) -> Value {
        json!({"plane": self.target.key(), "idle": self.idle, "step": self.step, "floor": self.floor, "seconds": self.seconds, "good": self.good,
               "testing": self.testing, "failed": self.failed, "boot": self.boot, "recovery": self.recovery})
    }

    pub fn from_json(v: &Value) -> Option<Search> {
        let mut s = Search::new(v["step"].as_f64()?, v["floor"].as_f64()?, v["seconds"].as_u64()?).ok()?;
        // Both are missing in a search started by an older version: core + cache, no light phase.
        let target = if v["plane"].is_null() { Target::Core } else { Target::parse(v["plane"].as_str()?)? };
        s = s.with(target, if v["idle"].is_null() { 0 } else { v["idle"].as_u64()? }).ok()?;
        s.good = v["good"].as_f64().filter(|g| (s.floor..=0.0).contains(g))?;
        // `testing` is applied again as it is (same boot): it, like `failed`, must lie in floor..0 too.
        let offset = |k: &str| match &v[k] {
            Value::Null => Some(None),
            x => x.as_f64().filter(|m| (s.floor..=0.0).contains(m)).map(Some),
        };
        s.testing = offset("testing")?;
        s.failed = offset("failed")?;
        s.recovery = offset("recovery")?;
        s.boot = v["boot"].as_str()?.to_owned();
        Some(s)
    }
}

pub fn load() -> Option<Search> {
    Search::from_json(&serde_json::from_str(&crate::read_root_file(STATE_FILE, 16 * 1024)?).ok()?)
}

fn save(s: &Search) -> Result<(), String> {
    crate::secure_dir("/var/lib/centurion")?;
    crate::write_root_file(STATE_FILE, s.to_json().to_string().as_bytes())?;
    unsafe { libc::sync() };  // on disk before the value is applied: a crash must find it
    Ok(())
}

pub fn clear() { let _ = std::fs::remove_file(STATE_FILE); }

/// The searched planes at `mv`; every other plane keeps the offset it had when the search started
/// (`apply_ex` would otherwise put the planes a profile leaves out back to 0 mV).
fn profile(t: Target, mv: f64, others: &[(&'static str, u64, f64)]) -> Profile {
    let mut voltage: Vec<_> = t.planes().iter().map(|&(k, i)| (k, i, mv)).collect();
    voltage.extend_from_slice(others);
    Profile { voltage, allow_positive: others.iter().any(|o| o.2 > 0.0), ..Default::default() }
}

/// Current offsets of the planes the search does not touch (non-zero ones only).
fn other_planes(t: Target) -> Result<Vec<(&'static str, u64, f64)>, String> {
    let msr = intel_uv::Msr::open(true).map_err(|e| format!("/dev/cpu/0/msr: {e}"))?;
    let planes: Vec<(&'static str, u64)> = intel_uv::cpu_planes().filter(|p| !t.planes().iter().any(|q| q.0 == p.0)).map(|p| (p.0, p.1)).collect();
    other_planes_from(&planes, |idx| msr.mailbox(intel_uv::uv_read_cmd(idx)).map_err(|e| e.to_string()))
}

/// Every write of the search rewrites all planes (`apply_ex` puts a plane the profile leaves out back to
/// 0 mV), so each one must have a verified starting value: a read error or a non-zero mailbox status is
/// not "0 mV" and stops the search before anything is written.
fn other_planes_from(planes: &[(&'static str, u64)], mut read: impl FnMut(u64) -> Result<u64, String>)
    -> Result<Vec<(&'static str, u64, f64)>, String> {
    let mut v = Vec::new();
    for &(k, idx) in planes {
        let r = read(idx).map_err(|e| format!("{k}: {e}"))?;
        // A domain this CPU does not have (System Agent on Arrow Lake) is never written either.
        if intel_uv::mb_absent(intel_uv::mb_status(r)) { continue; }
        if intel_uv::mb_status(r) != 0 {
            return Err(format!("{k}: the current offset cannot be read (mailbox status {:#04x}, {}); it would be reset to 0 mV",
                intel_uv::mb_status(r), intel_uv::mb_status_name(intel_uv::mb_status(r))));
        }
        let mv = intel_uv::decode_mv(r);
        if mv != 0.0 { v.push((k, idx, mv)); }
    }
    Ok(v)
}

/// apply_atomic + the curve journal (Health → Curve stability attributes kernel errors to it).
fn apply_mv(t: Target, mv: f64, others: &[(&'static str, u64, f64)], what: &str) -> Value {
    let out = intel_uv::apply_atomic(&profile(t, mv, others));
    if out["ok"] == true { crate::ocjournal::record("cpu_uv", &format!("uvsearch {} {what}:{mv}", t.key())); }
    out
}

/// Whether a mailbox read response carries exactly the tick `mv` is written as (the step is ~0.98 mV, so a
/// tolerance in mV would also accept a neighbouring tick).
fn offset_matches(resp: u64, mv: f64) -> bool {
    intel_uv::mb_status(resp) == 0 && intel_uv::mv_to_ticks_ex(mv, true).is_ok_and(|t| intel_uv::offset_ticks(resp) == t)
}

/// The candidate must still be in force after the stress run: the service, the GUI or another tool
/// may have written another offset meanwhile, and then the verdict says nothing about `mv`.
#[derive(Debug, PartialEq)]
enum OwnershipError { Different(String), Unreadable(String) }
impl std::fmt::Display for OwnershipError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self { Self::Different(e) | Self::Unreadable(e) => f.write_str(e) }
    }
}
fn candidate_active(t: Target, mv: f64) -> Result<(), OwnershipError> {
    let msr = intel_uv::Msr::open(true).map_err(|e| OwnershipError::Unreadable(format!("/dev/cpu/0/msr: {e}")))?;
    planes_active(t, mv, |idx| msr.mailbox(intel_uv::uv_read_cmd(idx)).map_err(|e| e.to_string()))
}

fn planes_active(t: Target, mv: f64, mut read: impl FnMut(u64) -> Result<u64, String>) -> Result<(), OwnershipError> {
    let mut mismatch = None;
    let stock = intel_uv::stock_load();
    for &(name, idx) in t.planes() {
        let r = read(idx).map_err(|e| OwnershipError::Unreadable(format!("{name}: {e}")))?;
        if intel_uv::mb_status(r) != 0 {
            return Err(OwnershipError::Unreadable(format!("{name}: mailbox status {:#04x}", intel_uv::mb_status(r))));
        }
        // 0 mV is written as the firmware's own offset when that one is positive.
        let mv = if mv == 0.0 { intel_uv::stock_uv(&stock, name) } else { mv };
        if !offset_matches(r, mv) {
            mismatch = Some(format!("{name} reads {:.2} mV, not the {mv} mV under test", intel_uv::decode_mv(r)));
        }
    }
    mismatch.map_or(Ok(()), |e| Err(OwnershipError::Different(e)))
}

/// Most kernel-log pages read for one cursor or one step (each page is at most health::MAX_EVENTS events).
const KLOG_PAGE_BUDGET: usize = 1000;

fn scan_error(s: &Value) -> String { s["error"].as_str().unwrap_or("kernel log unreadable").to_owned() }

/// Kernel-log sequence number at the end of the log now (events after it are this step's). Every page
/// is read: `scan` returns one page at a time. Records lost before this point are history, not this step's.
fn klog_end(mut scan: impl FnMut(u64) -> Value) -> Result<u64, String> {
    let mut cursor = 0;
    for _ in 0..KLOG_PAGE_BUDGET {
        let s = scan(cursor);
        if s["ok"] != true { return Err(scan_error(&s)); }
        let last = s["last_seq"].as_u64().ok_or("kernel log cursor missing")?;
        if s["more"] != true { return Ok(last); }
        if last <= cursor && cursor != 0 { return Err("kernel log cursor did not advance".into()); }
        cursor = last;
    }
    Err("kernel log too long to reach its end".into())
}

fn klog_seq() -> Result<u64, String> { klog_end(crate::health::scan) }

/// Machine checks / lockups logged after `since`, over every page. Err (= not verified, never a pass)
/// when the log cannot be read, records after `since` were lost or overwritten, the cursor stops
/// advancing or the page budget runs out.
fn bad_events_in(t: Target, since: u64, mut scan: impl FnMut(u64) -> Value) -> Result<Vec<String>, String> {
    let (mut cursor, mut bad) = (since, Vec::new());
    for _ in 0..KLOG_PAGE_BUDGET {
        let s = scan(cursor);
        if s["ok"] != true { return Err(scan_error(&s)); }
        if s["lost"].as_u64().unwrap_or(0) > 0 { return Err(format!("{} kernel log records were lost during the step", s["lost"])); }
        if s["overrun"] == true { return Err("the kernel log overran during the step".into()); }
        bad.extend(s["events"].as_array().into_iter().flatten()
            .filter(|e| matches!(e["kind"].as_str(), Some("mce" | "lockup" | "oops")) || (t == Target::Gpu && e["kind"] == "igpu"))
            .map(|e| e["title"].as_str().unwrap_or("").to_owned()));
        let last = s["last_seq"].as_u64().ok_or("kernel log cursor missing")?;
        if s["more"] != true { return Ok(bad); }
        if last <= cursor { return Err("kernel log cursor did not advance".into()); }
        cursor = last;
    }
    Err("kernel log page budget exhausted during the step".into())
}

fn bad_events(t: Target, since: u64) -> Result<Vec<String>, String> { bad_events_in(t, since, crate::health::scan) }

/// Result of putting the last good offset back after a step.
#[derive(Debug, PartialEq)]
enum Restore {
    /// Written and read back.
    Done,
    /// Another writer replaced the candidate meanwhile: its value is left alone, nothing was written.
    NotOwner(String),
}

/// Puts `good` back, but only while the candidate `cand` is still the active value (the search still
/// owns the setting), and reads it back. Err: written but not verified, or not written.
fn restore_with(cand: f64, good: f64, mut active: impl FnMut(f64) -> Result<(), OwnershipError>,
                mut apply: impl FnMut(f64) -> Value) -> Result<Restore, String> {
    match active(cand) {
        Ok(()) => {},
        Err(OwnershipError::Different(e)) => return Ok(Restore::NotOwner(e)),
        Err(OwnershipError::Unreadable(e)) => return Err(e),
    }
    let out = apply(good);
    if out["ok"] != true { return Err(format!("the return to {good} mV failed: {out}")); }
    active(good).map_err(|e| format!("the return to {good} mV could not be verified: {e}"))?;
    Ok(Restore::Done)
}

/// Back to the last good value after a step that gave no verdict. Prints the outcome; on an unverified
/// return the state keeps a recovery marker and the exit code is 1.
fn back_to_good(s: &mut Search, cand: f64, others: &[(&'static str, u64, f64)], why: &str) -> i32 {
    let (t, good) = (s.target, s.good);
    match restore_with(cand, good, |mv| candidate_active(t, mv), |mv| apply_mv(t, mv, others, "back")) {
        Ok(Restore::Done) => {
            s.testing = None;
            s.recovery = None;
            if let Err(e) = save(s) { eprintln!("state: {e}"); }
            println!("{why}; back to {good} mV (verified).");
            0
        }
        Ok(Restore::NotOwner(e)) => {
            s.testing = None;
            s.recovery = None;
            if let Err(e) = save(s) { eprintln!("state: {e}"); }
            eprintln!("{why}; the offset was changed by another writer ({e}) and was left as it is.");
            1
        }
        Err(e) => {
            s.testing = Some(cand);
            s.recovery = Some(good);
            if let Err(e) = save(s) { eprintln!("state: {e}"); }
            eprintln!("{why}; {e}. The next 'uvsearch' run checks ownership before recovery to {good} mV.");
            1
        }
    }
}

/// The last good value of an interrupted step is put back before the search goes on; Err: nothing more is written.
fn recover(s: &mut Search, good: f64, boot: &str, mut active: impl FnMut(f64) -> Result<(), OwnershipError>,
           apply: impl FnMut(f64) -> Value) -> Result<(), String> {
    if active(good).is_err() {
        let Some(cand) = s.testing.filter(|_| s.boot == boot) else {
            return Err("Recovery has no same-boot candidate; no offset written. To drop this search: centurion-intel-uv uvsearch clear".into());
        };
        match restore_with(cand, good, active, apply) {
            Ok(Restore::Done) => {},
            other => return Err(format!("Recovery not verified; no further writes: {other:?}")),
        }
    }
    s.testing = None;
    s.recovery = None;
    Ok(())
}

/// (pass, what to print) for one step: a pass needs a clean exit *and* a kernel log that was read.
fn verdict(code: i32, events: Result<Vec<String>, String>) -> (bool, String) {
    match (code, events) {
        (0, Ok(e)) if e.is_empty() => (true, "pass".into()),
        (0, Ok(e)) => (false, format!("kernel: {}", e.join(", "))),
        (0, Err(e)) => (false, format!("kernel log unreadable ({e}) — counted as failed")),
        (2, _) => (false, "the GPU was lost".into()),  // centurion-gpustress only
        _ => (false, "wrong results".into()),
    }
}

/// A stress tool next to this binary (where every package installs it), else in a system
/// directory. Run as root: only a binary that passes trusted_path, never one found through PATH.
fn stress_bin(name: &str) -> Option<std::path::PathBuf> {
    let beside = std::env::current_exe().ok().and_then(|p| Some(p.parent()?.join(name)));
    beside.into_iter().chain(["/usr/bin", "/usr/local/bin"].iter().map(|d| std::path::Path::new(d).join(name)))
        .find(|p| crate::trusted_path(p))
}

/// centurion-gpustress without the caller's environment: as root, a Vulkan driver or layer must not come from
/// a variable or a user's home directory.
pub fn gpustress() -> Option<std::process::Command> {
    let mut c = std::process::Command::new(stress_bin("centurion-gpustress")?);
    c.env_clear().env("PATH", "/usr/bin:/bin").env("MESA_SHADER_CACHE_DISABLE", "true");
    Some(c)
}

/// PCI address of the integrated Intel GPU in `centurion-gpustress list`.
fn igpu_in(list: &Value) -> Option<String> {
    list.as_array()?.iter().find(|g| g["vendor_id"] == 0x8086 && g["type"] == "integrated")?["pci"].as_str().map(str::to_owned)
}

fn igpu() -> Result<String, String> {
    let out = gpustress().ok_or("centurion-gpustress is not installed (or not in a root-owned directory)")?
        .arg("list").output().map_err(|e| format!("centurion-gpustress: {e}"))?;
    serde_json::from_slice(&out.stdout).ok().as_ref().and_then(igpu_in)
        .ok_or_else(|| "centurion-gpustress lists no integrated Intel GPU (Vulkan driver missing?)".into())
}

// A signal during an unstable offset is a failure, even if SSE would pass.
fn exit_code(status: std::process::ExitStatus) -> i32 { status.code().unwrap_or(1) }

/// Exit code of a stress tool: 0 pass, 1 errors, 2 GPU lost, 3 cannot run, 4 stopped. `stop` (the caller's
/// signal flag) ends it too: it does not get a terminal's SIGINT when the search runs under ssh -T, a
/// service or `kill`.
fn run_tool(cmd: Option<std::process::Command>, args: &[&str], stop: &AtomicBool) -> i32 {
    let Some(mut cmd) = cmd else { return 3 };
    let Ok(mut child) = cmd.args(args).stdout(std::process::Stdio::null()).spawn() else { return 3 };
    loop {
        match child.try_wait() {
            Ok(Some(s)) => return exit_code(s),
            Ok(None) if stop.load(Ordering::SeqCst) => {
                unsafe { libc::kill(child.id() as libc::pid_t, libc::SIGTERM) };  // it stops after the chunk
                let _ = child.wait();
                return 4;
            }
            Ok(None) => std::thread::sleep(std::time::Duration::from_millis(100)),
            Err(_) => { let _ = child.kill(); let _ = child.wait(); return 3; }
        }
    }
}

/// One step's load: the stress run, then the light phase. Exit codes as `run_tool`.
fn stress(s: &Search, gpu: Option<&str>, stop: &AtomicBool) -> i32 {
    let cpu = |load: &str, secs: u64| run_tool(stress_bin("centurion-cpustress").map(std::process::Command::new),
        &["percore", "--load", load, "--seconds", &secs.to_string()], stop);
    let code = match gpu {
        Some(pci) => run_tool(gpustress(), &["core", "--device", pci, "--seconds", &s.seconds.to_string()], stop),
        // AVX2 first, SSE when AVX2 cannot run here.
        None => match cpu("avx2", s.seconds) { 3 if !stop.load(Ordering::SeqCst) => cpu("sse", s.seconds), c => c },
    };
    if code != 0 || s.idle == 0 { return code; }
    // The iGPU has no light load to run: all of its phase is idle.
    let hop = if gpu.is_none() { s.idle / 2 } else { 0 };
    let code = if hop > 0 { cpu("hop", hop) } else { 0 };
    if code != 0 { return code; }
    let end = std::time::Instant::now() + std::time::Duration::from_secs(s.idle - hop);
    while std::time::Instant::now() < end {
        if stop.load(Ordering::SeqCst) { return 4; }
        std::thread::sleep(std::time::Duration::from_millis(500));
    }
    0
}

/// Runs (or resumes) the search; prints progress. Returns the process exit code. `stop` is set by
/// the caller's SIGINT/SIGTERM/SIGHUP handler.
pub fn run(fresh: Option<Search>, stop: &AtomicBool) -> i32 {
    if let Some(r) = crate::refuse_during_calibration() { eprintln!("{}", r["error"].as_str().unwrap_or("calibration running")); return 1; }
    if !intel_uv::uv_map_verified() { eprintln!("voltage-domain map not verified for this CPU — no search"); return 1; }
    // A crash is told from a killed run by the boot id; without one every crash would be retried.
    let boot = crate::bootguard::boot_id();
    if boot.is_empty() { eprintln!("/proc/sys/kernel/random/boot_id unreadable — a crash could not be detected, no search"); return 1; }
    if let Err(e) = klog_seq() { eprintln!("kernel log unreadable ({e}) — machine checks could not be seen, no search"); return 1; }
    let lock = intel_uv::probe_uv_lock();
    if lock["uv_locked"] != false { eprintln!("voltage offsets are not writable here: {}", lock["message"].as_str().or(lock["error"].as_str()).unwrap_or("?")); return 1; }
    let mut s = match (fresh, load()) {
        (Some(_), Some(s)) if s.recovery.is_some() => { eprintln!("Recover the previous search before starting a new one (centurion-intel-uv uvsearch), or drop it: centurion-intel-uv uvsearch clear"); return 1; }
        (Some(f), _) => f,
        (None, Some(s)) => s,
        (None, None) => { eprintln!("no search in progress — start one with: centurion-intel-uv uvsearch start"); return 2; }
    };
    let t = s.target;
    let others = match other_planes(t) { Ok(o) => o, Err(e) => { eprintln!("reading the other voltage planes: {e}"); return 1; } };
    if !others.is_empty() {
        println!("kept as they are: {}", others.iter().map(|o| format!("{} {:.1} mV", o.0, o.2)).collect::<Vec<_>>().join(", "));
    }
    if let Some(good) = s.recovery {
        if let Err(e) = recover(&mut s, good, &boot, |mv| candidate_active(t, mv), |mv| apply_mv(t, mv, &others, "recover")) { eprintln!("{e}"); return 1; }
        if let Err(e) = save(&s) { eprintln!("state: {e}"); return 1; }
        println!("restored {good} mV from an earlier interrupted step.");
    }
    // After a recovery: that must not depend on a Vulkan driver.
    let gpu = if t == Target::Gpu { match igpu() { Ok(p) => Some(p), Err(e) => { eprintln!("{e}"); return 1; } } } else { None };
    loop {
        match s.next(&boot) {
            Next::Done(why) => {
                if let Err(e) = save(&s) { eprintln!("state: {e}"); }
                let r = s.result();
                println!("search finished: {why}. Last passing offset {} mV; applying {r} mV (+{MARGIN_MV} mV margin) to {}.", s.good, t.label());
                let out = apply_mv(t, r, &others, "result");
                if out["ok"] != true { eprintln!("apply failed: {out}"); return 1; }
                if let Err(e) = candidate_active(t, r) { eprintln!("the result was written but could not be verified: {e}"); return 1; }
                println!("Test it in normal use (idle, suspend/resume), then store it in the Intel tab (Apply at boot & resume).");
                return 0;
            }
            Next::Test(_) if stop.load(Ordering::SeqCst) => {
                println!("stopped; still at {} mV. Run 'uvsearch' again to continue.", s.good);
                return 4;
            }
            Next::Test(mv) => {
                s.testing = Some(mv);
                s.boot = boot.clone();
                if let Err(e) = save(&s) { eprintln!("state not saved, stopping: {e}"); return 1; }
                println!("testing {mv} mV on {} ({} s{}{})…", t.label(), s.seconds, if gpu.is_none() { " per core" } else { "" },
                         if s.idle > 0 { format!(", then {} s light load and idle", s.idle) } else { String::new() });
                // The window starts at the end of the log right before the write: a machine check
                // caused by the write itself belongs to this step. Checked at the start, so a
                // failure here is counted against the step (verdict).
                let seq = klog_seq();
                let out = apply_mv(t, mv, &others, "test");
                if out["ok"] != true {
                    // apply_atomic rolled back (or reports "unknown"): verify the last good value is in force.
                    eprintln!("could not apply {mv} mV: {out}");
                    if candidate_active(t, s.good).is_err() {
                        s.recovery = Some(s.good);
                        eprintln!("the offset after the failed write is not the last good {} mV; the next run checks ownership first", s.good);
                    } else { s.testing = None; }
                    let _ = save(&s);
                    return 1;
                }
                let code = stress(&s, gpu.as_deref(), stop);
                let events = seq.and_then(|q| bad_events(t, q));
                // Before any verdict: if another writer changed the offset, this result is not about `mv`.
                if code != 4 && code != 3 {
                    if let Err(e) = candidate_active(t, mv) {
                        // A changed or unreadable offset cannot provide a valid verdict.
                        eprintln!("the offset under test could not be confirmed ({e}) — step discarded, search stopped, no rollback write");
                        match e {
                            OwnershipError::Different(_) => s.testing = None,
                            OwnershipError::Unreadable(_) => s.recovery = Some(s.good),
                        }
                        let _ = save(&s);
                        return 1;
                    }
                }
                match code {
                    4 => {  // stopped (Ctrl-C / signal): no verdict, back to the last good value
                        let rc = back_to_good(&mut s, mv, &others, "stopped");
                        if rc == 0 { println!("Run 'uvsearch' again to continue."); return 4; }
                        return rc;
                    }
                    3 => { return back_to_good(&mut s, mv, &others, "the stress tool could not run").max(1); }
                    _ => {}
                }
                let (pass, what) = verdict(code, events);
                println!("  {mv} mV: {what}");
                s.record(mv, pass);
                if let Err(e) = save(&s) { eprintln!("state: {e}"); }
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn steps_down_until_failure() {
        let mut s = Search::new(5.0, -100.0, 20).unwrap();
        assert_eq!(s.next("b1"), Next::Test(-5.0));
        s.record(-5.0, true);
        assert_eq!(s.next("b1"), Next::Test(-10.0));
        s.record(-10.0, false);
        assert!(matches!(s.next("b1"), Next::Done(_)));
        assert_eq!((s.good, s.result()), (-5.0, 0.0));  // margin never goes positive
    }

    #[test]
    fn stops_at_floor() {
        let mut s = Search::new(10.0, -30.0, 20).unwrap();
        for mv in [-10.0, -20.0, -30.0] { assert_eq!(s.next("b"), Next::Test(mv)); s.record(mv, true); }
        assert!(matches!(s.next("b"), Next::Done(_)));
        assert_eq!(s.result(), -20.0);
    }

    #[test]
    fn crash_in_earlier_boot_counts_as_failure() {
        let mut s = Search::new(5.0, -100.0, 20).unwrap();
        s.good = -60.0;
        s.testing = Some(-65.0);
        s.boot = "old".into();
        // Same boot: the run was only killed, test again.
        assert_eq!(s.clone().next("old"), Next::Test(-65.0));
        assert!(matches!(s.next("new"), Next::Done(_)));
        assert_eq!((s.failed, s.testing, s.result()), (Some(-65.0), None, -50.0));
    }

    #[test]
    fn stressor_killed_by_signal_is_a_failure() {
        use std::os::unix::process::ExitStatusExt;
        assert_eq!(exit_code(std::process::ExitStatus::from_raw(libc::SIGSEGV)), 1);
        assert_eq!(exit_code(std::process::ExitStatus::from_raw(3 << 8)), 3);
        assert_eq!(exit_code(std::process::ExitStatus::from_raw(0)), 0);
    }

    #[test]
    fn candidate_must_still_be_in_force() {
        let ticks = |mv: f64| ((mv * 1.024).round() as i64 & 0x7FF) as u64;
        let resp = |mv: f64| ticks(mv) << 21;
        assert!(offset_matches(resp(-50.0), -50.0));
        assert!(!offset_matches(resp(-30.0), -50.0));   // someone else wrote -30 mV during the run
        assert!(!offset_matches(resp(-50.0) | (1 << 32), -50.0));  // non-zero mailbox status
    }

    // ── regression tests (review 98a6bee, findings 09–12) ──

    #[test]
    fn neighbouring_ticks_are_not_the_candidate() {
        // -50 mV is written as -51 ticks; -52 and -50 ticks are other offsets.
        let raw = |t: i64| ((t & 0x7FF) as u64) << 21;
        assert_eq!(intel_uv::mv_to_ticks(-50.0), Ok(-51));
        assert!(offset_matches(raw(-51), -50.0));
        assert!(!offset_matches(raw(-52), -50.0));
        assert!(!offset_matches(raw(-50), -50.0));
        assert!(!offset_matches(raw(-51) | (0x01 << 32), -50.0));
    }

    fn page(events: &[&str], last: u64, more: bool) -> Value {
        json!({"ok": true, "events": events.iter().map(|k| json!({"kind": k, "title": k})).collect::<Vec<_>>(),
               "last_seq": last, "more": more, "lost": 0, "overrun": false})
    }

    #[test]
    fn a_machine_check_on_the_second_page_fails_the_step() {
        // 300 unrelated classified events fill the first page; the MCE is the 301st.
        let first: Vec<&str> = vec!["usb"; 300];
        let mut pages = vec![page(&first, 1300, true), page(&["mce"], 1301, false)].into_iter();
        let bad = bad_events_in(Target::Core, 1000, |_| pages.next().unwrap()).unwrap();
        assert!(!verdict(0, Ok(bad)).0);
    }

    #[test]
    fn the_window_starts_at_the_end_of_the_log() {
        // An old MCE before the start is history: draining to the end skips it, and its loss does not count.
        let mut seen = vec![];
        let mut pages = vec![page(&["mce"], 500, true), json!({"ok": true, "events": [], "last_seq": 900, "more": false, "lost": 7, "overrun": true})].into_iter();
        let end = klog_end(|c| { seen.push(c); pages.next().unwrap() }).unwrap();
        assert_eq!((end, seen), (900, vec![0, 500]));
        let clean = bad_events_in(Target::Core, end, |_| page(&[], 950, false)).unwrap();
        assert!(verdict(0, Ok(clean)).0);
    }

    #[test]
    fn lost_records_or_an_overrun_in_the_step_are_never_a_pass() {
        let lost = json!({"ok": true, "events": [], "last_seq": 990, "more": false, "lost": 3, "overrun": false});
        assert!(!verdict(0, bad_events_in(Target::Core, 900, |_| lost.clone())).0);
        let epipe = json!({"ok": true, "events": [], "last_seq": 990, "more": false, "lost": 0, "overrun": true});
        assert!(!verdict(0, bad_events_in(Target::Core, 900, |_| epipe.clone())).0);
        // A cursor that does not advance and an endless log stop as "not verified".
        assert!(bad_events_in(Target::Core, 900, |_| page(&[], 900, true)).is_err());
        let mut n = 900;
        assert!(bad_events_in(Target::Core, 900, |_| { n += 1; page(&[], n, true) }).is_err());
    }

    #[test]
    fn a_refused_return_is_reported_not_claimed() {
        // Return write refused: an error, never "back to good".
        let r = restore_with(-60.0, -50.0, |_| Ok(()), |_| json!({"ok": false, "error": "EIO"}));
        assert!(r.is_err());
        // Written but the readback is another value.
        let mut reads = 0;
        let r = restore_with(-60.0, -50.0, |_| { reads += 1; if reads == 1 { Ok(()) } else { Err(OwnershipError::Different("reads -48".into())) } }, |_| json!({"ok": true}));
        assert!(r.is_err());
        // Another writer took over: nothing is written.
        let mut writes = 0;
        let r = restore_with(-60.0, -50.0, |_| Err(OwnershipError::Different("core reads -30".into())), |_| { writes += 1; json!({"ok": true}) });
        assert!(matches!(r, Ok(Restore::NotOwner(_))));
        assert_eq!(writes, 0);
        assert_eq!(restore_with(-60.0, -50.0, |_| Ok(()), |_| json!({"ok": true})), Ok(Restore::Done));
    }

    #[test]
    fn an_unreadable_offset_is_not_taken_as_another_writer() {
        // MSR EIO or a mailbox error before the return: ownership is unknown, so nothing is written
        // and the result is an error (recovery kept), never NotOwner (which would clear the marker).
        let mut writes = 0;
        let r = restore_with(-60.0, -50.0, |_| Err(OwnershipError::Unreadable("core: mailbox status 0x01".into())), |_| { writes += 1; json!({"ok": true}) });
        assert!(r.is_err());
        assert_eq!(writes, 0);
        // Written, but the readback cannot be read: not verified.
        let mut reads = 0;
        let r = restore_with(-60.0, -50.0, |_| { reads += 1; if reads == 1 { Ok(()) } else { Err(OwnershipError::Unreadable("cache: EIO".into())) } }, |_| json!({"ok": true}));
        assert!(r.is_err());
        // The good value is already in force (an outside writer put it back): not ours, left as it is.
        let r = restore_with(-60.0, -50.0, |mv| if mv == -50.0 { Ok(()) } else { Err(OwnershipError::Different("core reads -50.00 mV".into())) }, |_| panic!("no write"));
        assert!(matches!(r, Ok(Restore::NotOwner(_))));
    }

    #[test]
    fn core_and_cache_are_checked_on_their_own() {
        let raw = |mv: f64| ((intel_uv::mv_to_ticks(mv).unwrap() & 0x7FF) as u64) << 21;
        let with = |core: Result<u64, String>, cache: Result<u64, String>|
            planes_active(Target::Core, -50.0, |idx| match idx { 0 => core.clone(), 2 => cache.clone(), i => panic!("plane {i}") });
        assert_eq!(with(Ok(raw(-50.0)), Ok(raw(-50.0))), Ok(()));
        // Another writer on either plane.
        for r in [with(Ok(raw(-40.0)), Ok(raw(-50.0))), with(Ok(raw(-50.0)), Ok(raw(-40.0)))] {
            assert!(matches!(r, Err(OwnershipError::Different(_))), "{r:?}");
        }
        // EIO or a mailbox status on either plane: unknown, also when the other plane differs.
        for bad in [Err("EIO".to_owned()), Ok(0x01 << 32)] {
            for r in [with(bad.clone(), Ok(raw(-50.0))), with(Ok(raw(-40.0)), bad.clone())] {
                assert!(matches!(r, Err(OwnershipError::Unreadable(_))), "{r:?}");
            }
        }
    }

    #[test]
    fn an_igpu_search_checks_only_its_own_plane() {
        let raw = |mv: f64| ((intel_uv::mv_to_ticks(mv).unwrap() & 0x7FF) as u64) << 21;
        let with = |mv: f64| planes_active(Target::Gpu, -50.0, |idx| { assert_eq!(idx, 1); Ok(raw(mv)) });
        assert_eq!(with(-50.0), Ok(()));
        assert!(matches!(with(-40.0), Err(OwnershipError::Different(_))));
    }

    #[test]
    fn recovery_writes_only_over_its_own_candidate_of_this_boot() {
        let stuck = || Search { testing: Some(-60.0), recovery: Some(-50.0), boot: "b".into(),
            target: Target::Core, idle: 0, step: 10.0, floor: -100.0, seconds: 30, good: -50.0, failed: None };
        // Runs recover() on a machine that holds `live`; returns (result, live after, writes, the search).
        let run = |live: f64, boot: &str, works: bool, readable: bool| {
            let mut s = stuck();
            let (cell, mut writes) = (std::cell::Cell::new(live), 0);
            let r = recover(&mut s, -50.0, boot, |mv| {
                if !readable { Err(OwnershipError::Unreadable("EIO".into())) }
                else if cell.get() == mv { Ok(()) } else { Err(OwnershipError::Different("other".into())) }
            }, |mv| { writes += 1; if works { cell.set(mv); } json!({"ok": works}) });
            (r.is_ok(), cell.get(), writes, s)
        };
        let (ok, live, writes, s) = run(-60.0, "b", true, true);
        assert!(ok && live == -50.0 && writes == 1 && s.testing.is_none() && s.recovery.is_none());
        // Already back: closed without a write, also after a reboot.
        assert!(matches!(run(-50.0, "new", true, true), (true, _, 0, _)));
        // Another writer, another boot, an unreadable MSR: no write, the marker stays.
        for (live, boot, readable) in [(-30.0, "b", true), (-60.0, "new", true), (-60.0, "b", false)] {
            let (ok, after, writes, s) = run(live, boot, true, readable);
            assert!(!ok && after == live && writes == 0 && s.recovery == Some(-50.0) && s.testing == Some(-60.0));
        }
        // The write failed: the marker stays.
        let (ok, _, writes, s) = run(-60.0, "b", false, true);
        assert!(!ok && writes == 1 && s.recovery == Some(-50.0));
    }

    #[test]
    fn an_unreadable_plane_stops_the_search_instead_of_being_zeroed() {
        let planes = [("gpu", 1u64), ("uncore", 3u64)];
        let raw = |t: i64| ((t & 0x7FF) as u64) << 21;
        // Non-zero mailbox status on a supported plane: refused, nothing would be written as 0 mV.
        assert!(other_planes_from(&planes, |idx| Ok(if idx == 3 { 0x01 << 32 } else { raw(-20) })).is_err());
        assert!(other_planes_from(&planes, |_| Err("EIO".into())).is_err());
        // The mailbox says the domain does not exist (System Agent on Arrow Lake): nothing to keep.
        for st in [0x02u64, 0x05] {
            let v = other_planes_from(&planes, |idx| Ok(if idx == 3 { st << 32 } else { raw(-20) })).unwrap();
            assert_eq!(v.iter().map(|p| p.0).collect::<Vec<_>>(), vec!["gpu"]);
        }
        // A valid zero is a verified value: normal flow, and a non-zero plane is kept.
        let v = other_planes_from(&planes, |idx| Ok(if idx == 1 { raw(-20) } else { 0 })).unwrap();
        assert_eq!(v.len(), 1);
        assert_eq!(v[0].0, "gpu");
    }

    #[test]
    fn recovery_marker_round_trips() {
        let mut s = Search::new(5.0, -100.0, 20).unwrap();
        s.good = -40.0; s.recovery = Some(-40.0); s.boot = "b".into();
        assert_eq!(Search::from_json(&s.to_json()).unwrap().recovery, Some(-40.0));
        let mut old = s.to_json();
        old.as_object_mut().unwrap().remove("recovery");  // state files written before the marker existed
        assert_eq!(Search::from_json(&old).unwrap().recovery, None);
    }

    #[test]
    fn unknown_kernel_log_is_never_a_pass() {
        assert!(verdict(0, Ok(vec![])).0);
        assert!(!verdict(0, Err("kernel log unreadable".into())).0);  // scan failed: no evidence = fail
        assert!(!verdict(0, Ok(vec!["mce".into()])).0);
        assert!(!verdict(1, Ok(vec![])).0);
        assert!(!verdict(2, Ok(vec![])).0);
    }

    #[test]
    fn validation_and_roundtrip() {
        assert!(Search::new(0.0, -100.0, 20).is_err());
        assert!(Search::new(5.0, -300.0, 20).is_err());
        assert!(Search::new(5.0, 0.0, 20).is_err());
        assert!(Search::new(5.0, -100.0, 1).is_err());
        let mut s = Search::new(5.0, -100.0, 20).unwrap();
        s.good = -40.0; s.testing = Some(-45.0); s.boot = "x".into();
        assert_eq!(Search::from_json(&s.to_json()), Some(s.clone()));
        let mut bad = s.to_json();
        bad["good"] = json!(-500.0);  // outside floor..0: a tampered or stale file is not resumed
        assert_eq!(Search::from_json(&bad), None);
        for (k, v) in [("testing", json!(-500.0)), ("testing", json!(5.0)), ("testing", json!("-45")), ("failed", json!(-101.0))] {
            let mut bad = s.to_json();
            bad[k] = v.clone();
            assert_eq!(Search::from_json(&bad), None, "{k} = {v}");
        }
        let mut none = s.to_json();
        none["testing"] = Value::Null;
        assert_eq!(Search::from_json(&none).map(|x| x.testing), Some(None));
    }

    #[test]
    fn plane_and_light_phase_survive_a_restart() {
        let s = Search::new(5.0, -100.0, 120).unwrap();
        for idle in [9, 601] { assert!(s.clone().with(Target::Gpu, idle).is_err()); }
        let g = s.with(Target::Gpu, 60).unwrap();
        assert_eq!(Search::from_json(&g.to_json()), Some(g.clone()));
        // A search of an older version: core + cache without the light phase.
        let mut old = g.to_json();
        old.as_object_mut().unwrap().retain(|k, _| k != "plane" && k != "idle");
        assert_eq!(Search::from_json(&old).map(|s| (s.target, s.idle)), Some((Target::Core, 0)));
        // An unknown plane is not resumed as core.
        for (k, v) in [("plane", json!("dram")), ("plane", json!(1)), ("idle", json!(-1)), ("idle", json!(5000))] {
            let mut bad = g.to_json();
            bad[k] = v;
            assert_eq!(Search::from_json(&bad), None, "{k}");
        }
        // Only the searched planes move.
        let p = profile(Target::Gpu, -30.0, &[("core", 0, -50.0), ("cache", 2, -50.0)]);
        assert_eq!(p.voltage, [("gpu", 1, -30.0), ("core", 0, -50.0), ("cache", 2, -50.0)]);
    }

    #[test]
    fn a_gpu_hang_fails_only_the_gpu_search() {
        let scan = |_| page(&["igpu"], 10, false);
        assert_eq!(bad_events_in(Target::Gpu, 1, scan).unwrap().len(), 1);
        assert!(bad_events_in(Target::Core, 1, scan).unwrap().is_empty());
        assert!(!verdict(2, Ok(vec![])).0);
    }

    #[test]
    fn the_integrated_intel_gpu_is_chosen() {
        let g = |pci: &str, vendor: u32, kind: &str| json!({"pci": pci, "vendor_id": vendor, "type": kind});
        let list = json!([g("0000:01:00.0", 0x10DE, "discrete"), g("0000:03:00.0", 0x8086, "discrete"), g("0000:00:02.0", 0x8086, "integrated")]);
        assert_eq!(igpu_in(&list).as_deref(), Some("0000:00:02.0"));
        assert_eq!(igpu_in(&json!([g("0000:01:00.0", 0x10DE, "discrete")])), None);
        assert_eq!(igpu_in(&json!([])), None);
    }

    #[test]
    fn a_stop_signal_ends_the_tool() {
        let sleep = || Some(std::process::Command::new("sleep"));
        assert_eq!(run_tool(sleep(), &["0"], &AtomicBool::new(false)), 0);
        assert_eq!(run_tool(sleep(), &["30"], &AtomicBool::new(true)), 4);
        assert_eq!(run_tool(None, &[], &AtomicBool::new(false)), 3);
    }
}
