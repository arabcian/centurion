//! Experimental Legion GPU power knobs.
//!
//! Two write paths, one per knob, decided by whether the firmware exposes a
//! range for it in /sys/class/firmware-attributes:
//!
//!   ranged (min!=max)   → sysfs firmware-attributes current_value
//!     gpu_nv_ac_offset  CPU+GPU total processing power offset   (fw 10..130)
//!     gpu_temp          GPU thermal target                       (fw 75..87)
//!
//!   unranged (min==max==0, kernel refuses sysfs writes) → acpi_call \_SB.GZFD.WMAE
//!     gpu_nv_ctgp       cTGP                     feature 0x02020000 (GPL2)
//!     gpu_nv_ppab       Dynamic Boost ceiling    feature 0x02010000 (GPL1)
//!     gpu_nv_cpu_boost  Dynamic Boost floor      feature 0x020B0000 (G1PL)
//!
//! All confirmed on Cihan's Legion by decompiling the BIOS and by live reads
//! (base TGP 0x50=80, ceiling/floor 0x19=25). WMAE ABI, also confirmed live:
//!   get: \_SB.GZFD.WMAE 0x0 0x11 {id[0],id[1],id[2],id[3]}
//!   set: \_SB.GZFD.WMAE 0x0 0x12 {id..., value(dword LE)}
//! After a set the firmware does Notify(NPCF,0xC0) itself, so nvidia-powerd
//! re-reads with no /dev/mem and no daemon. Effective only in the Custom
//! platform profile (ODV1==3); other profiles let SGPS overwrite them.
//!
//! On the 16IRX8 (machine::kwcn_firmware) four more limits go through WMAE where the kernel has no working
//! attribute (KWCN_LIMITS): the CPU limit under CPU+GPU load, the CPU and GPU temperature limits and the
//! CPU+GPU total offset. Their ranges are the firmware's own LENOVO_CAPABILITY_DATA_01 list.
//!
//! What cTGP, Dynamic Boost and PL1 tau may be is asked of the firmware on every model (LENOVO_DISCRETE_DATA,
//! allowed_values); the fixed GPU numbers below are for firmware without that list. The two temperature limits of
//! KWCN_LIMITS are open on every model too, where the kernel has no range for them and the firmware lists one.
//!
//! Reads always come back through the same channel that owns the knob (sysfs
//! for ranged, WMAE-get for unranged), so the tab shows the true value even
//! when the sysfs current_value of an unranged attribute is stale.

use serde_json::{json, Value};
use std::fs::OpenOptions;
use std::os::unix::fs::OpenOptionsExt;
use std::path::{Path, PathBuf};

const FW_BASE: &str = "/sys/class/firmware-attributes";
const ACPI_CALL: &str = "/proc/acpi/call";

/// cTGP range. The legal ceiling depends on the GPU model: the vBIOS max power
/// limit (nvidia-smi) minus the Dynamic Boost ceiling, e.g. RTX 5080 Laptop
/// 175 W → 150 W. That ceiling is the highest one the firmware lists, or DYN_BOOST_MAX.
/// The vBIOS limit is read live while the dGPU is awake and cached, so the range
/// is still right while it sleeps; CTGP_FALLBACK_MAX only before first probe.
pub const CTGP_MIN: i64 = 5;
pub const CTGP_FALLBACK_MAX: i64 = 150;
const DYN_BOOST_MAX: i64 = 25;
const CTGP_CACHE: &str = "/var/cache/centurion/gpu_max_v3.json";

/// The driver prints '?' in place of an identifier it has not read yet: that names no GPU.
fn known_id(v: &str) -> bool { !v.contains('?') }

fn ctgp_identity() -> Option<String> {
    // A single NVIDIA display controller, exact PCI identity and current system BIOS.
    let mut cards = Vec::new();
    for d in crate::dgpu::cards() {
        let rd = |f: &str| std::fs::read_to_string(d.join(f)).ok().map(|v| v.trim().to_owned()).filter(|v| !v.is_empty());
        let slot = d.file_name()?.to_str()?;
        let info = std::fs::read_to_string(format!("/proc/driver/nvidia/gpus/{slot}/information")).ok()?;
        let uuid = info.lines().find_map(|line| line.strip_prefix("GPU UUID:")).map(str::trim).filter(|v| v.starts_with("GPU-") && known_id(v))?;
        let vbios = info.lines().find_map(|line| line.strip_prefix("Video BIOS:")).map(str::trim).filter(|v| !v.is_empty() && *v != "N/A" && known_id(v))?;
        cards.push(format!("{slot}|{}|{}|{}|{}|{uuid}|{vbios}", rd("device")?, rd("subsystem_vendor")?, rd("subsystem_device")?, rd("revision")?));
    }
    if cards.len() != 1 { return None; }
    let bios = std::fs::read_to_string("/sys/class/dmi/id/bios_version").ok()?;
    let model = std::fs::read_to_string("/sys/class/dmi/id/product_name").ok()?;
    if bios.trim().is_empty() || model.trim().is_empty() { return None; }
    Some(format!("{}|{}|{}", model.trim(), bios.trim(), cards[0]))
}

fn ctgp_cap() -> Option<i64> {
    cached_ctgp_cap().or_else(|| live_ctgp_cap(true))
}

fn cached_max_for(v: &Value, identity: &str) -> Option<i64> {
    if v["identity"].as_str()? != identity { return None; }
    v["max"].as_i64().filter(|&max| max > 0)
}

/// 0 = the GPU's budget leaves no room for a cTGP. `boost` is the highest Dynamic Boost of this GPU.
fn cap_from(max: i64, boost: i64) -> i64 {
    if max < CTGP_MIN + boost { 0 } else { (max - boost).min(CTGP_FALLBACK_MAX) }
}

fn boost_max() -> i64 {
    feat("boost_up").and_then(allowed_values).and_then(|list| list.last().copied()).unwrap_or(DYN_BOOST_MAX)
}

fn cached_ctgp_cap() -> Option<i64> {
    let identity = ctgp_identity()?;
    let v: Value = serde_json::from_str(&crate::read_root_file(CTGP_CACHE, 4096)?).ok()?;
    cached_max_for(&v, &identity).map(|max| cap_from(max, boost_max()))
}

fn live_ctgp_cap(cache: bool) -> Option<i64> {
    let (_, max, _) = nvidia_power_limits()?;
    if cache {
        if let Some(identity) = ctgp_identity() {
            let record = json!({"identity": identity, "max": max});
            if crate::secure_dir("/var/cache/centurion").is_ok() {
                let _ = crate::write_root_file(CTGP_CACHE, record.to_string().as_bytes());
            }
        }
    }
    Some(cap_from(max, boost_max()))
}

fn write_ctgp_cap() -> Option<i64> {
    // A successful live probe always wins, including a lower budget. Never use
    // the old unkeyed cache or the display-only default for a hardware write.
    live_ctgp_cap(true).or_else(cached_ctgp_cap)
}

pub struct Feat {
    pub key: &'static str,
    pub attr: &'static str,   // firmware-attributes name (also read source)
    pub id: u32,              // WMAE feature id (0 = ranged/sysfs only)
    pub label: &'static str,
    pub unit: &'static str,
    pub via_acpi: bool,       // unranged: write through WMAE
    pub lo: i64, pub hi: i64, // GUI range hint; the sysfs range wins when present
}

pub const FEATURES: &[Feat] = &[
    Feat { key: "ctgp",       attr: "gpu_nv_ctgp",      id: 0x0202_0000, label: "cTGP",                  unit: "W",  via_acpi: true,  lo: CTGP_MIN, hi: CTGP_FALLBACK_MAX },
    Feat { key: "boost_up",   attr: "gpu_nv_ppab",      id: 0x0201_0000, label: "Dynamic Boost ceiling", unit: "W",  via_acpi: true,  lo: 1,  hi: 25 },
    Feat { key: "boost_down", attr: "gpu_nv_cpu_boost", id: 0x020B_0000, label: "Dynamic Boost floor",   unit: "W",  via_acpi: true,  lo: 1,  hi: 25 },
    // PL1 time window: only where allowed_values() has the firmware's list of seconds.
    Feat { key: "pl1_tau",    attr: "ppt_pl1_tau",      id: 0x0107_0000, label: "CPU PL1 tau",           unit: "s",  via_acpi: true,  lo: 20, hi: 160 },
    Feat { key: "ac_offset",  attr: "gpu_nv_ac_offset", id: 0,           label: "CPU+GPU total offset",  unit: "W",  via_acpi: false, lo: 10, hi: 130 },
    Feat { key: "gpu_temp",   attr: "gpu_temp",         id: 0,           label: "GPU temp target",       unit: "°C", via_acpi: false, lo: 75, hi: 87 },
    // CPU limits: written through sysfs; the WMAE id (same numbering as the
    // kernel's lenovo-wmi-other: SPPT 1, SPL 2, FPPT 3, TEMP 4 — matched
    // against this BIOS's DSDT) is only a fallback for when the attribute has
    // vanished from sysfs. The GUI enables that fallback only after it has seen
    // the WMAE read-back equal the sysfs value on this machine.
    Feat { key: "spl",        attr: "ppt_pl1_spl",      id: 0x0102_0000, label: "CPU sustained power (PL1)", unit: "W",  via_acpi: false, lo: 5,  hi: 200 },
    Feat { key: "sppt",       attr: "ppt_pl2_sppt",     id: 0x0101_0000, label: "CPU short-term power (PL2)", unit: "W", via_acpi: false, lo: 5,  hi: 250 },
    Feat { key: "fppt",       attr: "ppt_pl3_fppt",     id: 0x0103_0000, label: "CPU peak power (PL3)",      unit: "W",  via_acpi: false, lo: 5,  hi: 250 },
    Feat { key: "cpu_temp",   attr: "cpu_temp",         id: 0x0104_0000, label: "CPU temperature limit",     unit: "°C", via_acpi: false, lo: 60, hi: 105 },
];

/// The 16IRX8's own rows, in place of the FEATURES of the same key: WMAE ids from its DSDT. lo..hi only says which
/// value is plausible enough to go back to; what may be written is firmware_range(). Other models: own_limit().
const KWCN_LIMITS: &[Feat] = &[
    Feat { key: "cpu_cl",     attr: "ppt_cpu_cl",       id: 0x0106_0000, label: "CPU power under CPU+GPU load", unit: "W", via_acpi: false, lo: 5, hi: 200 },
    Feat { key: "cpu_temp",   attr: "cpu_temp",         id: 0x0104_0000, label: "CPU temperature limit", unit: "°C", via_acpi: false, lo: 60, hi: 105 },
    Feat { key: "gpu_temp",   attr: "gpu_temp",         id: 0x0203_0000, label: "GPU temp target",       unit: "°C", via_acpi: false, lo: 60, hi: 95 },
    Feat { key: "ac_offset",  attr: "gpu_nv_ac_offset", id: 0x0204_0000, label: "CPU+GPU total offset",  unit: "W",  via_acpi: false, lo: 1,  hi: 150 },
];

/// The KWCN_LIMITS row this machine uses: all four on the 16IRX8. Elsewhere the CPU and GPU temperature limit, where the
/// kernel has no range for them and the firmware's list has a writable one. Mode byte 0 is an assumption there; a value
/// that does not read back plausibly is never written (power_wmae_access).
fn own_limit(attr: &str) -> Option<&'static Feat> {
    KWCN_LIMITS.iter().find(|f| f.attr == attr).filter(|f| crate::machine::kwcn_firmware()
        || matches!(f.key, "cpu_temp" | "gpu_temp") && crate::machine::unread_firmware().is_none() && !kernel_ranged(attr)
            && range_list().and_then(|list| range_in(list, f.id)).is_some())
}

fn kernel_ranged(attr: &str) -> bool { sysfs_read(attr).is_some_and(|r| r.ranged) }

pub fn feat(key: &str) -> Option<&'static Feat> {
    KWCN_LIMITS.iter().find(|f| f.key == key).and_then(|f| own_limit(f.attr))
        .or_else(|| FEATURES.iter().find(|f| f.key == key))
}

/// Every knob of this machine.
fn features() -> Vec<&'static Feat> {
    let mut all: Vec<&'static Feat> = FEATURES.iter().filter_map(|f| feat(f.key)).collect();
    if crate::machine::kwcn_firmware() { all.extend(KWCN_LIMITS.iter().filter(|k| !FEATURES.iter().any(|f| f.key == k.key))); }
    all
}

/// The knobs of device 2: a caller must leave them alone while the dGPU is not usable.
pub fn is_gpu_key(key: &str) -> bool { feat(key).is_some_and(|f| is_gpu(f) || f.attr.starts_with("gpu_")) }

/// Device 2 of the WMAE feature ids: only touched while the dGPU is usable.
fn is_gpu(f: &Feat) -> bool { f.id >> 24 == 2 }

/// PL1 and PL2 on the 16IRX8 (machine::kwcn_firmware) go through WMAE even where the kernel has the attribute: lenovo-wmi-other (Linux 6.18) puts
/// the thermal mode in the id, its DSDT compares the whole id with mode 0. Its reads give 0 and its writes get lost
/// without an error. The kernel's range is right and stays the rule.
///
/// KWCN_LIMITS (own_limit): the kernel's attribute is used once it has a range and a value inside it (Linux 7.1 finds this
/// BIOS's entries); until then it is missing or answers 0, and WMAE has the limit.
pub fn kernel_id_misses(attr: &str) -> bool {
    if own_limit(attr).is_some() { return !sysfs_read(attr).is_some_and(|r| r.ranged && (r.min..=r.max).contains(&r.cur)); }
    matches!(attr, "ppt_pl1_spl" | "ppt_pl2_sppt") && crate::machine::kwcn_firmware()
}

fn owned_by_wmae(f: &Feat) -> bool { f.via_acpi || kernel_id_misses(f.attr) }

/// The three numeric GPU limits implemented by SMCN19WW/20WW WMAE, what own_limit() and allowed_values() open, and PL1 and PL2 on the 16IRX8.
/// A missing kernel range must never make an arbitrary attribute writable.
pub fn gpu_wmae_key(attr: &str) -> Option<&'static str> {
    power_feat(attr, crate::machine::kwcn_firmware()).filter(|f| owned_by_wmae(f)).map(|f| f.key)
}

/// The knob behind a kernel attribute. PL1 tau is one only where the firmware lists its values: elsewhere the kernel's range is the whole rule.
fn power_feat(attr: &str, kwcn: bool) -> Option<&'static Feat> {
    if let Some(f) = own_limit(attr) { return Some(f); }
    FEATURES.iter().find(|f| f.attr == attr && (kwcn || !f.via_acpi || is_gpu(f) || allowed_values(f).is_some()))
}

pub fn zero_firmware_range(min: i64, max: i64) -> bool { min == 0 && max == 0 }

/// Validate the exact kernel attribute before converting legacy sysfs requests
/// to the same WMAE key used by scenes and the Firmware Attributes editor.
pub fn unranged_gpu_path(path: &Path, attr: &str) -> Option<&'static str> {
    let key = gpu_wmae_key(attr)?;
    let dir = attr_dir(attr)?;
    let real = crate::canonical_in_sysfs(&dir.join("current_value"))?;
    if crate::canonical_in_sysfs(path)? != real { return None; }
    if !kernel_id_misses(attr) && !zero_firmware_range(read_i64(&dir.join("min_value"))?, read_i64(&dir.join("max_value"))?) { return None; }
    Some(key)
}

/// Current value of one firmware knob through its owning channel (sysfs, or WMAE for the
/// unranged GPU knobs). Root. The GPU knobs must only be read while the dGPU is usable
/// (`crate::dgpu_usable`): in iGPU-only mode a WMI GPU call can hang in the kernel.
pub fn read_feature(key: &str) -> Result<i64, String> {
    let f = feat(key).ok_or_else(|| format!("unknown knob '{key}'"))?;
    if use_wmae(f) && !acpi_available() { modprobe_acpi_call(); }
    read_value(f)
}

// ── firmware-attributes (sysfs) ─────────────────────────────────────────────

fn attr_dir(attr: &str) -> Option<PathBuf> {
    let rd = std::fs::read_dir(FW_BASE).ok()?;
    for e in rd.flatten() {
        let d = e.path().join("attributes").join(attr);
        if d.join("current_value").is_file() { return Some(d); }
    }
    None
}

fn read_i64(p: &Path) -> Option<i64> { std::fs::read_to_string(p).ok()?.trim().parse().ok() }

struct SysRange { cur: i64, min: i64, max: i64, def: Option<i64>, step: i64, ranged: bool }

fn sysfs_read(attr: &str) -> Option<SysRange> {
    let d = attr_dir(attr)?;
    let cur = read_i64(&d.join("current_value"))?;
    let min = read_i64(&d.join("min_value")).unwrap_or(0);
    let max = read_i64(&d.join("max_value")).unwrap_or(0);
    let step = read_i64(&d.join("scalar_increment")).unwrap_or(0);
    let def = read_i64(&d.join("default_value"));
    Some(SysRange { cur, min, max, def, step, ranged: !zero_firmware_range(min, max) })
}

/// Write a ranged attribute through fwattr-helper's own path — but we are the
/// root helper, so write directly here after re-validating against the live
/// range (never trust the GUI's bounds).
fn sysfs_write(attr: &str, value: i64) -> Result<(), String> {
    let d = attr_dir(attr).ok_or_else(|| format!("{attr}: attribute not present"))?;
    let r = sysfs_read(attr).ok_or_else(|| format!("{attr}: metadata unreadable"))?;
    if value < 1 { return Err(ZERO_REFUSED.into()); }
    if r.ranged {
        if value < r.min || value > r.max {
            return Err(format!("{value} outside firmware range [{}, {}]", r.min, r.max));
        }
        if r.step > 1 && (value - r.min) % r.step != 0 {
            return Err(format!("{value} is not on the firmware's {}-step grid from {}", r.step, r.min));
        }
    } else {
        return Err(format!("{attr}: kernel range is zero; sysfs cannot accept a nonzero value"));
    }
    crate::sysfs_write(&d.join("current_value"), value.to_string().as_bytes())
        .map_err(|e| format!("{attr}: {e}"))
}

// ── acpi_call (WMAE) ────────────────────────────────────────────────────────

fn acpi_available() -> bool { acpi_fake().is_some() || Path::new(ACPI_CALL).exists() }

/// Stand-in for /proc/acpi/call: (expression) -> the module's raw reply.
pub type AcpiFake = fn(&str) -> String;
static ACPI_FAKE: std::sync::Mutex<Option<AcpiFake>> = std::sync::Mutex::new(None);
pub(crate) fn acpi_fake() -> Option<AcpiFake> { *ACPI_FAKE.lock().unwrap_or_else(|e| e.into_inner()) }

/// Virtual hardware test lab only (tests/virtual_lab.rs): every acpi_call of this process goes to
/// `f` instead of the kernel module (None = back to the module). No helper ever sets it.
#[doc(hidden)]
pub fn set_acpi_fake(f: Option<AcpiFake>) { *ACPI_FAKE.lock().unwrap_or_else(|e| e.into_inner()) = f; }

fn modprobe_acpi_call() { crate::modprobe("acpi_call"); }

/// One acpi_call transaction. The module keeps a single global result
/// buffer: two concurrent callers (the GUI's status poll and an apply, or a
/// second tool) can read each other's result. The write→read pair is
/// therefore done under an exclusive flock on the proc file, and the reply
/// is bounded (the module's buffer is small; a runaway read never grows).
pub(crate) fn acpi_raw(expr: &str) -> Result<String, String> {
    // Every write through ACPI passes here (the lighting ones too), but for the fan table's.
    if !acpi_is_read(expr) {
        if let Some(why) = crate::machine::unread_firmware() { return Err(why); }
    }
    acpi_raw_fan_table(expr)
}

/// Without the check above: for Fan_Set_Table only, which has its own (fan_table::write_gate).
pub(crate) fn acpi_raw_fan_table(expr: &str) -> Result<String, String> {
    let r = acpi_raw_inner(expr);
    if !acpi_is_read(expr) {
        crate::wlog::log("acpi", &format!("{expr} -> {}", match &r { Ok(o) => format!("ok {}", o.chars().take(40).collect::<String>()), Err(e) => format!("err {e}") }));
    }
    r
}

/// A call the caller knows to be a pure read: never logged.
pub(crate) fn acpi_raw_read(expr: &str) -> Result<String, String> { acpi_raw_inner(expr) }

// The Lenovo WMI methods live under one ACPI device (\_SB.GZFD on every machine seen so far), but the
// path was hard-coded here while fan_table found its method through the WMI bus. Same discovery now:
// the method blocks with a known GUID are resolved fully (device path + "WM" + object_id); WMAC / WQA6
// use the device those blocks sit under. Anything that cannot be found falls back to the verified path.
const OTHER_METHOD_GUID: &str = "DC2A8805-3A8C-41BA-A6F7-092E0089CD3B";  // LENOVO_OTHER_METHOD
const GAMEZONE_GUID: &str = "887B54E3-DDDC-4B2C-8B88-68A26A8835D0";      // LENOVO_GAMEZONE_DATA
const FALLBACK_DEV: &str = "\\_SB.GZFD";

struct WmiPaths {
    other: String, gamezone: String, dev: String,
    has_other: bool, has_gamezone: bool,
}

fn wmi() -> &'static WmiPaths {
    static P: std::sync::OnceLock<WmiPaths> = std::sync::OnceLock::new();
    P.get_or_init(|| {
        let gz = crate::wmi::wmi_method_path(GAMEZONE_GUID).ok();
        let other = crate::wmi::wmi_method_path(OTHER_METHOD_GUID).ok();
        let dev = gz.as_deref().or(other.as_deref()).and_then(|p| p.rsplit_once('.')).map(|(d, _)| d.to_owned())
            .unwrap_or_else(|| FALLBACK_DEV.to_owned());
        WmiPaths {
            has_other: other.is_some(), has_gamezone: gz.is_some(),
            other: other.unwrap_or_else(|| format!("{dev}.WMAE")),
            gamezone: gz.unwrap_or_else(|| format!("{dev}.WMAA")), dev,
        }
    })
}

/// Pure reads (status polls, WQA6 tune reads, get methods) are not logged.
/// Decided from the parsed call -- `<path> <instance> <method> …` -- not from a text pattern: the fan
/// table read is sent as "0x05" and never matched the old " 0x5" pattern, so it filled writes.log.
fn acpi_is_read(expr: &str) -> bool {
    let mut it = expr.split_whitespace();
    let path = it.next().unwrap_or("");
    let method = it.nth(1).and_then(parse_u64);
    let w = wmi();
    if path.ends_with(".WQA6") { return true; }
    if path == w.other { return method == Some(0x11); }
    if path == w.gamezone {
        return matches!(method, Some(0x0B | 0x0C | 0x14 | 0x15 | 0x17 | 0x18 | 0x1A | 0x1E | 0x1F | 0x28 | 0x29 | 0x2B | 0x2D | 0x2F | 0x30 | 0x31 | 0x32 | 0x37 | 0x38 | 0x3B | 0x3C | 0x3E | 0x3F | 0x40 | 0x43 | 0x44));
    }
    if path.ends_with(".HALS") { return true; }  // VPC2004 status word
    // LENOVO_FAN_METHOD: Fan_Get_FullSpeed, Fan_Get_Table
    path.ends_with(".WMAB") && matches!(method, Some(0x01 | 0x05))
}

fn acpi_raw_inner(expr: &str) -> Result<String, String> {
    use std::io::{Read, Write};
    const MAX_REPLY: u64 = 4096;
    if let Some(fake) = acpi_fake() { return acpi_reply(fake(expr).as_bytes()); }
    {
        let path = expr.split_whitespace().next().unwrap_or("");
        let paths = wmi();
        if (path == paths.other && !paths.has_other) || (path == paths.gamezone && !paths.has_gamezone)
            || ((path.ends_with(".WMAC") || path.ends_with(".WQA6"))
                && (!crate::machine::oc_layout() || paths.dev != FALLBACK_DEV
                    || !crate::wmi::has_wmi_object(path)))
        {
            return Err("this model does not expose a verified interface for this firmware operation".into());
        }
    }
    let f = OpenOptions::new().read(true).write(true).custom_flags(libc::O_CLOEXEC).open(ACPI_CALL)
        .map_err(|e| format!("{ACPI_CALL}: {e}"))?;
    let _lock = crate::FdLock::exclusive(&f).map_err(|e| format!("{ACPI_CALL} lock: {e}"))?;
    (&f).write_all(expr.as_bytes()).map_err(|e| format!("acpi_call write: {e}"))?;
    // One large read(): acpi_call clears its result after the first read, and
    // read_to_end's small probe read loses any reply longer than the probe
    // (buffers such as WQA6 came back empty; short integers happened to fit).
    let mut raw = vec![0u8; MAX_REPLY as usize];
    let n = (&f).read(&mut raw).map_err(|e| format!("acpi_call read: {e}"))?;
    raw.truncate(n);
    acpi_reply(&raw)
}

fn acpi_reply(raw: &[u8]) -> Result<String, String> {
    let out = String::from_utf8_lossy(raw);
    let out = out.trim_matches(char::from(0)).trim().to_owned();
    if out.starts_with("Error") { return Err(format!("acpi_call: {out}")); }
    Ok(out)
}

fn parse_u64(s: &str) -> Option<u64> {
    let s = s.trim();
    if let Some(h) = s.strip_prefix("0x").or_else(|| s.strip_prefix("0X")) { u64::from_str_radix(h, 16).ok() } else { s.parse().ok() }
}

fn wmae_get_expr(path: &str, id: u32) -> String {
    let b = id.to_le_bytes();
    format!("{path} 0x0 0x11 {{0x{:02x}, 0x{:02x}, 0x{:02x}, 0x{:02x}}}", b[0], b[1], b[2], b[3])
}

fn wmae_get(id: u32) -> Result<i64, String> {
    parse_u64(&acpi_raw(&wmae_get_expr(&wmi().other, id))?).map(|v| v as i64).ok_or_else(|| "WMAE get: unparseable".into())
}

/// dGPU temperature as the EC measures it (WMAE GPUCurrentTemperature,
/// 0x05050000). An EC field read: it does not touch the NVIDIA driver, so it
/// neither wakes a suspended GPU nor resets its idle timer. None = the EC has
/// no plausible reading (GPU powered off reads 0). Err = no acpi_call / the
/// firmware does not implement the feature.
pub fn ec_gpu_temp() -> Result<Option<i64>, String> {
    if !acpi_available() { modprobe_acpi_call(); }
    if !acpi_available() { return Err("acpi_call is not loaded (modprobe acpi_call)".into()); }
    let t = wmae_get(0x0505_0000)?;
    Ok((1..=125).contains(&t).then_some(t))
}

/// Fan speeds as the capability interface reports them (names as in
/// LenovoLegionToolkit's CapabilityID): 0x0403000{1,2,4} = CPU / GPU / PCH-or-
/// third fan, 0x04030005 = a second system fan (LLT 2.34: boards with four fans), in RPM. Read only when the firmware's capability list marks the
/// id valid and readable — without a list nothing here is asked for — and only
/// on systems where no hwmon driver already shows the fans (newer kernels read
/// the very same ids in lenovo-wmi-other; asking twice would just load the EC).
pub const EC_FANS: &[(&str, u32)] = &[("cpu", 0x0403_0001), ("gpu", 0x0403_0002), ("pch", 0x0403_0004), ("sys2", 0x0403_0005)];

fn hwmon_has_fans() -> bool {
    std::fs::read_dir("/sys/class/hwmon").into_iter().flatten().flatten().any(|e| {
        std::fs::read_dir(e.path()).into_iter().flatten().flatten().any(|f| {
            let n = f.file_name();
            let n = n.to_string_lossy();
            n.starts_with("fan") && n.ends_with("_input")
        })
    })
}

/// The fan readings worth streaming on this machine (decided once per process).
pub fn ec_fans() -> Vec<(&'static str, u32)> {
    if hwmon_has_fans() { return Vec::new(); }
    EC_FANS.iter().copied().filter(|&(_, id)| cap_usable(id, CAP_GET)).collect()
}

/// {"cpu": rpm, …} — keys only for readings that came back plausible.
pub fn ec_fans_read(fans: &[(&'static str, u32)]) -> serde_json::Map<String, Value> { fans_from(fans, wmae_get) }

/// A failed read, a negative value or one past 20 000 RPM is left out.
fn fans_from(fans: &[(&'static str, u32)], read: impl Fn(u32) -> Result<i64, String>) -> serde_json::Map<String, Value> {
    let mut m = serde_json::Map::new();
    for &(name, id) in fans {
        if let Ok(rpm @ 0..=20_000) = read(id) { m.insert(name.into(), json!(rpm)); }
    }
    m
}

/// Charger adequacy as the firmware judges it (GameZone 62 IsACFitForOC and
/// 47 GetPowerChargeMode, both 1 when the adapter can feed the machine's full
/// power budget — LenovoLegionToolkit's "low wattage charger" test).
/// Some(true) = on AC but the firmware considers the charger too weak.
/// None = on battery, or the firmware does not answer both questions.
pub fn charger_weak() -> Option<bool> {
    let online = std::fs::read_dir("/sys/class/power_supply").ok()?.flatten().any(|e| {
        let rd = |f: &str| std::fs::read_to_string(e.path().join(f)).map(|s| s.trim().to_owned()).unwrap_or_default();
        rd("type") == "Mains" && rd("online") == "1"
    });
    if !online || !acpi_available() { return None; }
    // Offered only where the SmartFan interface exists: both methods belong to it.
    if !wmaa(0x2B, 0).is_ok_and(|v| v > 0) { return None; }
    let (fit, mode) = (wmaa(0x3E, 0).ok()?, wmaa(0x2F, 0).ok()?);
    if fit > 1 || !(1..=2).contains(&mode) { return None; }  // not the documented answers: say nothing
    Some(!(fit == 1 && mode == 1))
}

fn wmae_set_expr(path: &str, id: u32, value: i64) -> String {
    let a = id.to_le_bytes();
    let v = (value as u32).to_le_bytes();
    format!("{path} 0x0 0x12 {{0x{:02x},0x{:02x},0x{:02x},0x{:02x},0x{:02x},0x{:02x},0x{:02x},0x{:02x}}}",
            a[0], a[1], a[2], a[3], v[0], v[1], v[2], v[3])
}

fn wmae_set(id: u32, value: i64) -> Result<(), String> {
    acpi_raw(&wmae_set_expr(&wmi().other, id, value)).map(|_| ())
}

// ── GPU mode (MUX) ──────────────────────────────────────────────────────────
//
// \_SB.GZFD.WMAA = GameZone WMI interface 887B54E3-DDDC-4B2C-8B88-68A26A8835D0.
// From the DSDT of SMCN19WW (and 20WW):
//   0x28 IsSupportGSync  → constant 2
//   0x29 GetGSyncStatus  → EC MSMF bit: 1 = dGPU direct (MUX to NVIDIA), 0 = hybrid
//   0x2A SetGSyncStatus  → only queues SMI 0xCA sub-command 0x26 (1) / 0x25 (0) and
//                          returns 0; MSMF is NOT touched.
// Verified on the 16AFR10H: the SMI request does switch the MUX at the next boot,
// but MSMF keeps describing the *running* mode until then. The firmware exposes
// no readable "pending" value, so the requested mode is remembered here
// (root-owned, tagged with the boot id) and reported as next_boot until the
// reboot happens. Reading MSMF back right after the set — as before — always
// looked like a failure, and the GUI reverted to the running mode.
// WMAE 0x00210000 (EC GMDM) does not select the MUX (tested: GMDM=1 + reboot
// left dGPU mode); it is only reported, raw.

const GZ_GSYNC_SUPPORTED: u8 = 0x28;
const GZ_GSYNC_GET: u8 = 0x29;
const GZ_GSYNC_SET: u8 = 0x2A;
const FEAT_GMDM: u32 = 0x0021_0000;
const PENDING_DIR: &str = "/var/lib/centurion";
const PENDING_FILE: &str = "/var/lib/centurion/gpu-mode-pending.json";

/// The CPU's stock boost clock in MHz as the firmware states it: GameZone
/// GetCpuFrequency (WMAA 60) returns NVS CMSP in both 16-bit halves (5450 on the
/// 16AFR10H, the same as SMBIOS Max Speed). The Fmax trial ceiling is built on
/// it, so it is only read on the verified 16AFR10H firmware.
pub fn cpu_frequency_mhz() -> Option<u32> {
    if !crate::machine::verified_firmware() { return None; }
    if !acpi_available() { modprobe_acpi_call(); }
    let v = wmaa(0x3C, 0).ok()?;
    let (hi, lo) = ((v >> 16) & 0xFFFF, v & 0xFFFF);
    (v >> 32 == 0 && hi == lo).then_some(lo as u32)
}

fn wmaa(method: u8, arg: u64) -> Result<u64, String> {
    let out = acpi_raw(&format!("{} 0x0 0x{method:x} 0x{arg:x}", wmi().gamezone))?;
    parse_u64(&out).ok_or_else(|| format!("WMAA 0x{method:x}: unparseable reply '{out}'"))
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
enum Igpu { Amd, Intel }

/// Integrated display controller visible on the PCI bus (hybrid mode running).
/// Legion/LOQ ship with both AMD and Intel CPUs: checking only for an AMD
/// display function reported every Intel machine in hybrid mode as "dGPU
/// (MUX) only" and pointed the iGPU-only guard at the wrong driver.
fn igpu_present() -> Option<Igpu> {
    std::fs::read_dir("/sys/bus/pci/devices").into_iter().flatten().flatten().find_map(|e| {
        let rd = |f: &str| std::fs::read_to_string(e.path().join(f)).ok().map(|s| s.trim().to_owned());
        if !rd("class").is_some_and(|c| c.starts_with("0x03")) { return None; }
        match rd("vendor").as_deref() { Some("0x1002") => Some(Igpu::Amd), Some("0x8086") => Some(Igpu::Intel), _ => None }
    })
}

/// The iGPU this machine uses in hybrid mode. In dGPU (MUX) mode the iGPU is
/// hidden from the bus, so the CPU vendor decides.
fn igpu_kind() -> Igpu {
    igpu_present().unwrap_or(if crate::tune::cpu_vendor() == crate::tune::Vendor::Intel { Igpu::Intel } else { Igpu::Amd })
}

/// The kernel has (or has loaded) the driver for that iGPU.
fn igpu_driver_available(k: Igpu) -> bool {
    match k {
        Igpu::Amd => crate::tune::kmod_available("amdgpu", "drivers/gpu/drm/amd/amdgpu"),
        Igpu::Intel => crate::tune::kmod_available("i915", "drivers/gpu/drm/i915")
            || crate::tune::kmod_available("xe", "drivers/gpu/drm/xe"),
    }
}

fn igpu_driver_name(k: Igpu) -> &'static str {
    match k { Igpu::Amd => "amdgpu (CONFIG_DRM_AMDGPU)", Igpu::Intel => "i915 or xe (CONFIG_DRM_I915 / CONFIG_DRM_XE)" }
}

fn mode_name(dgpu: bool) -> &'static str { if dgpu { "dgpu" } else { "hybrid" } }

/// Running mode: the PCI bus is authoritative (the iGPU is hidden in dGPU
/// mode); MSMF only when the bus cannot tell.
fn active_is_dgpu() -> bool { igpu_present().is_none() }

/// Mode requested for the next boot during *this* boot, if any.
fn pending_request() -> Option<bool> {
    let v: Value = serde_json::from_str(&crate::read_root_file(PENDING_FILE, 4096)?).ok()?;
    if v["boot_id"].as_str()? != crate::bootguard::boot_id() { return None; }  // a reboot happened: done
    match v["mode"].as_str()? { "dgpu" => Some(true), "hybrid" => Some(false), _ => None }
}

pub fn gpu_mode_status() -> Value {
    if !acpi_available() { modprobe_acpi_call(); }
    let active_dgpu = active_is_dgpu();
    if !acpi_available() {
        return json!({"ok": false, "error": "acpi_call is not loaded (modprobe acpi_call)", "active": mode_name(active_dgpu)});
    }
    let supported = wmaa(GZ_GSYNC_SUPPORTED, 0).map(|v| v == 1).unwrap_or(false);
    let next = pending_request().unwrap_or(active_dgpu);
    json!({
        "ok": true,
        "supported": supported,
        "active": mode_name(active_dgpu),
        "next_boot": mode_name(next),
        "reboot_pending": next != active_dgpu,
        "amdgpu_driver": igpu_driver_available(igpu_kind()),  // key name kept for the GUI: "iGPU driver present"
        "msmf": wmaa(GZ_GSYNC_GET, 0).ok(),
        "gmdm_raw": wmae_get(FEAT_GMDM).ok(),
    })
}

/// `mode`: "hybrid" | "dgpu". Hybrid puts the internal panel on the iGPU, so
/// it is refused when the running kernel has no amdgpu driver (black screen
/// at the next boot) unless `force` is set. Takes effect at the next boot.
pub fn set_gpu_mode(mode: &str, force: bool) -> Value {
    let dgpu = match mode { "dgpu" => true, "hybrid" => false, _ => return json!({"ok": false, "error": "mode must be 'hybrid' or 'dgpu'"}) };
    if !acpi_available() { modprobe_acpi_call(); }
    if !acpi_available() { return json!({"ok": false, "error": "acpi_call is not loaded (modprobe acpi_call)"}); }
    if !wmaa(GZ_GSYNC_SUPPORTED, 0).is_ok_and(|v| v == 1) {
        return json!({"ok": false, "error": "the firmware does not report GPU mode switching support"});
    }
    let kind = igpu_kind();
    if !dgpu && !force && !igpu_driver_available(kind) {
        return json!({"ok": false, "needs_force": true,
            "error": format!("this kernel has no {} driver: in hybrid mode the internal display is driven by the iGPU and would stay black. Build it first.", igpu_driver_name(kind))});
    }
    match wmaa(GZ_GSYNC_SET, dgpu as u64) {
        Ok(0) => {}
        Ok(v) => return json!({"ok": false, "error": format!("the firmware rejected the request (SetGSyncStatus returned {v})")}),
        Err(e) => return json!({"ok": false, "error": e}),
    }
    // Remember the request: the firmware has no readable pending state.
    let rec = json!({"mode": mode_name(dgpu), "boot_id": crate::bootguard::boot_id()});
    let saved = crate::secure_dir(PENDING_DIR)
        .and_then(|_| crate::write_root_file(PENDING_FILE, rec.to_string().as_bytes()));
    let active_dgpu = active_is_dgpu();
    let mut out = json!({"ok": true, "active": mode_name(active_dgpu), "next_boot": mode_name(dgpu),
                         "reboot_pending": dgpu != active_dgpu});
    if let Err(e) = saved { out["note"] = json!(format!("requested, but the pending state could not be recorded ({e}); the menu may show the running mode until reboot")); }
    out
}

// ── platform profile ────────────────────────────────────────────────────────

pub fn platform_profile() -> Option<String> {
    crate::calctx::current_profile()
}
fn in_custom() -> bool { platform_profile().as_deref() == Some("custom") }

/// Runtime-PM state of the NVIDIA dGPU ("active", "suspended", …), if present.
fn dgpu_runtime_status() -> Option<String> {
    let card = crate::dgpu::cards().into_iter().next()?;
    std::fs::read_to_string(card.join("power/runtime_status")).ok().map(|s| s.trim().to_owned())
}

/// nvidia-smi Max/Min Power Limit — advisory only, never a hard limit here.
///
/// Opt-in ({"op":"status","envelope":true}) and skipped while the dGPU is
/// runtime-suspended: nvidia-smi powers the GPU up just to answer, and the
/// plain status poll used to do that on every Firmware Attributes load —
/// including at login, with the app still hidden in the tray. Bounded by a
/// timeout because nvidia-smi can hang on a wedged GPU, and this runs as root
/// inside a pkexec call the GUI is waiting on.
fn nvidia_power_limits() -> Option<(i64, i64, Option<f64>)> {
    const TIMEOUT: std::time::Duration = std::time::Duration::from_secs(5);
    if dgpu_runtime_status().as_deref() == Some("suspended") { return None; }
    let exe = ["/usr/bin/nvidia-smi", "/bin/nvidia-smi", "/opt/bin/nvidia-smi"].iter().find(|p| crate::trusted_path(Path::new(p)))?;
    let output = crate::child_output::capture(Path::new(exe), &["-q", "-d", "POWER"], TIMEOUT, 256 * 1024, 0).ok()?;
    if !output.status?.success() || output.stdout.incomplete { return None; }
    let text=std::str::from_utf8(&output.stdout.bytes).ok()?;
    // Never apply a power envelope from a different card (e.g. an eGPU).
    if text.lines().map(str::trim).filter(|s|s.starts_with("GPU ") &&
        s.split_whitespace().nth(1).is_some_and(|id|id.contains(':'))).count()!=1 {return None}
    parse_power_limits(text)
}

pub fn check_power_attribute(attr: &str, value: i64) -> Result<(),String> {
    let Some(f) = power_feat(attr, crate::machine::kwcn_firmware()) else { return Ok(()) };
    if !(lowest(f)..=f.hi).contains(&value) { return Err(format!("{attr}: outside hardware safety range")); }
    refuse_unlisted(f, value, allowed_values(f).as_deref())?;
    if f.key == "ctgp" {
        if !crate::dgpu_usable() { return Err("NVIDIA dGPU is unavailable".into()); }
        let cap = write_ctgp_cap().ok_or("cannot verify live GPU power limit and no matching verified cache")?;
        if value > cap { return Err(format!("cTGP exceeds GPU budget ({cap} W)")); }
    }
    Ok(())
}

fn parse_power_limits(text: &str) -> Option<(i64, i64, Option<f64>)> {
    // Use the first GPU only. Never fill a missing limit from a second card.
    let mut gpu_seen = false;
    let (mut min, mut max, mut current) = (None, None, None);
    for line in text.lines().map(str::trim) {
        if line.starts_with("GPU ") && line.split_whitespace().nth(1).is_some_and(|id| id.contains(':')) {
            if gpu_seen { break; }
            gpu_seen = true;
        }
        let Some((key, value)) = line.split_once(':') else { continue };
        let field = match key.trim() {
            "Min Power Limit" => &mut min,
            "Max Power Limit" => &mut max,
            "Current Power Limit" => &mut current,
            _ => continue,
        };
        if field.is_none() {
            *field = value.trim().strip_suffix(" W").and_then(|v| v.trim().parse::<f64>().ok())
                .filter(|v| v.is_finite() && *v >= 0.0);
        }
    }
    let (min, max) = (min?, max?);
    if max < min || max <= 0.0 { return None; }
    Some((min as i64, max as i64, current))
}

// ── read one knob (through its owning channel) ──────────────────────────────

/// The value goes through WMAE: always for the unranged GPU knobs, and as a
/// fallback for an attribute that has disappeared from sysfs.
const VERIFIED_FILE: &str = "/var/lib/centurion/wmae-verified.json";

/// This model and BIOS: ties a recorded firmware observation to them. The GUI marks its range cache with the same text (fwattrtab.cpp rangeCacheMachine).
pub fn verify_key() -> String {
    let d = |n: &str| std::fs::read_to_string(format!("/sys/class/dmi/id/{n}")).map(|s| s.trim().to_owned()).unwrap_or_default();
    format!("{}|{}", d("product_name"), d("bios_version"))
}

/// The list `field` of a root-owned record; empty when the file was written on another machine or BIOS.
fn keyed_list(file: &str, field: &str) -> Vec<Value> {
    crate::read_root_file(file, 4096).and_then(|t| serde_json::from_str::<Value>(&t).ok())
        .filter(|v| v["key"].as_str() == Some(verify_key().as_str()))
        .and_then(|v| v[field].as_array().cloned())
        .unwrap_or_default()
}

fn write_keyed_list(file: &str, field: &str, list: Value) {
    let rec = json!({"key": verify_key(), field: list});
    let _ = crate::secure_dir("/var/lib/centurion")
        .and_then(|_| crate::write_root_file(file, rec.to_string().as_bytes()));
}

/// Feature ids whose WMAE read-back matched sysfs on this machine/BIOS.
/// Recorded by the helper itself (root-owned), never taken from the GUI.
fn verified_ids() -> Vec<u32> {
    keyed_list(VERIFIED_FILE, "ids").iter().filter_map(|x| x.as_u64().map(|x| x as u32)).collect()
}

fn record_verified(id: u32) {
    let mut ids = verified_ids();
    if ids.contains(&id) { return; }
    ids.push(id);
    write_keyed_list(VERIFIED_FILE, "ids", json!(ids));
}

fn use_wmae(f: &Feat) -> bool { owned_by_wmae(f) || (f.id != 0 && sysfs_read(f.attr).is_none()) }

fn read_value(f: &Feat) -> Result<i64, String> {
    if use_wmae(f) { wmae_get(f.id) } else {
        sysfs_read(f.attr).map(|r| r.cur).ok_or_else(|| format!("{}: not present", f.attr))
    }
}

/// 0 is not written, except Dynamic Boost where the firmware lists its values (allowed_values): the firmware takes it as "feature off", the kernel then
/// stops exposing the attribute, and only a power-profile reset from Windows
/// brought it back.
const ZERO_REFUSED: &str = "0 is refused: the firmware treats it as \"feature off\" and the attribute disappears from sysfs";
const GPU_OFF: &str = "skipped: the NVIDIA dGPU is off (iGPU-only mode or driver unloaded), its WMI limits are not touched";

fn power_baseline_issue(value: Option<i64>) -> Option<&'static str> {
    match value {
        Some(v) if v > 0 => None,
        Some(0) => Some("zero"),
        Some(_) => Some("invalid"),
        None => Some("unreadable"),
    }
}

fn power_baseline_refusal(keys: &[(&str, Option<i64>, i64)]) -> Option<Value> {
    let results: Vec<_> = keys.iter().filter_map(|&(attr, current, _)| {
        let issue = power_baseline_issue(current)?;
        Some(json!({"what": attr, "ok": false, "baseline_issue": issue,
                    "message": "No usable original value; safe rollback impossible"}))
    }).collect();
    (!results.is_empty()).then(|| json!({
        "ok": false, "state": "original", "written": false, "code": "power_baseline_unavailable",
        "error": "Cannot establish the complete power baseline", "results": results
    }))
}

fn testing_gpu_feature(key: &str) -> Option<&'static Feat> {
    feat(key).filter(|f| f.via_acpi && is_gpu(f))
}

pub(crate) fn testing_gpu_limits() -> Vec<(&'static Feat, i64, i64)> {
    if !acpi_available() || !crate::dgpu_usable() { return Vec::new(); }
    let caps = cached_capabilities().or_else(|| read_capdata00(false));
    FEATURES.iter().filter(|f| f.via_acpi && is_gpu(f) && (
        if caps.as_ref().is_some_and(|list| list.iter().any(|c| c.id == f.id)) {
            power_capability(caps.as_deref(), f.id, false)
        } else { kernel_gpu_power_confirmed(f) }
    )).filter_map(|f| {
        let current = read_value(f).ok()?;
        let max = if f.key == "ctgp" { ctgp_cap()? } else { f.hi };
        (f.lo..=max).contains(&current).then_some((f, current, max))
    }).collect()
}

/// The firmware method's value of one unranged GPU limit, for comparison with sysfs. Read-only: loads
/// no module, and asks the firmware only after support was confirmed.
pub(crate) fn testing_gpu_read(attr: &str) -> Result<i64, &'static str> {
    let f = FEATURES.iter().find(|f| f.via_acpi && is_gpu(f) && f.attr == attr).ok_or("not_applicable")?;
    if !acpi_available() { return Err("acpi_call_missing"); }
    if !crate::dgpu_usable() { return Err("gpu_unavailable"); }
    let caps = cached_capabilities().or_else(|| read_capdata00(false));
    let supported = if caps.as_ref().is_some_and(|list| list.iter().any(|c| c.id == f.id)) {
        cap_usable_in(caps.as_deref(), f.id, CAP_GET)
    } else { kernel_gpu_power_confirmed(f) };
    if !supported { return Err("unsupported"); }
    wmae_get(f.id).map_err(|_| "read_failed")
}

pub(crate) fn testing_gpu_set(key: &str, expected: i64, value: i64) -> Result<(), String> {
    let f = testing_gpu_feature(key).ok_or("Unknown WMAE GPU limit")?;
    let _hardware = crate::calctx::hardware_lock()?;
    let _lock = crate::helper_lock("legion-power-limits")?;
    if !acpi_available() || !crate::dgpu_usable() { return Err("WMAE GPU limit is no longer available".into()); }
    let caps = cached_capabilities().or_else(|| read_capdata00(false));
    let kernel_confirmed = !caps.as_ref().is_some_and(|list| list.iter().any(|c| c.id == f.id))
        && kernel_gpu_power_confirmed(f);
    if !power_capability(caps.as_deref(), f.id, kernel_confirmed) { return Err("Firmware marks this WMAE limit as unavailable for writing".into()); }
    let values = serde_json::Map::from_iter([(f.key.to_owned(), json!(value))]);
    let result = apply_locked(&values, Some(expected), None, false);
    if result["ok"] == true { return Ok(()); }
    let detail = result["results"][0]["message"].as_str().or_else(|| result["error"].as_str());
    Err(detail.unwrap_or("Could not verify WMAE GPU limit").to_owned())
}

fn testing_gpu_access(caps: Option<&[Cap]>, id: u32) -> bool {
    // Older firmware may omit the list. In that case the existing Legion
    // writer still requires a successful read of the fixed feature ID.
    caps.map_or(true, |list| cap_usable_in(Some(list), id, CAP_GET | CAP_SET))
}

// Numeric power attributes are registered by lenovo-wmi-other from CAPDATA01,
// not CAPDATA00. On the mapped 83RU BIOS, use the kernel's positive support
// evidence for those fixed three GPU IDs if CAPDATA00 has no entry. An explicit
// denial in CAPDATA00 is still binding. Never infer support from WMAE alone.
fn power_capability(caps: Option<&[Cap]>, id: u32, kernel_confirmed: bool) -> bool {
    if caps.is_some_and(|list| list.iter().any(|c| c.id == id)) {
        return cap_usable_in(caps, id, CAP_GET | CAP_SET);
    }
    kernel_confirmed
}

fn kernel_gpu_power_confirmed(f: &Feat) -> bool {
    if !f.via_acpi || !crate::machine::verified_firmware() { return false; }
    let Some(dir) = attr_dir(f.attr) else { return false };
    // The kernel creates these tunable attributes after CAPDATA01 support
    // and a successful GetFeatureValue probe. The verified SMCN DSDT has
    // explicit WMAE 0x11/0x12 handlers for all three fixed IDs. Zero bounds
    // block sysfs writes but do not block that firmware method.
    let Some(device) = dir.parent().and_then(|p| p.parent()).and_then(|p| p.file_name()).and_then(|n| n.to_str()) else { return false };
    if !device.starts_with("lenovo-wmi-other-") { return false; }
    if crate::wmi::wmi_node("7A8F5407-CB67-4D6E-B547-39B3BE018154").is_err() { return false; }
    if !wmi().has_other || wmi().other != "\\_SB.GZFD.WMAE" { return false; }
    let (Some(min), Some(max)) = (read_i64(&dir.join("min_value")), read_i64(&dir.join("max_value"))) else { return false };
    let Ok(live) = wmae_get(f.id) else { return false };
    if !(f.lo..=f.hi).contains(&live) { return false; }
    // The zero-range kernel value may be stale. On this mapped BIOS use
    // the actual WMAE value as the baseline and verify every write via WMAE.
    zero_firmware_range(min, max) || read_i64(&dir.join("current_value")) == Some(live)
}

/// Every instance of a data block (its query path and instance count), parsed. None with no instance or more than
/// `max`. One unreadable instance voids the whole list: a feature could then look "not listed" only because its
/// entry failed to parse.
fn wmi_instances<T>((path, n): (String, u32), max: u32, parse: impl Fn(&str) -> Option<T>) -> Option<Vec<T>> {
    if n == 0 || n > max { return None; }
    (0..n).map(|i| parse(&acpi_raw_read(&format!("{path} 0x{i:x}")).ok()?)).collect()
}

/// wmi_instances() of a firmware table by GUID, read through acpi_call.
fn wmi_table<T>(guid: &str, load_module: bool, parse: fn(&str) -> Option<T>) -> Option<Vec<T>> {
    if acpi_fake().is_none() && unsafe { libc::geteuid() } != 0 { return None; }  // a game launch asks for the route as the user
    let block = crate::wmi::wmi_query_path(guid).ok()?;
    if load_module && !acpi_available() { modprobe_acpi_call(); }
    if !acpi_available() { return None; }
    wmi_instances(block, 256, parse)
}

/// LENOVO_DISCRETE_DATA: the values the firmware accepts for a limit it gives no range for, one
/// {u32 id, u32 value} per instance; ids carry the Custom mode (0xFF) in their second byte.
const DISCRETE_GUID: &str = "91433B17-B7B7-4640-BB40-34C67349FBEC";
const DISCRETE_CACHE: &str = "/run/centurion/discrete.json";

fn parse_discrete(reply: &str) -> Option<(u32, i64)> {
    let b = parse_buf(reply.trim());
    let u = |o: usize| b.get(o..o + 4).map(|x| u32::from_le_bytes([x[0], x[1], x[2], x[3]]));
    Some((u(0)?, i64::from(u(4)?)))
}

/// Sorted, without 0 ("feature off", never written). None when the list does not name the feature.
fn allowed_in(list: &[(u32, i64)], id: u32) -> Option<Vec<i64>> {
    let mut v: Vec<i64> = list.iter().filter(|(i, w)| *i == id | 0xFF00 && *w > 0).map(|&(_, w)| w).collect();
    v.sort_unstable();
    v.dedup();
    (!v.is_empty()).then_some(v)
}

/// Static firmware data (it depends on the GPU fitted), so it is read once per boot.
fn discrete_values() -> Option<&'static [(u32, i64)]> {
    static D: std::sync::OnceLock<Option<Vec<(u32, i64)>>> = std::sync::OnceLock::new();
    D.get_or_init(|| {
        let cached = crate::read_root_file(DISCRETE_CACHE, 64 * 1024).and_then(|t| serde_json::from_str::<Vec<(u32, i64)>>(&t).ok());
        if cached.as_ref().is_some_and(|v| !v.is_empty()) { return cached; }
        let list = wmi_table(DISCRETE_GUID, true, parse_discrete)?;
        let _ = crate::secure_dir("/run/centurion").and_then(|_| crate::write_root_file(DISCRETE_CACHE, json!(list).to_string().as_bytes()));
        Some(list)
    }).as_deref()
}

/// The values a limit may take, from the firmware: cTGP, Dynamic Boost and PL1 tau. None where the firmware has no
/// list: the fixed limits apply to the GPU then, and PL1 tau is not written. Not boost_down on the 16IRX8: that BIOS sets
/// EC0.G1PL back to 0 right after writing it. Elsewhere a GPU limit is only asked for while the dGPU is usable, as
/// every other GPU call of a firmware whose tables were not read, and PL1 tau only without a kernel range.
/// A GPU limit takes every watt up to the highest listed value, on every model: the list holds only Lenovo's own steps
/// (a 16AFR10H that lists 80, 90 and 15, 20, 25 W reads back cTGP 99 and Dynamic Boost 1). A firmware that does not keep
/// a value fails the read-back. Dynamic Boost may be 0, at the owner's wish: this list does not need the kernel's
/// attribute, so the way back stays open. PL1 tau takes listed values only: the EC encodes them.
fn allowed_values(f: &Feat) -> Option<Vec<i64>> {
    if !f.via_acpi { return None; }
    let asked = if crate::machine::kwcn_firmware() { f.key != "boost_down" }
        else { crate::machine::unread_firmware().is_none() && if is_gpu(f) { crate::dgpu_usable() } else { !kernel_ranged(f.attr) } };
    let list = allowed_in(asked.then(discrete_values)??, f.id)?;
    if is_gpu(f) { return Some((if f.key == "ctgp" { f.lo } else { 0 }..=f.hi.min(*list.last()?)).collect()); }
    Some(list)
}

/// The lowest value that may be written, and that a write may go back to.
fn lowest(f: &Feat) -> i64 { if allowed_values(f).is_some_and(|list| list.first() == Some(&0)) { 0 } else { f.lo } }

/// LENOVO_CAPABILITY_DATA_01: the range of every limit per thermal mode, six u32 per instance: id (mode in the second
/// byte, 0xFF = Custom), flags (1 supported, 2 readable, 4 writable), default, step, min, max.
const RANGE_GUID: &str = "7A8F5407-CB67-4D6E-B547-39B3BE018154";
const RANGE_CACHE: &str = "/run/centurion/limit-ranges.json";
type RangeRow = [u32; 6];

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
struct FwRange { def: i64, step: i64, min: i64, max: i64 }

fn parse_range(reply: &str) -> Option<RangeRow> {
    let b = parse_buf(reply.trim());
    if b.len() < 24 { return None; }
    Some(std::array::from_fn(|i| u32::from_le_bytes([b[4 * i], b[4 * i + 1], b[4 * i + 2], b[4 * i + 3]])))
}

/// The Custom-mode range of one id. None when it is not listed, not writable, or has no usable bounds.
fn range_in(list: &[RangeRow], id: u32) -> Option<FwRange> {
    let &[_, flags, def, step, min, max] = list.iter().find(|r| r[0] == id | 0xFF00)?;
    let r = FwRange { def: def.into(), step: i64::from(step).max(1), min: min.into(), max: max.into() };
    (flags & 7 == 7 && r.min > 0 && r.max > r.min).then_some(r)
}

/// Read once per boot, like discrete_values(): the list depends on the GPU fitted, so no number of it stands in the code.
fn range_list() -> Option<&'static [RangeRow]> {
    static R: std::sync::OnceLock<Option<Vec<RangeRow>>> = std::sync::OnceLock::new();
    R.get_or_init(|| {
        let cached = crate::read_root_file(RANGE_CACHE, 64 * 1024).and_then(|t| serde_json::from_str::<Vec<RangeRow>>(&t).ok());
        if cached.as_ref().is_some_and(|v| !v.is_empty()) { return cached; }
        let list = wmi_table(RANGE_GUID, true, parse_range)?;
        let _ = crate::secure_dir("/run/centurion").and_then(|_| crate::write_root_file(RANGE_CACHE, json!(list).to_string().as_bytes()));
        Some(list)
    }).as_deref()
}

/// Whether the firmware's range list names this limit in Custom mode and does not mark it readable and writable.
fn firmware_denies(f: &Feat) -> bool {
    range_list().is_some_and(|list| list.iter().any(|r| r[0] == f.id | 0xFF00 && r[1] & 7 != 7))
}

/// The firmware's own range of an own_limit() row. Without one it is never written through WMAE.
fn firmware_range(f: &Feat) -> Option<FwRange> {
    own_limit(f.attr)?;
    range_in(range_list()?, f.id)
}

fn refuse_off_range(f: &Feat, value: i64, range: Option<FwRange>) -> Result<(), String> {
    let r = range.ok_or_else(|| format!("{}: the firmware gives no range for it", f.key))?;
    if !(r.min..=r.max).contains(&value) || (value - r.min) % r.step != 0 {
        return Err(format!("{}: the firmware accepts {}..{} {} in steps of {}", f.key, r.min, r.max, f.unit, r.step));
    }
    Ok(())
}

/// The total offset raises what the adapter has to deliver: only while the firmware calls the adapter full power.
const WEAK_ADAPTER: &str = "only with the full-power adapter connected (the firmware does not confirm one)";
fn needs_full_adapter(f: &Feat) -> bool { own_limit(f.attr).is_some() && f.key == "ac_offset" }

/// A value the firmware does not list is never sent, whatever range the kernel reports.
fn refuse_unlisted(f: &Feat, value: i64, list: Option<&[i64]>) -> Result<(), String> {
    match list {
        Some(list) if !list.contains(&value) => Err(match list {
            [lo, .., hi] if hi - lo == list.len() as i64 - 1 => format!("{}: must be {lo}..{hi} {}", f.key, f.unit),
            _ => format!("{}: the firmware accepts only {list:?} {}", f.key, f.unit),
        }),
        _ => Ok(()),
    }
}

fn power_wmae_access(f: &Feat) -> bool {
    if own_limit(f.attr).is_some() {
        return firmware_range(f).is_some() && (!is_gpu(f) || crate::dgpu_usable()) && wmi().has_other && wmi().other == "\\_SB.GZFD.WMAE"
            && wmae_get(f.id).is_ok_and(|v| (f.lo..=f.hi).contains(&v));
    }
    if kernel_id_misses(f.attr) {
        return sysfs_read(f.attr).is_some_and(|r| r.ranged) && wmi().has_other && wmi().other == "\\_SB.GZFD.WMAE"
            && wmae_get(f.id).is_ok_and(|v| (f.lo..=f.hi).contains(&v));
    }
    let caps = capabilities();
    if f.via_acpi {
        // Do not touch WMI merely to check a capability explicitly listed in
        // CAPDATA00, nor a sleeping/off GPU. For absent records, verify the
        // kernel-exposed CAPDATA01 attribute and readback on the mapped BIOS.
        if caps.is_some_and(|list| list.iter().any(|c| c.id == f.id)) {
            return power_capability(caps, f.id, false);
        }
        // The firmware lists the values of these ids, so its method handles them. No kernel attribute is asked for:
        // lenovo-wmi-other before Linux 7.1 does not find the 16IRX8's entries. An implausible live value
        // is no baseline to roll back to. Where the tables were not read, the firmware's own "not writable" counts.
        if allowed_values(f).is_some() {
            return (crate::machine::kwcn_firmware() || is_gpu(f) && crate::machine::verified_firmware() || !firmware_denies(f)) && (!is_gpu(f) || crate::dgpu_usable()) && wmi().has_other && wmi().other == "\\_SB.GZFD.WMAE"
                && wmae_get(f.id).is_ok_and(|v| (lowest(f)..=f.hi).contains(&v));
        }
        return is_gpu(f) && crate::dgpu_usable() && kernel_gpu_power_confirmed(f);
    }
    testing_gpu_access(caps, f.id)
        && (crate::machine::verified_firmware() || cap_usable(f.id, CAP_GET | CAP_SET))
}

// ── operations ──────────────────────────────────────────────────────────────

pub fn status(want_envelope: bool) -> Value {
    if !acpi_available() { modprobe_acpi_call(); }
    let mut out = json!({
        "ok": true,
        "acpi": acpi_available(),
        "profile": platform_profile(),
        "custom": in_custom(),
    });
    let mut vals = serde_json::Map::new();
    // GPU knobs only while the dGPU is usable (see read_feature): in iGPU-only mode a WMI GPU call
    // can hang in the kernel, and the Firmware tab asks for this status every time it is shown.
    let gpu_ok = crate::dgpu_usable();
    for f in features() {
        if f.key == "pl1_tau" && allowed_values(f).is_none() { continue; }  // shown read-only below
        if f.key == "cpu_cl" && firmware_range(f).is_none() && attr_dir(f.attr).is_none() { continue; }
        let gpu_ok = gpu_ok || !is_gpu(f);
        let sys = sysfs_read(f.attr);
        let via_acpi = owned_by_wmae(f);
        let mut o = json!({"label": f.label, "unit": f.unit, "via_acpi": via_acpi, "attr": f.attr,
                           "present": sys.is_some(), "wmae_fallback": f.id != 0 && sys.is_none()});
        // Cross-check for the GUI: WMAE read-back of a sysfs-backed limit.
        if !via_acpi && f.id != 0 && sys.is_some() && gpu_ok && acpi_available() {
            if let Ok(w) = wmae_get(f.id) {
                o["wmae"] = json!(w);
                if sys.as_ref().map(|r| r.cur) == Some(w) { record_verified(f.id); }
            }
        }
        // Same channel rule as read_value(), reusing the sysfs read above.
        let value = if via_acpi && !gpu_ok { Err(GPU_OFF.to_owned()) }
            else if via_acpi || (f.id != 0 && sys.is_none()) { wmae_get(f.id) } else {
            sys.as_ref().map(|r| r.cur).ok_or_else(|| format!("{}: not present", f.attr))
        };
        match value {
            Ok(v) => { o["value"] = json!(v); }
            Err(e) => { o["error"] = json!(e); }
        }
        // A default, stale sysfs value or NVIDIA's aggregate power limit
        // cannot establish the rollback value of an individual WMAE limit.
        let wmae_channel = via_acpi || (f.id != 0 && sys.is_none());
        let baseline_issue = power_baseline_issue(o["value"].as_i64()).filter(|_| o["value"] != 0 || lowest(f) != 0);
        if wmae_channel && acpi_available() && (!via_acpi || gpu_ok) {
            if let Some(issue) = baseline_issue {
                o["baseline_issue"] = json!(issue);
                o["writable"] = json!(false);
            }
        }
        let gpu_cap = if f.key == "ctgp" && gpu_ok { ctgp_cap() } else { None };
        if via_acpi {
            let within_budget = f.key != "ctgp" || gpu_cap.is_some_and(|cap| cap >= CTGP_MIN);
            let unread = crate::machine::unread_firmware();
            let adapter = !needs_full_adapter(f) || charger_weak() == Some(false);
            let writable = gpu_ok && within_budget && adapter && baseline_issue.is_none() && unread.is_none() && power_wmae_access(f);
            o["writable"] = json!(writable);
            if !writable && o.get("error").is_none() {
                o["error"] = json!(if let Some(why) = &unread { why.as_str() } else if !adapter { WEAK_ADAPTER } else if within_budget { "Firmware write capability or recoverable baseline unavailable" }
                                  else { "Cannot verify live GPU power limit and no usable matching cache" });
            }
        }
        // Range: firmware's when it exposes one, else the feature's GUI hint.
        if let Some(s) = &sys {
            if s.ranged { o["min"] = json!(s.min); o["max"] = json!(s.max); o["step"] = json!(s.step.max(1)); o["ranged"] = json!(true); }
            if let Some(d) = s.def { o["default"] = json!(d); }
        }
        // Without the kernel's attribute, and never wider than the firmware's own list where that is the one written to.
        if let Some(r) = firmware_range(f).filter(|_| via_acpi) {
            o["min"] = json!(r.min); o["max"] = json!(r.max); o["step"] = json!(r.step); o["default"] = json!(r.def); o["ranged"] = json!(true);
        }
        if f.key == "cpu_temp" && crate::machine::kwcn_firmware() {
            // The firmware puts this limit into MSR 0x1A2, which cpu.tcc_offset and Intel Undervolt write as well.
            if let Some(t) = crate::intel_uv::tcc_target().filter(|t| o["value"].as_i64().is_some_and(|v| v != *t)) { o["cpu_holds"] = json!(t); }
        }
        if o.get("ranged").is_none() {
            let hi = if f.key == "ctgp" { gpu_cap.unwrap_or(CTGP_FALLBACK_MAX) } else { f.hi };
            o["min"] = json!(f.lo); o["max"] = json!(hi); o["step"] = json!(1); o["ranged"] = json!(false);
            if let Some(mut list) = allowed_values(f) {
                list.retain(|v| (lowest(f)..=hi).contains(v));
                if let (Some(lo), Some(hi)) = (list.first(), list.last()) { o["min"] = json!(lo); o["max"] = json!(hi); }
                o["allowed"] = json!(list);
            }
        }
        vals.insert(f.key.into(), o);
    }
    // cTGP recommended envelope from nvidia-smi (advisory, opt-in).
    if let Some((minp, maxp, current)) = (want_envelope && dgpu_runtime_status().as_deref() == Some("active")).then(nvidia_power_limits).flatten() {
        let ceil = vals.get("boost_up").and_then(|v| v["value"].as_i64()).unwrap_or(25);
        out["envelope"] = json!({"gpu_current_w": current, "gpu_min_w": minp, "gpu_max_w": maxp, "ctgp_max_w": (maxp - ceil).max(minp), "ctgp_min_w": minp});
    }
    out["values"] = Value::Object(vals);
    // CPU PL1 tau (WMAE 0x01070000), shown read-only: the firmware has it (20-160 s in the steps of Intel's
    // time-window encoding, kept in the EC) but no kernel attribute, and on AMD nothing in the DSDT passes it on,
    // so whether a write would change anything is unknown. A plain EC read; 0 = not on this model.
    if acpi_available() {
        if let Some(v) = wmae_get(0x0107_0000).ok().filter(|v| *v > 0) { out["pl1_tau_s"] = json!(v); }
    }
    if !acpi_available() {
        out["note"] = json!("acpi_call not loaded — the cTGP / boost knobs can't be written (modprobe acpi_call).");
    }
    out
}

/// Apply pre-validated integer values by key. Also used by legacy fwattr-helper requests. Check expected WMAE originals
/// under the same power-limit lease as the actual write.
pub fn apply_with_expected(values: &serde_json::Map<String, Value>, expected: &serde_json::Map<String, Value>) -> Value {
    match crate::helper_lock("legion-power-limits") {
        Ok(_lock) => apply_locked(values, None, Some(expected), false),
        Err(error) => json!({"ok": false, "error": error}),
    }
}

/// Everything `apply_with_expected` checks before its first write, and no write. The GUI asks before it
/// writes the sysfs part of the same batch through fwattr-helper.
pub fn check_with_expected(values: &serde_json::Map<String, Value>, expected: &serde_json::Map<String, Value>) -> Value {
    match crate::helper_lock("legion-power-limits") {
        Ok(_lock) => apply_locked(values, None, Some(expected), true),
        Err(error) => json!({"ok": false, "error": error}),
    }
}

/// A validated request row: the knob, the value, whether it is written through WMAE, and the sysfs value read
/// during validation.
#[derive(Clone, Copy)]
struct Limit<'a> { key: &'a str, f: &'static Feat, v: i64, wmae: bool, cur: Option<i64> }

fn read_limit(f: &Feat, wmae: bool) -> Option<i64> {
    if wmae { wmae_get(f.id).ok() } else { sysfs_read(f.attr).map(|s| s.cur) }
}

/// Every check that needs only this row; nothing is written.
fn check_limit<'a>(key: &'a str, jv: &Value) -> Result<Limit<'a>, String> {
    let f = feat(key).ok_or_else(|| format!("unknown knob '{key}'"))?;
    let v = jv.as_i64().ok_or_else(|| format!("{key}: not an integer"))?;
    if v < 1 && v != lowest(f) { return Err(format!("{}: {ZERO_REFUSED}", f.label)); }
    if is_gpu(f) && !crate::dgpu_usable() { return Err(format!("{}: {GPU_OFF}", f.label)); }
    if needs_full_adapter(f) && charger_weak() != Some(false) { return Err(format!("{}: {WEAK_ADAPTER}", f.label)); }
    // One sysfs read decides the channel (as use_wmae does) and gives the range: every
    // current_value read of a firmware attribute is a WMI call into the EC.
    let via_acpi = owned_by_wmae(f);
    let sys = if via_acpi { None } else { sysfs_read(f.attr) };
    let wmae = via_acpi || (f.id != 0 && sys.is_none());
    if !via_acpi && wmae && !verified_ids().contains(&f.id) {
        return Err(format!("{}: sysfs attribute missing and the WMAE fallback was never verified \
            against it on this machine/BIOS; refusing", f.label));
    }
    if wmae {
        if !power_wmae_access(f) {
            return Err(format!("{key}: firmware write capability unavailable"));
        }
        if via_acpi {
            let list = allowed_values(f);
            refuse_unlisted(f, v, list.as_deref())?;
            let own = own_limit(f.attr).is_some();
            if own { refuse_off_range(f, v, firmware_range(f))?; }
            if let Some(range) = sysfs_read(f.attr).filter(|r| r.ranged) {
                if !(range.min..=range.max).contains(&v) || (range.step > 1 && (v-range.min)%range.step != 0) {
                    return Err(format!("{key}: outside firmware range or step"));
                }
            } else if !own && list.is_none() && !(is_gpu(f) && crate::machine::verified_firmware()) {
                return Err(format!("{key}: model-specific power range unavailable"));
            }
        }
        // No firmware range here; a sanity clamp so a typo can't send
        // something absurd to the EC. cTGP: the GPU's own vBIOS maximum
        // (nvidia-smi Max Power Limit, minus the Dynamic Boost headroom it
        // includes) when the driver can report it — a cTGP above what the
        // board is designed to deliver is never a valid target — else
        // the wide sanity ceiling.
        let cap = if f.key == "ctgp" {
            write_ctgp_cap().ok_or("cannot verify live GPU power limit and no matching verified cache")?.min(f.hi)
        } else { f.hi };
        if v < lowest(f) || v > cap { return Err(format!("{} must be {}..{cap} {}", f.label, lowest(f), f.unit)); }
    } else {
        // Same check sysfs_write() does at write time, done here too so
        // a bad sysfs value rejects the whole request before any WMAE
        // knob (sorted earlier, e.g. ctgp before spl) has been written.
        let r = sys.as_ref().ok_or_else(|| format!("{}: attribute not present", f.attr))?;
        if !r.ranged && !crate::machine::verified_firmware() { return Err(format!("{key}: missing model limits")); }
        let (lo, hi) = if r.ranged { (r.min.max(f.lo), r.max.min(f.hi)) } else { (f.lo, f.hi) };
        if v < lo || v > hi { return Err(format!("{}: {v} outside {lo}..{hi} {}", f.label, f.unit)); }
        if r.ranged && r.step > 1 && (v - r.min) % r.step != 0 {
            return Err(format!("{}: {v} is not on the firmware's {}-step grid from {}", f.label, r.step, r.min));
        }
    }
    Ok(Limit { key, f, v, wmae, cur: sys.map(|r| r.cur) })
}

/// Write one row and read it back. A row that may have reached the hardware is added to `attempted` first.
fn write_limit(l: Limit, original: Option<i64>, expected_wmae: Option<i64>, attempted: &mut Vec<(&'static Feat, bool, Option<i64>)>) -> Result<String, String> {
    let Limit { f, v, wmae, .. } = l;
    if wmae {
        if !acpi_available() { return Err("acpi_call not available".into()); }
        // Preflight: the id must answer a read on this firmware before it is written.
        let before = wmae_get(f.id).map_err(|e| format!("{}: WMAE id not readable on this firmware ({e}); refusing to write", f.label))?;
        if expected_wmae.is_some_and(|expected| expected != before) {
            return Err("WMAE limit changed. Refresh before applying.".into());
        }
        if expected_wmae.is_some() && v == before {
            return Ok(format!("{} = {} {} (WMAE)", f.label, before, f.unit));
        }
        if Some(before)!=original {return Err("WMAE ownership changed".into());}
        attempted.push((f,wmae,original));
        wmae_set(f.id, v)?;
        let mut back = wmae_get(f.id)?;
        if back != v {
            std::thread::sleep(std::time::Duration::from_millis(150));
            back = wmae_get(f.id)?;
        }
        if back != v { return Err(format!("readback {back} ≠ {v}")); }
        Ok(format!("{} = {} {} (WMAE)", f.label, back, f.unit))
    } else {
        attempted.push((f,wmae,original));
        sysfs_write(f.attr, v)?;  // re-validates against the live range at write time
        let back = sysfs_read(f.attr).map(|r| r.cur).ok_or_else(|| format!("{}: not present", f.attr))?;
        if back != v { return Err(format!("readback {back} ≠ {v}")); }
        Ok(format!("{} = {} {}", f.label, back, f.unit))
    }
}

/// Undo the attempted rows, newest first. Returns one row each and whether all of them are back.
fn roll_back(attempted: Vec<(&'static Feat, bool, Option<i64>)>) -> (Vec<Value>, bool) {
    let mut rollback=Vec::new();
    let mut restored=true;
    for (f,wmae,original) in attempted.into_iter().rev() {
        // Every row here was written under our lease: whatever stands there instead of the original (the firmware may
        // have capped the request) or cannot be read is ours to take back.
        if let Some(old)=original.filter(|&old|old>=lowest(f).min(1) && read_limit(f, wmae)!=Some(old)) {
            let _=if wmae {wmae_set(f.id,old)} else {sysfs_write(f.attr,old)};
        }
        let verified=original.is_some() && read_limit(f, wmae)==original;
        restored &= verified;
        rollback.push(json!({"key":f.key,"verified":verified}));
    }
    (rollback, restored)
}

// The Testing path sends an expected value for its single WMAE GPU limit.
fn apply_locked(values: &serde_json::Map<String, Value>, expected_wmae: Option<i64>, expected_map: Option<&serde_json::Map<String, Value>>, check_only: bool) -> Value {
    if !in_custom() { return json!({"ok":false,"error":"Firmware limits require the Custom platform profile"}); }
    let mut results = Vec::new();
    let mut all = true;
    let need_acpi = values.keys().any(|k| feat(k).map(use_wmae).unwrap_or(false));
    if need_acpi && expected_wmae.is_none() && !acpi_available() { modprobe_acpi_call(); }

    // Validate the whole request first: a bad value anywhere means nothing
    // is written, instead of a half-applied set of EC power limits.
    let mut plan: Vec<Limit> = Vec::with_capacity(values.len());
    for (key, jv) in values {
        match check_limit(key, jv) {
            Ok(limit) => plan.push(limit),
            Err(m) => { all = false; results.push(json!({"what": key, "requested": jv, "ok": false, "message": m})); }
        }
    }
    if !all {
        return json!({"ok": false, "results": results, "error": "request rejected; nothing was written"});
    }

    // Keys arrive alphabetically (fppt, spl, sppt): write the CPU limits in firmware-safe order.
    let keys: Vec<(&str, Option<i64>, i64)> = plan.iter()
        .map(|l| (l.f.attr, if l.wmae { wmae_get(l.f.id).ok() } else { l.cur }, l.v)).collect();
    let baseline: Vec<_> = keys.iter().zip(&plan).filter(|(k, l)| k.1 != Some(0) || lowest(l.f) != 0).map(|(k, _)| *k).collect();
    if let Some(refusal) = power_baseline_refusal(&baseline) { return refusal; }
    if let Some(expected) = expected_map {
        for (key, value) in expected {
            let original = feat(key).and_then(|f| keys.iter().find(|(attr, _, _)| *attr == f.attr)).and_then(|(_, old, _)| *old);
            if value.as_i64().is_none() || value.as_i64() != original {
                return json!({"ok":false,"error":format!("{key}: WMAE value changed. Refresh before applying.")});
            }
        }
    }
    if values.contains_key("boost_up") || values.contains_key("boost_down") {
        let effective=|k:&str| values.get(k).and_then(Value::as_i64).or_else(||wmae_get(feat(k)?.id).ok());
        if !matches!((effective("boost_down"),effective("boost_up")),(Some(lo),Some(hi)) if lo<=hi) {
            return json!({"ok":false,"state":"original","error":"Invalid or unavailable Dynamic Boost interval"});
        }
    }
    if check_only { return json!({"ok": true, "written": false}); }
    let order = crate::fw_write_order(&keys);
    let plan: Vec<_> = order.into_iter().map(|i| plan[i]).collect();

    let mut attempted = Vec::new();
    for l in plan {
        let original=keys.iter().find(|(attr,_,_)|*attr==l.f.attr).and_then(|(_,value,_)|*value);
        if read_limit(l.f, l.wmae)!=original || expected_wmae.is_some_and(|expected| Some(expected)!=original) {
            all=false;
            results.push(json!({"what":l.key,"ok":false,"message":"Power limit changed before apply"}));
            break;
        }
        let r = write_limit(l, original, expected_wmae, &mut attempted);
        let failed = r.is_err();
        all &= !failed;
        results.push(match r { Ok(m) => json!({"what": l.key, "ok": true, "message": m}),
                               Err(m) => json!({"what": l.key, "ok": false, "message": m}) });
        if failed { break; }  // never keep writing EC limits after one failed
    }
    let (rollback, restored) = if all { (Vec::new(), true) } else { roll_back(attempted) };
    json!({"ok": all,"rollback":rollback,"rollback_verified":if all {None} else {Some(restored)}, "results": results, "custom": in_custom(),
           "note": if in_custom() { Value::Null } else { json!("Not in the Custom platform profile — the firmware overwrites these on the next profile change.") }})
}

// ── GameZone extras (DSDT of SMCN19/20WW, \_SB.GZFD.WMAA) ──────────────────────
//   0x31 IsSupportOD : 1 only if the panel has Over Drive (PANT bit 1) — the firmware
//                      itself says no on panels without it (e.g. OLED), so we never
//                      offer the toggle there
//   0x32 GetODStatus / 0x33 SetODStatus(0|1): panel GPIO 0x4A + EC 0x7F
//   0x3F IsSupportIGPUMode (3 = supported), 0x40 GetIGPUModeStatus (EC REJF),
//   0x41 SetIGPUModeStatus (EC WEJF): 0 default, 1 iGPU only (dGPU cut off), 2 auto

/// Over Drive through the capability interface (WMAE 0x001A0000) — for models
/// whose GameZone block does not implement IsSupportOD. Not on Legion 7 / Pro 7
/// from Gen 10 on: their firmware lists the capability on panels without it.
const FEAT_OVERDRIVE: u32 = 0x001A_0000;

#[derive(Clone, Copy, PartialEq, Eq)]
enum OdBackend { GameZone, Wmae }

fn od_backend() -> Option<OdBackend> {
    if crate::machine::requires_discovered_wmi() { return None; }
    if crate::machine::overdrive_capability_untrusted(crate::machine::info()) && !wmi().has_gamezone {return None;}
    if wmi().has_gamezone || acpi_fake().is_some() {
        match wmaa(0x31,0) {
            Ok(1)=>return Some(OdBackend::GameZone),
            // Explicitly unsupported or malformed reply takes precedence
            // over the generic capability table (including OLED panels).
            Ok(_)=>return None,
            Err(_)=>{}
        }
    }
    let excluded = crate::machine::overdrive_capability_untrusted(crate::machine::info());
    (!excluded && cap_usable(FEAT_OVERDRIVE, CAP_GET | CAP_SET)).then_some(OdBackend::Wmae)
}

fn od_get(b: OdBackend) -> Option<bool> {
    let v = match b { OdBackend::GameZone => wmaa(0x32, 0).ok()?, OdBackend::Wmae => wmae_get(FEAT_OVERDRIVE).ok()? as u64 };
    (v <= 1).then_some(v == 1)
}

pub fn panel_extras() -> Value {
    if !acpi_available() { modprobe_acpi_call(); }
    if !acpi_available() { return json!({"ok": false, "error": "acpi_call is not loaded"}); }
    let odb = od_backend();
    let od = odb.and_then(od_get);
    let ig_sup = wmaa(0x3F, 0).map(|v| v == 3).unwrap_or(false);
    let ig = if ig_sup { wmaa(0x40, 0).ok().filter(|&v| v <= 2) } else { None };
    json!({"ok": true, "od_supported": od.is_some(), "od": od, "igpu_supported": ig_sup, "igpu_mode": ig})
}

pub fn set_panel_od(on: bool) -> Value {
    if !acpi_available() { modprobe_acpi_call(); }
    let Some(b) = od_backend() else {
        return json!({"ok": false, "error": "this panel has no Over Drive (firmware reports unsupported — e.g. OLED)"});
    };
    if od_get(b).is_none() { return json!({"ok": false, "error": "the firmware does not report an Over Drive state"}); }
    let w = match b { OdBackend::GameZone => wmaa(0x33, on as u64).map(|_| ()), OdBackend::Wmae => wmae_set(FEAT_OVERDRIVE, on as i64) };
    if let Err(e) = w { return json!({"ok": false, "error": e}); }
    match od_get(b) {
        Some(v) if v == on => json!({"ok": true, "od": on}),
        Some(v) => json!({"ok": false, "error": format!("read-back {} after setting Over Drive", v as u8)}),
        None => json!({"ok": false, "error": "Over Drive state unreadable after the write"}),
    }
}

/// GameZone NotifyDGPUStatus (WMAA 0x42; same path as WMAE feature 0x02070000 = the kernel's
/// `dgpu_enable`). Not a passive notice: it sets the EC "dGPU in use" bit (GSTA = 1 for
/// in_use, 0 for idle) and runs \_SB.GZFD.HTPL at once. HTPL acts only while the slot is
/// powered off (PG00._STA = 0, i.e. D3cold or gone) and not in dGPU-direct mode:
///   in use → Bus Check on GPP0.PEGP (the firmware re-attaches a cut-off dGPU);
///   idle   → Eject Request in iGPU-only mode, or in Auto mode on battery.
/// The same HTPL runs on every AC plug/unplug (EC _Q37/_Q38), so an "in use" bit left set
/// keeps Auto mode from cutting the dGPU off on battery. Only offered where the firmware
/// has the iGPU-mode interface (WMAA 0x3F = 3), which this call belongs to.
pub fn notify_dgpu(in_use: bool) -> Result<(), String> {
    if !acpi_available() { modprobe_acpi_call(); }
    if wmaa(0x3F, 0)? != 3 { return Err("no iGPU-mode interface on this firmware".into()); }
    wmaa(0x42, if in_use { 0 } else { 1 }).map(|_| ())
}

pub fn set_igpu_mode(mode: u64, force: bool) -> Value {
    if mode > 2 { return json!({"ok": false, "error": "mode must be 0 (default), 1 (iGPU only) or 2 (auto)"}); }
    // Before the NVIDIA driver is released for a write that acpi_raw() would then refuse.
    if let Some(why) = crate::machine::unread_firmware() { return json!({"ok": false, "error": why}); }
    // iGPU-only cuts the dGPU off. In dGPU (MUX direct) mode the panel hangs on
    // the dGPU, and without amdgpu nothing can drive it: a black screen either
    // way. Same guard as set_gpu_mode, overridable with force.
    if mode == 1 && !force {
        let Some(kind) = igpu_present() else {
            return json!({"ok": false, "needs_force": true,
                "error": "the machine is running in dGPU (MUX direct) mode: the display is on the NVIDIA GPU, and \"iGPU only\" would cut it off. Switch the GPU mode to hybrid and reboot first."});
        };
        if !igpu_driver_available(kind) {
            return json!({"ok": false, "needs_force": true,
                "error": format!("this kernel has no {} driver: with the dGPU cut off nothing could drive the display.", igpu_driver_name(kind))});
        }
    }
    // Support check first: the driver release below must not happen for a request
    // the firmware is going to refuse anyway.
    if !acpi_available() { modprobe_acpi_call(); }
    match wmaa(0x3F, 0) {
        Ok(3) => {}
        Ok(_) => return json!({"ok": false, "error": "iGPU mode not supported by this firmware"}),
        Err(e) => return json!({"ok": false, "error": e}),
    }
    // Both iGPU-only and Auto (on battery) make the EC eject the dGPU's slot. The
    // NVIDIA driver must be gone by then, or its remove hangs holding the PCI lock.
    if mode != 0 && igpu_present().is_some() {
        if let Err(v) = crate::dgpu::release() { return v; }
        // A "dGPU in use" bit left by "Bring NVIDIA back" would make HTPL skip the
        // eject this mode asks for. The driver is gone now, so idle is the truth.
        if let Err(e) = notify_dgpu(false) { crate::wlog::log("wmi", &format!("NotifyDGPUStatus(idle): {e}")); }
    }
    if let Err(e) = wmaa(0x41, mode) { return json!({"ok": false, "error": e}); }
    json!({"ok": true, "igpu_mode": wmaa(0x40, 0).ok()})
}

// ── EC Full Speed ("turbo fan") via WMAE ────────────────────────────────────
//
// WMAE feature 0x04020000 = EC field FNST (byte 0x8B bit 0, right after the
// F9F0..F9FA fan-table bytes). Get 0x11 returns 0/1; set 0x12 writes the bit
// under the firmware's own LFCM mutex. Verified on the 16AFR10H (SMCN19WW):
// 1 → fans 1800/1800/2500 → 5300/5500/7400 RPM within seconds, 0 → back to the
// EC curve. The bit survives reboots (Windows' Full Speed switch is the same
// flag), which is why a kernel without pwm1_enable/legion_laptop could see the
// fans stuck at max and not clear them. Used only when neither sysfs backend
// exists.

const FEAT_FAN_FULLSPEED: u32 = 0x0402_0000;

// Firmware older than the 0x04020000 capability has the same switch as two
// methods of LENOVO_FAN_METHOD (92549549-…, the block the fan table uses):
// WmiMethodId 1 Fan_Get_FullSpeed → boolean, 2 Fan_Set_FullSpeed(boolean).
// LenovoLegionToolkit picks between the two the same way: the capability when
// the firmware lists it, the fan method otherwise.
const FANM_GET_FULLSPEED: u8 = 0x01;
const FANM_SET_FULLSPEED: u8 = 0x02;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum FullSpeedBackend { Wmae, FanMethod }

impl FullSpeedBackend {
    pub fn name(self) -> &'static str { match self { Self::Wmae => "wmae", Self::FanMethod => "fanmethod" } }
}

/// First value of an acpi_call reply that is an integer or a short buffer.
fn first_value(out: &str) -> Option<u64> {
    let t = out.trim();
    if t.starts_with('{') { return parse_buf(t).first().map(|&b| b as u64); }
    parse_u64(t)
}

fn fanm_fullspeed_get() -> Result<bool, String> {
    let m = crate::fan_table::fan_method_path()?;
    let out = acpi_raw_read(&format!("{m} 0 0x{FANM_GET_FULLSPEED:02x} 0"))?;
    match first_value(&out) {
        Some(0) => Ok(false),
        Some(1) => Ok(true),
        _ => Err(format!("Fan_Get_FullSpeed returned '{}'; not a full-speed interface", out.chars().take(40).collect::<String>())),
    }
}

/// Which interface answers on this firmware, with the current state.
///   BIOS family verified with WMAE (SMCN): WMAE, unchanged
///   capability list present: 0x04020000 listed → WMAE, not listed → fan method
///   no list: WMAE as before (the verified path), the fan method only when the
///   WMAE getter does not answer 0/1.
fn fullspeed_probe() -> Result<(FullSpeedBackend, bool), String> {
    if !acpi_available() { modprobe_acpi_call(); }
    if !acpi_available() { return Err("acpi_call is not loaded (modprobe acpi_call)".into()); }
    let wmae = || match wmae_get(FEAT_FAN_FULLSPEED)? {
        0 => Ok(false),
        1 => Ok(true),
        v => Err(format!("WMAE full-speed getter returned {v}; not a Legion FNST interface")),
    };
    // Boards on which the WMAE switch was verified live keep it whatever the list says.
    const WMAE_VERIFIED_BIOS: &[&str] = &["SMCN"];  // Legion Pro 7 16AFR10H
    if WMAE_VERIFIED_BIOS.iter().any(|p| crate::machine::info().bios.prefix.eq_ignore_ascii_case(p)) {
        return wmae().map(|on| (FullSpeedBackend::Wmae, on));
    }
    match capabilities() {
        Some(l) if l.iter().any(|c| c.id == FEAT_FAN_FULLSPEED) => wmae().map(|on| (FullSpeedBackend::Wmae, on)),
        Some(_) => fanm_fullspeed_get().map(|on| (FullSpeedBackend::FanMethod, on)),
        None => match wmae() {
            Ok(on) => Ok((FullSpeedBackend::Wmae, on)),
            Err(e) => fanm_fullspeed_get().map(|on| (FullSpeedBackend::FanMethod, on)).map_err(|e2| format!("{e}; {e2}")),
        },
    }
}

/// Ok(on) when the firmware has an EC full-speed switch this helper can read.
pub fn fan_fullspeed_get() -> Result<bool, String> { fullspeed_probe().map(|(_, on)| on) }

pub fn fan_fullspeed_backend() -> Result<(FullSpeedBackend, bool), String> { fullspeed_probe() }

/// Writes the switch and returns the read-back state.
pub fn fan_fullspeed_set(on: bool) -> Result<bool, String> {
    let (backend, _) = fullspeed_probe()?; // capability check before any write
    match backend {
        FullSpeedBackend::Wmae => wmae_set(FEAT_FAN_FULLSPEED, on as i64)?,
        FullSpeedBackend::FanMethod => {
            let m = crate::fan_table::fan_method_path()?;
            // The WMI argument is a buffer holding the boolean (as Windows passes it).
            acpi_raw(&format!("{m} 0 0x{FANM_SET_FULLSPEED:02x} b{:02x}000000", on as u8))?;
        }
    }
    let (_, now) = fullspeed_probe()?;
    if now != on {
        return Err(format!("EC kept full speed {} after the write{}", if now { "on" } else { "off" },
            if backend == FullSpeedBackend::FanMethod { " (on this firmware the switch only works in the Custom profile)" } else { "" }));
    }
    Ok(now)
}

// ── Capability list (LENOVO_CAPABILITY_DATA_00) ─────────────────────────────
//
// WMI data block 362A3AFE-3D96-4665-8530-96DAD5BB300E: one instance per feature
// the firmware implements, {u32 id, u32 flags, u32 default}. flags as the
// kernel's lenovo-wmi-capdata reads them: bit0 valid, bit1 readable, bit2
// writable. It is the firmware's own answer to "does this machine have feature
// X" — GetFeatureValue on an id the firmware does not know commonly returns 0,
// which looks exactly like "supported, off". Every WMAE feature added for
// other models is therefore offered only when it is listed here.

const CAPDATA00_GUID: &str = "362A3AFE-3D96-4665-8530-96DAD5BB300E";
const CAP_CACHE: &str = "/run/centurion/capdata00.json";
pub const CAP_VALID: u32 = 1;
pub const CAP_GET: u32 = 2;
pub const CAP_SET: u32 = 4;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Cap { pub id: u32, pub flags: u32, pub default: u32 }

/// One instance as acpi_call prints it: a 12-byte buffer, or a 3-integer package.
fn parse_capdata00(reply: &str) -> Option<Cap> {
    let r = reply.trim();
    if r.starts_with('[') {
        let v: Vec<u64> = r.trim_matches(|c| c == '[' || c == ']').split(',').filter_map(|t| parse_u64(t.trim())).collect();
        if v.len() != 3 || v.iter().any(|&x| x > u32::MAX as u64) { return None; }
        return Some(Cap { id: v[0] as u32, flags: v[1] as u32, default: v[2] as u32 });
    }
    if !r.starts_with('{') { return None; }
    let b = parse_buf(r);
    if b.len() < 12 { return None; }
    let u = |o: usize| u32::from_le_bytes([b[o], b[o + 1], b[o + 2], b[o + 3]]);
    Some(Cap { id: u(0), flags: u(4), default: u(8) })
}

fn read_capdata00(load_module: bool) -> Option<Vec<Cap>> {
    let v = wmi_table(CAPDATA00_GUID, load_module, parse_capdata00)?;
    // An all-zero table is a firmware stub, not a list.
    if v.iter().all(|c| c.id == 0) { return None; }
    Some(v)
}

fn cached_capabilities() -> Option<Vec<Cap>> {
    crate::read_root_file(CAP_CACHE, 64 * 1024).and_then(|t| serde_json::from_str::<Value>(&t).ok())
        .and_then(|v| v.as_array().map(|a| a.iter().filter_map(|e| {
            let u = |i: usize| e.get(i).and_then(Value::as_u64).filter(|&x| x <= u32::MAX as u64).map(|x| x as u32);
            Some(Cap { id: u(0)?, flags: u(1)?, default: u(2)? })
        }).collect::<Vec<_>>())).filter(|v| !v.is_empty())
}

/// The firmware's capability list; None when the block is absent or unreadable.
/// Read once per boot (it is static firmware data) and kept in /run.
pub fn capabilities() -> Option<&'static [Cap]> {
    static C: std::sync::OnceLock<Option<Vec<Cap>>> = std::sync::OnceLock::new();
    C.get_or_init(|| {
        if let Some(cached) = cached_capabilities() { return Some(cached); }
        let list = read_capdata00(true)?;
        let j: Vec<Value> = list.iter().map(|c| json!([c.id, c.flags, c.default])).collect();
        let _ = crate::secure_dir("/run/centurion").and_then(|_| crate::write_root_file(CAP_CACHE, Value::Array(j).to_string().as_bytes()));
        Some(list)
    }).as_deref()
}

// WMI data block C3A03776-… (\_SB.WMI4.WQAD on the 16AFR10H): three instances — battery maker,
// hardware id, manufacture date (YYYYMMDD, from EC B1DA). Only the GUID prefix is known; the reply is
// validated instead. Read-only (a data-block query); served by health-reader.
const BATTERY_INFO_GUID: &str = "C3A03776";

/// One instance as acpi_call prints it — "string", {buffer} or integer — as printable text.
fn wmi_text(reply: &str) -> Option<String> {
    let r = reply.trim();
    let s = if let Some(q) = r.strip_prefix('"') {
        q.strip_suffix('"')?.to_owned()
    } else if r.starts_with('{') {
        parse_buf(r).into_iter().take_while(|&b| b != 0).map(char::from).collect()
    } else {
        parse_u64(r)?.to_string()
    };
    let s = s.trim();
    (!s.is_empty() && s.len() <= 64 && s.bytes().all(|b| (0x20..0x7F).contains(&b))).then(|| s.to_owned())
}

/// "YYYYMMDD" (separators allowed) → "YYYY-MM-DD"; anything else → None.
fn mfg_date(s: &str) -> Option<String> {
    let d: String = s.chars().filter(|c| !matches!(c, '-' | '/' | '.')).collect();
    if d.len() != 8 || !d.bytes().all(|b| b.is_ascii_digit()) { return None; }
    let (y, m, day): (u32, u32, u32) = (d[..4].parse().ok()?, d[4..6].parse().ok()?, d[6..].parse().ok()?);
    ((2000..2100).contains(&y) && (1..=12).contains(&m) && (1..=31).contains(&day)).then(|| format!("{y:04}-{m:02}-{day:02}"))
}

/// {"ok", "maker", "hw_id", "mfg_raw", "mfg_date"} (unreadable fields null). Never loads a module:
/// health-reader's polkit action is silent, so acpi_call must already be loaded by the rest of the app.
pub fn battery_info() -> Value {
    let (path, n) = match crate::wmi::wmi_query_path(BATTERY_INFO_GUID) {
        Ok(p) => p,
        Err(e) => return json!({"ok": false, "unsupported": true, "error": format!("battery info WMI block: {e}")}),
    };
    if n < 3 { return json!({"ok": false, "unsupported": true, "error": format!("battery info WMI block has {n} instances, 3 expected")}); }
    if !acpi_available() { return json!({"ok": false, "error": "acpi_call is not loaded"}); }
    let mut f = Vec::new();
    for i in 0..3 {
        match acpi_raw_read(&format!("{path} 0x{i:x}")) {
            Ok(r) => f.push(wmi_text(&r)),
            Err(e) => return json!({"ok": false, "error": e}),
        }
    }
    let date = f[2].as_deref().and_then(mfg_date);
    json!({"ok": true, "maker": f[0], "hw_id": f[1], "mfg_raw": f[2], "mfg_date": date})
}

/// Listed, valid and carrying every bit of `need` (CAP_GET / CAP_SET).
fn cap_usable_in(list: Option<&[Cap]>, id: u32, need: u32) -> bool {
    list.is_some_and(|l| l.iter().any(|c| c.id == id && c.flags & (CAP_VALID | need) == (CAP_VALID | need)))
}
fn cap_usable(id: u32, need: u32) -> bool { cap_usable_in(capabilities(), id, need) }

// ── Firmware on/off switches ────────────────────────────────────────────────
//
// Feature names and ids follow LenovoLegionToolkit (CapabilityID, GameZone
// method names); method numbers are the WmiMethodId values of the Lenovo MOF
// as published in the kernel's Documentation/wmi/devices/lenovo-wmi-*.rst.
// A switch is offered only where the firmware itself reports it.
//
//   WMAE (GetFeatureValue 0x11 / SetFeatureValue 0x12), plain 0/1 EC bits:
//     instant_boot_ac     0x03010001   power on when AC is plugged in
//     instant_boot_usbpd  0x03010002   power on from a USB-PD charger
//     fnq_custom          0x00100000   Custom mode in the Fn+Q cycle
//       (these three were verified live on the 16AFR10H and keep their old
//        rule: offered when the getter answers 0/1)
//     flip_to_start       0x00030000   power on when the lid is opened — only
//       when the capability list carries it; otherwise through the UEFI
//       variable FBSWIF the older firmware keeps it in (see below)
//   GameZone WMAA, each with its own IsSupport… method:
//     super_key_lock   21 IsSupportDisableWinKey / 23 GetWinKeyStatus / 22 SetWinKeyStatus
//     touchpad_lock    24 IsSupportDisableTP     / 26 GetTPStatus     / 25 SetTPStatus
//       (1 = key / touchpad disabled)
//     fan_cooling      12 IsSupportFanCooling    / 20 GetFanCoolingStatus / 13 SetFanCooling
//       (firmware fan-cooling run; its end is signalled by the GameZone "fan cooling
//        finish" event BC72A435-…, so the status may drop back to 0 by itself.
//        SMCN20WW answers 0 = unsupported and has no 13/20 bodies: never offered there)
//   WMAE, values 0 / 2 (not 0 / 1):
//     power_led_sync   0x06040000   power-button light follows the keyboard backlight
//       (LenovoLegionToolkit PowerButtonLedController: 0 = off, 2 = on, confirmed by read-back).
//       Offered only when the capability list marks it readable and writable. Its brightness
//       (LENOVO_LIGHTING_METHOD, lighting id 4) is not offered: the method numbers are unconfirmed.
//   VPC2004 (the ACPI device behind ideapad_laptop), HALS status / SALS command:
//     usb_charge_battery  HALS bit 15, SALS 0x13 on / 0x12 off — "always-on USB"
//       also while the laptop runs on battery. The kernel exposes bits 6/7
//       (usb_charging); this sub-switch only exists next to it.

struct WmaeToggle { key: &'static str, id: u32, verified: bool }
const WMAE_TOGGLES: &[WmaeToggle] = &[
    WmaeToggle { key: "instant_boot_ac", id: 0x0301_0001, verified: true },
    WmaeToggle { key: "instant_boot_usbpd", id: 0x0301_0002, verified: true },
    WmaeToggle { key: "fnq_custom", id: 0x0010_0000, verified: true },
    WmaeToggle { key: "flip_to_start", id: 0x0003_0000, verified: false },
];

struct GzToggle { key: &'static str, sup: u8, get: u8, set: u8 }
const GZ_TOGGLES: &[GzToggle] = &[
    GzToggle { key: "super_key_lock", sup: 0x15, get: 0x17, set: 0x16 },
    GzToggle { key: "touchpad_lock", sup: 0x18, get: 0x1A, set: 0x19 },
    GzToggle { key: "fan_cooling", sup: 0x0C, get: 0x14, set: 0x0D },
];

const KEY_USB_BATTERY: &str = "usb_charge_battery";
const KEY_POWER_LED_SYNC: &str = "power_led_sync";
const FEAT_POWER_LED: u32 = 0x0604_0000;
const POWER_LED_SYNC_ON: i64 = 2;
const KEY_FLIP: &str = "flip_to_start";

/// Switches a write showed this firmware does not really have (the request was
/// accepted and nothing changed). Remembered per machine + BIOS so the option
/// is not offered again.
const UNSUPPORTED_FILE: &str = "/var/lib/centurion/toggle-unsupported.json";

fn unsupported_keys() -> Vec<String> {
    keyed_list(UNSUPPORTED_FILE, "keys").iter().filter_map(|x| x.as_str().map(str::to_owned)).collect()
}

fn record_unsupported(key: &str) {
    let mut keys = unsupported_keys();
    if keys.iter().any(|k| k == key) { return; }
    keys.push(key.to_owned());
    write_keyed_list(UNSUPPORTED_FILE, "keys", json!(keys));
}

fn wmae_toggle_offered(t: &WmaeToggle) -> bool {
    // The 16IRX8's WMAE has no 0x00100000: a set there is accepted and lost, so its own capability list decides.
    let absent = t.key == "fnq_custom" && crate::machine::kwcn_family();
    (t.verified && !absent && !crate::machine::requires_discovered_wmi()) || cap_usable(t.id, CAP_GET | CAP_SET)
}

// VPC2004 --------------------------------------------------------------------

const HALS_USB_SUPPORT: u64 = 1 << 6;
const HALS_USB_STATE: u64 = 1 << 7;
const HALS_USB_BATTERY: u64 = 1 << 15;
const SALS_USB_BATTERY_OFF: u64 = 0x12;
const SALS_USB_BATTERY_ON: u64 = 0x13;

/// ACPI path of the VPC2004 device (\_SB.PCI0.LPC0.EC0.VPC0 on most models).
fn vpc_path() -> Option<String> {
    let mut v: Vec<PathBuf> = std::fs::read_dir("/sys/bus/acpi/devices").ok()?.flatten().map(|e| e.path())
        .filter(|p| p.file_name().is_some_and(|n| n.to_string_lossy().starts_with("VPC2004:"))).collect();
    v.sort();
    v.iter().find_map(|p| crate::wmi::short_acpi_path(&std::fs::read_to_string(p.join("path")).ok()?))
}

fn hals(vpc: &str) -> Result<u64, String> {
    let out = acpi_raw_read(&format!("{vpc}.HALS"))?;
    parse_u64(&out).ok_or_else(|| format!("HALS: unparseable reply '{out}'"))
}

/// Some(on) when the machine has USB charging (HALS bit 6) — the on-battery
/// sub-switch is only meaningful there.
fn usb_battery_get() -> Option<bool> {
    let h = hals(&vpc_path()?).ok()?;
    (h & HALS_USB_SUPPORT != 0).then_some(h & HALS_USB_BATTERY != 0)
}

fn usb_battery_set(on: bool) -> Result<(), String> {
    let vpc = vpc_path().ok_or("no VPC2004 ACPI device on this machine")?;
    let h = hals(&vpc)?;
    if h & HALS_USB_SUPPORT == 0 { return Err("the firmware reports no USB charging support".into()); }
    if on && h & HALS_USB_STATE == 0 {
        return Err("turn on \"USB charging when off\" first: this switch only extends it to battery power".into());
    }
    acpi_raw(&format!("{vpc}.SALS 0x{:x}", if on { SALS_USB_BATTERY_ON } else { SALS_USB_BATTERY_OFF }))?;
    let now = hals(&vpc)? & HALS_USB_BATTERY != 0;
    if now != on {
        record_unsupported(KEY_USB_BATTERY);
        return Err("the firmware accepted the request but kept the old state: this model has no separate on-battery switch (it will not be offered again)".into());
    }
    Ok(())
}

// Flip to start: UEFI variable ----------------------------------------------
//
// Firmware without the 0x00030000 capability keeps the setting in the UEFI
// variable FBSWIF-d743491e-f484-4952-a87d-8d5dd189b70c: 4 data bytes, byte 0 =
// enabled (LenovoLegionToolkit FlipToStartUEFIFeature and LenovoLegionLinux
// flip_to_start agree on name, GUID and layout). Only byte 0 is changed; the
// attribute dword and the other three bytes are written back as read. A
// variable of any other size is left alone.

const FBSWIF_VAR: &str = "/sys/firmware/efi/efivars/FBSWIF-d743491e-f484-4952-a87d-8d5dd189b70c";

fn fbswif_read() -> Option<[u8; 8]> { std::fs::read(FBSWIF_VAR).ok()?.try_into().ok() }

fn fbswif_set(on: bool) -> Result<(), String> {
    let mut v = fbswif_read().ok_or("the FBSWIF variable is missing or not 4 bytes; not touched")?;
    if (v[4] != 0) == on { return Ok(()); }
    v[4] = on as u8;
    crate::wlog::log("efivar", &format!("FBSWIF byte0 = {}", on as u8));
    crate::memory_spd::efivar_write(FBSWIF_VAR, &v)?;
    match fbswif_read() {
        Some(b) if b == v => Ok(()),
        _ => Err("FBSWIF read-back differs after the write".into()),
    }
}

enum FlipBackend { Wmae, Uefi }
fn flip_backend() -> Option<FlipBackend> {
    if cap_usable(0x0003_0000, CAP_GET | CAP_SET) { Some(FlipBackend::Wmae) }
    else if capabilities().map_or(true, |l| !l.iter().any(|c| c.id == 0x0003_0000)) && fbswif_read().is_some() { Some(FlipBackend::Uefi) }
    else { None }
}

// Sub-levels and lights (DSDT of SMCN19WW; the lights also from KWCN54WW, which has no sub-levels) ------
//
//   WMAE 0x001E0200 / 0x001E0300: power sub-level of Balanced / Performance, 0 = the profile's own
//     limits, 1-5 = another CPU power table (the GPU driver is told to read its limits again too).
//     The setter selects the table whatever profile runs and does not touch the EC's profile, so it
//     is only called while GameZone 0x37 reports the matching mode. The capability list carries only
//     0x001E0000 without get/set bits, so it cannot vouch for these ids.
//   LENOVO_LIGHTING_METHOD (WMAF): 1 = get(id) -> {state, level}, 2 = set {id, state, level}.
//     id 0: level 1-3. id 3: state 1 = on, anything else = off (the EC then holds 2).
//     LenovoLegionToolkit calls them the white keyboard backlight and the lid logo.

const LIGHTING_GUID: &str = "8C5B9127-ECD4-4657-980F-851019F99CA5";
const LIGHT_KBD: u8 = 0;
const LIGHT_LOGO: u8 = 3;
const KEY_LOGO: &str = "panel_logo";
const KEY_KBD_WHITE: &str = "kbd_white_level";
const KEY_SUB_LEVEL: &str = "sub_level";

fn mapped_dsdt() -> bool { acpi_fake().is_some() || crate::machine::verified_firmware() }

// LENOVO_LIGHTING_DATA: the lights this machine has, one 7-byte instance each: {id, control, type, states,
// default state, levels, default level}. id 0xFF = not fitted. control 1 = through LENOVO_LIGHTING_METHOD,
// 0 = the keyboard's own (HID) interface. KWCN54WW lists the keyboard as {0, 1, 0, ..} only when it is
// not an RGB one. LenovoLegionToolkit asks for the same (id, control, type) triples.
const LIGHTING_DATA_GUID: &str = "4DD5BD84-15A9-47E2-AD65-CC61A5C62FD0";

/// (id, control, type) of the lights; None when the table is missing or not fully readable.
fn lights_listed() -> Option<Vec<[u8; 3]>> {
    let block = if acpi_fake().is_some() { (format!("{FALLBACK_DEV}.WQA4"), 4) }
                    else { crate::wmi::wmi_query_path(LIGHTING_DATA_GUID).ok()? };
    wmi_instances(block, 32, |reply| match parse_buf(reply)[..] {
        [id, control, kind, ..] => Some([id, control, kind]),
        _ => None,
    })
}

/// Whether to offer a firmware light. The white keyboard backlight needs the table's word, and is never
/// offered on a Legion Pro 7 (all have a per-key RGB keyboard) whatever the table says. For the logo a
/// missing table is no evidence against it on the 16AFR10H, where the switch was read from the DSDT.
fn light_fitted(id: u8, list: Option<&[[u8; 3]]>, series: crate::machine::Series, smcn: bool) -> bool {
    if id == LIGHT_KBD && series == crate::machine::Series::LegionPro7 { return false; }
    list.map_or(id == LIGHT_LOGO && smcn, |l| l.contains(&[id, 1, 0]))
}

fn light_offered(id: u8) -> bool {
    (mapped_dsdt() || crate::machine::kwcn_firmware())
        && light_fitted(id, lights_listed().as_deref(), crate::machine::info().series, mapped_dsdt())
}

fn light_path() -> Result<String, String> {
    if acpi_fake().is_some() { return Ok(format!("{FALLBACK_DEV}.WMAF")); }
    crate::wmi::wmi_method_path(LIGHTING_GUID)
}
/// (state, level) of one light.
fn light_get(id: u8) -> Result<(u8, u8), String> {
    match parse_buf(&acpi_raw_read(&format!("{} 0x0 0x1 0x{id:x}", light_path()?))?)[..] {
        [state, level, ..] => Ok((state, level)),
        _ => Err("unexpected reply from the lighting method".into()),
    }
}
fn light_set(id: u8, state: u8, level: u8) -> Result<(), String> {
    acpi_raw(&format!("{} 0x0 0x2 {{0x{id:02x}, 0x{state:02x}, 0x{level:02x}}}", light_path()?)).map(|_| ())
}
fn logo_get() -> Option<bool> {
    logo_state(light_get(LIGHT_LOGO).ok()?.0, crate::machine::kwcn_firmware())
}
/// KWCN54WW answers 0 for a logo that is off, the 16AFR10H 2.
fn logo_state(state: u8, kwcn: bool) -> Option<bool> {
    match state { 1 => Some(true), 0 if kwcn => Some(false), 2 if !kwcn => Some(false), _ => None }
}
fn logo_set(on: bool) -> Result<(), String> {
    if logo_get().is_none() { return Err(format!("{KEY_LOGO}: the firmware reports no such light")); }
    light_set(LIGHT_LOGO, if on { 1 } else { 2 }, 0)?;
    if logo_get() == Some(on) { return Ok(()); }
    record_unsupported(KEY_LOGO);
    Err("the firmware accepted the request but kept the old state; the switch will not be offered again".into())
}
fn kbd_white_get() -> Option<i64> {
    light_get(LIGHT_KBD).ok().map(|(_, level)| i64::from(level)).filter(|l| (1..=3).contains(l))
}

/// The running profile and its sub-level feature id (only Balanced and Performance have one).
fn sub_level_mode() -> Option<(&'static str, u32)> {
    match wmaa(0x37, 0).ok()? { 2 => Some(("balanced", 0x001E_0200)), 3 => Some(("performance", 0x001E_0300)), _ => None }
}

fn levels_get(hidden: &[String]) -> serde_json::Map<String, Value> {
    let mut m = serde_json::Map::new();
    if mapped_dsdt() {
        // Listed without a value in the other profiles, so the GUI can say why it is off.
        let sub = sub_level_mode().and_then(|(mode, id)| Some((mode, wmae_get(id).ok().filter(|v| (0..=5).contains(v))?)));
        m.insert(KEY_SUB_LEVEL.into(), json!({"min": 0, "max": 5, "mode": sub.map(|s| s.0), "value": sub.map(|s| s.1)}));
    }
    if hidden.iter().any(|h| h == KEY_KBD_WHITE) || !light_offered(LIGHT_KBD) { return m; }
    if let Some(v) = kbd_white_get() {
        m.insert(KEY_KBD_WHITE.into(), json!({"min": 1, "max": 3, "value": v}));
    }
    m
}

/// `mode` (sub-level only): the profile the caller chose the level for.
pub fn level_set(key: &str, value: i64, mode: Option<&str>) -> Value {
    if !acpi_available() { modprobe_acpi_call(); }
    if !acpi_available() { return json!({"ok": false, "error": "acpi_call is not loaded"}); }
    let offered = if key == KEY_KBD_WHITE { light_offered(LIGHT_KBD) } else { mapped_dsdt() };
    if !offered || unsupported_keys().iter().any(|k| k == key) {
        return json!({"ok": false, "error": format!("{key}: not supported by this firmware")});
    }
    let r: Result<(), String> = (|| match key {
        KEY_SUB_LEVEL => {
            if !(0..=5).contains(&value) { return Err("the sub-level must be 0 to 5".into()); }
            let (running, id) = sub_level_mode().ok_or("sub-levels exist only in the Balanced and Performance profiles")?;
            if mode != Some(running) { return Err(format!("the profile is {running} now; nothing was changed")); }
            wmae_set(id, value)?;
            match wmae_get(id)? { v if v == value => Ok(()), v => Err(format!("read-back {v} instead of {value}")) }
        }
        KEY_KBD_WHITE => {
            if !(1..=3).contains(&value) { return Err("the level must be 1 to 3".into()); }
            if kbd_white_get().is_none() { return Err("the firmware reports no such light".into()); }
            light_set(LIGHT_KBD, 0, value as u8)?;
            if kbd_white_get() == Some(value) { return Ok(()); }
            record_unsupported(KEY_KBD_WHITE);
            Err("the firmware accepted the request but kept the old level; it will not be offered again".into())
        }
        _ => Err(format!("unknown level '{key}'")),
    })();
    match r { Ok(()) => json!({"ok": true, "key": key, "value": value}), Err(e) => json!({"ok": false, "error": e}) }
}

/// {"ok":true,"toggles":{key:bool},"levels":{key:{min,max,value}}} — only what this firmware reports.
/// (Kept under the historical name: the Home tab asks with "wmae_toggle".)
pub fn wmae_toggles_get() -> Value {
    if !acpi_available() { modprobe_acpi_call(); }
    let acpi = acpi_available();
    let hidden = unsupported_keys();
    let mut m = serde_json::Map::new();
    let mut put = |k: &str, v: bool| { if !hidden.iter().any(|h| h == k) { m.insert(k.into(), json!(v)); } };
    if acpi {
        for t in WMAE_TOGGLES.iter().filter(|t| t.key != KEY_FLIP && wmae_toggle_offered(t)) {
            if let Ok(v @ (0 | 1)) = wmae_get(t.id) { put(t.key, v == 1); }
        }
        for t in GZ_TOGGLES {
            if !wmaa(t.sup, 0).is_ok_and(|v| v > 0) { continue; }
            if let Ok(v @ (0 | 1)) = wmaa(t.get, 0) { put(t.key, v == 1); }
        }
        if let Some(on) = usb_battery_get() { put(KEY_USB_BATTERY, on); }
        if cap_usable(FEAT_POWER_LED, CAP_GET | CAP_SET) {
            if let Ok(v @ (0 | POWER_LED_SYNC_ON)) = wmae_get(FEAT_POWER_LED) { put(KEY_POWER_LED_SYNC, v != 0); }
        }
        if light_offered(LIGHT_LOGO) { if let Some(on) = logo_get() { put(KEY_LOGO, on); } }
    }
    match flip_backend() {
        Some(FlipBackend::Wmae) if acpi => { if let Ok(v @ (0 | 1)) = wmae_get(0x0003_0000) { put(KEY_FLIP, v == 1); } }
        Some(FlipBackend::Uefi) => { if let Some(v) = fbswif_read() { put(KEY_FLIP, v[4] != 0); } }
        _ => {}
    }
    if !acpi && m.is_empty() { return json!({"ok": false, "error": "acpi_call is not loaded"}); }
    json!({"ok": true, "toggles": m, "levels": if acpi { levels_get(&hidden) } else { Default::default() }})
}

fn wmae_switch(key: &str, id: u32, on: bool) -> Result<(), String> {
    match wmae_get(id) { Ok(0 | 1) => {}, Ok(v) => return Err(format!("{key}: unsupported (getter {v})")), Err(e) => return Err(e) }
    wmae_set(id, on as i64)?;
    match wmae_get(id)? {
        v if (v == 1) == on && v <= 1 => Ok(()),
        v => Err(format!("{key}: read-back {v}")),
    }
}

pub fn wmae_toggle_set(key: &str, on: bool) -> Value {
    if unsupported_keys().iter().any(|k| k == key) {
        return json!({"ok": false, "error": format!("{key}: not supported by this firmware")});
    }
    let need_acpi = key != KEY_FLIP || matches!(flip_backend(), Some(FlipBackend::Wmae));
    if need_acpi && !acpi_available() { modprobe_acpi_call(); }
    if need_acpi && !acpi_available() { return json!({"ok": false, "error": "acpi_call is not loaded"}); }
    let r: Result<(), String> = if key == KEY_FLIP {
        match flip_backend() {
            Some(FlipBackend::Wmae) => wmae_switch(key, 0x0003_0000, on),
            Some(FlipBackend::Uefi) if crate::machine::verified_firmware() => fbswif_set(on),
            Some(FlipBackend::Uefi) => Err("unverified BIOS for persistent Flip to Start".into()),
            None => Err("flip to start is not available on this firmware".into()),
        }
    } else if key == KEY_USB_BATTERY {
        usb_battery_set(on)
    } else if key == KEY_LOGO {
        if light_offered(LIGHT_LOGO) { logo_set(on) } else { Err(format!("{key}: not verified on this firmware")) }
    } else if key == KEY_POWER_LED_SYNC {
        if !cap_usable(FEAT_POWER_LED, CAP_GET | CAP_SET) { Err(format!("{key}: not in this firmware's capability list")) }
        else {
            let want = if on { POWER_LED_SYNC_ON } else { 0 };
            wmae_set(FEAT_POWER_LED, want).and_then(|_| match wmae_get(FEAT_POWER_LED)? {
                v if v == want => Ok(()),
                v => Err(format!("{key}: read-back {v}")),
            })
        }
    } else if let Some(t) = WMAE_TOGGLES.iter().find(|t| t.key == key) {
        if wmae_toggle_offered(t) { wmae_switch(key, t.id, on) } else { Err(format!("{key}: not in this firmware's capability list")) }
    } else if let Some(t) = GZ_TOGGLES.iter().find(|t| t.key == key) {
        (|| {
            if !wmaa(t.sup, 0).is_ok_and(|v| v > 0) { return Err(format!("{key}: the firmware reports it unsupported")); }
            match wmaa(t.get, 0)? { 0 | 1 => {}, v => return Err(format!("{key}: unsupported (getter {v})")) }
            wmaa(t.set, on as u64)?;
            match wmaa(t.get, 0)? {
                v if v <= 1 && (v == 1) == on => Ok(()),
                v => Err(format!("{key}: read-back {v}")),
            }
        })()
    } else {
        Err(format!("unknown toggle '{key}'"))
    };
    match r { Ok(()) => json!({"ok": true, "key": key, "on": on}), Err(e) => json!({"ok": false, "error": e}) }
}

// ── Firmware CPU OC (PBO scalar, boost override, all-core CO) ───────────────
// LENOVO_CPU_METHOD CPU_Set_OC_Data = \_SB.GZFD.WMAC 0x0E {u32 mode, u32 TuneID,
// u32 value}; value is a plain integer, CO sign-magnitude (bit31 = negative).
// Current/min/max come from WQA6(0..2) as IEEE floats at +0x0C/+0x10/+0x14.
// Verified on the 16AFR10H: the store is the BIOS's own (PBO 5 set in setup
// reads back 5.0); values take effect at the next boot. GameZone WMAA 0x38
// GetBIOSOCMode: 0 = OC off in setup (values ignored).
const OC_TUNES: &[(&str, u32)] = &[("pbo_scalar", 0x414D_4401), ("boost_mhz", 0x414D_4402), ("curve_optimizer", 0x414D_4403)];

fn parse_buf(s: &str) -> Vec<u8> {
    s.trim_matches(|c| c == '{' || c == '}').split(',').filter_map(|t| parse_u64(t.trim()).map(|v| v as u8)).collect()
}
fn f32_at(b: &[u8], o: usize) -> Option<f32> { b.get(o..o + 4).map(|x| f32::from_le_bytes([x[0], x[1], x[2], x[3]])) }

pub fn fw_oc_status() -> Value {
    if !acpi_available() { modprobe_acpi_call(); }
    if !acpi_available() { return json!({"ok": false, "error": "acpi_call is not loaded"}); }
    let mode = wmaa(0x38, 0).ok();
    let mut tunes = serde_json::Map::new();
    let mut why = Vec::new();
    for (i, (k, id)) in OC_TUNES.iter().enumerate() {
        if acpi_fake().is_none() && !crate::machine::oc_allowed(k) {continue}
        let raw = match acpi_raw(&format!("{}.WQA6 0x{i:x}", wmi().dev)) { Ok(r) => r, Err(e) => { why.push(format!("{k}: {e}")); continue } };
        let b = parse_buf(&raw);
        if b.len() < 0x18 || u32::from_le_bytes([b[4], b[5], b[6], b[7]]) != *id {
            why.push(format!("{k}: unexpected reply '{}'", raw.chars().take(60).collect::<String>()));
            continue;
        }
        let (cur, min, max) = (f32_at(&b, 0x0C).unwrap(), f32_at(&b, 0x10).unwrap(), f32_at(&b, 0x14).unwrap());
        if [cur,min,max].iter().any(|x| !x.is_finite() || x.fract()!=0.0 || x.abs()>65535.0)
            || min>cur || cur>max {
            why.push(format!("{k}: invalid firmware OC range"));
            continue;
        }
        let cur = if cur == 0.0 { 0.0 } else { cur }; // -0.0 = CO off
        tunes.insert((*k).into(), json!({"value": cur.round() as i64, "min": min.round() as i64, "max": max.round() as i64}));
    }
    if tunes.is_empty() { return json!({"ok": false, "error": format!("firmware has no CPU OC tunes (WQA6): {}", why.join("; "))}); }
    let mut out = json!({"ok": true, "bios_oc_mode": mode, "tunes": tunes, "oc_restored": oc_restored()});
    // Present but null: the firmware answers only on the full-power adapter.
    if mapped_dsdt() { out["cpu_oc"] = json!(cpu_oc_get()); }
    out
}

// CPU overclocking switch, WMAE 0x01080200 (DSDT of SMCN19WW: 0x01080300 and 0x0108FF00 are the same
// switch). Set: SMI 0x0B on / 0x0C off, handled inside the BIOS. Get: 0x11 on, 0x10 off, 0 without the
// full-power adapter. What the BIOS does with it beyond this state is not visible in the DSDT.
const FEAT_CPU_OC: u32 = 0x0108_0200;

fn cpu_oc_get() -> Option<bool> {
    match wmae_get(FEAT_CPU_OC).ok()? { 0x11 => Some(true), 0x10 => Some(false), _ => None }
}

/// "verified": false = accepted, but the firmware still reports the old state.
pub fn set_cpu_oc(on: bool) -> Value {
    if !acpi_available() { modprobe_acpi_call(); }
    if !acpi_available() { return json!({"ok": false, "error": "acpi_call is not loaded"}); }
    if !mapped_dsdt() { return json!({"ok": false, "error": "the CPU overclocking switch is not verified on this firmware"}); }
    match cpu_oc_get() {
        None => return json!({"ok": false, "error": "the firmware answers only while the full-power adapter is connected; nothing was changed"}),
        Some(now) if now == on => return json!({"ok": true, "cpu_oc": on, "changed": false, "verified": true}),
        Some(_) => {}
    }
    if let Err(e) = wmae_set(FEAT_CPU_OC, on as i64) { return json!({"ok": false, "error": e}); }
    let now = cpu_oc_get();
    json!({"ok": true, "cpu_oc": now, "changed": true, "verified": now == Some(on)})
}

/// NVS OCRT on the 16AFR10H: the BIOS sets it to 1 when it restored the CPU OC
/// settings after a failed boot. GameZone 54 (IsRestoreOCValue) reports it and
/// clears it, as Lenovo Vantage does; this plain read leaves it set. None when
/// unknown (other firmware, no acpi_call).
fn oc_restored() -> Option<bool> {
    if acpi_fake().is_none() && !crate::machine::verified_firmware() { return None; }
    match acpi_raw_read("\\OCRT").ok().and_then(|s| parse_u64(&s))? {
        0 => Some(false),
        1 => Some(true),
        _ => None,
    }
}

// ── Read-only firmware data for Device information (16AFR10H DSDT) ─────────

/// Fan limits from WMI block B642801B-… (WQAB): {u32 n, n × fan id, n × max RPM,
/// n × min RPM}. The ids are the EC_FANS ids (1 CPU, 2 GPU, 4 PCH) and the fan
/// table's fan ids. Layout read from the 16AFR10H DSDT: verified firmware only.
pub(crate) fn fan_limits() -> Option<Vec<Value>> {
    if !crate::machine::verified_firmware() { return None; }
    parse_fan_limits(&parse_buf(&acpi_raw_read(&format!("{}.WQAB 0x0", wmi().dev)).ok()?))
}
fn parse_fan_limits(b: &[u8]) -> Option<Vec<Value>> {
    let w: Vec<u32> = b.chunks_exact(4).map(|x| u32::from_le_bytes([x[0], x[1], x[2], x[3]])).collect();
    let n = *w.first()? as usize;
    if n == 0 || n > 8 || w.len() < 1 + 3 * n { return None; }
    let name = |id: u32| EC_FANS.iter().find(|(_, f)| f & 0xFF == id).map(|(k, _)| *k);
    Some((0..n).map(|i| json!({"id": w[1 + i], "name": name(w[1 + i]), "max_rpm": w[1 + n + i], "min_rpm": w[1 + 2 * n + i]})).collect())
}

/// The EC's adapter class, \_SB.PCI0.LPC0.EC0.ACTY: 0 none, 1 SPAC, 2 SLAC,
/// 3 TSAC (the EC bit names). The firmware treats only class 1 as fit for OC
/// (GameZone 62 IsACFitForOC is ACTY == 1); EC0.SEPL limits power on 3, and on
/// 2 unless SILM is set with ADST >= 6. APTS and PDTT are the raw bits GameZone
/// event 0xE9 reports.
fn power_adapter() -> Option<Value> {
    const EC: &str = "\\_SB.PCI0.LPC0.EC0";
    let read = |field: &str| acpi_raw_read(&format!("{EC}.{field}")).ok().and_then(|s| parse_u64(&s));
    Some(json!({"class": read("ACTY")?, "apts": read("APTS"), "pdtt": read("PDTT")}))
}

/// EC battery counters behind LENOVO_OTHER_METHOD 0x13 for id 0x08010002
/// (modes 0x30, 0x50, 0x60, 0x62, 0x3E), under their DSDT field names. Lenovo
/// does not document their units or meaning; they are shown raw.
fn battery_counters() -> Option<Value> {
    let get = |mode: u32| {
        let args: Vec<String> = 0x0801_0002u32.to_le_bytes().iter().chain(mode.to_le_bytes().iter())
            .map(|x| format!("0x{x:02x}")).collect();
        acpi_raw_read(&format!("{} 0x0 0x13 {{{}}}", wmi().other, args.join(", "))).ok().map(|r| parse_buf(&r))
    };
    parse_battery_counters([get(0x30), get(0x50), get(0x60), get(0x62), get(0x3E)])
}
fn parse_battery_counters(r: [Option<Vec<u8>>; 5]) -> Option<Value> {
    let word = |b: &[u8], o: usize| b.get(o..o + 2).map(|x| u64::from(u16::from_le_bytes([x[0], x[1]])));
    let dword = |b: &[u8], o: usize| b.get(o..o + 4).map(|x| u64::from(u32::from_le_bytes([x[0], x[1], x[2], x[3]])));
    let mut m = serde_json::Map::new();
    let mut put = |k: &str, v: Option<u64>| if let Some(v) = v { m.insert(k.into(), json!(v)); };
    let [es30, es50, es60, es62, es3e] = r;
    if let Some(b) = es30 { for (i, k) in ["TTCG", "TTRT", "HVTM", "HTTM", "HIHV"].iter().enumerate() { put(k, word(&b, 4 + 2 * i)); } }
    if let Some(b) = es50 { put("NTCG", b.get(4).map(|&x| u64::from(x))); }
    if let Some(b) = es60.filter(|b| dword(b, 0) == Some(8)) {
        for (i, k) in ["BBA1", "BBB1", "BBC1", "BBD1", "BBE1", "BBF1", "BBG1", "BBH1"].iter().enumerate() { put(k, dword(&b, 4 + 4 * i)); }
    }
    if let Some(b) = es62.filter(|b| dword(b, 0) == Some(4)) {
        for (i, k) in ["BB61", "BB62", "BB63", "BB64"].iter().enumerate() { put(k, dword(&b, 4 + 4 * i)); }
    }
    if let Some(w) = es3e.and_then(|b| word(&b, 4)) { put("BTSB", Some(w >> 13)); put("LSSP", Some(w & 0x1FFF)); }
    (!m.is_empty()).then_some(Value::Object(m))
}

fn fw_oc_write(id: u32, value: i64) -> Result<(), String> {
    if acpi_fake().is_none() && !OC_TUNES.iter().any(|(key,n)|*n==id && crate::machine::oc_allowed(key)) {
        return Err("CPU OC field not qualified on this BIOS".into())
    }
    let raw: u32 = if value < 0 { 0x8000_0000 | value.unsigned_abs() as u32 } else { value as u32 };
    let mut b = Vec::with_capacity(12);
    b.extend_from_slice(&0x11u32.to_le_bytes());
    b.extend_from_slice(&id.to_le_bytes());
    b.extend_from_slice(&raw.to_le_bytes());
    let hex: String = b.iter().map(|x| format!("{x:02X}")).collect();
    acpi_raw(&format!("{}.WMAC 0x0 0x0E b{hex}", wmi().dev)).map(|_| ())
}
fn fw_oc_read(key: &str) -> Option<i64> {
    fw_oc_status().get("tunes").and_then(|t| t.get(key)).and_then(|t| t["value"].as_i64())
}

/// One tune with a per-field record: value before, write result, read-back and
/// rollback result. A failed WMAC call does not prove the firmware is unchanged,
/// so after any failure the value is re-read and, if it differs from `before`,
/// written back and verified. `state` = original | requested | unknown.
pub fn set_fw_oc(key: &str, value: i64) -> Value {
    let Some(&(_, id)) = OC_TUNES.iter().find(|(k, _)| *k == key) else { return json!({"ok": false, "key": key, "state": "original", "error": format!("unknown tune '{key}'")}) };
    let st = fw_oc_status();
    let Some(t) = st.get("tunes").and_then(|t| t.get(key)) else { return json!({"ok": false, "key": key, "state": "original", "error": format!("{key} not reported by firmware")}) };
    let (lo, hi) = (t["min"].as_i64().unwrap_or(0), t["max"].as_i64().unwrap_or(0));
    let before = t["value"].as_i64();
    if value < lo || value > hi { return json!({"ok": false, "key": key, "before": before, "state": "original", "error": format!("{key}: {value} outside {lo}..{hi}")}); }
    if before == Some(value) { return json!({"ok": true, "key": key, "before": before, "value": value, "changed": false, "reboot_required": false}); }
    let w = fw_oc_write(id, value);
    let got = fw_oc_read(key);
    if w.is_ok() && got == Some(value) {
        return json!({"ok": true, "key": key, "before": before, "write": "ok", "readback": got, "value": value, "changed": true, "reboot_required": true});
    }
    // Failed or unverified: find out what the firmware actually holds and put it back.
    let (rollback, after) = if got == before && got.is_some() { ("not needed".to_string(), got) } else if let Some(b0) = before {
        let r = fw_oc_write(id, b0);
        let again = fw_oc_read(key);
        (if r.is_ok() && again == Some(b0) { "ok".to_string() } else { format!("failed: {}", r.err().unwrap_or_else(|| format!("read-back {again:?}"))) }, again)
    } else { ("failed: no original value".to_string(), got) };
    let state = if after == before && after.is_some() { "original" } else if after == Some(value) { "requested" } else { "unknown" };
    let werr = w.err();
    json!({"ok": false, "key": key, "before": before, "requested": value,
           "write": werr.clone().map_or("ok".to_string(), |e| format!("error: {e}")),
           "readback": got, "rollback": rollback, "after": after, "state": state,
           "error": match werr { Some(e) => format!("{key}: write failed ({e}); firmware now {state}"), None => format!("{key}: read-back {got:?}, expected {value}; firmware now {state}") },
           "reboot_required": state != "original"})
}

/// Logs the BIOS-side state (profile + firmware OC tunes + BIOS OC mode) so a
/// change between boot, writes and shutdown shows up in writes.log.
pub fn log_state(tag: &str) {
    if !acpi_available() { modprobe_acpi_call(); }
    let s = format!("profile={:?} fw_oc={}", platform_profile(), fw_oc_status());
    crate::wlog::log(tag, &s);
}

// ── Device report ───────────────────────────────────────────────────────────
// What the firmware says about itself, for the "Device information" dialog and
// for bug reports from other models: nothing here writes.

fn cap_name(id: u32) -> Option<&'static str> {
    // Per-mode ids (0x0101FF00 = "CPU short-term limit, Custom mode") share one name.
    let base = if matches!(id >> 24, 0x01 | 0x02) { id & 0xFFFF_0000 } else { id };
    Some(match base {
        0x0001_0000 => "iGPU mode", 0x0003_0000 => "Flip to start", 0x0004_0000 => "NVIDIA Advanced Optimus (DDS)",
        0x0005_0001 => "AMD SmartShift", 0x0005_0002 => "AMD skin temperature tracking",
        0x0007_0000 => "Supported power modes", 0x0009_0000 => "Legion Zone interface version",
        0x000A_0000 => "Auto refresh-rate switching", 0x000E_0000 => "Lenovo AI chip", 0x000F_0000 => "iGPU mode change status",
        0x0010_0000 => "Custom mode in Fn+Q", 0x001A_0000 => "Panel Over Drive",
        0x0604_0000 => "Power button light (keyboard sync)",
        0x001E_0200 => "Balanced sub-level (1-5)", 0x001E_0300 => "Performance sub-level (1-5)",
        0x0027_0000 => "Keyboard id",
        0x0101_0000 => "CPU short-term power limit", 0x0102_0000 => "CPU long-term power limit",
        0x0103_0000 => "CPU peak power limit", 0x0104_0000 => "CPU temperature limit",
        0x0105_0000 => "APU sPPT power limit", 0x0106_0000 => "CPU cross-loading power limit",
        0x0107_0000 => "CPU PL1 tau", 0x0108_0000 => "CPU overclocking enable",
        0x0201_0000 => "GPU power boost", 0x0202_0000 => "GPU configurable TGP", 0x0203_0000 => "GPU temperature limit",
        0x0204_0000 => "GPU total power target offset (AC)", 0x0205_0000 => "GPU base power limit",
        0x020A_0000 => "GPU base TGP", 0x0207_0000 => "GPU status", 0x0208_0000 => "Re-evaluate power budgets",
        0x0209_0000 => "GPU device id", 0x020B_0000 => "GPU to CPU dynamic boost",
        0x0301_0001 => "Instant boot (AC)", 0x0301_0002 => "Instant boot (USB-PD)",
        0x0402_0000 => "Fan full speed", 0x0403_0001 => "CPU fan speed", 0x0403_0002 => "GPU fan speed", 0x0403_0004 => "PCH fan speed",
        0x0403_0005 => "Extra system fan speed",
        0x0501_0000 => "PCH temperature", 0x0504_0000 => "CPU temperature", 0x0505_0000 => "GPU temperature",
        _ => return None,
    })
}

/// Bits of the "supported power modes" capability (0x00070000).
fn power_modes(v: u64) -> Vec<&'static str> {
    [(0, "quiet"), (1, "balanced"), (2, "performance"), (4, "extreme"), (16, "custom")].iter()
        .filter(|&&(b, _)| v >> b & 1 == 1).map(|&(_, n)| n).collect()
}

/// GameZone 68 GetDGPUHWId: a string (SMCN20WW: ToString(DGPT)), e.g. a PCI hardware id.
fn dgpu_hwid() -> Option<String> {
    let out = acpi_raw(&format!("{} 0x0 0x44 0x0", wmi().gamezone)).ok()?;
    let s: String = out.trim().trim_matches('"').chars().filter(|c| !c.is_control()).collect();
    let s = s.trim().to_owned();
    (!s.is_empty() && !s.starts_with("0x") && !s.starts_with("Error") && s.chars().all(|c| c.is_ascii_graphic() || c == ' ')).then_some(s)
}

pub fn device_report() -> Value {
    if !acpi_available() { modprobe_acpi_call(); }
    let mi = crate::machine::info();
    let mut out = json!({
        "ok": true,
        "model": mi.model, "machine_type": mi.machine_type, "series": mi.series.name(), "generation": mi.generation,
        "bios": std::fs::read_to_string("/sys/class/dmi/id/bios_version").map(|s| s.trim().to_owned()).unwrap_or_default(),
        "acpi_call": acpi_available(),
    });
    let wmi_blocks: Vec<&str> = [("887B54E3-DDDC-4B2C-8B88-68A26A8835D0", "GameZone"), (OTHER_METHOD_GUID, "Other method (capabilities)"),
        ("92549549-4BDE-4F06-AC04-CE8BF898DBAA", "Fan method"), (CAPDATA00_GUID, "Capability data 00"),
        ("7A8F5407-CB67-4D6E-B547-39B3BE018154", "Capability data 01"), ("14AFD777-106F-4C9B-B334-D388DC7809BE", "CPU method"),
        ("DA7547F1-824D-405F-BE79-D9903E29CED7", "GPU method"), ("8C5B9127-ECD4-4657-980F-851019F99CA5", "Lighting method")]
        .iter().filter(|(g, _)| crate::wmi::wmi_node(g).is_ok()).map(|&(_, n)| n).collect();
    out["wmi"] = json!(wmi_blocks);
    out["vpc2004"] = json!(vpc_path());
    if let Some(min) = crate::machine::custom_mode_needs_bios(&mi.bios) {
        out["note"] = json!(format!("Custom mode needs BIOS {}{min} or newer on this board", mi.bios.prefix));
    }
    if let Some(why) = crate::machine::unread_firmware() { out["note"] = json!(why); }
    if let Some(why) = crate::machine::rgb_firmware_controlled(mi) {
        out["lighting_note"] = json!(why);
    }
    if !acpi_available() { return out; }
    if wmi_blocks.contains(&"GameZone") {
        out["smartfan_version"] = json!(wmaa(0x2B, 0).ok());
        out["thermal_mode"] = json!(wmaa(0x37, 0).ok());
        // Read-only GameZone getters (kernel lenovo-wmi-gamezone MOF). Plain value
        // returns on SMCN20WW; the 32-bit pairs carry two 16-bit halves (hi, lo).
        let pair = |m: u8| wmaa(m, 0).ok().map(|v| json!([(v >> 16) & 0xFFFF, v & 0xFFFF]));
        out["gamezone_version"] = json!(wmaa(0x0B, 0).ok());          // 11 GetVersion
        out["hwinfo_version"] = json!(wmaa(0x3B, 0).ok());            // 59 GetHardwareInfoSupportVersion
        out["product_info"] = json!(wmaa(0x30, 0).ok());              // 48 GetProductInfo
        out["keyboard_features"] = json!(wmaa(0x1E, 0).ok().map(|v| format!("0x{v:X}")));  // 30
        out["memory_oc_info"] = json!(pair(0x1F));                    // 31 GetMemoryOCInfo
        out["cpu_frequency"] = json!(pair(0x3C));                     // 60 GetCpuFrequency (MHz)
        out["fan_cooling_support"] = json!(wmaa(0x0C, 0).ok());       // 12 IsSupportFanCooling
        out["y_log_changed"] = json!(wmaa(0x43, 0).ok());             // 67 IsChangedYLog
        out["dgpu_hwid"] = json!(dgpu_hwid());                        // 68 GetDGPUHWId
    }
    // Paths and layouts read from the 16AFR10H DSDT; elsewhere they may mean something else.
    if crate::machine::verified_firmware() {
        out["oc_restored"] = json!(oc_restored());
        out["power_adapter"] = json!(power_adapter());
        out["fan_limits"] = json!(fan_limits());
        out["battery_counters"] = json!(battery_counters());
    }
    if let Some(caps) = capabilities() {
        if cap_usable_in(Some(caps), 0x0007_0000, CAP_GET) {
            if let Ok(v) = wmae_get(0x0007_0000) { out["power_modes"] = json!(power_modes(v as u64)); }
        }
        if cap_usable_in(Some(caps), 0x0009_0000, CAP_GET) { out["legion_zone_version"] = json!(wmae_get(0x0009_0000).ok()); }
        out["capabilities"] = Value::Array(caps.iter().map(|c| json!({
            "id": format!("0x{:08X}", c.id), "name": cap_name(c.id), "valid": c.flags & CAP_VALID != 0,
            "get": c.flags & CAP_GET != 0, "set": c.flags & CAP_SET != 0, "default": c.default,
        })).collect());
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_range_counts_only_where_the_firmware_lets_it_be_written() {
        let row = |id: u32, flags: u32, def: u32, step: u32, min: u32, max: u32| [id, flags, def, step, min, max];
        let id = 0x0104_0000;
        let of = |r: RangeRow| range_in(&[r], id).map(|r| (r.min, r.max, r.step, r.def));
        assert_eq!(of(row(id | 0xFF00, 7, 100, 1, 85, 100)), Some((85, 100, 1, 100)));
        assert_eq!(of(row(id | 0xFF00, 7, 100, 0, 85, 100)), Some((85, 100, 1, 100)), "no step is a step of one");
        assert_eq!(of(row(id | 0x0200, 7, 100, 1, 85, 100)), None, "another profile's row");
        assert_eq!(of(row(id | 0xFF00, 3, 100, 1, 85, 100)), None, "read only");
        assert_eq!(of(row(id | 0xFF00, 7, 0, 0, 0, 0)), None);
        assert_eq!(parse_range("{0x00, 0xff}"), None);
    }

    #[test]
    fn power_baseline_refuses_the_entire_batch_if_any_original_is_unusable() {
        let baseline = [("gpu_nv_ctgp", Some(80), 90), ("gpu_nv_ppab", Some(20), 25)];
        assert!(power_baseline_refusal(&baseline).is_none());
        for (value, issue) in [(Some(0), "zero"), (Some(-1), "invalid"), (None, "unreadable")] {
            let mut batch = baseline;
            batch[1].1 = value;
            let refused = power_baseline_refusal(&batch).unwrap();
            assert_eq!(refused["written"], false);
            assert_eq!(refused["state"], "original");
            assert_eq!(refused["code"], "power_baseline_unavailable");
            let results = refused["results"].as_array().unwrap();
            assert_eq!(results.len(), 1);
            assert_eq!(results[0]["what"], "gpu_nv_ppab");
            assert_eq!(results[0]["baseline_issue"], issue);
        }
    }
    #[test]
    fn fan_limits_from_wqab() {
        // \_SB.GZFD.WQAB 0x0 on a 16AFR10H (SMCN19WW).
        let words = [3u32, 1, 2, 4, 5200, 5400, 6500, 1700, 1700, 1500];
        let b: Vec<u8> = words.iter().flat_map(|w| w.to_le_bytes()).collect();
        let r = parse_fan_limits(&b).unwrap();
        assert_eq!(r.len(), 3);
        assert_eq!(r[0], json!({"id": 1, "name": "cpu", "max_rpm": 5200, "min_rpm": 1700}));
        assert_eq!(r[2], json!({"id": 4, "name": "pch", "max_rpm": 6500, "min_rpm": 1500}));
        assert!(parse_fan_limits(&b[..36]).is_none());
        assert!(parse_fan_limits(&[0; 40]).is_none());
        assert!(parse_fan_limits(&[]).is_none());
    }

    #[test]
    fn battery_counters_follow_the_dsdt_layout() {
        let es30 = vec![3, 0, 0, 0, 0x10, 0, 0x20, 0, 0x30, 0, 0x40, 0, 0x50, 0, 0, 0];
        let mut es60 = 8u32.to_le_bytes().to_vec();
        for v in 1..=8u32 { es60.extend(v.to_le_bytes()); }
        let es3e = vec![1, 0, 0, 0, 0x05, 0x40, 0, 0];  // (BTSB 2 << 13) | LSSP 5
        let r = parse_battery_counters([Some(es30), Some(vec![1, 0, 0, 0, 7, 0, 0, 0]), Some(es60), Some(vec![0; 20]), Some(es3e)]).unwrap();
        assert_eq!(r["TTCG"], 0x10);
        assert_eq!(r["HIHV"], 0x50);
        assert_eq!(r["NTCG"], 7);
        assert_eq!(r["BBA1"], 1);
        assert_eq!(r["BBH1"], 8);
        assert!(r.get("BB61").is_none(), "a reply without its count is not parsed");
        assert_eq!((r["BTSB"].as_u64(), r["LSSP"].as_u64()), (Some(2), Some(5)));
        assert!(parse_battery_counters([None, None, None, None, None]).is_none());
    }

    #[test]
    fn kernel_74_zero_bounds_route_only_the_confirmed_gpu_attributes() {
        assert!(zero_firmware_range(0, 0));
        assert!(!zero_firmware_range(0, 25));
        assert!(!zero_firmware_range(50, 140));
        let path = "\\_SB.GZFD.WMAE";
        for (attr, key, id, value, get_tail, set_tail) in [
            ("gpu_nv_ctgp", "ctgp", 0x0202_0000, 135, "{0x00, 0x00, 0x02, 0x02}", "{0x00,0x00,0x02,0x02,0x87,0x00,0x00,0x00}"),
            ("gpu_nv_ppab", "boost_up", 0x0201_0000, 15, "{0x00, 0x00, 0x01, 0x02}", "{0x00,0x00,0x01,0x02,0x0f,0x00,0x00,0x00}"),
            ("gpu_nv_cpu_boost", "boost_down", 0x020b_0000, 1, "{0x00, 0x00, 0x0b, 0x02}", "{0x00,0x00,0x0b,0x02,0x01,0x00,0x00,0x00}"),
        ] {
            assert_eq!(gpu_wmae_key(attr), Some(key));
            assert_eq!(feat(key).unwrap().id, id);
            assert_eq!(wmae_get_expr(path, id), format!("{path} 0x0 0x11 {get_tail}"));
            assert_eq!(wmae_set_expr(path, id, value), format!("{path} 0x0 0x12 {set_tail}"));
        }
        assert_eq!(gpu_wmae_key("ppt_pl1_spl"), None);
        assert_eq!(gpu_wmae_key("ppt_pl1_tau"), None, "only on the BIOS that lists its values");
        assert_eq!(gpu_wmae_key("gpu_temp"), None);
        assert_eq!(gpu_wmae_key("dgpu_enable"), None);
    }

    #[test]
    fn numeric_power_capability_uses_kernel_evidence_only_for_missing_records() {
        let id = 0x0202_0000;
        let unrelated = Cap { id: 0x10000, flags: 7, default: 0 };
        let denied = Cap { id, flags: CAP_VALID | CAP_GET, default: 0 };
        let allowed = Cap { id, flags: CAP_VALID | CAP_GET | CAP_SET, default: 0 };
        assert!(power_capability(Some(&[unrelated]), id, true));
        assert!(!power_capability(Some(&[unrelated]), id, false));
        assert!(!power_capability(Some(&[denied]), id, true));
        assert!(power_capability(Some(&[allowed]), id, false));
    }

    #[test]
    fn ctgp_cache_requires_matching_identity_and_a_limit() {
        assert!(known_id("GPU-0a1b") && !known_id("GPU-????????-????") && !known_id("??.??.??.??.??"));
        let v = json!({"identity":"83RU|SMCN19WW|GPU-A","max":175});
        assert_eq!(cached_max_for(&v, "83RU|SMCN19WW|GPU-A"), Some(175));
        assert_eq!(cached_max_for(&v, "83RU|SMCN20WW|GPU-A"), None);
        assert_eq!(cached_max_for(&v, "83RU|SMCN19WW|GPU-B"), None);
        assert_eq!(cached_max_for(&json!({"identity":"x","max":0}),"x"), None);
        assert_eq!([cap_from(175, 25), cap_from(115, 25), cap_from(115, 15), cap_from(300, 25), cap_from(29, 25)], [150, 90, 100, 150, 0]);
    }

    #[test]
    fn power_limits_are_finite_and_from_one_gpu() {
        let limits = "GPU 00000000:01:00.0\n Min Power Limit : 50.00 W\n Max Power Limit : 175.00 W\n Current Power Limit : 125.50 W";
        assert_eq!(parse_power_limits(limits), Some((50, 175, Some(125.5))));
        assert_eq!(parse_power_limits(&limits.replace("125.50 W", "N/A")), Some((50, 175, None)));
        for bad in ["NaN W", "inf W", "N/A", "40.00 W", "175 mW"] {
            assert!(parse_power_limits(&limits.replace("175.00 W", bad)).is_none());
        }
        let mixed = "GPU 0000:01:00.0\nMin Power Limit : 50 W\nGPU 0000:02:00.0\nMax Power Limit : 175 W";
        assert!(parse_power_limits(mixed).is_none());
    }

    #[test]
    fn feature_map() {
        assert_eq!(feat("ctgp").unwrap().id, 0x0202_0000);
        assert_eq!(feat("boost_up").unwrap().id, 0x0201_0000);
        assert_eq!(feat("boost_down").unwrap().id, 0x020B_0000);
        assert!(feat("ctgp").unwrap().via_acpi);
        assert!(!feat("ac_offset").unwrap().via_acpi);
        assert_eq!(feat("ac_offset").unwrap().attr, "gpu_nv_ac_offset");
        assert_eq!(feat("boost_down").unwrap().attr, "gpu_nv_cpu_boost");
        assert_eq!(feat("spl").unwrap().id, 0x0102_0000);
        assert_eq!(feat("sppt").unwrap().attr, "ppt_pl2_sppt");
        assert!(FEATURES.iter().all(|f| f.lo >= 1), "no knob may allow 0");
    }

    #[test]
    fn testing_gpu_limits_require_write_capability_when_reported() {
        let gpu = testing_gpu_feature("ctgp").unwrap();
        assert!(testing_gpu_feature("spl").is_none());
        let readable = Cap { id: gpu.id, flags: CAP_VALID | CAP_GET, default: 100 };
        assert!(!testing_gpu_access(Some(&[readable]), gpu.id));
        let writable = Cap { id: gpu.id, flags: CAP_VALID | CAP_GET | CAP_SET, default: 100 };
        assert!(testing_gpu_access(Some(&[writable]), gpu.id));
        assert!(testing_gpu_access(None, gpu.id));
    }
    #[test]
    fn battery_info_fields() {
        assert_eq!(wmi_text("\"SMP\""), Some("SMP".into()));
        assert_eq!(wmi_text("{0x42, 0x59, 0x44, 0x00, 0x00}"), Some("BYD".into()));
        assert_eq!(wmi_text("0x134fec8"), Some("20250312".into()), "integers print as decimal");
        assert_eq!(wmi_text("\"\""), None);
        assert_eq!(wmi_text("{0x01, 0x02}"), None, "control bytes are not text");
        assert_eq!(mfg_date("20250312").as_deref(), Some("2025-03-12"));
        assert_eq!(mfg_date("2025/03/12").as_deref(), Some("2025-03-12"));
        for bad in ["20251312", "19990101", "2025031", "2025-03-1a", "20250300"] { assert_eq!(mfg_date(bad), None, "{bad}"); }
    }
    #[test]
    fn capability_list() {
        let c = parse_capdata00("{0x01, 0x00, 0x01, 0x03, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}").unwrap();
        assert_eq!(c, Cap { id: 0x0301_0001, flags: 7, default: 0 });
        assert_eq!(parse_capdata00("[0x30000, 0x1, 0x0]"), Some(Cap { id: 0x0003_0000, flags: 1, default: 0 }));
        assert_eq!(parse_capdata00("{0x01, 0x00}"), None);
        assert_eq!(parse_capdata00("0x0"), None);
        let list = [c, Cap { id: 0x0003_0000, flags: CAP_VALID | CAP_GET, default: 0 }, Cap { id: 0x0402_0000, flags: 6, default: 0 }];
        assert!(cap_usable_in(Some(&list), 0x0301_0001, CAP_GET | CAP_SET));
        assert!(cap_usable_in(Some(&list), 0x0003_0000, CAP_GET));
        assert!(!cap_usable_in(Some(&list), 0x0003_0000, CAP_GET | CAP_SET), "listed read-only: never written");
        assert!(!cap_usable_in(Some(&list), 0x0402_0000, CAP_GET), "listed but not valid");
        assert!(!cap_usable_in(Some(&list), 0x001A_0000, 0));
        assert!(!cap_usable_in(None, 0x0301_0001, 0), "no list: nothing new is offered");
    }
    #[test]
    fn switch_tables() {
        // GameZone method numbers: Lenovo MOF WmiMethodId (IsSupport / Get / Set).
        let w = GZ_TOGGLES.iter().find(|t| t.key == "super_key_lock").unwrap();
        assert_eq!((w.sup, w.get, w.set), (21, 23, 22));
        let t = GZ_TOGGLES.iter().find(|t| t.key == "touchpad_lock").unwrap();
        assert_eq!((t.sup, t.get, t.set), (24, 26, 25));
        let f = GZ_TOGGLES.iter().find(|t| t.key == "fan_cooling").unwrap();
        assert_eq!((f.sup, f.get, f.set), (12, 20, 13));
        assert_eq!(WMAE_TOGGLES.iter().find(|t| t.key == "flip_to_start").map(|t| (t.id, t.verified)), Some((0x0003_0000, false)));
        assert_eq!((HALS_USB_SUPPORT, HALS_USB_STATE, HALS_USB_BATTERY), (0x40, 0x80, 0x8000));
        assert_eq!((FANM_GET_FULLSPEED, FANM_SET_FULLSPEED), (1, 2));
        assert_eq!(first_value("0x1"), Some(1));
        assert_eq!(first_value("{0x00, 0x00, 0x00, 0x00}"), Some(0));
        assert_eq!(first_value("garbage"), None);
        assert_eq!(cap_name(0x0101_FF00), Some("CPU short-term power limit"));
        assert_eq!(cap_name(0x0403_0004), Some("PCH fan speed"));
        assert_eq!(cap_name(0x0403_0005), Some("Extra system fan speed"));
        assert_eq!(power_modes(0b1_0000_0000_0001_0111), vec!["quiet", "balanced", "performance", "extreme", "custom"]);
    }
    #[test]
    fn fan_read_faults() {
        // Fault simulation for the EC fan stream: every reply the firmware or acpi_call can give.
        let read = |id: u32| -> Result<i64, String> {
            match id {
                0x0403_0001 => Ok(3150),                    // plausible
                0x0403_0002 => Err("acpi_call: AE_NOT_FOUND".into()),
                0x0403_0004 => Ok(0xFFFF_FFFF),             // all-ones dword (unset EC field)
                0x0403_0005 => Ok(20_001),                  // past any laptop fan
                _ => Ok(-1),
            }
        };
        let m = fans_from(EC_FANS, read);
        assert_eq!(m.len(), 1, "{m:?}");
        assert_eq!(m.get("cpu"), Some(&json!(3150)));
        // The second system fan comes through when it reads sanely, and 0 RPM (fan stopped) is kept.
        let m = fans_from(EC_FANS, |id| Ok(if id == 0x0403_0005 { 2800 } else { 0 }));
        assert_eq!(m.get("sys2"), Some(&json!(2800)));
        assert_eq!(m.get("pch"), Some(&json!(0)));
        assert!(fans_from(EC_FANS, |_| Ok(-5)).is_empty());
        // Read-only: every id in the stream is a fan-speed getter (0x0403xxxx), never a setter.
        assert!(EC_FANS.iter().all(|&(_, id)| id >> 16 == 0x0403));
    }
    #[test]
    fn firmware_lights_follow_the_lighting_table() {
        use crate::machine::Series::{LegionPro5, LegionPro7};
        // KWCN54WW's WQA4: white keyboard and logo, RGB keyboard without a logo.
        let white = [[0, 1, 0], [0xFF, 0, 0], [3, 1, 0], [4, 1, 0]];
        let rgb = [[0, 0, 1], [0xFF, 0, 0], [0xFF, 1, 0], [4, 1, 0]];
        assert!(light_fitted(LIGHT_KBD, Some(&white), LegionPro5, false) && light_fitted(LIGHT_LOGO, Some(&white), LegionPro5, false));
        assert!(!light_fitted(LIGHT_KBD, Some(&rgb), LegionPro5, false) && !light_fitted(LIGHT_LOGO, Some(&rgb), LegionPro5, false));
        assert!(!light_fitted(LIGHT_KBD, None, LegionPro5, false) && !light_fitted(LIGHT_LOGO, None, LegionPro5, false));
        // Legion Pro 7: per-key RGB, whatever the table says; the logo stays when there is no table.
        assert!(!light_fitted(LIGHT_KBD, Some(&white), LegionPro7, true) && !light_fitted(LIGHT_KBD, None, LegionPro7, true));
        assert!(light_fitted(LIGHT_LOGO, None, LegionPro7, true) && !light_fitted(LIGHT_LOGO, Some(&rgb), LegionPro7, true));
        assert_eq!([0, 1, 2].map(|s| logo_state(s, true)), [Some(false), Some(true), None]);
        assert_eq!([0, 1, 2].map(|s| logo_state(s, false)), [None, Some(true), Some(false)]);
    }

    #[test]
    fn discrete_gpu_limits() {
        assert_eq!(parse_discrete("{0x00, 0xFF, 0x02, 0x02, 0x50, 0x00, 0x00, 0x00}"), Some((0x0202_FF00, 80)));
        assert_eq!(parse_discrete("{0x00, 0xFF, 0x02, 0x02}"), None);
        let list = [(0x0202_FF00, 85), (0x0201_FF00, 0), (0x0201_FF00, 15), (0x0202_FF00, 80), (0x0202_FF00, 85), (0, 0)];
        assert_eq!(allowed_in(&list, 0x0202_0000), Some(vec![80, 85]));
        assert_eq!(allowed_in(&list, 0x0201_0000), Some(vec![15]), "0 is never offered");
        assert_eq!(allowed_in(&list, 0x020B_0000), None);
        // PL1 tau: Intel's time-window steps, not a range.
        let tau = [160, 20, 24, 0, 28].map(|s| (0x0107_FF00, s));
        assert_eq!(allowed_in(&tau, feat("pl1_tau").unwrap().id), Some(vec![20, 24, 28, 160]));
        assert!(!is_gpu(feat("pl1_tau").unwrap()) && ["ctgp", "boost_up", "boost_down"].iter().all(|k| is_gpu(feat(k).unwrap())));
    }

    #[test]
    fn pl1_tau_changes_nothing_on_other_models() {
        // The kernel publishes ppt_pl1_tau elsewhere too, with ranges of its own (1-28 s and the like).
        assert_eq!(check_power_attribute("ppt_pl1_tau", 8), Ok(()));
        assert!(power_feat("ppt_pl1_tau", false).is_none() && power_feat("ppt_pl1_tau", true).is_some());
        assert!(power_feat("gpu_nv_ctgp", false).is_some() && power_feat("ppt_pl1_spl", false).is_some());
        // Its values are a list, so the Testing page, which samples ranges, never gets it.
        assert!(testing_gpu_feature("pl1_tau").is_none() && testing_gpu_feature("ctgp").is_some());
        assert_eq!(testing_gpu_read("ppt_pl1_tau"), Err("not_applicable"));
    }

    #[test]
    fn a_listed_limit_takes_no_other_value() {
        let (tau, ctgp) = (feat("pl1_tau").unwrap(), feat("ctgp").unwrap());
        for v in [i64::MIN, -1, 0, 43, 161, 1 << 32 | 56, i64::MAX] { assert!(refuse_unlisted(tau, v, Some(&[20, 56, 160])).is_err(), "{v}"); }
        assert_eq!(refuse_unlisted(tau, 56, Some(&[20, 56, 160])), Ok(()));
        assert!(refuse_unlisted(ctgp, 83, Some(&[80, 85])).is_err() && refuse_unlisted(ctgp, 80, Some(&[])).is_err());
        assert_eq!(refuse_unlisted(ctgp, 83, None), Ok(()), "no list: the range checks decide");
    }

    #[test]
    fn wmae_id_le() {
        assert_eq!(0x0202_0000u32.to_le_bytes(), [0, 0, 2, 2]);
        assert_eq!(0x020B_0000u32.to_le_bytes(), [0, 0, 0x0b, 2]);
    }
}
