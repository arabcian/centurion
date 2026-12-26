//! Higher-level operations shared by the CLI and the root helper.

use crate::atomicio::{ensure_dir, write_json};
use crate::config::{Config, PERSISTENT_CONFIG_FILE};
use crate::hal::{gpu, limits, monitoring, sensors, vfcurve};
use crate::nvml;
use crate::profiles::apply::apply_profile;
use crate::types::CurveState;
use serde_json::{json, Map, Value};
use std::path::Path;
use std::time::Duration;

const WRITE_LOCK: &str = "/run/nvcurve.lock";

/// Cross-process lock around GPU writes. The root helper (GUI, scenes, centurion-gamemode) and
/// `nvcurve autoload` / CLI writes are separate processes: two of them interleaving a reset with
/// another's apply (or NVML lock/offset changes with a curve write) left a mixed state no profile
/// describes. Held until the returned File is dropped; waits up to 60 s for the other writer.
pub fn gpu_write_lock() -> Result<std::fs::File, String> {
    use std::os::unix::fs::OpenOptionsExt;
    let f = std::fs::OpenOptions::new().read(true).write(true).create(true).mode(0o600)
        .custom_flags(libc::O_NOFOLLOW | libc::O_CLOEXEC).open(WRITE_LOCK)
        .map_err(|e| format!("cannot open {WRITE_LOCK}: {e}"))?;
    for _ in 0..600 {
        if unsafe { libc::flock(std::os::unix::io::AsRawFd::as_raw_fd(&f), libc::LOCK_EX | libc::LOCK_NB) } == 0 {
            return Ok(f);
        }
        let e = std::io::Error::last_os_error();
        if e.kind() != std::io::ErrorKind::WouldBlock {
            return Err(format!("cannot acquire {WRITE_LOCK}: {e}"));
        }
        std::thread::sleep(Duration::from_millis(100));
    }
    Err("another nvcurve GPU write is still running (waited 60 s)".into())
}

/// CLI must respect the GUI managed trial while holding the GPU write lock.
pub fn guard_cli_trial(emergency:bool)->Result<(),String> {
    let path=Path::new("/run/nvcurve-gui/nvcurve_trial_owner.json");
    match std::fs::symlink_metadata(path) {
        Err(e) if e.kind()==std::io::ErrorKind::NotFound => return Ok(()),
        Err(e)=>return Err(e.to_string()),
        Ok(_)=>{}
    }
    let mut v:Value=serde_json::from_str(&crate::atomicio::read_regular(path,256*1024).map_err(|e|e.to_string())?).map_err(|e|e.to_string())?;
    if matches!(v["state"].as_str(),Some("pending"|"active"|"restoring")) {
        if !emergency { return Err("GPU trial pending; use Keep/Revert before another GPU write".into()); }
        v["state"]=json!("superseded");
        write_json(path,&v,0o644).map_err(|e|e.to_string())?;
    }
    Ok(())
}

/// Try acquiring the same lock without waiting. Optional private-register
/// sensor polls should skip a sample rather than waiting behind a GPU write.
pub fn gpu_try_lock() -> Result<Option<std::fs::File>, String> {
    use std::os::unix::fs::OpenOptionsExt;
    use std::os::fd::AsRawFd;
    let f = std::fs::OpenOptions::new().read(true).write(true).create(true).mode(0o600)
        .custom_flags(libc::O_NOFOLLOW | libc::O_CLOEXEC).open(WRITE_LOCK)
        .map_err(|e| format!("cannot open {WRITE_LOCK}: {e}"))?;
    if unsafe { libc::flock(f.as_raw_fd(), libc::LOCK_EX | libc::LOCK_NB) } == 0 {
        return Ok(Some(f));
    }
    let e = std::io::Error::last_os_error();
    if e.kind() == std::io::ErrorKind::WouldBlock { Ok(None) }
    else { Err(format!("cannot lock {WRITE_LOCK}: {e}")) }
}

/// `{gpu, current_voltage_uV, vf_curve:[{index,freq_kHz,volt_uV,freq_offset_kHz,domain}]}`
/// — the shape the GUI reads from /run/nvcurve-gui/*.json.
pub fn curve_json(gpu_name: &str, state: &CurveState, voltage: Option<u32>) -> Value {
    let pts: Vec<Value> = state.points.iter().filter(|p| p.freq_khz > 0 || p.volt_uv > 0).map(|p| json!({
        "index": p.index, "freq_kHz": p.freq_khz, "volt_uV": p.volt_uv,
        "freq_offset_kHz": p.delta_khz, "domain": p.domain,
        // Offset-free stock clock (V3 base tuple, null without it). freq_kHz − delta is
        // NOT the stock clock where the driver clamps the point; the GUI edits against this.
        "base_kHz": p.base_khz,
    })).collect();
    json!({"gpu": gpu_name, "current_voltage_uV": voltage, "vf_curve": pts, "domain_source": state.domain_source,
           "base_note": state.base_note})
}

/// Read the curve, retrying briefly if the driver is still settling after a write.
pub fn read_curve_retry(gpu_index: usize, retries: u32) -> Result<Value, String> {
    let mut last = String::from("unknown error");
    for attempt in 0..=retries {
        let (g,name) = match gpu::get_gpu(gpu_index) {
            Ok(g)=>g, Err(e)=> { last=e.to_string(); if attempt<retries { std::thread::sleep(Duration::from_millis(150)); } continue; }
        };
        let device_before = gpu::curve_device_identity(gpu_index,g,&name).ok();
        match vfcurve::read_curve(g, &name) {
            Ok(s) => {
                let mut v = curve_json(&name, &s, monitoring::read_voltage(g).ok());
                // The memory offset the GUI shows must come from where it is written
                // (NVML, effective MHz) — the ClockBoostTable's memory-domain points
                // use another unit and are clamped by the driver.
                // Never associate NVML offsets with an unverified NVAPI index.
                if device_before.is_some() {
                    let offs = limits::get_clock_offsets(gpu_index as u32);
                    v["mem_offset_mhz"] = json!(offs.mem_offset_mhz);
                    v["gpc_offset_mhz"] = json!(offs.gpc_offset_mhz);
                    v["power_limit_mw"] = json!(limits::current_power_limit_mw(gpu_index as u32).ok());
                    v["core_cap_record"] = json!(limits::recorded_lock("core_cap",gpu_index as u32).map(|range|json!({"range":range})));
                    v["mem_lock_record"] = json!(limits::recorded_lock("mem_lock",gpu_index as u32).map(|range|json!({"range":range})));
                }
                let device_after = gpu::curve_device_identity(gpu_index,g,&name).ok();
                if device_before.is_none() || device_before != device_after {
                    v["mem_offset_mhz"] = Value::Null;
                    v["gpc_offset_mhz"] = Value::Null;
                    v["device_identity"] = Value::Null;
                } else { v["device_identity"] = json!(device_before); }
                if attempt<retries && (v["device_identity"].is_null() || v["mem_offset_mhz"].is_null()) {
                    last="Partial GPU curve readback".into();
                } else { return Ok(v); }
            }
            Err(e) => last = e,
        }
        if attempt < retries { std::thread::sleep(Duration::from_millis(150)); }
    }
    Err(last)
}

/// Shared one-shot profile operation used by GUI, CLI and autoload.
/// The caller holds the cross-process GPU lock. No separate reset, no blind
/// retry, and rollback is delegated to the transaction that knows which
/// NVML changes were attempted. `max_retries` is accepted for old callers but
/// deliberately ignored: reapplying OC after an Xid can wedge the driver.
pub fn apply_profile_verified(gpu_index: usize, name: &str, cfg: &Config, _max_retries: u32)
    -> Result<String, String>
{
    let out = apply_profile(gpu_index, name, cfg)?;
    if !out.errors.is_empty() { return Err(out.errors.join("; ")); }
    let mut msg = format!("Profile '{name}' applied and verified.");
    for warning in out.warnings { msg.push('\n'); msg.push_str(&warning); }
    Ok(msg)
}

/// Hotspot/VRAM temperatures, throttle reasons, PowerMizer and the driver's
/// offset ranges in one object (`nvcurve sensors --json`, helper op).
pub fn sensors_json(gpu_index: usize) -> Value {
    let unknown = || json!({"architecture":null,"hotspot_c":null,"vram_c":null,"vram_partitions":[],"channels":[],"sensor_source":"unavailable","throttle":null,"power_mizer":null,"offset_ranges":{"gpc_mhz":null,"mem_mhz":null},"identity_error":"ambiguous or changed GPU identity"});
    let Ok((g, name)) = gpu::get_gpu(gpu_index) else { return unknown(); };
    let Ok(identity) = gpu::curve_device_identity(gpu_index, g, &name) else { return unknown(); };
    let arch = nvml::ready().ok().and_then(|n| n.architecture(n.handle(gpu_index as u32).ok()?).ok());
    let s = sensors::read(g, arch);
    let t = limits::get_throttle(gpu_index as u32);
    let pm = limits::get_power_mizer(gpu_index as u32).ok();
    let r = limits::get_offset_ranges(gpu_index as u32);
    if gpu::curve_device_identity(gpu_index, g, &name).ok().as_ref() != Some(&identity) { return unknown(); }
    json!({
        "device_identity": identity,
        "architecture": arch,
        "hotspot_c": s.hotspot_c, "vram_c": s.vram_c,
        "vram_partitions": s.vram_partitions, "channels": s.channels, "sensor_source": s.source,
        "throttle": t.map(|t| json!({"mask": t.mask, "reasons": t.reasons, "descriptions": t.descriptions})),
        "power_mizer": pm,
        "offset_ranges": {"gpc_mhz": r.gpc, "mem_mhz": r.mem},
    })
}

/// One prepared zero-table write, exact read-back and one rollback attempt;
/// no separate stock-curve interlude or stale read-back acceptance.
/// Reset only the requested V/F domain (None = both GPU and memory).
/// Same prepared-write/read-back model as profile apply, without modifying
/// NVML locks. The caller holds gpu_write_lock.
pub fn reset_vf_offsets_verified(gpu_index: usize, domain: Option<crate::types::Domain>) -> Result<String, String> {
    use crate::types::Domain;
    let (g, _) = gpu::get_gpu(gpu_index).map_err(|e| e.to_string())?;
    let (state, raw) = vfcurve::read_curve_with_raw_ct(g, "")?;
    let mask = vfcurve::get_boost_mask(g)?;
    let old = vfcurve::parse_ct_entries(raw.bytes());
    // Memory points that only show the NVML offset are NVML's to change: it is reset there, or kept. When it
    // cannot be read they go to 0 with the rest: a reset ends at stock rather than not at all.
    let nvml_mem = if domain.is_none() && gpu::require_single_profile_target(gpu_index).is_ok() {
        limits::get_clock_offsets(gpu_index as u32).mem_offset_mhz.unwrap_or(0)
    } else { 0 };
    let mut zero = vfcurve::PointDeltas::new();
    for (i, &(d, _)) in old.iter().enumerate() {
        let active = mask[i / 8] & (1u8 << (i % 8)) != 0;
        let old_domain = state.points.iter().find(|p| p.index == i).map(|p| p.domain);
        if old_domain == Some(Domain::Memory) && limits::mirrors_memory_offset(i64::from(d), nvml_mem) { continue; }
        let wanted = domain.is_none() || domain == old_domain;
        if active && wanted { zero.insert(i as i64, 0); }
        else if d != 0 && !active && domain.is_none() {
            return Err(format!("nonzero offset on masked-out point {i}, refusing partial reset"));
        } else if d != 0 && active && domain == Some(Domain::Gpu) && old_domain.is_none() {
            return Err(format!("cannot classify nonzero CT point {i} for GPU-only reset"));
        }
    }
    if state.points.is_empty() || zero.is_empty() { return Err("no programmable GPU points in requested domain".into()); }
    let before: vfcurve::PointDeltas = zero.keys().map(|&i| (i, old[i as usize].0 as i64)).collect();
    let latest = vfcurve::read_clock_offsets(g)?;
    if latest != old.iter().map(|&(d, _)| d).collect::<Vec<_>>() {
        return Err("ClockBoostTable changed during reset preflight".into());
    }
    let (rc, why) = vfcurve::write_prepared_offsets(g, &zero, raw.bytes());
    if rc != 0 {
        let rollback = vfcurve::restore_offsets_verified(g, &before);
        return Err(format!("Reset CT write failed {rc}: {why}; rollback attempt: {rollback:?}"));
    }
    let mismatch = vfcurve::read_clock_offsets(g).map(|now| vfcurve::verify_readback(&zero, &now));
    if !matches!(&mismatch, Ok(v) if v.is_empty()) {
        let err = mismatch.map(|v| v.join("; ")).unwrap_or_else(|e| e);
        let rollback = vfcurve::restore_offsets_verified(g, &before);
        return Err(format!("Reset read-back failed: {err}; rollback attempt: {rollback:?}"));
    }
    // Here, not in the callers: a rollback to stock and a reset whose later steps fail end the curve too.
    if domain != Some(Domain::Memory) { crate::ocjournal::record("reset"); }
    Ok(format!("{} V/F offsets reset and verified", match domain {
        None => "all", Some(Domain::Gpu) => "GPU", Some(Domain::Memory) => "memory" }))
}

/// GUI Reset Curve also releases its core cap; memory NVML offsets/locks are
/// deliberately left untouched (Reset All handles those separately).
pub fn reset_gpu_curve_verified(gpu_index: usize) -> Result<String, String> {
    gpu::require_single_profile_target(gpu_index)?;
    let summary = reset_vf_offsets_verified(gpu_index, None)?;
    match limits::reset_gpu_locked_clocks(gpu_index as u32) {
        Ok(()) => Ok(format!("{summary}; GPU cap released")),
        Err(e) if e.contains("Not Supported") || e.contains("not found") =>
            Ok(format!("{summary}; core lock API unavailable")),
        Err(e) => Err(format!("{summary}; core cap release failed: {e}")),
    }
}

/// Manual core-only reset preserves memory-domain CT entries and NVML VRAM settings.
pub fn reset_core_curve_verified(gpu_index: usize) -> Result<String, String> {
    gpu::require_single_profile_target(gpu_index)?;
    let summary = reset_vf_offsets_verified(gpu_index, Some(crate::types::Domain::Gpu))?;
    match limits::reset_gpu_locked_clocks(gpu_index as u32) {
        Ok(()) => Ok(format!("{summary}; GPU cap released")),
        Err(e) if crate::nvml::unsupported(&e) => Ok(format!("{summary}; core lock API unavailable")),
        Err(e) => Err(format!("{summary}; core cap release failed: {e}")),
    }
}

/// A standalone change must not expose the upper points of a tuned curve.
/// A lower known cap is allowed; raising or removing it requires a stock curve.
pub fn guard_standalone_cap(requested: Option<(u32,u32)>) -> Result<(), String> {
    gpu::require_single_profile_target(0)?;
    let (g, name) = gpu::get_gpu(0).map_err(|e| e.to_string())?;
    let state = vfcurve::read_curve(g, &name)?;
    if state.points.iter().all(|p| p.domain != crate::types::Domain::Gpu) {
        return Err("Cannot verify the running core curve".into());
    }
    if state.points.iter().any(|p| p.domain == crate::types::Domain::Gpu && p.delta_khz != 0) {
        let old = limits::recorded_lock("core_cap", 0).flatten();
        if !matches!((requested,old), (Some((0,new)),Some((_,max))) if new <= max) {
            return Err("Modified core curve may depend on its cap; use Reset Curve or apply a complete validated profile first".into());
        }
    }
    Ok(())
}

/// Hardware steps of the stock resets. A trait so the order and the per-step classification can be
/// tested without a GPU; `Nv` is the only production implementation.
pub trait ResetHw {
    fn identity(&self) -> Result<(), String>;
    fn curve(&self) -> Result<String, String>;
    fn mem_offset(&self) -> Option<i32>;
    fn set_mem_offset_zero(&self) -> Result<(), String>;
    fn all_clock_offsets(&self) -> Result<Vec<String>, String>;
    fn release_mem_lock(&self) -> Result<(), String>;
    /// (current, default) in W.
    fn power_limit(&self) -> Result<(u32, Option<u32>), String>;
    fn set_power_limit(&self, watts: u32) -> Result<(), String>;
    fn power_mizer(&self) -> Result<limits::PowerMizer, String>;
    fn set_power_mizer_auto(&self) -> Result<(), String>;
}

struct Nv(usize);
impl ResetHw for Nv {
    fn identity(&self) -> Result<(), String> { gpu::require_single_profile_target(self.0) }
    fn curve(&self) -> Result<String, String> { reset_gpu_curve_verified(self.0) }
    fn mem_offset(&self) -> Option<i32> { limits::active_memory_offset(self.0 as u32) }
    fn set_mem_offset_zero(&self) -> Result<(), String> { limits::set_clock_offsets(None, Some(0), self.0 as u32) }
    fn all_clock_offsets(&self) -> Result<Vec<String>, String> { limits::reset_all_clock_offsets(self.0 as u32) }
    fn release_mem_lock(&self) -> Result<(), String> { limits::reset_mem_locked_clocks(self.0 as u32) }
    fn power_limit(&self) -> Result<(u32, Option<u32>), String> {
        let pl = limits::try_power_limit(self.0 as u32)?;
        Ok((pl.power_limit_w.ok_or("power limit missing")?, pl.default_power_limit_w))
    }
    fn set_power_limit(&self, watts: u32) -> Result<(), String> { limits::set_power_limit(watts, self.0 as u32) }
    fn power_mizer(&self) -> Result<limits::PowerMizer, String> { limits::get_power_mizer(self.0 as u32) }
    fn set_power_mizer_auto(&self) -> Result<(), String> { limits::set_power_mizer(self.0 as u32, "auto") }
}

fn unsupported(e: &str) -> bool { e.contains("Not Supported") || e.contains("not found") }

/// Outcome of a stock reset. `components` maps each step to one of
/// verified | unchanged | unsupported | unreadable | failed | skipped, so the GUI can tell a released
/// lock from one that is still active and never shows full success for an unverified step.
#[derive(Debug, Default)]
pub struct ResetReport {
    pub done: Vec<String>,
    pub errs: Vec<String>,
    pub components: Map<String, Value>,
}
impl ResetReport {
    fn set(&mut self, key: &str, status: &str) { self.components.insert(key.into(), json!(status)); }
    pub fn ok(&self) -> bool { self.errs.is_empty() }
}

fn reset_mem_lock(hw: &dyn ResetHw, r: &mut ResetReport) {
    match hw.release_mem_lock() {
        Ok(()) => { r.done.push("memory clock lock released".into()); r.set("mem_lock", "verified"); }
        Err(e) if unsupported(&e) => r.set("mem_lock", "unsupported"),
        Err(e) => { r.errs.push(format!("memory clock lock: {e}")); r.set("mem_lock", "failed"); }
    }
}

fn reset_power_limit(hw: &dyn ResetHw, r: &mut ResetReport) {
    match hw.power_limit() {
        Err(e) if unsupported(&e) => r.set("power_limit", "unsupported"),
        Err(e) => { r.errs.push(format!("power limit could not be read: {e}")); r.set("power_limit", "unreadable"); }
        Ok((_, None)) => { r.errs.push("default power limit could not be read; not reset".into()); r.set("power_limit", "unreadable"); }
        Ok((cur, Some(def))) if cur == def => r.set("power_limit", "unchanged"),
        Ok((cur, Some(def))) => match hw.set_power_limit(def).and_then(|()| hw.power_limit()) {
            Ok((now, _)) if now == def => { r.done.push(format!("power limit {cur} W → {def} W (default)")); r.set("power_limit", "verified"); }
            Ok((now, _)) => { r.errs.push(format!("power limit read-back {now} W after reset, expected {def} W")); r.set("power_limit", "failed"); }
            Err(e) => { r.errs.push(format!("power limit: {e}")); r.set("power_limit", "failed"); }
        },
    }
}

fn reset_curve(hw: &dyn ResetHw, r: &mut ResetReport) {
    match hw.curve() {
        Ok(m) => { r.done.push(m); r.set("curve", "verified"); }
        Err(e) => { r.errs.push(e); r.set("curve", "failed"); }
    }
}

fn reset_mem_offset(hw: &dyn ResetHw, r: &mut ResetReport) {
    match hw.mem_offset() {
        Some(0) => r.set("mem_offset", "unchanged"),
        Some(cur) => match hw.set_mem_offset_zero() {
            Ok(()) => match hw.mem_offset() {
                Some(0) => { r.done.push(format!("memory offset {cur:+} MHz → 0")); r.set("mem_offset", "verified"); }
                now => { r.errs.push(format!("memory offset read-back {now:?} after reset, expected 0")); r.set("mem_offset", "failed"); }
            },
            Err(e) => { r.errs.push(format!("memory offset: {e}")); r.set("mem_offset", "failed"); }
        },
        None => { r.errs.push("memory offset could not be read; not reset".into()); r.set("mem_offset", "unreadable"); }
    }
}

/// What a profile changes besides the curve and the core cap, put back: the NVML memory offset, the VRAM
/// clock lock and the power limit (to NVML's default). Every step is attempted. PowerMizer is not a
/// profile's doing and stays.
fn reset_profile_extras(hw: &dyn ResetHw, r: &mut ResetReport) {
    reset_mem_offset(hw, r);
    reset_mem_lock(hw, r);
    reset_power_limit(hw, r);
}

/// End of a trial apply ("reverts to stock in N s"): the curve and core cap (`reset_gpu_curve_verified`)
/// AND what the profile set around them. The extras are attempted even if the curve reset failed.
pub fn reset_trial_with(hw: &dyn ResetHw) -> ResetReport {
    let mut r = ResetReport::default();
    if let Err(e) = hw.identity() {
        r.errs.push(e);
        for k in ["curve", "mem_offset", "mem_lock", "power_limit"] { r.set(k, "skipped"); }
        return r;
    }
    reset_curve(hw, &mut r);
    reset_profile_extras(hw, &mut r);
    r
}

/// A scene whose GPU curve is "Reset": curve, core cap and memory offset go to stock, so an offset typed in
/// before does not outlive the scene switch. The VRAM lock stays, as with a scene's curve profile, and so does
/// the power limit, which the scene's firmware step may just have set.
pub fn reset_scene_with(hw: &dyn ResetHw) -> ResetReport {
    let mut r = ResetReport::default();
    if let Err(e) = hw.identity() {
        r.errs.push(e);
        for k in ["curve", "mem_offset"] { r.set(k, "skipped"); }
        return r;
    }
    reset_curve(hw, &mut r);
    reset_mem_offset(hw, &mut r);
    r
}

pub fn reset_scene_verified(gpu_index: usize) -> ResetReport { reset_scene_with(&Nv(gpu_index)) }

pub fn reset_trial_verified(gpu_index: usize) -> ResetReport { reset_trial_with(&Nv(gpu_index)) }

/// GUI trial recovery must not overwrite limits omitted by the applied profile.
/// The caller verifies trial ownership and the live curve under the GPU lock.
pub fn reset_trial_scoped(gpu_index: usize, reset_mem_offset_requested: bool, reset_mem_lock_requested: bool,
                          previous_power: Option<u32>) -> ResetReport {
    let hw = Nv(gpu_index);
    let mut r = ResetReport::default();
    if let Err(e) = hw.identity() {
        r.errs.push(e);
        return r;
    }
    match reset_core_curve_verified(gpu_index) {
        Ok(m) => { r.done.push(m); r.set("curve", "verified"); }
        Err(e) => { r.errs.push(e); r.set("curve", "failed"); }
    }
    if !r.ok() { return r; }
    if reset_mem_offset_requested { reset_mem_offset(&hw, &mut r); }
    else { r.set("mem_offset", "unchanged"); }
    if reset_mem_lock_requested { reset_mem_lock(&hw, &mut r); }
    else { r.set("mem_lock", "unchanged"); }
    if let Some(previous) = previous_power {
        match hw.set_power_limit(previous).and_then(|()| hw.power_limit()) {
            Ok((now, _)) if now == previous => r.set("power_limit", "verified"),
            Ok((now, _)) => { r.errs.push(format!("power limit restore read-back {now}, expected {previous}")); r.set("power_limit", "failed"); }
            Err(e) => { r.errs.push(format!("power limit restore: {e}")); r.set("power_limit", "failed"); }
        }
    } else { r.set("power_limit", "unchanged"); }
    r
}

/// Everything back to stock, in the order LACT's reset uses too: curve offsets (every point, both
/// domains), NVML offsets in every P-state, core and memory clock locks, power limit, PowerMizer → Auto.
/// The device identity is checked first and nothing is written when it is ambiguous. A failed V/F
/// reset aborts before any NVML change (the driver may be in a bad state); the steps not run are
/// reported as skipped. After the curve, each NVML step is attempted even if an earlier one fails.
pub fn reset_everything_with(hw: &dyn ResetHw) -> ResetReport {
    const NVML_STEPS: [&str; 4] = ["clock_offsets", "mem_lock", "power_limit", "power_mizer"];
    let mut r = ResetReport::default();
    if let Err(e) = hw.identity() {
        r.errs.push(format!("device identity: {e}"));
        r.set("curve", "skipped");
        for k in NVML_STEPS { r.set(k, "skipped"); }
        return r;
    }
    match hw.curve() {
        Ok(msg) => { r.done.push(msg); r.set("curve", "verified"); }
        Err(e) => {
            r.errs.push(format!("V/F reset: {e}; clock offsets, VRAM lock, power limit and PowerMizer were not touched"));
            r.set("curve", "failed");
            for k in NVML_STEPS { r.set(k, "skipped"); }
            return r;
        }
    }
    match hw.all_clock_offsets() {
        Ok(v) if v.is_empty() => { r.done.push("NVML clock offsets already 0 in every P-state".into()); r.set("clock_offsets", "unchanged"); }
        Ok(v) => { r.done.extend(v); r.set("clock_offsets", "verified"); }
        Err(e) if e == "NVML clock offsets Not Supported" => r.set("clock_offsets", "unsupported"),
        Err(e) => { r.errs.push(format!("clock offsets: {e}")); r.set("clock_offsets", "failed"); }
    }
    reset_mem_lock(hw, &mut r);
    reset_power_limit(hw, &mut r);
    match hw.power_mizer() {
        Err(e) if unsupported(&e) => r.set("power_mizer", "unsupported"),
        Err(e) => { r.errs.push(format!("PowerMizer could not be read: {e}")); r.set("power_mizer", "unreadable"); }
        Ok(pm) if pm.current == "auto" => r.set("power_mizer", "unchanged"),
        Ok(pm) if !pm.supported.contains(&"auto") => r.set("power_mizer", "unsupported"),
        Ok(pm) => match hw.set_power_mizer_auto() {
            Ok(()) => { r.done.push(format!("PowerMizer {} → auto", pm.current)); r.set("power_mizer", "verified"); }
            Err(e) => { r.errs.push(format!("PowerMizer: {e}")); r.set("power_mizer", "failed"); }
        },
    }
    r
}

pub fn reset_everything(gpu_index: usize) -> ResetReport { reset_everything_with(&Nv(gpu_index)) }

// ── Persistent config (/etc/nvcurve/config.json) as a raw JSON object ──────
// Edited as a raw object so keys this version doesn't know are preserved.

/// A missing file is an empty config; one that cannot be read or parsed is an error, so that saving
/// one changed key never drops the others.
pub fn persistent_load(path: &str) -> Result<Map<String, Value>, String> {
    let p = Path::new(path);
    if matches!(std::fs::symlink_metadata(p), Err(e) if e.kind() == std::io::ErrorKind::NotFound) { return Ok(Map::new()); }
    // Same bounds as Config::load: a regular file (no final symlink), at most 256 KiB.
    match crate::atomicio::read_regular(p, crate::config::MAX_CONFIG_BYTES).map_err(|e| e.to_string())
        .and_then(|t| serde_json::from_str::<Value>(&t).map_err(|e| e.to_string())) {
        Ok(Value::Object(m)) => Ok(m),
        Ok(_) => Err(format!("{path} is not a JSON object; repair or remove it first")),
        Err(e) => Err(format!("cannot read {path}: {e}; repair or remove it first")),
    }
}

pub fn persistent_save(path: &str, m: &Map<String, Value>) -> std::io::Result<()> {
    let p = Path::new(path);
    if let Some(dir) = p.parent() { ensure_dir(dir, 0o755)?; }
    write_json(p, m, 0o644)
}

/// Stable key of GPU `index`. None if discovery worked but the index doesn't
/// exist; "idx:N" if discovery itself failed (can't validate).
pub fn gpu_stable_key_offline(index: usize) -> Option<String> {
    match gpu::discover_gpus() {
        Ok(v) => v.into_iter().find(|g| g.index == index).map(|g| g.stable_key()),
        Err(_) => Some(format!("idx:{index}")),
    }
}

/// The default profile of GPU `index`: by stable key, else by the index-keyed entry.
pub fn default_profile_for(cfg: &Config, index: usize) -> Option<String> {
    gpu_stable_key_offline(index).filter(|k|k.starts_with("GPU-")).and_then(|k| cfg.auto_load_profiles.get(&k).cloned())
}

fn migrate_legacy(m: &mut Map<String, Value>) {
    if let Some(old) = m.remove("auto_load_profile") {
        let e = m.entry("auto_load_profiles").or_insert_with(|| json!({}));
        if let Value::Object(o) = e { o.entry("idx:0").or_insert(old); }
    }
}

/// Set (Some) or clear (None) GPU `index`'s default profile.
pub fn set_default_profile(index: usize, name: Option<&str>) -> Result<(), String> {
    if name==Some("_live") { return Err("Reserved internal profile name".into()); }
    let mut m = persistent_load(PERSISTENT_CONFIG_FILE)?;
    migrate_legacy(&mut m);
    let key = gpu_stable_key_offline(index).ok_or_else(|| format!("GPU {index} not found"))?;
    if !key.starts_with("GPU-") {
        return Err("Cannot verify GPU UUID; read the GPU before changing its boot profile".into());
    }
    let entry = m.entry("auto_load_profiles").or_insert_with(|| json!({}));
    if !entry.is_object() { *entry = json!({}); }
    let profiles = entry.as_object_mut().unwrap();
    // One entry per GPU: drop the index-keyed one (legacy / stored while discovery failed) when the GPU
    // now has a stable key, or autoload would see two defaults for the same card.
    let by_index = format!("idx:{index}");
    if key != by_index { profiles.remove(&by_index); }
    match name {
        Some(n) => { profiles.insert(key, json!(n)); }
        None => { profiles.remove(&key); }
    }
    if profiles.is_empty() { m.remove("auto_load_profiles"); }
    persistent_save(PERSISTENT_CONFIG_FILE, &m).map_err(|e| format!("cannot write {PERSISTENT_CONFIG_FILE}: {e}"))
}

/// Remove every auto-load entry pointing at `name` (any GPU). Returns true if any.
pub fn clear_default_references(name: &str) -> Result<bool, String> {
    let mut m = persistent_load(PERSISTENT_CONFIG_FILE)?;
    migrate_legacy(&mut m);
    let Some(Value::Object(profiles)) = m.get_mut("auto_load_profiles") else { return Ok(false) };
    let before = profiles.len();
    profiles.retain(|_, v| v.as_str() != Some(name));
    let changed = profiles.len() != before;
    if profiles.is_empty() { m.remove("auto_load_profiles"); }
    if changed {
        persistent_save(PERSISTENT_CONFIG_FILE, &m).map_err(|e| format!("cannot write {PERSISTENT_CONFIG_FILE}: {e}"))?;
    }
    Ok(changed)
}

#[cfg(test)]
mod reset_tests {
    use super::*;
    use std::cell::{Cell, RefCell};

    #[test]
    fn a_damaged_config_is_not_an_empty_one() {
        let path = std::env::temp_dir().join(format!("nvcurve-config-{}", std::process::id()));
        let p = path.to_str().unwrap();
        assert_eq!(persistent_load(p), Ok(Map::new()));
        for bad in ["", "{\"max_delta_khz\": 1000000,", "[]"] {
            std::fs::write(&path, bad).unwrap();
            assert!(persistent_load(p).is_err(), "{bad}");
        }
        std::fs::write(&path, r#"{"max_delta_khz":1000000}"#).unwrap();
        assert_eq!(persistent_load(p).unwrap()["max_delta_khz"], 1000000);
        std::fs::remove_file(&path).unwrap();
    }

    struct Fake {
        identity: Option<String>, curve: Option<String>, offsets: Option<String>,
        mem: Cell<Option<i32>>, lock: Option<String>, power: RefCell<Result<(u32, Option<u32>), String>>,
        pm: Option<String>, writes: RefCell<Vec<&'static str>>,
    }
    impl ResetHw for Fake {
        fn identity(&self) -> Result<(), String> { self.identity.clone().map_or(Ok(()), Err) }
        fn curve(&self) -> Result<String, String> { self.writes.borrow_mut().push("curve"); self.curve.clone().map_or(Ok("curve reset".into()), Err) }
        fn mem_offset(&self) -> Option<i32> { self.mem.get() }
        fn set_mem_offset_zero(&self) -> Result<(), String> { self.writes.borrow_mut().push("mem"); self.mem.set(Some(0)); Ok(()) }
        fn all_clock_offsets(&self) -> Result<Vec<String>, String> { self.writes.borrow_mut().push("offsets"); self.offsets.clone().map_or(Ok(vec![]), Err) }
        fn release_mem_lock(&self) -> Result<(), String> { self.writes.borrow_mut().push("lock"); self.lock.clone().map_or(Ok(()), Err) }
        fn power_limit(&self) -> Result<(u32, Option<u32>), String> { self.power.borrow().clone() }
        fn set_power_limit(&self, w: u32) -> Result<(), String> { self.writes.borrow_mut().push("power"); *self.power.borrow_mut() = Ok((w, Some(w))); Ok(()) }
        fn power_mizer(&self) -> Result<limits::PowerMizer, String> {
            self.pm.clone().map_or(Ok(limits::PowerMizer { current: "auto", supported: vec!["auto"] }), Err)
        }
        fn set_power_mizer_auto(&self) -> Result<(), String> { self.writes.borrow_mut().push("pm"); Ok(()) }
    }
    fn fake() -> Fake {
        Fake { identity: None, curve: None, offsets: None, mem: Cell::new(Some(0)), lock: None,
               power: RefCell::new(Ok((200, Some(200)))), pm: None, writes: RefCell::new(vec![]) }
    }
    fn status<'a>(r: &'a ResetReport, k: &str) -> &'a str { r.components[k].as_str().unwrap() }

    #[test]
    fn curve_failure_is_reported_with_the_skipped_steps() {
        // Reset All still aborts before NVML after a failed V/F reset, but says what it skipped.
        let f = Fake { curve: Some("curve readback mismatch".into()), ..fake() };
        let r = reset_everything_with(&f);
        assert!(!r.ok());
        assert_eq!(status(&r, "curve"), "failed");
        for k in ["clock_offsets", "mem_lock", "power_limit", "power_mizer"] { assert_eq!(status(&r, k), "skipped"); }
        assert_eq!(*f.writes.borrow(), vec!["curve"]);
        // The trial reset puts the profile extras back even then (its documented contract).
        let r = reset_trial_with(&f);
        assert_eq!(status(&r, "mem_lock"), "verified");
    }

    #[test]
    fn three_distinct_outcomes() {
        // transient NVML read error: never full success
        let f = Fake { power: RefCell::new(Err("NVML_ERROR_GPU_IS_LOST".into())), ..fake() };
        let r = reset_everything_with(&f);
        assert!(!r.ok()); assert_eq!(status(&r, "power_limit"), "unreadable");
        // unsupported feature: not an error
        let f = Fake { pm: Some("power_mizer: Not Supported".into()), ..fake() };
        let r = reset_everything_with(&f);
        assert!(r.ok()); assert_eq!(status(&r, "power_mizer"), "unsupported");
        // PowerMizer query error is reported
        let f = Fake { pm: Some("NVML_ERROR_UNKNOWN".into()), ..fake() };
        assert!(!reset_everything_with(&f).ok());
    }

    #[test]
    fn partial_clock_offset_reset_is_never_unsupported() {
        // Only the dedicated "nothing could be inspected" result counts as unsupported.
        let f = Fake { offsets: Some("NVML clock offsets Not Supported".into()), ..fake() };
        let r = reset_everything_with(&f);
        assert!(r.ok()); assert_eq!(status(&r, "clock_offsets"), "unsupported");
        // A mixed result whose text mentions an unsupported P-state is still a failure.
        let f = Fake { offsets: Some("incomplete NVML reset: P0 memory: read-back 400 MHz; P2 core: NVML error 3: Not Supported; completed: none".into()), ..fake() };
        let r = reset_everything_with(&f);
        assert!(!r.ok()); assert_eq!(status(&r, "clock_offsets"), "failed");
        let f = Fake { offsets: Some("incomplete NVML reset: cannot enumerate all memory/graphics P-states: not found; completed: none".into()), ..fake() };
        assert_eq!(status(&reset_everything_with(&f), "clock_offsets"), "failed");
    }

    #[test]
    fn ambiguous_identity_writes_nothing() {
        let f = Fake { identity: Some("two GPUs".into()), ..fake() };
        let r = reset_everything_with(&f);
        assert!(!r.ok());
        assert!(f.writes.borrow().is_empty());
        assert_eq!(status(&r, "mem_lock"), "skipped");
        assert!(f.writes.borrow().is_empty());
        assert!(!reset_trial_with(&f).ok());
        assert!(f.writes.borrow().is_empty());
    }

    #[test]
    fn trial_reports_released_lock_and_verifies_power() {
        let f = Fake { mem: Cell::new(Some(500)), power: RefCell::new(Ok((150, Some(175)))), ..fake() };
        let r = reset_trial_with(&f);
        assert!(r.ok(), "{:?}", r.errs);
        assert_eq!(status(&r, "mem_lock"), "verified");
        assert_eq!(status(&r, "mem_offset"), "verified");
        assert_eq!(status(&r, "power_limit"), "verified");
        let f = Fake { lock: Some("NVML_ERROR_NO_PERMISSION".into()), ..fake() };
        let r = reset_trial_with(&f);
        assert_eq!(status(&r, "mem_lock"), "failed");
    }
}
