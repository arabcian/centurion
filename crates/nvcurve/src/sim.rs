//! Simulated NVIDIA driver for the tests: a card per thread behind the NvAPI and NVML entry points this
//! crate resolves, so the real apply / reset / rollback code runs unchanged without a GPU.
//!
//! The card can answer the way different drivers do (`Quirks`), and any single driver call, or every call
//! from one on, can fail (`Fault`). `Rule`s are checked after every write, not only at the end: they catch
//! a state that must not exist even for a moment.

use crate::nvapi::{fid, CT_BASE, CT_DELTA_OFF, CT_POINTS, CT_SIZE, CT_STRIDE, MASK_SIZE, VFP_BASE, VFP_SIZE, VFP_STRIDE};
use std::cell::RefCell;
use std::ffi::{c_char, c_void};

pub const CORE_POINTS: usize = 127;
pub const POINTS: usize = 132;
/// Memory points that show the NVML offset (130 and 131 on the RTX 5080 Laptop GPU).
const SHOWN: std::ops::Range<usize> = 130..132;
pub const STATES: [usize; 6] = [0, 1, 2, 4, 5, 8];
const MAX_MEM_RAW: i32 = 6000;
pub const DEFAULT_POWER_W: u32 = 150;

#[derive(Clone, Copy, Debug, PartialEq)]
pub enum Shows { Nothing, Effective, Doubled }
/// What a table write does to the memory points while they show the NVML offset.
#[derive(Clone, Copy, Debug, PartialEq)]
pub enum MemoryWrite { TableOnly, MovesOffset, Ignored }

#[derive(Clone, Copy, Debug)]
pub struct Quirks {
    /// nvmlDeviceSetMemClkVfOffset sets every P-state, not only P0.
    pub legacy_all: bool,
    /// nvmlDeviceSetClockOffsets sets every P-state, whichever one was named.
    pub new_all: bool,
    /// The deprecated memory call is gone.
    pub no_legacy: bool,
    /// The NVML memory offset write drops every core offset of the table.
    pub drops_core: bool,
    pub shows: Shows,
    pub memory_write: MemoryWrite,
    /// Offset-free base tuples are reported.
    pub v3: bool,
}
/// The user's card as its log and error message describe it.
pub const RTX5080: Quirks = Quirks { legacy_all: true, new_all: false, no_legacy: false, drops_core: true,
    shows: Shows::Effective, memory_write: MemoryWrite::MovesOffset, v3: true };

#[derive(Clone, Copy, Debug, PartialEq)]
pub enum Fault {
    /// The call fails and changes nothing.
    Refused,
    /// The call reports a failure although it took effect.
    Late,
    /// The call reports success and changes nothing.
    Ignored,
}

/// This core table needs a cap of at most `max_mhz` whenever it is active.
#[derive(Clone, Debug)]
pub struct Rule { pub name: &'static str, pub core: Vec<i32>, pub max_mhz: u32 }

#[derive(Clone)]
pub struct Card {
    pub quirks: Quirks,
    pub ct: [i32; CT_POINTS],
    /// NVML memory offset per P-state, as NVML reports it (twice the effective MHz).
    pub mem: [i32; 16],
    pub cap: Option<(u32, u32)>,
    pub lock: Option<(u32, u32)>,
    /// A card or driver without core clock locks.
    pub no_cap: bool,
    pub power_w: u32,
    pub mizer: u32,
    /// Cards NVML counts (NvAPI always shows one).
    pub nvml_gpus: u32,
    /// What limits::record_lock keeps in /run/nvcurve-gui.
    pub records: std::collections::BTreeMap<String, Option<(u32, u32)>>,
    /// Records an uncertain write left as unknown.
    pub unknown_records: std::collections::BTreeSet<String>,
    /// The managed trial's journal (trial.rs).
    pub trial: Option<serde_json::Value>,
    /// Time the machine has slept since it booted.
    pub slept_ms: i64,
    /// So many more reads of the clock table show stock offsets, as if the driver were still waking up.
    pub waking: usize,
    /// Calls so far; `fault` hits call number .0, or every call from it on when .2 is set.
    pub calls: usize,
    pub fault: Option<(usize, Fault, bool)>,
    /// What the fault hit.
    pub hit: Option<&'static str>,
    pub writes: Vec<&'static str>,
    pub rules: Vec<Rule>,
    /// Highest NVML memory offset any write may reach.
    pub mem_ceiling: i32,
    pub violations: Vec<String>,
}

thread_local! { static CARD: RefCell<Option<Card>> = const { RefCell::new(None) }; }

impl Card {
    pub fn new(quirks: Quirks) -> Card {
        Card { quirks, ct: [0; CT_POINTS], mem: [0; 16], cap: None, lock: None, no_cap: false, power_w: DEFAULT_POWER_W, mizer: 2, nvml_gpus: 1, records: Default::default(), unknown_records: Default::default(), trial: None, slept_ms: 0, waking: 0, calls: 0,
            fault: None, hit: None, writes: Vec::new(), rules: Vec::new(), mem_ceiling: MAX_MEM_RAW, violations: Vec::new() }
    }
    pub fn core(&self) -> &[i32] { &self.ct[..CORE_POINTS] }
    fn show_memory(&mut self) {
        let khz = match self.quirks.shows { Shows::Nothing => return, Shows::Effective => 500, Shows::Doubled => 1000 };
        for p in SHOWN { self.ct[p] = self.mem[0] * khz; }
    }
    pub fn set_memory(&mut self, state: Option<usize>, raw: i32) {
        for s in STATES { if state.is_none() || state == Some(s) { self.mem[s] = raw; } }
        if state.is_none() || state == Some(0) {
            if self.quirks.drops_core { self.ct[..CORE_POINTS].fill(0); }
            self.show_memory();
        }
    }
    fn set_point(&mut self, p: usize, khz: i32) {
        if self.quirks.shows == Shows::Nothing || !SHOWN.contains(&p) { self.ct[p] = khz; return; }
        match self.quirks.memory_write {
            MemoryWrite::Ignored => {}
            MemoryWrite::TableOnly => self.ct[p] = khz,
            MemoryWrite::MovesOffset => {
                self.ct[p] = khz;
                let raw = khz / if self.quirks.shows == Shows::Effective { 500 } else { 1000 };
                self.mem = [0; 16];
                for s in STATES { self.mem[s] = raw; }
            }
        }
    }
    fn check(&mut self, call: &str) {
        for r in &self.rules {
            if self.core() == r.core && self.cap.map_or(true, |c| c.1 > r.max_mhz) {
                self.violations.push(format!("{call}: {} runs under core cap {:?}, needs {}", r.name, self.cap, r.max_mhz));
            }
        }
        // An offset the table holds next to the NVML one comes on top of it.
        let extra = if self.quirks.shows == Shows::Nothing { self.ct[CORE_POINTS..POINTS].iter().max().map_or(0, |k| k / 500) } else { 0 };
        for s in STATES {
            if self.mem[s] + extra > self.mem_ceiling {
                self.violations.push(format!("{call}: P{s} memory offset {} + {extra} above {}", self.mem[s], self.mem_ceiling));
            }
        }
    }
}

pub fn base_khz(p: usize) -> u32 {
    if p >= CORE_POINTS { return 14_001_000; }
    if p < 28 { return 180_000; }
    let mhz = 180 + (p - 27) * 30;
    (mhz * 1000) as u32
}
pub fn volt_uv(p: usize) -> u32 { if p < CORE_POINTS { 450_000 + p as u32 * 6_250 } else { 0 } }

pub fn install(card: Card) { CARD.with(|c| *c.borrow_mut() = Some(card)); }
pub fn installed() -> bool { CARD.with(|c| c.borrow().is_some()) }
pub fn card<T>(f: impl FnOnce(&mut Card) -> T) -> T { CARD.with(|c| f(c.borrow_mut().as_mut().expect("no simulated card"))) }

/// One driver call: the fault, if it is this call's turn, else (or as well, for `Late`) the effect.
fn call(name: &'static str, write: bool, error: i32, effect: impl FnOnce(&mut Card) -> i32) -> i32 {
    card(|c| {
        c.calls += 1;
        let fault = c.fault.filter(|&(n, _, on)| c.calls == n || on && c.calls > n).map(|f| f.1);
        // A read cannot be ignored or answered late: it either works or fails.
        let fault = fault.filter(|f| write || *f == Fault::Refused);
        if fault.is_some() { c.hit.get_or_insert(name); }
        if fault == Some(Fault::Refused) { return error; }
        if fault == Some(Fault::Ignored) { return 0; }
        let rc = effect(c);
        if write { c.writes.push(name); c.check(name); }
        if fault == Some(Fault::Late) { error } else { rc }
    })
}

// ── NvAPI ───────────────────────────────────────────────────────────────────

const HANDLE: usize = 0x5080;
const NAME: &[u8] = b"NVIDIA GeForce RTX 5080 Laptop GPU\0";

unsafe fn put(b: *mut c_void, off: usize, v: u32) { (b as *mut u8).add(off).cast::<u32>().write_unaligned(v); }
unsafe fn get(b: *mut c_void, off: usize) -> u32 { (b as *mut u8).add(off).cast::<u32>().read_unaligned() }
unsafe fn copy(out: *mut c_void, s: &[u8]) { std::ptr::copy_nonoverlapping(s.as_ptr(), out as *mut u8, s.len()); }

type F2 = unsafe extern "C" fn(*mut c_void, *mut c_void) -> i32;
extern "C" fn init() -> i32 { 0 }
unsafe extern "C" fn enum_gpus(list: *mut c_void, n: *mut c_void) -> i32 { *(list as *mut usize) = HANDLE; *(n as *mut i32) = 1; 0 }
unsafe extern "C" fn full_name(_: *mut c_void, out: *mut c_void) -> i32 { copy(out, NAME); 0 }
unsafe extern "C" fn mask(_: *mut c_void, b: *mut c_void) -> i32 {
    debug_assert_eq!(get(b, 0) as usize & 0xFFFF, MASK_SIZE);
    std::ptr::write_bytes((b as *mut u8).add(4), 0, 32);
    for p in 0..POINTS { *(b as *mut u8).add(4 + p / 8) |= 1 << (p % 8); }
    for p in 0..255 {
        let off = crate::hal::vfcurve::INFO_BASE + p * crate::hal::vfcurve::INFO_STRIDE;
        put(b, off, u32::from(p >= CORE_POINTS));
        put(b, off + 4, u32::from(p < CORE_POINTS));
    }
    0
}
unsafe extern "C" fn vfp(_: *mut c_void, b: *mut c_void) -> i32 {
    let v1 = get(b, 0) == (1 << 16) | VFP_SIZE as u32;
    call("GetVFPCurve", false, -1, |c| {
        if !v1 && !c.quirks.v3 { return -9; }
        for p in 0..POINTS {
            if v1 {
                let run = (i64::from(base_khz(p)) + i64::from(c.ct[p])).max(0) as u32;
                let shown = match c.cap { Some((_, max)) if p < CORE_POINTS => run.min(max * 1000), _ => run };
                put(b, VFP_BASE + p * VFP_STRIDE, shown);
                put(b, VFP_BASE + p * VFP_STRIDE + 4, volt_uv(p));
            } else {
                put(b, 0x24, 1);
                put(b, 0x68 + p * 348 + 12, base_khz(p));
            }
        }
        0
    })
}
unsafe extern "C" fn table(_: *mut c_void, b: *mut c_void) -> i32 {
    call("GetClockBoostTable", false, -1, |c| {
        let awake = c.waking == 0;
        c.waking = c.waking.saturating_sub(1);
        for (p, &khz) in c.ct.iter().enumerate() { let khz = if awake { khz } else { 0 }; put(b, CT_BASE + p * CT_STRIDE + CT_DELTA_OFF, khz as u32); }
        0
    })
}
unsafe extern "C" fn set_table(_: *mut c_void, b: *mut c_void) -> i32 {
    debug_assert_eq!(get(b, 0) as usize & 0xFFFF, CT_SIZE);
    call("SetClockBoostTable", true, -1, |c| {
        for p in 0..CT_POINTS {
            if *(b as *mut u8).add(4 + p / 8) & (1 << (p % 8)) == 0 { continue; }
            c.set_point(p, get(b, CT_BASE + p * CT_STRIDE + CT_DELTA_OFF) as i32);
        }
        0
    })
}

pub fn nvapi(id: u32) -> Option<usize> {
    Some(match id {
        fid::INITIALIZE => init as extern "C" fn() -> i32 as usize,
        fid::ENUM_PHYSICAL_GPUS => enum_gpus as F2 as usize,
        fid::GET_FULL_NAME => full_name as F2 as usize,
        fid::GET_CLOCK_BOOST_MASK => mask as F2 as usize,
        fid::GET_VFP_CURVE => vfp as F2 as usize,
        fid::GET_CLOCK_BOOST_TABLE => table as F2 as usize,
        fid::SET_CLOCK_BOOST_TABLE => set_table as F2 as usize,
        _ => return None,
    })
}

// ── NVML ────────────────────────────────────────────────────────────────────

const UNKNOWN: i32 = 999;
const UNSUPPORTED: i32 = 3;
const CLOCK_MEM: u32 = crate::nvml::CLOCK_MEM;

type Text = unsafe extern "C" fn(usize, *mut c_char, u32) -> i32;
unsafe extern "C" fn error_string(rc: u32) -> *const c_char {
    (match rc { 3 => &b"Not Supported\0"[..], 7 => &b"Insufficient Size\0"[..], _ => &b"Unknown Error\0"[..] }).as_ptr().cast()
}
unsafe extern "C" fn count(n: *mut u32) -> i32 { *n = card(|c| c.nvml_gpus); 0 }
unsafe extern "C" fn handle(_: u32, h: *mut usize) -> i32 { *h = HANDLE; 0 }
unsafe extern "C" fn name(_: usize, out: *mut c_char, _: u32) -> i32 { copy(out.cast(), NAME); 0 }
unsafe extern "C" fn uuid(_: usize, out: *mut c_char, _: u32) -> i32 { copy(out.cast(), b"GPU-01234567-89ab-cdef-0123-456789abcdef\0"); 0 }
unsafe extern "C" fn vbios(_: usize, out: *mut c_char, _: u32) -> i32 { copy(out.cast(), b"98.03\0"); 0 }
unsafe extern "C" fn driver(out: *mut c_char, _: u32) -> i32 { copy(out.cast(), b"621.73.07\0"); 0 }
unsafe extern "C" fn pci(_: usize, b: *mut c_void) -> i32 { put(b, 16, 0); put(b, 20, 1); put(b, 24, 0); copy((b as *mut u8).add(36).cast(), b"00000000:01:00.0\0"); 0 }
unsafe extern "C" fn states(_: usize, out: *mut u32, n: u32) -> i32 {
    call("GetSupportedPerformanceStates", false, UNKNOWN, |_| {
        for i in 0..n as usize { *out.add(i) = STATES.get(i).map_or(32, |&s| s as u32); }
        0
    })
}
/// nvmlClockOffset_v1_t: version, type, pstate, offset, min, max.
unsafe extern "C" fn get_offsets(_: usize, b: *mut c_void) -> i32 {
    let (kind, state) = (get(b, 4), get(b, 8) as usize);
    call("GetClockOffsets", false, UNKNOWN, |c| {
        if !STATES.contains(&state) { return UNSUPPORTED; }
        put(b, 12, if kind == CLOCK_MEM && c.waking == 0 { c.mem[state] as u32 } else { 0 });
        put(b, 16, -2000i32 as u32); put(b, 20, MAX_MEM_RAW as u32);
        0
    })
}
unsafe extern "C" fn set_offsets(_: usize, b: *mut c_void) -> i32 {
    let (kind, state, mhz) = (get(b, 4), get(b, 8) as usize, get(b, 12) as i32);
    call("SetClockOffsets", true, UNKNOWN, |c| {
        if !STATES.contains(&state) || kind != CLOCK_MEM { return UNSUPPORTED; }
        c.set_memory((!c.quirks.new_all).then_some(state), mhz);
        0
    })
}
unsafe extern "C" fn get_mem_legacy(_: usize, v: *mut i32) -> i32 {
    call("GetMemClkVfOffset", false, UNKNOWN, |c| if c.quirks.no_legacy { UNSUPPORTED } else { *v = c.mem[0]; 0 })
}
unsafe extern "C" fn set_mem_legacy(_: usize, v: i32) -> i32 {
    call("SetMemClkVfOffset", true, UNKNOWN, |c| {
        if c.quirks.no_legacy { return UNSUPPORTED; }
        c.set_memory((!c.quirks.legacy_all).then_some(0), v);
        0
    })
}
unsafe extern "C" fn get_core_legacy(_: usize, v: *mut i32) -> i32 { *v = 0; 0 }
unsafe extern "C" fn mem_range(_: usize, lo: *mut i32, hi: *mut i32) -> i32 { *lo = -2000; *hi = MAX_MEM_RAW; 0 }
unsafe extern "C" fn mem_clocks(_: usize, n: *mut u32, out: *mut u32) -> i32 {
    for (i, v) in [14001, 9001, 810, 405].into_iter().enumerate() { *out.add(i) = v; }
    *n = 4; 0
}
unsafe extern "C" fn power(_: usize, v: *mut u32) -> i32 { call("GetPowerManagementLimit", false, UNKNOWN, |c| { *v = c.power_w * 1000; 0 }) }
unsafe extern "C" fn power_default(_: usize, v: *mut u32) -> i32 { *v = DEFAULT_POWER_W * 1000; 0 }
unsafe extern "C" fn power_range(_: usize, lo: *mut u32, hi: *mut u32) -> i32 { *lo = 5_000; *hi = 175_000; 0 }
unsafe extern "C" fn set_power(_: usize, mw: u32) -> i32 { call("SetPowerManagementLimit", true, UNKNOWN, |c| { c.power_w = mw / 1000; 0 }) }
unsafe extern "C" fn set_cap(_: usize, lo: u32, hi: u32) -> i32 { call("SetGpuLockedClocks", true, UNKNOWN, |c| { if c.no_cap { return 3; } c.cap = Some((lo, hi)); 0 }) }
unsafe extern "C" fn reset_cap(_: usize) -> i32 { call("ResetGpuLockedClocks", true, UNKNOWN, |c| { if c.no_cap { return 3; } c.cap = None; 0 }) }
unsafe extern "C" fn set_lock(_: usize, lo: u32, hi: u32) -> i32 { call("SetMemoryLockedClocks", true, UNKNOWN, |c| { c.lock = Some((lo, hi)); 0 }) }
unsafe extern "C" fn reset_lock(_: usize) -> i32 { call("ResetMemoryLockedClocks", true, UNKNOWN, |c| { c.lock = None; 0 }) }
unsafe extern "C" fn get_mizer(_: usize, b: *mut c_void) -> i32 { card(|c| { put(b, 0, c.mizer); put(b, 8, 0b111); }); 0 }
unsafe extern "C" fn set_mizer(_: usize, b: *mut c_void) -> i32 { let m = get(b, 4); call("SetPowerMizerMode", true, UNKNOWN, |c| { c.mizer = m; 0 }) }

pub fn nvml(symbol: &str) -> Option<usize> {
    type Struct = unsafe extern "C" fn(usize, *mut c_void) -> i32;
    type Value = unsafe extern "C" fn(usize, *mut u32) -> i32;
    type Two = unsafe extern "C" fn(usize, u32, u32) -> i32;
    type Plain = unsafe extern "C" fn(usize) -> i32;
    Some(match symbol {
        "nvmlInit_v2" | "nvmlShutdown" => init as extern "C" fn() -> i32 as usize,
        "nvmlErrorString" => error_string as unsafe extern "C" fn(u32) -> *const c_char as usize,
        "nvmlDeviceGetCount_v2" => count as unsafe extern "C" fn(*mut u32) -> i32 as usize,
        "nvmlDeviceGetHandleByIndex_v2" => handle as unsafe extern "C" fn(u32, *mut usize) -> i32 as usize,
        "nvmlDeviceGetName" => name as Text as usize,
        "nvmlDeviceGetUUID" => uuid as Text as usize,
        "nvmlDeviceGetVbiosVersion" => vbios as Text as usize,
        "nvmlSystemGetDriverVersion" => driver as unsafe extern "C" fn(*mut c_char, u32) -> i32 as usize,
        "nvmlDeviceGetPciInfo_v3" => pci as Struct as usize,
        "nvmlDeviceGetSupportedPerformanceStates" => states as unsafe extern "C" fn(usize, *mut u32, u32) -> i32 as usize,
        "nvmlDeviceGetClockOffsets" => get_offsets as Struct as usize,
        "nvmlDeviceSetClockOffsets" => set_offsets as Struct as usize,
        "nvmlDeviceGetMemClkVfOffset" => get_mem_legacy as unsafe extern "C" fn(usize, *mut i32) -> i32 as usize,
        "nvmlDeviceSetMemClkVfOffset" => set_mem_legacy as unsafe extern "C" fn(usize, i32) -> i32 as usize,
        "nvmlDeviceGetGpcClkVfOffset" => get_core_legacy as unsafe extern "C" fn(usize, *mut i32) -> i32 as usize,
        "nvmlDeviceGetMemClkMinMaxVfOffset" => mem_range as unsafe extern "C" fn(usize, *mut i32, *mut i32) -> i32 as usize,
        "nvmlDeviceGetSupportedMemoryClocks" => mem_clocks as unsafe extern "C" fn(usize, *mut u32, *mut u32) -> i32 as usize,
        "nvmlDeviceGetPowerManagementLimit" => power as Value as usize,
        "nvmlDeviceGetPowerManagementDefaultLimit" => power_default as Value as usize,
        "nvmlDeviceGetPowerManagementLimitConstraints" => power_range as unsafe extern "C" fn(usize, *mut u32, *mut u32) -> i32 as usize,
        "nvmlDeviceSetPowerManagementLimit" => set_power as unsafe extern "C" fn(usize, u32) -> i32 as usize,
        "nvmlDeviceSetGpuLockedClocks" => set_cap as Two as usize,
        "nvmlDeviceResetGpuLockedClocks" => reset_cap as Plain as usize,
        "nvmlDeviceSetMemoryLockedClocks" => set_lock as Two as usize,
        "nvmlDeviceResetMemoryLockedClocks" => reset_lock as Plain as usize,
        "nvmlDeviceGetPowerMizerMode_v1" => get_mizer as Struct as usize,
        "nvmlDeviceSetPowerMizerMode_v1" => set_mizer as Struct as usize,
        _ => return None,
    })
}
