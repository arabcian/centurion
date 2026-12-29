//! Global limits via NVML: power limit, clock offsets, memory locked clocks.
//! Port of hal/limits.py.
//!
//! Memory offsets are expressed in MHz of the memory clock (what the user types and what NVML's own clock
//! read-out moves by) everywhere in this crate. NVML's memory *offset* counts transfer rate, twice that, so
//! values are doubled on write and halved (round-to-nearest) on read, here and only here: +1500 MHz is
//! +3000 in NVML's unit, not an offset applied twice.

use crate::atomicio::{ensure_dir, write_json};
use crate::nvml::{self, CLOCK_GRAPHICS, CLOCK_MEM};
use crate::proc;
use log::{debug, warn};
use serde::Serialize;
use std::path::Path;
use std::time::Duration;

#[derive(Debug, Clone, Default, Serialize)]
pub struct PowerLimit {
    pub power_limit_w: Option<u32>,
    pub default_power_limit_w: Option<u32>,
    pub min_power_limit_w: Option<u32>,
    pub max_power_limit_w: Option<u32>,
}

/// Like `get_power_limit`, but a failed NVML read is an error instead of empty fields (resets must
/// tell "could not read" apart from "already at default").
pub fn try_power_limit(gpu_index: u32) -> Result<PowerLimit, String> {
    let n = nvml::ready()?;
    let h = n.handle(gpu_index)?;
    let limit = n.power_limit_mw(h)?;
    let (lo, hi) = n.power_limit_constraints_mw(h)?;
    Ok(PowerLimit {
        power_limit_w: Some(limit / 1000),
        min_power_limit_w: Some(lo / 1000),
        max_power_limit_w: Some(hi / 1000),
        default_power_limit_w: n.default_power_limit_mw(h).ok().map(|v| v / 1000),
    })
}

pub fn get_power_limit(gpu_index: u32) -> PowerLimit {
    try_power_limit(gpu_index).unwrap_or_else(|e| { warn!("get_power_limit: {e}"); PowerLimit::default() })
}

/// Exact power baseline and restore, without integer watts truncation.
pub fn current_power_limit_mw(gpu_index:u32)->Result<u32,String> {
    let n=nvml::ready()?; n.power_limit_mw(n.handle(gpu_index)?)
}
pub fn restore_power_limit_mw(mw:u32,gpu_index:u32)->Result<(),String> {
    let n=nvml::ready()?; let h=n.handle(gpu_index)?;
    let (lo,hi)=n.power_limit_constraints_mw(h)?;
    if !(lo..=hi).contains(&mw) { return Err("Previous power limit is outside live constraints".into()); }
    n.set_power_limit_mw(h,mw)?;
    if n.power_limit_mw(h)?!=mw { return Err("Power limit restoration readback differs".into()); }
    Ok(())
}

const NVIDIA_SMI: &[&str] = &["/usr/bin/nvidia-smi", "/opt/bin/nvidia-smi", "/usr/sbin/nvidia-smi"];

fn checked_power_mw(limit_w: u32) -> Result<u32, String> {
    if !(1..=1000).contains(&limit_w) {
        return Err("power limit must be within the plausible 1..=1000 W range".into());
    }
    limit_w.checked_mul(1000).ok_or_else(|| "power limit overflows NVML milliwatts".into())
}

pub fn set_power_limit(limit_w: u32, gpu_index: u32) -> Result<(), String> {
    // Validate BEFORE an NVML write or fallback, never saturate an invalid request.
    let limit_mw = checked_power_mw(limit_w)?;
    let nvml_err = match nvml::ready().and_then(|n| {
        let h = n.handle(gpu_index)?;
        n.set_power_limit_mw(h, limit_mw)
    }) {
        Ok(()) => return Ok(()),
        Err(e) => e,
    };
    if !nvml::unsupported(&nvml_err) { return Err(nvml_err); }
    debug!("NVML set_power_limit unsupported: {nvml_err} — falling back to nvidia-smi");

    // Fallback with a hard timeout: a wedged driver is exactly when this fires.
    let Some(bin) = proc::find_trusted(NVIDIA_SMI) else {
        return Err(format!("NVML rejected the power limit ({nvml_err}) and no trusted nvidia-smi was found"));
    };
    let args = vec!["-i".into(), gpu_index.to_string(), "-pl".into(), limit_w.to_string()];
    match proc::run(bin, &args, Duration::from_secs(15)) {
        Ok(o) if o.code == Some(0) => Ok(()),
        Ok(o) => Err(if !o.stderr.is_empty() { o.stderr } else { o.stdout }),
        Err(proc::RunError::Timeout) => Err("nvidia-smi timed out after 15s while setting the power limit".into()),
        Err(proc::RunError::NotFound) => Err("NVML rejected the power limit and nvidia-smi is not installed".into()),
        Err(proc::RunError::Spawn(e)) => Err(format!("failed to run nvidia-smi: {e}")),
    }
}

#[derive(Debug, Clone, Default, Serialize)]
pub struct ClockOffsets {
    pub gpc_offset_mhz: Option<i32>,
    pub mem_offset_mhz: Option<i32>,
}

fn raw_mem_to_effective(raw: i32) -> i32 {
    // Python round(): half-to-even. Raw values we write are always even.
    let h = raw as f64 / 2.0;
    let r = h.round();
    (if (h - h.trunc()).abs() == 0.5 && r as i64 % 2 != 0 { r - h.signum() } else { r }) as i32
}

pub fn get_clock_offsets(gpu_index: u32) -> ClockOffsets {
    let mut out = ClockOffsets::default();
    let Ok(n) = nvml::ready() else { return out };
    let Ok(h) = n.handle(gpu_index) else { return out };

    if n.has("nvmlDeviceGetClockOffsets") {
        match n.get_clock_offset(h, CLOCK_GRAPHICS, 0) {
            Ok(v) => out.gpc_offset_mhz = Some(v.offset_mhz),
            Err(e) => debug!("nvmlDeviceGetClockOffsets(GRAPHICS): {e}"),
        }
        match n.get_clock_offset(h, CLOCK_MEM, 0) {
            Ok(v) => out.mem_offset_mhz = Some(raw_mem_to_effective(v.offset_mhz)),
            Err(e) => debug!("nvmlDeviceGetClockOffsets(MEM): {e}"),
        }
    }
    if out.gpc_offset_mhz.is_none() {
        out.gpc_offset_mhz = n.gpc_clk_vf_offset(h).map_err(|e| debug!("GetGpcClkVfOffset: {e}")).ok();
    }
    if out.mem_offset_mhz.is_none() {
        out.mem_offset_mhz = n.mem_clk_vf_offset(h).map_err(|e| debug!("GetMemClkVfOffset: {e}")).ok()
            .map(raw_mem_to_effective);
    }
    out
}

/// Sets only the domains given. mem_offset_mhz is effective MHz.
///
/// Core: the per-P-state API first (its struct is now the right size, so it
/// actually works), the deprecated per-domain call as fallback.
/// Memory: deliberately the *other* order — the deprecated call first, which
/// is what every earlier build used and what the ×2 effective→raw scaling was
/// calibrated against on real hardware. The new API only takes over where the
/// old one is missing (see `CENTURION_NVML_MEM_NEW_API` to try it explicitly).
pub fn set_clock_offsets(gpc_offset_mhz: Option<i32>, mem_offset_mhz: Option<i32>, gpu_index: u32)
    -> Result<(), String>
{
    if gpc_offset_mhz.is_none() && mem_offset_mhz.is_none() { return Ok(()); }
    // One request may update both domains: a bad memory value must not leave
    // the graphics offset changed before reporting overflow.
    let mem_raw = mem_offset_mhz.map(|v| v.checked_mul(2)
        .ok_or("mem_offset_mhz overflows NVML's raw domain")).transpose()?;
    let n = nvml::ready()?;
    let h = n.handle(gpu_index)?;
    let has_new = n.has("nvmlDeviceSetClockOffsets");
    let mut errs = Vec::new();

    if let Some(v) = gpc_offset_mhz {
        let new = if has_new { n.set_clock_offset(h, CLOCK_GRAPHICS, 0, v) } else { Err("n/a".into()) };
        if let Err(e) = new {
            if has_new && !nvml::unsupported(&e) { return Err(format!("GPC: {e}")); }
            if let Err(e2) = n.set_gpc_clk_vf_offset(h, v) { return Err(format!("GPC: {e2}")); }
        }
    }
    if let Some(raw) = mem_raw {
        let prefer_new = std::env::var_os("CENTURION_NVML_MEM_NEW_API").is_some();
        if let Err(e) = write_memory_offset(n, h, raw, prefer_new) { errs.push(format!("MEM: {e}")); }
    }
    if errs.is_empty() { Ok(()) } else { Err(errs.join("; ")) }
}

/// Memory offsets (NVML's unit) of the P-states other than P0; those that cannot hold one are left out.
fn other_memory_offsets<D: OffsetDevice>(n: &D, h: D::Handle) -> Result<Vec<(u32, i32)>, String> {
    if !n.has_pstate_offsets() { return Ok(Vec::new()); }
    let states = match n.supported_pstates(h) {
        Ok(states) => states,
        Err(e) if nvml::unsupported(&e) => return Ok(Vec::new()),
        Err(e) => return Err(format!("cannot inspect memory P-states: {e}")),
    };
    let mut out = Vec::new();
    for s in states.into_iter().filter(|&s| s != 0) {
        match n.offset(h, CLOCK_MEM, s) {
            Ok(raw) => out.push((s, raw)),
            Err(e) if nvml::unsupported(&e) => {}
            // Any other read failure is no evidence of a clean GPU state.
            Err(e) => return Err(format!("cannot verify P{s} memory offset: {e}")),
        }
    }
    Ok(out)
}

/// The deprecated NVML call sets one memory offset for the whole card: on some drivers every P-state then
/// reports P0's offset (or less, where a state allows less). That is P0's offset, not one of its own.
fn follows_p0(raw: i32, p0: i32) -> bool { (p0.min(0)..=p0.max(0)).contains(&raw) }

fn p0_memory_offset<D: OffsetDevice>(n: &D, h: D::Handle) -> Result<i32, String> {
    if n.has_pstate_offsets() { if let Ok(v) = n.offset(h, CLOCK_MEM, 0) { return Ok(v); } }
    n.legacy_offset(h, CLOCK_MEM)
}

/// One memory offset for the card, in NVML's unit. A P-state left with an offset of its own (the driver set P0
/// alone, and another P-state still has the old value) is cleared, so that no earlier offset survives.
fn write_memory_offset<D: OffsetDevice>(n: &D, h: D::Handle, raw: i32, prefer_new: bool) -> Result<(), String> {
    let write = || {
        let old = || n.set_legacy_offset(h, CLOCK_MEM, raw);
        let new = || n.set_offset(h, CLOCK_MEM, 0, raw);
        let first = if prefer_new { new() } else { old() };
        first.or_else(|e| {
            if !nvml::unsupported(&e) { return Err(e); }
            debug!("memory offset, first API unsupported: {e} — trying the other one");
            if prefer_new { old() } else { new() }.map_err(|e2| format!("{e}; {e2}"))
        })
    };
    write()?;
    let left: Vec<_> = other_memory_offsets(n, h)?.into_iter().filter(|o| o.1 != 0 && o.1 != raw).collect();
    if left.is_empty() { return Ok(()); }
    for (state, _) in left { n.set_offset(h, CLOCK_MEM, state, 0).map_err(|e| format!("P{state}: {e}"))?; }
    // Some drivers take an offset for one P-state as one for all.
    if p0_memory_offset(n, h)? != raw { write()?; }
    let left: Vec<_> = other_memory_offsets(n, h)?.into_iter().filter(|o| !follows_p0(o.1, raw)).collect();
    if left.is_empty() { Ok(()) } else { Err(format!("other P-states keep an offset of their own ({})", list_offsets(&left))) }
}

fn list_offsets(offsets: &[(u32, i32)]) -> String {
    offsets.iter().map(|&(s, raw)| format!("P{s}: {:+} MHz", raw_mem_to_effective(raw))).collect::<Vec<_>>().join(", ")
}

/// Memory offsets that some P-state has on its own: "P2: +500 MHz, …", empty when none.
/// Those that follow P0 are the offset set here (see `follows_p0`).
pub fn foreign_memory_offsets(gpu_index: u32) -> Result<String, String> {
    let n = nvml::ready()?;
    let h = n.handle(gpu_index)?;
    let others = other_memory_offsets(n, h)?;
    if others.iter().all(|o| o.1 == 0) { return Ok(String::new()); }
    let p0 = p0_memory_offset(n, h)?;
    Ok(list_offsets(&others.into_iter().filter(|o| !follows_p0(o.1, p0)).collect::<Vec<_>>()))
}

/// The memory offset still set in any P-state (P0's first): Some(0) only when every one of them reads 0.
pub fn active_memory_offset(gpu_index: u32) -> Option<i32> {
    let n = nvml::ready().ok()?;
    let h = n.handle(gpu_index).ok()?;
    let p0 = p0_memory_offset(n, h).ok()?;
    let raw = if p0 != 0 { p0 } else { other_memory_offsets(n, h).ok()?.into_iter().map(|o| o.1).find(|&raw| raw != 0).unwrap_or(0) };
    Some(raw_mem_to_effective(raw))
}

/// Is this ClockBoostTable delta of a memory point exactly the NVML offset (MHz) as the driver shows it, in
/// either unit? Anything else is a leftover of its own.
pub fn mirrors_memory_offset(ct_khz: i64, effective_mhz: i32) -> bool {
    let khz = i64::from(effective_mhz) * 1000;
    ct_khz != 0 && (ct_khz == khz || ct_khz == 2 * khz)
}

#[derive(Debug, Clone, Default, Serialize)]
pub struct OffsetRanges {
    /// Core offset range (MHz) the driver allows in P0.
    pub gpc: Option<(i32, i32)>,
    /// Memory offset range in effective MHz.
    pub mem: Option<(i32, i32)>,
}

/// Ranges straight from nvmlDeviceGetClockOffsets (P0). None where the
/// driver can't report them.
pub fn get_offset_ranges(gpu_index: u32) -> OffsetRanges {
    let mut out = OffsetRanges::default();
    let Ok(n) = nvml::ready() else { return out };
    let Ok(h) = n.handle(gpu_index) else { return out };
    if let Ok(i) = n.get_clock_offset(h, CLOCK_GRAPHICS, 0) { out.gpc = Some((i.min_mhz, i.max_mhz)); }
    if let Ok(i) = n.get_clock_offset(h, CLOCK_MEM, 0) {
        out.mem = Some((raw_mem_to_effective(i.min_mhz), raw_mem_to_effective(i.max_mhz)));
    }
    out
}

/// Zeroes the core and memory offset of *every* supported P-state (and the
/// deprecated per-domain offsets), not only P0: another tool — or an older
/// build — may have left offsets in P2/P3/P5 that keep applying after a
/// "reset". Returns what was changed.
pub fn reset_all_clock_offsets(gpu_index: u32) -> Result<Vec<String>, String> {
    let n = nvml::ready()?;
    reset_offsets(n, n.handle(gpu_index)?)
}

/// The NVML calls of a full offset reset (a fake one in the tests).
trait OffsetDevice {
    type Handle: Copy;
    fn has_pstate_offsets(&self) -> bool;
    fn supported_pstates(&self, h: Self::Handle) -> Result<Vec<u32>, String>;
    fn offset(&self, h: Self::Handle, kind: u32, pstate: u32) -> Result<i32, String>;
    fn set_offset(&self, h: Self::Handle, kind: u32, pstate: u32, mhz: i32) -> Result<(), String>;
    fn legacy_offset(&self, h: Self::Handle, kind: u32) -> Result<i32, String>;
    fn set_legacy_offset(&self, h: Self::Handle, kind: u32, mhz: i32) -> Result<(), String>;
}

impl OffsetDevice for nvml::Nvml {
    type Handle = nvml::Handle;
    fn has_pstate_offsets(&self) -> bool { self.has("nvmlDeviceGetClockOffsets") }
    fn supported_pstates(&self, h: nvml::Handle) -> Result<Vec<u32>, String> { self.supported_pstates(h) }
    fn offset(&self, h: nvml::Handle, kind: u32, pstate: u32) -> Result<i32, String> {
        self.get_clock_offset(h, kind, pstate).map(|i| i.offset_mhz)
    }
    fn set_offset(&self, h: nvml::Handle, kind: u32, pstate: u32, mhz: i32) -> Result<(), String> {
        self.set_clock_offset(h, kind, pstate, mhz)
    }
    fn legacy_offset(&self, h: nvml::Handle, kind: u32) -> Result<i32, String> {
        if kind == CLOCK_MEM { self.mem_clk_vf_offset(h) } else { self.gpc_clk_vf_offset(h) }
    }
    fn set_legacy_offset(&self, h: nvml::Handle, kind: u32, mhz: i32) -> Result<(), String> {
        if kind == CLOCK_MEM { self.set_mem_clk_vf_offset(h, mhz) } else { self.set_gpc_clk_vf_offset(h, mhz) }
    }
}

fn reset_offsets<D: OffsetDevice>(n: &D, h: D::Handle) -> Result<Vec<String>, String> {
    let mut done = Vec::new();
    let mut errors = Vec::new();
    let mut inspected = false;
    let unsupported = nvml::unsupported;
    if n.has_pstate_offsets() {
        // A failed P-state enumeration cannot be treated as "only P0": doing
        // so claimed a full reset while leaving P2/P3 offsets untouched.
        let states = match n.supported_pstates(h) {
            Ok(states) if !states.is_empty() => states,
            Ok(_) => { errors.push("no supported P-states returned".into()); Vec::new() },
            Err(e) => {
                errors.push(format!("cannot enumerate all memory/graphics P-states: {e}"));
                Vec::new() // still attempt every legacy reset below
            }
        };
        for p in states {
            for (kind, name) in [(CLOCK_GRAPHICS, "core"), (CLOCK_MEM, "memory")] {
                match n.offset(h, kind, p) {
                    Ok(old) if old != 0 => {
                        inspected = true;
                        match n.set_offset(h, kind, p, 0) {
                            Ok(()) => match n.offset(h, kind, p) {
                                Ok(0) =>
                                    done.push(format!("P{p} {name} offset {:+} → 0", old)),
                                Ok(after) => errors.push(format!("P{p} {name}: reset read-back is {:+}, expected 0", after)),
                                Err(e) => errors.push(format!("P{p} {name}: cannot verify reset: {e}")),
                            },
                            Err(e) => errors.push(format!("P{p} {name}: reset failed: {e}")),
                        }
                    }
                    Ok(_) => { inspected = true; },
                    Err(e) if unsupported(&e) => {},
                    Err(e) => errors.push(format!("P{p} {name}: cannot inspect offset: {e}")),
                }
            }
        }
    }
    // Legacy per-domain APIs are optional. If they can read an active offset,
    // however, a failed write or failed read-back must never be reported as OK.
    match n.legacy_offset(h, CLOCK_GRAPHICS) {
        Ok(old) => {
        inspected = true;
        if old != 0 {
            match n.set_legacy_offset(h, CLOCK_GRAPHICS, 0) {
                Ok(()) => match n.legacy_offset(h, CLOCK_GRAPHICS) {
                    Ok(0) => done.push("core offset (per-domain) → 0".into()),
                    Ok(got) => errors.push(format!("legacy core reset mismatch: read {got}, expected 0")),
                    Err(e) => errors.push(format!("legacy core reset unverifiable: {e}")),
                },
                Err(e) => errors.push(format!("legacy core reset failed: {e}")),
            }
        }
        },
        Err(e) if unsupported(&e) => {},
        Err(e) => errors.push(format!("legacy core offset unreadable: {e}")),
    }
    match n.legacy_offset(h, CLOCK_MEM) {
        Ok(old) => {
        inspected = true;
        if old != 0 {
            match n.set_legacy_offset(h, CLOCK_MEM, 0) {
                Ok(()) => match n.legacy_offset(h, CLOCK_MEM) {
                    Ok(0) => done.push("memory offset (per-domain) → 0".into()),
                    Ok(got) => errors.push(format!("legacy memory reset mismatch: read {got}, expected 0")),
                    Err(e) => errors.push(format!("legacy memory reset unverifiable: {e}")),
                },
                Err(e) => errors.push(format!("legacy memory reset failed: {e}")),
            }
        }
        },
        Err(e) if unsupported(&e) => {},
        Err(e) => errors.push(format!("legacy memory offset unreadable: {e}")),
    }
    if errors.is_empty() && !inspected { Err("NVML clock offsets Not Supported".into()) }
    else if errors.is_empty() { Ok(done) }
    else {
        Err(format!("incomplete NVML reset: {}; completed: {}",
            errors.join("; "), if done.is_empty() { "none".into() } else { done.join(", ") }))
    }
}

// ── clock event (throttle) reasons ──────────────────────────────────────────

const REASONS: &[(u64, &str, &str)] = &[
    (0x0001, "idle", "GPU idle"),
    (0x0002, "app_clocks", "application clock setting"),
    (0x0004, "sw_power_cap", "power limit"),
    (0x0008, "hw_slowdown", "hardware slowdown (power brake / thermal)"),
    (0x0010, "sync_boost", "sync boost"),
    (0x0020, "sw_thermal", "thermal limit (driver)"),
    (0x0040, "hw_thermal", "thermal limit (hardware)"),
    (0x0080, "hw_power_brake", "external power brake"),
    (0x0100, "display_clock", "display clock setting"),
];

#[derive(Debug, Clone, Default, Serialize)]
pub struct Throttle {
    pub mask: u64,
    /// Short keys ("sw_power_cap", …), idle excluded.
    pub reasons: Vec<&'static str>,
    pub descriptions: Vec<&'static str>,
}

pub fn decode_throttle(mask: u64) -> Throttle {
    let mut t = Throttle { mask, ..Default::default() };
    for &(bit, key, text) in REASONS {
        if mask & bit != 0 && bit != 0x0001 { t.reasons.push(key); t.descriptions.push(text); }
    }
    t
}

pub fn get_throttle(gpu_index: u32) -> Option<Throttle> {
    let n = nvml::ready().ok()?;
    n.clock_event_reasons(n.handle(gpu_index).ok()?).ok().map(decode_throttle)
}

// ── PowerMizer ──────────────────────────────────────────────────────────────

pub const POWER_MIZER_MODES: &[(u32, &str, &str)] = &[
    (0, "adaptive", "Adaptive — clocks drop when load drops"),
    (1, "max", "Prefer maximum performance — keeps clocks up (no down-clock stutter, more idle power)"),
    (2, "auto", "Auto — the driver decides (default)"),
    (3, "consistent", "Prefer consistent performance — steady clocks for benchmarking"),
];

pub fn power_mizer_mode_id(name: &str) -> Option<u32> {
    POWER_MIZER_MODES.iter().find(|m| m.1 == name).map(|m| m.0)
}

#[derive(Debug, Clone, Serialize)]
pub struct PowerMizer {
    pub current: &'static str,
    pub supported: Vec<&'static str>,
}

pub fn get_power_mizer(gpu_index: u32) -> Result<PowerMizer, String> {
    let n = nvml::ready()?;
    let m = n.power_mizer(n.handle(gpu_index)?)?;
    let name = |id: u32| POWER_MIZER_MODES.iter().find(|x| x.0 == id).map_or("unknown", |x| x.1);
    Ok(PowerMizer {
        current: name(m.current),
        supported: POWER_MIZER_MODES.iter().filter(|x| m.supported & (1 << x.0) != 0).map(|x| x.1).collect(),
    })
}

pub fn set_power_mizer(gpu_index: u32, name: &str) -> Result<(), String> {
    let id = power_mizer_mode_id(name).ok_or_else(|| format!("unknown PowerMizer mode {name:?}"))?;
    let n = nvml::ready()?;
    let h = n.handle(gpu_index)?;
    let m = n.power_mizer(h)?;
    if m.supported & (1 << id) == 0 { return Err(format!("PowerMizer mode {name} is not supported by this GPU")); }
    if m.current == id { return Ok(()); }
    n.set_power_mizer(h, id)?;
    let after = n.power_mizer(h)?;
    if after.current != id { return Err(format!("driver kept PowerMizer mode {} after the write", after.current)); }
    Ok(())
}

#[derive(Debug, Clone, Serialize)]
pub struct MemOffsetRange {
    pub min_mem_offset_mhz: i32,
    pub max_mem_offset_mhz: i32,
}

/// Known memory range, preferably the P0 API and otherwise the legacy API.
pub fn known_mem_offset_range(gpu_index:u32)->Option<(i32,i32)> {
    let n=nvml::ready().ok()?; let h=n.handle(gpu_index).ok()?;
    if let Ok(i)=n.get_clock_offset(h,CLOCK_MEM,0) {
        // Round inward: an odd raw limit cannot be reached exactly in effective MHz.
        return Some((i.min_mhz.div_euclid(2)+(i.min_mhz.rem_euclid(2)!=0) as i32,i.max_mhz.div_euclid(2)));
    }
    let (lo,hi)=n.mem_clk_min_max_vf_offset(h).ok()?;
    Some((lo.div_euclid(2)+(lo.rem_euclid(2)!=0) as i32,hi.div_euclid(2)))
}
pub fn get_mem_offset_range(gpu_index:u32)->MemOffsetRange {
    let (lo,hi)=known_mem_offset_range(gpu_index).unwrap_or((0,0));
    MemOffsetRange { min_mem_offset_mhz:lo,max_mem_offset_mhz:hi }
}

pub fn get_supported_mem_clocks(gpu_index: u32) -> Vec<u32> {
    let r = nvml::ready().and_then(|n| n.supported_memory_clocks(n.handle(gpu_index)?));
    match r {
        Ok(mut v) => { v.sort_unstable(); v.dedup(); v }
        Err(e) => { debug!("get_supported_mem_clocks: {e}"); Vec::new() }
    }
}

pub fn get_max_mem_clock(gpu_index: u32) -> Option<u32> {
    get_supported_mem_clocks(gpu_index).last().copied()
}

/// Memory clock NVML reports right now (a lock request is snapped silently).
pub fn get_current_mem_clock(gpu_index: u32) -> Option<u32> {
    let n = nvml::ready().ok()?;
    n.clock(n.handle(gpu_index).ok()?, CLOCK_MEM).ok()
}

pub fn set_mem_locked_clocks(min_mhz: u32, max_mhz: u32, gpu_index: u32) -> Result<(), String> {
    let n = nvml::ready()?;
    if let Err(e)=n.set_memory_locked_clocks(n.handle(gpu_index)?, min_mhz, max_mhz) { lock_failed("mem_lock",&e,gpu_index); return Err(e); }
    record_lock("mem_lock", gpu_index, Some((min_mhz, max_mhz)));
    Ok(())
}

pub fn reset_mem_locked_clocks(gpu_index: u32) -> Result<(), String> {
    let n = nvml::ready()?;
    if let Err(e)=n.reset_memory_locked_clocks(n.handle(gpu_index)?) { lock_failed("mem_lock",&e,gpu_index); return Err(e); }
    record_lock("mem_lock", gpu_index, None);
    Ok(())
}

pub fn set_gpu_locked_clocks(min_mhz: u32, max_mhz: u32, gpu_index: u32) -> Result<(), String> {
    let n = nvml::ready()?;
    if let Err(e)=n.set_gpu_locked_clocks(n.handle(gpu_index)?, min_mhz, max_mhz) { lock_failed("core_cap",&e,gpu_index); return Err(e); }
    record_lock("core_cap", gpu_index, Some((min_mhz, max_mhz)));
    Ok(())
}

pub fn reset_gpu_locked_clocks(gpu_index: u32) -> Result<(), String> {
    let n = nvml::ready()?;
    if let Err(e)=n.reset_gpu_locked_clocks(n.handle(gpu_index)?) { lock_failed("core_cap",&e,gpu_index); return Err(e); }
    record_lock("core_cap", gpu_index, None);
    Ok(())
}

const LOCK_DIR: &str = "/run/nvcurve-gui";

fn lock_identity(gpu_index:u32)->Option<serde_json::Value> {
    let n=nvml::ready().ok()?; let h=n.handle(gpu_index).ok()?;
    Some(serde_json::json!({"uuid":n.uuid(h).ok()?,"pci":n.pci_identity(h).ok()?,"driver":n.driver_version().ok()?,"vbios":n.vbios_version(h).ok()?}))
}
/// A driver without this lock changed nothing, so what is recorded still holds. After any other error it is unknown.
fn lock_failed(kind:&str,error:&str,gpu_index:u32) {
    if !nvml::unsupported(error) { invalidate_lock(kind,gpu_index); }
}

/// What an uncertain write leaves behind: `recorded_lock` reads it as unknown, and the file still tells
/// "unknown" from "never written this boot" (`lock_state`).
const UNKNOWN_LOCK: &str = r#"{"unknown":true}"#;

fn invalidate_lock(kind:&str,gpu_index:u32) {
    #[cfg(test)]
    if crate::sim::installed() { return crate::sim::card(|c| { c.records.remove(kind); c.unknown_records.insert(kind.to_owned()); }); }
    let file=Path::new(LOCK_DIR).join(format!("{kind}_{gpu_index}.json"));
    let marker:serde_json::Value=serde_json::from_str(UNKNOWN_LOCK).unwrap_or_default();
    if ensure_dir(Path::new(LOCK_DIR),0o755).and_then(|()|write_json(&file,&marker,0o644)).is_err() {
        let _=std::fs::remove_file(&file); // no record beats a wrong one
    }
}

/// NVML can't report an active core cap or VRAM lock. Leave the last one written here for the GUI and
/// `profile save`, so they neither release nor omit one set elsewhere. tmpfs: a reboot clears both.
fn record_lock(kind: &str, gpu_index: u32, range: Option<(u32, u32)>) {
    #[cfg(test)]
    if crate::sim::installed() { return crate::sim::card(|c| { c.unknown_records.remove(kind); c.records.insert(kind.to_owned(), range); }); }
    let file = Path::new(LOCK_DIR).join(format!("{kind}_{gpu_index}.json"));
    let Some(identity)=lock_identity(gpu_index) else { invalidate_lock(kind,gpu_index); return; };
    let v = serde_json::json!({"min_mhz": range.map(|r| r.0), "max_mhz": range.map(|r| r.1),"device":identity});
    if let Err(e) = ensure_dir(Path::new(LOCK_DIR), 0o755).and_then(|()| write_json(&file, &v, 0o644)) {
        warn!("{kind} record not written: {e}");
        invalidate_lock(kind, gpu_index);
    }
}

/// The lock last written through nvcurve this boot: Some(None) = released, None = never written.
pub fn recorded_lock(kind: &str, gpu_index: u32) -> Option<Option<(u32, u32)>> {
    #[cfg(test)]
    if crate::sim::installed() { return crate::sim::card(|c| c.records.get(kind).copied()); }
    let file = Path::new(LOCK_DIR).join(format!("{kind}_{gpu_index}.json"));
    let text=crate::atomicio::read_regular(&file,4096).ok()?;
    let v:serde_json::Value=serde_json::from_str(&text).ok()?;
    if v["device"]!=lock_identity(gpu_index)? { return None; }
    parse_lock(&text)
}

/// A lock ("core_cap" or "mem_lock") where "never written this boot" means none: Some(None) = no lock, None =
/// unknown. A lock does not survive a reboot and neither do the records, so without a record nvcurve has set none
/// this boot. Callers that must not release a lock set elsewhere need `recorded_lock`, which keeps "never written"
/// apart from "released".
pub fn lock_state(kind: &str, gpu_index: u32) -> Option<Option<(u32, u32)>> {
    #[cfg(test)]
    if crate::sim::installed() {
        return crate::sim::card(|c| if c.unknown_records.contains(kind) { None } else { Some(c.records.get(kind).copied().flatten()) });
    }
    let file = Path::new(LOCK_DIR).join(format!("{kind}_{gpu_index}.json"));
    if never_written(&file) { return Some(None); }
    recorded_lock(kind, gpu_index)
}

/// Only a missing file counts: one that cannot be read is unknown.
fn never_written(file: &Path) -> bool {
    std::fs::symlink_metadata(file).is_err_and(|e| e.kind() == std::io::ErrorKind::NotFound)
}

fn parse_lock(text: &str) -> Option<Option<(u32, u32)>> {
    let v: serde_json::Value = serde_json::from_str(text).ok()?;
    let mhz = |k: &str| v[k].as_u64().and_then(|n| u32::try_from(n).ok());
    if v.get("max_mhz")?.is_null() { return Some(None); }
    Some(Some((mhz("min_mhz").unwrap_or(0), mhz("max_mhz")?)))
}

#[cfg(test)]
mod tests {
    use super::raw_mem_to_effective as f;
    use super::{reset_offsets, OffsetDevice, CLOCK_GRAPHICS, CLOCK_MEM};
    use std::{cell::RefCell, collections::HashMap};

    const NONE: &str = "NVML error 3: Not Supported";
    const LEGACY: u32 = u32::MAX;
    type Row = ((u32, u32), Result<i32, &'static str>);
    type Offsets = HashMap<(u32, u32), Result<i32, String>>;
    /// Offsets by (P-state or LEGACY, clock); what is not listed is unsupported. A write to `deaf` changes nothing.
    #[derive(Default)]
    struct Gpu {
        states: Option<Result<Vec<u32>, String>>,
        offsets: RefCell<Offsets>,
        deaf: Option<(u32, u32)>,
        writes: RefCell<Vec<(u32, u32)>>,
    }
    impl OffsetDevice for Gpu {
        type Handle = ();
        fn has_pstate_offsets(&self) -> bool { self.states.is_some() }
        fn supported_pstates(&self, _: ()) -> Result<Vec<u32>, String> { self.states.clone().unwrap() }
        fn offset(&self, _: (), kind: u32, p: u32) -> Result<i32, String> {
            self.offsets.borrow().get(&(p, kind)).cloned().unwrap_or(Err(NONE.into()))
        }
        fn set_offset(&self, _: (), kind: u32, p: u32, mhz: i32) -> Result<(), String> {
            self.writes.borrow_mut().push((p, kind));
            if self.deaf != Some((p, kind)) { self.offsets.borrow_mut().insert((p, kind), Ok(mhz)); }
            Ok(())
        }
        fn legacy_offset(&self, h: (), kind: u32) -> Result<i32, String> { self.offset(h, kind, LEGACY) }
        fn set_legacy_offset(&self, h: (), kind: u32, mhz: i32) -> Result<(), String> { self.set_offset(h, kind, LEGACY, mhz) }
    }
    fn gpu<const N: usize>(states: &[u32], offsets: [Row; N]) -> Gpu {
        let offsets = offsets.into_iter().map(|(k, v)| (k, v.map_err(str::to_owned))).collect();
        Gpu { states: Some(Ok(states.to_vec())), offsets: RefCell::new(offsets), ..Gpu::default() }
    }

    #[test]
    fn a_full_offset_reset_covers_every_pstate_and_reports_partial_failures() {
        // Mixed success: P0 and P2 had offsets, P2 core is unsupported, the legacy calls do not exist.
        let g = gpu(&[0, 2], [((0, CLOCK_GRAPHICS), Ok(150)), ((0, CLOCK_MEM), Ok(0)), ((2, CLOCK_MEM), Ok(800))]);
        assert_eq!(reset_offsets(&g, ()).unwrap().len(), 2);
        assert_eq!(*g.writes.borrow(), [(0, CLOCK_GRAPHICS), (2, CLOCK_MEM)]);
        // All zero: success without a write.
        let g = gpu(&[0], [((0, CLOCK_GRAPHICS), Ok(0)), ((0, CLOCK_MEM), Ok(0)), ((LEGACY, CLOCK_GRAPHICS), Ok(0))]);
        assert_eq!(reset_offsets(&g, ()), Ok(vec![]));
        assert!(g.writes.borrow().is_empty());
        // P2 core unsupported and P0 memory still at 400 MHz after its reset: a failure, never "unsupported".
        let g = Gpu { deaf: Some((0, CLOCK_MEM)), ..gpu(&[0, 2], [((0, CLOCK_GRAPHICS), Ok(0)), ((0, CLOCK_MEM), Ok(400)), ((2, CLOCK_MEM), Ok(0))]) };
        assert!(reset_offsets(&g, ()).unwrap_err().contains("P0 memory: reset read-back is +400"));
        // Nothing readable because nothing is supported: its own result.
        assert_eq!(reset_offsets(&gpu(&[0], []), ()), Err("NVML clock offsets Not Supported".into()));
        assert_eq!(reset_offsets(&Gpu::default(), ()), Err("NVML clock offsets Not Supported".into()));
        // A legacy read error is not "unsupported"; the P-states are still reset.
        let g = gpu(&[0], [((0, CLOCK_GRAPHICS), Ok(90)), ((LEGACY, CLOCK_MEM), Err("NVML error 999: Unknown Error"))]);
        let e = reset_offsets(&g, ()).unwrap_err();
        assert!(e.contains("legacy memory offset unreadable") && e.contains("P0 core offset +90"), "{e}");
        // The P-state list cannot be read: incomplete, but the legacy offsets are still cleared.
        let g = Gpu { states: Some(Err("NVML error 999: Unknown Error".into())), ..gpu(&[], [((LEGACY, CLOCK_GRAPHICS), Ok(60))]) };
        assert!(reset_offsets(&g, ()).unwrap_err().contains("cannot enumerate"));
        assert_eq!(*g.writes.borrow(), [(LEGACY, CLOCK_GRAPHICS)]);
    }

    use super::{decode_throttle, checked_power_mw, parse_lock};
    #[test]
    fn lock_records() {
        assert_eq!(parse_lock(r#"{"min_mhz":0,"max_mhz":2490}"#), Some(Some((0, 2490))));
        assert_eq!(parse_lock(r#"{"min_mhz":null,"max_mhz":null}"#), Some(None));
        for bad in ["", "{}", "[]", r#"{"max_mhz":"x"}"#, super::UNKNOWN_LOCK] { assert_eq!(parse_lock(bad), None, "{bad}"); }
    }
    #[test]
    fn only_a_missing_lock_record_means_never_written() {
        let dir = std::env::temp_dir().join(format!("nvcurve-lock-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let file = dir.join("mem_lock_0.json");
        assert!(super::never_written(&file) && super::never_written(&dir.join("absent/mem_lock_0.json")));
        std::fs::write(&file, super::UNKNOWN_LOCK).unwrap();
        assert!(!super::never_written(&file) && !super::never_written(&file.join("not-a-directory")));
        std::fs::remove_dir_all(&dir).unwrap();
    }
    #[test]
    fn throttle_decoding() {
        let t = decode_throttle(0x0001 | 0x0004 | 0x0040);
        assert_eq!(t.reasons, vec!["sw_power_cap", "hw_thermal"]);
        assert!(decode_throttle(0x0001).reasons.is_empty());
    }

    #[test]
    fn invalid_power_limits_do_not_saturate() {
        assert!(checked_power_mw(0).is_err());
        assert_eq!(checked_power_mw(100).unwrap(), 100_000);
        assert!(checked_power_mw(1001).is_err());
        assert!(checked_power_mw(u32::MAX).is_err());
    }
    #[test]
    fn memory_raw_overflow_is_detectable_before_any_gpu_write() {
        assert!(i32::MAX.checked_mul(2).is_none());
        assert_eq!(500i32.checked_mul(2), Some(1000));
    }
    #[test]
    fn python_round_semantics() {
        assert_eq!(f(2000), 1000);
        assert_eq!(f(-1000), -500);
        assert_eq!(f(3), 2);   // round(1.5) == 2
        assert_eq!(f(5), 2);   // round(2.5) == 2
        assert_eq!(f(-3), -2); // round(-1.5) == -2
        assert_eq!(f(7), 4);   // round(3.5) == 4
    }
}
