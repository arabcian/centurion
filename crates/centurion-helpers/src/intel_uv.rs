//! Intel undervolt core: OC mailbox voltage offsets / IccMax, TCC offset,
//! package power limits (MSR + MCHBAR mirror).
//!
//! Every mechanism here was cross-checked against three implementations:
//!   * intel-undervolt (kitsunyan, C)      undervolt.c / config.c
//!   * undervolt       (georgewhewell, Py) undervolt.py
//!   * throttled       (erpalma, Py)       throttled.py / mmio.py
//!
//! Where they disagree, the choice made here is documented at that spot.
//!
//! OC mailbox (MSR 0x150), all three agree:
//!   write offset : 0x8000_0011_0000_0000 | plane<<40 | ((ticks & 0x7FF) << 21)
//!   read request : 0x8000_0010_0000_0000 | plane<<40, then read MSR 0x150
//!   ticks        : round(mV * 1.024), signed 11 bit (1/1024 V units)
//!   planes       : 0 core, 1 iGPU, 2 cache; for 3 and 4 the sources disagree. These three call
//!                  them system agent and analog I/O; nwinfo (ioctl/ocmb.h: 3 reserved, 4 SYSTEM_AGENT,
//!                  5 L2_ATOM, 6 MEMORY_CONTROLLER) and UnderVolter (3 GT unslice, 4 SA, 5 E-core) do
//!                  not. A 255HX answers "not supported" on 3 and has MemSS on 6, which fits the second
//!                  list: the labels follow it, the profile keys keep their old names.
//!   verify       : read back, compare the low 32 bits (intel-undervolt,
//!                  throttled); undervolt.py compares decoded mV — same test.
//! IccMax (throttled only): read 0x8000_0016.., write 0x8000_0017.. | plane<<40
//!   | field, field = floor(A*4), 10 bit. nwinfo and UnderVolter address this command by the VR
//!   address of the rail (command 0x04), not by voltage plane; see `icc_ceiling_a`.
//! MSR 0x150 is package scoped: intel-undervolt uses /dev/cpu/0/msr only,
//! the Python tools broadcast to every CPU (each CPU is a separate mailbox
//! transaction carrying the same command). One transaction on CPU 0 is used.

use serde_json::{json, Map, Value};
use std::fs::{File, OpenOptions};
use std::io;
use std::os::unix::fs::{FileExt, OpenOptionsExt};
use std::path::Path;

pub const MSR_PLATFORM_INFO: u64 = 0xCE;
/// Core scope: bits 3:0 package C-state limit, bit 15 lock (SDM).
pub const MSR_PKG_CST_CONFIG_CONTROL: u64 = 0xE2;
pub const MSR_OC_MAILBOX: u64 = 0x150;
/// MSR_FLEX_RATIO: bit 20 = "OC Lock" (BIOS "Overclocking Lock"; what ThrottleStop's FIVR window reports).
/// Once set it stays until reset and the OC mailbox (0x150) refuses voltage writes.
pub const MSR_FLEX_RATIO: u64 = 0x194;
pub const MSR_TEMPERATURE_TARGET: u64 = 0x1A2;
/// One max turbo ratio per byte (per active-core group); P-cores only on hybrid CPUs.
pub const MSR_TURBO_RATIO_LIMIT: u64 = 0x1AD;
/// Bit 38 = turbo disabled. The firmware's switch: the kernel (intel_pstate) only reads it, and so do we.
pub const MSR_MISC_ENABLE: u64 = 0x1A0;
pub const MSR_RAPL_POWER_UNIT: u64 = 0x606;
pub const MSR_PKG_POWER_LIMIT: u64 = 0x610;
pub const IA32_PERF_STATUS: u64 = 0x198;
pub const IA32_TSC: u64 = 0x10;
pub const IA32_MPERF: u64 = 0xE7;
pub const IA32_APERF: u64 = 0xE8;
pub const IA32_THERM_STATUS: u64 = 0x19C;
pub const IA32_PACKAGE_THERM_STATUS: u64 = 0x1B1;
pub const MSR_POWER_CTL: u64 = 0x1FC;
pub const MSR_PKG_ENERGY_STATUS: u64 = 0x611;
pub const MSR_DRAM_ENERGY_STATUS: u64 = 0x619;
pub const MSR_PP0_ENERGY_STATUS: u64 = 0x639;
pub const MSR_PP1_ENERGY_STATUS: u64 = 0x641;
pub const MSR_CONFIG_TDP_CONTROL: u64 = 0x64B;
/// Frequency-limit reasons (SDM, client parts since Skylake): bits 15:0 are
/// "limited now", bits 31:16 the matching sticky log (write 0 to clear).
pub const MSR_CORE_PERF_LIMIT_REASONS: u64 = 0x64F;
/// Haswell/Broadwell keep the core register at 0x690 (Linux msr-index.h
/// MSR_CORE_PERF_LIMIT_REASONS, turbostat hsw/bdw); 0x64F is the Skylake+ one.
pub const MSR_CORE_PERF_LIMIT_REASONS_HSW: u64 = 0x690;

/// Core frequency-limit-reasons address for this model; None where it is not known,
/// so the monitor neither reads nor clears an unverified register.
pub fn core_perf_limit_reasons(model: u32) -> Option<u64> {
    match model {
        60 | 69 | 70 | 61 | 71 => Some(MSR_CORE_PERF_LIMIT_REASONS_HSW),
        _ if uv_map_verified() => Some(MSR_CORE_PERF_LIMIT_REASONS),
        _ => None,
    }
}
pub const MSR_GRAPHICS_PERF_LIMIT_REASONS: u64 = 0x6B0;
pub const MSR_RING_PERF_LIMIT_REASONS: u64 = 0x6B1;
/// undervolt.py --force allows any positive offset; capped here (overvolting
/// beyond this has no stability use and only adds heat/wear). The flag comes
/// from the request, and level 1 runs this helper without a password, so the
/// cap itself has to be harmless.
pub const UV_MAX_POSITIVE_MV: f64 = 50.0;
/// PL1/PL2 ceiling. Above any mobile client part's real limit (HX max turbo ≈ 160 W); 1000 W let a silent
/// request lift the package limit to "unlimited", and 500 W was still far beyond any laptop's supply.
pub const PL_MAX_W: f64 = 250.0;

pub const TICKS_PER_MV: f64 = 1.024;
/// Deepest offset any profile may set, on every path (pkexec, boot file, daemon, scenes).
pub const UV_MIN_MV: f64 = -200.0;
/// Core Ultra parts: Intel's own limit for these is much shallower; nothing below this is written there.
pub const UV_MIN_MV_CORE_ULTRA: f64 = -50.0;

/// The floor for a CPU, from its name in /proc/cpuinfo: Core Ultra -> UV_MIN_MV_CORE_ULTRA, else UV_MIN_MV.
pub fn uv_floor_for(cpu_name: &str) -> f64 {
    if cpu_name.contains("Core(TM) Ultra") || cpu_name.contains("Core Ultra") { UV_MIN_MV_CORE_ULTRA } else { UV_MIN_MV }
}

/// The floor for this CPU (see uv_floor_for). Unknown CPU: the general floor.
pub fn uv_floor_mv() -> f64 { cpu_id_ref().map_or(UV_MIN_MV, |c| uv_floor_for(&c.name)) }
/// IccMax field width. throttled uses 10 bits (0x3FF, max 255.75 A), which
/// truncates current HX parts: a Core Ultra 7 255HX reports 0x41C = 263 A and
/// throttled/10-bit decoding shows 7 A. The field is 11 bits (max 511.75 A).
pub const ICC_MAX_FIELD: u64 = 0x7FF;

pub const MCHBAR_PKG_LIMIT_OFFSET: u64 = 0x59A0;
const HOST_BRIDGE: &str = "/sys/bus/pci/devices/0000:00:00.0";

/// (key, plane index, label). undervolt.py leaves "digitalio" (5) out as "not working?".
pub const PLANES: &[(&str, u64, &str)] = &[
    ("core", 0, "CPU Core"),
    ("gpu", 1, "Integrated GPU"),
    ("cache", 2, "CPU Cache"),
    ("uncore", 3, "iGPU Unslice"),
    ("analogio", 4, "System Agent"),
    // Arrow Lake only (see ARL_PLANES). Mapped on a Core Ultra 7 255HX: a
    // BIOS MemSS offset of +20 mV read back as +19.5 mV on domain 6 (same
    // encoding as the classic planes); a BIOS NGU offset of -5 mV read back
    // as -4.9 mV on domain 7. System Agent (3) answers "not supported" there.
    ("memss", 6, "Memory Subsystem (MemSS)"),
    ("ngu", 7, "NGU fabric"),
];

/// Domains that exist only on Arrow Lake; elsewhere they are never touched.
pub const ARL_PLANES: &[&str] = &["memss", "ngu"];

/// Arrow Lake-S/HX (model 198) only: the MemSS/NGU domains and the 0x607/0x608 VR mailbox were
/// verified there (285K, 255HX). Arrow Lake-H (197) and -U (181) are a different die (Meteor
/// Lake-style SoC tile); on them 0x607 is not this mailbox. Family 6 only: a family 18/19 part
/// with the same model number is something else.
pub fn is_arrow_lake() -> bool { cpu_id_ref().is_some_and(|c| c.family == 6 && c.model == 198) }

/// Generations whose OC-mailbox domain map (0 core, 1 iGPU, 2 cache; 3 and 4: see the module comment) is the
/// one intel-undervolt / undervolt.py / throttled write (Haswell .. Raptor Lake), plus Arrow Lake-S/HX
/// mapped on real hardware. Elsewhere (Sandy/Ivy Bridge, Meteor/Lunar Lake, Arrow Lake-H/U,
/// Panther Lake, Atom, Xeon, unknown) the same index may name a different rail: read-only there.
pub fn uv_map_verified() -> bool {
    cpu_id_ref().is_some_and(|c| c.family == 6 && matches!(c.model,
        60 | 69 | 70 | 61 | 71 | 78 | 94 | 142 | 158 | 102 | 126 | 140 | 141 | 165 | 166 | 167
        | 151 | 154 | 183 | 186 | 191 | 198))
}

fn uv_map_refusal() -> String {
    let c = cpu_id_ref();
    format!("voltage-domain map not verified for {} (family {} model {}) — nothing written",
        c.map_or("?", |c| codename(c.model)), c.map_or(0, |c| c.family), c.map_or(0, |c| c.model))
}

/// Haswell and Broadwell client parts: TCC activation offset is bits 27:24 (4 bit), not 29:24.
pub fn tcc_offset_4bit(model: u32) -> bool { matches!(model, 60 | 69 | 70 | 61 | 71) }

/// Width of the TCC offset field of this CPU as a mask (at bit 24).
fn tcc_mask() -> u64 { if cpu_id_ref().is_some_and(|c| c.family == 6 && tcc_offset_4bit(c.model)) { 0xF } else { 0x3F } }

/// MSR_TEMPERATURE_TARGET with the offset field replaced, None when it already holds `off`. Bit 31
/// locks the register until reset (Linux intel_tcc_cooling: "TCC Offset locked").
pub fn tcc_with_offset(cur: u64, off: u64, mask: u64) -> Result<Option<u64>, String> {
    if off > mask { return Err(format!("offset {off} °C: this CPU generation takes at most {mask} °C — nothing written")); }
    if (cur >> 24) & mask == off { return Ok(None); }
    if (cur >> 31) & 1 == 1 { return Err("MSR_TEMPERATURE_TARGET is locked by firmware (bit 31) — nothing written".into()); }
    Ok(Some((cur & !(mask << 24)) | (off << 24)))
}

/// Planes this CPU has: Arrow Lake-only ones dropped on other CPUs.
pub fn cpu_planes() -> impl Iterator<Item = &'static (&'static str, u64, &'static str)> {
    let arl = is_arrow_lake();
    PLANES.iter().filter(move |p| arl || !ARL_PLANES.contains(&p.0))
}
/// Lowest IccMax a profile may set: a boot profile with a few hundred mA leaves the CPU at its lowest
/// clock from every boot on.
pub const ICC_MIN_A: f64 = 5.0;
/// IccMax exists for core/gpu/cache only (throttled CURRENT_PLANES).
pub const ICC_PLANES: &[&str] = &["core", "gpu", "cache"];

pub fn plane_index(key: &str) -> Option<u64> {
    PLANES.iter().find(|p| p.0 == key).map(|p| p.1)
}

// ── pure encoding (unit-tested against the originals' vectors) ─────────────

pub fn mv_to_ticks(mv: f64) -> Result<i64, String> { mv_to_ticks_ex(mv, false) }

/// `allow_positive` = undervolt.py's --force (throttled never allows it).
pub fn mv_to_ticks_ex(mv: f64, allow_positive: bool) -> Result<i64, String> {
    let hi = if allow_positive { UV_MAX_POSITIVE_MV } else { 0.0 };
    if !mv.is_finite() || !(UV_MIN_MV..=hi).contains(&mv) {
        return Err(if allow_positive { format!("offset must be between {UV_MIN_MV} and +{hi} mV, got {mv}") }
                   else { format!("offset must be between {UV_MIN_MV} and 0 mV, got {mv} (positive needs allow_positive)") });
    }
    // f64::round = half away from zero == intel-undervolt's (|v|*1.024 + 0.5)
    // truncation. (undervolt.py's banker's round differs only on exact .5 ties.)
    Ok((mv * TICKS_PER_MV).round() as i64)
}

pub fn encode_offset(ticks: i64) -> u64 { ((ticks as u64) & 0x7FF) << 21 }

pub fn uv_write_cmd(plane: u64, ticks: i64) -> u64 {
    0x8000_0011_0000_0000 | (plane << 40) | encode_offset(ticks)
}
pub fn uv_read_cmd(plane: u64) -> u64 { 0x8000_0010_0000_0000 | (plane << 40) }

/// Bits 20:0 of the 0x10/0x11 data word: max ratio (7:0), target voltage (19:8), mode (20).
/// Writing them as 0 (what the reference tools do) silently sets ratio 0 / adaptive mode on the
/// domain — harmless on the core plane, but on Arrow Lake's NGU/MemSS domains the ratio byte is
/// the live fabric ratio. The write keeps the values the read just returned.
pub const UV_KEEP_BITS: u64 = 0x1F_FFFF;
pub fn uv_write_cmd_keep(plane: u64, ticks: i64, cur: u64) -> u64 { uv_write_cmd(plane, ticks) | (cur & UV_KEEP_BITS) }

/// Response status byte (bits 39:32): 0 = success.
pub fn mb_status(resp: u64) -> u64 { (resp >> 32) & 0xFF }

/// Completion codes as nwinfo's ioctl/ocmb.h names them.
pub fn mb_status_name(st: u64) -> &'static str {
    match st {
        0 => "success", 1 => "overclocking locked", 2 => "invalid domain", 3 => "max ratio exceeded", 4 => "max voltage exceeded",
        5 => "not supported", 6 => "write failed", 7 => "read failed", _ => "unknown",
    }
}

/// The mailbox says the domain is not there (as opposed to locked or a failed read).
pub fn mb_absent(st: u64) -> bool { matches!(st, 2 | 5) }

/// Offset in mV from a mailbox response. Only the low 32 bits carry data
/// (throttled masks them; undervolt.py only strips the plane bits, which is
/// wrong if the response status byte is non-zero).
pub fn decode_mv(resp: u64) -> f64 { offset_ticks(resp) as f64 / TICKS_PER_MV }

/// Signed 11-bit offset field (ticks) of a mailbox response.
pub fn offset_ticks(resp: u64) -> i64 {
    let x = (((resp & 0xFFFF_FFFF) >> 21) & 0x7FF) as i64;
    if x >= 0x400 { x - 0x800 } else { x }
}

pub fn amps_to_icc_field(a: f64) -> Result<u64, String> {
    let max = ICC_MAX_FIELD as f64 / 4.0;
    if !(a.is_finite() && a > 0.0 && a <= max) {
        return Err(format!("IccMax must be in (0, {max}] A, got {a}"));
    }
    let f = (a * 4.0).floor() as u64; // floor: never above the requested ceiling (throttled)
    if !(1..=ICC_MAX_FIELD).contains(&f) { return Err(format!("IccMax {a} A quantises outside the 11-bit field")); }
    Ok(f)
}
/// IccMax ceiling by CPU class, from the model suffix in the CPU name: HX 300 A, Core Ultra H
/// 140 A, other H 160 A. None = class not recognised (U/P/desktop/unknown).
pub fn icc_class_cap_a(cpu_name: &str) -> Option<f64> {
    let ultra = cpu_name.contains("Ultra");
    for tok in cpu_name.split_whitespace() {
        let tok = tok.trim_matches(|c: char| !c.is_ascii_alphanumeric());
        let model = tok.rsplit('-').next().unwrap_or(tok);  // "i7-13700H" → "13700H"
        let digits = model.bytes().take_while(u8::is_ascii_digit).count();
        let suffix = &model[digits..];
        if digits == 0 || suffix.is_empty() || !suffix.bytes().all(|b| b.is_ascii_alphabetic()) { continue; }
        match suffix.to_ascii_uppercase().as_str() {
            "HX" => return Some(300.0),
            "H" if ultra => return Some(140.0),
            "H" => return Some(160.0),
            _ => {}  // "13th", "14900K", …: keep looking
        }
    }
    None
}

/// Highest IccMax a write may set: the class ceiling, or `known_a` (the higher of the CPU's current
/// and its recorded stock value) when that is higher; `known_a` alone when the class is unknown.
/// The class figures describe the IA core rail. The IccMax command may take the VR address rather
/// than the plane index (2 = System Agent then, not cache), so a rail whose stock value is not the
/// core's (`core_rail` false) is never raised above `known_a`.
pub fn icc_ceiling_a(cpu_name: &str, known_a: f64, core_rail: bool) -> f64 {
    icc_class_cap_a(cpu_name).filter(|_| core_rail).map_or(known_a, |c| c.max(known_a))
}

pub fn icc_read_cmd(plane: u64) -> u64 { 0x8000_0016_0000_0000 | (plane << 40) }
/// Bit 31 of the IccMax data word: "unlimited" (nwinfo OCMB_ICCMAX, UnderVolter).
pub const ICC_UNLIMITED: u64 = 1 << 31;
pub fn icc_write_cmd(plane: u64, field: u64) -> u64 { 0x8000_0017_0000_0000 | (plane << 40) | (field & ICC_MAX_FIELD) }

/// RAPL time window field (7 bit: Y = bits 0-4, Z = bits 5-6):
/// t = 2^Y * (1 + Z/4) * time_unit.
pub fn tw_to_seconds(field: u64, time_unit_s: f64) -> f64 {
    let y = (field & 0x1F) as i32;
    let z = ((field >> 5) & 0x3) as f64;
    2f64.powi(y) * (1.0 + z / 4.0) * time_unit_s
}

/// Nearest encodable window, as intel-undervolt / undervolt.py do (throttled
/// rounds up instead). Saturates at Y=31,Z=3: undervolt.py returns 0xFE there,
/// which in its Z<<5|Y layout spills into bit 7 → bit 56 of the MSR (bug);
/// intel-undervolt's 0xFE is in its own (Z<<6|Y<<1) layout and is correct.
pub fn seconds_to_tw(seconds: f64, time_unit_s: f64) -> Result<u64, String> {
    if !seconds.is_finite() || seconds <= 0.0 { return Err(format!("time window must be > 0 s, got {seconds}")); }
    let val = seconds / time_unit_s;
    let (mut best, mut best_err) = (0u64, f64::MAX);
    for z in 0..4u64 {
        let m = 1.0 + z as f64 / 4.0;
        let vm = val / m;
        let mut e: i32 = if vm < 1.0 { 0 } else { vm.log2().floor() as i32 };
        if vm >= 1.0 && vm - 2f64.powi(e) >= 2f64.powi(e + 1) - vm { e += 1; }
        let e = e.clamp(0, 31);
        let err = (2f64.powi(e) * m - val).abs();
        if err < best_err { best_err = err; best = (z << 5) | e as u64; }
    }
    Ok(best)
}

#[derive(Debug, Clone, Copy, PartialEq)]
pub struct Units { pub power_w: f64, pub time_s: f64 }

/// MSR 0x606: power unit = 1/2^bits[3:0] W, time unit = 1/2^bits[19:16] s.
pub fn decode_units(raw: u64) -> Units {
    Units { power_w: 1.0 / 2f64.powi((raw & 0xF) as i32), time_s: 1.0 / 2f64.powi(((raw >> 16) & 0xF) as i32) }
}

#[derive(Debug, Clone, Copy, PartialEq)]
pub struct Term { pub watts: f64, pub seconds: f64, pub enabled: bool, pub clamp: bool }

/// MSR_PKG_POWER_LIMIT: PL1 0-14, en 15, clamp 16, TW1 17-23,
/// PL2 32-46, en 47, clamp 48, TW2 49-55, lock 63.
pub fn decode_pl(raw: u64, u: Units) -> (Term, Term, bool) {
    let t = |sh: u32| Term {
        watts: ((raw >> sh) & 0x7FFF) as f64 * u.power_w,
        seconds: tw_to_seconds((raw >> (sh + 17)) & 0x7F, u.time_s),
        enabled: (raw >> (sh + 15)) & 1 == 1,
        clamp: (raw >> (sh + 16)) & 1 == 1,
    };
    (t(0), t(32), raw >> 63 == 1)
}

/// Read-modify-write of one term. Only that term's power, enable and window
/// fields are replaced; clamp bits and every other bit keep their current
/// value (undervolt.py keeps them via backup_rest, intel-undervolt via its
/// masks). Enable is set, as all three do when a limit is written.
pub fn encode_pl_term(raw: u64, second: bool, watts: f64, seconds: Option<f64>, u: Units) -> Result<u64, String> {
    let sh = if second { 32 } else { 0 };
    let name = if second { "PL2" } else { "PL1" };
    if !watts.is_finite() || watts <= 0.0 { return Err(format!("{name} must be > 0 W")); }
    let p = (watts / u.power_w).round() as u64;
    // intel-undervolt clamps to 0x7fff/unit but then writes the *watt* value
    // unscaled; undervolt.py/throttled reject. Rejecting is the correct one.
    if !(1..=0x7FFF).contains(&p) { return Err(format!("{name} {watts} W does not fit the 15-bit field")); }
    let mut v = raw & !(0x7FFFu64 << sh) & !(1u64 << (sh + 15));
    v |= (p << sh) | (1u64 << (sh + 15));
    if let Some(s) = seconds {
        let tw = seconds_to_tw(s, u.time_s)?;
        v = (v & !(0x7Fu64 << (sh + 17))) | (tw << (sh + 17));
    }
    Ok(v)
}

// ── Arrow Lake fabric probe (read-only) ─────────────────────────────────────
//
// Arrow Lake moved the fabric clocks to a second mailbox (CapFrameX /
// LibreHardwareMonitor, verified on Core Ultra 9 285K): write
// `cmd | 0x8000_0000` to MSR 0x607, wait for bit 31 to clear, read the word
// from MSR 0x608.
//   0x1237 → D2D ratio  (& 0x7FFF, ×100 MHz)
//   0x0022 → NGU ratio  ((>> 8) & 0xFF, ×100 MHz)
// Only these two *read* commands are ever sent. The classic mailbox read
// (0x10) is also issued for domains 0..15, so every domain's ratio byte and
// voltage-offset field can be compared with XTU/BIOS values to map D2D, NGU,
// MemSS and friends before anything is written. (Domain 7 = NGU per CapFrameX.)

pub const MSR_VR_MAILBOX_IF: u64 = 0x607;
pub const MSR_VR_MAILBOX_DATA: u64 = 0x608;
const VR_RUN: u64 = 0x8000_0000;
const VR_READ_COMMANDS: &[(u64, &str)] = &[(0x1237, "d2d"), (0x0022, "ngu")];

fn vr_read(m: &Msr, cmd: u64) -> io::Result<u64> {
    if !VR_READ_COMMANDS.iter().any(|c| c.0 == cmd) {
        return Err(io::Error::new(io::ErrorKind::InvalidInput, "not a known VR mailbox read command"));
    }
    // 0x607 is another register on other generations (not this mailbox): the guard lives here, not only in the caller.
    if !is_arrow_lake() {
        return Err(io::Error::new(io::ErrorKind::Unsupported, "VR mailbox 0x607/0x608 exists only on Arrow Lake"));
    }
    let _g = m.txn()?;
    // Never overwrite a command another agent (BIOS/SMM, other tool) still has in flight.
    m.wait_idle(MSR_VR_MAILBOX_IF, VR_RUN)?;
    m.write(MSR_VR_MAILBOX_IF, cmd | VR_RUN)?;
    m.wait_done(MSR_VR_MAILBOX_IF, VR_RUN)?;
    m.read(MSR_VR_MAILBOX_DATA)
}

pub fn probe_fabric() -> Value {
    let m = match Msr::open(true) {
        Ok(m) => m,
        Err(e) => return json!({"ok": false, "error": format!("/dev/cpu/0/msr: {e}")}),
    };
    let mut vr = serde_json::Map::new();
    // MSR 0x607/0x608 are this mailbox only on Arrow Lake: never written on any other CPU.
    let arl = is_arrow_lake();
    for &(cmd, name) in VR_READ_COMMANDS {
        if !arl { vr.insert(name.into(), json!({"error": "Arrow Lake only"})); continue; }
        vr.insert(name.into(), match vr_read(&m, cmd) {
            Ok(raw) => {
                let ratio = if name == "d2d" { raw & 0x7FFF } else { (raw >> 8) & 0xFF };
                json!({"raw": format!("{raw:#x}"), "ratio": ratio, "mhz": ratio * 100})
            }
            Err(e) => json!({"error": e.to_string()}),
        });
    }
    // Classic mailbox, read command per domain: status byte (bits 32..39,
    // 0 = success), ratio (low byte), voltage offset (bits 21..31, 1/1.024 mV).
    let domains: Vec<Value> = (0u64..16).map(|d| match m.mailbox(uv_read_cmd(d)) {
        Ok(r) => {
            let status = (r >> 32) & 0xFF;
            let ticks = ((r >> 21) & 0x7FF) as i64;
            let ticks = if ticks & 0x400 != 0 { ticks - 0x800 } else { ticks };
            json!({"domain": d, "raw": format!("{r:#018x}"), "status": status,
                   "ratio": r & 0xFF, "offset_mv": (ticks as f64 / 1.024 * 10.0).round() / 10.0})
        }
        Err(e) => json!({"domain": d, "error": e.to_string()}),
    }).collect();
    // Which address the IccMax command (0x16/0x17) takes: the VR topology word and what 0x16 answers per address.
    let icc = if !uv_map_verified() { json!({"error": uv_map_refusal()}) } else {
        let topology = match m.mailbox(VR_TOPOLOGY_CMD) {
            Ok(r) if mb_status(r) == 0 => vr_topology(r),
            Ok(r) => json!({"raw": format!("{r:#018x}"), "status": mb_status(r), "status_name": mb_status_name(mb_status(r))}),
            Err(e) => json!({"error": e.to_string()}),
        };
        let by_address: Vec<Value> = (0u64..8).map(|a| match m.mailbox(icc_read_cmd(a)) {
            Ok(r) if mb_status(r) == 0 => json!({"address": a, "raw": format!("{r:#018x}"), "status": 0,
                "amps": (r & ICC_MAX_FIELD) as f64 / 4.0, "unlimited": r & ICC_UNLIMITED != 0}),
            Ok(r) => json!({"address": a, "raw": format!("{r:#018x}"), "status": mb_status(r), "status_name": mb_status_name(mb_status(r))}),
            Err(e) => json!({"address": a, "error": e.to_string()}),
        }).collect();
        json!({"vr_topology": topology, "by_address": by_address})
    };
    json!({"ok": true, "vr_mailbox": vr, "oc_mailbox_domains": domains, "iccmax": icc})
}

/// OC mailbox "get VR topology" (nwinfo ioctl/ocmb.h, UnderVolter). A read command.
const VR_TOPOLOGY_CMD: u64 = 0x8000_0004_0000_0000;

/// VR address of each rail under the two published bit layouts of the 0x04 answer. Neither has been checked on
/// hardware here, so both are shown and nothing is derived from them.
pub fn vr_topology(resp: u64) -> Value {
    let a = |sh: u32| (resp >> sh) & 0xF;
    json!({"raw": format!("{resp:#018x}"), "status": 0,
        "layout_nwinfo_or_arrow_lake": {"core": a(8), "gpu": a(13)},
        "layout_skylake_to_rocket_lake": {"system_agent": a(0), "core": a(5), "cache": a(10), "gpu_unslice": a(15), "gpu": a(20)}})
}

// ── MSR access ─────────────────────────────────────────────────────────────

pub struct Msr { f: File }

impl Msr {
    /// /dev/cpu/0/msr, loading the msr module first if needed.
    pub fn open(write: bool) -> io::Result<Msr> { Msr::open_cpu(0, write) }

    /// /dev/cpu/N/msr: for the core-scoped registers (C-state limit) and per-CPU monitoring.
    pub fn open_cpu(cpu: usize, write: bool) -> io::Result<Msr> {
        // Single entry point of every MSR user (mailbox, monitor, daemon, CLI): the 0x150
        // mailbox and the other addresses are Intel-only, never touch them on AMD.
        if !crate::cpuinfo_head().lines().any(|l| l.starts_with("vendor_id") && l.contains("GenuineIntel")) {
            return Err(io::Error::new(io::ErrorKind::Unsupported, "not an Intel CPU: MSR access refused"));
        }
        // Every address used here (0x150, 0x194, 0x1A2, 0x1FC, 0x606.., 0x64B, 0x64F ...) is a
        // family-6 model-specific register; newer families may reuse them for something else.
        match cpu_id_ref() {
            Some(c) if c.family == 6 => {}
            Some(c) => return Err(io::Error::new(io::ErrorKind::Unsupported,
                format!("Intel family {} is not family 6: these MSR addresses are not defined for it, access refused", c.family))),
            None => return Err(io::Error::new(io::ErrorKind::Unsupported, "/proc/cpuinfo unreadable: CPU family unknown, MSR access refused")),
        }
        let dev = format!("/dev/cpu/{cpu}/msr");
        if !Path::new(&dev).exists() { let _ = modprobe_msr(); }
        let f = OpenOptions::new().read(true).write(write)
            .custom_flags(libc::O_CLOEXEC).open(&dev)?;
        Ok(Msr { f })
    }
    pub fn read(&self, addr: u64) -> io::Result<u64> {
        let mut b = [0u8; 8];
        if self.f.read_at(&mut b, addr)? != 8 { return Err(io::Error::new(io::ErrorKind::UnexpectedEof, "short MSR read")); }
        Ok(u64::from_ne_bytes(b))
    }
    pub fn write(&self, addr: u64, v: u64) -> io::Result<()> {
        if self.f.write_at(&v.to_ne_bytes(), addr)? != 8 { return Err(io::Error::new(io::ErrorKind::WriteZero, "short MSR write")); }
        Ok(())
    }
    /// Polls `reg` until `busy` is clear (bounded, ~1 ms of spinning then short sleeps).
    fn wait_idle(&self, reg: u64, busy: u64) -> io::Result<u64> {
        for i in 0..1000 {
            let v = self.read(reg)?;
            if v & busy == 0 { return Ok(v); }
            if i < 100 { std::hint::spin_loop(); } else { std::thread::sleep(std::time::Duration::from_micros(10)); }
        }
        Err(io::Error::new(io::ErrorKind::TimedOut, format!("mailbox stays busy (bit {}) — command not sent", busy.trailing_zeros())))
    }
    /// `wait_idle` for a command that is already sent: a timeout now must not read as "nothing written".
    fn wait_done(&self, reg: u64, busy: u64) -> io::Result<u64> {
        self.wait_idle(reg, busy).map_err(|e| if e.kind() == io::ErrorKind::TimedOut {
            io::Error::new(io::ErrorKind::TimedOut, format!("mailbox did not complete the command (bit {} stays set) — result unknown", busy.trailing_zeros()))
        } else { e })
    }
    /// One OC-mailbox transaction with the run/busy protocol (bit 63) the kernel's
    /// intel_turbo_max_3 driver uses: wait idle → write → wait for completion → response.
    /// Writing over a busy mailbox, or reading before completion, could pair the wrong
    /// response with a command — or replace another agent's in-flight command.
    fn oc_cmd(&self, cmd: u64) -> io::Result<u64> {
        self.wait_idle(MSR_OC_MAILBOX, 1 << 63)?;
        self.write(MSR_OC_MAILBOX, cmd)?;
        self.wait_done(MSR_OC_MAILBOX, 1 << 63)
    }
    /// One OC-mailbox round trip, atomic against every other user of this
    /// lock (GUI helper, daemon, CLI).
    pub fn mailbox(&self, cmd: u64) -> io::Result<u64> {
        let _g = self.txn()?;
        self.oc_cmd(cmd)
    }
    /// read → write → read-back under one lock hold. The read comes first: a domain
    /// whose read answers with a non-zero status does not exist (or is refused) on this
    /// CPU, and then *nothing* is written to it. `build` gets the read response, so the
    /// write can keep the bits it does not own, and can veto the write (None) on what it read.
    pub fn mailbox_rmw(&self, read: u64, build: impl FnOnce(u64) -> Option<u64>) -> io::Result<Rmw> {
        let _g = self.txn()?;
        let cur = self.oc_cmd(read)?;
        if mb_status(cur) != 0 { return Ok(Rmw::Absent(mb_status(cur))); }
        let Some(cmd) = build(cur) else { return Ok(Rmw::Vetoed(cur)); };
        let r = self.oc_cmd(cmd)?;
        // A rejected write: report its status instead of a read-back that would look unchanged.
        let back = if mb_status(r) != 0 { r } else { self.oc_cmd(read)? };
        Ok(Rmw::Done { cmd, back })
    }
    /// flock() on the msr device descriptor: separate opens (separate
    /// processes) conflict, so this serialises mailbox transactions system-wide
    /// among cooperating tools without any extra lock file.
    fn txn(&self) -> io::Result<crate::FdLock<'_>> { crate::FdLock::exclusive(&self.f) }
}

/// Result of `Msr::mailbox_rmw`.
pub enum Rmw {
    /// The read was refused with this status: nothing was written.
    Absent(u64),
    /// `build` refused after seeing this read response: nothing was written.
    Vetoed(u64),
    Done { cmd: u64, back: u64 },
}

/// Whether the firmware has switched turbo off. None: the register cannot be read (no root, no msr module, not Intel).
pub fn turbo_off_in_firmware() -> Option<bool> {
    Msr::open(false).ok()?.read(MSR_MISC_ENABLE).ok().map(turbo_disable_bit)
}

/// The temperature the CPU itself limits at now (TjMax less the TCC offset), °C. None: cannot be read.
pub fn tcc_target() -> Option<i64> {
    let v = Msr::open(false).ok()?.read(MSR_TEMPERATURE_TARGET).ok()?;
    let tjmax = (v >> 16) & 0xFF;
    (tjmax > 0).then(|| tjmax.saturating_sub((v >> 24) & tcc_mask()) as i64)
}

fn turbo_disable_bit(misc_enable: u64) -> bool { misc_enable >> 38 & 1 == 1 }

/// Turbo as the hardware has it, in one word: "on", "off" (no_turbo is set) or "firmware" (switched off below Linux,
/// where no_turbo cannot change it). None: this kernel has no such switch.
fn turbo_state(no_turbo: Option<&str>, firmware_off: Option<bool>) -> Option<&'static str> {
    if firmware_off == Some(true) { return Some("firmware"); }
    Some(if no_turbo? == "1" { "off" } else { "on" })
}

fn modprobe_msr() -> bool { crate::modprobe("msr") }

pub fn lockdown() -> Option<String> {
    let s = std::fs::read_to_string("/sys/kernel/security/lockdown").ok()?;
    s.split_whitespace().find(|w| w.starts_with('[')).map(|w| w.trim_matches(|c| c == '[' || c == ']').to_owned())
}

/// The kernel refuses MSR writes (lockdown / Secure Boot, msr.allow_writes=off); its own drivers still write.
fn msr_blocked(e: &io::Error) -> bool { matches!(e.raw_os_error(), Some(libc::EPERM | libc::EACCES)) }

fn err_str(e: &io::Error) -> String {
    match e.raw_os_error() {
        Some(libc::EPERM) | Some(libc::EACCES) =>
            format!("{e} — MSR writes blocked (kernel lockdown / Secure Boot, or msr.allow_writes=off)"),
        Some(libc::EIO) => format!("{e} — the CPU rejected this MSR (not implemented on this model)"),
        _ => e.to_string(),
    }
}

// ── CPU identity ───────────────────────────────────────────────────────────

#[derive(Clone)]
pub struct CpuId { pub vendor: String, pub family: u32, pub model: u32, pub stepping: u32, pub name: String }

/// Parsed once per process (apply, monitor samples and the daemon's
/// re-apply loop all ask; the answer cannot change while we run).
pub fn cpu_id() -> Option<CpuId> { cpu_id_ref().cloned() }

/// Same answer without cloning its Strings (hot paths: one monitor sample per tick).
pub fn cpu_id_ref() -> Option<&'static CpuId> {
    static ID: std::sync::OnceLock<Option<CpuId>> = std::sync::OnceLock::new();
    ID.get_or_init(parse_cpu_id).as_ref()
}

fn parse_cpu_id() -> Option<CpuId> {
    let text = crate::cpuinfo_head();
    if text.is_empty() { return None; }
    let mut c = CpuId { vendor: String::new(), family: 0, model: 0, stepping: 0, name: String::new() };
    for line in text.lines() {
        if line.trim().is_empty() { break; } // first processor block only
        let Some((k, v)) = line.split_once(':') else { continue };
        let v = v.trim();
        match k.trim() {
            "vendor_id" => c.vendor = v.into(),
            "cpu family" => c.family = v.parse().unwrap_or(0),
            "model" => c.model = v.parse().unwrap_or(0),
            "stepping" => c.stepping = v.parse().unwrap_or(0),
            "model name" => c.name = v.into(),
            _ => {}
        }
    }
    Some(c)
}

/// Codename by (family 6) model, from throttled's supported_cpus table.
/// Informational only: unlike throttled, an unknown model is not refused —
/// the readback check is what decides whether a write took effect.
pub fn codename(model: u32) -> &'static str {
    match model {
        42 => "Sandy Bridge", 58 => "Ivy Bridge", 60 | 69 | 70 => "Haswell", 61 | 71 => "Broadwell",
        78 | 94 => "Skylake", 142 | 158 => "Kaby/Coffee/Whiskey Lake", 102 => "Cannon Lake",
        126 => "Ice Lake", 140 | 141 => "Tiger Lake", 165 | 166 => "Comet Lake", 167 => "Rocket Lake",
        151 | 154 => "Alder Lake", 183 | 186 | 191 => "Raptor Lake", 170 | 172 => "Meteor Lake",
        189 => "Lunar Lake", 181 => "Arrow Lake-U", 197 => "Arrow Lake-H", 198 => "Arrow Lake", 204 => "Panther Lake",
        _ => "unknown",
    }
}

// ── MCHBAR package power-limit mirror (throttled method) ───────────────────

const M39_15: u64 = ((1u64 << 39) - 1) & !((1u64 << 15) - 1);
const M39_17: u64 = ((1u64 << 39) - 1) & !((1u64 << 17) - 1);
const M42_17: u64 = ((1u64 << 42) - 1) & !((1u64 << 17) - 1);

/// Host bridge device id → MCHBAR address mask, verbatim from throttled.
fn mchbar_mask(dev: u32) -> Option<u64> {
    Some(match dev {
        0x5914 | 0x3EC4 | 0x9B54 | 0x9B61
        | 0x3E34 | 0x3E35 | 0x3ED0 | 0x3ECC | 0x3E10 | 0x3E20 | 0x3EC2 | 0x3E0F | 0x3E1F | 0x3E30 | 0x3E18
        | 0x3EC6 | 0x3E31 | 0x3E33 | 0x3ECA | 0x3E32 | 0x9B71 | 0x9B51 | 0x9B60 | 0x9B55 | 0x9B33 | 0x9B43
        | 0x9B53 | 0x9B63 | 0x9B73 | 0x9B64 | 0x9B44 | 0x8A00 | 0x8A02 | 0x8A10 | 0x8A12 => M39_15,
        0x9A14 | 0x9A02 | 0x9A04 | 0x9A12 | 0x9A26 | 0x9A36 => M39_17,
        0x4601 | 0x4602 | 0x4621 | 0x4641 | 0x4660 | 0x4668 | 0x4648 | 0xA703 | 0x4640 | 0x4630
        | 0xA700 | 0xA740 | 0xA704 | 0xA702 | 0xA706 | 0xA707 | 0xA708 | 0xA716 | 0xA718
        | 0x7D21 | 0x7D22 | 0x7D23 | 0x7D24 | 0x7D01 | 0x7D02 | 0x7D14 | 0x7D06 | 0x7D20 | 0x7D30 => M42_17,
        _ => return None,
    })
}

/// Validated MCHBAR base: Intel host bridge with a known device id, enable
/// bit set, no bit outside the per-generation mask. intel-undervolt instead
/// hardcodes 0xFED159A0 (MCHBAR 0xFED10000), which is wrong on newer
/// platforms — not replicated. Config space is read from sysfs (root sees
/// all 256 bytes) instead of spawning setpci.
pub fn mchbar_base() -> Result<u64, String> {
    let rd = |f: &str| std::fs::read_to_string(format!("{HOST_BRIDGE}/{f}")).ok()
        .and_then(|s| u32::from_str_radix(s.trim().trim_start_matches("0x"), 16).ok());
    let (Some(ven), Some(dev)) = (rd("vendor"), rd("device")) else { return Err("PCI host bridge not readable".into()) };
    if ven != 0x8086 { return Err(format!("host bridge vendor {ven:#06x} is not Intel")); }
    let Some(mask) = mchbar_mask(dev) else { return Err(format!("unknown host bridge {dev:#06x} (not in the known host bridge table)")) };
    let f = File::open(format!("{HOST_BRIDGE}/config")).map_err(|e| format!("PCI config: {e}"))?;
    let mut b = [0u8; 8];
    if f.read_at(&mut b, 0x48).map_err(|e| format!("PCI config: {e}"))? != 8 { return Err("PCI config too short".into()); }
    let bar = u64::from_le_bytes(b);
    if bar & 1 == 0 || bar & !(mask | 1) != 0 { return Err(format!("MCHBAR {bar:#x} disabled or malformed")); }
    let base = bar & mask;
    if base == 0 { return Err("MCHBAR base is 0".into()); }
    Ok(base)
}

pub struct Mmio { ptr: *mut u8, len: usize, off: usize }

/// Some(true) if [phys, phys+len) overlaps a "System RAM" range in /proc/iomem, Some(false) if
/// not, None if that cannot be told (unreadable, or addresses hidden as 0 for non-root).
fn overlaps_system_ram(phys: u64, len: u64) -> Option<bool> {
    let s = std::fs::read_to_string("/proc/iomem").ok()?;
    let end = phys.checked_add(len - 1)?;
    let mut real = false;
    for l in s.lines() {
        let Some((range, name)) = l.trim_start().split_once(" : ") else { continue };
        let Some((a, b)) = range.split_once('-') else { continue };
        let (Ok(a), Ok(b)) = (u64::from_str_radix(a, 16), u64::from_str_radix(b, 16)) else { continue };
        if b != 0 { real = true; }
        if name.starts_with("System RAM") && phys <= b && end >= a { return Some(true); }
    }
    real.then_some(false)
}

impl Mmio {
    /// `write` = false maps read-only (status reads). Refuses an address that is not 8-byte
    /// aligned, crosses a page, or lies in System RAM — a wrong MCHBAR decode must never
    /// turn into a write to kernel memory (STRICT_DEVMEM is a kernel option, not a given).
    pub fn open(phys: u64, write: bool) -> io::Result<Mmio> {
        let bad = |m: String| io::Error::new(io::ErrorKind::InvalidInput, m);
        let page = unsafe { libc::sysconf(libc::_SC_PAGESIZE) } as u64;
        if phys & 7 != 0 { return Err(bad(format!("{phys:#x} is not 8-byte aligned"))); }
        let aligned = phys & !(page - 1);
        let off = (phys - aligned) as usize;
        if off + 8 > page as usize { return Err(bad(format!("{phys:#x} crosses a page boundary"))); }
        match overlaps_system_ram(phys, 8) {
            Some(false) => {}
            Some(true) => return Err(bad(format!("{phys:#x} is System RAM, not MCHBAR — refused"))),
            None => return Err(bad("/proc/iomem unreadable: cannot verify the MCHBAR address — refused".into())),
        }
        let len = off + 8;
        let f = OpenOptions::new().read(true).write(write)
            .custom_flags(libc::O_SYNC | libc::O_CLOEXEC).open("/dev/mem")?;
        use std::os::fd::AsRawFd;
        let prot = if write { libc::PROT_READ | libc::PROT_WRITE } else { libc::PROT_READ };
        let p = unsafe { libc::mmap(std::ptr::null_mut(), len, prot,
                                    libc::MAP_SHARED, f.as_raw_fd(), aligned as libc::off_t) };
        if p == libc::MAP_FAILED { return Err(io::Error::last_os_error()); }
        Ok(Mmio { ptr: p as *mut u8, len, off })
    }
    pub fn read64(&self) -> u64 { unsafe { std::ptr::read_volatile(self.ptr.add(self.off) as *const u64) } }
    pub fn write64(&self, v: u64) { unsafe { std::ptr::write_volatile(self.ptr.add(self.off) as *mut u64, v) } }
}
impl Drop for Mmio {
    fn drop(&mut self) { unsafe { libc::munmap(self.ptr as *mut libc::c_void, self.len); } }
}

// ── profile ────────────────────────────────────────────────────────────────

#[derive(Debug, Default, Clone)]
pub struct PlReq { pub watts: f64, pub seconds: Option<f64>, pub clamp: Option<bool> }

/// intel_pstate limits (the kernel turns them into the HWP min/max ratio — ThrottleStop's
/// "Speed Shift Min/Max") and one EPP for every policy. None = file not written.
#[derive(Debug, Default, Clone, PartialEq)]
pub struct HwpLimits { pub min_pct: Option<u64>, pub max_pct: Option<u64>, pub epp: Option<String> }

/// None anywhere = leave that register untouched.
#[derive(Debug, Default, Clone)]
pub struct Profile {
    pub voltage: Vec<(&'static str, u64, f64)>,
    pub iccmax: Vec<(&'static str, u64, f64)>,
    pub tjoffset: Option<u64>,
    pub pl1: Option<PlReq>,
    pub pl2: Option<PlReq>,
    pub mchbar: bool,
    /// undervolt.py --lock-power-limit: set bit 63 after writing (until reset).
    pub lock_power: bool,
    pub allow_positive: bool,
    /// throttled Disable_BDPROCHOT: Some(true) clears MSR_POWER_CTL bit 0,
    /// Some(false) sets it back.
    pub disable_bdprochot: Option<bool>,
    /// throttled cTDP: 0 nominal, 1 down, 2 up (MSR_CONFIG_TDP_CONTROL).
    pub ctdp: Option<u64>,
    /// intel-undervolt hwphint rules (used by the daemon only).
    pub hwphint: Vec<HwpRule>,
    /// Max turbo ratio (×100 MHz): every turbo ratio byte capped to it, never above stock.
    pub turbo_ratio_max: Option<u64>,
    /// Per active-core-group turbo ratios (MSR 0x1AD bytes 0..n): each ≤ stock, table non-increasing.
    pub turbo_ratios: Vec<u64>,
    /// PL4 (powercap peak_power, W): never above this boot's stock value.
    pub pl4: Option<f64>,
    /// PP0 / core long-term limit (powercap intel-rapl:0:0, W): a cap, enabled when written.
    pub pp0: Option<f64>,
    /// Clear the PL1/PL2 enable bits of the MCHBAR copy (ThrottleStop "MMIO Lock" without the zeroing).
    pub mchbar_disable: bool,
    /// MSR_POWER_CTL bit 1.
    pub c1e: Option<bool>,
    /// MSR_PKG_CST_CONFIG_CONTROL bits 3:0, on every CPU: lower only, never when locked.
    pub pkg_cstate_limit: Option<u64>,
    pub hwp: Option<HwpLimits>,
    /// intel_uncore_frequency (min_khz, max_khz), kept inside each domain's initial range.
    pub uncore: Option<(Option<u64>, Option<u64>)>,
    /// Groups of FIRMWARE_GROUPS to put back to the recorded firmware values before the other fields are written.
    /// Never parsed from a request: only `stock_profile` fills it.
    pub restore: Vec<&'static str>,
    /// IccMax planes whose amps go back together with the "unlimited" bit. Like `restore`, only from `stock_profile`.
    pub icc_unlimited: Vec<&'static str>,
}

/// Settings recorded as a group before their first write, because a Profile field cannot express going back to
/// them: per-policy, per-domain or per-CPU values, a disabled limit, a raw register.
pub const FIRMWARE_GROUPS: &[&str] = &["pp0", "hwp", "epp", "uncore", "cstate", "mchbar"];

impl Profile {
    /// Whether applying this profile (or running its hwphint rules) changes something of the group.
    pub fn writes_group(&self, g: &str) -> bool {
        let limits = self.pl1.is_some() || self.pl2.is_some();
        match g {
            "pp0" => self.pp0.is_some(),
            "hwp" => self.hwp.as_ref().is_some_and(|h| h.min_pct.is_some() || h.max_pct.is_some()),
            "epp" => self.hwp.as_ref().is_some_and(|h| h.epp.is_some()) || !self.hwphint.is_empty(),
            "uncore" => self.uncore.is_some_and(|u| u.0.is_some() || u.1.is_some()),
            "cstate" => self.pkg_cstate_limit.is_some(),
            "mchbar" => self.mchbar_disable || (self.mchbar && limits),
            _ => false,
        }
    }

    /// Whether applying this profile overwrites the whole group, so that restoring it first would be pointless.
    pub fn covers_group(&self, g: &str) -> bool {
        match g {
            "hwp" => self.hwp.as_ref().is_some_and(|h| h.min_pct.is_some() && h.max_pct.is_some()),
            "epp" => self.hwp.as_ref().is_some_and(|h| h.epp.is_some()),
            "uncore" => self.uncore.is_some_and(|u| u.0.is_some() && u.1.is_some()),
            _ => self.writes_group(g),
        }
    }
}

#[derive(Debug, Clone, PartialEq)]
pub enum HwpAlgo {
    /// load:single|multi:threshold (0..1)
    Load { multi: bool, threshold: f64 },
    /// power:domain:gt|lt:W[:and|or]... — first term's connective is ignored
    Power(Vec<PowerTerm>),
}
#[derive(Debug, Clone, PartialEq)]
pub struct PowerTerm { pub domain: String, pub greater: bool, pub watts: f64, pub and: bool }
#[derive(Debug, Clone, PartialEq)]
pub struct HwpRule { pub force: bool, pub algo: HwpAlgo, pub load_hint: String, pub normal_hint: String }

fn num(v: &Value, what: &str) -> Result<Option<f64>, String> {
    match v {
        Value::Null => Ok(None),
        Value::Number(n) => n.as_f64().map(Some).ok_or_else(|| format!("{what}: bad number")),
        _ => Err(format!("{what} must be a number or null")),
    }
}

fn obj<'a>(v: Option<&'a Value>, what: &str) -> Result<Option<&'a Map<String, Value>>, String> {
    match v {
        None | Some(Value::Null) => Ok(None),
        Some(Value::Object(m)) => Ok(Some(m)),
        _ => Err(format!("{what} must be an object")),
    }
}

/// Parses and range-checks a whole profile before anything is written.
pub fn parse_profile(v: &Value) -> Result<Profile, String> {
    let root = v.as_object().ok_or("profile must be an object")?;
    let mut p = Profile { mchbar: true, ..Default::default() };
    let flag = |k: &str| -> Result<bool, String> {
        match root.get(k) { None | Some(Value::Null) => Ok(false), Some(Value::Bool(b)) => Ok(*b), _ => Err(format!("{k} must be a bool")) }
    };
    p.allow_positive = flag("allow_positive")?;
    p.lock_power = flag("lock_power")?;
    match root.get("disable_bdprochot") {
        None | Some(Value::Null) => {}
        Some(Value::Bool(b)) => p.disable_bdprochot = Some(*b),
        _ => return Err("disable_bdprochot must be a bool or null".into()),
    }
    if let Some(c) = num(root.get("ctdp").unwrap_or(&Value::Null), "ctdp")? {
        if c.fract() != 0.0 || !(0.0..=2.0).contains(&c) { return Err("ctdp must be 0 (nominal), 1 (down) or 2 (up)".into()); }
        p.ctdp = Some(c as u64);
    }
    if let Some(c) = num(root.get("turbo_ratio_max").unwrap_or(&Value::Null), "turbo_ratio_max")? {
        // The base-ratio floor needs the CPU: checked when applied.
        if c.fract() != 0.0 || !(1.0..=255.0).contains(&c) { return Err("turbo_ratio_max must be an integer ratio 1..255".into()); }
        p.turbo_ratio_max = Some(c as u64);
    }
    if let Some(v) = root.get("hwphint").filter(|v| !v.is_null()) {
        let arr = v.as_array().ok_or("hwphint must be a list")?;
        if arr.len() > 8 { return Err("at most 8 hwphint rules".into()); }
        for (i, r) in arr.iter().enumerate() { p.hwphint.push(parse_hwp_rule(r).map_err(|e| format!("hwphint[{i}]: {e}"))?); }
    }
    if let Some(v) = root.get("turbo_ratios").filter(|v| !v.is_null()) {
        let arr = v.as_array().ok_or("turbo_ratios must be a list")?;
        if arr.is_empty() || arr.len() > 8 { return Err("turbo_ratios needs 1..8 ratios".into()); }
        for r in arr {
            match r.as_u64() { Some(x @ 1..=255) => p.turbo_ratios.push(x), _ => return Err("turbo_ratios: integer ratios 1..255".into()) }
        }
        if p.turbo_ratio_max.is_some() { return Err("turbo_ratios and turbo_ratio_max both write MSR 0x1AD: use one".into()); }
    }
    match root.get("c1e") {
        None | Some(Value::Null) => {}
        Some(Value::Bool(b)) => p.c1e = Some(*b),
        _ => return Err("c1e must be a bool or null".into()),
    }
    match root.get("pkg_cstate_limit") {
        None | Some(Value::Null) => {}
        Some(v) => match v.as_u64() { Some(x @ 0..=15) => p.pkg_cstate_limit = Some(x), _ => return Err("pkg_cstate_limit must be an integer 0..15".into()) },
    }
    if let Some(h) = obj(root.get("hwp"), "hwp")? {
        let pct = |k: &str| -> Result<Option<u64>, String> {
            match h.get(k) { None | Some(Value::Null) => Ok(None),
                Some(v) => match v.as_u64() { Some(x @ 1..=100) => Ok(Some(x)), _ => Err(format!("hwp.{k} must be an integer 1..100")) } }
        };
        let epp = match h.get("epp") { None | Some(Value::Null) => None,
            Some(Value::String(s)) if valid_hint(s) => Some(s.clone()),
            _ => return Err("hwp.epp is not a valid EPP name".into()) };
        let l = HwpLimits { min_pct: pct("min_pct")?, max_pct: pct("max_pct")?, epp };
        if let (Some(a), Some(b)) = (l.min_pct, l.max_pct) { if a > b { return Err("hwp.min_pct must be ≤ hwp.max_pct".into()); } }
        if l.epp.is_some() && !p.hwphint.is_empty() { return Err("hwp.epp and hwphint both write EPP: use one".into()); }
        p.hwp = Some(l);
    }
    if let Some(u) = obj(root.get("uncore"), "uncore")? {
        let khz = |k: &str| -> Result<Option<u64>, String> {
            match u.get(k) { None | Some(Value::Null) => Ok(None),
                Some(v) => match v.as_u64() { Some(x @ 1..=10_000_000) => Ok(Some(x)), _ => Err(format!("uncore.{k} must be 1..10000000 kHz")) } }
        };
        let (a, b) = (khz("min_khz")?, khz("max_khz")?);
        if let (Some(a), Some(b)) = (a, b) { if a > b { return Err("uncore.min_khz must be ≤ uncore.max_khz".into()); } }
        // The driver stores a ratio (kHz / 100000, floored): any other value reads back different.
        if [a, b].into_iter().flatten().any(|v| v % 100_000 != 0) { return Err("uncore frequencies must be multiples of 100 MHz".into()); }
        p.uncore = Some((a, b));
    }
    if let Some(m) = obj(root.get("voltage"), "voltage")? {
        for k in m.keys() {
            if plane_index(k).is_none() { return Err(format!("unknown voltage plane '{k}'")); }
            if ARL_PLANES.contains(&k.as_str()) && !is_arrow_lake() {
                return Err(format!("voltage plane '{k}' exists only on Arrow Lake"));
            }
        }
        for &(k, idx, _) in PLANES {
            if let Some(mv) = num(m.get(k).unwrap_or(&Value::Null), &format!("voltage.{k}"))? {
                mv_to_ticks_ex(mv, p.allow_positive).map_err(|e| format!("voltage.{k}: {e}"))?;
                p.voltage.push((k, idx, mv));
            }
        }
    }
    if let Some(m) = obj(root.get("iccmax"), "iccmax")? {
        for k in m.keys() { if !ICC_PLANES.contains(&k.as_str()) { return Err(format!("unknown IccMax plane '{k}'")); } }
        for &(k, idx, _) in PLANES.iter().filter(|p| ICC_PLANES.contains(&p.0)) {
            if let Some(a) = num(m.get(k).unwrap_or(&Value::Null), &format!("iccmax.{k}"))? {
                amps_to_icc_field(a).map_err(|e| format!("iccmax.{k}: {e}"))?;
                if a < ICC_MIN_A { return Err(format!("iccmax.{k} must be at least {ICC_MIN_A} A, got {a}")); }
                p.iccmax.push((k, idx, a));
            }
        }
    }
    if let Some(t) = num(root.get("tjoffset").unwrap_or(&Value::Null), "tjoffset")? {
        // 6-bit field; negative input accepted like intel-undervolt ("tjoffset -20").
        let t = t.abs();
        if t.fract() != 0.0 || t > 63.0 { return Err(format!("tjoffset must be an integer 0..63 °C, got {t}")); }
        p.tjoffset = Some(t as u64);
    }
    if let Some(pw) = obj(root.get("power"), "power")? {
        for (key, slot) in [("pl1", &mut p.pl1), ("pl2", &mut p.pl2)] {
            if let Some(t) = obj(pw.get(key), &format!("power.{key}"))? {
                let w = num(t.get("watts").unwrap_or(&Value::Null), &format!("power.{key}.watts"))?
                    .ok_or_else(|| format!("power.{key}.watts is required"))?;
                if !(1.0..=PL_MAX_W).contains(&w) { return Err(format!("power.{key}.watts must be 1..{PL_MAX_W} W")); }
                let s = num(t.get("seconds").unwrap_or(&Value::Null), &format!("power.{key}.seconds"))?;
                if let Some(s) = s { if !(0.0005..=1.0e5).contains(&s) { return Err(format!("power.{key}.seconds out of range")); } }
                let clamp = match t.get("clamp") { None | Some(Value::Null) => None, Some(Value::Bool(b)) => Some(*b),
                    _ => return Err(format!("power.{key}.clamp must be a bool")) };
                *slot = Some(PlReq { watts: w, seconds: s, clamp });
            }
        }
        for (key, slot) in [("pl4", &mut p.pl4), ("pp0", &mut p.pp0)] {
            if let Some(w) = num(pw.get(key).unwrap_or(&Value::Null), &format!("power.{key}"))? {
                if !(1.0..=PL_MAX_W).contains(&w) { return Err(format!("power.{key} must be 1..{PL_MAX_W} W")); }
                *slot = Some(w);
            }
        }
        if let Some(b) = pw.get("mchbar") { p.mchbar = b.as_bool().ok_or("power.mchbar must be a bool")?; }
        if let Some(b) = pw.get("mchbar_disable").filter(|v| !v.is_null()) {
            p.mchbar_disable = b.as_bool().ok_or("power.mchbar_disable must be a bool")?;
            if p.mchbar_disable && p.mchbar { return Err("power.mchbar_disable needs power.mchbar = false (no mirroring into the disabled copy)".into()); }
        }
    }
    if p.lock_power && p.pl1.is_none() && p.pl2.is_none() { return Err("lock_power needs pl1 and/or pl2".into()); }
    Ok(p)
}

fn valid_hint(s: &str) -> bool { !s.is_empty() && s.len() <= 32 && s.bytes().all(|b| b.is_ascii_lowercase() || b == b'_') }

/// {"mode": "switch"|"force", "load": {"multi": bool, "threshold": 0.8}
///  | "power": [{"domain": "core", "gt": true, "watts": 8, "and": false}],
///  "load_hint": "performance", "normal_hint": "balance_performance"}
pub fn parse_hwp_rule(v: &Value) -> Result<HwpRule, String> {
    let o = v.as_object().ok_or("rule must be an object")?;
    let force = match o.get("mode").and_then(Value::as_str) {
        Some("force") => true, Some("switch") | None => false, Some(m) => return Err(format!("unknown mode '{m}'")),
    };
    let hint = |k: &str| -> Result<String, String> {
        let h = o.get(k).and_then(Value::as_str).ok_or(format!("{k} missing"))?;
        if valid_hint(h) { Ok(h.into()) } else { Err(format!("{k} '{h}' is not a valid EPP name")) }
    };
    let algo = if let Some(l) = o.get("load").filter(|v| !v.is_null()) {
        let t = l.get("threshold").and_then(Value::as_f64).ok_or("load.threshold missing")?;
        if !(0.0..=1.0).contains(&t) { return Err("load.threshold must be 0..1".into()); }
        HwpAlgo::Load { multi: l.get("multi").and_then(Value::as_bool).unwrap_or(false), threshold: t }
    } else if let Some(p) = o.get("power").and_then(Value::as_array) {
        if p.is_empty() || p.len() > 8 { return Err("power needs 1..8 terms".into()); }
        let mut terms = Vec::new();
        for t in p {
            let d = t.get("domain").and_then(Value::as_str).ok_or("power term needs a domain")?;
            if d.is_empty() || d.len() > 32 || !d.bytes().all(|b| b.is_ascii_alphanumeric() || b == b'-' || b == b'_') {
                return Err(format!("bad domain '{d}'"));
            }
            let w = t.get("watts").and_then(Value::as_f64).ok_or("power term needs watts")?;
            if !(0.0..=1000.0).contains(&w) { return Err("watts must be 0..1000".into()); }
            terms.push(PowerTerm { domain: d.into(), greater: t.get("gt").and_then(Value::as_bool).unwrap_or(true), watts: w,
                                   and: t.get("and").and_then(Value::as_bool).unwrap_or(false) });
        }
        HwpAlgo::Power(terms)
    } else { return Err("rule needs 'load' or 'power'".into()) };
    Ok(HwpRule { force, algo, load_hint: hint("load_hint")?, normal_hint: hint("normal_hint")? })
}

/// ThrottleStop.ini → mV per plane (undervolt.py --throttlestop):
/// [ThrottleStop] FIVRVoltage{plane}{profile}=hex, same encoding as MSR 0x150.
pub fn parse_throttlestop(ini: &str, profile: u32) -> Result<Vec<(&'static str, f64)>, String> {
    let mut in_sec = false;
    let mut out = Vec::new();
    for line in ini.lines() {
        let l = line.trim();
        if l.starts_with('[') { in_sec = l.eq_ignore_ascii_case("[ThrottleStop]"); continue; }
        if !in_sec { continue; }
        let Some((k, v)) = l.split_once('=') else { continue };
        for &(key, idx, _) in PLANES {
            if k.trim().eq_ignore_ascii_case(&format!("FIVRVoltage{idx}{profile}")) {
                let raw = u64::from_str_radix(v.trim().trim_start_matches("0x").trim_start_matches("0X"), 16)
                    .map_err(|_| format!("{}: not hex", k.trim()))?;
                if raw != 0 { out.push((key, (decode_mv(raw) * 100.0).round() / 100.0)); }
            }
        }
    }
    if out.is_empty() { return Err(format!("no non-zero FIVRVoltage entries for profile {profile}")); }
    Ok(out)
}

// ── operations ─────────────────────────────────────────────────────────────

pub fn read_status() -> Value {
    let id = cpu_id();
    let mut out = json!({
        "ok": true,
        "cpu": id.as_ref().map(|c| json!({"vendor": c.vendor, "name": c.name, "family": c.family,
            "model": c.model, "stepping": c.stepping, "codename": codename(c.model)})),
        "lockdown": lockdown(),
        "uv_map_verified": uv_map_verified(),
        "uv_floor_mv": uv_floor_mv(),
    });
    if id.as_ref().map(|c| c.vendor.as_str()) != Some("GenuineIntel") {
        out["ok"] = json!(false);
        out["error"] = json!("not an Intel CPU");
        return out;
    }
    let msr = match Msr::open(true) {
        Ok(m) => m,
        Err(e) => { out["ok"] = json!(false); out["error"] = json!(format!("/dev/cpu/0/msr: {}", err_str(&e))); return out; }
    };

    // Opening the device may have loaded msr. Report the active kernel policy after that.
    out["allow_writes"] = json!(read_trim(Path::new("/sys/module/msr/parameters/allow_writes")).ok());
    // Fields the kernel's drivers can still write while it blocks MSR writes.
    out["kernel_writes"] = json!({"power": Path::new(RAPL_PKG).exists(), "tcc": tcc_file().is_some()});
    out["stock"] = stock_load();
    out["oc_lock"] = match msr.read(MSR_FLEX_RATIO) {
        Ok(v) => json!({"locked": (v >> 20) & 1 == 1, "raw": format!("{v:#018x}")}),
        Err(e) => json!({"error": err_str(&e)}),
    };

    let mut planes = Map::new();
    for &(k, idx, label) in cpu_planes() {
        planes.insert(k.into(), match msr.mailbox(uv_read_cmd(idx)) {
            Ok(r) => json!({"label": label, "mv": (decode_mv(r) * 100.0).round() / 100.0,
                            "raw": format!("{r:#018x}"), "status": mb_status(r), "status_name": mb_status_name(mb_status(r))}),
            Err(e) => json!({"label": label, "error": err_str(&e)}),
        });
    }
    out["voltage"] = Value::Object(planes);

    let mut icc = Map::new();
    for &k in ICC_PLANES {
        icc.insert(k.into(), match msr.mailbox(icc_read_cmd(plane_index(k).unwrap())) {
            // Status byte (bits 39:32) must be 0, otherwise the low bits are not a reading.
            Ok(r) if (r >> 32) & 0xFF != 0 => json!({"error": format!("mailbox status {:#04x}, {} (IccMax not readable on this CPU)", mb_status(r), mb_status_name(mb_status(r))),
                                                     "raw": format!("{r:#018x}")}),
            Ok(r) => json!({"amps": (r & ICC_MAX_FIELD) as f64 / 4.0, "unlimited": r & ICC_UNLIMITED != 0, "raw": format!("{r:#018x}")}),
            Err(e) => json!({"error": err_str(&e)}),
        });
    }
    out["iccmax"] = Value::Object(icc);

    let plat = msr.read(MSR_PLATFORM_INFO);  // read once: temp and ctdp both decode it
    let prog = plat.as_ref().ok().map(|v| (v >> 30) & 1 == 1);
    out["temp"] = match msr.read(MSR_TEMPERATURE_TARGET) {
        Ok(v) => {
            let tjmax = (v >> 16) & 0xFF;
            let off = (v >> 24) & tcc_mask();
            json!({"tjmax": tjmax, "offset": off, "max_offset": tcc_mask(), "target": tjmax.saturating_sub(off),
                   "programmable": prog, "locked": (v >> 31) & 1 == 1})
        }
        Err(e) => json!({"error": err_str(&e), "programmable": prog}),
    };

    out["bdprochot"] = match msr.read(MSR_POWER_CTL) {
        Ok(v) => json!({"enabled": v & 1 == 1}),
        Err(e) => json!({"error": err_str(&e)}),
    };
    out["c1e"] = match msr.read(MSR_POWER_CTL) {
        Ok(v) => json!({"enabled": v & 2 == 2}),
        Err(e) => json!({"error": err_str(&e)}),
    };
    out["pkg_cstate"] = match msr.read(MSR_PKG_CST_CONFIG_CONTROL) {
        Ok(v) => json!({"limit": v & 0xF, "locked": (v >> 15) & 1 == 1}),
        Err(e) => json!({"error": err_str(&e)}),
    };
    let pct = |k: &str| read_u64(&Path::new(PSTATE).join(k)).ok();
    out["hwp"] = json!({"min_pct": pct("min_perf_pct"), "max_pct": pct("max_perf_pct"),
        "epp": policies().first().and_then(|p| read_trim(&p.join("energy_performance_preference")).ok()),
        "epp_available": policies().first().and_then(|p| read_trim(&p.join("energy_performance_available_preferences")).ok())});
    out["uncore"] = match uncore_domains().first() {
        Some(d) => {
            let k = |f: &str| read_u64(&d.join(f)).ok();
            json!({"domains": uncore_domains().len(), "min_khz": k("min_freq_khz"), "max_khz": k("max_freq_khz"),
                   "initial_min_khz": k("initial_min_freq_khz"), "initial_max_khz": k("initial_max_freq_khz")})
        }
        None => json!({"error": "intel_uncore_frequency not loaded"}),
    };
    out["ctdp"] = match &plat {
        Ok(pi) => {
            let pi = *pi;
            let prog = (pi >> 29) & 1 == 1;
            let levels = (pi >> 33) & 3;
            let cur = msr.read(MSR_CONFIG_TDP_CONTROL).ok();
            json!({"programmable": prog, "levels": levels, "current": cur.map(|c| c & 3), "locked": cur.map(|c| (c >> 31) & 1 == 1)})
        }
        Err(e) => json!({"error": err_str(e)}),
    };
    out["turbo"] = json!(turbo_state(read_trim(&Path::new(PSTATE).join("no_turbo")).ok().as_deref(),
        msr.read(MSR_MISC_ENABLE).ok().map(turbo_disable_bit)));
    out["turbo_ratio"] = match (&plat, msr.read(MSR_TURBO_RATIO_LIMIT)) {
        (Ok(pi), Ok(cur)) => {
            let stock = stored_turbo_stock().unwrap_or(cur);
            let bytes = |v: u64| (0..8).map(|i| (v >> (8 * i)) & 0xFF).collect::<Vec<_>>();
            json!({"programmable": (pi >> 28) & 1 == 1, "base": (pi >> 8) & 0xFF, "stock_max": max_turbo_ratio(stock),
                   "current_max": max_turbo_ratio(cur), "raw": format!("{cur:#018x}"),
                   "stock": bytes(stock), "current": bytes(cur)})
        }
        (Err(e), _) => json!({"error": err_str(e)}),
        (_, Err(e)) => json!({"error": err_str(&e)}),
    };
    out["power"] = match (msr.read(MSR_RAPL_POWER_UNIT), msr.read(MSR_PKG_POWER_LIMIT)) {
        (Ok(u), Ok(raw)) => {
            let units = decode_units(u);
            let (a, b, locked) = decode_pl(raw, units);
            let t = |t: Term| json!({"watts": t.watts, "seconds": t.seconds, "enabled": t.enabled, "clamp": t.clamp});
            let mut pw = json!({"pl1": t(a), "pl2": t(b), "locked": locked, "raw": format!("{raw:#018x}")});
            pw["pl4"] = match pl4_file(&[RAPL_PKG, RAPL_MMIO]).map(|(zone, f)| (zone, read_u64(&f))) {
                Some((zone, Ok(uw))) => json!({"watts": uw as f64 / 1e6, "zone": zone_name(zone)}),
                Some((_, Err(e))) => json!({"error": e}),
                None => json!({"error": "no PL4 (peak_power) in powercap"}),
            };
            pw["pp0"] = match rapl_constraint(RAPL_CORE, "long_term").map(|f| read_u64(&f)) {
                Some(Ok(uw)) => json!({"watts": uw as f64 / 1e6, "enabled": read_trim(&Path::new(RAPL_CORE).join("enabled")).ok().map(|s| s == "1")}),
                Some(Err(e)) => json!({"error": e}),
                None => json!({"error": "no PP0 (core) zone in powercap"}),
            };
            let mut copy = None;
            match mchbar_base() {
                Ok(base) => match Mmio::open(base + MCHBAR_PKG_LIMIT_OFFSET, false) {
                    Ok(m) => {
                        let mv = m.read64();
                        let (ma, mb, ml) = decode_pl(mv, units);
                        pw["mchbar"] = json!({"base": format!("{base:#x}"), "raw": format!("{mv:#018x}"),
                            "pl1": t(ma), "pl2": t(mb), "locked": ml, "matches_msr": mv == raw});
                        if mmio_looks_like_pl(mv) { copy = Some((ma, mb)); }
                    }
                    Err(e) => pw["mchbar"] = json!({"error": format!("/dev/mem: {e} (CONFIG_DEVMEM, STRICT_DEVMEM, lockdown)")}),
                },
                Err(e) => pw["mchbar"] = json!({"error": e}),
            }
            let copy = copy.or_else(mmio_zone);
            pw["effective"] = json!({"pl1": effective_limit(a, copy.map(|c| c.0)), "pl2": effective_limit(b, copy.map(|c| c.1))});
            // The recorded copy is a raw register: shown in W.
            if let Some(m) = out["stock"]["mchbar"].as_u64() {
                let (a, b, _) = decode_pl(m, units);
                out["stock"]["mchbar"] = json!({"pl1": t(a), "pl2": t(b)});
            }
            pw
        }
        (Err(e), _) | (_, Err(e)) => json!({"error": err_str(&e)}),
    };
    out
}

/// MSR_TURBO_RATIO_LIMIT as first read this boot, before Centurion lowered it. /run is cleared on
/// reboot, like the MSR itself, so the two stay in step.
const TURBO_STOCK_FILE: &str = "/run/centurion/intel-turbo-ratio.json";

/// Every non-zero ratio byte of `stock` capped to `cap`; a cap above stock gives stock back.
pub fn cap_turbo_ratios(stock: u64, cap: u64) -> u64 {
    (0..8).map(|i| {
        let b = (stock >> (8 * i)) & 0xFF;
        (if b == 0 { 0 } else { b.min(cap) }) << (8 * i)
    }).fold(0, |acc, b| acc | b)
}

pub fn max_turbo_ratio(raw: u64) -> u64 { (0..8).map(|i| (raw >> (8 * i)) & 0xFF).max().unwrap_or(0) }

/// `ratios[i]` replaces stock byte i. Each must exist in stock, stay within base..=stock, and the
/// resulting table (the untouched stock bytes included) must not rise with more active cores.
pub fn set_turbo_ratios(stock: u64, ratios: &[u64], base: u64) -> Result<u64, String> {
    let mut v = stock;
    for (i, &r) in ratios.iter().enumerate() {
        let s = (stock >> (8 * i)) & 0xFF;
        if s == 0 { return Err(format!("turbo group {} does not exist on this CPU", i + 1)); }
        if r > s { return Err(format!("group {}: ratio {r} is above stock {s}", i + 1)); }
        if r < base { return Err(format!("group {}: ratio {r} is below the base ratio {base}", i + 1)); }
        v = (v & !(0xFFu64 << (8 * i))) | (r << (8 * i));
    }
    let bytes: Vec<u64> = (0..8).map(|i| (v >> (8 * i)) & 0xFF).take_while(|&b| b != 0).collect();
    if bytes.windows(2).any(|w| w[1] > w[0]) {
        return Err(format!("turbo table must not rise with more active cores: {bytes:?}"));
    }
    Ok(v)
}

/// MSR_PKG_POWER_LIMIT clamp bit of PL1 (16) or PL2 (48).
pub fn set_clamp(raw: u64, second: bool, on: bool) -> u64 {
    let bit = 1u64 << if second { 48 } else { 16 };
    if on { raw | bit } else { raw & !bit }
}

/// MSR_PKG_CST_CONFIG_CONTROL with the package C-state limit (bits 3:0) set to `limit`.
/// Refused when locked (bit 15) or above the firmware's own limit (`stock`, or the current one when
/// that was not recorded): a deeper limit than the firmware chose may not be supported by the platform.
pub fn cstate_set(raw: u64, limit: u64, stock: Option<u64>) -> Result<u64, String> {
    let cur = raw & 0xF;
    if limit == cur { return Ok(raw); }
    if (raw >> 15) & 1 == 1 { return Err("MSR_PKG_CST_CONFIG_CONTROL is locked by firmware (bit 15)".into()); }
    let top = stock.unwrap_or(cur).max(cur);
    if limit > top { return Err(format!("limit {limit} is above the firmware's {top}: only lowering is allowed")); }
    Ok((raw & !0xF) | limit)
}

/// Whether a value read at MCHBAR+0x59A0 has the PACKAGE_RAPL_LIMIT shape before anything is
/// written there: reserved bits 31:24 and 62:56 clear and a non-zero PL1 field. A wrong MCHBAR
/// decode lands on some other register, which this rejects instead of overwriting it.
pub fn mmio_looks_like_pl(raw: u64) -> bool {
    const RESERVED: u64 = (0xFF << 24) | (0x7F << 56);
    raw & RESERVED == 0 && raw & 0x7FFF != 0
}

/// MCHBAR power-limit copy with both enable bits (15, 47) cleared; refused when locked (bit 63).
pub fn mmio_disable(raw: u64) -> Result<u64, String> {
    if !mmio_looks_like_pl(raw) { return Err(format!("MCHBAR+0x59A0 reads {raw:#018x}, not a power-limit register — refused")); }
    if raw >> 63 == 1 { return Err("MCHBAR power-limit copy is locked until reset".into()); }
    Ok(raw & !(1u64 << 15) & !(1u64 << 47))
}

/// The enabled limits of the MCHBAR copy that are below the MSR's, as text; None when the MSR's limits rule.
/// The CPU obeys the lower of the two.
pub fn mchbar_lower((m1, m2): (Term, Term), (c1, c2): (Term, Term)) -> Option<String> {
    let v: Vec<String> = [("PL1", m1, c1), ("PL2", m2, c2)].into_iter()
        .filter(|(_, m, c)| c.enabled && (!m.enabled || c.watts < m.watts))
        .map(|(n, _, c)| format!("{n} {:.1} W", c.watts)).collect();
    (!v.is_empty()).then(|| v.join(", "))
}

/// The limit in force: the lower enabled one of the MSR and its MCHBAR copy. `copy` None = could not be read.
pub fn effective_limit(msr: Term, copy: Option<Term>) -> Value {
    let on = |t: Term| t.enabled.then_some(t.watts);
    let (watts, by) = match (on(msr), copy.and_then(on)) {
        (None, None) => (None, "none"),
        (Some(m), None) => (Some(m), "msr"),
        (None, Some(c)) => (Some(c), "mchbar"),
        (Some(m), Some(c)) if m == c => (Some(m), "both"),
        (Some(m), Some(c)) => if m < c { (Some(m), "msr") } else { (Some(c), "mchbar") },
    };
    json!({"watts": watts, "by": by, "copy_read": copy.is_some()})
}

/// The µs that intel_rapl_common turns into window field `tw`: it divides by its whole-µs unit, then rounds down
/// to the field. A window of a fraction of a unit (2.44 ms, a usual PL2) has no exact value there.
fn kernel_window_us(tw: u64, unit_us: u64) -> u64 { (((4 + (tw >> 5)) << (tw & 0x1F)).div_ceil(4)) * unit_us }

/// Order of a min/max file pair's writes (intel_pstate perf_pct, uncore kHz) so that min ≤ max
/// holds after each one.
pub fn minmax_order(cur_min: u64, min: Option<u64>, max: Option<u64>) -> Vec<(&'static str, u64)> {
    match (min, max) {
        (Some(a), Some(b)) if b < cur_min => vec![("min", a), ("max", b)],
        (Some(a), Some(b)) => vec![("max", b), ("min", a)],
        (Some(a), None) => vec![("min", a)],
        (None, Some(b)) => vec![("max", b)],
        (None, None) => vec![],
    }
}

fn stored_turbo_stock() -> Option<u64> {
    serde_json::from_str::<Value>(&crate::read_root_file(TURBO_STOCK_FILE, 4096)?).ok()?["raw"].as_u64()
}

/// Firmware's PL1/PL2, TCC offset, BD PROCHOT and IccMax as first seen this boot, noted just before
/// this tool first writes them. A power-source switch or a reset can then put back what a profile
/// changed but the next one does not name. /run is cleared on reboot, like the registers.
const STOCK_FILE: &str = "/run/centurion/intel-stock.json";

pub fn stock_load() -> Value {
    let mut v = read_stock(STOCK_FILE).unwrap_or_else(|_| json!({}));
    // Turbo ratios and PL4 are recorded in files of their own.
    if let Some(raw) = stored_turbo_stock() { v["turbo_raw"] = json!(raw); }
    if let Ok(Some(uw)) = read_stock(PL4_STOCK_FILE).map(|p| p["uw"].as_u64()) { v["pl4_uw"] = json!(uw); }
    v
}

/// The offset "0 mV" stands for on this plane: the firmware's own, when it is positive (a BIOS setting the
/// machine may need to be stable), else 0. Negative firmware offsets are not put back.
pub fn stock_uv(stock: &Value, plane: &str) -> f64 {
    stock["uv"][plane].as_f64().filter(|mv| (0.0..=UV_MAX_POSITIVE_MV).contains(mv)).unwrap_or(0.0)
}

/// Records each plane's offset before this boot's first voltage write. Best effort: a reset to 0 mV
/// must not depend on it.
fn capture_uv_stock(msr: &Msr) -> Result<(), String> {
    if !uv_map_verified() { return Ok(()); }
    let _lock = crate::helper_lock("intel-stock")?;
    let mut stock = read_stock(STOCK_FILE)?;
    if stock["uv"].is_object() { return Ok(()); }
    let mut uv = Map::new();
    for &(k, idx, _) in cpu_planes() {
        let r = msr.mailbox(uv_read_cmd(idx)).map_err(|e| err_str(&e))?;
        if mb_status(r) == 0 { uv.insert(k.into(), json!(decode_mv(r))); }
    }
    stock["uv"] = Value::Object(uv);
    crate::write_root_file(STOCK_FILE, stock.to_string().as_bytes())
}

fn read_stock(path: &str) -> Result<Value, String> {
    match std::fs::symlink_metadata(path) {
        Err(e) if e.kind() == io::ErrorKind::NotFound => Ok(json!({})),
        _ => crate::read_root_file(path, 16384)
            .and_then(|s| serde_json::from_str::<Value>(&s).ok()).filter(Value::is_object)
            .ok_or_else(|| format!("invalid or unreadable stock file: {path}")),
    }
}

#[derive(Default)]
struct ProfileStock {
    turbo: Option<u64>, pl4: Option<u64>,
    /// Per IccMax plane of the profile: stock amps, and whether they are the core rail's.
    icc: Map<String, Value>,
}

// Called under the stock lock. Only a missing file permits recording a new baseline.
fn capture_counter(path: &str, key: &str, read: impl FnOnce() -> Result<u64, String>) -> Result<u64, String> {
    match std::fs::symlink_metadata(path) {
        Err(e) if e.kind() == io::ErrorKind::NotFound => {
            let value = read()?;
            crate::write_root_file(path, json!({(key): value}).to_string().as_bytes())?;
            Ok(value)
        }
        _ => read_stock(path)?[key].as_u64().ok_or_else(|| format!("invalid stock {key} in {path}")),
    }
}

/// As `capture_counter`, with the powercap zone the value came from: one interface's PL4 is no stock value of the other.
fn capture_pl4(path: &str, zone: &str, read: impl FnOnce() -> Result<u64, String>) -> Result<u64, String> {
    let known = read_stock(path)?;
    if known == json!({}) {
        let uw = read()?;
        crate::write_root_file(path, json!({"uw": uw, "zone": zone}).to_string().as_bytes())?;
        return Ok(uw);
    }
    // Records without a zone are from versions that knew only the MSR interface.
    let from = known["zone"].as_str().unwrap_or(zone_name(RAPL_PKG));
    if from != zone { return Err(format!("this boot's stock PL4 was read from {from}, the kernel now offers {zone}: nothing written")); }
    known["uw"].as_u64().ok_or_else(|| format!("invalid stock uw in {path}"))
}

/// The current values of a FIRMWARE_GROUPS entry; None where this machine has none (or they cannot be read).
fn group_now(g: &str) -> Option<Value> {
    let map = |m: Map<String, Value>| (!m.is_empty()).then_some(Value::Object(m));
    match g {
        "pp0" => Some(json!({"uw": read_u64(&rapl_constraint(RAPL_CORE, "long_term")?).ok()?,
                             "enabled": read_trim(&Path::new(RAPL_CORE).join("enabled")).ok()? == "1"})),
        "hwp" => {
            let pct = |f: &str| read_u64(&Path::new(PSTATE).join(f)).ok();
            Some(json!({"min": pct("min_perf_pct")?, "max": pct("max_perf_pct")?}))
        }
        "epp" => map(policies().iter().filter_map(|p| Some((dir_name(p),
            json!(read_trim(&p.join("energy_performance_preference")).ok()?)))).collect()),
        "uncore" => map(uncore_domains().iter().filter_map(|d| Some((dir_name(d),
            json!({"min": read_u64(&d.join("min_freq_khz")).ok()?, "max": read_u64(&d.join("max_freq_khz")).ok()?})))).collect()),
        "cstate" if uv_map_verified() => map(msr_cpus().into_iter().filter_map(|cpu| Some((cpu.to_string(),
            json!(Msr::open_cpu(cpu, false).ok()?.read(MSR_PKG_CST_CONFIG_CONTROL).ok()? & 0xF)))).collect()),
        "mchbar" => {
            let raw = Mmio::open(mchbar_base().ok()? + MCHBAR_PKG_LIMIT_OFFSET, false).ok()?.read64();
            // A copy that is locked, or is some other register, is never written: nothing to record.
            (raw >> 63 == 0 && mmio_looks_like_pl(raw)).then(|| json!(raw))
        }
        _ => None,
    }
}

/// Members a recorded per-CPU group should have now: CPUs that came online later are added to it.
fn group_size(g: &str) -> usize {
    match g { "epp" => policies().len(), "cstate" => msr_cpus().len(), "uncore" => uncore_domains().len(), _ => 0 }
}

/// `now` for a group not recorded yet; else only the members `rec` does not have.
fn merge_group(rec: &mut Value, now: Value) {
    match (rec.as_object_mut(), now) {
        (Some(r), Value::Object(n)) => for (k, v) in n { r.entry(k).or_insert(v); },
        (None, n) => *rec = n,
        _ => {}
    }
}

fn dir_name(p: &Path) -> String { p.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default() }

/// Writes a min/max file pair back in the order that keeps min ≤ max.
fn restore_pair(min_f: &Path, max_f: &Path, v: &Value, done: &mut Vec<(std::path::PathBuf, String)>) -> Result<(), String> {
    let (Some(min), Some(max)) = (v["min"].as_u64(), v["max"].as_u64()) else { return Err("invalid recorded min/max".into()) };
    for (k, want) in minmax_order(read_u64(min_f)?, Some(min), Some(max)) {
        let f = if k == "min" { min_f } else { max_f };
        let back = sysw(f, &want.to_string(), done)?;
        if back != want.to_string() { return Err(format!("{}: readback {back} ≠ {want}", f.display())); }
    }
    Ok(())
}

/// Puts a powercap limit and its enable flag back. A limit the firmware left disabled (often at 0 W) is switched
/// off before its value is written, so that value never applies.
fn restore_limit(limit_f: &Path, enabled_f: &Path, v: &Value, done: &mut Vec<(std::path::PathBuf, String)>) -> Result<(), String> {
    let (Some(uw), Some(on)) = (v["uw"].as_u64(), v["enabled"].as_bool()) else { return Err("invalid recorded limit".into()) };
    let (uw, on_s) = (uw.to_string(), if on { "1" } else { "0" });
    let mut order = [(limit_f, uw.as_str()), (enabled_f, on_s)];
    if !on { order.reverse(); }
    for (f, want) in order {
        let back = sysw(f, want, done)?;
        if back != want { return Err(format!("{}: readback {back} ≠ {want} (locked?)", f.display())); }
    }
    Ok(())
}

/// Puts a sysfs group back to the recorded values. Policies and domains that are gone are skipped.
fn restore_sysfs(g: &str, rec: &Value, done: &mut Vec<(std::path::PathBuf, String)>) -> Result<String, String> {
    match g {
        "pp0" => restore_limit(&rapl_constraint(RAPL_CORE, "long_term").ok_or("core zone has no long_term constraint")?,
                               &Path::new(RAPL_CORE).join("enabled"), rec, done)?,
        "hwp" => {
            let dir = Path::new(PSTATE);
            if !dir.join("max_perf_pct").exists() { return Ok("intel_pstate is not active any more — skipped".into()); }
            restore_pair(&dir.join("min_perf_pct"), &dir.join("max_perf_pct"), rec, done)?;
        }
        "epp" => for pol in policies() {
            let Some(want) = rec[&dir_name(&pol)].as_str().filter(|s| valid_hint(s) || s.parse::<u8>().is_ok()) else { continue };
            let f = pol.join("energy_performance_preference");
            // The performance governor holds EPP at "performance" and refuses any other value.
            if !f.exists() || read_trim(&pol.join("scaling_governor")).is_ok_and(|g| g == "performance") { continue; }
            let back = sysw(&f, want, done)?;
            if back != want { return Err(format!("{}: EPP readback {back}", pol.display())); }
        },
        "uncore" => for d in uncore_domains() {
            let v = &rec[&dir_name(&d)];
            if v.is_object() { restore_pair(&d.join("min_freq_khz"), &d.join("max_freq_khz"), v, done)?; }
        },
        _ => return Err(format!("unknown group {g}")),
    }
    Ok("firmware values restored".into())
}

fn capture_stock(p: &Profile, msr: &Msr) -> Result<ProfileStock, String> {
    let mut saved = ProfileStock::default();
    let turbo = p.turbo_ratio_max.is_some() || !p.turbo_ratios.is_empty();
    let limits = p.pl1.is_some() || p.pl2.is_some();
    if !turbo && p.pl4.is_none() && !limits && p.iccmax.is_empty() && p.tjoffset.is_none() && p.disable_bdprochot.is_none()
        && p.ctdp.is_none() && p.c1e.is_none() && !FIRMWARE_GROUPS.iter().any(|g| p.writes_group(g)) {
        return Ok(saved);
    }
    let _lock = crate::helper_lock("intel-stock")?;
    let read = |reg| msr.read(reg).map_err(|e| err_str(&e));
    let before = read_stock(STOCK_FILE)?;
    let mut stock = before.clone();
    // The core rail's value is always recorded too: it tells whether another one shares that rail.
    for (name, idx) in p.iccmax.iter().map(|i| (i.0, i.1)).chain((!p.iccmax.is_empty()).then_some(("core", 0))) {
        if !stock["icc"].is_null() && !stock["icc"].is_object() { return Err("invalid stock IccMax map".into()); }
        if stock["icc"][name].is_null() {
            if !uv_map_verified() { return Err(uv_map_refusal()); }
            let raw = msr.mailbox(icc_read_cmd(idx)).map_err(|e| err_str(&e))?;
            if mb_status(raw) != 0 { return Err(format!("cannot read stock IccMax for {name}")); }
            stock["icc"][name] = json!((raw & ICC_MAX_FIELD) as f64 / 4.0);
            stock["icc_unlimited"][name] = json!(raw & ICC_UNLIMITED != 0);
        }
        if stock["icc"][name].as_f64().is_none() { return Err(format!("invalid stock IccMax for {name}")); }
    }
    for i in &p.iccmax {
        saved.icc.insert(i.0.into(), json!({"amps": stock["icc"][i.0], "core_rail": stock["icc"][i.0] == stock["icc"]["core"]}));
    }
    if p.tjoffset.is_some() {
        if stock["tcc"].is_null() { stock["tcc"] = json!((read(MSR_TEMPERATURE_TARGET)? >> 24) & tcc_mask()); }
        if stock["tcc"].as_u64().is_none() { return Err("invalid stock TCC".into()); }
    }
    if p.disable_bdprochot.is_some() {
        if stock["bdprochot_disabled"].is_null() { stock["bdprochot_disabled"] = json!(read(MSR_POWER_CTL)? & 1 == 0); }
        if !stock["bdprochot_disabled"].is_boolean() { return Err("invalid stock BD PROCHOT".into()); }
    }
    // Unreadable here (no cTDP on this CPU): the field itself fails later, not the whole profile.
    if p.ctdp.is_some() && stock["ctdp"].is_null() { if let Ok(v) = read(MSR_CONFIG_TDP_CONTROL) { stock["ctdp"] = json!(v & 3); } }
    if p.c1e.is_some() && stock["c1e"].is_null() { if let Ok(v) = read(MSR_POWER_CTL) { stock["c1e"] = json!(v & 2 == 2); } }
    if limits {
        let (a,b,_) = decode_pl(read(MSR_PKG_POWER_LIMIT)?, decode_units(read(MSR_RAPL_POWER_UNIT)?));
        for (key,term,requested) in [("pl1",a,p.pl1.is_some()), ("pl2",b,p.pl2.is_some())] {
            if stock[key].is_null() && term.enabled {
                stock[key] = json!({"watts":term.watts,"seconds":term.seconds,"clamp":term.clamp});
            }
            if requested && (stock[key]["watts"].as_f64().is_none() || stock[key]["seconds"].as_f64().is_none()
                || !stock[key]["clamp"].is_boolean()) { return Err(format!("no restorable stock {key}")); }
        }
    }
    // What cannot be read here is not recorded; the field that needs it reports its own error.
    for g in FIRMWARE_GROUPS.iter().filter(|g| p.writes_group(g)) {
        if stock[*g].is_null() || stock[*g].as_object().is_some_and(|o| o.len() < group_size(g)) {
            if let Some(now) = group_now(g) { merge_group(&mut stock[*g], now); }
        }
    }
    if stock != before { crate::write_root_file(STOCK_FILE, stock.to_string().as_bytes())?; }
    if turbo {
        saved.turbo = Some(capture_counter(TURBO_STOCK_FILE, "raw", || read(MSR_TURBO_RATIO_LIMIT))?);
    }
    if p.pl4.is_some() {
        let (zone, f) = pl4_file(&[RAPL_PKG, RAPL_MMIO]).ok_or("missing PL4 constraint")?;
        saved.pl4 = Some(capture_pl4(PL4_STOCK_FILE, zone_name(zone), || read_u64(&f))?);
    }
    Ok(saved)
}

/// The fields of `stock` as a profile that puts them back. `wanted` = only the fields that profile
/// sets (a source switch); None = everything recorded (reset). Never touches a power limit that
/// `wanted` locked: that one cannot be written again before reset.
pub fn stock_profile(stock: &Value, wanted: Option<&Profile>) -> Profile {
    let mut p = Profile::default();
    let want = |f: fn(&Profile) -> bool| wanted.map_or(true, f);
    let pl = |k: &str| -> Option<PlReq> {
        let t = &stock[k];
        Some(PlReq { watts: t["watts"].as_f64()?, seconds: Some(t["seconds"].as_f64()?), clamp: Some(t["clamp"].as_bool()?) })
    };
    if !wanted.is_some_and(|w| w.lock_power) {
        if want(|w| w.pl1.is_some()) { p.pl1 = pl("pl1"); }
        if want(|w| w.pl2.is_some()) { p.pl2 = pl("pl2"); }
    }
    if want(|w| w.tjoffset.is_some()) { p.tjoffset = stock["tcc"].as_u64(); }
    if want(|w| w.disable_bdprochot.is_some()) { p.disable_bdprochot = stock["bdprochot_disabled"].as_bool(); }
    for &k in ICC_PLANES {
        let (Some(a), Some(idx)) = (stock["icc"][k].as_f64(), plane_index(k)) else { continue };
        if wanted.map_or(true, |w| w.iccmax.iter().any(|i| i.0 == k)) {
            p.iccmax.push((k, idx, a));
            if stock["icc_unlimited"][k] == true { p.icc_unlimited.push(k); }
        }
    }
    if want(|w| w.ctdp.is_some()) { p.ctdp = stock["ctdp"].as_u64().filter(|&l| l <= 2); }
    if want(|w| w.c1e.is_some()) { p.c1e = stock["c1e"].as_bool(); }
    // A cap at the stock maximum gives the whole stock table back (cap_turbo_ratios).
    if want(|w| w.turbo_ratio_max.is_some() || !w.turbo_ratios.is_empty()) {
        p.turbo_ratio_max = stock["turbo_raw"].as_u64().map(max_turbo_ratio).filter(|&m| m > 0);
    }
    if want(|w| w.pl4.is_some()) { p.pl4 = stock["pl4_uw"].as_u64().filter(|&uw| uw > 0).map(|uw| uw as f64 / 1e6); }
    p.restore = FIRMWARE_GROUPS.iter().copied().filter(|g| !stock[*g].is_null() && wanted.map_or(true, |w| w.writes_group(g))).collect();
    p
}

fn pkg_power_limit_locked() -> bool {
    Msr::open(false).ok().and_then(|m| m.read(MSR_PKG_POWER_LIMIT).ok()).is_some_and(|v| v >> 63 == 1)
}

// ── sysfs / powercap writes (kernel-validated) ─────────────────────────────

const RAPL_PKG: &str = "/sys/class/powercap/intel-rapl:0";
/// The MCHBAR copy of the package limits, when the kernel drives it.
const RAPL_MMIO: &str = "/sys/class/powercap/intel-rapl-mmio:0";
const RAPL_CORE: &str = "/sys/class/powercap/intel-rapl:0:0";
const PSTATE: &str = "/sys/devices/system/cpu/intel_pstate";
const UNCORE: &str = "/sys/devices/system/cpu/intel_uncore_frequency";
/// PL4 as first read this boot (see TURBO_STOCK_FILE).
const PL4_STOCK_FILE: &str = "/run/centurion/intel-pl4.json";

fn read_trim(p: &Path) -> Result<String, String> {
    std::fs::read_to_string(p).map(|s| s.trim().to_owned()).map_err(|e| format!("{}: {e}", p.display()))
}
fn read_u64(p: &Path) -> Result<u64, String> {
    read_trim(p)?.parse().map_err(|_| format!("{}: not a number", p.display()))
}

/// Writes `val` unless the file already reads it, recording the old value in `done` (for rollback);
/// returns the readback.
fn sysw(p: &Path, val: &str, done: &mut Vec<(std::path::PathBuf, String)>) -> Result<String, String> {
    let old = read_trim(p)?;
    if old == val { return Ok(old); }
    crate::sysfs_write(p, val.as_bytes()).map_err(|e| format!("{}: {e}", p.display()))?;
    done.push((p.to_path_buf(), old));
    read_trim(p)
}

/// `constraint_N_power_limit_uw` of the constraint called `name` in a powercap zone.
fn rapl_constraint(zone: &str, name: &str) -> Option<std::path::PathBuf> {
    (0..4).find(|i| read_trim(&Path::new(zone).join(format!("constraint_{i}_name"))).is_ok_and(|n| n == name))
        .map(|i| Path::new(zone).join(format!("constraint_{i}_power_limit_uw")))
}

/// intel_rapl_common turns µW into raw power units by floor division and back by multiplication,
/// (the unit itself an integer µW count there), so a limit that took reads back in [want − unit, want].
fn rapl_close(back_uw: u64, want_uw: u64, unit_w: f64) -> bool {
    back_uw <= want_uw && want_uw - back_uw <= (unit_w * 1e6).round() as u64
}

/// Writes a powercap limit in W; the readback may be lower by less than one RAPL power unit.
fn rapl_write(p: &Path, watts: f64, unit_w: f64, done: &mut Vec<(std::path::PathBuf, String)>) -> Result<String, String> {
    let uw = (watts * 1e6).round() as u64;
    let now = read_u64(p)?;  // already this limit, as the kernel rounds it: no write
    let back: u64 = if rapl_close(now, uw, unit_w) { now }
        else { sysw(p, &uw.to_string(), done)?.parse().map_err(|_| "unreadable readback".to_string())? };
    if !rapl_close(back, uw, unit_w) { return Err(format!("readback {:.2} W ≠ {watts} W (locked?)", back as f64 / 1e6)); }
    Ok(format!("{:.2} W", back as f64 / 1e6))
}

/// PL4 of package 0 in the first of `zones` that has it. Raptor Lake HX, for one, has it only in the MMIO zone.
fn pl4_file<'a>(zones: &[&'a str]) -> Option<(&'a str, std::path::PathBuf)> {
    zones.iter().filter(|z| read_trim(&Path::new(z).join("name")).is_ok_and(|n| n == "package-0"))
        .find_map(|z| Some((*z, rapl_constraint(z, "peak_power")?)))
}

fn zone_name(zone: &str) -> &str { zone.rsplit('/').next().unwrap_or(zone) }

/// PL4 protects the adapter and battery from current spikes: only lowering from a known stock value.
/// A stock of 0 (no PL4 programmed / not reported) gives nothing to compare with: refused.
fn pl4_check(stock_uw: u64, watts: f64) -> Result<(), String> {
    if stock_uw == 0 { return Err("this boot's stock PL4 reads 0 W (not programmed): nothing written".into()); }
    if (watts * 1e6).round() as u64 > stock_uw {
        return Err(format!("{watts} W is above this boot's stock PL4 {:.1} W — only lowering is allowed", stock_uw as f64 / 1e6));
    }
    Ok(())
}

/// PL1/PL2 of the MCHBAR copy as the kernel's own driver shows them (processor_thermal), for when /dev/mem is
/// blocked. Its `enabled` file is PL1's bit; PL2 counts as on together with it.
fn mmio_zone() -> Option<(Term, Term)> {
    let on = read_trim(&Path::new(RAPL_MMIO).join("enabled")).ok()? == "1";
    let term = |name: &str| {
        let uw = read_u64(&rapl_constraint(RAPL_MMIO, name)?).ok()?;
        Some(Term { watts: uw as f64 / 1e6, seconds: 0.0, enabled: on && uw > 0, clamp: false })
    };
    Some((term("long_term")?, term("short_term")?))
}

/// The file through which the kernel sets the TCC offset: processor_thermal's, else intel_tcc_cooling's.
fn tcc_file() -> Option<std::path::PathBuf> {
    let list = |d: &str| std::fs::read_dir(d).into_iter().flatten().flatten().map(|e| e.path()).collect::<Vec<_>>();
    list("/sys/bus/pci/devices").into_iter().map(|d| d.join("tcc_offset_degree_celsius")).find(|f| f.exists())
        .or_else(|| list("/sys/class/thermal").into_iter().find(|d| read_trim(&d.join("type")).is_ok_and(|t| t == "TCC Offset")).map(|d| d.join("cur_state")))
}

/// MSR_PKG_POWER_LIMIT from `cur` to `want` through powercap, for a kernel that blocks MSR writes. Only what
/// differs is written. Err before any write for what powercap cannot set (enable, clamp and lock bits).
/// Returns the register as read back; only the time windows may differ from `want`.
fn powercap_pl(zone: &str, cur: u64, want: u64, u: Units, done: &mut Vec<(std::path::PathBuf, String)>,
               read: impl FnOnce() -> Result<u64, String>) -> Result<u64, String> {
    const WINDOWS: u64 = 0x7F << 17 | 0x7F << 49;
    const LIMITS: u64 = 0x7FFF | 0x7FFF << 32;
    if (cur ^ want) & !(WINDOWS | LIMITS) != 0 {
        return Err("the kernel blocks MSR writes, and powercap cannot set the enable, clamp or lock bit — nothing written".into());
    }
    if read_trim(&Path::new(zone).join("name"))? != "package-0" { return Err(format!("{zone} is not package-0")); }
    let (unit_uw, unit_us) = ((u.power_w * 1e6) as u64, (u.time_s * 1e6) as u64);
    for (sh, name) in [(0, "long_term"), (32, "short_term")] {
        let (c, w) = (cur >> sh, want >> sh);
        if (c ^ w) & (LIMITS & 0x7FFF | WINDOWS & 0xFF_FFFF) == 0 { continue; }
        let limit = rapl_constraint(zone, name).ok_or_else(|| format!("no {name} constraint in {zone}"))?;
        if (c ^ w) & 0x7FFF != 0 { sysw(&limit, &((w & 0x7FFF) * unit_uw).to_string(), done)?; }
        if (c ^ w) & (0x7F << 17) != 0 {
            let window = limit.to_string_lossy().replace("power_limit_uw", "time_window_us");
            sysw(Path::new(&window), &kernel_window_us((w >> 17) & 0x7F, unit_us).to_string(), done)?;
        }
    }
    let back = read()?;
    if (back ^ want) & !WINDOWS != 0 { return Err(format!("powercap readback {back:#x} ≠ {want:#x}")); }
    Ok(back)
}

fn policies() -> Vec<std::path::PathBuf> {
    let mut v: Vec<_> = std::fs::read_dir("/sys/devices/system/cpu/cpufreq").into_iter().flatten().flatten().map(|e| e.path())
        .filter(|p| p.file_name().is_some_and(|n| n.to_string_lossy().starts_with("policy"))).collect();
    v.sort();
    v
}

fn uncore_domains() -> Vec<std::path::PathBuf> {
    let mut v: Vec<_> = std::fs::read_dir(UNCORE).into_iter().flatten().flatten().map(|e| e.path())
        .filter(|p| p.join("initial_max_freq_khz").exists()).collect();
    v.sort();
    v
}

/// CPUs with an msr device node (online ones).
fn msr_cpus() -> Vec<usize> {
    let mut v: Vec<usize> = std::fs::read_dir("/dev/cpu").into_iter().flatten().flatten()
        .filter_map(|e| e.file_name().to_str()?.parse().ok()).collect();
    v.sort_unstable();
    v
}

fn step(results: &mut Vec<Value>, what: String, r: Result<String, String>) -> bool {
    let ok = r.is_ok();
    results.push(match r { Ok(m) => json!({"what": what, "ok": true, "message": m}),
                           Err(m) => json!({"what": what, "ok": false, "message": m}) });
    ok
}

/// The last result took effect only partly: still ok, but to be shown as a warning.
fn mark_warning(results: &mut [Value]) { if let Some(r) = results.last_mut() { r["warn"] = json!(true); } }

const VIA_KERNEL: &str = " (through the kernel driver: MSR writes are blocked)";

/// What `apply_ex` must write back to undo one successful (or unverified) write.
enum Undo { Volt(u64, u64), Icc(u64, u64), Msr(u64, u64), Mchbar(u64), MsrCpu(usize, u64, u64), File(std::path::PathBuf, String) }

/// Applies a pre-validated profile: voltage, IccMax, TCC offset, then power.
/// Fields are independent here (the daemon re-applies every tick, so one locked field must not
/// undo the rest); the GUI/CLI path uses `apply_atomic`.
pub fn apply(p: &Profile) -> Value { apply_ex(p, false, true) }

/// Like `apply`, but when any field fails the fields already written are put back (reverse order)
/// from the values read just before each write. Reported as "rollback" results plus "state":
/// "original" (everything undone / nothing written) or "unknown" (an undo failed or is impossible,
/// e.g. a power limit already locked by `lock_power` stays until reset/reboot).
pub fn apply_atomic(p: &Profile) -> Value { apply_ex(p, true, true) }

/// `apply_atomic` for the values ticked by hand: a plane the profile does not name is not written.
pub fn apply_selected(p: &Profile) -> Value { apply_ex(p, true, false) }

/// `p` with every plane of this CPU it does not name added at 0 mV (= stock, see `stock_uv`).
fn with_every_plane(p: &Profile) -> Profile {
    let mut q = p.clone();
    for &(k, i, _) in cpu_planes() { if !q.voltage.iter().any(|v| v.1 == i) { q.voltage.push((k, i, 0.0)); } }
    q
}

/// `whole`: the profile is the complete state of the voltage planes, not only what it names.
fn apply_ex(p: &Profile, rollback: bool, whole: bool) -> Value {
    if cpu_id_ref().map(|c| c.vendor.as_str()) != Some("GenuineIntel") {
        return json!({"ok": false, "error": "not an Intel CPU"});
    }
    // The registers are changed by read-modify-write and rolled back to what was read: the daemon's
    // re-apply and a GUI apply must not interleave.
    let _lock = match crate::helper_lock("intel-apply") {
        Ok(l) => l,
        Err(e) => return json!({"ok": false, "state": "original", "error": e}),
    };
    let mut results = Vec::new();
    let mut all = true;
    let mut undo: Vec<(String, Undo)> = Vec::new();
    let msr = match Msr::open(true) {
        Ok(m) => m,
        Err(e) => return json!({"ok": false, "error": format!("/dev/cpu/0/msr: {}", err_str(&e))}),
    };

    let stock = match capture_stock(p, &msr) {
        Ok(s) => s,
        Err(e) => return json!({"ok":false,"state":"original","error":format!("Stock capture failed: {e}")}),
    };
    // A whole profile that sets voltage starts from stock: planes it does not name go back to 0 mV (see
    // stock_uv), so consecutive profiles do not stack on the previous one's offsets.
    let full;
    let mut uv_stock = Value::Null;
    let p = if p.voltage.is_empty() { p } else {
        if let Err(e) = capture_uv_stock(&msr) { eprintln!("intel_uv: firmware voltage offsets not recorded: {e}"); }
        uv_stock = stock_load();
        if whole { full = with_every_plane(p); &full } else { p }
    };

    // First, so that a field of this profile that covers only part of a group is written over the firmware's values.
    let firmware = if p.restore.is_empty() && p.pkg_cstate_limit.is_none() { Value::Null } else { stock_load() };
    for &g in &p.restore {
        let mut files: Vec<(std::path::PathBuf, String)> = Vec::new();
        let mut warn = false;
        let r = match g {
            "cstate" => (|| {
                let mut n = 0;
                for cpu in msr_cpus() {
                    let Some(want) = firmware[g][&cpu.to_string()].as_u64() else { continue };
                    let e = |e: io::Error| format!("cpu{cpu}: {}", err_str(&e));
                    let m = Msr::open_cpu(cpu, true).map_err(e)?;
                    let cur = m.read(MSR_PKG_CST_CONFIG_CONTROL).map_err(e)?;
                    let new = cstate_set(cur, want, Some(want)).map_err(|e| format!("cpu{cpu}: {e}"))?;
                    if new != cur {
                        undo.push(("restore.cstate".into(), Undo::MsrCpu(cpu, MSR_PKG_CST_CONFIG_CONTROL, cur)));
                        m.write(MSR_PKG_CST_CONFIG_CONTROL, new).map_err(e)?;
                        if m.read(MSR_PKG_CST_CONFIG_CONTROL).map_err(e)? != new { return Err(format!("cpu{cpu}: readback differs")); }
                    }
                    n += 1;
                }
                Ok(format!("firmware limit restored on {n} CPUs"))
            })(),
            "mchbar" => (|| {
                let want = firmware[g].as_u64().ok_or("invalid recorded MCHBAR value")?;
                let m = mchbar_base().and_then(|b| Mmio::open(b + MCHBAR_PKG_LIMIT_OFFSET, true).map_err(|e| format!("/dev/mem: {e}")))?;
                let old = m.read64();
                if old == want { return Ok("firmware values restored".into()); }
                if old >> 63 == 0 && mmio_looks_like_pl(old) {
                    undo.push(("restore.mchbar".into(), Undo::Mchbar(old)));
                    m.write64(want);
                    if m.read64() == want { return Ok("firmware values restored".into()); }
                }
                // Like the mirror below: a copy that cannot be written does not fail the profile.
                warn = true;
                Ok("the MCHBAR copy could not be put back to the firmware's values (locked, or the write did not stick)".into())
            })(),
            _ => restore_sysfs(g, &firmware[g], &mut files),
        };
        for (f, old) in files { undo.push((f.display().to_string(), Undo::File(f, old))); }
        all &= step(&mut results, format!("restore.{g}"), r);
        if warn { mark_warning(&mut results); }
    }

    for &(k, idx, mv) in &p.voltage {
        let mut prior = None;
        let r = (|| {
            // Defence in depth: only domains this CPU has (parse_profile checks too, but
            // Profiles are also built in code: reset, full_apply, hold).
            if !uv_map_verified() { return Err(uv_map_refusal()); }
            if !cpu_planes().any(|p| p.1 == idx) { return Err(format!("domain {idx} does not exist on this CPU — not written")); }
            let floor = uv_floor_mv();
            if mv < floor { return Err(format!("{mv} mV is below this CPU's {floor} mV floor — not written")); }
            let ticks = if mv == 0.0 { mv_to_ticks_ex(stock_uv(&uv_stock, k), true)? } else { mv_to_ticks_ex(mv, p.allow_positive)? };
            let (cmd, back) = match msr.mailbox_rmw(uv_read_cmd(idx), |cur| {
                prior = Some(cur);
                Some(uv_write_cmd_keep(idx, ticks, cur))
            }).map_err(|e| err_str(&e))? {
                Rmw::Absent(st) if ticks == 0 => return Ok(format!("not present on this CPU (status {st:#04x}, {}) — skipped", mb_status_name(st))),
                Rmw::Absent(st) => return Err(format!("mailbox status {st:#04x} ({}) on read: domain not present or refused — nothing written", mb_status_name(st))),
                Rmw::Done { cmd, back, .. } => (cmd, back),
                Rmw::Vetoed(_) => unreachable!("voltage write is never vetoed"),
            };
            if mb_status(back) != 0 {
                return Err(format!("mailbox status {:#04x} ({}) — write refused, voltage control locked", mb_status(back), mb_status_name(mb_status(back))));
            }
            if back & 0xFFFF_FFFF != cmd & 0xFFFF_FFFF {
                return Err(format!("readback {:.2} mV ≠ requested {:.2} mV (raw {back:#018x}) — voltage control \
                    locked (Plundervolt/CVE-2019-11157 BIOS lock, or no OC mailbox on this CPU)",
                    decode_mv(back), decode_mv(cmd)));
            }
            Ok(format!("{:.2} mV", decode_mv(back)))
        })();
        if let Some(c) = prior { undo.push((format!("voltage.{k}"), Undo::Volt(idx, c))); }
        all &= step(&mut results, format!("voltage.{k}"), r);
    }

    for &(k, idx, a) in &p.iccmax {
        let mut prior = None;
        let r = (|| {
            if !uv_map_verified() { return Err(uv_map_refusal()); }
            // Back to an "unlimited" stock value: the amps field that stood beside the bit may be anything, 0 included.
            let unlimited = p.icc_unlimited.contains(&k);
            let bit = if unlimited { ICC_UNLIMITED } else { 0 };
            let f = if unlimited { (a * 4.0) as u64 & ICC_MAX_FIELD } else { amps_to_icc_field(a)? };
            let cpu_name = cpu_id_ref().map_or("", |c| c.name.as_str());
            let (stock_a, core_rail) = (stock.icc[k]["amps"].as_f64().unwrap_or(0.0), stock.icc[k]["core_rail"] == true);
            let mut over = None;  // Some(ceiling) when the class / stock ceiling vetoed the write
            // Bit 10 of the field is verified only on Arrow Lake-S/HX. Elsewhere a value above
            // 255.75 A is written only if the CPU's own reading already has bit 10 set (a stock
            // IccMax above 255.75 A proves the 11-bit field); otherwise a 10-bit part could take
            // the low 10 bits alone (300 A → 44 A) or a reserved bit.
            let resp = match msr.mailbox_rmw(icc_read_cmd(idx), |cur| {
                prior = Some(cur);
                let known = ((cur & ICC_MAX_FIELD) as f64 / 4.0).max(stock_a);
                let ceil = icc_ceiling_a(cpu_name, known, core_rail);
                if a > ceil { over = Some(ceil); return None; }
                (f <= 0x3FF || is_arrow_lake() || known > 255.75).then(|| icc_write_cmd(idx, f) | bit)
            }).map_err(|e| err_str(&e))? {
                Rmw::Absent(st) => return Err(format!("mailbox status {st:#04x} on read: IccMax not available here — nothing written")),
                Rmw::Vetoed(_) if over.is_some() => return Err(format!("{a} A is above the {:.2} A ceiling for this CPU \
                    (its class limit on the core rail, or its stock value) — nothing written", over.unwrap_or(0.0))),
                Rmw::Vetoed(cur) => return Err(format!("{a} A needs bit 10 of the IccMax field, which this CPU has not shown it uses \
                    (current {:.2} A) — max 255.75 A here, nothing written", (cur & ICC_MAX_FIELD) as f64 / 4.0)),
                Rmw::Done { back, .. } => back,
            };
            if mb_status(resp) != 0 { return Err(format!("mailbox status {:#04x} after write", mb_status(resp))); }
            let back = resp & ICC_MAX_FIELD;
            if back != f { return Err(format!("readback {:.2} A ≠ requested {:.2} A", back as f64 / 4.0, f as f64 / 4.0)); }
            if resp & bit != bit { return Err("readback lacks the firmware's \"unlimited\" bit".into()); }
            Ok(format!("{:.2} A{}", back as f64 / 4.0, if unlimited { " (unlimited)" } else { "" }))
        })();
        // `prior` is also set when the build closure vetoed: only keep it if a write happened.
        if let (Some(c), true) = (prior, r.is_ok() || !r.as_ref().err().is_some_and(|e| e.contains("nothing written"))) {
            undo.push((format!("iccmax.{k}"), Undo::Icc(idx, c)));
        }
        all &= step(&mut results, format!("iccmax.{k}"), r);
    }

    if let Some(off) = p.tjoffset {
        let mut prior = None;
        let mut tcc_files = Vec::new();
        let r = (|| {
            // throttled checks PLATFORM_INFO bit 30 first; undervolt.py writes
            // (100-T)<<24 blind (assumes TjMax 100, clobbers the register);
            // intel-undervolt does a read-modify-write. RMW + the bit-30 check.
            let pi = msr.read(MSR_PLATFORM_INFO).map_err(|e| err_str(&e))?;
            if (pi >> 30) & 1 == 0 { return Err("temperature target is not programmable on this CPU".into()); }
            let cur = msr.read(MSR_TEMPERATURE_TARGET).map_err(|e| err_str(&e))?;
            let tjmax = (cur >> 16) & 0xFF;
            // throttled keeps the trip point ≥ 40 °C.
            if tjmax > 0 && tjmax.saturating_sub(off) < 40 { return Err(format!("offset {off} would put the target below 40 °C (TjMax {tjmax})")); }
            // Haswell / Broadwell have a 4-bit offset (bits 27:24): above 15 °C would set reserved bits
            // (intel-undervolt: "offsets higher than 15°C are allowed only on Skylake and newer").
            if let Some(new) = tcc_with_offset(cur, off, tcc_mask())? {
                match msr.write(MSR_TEMPERATURE_TARGET, new) {
                    Err(e) if msr_blocked(&e) => {
                        let f = tcc_file().ok_or_else(|| format!("{}; no kernel driver offers the TCC offset either", err_str(&e)))?;
                        sysw(&f, &off.to_string(), &mut tcc_files)?;
                    }
                    w => { prior = Some(cur); w.map_err(|e| err_str(&e))?; }
                }
                let back = (msr.read(MSR_TEMPERATURE_TARGET).map_err(|e| err_str(&e))? >> 24) & tcc_mask();
                if back != off { return Err(format!("readback offset {back} ≠ {off}")); }
            }
            Ok(format!("offset {off} °C → target {} °C{}", tjmax.saturating_sub(off), if tcc_files.is_empty() { "" } else { VIA_KERNEL }))
        })();
        for (f, old) in tcc_files { undo.push(("tjoffset".into(), Undo::File(f, old))); }
        if let Some(c) = prior { undo.push(("tjoffset".into(), Undo::Msr(MSR_TEMPERATURE_TARGET, c))); }
        all &= step(&mut results, "tjoffset".into(), r);
    }

    if p.pl1.is_some() || p.pl2.is_some() {
        let (mut prior, mut prior_mm, mut warn) = (None, None, false);
        let mut pl_files = Vec::new();
        let r = (|| {
            let units = decode_units(msr.read(MSR_RAPL_POWER_UNIT).map_err(|e| err_str(&e))?);
            let cur = msr.read(MSR_PKG_POWER_LIMIT).map_err(|e| err_str(&e))?;
            if cur >> 63 == 1 { return Err("MSR_PKG_POWER_LIMIT is locked by firmware until reset".into()); }
            let mut v = cur;
            if let Some(t) = &p.pl1 { v = encode_pl_term(v, false, t.watts, t.seconds, units)?; }
            if let Some(t) = &p.pl2 { v = encode_pl_term(v, true, t.watts, t.seconds, units)?; }
            if let Some(c) = p.pl1.as_ref().and_then(|t| t.clamp) { v = set_clamp(v, false, c); }
            if let Some(c) = p.pl2.as_ref().and_then(|t| t.clamp) { v = set_clamp(v, true, c); }
            let mmio_val = v;  // the MMIO copy is never locked by us
            if p.lock_power { v |= 1u64 << 63; }
            let read = || msr.read(MSR_PKG_POWER_LIMIT).map_err(|e| err_str(&e));
            let mut back = None;
            if v != cur {
                match msr.write(MSR_PKG_POWER_LIMIT, v) {
                    Err(e) if msr_blocked(&e) => back = Some(powercap_pl(RAPL_PKG, cur, v, units, &mut pl_files, read)?),
                    w => { prior = Some(cur); w.map_err(|e| err_str(&e))?; }
                }
            }
            let via = back.is_some();
            let back = match back { Some(b) => b, None => read()? };
            if back != v && !via { return Err(format!("MSR readback {back:#x} ≠ {v:#x}")); }
            let (a, b, _) = decode_pl(back, units);
            let mut msg = format!("MSR: PL1 {:.1} W / {:.3} s, PL2 {:.1} W / {:.4} s", a.watts, a.seconds, b.watts, b.seconds);
            if via { msg += VIA_KERNEL; }
            if back != v { warn = true; msg += "; the kernel rounded a time window"; }
            if p.mchbar {
                // Both originals mirror the same value to MCHBAR+0x59A0: the
                // effective limit is the lower of the MSR and MMIO copies.
                match mchbar_base().and_then(|base| Mmio::open(base + MCHBAR_PKG_LIMIT_OFFSET, true).map_err(|e| format!("/dev/mem: {e}"))) {
                    Ok(m) => {
                        let old = m.read64();
                        // What stays in a copy that did not take the value may still be the lower limit.
                        let mut kept = |copy: u64| {
                            let (c1, c2, _) = decode_pl(copy, units);
                            mchbar_lower((a, b), (c1, c2)).map_or(String::new(), |l| {
                                warn = true;
                                format!(" and still limits to {l}")
                            })
                        };
                        if old >> 63 == 1 { msg += &format!("; MCHBAR copy is locked, left alone{}", kept(old)); }
                        else if !mmio_looks_like_pl(old) { msg += &format!("; MCHBAR+0x59A0 reads {old:#018x}, not a power-limit register — left alone"); }
                        else if old == mmio_val { msg += "; MCHBAR mirrored"; }
                        else {
                            prior_mm = Some(old);
                            m.write64(mmio_val);
                            let mb = m.read64();
                            msg += &if mb == mmio_val { "; MCHBAR mirrored".into() } else { format!("; MCHBAR write did not stick{}", kept(mb)) };
                        }
                    }
                    Err(e) => {
                        msg += &format!("; MCHBAR skipped ({e})");
                        if let Some(l) = mmio_zone().and_then(|c| mchbar_lower((a, b), c)) {
                            warn = true;
                            msg += &format!("; it still limits to {l}");
                        }
                    }
                }
            }
            if p.lock_power { msg += "; MSR LOCKED until reset"; }
            Ok(msg)
        })();
        if let Some(c) = prior_mm { undo.push(("power.mchbar".into(), Undo::Mchbar(c))); }
        if let Some(c) = prior { undo.push(("power".into(), Undo::Msr(MSR_PKG_POWER_LIMIT, c))); }
        for (f, old) in pl_files { undo.push((f.display().to_string(), Undo::File(f, old))); }
        all &= step(&mut results, "power".into(), r);
        if warn { mark_warning(&mut results); }
    }

    if let Some(dis) = p.disable_bdprochot {
        let mut prior = None;
        let r = (|| {
            let cur = msr.read(MSR_POWER_CTL).map_err(|e| err_str(&e))?;
            let new = if dis { cur & !1 } else { cur | 1 };
            if new != cur {
                prior = Some(cur);
                msr.write(MSR_POWER_CTL, new).map_err(|e| err_str(&e))?;
            }
            let back = msr.read(MSR_POWER_CTL).map_err(|e| err_str(&e))? & 1;
            if back != new & 1 { return Err("readback differs (firmware keeps BD PROCHOT)".into()); }
            Ok(if dis { "BD PROCHOT disabled".into() } else { "BD PROCHOT enabled".into() })
        })();
        if let Some(c) = prior { undo.push(("bdprochot".into(), Undo::Msr(MSR_POWER_CTL, c))); }
        all &= step(&mut results, "bdprochot".into(), r);
    }

    if let Some(level) = p.ctdp {
        let mut prior = None;
        let r = (|| {
            // throttled: needs PLATFORM_INFO bit 29 and enough extra levels
            // (bits 34:33). It writes the level over the whole MSR; bit 31 is
            // the lock, so read-modify-write and refuse when locked.
            let cur = msr.read(MSR_CONFIG_TDP_CONTROL).map_err(|e| err_str(&e))?;
            let msg = format!("cTDP level {level} ({})", ["nominal", "down", "up"][level as usize]);
            if cur & 3 == level { return Ok(msg); }
            let pi = msr.read(MSR_PLATFORM_INFO).map_err(|e| err_str(&e))?;
            if (pi >> 29) & 1 == 0 { return Err("cTDP is not programmable on this CPU".into()); }
            if (pi >> 33) & 3 < level { return Err(format!("cTDP level {level} not offered (only {} extra)", (pi >> 33) & 3)); }
            if (cur >> 31) & 1 == 1 { return Err("MSR_CONFIG_TDP_CONTROL is locked".into()); }
            prior = Some(cur);
            msr.write(MSR_CONFIG_TDP_CONTROL, (cur & !3) | level).map_err(|e| err_str(&e))?;
            let back = msr.read(MSR_CONFIG_TDP_CONTROL).map_err(|e| err_str(&e))? & 3;
            if back != level { return Err(format!("readback level {back} ≠ {level}")); }
            Ok(msg)
        })();
        if let Some(c) = prior { undo.push(("ctdp".into(), Undo::Msr(MSR_CONFIG_TDP_CONTROL, c))); }
        all &= step(&mut results, "ctdp".into(), r);
    }

    if let Some(cap) = p.turbo_ratio_max {
        let mut prior = None;
        let r = (|| {
            // Byte-per-group layout of 0x1AD verified only on the client models of the voltage map
            // (Xeon Phi packs core counts into it). On hybrid parts it holds the P-core ratios only.
            if !uv_map_verified() { return Err("turbo ratio layout not verified for this CPU — nothing written".into()); }
            let cur = msr.read(MSR_TURBO_RATIO_LIMIT).map_err(|e| err_str(&e))?;
            let new = cap_turbo_ratios(stock.turbo.ok_or("missing stock turbo ratios")?, cap);
            let msg = format!("max turbo ratio {} ({:.1} GHz)", max_turbo_ratio(new), max_turbo_ratio(new) as f64 / 10.0);
            if new == cur { return Ok(msg); }
            // PLATFORM_INFO bit 28: turbo ratio limits programmable (unlocked multiplier).
            let pi = msr.read(MSR_PLATFORM_INFO).map_err(|e| err_str(&e))?;
            if (pi >> 28) & 1 == 0 { return Err("turbo ratio limits are not programmable on this CPU".into()); }
            let base = (pi >> 8) & 0xFF;
            if cap < base { return Err(format!("ratio {cap} is below the base (non-turbo) ratio {base}")); }
            prior = Some(cur);
            msr.write(MSR_TURBO_RATIO_LIMIT, new).map_err(|e| err_str(&e))?;
            let back = msr.read(MSR_TURBO_RATIO_LIMIT).map_err(|e| err_str(&e))?;
            if back != new { return Err(format!("readback {back:#018x} ≠ {new:#018x} (turbo ratios locked by firmware)")); }
            Ok(msg)
        })();
        if let Some(c) = prior { undo.push(("turbo_ratio".into(), Undo::Msr(MSR_TURBO_RATIO_LIMIT, c))); }
        all &= step(&mut results, "turbo_ratio".into(), r);
    }

    if !p.turbo_ratios.is_empty() {
        let mut prior = None;
        let r = (|| {
            if !uv_map_verified() { return Err("turbo ratio layout not verified for this CPU — nothing written".into()); }
            let pi = msr.read(MSR_PLATFORM_INFO).map_err(|e| err_str(&e))?;
            if (pi >> 28) & 1 == 0 { return Err("turbo ratio limits are not programmable on this CPU".into()); }
            let cur = msr.read(MSR_TURBO_RATIO_LIMIT).map_err(|e| err_str(&e))?;
            let new = set_turbo_ratios(stock.turbo.ok_or("missing stock turbo ratios")?, &p.turbo_ratios, (pi >> 8) & 0xFF)?;
            prior = Some(cur);
            msr.write(MSR_TURBO_RATIO_LIMIT, new).map_err(|e| err_str(&e))?;
            let back = msr.read(MSR_TURBO_RATIO_LIMIT).map_err(|e| err_str(&e))?;
            if back != new { return Err(format!("readback {back:#018x} ≠ {new:#018x} (turbo ratios locked by firmware)")); }
            Ok(format!("turbo ratios {:?}", (0..p.turbo_ratios.len()).map(|i| (new >> (8 * i)) & 0xFF).collect::<Vec<_>>()))
        })();
        if let Some(c) = prior { undo.push(("turbo_ratios".into(), Undo::Msr(MSR_TURBO_RATIO_LIMIT, c))); }
        all &= step(&mut results, "turbo_ratios".into(), r);
    }

    // sysfs / powercap fields: every file written is recorded for rollback.
    let mut files: Vec<(std::path::PathBuf, String)> = Vec::new();
    if let Some(w) = p.pl4 {
        let r = (|| {
            let (_, f) = pl4_file(&[RAPL_PKG, RAPL_MMIO]).ok_or("no peak_power (PL4) constraint: kernel or CPU without PL4 support")?;
            let stock = stock.pl4.ok_or("missing stock PL4")?;
            pl4_check(stock, w)?;
            let unit = decode_units(msr.read(MSR_RAPL_POWER_UNIT).map_err(|e| err_str(&e))?).power_w;
            rapl_write(&f, w, unit, &mut files)
        })();
        all &= step(&mut results, "power.pl4".into(), r);
    }
    if let Some(w) = p.pp0 {
        let r = (|| {
            if read_trim(&Path::new(RAPL_CORE).join("name"))? != "core" { return Err(format!("{RAPL_CORE} is not the core (PP0) zone")); }
            let f = rapl_constraint(RAPL_CORE, "long_term").ok_or("core zone has no long_term constraint")?;
            let unit = decode_units(msr.read(MSR_RAPL_POWER_UNIT).map_err(|e| err_str(&e))?).power_w;
            let msg = rapl_write(&f, w, unit, &mut files)?;
            if sysw(&Path::new(RAPL_CORE).join("enabled"), "1", &mut files)? != "1" { return Err("PP0 limit did not enable (locked?)".into()); }
            Ok(msg)
        })();
        all &= step(&mut results, "power.pp0".into(), r);
    }

    if p.mchbar_disable {
        let mut prior = None;
        let r = (|| {
            let m = mchbar_base().and_then(|b| Mmio::open(b + MCHBAR_PKG_LIMIT_OFFSET, true).map_err(|e| format!("/dev/mem: {e}")))?;
            let old = m.read64();
            let new = mmio_disable(old)?;
            if new != old {
                prior = Some(old);
                m.write64(new);
                if m.read64() != new { return Err("MCHBAR readback differs".into()); }
            }
            Ok("MCHBAR PL1/PL2 disabled (the MSR limits rule alone)".into())
        })();
        if let Some(c) = prior { undo.push(("power.mchbar_disable".into(), Undo::Mchbar(c))); }
        all &= step(&mut results, "power.mchbar_disable".into(), r);
    }

    if let Some(on) = p.c1e {
        let mut prior = None;
        let r = (|| {
            let cur = msr.read(MSR_POWER_CTL).map_err(|e| err_str(&e))?;
            let new = if on { cur | 2 } else { cur & !2 };
            if new != cur {
                prior = Some(cur);
                msr.write(MSR_POWER_CTL, new).map_err(|e| err_str(&e))?;
            }
            if msr.read(MSR_POWER_CTL).map_err(|e| err_str(&e))? & 2 != new & 2 { return Err("readback differs (firmware keeps C1E)".into()); }
            Ok(if on { "C1E enabled".into() } else { "C1E disabled".into() })
        })();
        if let Some(c) = prior { undo.push(("c1e".into(), Undo::Msr(MSR_POWER_CTL, c))); }
        all &= step(&mut results, "c1e".into(), r);
    }

    if let Some(limit) = p.pkg_cstate_limit {
        let mut prior: Vec<(usize, u64)> = Vec::new();
        let r = (|| {
            // The encoding of bits 3:0 is per generation; checked only on the client parts the
            // voltage map is verified for (Haswell .. Arrow Lake), where it is ordered shallow → deep.
            if !uv_map_verified() { return Err("package C-state limit encoding not verified for this CPU — nothing written".into()); }
            // Core-scoped: every CPU is checked before any is written.
            let mut plan = Vec::new();
            for cpu in msr_cpus() {
                let m = Msr::open_cpu(cpu, true).map_err(|e| format!("cpu{cpu}: {}", err_str(&e)))?;
                let cur = m.read(MSR_PKG_CST_CONFIG_CONTROL).map_err(|e| format!("cpu{cpu}: {}", err_str(&e)))?;
                plan.push((cpu, m, cur, cstate_set(cur, limit, firmware["cstate"][&cpu.to_string()].as_u64()).map_err(|e| format!("cpu{cpu}: {e}"))?));
            }
            if plan.is_empty() { return Err("no /dev/cpu/*/msr".into()); }
            for (cpu, m, cur, new) in &plan {
                prior.push((*cpu, *cur));
                m.write(MSR_PKG_CST_CONFIG_CONTROL, *new).map_err(|e| format!("cpu{cpu}: {}", err_str(&e)))?;
                if m.read(MSR_PKG_CST_CONFIG_CONTROL).map_err(|e| err_str(&e))? != *new { return Err(format!("cpu{cpu}: readback differs")); }
            }
            // Offline CPUs have no msr node: they keep their value until the next full apply after they come back.
            let offline = read_trim(Path::new("/sys/devices/system/cpu/offline")).unwrap_or_default();
            Ok(format!("package C-state limit {limit} on {} CPUs{}", plan.len(),
                       if offline.is_empty() { String::new() } else { format!(" (offline, not written: {offline})") }))
        })();
        for (cpu, c) in prior { undo.push(("pkg_cstate_limit".into(), Undo::MsrCpu(cpu, MSR_PKG_CST_CONFIG_CONTROL, c))); }
        all &= step(&mut results, "pkg_cstate_limit".into(), r);
    }

    if let Some(h) = &p.hwp {
        let r = (|| {
            let mut msg = Vec::new();
            // Checked before the perf % write: passive mode / no HWP has no EPP file.
            if h.epp.is_some() && !policies().first().is_some_and(|p| p.join("energy_performance_preference").exists()) {
                return Err("no energy_performance_preference (intel_pstate passive/off or no HWP) — nothing written".into());
            }
            if h.min_pct.is_some() || h.max_pct.is_some() {
                let dir = Path::new(PSTATE);
                if !dir.join("max_perf_pct").exists() { return Err("intel_pstate is not active: min/max perf % unavailable".into()); }
                for (k, v) in minmax_order(read_u64(&dir.join("min_perf_pct"))?, h.min_pct, h.max_pct) {
                    let back = sysw(&dir.join(format!("{k}_perf_pct")), &v.to_string(), &mut files)?;
                    if back != v.to_string() { return Err(format!("{k}_perf_pct readback {back} ≠ {v} (kernel limited it)")); }
                }
                msg.push(format!("perf {}..{} %", h.min_pct.map_or("–".into(), |v| v.to_string()), h.max_pct.map_or("–".into(), |v| v.to_string())));
            }
            if let Some(epp) = &h.epp {
                let pols = policies();
                if pols.is_empty() { return Err("no cpufreq policies".into()); }
                for pol in pols {
                    let back = sysw(&pol.join("energy_performance_preference"), epp, &mut files)?;
                    if back != *epp { return Err(format!("{}: EPP readback {back}", pol.display())); }
                }
                msg.push(format!("EPP {epp}"));
            }
            Ok(msg.join(", "))
        })();
        all &= step(&mut results, "hwp".into(), r);
    }

    if let Some((min, max)) = p.uncore {
        let r = (|| {
            let doms = uncore_domains();
            if doms.is_empty() { return Err("intel_uncore_frequency is not loaded (or has no writable domains)".into()); }
            // Every domain is checked against its own initial (stock) range before any write.
            for d in &doms {
                let (lo, hi) = (read_u64(&d.join("initial_min_freq_khz"))?, read_u64(&d.join("initial_max_freq_khz"))?);
                for v in [min, max].into_iter().flatten() {
                    if v < lo || v > hi { return Err(format!("{}: {v} kHz is outside the stock range {lo}..{hi} kHz", d.display())); }
                }
                // One side alone must fit the other side's current value (the driver refuses min > max).
                match (min, max) {
                    (Some(a), None) if a > read_u64(&d.join("max_freq_khz"))? => return Err(format!("{}: min {a} kHz is above the current max", d.display())),
                    (None, Some(b)) if b < read_u64(&d.join("min_freq_khz"))? => return Err(format!("{}: max {b} kHz is below the current min", d.display())),
                    _ => {}
                }
            }
            for d in &doms {
                for (k, v) in minmax_order(read_u64(&d.join("min_freq_khz"))?, min, max) {
                    let back = sysw(&d.join(format!("{k}_freq_khz")), &v.to_string(), &mut files)?;
                    if back != v.to_string() { return Err(format!("{}: {k} readback {back} ≠ {v}", d.display())); }
                }
            }
            Ok(format!("uncore {}..{} MHz on {} domain(s)", min.map_or("–".into(), |v| (v / 1000).to_string()),
                       max.map_or("–".into(), |v| (v / 1000).to_string()), doms.len()))
        })();
        all &= step(&mut results, "uncore".into(), r);
    }
    for (f, old) in files { undo.push((f.display().to_string(), Undo::File(f, old))); }

    if all || !rollback { return json!({"ok": all, "results": results}); }
    // Put back what was written, newest first; report each undo. A register that still holds its old value (the
    // write was refused: locked by the firmware) is not written again: that would be refused too, and a CPU
    // nothing was changed on would be reported as being in an unknown state.
    let mut rolled = Vec::new();
    for (what, u) in undo.into_iter().rev() {
        let r: Result<String, String> = match u {
            Undo::Volt(idx, cur) => match msr.mailbox_rmw(uv_read_cmd(idx), |c| (c & 0xFFFF_FFFF != cur & 0xFFFF_FFFF).then(|| uv_write_cmd_keep(idx, offset_ticks(cur), c))).map_err(|e| err_str(&e)) {
                Ok(Rmw::Vetoed(_)) => Ok(format!("{:.2} mV unchanged", decode_mv(cur))),
                Ok(Rmw::Done { back, .. }) if mb_status(back) == 0 && back & 0xFFFF_FFFF == cur & 0xFFFF_FFFF => Ok(format!("{:.2} mV restored", decode_mv(cur))),
                Ok(Rmw::Done { back, .. }) => Err(format!("readback {:.2} mV, wanted {:.2} mV", decode_mv(back), decode_mv(cur))),
                Ok(_) => Err("mailbox refused the undo".into()),
                Err(e) => Err(e),
            },
            Undo::Icc(idx, cur) => match msr.mailbox_rmw(icc_read_cmd(idx), |c| ((c ^ cur) & (ICC_MAX_FIELD | ICC_UNLIMITED) != 0).then(|| icc_write_cmd(idx, cur) | (cur & ICC_UNLIMITED))).map_err(|e| err_str(&e)) {
                Ok(Rmw::Vetoed(_)) => Ok(format!("{:.2} A unchanged", (cur & ICC_MAX_FIELD) as f64 / 4.0)),
                Ok(Rmw::Done { back, .. }) if mb_status(back) == 0 && back & (ICC_MAX_FIELD | ICC_UNLIMITED) == cur & (ICC_MAX_FIELD | ICC_UNLIMITED) => Ok(format!("{:.2} A restored", (cur & ICC_MAX_FIELD) as f64 / 4.0)),
                Ok(_) => Err("readback differs after undo".into()),
                Err(e) => Err(e),
            },
            Undo::Msr(reg, val) if msr.read(reg).is_ok_and(|v| v == val) => Ok(format!("{reg:#x} unchanged")),
            Undo::Msr(reg, val) => msr.write(reg, val).map_err(|e| err_str(&e))
                .and_then(|_| if msr.read(reg).map_err(|e| err_str(&e))? == val { Ok(format!("{reg:#x} restored")) } else { Err(format!("{reg:#x}: readback differs (locked?)")) }),
            Undo::Mchbar(val) => mchbar_base().and_then(|b| Mmio::open(b + MCHBAR_PKG_LIMIT_OFFSET, true).map_err(|e| format!("/dev/mem: {e}")))
                .and_then(|m| { m.write64(val); if m.read64() == val { Ok("MCHBAR restored".into()) } else { Err("MCHBAR readback differs".into()) } }),
            Undo::MsrCpu(cpu, reg, val) => Msr::open_cpu(cpu, true).map_err(|e| err_str(&e))
                .and_then(|m| {
                    if m.read(reg).is_ok_and(|v| v == val) { return Ok(format!("cpu{cpu} {reg:#x} unchanged")); }
                    m.write(reg, val).map_err(|e| err_str(&e))?;
                    if m.read(reg).map_err(|e| err_str(&e))? == val { Ok(format!("cpu{cpu} {reg:#x} restored")) } else { Err(format!("cpu{cpu} {reg:#x}: readback differs")) } }),
            Undo::File(f, old) if read_trim(&f).is_ok_and(|v| v == old) => Ok(format!("{old} unchanged")),
            Undo::File(f, old) => crate::sysfs_write(&f, old.as_bytes()).map_err(|e| format!("{}: {e}", f.display()))
                .and_then(|_| if read_trim(&f)? == old { Ok(format!("{old} restored")) } else { Err("readback differs".into()) }),
        };
        step(&mut rolled, what, r);
    }
    let clean = rolled.iter().all(|r| r["ok"] == json!(true)) && !p.lock_power;
    json!({"ok": false, "results": results, "rollback": rolled,
           "state": if clean { "original" } else { "unknown" },
           "note": if p.lock_power { "lock_power may already have locked the power limit: it stays until reset/reboot" } else { "" }})
}

/// The part of a profile the daemon re-applies every interval (intel-undervolt
/// daemon defaults: undervolt once, power + tjoffset every tick; throttled
/// re-writes PL/TCC/BDPROCHOT/cTDP every Update_Rate_s because firmware and
/// the EC restore their own values). Voltage/IccMax are applied on start,
/// power-source change and resume only.
pub fn periodic_part(p: &Profile) -> Profile {
    // A locked limit cannot be rewritten until reset: skip it instead of
    // failing every interval.
    let (pl1, pl2) = if p.lock_power { (None, None) } else { (p.pl1.clone(), p.pl2.clone()) };
    // Turbo table and C-state limit: full applies only (see has_periodic).
    Profile { voltage: vec![], iccmax: vec![], lock_power: false, hwphint: vec![], pl1, pl2,
              turbo_ratio_max: None, turbo_ratios: vec![], pkg_cstate_limit: None, ..p.clone() }
}

/// Whether a `periodic_part` has anything firmware, the EC or other tools may change back (the
/// turbo ratios and C-state limit, like before, are written on full applies only).
pub fn has_periodic(p: &Profile) -> bool {
    p.tjoffset.is_some() || p.pl1.is_some() || p.pl2.is_some() || p.disable_bdprochot.is_some() || p.ctdp.is_some()
        || p.pl4.is_some() || p.pp0.is_some() || p.mchbar_disable || p.c1e.is_some() || p.hwp.is_some() || p.uncore.is_some()
}

/// One monitoring sample (throttled --monitor): throttle reasons from
/// IA32_THERM_STATUS (bits 0/10/12/14 status, 1/11/13/15 sticky log), VCore
/// from IA32_PERF_STATUS[47:32]/8192 V, raw RAPL energy counters for the
/// caller to difference (units: 0.5^MSR_RAPL_POWER_UNIT[12:8] J).
/// `cpus` keeps the per-CPU handles between samples; None = no per-CPU table.
pub fn monitor_sample(msr: &Msr, clear_logs: bool, cpus: Option<&mut CpuMsrs>) -> Value {
    let ts = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map(|d| d.as_secs_f64()).unwrap_or(0.0);
    let mut out = json!({"ok": true, "t": ts});
    match msr.read(IA32_THERM_STATUS) {
        Ok(v) => {
            let b = |n: u32| (v >> n) & 1 == 1;
            out["throttle"] = json!({"thermal": b(0), "power": b(10), "current": b(12), "cross_domain": b(14),
                "log": {"thermal": b(1), "power": b(11), "current": b(13), "cross_domain": b(15), "prochot": b(3)},
                "temp_below_tjmax": (v >> 16) & 0x7F});
            // Writing 0 clears only the sticky log bits (status bits are read-only).
            if clear_logs { let _ = msr.write(IA32_THERM_STATUS, 0); }
        }
        Err(e) => out["throttle"] = json!({"error": err_str(&e)}),
    }
    // Raw low 32 bits per domain; the GUI decodes (status 15:0, log 31:16).
    // An unimplemented register simply does not appear in the object.
    let mut lim = Map::new();
    let core = cpu_id_ref().and_then(|c| core_perf_limit_reasons(c.model));
    // Same rule as the core register: neither read nor cleared on a model it is not known for.
    let known = |addr| uv_map_verified().then_some(addr);
    for (name, addr) in [("core", core), ("gpu", known(MSR_GRAPHICS_PERF_LIMIT_REASONS)), ("ring", known(MSR_RING_PERF_LIMIT_REASONS))] {
        let Some(addr) = addr else { continue };
        if let Ok(v) = msr.read(addr) {
            lim.insert(name.into(), json!(v & 0xFFFF_FFFF));
            if clear_logs { let _ = msr.write(addr, 0); }
        }
    }
    out["limits"] = Value::Object(lim);
    if let Ok(v) = msr.read(IA32_PERF_STATUS) {
        out["vcore_mv"] = json!((((v >> 32) & 0xFFFF) as f64 / 8192.0 * 1000.0).round());
    }
    if let Ok(u) = msr.read(MSR_RAPL_POWER_UNIT) {
        let eu = 0.5f64.powi(((u >> 8) & 0x1F) as i32);
        let mut e = Map::new();
        for (name, addr) in [("package", MSR_PKG_ENERGY_STATUS), ("core", MSR_PP0_ENERGY_STATUS),
                             ("graphics", MSR_PP1_ENERGY_STATUS), ("dram", MSR_DRAM_ENERGY_STATUS)] {
            if let Ok(r) = msr.read(addr) { e.insert(name.into(), json!(r & 0xFFFF_FFFF)); }
        }
        // throttled: fixed DRAM unit on some server models (Haswell/Broadwell/Skylake-SP, KNL).
        let dram_unit = cpu_id_ref().filter(|c| c.family == 6 && [63, 79, 85, 86, 87].contains(&c.model)).map(|_| 15.3e-6);
        out["energy"] = json!({"unit_j": eu, "dram_unit_j": dram_unit.unwrap_or(eu), "raw": e, "wrap": 1u64 << 32});
    }
    // Per-CPU table (ThrottleStop main window): raw APERF/MPERF/TSC for the caller to difference
    // (MHz = base × ΔAPERF/ΔMPERF, C0 = ΔMPERF/ΔTSC) and the DTS reading (°C below TjMax).
    if let (Ok(pi), Ok(tt)) = (msr.read(MSR_PLATFORM_INFO), msr.read(MSR_TEMPERATURE_TARGET)) {
        out["base_mhz"] = json!(((pi >> 8) & 0xFF) * 100);
        out["tjmax"] = json!((tt >> 16) & 0xFF);
        match msr.read(IA32_PACKAGE_THERM_STATUS) {
            Ok(th) if (th >> 31) & 1 == 1 => out["pkg_temp"] = json!(((tt >> 16) & 0xFF).saturating_sub((th >> 16) & 0x7F)),
            _ => {}
        }
    }
    let Some(cpus) = cpus else { return out };
    cpus.refresh();
    out["percpu"] = cpus.0.iter().filter_map(|(cpu, m)| {
        let th = m.read(IA32_THERM_STATUS).ok()?;
        Some(json!({"cpu": cpu, "aperf": m.read(IA32_APERF).ok()?, "mperf": m.read(IA32_MPERF).ok()?, "tsc": m.read(IA32_TSC).ok()?,
                    "dts": ((th >> 31) & 1 == 1).then_some((th >> 16) & 0x7F)}))
    }).collect();
    out
}

/// Open /dev/cpu/N/msr handles of the online CPUs.
#[derive(Default)]
pub struct CpuMsrs(Vec<(usize, Msr)>);
impl CpuMsrs {
    /// Opens what is missing and drops CPUs that went offline.
    fn refresh(&mut self) {
        let now = msr_cpus();
        if self.0.iter().map(|c| c.0).eq(now.iter().copied()) { return; }
        self.0 = now.into_iter().filter_map(|cpu| Some((cpu, Msr::open_cpu(cpu, false).ok()?))).collect();
    }
}

/// Package temperature in °C (IA32_PACKAGE_THERM_STATUS digital readout below TjMax).
pub fn package_temp() -> Option<u64> {
    let m = Msr::open(false).ok()?;
    let th = m.read(IA32_PACKAGE_THERM_STATUS).ok()?;
    if (th >> 31) & 1 == 0 { return None; }  // reading not valid
    Some(((m.read(MSR_TEMPERATURE_TARGET).ok()? >> 16) & 0xFF).saturating_sub((th >> 16) & 0x7F))
}

/// Live MSR_PKG_POWER_LIMIT: raw value and its PL1/PL2 in W.
pub fn live_pl() -> Option<(u64, f64, f64)> {
    let m = Msr::open(false).ok()?;
    let raw = m.read(MSR_PKG_POWER_LIMIT).ok()?;
    let (a, b, _) = decode_pl(raw, decode_units(m.read(MSR_RAPL_POWER_UNIT).ok()?));
    Some((raw, a.watts, b.watts))
}

/// `raw` with each PL1/PL2 term lowered to `caps` where the cap is below it (watts only; window,
/// clamp and other bits kept). Never raises a term.
pub fn lower_terms(raw: u64, caps: (Option<f64>, Option<f64>), u: Units) -> u64 {
    let (a, b, _) = decode_pl(raw, u);
    let mut v = raw;
    for (second, cur, cap) in [(false, a.watts, caps.0), (true, b.watts, caps.1)] {
        if let Some(c) = cap.filter(|&c| c < cur) { v = encode_pl_term(v, second, c, None, u).unwrap_or(v); }
    }
    v
}

/// `saved` with the terms a profile wrote since (`pl1` / `pl2`) taken from `live`: the baseline an active
/// alarm restores must be the profile in force now, not the one from before a power-source switch.
pub fn merge_terms(saved: u64, live: u64, pl1: bool, pl2: bool) -> u64 {
    const TERM: u64 = 0x00FF_FFFF;  // limit, enable, clamp and window
    let mask = if pl1 { TERM } else { 0 } | if pl2 { TERM << 32 } else { 0 };
    (saved & !mask) | (live & mask)
}

/// Writes back a value `live_pl` returned (MSR only), each term capped to `caps` (the PL1/PL2 of the
/// profile in force now: it may have changed while the value was saved), unless the register got locked.
pub fn restore_pl(raw: u64, caps: (Option<f64>, Option<f64>)) -> Result<(), String> {
    let _lock = crate::helper_lock("intel-apply")?;
    let m = Msr::open(true).map_err(|e| err_str(&e))?;
    let read = || m.read(MSR_PKG_POWER_LIMIT).map_err(|e| err_str(&e));
    let cur = read()?;
    if cur >> 63 == 1 { return Err("MSR_PKG_POWER_LIMIT is locked".into()); }
    let units = decode_units(m.read(MSR_RAPL_POWER_UNIT).map_err(|e| err_str(&e))?);
    let raw = lower_terms(raw, caps, units);
    match m.write(MSR_PKG_POWER_LIMIT, raw) {
        Err(e) if msr_blocked(&e) => return powercap_pl(RAPL_PKG, cur, raw, units, &mut Vec::new(), read).map(|_| ()),
        w => w.map_err(|e| err_str(&e))?,
    }
    if read()? != raw { return Err("readback differs".into()); }
    Ok(())
}

/// Stock voltage: every plane this CPU has back to 0 mV (the Arrow Lake-only planes are not
/// written on other CPUs: those OC-mailbox domains do not exist there), or to a positive firmware offset
/// (`stock_uv`). Everything `stock_profile` knows goes back to the value this tool first saw this boot.
pub fn reset_profile() -> Profile {
    let mut p = stock_profile(&stock_load(), None);
    p.voltage = cpu_planes().map(|&(k, i, _)| (k, i, 0.0)).collect();
    // A locked power limit is left out, it cannot be written.
    if pkg_power_limit_locked() { p.pl1 = None; p.pl2 = None; }
    p
}

/// Undervolt-protection probe (CVE-2019-11157 / UVP): the OC Lock bit does not
/// cover every BIOS voltage lock, so the only reliable test is a write. Moves the
/// CPU Core offset ONE tick (~0.98 mV) towards 0 — never deeper — checks the
/// readback, then restores the original value. Reads alone cannot tell, because an
/// ignored write reads back the old value, which is why the value must change.
pub fn probe_uv_lock() -> Value {
    if cpu_id().map(|c| c.vendor) != Some("GenuineIntel".into()) {
        return json!({"ok": false, "error": "not an Intel CPU"});
    }
    let msr = match Msr::open(true) {
        Ok(m) => m,
        Err(e) => return json!({"ok": false, "error": format!("/dev/cpu/0/msr: {}", err_str(&e))}),
    };
    let oc_lock = msr.read(MSR_FLEX_RATIO).ok().map(|v| (v >> 20) & 1 == 1);
    if !uv_map_verified() { return json!({"ok": false, "error": uv_map_refusal(), "oc_lock": oc_lock}); }
    let plane = 0u64;  // CPU Core
    // Keep the test and its undo in one mailbox transaction so another writer cannot interleave.
    let _lock = match msr.txn() {
        Ok(lock) => lock,
        Err(e) => return json!({"ok": false, "error": format!("mailbox lock: {}", err_str(&e)), "oc_lock": oc_lock}),
    };
    let read = uv_read_cmd(plane);
    let cur = match msr.oc_cmd(read) {
        Ok(r) if mb_status(r) != 0 => return json!({"ok": true, "uv_locked": true, "oc_lock": oc_lock,
            "message": format!("OC mailbox read refused (status {:#04x}) — no voltage control on this CPU/BIOS", mb_status(r))}),
        Ok(r) => r,
        Err(e) => return json!({"ok": false, "error": format!("mailbox read: {}", err_str(&e)), "oc_lock": oc_lock}),
    };
    let ticks = offset_ticks(cur);
    let test = if ticks < 0 { ticks + 1 } else if ticks > 0 { ticks - 1 } else { -1 };
    let cmd = uv_write_cmd_keep(plane, test, cur);
    let back = msr.oc_cmd(cmd).and_then(|r| if mb_status(r) == 0 { msr.oc_cmd(read) } else { Ok(r) });
    // A timeout can occur after the command was accepted, so also restore on error.
    let _ = msr.oc_cmd(uv_write_cmd_keep(plane, ticks, cur));
    let restore = msr.oc_cmd(read);
    let restored = matches!(restore, Ok(rb) if mb_status(rb) == 0 && rb & 0xFFFF_FFFF == cur & 0xFFFF_FFFF);
    let back = match back {
        Ok(back) => back,
        Err(e) => return json!({"ok": false, "error": format!("mailbox write or readback: {}", err_str(&e)), "oc_lock": oc_lock, "restored": restored}),
    };
    if !restored {
        return json!({"ok": false, "error": "mailbox probe could not verify the original offset was restored", "oc_lock": oc_lock, "restored": false});
    }
    let status = (back >> 32) & 0xFF;
    let accepted = status == 0 && back & 0xFFFF_FFFF == cmd & 0xFFFF_FFFF;
    json!({
        "ok": true,
        "uv_locked": !accepted,
        "oc_lock": oc_lock,
        "restored": restored,
        "original_mv": (decode_mv(cur) * 100.0).round() / 100.0,
        "test_mv": (decode_mv(cmd) * 100.0).round() / 100.0,
        "readback_mv": (decode_mv(back) * 100.0).round() / 100.0,
        "status": status,
        "message": if accepted { "voltage offsets are writable (undervolt unlocked)".to_string() }
                   else { format!("write ignored (readback {:.2} mV, status {status:#04x}) — undervolting is locked by the BIOS", decode_mv(back)) },
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn turbo_off_in_the_firmware_is_told_from_no_turbo() {
        assert!(turbo_disable_bit(1 << 38) && !turbo_disable_bit(0x85_0089));
        assert_eq!(turbo_state(Some("1"), Some(true)), Some("firmware"));
        assert_eq!(turbo_state(Some("1"), Some(false)), Some("off"));
        assert_eq!(turbo_state(Some("0"), None), Some("on"));
        assert_eq!(turbo_state(None, None), None);
    }

    #[test]
    fn pl4_is_found_in_the_mmio_zone_when_the_msr_zone_has_none() {
        let root = std::env::temp_dir().join(format!("centurion-pl4-{}", std::process::id()));
        let put = |f: &str, v: &str| { let f = root.join(f); std::fs::create_dir_all(f.parent().unwrap()).unwrap(); std::fs::write(f, v).unwrap(); };
        for z in ["intel-rapl:0", "intel-rapl-mmio:0"] { put(&format!("{z}/name"), "package-0\n"); put(&format!("{z}/constraint_0_name"), "long_term\n"); }
        let (msr, mmio) = (root.join("intel-rapl:0"), root.join("intel-rapl-mmio:0"));
        let zones = [msr.to_str().unwrap(), mmio.to_str().unwrap()];
        assert_eq!(pl4_file(&zones), None);
        for f in ["name", "power_limit_uw"] { put(&format!("intel-rapl-mmio:0/constraint_2_{f}"), if f == "name" { "peak_power\n" } else { "293000000\n" }); }
        let (zone, file) = pl4_file(&zones).unwrap();
        assert_eq!((zone_name(zone), file), ("intel-rapl-mmio:0", mmio.join("constraint_2_power_limit_uw")));
        // The MSR interface keeps the first say.
        for f in ["name", "power_limit_uw"] { put(&format!("intel-rapl:0/constraint_2_{f}"), if f == "name" { "peak_power\n" } else { "293000000\n" }); }
        assert_eq!(pl4_file(&zones).map(|(z, _)| zone_name(z)), Some("intel-rapl:0"));
        put("intel-rapl:0/name", "package-1\n");
        assert_eq!(pl4_file(&zones).map(|(z, _)| zone_name(z)), Some("intel-rapl-mmio:0"));
        std::fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn offset_vectors_match_all_three() {
        // undervolt.py doctest: convert_offset(-50) == 0xf9a00000
        assert_eq!(encode_offset(mv_to_ticks(-50.0).unwrap()), 0xF9A0_0000);
        // intel-undervolt: (0x800 - 50*1.024 + 0.5) << 21 & 0xffffffff
        assert_eq!((((0x800 as f64 - 50.0 * 1.024 + 0.5) as u64) << 21) & 0xFFFF_FFFF, 0xF9A0_0000);
        // undervolt.py: pack_offset(0, 0xecc00000) / pack_offset(1, 0xf0000000)
        assert_eq!(0x8000_0011_0000_0000u64 | 0xECC0_0000, 0x80000011ECC00000);
        assert_eq!(uv_write_cmd(1, mv_to_ticks(-125.0).unwrap()), 0x80000111F0000000);
        assert_eq!(uv_read_cmd(0), 0x8000001000000000);
        assert_eq!(uv_read_cmd(1), 0x8000011000000000);
        assert_eq!(encode_offset(0), 0);
        // RMW keeps ratio/target/mode (20:0) from the read, replaces only the offset field.
        let cur = 0x0000_0000_F9B2_3455u64; // offset -50 mV, mode 1, target 0x234, ratio 0x55
        let w = uv_write_cmd_keep(7, mv_to_ticks(-5.0).unwrap(), cur);
        assert_eq!(w & UV_KEEP_BITS, cur & UV_KEEP_BITS);
        assert_eq!(w >> 32, 0x8000_0711);
        assert_eq!(decode_mv(w), decode_mv(uv_write_cmd(7, mv_to_ticks(-5.0).unwrap())));
    }

    #[test]
    fn decode_vectors() {
        assert_eq!(decode_mv(0x0), 0.0);
        assert_eq!(decode_mv(0x40000000000), 0.0);
        assert_eq!(decode_mv(0x100f3400000), -99.609375); // undervolt.py doctest
        assert_eq!(decode_mv(0xf0000000), -125.0);
        // status byte set: undervolt.py would mis-decode this, throttled/us not
        assert_eq!(decode_mv(0x0000_00FF_F9A0_0000), decode_mv(0xF9A0_0000));
        // Rollback must round-trip even firmware offsets outside the profile limits.
        for ticks in -1024..=1023 {
            assert_eq!(offset_ticks(encode_offset(ticks)), ticks);
        }
        assert!(mv_to_ticks(1.0).is_err() && mv_to_ticks(-200.5).is_err() && mv_to_ticks(-300.0).is_err());
    }

    #[test]
    fn a_whole_profile_names_every_plane() {
        let p = parse_profile(&json!({"voltage": {"core": -50}})).unwrap();
        assert_eq!(p.voltage, [("core", 0, -50.0)]);  // what apply_selected writes
        let all = with_every_plane(&p).voltage;
        assert_eq!(all.len(), cpu_planes().count());
        assert!(all.contains(&("core", 0, -50.0)) && all.iter().all(|v| v.0 == "core" || v.2 == 0.0));
    }

    #[test]
    fn floor_by_cpu_name() {
        assert_eq!(uv_floor_for("Intel(R) Core(TM) Ultra 7 255HX"), UV_MIN_MV_CORE_ULTRA);
        assert_eq!(uv_floor_for("Intel(R) Core(TM) Ultra 9 285K"), -50.0);
        assert_eq!(uv_floor_for("13th Gen Intel(R) Core(TM) i9-13980HX"), -200.0);
        assert_eq!(uv_floor_for(""), UV_MIN_MV);
    }

    #[test]
    fn icc_ceiling_by_class() {
        assert_eq!(icc_class_cap_a("Intel(R) Core(TM) Ultra 7 255HX"), Some(300.0));
        assert_eq!(icc_class_cap_a("13th Gen Intel(R) Core(TM) i9-13980HX"), Some(300.0));
        assert_eq!(icc_class_cap_a("Intel(R) Core(TM) Ultra 7 155H"), Some(140.0));
        assert_eq!(icc_class_cap_a("Intel(R) Core(TM) i7-8750H CPU @ 2.20GHz"), Some(160.0));
        assert_eq!(icc_class_cap_a("Intel(R) Core(TM) i7-1165G7 @ 2.80GHz"), None);
        assert_eq!(icc_class_cap_a("Intel(R) Core(TM) i9-14900K"), None);
        // Stock above the class figure stays writable; unknown class: never above the current value.
        assert_eq!(icc_ceiling_a("Intel(R) Core(TM) Ultra 7 155H", 180.0, true), 180.0);
        assert_eq!(icc_ceiling_a("Intel(R) Core(TM) Ultra 7 255HX", 263.0, true), 300.0);
        assert_eq!(icc_ceiling_a("Intel(R) Core(TM) i9-14900K", 307.0, true), 307.0);
        // Another rail than the core's: the core class figure says nothing about it.
        assert_eq!(icc_ceiling_a("Intel(R) Core(TM) Ultra 7 255HX", 33.0, false), 33.0);
    }

    #[test]
    fn tcc_offset_width_by_generation() {
        assert!(tcc_offset_4bit(60) && tcc_offset_4bit(71));          // Haswell, Broadwell-H
        assert!(!tcc_offset_4bit(142) && !tcc_offset_4bit(183));      // Kaby Lake, Raptor Lake
    }

    #[test]
    fn tcc_lock_and_reserved_bits() {
        let cur = 0x0064_0000u64; // TjMax 100, offset 0
        assert_eq!(tcc_with_offset(cur, 10, 0x3F), Ok(Some(0x0A64_0000)));
        assert_eq!(tcc_with_offset(cur, 0, 0x3F), Ok(None));                       // nothing to write
        assert!(tcc_with_offset(cur | 1 << 31, 10, 0x3F).is_err());                // bit 31: locked
        assert_eq!(tcc_with_offset(cur | 1 << 31, 0, 0x3F), Ok(None));             // locked at the wanted value
        assert!(tcc_with_offset(cur, 16, 0xF).is_err());
        assert_eq!(tcc_with_offset(cur | 0x3000_0000, 5, 0xF), Ok(Some(0x3564_0000))); // bits 29:28 kept on 4-bit parts
    }

    #[test]
    fn firmware_positive_offset_is_the_zero() {
        let stock = json!({"uv": {"core": -30.0, "memss": 19.53125, "gpu": 80.0}});
        assert_eq!(stock_uv(&stock, "memss"), 19.53125);
        assert_eq!(mv_to_ticks_ex(stock_uv(&stock, "memss"), true), Ok(20));       // exact ticks back
        assert_eq!((stock_uv(&stock, "core"), stock_uv(&stock, "gpu"), stock_uv(&stock, "ngu")), (0.0, 0.0, 0.0));
        assert_eq!(stock_uv(&Value::Null, "core"), 0.0);
    }

    #[test]
    fn stock_profile_covers_every_recorded_field() {
        let stock = json!({"ctdp": 0, "c1e": true, "turbo_raw": 0x2D2E_2F30_3132u64, "pl4_uw": 120_000_100});
        let p = stock_profile(&stock, None);
        assert_eq!((p.ctdp, p.c1e, p.turbo_ratio_max), (Some(0), Some(true), Some(50)));
        assert!(pl4_check(120_000_100, p.pl4.unwrap()).is_ok());                   // stock itself is never "above stock"
        // Source switch: only what the other profile sets.
        let w = parse_profile(&json!({"c1e": false})).unwrap();
        let p = stock_profile(&stock, Some(&w));
        assert_eq!((p.ctdp, p.c1e, p.turbo_ratio_max, p.pl4), (None, Some(true), None, None));
    }

    #[test]
    fn firmware_groups_follow_what_a_profile_writes() {
        let stock = json!({"pp0": {"uw": 0, "enabled": false}, "hwp": {"min": 9, "max": 100}, "epp": {"policy0": "balance_performance"},
            "uncore": {"uncore00": {"min": 800_000, "max": 5_000_000}}, "cstate": {"0": 8}, "mchbar": 0x0042_8168_00DD_8168u64});
        assert_eq!(stock_profile(&stock, None).restore, FIRMWARE_GROUPS);          // reset: everything recorded
        assert!(stock_profile(&json!({}), None).restore.is_empty());
        let groups = |v: Value| stock_profile(&stock, Some(&parse_profile(&v).unwrap())).restore;
        assert_eq!(groups(json!({"power": {"pp0": 40}})), ["pp0"]);
        assert_eq!(groups(json!({"hwp": {"max_pct": 80}})), ["hwp"]);
        assert_eq!(groups(json!({"hwp": {"epp": "power"}, "pkg_cstate_limit": 2})), ["epp", "cstate"]);
        assert_eq!(groups(json!({"power": {"pl1": {"watts": 45}}})), ["mchbar"]);   // mirrored by default
        assert!(groups(json!({"power": {"pl1": {"watts": 45}, "mchbar": false}})).is_empty());
        assert_eq!(groups(json!({"power": {"mchbar": false, "mchbar_disable": true}})), ["mchbar"]);
        // One side of a pair does not cover the group: the other side must come from the firmware.
        let half = parse_profile(&json!({"hwp": {"max_pct": 80}})).unwrap();
        assert!(half.writes_group("hwp") && !half.covers_group("hwp"));
        // A request cannot ask for a restore itself.
        assert!(parse_profile(&json!({"restore": ["pp0"], "icc_unlimited": ["core"]})).is_ok_and(|p| p.restore.is_empty() && p.icc_unlimited.is_empty()));
    }

    #[test]
    fn unlimited_iccmax_goes_back_with_its_bit() {
        let stock = json!({"icc": {"core": 0.0, "gpu": 33.0}, "icc_unlimited": {"core": true, "gpu": false}});
        let p = stock_profile(&stock, None);
        assert_eq!((p.iccmax.len(), p.icc_unlimited), (2, vec!["core"]));
    }

    #[test]
    fn recorded_groups_only_gain_members() {
        let mut rec = Value::Null;
        merge_group(&mut rec, json!({"0": 8}));
        merge_group(&mut rec, json!({"0": 2, "1": 8}));   // CPU 1 came online after CPU 0 was lowered
        assert_eq!(rec, json!({"0": 8, "1": 8}));
        let mut raw = json!(5);
        merge_group(&mut raw, json!(7));
        assert_eq!(raw, json!(7));                       // only reached for a group that was never recorded
    }

    #[test]
    fn sysfs_groups_are_put_back_in_a_safe_order() {
        let dir = std::env::temp_dir().join(format!("centurion-restore-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let f = |n: &str, v: &str| { let p = dir.join(n); std::fs::write(&p, v).unwrap(); p };
        let order = |done: &[(std::path::PathBuf, String)]| done.iter().map(|d| (dir_name(&d.0), d.1.clone())).collect::<Vec<_>>();
        let s = |a: &str, b: &str| (a.to_string(), b.to_string());
        // The firmware's minimum is above the current maximum: the maximum goes first.
        let (lo, hi) = (f("min", "10"), f("max", "40"));
        let mut done = Vec::new();
        restore_pair(&lo, &hi, &json!({"min": 50, "max": 100}), &mut done).unwrap();
        assert_eq!((read_u64(&lo), read_u64(&hi)), (Ok(50), Ok(100)));
        assert_eq!(order(&done), [s("max", "40"), s("min", "10")]);
        // A limit the firmware left off at 0 W: switched off before the 0 is written.
        let (lim, on) = (f("limit", "45000000"), f("enabled", "1"));
        done.clear();
        restore_limit(&lim, &on, &json!({"uw": 0, "enabled": false}), &mut done).unwrap();
        assert_eq!(order(&done), [s("enabled", "1"), s("limit", "45000000")]);
        // One that was on: the value first.
        done.clear();
        restore_limit(&lim, &on, &json!({"uw": 60_000_000, "enabled": true}), &mut done).unwrap();
        assert_eq!(order(&done), [s("limit", "0"), s("enabled", "0")]);
        assert!(restore_limit(&lim, &on, &json!({}), &mut done).is_err());
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn lower_mchbar_copy_is_named() {
        let u = decode_units(0x000A_0E03);
        let two = |raw: u64| { let (a, b, _) = decode_pl(raw, u); (a, b) };
        let pl = |a: f64, b: f64| encode_pl_term(encode_pl_term(0, false, a, Some(28.0), u).unwrap(), true, b, Some(0.002), u).unwrap();
        assert_eq!(mchbar_lower(two(pl(90.0, 120.0)), two(pl(90.0, 120.0))), None);
        assert_eq!(mchbar_lower(two(pl(55.0, 80.0)), two(pl(90.0, 120.0))), None);            // the MSR is the lower one
        assert_eq!(mchbar_lower(two(pl(90.0, 120.0)), two(pl(55.0, 130.0))).unwrap(), "PL1 55.0 W");
        assert_eq!(mchbar_lower(two(pl(90.0, 120.0)), two(mmio_disable(pl(55.0, 80.0)).unwrap())), None);  // a disabled copy limits nothing
    }

    #[test]
    fn effective_limit_names_the_lower_copy() {
        let t = |watts: f64, enabled: bool| Term { watts, seconds: 28.0, enabled, clamp: false };
        let e = |m, c| { let v = effective_limit(m, c); (v["watts"].as_f64(), v["by"].as_str().unwrap().to_owned(), v["copy_read"] == true) };
        assert_eq!(e(t(160.0, true), Some(t(55.0, true))), (Some(55.0), "mchbar".into(), true));
        assert_eq!(e(t(45.0, true), Some(t(55.0, true))), (Some(45.0), "msr".into(), true));
        assert_eq!(e(t(55.0, true), Some(t(55.0, true))), (Some(55.0), "both".into(), true));
        assert_eq!(e(t(160.0, true), Some(t(55.0, false))), (Some(160.0), "msr".into(), true));
        assert_eq!(e(t(160.0, true), None), (Some(160.0), "msr".into(), false));
        assert_eq!(e(t(160.0, false), None), (None, "none".into(), false));
    }

    #[test]
    fn powercap_writes_only_what_differs() {
        let u = decode_units(0x000A_0E03);
        let dir = std::env::temp_dir().join(format!("centurion-powercap-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let zone = dir.to_str().unwrap();
        for (n, v) in [("name", "package-0"), ("constraint_0_name", "long_term"), ("constraint_1_name", "short_term"),
                       ("constraint_0_power_limit_uw", "160000000"), ("constraint_0_time_window_us", "27983872"),
                       ("constraint_1_power_limit_uw", "160000000"), ("constraint_1_time_window_us", "2440")] {
            std::fs::write(dir.join(n), v).unwrap();
        }
        let get = |n: &str| read_trim(&dir.join(n)).unwrap();
        let cur = encode_pl_term(encode_pl_term(0, false, 160.0, Some(28.0), u).unwrap(), true, 160.0, Some(0.00244), u).unwrap();
        let want = encode_pl_term(cur, false, 55.0, Some(28.0), u).unwrap();
        let mut done = Vec::new();
        assert_eq!(powercap_pl(zone, cur, want, u, &mut done, || Ok(want)), Ok(want));
        assert_eq!((get("constraint_0_power_limit_uw").as_str(), get("constraint_1_power_limit_uw").as_str()), ("55000000", "160000000"));
        assert_eq!(get("constraint_1_time_window_us"), "2440");
        assert_eq!(done, [(dir.join("constraint_0_power_limit_uw"), "160000000".to_string())]);
        // The limit did not take; a window the kernel rounded is not an error.
        assert!(powercap_pl(zone, cur, want, u, &mut done, || Ok(cur)).is_err());
        assert!(powercap_pl(zone, cur, want, u, &mut done, || Ok(want ^ (1 << 54))).is_ok());
        // Clamp, enable and lock bits need the MSR: refused before anything is written.
        done.clear();
        for bit in [15, 16, 47, 48, 63] { assert!(powercap_pl(zone, cur, want ^ (1 << bit), u, &mut done, || Ok(want)).is_err()); }
        assert!(done.is_empty());
        std::fs::write(dir.join("name"), "psys").unwrap();
        assert!(powercap_pl(zone, cur, want, u, &mut done, || Ok(want)).is_err());
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn kernel_window_round_trip() {
        // rapl_compute_time_window_core: units = µs / 976, y = ilog2, f = 4·(units − 2^y) / 2^y, rounded down.
        let kernel = |us: u64| { let v = us / 976; let y = v.ilog2() as u64; y | (4 * (v - (1 << y)) / (1 << y)) << 5 };
        for f in 0..4 { for y in 2..20 { let tw = f << 5 | y; assert_eq!(kernel(kernel_window_us(tw, 976)), tw); } }
    }

    #[test]
    fn vr_topology_layouts() {
        // Core VR 0, cache 1, unslice 2, slice 3, SA 4 in the Skylake layout; core 5, iGPU 6 in the other.
        let t = vr_topology(4 | 1 << 10 | 2 << 15 | 3 << 20);
        assert_eq!(t["layout_skylake_to_rocket_lake"], json!({"system_agent": 4, "core": 0, "cache": 1, "gpu_unslice": 2, "gpu": 3}));
        assert_eq!(vr_topology(5 << 8 | 6 << 13)["layout_nwinfo_or_arrow_lake"], json!({"core": 5, "gpu": 6}));
    }

    #[test]
    fn merged_terms_take_only_what_was_written() {
        let (saved, live) = (0x0042_8168_00DD_8168u64, 0x0011_80F0_0022_8078u64);
        assert_eq!(merge_terms(saved, live, false, false), saved);
        assert_eq!(merge_terms(saved, live, true, false), 0x0042_8168_0022_8078);
        assert_eq!(merge_terms(saved, live, true, true), live);
    }

    #[test]
    fn mchbar_ids() {
        assert_eq!(mchbar_mask(0x3E10), Some(M39_15));  // Coffee Lake-H
        assert_eq!(mchbar_mask(0x9A36), Some(M39_17));  // Tiger Lake-H
        assert_eq!(mchbar_mask(0x7D1C), None);
    }

    #[test]
    fn icc_vectors_match_throttled() {
        assert_eq!(amps_to_icc_field(0.25).unwrap(), 1);
        assert_eq!(amps_to_icc_field(255.75).unwrap(), 0x3FF);
        // 11-bit field: the 255HX's stock 263 A (raw 0x41C) must round-trip.
        assert_eq!(amps_to_icc_field(263.0).unwrap(), 0x41C);
        assert_eq!((0x0000_0000_0000_041Cu64 & ICC_MAX_FIELD) as f64 / 4.0, 263.0);
        assert_eq!((0x41Cu64 & 0x3FF) as f64 / 4.0, 7.0); // what 10-bit decoding showed
        assert_eq!(amps_to_icc_field(511.75).unwrap(), 0x7FF);
        assert_eq!(amps_to_icc_field(100.0).unwrap(), 400);
        assert_eq!(amps_to_icc_field(105.4).unwrap(), 421);
        assert_eq!(amps_to_icc_field(200.9).unwrap(), 803);
        assert!(amps_to_icc_field(0.0).is_err() && amps_to_icc_field(512.0).is_err());
        assert_eq!(icc_write_cmd(0, 400) & 0x7FF, 400);
        assert_eq!(icc_write_cmd(0, 0x41C) & 0x7FF, 0x41C);
    }

    #[test]
    fn power_limit_roundtrip() {
        let u = decode_units(0x000A_0E03); // 1/8 W, 1/1024 s (common value)
        assert_eq!(u.power_w, 0.125);
        assert_eq!(u.time_s, 1.0 / 1024.0);
        let raw = 0x0042_8168_00DD_8168u64; // clamp bits + junk to be preserved
        let v = encode_pl_term(raw, false, 45.0, Some(28.0), u).unwrap();
        let v = encode_pl_term(v, true, 90.0, Some(0.002), u).unwrap();
        let (a, b, l) = decode_pl(v, u);
        assert_eq!((a.watts, b.watts, a.enabled, b.enabled, l), (45.0, 90.0, true, true, false));
        assert!((a.seconds - 28.0).abs() / 28.0 < 0.13);
        assert!((b.seconds - 0.002).abs() < 0.001);
        assert_eq!(v & (1 << 16), raw & (1 << 16)); // clamp preserved
        assert_eq!(v & (1 << 48), raw & (1 << 48));
        assert_eq!(v >> 56, raw >> 56);
        // Saturation stays inside the 7-bit field (undervolt.py's 0xFE bug)
        assert!(seconds_to_tw(1e12, u.time_s).unwrap() <= 0x7F);
        assert!(encode_pl_term(0, false, 5000.0, None, u).is_err());
    }

    #[test]
    fn tw_nearest_like_undervolt_py() {
        let ts = 1.0 / 1024.0;
        for s in [0.002, 0.01, 1.0, 8.0, 28.0, 56.0, 128.0] {
            let got = tw_to_seconds(seconds_to_tw(s, ts).unwrap(), ts);
            assert!((got - s).abs() / s < 0.13, "{s} -> {got}");
        }
    }

    #[test]
    fn extras_parse() {
        assert!(parse_profile(&json!({"voltage": {"core": 20}, "allow_positive": true})).is_ok());
        assert!(parse_profile(&json!({"voltage": {"core": 150}, "allow_positive": true})).is_err());
        assert!(parse_profile(&json!({"ctdp": 3})).is_err());
        assert!(parse_profile(&json!({"lock_power": true})).is_err());
        let p = parse_profile(&json!({"disable_bdprochot": true, "ctdp": 1, "hwphint": [
            {"mode": "switch", "load": {"multi": false, "threshold": 0.8}, "load_hint": "performance", "normal_hint": "balance_performance"},
            {"mode": "force", "power": [{"domain": "core", "gt": true, "watts": 8}], "load_hint": "performance", "normal_hint": "power"}]})).unwrap();
        assert_eq!((p.disable_bdprochot, p.ctdp, p.hwphint.len()), (Some(true), Some(1), 2));
        assert!(parse_profile(&json!({"hwphint": [{"load": {"threshold": 0.5}, "load_hint": "perf; rm", "normal_hint": "power"}]})).is_err());
    }

    #[test]
    fn turbo_ratio_parse() {
        assert_eq!(parse_profile(&json!({"turbo_ratio_max": 38})).unwrap().turbo_ratio_max, Some(38));
        assert_eq!(parse_profile(&json!({"turbo_ratio_max": null})).unwrap().turbo_ratio_max, None);
        for bad in [json!(0), json!(256), json!(38.5), json!("38")] {
            assert!(parse_profile(&json!({"turbo_ratio_max": bad})).is_err(), "{bad}");
        }
    }

    #[test]
    fn turbo_ratio_cap_only_lowers() {
        // i7-10750H-like: 50 / 49 / 48 / 47 / 46 / 45 for 1..6 active cores, two unused groups.
        let stock = 0x0000_2D2E_2F30_3132;
        assert_eq!(cap_turbo_ratios(stock, 47), 0x0000_2D2E_2F2F_2F2F);
        assert_eq!(cap_turbo_ratios(stock, 99), stock);     // above stock: stock back, never higher
        assert_eq!(cap_turbo_ratios(stock, 45), 0x0000_2D2D_2D2D_2D2D);
        assert_eq!(max_turbo_ratio(stock), 50);
        assert_eq!(max_turbo_ratio(cap_turbo_ratios(stock, 40)), 40);
    }

    #[test]
    fn throttlestop_import() {
        let ini = "[ThrottleStop]\nFIVRVoltage00=0xF9A00000\nFIVRVoltage20=F9A00000\nFIVRVoltage10=0\nFIVRVoltage01=0xF0000000\n";
        let v = parse_throttlestop(ini, 0).unwrap();
        assert_eq!(v, vec![("core", -49.8), ("cache", -49.8)]);
        assert_eq!(parse_throttlestop(ini, 1).unwrap(), vec![("core", -125.0)]);
        assert!(parse_throttlestop(ini, 3).is_err());
    }

    #[test]
    fn profile_validation() {
        assert!(parse_profile(&json!({"voltage": {"core": 5}})).is_err());
        assert!(parse_profile(&json!({"voltage": {"digitalio": -5}})).is_err());
        assert!(parse_profile(&json!({"tjoffset": 64})).is_err());
        assert!(parse_profile(&json!({"iccmax": {"core": 0.25}})).is_err());
        assert!(parse_profile(&json!({"iccmax": {"core": 5}})).is_ok());
        assert!(parse_profile(&json!({"power": {"pl1": {"seconds": 28}}})).is_err());
        let p = parse_profile(&json!({"voltage": {"core": -80, "cache": -80, "gpu": null},
            "tjoffset": -10, "power": {"pl1": {"watts": 55, "seconds": 28}, "mchbar": false}})).unwrap();
        assert_eq!(p.voltage.len(), 2);
        assert_eq!(p.tjoffset, Some(10));
        assert!(!p.mchbar && p.pl1.is_some() && p.pl2.is_none());
    }

    #[test]
    fn power_extras_parse() {
        let p = parse_profile(&json!({"power": {"pl1": {"watts": 45, "clamp": true}, "pl2": {"watts": 90, "clamp": false},
            "pl4": 120, "pp0": 30, "mchbar": false, "mchbar_disable": true}})).unwrap();
        assert_eq!((p.pl1.as_ref().unwrap().clamp, p.pl2.as_ref().unwrap().clamp), (Some(true), Some(false)));
        assert_eq!((p.pl4, p.pp0, p.mchbar_disable), (Some(120.0), Some(30.0), true));
        assert_eq!(parse_profile(&json!({"power": {"pl1": {"watts": 45}}})).unwrap().pl1.unwrap().clamp, None);
        // Disabling the MMIO copy and mirroring into it contradict each other.
        assert!(parse_profile(&json!({"power": {"mchbar_disable": true}})).is_err());
        for bad in [json!({"pl4": 0}), json!({"pl4": 251}), json!({"pp0": -1}), json!({"pl1": {"watts": 45, "clamp": 1}})] {
            assert!(parse_profile(&json!({"power": bad})).is_err(), "{bad}");
        }
    }

    #[test]
    fn clamp_bits() {
        assert_eq!(set_clamp(0, false, true), 1 << 16);
        assert_eq!(set_clamp(0, true, true), 1 << 48);
        assert_eq!(set_clamp(u64::MAX, false, false), !(1u64 << 16));
        let (a, b, _) = decode_pl(set_clamp(set_clamp(0, false, true), true, true), decode_units(0x000A_0E03));
        assert!(a.clamp && b.clamp);
    }

    #[test]
    fn hwp_uncore_parse() {
        let p = parse_profile(&json!({"hwp": {"min_pct": 20, "max_pct": 80, "epp": "balance_power"},
            "uncore": {"min_khz": 800000, "max_khz": 3000000}})).unwrap();
        let h = p.hwp.unwrap();
        assert_eq!((h.min_pct, h.max_pct, h.epp.as_deref()), (Some(20), Some(80), Some("balance_power")));
        assert_eq!(p.uncore, Some((Some(800000), Some(3000000))));
        for bad in [json!({"hwp": {"min_pct": 90, "max_pct": 50}}), json!({"hwp": {"max_pct": 0}}), json!({"hwp": {"max_pct": 101}}),
                    json!({"hwp": {"epp": "x; rm"}}), json!({"uncore": {"min_khz": 3000000, "max_khz": 800000}}),
                    json!({"uncore": {"max_khz": 0}}), json!({"hwp": {"min_pct": 1.5}})] {
            assert!(parse_profile(&bad).is_err(), "{bad}");
        }
        // A fixed EPP and hwphint EPP switching would fight over the same files.
        assert!(parse_profile(&json!({"hwp": {"epp": "power"}, "hwphint": [{"load": {"threshold": 0.5},
            "load_hint": "performance", "normal_hint": "power"}]})).is_err());
    }

    #[test]
    fn uncore_order() {
        // Lowering max below the current min must write min first, and the reverse when raising min.
        assert_eq!(minmax_order(1_000_000, Some(800_000), Some(900_000)), vec![("min", 800_000), ("max", 900_000)]);
        assert_eq!(minmax_order(1_000_000, Some(2_500_000), Some(3_000_000)), vec![("max", 3_000_000), ("min", 2_500_000)]);
        assert_eq!(minmax_order(1_000_000, None, Some(1_500_000)), vec![("max", 1_500_000)]);
    }

    #[test]
    fn turbo_table() {
        assert_eq!(parse_profile(&json!({"turbo_ratios": [48, 47]})).unwrap().turbo_ratios, vec![48, 47]);
        for bad in [json!([]), json!([48, 0]), json!([1, 2, 3, 4, 5, 6, 7, 8, 9]), json!([48.5])] {
            assert!(parse_profile(&json!({"turbo_ratios": bad})).is_err(), "{bad}");
        }
        assert!(parse_profile(&json!({"turbo_ratios": [48], "turbo_ratio_max": 40})).is_err());
        let stock = 0x0000_2D2E_2F30_3132;  // 50 49 48 47 46 45
        assert_eq!(set_turbo_ratios(stock, &[48, 48], 20), Ok(0x0000_2D2E_2F30_3030));
        assert!(set_turbo_ratios(stock, &[51], 20).is_err());                // above stock
        assert!(set_turbo_ratios(stock, &[19], 20).is_err());                // below base
        assert!(set_turbo_ratios(stock, &[46, 47], 20).is_err());            // more cores, higher ratio
        assert!(set_turbo_ratios(stock, &[45, 45, 45, 45, 45, 45, 45], 20).is_err()); // bucket 7 does not exist
        // A low first bucket pulls nothing else down by itself: the table must stay non-increasing.
        assert!(set_turbo_ratios(stock, &[45], 20).is_err());
    }

    #[test]
    fn c1e_and_cstate_parse() {
        let p = parse_profile(&json!({"c1e": false, "pkg_cstate_limit": 3})).unwrap();
        assert_eq!((p.c1e, p.pkg_cstate_limit), (Some(false), Some(3)));
        for bad in [json!({"c1e": 1}), json!({"pkg_cstate_limit": 16}), json!({"pkg_cstate_limit": -1}), json!({"pkg_cstate_limit": 2.5})] {
            assert!(parse_profile(&bad).is_err(), "{bad}");
        }
        assert_eq!(cstate_set(0x1E000008, 3, None), Ok(0x1E000003));
        assert!(cstate_set(0x1E008008, 3, None).is_err());       // bit 15: locked
        assert!(cstate_set(0x1E000003, 5, None).is_err());       // raising is refused
        assert_eq!(cstate_set(0x1E000003, 3, None), Ok(0x1E000003));
        // Lowered by a profile before: back up to the firmware's limit, not above it.
        assert_eq!(cstate_set(0x1E000003, 8, Some(8)), Ok(0x1E000008));
        assert!(cstate_set(0x1E000003, 9, Some(8)).is_err());
    }

    #[test]
    fn mmio_disable_bits() {
        assert_eq!(mmio_disable(0x0042_8168_00DD_8168), Ok(0x0042_0168_00DD_0168));
        assert!(mmio_disable(1 << 63).is_err());
        // Only a PACKAGE_RAPL_LIMIT-shaped value is ever overwritten.
        assert!(mmio_looks_like_pl(0x0042_8168_00DD_8168));
        assert!(!mmio_looks_like_pl(0));
        assert!(!mmio_looks_like_pl(0x0000_0000_FFFF_FFFF));
        assert!(!mmio_looks_like_pl(0x0100_0000_0000_8168));
        assert!(mmio_disable(0xDEAD_BEEF_DEAD_BEEF).is_err());
        // Haswell/Broadwell core limit reasons live at 0x690, not 0x64F.
        for m in [60, 69, 70, 61, 71] { assert_eq!(core_perf_limit_reasons(m), Some(0x690)); }
    }

    #[test]
    fn periodic_keeps_new_fields() {
        let p = parse_profile(&json!({"voltage": {"core": -50}, "c1e": true, "power": {"pl4": 100}})).unwrap();
        let part = periodic_part(&p);
        assert!(part.voltage.is_empty() && part.c1e == Some(true) && part.pl4 == Some(100.0));
        assert!(has_periodic(&part));
        assert!(!has_periodic(&periodic_part(&parse_profile(&json!({"voltage": {"core": -50}})).unwrap())));
        // Turbo table and C-state limit are full-apply only, also when the profile has periodic fields.
        let p = parse_profile(&json!({"turbo_ratios": [48], "pkg_cstate_limit": 3, "power": {"pl1": {"watts": 45}}})).unwrap();
        let part = periodic_part(&p);
        assert!(part.turbo_ratios.is_empty() && part.pkg_cstate_limit.is_none() && part.pl1.is_some());
        let part = periodic_part(&parse_profile(&json!({"turbo_ratio_max": 40, "c1e": true})).unwrap());
        assert!(part.turbo_ratio_max.is_none() && part.c1e == Some(true));
    }

    #[test]
    fn positive_offset_cap_is_50_mv() {
        assert!(parse_profile(&json!({"voltage": {"core": 50}, "allow_positive": true})).is_ok());
        assert!(parse_profile(&json!({"voltage": {"core": 60}, "allow_positive": true})).is_err());
        assert!(parse_profile(&json!({"voltage": {"core": 50.5}, "allow_positive": true})).is_err());
    }

    #[test]
    fn powercap_readback_tolerance_follows_power_unit() {
        // Kernel: µW → raw units by floor division, raw → µW on read: back ∈ (want − unit, want].
        assert!(rapl_close(44_875_000, 45_000_000, 0.125));
        assert!(!rapl_close(44_750_000, 45_000_000, 0.125));
        assert!(rapl_close(44_000_001, 45_000_000, 1.0));   // coarse 1 W unit: 0.25 W was too strict
        assert!(!rapl_close(45_250_000, 45_000_000, 0.125)); // above the request: never from rounding
    }

    #[test]
    fn unreadable_baseline_must_not_be_replaced_with_live_value() {
        let path = std::env::temp_dir().join(format!("centurion-corrupt-stock-{}", std::process::id()));
        let path = path.to_str().unwrap();
        std::io::Write::write_all(&mut std::fs::OpenOptions::new().write(true).create_new(true).open(path).unwrap(), b"{").unwrap();
        assert!(capture_counter(path, "raw", || panic!("would relearn stock")).is_err());
        assert_eq!(std::fs::read(path).unwrap(), b"{");
        std::fs::remove_file(path).unwrap();
    }

    #[test]
    fn pl4_only_lowers_known_stock() {
        assert!(pl4_check(120_000_000, 100.0).is_ok());
        assert!(pl4_check(120_000_000, 121.0).is_err());
        assert!(pl4_check(0, 100.0).is_err());  // stock unknown (0): nothing is "lower"
    }

    #[test]
    fn uncore_needs_100_mhz_steps() {
        assert!(parse_profile(&json!({"uncore": {"min_khz": 800000, "max_khz": 3100000}})).is_ok());
        assert!(parse_profile(&json!({"uncore": {"max_khz": 3150000}})).is_err());
    }

    #[test]
    fn lower_terms_never_raises() {
        let u = decode_units(0x000A_0E03);
        let raw = encode_pl_term(encode_pl_term(0, false, 45.0, Some(28.0), u).unwrap(), true, 90.0, Some(0.002), u).unwrap();
        // A cap above the term keeps it; a lower one replaces only the watts.
        assert_eq!(lower_terms(raw, (Some(60.0), Some(120.0)), u), raw);
        let v = lower_terms(raw, (Some(30.0), None), u);
        let (a, b, _) = decode_pl(v, u);
        let (a0, b0, _) = decode_pl(raw, u);
        assert_eq!((a.watts, a.seconds, b), (30.0, a0.seconds, b0));
        assert_eq!(lower_terms(raw, (None, None), u), raw);
    }
}
