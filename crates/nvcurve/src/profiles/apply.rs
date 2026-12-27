//! Transactional profile application. All entry points (GUI, CLI, autoload)
//! call this one path under ops::gpu_write_lock. No stock-reset interlude.
//! Profile validation and two driver reads occur before the first GPU write.
use super::native::{load_profile, profile_path, ProfileData};
use crate::config::Config;
use crate::hal::{flatten_guard, gpu, limits, snapshot, vfcurve};
use crate::nvapi::{Gpu, CT_POINTS};
use crate::safety::{validate_limits, validate_write, Limits, MAX_CLOCK_COMP_MHZ};
use crate::types::{CurveState, Domain};
use log::{error, info, warn};
use std::collections::BTreeMap;
use std::path::Path;

#[derive(Debug, Default)]
pub struct ApplyOutcome {
    pub errors: Vec<String>,
    pub warnings: Vec<String>,
    /// Exactly what the driver must return after the V/F write.
    pub deltas: vfcurve::PointDeltas,
    /// Frozen GPU-point plan from the actual transaction (not a separate preview).
    pub point_plan: Vec<serde_json::Value>,
}

fn checked_limits(idx: u32, p: &ProfileData) -> Result<(), String> {
    p.validate_structure()?;
    let limits = Limits { power_limit_w: p.power_limit_w, mem_offset_mhz: p.mem_offset_mhz,
        mem_locked_min_mhz: p.mem_locked_min_mhz, mem_locked_max_mhz: p.mem_locked_max_mhz,
        gpu_clock_cap_mhz: p.gpu_clock_cap_mhz };
    let invalid = validate_limits(idx, &limits);
    if !invalid.is_empty() {
        return Err(invalid.into_iter().map(|e| e.message).collect::<Vec<_>>().join("; "));
    }
    if p.flatten_from.is_some() != p.flatten_mhz.is_some() {
        return Err("flatten_from and flatten_mhz must be provided together".into());
    }
    let comp = p.gpu_clock_comp_mhz.unwrap_or(0);
    if !(0..=MAX_CLOCK_COMP_MHZ).contains(&comp) {
        return Err(format!("gpu_clock_comp_mhz {comp} outside 0..={MAX_CLOCK_COMP_MHZ}"));
    }
    if let Some(cap) = p.gpu_clock_cap_mhz {
        if !(210..=4000).contains(&cap.checked_add(comp).ok_or("GPU clock cap overflow")?) {
            return Err("GPU clock cap plus compensation outside 210–4000 MHz".into());
        }
    } else if comp != 0 {
        return Err("gpu_clock_comp_mhz needs gpu_clock_cap_mhz".into());
    }
    if p.power_limit_w.is_some_and(|v| !(1..=1000).contains(&v)) {
        return Err("power_limit_w must be within 1..=1000 W".into());
    }
    if p.mem_offset_mhz.is_some_and(|v| i32::try_from(v).is_err()) {
        return Err("mem_offset_mhz cannot fit signed i32".into());
    }
    if p.flatten_mhz.is_some_and(|v| !(210..=4000).contains(&v)) {
        return Err("flatten_mhz outside plausible 210–4000 MHz range".into());
    }
    if p.mem_locked_min_mhz.is_some() && p.mem_locked_max_mhz.is_none() {
        return Err("mem_locked_min_mhz requires mem_locked_max_mhz".into());
    }
    Ok(())
}

/// Build one full *logical* clock-table request from the currently active
/// point mask. This clears stale CT memory deltas and every unmentioned core
/// point, without a separate reset phase. Never send unknown indices.
fn prepare_deltas(p: &ProfileData, state: &CurveState, mask: &[u8; 32],
                  old_offsets: &[i32], max_delta: i64, warnings: &mut Vec<String>)
    -> Result<vfcurve::PointDeltas, String>
{
    let mut requested = p.deltas()?;
    let active = |i: usize| i < CT_POINTS && mask[i / 8] & (1u8 << (i % 8)) != 0;
    for &i in requested.keys() {
        let i = usize::try_from(i).map_err(|_| "negative profile point index")?;
        if !active(i) { return Err(format!("profile point {i} not in GPU mask")); }
        if !state.points.iter().any(|pt| pt.index == i) {
            return Err(format!("profile point {i} is not a populated V/F point"));
        }
    }
    let memory_points: Vec<i64> = requested.keys().copied().filter(|&i| state.points.iter()
        .any(|pt| pt.index as i64 == i && pt.domain == Domain::Memory)).collect();
    for i in &memory_points { requested.remove(i); }
    if !memory_points.is_empty() {
        warnings.push(format!("Ignored legacy memory-domain curve_deltas {memory_points:?}; NVML controls memory offsets"));
    }
    if let Some((from, mhz)) = p.flatten() {
        requested.extend(vfcurve::flatten_deltas(state, from, mhz)?);
    }
    // Core + memory CT points are set in the same write; stale memory deltas
    // must be cleared before applying an NVML mem_offset_mhz value.
    let mut deltas = vfcurve::PointDeltas::new();
    for pt in &state.points {
        if !active(pt.index) {
            if requested.contains_key(&(pt.index as i64)) {
                return Err(format!("point {} is not programmable", pt.index));
            }
            continue;
        }
        if pt.domain == Domain::Memory { deltas.insert(pt.index as i64, 0); }
        else { deltas.insert(pt.index as i64, requested.remove(&(pt.index as i64)).unwrap_or(0)); }
    }
    if !requested.is_empty() { return Err(format!("unknown GPU point(s): {:?}", requested.keys().collect::<Vec<_>>())); }
    // VFP status may omit indices (or stop before all active CT entries).
    // Check the complete driver table, rather than assuming every point up
    // to state.points.len() has been represented by VFP status. Clear any
    // unrepresented active nonzero delta; fail closed for masked-out points.
    for (i, &old) in old_offsets.iter().enumerate() {
        if old == 0 || deltas.contains_key(&(i as i64)) { continue; }
        if !active(i) { return Err(format!("stale offset {old} kHz on masked-out CT point {i}")); }
        deltas.insert(i as i64, 0);
    }
    let invalid = validate_write(&deltas, max_delta);
    if !invalid.is_empty() { return Err(invalid.join("; ")); }
    // A strict floor check: never silently clamp a prepared offset after the
    // safety guard calculated the intended target.
    for (&i, &d) in &deltas {
        if let Some(pt) = state.points.iter().find(|pt| pt.index as i64 == i) {
            if pt.domain == Domain::Gpu && d < vfcurve::floor_delta_khz(pt) {
                return Err(format!("point {i}: delta {d} is below the safe floor {}", vfcurve::floor_delta_khz(pt)));
            }
        }
    }
    Ok(deltas)
}

/// First flatten point whose stock clock the active core cap hides. Without V3 tuples the base is
/// freq − delta; three neighbours with one and the same offset ≥ 0, all held at the cap, show the cap and
/// not their base. (A flatten the curve already carries has other offsets from point to point: its base is
/// right. Two neighbours can share a base clock.)
fn clamped_base_point(state: &CurveState, from: i64, cap_mhz: u32) -> Option<usize> {
    let cap = i64::from(cap_mhz) * 1000;
    let held = |pt: &crate::types::VfPoint| pt.delta_khz >= 0
        && (i64::from(pt.freq_khz) - cap).abs() < vfcurve::CLOCK_STEP_KHZ;
    let gpu: Vec<_> = state.points.iter().filter(|pt| pt.domain == Domain::Gpu && pt.index as i64 >= from).collect();
    gpu.windows(3).find(|w| w.iter().all(|pt| held(pt) && pt.delta_khz == w[0].delta_khz)).map(|w| w[0].index)
}

fn old_deltas(indices: &vfcurve::PointDeltas, old: &[i32]) -> vfcurve::PointDeltas {
    indices.keys().filter_map(|&i| usize::try_from(i).ok().and_then(|idx| old.get(idx))
        .map(|&v| (i, i64::from(v)))).collect()
}

/// The points whose stored delta differs from the target: the only ones sent. Re-applying the
/// active curve (login scene after autoload, resume passes, one curve in the daily and the game
/// scene) then writes nothing, and memory-domain points already at 0 are not reprogrammed at
/// every scene switch. Verification still covers every target point.
fn changed_points(deltas: &vfcurve::PointDeltas, old: &[i32]) -> vfcurve::PointDeltas {
    deltas.iter().filter(|&(&i, &d)| usize::try_from(i).ok().and_then(|i| old.get(i)).map(|&o| i64::from(o)) != Some(d))
        .map(|(&i, &d)| (i, d)).collect()
}

/// Memory-domain points of a prepared table. On some drivers they show the NVML memory offset instead of a
/// separate one: 0 must not be written to, or expected from, them while such an offset is active.
fn memory_points(state: &CurveState, deltas: &vfcurve::PointDeltas) -> vfcurve::PointDeltas {
    deltas.iter().filter(|&(&i, _)| state.points.iter().any(|pt| pt.index as i64 == i && pt.domain == Domain::Memory))
        .map(|(&i, &d)| (i, d)).collect()
}

/// Memory points after the NVML write: 0 (the driver keeps the offset elsewhere) or the requested offset,
/// which the driver may clamp here. Another sign, or more than was asked for, is a second offset on top.
fn verify_memory_points(memory: &vfcurve::PointDeltas, readback: &[i32], effective_mhz: i32) -> Vec<String> {
    let most = 2 * i64::from(effective_mhz) * 1000;
    memory.keys().filter_map(|&p| match usize::try_from(p).ok().and_then(|i| readback.get(i)).map(|&v| i64::from(v)) {
        None => Some(format!("point {p}: missing from ClockBoostTable read-back")),
        Some(got) if (most.min(0)..=most.max(0)).contains(&got) => None,
        Some(got) => Some(format!("memory point {p}: read {got:+} kHz with a VRAM offset of {effective_mhz:+} MHz")),
    }).collect()
}

/// Setting the NVML memory offset makes some drivers rebuild the clock table and drop every core offset.
/// Writes the dropped ones once more and verifies them; Ok(true) when that was needed. Only points that
/// read exactly 0 count as dropped: any other value is someone else's write and fails the apply.
fn rewrite_dropped_core(core: &vfcurve::PointDeltas, read: impl Fn() -> Result<Vec<i32>, String>,
                        write: impl FnOnce(&vfcurve::PointDeltas) -> Result<(), String>) -> Result<bool, String> {
    let now = read()?;
    let dropped = changed_points(core, &now);
    if dropped.is_empty() { return Ok(false); }
    if dropped.keys().any(|&i| usize::try_from(i).ok().and_then(|i| now.get(i)) != Some(&0)) {
        return Err(format!("core offsets changed with the VRAM offset: {}", vfcurve::verify_readback(core, &now).join("; ")));
    }
    write(&dropped)?;
    let wrong = vfcurve::verify_readback(core, &read()?);
    if wrong.is_empty() { Ok(true) }
    else { Err(format!("core offsets lost with the VRAM offset and not taken again: {}", wrong.join("; "))) }
}

#[derive(Default)]
struct Changed {
    memory_offset: bool,
    power: bool,
    core_lock: bool,
    memory_lock: bool,
}

/// The two index spaces of one card. The NVAPI index (`ops::reset_*`, `gpu::get_gpu`) and the NVML index
/// (`hal::limits`) agree only on a single-GPU machine: passing one where the other is expected resets the
/// other card. Rollback takes this struct so each call picks its own.
#[derive(Clone, Copy, Debug, PartialEq)]
struct Target { nvapi: usize, nvml: u32 }

/// After a failed cap write: is the running curve still under its own cap? Yes when the driver has no caps
/// at all, or when the cap last set through nvcurve can be written again. Unknown otherwise.
fn running_cap_holds(error: &str, recorded: Option<Option<(u32, u32)>>,
                     write: impl FnOnce(Option<(u32, u32)>) -> Result<(), String>) -> bool {
    crate::nvml::unsupported(error) || recorded.is_some_and(|cap| write(cap).is_ok())
}

/// The limits before an apply. `old_power` in mW; the locks from nvcurve's own record, None = never written.
#[derive(Clone, Copy)]
struct OldLimits { old_mem: Option<i32>, old_power: Option<u32>, old_cap: Option<Option<(u32, u32)>>, old_mem_lock: Option<Option<(u32, u32)>> }

/// Best-effort rollback, not an ACID guarantee. NVML does not expose clock locks: the previous core cap
/// is known only from nvcurve's own record (`old_cap`, see `limits::recorded_lock`), taken before the apply.
fn revert_profile(g: Gpu, t: Target, previous: &vfcurve::PointDeltas,
                  old: OldLimits, changed_locks: &Changed) -> String {
    let OldLimits { old_mem, old_power, old_cap, old_mem_lock } = old;
    let idx = t.nvml;
    let mut errors = Vec::new();
    // Stock first when the core cap changed: neither the failed curve nor the previous one may run under
    // a cap that is not its own while the caps are swapped.
    let at_stock = !changed_locks.core_lock || match crate::ops::reset_vf_offsets_verified(t.nvapi, None) {
        Ok(_) => true,
        Err(e) => { errors.push(format!("stock reset failed ({e}); core lock not touched again over an unverified curve")); false }
    };
    // Restore NVML memory offset BEFORE any old memory-domain CT offsets;
    // reversing this order could transiently double the VRAM overclock.
    // Before the core points too: this write can drop them (rewrite_dropped_core), and the stock reset
    // above can have cleared an offset the apply itself did not change.
    if changed_locks.memory_offset || (changed_locks.core_lock && old_mem.is_some_and(|m| m != 0)) {
        if let Some(old) = old_mem {
            if let Err(e) = limits::set_clock_offsets(None, Some(old), idx) {
                errors.push(format!("NVML memory offset restore: {e}"));
            }
        } else { errors.push("NVML previous memory offset unknown".into()); }
    }
    let mut restore_curve = !changed_locks.core_lock;
    if changed_locks.core_lock && at_stock {
        match old_cap {
            // The curve only comes back once its own cap is active again.
            Some(Some((min, max))) => match limits::set_gpu_locked_clocks(min, max, idx) {
                Ok(()) => restore_curve = true,
                Err(e) => errors.push(format!("V/F curve left at STOCK: its core cap could not be set again ({e})")),
            },
            Some(None) => match limits::reset_gpu_locked_clocks(idx) {
                Ok(()) => restore_curve = true,
                Err(e) if crate::nvml::unsupported(&e) => restore_curve = true,
                Err(e) => errors.push(format!("V/F curve at stock, core cap release failed: {e}")),
            },
            // Never set through nvcurve this boot: a curve that relied on a cap would return uncapped (its
            // high-voltage points overclocked) right as the game loads. Stock is safe without a cap.
            None => match limits::reset_gpu_locked_clocks(idx) {
                Ok(()) => errors.push("V/F curve returned to STOCK, not to the previous curve (its core cap cannot be restored)".into()),
                Err(e) => errors.push(format!("V/F curve at stock, core cap release failed: {e}")),
            },
        }
    }
    if restore_curve {
        match vfcurve::restore_offsets_verified(g, previous) {
            // The stock reset above journaled "reset": say what runs now.
            Ok(()) => if changed_locks.core_lock { crate::ocjournal::record_live(g, "previous curve (failed apply)") },
            Err(e) => {
                crate::ocjournal::record_live(g, "unverified (failed write)");
                errors.push(format!("CT rollback: {e}"));
            }
        }
    }
    if changed_locks.power {
        if let Some(old) = old_power {
            if let Err(e) = limits::restore_power_limit_mw(old, idx) { errors.push(format!("power limit restore: {e}")); }
        } else { errors.push("previous power limit unknown".into()); }
    }
    if changed_locks.memory_lock {
        let restored=match old_mem_lock {
            Some(Some((lo,hi)))=>limits::set_mem_locked_clocks(lo,hi,idx),
            Some(None)=>limits::reset_mem_locked_clocks(idx),
            None=>Err("Prior VRAM lock range unknown; cannot restore it without guessing".into())
        };
        if let Err(e)=restored { errors.push(format!("VRAM lock rollback: {e}")); }
    }
    if errors.is_empty() { "previous offsets restored and verified".into() }
    else { format!("rollback INCOMPLETE: {}", errors.join("; ")) }
}

/// Read-only preflight shared by validation and actual apply. The caller of
/// apply must still hold the GPU write lock; a preview is only a snapshot.
struct PreparedProfile {
    gpu: Gpu,
    gpu_name: String,
    raw: crate::nvapi::Buf,
    state: CurveState,
    previous_offsets: Vec<i32>,
    deltas: vfcurve::PointDeltas,
    old_mem: Option<i32>,
    old_power: Option<u32>,
    warnings: Vec<String>,
}

fn preflight_profile(gpu_index: usize, p: &ProfileData, cfg: &Config,
                     expected: Option<(&str, &serde_json::Value, &serde_json::Value)>, invalid_points: &mut Vec<usize>) -> Result<PreparedProfile, String> {
    gpu::init_nvapi().map_err(|e| e.to_string())?;
    gpu::require_single_profile_target(gpu_index)?;
    checked_limits(gpu_index as u32, p)?;
    let (g, gname) = gpu::get_gpu(gpu_index).map_err(|e| e.to_string())?;
    let idx = gpu_index as u32;
    let mut out = ApplyOutcome::default();
    if !p.gpu_name.is_empty() && p.gpu_name != gname {
        return Err(format!("profile GPU {:?} differs from actual GPU {:?}", p.gpu_name, gname));
    }
    // An offset one P-state has on its own (another tool, a reset that failed halfway) must not survive a profile
    // switch unnoticed, nor be cleared without asking. The one set here for the whole card is replaced below.
    let foreign = limits::foreign_memory_offsets(idx)?;
    if !foreign.is_empty() {
        return Err(format!("some P-states have a memory offset of their own ({foreign}), from another tool or an incomplete reset; clear it with Reset All, then apply again"));
    }
    if let Some((_, _, device)) = expected {
        if &gpu::curve_device_identity(gpu_index,g,&gname)? != device { return Err("GPU device identity changed; read the curve again".into()); }
    }
    let (state, raw) = vfcurve::read_curve_with_raw_ct(g, &gname)?;
    if let (Some(uuid),Some(layout))=(&p.gpu_uuid,&p.voltage_layout) {
        let identity=gpu::curve_device_identity(gpu_index,g,&gname)?;
        let live:Vec<_>=state.points.iter().filter(|pt|pt.domain==Domain::Gpu && (pt.freq_khz>0 || pt.volt_uv>0)).map(|pt|(pt.index,pt.volt_uv)).collect();
        if !identity["uuid"].as_str().is_some_and(|s|s.eq_ignore_ascii_case(uuid)) || &live!=layout {
            return Err("Saved GPU UUID or voltage layout does not match the active GPU".into());
        }
    } else if expected.is_none() {
        out.warnings.push("Legacy profile has no GPU UUID/layout binding; re-save it after verifying the live GPU".into());
    }

    if let Some((expected_gpu, expected_points, _)) = expected {
        let points: Vec<_> = state.points.iter()
            .filter(|pt| pt.domain == Domain::Gpu && (pt.freq_khz > 0 || pt.volt_uv > 0))
            .map(|pt| serde_json::json!([pt.index, pt.volt_uv])).collect();
        if expected_gpu.is_empty() || gname != expected_gpu || points.is_empty()
            || expected_points.as_array() != Some(&points) {
            return Err("GPU or voltage layout changed; read the curve again".into());
        }
    }
    let previous_offsets = vfcurve::parse_ct_entries(raw.bytes()).into_iter().map(|(d, _)| d).collect::<Vec<_>>();
    let mask = vfcurve::get_boost_mask(g)?;
    let deltas = prepare_deltas(p, &state, &mask, &previous_offsets, cfg.max_delta_khz, &mut out.warnings)?;
    if let (Some((_, mhz)), Some(cap)) = (p.flatten(), p.gpu_clock_cap_mhz) {
        let actual_cap = cap + p.gpu_clock_comp_mhz.unwrap_or(0);
        if actual_cap < mhz { return Err(format!("GPU cap {actual_cap} MHz is below flatten target {mhz} MHz")); }
        if actual_cap != mhz { out.warnings.push(format!("NVML cap is {actual_cap} MHz, flatten plateau {mhz} MHz (compensation is intentional if calibrated)")); }
    }
    if state.points.iter().all(|p| p.domain != Domain::Gpu) {
        return Err("no GPU V/F points available".into());
    }
    flatten_guard::validate_curve_shape_detailed(&state, &deltas).map_err(|e| {
        invalid_points.extend(e.indices); format!("V/F safety preflight: {}", e.message)
    })?;
    // No V3 base tuples (driver without them, or rejected by the V1 cross-check in read_curve).
    if let (Some((from, _)), false) = (p.flatten(), state.points.iter().any(|p| p.base_khz.is_some())) {
        let cap = limits::recorded_lock("core_cap", idx).flatten().map(|(_, max)| max);
        // The capped flatten that is active already comes out unchanged: nothing is raised.
        let same = p.gpu_clock_cap_mhz.is_some() && state.points.iter()
            .filter(|pt| pt.domain == Domain::Gpu && pt.index as i64 >= from)
            .all(|pt| deltas.get(&(pt.index as i64)).map_or(true, |&d| d == i64::from(pt.delta_khz)));
        if let Some(i) = cap.filter(|_| !same).and_then(|cap| clamped_base_point(&state, from, cap)) {
            return Err(format!("point {i} is held at the active core cap and the driver gives no offset-free base clock: \
                the flatten offsets would come out too high. Release the core cap (Uncap) or reset the curve, then apply again"));
        }
        out.warnings.push("offset-free V3 tuples unavailable; flatten based on live frequency minus old offset (not a stability guarantee)".into());
    }
    let (confirmation, _raw2) = vfcurve::read_curve_with_raw_ct(g, &gname)?;
    if let Some((from, mhz)) = p.flatten() {
        flatten_guard::verify_flatten_preflight_detailed(&state, &confirmation, from, mhz, &deltas)
            .map_err(|e| { invalid_points.extend(e.indices); format!("Flatten safety preflight: {}", e.message) })?;
    } else if confirmation.points.len() != state.points.len() || state.points.iter().zip(&confirmation.points)
        .any(|(p, q)| p.index != q.index || p.domain != q.domain || p.volt_uv != q.volt_uv || p.delta_khz != q.delta_khz) {
        return Err("V/F points changed during preflight".into());
    }
    // Another tool may not honor /run/nvcurve.lock. Re-read exact CT deltas
    // immediately before writing; abort without rollback when already stale.
    let latest = vfcurve::read_clock_offsets(g)?;
    if latest != previous_offsets { return Err("CT changed during preflight; refusing stale write".into()); }
    if old_deltas(&deltas, &previous_offsets).len() != deltas.len() { return Err("cannot capture complete CT rollback baseline".into()); }
    let old_mem = limits::get_clock_offsets(idx).mem_offset_mhz;
    let old_power = limits::current_power_limit_mw(idx).ok();
    // All fallible range checks and reads above happen before any GPU write.
    if old_mem.is_none() {
        return Err("cannot capture previous NVML memory offset; refusing unverified memory reset".into());
    }
    if p.power_limit_w.is_some() && old_power.is_none() {
        return Err("cannot capture previous power limit for rollback".into());
    }
    if let Some((_, _, device)) = expected {
        if &gpu::curve_device_identity(gpu_index,g,&gname)? != device { return Err("GPU identity changed during preflight".into()); }
    }
    Ok(PreparedProfile { gpu: g, gpu_name: gname, raw, state, previous_offsets, deltas,
        old_mem, old_power, warnings: out.warnings })
}

/// In-memory draft validation. No profile/snapshot/journal writes, no setters,
/// no privilege escalation. Apply independently repeats this preflight.
pub fn validate_profile_draft(gpu_index: usize, p: &ProfileData, cfg: &Config,
                              expected_gpu: &str, expected_points: &serde_json::Value, expected_device: &serde_json::Value, invalid_points: &mut Vec<usize>)
    -> Result<serde_json::Value, String>
{
    invalid_points.clear();
    let prepared = preflight_profile(gpu_index, p, cfg, Some((expected_gpu, expected_points, expected_device)), invalid_points)?;
    let projected: Vec<_> = prepared.state.points.iter().filter(|pt| pt.domain == Domain::Gpu)
        .filter_map(|pt| prepared.deltas.get(&(pt.index as i64)).map(|d| serde_json::json!({
            "index": pt.index, "volt_uV": pt.volt_uv, "base_kHz": pt.base_freq_khz(),
            "requested_delta_kHz": d, "projected_kHz": pt.base_freq_khz() + *d,
        }))).collect();
    Ok(serde_json::json!({"gpu": prepared.gpu_name, "points": projected,
        "warnings": prepared.warnings, "timestamp": prepared.state.timestamp, "device_identity": expected_device,
        "scope": "read_only_preflight_not_stability_or_apply_guarantee"}))
}

/// `profile apply --dry-run`: the read-only preflight of exactly the apply that would run (profile
/// validation, GPU identity, curve and mask reads). Writes nothing; returns the preflight's warnings.
pub fn dry_run_profile(gpu_index: usize, name: &str, cfg: &Config) -> Result<Vec<String>, String> {
    let path = profile_path(&cfg.profile_dir, name).ok_or("invalid profile name")?;
    let p = load_profile(&path)?;
    preflight_profile(gpu_index, &p, cfg, None, &mut Vec::new()).map(|prepared| prepared.warnings)
}

/// Single attempt. Caller must hold `ops::gpu_write_lock` across the call.
/// Validation failures never write to the GPU. A write/readback failure
/// triggers one best-effort rollback; repeated retries on an Xid GPU are unsafe.
pub fn apply_profile(gpu_index: usize, name: &str, cfg: &Config) -> Result<ApplyOutcome, String> {
    let path = profile_path(&cfg.profile_dir, name).ok_or("invalid profile name")?;
    apply_profile_checked(gpu_index, &load_profile(&path)?, cfg, None)
}
/// Edited GUI curve carries the frozen device and voltage layout through the
/// actual preflight, not only a preliminary check in the root helper.
pub fn apply_profile_checked(gpu_index: usize, p: &ProfileData, cfg: &Config,
    expected: Option<(&str, &serde_json::Value, &serde_json::Value)>) -> Result<ApplyOutcome, String> {
    apply_checked(gpu_index, p, cfg, expected, true)
}
fn apply_checked(gpu_index: usize, p: &ProfileData, cfg: &Config,
    expected: Option<(&str, &serde_json::Value, &serde_json::Value)>, may_reset: bool) -> Result<ApplyOutcome, String> {
    let PreparedProfile { gpu: g, gpu_name: gname, raw, state, previous_offsets, deltas,
        old_mem, old_power, warnings, .. } = preflight_profile(gpu_index, p, cfg, expected, &mut Vec::new())?;
    let idx = gpu_index as u32;
    let mut out = ApplyOutcome { warnings, ..ApplyOutcome::default() };
    let memory = memory_points(&state, &deltas);
    let core: vfcurve::PointDeltas = deltas.iter().filter(|&(i, _)| !memory.contains_key(i)).map(|(&i, &d)| (i, d)).collect();
    // Memory points that show the active NVML offset are NVML's to change: writing 0 there would drop it.
    let mirrored = |i: &i64| memory.contains_key(i) && usize::try_from(*i).ok().and_then(|i| previous_offsets.get(i))
        .is_some_and(|&ct| limits::mirrors_memory_offset(i64::from(ct), old_mem.unwrap_or(0)));
    let own: vfcurve::PointDeltas = deltas.iter().filter(|&(i, _)| !mirrored(i)).map(|(&i, &d)| (i, d)).collect();
    let mut changes = changed_points(&deltas, &previous_offsets);
    changes.retain(|i, _| !mirrored(i));
    // Every point, not only the changed ones: the memory offset can drop those the apply leaves alone.
    let previous = old_deltas(&own, &previous_offsets);
    let old_cap = limits::recorded_lock("core_cap", idx);
    let old_mem_lock = limits::recorded_lock("mem_lock", idx);
    let old_limits = OldLimits { old_mem, old_power, old_cap, old_mem_lock };
    // Raising an unknown cap could expose the running curve, so that one goes to stock first (below).
    let stock_first = p.gpu_clock_cap_mhz.is_some() && old_cap.is_none()
        && (state.points.iter().any(|pt| pt.domain == Domain::Gpu && pt.delta_khz != 0) || previous_offsets.iter().enumerate().any(|(i,&d)|d!=0 && !state.points.iter().any(|pt|pt.index==i && pt.domain==Domain::Memory)));
    if cfg.auto_snapshot && snapshot::save(g, &gname, &cfg.snapshot_dir, Some(cfg.max_snapshots), Some(raw.bytes())).is_none() {
        warn!("Auto-snapshot failed");
    }
    if let Some((_, _, device)) = expected {
        if &gpu::curve_device_identity(gpu_index,g,&gname)? != device { return Err("GPU identity changed before write".into()); }
    }
    // Named/CLI profiles also take snapshots; their CT baseline can become stale during that I/O.
    if vfcurve::read_clock_offsets(g)? != previous_offsets { return Err("CT changed before write".into()); }
    gpu::require_single_profile_target(gpu_index)?;
    if gpu::get_gpu(gpu_index).map_err(|e| e.to_string())?.0 != g {
        return Err("GPU handle changed before profile write".into());
    }
    if stock_first {
        // The cap of a curve another tool set, or one lost with a refused cap write, is not known.
        if !may_reset { return Err("the running curve changed again after its reset to stock".into()); }
        crate::ops::reset_vf_offsets_verified(gpu_index, None)?;
        const NOTE: &str = "The core cap of the running curve was not known, so that curve was reset to stock first.";
        let mut done = apply_checked(gpu_index, p, cfg, expected, false)
            .unwrap_or_else(|e| ApplyOutcome { errors: vec![e], ..ApplyOutcome::default() });
        if done.errors.is_empty() { done.warnings.push(NOTE.into()); } else { done.errors.push(NOTE.into()); }
        return Ok(done);
    }
    let target = Target { nvapi: gpu_index, nvml: idx };
    let mut changed_locks = Changed::default();
    // The core cap goes in BEFORE the curve it belongs to: a curve that relies on its cap (flatten, high
    // points raised) must never run, even for a moment, under the old cap or none. The cap of the curve
    // being replaced is unreadable, so a failure from here on returns to stock (see revert_profile).
    // The curve being replaced relies on its cap just as much: where that one is known to be lower, it stays
    // until the new curve is in, and only then the cap goes up. A profile without a cap releases the old one
    // at the end likewise: the new curve then runs under the old, tighter limit until then.
    let cap = p.gpu_clock_cap_mhz.map(|v| (v + p.gpu_clock_comp_mhz.unwrap_or(0)) as u32);
    let first_cap = cap.map(|new| old_cap.flatten().map_or(new, |(_, old)| old.min(new)));
    if let Some(max) = first_cap {
        changed_locks.core_lock = true; // setter can partially succeed
        if let Err(e) = limits::set_gpu_locked_clocks(0, max, idx) {
            // The curve has not been touched: when its own cap is certain to hold, leave it running.
            if running_cap_holds(&e, old_cap, |cap| match cap {
                Some((min, max)) => limits::set_gpu_locked_clocks(min, max, idx),
                None => limits::reset_gpu_locked_clocks(idx),
            }) {
                out.errors.push(format!("core clock cap failed before the curve was written: {e}; the running curve and its core cap were kept"));
                return Ok(out);
            }
            let rollback = revert_profile(g, target, &previous, old_limits, &changed_locks);
            out.errors.push(format!("core clock cap failed before the curve was written: {e}; {rollback}"));
            return Ok(out);
        }
    }
    // Clearing a stale memory point can take the NVML offset with it: a rollback then sets it again.
    if old_mem != Some(0) && changes.keys().any(|i| memory.contains_key(i)) { changed_locks.memory_offset = true; }
    let (rc, reason) = if changes.is_empty() { (0, String::new()) }
                       else { vfcurve::write_prepared_offsets(g, &changes, raw.bytes()) };
    if rc != 0 {
        let rollback = revert_profile(g, target, &previous, old_limits, &changed_locks);
        out.errors.push(format!("CT write failed {rc}: {reason}; {rollback}"));
        return Ok(out);
    }
    // CT must be applied/verified before *any* NVML VRAM offset write.
    let mismatch = vfcurve::read_clock_offsets(g).map(|offs| vfcurve::verify_readback(&own, &offs));
    let first_error = match mismatch {
        Err(e) => Some(format!("CT read-back unavailable: {e}")),
        Ok(v) if !v.is_empty() => Some(format!("CT read-back mismatch: {}", v.join("; "))),
        _ => None,
    };
    if let Some(e) = first_error {
        let rollback = revert_profile(g, target, &previous, old_limits, &changed_locks);
        out.errors.push(format!("{e}; {rollback}"));
        return Ok(out);
    }
    // Do not convert NVML failures into non-fatal warnings: a mixed CT and
    // NVML configuration must never be marked as an applied profile.
    let apply_limits = (|| -> Result<(), String> {
        // VRAM lock: set when the profile has one, otherwise left as it is (what the GUI mirrors).
        // Resetting it on every apply was an extra memory-clock change at every scene switch.
        // Before the offset: the raised memory clock must not run unlocked in between.
        if let Some(max) = p.mem_locked_max_mhz {
            let min = p.mem_locked_min_mhz.unwrap_or(max);
            changed_locks.memory_lock = true;
            limits::set_mem_locked_clocks(min as u32, max as u32, idx)?;
        }
        let requested_mem = i32::try_from(p.mem_offset_mhz.unwrap_or(0))
            .map_err(|_| "mem_offset_mhz out of i32 range")?;
        // Read again: the CT write above may have changed it.
        if limits::get_clock_offsets(idx).mem_offset_mhz != Some(requested_mem) {
            changed_locks.memory_offset = true; // setter can partially succeed
            limits::set_clock_offsets(None, Some(requested_mem), idx)?;
            // Until this the GPU runs the stock curve, still under the core cap set above.
            let rewritten = rewrite_dropped_core(&core, || vfcurve::read_clock_offsets(g), |lost| {
                let raw = vfcurve::read_clock_table_raw(g)?;
                match vfcurve::write_prepared_offsets(g, lost, raw.bytes()) {
                    (0, _) => Ok(()),
                    (rc, why) => Err(format!("CT write after the VRAM offset failed {rc}: {why}")),
                }
            })?;
            if rewritten { info!("The driver dropped the core offsets with the VRAM offset; written again and verified"); }
        }
        // Power limit only when the profile names one (GUI profiles never do). Forcing NVML's default
        // overrode the cTGP / Dynamic Boost the scene's firmware step had just set, or failed and
        // rolled the whole curve back.
        if let Some(wanted) = p.power_limit_w.map(|v| v as u32) {
            if old_power != Some(wanted * 1000) {
                changed_locks.power = true;
                limits::set_power_limit(wanted, idx)?;
            }
        }
        // Last: the cap goes up to the profile's own, or away when it has none.
        if cap.is_none() {
            changed_locks.core_lock = true; // can fail and still have released it
            match limits::reset_gpu_locked_clocks(idx) {
                Ok(()) => {},
                Err(e) if crate::nvml::unsupported(&e) => changed_locks.core_lock = false,
                Err(e) => return Err(format!("reset GPU lock: {e}")),
            }
        } else if let Some(max) = cap.filter(|_| cap != first_cap) {
            limits::set_gpu_locked_clocks(0, max, idx).map_err(|e| format!("core clock cap: {e}"))?;
        }
        Ok(())
    })();
    if let Err(e) = apply_limits {
        let rollback = revert_profile(g, target, &previous, old_limits, &changed_locks);
        out.errors.push(format!("NVML apply failure: {e}; {rollback}"));
        return Ok(out);
    }
    // The NVML setters can change how the driver reports a curve. Verify
    // again after the entire transaction, not only between CT and NVML.
    let final_check = vfcurve::read_clock_offsets(g).map(|offs| {
        let mut wrong = vfcurve::verify_readback(&core, &offs);
        wrong.extend(verify_memory_points(&memory, &offs, p.mem_offset_mhz.unwrap_or(0) as i32));
        wrong
    });
    let final_error = match final_check {
        Err(e) => Some(format!("post-NVML CT read-back unavailable: {e}")),
        Ok(v) if !v.is_empty() => Some(format!("post-NVML CT mismatch: {}", v.join("; "))),
        _ => None,
    };
    let final_error = final_error.or_else(|| {
        let wanted = p.mem_offset_mhz.unwrap_or(0) as i32;
        let got = limits::get_clock_offsets(idx).mem_offset_mhz;
        if got != Some(wanted) { return Some(format!("NVML memory offset mismatch: requested {wanted}, read {got:?}")); }
        match limits::foreign_memory_offsets(idx) {
            Ok(left) if left.is_empty() => None,
            Ok(left) => Some(format!("memory offsets left in other P-states ({left})")),
            Err(e) => Some(e),
        }
    });
    let final_error = final_error.or_else(|| {
        let wanted = p.power_limit_w.map(|w| w as u32);
        let got = limits::current_power_limit_mw(idx).ok();
        wanted.and_then(|w| (got != Some(w * 1000)).then(|| format!("power limit mismatch: requested {w} W, read {got:?} mW")))
    });
    if let Some(e) = final_error {
        let rollback = revert_profile(g, target, &previous, old_limits, &changed_locks);
        out.errors.push(format!("Final verification: {e}; {rollback}"));
        return Ok(out);
    }
    if p.gpu_clock_cap_mhz.is_some() || p.mem_locked_max_mhz.is_some() {
        out.warnings.push("NVML lock setters succeeded, but the driver does not expose the prior/current locked range for exact read-back".into());
    }
    out.point_plan = state.points.iter().filter(|pt| pt.domain == Domain::Gpu && (pt.freq_khz > 0 || pt.volt_uv > 0))
        .filter_map(|pt| deltas.get(&(pt.index as i64)).map(|d| serde_json::json!({
            "index": pt.index, "volt_uV": pt.volt_uv, "base_kHz": pt.base_freq_khz(),
            "requested_delta_kHz": d, "projected_kHz": pt.base_freq_khz() + *d,
        }))).collect();
    out.deltas = deltas;
    Ok(out)
}

/// Intentionally no automatic retries: repeating a failed OC write on an Xid
/// GPU or while GSP recovers can turn a transient error into a fatal one.
/// This wrapper is retained for existing autoload callers.
pub fn apply_with_retry(gpu_index: usize, name: &str, cfg: &Config, _max_retries: u32) -> bool {
    match crate::ops::apply_profile_verified(gpu_index, name, cfg, 1) {
        Ok(msg) => { info!("Autoload {msg}"); true },
        Err(e) => { warn!("Autoload failed on GPU {gpu_index} without retry: {e}"); false },
    }
}

/// Exit status of `run_autoload` when a GPU write failed. The systemd unit lists it in
/// RestartPreventExitStatus=: a failed write is never repeated by a restart.
pub const AUTOLOAD_WRITE_FAILED: i32 = 70;
const AUTOLOAD_FAILURE_FILE: &str = "/run/centurion/nvcurve-autoload-failed";

fn autoload_failure_recorded(path: &Path) -> bool {
    // Only a missing entry clears the quarantine. Its contents are diagnostic.
    !matches!(std::fs::symlink_metadata(path), Err(e) if e.kind() == std::io::ErrorKind::NotFound)
}

/// How one autoload apply ended.
#[derive(Debug, PartialEq)]
enum Autoload {
    Applied,
    /// Nothing reached the GPU (validation, driver not ready yet): trying again later is harmless.
    NotWritten(String),
    /// A write was sent and failed (rolled back or not): this boot must not send another.
    WriteFailed(String),
}

fn autoload_one(idx: usize, prof: &str, cfg: &Config) -> Autoload {
    match apply_profile(idx, prof, cfg) {
        Ok(out) if out.errors.is_empty() => Autoload::Applied,
        // apply_profile returns Ok with errors only from the write phase onwards.
        Ok(out) => Autoload::WriteFailed(out.errors.join("; ")),
        Err(e) => Autoload::NotWritten(e),
    }
}

/// Boot-time autoload (caller holds GPU write lock). Returns exit status.
pub fn run_autoload(cfg: &Config) -> i32 {
    if unsafe { libc::geteuid() } != 0 {
        eprintln!("nvcurve autoload: must run as root");
        return 1;
    }
    if cfg.auto_load_profiles.is_empty() {
        info!("No auto-load profiles configured.");
        return 0;
    }
    // The same check the systemd unit and the OpenRC script make, for every way in (CLI, helper):
    // a tripped boot guard, or a GPU write that already failed this boot, means no further write.
    if let Some(why) = centurion_helpers::bootguard::should_skip().or_else(||
        autoload_failure_recorded(Path::new(AUTOLOAD_FAILURE_FILE)).then(|| "a GPU write has already failed this boot".to_owned())) {
        warn!("Auto-load skipped — {why}");
        return 0;
    }
    let gpus = match gpu::discover_gpus() {
        Ok(g) => g,
        Err(e) => { error!("Failed to initialize NvAPI: {e}"); return 1; }
    };
    if gpus.len() != 1 || gpu::require_single_profile_target(0).is_err() {
        error!("Autoload skipped: mixed NVAPI/NVML profile target is unavailable or multi-GPU; no profile applied");
        return 1;
    }
    let key_to_idx: BTreeMap<String, usize> = gpus.iter().map(|g| (g.stable_key(), g.index)).collect();
    let mut plan: BTreeMap<usize, (&str, &str)> = BTreeMap::new();
    for (key, prof) in &cfg.auto_load_profiles {
        if prof.is_empty() { continue; }
        match key_to_idx.get(key) {
            Some(&idx) if key.starts_with("GPU-") => { plan.insert(idx, (key, prof)); }
            _ => warn!("Auto-load: no verified GPU UUID for key {key:?} — reselect the default profile"),
        }
    }
    if plan.is_empty() {
        error!("Auto-load: no configured profile matched the detected GPU");
        crate::hal::monitoring::shutdown_nvml();
        return 1;
    }
    let (mut failed, mut write_failed) = (0usize, Vec::new());
    for (&idx, &(key, prof)) in &plan {
        info!("Auto-loading profile {prof:?} on GPU {idx} ({key})");
        match autoload_one(idx, prof, cfg) {
            Autoload::Applied => {
                info!("Autoload: profile '{prof}' applied and verified on GPU {idx}");
                crate::ocjournal::record("boot default (autoload)");
            }
            Autoload::NotWritten(e) => { failed += 1; warn!("Autoload failed on GPU {idx} before any write, no retry here: {e}"); }
            Autoload::WriteFailed(e) => { failed += 1; error!("Autoload: GPU {idx} write failed: {e}"); write_failed.push(format!("GPU {idx}: {e}")); }
        }
    }
    crate::hal::monitoring::shutdown_nvml();
    if !write_failed.is_empty() {
        // Quarantine: nothing writes to a GPU that just failed a write again this boot (a restart of the
        // unit, `nvcurve autoload`, the helper) until the machine reboots.
        let reason = format!("a GPU write of the boot-time profile failed ({})", write_failed.join("; "));
        if let Err(e) = centurion_helpers::secure_dir("/run/centurion").and_then(|()|
            centurion_helpers::write_root_file(AUTOLOAD_FAILURE_FILE, b"a GPU write of the boot-time profile failed this boot")) { warn!("could not record the failed write in the boot guard: {e}"); }
        error!("Auto-load: {failed} profile(s) failed, no further autoload writes this boot: {reason}");
        return AUTOLOAD_WRITE_FAILED;
    }
    if failed > 0 { error!("Auto-load: {failed} profile(s) failed"); 1 } else { 0 }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::types::VfPoint;

    #[test]
    fn autoload_quarantine_survives_a_damaged_record() {
        let path = std::env::temp_dir().join(format!("nvcurve-quarantine-{}", std::process::id()));
        assert!(!autoload_failure_recorded(&path));
        std::os::unix::fs::symlink(path.with_extension("missing"), &path).unwrap();
        let quarantined = autoload_failure_recorded(&path);
        std::fs::remove_file(&path).unwrap();
        assert!(quarantined);
    }

    fn state() -> CurveState {
        CurveState { points: vec![
            VfPoint { index: 0, freq_khz: 1_000_000, base_khz: None,
                volt_uv: 700_000, delta_khz: 0, domain: Domain::Gpu },
            VfPoint { index: 1, freq_khz: 1_100_000, base_khz: None,
                volt_uv: 710_000, delta_khz: 0, domain: Domain::Gpu },
            VfPoint { index: 2, freq_khz: 2_000_000, base_khz: None,
                volt_uv: 0, delta_khz: 400_000, domain: Domain::Memory },
        ], timestamp: 0.0, gpu_name: String::new(), domain_source: "flags", base_note: String::new() }
    }
    #[test]
    fn preparation_clears_memory_and_stale_ct_in_one_table() {
        let mut p = ProfileData { name: "test".into(), ..Default::default() };
        p.curve_deltas.insert("0".into(), serde_json::json!(100_000));
        p.curve_deltas.insert("2".into(), serde_json::json!(400_000));
        let mask = [0b0001_0111u8; 32]; // 0,1,2,4 active
        let mut old = vec![0; CT_POINTS]; old[2] = 400_000; old[4] = -200_000;
        let mut warnings = Vec::new();
        let d = prepare_deltas(&p, &state(), &mask, &old, 500_000, &mut warnings).unwrap();
        assert_eq!(d[&0], 100_000);
        assert_eq!(d[&1], 0);
        assert_eq!(d[&2], 0);
        assert_eq!(d[&4], 0);
        assert_eq!(warnings.len(), 1);
    }
    #[test]
    fn a_failed_cap_keeps_the_curve_only_under_a_known_cap() {
        let lost = "NVML error 15: GPU is lost";
        let never = |_| -> Result<(), String> { panic!("no write expected") };
        assert!(running_cap_holds("NVML error 3: Not Supported", None, never));
        assert!(!running_cap_holds(lost, None, never));  // a cap set elsewhere is unknown: stock
        assert!(running_cap_holds(lost, Some(Some((0, 2_400))), |c| { assert_eq!(c, Some((0, 2_400))); Ok(()) }));
        assert!(running_cap_holds(lost, Some(None), |c| { assert_eq!(c, None); Ok(()) }));
        assert!(!running_cap_holds(lost, Some(Some((0, 2_400))), |_| Err(lost.into())));
    }
    #[test]
    fn a_base_hidden_by_the_cap_is_found() {
        let curve = |pts: &[(u32, i32)]| {
            let mut s = state();
            s.points = pts.iter().enumerate().map(|(index, &(freq_khz, delta_khz))| VfPoint { index, freq_khz, base_khz: None,
                volt_uv: 700_000 + index as u32 * 5_000, delta_khz, domain: Domain::Gpu }).collect();
            s
        };
        let capped = curve(&[(2_000_000, 0), (2_400_000, 0), (2_400_000, 0), (2_400_000, 0)]);
        assert_eq!(clamped_base_point(&capped, 0, 2_400), Some(1));
        assert_eq!(clamped_base_point(&capped, 2, 2_400), None);  // too few to tell from a real base
        assert_eq!(clamped_base_point(&capped, 0, 2_700), None);  // the plateau is not the cap
        // The flatten that is active under its own cap: the next apply must not be refused.
        let flat = curve(&[(2_400_000, 100_000), (2_400_000, 100_000), (2_400_000, 60_000), (2_400_000, -30_000), (2_400_000, -30_000), (2_400_000, -30_000)]);
        assert_eq!(clamped_base_point(&flat, 0, 2_400), None);
    }
    #[test]
    fn only_changed_points_are_written() {
        let mut old = vec![0; CT_POINTS]; old[0] = 100_000; old[2] = 400_000;
        let mut d = vfcurve::PointDeltas::new();
        d.extend([(0, 100_000), (1, 0), (2, 0), (3, -50_000)]);
        let c = changed_points(&d, &old);
        assert_eq!(c.into_iter().collect::<Vec<_>>(), vec![(2, 0), (3, -50_000)]);  // stale mem cleared, new point set
        old[3] = -50_000; old[2] = 0;
        assert!(changed_points(&d, &old).is_empty());  // same curve again: nothing to send
    }
    /// The report: +200 MHz on the core and +500 MHz on the VRAM. The driver answers the NVML write with a
    /// table that holds the memory offset and no core offset.
    #[test]
    fn core_offsets_dropped_by_the_memory_offset_are_written_again() {
        let table = std::cell::RefCell::new(vec![0, 0, 0, 500_000]);
        let core = vfcurve::PointDeltas::from([(0, 0), (1, 200_000), (2, 200_000)]);
        let read = || Ok(table.borrow().clone());
        let write = |d: &vfcurve::PointDeltas| {
            assert_eq!(d.keys().copied().collect::<Vec<_>>(), vec![1, 2]);  // never a memory point
            for (&i, &v) in d { table.borrow_mut()[i as usize] = v as i32; }
            Ok(())
        };
        assert_eq!(rewrite_dropped_core(&core, read, write), Ok(true));
        assert_eq!(*table.borrow(), vec![0, 200_000, 200_000, 500_000]);
        let never = |_: &vfcurve::PointDeltas| -> Result<(), String> { panic!("no write expected") };
        assert_eq!(rewrite_dropped_core(&core, read, never), Ok(false));  // a driver that keeps them
        table.borrow_mut()[1] = 90_000;
        assert!(rewrite_dropped_core(&core, read, never).is_err());       // not a drop: someone else wrote
        table.borrow_mut()[1] = 0;
        assert!(rewrite_dropped_core(&core, read, |_| Ok(())).is_err());  // the driver ignores the second write
    }
    #[test]
    fn memory_points_follow_the_nvml_offset() {
        let mem = memory_points(&state(), &vfcurve::PointDeltas::from([(0, 0), (1, 0), (2, 0)]));
        assert_eq!(mem.keys().copied().collect::<Vec<_>>(), vec![2]);
        let ok = |ct: i32, mhz: i32| verify_memory_points(&mem, &[0, 0, ct], mhz).is_empty();
        assert!(ok(500_000, 500) && ok(1_000_000, 500) && ok(0, 500) && ok(-500_000, -500));
        assert!(!ok(1_500_000, 500) && !ok(-500_000, 500) && !ok(500_000, 0));
        assert!(!verify_memory_points(&mem, &[0, 0], 500).is_empty());
        // A leftover delta is not taken for the active NVML offset and gets cleared.
        use limits::mirrors_memory_offset;
        assert!(mirrors_memory_offset(500_000, 500) && mirrors_memory_offset(500_000, 250));
        assert!(!mirrors_memory_offset(400_000, 500) && !mirrors_memory_offset(500_000, 0) && !mirrors_memory_offset(0, 0));
    }
    #[test]
    fn invalid_point_fails_before_any_writer() {
        let mut p = ProfileData { name: "test".into(), ..Default::default() };
        p.curve_deltas.insert("254".into(), serde_json::json!(1));
        let mask = [0xFFu8; 32];
        let old = vec![0; CT_POINTS];
        assert!(prepare_deltas(&p, &state(), &mask, &old, 500_000, &mut Vec::new()).is_err());
        p.curve_deltas.clear(); p.curve_deltas.insert("-1".into(), serde_json::json!(1));
        assert!(prepare_deltas(&p, &state(), &mask, &old, 500_000, &mut Vec::new()).is_err());
    }
}
