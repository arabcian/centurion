//! System tuning allowlist shared by `tune-helper` (root), `centurion-gamemode` and
//! (through `describe`) the Optimizations tab.
//!
//! Every knob is a row in [`TUNABLES`]: a fixed key, a fixed set of sysfs /
//! procfs targets (or a fixed discovery rule under /sys or /proc/irq), and a
//! value domain re-read from the kernel at write time. Nothing path-like ever
//! comes from a request; requests only name keys and values.
//!
//! Semantics follow lutris-game-tune: the first write to a concrete file
//! records its original value in the baseline (write order), "restore" writes
//! the baseline back. Table order is apply order: amd_pstate/status comes
//! first (it resets the per-policy files), CPU hot-plug comes last (an offline
//! CPU's cpufreq policy rejects writes) and is restored first.
//!
//! Rows carry a [`Vendor`]: AMD-only rows (amd-pstate, CCD/X3D, amdgpu) and
//! Intel-only rows (intel_pstate, hybrid P/E-core, uncore, RAPL, TCC, i915/xe)
//! are hidden from `describe` and report "not available" on the other vendor,
//! so one preset file stays portable across both.

use crate::tunerefusal::{needs_json, Code, Refusal};
use crate::tunerisk::{self, Risk};
use crate::{read_trimmed, sysfs_write};
use serde_json::{json, Map, Value};
use std::cell::RefCell;
use std::collections::{BTreeSet, HashMap};
use std::path::{Path, PathBuf};

pub const CPU_DIR: &str = "/sys/devices/system/cpu";
pub const X3D_DRIVER_DIR: &str = "/sys/bus/platform/drivers/amd_x3d_vcache";
pub const DEBUGFS: &str = "/sys/kernel/debug";
pub const MGLRU_MIN_TTL: &str = "mm.lru_gen_min_ttl";
const MGLRU_MAX_TTL_MS: i64 = 60_000;

/// Timer ticks per second (CONFIG_HZ). The coarse clocks advance once per tick and name exactly that as their resolution.
pub fn kernel_hz() -> Option<u32> {
    let mut res = libc::timespec { tv_sec: 0, tv_nsec: 0 };
    if unsafe { libc::clock_getres(libc::CLOCK_MONOTONIC_COARSE, &mut res) } != 0 || res.tv_sec != 0 { return None; }
    hz_from_tick_ns(res.tv_nsec)
}

fn hz_from_tick_ns(ns: i64) -> Option<u32> {
    if ns <= 0 { return None; }
    u32::try_from((1_000_000_000 + ns / 2) / ns).ok().filter(|hz| (24..=10_000).contains(hz))
}

/// Integer milliseconds that survive the kernel's round trip through jiffies.
pub fn mglru_ttl_step_ms() -> i64 { mglru_ttl_step_for_hz(kernel_hz()) }

fn mglru_ttl_step_for_hz(hz: Option<u32>) -> i64 {
    // A duration is exact when milliseconds × HZ is divisible by 1000.
    // Whole seconds survive at any HZ when the tick rate is unknown.
    let (mut a, mut b) = (1000, hz.unwrap_or(1));
    while b != 0 { (a, b) = (b, a % b); }
    i64::from(1000 / a)
}

pub fn mglru_ttl_supported(value: &str, step_ms: i64) -> bool {
    value.parse::<i64>().is_ok_and(|ms| (0..=MGLRU_MAX_TTL_MS).contains(&ms) && ms.checked_rem(step_ms) == Some(0))
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum Vendor { Any, Amd, Intel }

impl Vendor {
    pub fn as_str(self) -> &'static str {
        match self { Vendor::Any => "other", Vendor::Amd => "amd", Vendor::Intel => "intel" }
    }
}

/// vendor_id of the first CPU in /proc/cpuinfo.
pub fn vendor_from_cpuinfo(s: &str) -> Vendor {
    for l in s.lines() {
        let Some((k, v)) = l.split_once(':') else { continue };
        if k.trim() != "vendor_id" { continue; }
        return match v.trim() { "GenuineIntel" => Vendor::Intel, "AuthenticAMD" | "HygonGenuine" => Vendor::Amd, _ => Vendor::Any };
    }
    Vendor::Any
}

/// The running CPU's vendor (read once). `Any` if unknown.
pub fn cpu_vendor() -> Vendor {
    static V: std::sync::OnceLock<Vendor> = std::sync::OnceLock::new();
    *V.get_or_init(|| vendor_from_cpuinfo(crate::cpuinfo_head()))
}

pub fn vendor_ok(t: &Tunable) -> bool { t.vendor == Vendor::Any || t.vendor == cpu_vendor() }

/// Hybrid (Alder Lake and later) core class.
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum CoreType { P, E }

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum Kind {
    /// Discrete strings; the live option list comes from [`Options`].
    Choice,
    /// Integer in [min, max] (files reporting 0x.. hex are parsed too).
    Int { min: i64, max: i64 },
    /// "1"/"0" in presets; written as Y/N or 1/0, matching what the file reports.
    Bool,
}

#[derive(Clone, Copy)]
pub enum Options {
    None,
    Fixed(&'static [&'static str]),
    /// Space-separated list in this file (relative to policy0).
    ListFile(&'static str),
    /// Options embedded in the value file: "always [madvise] never".
    Bracketed,
    /// `Bracketed`, and this list while nobody could read the file.
    BracketedOr(&'static [&'static str]),
    /// Space-separated list in this absolute file (e.g. cpuidle/available_governors).
    ListAt(&'static str),
    /// Computed from hardware (min freq, C-states, CCD roles…).
    Special,
}

#[derive(Clone, Copy)]
pub enum Target {
    File(&'static str),
    /// Same file name in every cpufreq/policy*.
    PerPolicy(&'static str),
    /// CPU wake latency for one hardware CCD, not every CPU globally.
    PerCcdCpu(&'static str, usize),
    /// Same file in the cpufreq policies covering one CCD (index into ccx_groups).
    PerCcdPolicy(&'static str, usize),
    /// Per-policy `boost` (6.11+), else global cpufreq/boost, else
    /// intel_pstate/no_turbo (inverted: the preset value stays "1 = turbo on").
    Boost,
    /// Same file in the cpufreq policies of one hybrid core class (Intel P/E).
    PerCoreType(&'static str, CoreType),
    /// Same file under every cpuN/ (e.g. power/energy_perf_bias).
    PerCpu(&'static str),
    /// intel_uncore_frequency/<domain>/<file> for every uncore domain.
    Uncore(&'static str),
    /// RAPL package-domain power limit in watts for the named constraint
    /// (long_term / short_term), on both the MSR and the MMIO interface.
    RaplWatts(&'static str),
    /// cur_state of the "TCC Offset" thermal cooling device (intel_tcc_cooling).
    TccOffset,
    /// Intel iGPU GT attribute: i915 card*/gt/gt*/<i915>, xe card*/device/tile*/gt*/freq0/<xe>.
    IntelGt { i915: &'static str, xe: &'static str },
    /// amd_x3d_vcache/<instance>/amd_x3d_mode, instance discovered at runtime.
    X3d,
    /// Per-policy scaling_min_freq from a sibling frequency file.
    MinFreq,
    /// Per-policy amd_pstate_floor_freq (kernel 7.1+, CPPC Performance Priority): the
    /// frequency firmware throttles to first when power/thermal limits bite. Same
    /// values as MinFreq (lowest_nonlinear / cpuinfo_min).
    FloorFreq,
    /// One scheduler feature bit in debugfs sched/features: written as NAME or NO_NAME.
    SchedFeature(&'static str),
    /// cpu*/cpuidle/state*/disable: keep states <= N enabled.
    CState,
    /// One NVMe namespace, assigned by sorted controller serial + namespace; 0/1 slots.
    NvmeQueue(&'static str, usize),
    /// APST PM QoS for the matching NVMe controller (slot sorted by serial).
    NvmeControllerLatency(usize),
    /// An existing F2FS sysfs instance, no blind mountpoint-based sysfs paths.
    F2fs(&'static str, usize),
    /// Running zram device's live physical-memory budget; does not reset swap.
    ZramMemLimit(usize),
    /// IRQ affinities for a class of PCI devices (GPU, NVMe, network).
    DeviceIrq(&'static str),
    /// IRQ affinities of one NVMe drive (slot as in NvmeQueue).
    NvmeIrq(usize),
    /// Network queue mask for one physical NIC class; masks expressed as CCD roles.
    NetQueueMask(&'static str),
    /// Same queue attribute on every whole disk (nvme, sd, mmcblk, vd).
    PerBlock(&'static str),
    /// machinecheck*/check_interval.
    Mce,
    /// power_dpm_force_performance_level of every amdgpu (vendor 0x1002) device.
    AmdgpuDpm,
    /// Firmware power mode of every AMD XDNA NPU, through the amdxdna driver's ioctl.
    NpuMode,
    /// PCI latency-timer byte (config offset 0x0D) of every PCI function.
    PciLatency,
    /// Unbound workqueue cpumask; value = CCD role.
    WqCpumask,
    /// /proc/sys/kernel/watchdog_cpumask: a CPU list, set by role like the workqueue mask.
    WatchdogCpumask,
    /// /proc/irq/N/smp_affinity_list for every IRQ; value = CCD role (best effort).
    Irq,
    /// cpu*/online of one CCD (never cpu0's).
    CcdPark,
    /// 802.11 power save of every wireless interface, through `iw` (no sysfs knob).
    WifiPowerSave,
    /// Per-link PCIe ASPM overrides: link/l1_aspm (+ l1_1_aspm, l1_2_aspm) of every PCI function.
    PciAspm,
    /// The same files of one NVMe drive's link (slot as in NvmeQueue); can also be switched off.
    PciAspmNvme(usize),
    /// The same files of the network adapters' links.
    PciAspmNetwork,
    /// cur_state of one PCIe_Port_Link_Speed_<port> cooling device (kernel 6.13+ bandwidth
    /// controller): the Nth port, sorted by address, whose downstream function is an NVMe
    /// drive or a network adapter. 0 = no cap, each step lowers the highest link speed by one generation.
    PcieLinkCap(usize),
    /// sched_ext BPF scheduler: starts / stops an scx_* binary (value = its name or "none").
    SchedExt,
    /// Mode of the scheduler; shares the scheduler transaction and original.
    SchedExtMode,
    /// The first of these files that exists (a knob that moved between
    /// kernel versions, e.g. sched_itmt_enabled: /proc/sys -> debugfs in 6.14).
    AnyFile(&'static [&'static str]),
    /// power/control (runtime PM) of every PCI function, except display
    /// devices, their sibling functions and the bridges above them, and
    /// drivers that manage runtime PM themselves (see RPM_DRIVER_DENY).
    PciRuntimePm,
    /// power/control of every USB device except HID and audio devices.
    UsbRuntimePm,
    /// One whitespace-separated number of a /proc/sys vector (0-based); the others are written back as read.
    Column(&'static str, usize),
    /// temp1_max (warning threshold) of every NVMe controller's hwmon, in °C.
    NvmeTempWarn,
    /// The same file of one drive (slot as in NvmeQueue).
    NvmeTempWarnOf(usize),
    /// Same attribute on every RX or TX queue of every physical NIC.
    NetQueueAttr(&'static str),
    /// Same attribute on every SCSI/ATA host (SATA link power management).
    ScsiHost(&'static str),
    /// power/pm_qos_latency_tolerance_us of every NVMe controller (APST ceiling).
    NvmeLatency,
    /// amdgpu panel power savings (ABM) level of every eDP connector.
    AmdgpuAbm,
    /// Wake-on-LAN of every physical Ethernet port, through `ethtool` (no sysfs knob).
    EthWol,
    /// Energy-Efficient Ethernet of every physical Ethernet port, through `ethtool --set-eee`.
    EthEee,
    /// `soft` block switch of every rfkill device of one type (bluetooth / wlan / wwan).
    /// Inverted for the user: 1 = radio enabled.
    Rfkill(&'static str),
    /// power/autosuspend_delay_ms of the USB devices `UsbRuntimePm` may touch.
    UsbAutosuspendMs,
    /// power/control of every AHCI port (`<pci device>/ata*`), TLP's AHCI_RUNTIME_PM for ports.
    AhciPortRuntime,
    /// `device/power/<attr>` of every ATA disk that supports runtime PM (control / autosuspend_delay_ms).
    AhciDisk(&'static str),
    /// ATA APM level (hdparm -B) of the Nth APM-capable ATA disk (sorted by serial, so
    /// the slot follows the drive, not sdX). One slot per disk = per-disk levels.
    DiskApm(usize),
    /// vm.dirty_bytes / dirty_background_bytes. Writing bytes zeroes the ratio
    /// twin, and 0 is not a valid bytes value, so while the system is in ratio
    /// mode the baseline records "ratio:<n>" and restore writes the ratio file.
    DirtyBytes { bytes: &'static str, ratio: &'static str },
    /// Same attribute under every physical network interface (/sys/class/net/<if>/<attr>).
    NetIf(&'static str),
    /// discard/<attr> of every mounted btrfs file system (/sys/fs/btrfs/<uuid>/discard).
    BtrfsDiscard(&'static str),
    /// One attribute of every mounted F2FS volume (unlike `F2fs`, bound to no slot).
    F2fsAll(&'static str),
    /// debugfs sched/domains/cpu*/domain*/<attr> of every CPU's scheduling domain whose `name` is the given level (SMT / MC / PKG).
    SchedDomain(&'static str, &'static str),
    /// Every file in /sys that one of these patterns names; `*` stands for (a part of) one path component.
    Glob(&'static [&'static str]),
    /// link/clkpm (clock power management) of every PCIe link, with the exceptions of `PciAspm`.
    PciLinkClkpm,
}

pub struct Tunable {
    pub key: &'static str,
    pub group: &'static str,
    pub label: &'static str,
    pub help: &'static str,
    pub kind: Kind,
    pub options: Options,
    pub target: Target,
    /// Lives under debugfs (needs it mounted; root-only readable).
    pub debugfs: bool,
    /// Everybody sees the file, only root may read it (mode 0600): users read root's copy.
    pub root_only: bool,
    /// Only offered on this CPU vendor.
    pub vendor: Vendor,
}

impl Tunable {
    /// Can cost more than speed: only the user decides, never autotune by itself (`tunerisk`).
    pub fn risky(&self) -> bool { tunerisk::risk(self.key) >= Risk::High }
}

const fn t(key: &'static str, group: &'static str, label: &'static str, help: &'static str,
           kind: Kind, options: Options, target: Target) -> Tunable {
    Tunable { key, group, label, help, kind, options, target, debugfs: false, root_only: false, vendor: Vendor::Any }
}
const fn int(min: i64, max: i64) -> Kind { Kind::Int { min, max } }
const fn dbg(mut x: Tunable) -> Tunable { x.debugfs = true; x }
const fn root(mut x: Tunable) -> Tunable { x.root_only = true; x }
const fn amd(mut x: Tunable) -> Tunable { x.vendor = Vendor::Amd; x }
const fn intel(mut x: Tunable) -> Tunable { x.vendor = Vendor::Intel; x }
const BR: Options = Options::Bracketed;
const NO: Options = Options::None;

/// Keys that hot-plug CPUs: applied after every other knob, restored before them.
pub const HOTPLUG_KEYS: &[&str] = &["cpu.smt", "cpu.ccd_park"];
/// After each cpu*/online or smt/control write.
pub const HOTPLUG_SETTLE_WRITE: std::time::Duration = std::time::Duration::from_millis(5);
/// After a whole hot-plug knob, before sysfs is read again.
pub const HOTPLUG_SETTLE: std::time::Duration = std::time::Duration::from_millis(50);
/// Between two ordinary knobs.
pub const KNOB_GAP: std::time::Duration = std::time::Duration::from_millis(2);

/// A global row and the narrower rows it makes redundant: they write the same files, or (dynamic
/// EPP, the dirty byte limits) the kernel undoes them. While the global row is in a preset - with
/// `when`, only at that value - the narrower rows are skipped on apply and greyed out in the GUI.
/// The per-CCD / P/E-core governor, EPP and boost rows are not here: they refine the global row
/// on purpose (applied after it; built-in presets and autotune rely on that).
pub const SHADOWS: &[(&str, Option<&str>, &[&str])] = &[
    // irq.nvme covers its drives as well: a row under two global rows stands in the list of both.
    ("irq.affinity", None, &["irq.nvme", "irq.nvme1", "irq.nvme2", "irq.network", "irq.nvidia"]),
    ("irq.nvme", None, &["irq.nvme1", "irq.nvme2"]),
    ("pci.aspm_links", None, &["pci.aspm_nvme1", "pci.aspm_nvme2", "pci.aspm_network"]),
    ("nvme.temp_warn_c", None, &["nvme1.temp_warn_c", "nvme2.temp_warn_c"]),
    ("blk.iostats", None, &["blk.nvme1.iostats", "blk.nvme2.iostats"]),
    ("blk.max_sectors_kb", None, &["blk.nvme1.max_sectors_kb", "blk.nvme2.max_sectors_kb"]),
    ("blk.nomerges", None, &["blk.nvme1.nomerges", "blk.nvme2.nomerges"]),
    ("blk.wbt_lat_usec", None, &["blk.nvme1.wbt_lat_usec", "blk.nvme2.wbt_lat_usec"]),
    ("blk.scheduler", None, &["blk.nvme1.scheduler", "blk.nvme2.scheduler"]),
    ("blk.read_ahead_kb", None, &["blk.nvme1.read_ahead_kb", "blk.nvme2.read_ahead_kb"]),
    ("blk.nr_requests", None, &["blk.nvme1.nr_requests", "blk.nvme2.nr_requests"]),
    ("blk.rq_affinity", None, &["blk.nvme1.rq_affinity", "blk.nvme2.rq_affinity"]),
    ("pm.nvme_latency_us", None, &["pm.nvme1_latency_us", "pm.nvme2_latency_us"]),
    ("cpu.wake_latency_us", None, &["cpu.wake_latency_ccd0", "cpu.wake_latency_ccd1"]),
    ("cpu.dynamic_epp", Some("enabled"), &["cpu.epp", "cpu.epp_ccd0", "cpu.epp_ccd1", "cpu.epp_pcore", "cpu.epp_ecore"]),
    ("vm.dirty_bytes", None, &["vm.dirty_ratio"]),
    ("vm.dirty_background_bytes", None, &["vm.dirty_background_ratio"]),
    ("kernel.rcu_normal", Some("1"), &["kernel.rcu_expedited"]),
    ("mm.damon_reclaim", Some("1"), &["mm.damon_lru_sort"]),  // only one DAMON user of physical memory at a time: EBUSY
    ("net.ip_early_demux", Some("0"), &["net.tcp_early_demux", "net.udp_early_demux"]),
    ("fs.btrfs_dynamic_reclaim", Some("1"), &["fs.btrfs_reclaim_pct"]),  // the threshold is the kernel's then: EINVAL
];

/// A global row and the narrower rows that refine it: they are applied after it and both may stand in one preset. While
/// the narrower rows disagree the global one reads "mixed". Unlike SHADOWS nothing is skipped here.
pub const REFINES: &[(&str, &[&str])] = &[
    ("cpu.governor", &["cpu.governor_ccd0", "cpu.governor_ccd1"]),
    ("cpu.epp", &["cpu.epp_ccd0", "cpu.epp_ccd1", "cpu.epp_pcore", "cpu.epp_ecore"]),
    ("cpu.boost", &["cpu.boost_ccd0", "cpu.boost_ccd1"]),
];

/// The rows that set a part of what `key` sets.
pub fn narrower(key: &str) -> impl Iterator<Item = &'static str> + '_ {
    let shadows = SHADOWS.iter().filter(move |(g, _, _)| *g == key).flat_map(|(_, _, k)| k.iter().copied());
    REFINES.iter().filter(move |(g, _)| *g == key).flat_map(|(_, k)| k.iter().copied()).chain(shadows)
}

/// Whether `a` sets a part of what `b` sets, or the other way round.
pub fn nested(a: &str, b: &str) -> bool { narrower(a).any(|k| k == b) || narrower(b).any(|k| k == a) }

/// What `current` says about a row whose files disagree or hold no value the row offers. It describes the machine and
/// cannot be written: in a preset it means "this row is left to the narrower ones". Presets saved from the live
/// readback of an earlier version hold such words.
pub fn summary_word(v: &str) -> bool {
    matches!(v, "mixed" | "custom" | "stock (per driver)")
        || v.strip_prefix("offline ").is_some_and(|c| c.starts_with(|c: char| c.is_ascii_digit()))
        || v.strip_suffix(" kHz").is_some_and(|n| !n.is_empty() && n.bytes().all(|b| b.is_ascii_digit()))
}

fn is_summary(v: &Value) -> bool { v.as_str().is_some_and(|s| summary_word(s.trim())) }

/// `values` without its summaries: what is left can be validated and written.
pub fn without_summaries(values: &Map<String, Value>) -> Map<String, Value> {
    values.iter().filter(|(_, v)| !is_summary(v)).map(|(k, v)| (k.clone(), v.clone())).collect()
}

/// (shadowed key, global key) for every key of `values` that a global key in `values` shadows.
pub fn shadowed(values: &Map<String, Value>) -> Vec<(&'static str, &'static str)> {
    let mut out = Vec::new();
    for &(global, when, keys) in SHADOWS {
        let Some(v) = values.get(global).filter(|v| !is_summary(v)) else { continue };
        if when.is_some_and(|w| v.as_str() != Some(w)) { continue; }
        for &k in keys {
            if values.contains_key(k) && !out.iter().any(|(x, _)| *x == k) { out.push((k, global)); }
        }
    }
    out
}

pub const TUNABLES: &[Tunable] = &[
    // ── CPU ───────────────────────────────────────────────────────────────
    amd(t("cpu.pstate_status", "CPU", "amd-pstate mode",
      "active = EPP/CPPC decides frequency (recommended on Zen 2+); guided = kernel sets a floor, firmware the rest; passive = legacy governor control. Leave on active unless you have a specific reason: guided/passive exist mainly for older firmware or debugging odd boost behaviour. Changing it resets every per-policy governor/EPP value underneath, which is why this row is always applied first and restored last of the non-hot-plug rows.",
      Kind::Choice, Options::Fixed(&["active", "guided", "passive"]), Target::File("/sys/devices/system/cpu/amd_pstate/status"))),
    intel(t("cpu.intel_pstate_status", "CPU", "intel_pstate mode",
      "active = the CPU's own HWP (Speed Shift) logic picks the frequency and the governor/EPP rows below are hints to it - the right mode on every HWP-capable Intel CPU (6th gen and later). passive = intel_pstate becomes a plain cpufreq driver ('intel_cpufreq') driven by a kernel governor such as schedutil: useful only for comparing governors or on firmware with broken HWP. 'off' is deliberately not offered (it unloads frequency control entirely). Changing it resets every per-policy governor/EPP/limit underneath, so it is applied before any of them.",
      Kind::Choice, Options::Fixed(&["active", "passive"]), Target::File("/sys/devices/system/cpu/intel_pstate/status"))),
    amd(t("cpu.dynamic_epp", "CPU", "Dynamic EPP (amd-pstate)",
      "Kernel 7.x amd-pstate feature: switches every policy's EPP automatically with the power source (AC = performance-leaning, battery = power-leaning). While enabled the kernel owns EPP, so the global and per-CCD EPP rows below are refused (EBUSY) or overridden on the next AC/battery change - applied right after the pstate mode so 'disabled' lands before any EPP row; disable it when you tune EPP by hand or per game.",
      Kind::Choice, Options::Fixed(&["enabled", "disabled"]), Target::File("/sys/devices/system/cpu/amd_pstate/dynamic_epp"))),
    t("cpu.governor", "CPU", "Scaling governor",
      "In amd-pstate active mode this mostly gates EPP: 'performance' pins EPP to 0 regardless of the EPP row below, 'powersave' lets EPP decide. For gaming keep 'powersave' here and control behaviour with EPP instead - EPP has finer steps (5 levels vs 2) and swaps faster. Set 'performance' only for a fixed worst-case floor (e.g. Competitive preset) or on kernels/firmware where EPP is ignored. On a 2+ CCD chip this row is hidden - set Governor · CCD0 and · CCD1 instead (to the same value, if you want one governor for the whole chip); a single-CCD chip has no CCD rows, so this is the only place to set it.",
      Kind::Choice, Options::ListFile("scaling_available_governors"), Target::PerPolicy("scaling_governor")),
    t("cpu.epp", "CPU", "Energy-performance preference",
      "EPP hint to CPPC firmware (active mode), five steps from most aggressive to most efficient. Needs governor 'powersave' to take effect. Pick by scenario: competitive/latency-sensitive -> performance; general gaming on AC -> balance_performance (usually indistinguishable in fps, noticeably cooler/quieter); on battery or light desktop work -> balance_power; power -> power-priority, expect lower sustained clocks. If frame times feel spiky right after a load change, try balance_performance before touching anything else - that spikiness is often EPP being too cautious to boost. On a 2+ CCD chip this row is hidden - set EPP · CCD0 and · CCD1 instead; a single-CCD chip has no CCD rows, so this is the only place to set it. Kernels that accept raw values (amd-pstate since 7.1, intel_pstate with HWP) also offer steps in between, from 0 = performance to 255 = power.",
      Kind::Choice, Options::ListFile("energy_performance_available_preferences"), Target::PerPolicy("energy_performance_preference")),
    amd(t("cpu.epp_boost", "CPU", "amd-pstate epp_boost",
      "Per-core EPP boost (amd_pstate.epp_boost, global; the patch series has no per-policy knob). Only on kernels with the (not upstream) epp_boost patch; the row shows n/a otherwise. While it is on, the driver samples every core's busy share (at most every 10 ms) and gives a core that is at least half busy the performance EPP for as long as it stays busy, whatever EPP its policy has; idle and lightly used cores keep the policy's efficient EPP. That is what a game's main thread needs when the package power is shared with the GPU: better 1 % lows without raising the whole package. Autotune turns it on for the Gaming and Throughput goals as a fixed part of the goal (no benchmark overrides it) and the Gaming / Competitive / Compile throughput presets carry it; off for power saving.",
      Kind::Bool, NO, Target::File("/sys/module/amd_pstate/parameters/epp_boost"))),
    t("cpu.boost", "CPU", "Core performance boost",
      "Turbo (core performance boost). Leave it on for normal use - this is not a fps knob, it only removes the clock ceiling above base. On Intel this drives intel_pstate/no_turbo (inverted, so 1 still means turbo on). Turn it off for two specific jobs: (1) thermal/fan-curve testing where you want repeatable numbers, (2) validating undervolt/Curve Optimizer offsets, since boost clocks typically first expose an unstable core (use the CO validation preset, which also widens C-states and shortens the MCE poll).",
      Kind::Bool, NO, Target::Boost),
    t("cpu.min_freq", "CPU", "Minimum frequency",
      "(Only 'cpuinfo_min' is offered on Intel: intel_pstate has no lowest-nonlinear file and HWP already avoids the inefficient range on its own.) lowest_nonlinear raises the CPU's idle floor to amd_pstate_lowest_nonlinear_freq (typically 400-600 MHz above the hardware minimum): frequencies below that point are inefficient on Zen, disproportionate wake-up latency for negligible power savings. Safe to enable for every scenario, including battery; the lowest-risk, no-downside row on this whole tab.",
      Kind::Choice, Options::Special, Target::MinFreq),
    amd(t("cpu.floor_freq", "CPU", "Floor frequency (power-limit throttle target)",
      "Kernel 7.1+ on CPUs with AMD 'CPPC Performance Priority' (row shows n/a everywhere else, including Zen 5 mobile as of now). When a package power or thermal limit forces the platform to throttle, firmware first drops the core to this floor before going lower still. The kernel default is the nominal frequency, which is what you want while gaming or compiling on a power-limited laptop (sustained clocks stay high, only the boost above them is shed). cpuinfo_min lets a power-saving profile throttle all the way down; lowest_nonlinear keeps the efficient region. Threads of one core should share one value (SMT siblings are written together).",
      Kind::Choice, Options::Special, Target::FloorFreq)),
    // Per-CCD overrides: applied after the global rows above, so a preset can
    // set everything and then split the dies (e.g. V-Cache die performance,
    // frequency die balance_power while it only hosts IRQs and background work).
    amd(t("cpu.governor_ccd0", "CPU", "Governor · CCD0",
      "Scaling governor for CCD0's CPUs (the global 'Scaling governor' row is hidden on 2+ CCD chips - this and the CCD1 row are how you set it). Set both CCD rows the same for one governor across the whole chip, or split them for asymmetric behaviour: powersave on the CCD whose EPP row you are actually using, since 'performance' here pins EPP and makes the EPP row moot.",
      Kind::Choice, Options::ListFile("scaling_available_governors"), Target::PerCcdPolicy("scaling_governor", 0))),
    amd(t("cpu.governor_ccd1", "CPU", "Governor · CCD1",
      "Scaling governor for CCD1's CPUs (the global row is hidden on 2+ CCD chips). See the CCD0 row for how to set this.",
      Kind::Choice, Options::ListFile("scaling_available_governors"), Target::PerCcdPolicy("scaling_governor", 1))),
    amd(t("cpu.epp_ccd0", "CPU", "EPP · CCD0",
      "EPP for CCD0's CPUs (the global EPP row is hidden on 2+ CCD chips - this and the CCD1 row are how you set it). Needs governor 'powersave' on CCD0 (see the Governor · CCD0 row) - 'performance' pins EPP and this row becomes moot. Concrete split for a V-Cache part: CCD0 = V-Cache -> performance here (the game runs there); CCD1 = frequency die -> balance_power on its own row, since it is mostly idle plus background/IRQ work during a game. That is exactly what the Gaming X3D and Competitive presets set (wq/irq affinity also point at CCD1).",
      Kind::Choice, Options::ListFile("energy_performance_available_preferences"), Target::PerCcdPolicy("energy_performance_preference", 0))),
    amd(t("cpu.epp_ccd1", "CPU", "EPP · CCD1",
      "EPP for CCD1's CPUs (the global row is hidden on 2+ CCD chips). Needs governor 'powersave' on CCD1 (Governor · CCD1 row). See the CCD0 row for the usual split.",
      Kind::Choice, Options::ListFile("energy_performance_available_preferences"), Target::PerCcdPolicy("energy_performance_preference", 1))),
    amd(t("cpu.boost_ccd0", "CPU", "Boost · CCD0",
      "Turbo for CCD0's CPUs only (needs kernel 6.11+ with per-policy boost; shows n/a otherwise, use the global Boost row instead). Use this to trade one die's headroom for the other's: turn boost off on the idle/background CCD so its heat and power budget go to the CCD doing the work.",
      Kind::Bool, NO, Target::PerCcdPolicy("boost", 0))),
    amd(t("cpu.boost_ccd1", "CPU", "Boost · CCD1",
      "Turbo for CCD1's CPUs only (needs kernel 6.11+ with per-policy boost). See the CCD0 row for why you would split this.",
      Kind::Bool, NO, Target::PerCcdPolicy("boost", 1))),
    amd(t("cpu.max_freq_ccd0", "CPU", "Max frequency · CCD0 (kHz)",
      "Hard frequency ceiling (kHz) for CCD0's CPUs, independent of boost/EPP. The kernel clamps whatever you enter to the hardware's real range, so an oversized value is harmless - it just becomes the hardware max. Two uses: (1) cap the non-gaming CCD low (e.g. 3500000 = 3.5 GHz) to keep it cool and quiet while it only handles background work; (2) cap a whole CCD during thermal testing instead of disabling boost outright, for a repeatable non-zero ceiling. Leave unchecked for normal gaming.",
      int(400_000, 7_000_000), NO, Target::PerCcdPolicy("scaling_max_freq", 0))),
    amd(t("cpu.max_freq_ccd1", "CPU", "Max frequency · CCD1 (kHz)",
      "Hard frequency ceiling (kHz) for CCD1's CPUs. See the CCD0 row for the two common uses (capping the idle CCD, or repeatable thermal tests).",
      int(400_000, 7_000_000), NO, Target::PerCcdPolicy("scaling_max_freq", 1))),
    // ── Intel (intel_pstate / hybrid / uncore / RAPL / TCC) ───────────────
    // After the global governor/EPP/boost rows, so the P/E-core overrides win.
    intel(t("cpu.hwp_dynamic_boost", "CPU", "HWP dynamic boost",
      "intel_pstate raises the HWP minimum for a moment when a task wakes up after waiting on I/O, so a thread that just got its data back does not start at the idle clock. 1 = on: lower wake-up latency for bursty, I/O-bound work (asset streaming, shader compiles) at a small idle-power cost; the Intel gaming presets turn it on. 0 = the kernel default. Only takes effect in active mode with HWP.",
      Kind::Bool, NO, Target::File("/sys/devices/system/cpu/intel_pstate/hwp_dynamic_boost"))),
    intel(t("cpu.max_perf_pct", "CPU", "Max performance (%)",
      "Global intel_pstate ceiling as a percentage of the highest turbo P-state, applied on top of every policy's scaling_max_freq. 100 = no cap. A lower value (e.g. 70-80) is the simplest way to take the top, least efficient turbo bins away on battery or for a quiet profile without disabling turbo outright. Applied before the minimum row; the kernel refuses a max below the current min.",
      int(1, 100), NO, Target::File("/sys/devices/system/cpu/intel_pstate/max_perf_pct"))),
    intel(t("cpu.min_perf_pct", "CPU", "Min performance (%)",
      "Global intel_pstate floor as a percentage of the highest P-state (stock is the hardware minimum, usually 15-20%). Raising it keeps clocks up between bursts - a blunt latency tool that costs idle power and heat on every core; prefer EPP · P-cores = performance first. Cannot exceed Max performance.",
      int(1, 100), NO, Target::File("/sys/devices/system/cpu/intel_pstate/min_perf_pct"))),
    intel(t("cpu.epb", "CPU", "Energy-performance bias (EPB)",
      "Legacy IA32_ENERGY_PERF_BIAS per CPU, 0 (performance) … 15 (power saving); 6 is the normal default. With HWP active EPP is what matters and EPB mostly steers uncore/package decisions. Shows n/a when the kernel does not expose power/energy_perf_bias.",
      int(0, 15), NO, Target::PerCpu("power/energy_perf_bias"))),
    intel(t("cpu.epp_pcore", "CPU", "EPP · P-cores",
      "EPP for the performance cores only (/sys/devices/cpu_core/cpus). The game's main threads live here: performance for competitive play, balance_performance for everything else. Applied after the global EPP row, so a preset can set everything to balance_performance and then push only the P-cores. Needs governor 'powersave' (active mode).",
      Kind::Choice, Options::ListFile("energy_performance_available_preferences"), Target::PerCoreType("energy_performance_preference", CoreType::P))),
    intel(t("cpu.epp_ecore", "CPU", "EPP · E-cores",
      "EPP for the efficient cores only (/sys/devices/cpu_atom/cpus). During a game they mostly run background work, IRQs and helper threads: balance_power keeps them from eating the package power budget the P-cores and the dGPU could use, which on a laptop often raises the P-cores' sustained clock.",
      Kind::Choice, Options::ListFile("energy_performance_available_preferences"), Target::PerCoreType("energy_performance_preference", CoreType::E))),
    intel(t("cpu.max_freq_pcore", "CPU", "Max frequency · P-cores (kHz)",
      "Frequency ceiling for the P-cores, independent of turbo/EPP; the kernel clamps to the real range. Use it to cut the last turbo bins (a big share of the voltage and heat) while keeping all-core clocks, e.g. 4800000 on a 5.3 GHz part.",
      int(400_000, 7_000_000), NO, Target::PerCoreType("scaling_max_freq", CoreType::P))),
    intel(t("cpu.max_freq_ecore", "CPU", "Max frequency · E-cores (kHz)",
      "Frequency ceiling for the E-cores. Capping them (e.g. 3000000) while a game runs on the P-cores frees package power and thermal headroom for the P-cores at almost no cost to background work.",
      int(400_000, 7_000_000), NO, Target::PerCoreType("scaling_max_freq", CoreType::E))),
    intel(t("cpu.uncore_max_khz", "CPU", "Uncore max frequency (kHz)",
      "Ceiling of the uncore (ring/fabric, L3, memory path) from intel_uncore_frequency. Lowering it saves several watts of package power on battery at the cost of memory latency and L3 bandwidth - bad for games, fine for desktop work. Applied before the minimum row.",
      int(400_000, 8_000_000), NO, Target::Uncore("max_freq_khz"))),
    intel(t("cpu.uncore_min_khz", "CPU", "Uncore min frequency (kHz)",
      "Floor of the uncore clock. Raising it (up to the max) removes the ramp-up delay of the ring/memory path after idle - a small but measurable win in frame-time consistency for latency-sensitive games, paid for with idle package power. Leave at the stock minimum on battery.",
      int(400_000, 8_000_000), NO, Target::Uncore("min_freq_khz"))),
    intel(t("cpu.rapl_pl1", "CPU", "RAPL PL1 · long term (W)",
      "Package sustained power limit, written to both RAPL interfaces (MSR intel-rapl and MMIO intel-rapl-mmio). On a Legion the EC also programs PL1 through the firmware attribute 'ppt_pl1_spl' and re-programs it on every platform-profile change, so prefer the Firmware Attributes tab (Custom profile) and use this row for testing or on machines without that attribute. Lower = cooler and quieter, higher = more sustained all-core clock if cooling allows. The highest value is the one the firmware names for 'ppt_pl1_spl'; where it names none, the CPU's rated power or the value at startup, whichever is higher. The CPU follows the lower of the two interfaces.",
      int(5, 250), NO, Target::RaplWatts("long_term"))),
    intel(t("cpu.rapl_pl2", "CPU", "RAPL PL2 · short term (W)",
      "Package short-term (turbo burst) power limit on both RAPL interfaces. Same caveat as PL1: the EC's 'ppt_pl2_sppt' firmware attribute rewrites it on a profile change. Keep it >= PL1.",
      int(5, 250), NO, Target::RaplWatts("short_term"))),
    intel(t("cpu.tcc_offset", "CPU", "TCC offset (°C below TjMax)",
      "Thermal Control Circuit activation offset (intel_tcc_cooling): the CPU starts throttling this many degrees below TjMax (e.g. 105 °C - 10 = 95 °C). Keeps a laptop's surface and fans calmer under sustained load and trims the hottest, least efficient turbo; 0 = stock. Not an undervolt: voltage is unchanged, the ceiling just arrives earlier.",
      int(0, 63), NO, Target::TccOffset)),
    amd(t("cpu.x3d_mode", "CPU", "3D V-Cache CCD preference",
      "amd_x3d_vcache driver hint (kernel 6.13+, X3D chips only) telling the scheduler which CCD to prefer for new threads. cache = V-Cache CCD first: right for almost every game, since large working sets (open-world titles, simulation-heavy games, emulators) benefit most from the extra L3. frequency = the higher-clocked CCD: better for single-threaded or clock-sensitive work (compiling, older/less cache-hungry engines, clock-bound benchmarks). Combine with the launch affinity in the Game launch tab to actually pin the game process, not just hint the scheduler. Written with a 3 s timeout: some BIOS/AGESA versions stall in the ACPI call; a timeout is reported as a failure for this row but does not block the rest of Apply.",
      Kind::Choice, Options::Fixed(&["frequency", "cache"]), Target::X3d)),
    t("cpu.idle_governor", "CPU", "cpuidle governor",
      "Which algorithm picks the C-state for an idle CPU. menu = the long-time default, predicts idle length from recent history and is tuned for older, deeper C-state tables. teo (timer events oriented) = looks at when the next timer is due and how often recent predictions were wrong; on modern CPUs with few C-states (Zen: C1/C2/C3) it usually picks the right state more often - fewer too-deep entries under light load (less wake latency) and fewer too-shallow ones at idle (less power). Takes effect immediately, safe to switch back.",
      Kind::Choice, Options::ListAt("/sys/devices/system/cpu/cpuidle/available_governors"), Target::File("/sys/devices/system/cpu/cpuidle/current_governor")),
    t("cpu.cstate_max", "CPU", "Deepest C-state kept",
      "Disables every C-state deeper than the one you pick, on every CPU. Two reasons to touch this: (1) input-latency chasing - deep C-states add microseconds of wake-up jitter on the way back to full clock, so capping to a shallower state trims worst-case latency at the cost of idle power and heat; (2) Curve Optimizer validation - the transition out of a deep idle state back to boost clock is exactly where a marginal core first crashes, so capping C-states while dialing in offsets (paired with a short MCE poll interval) surfaces instability faster than gaming normally would. Day-to-day/battery use: leave at 'all enabled'. Meant to be temporary, not a permanent setting.",
      Kind::Choice, Options::Special, Target::CState),
    t("cpu.wake_latency_us", "CPU", "CPU wake-up latency limit (µs)",
      "Per-CPU PM QoS resume-latency constraint (cpuN/power/pm_qos_resume_latency_us). Both cpuidle governors (menu and teo) skip every idle state whose exit latency is above this value, so it is the fine-grained, reversible sibling of 'Deepest C-state kept': instead of naming a state you give the wake-up time you can accept, and the kernel keeps every state that is fast enough. 0 = no constraint (the kernel default - every C-state allowed). Example on Zen: C1 exits in ~1 µs, C2 in tens of µs, C3/CC6 in hundreds; a limit just below the deepest state's latency trims the worst-case wake-up jitter while keeping the shallow savings. The cost is the same as capping C-states: idle power, heat and - on a laptop - less boost headroom for the busy cores, because sleeping cores no longer hand their share of the power budget back. The special 'n/a' value (poll forever, no idle at all) is deliberately not offered.",
      int(0, 100_000), NO, Target::PerCpu("power/pm_qos_resume_latency_us")),
    t("cpu.wake_latency_ccd0", "CPU", "Wake latency CCD0 (µs)",
      "Per-CPU resume latency QoS only on CCD0. 0 is unrestricted; nonzero constrains deepest allowable idle state. When these CCD rows are used, do not also apply the global wake latency knob.",
      int(0, 100_000), NO, Target::PerCcdCpu("power/pm_qos_resume_latency_us", 0)),
    t("cpu.wake_latency_ccd1", "CPU", "Wake latency CCD1 (µs)",
      "Per-CPU resume latency QoS only on CCD1. A tight limit saves wake-up time at the cost of idle power/boost headroom. Requires a real second CCD.",
      int(0, 100_000), NO, Target::PerCcdCpu("power/pm_qos_resume_latency_us", 1)),
    t("cpu.schedutil_rate_limit_us", "CPU", "schedutil rate limit (µs)",
      "Only exists while the governor is schedutil (amd-pstate guided/passive, intel_cpufreq, acpi-cpufreq). Minimum time between two frequency requests from the scheduler. Lower = the clock follows load changes sooner (snappier, more requests); higher = fewer changes and less overhead, at the price of reacting later to bursts. Has no effect in amd-pstate / intel_pstate active mode, where the hardware (CPPC/HWP) picks the frequency on its own.",
      int(0, 1_000_000), NO, Target::File("/sys/devices/system/cpu/cpufreq/schedutil/rate_limit_us")),
    t("clock.source", "CPU", "Clocksource",
      "The clock the kernel reads for every timestamp (gettimeofday, clock_gettime, scheduler and timer bookkeeping). tsc = the CPU's own counter, read in user space in a few nanoseconds: the only right choice whenever it is offered. hpet / acpi_pm are fallbacks the kernel switches to when it has judged the TSC unstable at boot (a firmware quirk, a bad resume); they cost a slow device read - often a microsecond or more - on every time query, which games and browsers make hundreds of thousands of times per second: frame rates can drop by a large fraction. A clock the kernel has ruled out is no longer in the list, so picking tsc here is safe when it is listed. Autotune repairs this row to tsc for every goal and never benchmarks it.",
      Kind::Choice, Options::ListAt("/sys/devices/system/clocksource/clocksource0/available_clocksource"), Target::File("/sys/devices/system/clocksource/clocksource0/current_clocksource")),
    // Hand-set rows with estimated effects (effects.rs)
    t("cpu.umwait_c02", "CPU", "Light sleep for waiting programs",
      "Lets programs that wait with UMWAIT use the deeper C0.2 state. Intel processors with WAITPKG only (12th generation, Atom Tremont and newer).",
      Kind::Bool, NO, Target::File("/sys/devices/system/cpu/umwait_control/enable_c02")),
    t("cpu.umwait_max_time", "CPU", "Longest light sleep",
      "Clock ticks a program may sleep with UMWAIT at once. Intel processors with WAITPKG only (12th generation, Atom Tremont and newer).",
      Kind::Choice, Options::Fixed(&["0", "10000", "50000", "100000", "200000", "1000000"]), Target::File("/sys/devices/system/cpu/umwait_control/max_time")),
    t("cpu.intel_ee", "CPU", "Thrifty turbo",
      "The CPU holds back turbo when it expects little gain. Only on some Intel desktop processors with hardware P-states.",
      Kind::Bool, NO, Target::File("/sys/devices/system/cpu/intel_pstate/energy_efficiency")),
    t("cpu.intel_c1_demotion", "CPU", "Prefer the light idle state",
      "The CPU chooses C1 instead of a deeper state when it is woken often. Only on Intel processors where the kernel offers it. Needs a recent kernel.",
      Kind::Bool, NO, Target::File("/sys/devices/system/cpu/intel_c1_demotion")),
    t("cpu.acpi_latency_factor", "CPU", "How long idle must last",
      "Sleep must last this many times the wake-up time before a deep state is chosen. Only for processors that use the ACPI idle driver. Read when the idle states are set up, for example at the next change of the power source.",
      int(1, 20), NO, Target::File("/sys/module/processor/parameters/latency_factor")),
    t("cpu.ondemand_up_threshold", "CPU", "ondemand: load for full clock",
      "Load in percent at which the governor jumps to the highest clock. Shown only while this governor is in use.",
      int(1, 100), NO, Target::Glob(&["/sys/devices/system/cpu/cpufreq/ondemand/up_threshold", "/sys/devices/system/cpu/cpufreq/policy*/ondemand/up_threshold"])),
    t("cpu.ondemand_sampling_us", "CPU", "ondemand: look interval",
      "Microseconds between two looks at the load. Shown only while this governor is in use.",
      int(1000, 1_000_000), NO, Target::Glob(&["/sys/devices/system/cpu/cpufreq/ondemand/sampling_rate", "/sys/devices/system/cpu/cpufreq/policy*/ondemand/sampling_rate"])),
    t("cpu.ondemand_down_factor", "CPU", "ondemand: stay at full clock",
      "Looks that are skipped while the clock is at its highest. Shown only while this governor is in use.",
      int(1, 1000), NO, Target::Glob(&["/sys/devices/system/cpu/cpufreq/ondemand/sampling_down_factor", "/sys/devices/system/cpu/cpufreq/policy*/ondemand/sampling_down_factor"])),
    t("cpu.ondemand_io_busy", "CPU", "ondemand: disk waits count as load",
      "Time spent waiting for the disk raises the clock too. Shown only while this governor is in use.",
      Kind::Bool, NO, Target::Glob(&["/sys/devices/system/cpu/cpufreq/ondemand/io_is_busy", "/sys/devices/system/cpu/cpufreq/policy*/ondemand/io_is_busy"])),
    t("cpu.ondemand_powersave_bias", "CPU", "ondemand: lean to saving",
      "Lowers every chosen clock by this many tenths of a percent. Shown only while this governor is in use.",
      int(0, 1000), NO, Target::Glob(&["/sys/devices/system/cpu/cpufreq/ondemand/powersave_bias", "/sys/devices/system/cpu/cpufreq/policy*/ondemand/powersave_bias"])),
    t("cpu.conservative_up_threshold", "CPU", "conservative: load to speed up",
      "Load in percent above which the clock climbs one step. Shown only while this governor is in use. The slow down load must stay below the speed up load.",
      int(2, 100), NO, Target::Glob(&["/sys/devices/system/cpu/cpufreq/conservative/up_threshold", "/sys/devices/system/cpu/cpufreq/policy*/conservative/up_threshold"])),
    t("cpu.conservative_down_threshold", "CPU", "conservative: load to slow down",
      "Load in percent below which the clock drops one step. Shown only while this governor is in use. The slow down load must stay below the speed up load.",
      int(1, 99), NO, Target::Glob(&["/sys/devices/system/cpu/cpufreq/conservative/down_threshold", "/sys/devices/system/cpu/cpufreq/policy*/conservative/down_threshold"])),
    t("cpu.conservative_freq_step", "CPU", "conservative: size of a step",
      "How much of the highest clock one step is, in percent. Shown only while this governor is in use.",
      int(1, 100), NO, Target::Glob(&["/sys/devices/system/cpu/cpufreq/conservative/freq_step", "/sys/devices/system/cpu/cpufreq/policy*/conservative/freq_step"])),
    t("kvm.halt_poll_ns", "CPU", "Virtual machines: wait awake",
      "Nanoseconds a CPU keeps looking for new work after a virtual machine goes idle. Only for a computer that runs KVM virtual machines. Counts for virtual machines started after the change.",
      int(0, 2_000_000), NO, Target::File("/sys/module/kvm/parameters/halt_poll_ns")),
    t("kvm.halt_poll_grow_start", "CPU", "Virtual machines: first wait",
      "Length of the first awake wait, which then grows. Only for a computer that runs KVM virtual machines.",
      int(0, 1_000_000), NO, Target::File("/sys/module/kvm/parameters/halt_poll_ns_grow_start")),
    t("kvm.halt_poll_shrink", "CPU", "Virtual machines: shorten the wait",
      "Divides the awake wait by this number when it did not pay off. Only for a computer that runs KVM virtual machines.",
      int(0, 64), NO, Target::File("/sys/module/kvm/parameters/halt_poll_ns_shrink")),
    t("kvm.guest_halt_poll_ns", "CPU", "Inside a virtual machine: wait awake",
      "Nanoseconds this virtual machine keeps looking for work before it gives the CPU back. Only inside a virtual machine that uses the haltpoll governor.",
      int(0, 2_000_000), NO, Target::File("/sys/module/haltpoll/parameters/guest_halt_poll_ns")),
    // ── Memory ────────────────────────────────────────────────────────────
    t("thp.enabled", "Memory", "THP enabled",
      "Transparent HugePages: promotes small pages into 2 MB pages where possible, cutting TLB misses for large allocations. madvise = only for memory ranges the app explicitly opts into (Proton/DXVK/most game engines already do this) - the recommended default, no surprise stalls. always = the kernel tries everywhere, which can add a synchronous compaction stall the first time a large allocation needs a huge page; only worth it if you profiled a specific non-madvise-aware workload. never = off, for debugging a THP-related issue.",
      Kind::Choice, BR, Target::File("/sys/kernel/mm/transparent_hugepage/enabled")),
    t("thp.shmem_enabled", "Memory", "THP shmem",
      "Same idea as THP enabled above, but for tmpfs/shmem-backed memory (shared memory segments, some Wine/Proton prefixes, /dev/shm) instead of regular anonymous memory. advise = only where explicitly requested, matching the conservative default above; deny turns it off entirely for shmem specifically if you suspect it of a stutter without wanting to disable THP everywhere.",
      Kind::Choice, BR, Target::File("/sys/kernel/mm/transparent_hugepage/shmem_enabled")),
    t("thp.defrag", "Memory", "THP defrag",
      "How hard a page fault tries to obtain a huge page when one is not immediately free. defer+madvise = never block synchronously outside madvise regions, only try in the background - pairs with THP enabled=madvise for the lowest-stutter combination and is what the Gaming X3D preset uses. madvise alone still allows a synchronous compaction attempt inside madvise regions; defer+madvise removes that too. Leave 'always' as the kernel default only if you are not chasing stutter.",
      Kind::Choice, BR, Target::File("/sys/kernel/mm/transparent_hugepage/defrag")),
    t("thp.khugepaged_defrag", "Memory", "khugepaged defrag",
      "khugepaged periodically scans memory and compacts pages into huge pages in the background. 1 (default) = on; 0 = off, one less source of periodic background CPU/latency jitter, at the cost of huge pages building up more slowly for long-running processes. Worth setting 0 in any latency-focused preset; the memory-efficiency loss is minor over a gaming session's timescale.",
      Kind::Bool, NO, Target::File("/sys/kernel/mm/transparent_hugepage/khugepaged/defrag")),
    t("thp.mthp_16k", "Memory", "mTHP 16 KB anon",
      "Multi-size THP (kernel 6.8+): lets anonymous memory use 16 KB folios instead of only 4 KB or 2 MB pages. Mid-size folios cut TLB misses and page-fault count for mid-size allocations while wasting far less memory than 2 MB pages. inherit = follow THP enabled above; madvise = only regions that ask for huge pages; never = off (kernel default for these sizes). A reasonable trial is madvise for 64K-256K; measure before keeping it, gains are workload-dependent.",
      Kind::Choice, BR, Target::File("/sys/kernel/mm/transparent_hugepage/hugepages-16kB/enabled")),
    t("thp.mthp_32k", "Memory", "mTHP 32 KB anon",
      "Multi-size THP (kernel 6.8+): lets anonymous memory use 32 KB folios instead of only 4 KB or 2 MB pages. Mid-size folios cut TLB misses and page-fault count for mid-size allocations while wasting far less memory than 2 MB pages. inherit = follow THP enabled above; madvise = only regions that ask for huge pages; never = off (kernel default for these sizes). A reasonable trial is madvise for 64K-256K; measure before keeping it, gains are workload-dependent.",
      Kind::Choice, BR, Target::File("/sys/kernel/mm/transparent_hugepage/hugepages-32kB/enabled")),
    t("thp.mthp_64k", "Memory", "mTHP 64 KB anon",
      "Multi-size THP (kernel 6.8+): lets anonymous memory use 64 KB folios instead of only 4 KB or 2 MB pages. Mid-size folios cut TLB misses and page-fault count for mid-size allocations while wasting far less memory than 2 MB pages. inherit = follow THP enabled above; madvise = only regions that ask for huge pages; never = off (kernel default for these sizes). A reasonable trial is madvise for 64K-256K; measure before keeping it, gains are workload-dependent.",
      Kind::Choice, BR, Target::File("/sys/kernel/mm/transparent_hugepage/hugepages-64kB/enabled")),
    t("thp.mthp_128k", "Memory", "mTHP 128 KB anon",
      "Multi-size THP (kernel 6.8+): lets anonymous memory use 128 KB folios instead of only 4 KB or 2 MB pages. Mid-size folios cut TLB misses and page-fault count for mid-size allocations while wasting far less memory than 2 MB pages. inherit = follow THP enabled above; madvise = only regions that ask for huge pages; never = off (kernel default for these sizes). A reasonable trial is madvise for 64K-256K; measure before keeping it, gains are workload-dependent.",
      Kind::Choice, BR, Target::File("/sys/kernel/mm/transparent_hugepage/hugepages-128kB/enabled")),
    t("thp.mthp_256k", "Memory", "mTHP 256 KB anon",
      "Multi-size THP (kernel 6.8+): lets anonymous memory use 256 KB folios instead of only 4 KB or 2 MB pages. Mid-size folios cut TLB misses and page-fault count for mid-size allocations while wasting far less memory than 2 MB pages. inherit = follow THP enabled above; madvise = only regions that ask for huge pages; never = off (kernel default for these sizes). A reasonable trial is madvise for 64K-256K; measure before keeping it, gains are workload-dependent.",
      Kind::Choice, BR, Target::File("/sys/kernel/mm/transparent_hugepage/hugepages-256kB/enabled")),
    t("thp.mthp_512k", "Memory", "mTHP 512 KB anon",
      "Multi-size THP (kernel 6.8+): lets anonymous memory use 512 KB folios instead of only 4 KB or 2 MB pages. Mid-size folios cut TLB misses and page-fault count for mid-size allocations while wasting far less memory than 2 MB pages. inherit = follow THP enabled above; madvise = only regions that ask for huge pages; never = off (kernel default for these sizes). A reasonable trial is madvise for 64K-256K; measure before keeping it, gains are workload-dependent.",
      Kind::Choice, BR, Target::File("/sys/kernel/mm/transparent_hugepage/hugepages-512kB/enabled")),
    t("thp.mthp_1m", "Memory", "mTHP 1 MB anon",
      "Multi-size THP (kernel 6.8+): lets anonymous memory use 1 MB folios instead of only 4 KB or 2 MB pages. Mid-size folios cut TLB misses and page-fault count for mid-size allocations while wasting far less memory than 2 MB pages. inherit = follow THP enabled above; madvise = only regions that ask for huge pages; never = off (kernel default for these sizes). A reasonable trial is madvise for 64K-256K; measure before keeping it, gains are workload-dependent.",
      Kind::Choice, BR, Target::File("/sys/kernel/mm/transparent_hugepage/hugepages-1024kB/enabled")),
    t("thp.mthp_shmem_64k", "Memory", "mTHP 64 KB shmem",
      "64 KB folios for shared memory (memfd, Wine/Proton shared sections, some graphics buffers). within_size = only where the whole 64 KB lies inside the file, so almost no memory is wasted; advise = only where the program asks; always = everywhere, can waste memory in sparse files; inherit = follow THP shmem above; never = kernel default. Existing files keep their pages until they are written again.",
      Kind::Choice, BR, Target::File("/sys/kernel/mm/transparent_hugepage/hugepages-64kB/shmem_enabled")),
    t("thp.khp_max_ptes_none", "Memory", "khugepaged max_ptes_none",
      "How many empty (never-touched) 4 KB slots khugepaged accepts when collapsing a 2 MB range into a huge page. 511 (default) = collapse even an almost empty range, which fills in memory the program never used: with THP enabled=always this is the main source of RSS bloat. 0-64 = only collapse ranges that are really in use - much less wasted memory, huge pages still form where they help. With any mTHP size enabled the kernel only honours 0 or 511 for mTHP collapse (other values log a warning and act as 0). Has no effect with THP off.",
      int(0, 511), NO, Target::File("/sys/kernel/mm/transparent_hugepage/khugepaged/max_ptes_none")),
    t("thp.khp_pages_to_scan", "Memory", "khugepaged pages_to_scan",
      "Pages khugepaged examines per wake-up. Default 4096. Lower = gentler background scanning (less periodic CPU work and lock contention), huge pages form more slowly; higher = faster promotion for long-running processes at the cost of more background work.",
      int(8, 262_144), NO, Target::File("/sys/kernel/mm/transparent_hugepage/khugepaged/pages_to_scan")),
    t("thp.khp_scan_sleep_ms", "Memory", "khugepaged scan_sleep_millisecs",
      "Pause between khugepaged scan passes. Default 10000 (10 s). Longer = fewer background scan bursts (useful while gaming or on battery); shorter = huge pages form sooner.",
      int(0, 600_000), NO, Target::File("/sys/kernel/mm/transparent_hugepage/khugepaged/scan_sleep_millisecs")),
    t("thp.khp_max_ptes_swap", "Memory", "khugepaged max_ptes_swap",
      "How many of a 2 MB range's 4 KB pages may still sit in swap when khugepaged collapses the range into a huge page (default 64): the collapse then reads them back in, synchronously, from zram/zswap or disk. 0 = only collapse ranges that are fully resident, so background collapsing never causes swap-in I/O or decompression work behind a running program's back. Only matters with THP enabled and swap in use.",
      int(0, 511), NO, Target::File("/sys/kernel/mm/transparent_hugepage/khugepaged/max_ptes_swap")),
    t("thp.khp_alloc_sleep_ms", "Memory", "khugepaged alloc_sleep_millisecs",
      "How long khugepaged backs off after failing to allocate a huge page (memory fragmented). Default 60000. Longer = less futile compaction work under memory pressure.",
      int(0, 600_000), NO, Target::File("/sys/kernel/mm/transparent_hugepage/khugepaged/alloc_sleep_millisecs")),
    t("mm.lru_gen", "Memory", "MGLRU enabled mask",
      "Multi-Gen LRU feature bitmask: 0x1 core MGLRU, 0x2 batched leaf-PTE young-bit aging (scales reclaim cost to the accessed set instead of the whole address space - what keeps reclaim cheap for a game with a huge virtual address space but a much smaller hot set), 0x4 non-leaf PMD aging. 7 (all three) is the kernel default and normally the right value; clearing 0x2 makes reclaim scan cost grow with the game's total mapped memory rather than its working set, which shows up as reclaim-related stutter under pressure. Only change this if debugging MGLRU itself.",
      int(0, 7), NO, Target::File("/sys/kernel/mm/lru_gen/enabled")),
    t("mm.lru_gen_min_ttl", "Memory", "MGLRU min_ttl_ms",
      "Pages younger than this many milliseconds are never evicted, even under memory pressure - protects whatever you touched most recently (the game's active working set) from being paged out to make room elsewhere. 1000 (1s) is the kernel docs' thrashing-prevention example: under real pressure the kernel invokes the OOM killer instead of evicting protected pages, so something gets killed instead of the system slowing down. Only sensible with ample free RAM; 0 disables the protection (kernel default).",
      int(0, MGLRU_MAX_TTL_MS), NO, Target::File("/sys/kernel/mm/lru_gen/min_ttl_ms")),
    t("mm.ksm_run", "Memory", "KSM run",
      "KSM background-scans memory for identical pages across processes and merges them to save RAM - common in VM hosts, rarely useful for a single desktop/game session and pure scanning overhead when there is little page duplication. 0 = stop the scanner (recommended while gaming: one less periodic task competing for cache/memory bandwidth). 1 = run normally. 2 = stop and eagerly unmerge already-merged pages, useful once if you disabled KSM after it had already merged things and want the memory back immediately.",
      int(0, 2), NO, Target::File("/sys/kernel/mm/ksm/run")),
    t("mm.ksm_advisor", "Memory", "KSM scan advisor",
      "With KSM running: scan-time lets the kernel size the scanner's pages_to_scan itself so one full pass takes about advisor_target_scan_time (200 s), instead of a fixed rate - less scanning when little memory is mergeable. none = the fixed pages_to_scan (stock).",
      Kind::Choice, BR, Target::File("/sys/kernel/mm/ksm/advisor_mode")),
    t("thp.khp_max_ptes_shared", "Memory", "khugepaged max_ptes_shared",
      "How many of a 2 MB range's 4 KB pages may be shared with another process (after fork) when khugepaged collapses it into a huge page (default 256). Lower = fewer collapses that copy shared pages (less memory duplicated, less khugepaged work); higher = more huge pages for forked workers.",
      int(0, 511), NO, Target::File("/sys/kernel/mm/transparent_hugepage/khugepaged/max_ptes_shared")),
    t("thp.use_zero_page", "Memory", "THP huge zero page",
      "1 (stock) = a read fault on untouched anonymous memory maps the shared 2 MB zero page instead of allocating; 0 = a real huge page is allocated (and zeroed) on the first read. Matters for programs that read large zero-filled buffers before writing them.",
      Kind::Bool, NO, Target::File("/sys/kernel/mm/transparent_hugepage/use_zero_page")),
    t("vm.compact_unevictable_allowed", "Memory", "Compact unevictable pages",
      "1 (stock) = memory compaction may move mlocked (unevictable) pages; 0 = it leaves them alone, so a process that locked its memory (audio servers, some anti-cheat and real-time code) never takes a minor fault while compaction runs - at the cost of more fragmentation. PREEMPT_RT kernels default to 0.",
      Kind::Bool, NO, Target::File("/proc/sys/vm/compact_unevictable_allowed")),
    t("vm.dirtytime_expire_seconds", "Memory", "vm.dirtytime_expire_seconds",
      "With the lazytime mount option, how old an inode's timestamp-only change may get before it is written out (default 43200 = 12 h). Longer = fewer metadata writes (SSD wear, battery); shorter = timestamps on disk stay closer to the truth after a crash.",
      int(1, 2_147_483_647), NO, Target::File("/proc/sys/vm/dirtytime_expire_seconds")),
    t("vm.max_map_count", "Memory", "vm.max_map_count",
      "Ceiling on mmap() regions a single process may hold. Several modern Proton/DXVK titles (large open-world games especially) map more regions than the old distro default of 65530 and crash with an out-of-memory-looking error that is actually this limit. 2147483642 is the SteamOS/Proton-recommended value (effectively unlimited) and is what every gaming preset here sets; no real downside to leaving it this high on a desktop.",
      int(65_530, 2_147_483_642), NO, Target::File("/proc/sys/vm/max_map_count")),
    t("vm.swappiness", "Memory", "vm.swappiness",
      "How aggressively the kernel swaps out anonymous memory before reclaiming cache, 0-200. With zram/zswap (compressed RAM swap, fast) higher values are cheap and free more RAM for cache: 100-150 is reasonable. With real disk swap (slow), keep this low, 10-30, so swapping only happens under genuine pressure - 10 is what the gaming presets here use. No swap configured at all: this setting has no effect either way.",
      int(0, 200), NO, Target::File("/proc/sys/vm/swappiness")),
    t("vm.compaction_proactiveness", "Memory", "vm.compaction_proactiveness",
      "How proactively the kernel compacts free memory into contiguous blocks in the background, 0-100 (roughly a percentage of one CPU). Higher keeps more contiguous free memory available for huge-page allocations at the cost of constant low-level background work; 0 disables it entirely, cheapest but means compaction only happens synchronously (as a stall) exactly when something needs it. A moderate value like 5-10 is a reasonable middle ground; avoid 0 here together with watermark_boost_factor 0, since together they remove both the proactive and reactive paths to defragmenting memory.",
      int(0, 100), NO, Target::File("/proc/sys/vm/compaction_proactiveness")),
    t("vm.watermark_boost_factor", "Memory", "vm.watermark_boost_factor",
      "After a fragmentation event (pageblocks of different mobility mixed) kswapd reclaims extra memory: up to factor/10000 of the zone's high watermark, so the default 15000 = up to 150%. This frees page cache (it never holds memory) so later huge-page/high-order allocations find free pageblocks; the cost is bursts of cache reclaim and refaults. 0 = off. Autotune never raises it above the kernel default.",
      int(0, 100_000), NO, Target::File("/proc/sys/vm/watermark_boost_factor")),
    t("vm.watermark_scale_factor", "Memory", "vm.watermark_scale_factor",
      "Sets the gap between the min/low/high memory watermarks as a fraction of total RAM (parts per 10000). A larger value makes kswapd (the background reclaim thread) start reclaiming earlier and more gradually, so allocations are less likely to hit the slow synchronous direct-reclaim path (a stall on the thread that is allocating, right when you would notice it). 50-100 is a reasonable bump from an often-low default on a system with plenty of RAM; the trade-off is slightly less RAM available for cache.",
      int(1, 3000), NO, Target::File("/proc/sys/vm/watermark_scale_factor")),
    t("vm.min_free_kbytes", "Memory", "vm.min_free_kbytes",
      "KiB of RAM the kernel always keeps free for atomic (cannot-sleep-cannot-reclaim) allocations, mainly network/interrupt-context. Too low risks allocation failures under network or interrupt load; too high wastes RAM that could be cache. 262144 (256 MB) is a sane bump from a low distro default on a 16 GB+ system; scale roughly with total RAM if pushed further.",
      int(1024, 4_194_304), NO, Target::File("/proc/sys/vm/min_free_kbytes")),
    t("vm.zone_reclaim_mode", "Memory", "vm.zone_reclaim_mode",
      "Whether the kernel reclaims from a NUMA zone before falling back to another node under pressure. Only matters on multi-node (multi-socket, or single-socket-multi-die-as-NUMA) systems; on a single-node laptop it is already inert at 0 - leave it there.",
      int(0, 7), NO, Target::File("/proc/sys/vm/zone_reclaim_mode")),
    t("vm.page_lock_unfairness", "Memory", "vm.page_lock_unfairness",
      "How many times a thread may steal a contended page lock before the kernel forces a fair FIFO hand-off to the longest waiter. Lower favours latency-fairness; higher favours the current holder's throughput. Narrow effect - the default is fine for virtually every workload.",
      int(0, 10), NO, Target::File("/proc/sys/vm/page_lock_unfairness")),
    t("vm.stat_interval", "Memory", "vm.stat_interval",
      "How often (seconds) the kernel refreshes per-CPU vmstat counters that feed watermark/reclaim decisions. Higher = fewer periodic timer wakeups (marginally less background jitter, matters more on battery than a plugged-in gaming session) but statistics used for reclaim decisions are correspondingly staler. 10 is a reasonable relaxed value versus a more frequent default; do not push much higher on a system actively under memory pressure.",
      int(1, 120), NO, Target::File("/proc/sys/vm/stat_interval")),
    t("vm.page_cluster", "Memory", "vm.page-cluster",
      "Consecutive swap pages read ahead on a swap-in, as a power of two (0 = 1 page, 3 = 8 pages, the disk-swap-era default). Readahead assumes sequential access, true for spinning disks but pointless for zram/NVMe swap where random access is just as fast - 0 avoids wasted effort on pages you will not touch next. Only raise this if you have real swap on a traditional disk.",
      int(0, 6), NO, Target::File("/proc/sys/vm/page-cluster")),
    t("vm.dirty_background_ratio", "Memory", "vm.dirty_background_ratio (%)",
      "Share of dirtyable memory that may be dirty (written but not yet on disk) before the background flusher threads start writing it out. Only shown while the system uses the ratio form: dirty_background_bytes is its counterpart and writing one zeroes the other, so on a system configured in bytes this row stays n/a instead of silently switching the unit. With lots of RAM the stock 10% is gigabytes - it all has to reach the disk eventually, and a large flush competing with game asset reads or an fsync() from the desktop is a classic source of multi-second hitches. 1-5% on a 16-64 GB machine keeps writeback in small, steady chunks. For power saving the opposite (a larger buffer) lets the disk idle longer.",
      int(1, 100), NO, Target::File("/proc/sys/vm/dirty_background_ratio")),
    t("vm.dirty_ratio", "Memory", "vm.dirty_ratio (%)",
      "Share of dirtyable memory that may be dirty before a process that writes is throttled and made to write back itself (the stall you feel). Counterpart of dirty_bytes, same ratio-only rule as the background row. Keep it above the background ratio (the kernel halves the background value otherwise). Low (2-10%) = bounded stalls and short fsync() times - desktop/gaming; high (20-40%, TuneD throughput-performance uses 40) = large write bursts are absorbed at RAM speed - throughput.",
      int(1, 100), NO, Target::File("/proc/sys/vm/dirty_ratio")),
    t("vm.dirty_background_bytes", "Memory", "vm.dirty_background_bytes",
      "Absolute form of dirty_background_ratio: background writeback starts once this many bytes are dirty. On a machine with lots of RAM even 1% is several hundred MB, so the byte form is the only way to get small, steady writeback. CachyOS ships 67108864 (64 MB). Writing it switches the system to byte mode (the ratio row then shows n/a); restoring writes the original ratio back.",
      int(8192, 68_719_476_736), NO, Target::DirtyBytes { bytes: "/proc/sys/vm/dirty_background_bytes", ratio: "/proc/sys/vm/dirty_background_ratio" }),
    t("vm.dirty_bytes", "Memory", "vm.dirty_bytes",
      "Absolute form of dirty_ratio: a writing process is throttled once this many bytes are dirty. CachyOS ships 268435456 (256 MB) so a large copy or download can never pile up gigabytes that then flush all at once and stall the compositor. Keep it above the background value. Same byte-mode switch and restore rule as the background row.",
      int(8192, 68_719_476_736), NO, Target::DirtyBytes { bytes: "/proc/sys/vm/dirty_bytes", ratio: "/proc/sys/vm/dirty_ratio" }),
    t("vm.dirty_writeback_centisecs", "Memory", "vm.dirty_writeback_centisecs",
      "Interval (1/100 s) at which the flusher threads wake up to write old dirty data. Stock 500 (5 s). Raising it to 1500 (15 s, TLP's power-saving value) batches writes so an NVMe/SSD can stay in a low-power state longer - a small but real battery win - at the cost of more data lost on a crash or power cut. 0 (never wake periodically) is not offered: dirty data would then only leave RAM under memory pressure.",
      int(100, 360_000), NO, Target::File("/proc/sys/vm/dirty_writeback_centisecs")),
    t("vm.dirty_expire_centisecs", "Memory", "vm.dirty_expire_centisecs",
      "Age (1/100 s) after which dirty data is old enough to be written by the next periodic flush. Stock 3000 (30 s). Longer on battery (fewer, bigger write bursts, disk sleeps more), shorter when you want less unwritten data at risk. Pairs with the writeback interval above.",
      int(100, 360_000), NO, Target::File("/proc/sys/vm/dirty_expire_centisecs")),
    t("vm.vfs_cache_pressure", "Memory", "vm.vfs_cache_pressure",
      "How eagerly the kernel reclaims the dentry/inode caches (the directory and file metadata cache) relative to the page cache. 100 = stock balance. Lower (e.g. 50) keeps metadata cached longer: file dialogs, shader-cache directories, Steam library scans and `emerge` dependency walks stay fast after they were touched once - cheap on a machine with plenty of RAM. Above 100 frees metadata sooner (low-RAM systems). Do not go near 0: the caches then can never be reclaimed and can end in an OOM.",
      int(1, 1000), NO, Target::File("/proc/sys/vm/vfs_cache_pressure")),
    t("zswap.enabled", "Memory", "zswap",
      "Compressed RAM cache in front of a real swap device: pages that would be written to disk are compressed and kept in RAM, and only the coldest ones go on to the swap partition/file. Turns most swap-outs into a few microseconds of compression instead of disk I/O, which is the difference between a system that slows down under memory pressure and one that stalls. Useful only with a disk swap device; with zram swap it is double compression and should be off.",
      Kind::Bool, NO, Target::File("/sys/module/zswap/parameters/enabled")),
    t("zswap.compressor", "Memory", "zswap compressor",
      "Algorithm for the zswap pool. lz4 = fastest compression and decompression (lowest latency when a swapped page is touched again), lower ratio; zstd = noticeably better ratio (more pages fit in the pool, fewer reach the disk) for more CPU per page. Offered: what the kernel has loaded or can load. A change creates a new pool; pages already stored stay in the old one until they are read back.",
      Kind::Choice, Options::Special, Target::File("/sys/module/zswap/parameters/compressor")),
    t("zswap.max_pool_percent", "Memory", "zswap max pool (% of RAM)",
      "Upper bound of the compressed pool as a share of RAM (stock 20). Larger = more swapped data stays in RAM compressed, less disk swap I/O; smaller = more RAM for everything else. The pool is not preallocated, it only grows under pressure.",
      int(1, 100), NO, Target::File("/sys/module/zswap/parameters/max_pool_percent")),
    t("zswap.shrinker_enabled", "Memory", "zswap shrinker",
      "Kernel 6.8+: under memory pressure zswap writes its coldest compressed pages on to the swap device proactively, instead of only when the pool is full. Keeps the pool from filling up with pages that will never be used again. 1 is right for almost everyone.",
      Kind::Bool, NO, Target::File("/sys/module/zswap/parameters/shrinker_enabled")),
    t("vm.defrag_mode", "Memory", "vm.defrag_mode",
      "1 = the page allocator works harder to avoid fragmentation, which keeps huge pages (THP/mTHP) and other higher-order allocations obtainable; 0 = stock. The kernel documentation recommends enabling it right after boot because fragmentation, once it has happened, can be long-lasting or even permanent - so put it in the boot preset instead of toggling it mid-session. The commit that introduced it reports that THP success rates stop declining over time, but start lower than on the stock allocator. Only pays off while THP/mTHP are in use; with 32 GB of RAM it costs little.",
      Kind::Bool, NO, Target::File("/proc/sys/vm/defrag_mode")),
    t("thp.shrink_underused", "Memory", "THP shrink underused",
      "Kernel 6.12+: every THP created at fault or collapse time is put on a deferred list, and under memory pressure the 'underused' ones (more zero-filled 4 KB pages than khugepaged max_ptes_none allows) are split so the empty part can be reclaimed. 1 = on (the way THP=always pays its RSS bloat back when RAM gets tight); 0 = huge pages are never split for that reason: they stay whole, a little more memory stays held, no splitting work under pressure.",
      Kind::Bool, NO, Target::File("/sys/kernel/mm/transparent_hugepage/shrink_underused")),
    t("zswap.accept_threshold", "Memory", "zswap accept threshold (%)",
      "Once the zswap pool has hit its maximum size, new pages are refused until it shrinks below this percentage of the maximum (stock 90): the hysteresis that stops zswap flapping between 'full' and 'accepting' at the limit. Lower = zswap resumes accepting only after it has drained further, which means more pages go straight to the disk swap in the meantime. Only matters when the pool actually fills up.",
      int(1, 100), NO, Target::File("/sys/module/zswap/parameters/accept_threshold_percent")),
    t("vm.percpu_pagelist_high_fraction", "Memory", "Per-CPU free page lists (fraction)",
      "Every CPU keeps a private list of free pages so that most allocations and frees never touch the zone lock. 0 (stock) = the kernel sizes those lists itself, between a share of the low watermark and one eighth of the zone, growing them while a CPU allocates and frees a lot. A number N pins the limit at zone size / N split over the CPUs: 8 is the largest lists the kernel accepts (1-7 are refused), 32 or 128 give smaller fixed ones. Larger lists = fewer lock round trips for fault-heavy and fork-heavy work (builds, shader compiles, launchers); the price is free memory parked per CPU, which matters when RAM is short. centurion-calibrate measures it idle and under memory pressure; autotune only sets it from those measurements.",
      int(0, 1000), NO, Target::File("/proc/sys/vm/percpu_pagelist_high_fraction")),
    t("vm.extfrag_threshold", "Memory", "vm.extfrag_threshold",
      "When a huge-page (or other high-order) allocation fails, the kernel computes a fragmentation index for the zone, 0-1000: towards 0 the failure is a plain lack of free memory, towards 1000 the memory is there but in pieces. Below this threshold (stock 500) it reclaims, above it it compacts. Lower = compaction is tried sooner, so page cache is not thrown away to satisfy a huge page that only needed memory to be moved; higher = reclaim first, fewer page-migration stalls. Only matters with THP in use and memory fragmented - exactly what centurion-calibrate's load phase builds, which is where this row is measured.",
      int(0, 1000), NO, Target::File("/proc/sys/vm/extfrag_threshold")),
    t("f2fs.fs1.live.iostat_enable", "Storage", "F2FS 1 · I/O accounting",
      "Enable F2FS per-instance I/O statistics; useful for latency diagnosis, with some overhead. Only affects one live F2FS instance, sorted by sysfs identifier; do not combine with a conflicting global controller.",
      Kind::Bool, NO, Target::F2fs("iostat_enable", 0)),
    t("f2fs.fs1.live.gc_idle", "Storage", "F2FS 1 · Idle GC mode",
      "F2FS idle garbage-collection mode. Kernel-version dependent; changing it may affect write amplification; leave default unless benchmarked. Only affects one live F2FS instance, sorted by sysfs identifier; do not combine with a conflicting global controller.",
      int(0, 2), NO, Target::F2fs("gc_idle", 0)),
    t("f2fs.fs1.live.gc_min_sleep_time", "Storage", "F2FS 1 · Minimum GC sleep (ms)",
      "Throttle F2FS background garbage collector between passes. Only if exposed by this kernel. Only affects one live F2FS instance, sorted by sysfs identifier; do not combine with a conflicting global controller.",
      int(1, 600_000), NO, Target::F2fs("gc_min_sleep_time", 0)),
    t("f2fs.fs1.gc_max_sleep_time", "Storage", "F2FS 1 · Maximum GC sleep (ms)",
      "Upper bound for normal background garbage collection sleep on this partition. Longer waits can leave fewer free segments during bursts of writes. Keep this at least as high as the minimum GC sleep.",
      int(1, 600_000), NO, Target::F2fs("gc_max_sleep_time", 0)),
    t("f2fs.fs1.readdir_ra", "Storage", "F2FS 1 · Directory read-ahead",
      "Read inode blocks ahead while listing this F2FS directory tree. This may speed up large directory scans at the cost of extra reads. Check the partition shown before applying.",
      Kind::Bool, NO, Target::F2fs("readdir_ra", 0)),
    t("f2fs.fs1.gc_idle_interval", "Storage", "F2FS 1 · Idle time before GC (s)",
      "Idle interval used by F2FS garbage collection on this partition. A longer interval postpones background work and may leave less free space for later writes. This is separate from GC sleep time.",
      int(1, 60), NO, Target::F2fs("gc_idle_interval", 0)),
    t("f2fs.fs1.discard_idle_interval", "Storage", "F2FS 1 · Idle time before discard (s)",
      "Idle interval used by the F2FS discard thread on this partition. Longer waits can reduce competition with active I/O but delay block reclamation. Requires background discard.",
      int(1, 60), NO, Target::F2fs("discard_idle_interval", 0)),
    t("zram.1_mem_limit_bytes", "Memory", "zram 1 · RAM limit (bytes)",
      "Physical RAM budget for the active zram device (0 = no memory limit). This is not the virtual disksize, and cannot change the compression algorithm of an active swap device.",
      int(0, 274_877_906_944), NO, Target::ZramMemLimit(0)),
    t("f2fs.fs2.live.iostat_enable", "Storage", "F2FS 2 · I/O accounting",
      "Enable F2FS per-instance I/O statistics; useful for latency diagnosis, with some overhead. Only affects one live F2FS instance, sorted by sysfs identifier; do not combine with a conflicting global controller.",
      Kind::Bool, NO, Target::F2fs("iostat_enable", 1)),
    t("f2fs.fs2.live.gc_idle", "Storage", "F2FS 2 · Idle GC mode",
      "F2FS idle garbage-collection mode. Kernel-version dependent; changing it may affect write amplification; leave default unless benchmarked. Only affects one live F2FS instance, sorted by sysfs identifier; do not combine with a conflicting global controller.",
      int(0, 2), NO, Target::F2fs("gc_idle", 1)),
    t("f2fs.fs2.live.gc_min_sleep_time", "Storage", "F2FS 2 · Minimum GC sleep (ms)",
      "Throttle F2FS background garbage collector between passes. Only if exposed by this kernel. Only affects one live F2FS instance, sorted by sysfs identifier; do not combine with a conflicting global controller.",
      int(1, 600_000), NO, Target::F2fs("gc_min_sleep_time", 1)),
    t("f2fs.fs2.gc_max_sleep_time", "Storage", "F2FS 2 · Maximum GC sleep (ms)",
      "Upper bound for normal background garbage collection sleep on this partition. Longer waits can leave fewer free segments during bursts of writes. Keep this at least as high as the minimum GC sleep.",
      int(1, 600_000), NO, Target::F2fs("gc_max_sleep_time", 1)),
    t("f2fs.fs2.readdir_ra", "Storage", "F2FS 2 · Directory read-ahead",
      "Read inode blocks ahead while listing this F2FS directory tree. This may speed up large directory scans at the cost of extra reads. Check the partition shown before applying.",
      Kind::Bool, NO, Target::F2fs("readdir_ra", 1)),
    t("f2fs.fs2.gc_idle_interval", "Storage", "F2FS 2 · Idle time before GC (s)",
      "Idle interval used by F2FS garbage collection on this partition. A longer interval postpones background work and may leave less free space for later writes. This is separate from GC sleep time.",
      int(1, 60), NO, Target::F2fs("gc_idle_interval", 1)),
    t("f2fs.fs2.discard_idle_interval", "Storage", "F2FS 2 · Idle time before discard (s)",
      "Idle interval used by the F2FS discard thread on this partition. Longer waits can reduce competition with active I/O but delay block reclamation. Requires background discard.",
      int(1, 60), NO, Target::F2fs("discard_idle_interval", 1)),
    t("fs.f2fs_cp_interval_s", "Storage", "F2FS · Checkpoint interval (s)",
      "All mounted F2FS volumes: how long changes to the file system's own records may wait before a periodic checkpoint writes them (stock 60 s). Longer = fewer background writes and longer NVMe sleep; after a crash or power cut more recent work that no program synced can be lost. Programs that call fsync are not affected.",
      int(10, 600), NO, Target::F2fsAll("cp_interval")),
    t("fs.f2fs_wb_interval_ms", "Storage", "F2FS · Metadata cache writeback (ms)",
      "All mounted F2FS volumes, kernel 7.4+: how often a background thread writes cached metadata back (stock 5000 ms). Longer = fewer wake-ups on battery; more cached metadata stays in memory.",
      int(100, 30_000), NO, Target::F2fsAll("cache_wb_interval")),
    t("zram.2_mem_limit_bytes", "Memory", "zram 2 · RAM limit (bytes)",
      "Physical RAM budget for the active zram device (0 = no memory limit). This is not the virtual disksize, and cannot change the compression algorithm of an active swap device.",
      int(0, 274_877_906_944), NO, Target::ZramMemLimit(1)),
    // ── Scheduler ─────────────────────────────────────────────────────────
    t("sched.ext", "Scheduler", "sched_ext scheduler",
      "Select an allowlisted sched_ext scheduler. Centurion verifies kernel attachment and restores the previous scheduler and mode. External or ambiguous owners are left unchanged. none returns to the kernel fair scheduler.",
      Kind::Choice, Options::Special, Target::SchedExt),
    t("sched.ext_mode", "Scheduler", "sched_ext mode",
      "Select a configured scheduler mode. Scheduler and mode are applied and restored together; unsupported modes and untrusted arguments are refused.",
      Kind::Choice, Options::Fixed(crate::scx::MODES), Target::SchedExtMode),
    t("kernel.split_lock_mitigate", "Scheduler", "split_lock_mitigate",
      "The kernel detects unaligned atomic (split-lock) memory accesses and can throttle the offending core by roughly 1000x as a security/fairness mitigation. Some older x86 code compiled without alignment guarantees - a handful of Windows games under Wine/Proton, and some emulators - trigger this and get catastrophically slow for a moment. 0 disables the throttle (detection/logging still happens, it just does not slow the core down); safe to leave at 0 on a gaming system unless this machine also runs untrusted code from other users.", Kind::Bool, NO,
      Target::File("/proc/sys/kernel/split_lock_mitigate")),
    t("kernel.watchdog", "Scheduler", "kernel.watchdog",
      "Kernel hang/lockup detector: periodic per-CPU timer interrupts plus an NMI watchdog, purely a diagnostic safety net. 0 removes those periodic interrupts (a small real reduction in background timer noise). Keep it enabled (1) while debugging kernel/driver issues - the CO validation preset deliberately re-enables it, since a real core failure is exactly the kind of hang you want logged.",
      Kind::Bool, NO, Target::File("/proc/sys/kernel/watchdog")),
    t("kernel.nmi_watchdog", "Scheduler", "NMI watchdog (hard-lockup detector)",
      "The hard-lockup half of the kernel watchdog: a performance counter per CPU raises an NMI when that CPU has not taken a timer interrupt for the watchdog period, which is how a CPU stuck with interrupts off still gets a stack trace into the log. 0 turns only this half off (the soft-lockup detector of the row above keeps running): one hardware counter per CPU is freed and its NMIs stop - a small idle-power saving, and it is what TLP and powertop set by default. The price: a hard lockup then leaves nothing in the log. Keep it on while you chase freezes, a Curve Optimizer or undervolt offset; centurion-calibrate measures its idle power on this machine.",
      Kind::Bool, NO, Target::File("/proc/sys/kernel/nmi_watchdog")),
    t("kernel.watchdog_thresh", "Scheduler", "Lockup watchdog threshold (s)",
      "Seconds without progress before the kernel reports a hard lockup; soft lockups are reported after twice this time (stock 10). 0 turns both detectors off. Only matters while the watchdog rows are on; a higher value also makes their periodic checks rarer.",
      int(0, 60), NO, Target::File("/proc/sys/kernel/watchdog_thresh")),
    t("kernel.watchdog_cpumask", "Scheduler", "Lockup watchdog CPUs",
      "Which CPUs the lockup detector watches. On each watched CPU a timer wakes a small kernel task every few seconds. Leaving out the CPUs a game runs on spares them these interruptions; a hang on a CPU that is left out is then no longer reported. 'all' (stock) watches every CPU. Only offered with 2+ CCDs or with P- and E-cores, and only has an effect while kernel.watchdog is on.",
      Kind::Choice, Options::Special, Target::WatchdogCpumask),
    t("kernel.rcu_expedited", "Scheduler", "RCU expedited grace periods",
      "1 = kernel work that waits for RCU (module loading, network and cgroup changes) finishes sooner, by interrupting every busy CPU; this can raise CPU use, real-time latency and power draw. 0 = kernel default. Set at boot by rcupdate.rcu_expedited=1. Has no effect while the row below is 1.",
      Kind::Bool, NO, Target::File("/sys/kernel/rcu_expedited")),
    t("kernel.rcu_normal", "Scheduler", "RCU normal grace periods only",
      "1 = every wait for RCU takes the normal, quieter path, even where the kernel asks for the fast one: fewer interruptions, but module loading, network and cgroup changes can take noticeably longer. 0 = kernel default. Wins over the row above.",
      Kind::Bool, NO, Target::File("/sys/kernel/rcu_normal")),
    t("kernel.numa_balancing", "Scheduler", "kernel.numa_balancing",
      "Background NUMA balancing periodically unmaps and re-faults pages to measure and improve node locality. On a single-node system (this laptop) there is no second node to migrate toward, so this is pure page-fault sampling overhead with zero possible benefit - 0 is correct here and in every preset. Only meaningful to leave non-zero on an actual multi-socket/multi-node machine.",
      int(0, 3), NO, Target::File("/proc/sys/kernel/numa_balancing")),
    t("kernel.timer_migration", "Scheduler", "kernel.timer_migration",
      "1 (default) lets the kernel migrate a timer from an idle CPU to one already awake, so the idle CPU can stay in a deep sleep state instead of waking to fire it - good for battery life. 0 keeps every timer on the CPU that armed it: more predictable latency for that timer, which matters chasing worst-case jitter on a latency-critical thread. For gaming the effect is usually too small to matter either way; battery-focused presets should leave this at 1.",
      Kind::Bool, NO, Target::File("/proc/sys/kernel/timer_migration")),
    t("kernel.sched_autogroup", "Scheduler", "sched_autogroup_enabled",
      "Groups each login session's tasks into its own scheduling entity, so one session hogging CPU does not starve another. Required (1) for the Game launch tab's 'renice the autogroup' option to have any effect - that option renices the whole session group, including the game's helper threads/processes spawned outside the immediate process tree. Leave enabled; disabling it is rarely useful outside specific server/scheduling benchmarks.", Kind::Bool, NO,
      Target::File("/proc/sys/kernel/sched_autogroup_enabled")),
    t("kernel.cfs_bandwidth_slice_us", "Scheduler", "sched_cfs_bandwidth_slice_us",
      "Internal time slice (µs) used when a cgroup has a CPU bandwidth quota enforced. Only matters if something on the system sets a cgroup CPU quota (some containers, systemd resource-control units); inert otherwise. Leave at default unless you run quota-limited cgroups yourself.",
      int(1, 1_000_000), NO, Target::File("/proc/sys/kernel/sched_cfs_bandwidth_slice_us")),
    t("kernel.sched_util_clamp_min_rt_default", "Scheduler", "RT tasks' default boost (uclamp)",
      "Utilization-clamp minimum given to every real-time task that did not set its own (0-1024). Stock 1024 = any RT task (PipeWire, audio threads, IRQ threads, some kernel threads) makes schedutil request the maximum frequency the moment it runs - historical behaviour, and expensive on battery. A lower value (e.g. 0-256) lets schedutil pick a frequency from the RT load instead. Only matters with the schedutil governor (and for capacity-aware placement on hybrid CPUs); in amd-pstate / intel_pstate active mode the hardware picks the clock and this has no effect on frequency.",
      int(0, 1024), NO, Target::File("/proc/sys/kernel/sched_util_clamp_min_rt_default")),
    t("kernel.sched_energy_aware", "Scheduler", "Energy Aware Scheduling",
      "EAS places each waking task on the CPU where the energy model says it costs least. It only ever runs on asymmetric-capacity CPUs without SMT, with an energy model and the schedutil governor (e.g. Intel hybrid parts without Hyper-Threading such as Lunar/Arrow Lake); the row is n/a everywhere else. 1 = efficiency first (small tasks packed onto efficient cores), 0 = classic load balancing (more throughput for bursty multi-threaded loads).",
      Kind::Bool, NO, Target::File("/proc/sys/kernel/sched_energy_aware")),
    t("kernel.sched_schedstats", "Scheduler", "sched_schedstats",
      "Scheduler statistics collection (per-task wait/sleep accounting used by perf sched, latencytop and some monitoring tools). It costs a little on every context switch; 0 turns it off. Some tools switch it on and never switch it back - leave it on only while you are actually profiling.",
      Kind::Bool, NO, Target::File("/proc/sys/kernel/sched_schedstats")),
    dbg(t("sched.itmt", "Scheduler", "Preferred-core scheduling (ITMT)",
      "Lets the scheduler prefer the cores the firmware ranks fastest (Intel Turbo Boost Max 3.0 / AMD Preferred Core, reported through amd-pstate or intel_pstate). With it on, a lightly threaded load lands on the best-binned cores first: higher single-thread clocks, and idle cores stay idle. Kernel 6.14 moved the switch from /proc/sys/kernel to debugfs (x86/sched_itmt_enabled); whichever exists is used. Almost always best left on; off is for comparing or debugging core placement.",
      Kind::Bool, NO, Target::AnyFile(&["/proc/sys/kernel/sched_itmt_enabled", "/sys/kernel/debug/x86/sched_itmt_enabled"]))),
    dbg(t("sched.preempt", "Scheduler", "Preemption model (debugfs)",
      "Live-switchable preemption model on PREEMPT_DYNAMIC kernels (shows 'root only' if the kernel was not built with it, or debugfs is not mounted - the row still activates, root just cannot read the current value from an unprivileged describe). full = a running task can be preempted almost anywhere: lowest latency, right for desktop/gaming and what the gaming presets set. voluntary = only at explicit preemption points: slightly higher latency, slightly higher throughput, a good middle ground. none = cooperative-style, maximum throughput minimum latency guarantees, essentially never wanted on a desktop. lazy (6.13+) = full's latency behaviour with some of voluntary's throughput via deferred preemption; the Compile throughput presets use it. Recent kernels offer only full and lazy on x86; the list shows what the running kernel takes.",
      Kind::Choice, Options::BracketedOr(&["none", "voluntary", "full", "lazy"]), Target::File("/sys/kernel/debug/sched/preempt"))),
    dbg(t("sched.tunable_scaling", "Scheduler", "Slice scaling by CPU count (debugfs)",
      "How the kernel scales the EEVDF base slice with the number of CPUs: 0 = not at all, 1 = logarithmic (stock), 2 = linear. The running slice does not change at once: it is computed again only when a CPU goes on or offline. Set the base slice row below for an immediate, exact value.",
      Kind::Choice, Options::Fixed(&["0", "1", "2"]), Target::File("/sys/kernel/debug/sched/tunable_scaling"))),
    dbg(t("sched.base_slice_ns", "Scheduler", "EEVDF base slice (debugfs)",
      "Hidden on BORE kernels (CachyOS), where this file is read-only: use 'min_base_slice_ns' below there. EEVDF scheduler's base time slice in nanoseconds - roughly, how long a task runs before it becomes fair game for preemption by an equally-important task. Kernel default scales as ~3 ms times log2(CPU count), capped. Smaller (e.g. 1000000 = 1 ms, what the gaming presets use) means the scheduler re-evaluates fairness more often: lower worst-case latency for anything waiting its turn, at a small throughput cost from more frequent context switches. Larger (e.g. 3000000 = 3 ms, the Compile throughput preset) favours throughput: fewer switches, slightly higher latency for anything waiting.",
      int(100_000, 100_000_000), NO, Target::File("/sys/kernel/debug/sched/base_slice_ns"))),
    dbg(t("sched.min_base_slice_ns", "Scheduler", "min_base_slice_ns (debugfs)",
      "The writable base-slice knob of BORE kernels (CachyOS), where base_slice_ns is read-only: the effective slice is the smallest whole multiple of one scheduler tick (1/HZ, i.e. 1 ms at HZ=1000) that is >= this value, so 1000000 gives 1 ms and 2000000 (the stock minimum) gives 2 ms; values below one tick round up to a tick. Other patched kernels - including the one lutris-game-tune was written against - expose the same tunable under this filename as well. Whichever of the two files exists on your kernel is the one that is 'available'; set both rows the same and only the real one actually writes.",
      int(100_000, 100_000_000), NO, Target::File("/sys/kernel/debug/sched/min_base_slice_ns"))),
    dbg(t("sched.migration_cost_ns", "Scheduler", "migration_cost_ns (debugfs)",
      "How long (ns) a task must have run before the scheduler treats it as cache-cold and freely migratable without a locality penalty. Lower migrates more readily for better load balance; higher keeps tasks pinned longer for better cache locality. Niche - the kernel default suits almost everyone.",
      int(0, 100_000_000), NO, Target::File("/sys/kernel/debug/sched/migration_cost_ns"))),
    dbg(t("sched.nr_migrate", "Scheduler", "nr_migrate (debugfs)",
      "Maximum tasks moved in one load-balancing pass (default 32). Lower reduces burstiness per pass at the cost of correcting large imbalances more slowly; higher corrects faster but does more work per pass. Leave at default unless profiling scheduler balancing specifically.",
      int(1, 1024), NO, Target::File("/sys/kernel/debug/sched/nr_migrate"))),
    dbg(t("sched.cgroup_mode", "Scheduler", "cgroup_mode (debugfs, 7.3+)",
      "How the scheduler scales a task's weight inside a control group (every desktop session, Steam/Lutris scope and systemd/OpenRC service is one). New in 7.3 together with the single-runqueue group scheduler; the 7.3 default is concur. smp = the pre-7.3 behaviour (weight divided by how much of the group runs on that CPU: precise fairness, but tiny factors and extra latency on many-CPU machines). concur = scale by min(CPUs available, runnable tasks in the group): acts like smp under light load and approaches max as the group fills the machine. max = assume every task is fully concurrent: no numeric problems, but artificially high weights when little is running. tasks = scale only by runnable-task count: valid, but wildly different from the traditional meaning. up = no scaling at all, as on a uniprocessor: wrong weight distribution, test use only. Only present on 7.3+ kernels with debugfs.",
      Kind::Choice, Options::Fixed(&["smp", "up", "max", "concur", "tasks"]), Target::File("/sys/kernel/debug/sched/cgroup_mode"))),
    dbg(t("sched.llc_balance", "Scheduler", "Cache-aware scheduling (debugfs, 7.2+)",
      "Kernel 7.2's cache-aware load balancing (CONFIG_SCHED_CACHE): the scheduler tries to keep the threads of one process inside a single last-level-cache domain so they share cache instead of bouncing lines between dies. Only active when a node has more than one LLC - on a 2-CCD Ryzen X3D that means V-Cache CCD vs frequency CCD, so a game's threads get clustered on one CCD. 1 = on, 0 = off (what to compare against). Interacts with CCD affinity and parking: if you already pin games to a CCD it changes little; for everything not pinned it decides which CCD a multi-threaded process lands on. The row only exists when the kernel was built with CONFIG_SCHED_CACHE.",
      Kind::Bool, NO, Target::File("/sys/kernel/debug/sched/llc_balancing/enabled"))),
    dbg(t("sched.llc_aggr_tolerance", "Scheduler", "llc_aggr_tolerance (debugfs, 7.2+)",
      "How aggressively cache-aware scheduling packs a process into one LLC: it scales the cache-footprint and thread-count limits above which the process is no longer packed. 0 switches the aggregation off at runtime, higher values tolerate bigger processes on one LLC (good when the working set fits the 96 MB V-Cache, bad when it overflows and the other die's cores sit idle). Needs CONFIG_SCHED_CACHE.",
      int(0, 100), NO, Target::AnyFile(&["/sys/kernel/debug/sched/llc_balancing/aggr_tolerance", "/sys/kernel/debug/sched/llc_aggr_tolerance"]))),
    dbg(t("sched.llc_imb_pct", "Scheduler", "llc_imb_pct (debugfs, 7.2+)",
      "Cache-aware scheduling guard: how much busier (in percent) the preferred LLC may be than another before the scheduler stops pulling the process's threads towards it. Lower keeps load more even between the two CCDs, higher favours cache locality. Needs CONFIG_SCHED_CACHE.",
      int(0, 1000), NO, Target::AnyFile(&["/sys/kernel/debug/sched/llc_balancing/imb_pct", "/sys/kernel/debug/sched/llc_imb_pct"]))),
    dbg(t("sched.llc_overload_pct", "Scheduler", "llc_overload_pct (debugfs, 7.2+)",
      "Cache-aware scheduling guard: utilisation of the preferred LLC (percent) above which aggregation backs off and threads spread to the other LLC again. Called llc_overaggr_pct in some later revisions - whichever file exists is the one used. Needs CONFIG_SCHED_CACHE.",
      int(1, 1000), NO, Target::AnyFile(&["/sys/kernel/debug/sched/llc_balancing/overaggr_pct", "/sys/kernel/debug/sched/llc_overload_pct", "/sys/kernel/debug/sched/llc_overaggr_pct"]))),
    dbg(t("sched.feat_next_buddy", "Scheduler", "NEXT_BUDDY (debugfs)",
      "Wakeup-preemption buddy: after a task wakes another, prefer running the woken task next, on the assumption that waker and wakee share cache-hot data (a game's main thread handing work to a render or audio thread, a pipe or futex hand-off). Kernel source describes it as improving cache locality; it was off by default for years. It was switched on in the scheduler tree in Nov 2025 and off again in Jan 2026, because databases and Java servers became slower; releases ship with it off. Try it for a game only when a measurement on this machine shows a gain.",
      Kind::Bool, NO, Target::SchedFeature("NEXT_BUDDY"))),
    dbg(t("sched.feat_run_to_parity", "Scheduler", "RUN_TO_PARITY (debugfs)",
      "Wakeup preemption is inhibited until the running task has reached its zero-lag point or used up its slice (default on); tasks with a shorter slice may still cancel it (PREEMPT_SHORT). On = fewer preemptions and context switches, better throughput; off = every eligible wakeup may preempt at once, lower worst-case wake-up latency, more switches. Leave on unless you are chasing a specific latency spike.",
      Kind::Bool, NO, Target::SchedFeature("RUN_TO_PARITY"))),
    t("kernel.sched_bore", "Scheduler", "BORE scheduler",
      "BORE (Burst-Oriented Response Enhancer, in CachyOS kernels): demotes tasks by how long they ran since they last slept or yielded, so bursty CPU hogs (compiles, encoders, shader builds) lose priority to light interactive tasks (compositor, input, audio, the game's main thread). 1 = on, 0 = plain EEVDF weights; switching reweights every task at once, so it is safe at runtime. The rows below only exist while it is built in.",
      Kind::Bool, NO, Target::File("/proc/sys/kernel/sched_bore")),
    t("kernel.sched_burst_inherit_type", "Scheduler", "BORE burst inheritance",
      "What a freshly forked process inherits from its relatives: 0 = nothing (every new process starts un-penalised), 1 = the average penalty of its parent's children, 2 = the average over the closest ancestor that actually fans out into several children (stock). With 2 the many short helper processes of a launcher tree (Steam, pressure-vessel, Wine, build systems) inherit the penalty of their siblings instead of starting fresh. Higher = more consistent classification of process trees; 0 = every new process gets a clean slate.",
      int(0, 2), NO, Target::File("/proc/sys/kernel/sched_burst_inherit_type")),
    t("kernel.sched_burst_smoothness", "Scheduler", "BORE smoothness",
      "How slowly the remembered penalty of a task grows when its latest burst was longer than before (0-3; stock 1): the increase is divided by 2^value. Larger = a task that suddenly turns CPU-heavy is demoted more gradually, so short spikes in a normally light task (a game frame that takes longer) do not immediately cost it priority. A shrinking penalty is always taken in one step.",
      int(0, 3), NO, Target::File("/proc/sys/kernel/sched_burst_smoothness")),
    t("kernel.sched_burst_penalty_offset", "Scheduler", "BORE penalty offset",
      "Tolerance before the penalty starts (0-63; stock 24): bursts shorter than roughly 2^offset ns are not penalised at all. Higher = more of a task's run time is tolerated before it is demoted (closer to plain EEVDF); lower = demotion starts earlier.",
      int(0, 63), NO, Target::File("/proc/sys/kernel/sched_burst_penalty_offset")),
    t("kernel.sched_burst_penalty_scale", "Scheduler", "BORE penalty scale",
      "How steeply the penalty grows with the burst length (0-4095; stock 1536 in current CachyOS patches, 1280 in older ones). Higher = hogs fall further behind interactive tasks; 0 = no penalty at all. Raising it favours latency of light tasks over the throughput of CPU-bound ones; lowering it does the opposite.",
      int(0, 4095), NO, Target::File("/proc/sys/kernel/sched_burst_penalty_scale")),
    t("kernel.sched_burst_cache_lifetime", "Scheduler", "BORE burst cache lifetime (ns)",
      "How long (ns) the averaged penalty of a process tree or thread group is cached before it is recomputed for the next fork (stock 75000000 = 75 ms). Longer = cheaper forks, staler averages; shorter = fresher averages, more scanning work per fork under heavy fork rates. Only relevant with burst inheritance on.",
      int(0, 4_294_967_295), NO, Target::File("/proc/sys/kernel/sched_burst_cache_lifetime")),
    t("kernel.yield_type", "Scheduler", "Project C yield type",
      "Only on a Project C (BMQ/PDS) kernel: what sched_yield() does. 0 = nothing (yielding threads keep running), 1 = deboost/requeue the caller (stock), 2 = also give the CPU to the next task. Spin-and-yield code in some games and Wine behaves better at 0 or 1. The time slice itself is the sched_timeslice= boot parameter.",
      int(0, 2), NO, Target::File("/proc/sys/kernel/yield_type")),
    t("kernel.infinity_smt_divisor", "Scheduler", "Infinity SMT slice divisor",
      "Infinity scheduler, v4.x series (galpt/infinity-scheduler kernel patch; the later infinity-sched-new rewrite has no knobs and no such file): EMA-based interactivity on top of EEVDF/CFS and RT, no BPF): the slice of a task running on an SMT sibling whose twin thread is busy is divided by this value (1-16; stock 2, 1 = no halving). Higher = shorter slices on shared cores, so interactive work on the other sibling gets the core back sooner, at the cost of more context switches for the CPU-bound task; lower = longer slices, better throughput on SMT pairs. Out-of-range writes are refused by the kernel. Only exists on an Infinity kernel (kernel.infinity_running = 1; version in kernel.infinity_version, counters in /proc/sys/kernel/infinity_stats).",
      int(1, 16), NO, Target::File("/proc/sys/kernel/infinity_smt_divisor")),
    dbg(t("sched.feat_preempt_short", "Scheduler", "PREEMPT_SHORT (debugfs)",
      "Lets a waking task with a shorter slice than the running one cancel RUN_TO_PARITY and preempt it at once (default on). It is the exception that keeps latency-sensitive tasks (the ones that asked for a short slice) responsive while RUN_TO_PARITY protects everyone else's slice; turning it off makes RUN_TO_PARITY absolute. Leave on for interactive and game loads.",
      Kind::Bool, NO, Target::SchedFeature("PREEMPT_SHORT"))),
    dbg(t("sched.feat_delay_dequeue", "Scheduler", "DELAY_DEQUEUE (debugfs)",
      "A task that goes to sleep while it still owes the CPU (negative lag) is kept in the competition until it has worked that off instead of being dequeued at once; when it is chosen it has positive lag by definition. Fairer across sleep/wake cycles, at the price of a little extra scheduling work. Default on; 0 restores the old behaviour, mainly useful to rule it out while chasing a scheduling regression.",
      Kind::Bool, NO, Target::SchedFeature("DELAY_DEQUEUE"))),
    dbg(t("sched.feat_hrtick", "Scheduler", "HRTICK (debugfs)",
      "High-resolution preemption tick: arms a one-shot hrtimer for the exact end of the running task's slice instead of waiting for the next periodic tick. Matters when the slice is shorter than a tick or not a multiple of it (e.g. a 0.5 ms base slice at HZ=1000); costs a timer programming on every context switch, so it is off by default. Try it together with a short base slice, measure, and leave off otherwise.",
      Kind::Bool, NO, Target::SchedFeature("HRTICK"))),
    dbg(t("sched.feat_sis_util", "Scheduler", "SIS_UTIL (debugfs)",
      "When a task wakes up the scheduler looks for an idle CPU inside the last-level-cache domain (one CCD on a Ryzen). With SIS_UTIL (default on) the number of CPUs it is willing to scan shrinks as that domain gets busier, down to none: cheap wake-ups, but on a half-loaded CCD a woken thread is more often queued behind a running one although an idle core existed. Off = the whole domain is always scanned: every wake-up costs a little more, a game or audio thread waking next to background load finds a free core more often. centurion-calibrate measures both sides (ping-pong and frame tails, with and without the CPUs taken).",
      Kind::Bool, NO, Target::SchedFeature("SIS_UTIL"))),
    dbg(t("sched.feat_ttwu_queue", "Scheduler", "TTWU_QUEUE (debugfs)",
      "How a wake-up reaches a task whose runqueue is on another CPU. On (default; real-time kernels turn it off): the waker puts the task on that CPU's wake list and sends it an interrupt, so it never takes the remote runqueue lock - less lock bouncing when many CPUs wake each other. Off: the waking CPU takes the remote lock and finishes the wake-up itself - no interrupt round trip before the wakee can run, more cross-CPU lock traffic under heavy wake-up rates.",
      Kind::Bool, NO, Target::SchedFeature("TTWU_QUEUE"))),
    dbg(t("sched.feat_cache_hot_buddy", "Scheduler", "CACHE_HOT_BUDDY (debugfs)",
      "The load balancer treats a task that was just chosen as next/last buddy as cache-hot and avoids migrating it (default on). On = buddies stay where their data is: better cache locality, and on a two-CCD chip fewer hops to the other L3. Off = they are moved like any other task: load evens out faster, at the price of cold caches after the move.",
      Kind::Bool, NO, Target::SchedFeature("CACHE_HOT_BUDDY"))),
    dbg(t("sched.feat_place_lag", "Scheduler", "PLACE_LAG (debugfs)",
      "A task that slept is put back into the competition with the lag it had when it left (default on): a task that was owed CPU time keeps its claim, one that had run ahead keeps its debt, so sleeping neither earns nor loses fairness. Off = every woken task starts at the queue's average (zero lag): short sleepers (input, audio, a game's frame thread) can no longer carry a claim across a sleep, but neither can a hog shed its debt by napping. Leave on unless chasing a fairness regression.",
      Kind::Bool, NO, Target::SchedFeature("PLACE_LAG"))),
    dbg(t("sched.feat_place_deadline_initial", "Scheduler", "PLACE_DEADLINE_INITIAL (debugfs)",
      "A freshly forked task gets half a slice before its first virtual deadline instead of a whole one (default on), so it eases into the competition without waiting a full slice behind the running tasks. Off = new tasks start with a full slice: a fork storm (a build, a launcher spawning helpers) preempts the running tasks a little less eagerly.",
      Kind::Bool, NO, Target::SchedFeature("PLACE_DEADLINE_INITIAL"))),
    dbg(t("sched.feat_place_rel_deadline", "Scheduler", "PLACE_REL_DEADLINE (debugfs)",
      "Kernel 6.12+: a task moved to another runqueue (migration, cgroup or priority change) keeps its deadline relative to its own progress (default on) instead of getting a fresh one there. On = a migrated task neither jumps the queue nor falls back behind it; off = it is placed like a new arrival, which can delay a thread the load balancer just moved to the other CCD.",
      Kind::Bool, NO, Target::SchedFeature("PLACE_REL_DEADLINE"))),
    dbg(t("sched.feat_wakeup_preemption", "Scheduler", "WAKEUP_PREEMPTION (debugfs)",
      "Whether a task that wakes up may preempt the running one (default on). Off = no wake-up ever preempts: the running task keeps the CPU until its slice ends or the tick moves it on, as if everything ran as SCHED_BATCH. That is the most throughput a saturated machine gives (fewest context switches, warm caches) and the worst wake-up latency - input, audio and frame threads wait for a slice boundary. A batch/compile-box setting; never for gaming or desktop use.",
      Kind::Bool, NO, Target::SchedFeature("WAKEUP_PREEMPTION"))),
    dbg(t("sched.feat_pick_buddy", "Scheduler", "PICK_BUDDY (debugfs)",
      "Whether the scheduler may honour the 'next' buddy when it picks the next task (default on). The buddy is set by NEXT_BUDDY wake-up preemption, by yield_to() and by cgroup dequeue/pick; with PICK_BUDDY it runs next as long as it is still eligible, which keeps a waker and its wakee on warm caches. Off = the buddy is ignored and plain EEVDF order decides: strictly fair, a little less cache locality for hand-off heavy loads (game thread to render thread, compositor to client). It only matters while something sets a buddy, which is rare with NEXT_BUDDY off.",
      Kind::Bool, NO, Target::SchedFeature("PICK_BUDDY"))),
    dbg(t("sched.feat_delay_zero", "Scheduler", "DELAY_ZERO (debugfs)",
      "Companion of DELAY_DEQUEUE (default on): when a task that was kept in the competition to burn off negative lag is finally dequeued or woken, its lag is clipped to zero, so waiting out the delay never becomes a claim on extra CPU time later. Off = whatever lag it holds then is kept. No effect while DELAY_DEQUEUE is off.",
      Kind::Bool, NO, Target::SchedFeature("DELAY_ZERO"))),
    dbg(t("sched.feat_wa_idle", "Scheduler", "WA_IDLE (debugfs)",
      "First step of the wake-affine decision between the waking CPU and the CPU the task last ran on (default on): take an idle one of the two straight away, or the waker's CPU when a synchronous wake-up leaves it with nothing but the waker, before any load comparison. Off = the load comparison (WA_WEIGHT) decides alone, and without it the task simply stays on its previous CPU.",
      Kind::Bool, NO, Target::SchedFeature("WA_IDLE"))),
    dbg(t("sched.feat_wa_weight", "Scheduler", "WA_WEIGHT (debugfs)",
      "Second step of the wake-affine decision (default on): when neither WA_IDLE rule applies, compare the load the waker's CPU and the task's previous CPU would carry after the wake-up and pick the lighter one. Off = the task stays on its previous CPU unless WA_IDLE moved it: fewer cross-CPU moves and warmer caches, but a waker's data is no longer pulled together with its wakee.",
      Kind::Bool, NO, Target::SchedFeature("WA_WEIGHT"))),
    dbg(t("sched.feat_wa_bias", "Scheduler", "WA_BIAS (debugfs)",
      "Inside the WA_WEIGHT comparison, tilts the choice towards the CPU the task last ran on by half of the domain's imbalance_pct (default on): the task moves to the waker's CPU only when that is clearly lighter. Off = no tilt, so closely matched loads make a task hop between CPUs and lose its warm caches.",
      Kind::Bool, NO, Target::SchedFeature("WA_BIAS"))),
    dbg(t("sched.feat_util_est", "Scheduler", "UTIL_EST (debugfs)",
      "Utilisation estimation (default on): the utilisation a task showed around its last dequeues is remembered and used as a floor when it wakes, so schedutil and capacity-aware placement react at once to a task that always needs a lot instead of waiting for the decayed load average to climb. Off = utilisation rebuilds from the average after every sleep: slower frequency ramp-up for bursty loads (games, UI), lower clocks on idle-heavy ones.",
      Kind::Bool, NO, Target::SchedFeature("UTIL_EST"))),
    dbg(t("sched.feat_attach_age_load", "Scheduler", "ATTACH_AGE_LOAD (debugfs)",
      "When a task is attached to another fair runqueue or cgroup (a move between groups, a switch into the fair class) its load average is first aged up to the current time (default on), so a task that was away for long does not bring stale load with it. Off = it is attached with the load it had when it left. Load-tracking accuracy for the balancer, not a throughput lever.",
      Kind::Bool, NO, Target::SchedFeature("ATTACH_AGE_LOAD"))),
    dbg(t("sched.feat_nontask_capacity", "Scheduler", "NONTASK_CAPACITY (debugfs)",
      "Decrements a CPU's capacity by the time it does not spend running tasks (default on): interrupt handling, real-time and deadline work, stolen time under virtualisation. The balancer then places fair tasks on CPUs that really have time for them. Off = capacity ignores that time, so a CPU flooded with interrupts (network, GPU, USB) still looks fully available.",
      Kind::Bool, NO, Target::SchedFeature("NONTASK_CAPACITY"))),
    dbg(t("sched.feat_lb_min", "Scheduler", "LB_MIN (debugfs)",
      "The load balancer skips tasks whose load is below 16 unless earlier balancing attempts failed (default off). On = fewer migrations of nearly idle tasks, but a runqueue full of tiny tasks can stay unbalanced longer. Off = every movable task is a candidate.",
      Kind::Bool, NO, Target::SchedFeature("LB_MIN"))),
    dbg(t("sched.feat_ni_random", "Scheduler", "NI_RANDOM (debugfs)",
      "New-idle balancing (a CPU about to go idle looks for work to pull from busy neighbours) is done in proportion to its success rate, chosen by random draw (default on). On = idle entry gets cheaper on busy many-core machines where the search usually finds nothing; off = every idle entry searches: work is picked up a little sooner after a wake-up burst, at the price of more scheduler overhead on idle entry.",
      Kind::Bool, NO, Target::SchedFeature("NI_RANDOM"))),
    dbg(t("sched.feat_ni_rate", "Scheduler", "NI_RATE (debugfs)",
      "Second switch of the new-idle balancing change that introduced NI_RANDOM (default on). The kernel source documents only NI_RANDOM, so what this one does exactly is not described there: treat it as an experimental on/off toggle and leave it at its default unless a measured run says otherwise.",
      Kind::Bool, NO, Target::SchedFeature("NI_RATE"))),
    dbg(t("sched.feat_hrtick_dl", "Scheduler", "HRTICK_DL (debugfs)",
      "The HRTICK idea for SCHED_DEADLINE entities: arm a high-resolution timer for the exact end of a deadline runtime budget instead of waiting for the next tick (default on where the kernel was built with deferred hrtimer rearm, otherwise off). It only matters when something runs under SCHED_DEADLINE, which is rare on a desktop.",
      Kind::Bool, NO, Target::SchedFeature("HRTICK_DL"))),
    dbg(t("sched.feat_paranoid_avg", "Scheduler", "PARANOID_AVG (debugfs)",
      "Off by default; the kernel source has no comment on it, and by its name it concerns the average-virtual-runtime bookkeeping that EEVDF's eligibility test rests on. Not a tuning knob: it is listed so the whole feature list is visible and is never part of a calibration or autotune decision.",
      Kind::Bool, NO, Target::SchedFeature("PARANOID_AVG"))),
    dbg(t("sched.llc_epoch_period", "Scheduler", "llc epoch_period (debugfs, 7.2+)",
      "Cache-aware scheduling: length of the epoch over which a process's cache occupancy per LLC is accumulated before it is re-evaluated (the kernel reports it in its own unit; stock 3). Shorter reacts faster to a process changing its working set but flips its preferred LLC more often; longer is steadier. The kernel source has little commentary on it. Needs CONFIG_SCHED_CACHE.",
      int(1, 1000), NO, Target::File("/sys/kernel/debug/sched/llc_balancing/epoch_period"))),
    dbg(t("sched.llc_epoch_affinity_timeout", "Scheduler", "llc epoch_affinity_timeout (debugfs, 7.2+)",
      "Cache-aware scheduling: how many epochs a process keeps its preferred-LLC assignment before that preference may be dropped when its cache use no longer points there (stock 5). Larger = stickier placement of a game's threads on one CCD, smaller = quicker release. The kernel source has little commentary on it. Needs CONFIG_SCHED_CACHE.",
      int(1, 1000), NO, Target::File("/sys/kernel/debug/sched/llc_balancing/epoch_affinity_timeout"))),
    dbg(t("sched.numa_scan_size_mb", "Scheduler", "scan_size_mb (debugfs)",
      "NUMA balancing, How much address space (MB) one NUMA-balancing scan pass unmaps to sample page locality. Larger samples faster but costs more page faults. This machine has one NUMA node and kernel.numa_balancing is 0, so the value changes nothing here; the row exists so the whole scheduler is visible. Never part of a calibration.",
      int(1, 4096), NO, Target::File("/sys/kernel/debug/sched/numa_balancing/scan_size_mb"))),
    dbg(t("sched.numa_scan_period_min_ms", "Scheduler", "scan_period_min_ms (debugfs)",
      "NUMA balancing, Shortest interval (ms) between scans of one task; the scanner speeds up towards it while the task keeps faulting remote pages. This machine has one NUMA node and kernel.numa_balancing is 0, so the value changes nothing here; the row exists so the whole scheduler is visible. Never part of a calibration.",
      int(1, 600_000), NO, Target::File("/sys/kernel/debug/sched/numa_balancing/scan_period_min_ms"))),
    dbg(t("sched.numa_scan_period_max_ms", "Scheduler", "scan_period_max_ms (debugfs)",
      "NUMA balancing, Longest interval (ms) between scans of one task; the scanner slows down towards it once the task's pages are local. This machine has one NUMA node and kernel.numa_balancing is 0, so the value changes nothing here; the row exists so the whole scheduler is visible. Never part of a calibration.",
      int(1, 600_000), NO, Target::File("/sys/kernel/debug/sched/numa_balancing/scan_period_max_ms"))),
    dbg(t("sched.numa_scan_delay_ms", "Scheduler", "scan_delay_ms (debugfs)",
      "NUMA balancing, How long (ms) a new task runs before its first scan. This machine has one NUMA node and kernel.numa_balancing is 0, so the value changes nothing here; the row exists so the whole scheduler is visible. Never part of a calibration.",
      int(0, 600_000), NO, Target::File("/sys/kernel/debug/sched/numa_balancing/scan_delay_ms"))),
    dbg(t("sched.numa_hot_threshold_ms", "Scheduler", "hot_threshold_ms (debugfs)",
      "NUMA balancing, Memory tiering only: a page counts as hot when it faults again within this many ms, which makes it a candidate for promotion to the fast tier. This machine has one NUMA node and kernel.numa_balancing is 0, so the value changes nothing here; the row exists so the whole scheduler is visible. Never part of a calibration.",
      int(1, 600_000), NO, Target::File("/sys/kernel/debug/sched/numa_balancing/hot_threshold_ms"))),
    dbg(t("sched.rseq_slice_ext_nsec", "Scheduler", "rseq slice extension (debugfs)",
      "Upper bound (ns) of the time-slice extension a user thread may request through rseq: a thread inside a short critical section can ask to finish it before being preempted. Stock 5000. 0 effectively refuses the request. Only matters for programs that use the extension; the kernel clamps what it accepts, so a rejected value is reported by the write.",
      int(0, 100_000), NO, Target::File("/sys/kernel/debug/rseq/slice_ext_nsec"))),
    t("kernel.sched_rt_runtime_us", "Scheduler", "sched_rt_runtime_us",
      "How many microseconds per sched_rt_period_us real-time tasks (SCHED_FIFO/RR) may run before being throttled so normal tasks cannot starve. -1 or a value equal to the period = no throttle (what this system has). Lowering it protects the desktop from a runaway real-time thread, at the cost of capping real-time audio and input threads. A calibration only compares the stock limit with no limit, and only on a kernel that keeps time for ordinary tasks by itself; nothing sets the result for you.",
      int(-1, 1_000_000), NO, Target::File("/proc/sys/kernel/sched_rt_runtime_us")),
    t("kernel.sched_rr_timeslice_ms", "Scheduler", "sched_rr_timeslice_ms",
      "Time slice (ms) of SCHED_RR real-time tasks of equal priority before the next one runs. Stock 100. Only affects programs that run threads in SCHED_RR; ordinary and SCHED_FIFO tasks ignore it.",
      int(1, 10_000), NO, Target::File("/proc/sys/kernel/sched_rr_timeslice_ms")),
    dbg(t("mm.fault_around_bytes", "Memory", "fault_around_bytes (debugfs)",
      "On a page fault in a file-backed mapping (program text, shared libraries, mmapped game assets) the kernel also maps up to this many bytes of neighbouring pages that are already in the page cache (stock 65536; a power of two, at least the page size). Larger = fewer minor faults when memory is read sequentially, at the price of mapping pages that may never be touched; smaller = the opposite.",
      int(4096, 2_097_152), NO, Target::File("/sys/kernel/debug/fault_around_bytes"))),
    dbg(t("mm.tlb_single_page_flush_ceiling", "Memory", "tlb_single_page_flush_ceiling (debugfs, x86)",
      "x86 TLB flush policy: when a range is not larger than this many pages the kernel invalidates the pages one by one, above it flushes the whole TLB (stock 33). Higher keeps unrelated translations cached on larger ranges but spends more instructions per flush; lower flushes everything sooner. Small effect, visible mostly in heavy munmap or mprotect loads.",
      int(1, 4096), NO, Target::File("/sys/kernel/debug/x86/tlb_single_page_flush_ceiling"))),
    t("vm.laptop_mode", "Memory", "vm.laptop_mode",
      "Linux 7.0 and later ignore this value. Laptop mode batches disk writes: while it is non-zero the kernel delays writeback and flushes everything at once whenever a read has spun the disk up anyway (the value is how long, in seconds, dirty data may wait; 0 = off). Meant for spinning disks; on an SSD it only makes writeback bursty. Interacts with vm.dirty_writeback_centisecs and vm.dirty_expire_centisecs. This system has it at 2.",
      int(0, 600), NO, Target::File("/proc/sys/vm/laptop_mode")),
    t("vm.numa_stat", "Memory", "NUMA allocation statistics",
      "Track memory allocations by NUMA node. Turning this off clears the counters and affects monitoring. Turning it back on only counts new events.",
      Kind::Bool, NO, Target::File("/proc/sys/vm/numa_stat")),
    t("vm.min_slab_ratio", "Memory", "Reclaimable slab threshold (%)",
      "Threshold for reclaimable slab pages during local NUMA reclaim. Lower values allow reclaim sooner. Has no effect with zone_reclaim_mode disabled.",
      int(0, 100), NO, Target::File("/proc/sys/vm/min_slab_ratio")),
    t("vm.min_unmapped_ratio", "Memory", "Unmapped page threshold (%)",
      "Threshold for unmapped file pages during local NUMA reclaim. Lower values can increase local reclaim work. Has no effect with zone_reclaim_mode disabled.",
      int(0, 100), NO, Target::File("/proc/sys/vm/min_unmapped_ratio")),
    t("vm.oom_kill_allocating_task", "Memory", "vm.oom_kill_allocating_task",
      "When memory runs out: 0 = the OOM killer scans every task and kills the one with the worst score, 1 = it kills the task that triggered the allocation without scanning. 1 is quicker on machines with very many tasks but can kill an innocent small process. Behaviour, not performance: never part of a calibration.",
      Kind::Bool, NO, Target::File("/proc/sys/vm/oom_kill_allocating_task")),
    t("vm.overcommit_memory", "Memory", "vm.overcommit_memory",
      "How the kernel answers requests for more memory than there is. 0 = a rough check, refuses only absurd requests (stock); 1 = never refuse (some databases and emulators want it); 2 = strict: total commitments may not exceed swap plus overcommit_ratio % of RAM. With 2, games, browsers and Wine that reserve large address ranges can fail to start or crash although memory is free.",
      Kind::Choice, Options::Fixed(&["0", "1", "2"]), Target::File("/proc/sys/vm/overcommit_memory")),
    t("vm.overcommit_ratio", "Memory", "vm.overcommit_ratio (%)",
      "Share of RAM that may be committed with vm.overcommit_memory = 2 (stock 50); no effect in modes 0 and 1. Not offered while vm.overcommit_kbytes is set, because the kernel uses only one of the two.",
      int(10, 200), NO, Target::File("/proc/sys/vm/overcommit_ratio")),
    t("vm.admin_reserve_kbytes", "Memory", "vm.admin_reserve_kbytes",
      "Memory kept back so an administrator can still log in and stop a program when memory is committed (stock 8192). Raise it to 131072 before you use vm.overcommit_memory = 2.",
      int(1_024, 1_048_576), NO, Target::File("/proc/sys/vm/admin_reserve_kbytes")),
    t("vm.user_reserve_kbytes", "Memory", "vm.user_reserve_kbytes",
      "With vm.overcommit_memory = 2, memory a single program must leave free so its user can still act (stock: 3 % of the program's size, at most 131072). No effect in modes 0 and 1.",
      int(0, 4_194_304), NO, Target::File("/proc/sys/vm/user_reserve_kbytes")),
    t("vm.lowmem_reserve_ratio_dma32", "Memory", "Low-memory reserve ratio (DMA32)",
      "Keeps part of the memory below 4 GB free for devices that can only reach that range. This is a divisor: a lower number reserves more (stock 256). Low values leave less memory for programs. The other zones of vm.lowmem_reserve_ratio stay as they are.",
      int(16, 1024), NO, Target::Column("/proc/sys/vm/lowmem_reserve_ratio", 1)),
    t("vm.nr_hugepages", "Memory", "Reserved huge pages (hugetlb)",
      "Number of huge pages (2 MB each on x86) taken out of normal memory for programs that ask for hugetlb memory: virtual machines, some databases, DPDK. Everything else, games included, uses transparent huge pages instead and simply loses this memory: 1024 pages = 2 GB. If memory is too fragmented the kernel reserves fewer and the row reports the difference.",
      int(0, 65_536), NO, Target::File("/proc/sys/vm/nr_hugepages")),
    t("fs.fuse_max_pages_limit", "Memory", "FUSE largest request (pages)",
      "Largest read or write a FUSE file system may use, in 4 KB pages (stock 256 = 1 MB). Larger requests can speed up big sequential copies on FUSE mounts such as rclone or mergerfs, if the program asks for them. Applies to file systems mounted afterwards.",
      int(32, 65_535), NO, Target::File("/proc/sys/fs/fuse/max_pages_limit")),
    t("fs.inotify.max_queued_events", "Memory", "inotify event queue limit",
      "Maximum queued events per newly created inotify instance. Raising this may help file watchers during large builds, but permits more kernel memory use. Restart the watcher to use the new limit.",
      int(1024, 262_144), NO, Target::File("/proc/sys/fs/inotify/max_queued_events")),
    t("fs.aio_max_nr", "Memory", "Native AIO request limit",
      "System-wide limit on requests reserved by Linux native AIO contexts. Check aio-nr before adjusting. A low limit can make io_setup fail. This setting does not control io_uring.",
      int(65_536, 1_048_576), NO, Target::File("/proc/sys/fs/aio-max-nr")),
    t("fs.inotify.max_user_instances", "Memory", "fs.inotify.max_user_instances",
      "How many inotify instances (file-change watchers) one user may hold open. Stock 128 is low for a desktop: every IDE, Steam, Syncthing, file manager, browser and Electron app takes several, and once the limit is reached new watchers fail (Too many open files / inotify instance limit reached) - a file manager stops refreshing or an editor stops noticing changes. 1024 is the common distribution value (Fedora, Arch). Each instance costs a little kernel memory only while it is in use.",
      int(128, 65536), NO, Target::File("/proc/sys/fs/inotify/max_user_instances")),
    t("fs.inotify.max_user_watches", "Memory", "fs.inotify.max_user_watches",
      "How many files and directories one user may watch through inotify in total. The stock value scales with RAM; IDEs and file sync tools watching large trees (source checkouts, game libraries, photo folders) can still run out and then silently miss changes. 524288 is the value IDEs recommend. A watch costs about 1 KB of kernel memory only while it exists, so a high limit costs nothing until it is used.",
      int(8192, 4_194_304), NO, Target::File("/proc/sys/fs/inotify/max_user_watches")),
    t("mm.ksm_use_zero_pages", "Memory", "KSM use_zero_pages",
      "Kernel Samepage Merging: when on, pages that are entirely zero are merged with the kernel's shared zero page even when they are not otherwise identical to a merge candidate. Has no effect while KSM is off (mm.ksm_run = 0, as here). Never part of a calibration.",
      Kind::Bool, NO, Target::File("/sys/kernel/mm/ksm/use_zero_pages")),
    t("mm.ksm_smart_scan", "Memory", "KSM smart_scan",
      "Kernel Samepage Merging: when on, the scanner skips pages it has repeatedly failed to merge, so it spends its pages_to_scan budget on pages that can still merge. Has no effect while KSM is off (mm.ksm_run = 0, as here). Never part of a calibration.",
      Kind::Bool, NO, Target::File("/sys/kernel/mm/ksm/smart_scan")),
    t("mm.ksm_pages_to_scan", "Memory", "KSM pages_to_scan",
      "Kernel Samepage Merging: how many pages the scanner looks at in each pass (stock 100). More = identical pages are merged sooner, at the price of more ksmd CPU time; fewer = the opposite. The kernel refuses the write while the KSM advisor (mm.ksm_advisor) is on, because the advisor sets this value itself. Has no effect while KSM is off (mm.ksm_run = 0, as here). Never part of a calibration.",
      int(1, 100_000), NO, Target::File("/sys/kernel/mm/ksm/pages_to_scan")),
    t("mm.ksm_sleep_ms", "Memory", "KSM sleep_millisecs",
      "Kernel Samepage Merging: how long (ms) ksmd sleeps between two scan passes (stock 20). Longer = less background CPU and fewer wake-ups, slower merging; shorter = the opposite. Has no effect while KSM is off (mm.ksm_run = 0, as here). Never part of a calibration.",
      int(0, 10_000), NO, Target::File("/sys/kernel/mm/ksm/sleep_millisecs")),
    root(t("damon.reclaim_min_age_us", "Memory", "Early reclaim: cold after",
      "Microseconds memory must stay unused before early reclaim takes it. Only matters for early reclaim (DAMON). It is read when early reclaim is switched on, so switch that off and on after a change.",
      int(1_000_000, 86_400_000_000), NO, Target::File("/sys/module/damon_reclaim/parameters/min_age"))),
    root(t("damon.reclaim_quota_bytes", "Memory", "Early reclaim: bytes per second",
      "Most memory early reclaim may take back each second. Only matters for early reclaim (DAMON). It is read when early reclaim is switched on, so switch that off and on after a change.",
      int(0, 17_179_869_184), NO, Target::File("/sys/module/damon_reclaim/parameters/quota_sz"))),
    root(t("damon.reclaim_quota_ms", "Memory", "Early reclaim: time per second",
      "Milliseconds of CPU time early reclaim may use each second. Only matters for early reclaim (DAMON). It is read when early reclaim is switched on, so switch that off and on after a change.",
      int(0, 1000), NO, Target::File("/sys/module/damon_reclaim/parameters/quota_ms"))),
    root(t("damon.reclaim_skip_anon", "Memory", "Early reclaim: files only",
      "Leaves program memory alone and takes back only file cache. Only matters for early reclaim (DAMON). It is read when early reclaim is switched on, so switch that off and on after a change.",
      Kind::Bool, NO, Target::File("/sys/module/damon_reclaim/parameters/skip_anon"))),
    root(t("damon.reclaim_start_free", "Memory", "Early reclaim: start below",
      "Free memory in tenths of a percent below which early reclaim starts. Only matters for early reclaim (DAMON). It is read when early reclaim is switched on, so switch that off and on after a change. Must stay between the lower limit (200) and the upper limit (500).",
      int(0, 1000), NO, Target::File("/sys/module/damon_reclaim/parameters/wmarks_mid"))),
    root(t("mm.damon_reclaim", "Memory", "DAMON proactive reclaim",
      "DAMON_RECLAIM: a kernel thread watches memory access and reclaims (pages out, to zram or disk swap) regions nobody has touched for 2 minutes, before memory actually runs short, so a game or browser that suddenly needs memory finds it free instead of waiting for reclaim. It is active only while free memory is between about 20 % and 40-50 % of RAM and spends at most 10 ms of CPU per second. A page it took out comes back with a fault on the next access. Off (stock) = reclaim only under real pressure. Background work measured in minutes: never part of a calibration.",
      Kind::Bool, NO, Target::File("/sys/module/damon_reclaim/parameters/enabled"))),
    t("kernel.numa_promote_rate_limit", "Memory", "numa_balancing_promote_rate_limit_MBps",
      "Memory tiering only: the most MB per second NUMA balancing may promote from the slow memory tier to the fast one (stock 65536). Without a second memory tier, as on this laptop, nothing is promoted and the value changes nothing. Never part of a calibration.",
      int(0, 1_000_000), NO, Target::File("/proc/sys/kernel/numa_balancing_promote_rate_limit_MBps")),
    dbg(t("net.wifi_aql_enable", "Network", "Wi-Fi airtime queue limit (debugfs)",
      "mac80211's Airtime Queue Limit caps how much transmit airtime one station may have queued in the driver, so a slow client cannot fill the queue and add latency for all others. 1 = on (stock), 0 = off, only useful to compare against. Present only while a mac80211 Wi-Fi driver such as mt76 is loaded.",
      Kind::Bool, NO, Target::AnyFile(&["/sys/kernel/debug/ieee80211/phy0/aql_enable", "/sys/kernel/debug/ieee80211/phy1/aql_enable"]))),
    dbg(t("net.wifi_aql_threshold", "Network", "Wi-Fi AQL threshold (debugfs)",
      "Airtime queue limit threshold (microseconds of airtime, stock 24000): once the whole interface has more than this queued, the per-station limit tightens. Lower = lower latency under load, higher = more queued data for throughput. Present only while a mac80211 Wi-Fi driver is loaded.",
      int(1000, 200_000), NO, Target::AnyFile(&["/sys/kernel/debug/ieee80211/phy0/aql_threshold", "/sys/kernel/debug/ieee80211/phy1/aql_threshold"]))),
    dbg(t("net.wifi_napi_threaded", "Network", "Wi-Fi threaded NAPI (mt76, debugfs)",
      "mt76 Wi-Fi driver: 1 = receive processing runs in its own kernel thread that the scheduler can place and prioritise, 0 = in the softirq on the interrupted CPU. A thread isolates network load from the cores a game uses; softirq has lower per-packet overhead. Present only with an mt76 adapter.",
      Kind::Bool, NO, Target::AnyFile(&["/sys/kernel/debug/ieee80211/phy0/mt76/napi_threaded", "/sys/kernel/debug/ieee80211/phy1/mt76/napi_threaded"]))),
    dbg(t("net.mt76_runtime_pm", "Network", "Wi-Fi runtime power management (mt76, debugfs)",
      "mt76 Wi-Fi driver: 1 lets the radio power down between bursts of traffic once the idle timeout below has passed, which saves battery power; every wake-up from that state adds latency to the next packet (a game's first packet after a quiet moment, a ping). 0 keeps the chip awake: lowest latency, a little more idle power. Present only with an mt76 adapter.",
      Kind::Bool, NO, Target::AnyFile(&["/sys/kernel/debug/ieee80211/phy0/mt76/runtime-pm", "/sys/kernel/debug/ieee80211/phy1/mt76/runtime-pm"]))),
    dbg(t("net.mt76_idle_timeout", "Network", "Wi-Fi runtime-PM idle timeout (mt76, debugfs)",
      "mt76 Wi-Fi driver: how long (ms) the adapter must be idle before runtime power management may power it down (stock 84 here). Only matters while the row above is on. Shorter = saves more power but wakes (and adds latency) more often; longer = fewer wake-ups. Present only with an mt76 adapter.",
      int(1, 10_000), NO, Target::AnyFile(&["/sys/kernel/debug/ieee80211/phy0/mt76/idle-timeout", "/sys/kernel/debug/ieee80211/phy1/mt76/idle-timeout"]))),
    dbg(t("net.mt76_deep_sleep", "Network", "Wi-Fi deep sleep (mt76, debugfs)",
      "mt76 Wi-Fi driver: 1 lets the firmware enter its deepest low-power state between beacons, 0 keeps it lighter. Deep sleep saves idle power on battery and costs wake-up latency on the next packet, like the runtime power management row. Present only with an mt76 adapter whose driver offers it.",
      Kind::Bool, NO, Target::AnyFile(&["/sys/kernel/debug/ieee80211/phy0/mt76/deep-sleep", "/sys/kernel/debug/ieee80211/phy1/mt76/deep-sleep"]))),
    dbg(t("bt.conn_min_interval", "Network", "Bluetooth LE min connection interval (debugfs)",
      "Lower bound of the connection interval (units of 1.25 ms, stock 24 = 30 ms) the host proposes for new Bluetooth LE connections. A shorter interval makes a wireless mouse, keyboard or controller report more often (lower input latency) and costs the device battery. Applies to connections made after the change, not to ones already open: reconnect the device. Present only with a Bluetooth adapter.",
      int(6, 3200), NO, Target::AnyFile(&["/sys/kernel/debug/bluetooth/hci0/conn_min_interval", "/sys/kernel/debug/bluetooth/hci1/conn_min_interval"]))),
    dbg(t("bt.conn_max_interval", "Network", "Bluetooth LE max connection interval (debugfs)",
      "Upper bound of the connection interval (units of 1.25 ms, stock 40 = 50 ms) for new Bluetooth LE connections; the device and host settle on a value between the minimum and this. Keep it at or above the minimum row. Lower = tighter latency ceiling for input devices, more battery use on them. Applies to connections made after the change. Present only with a Bluetooth adapter.",
      int(6, 3200), NO, Target::AnyFile(&["/sys/kernel/debug/bluetooth/hci0/conn_max_interval", "/sys/kernel/debug/bluetooth/hci1/conn_max_interval"]))),
    t("mm.swap_vma_readahead", "Memory", "Swap VMA readahead",
      "How the kernel reads ahead when it swaps pages back in: true = per-VMA readahead, which follows the access pattern of each mapping (good when a game or browser touches its memory in strides), false = the older readahead around the swap slot (good for sequential swap layouts). Only matters when the machine actually swaps, including to zram. Used together with vm.page-cluster.",
      Kind::Bool, NO, Target::File("/sys/kernel/mm/swap/vma_ra_enabled")),
    // Hand-set rows with estimated effects (effects.rs)
    t("vm.oom_dump_tasks", "Memory", "List tasks when memory runs out",
      "Writes every task to the kernel log when a program is killed for memory.",
      Kind::Bool, NO, Target::File("/proc/sys/vm/oom_dump_tasks")),
    t("vm.vfs_cache_pressure_denom", "Memory", "Fine scale for file name cache",
      "The number the file name cache pressure is divided by; larger allows values below one percent. Works together with vm.vfs_cache_pressure: the pressure is that number divided by this one.",
      int(100, 100_000), NO, Target::File("/proc/sys/vm/vfs_cache_pressure_denom")),
    t("vm.nr_overcommit_hugepages", "Memory", "Extra huge pages on demand",
      "2 MB pages programs may take beyond the reserved ones, returned after use. Only programs that ask for reserved huge pages use it, such as databases and virtual machines.",
      int(0, 1_048_576), NO, Target::File("/proc/sys/vm/nr_overcommit_hugepages")),
    t("vm.nr_hugepages_1g", "Memory", "Reserved 1 GB pages",
      "Takes whole gigabytes out of normal use for programs that ask for 1 GB pages. Only programs that ask for reserved huge pages use it, such as databases and virtual machines. Works best right after start; later there may be no free gigabyte in one piece.",
      int(0, 1024), NO, Target::File("/sys/kernel/mm/hugepages/hugepages-1048576kB/nr_hugepages")),
    t("vm.hugetlb_optimize_vmemmap", "Memory", "Shrink huge page records",
      "Frees most of the bookkeeping of reserved huge pages, about 16 MB per GB. Only programs that ask for reserved huge pages use it, such as databases and virtual machines.",
      Kind::Bool, NO, Target::File("/proc/sys/vm/hugetlb_optimize_vmemmap")),
    t("fs.dentry_negative", "Memory", "Forget names of deleted files",
      "Drops a file name from the cache as soon as the file is deleted.",
      Kind::Bool, NO, Target::File("/proc/sys/fs/dentry-negative")),
    t("fs.pipe_user_pages_soft", "Memory", "Pipe memory per user",
      "Pages one user's pipes may hold before new ones get a single page.",
      int(0, 4_194_304), NO, Target::File("/proc/sys/fs/pipe-user-pages-soft")),
    t("fs.pipe_max_size", "Memory", "Largest pipe",
      "Size a program may ask for when it connects two programs. Only programs that ask for a larger pipe use it.",
      int(65_536, 67_108_864), NO, Target::File("/proc/sys/fs/pipe-max-size")),
    t("mm.numa_demotion", "Memory", "Move cold pages to slow memory",
      "Under pressure pages move to slower memory before anything is swapped out. Only with memory of different speeds, for example CXL memory.",
      Kind::Bool, NO, Target::File("/sys/kernel/mm/numa/demotion_enabled")),
    t("mm.weighted_interleave_auto", "Memory", "Memory weights by bandwidth",
      "Spreads pages over the memory nodes by their measured speed. Only with more than one memory node, usually servers with several processors. Only programs that use the weighted interleave policy notice it.",
      Kind::Bool, NO, Target::File("/sys/kernel/mm/mempolicy/weighted_interleave/auto")),
    t("thp.shmem_16k", "Memory", "Shared memory in 16 KB pages",
      "Page size for memory programs share, such as window contents. \"advise\" helps only programs that ask for it; \"always\" can waste much memory.",
      Kind::Choice, BR, Target::File("/sys/kernel/mm/transparent_hugepage/hugepages-16kB/shmem_enabled")),
    t("thp.shmem_32k", "Memory", "Shared memory in 32 KB pages",
      "Page size for memory programs share, such as window contents. \"advise\" helps only programs that ask for it; \"always\" can waste much memory.",
      Kind::Choice, BR, Target::File("/sys/kernel/mm/transparent_hugepage/hugepages-32kB/shmem_enabled")),
    t("thp.shmem_128k", "Memory", "Shared memory in 128 KB pages",
      "Page size for memory programs share, such as window contents. \"advise\" helps only programs that ask for it; \"always\" can waste much memory.",
      Kind::Choice, BR, Target::File("/sys/kernel/mm/transparent_hugepage/hugepages-128kB/shmem_enabled")),
    t("thp.shmem_256k", "Memory", "Shared memory in 256 KB pages",
      "Page size for memory programs share, such as window contents. \"advise\" helps only programs that ask for it; \"always\" can waste much memory.",
      Kind::Choice, BR, Target::File("/sys/kernel/mm/transparent_hugepage/hugepages-256kB/shmem_enabled")),
    t("thp.shmem_512k", "Memory", "Shared memory in 512 KB pages",
      "Page size for memory programs share, such as window contents. \"advise\" helps only programs that ask for it; \"always\" can waste much memory.",
      Kind::Choice, BR, Target::File("/sys/kernel/mm/transparent_hugepage/hugepages-512kB/shmem_enabled")),
    t("thp.shmem_1m", "Memory", "Shared memory in 1 MB pages",
      "Page size for memory programs share, such as window contents. \"advise\" helps only programs that ask for it; \"always\" can waste much memory.",
      Kind::Choice, BR, Target::File("/sys/kernel/mm/transparent_hugepage/hugepages-1024kB/shmem_enabled")),
    t("mm.ksm_max_page_sharing", "Memory", "KSM: owners per page",
      "How many places may share one merged page. Only matters while KSM page merging is on. The kernel refuses the change while merged pages exist.",
      int(2, 65_536), NO, Target::File("/sys/kernel/mm/ksm/max_page_sharing")),
    t("mm.ksm_merge_across_nodes", "Memory", "KSM: merge across memory nodes",
      "Merges equal pages also when they sit on different memory nodes. Only matters while KSM page merging is on. The kernel refuses the change while merged pages exist. Only with more than one memory node, usually servers with several processors.",
      Kind::Bool, NO, Target::File("/sys/kernel/mm/ksm/merge_across_nodes")),
    t("mm.ksm_chain_prune_ms", "Memory", "KSM: clean-up interval",
      "How often lists of merged pages are checked for leftovers. Only matters while KSM page merging is on.",
      int(0, 600_000), NO, Target::File("/sys/kernel/mm/ksm/stable_node_chains_prune_millisecs")),
    t("mm.ksm_advisor_max_cpu", "Memory", "KSM adviser: most CPU",
      "Percent of one CPU that merging may use while the adviser is on. Only matters while KSM page merging is on. Only while the KSM adviser is set to scan-time.",
      int(1, 100), NO, Target::File("/sys/kernel/mm/ksm/advisor_max_cpu")),
    t("mm.ksm_advisor_target_s", "Memory", "KSM adviser: time per scan",
      "Seconds in which all candidate pages should be scanned once. Only matters while KSM page merging is on. Only while the KSM adviser is set to scan-time.",
      int(10, 3600), NO, Target::File("/sys/kernel/mm/ksm/advisor_target_scan_time")),
    t("mm.ksm_advisor_min_pages", "Memory", "KSM adviser: fewest pages",
      "Smallest number of pages the adviser scans per round. Only matters while KSM page merging is on. Only while the KSM adviser is set to scan-time.",
      int(1, 100_000), NO, Target::File("/sys/kernel/mm/ksm/advisor_min_pages_to_scan")),
    t("mm.ksm_advisor_max_pages", "Memory", "KSM adviser: most pages",
      "Largest number of pages the adviser scans per round. Only matters while KSM page merging is on. Only while the KSM adviser is set to scan-time.",
      int(1, 1_000_000), NO, Target::File("/sys/kernel/mm/ksm/advisor_max_pages_to_scan")),
    root(t("damon.lru_hot_permille", "Memory", "Memory sorting: hot above",
      "Access rate in tenths of a percent above which memory counts as hot. Needs a kernel with DAMON memory sorting. Limits are read when it is switched on.",
      int(1, 1000), NO, Target::File("/sys/module/damon_lru_sort/parameters/hot_thres_access_freq"))),
    root(t("damon.lru_cold_age_us", "Memory", "Memory sorting: cold after",
      "Microseconds without use after which memory counts as cold. Needs a kernel with DAMON memory sorting. Limits are read when it is switched on.",
      int(1_000_000, 86_400_000_000), NO, Target::File("/sys/module/damon_lru_sort/parameters/cold_min_age"))),
    root(t("damon.lru_quota_ms", "Memory", "Memory sorting: time per second",
      "Milliseconds of CPU time sorting may use each second. Needs a kernel with DAMON memory sorting. Limits are read when it is switched on.",
      int(0, 1000), NO, Target::File("/sys/module/damon_lru_sort/parameters/quota_ms"))),
    root(t("mm.damon_lru_sort", "Memory", "Sort memory by use",
      "Marks hot and cold memory ahead of time, so the right pages leave when memory runs short. Needs a kernel with DAMON memory sorting. Limits are read when it is switched on. Cannot run together with early reclaim (mm.damon_reclaim).",
      Kind::Bool, NO, Target::File("/sys/module/damon_lru_sort/parameters/enabled"))),
    t("zram.writeback_batch", "Memory", "zram: pages written at once",
      "Pages moved to the backing disk in parallel. Only with a backing disk set up for zram.",
      int(1, 1024), NO, Target::Glob(&["/sys/block/zram*/writeback_batch_size"])),
    t("zram.writeback_limit_on", "Memory", "zram: limit writes to disk",
      "Writes to the backing disk stop when the budget in writeback_limit is used up. Only with a backing disk set up for zram. The budget starts at 0, so writing stops at once unless a program fills writeback_limit.",
      Kind::Bool, NO, Target::Glob(&["/sys/block/zram*/writeback_limit_enable"])),
    t("net.netdev_budget", "Network", "Receive budget per softirq (packets)",
      "How many packets one network softirq pass may process before yielding the CPU (stock 300). Higher = better throughput under heavy traffic, but other work on that core waits longer; lower = lower latency for everything else, at the risk of dropped packets on a very busy link. Works together with the time budget row below: whichever limit is hit first ends the pass.",
      int(1, 10_000), NO, Target::File("/proc/sys/net/core/netdev_budget")),
    t("net.netdev_budget_usecs", "Network", "Receive time budget per softirq (µs)",
      "The longest time (µs) one network softirq pass may run before yielding the CPU (stock: two timer ticks, which is 2000 at 1000 Hz, 6666 at 300 Hz and 8000 at 250 Hz). The kernel accepts nothing shorter than that, so this row can only be raised: a longer limit favours throughput, a game thread on the same core may wait longer. Works together with the packet budget row above.",
      int(100, 100_000), NO, Target::File("/proc/sys/net/core/netdev_budget_usecs")),
    t("net.dev_weight", "Network", "NAPI weight (packets per poll)",
      "How many packets one NAPI poll of a network device handles before it is rescheduled (stock 64). Lower = more even sharing of the CPU between devices and with other work, higher = fewer polls per second under load. Small effect on a laptop with one active adapter; changes take effect immediately for the receive path.",
      int(1, 4096), NO, Target::File("/proc/sys/net/core/dev_weight")),
    t("net.gro_normal_batch", "Network", "GRO batch before delivery (segments)",
      "How many coalesced (GRO) segments the receive path collects before handing them to the protocol stack as one batch (stock 8). Higher = fewer stack entries and a little more throughput, lower = each segment reaches the stack sooner (slightly lower latency). Works with the GRO flush timeout row.",
      int(1, 64), NO, Target::File("/proc/sys/net/core/gro_normal_batch")),
    t("net.tcp_limit_output_bytes", "Network", "TCP output limit per socket (bytes)",
      "TCP Small Queues: how many bytes one TCP socket may have waiting in the qdisc and the device queue at once (stock 4194304 here). A lower limit keeps queues short, which cuts bufferbloat and latency for interactive traffic sharing the link; a higher one lets a single bulk transfer keep the link fuller. Only matters when a connection is fast enough to fill the limit.",
      int(4096, 1_073_741_824), NO, Target::File("/proc/sys/net/ipv4/tcp_limit_output_bytes")),
    t("net.tx_queue_len", "Network", "Interface transmit queue (packets)",
      "Set the transmit queue length on all physical network interfaces. A shorter queue may reduce waiting but drop packets during bursts. Some queue disciplines use their own limits.",
      int(16, 16_384), NO, Target::NetIf("tx_queue_len")),
    t("net.dev_weight_rx_bias", "Network", "Receive processing multiplier (RPS)",
      "Multiply dev_weight for receive packet steering. A higher value lets RPS use more of the receive budget and can leave less time for other work.",
      int(1, 8), NO, Target::File("/proc/sys/net/core/dev_weight_rx_bias")),
    t("net.dev_weight_tx_bias", "Network", "Transmit processing multiplier",
      "Multiply dev_weight for transmit softirq processing per CPU. Higher values allow larger batches but can delay other tasks.",
      int(1, 8), NO, Target::File("/proc/sys/net/core/dev_weight_tx_bias")),
    t("net.tcp_tso_rtt_log", "Network", "TCP TSO scaling by RTT",
      "Adjust TCP segmentation batches on short round trips. Larger batches may save CPU at the cost of burstier traffic. Zero disables RTT-based sizing.",
      int(0, 31), NO, Target::File("/proc/sys/net/ipv4/tcp_tso_rtt_log")),
    t("net.tcp_rcvbuf_low_rtt", "Network", "TCP receive buffer RTT threshold (µs)",
      "Below this round-trip time, TCP receive buffer auto-tuning grows buffers more slowly to limit cache pressure. Requires TCP receive buffer auto-tuning.",
      int(0, 100_000), NO, Target::File("/proc/sys/net/ipv4/tcp_rcvbuf_low_rtt")),
    t("net.tcp_pingpong_thresh", "Network", "TCP request/reply threshold",
      "Number of exchanges before TCP treats a flow as request/reply traffic for delayed acknowledgements. Higher values postpone that classification. This does not affect UDP.",
      int(1, 255), NO, Target::File("/proc/sys/net/ipv4/tcp_pingpong_thresh")),
    t("net.tcp_backlog_ack_defer", "Network", "Batch TCP backlog acknowledgements",
      "When an application drains the socket backlog, TCP can send one acknowledgement for the batch. This may reduce time spent in a socket call during bursts.",
      Kind::Bool, NO, Target::File("/proc/sys/net/ipv4/tcp_backlog_ack_defer")),
    t("net.tcp_moderate_rcvbuf", "Network", "TCP receive buffer auto-tuning",
      "Allow TCP to grow receive buffers up to the third tcp_rmem value as needed. Disabling this may reduce throughput on high-bandwidth, high-latency paths.",
      Kind::Bool, NO, Target::File("/proc/sys/net/ipv4/tcp_moderate_rcvbuf")),
    t("net.tcp_min_tso_segs", "Network", "TCP minimum TSO segments",
      "Lower bound for TCP segmentation offload sizing when used by the congestion controller. Larger batches can reduce CPU work but increase bursts. This does not change UDP traffic.",
      int(1, 64), NO, Target::File("/proc/sys/net/ipv4/tcp_min_tso_segs")),
    t("net.tcp_tso_win_divisor", "Network", "TCP TSO window divisor",
      "Divisor used to limit the share of the congestion window in a single TSO frame. A larger divisor favors smaller bursts and may cost CPU time. Compare under sustained TCP upload.",
      int(1, 64), NO, Target::File("/proc/sys/net/ipv4/tcp_tso_win_divisor")),
    t("net.tcp_autocorking", "Network", "TCP autocorking",
      "When on (stock), TCP merges several small writes into one packet if an earlier packet of that socket is still queued in the device. Fewer packets and less CPU, at the cost of holding a small write back for a moment. Off sends every write immediately: lowest latency for chatty protocols, more small packets.",
      Kind::Bool, NO, Target::File("/proc/sys/net/ipv4/tcp_autocorking")),
    t("net.tcp_pacing_ss_ratio", "Network", "TCP pacing rate, slow start (%)",
      "Percentage of the estimated bandwidth at which TCP paces packets while in slow start (stock 200 = twice the current rate, so the window can still double each round trip). Lower = gentler, smoother start with less burst loss, higher = faster ramp-up. Only applies with a pacing qdisc such as fq or with TCP's internal pacing (BBR uses its own).",
      int(1, 1000), NO, Target::File("/proc/sys/net/ipv4/tcp_pacing_ss_ratio")),
    t("net.tcp_pacing_ca_ratio", "Network", "TCP pacing rate, congestion avoidance (%)",
      "Percentage of the estimated bandwidth at which TCP paces packets after slow start (stock 120). Higher probes for more bandwidth, lower stays closer to the measured rate and keeps queues shorter. Same pacing conditions as the slow-start row.",
      int(1, 1000), NO, Target::File("/proc/sys/net/ipv4/tcp_pacing_ca_ratio")),
    t("net.tcp_ecn", "Network", "TCP ECN",
      "Explicit Congestion Notification: 0 = off, 1 = request ECN on outgoing connections and accept it on incoming ones, 2 = accept it only when the peer asks (stock). With 1, routers that support ECN can signal congestion by marking packets instead of dropping them, which helps latency on queue-managed links; a few old middleboxes mishandle it, so connections to those hosts can stall until the kernel falls back. Kernels with Accurate ECN also take 3 = request and accept AccECN, 4 = accept AccECN but request only classic ECN, 5 = accept AccECN and request nothing. AccECN reports every mark instead of one per round trip; both ends have to support it.",
      int(0, 5), NO, Target::File("/proc/sys/net/ipv4/tcp_ecn")),
    t("net.tcp_rmem_max", "Network", "TCP receive auto-tuning ceiling (bytes)",
      "The third value of tcp_rmem: how far TCP may grow the receive buffer of one connection by itself (stock 6291456). It caps download speed on fast links with a long round trip: ceiling / round-trip time, about 250 Mbit/s at 200 ms with the stock value. Raise it for distant servers on a fast line; more memory per busy connection. The minimum and default values stay as they are. Not the same as net.rmem_max, which only limits programs that set a size themselves.",
      int(131_072, 1_073_741_824), NO, Target::Column("/proc/sys/net/ipv4/tcp_rmem", 2)),
    t("net.tcp_wmem_max", "Network", "TCP send auto-tuning ceiling (bytes)",
      "The third value of tcp_wmem: how far TCP may grow the send buffer of one connection by itself (stock 4194304). The upload counterpart of the receive ceiling. The minimum and default values stay as they are.",
      int(65_536, 1_073_741_824), NO, Target::Column("/proc/sys/net/ipv4/tcp_wmem", 2)),
    t("net.tcp_rto_min_us", "Network", "TCP minimum retransmission timeout (µs)",
      "Shortest time TCP waits for an acknowledgement before it sends a packet again (stock 200000 = 200 ms). Lower recovers faster from a lost last packet on a low-latency network; too low resends packets that were only delayed (Wi-Fi power save, delayed acknowledgements). A route with its own rto_min keeps it.",
      int(5_000, 1_000_000), NO, Target::File("/proc/sys/net/ipv4/tcp_rto_min_us")),
    t("net.tcp_comp_sack_delay_ns", "Network", "TCP SACK compression delay (ns)",
      "Longest time TCP holds back a selective acknowledgement to merge several into one (stock 1000000 = 1 ms). Fewer acknowledgements save CPU and Wi-Fi air time; shorter tells the sender about a loss sooner.",
      int(0, 100_000_000), NO, Target::File("/proc/sys/net/ipv4/tcp_comp_sack_delay_ns")),
    t("net.tcp_comp_sack_slack_ns", "Network", "TCP SACK compression timer slack (ns)",
      "How much later than planned the SACK compression timer may fire, so it can share a wake-up with other timers (stock 100000 or 10000, depending on the kernel).",
      int(0, 100_000_000), NO, Target::File("/proc/sys/net/ipv4/tcp_comp_sack_slack_ns")),
    t("net.tcp_comp_sack_nr", "Network", "TCP SACK compression limit",
      "How many selective acknowledgements may be merged into one (stock 44). 0 turns the compression off.",
      int(0, 255), NO, Target::File("/proc/sys/net/ipv4/tcp_comp_sack_nr")),
    t("net.tcp_comp_sack_rtt_percent", "Network", "TCP SACK compression (% of round trip)",
      "Upper bound of the SACK compression delay as a percentage of the round-trip time. The shorter of this and the delay above is used. Present only on recent kernels.",
      int(1, 1000), NO, Target::File("/proc/sys/net/ipv4/tcp_comp_sack_rtt_percent")),
    t("net.tcp_fin_timeout", "Network", "TCP FIN timeout (s)",
      "How long a closed connection waits for the other side's last packet before the kernel drops it (stock 60). Lower frees memory sooner on a machine that opens very many connections; no effect on speed.",
      int(5, 300), NO, Target::File("/proc/sys/net/ipv4/tcp_fin_timeout")),
    t("net.tcp_keepalive_time", "Network", "TCP keepalive: idle time (s)",
      "Idle time before the first keepalive probe (stock 7200 = 2 hours). Only for programs that turn keepalive on without their own times. Lower keeps long idle connections alive behind a router that forgets them; every probe wakes the network device.",
      int(10, 32_767), NO, Target::File("/proc/sys/net/ipv4/tcp_keepalive_time")),
    t("net.tcp_keepalive_intvl", "Network", "TCP keepalive: probe interval (s)",
      "Time between keepalive probes that got no answer (stock 75).",
      int(1, 32_767), NO, Target::File("/proc/sys/net/ipv4/tcp_keepalive_intvl")),
    t("net.tcp_keepalive_probes", "Network", "TCP keepalive: probes",
      "Unanswered keepalive probes before the connection is closed (stock 9).",
      int(1, 127), NO, Target::File("/proc/sys/net/ipv4/tcp_keepalive_probes")),
    t("net.skb_defer_max", "Network", "Deferred packet-buffer frees",
      "How many packet buffers a CPU may hand back to the CPU that allocated them before that one is interrupted to free them (stock 64 or 128). Larger batches mean fewer interrupts between CPUs. 0 turns the deferral off.",
      int(0, 1024), NO, Target::File("/proc/sys/net/core/skb_defer_max")),
    t("net.rfs_flow_entries", "Network", "Receive flow steering: total flows",
      "Size of the table that remembers on which CPU each connection's program runs, so packets are processed there (RFS). 0 = off (stock). Needs the per-queue row below too. Mostly useful for network cards with few receive queues, such as Wi-Fi, on a chip with several CCDs.",
      Kind::Choice, Options::Fixed(&["0", "1024", "2048", "4096", "8192", "16384", "32768", "65536"]), Target::File("/proc/sys/net/core/rps_sock_flow_entries")),
    t("net.rfs_flow_cnt", "Network", "Receive flow steering: flows per queue",
      "RFS table size of every receive queue of every physical network interface (stock 0 = off). Usually the total above divided by the number of receive queues. Without the total row this has no effect.",
      Kind::Choice, Options::Fixed(&["0", "256", "512", "1024", "2048", "4096", "8192", "16384", "32768"]), Target::NetQueueAttr("rps_flow_cnt")),
    t("net.rmem_max", "Network", "Socket receive buffer ceiling (bytes)",
      "The largest receive buffer a program may request for one socket with SO_RCVBUF (stock 4194304 here). Programs that ask for big UDP buffers (QUIC and game-streaming clients, capture tools) are silently capped by this; raising it lets them absorb bursts without dropping packets, at the cost of more kernel memory per such socket. Does not change what ordinary programs get by default.",
      int(4096, 1_073_741_824), NO, Target::File("/proc/sys/net/core/rmem_max")),
    t("net.wmem_max", "Network", "Socket send buffer ceiling (bytes)",
      "The largest send buffer a program may request for one socket with SO_SNDBUF (stock 4194304 here). Mostly relevant to programs that send bursts of UDP or stream large files; raising it lets them queue more before blocking, at the cost of kernel memory and longer queues. Does not change what ordinary programs get by default.",
      int(4608, 1_073_741_824), NO, Target::File("/proc/sys/net/core/wmem_max")),
    dbg(t("sched.mc_imbalance_pct", "Scheduler", "MC imbalance_pct (debugfs)",
      "Scheduling domain MC, covering one cache domain (on this CPU, the cores that share an L3). How much busier (in percent) one group must be than another before the load balancer moves tasks between them. Stock 117 = 17% busier. Lower = tasks spread earlier and more evenly (lower wake latency, more migrations and cache misses), higher = tasks stay where they are longer. Applies to every CPU's MC domain; the kernel rebuilds the domains on CPU hot-plug and cpuset changes, which resets the value. Present only when that level exists.",
      int(100, 200), NO, Target::SchedDomain("MC", "imbalance_pct"))),
    dbg(t("sched.mc_min_interval", "Scheduler", "MC min_interval (ms) (debugfs)",
      "Scheduling domain MC, covering one cache domain (on this CPU, the cores that share an L3). Shortest time (ms) between two periodic load-balance passes at this level; the stock value is the number of CPUs in the domain. Lower = a busy CPU sheds work sooner (better spread, more scheduler overhead), higher = fewer passes. Applies to every CPU's MC domain; the kernel rebuilds the domains on CPU hot-plug and cpuset changes, which resets the value. Present only when that level exists.",
      int(1, 1000), NO, Target::SchedDomain("MC", "min_interval"))),
    dbg(t("sched.mc_max_interval", "Scheduler", "MC max_interval (ms) (debugfs)",
      "Scheduling domain MC, covering one cache domain (on this CPU, the cores that share an L3). Longest time (ms) between two periodic load-balance passes at this level when the CPUs are idle; the stock value is twice the number of CPUs in the domain. Lower = idle CPUs pull work in sooner at the price of wake-ups, higher = quieter idle. Applies to every CPU's MC domain; the kernel rebuilds the domains on CPU hot-plug and cpuset changes, which resets the value. Present only when that level exists.",
      int(1, 2000), NO, Target::SchedDomain("MC", "max_interval"))),
    dbg(t("sched.mc_busy_factor", "Scheduler", "MC busy_factor (debugfs)",
      "Scheduling domain MC, covering one cache domain (on this CPU, the cores that share an L3). How many times longer the balance interval is stretched while the CPU is busy. Stock 16. Lower = busy CPUs are re-balanced more often, higher = a busy CPU is left alone for longer. Applies to every CPU's MC domain; the kernel rebuilds the domains on CPU hot-plug and cpuset changes, which resets the value. Present only when that level exists.",
      int(1, 255), NO, Target::SchedDomain("MC", "busy_factor"))),
    dbg(t("sched.pkg_imbalance_pct", "Scheduler", "PKG imbalance_pct (debugfs)",
      "Scheduling domain PKG, covering the whole package, i.e. balancing between cache domains (CCDs). How much busier (in percent) one group must be than another before the load balancer moves tasks between them. Stock 117 = 17% busier. Lower = tasks spread earlier and more evenly (lower wake latency, more migrations and cache misses), higher = tasks stay where they are longer. Applies to every CPU's PKG domain; the kernel rebuilds the domains on CPU hot-plug and cpuset changes, which resets the value. Present only when that level exists.",
      int(100, 200), NO, Target::SchedDomain("PKG", "imbalance_pct"))),
    dbg(t("sched.pkg_min_interval", "Scheduler", "PKG min_interval (ms) (debugfs)",
      "Scheduling domain PKG, covering the whole package, i.e. balancing between cache domains (CCDs). Shortest time (ms) between two periodic load-balance passes at this level; the stock value is the number of CPUs in the domain. Lower = a busy CPU sheds work sooner (better spread, more scheduler overhead), higher = fewer passes. Applies to every CPU's PKG domain; the kernel rebuilds the domains on CPU hot-plug and cpuset changes, which resets the value. Present only when that level exists.",
      int(1, 1000), NO, Target::SchedDomain("PKG", "min_interval"))),
    dbg(t("sched.pkg_max_interval", "Scheduler", "PKG max_interval (ms) (debugfs)",
      "Scheduling domain PKG, covering the whole package, i.e. balancing between cache domains (CCDs). Longest time (ms) between two periodic load-balance passes at this level when the CPUs are idle; the stock value is twice the number of CPUs in the domain. Lower = idle CPUs pull work in sooner at the price of wake-ups, higher = quieter idle. Applies to every CPU's PKG domain; the kernel rebuilds the domains on CPU hot-plug and cpuset changes, which resets the value. Present only when that level exists.",
      int(1, 2000), NO, Target::SchedDomain("PKG", "max_interval"))),
    dbg(t("sched.pkg_busy_factor", "Scheduler", "PKG busy_factor (debugfs)",
      "Scheduling domain PKG, covering the whole package, i.e. balancing between cache domains (CCDs). How many times longer the balance interval is stretched while the CPU is busy. Stock 16. Lower = busy CPUs are re-balanced more often, higher = a busy CPU is left alone for longer. Applies to every CPU's PKG domain; the kernel rebuilds the domains on CPU hot-plug and cpuset changes, which resets the value. Present only when that level exists.",
      int(1, 255), NO, Target::SchedDomain("PKG", "busy_factor"))),
    t("wq.affinity_scope", "Scheduler", "Unbound workqueue affinity scope",
      "Kernel 6.6+: how widely an unbound work item may travel from the CPU that queued it. cache (stock before 7.1) = within the same L3 - on a two-CCD Ryzen the work stays on the die that asked for it, no cross-CCD cache traffic; cache_shard (stock since 7.1) = groups of at most cache_shard_size cores inside one L3, which keeps large L3 domains from sharing one worker pool lock; on a CCD with 8 cores it equals cache; smt / cpu = even closer (better locality, less work-conservation); numa / system = anywhere (best for spreading heavy work, worst locality). Use together with 'Unbound workqueue CPUs', which is a hard CPU mask; this row is only the locality preference inside that mask.",
      Kind::Choice, Options::Special, Target::File("/sys/module/workqueue/parameters/default_affinity_scope")),
    t("wq.cpumask", "Scheduler", "Unbound workqueue CPUs",
      "Confines every unbound kernel workqueue (writeback, crypto, most filesystem background work) to the CPUs of one CCD, keeping that background work off whichever CCD the game runs on. Typical use: set this to 'frequency' (or whichever CCD is NOT hosting the game) while the Game launch tab's affinity points the game at 'cache'/the V-Cache CCD - filesystem/crypto work then physically cannot preempt or share L2/L3 with the game's threads. Pick 'all' to undo (kernel default spreads across every CPU). Only offered with 2+ CCDs; a single-CCD chip has nothing to confine work away from.",
      Kind::Choice, Options::Special, Target::WqCpumask),
    t("irq.affinity", "Scheduler", "IRQ affinity",
      "Chooses the CPUs that handle device interrupts (network, USB, sound, GPU and most others), so they fire on cores the game is not using. Same pairing idea as workqueue CPUs above: point this at the non-gaming CCD. Interrupts the kernel places itself are left out: above all the disk queues of NVMe drives, which always answer on the core that asked for the data. 'all' restores the kernel's default spread. A running irqbalance daemon would undo the setting within seconds: it is stopped while a CCD is set and started again on restore or 'all' (only if Centurion stopped it).",
      Kind::Choice, Options::Special, Target::Irq),
    t("irq.nvme", "Scheduler", "NVMe IRQ CPU affinity",
      "Which CPUs handle the interrupts of all NVMe drives, as far as they can be moved. The kernel places the interrupts of the disk queues itself: each one answers on the core that asked for the data, so disk work of one CCD does not disturb the other. What can be moved is usually one control interrupt per drive, and the effect is small.",
      Kind::Choice, Options::Special, Target::DeviceIrq("nvme")),
    t("irq.nvme1", "Scheduler", "NVMe 1 · IRQ CPU affinity",
      "Which CPUs handle this drive's interrupts, as far as they can be moved. The kernel places the interrupts of the drive's queues itself: each one answers on the core that asked for the data, so a drive used from one CCD does not disturb the other. What can be moved is usually one control interrupt per drive, and the effect is small. A drive keeps its number until another one is added or removed (order of the serial numbers).",
      Kind::Choice, Options::Special, Target::NvmeIrq(0)),
    t("irq.nvme2", "Scheduler", "NVMe 2 · IRQ CPU affinity",
      "Which CPUs handle this drive's interrupts, as far as they can be moved. The kernel places the interrupts of the drive's queues itself: each one answers on the core that asked for the data, so a drive used from one CCD does not disturb the other. What can be moved is usually one control interrupt per drive, and the effect is small. A drive keeps its number until another one is added or removed (order of the serial numbers).",
      Kind::Choice, Options::Special, Target::NvmeIrq(1)),
    t("irq.network", "Scheduler", "Network IRQ CPU affinity",
      "Which CPUs handle the interrupts of the network adapters (Wi-Fi and Ethernet on PCI Express). Useful for online games: point it at the CCD the game does not use.",
      Kind::Choice, Options::Special, Target::DeviceIrq("network")),
    t("irq.nvidia", "Scheduler", "NVIDIA GPU IRQ CPU affinity",
      "Only NVIDIA display-controller MSI interrupts, not all PCI devices in the GPU tree. May be kernel-managed; do not change for a GPU experiencing Xid errors.",
      Kind::Choice, Options::Special, Target::DeviceIrq("nvidia")),
    // Hand-set rows with estimated effects (effects.rs)
    t("kernel.hung_task_timeout_s", "Scheduler", "Stuck task report",
      "Seconds a task may wait without a sign before the kernel reports it.",
      int(0, 3600), NO, Target::File("/proc/sys/kernel/hung_task_timeout_secs")),
    t("kernel.hung_task_check_s", "Scheduler", "Stuck task check interval",
      "How often all tasks are looked at; 0 uses the report time above.",
      int(0, 3600), NO, Target::File("/proc/sys/kernel/hung_task_check_interval_secs")),
    t("kernel.soft_watchdog", "Scheduler", "Soft lockup watchdog",
      "Reports a CPU that ran kernel code for too long without a break. Has no effect while the watchdog as a whole (kernel.watchdog) is off.",
      Kind::Bool, NO, Target::File("/proc/sys/kernel/soft_watchdog")),
    t("kernel.task_delayacct", "Scheduler", "Per-task wait accounting",
      "Records how long each task waited for the disk, memory and CPU. Counts for tasks started after the change.",
      Kind::Bool, NO, Target::File("/proc/sys/kernel/task_delayacct")),
    t("kernel.bpf_stats", "Scheduler", "BPF run time counters",
      "Measures how long every BPF program runs.",
      Kind::Bool, NO, Target::File("/proc/sys/kernel/bpf_stats_enabled")),
    t("kernel.sched_rt_period_us", "Scheduler", "Real-time period",
      "Length of the period in which real-time tasks may use their share. Must not be shorter than the real-time run time; set that row first when you lower it.",
      int(1000, 10_000_000), NO, Target::File("/proc/sys/kernel/sched_rt_period_us")),
    t("kernel.rcu_first_fqs", "Scheduler", "RCU: first check",
      "Timer ticks before the kernel first asks idle CPUs to finish a memory clean-up round. One tick is 1 to 10 ms depending on the kernel; the stock value depends on it and on the number of CPUs. Matters little while expedited RCU is on.",
      int(0, 1000), NO, Target::File("/sys/module/rcutree/parameters/jiffies_till_first_fqs")),
    t("kernel.rcu_next_fqs", "Scheduler", "RCU: later checks",
      "Timer ticks between the later checks of the same round. One tick is 1 to 10 ms depending on the kernel; the stock value depends on it and on the number of CPUs. Matters little while expedited RCU is on.",
      int(1, 1000), NO, Target::File("/sys/module/rcutree/parameters/jiffies_till_next_fqs")),
    t("kernel.rcu_wake_from_gp", "Scheduler", "RCU: wake waiters directly",
      "The thread that ends a clean-up round wakes the waiting tasks itself. Stock is on since Linux 6.18; older kernels decide themselves. Matters little while expedited RCU is on.",
      Kind::Bool, NO, Target::File("/sys/module/rcutree/parameters/rcu_normal_wake_from_gp")),
    t("wq.cpu_intensive_us", "Scheduler", "Long kernel jobs step aside",
      "A kernel job that runs longer than this no longer holds up the other jobs of its CPU.",
      int(0, 1_000_000), NO, Target::File("/sys/module/workqueue/parameters/cpu_intensive_thresh_us")),
    t("wq.writeback_nice", "Scheduler", "Priority of disk writeback",
      "Nice value of the threads that write cached data to disk.",
      int(-20, 19), NO, Target::File("/sys/devices/virtual/workqueue/writeback/nice")),
    t("wq.writeback_strict", "Scheduler", "Keep writeback in its cache group",
      "Writeback threads may not leave the cores that share a cache with the writer. Only differs on processors with more than one last level cache.",
      Kind::Bool, NO, Target::File("/sys/devices/virtual/workqueue/writeback/affinity_strict")),
    dbg(t("sched.feat_rt_push_ipi", "Scheduler", "Real-time tasks: ask by interrupt",
      "A free CPU asks a busy one to push a waiting real-time task, instead of taking its lock. Only matters for real-time tasks, such as audio servers. Matters most on processors with many cores.",
      Kind::Bool, NO, Target::SchedFeature("RT_PUSH_IPI"))),
    dbg(t("sched.feat_rt_runtime_share", "Scheduler", "Real-time tasks: borrow time",
      "A CPU may borrow unused real-time share from the others. Only matters for real-time tasks, such as audio servers.",
      Kind::Bool, NO, Target::SchedFeature("RT_RUNTIME_SHARE"))),
    t("net.rps_cpus", "Network", "NIC RX steering (RPS)",
      "CPU mask for each physical NIC receive queue. Disabled by default on many multi-queue NICs; direct RPS to a separate CCD only if IRQ placement warrants it. RPS uses a hex CPU mask.",
      Kind::Choice, Options::Special, Target::NetQueueMask("rps_cpus")),
    t("net.xps_cpus", "Network", "NIC TX steering (XPS)",
      "CPU mask for each physical NIC transmit queue. CCD-local completion work can help with busy network workloads; requires kernel queue attribute.",
      Kind::Choice, Options::Special, Target::NetQueueMask("xps_cpus")),
    // ── Storage ───────────────────────────────────────────────────────────
    t("blk.scheduler", "Storage", "I/O scheduler",
      "I/O scheduler for every whole disk (nvme*, sd*, mmcblk*, vd*) that supports the option. none = no reordering/merging, lowest per-request latency - right for a fast NVMe SSD doing mostly single-queue-depth reads, which is what game loading usually looks like; all the gaming presets here set this. mq-deadline = bounds worst-case latency while still merging/reordering some, a reasonable default for a spinning disk or mixed workloads. kyber = tries to hit explicit latency targets, tunable but more complex. bfq = fairness-focused, best when several processes compete hard for the same disk (e.g. downloading while playing) at some cost to raw throughput.",
      Kind::Choice, BR, Target::PerBlock("scheduler")),
    t("blk.wbt_lat_usec", "Storage", "Writeback throttling (µs)",
      "Writeback throttling tries to keep read latency under this target (microseconds) by slowing background dirty-page writeback when it competes with reads. 0 disables throttling entirely: writeback runs full speed with no read-latency budget, so a big write burst (a shader cache compiling, a game update downloading) can measurably delay unrelated reads (textures streaming in) at the exact moment you would notice it as a stutter. If you see stutter specifically during downloads/installs while playing something else, try a target like 2000-5000 instead of 0.",
      int(0, 1_000_000), NO, Target::PerBlock("wbt_lat_usec")),
    t("blk.read_ahead_kb", "Storage", "Read-ahead (KiB)",
      "How many KiB the kernel speculatively reads ahead on sequential access patterns. Default 128. Larger (e.g. 512-1024) helps games that stream assets sequentially out of large packed files (common in open-world titles) - more of the next chunk is already in cache by the time it is needed. Smaller (e.g. 32-64) helps workloads dominated by random, non-sequential reads (databases, some emulator ROM sets) where readahead just wastes IO bandwidth. If unsure, leave at 128 - this is a workload-shape bet, not a universal win either direction.",
      int(0, 16_384), NO, Target::PerBlock("read_ahead_kb")),
    t("blk.rq_affinity", "Storage", "rq_affinity",
      "Where a finished block request is completed. 0 = on whatever CPU took the interrupt; 1 = on a CPU of the same group (cache domain) as the submitter - fewer cross-CCD cache transfers on a two-CCD Ryzen; 2 = always on the submitting CPU itself (strongest locality, costs an IPI when the interrupt landed elsewhere). Together with 'IRQ affinity' this decides which die handles NVMe completion work.",
      int(0, 2), NO, Target::PerBlock("rq_affinity")),
    t("blk.nomerges", "Storage", "nomerges",
      "Turns off the block layer's request-merge lookups: 0 = merge as usual, 1 = only the cheap one-hit merge attempt, 2 = no merging at all. On a fast NVMe SSD merging saves nothing worth the lookup, so 2 trims a little CPU per request; it does hurt sequential throughput on spinning disks and some SATA SSDs.",
      int(0, 2), NO, Target::PerBlock("nomerges")),
    t("blk.iostats", "Storage", "I/O statistics accounting",
      "Per-request accounting that feeds /proc/diskstats, iostat and the PSI I/O numbers. 0 removes it from the I/O fast path (a small saving per request on NVMe at high IOPS); the cost is that iostat, htop's disk columns and I/O statistics stop updating.",
      Kind::Bool, NO, Target::PerBlock("iostats")),
    t("blk.add_random", "Storage", "Disk entropy contribution",
      "Whether disk I/O timing is mixed into the kernel's entropy pool. 0 = off: one less per-request hook. Modern kernels do not depend on it for seeding, so 0 loses nothing on a machine with a hardware RNG (and this one has the CPU's).",
      Kind::Bool, NO, Target::PerBlock("add_random")),
    t("blk.nr_requests", "Storage", "Queue depth (nr_requests)",
      "How many requests may be allocated in the block layer per queue. Lower = shorter queues, less queuing delay behind a big write burst; higher = more requests in flight for sustained throughput. The kernel refuses values above what the device's tag set can hold, which is reported as a failure for this row only. Stock is a device-dependent value; change it only to chase latency under heavy parallel I/O.",
      int(4, 65_536), NO, Target::PerBlock("nr_requests")),
    t("blk.async_depth", "Storage", "Asynchronous queue depth",
      "How many of the queue's requests writes and other background I/O may use, so that reads always find room (recent kernels only). Lower protects read latency during heavy writing; higher gives writes more throughput. At most nr_requests. Refused with the scheduler 'none', which has no such limit; changing the scheduler resets it.",
      int(1, 65_536), NO, Target::PerBlock("async_depth")),
    t("blk.io_timeout_ms", "Storage", "Request timeout (ms)",
      "How long the kernel waits for a disk to answer a request before it aborts the request and resets the controller (stock 30000). Too low resets a healthy but busy drive, for example during a long discard. Higher only delays error handling.",
      int(5_000, 600_000), NO, Target::PerBlock("io_timeout")),
    t("blk.discard_max_bytes", "Storage", "Largest discard request (bytes)",
      "Upper size of one TRIM request. Some SSDs stall other I/O while they work on a very large discard: a limit such as 67108864 (64 MB) splits it up. 0 turns discard off, so fstrim and the discard mount option stop working. Must be a multiple of the drive's discard granularity and at most its hardware limit.",
      int(0, 1_099_511_627_776_000), NO, Target::PerBlock("discard_max_bytes")),
    t("blk.write_cache", "Storage", "Volatile write cache handling",
      "What the kernel assumes about the drive's write cache. back = the drive may lose its cache on power loss, so the kernel sends flushes (correct for almost every consumer SSD). through = the kernel stops sending flushes: fsync gets faster, but a power cut or a crash of the drive can destroy recent files or the whole file system. Use through only for a drive with power-loss protection.",
      Kind::Choice, Options::Special, Target::PerBlock("write_cache")),
    t("blk.max_sectors_kb", "Storage", "Max request size (KiB)",
      "Largest single request the block layer builds for every whole disk (the drive's own limit, max_hw_sectors_kb, is the ceiling: a larger value is refused for that disk only). Larger requests = fewer of them for sequential reads and writeback: least overhead, best streaming throughput. Smaller = a big write is cut into more pieces, so a small read waits behind less data per request: a shorter read tail while something writes, at a throughput cost. Pairs with read-ahead (a 128 KiB read-ahead never builds a bigger request anyway). centurion-calibrate measures it in the IO phase together with the other Storage rows.",
      int(4, 1_048_576), NO, Target::PerBlock("max_sectors_kb")),
    // Elevator tunables: queue/iosched/* exists only while that elevator is the active one, so each
    // row shows up only on disks running it. After blk.scheduler in the table: written after it.
    t("blk.kyber_read_lat_ns", "Storage", "kyber read latency target (ns)",
      "Read latency kyber aims for (default 2000000 = 2 ms): when reads complete slower than this, kyber shrinks the queue depth it gives writes and other requests. Lower = reads win more often against a write burst (smoother asset streaming while something downloads), at some write throughput. Only on disks using the kyber elevator.",
      int(10_000, 1_000_000_000), NO, Target::PerBlock("iosched/read_lat_nsec")),
    t("blk.kyber_write_lat_ns", "Storage", "kyber write latency target (ns)",
      "Write latency kyber aims for (default 10000000 = 10 ms). Lower = writes are throttled sooner to protect it; higher = writes get more of the queue. Only on disks using the kyber elevator.",
      int(10_000, 1_000_000_000), NO, Target::PerBlock("iosched/write_lat_nsec")),
    t("blk.dl_read_expire_ms", "Storage", "mq-deadline read deadline (ms)",
      "How long a read may wait before mq-deadline serves it ahead of everything else (default 500 ms). Lower = a read stuck behind sorted batches is served sooner (fewer long load hitches); too low turns sorting off in practice. Only on disks using mq-deadline.",
      int(1, 60_000), NO, Target::PerBlock("iosched/read_expire")),
    t("blk.dl_write_expire_ms", "Storage", "mq-deadline write deadline (ms)",
      "Same deadline for writes (default 5000 ms). Writes are expected to wait longer than reads; lowering it toward the read deadline gives writes a fairer share. Only on disks using mq-deadline.",
      int(1, 60_000), NO, Target::PerBlock("iosched/write_expire")),
    t("blk.dl_fifo_batch", "Storage", "mq-deadline batch size",
      "Requests mq-deadline dispatches in one sorted batch before it checks deadlines again (default 16). 1 = deadlines checked after every request (lowest latency, least merging); larger = more throughput on sequential work. Only on disks using mq-deadline.",
      int(1, 1024), NO, Target::PerBlock("iosched/fifo_batch")),
    t("blk.dl_writes_starved", "Storage", "mq-deadline writes_starved",
      "How many read batches may run before a pending write batch must be served (default 2). Higher = reads preferred longer (good for a game loading while something writes); too high starves writeback. Only on disks using mq-deadline.",
      int(1, 64), NO, Target::PerBlock("iosched/writes_starved")),
    t("blk.bfq_low_latency", "Storage", "bfq low_latency",
      "bfq's interactive/soft-real-time heuristics (default on): processes that do small bursts of I/O and then think (a game, a desktop app) get priority over steady streamers. Off = plain proportional sharing, a little more throughput. Only on disks using bfq.",
      Kind::Bool, NO, Target::PerBlock("iosched/low_latency")),
    t("blk.bfq_slice_idle_ms", "Storage", "bfq slice_idle (ms)",
      "How long bfq keeps a disk idle waiting for the next request of the process it is serving (default 8 ms) - right for a spinning disk, where seeking away costs more. 0 = never idle: noticeably more throughput on an SSD, weaker per-process fairness. Only on disks using bfq.",
      int(0, 1000), NO, Target::PerBlock("iosched/slice_idle")),
    t("blk.nvme1.scheduler", "Storage", "NVMe 1 · I/O scheduler",
      "Applies only to NVMe slot 1 (sorted by controller serial/namespace). Overrides the global block row for this device. Check the displayed device model before saving presets.",
      Kind::Choice, BR, Target::NvmeQueue("scheduler", 0)),
    t("blk.nvme1.read_ahead_kb", "Storage", "NVMe 1 · Read-ahead (KiB)",
      "Applies only to NVMe slot 1 (sorted by controller serial/namespace). Overrides the global block row for this device. Check the displayed device model before saving presets.",
      int(0, 16_384), NO, Target::NvmeQueue("read_ahead_kb", 0)),
    t("blk.nvme1.nr_requests", "Storage", "NVMe 1 · Queue depth",
      "Applies only to NVMe slot 1 (sorted by controller serial/namespace). Overrides the global block row for this device. Check the displayed device model before saving presets.",
      int(4, 65_536), NO, Target::NvmeQueue("nr_requests", 0)),
    t("blk.nvme1.rq_affinity", "Storage", "NVMe 1 · Completion affinity",
      "Applies only to NVMe slot 1 (sorted by controller serial/namespace). Overrides the global block row for this device. Check the displayed device model before saving presets.",
      int(0, 2), NO, Target::NvmeQueue("rq_affinity", 0)),
    t("blk.nvme1.max_sectors_kb", "Storage", "NVMe 1 · Max request size (KiB)",
      "Cap individual I/O requests on this NVMe queue. Smaller requests can reduce long transfers but increase CPU work. The drive limit and logical block alignment apply. Uncheck the global request size first.",
      int(4, 1_048_576), NO, Target::NvmeQueue("max_sectors_kb", 0)),
    t("blk.nvme1.iostats", "Storage", "NVMe 1 · I/O statistics",
      "Count block I/O on this NVMe drive. Disabling accounting can leave disk monitoring tools with incomplete data. Uncheck global I/O statistics first.",
      Kind::Bool, NO, Target::NvmeQueue("iostats", 0)),
    t("blk.nvme1.nomerges", "Storage", "NVMe 1 · Request merging",
      "0 allows full merging, 1 checks only the last merge candidate and 2 disables merging on this NVMe queue. Compare CPU cost and sequential throughput. Uncheck global nomerges first.",
      int(0, 2), NO, Target::NvmeQueue("nomerges", 0)),
    t("blk.nvme1.wbt_lat_usec", "Storage", "NVMe 1 · Writeback latency target (µs)",
      "Read latency target for writeback throttling on this NVMe queue. Lower targets can protect reads during heavy writes at the cost of write throughput. Zero disables throttling. Uncheck global writeback throttling first.",
      int(0, 1_000_000), NO, Target::NvmeQueue("wbt_lat_usec", 0)),
    t("blk.nvme2.scheduler", "Storage", "NVMe 2 · I/O scheduler",
      "Applies only to NVMe slot 2 (sorted by controller serial/namespace). Overrides the global block row for this device. Check the displayed device model before saving presets.",
      Kind::Choice, BR, Target::NvmeQueue("scheduler", 1)),
    t("blk.nvme2.read_ahead_kb", "Storage", "NVMe 2 · Read-ahead (KiB)",
      "Applies only to NVMe slot 2 (sorted by controller serial/namespace). Overrides the global block row for this device. Check the displayed device model before saving presets.",
      int(0, 16_384), NO, Target::NvmeQueue("read_ahead_kb", 1)),
    t("blk.nvme2.nr_requests", "Storage", "NVMe 2 · Queue depth",
      "Applies only to NVMe slot 2 (sorted by controller serial/namespace). Overrides the global block row for this device. Check the displayed device model before saving presets.",
      int(4, 65_536), NO, Target::NvmeQueue("nr_requests", 1)),
    t("blk.nvme2.rq_affinity", "Storage", "NVMe 2 · Completion affinity",
      "Applies only to NVMe slot 2 (sorted by controller serial/namespace). Overrides the global block row for this device. Check the displayed device model before saving presets.",
      int(0, 2), NO, Target::NvmeQueue("rq_affinity", 1)),
    t("blk.nvme2.max_sectors_kb", "Storage", "NVMe 2 · Max request size (KiB)",
      "Cap individual I/O requests on this NVMe queue. Smaller requests can reduce long transfers but increase CPU work. The drive limit and logical block alignment apply. Uncheck the global request size first.",
      int(4, 1_048_576), NO, Target::NvmeQueue("max_sectors_kb", 1)),
    t("blk.nvme2.iostats", "Storage", "NVMe 2 · I/O statistics",
      "Count block I/O on this NVMe drive. Disabling accounting can leave disk monitoring tools with incomplete data. Uncheck global I/O statistics first.",
      Kind::Bool, NO, Target::NvmeQueue("iostats", 1)),
    t("blk.nvme2.nomerges", "Storage", "NVMe 2 · Request merging",
      "0 allows full merging, 1 checks only the last merge candidate and 2 disables merging on this NVMe queue. Compare CPU cost and sequential throughput. Uncheck global nomerges first.",
      int(0, 2), NO, Target::NvmeQueue("nomerges", 1)),
    t("blk.nvme2.wbt_lat_usec", "Storage", "NVMe 2 · Writeback latency target (µs)",
      "Read latency target for writeback throttling on this NVMe queue. Lower targets can protect reads during heavy writes at the cost of write throughput. Zero disables throttling. Uncheck global writeback throttling first.",
      int(0, 1_000_000), NO, Target::NvmeQueue("wbt_lat_usec", 1)),
    t("btrfs.discard_iops_limit", "Storage", "btrfs async discard IOPS limit",
      "Ceiling on background TRIM requests per second issued by btrfs async discard (discard=async, the default on SSDs since 6.2), on every mounted btrfs file system. Lower = background TRIM stays out of the way of game I/O longer, freed space is trimmed later; 0 = no limit.",
      int(0, 1000), NO, Target::BtrfsDiscard("iops_limit")),
    t("btrfs.discard_kbps_limit", "Storage", "btrfs async discard bandwidth limit (KiB/s)",
      "Ceiling on background TRIM bandwidth for btrfs async discard (0 = no limit, the default). A limit keeps a large delete (uninstalling a game) from turning into a burst of TRIM that competes with reads.",
      int(0, 10_000_000), NO, Target::BtrfsDiscard("kbps_limit")),
    t("btrfs.discard_max_size", "Storage", "btrfs async discard max size (bytes)",
      "Largest single TRIM request btrfs async discard sends (default 64 MiB). Smaller = each TRIM occupies the drive for less time (shorter latency spikes for reads behind it), more requests in total.",
      int(4096, 1_073_741_824), NO, Target::BtrfsDiscard("max_discard_size")),
    // Hand-set rows with estimated effects (effects.rs)
    t("disk.bdi_strict_limit", "Storage", "Dirty limit per disk at once",
      "Holds each disk to its own share of unwritten data, so a slow USB stick cannot fill memory.",
      Kind::Bool, NO, Target::Glob(&["/sys/class/bdi/*/strict_limit"])),
    t("disk.bdi_max_ratio", "Storage", "Most dirty data per disk",
      "Percent of the allowance for unwritten data one disk may use. Only binding when unwritten data nears the limit or the strict limit is on.",
      int(1, 100), NO, Target::Glob(&["/sys/class/bdi/*/max_ratio"])),
    t("disk.dl_front_merges", "Storage", "mq-deadline: join in front",
      "Checks whether a new request fits in front of a waiting one. Only while the disk uses mq-deadline.",
      Kind::Bool, NO, Target::PerBlock("iosched/front_merges")),
    t("disk.dl_prio_aging_ms", "Storage", "mq-deadline: patience of low priority",
      "Milliseconds a low priority request waits before it goes ahead of high ones. Only while the disk uses mq-deadline.",
      int(0, 600_000), NO, Target::PerBlock("iosched/prio_aging_expire")),
    t("disk.bfq_back_seek_max", "Storage", "BFQ: largest step back",
      "KB the head may go back when BFQ picks the next request. Only while the disk uses BFQ. Only matters for hard disks with moving heads.",
      int(0, 1_048_576), NO, Target::PerBlock("iosched/back_seek_max")),
    t("disk.bfq_back_seek_penalty", "Storage", "BFQ: price of a step back",
      "How many times dearer a step back counts than a step forward. Only while the disk uses BFQ. Only matters for hard disks with moving heads.",
      int(1, 100), NO, Target::PerBlock("iosched/back_seek_penalty")),
    t("disk.bfq_fifo_sync_ms", "Storage", "BFQ: longest wait for reads",
      "Milliseconds until a waiting read goes first. Only while the disk uses BFQ.",
      int(1, 60_000), NO, Target::PerBlock("iosched/fifo_expire_sync")),
    t("disk.bfq_fifo_async_ms", "Storage", "BFQ: longest wait for writes",
      "Milliseconds until a waiting background write goes first. Only while the disk uses BFQ.",
      int(1, 60_000), NO, Target::PerBlock("iosched/fifo_expire_async")),
    t("disk.bfq_timeout_sync_ms", "Storage", "BFQ: longest turn",
      "Milliseconds one program may keep the disk to itself. Only while the disk uses BFQ.",
      int(1, 10_000), NO, Target::PerBlock("iosched/timeout_sync")),
    t("disk.bfq_max_budget", "Storage", "BFQ: data per turn",
      "Sectors one program may read or write per turn; 0 lets BFQ measure the disk. Only while the disk uses BFQ.",
      int(0, 1_048_576), NO, Target::PerBlock("iosched/max_budget")),
    t("disk.bfq_strict", "Storage", "BFQ: strict shares",
      "Always waits for the next request of the same program and sends one at a time. Only while the disk uses BFQ.",
      Kind::Bool, NO, Target::PerBlock("iosched/strict_guarantees")),
    t("disk.iostats_passthrough", "Storage", "Count direct commands too",
      "Includes commands that programs send straight to the drive in the statistics. Needs a recent kernel.",
      Kind::Bool, NO, Target::PerBlock("iostats_passthrough")),
    t("disk.sata_queue_depth", "Storage", "SATA and SCSI queue depth",
      "Commands the drive may work on at the same time. SATA, SAS and USB (UAS) disks only. SATA drives take at most 32.",
      int(1, 256), NO, Target::Glob(&["/sys/block/sd*/device/queue_depth"])),
    t("disk.sata_ramp_up_ms", "Storage", "Queue recovery time",
      "Milliseconds before the queue grows again after the drive said it was full. SATA, SAS and USB (UAS) disks only.",
      int(0, 600_000), NO, Target::Glob(&["/sys/block/sd*/device/queue_ramp_up_period"])),
    t("disk.scsi_eh_timeout_s", "Storage", "Wait for each repair step",
      "Seconds each recovery command may take when a drive stops answering. SATA, SAS and USB (UAS) disks only.",
      int(1, 120), NO, Target::Glob(&["/sys/block/sd*/device/eh_timeout"])),
    t("disk.sata_ncq_prio", "Storage", "SATA priority commands",
      "Tells the drive which requests come from high priority programs. Only for SATA drives with NCQ priority; others refuse it.",
      Kind::Bool, NO, Target::Glob(&["/sys/block/sd*/device/ncq_prio_enable"])),
    t("disk.sata_devslp_ms", "Storage", "SATA deep sleep after",
      "Milliseconds a drive must be idle before it may enter device sleep. Only for SATA drives with device sleep. Read when the link sleep policy is set, so set the SATA link power row after it.",
      int(10, 10_000), NO, Target::File("/sys/module/libahci/parameters/devslp_idle_timeout")),
    t("nvme.poll_queues", "Storage", "NVMe polling queues",
      "Queues without interrupts for programs that ask for polling. Read when the controller starts; it counts after the next restart of the drive. Only programs that poll, such as fio with hipri, gain.",
      int(0, 256), NO, Target::File("/sys/module/nvme/parameters/poll_queues")),
    t("nvme.write_queues", "Storage", "NVMe queues for writes only",
      "Separates writes from reads, so a big copy does not hold reads up. Read when the controller starts; it counts after the next restart of the drive.",
      int(0, 256), NO, Target::File("/sys/module/nvme/parameters/write_queues")),
    t("nvme.sgl_threshold", "Storage", "NVMe scatter list from",
      "Request pieces of this average size and up are described by one entry instead of one per page. Whether this is quicker depends on the drive.",
      int(0, 1_048_576), NO, Target::File("/sys/module/nvme/parameters/sgl_threshold")),
    t("nvme.iopolicy", "Storage", "NVMe path choice",
      "How requests spread over several paths to the same drive. Only for drives reached over several paths.",
      Kind::Choice, Options::Fixed(&["numa", "round-robin", "queue-depth"]), Target::Glob(&["/sys/class/nvme-subsystem/*/iopolicy"])),
    t("raid.stripe_cache", "Storage", "RAID 5/6 stripe cache",
      "Stripes kept in memory while writes are gathered; memory is this × 4 KB × disks. Only for Linux software RAID 4, 5 and 6.",
      int(17, 32_768), NO, Target::Glob(&["/sys/block/md*/md/stripe_cache_size"])),
    t("raid.group_threads", "Storage", "RAID 5/6 worker threads",
      "Threads per CPU group that calculate parity. Only for Linux software RAID 4, 5 and 6.",
      int(0, 256), NO, Target::Glob(&["/sys/block/md*/md/group_thread_cnt"])),
    t("raid.preread_bypass", "Storage", "RAID 5/6: full stripes first",
      "How often a full stripe may overtake one that needs reading first. Only for Linux software RAID 4, 5 and 6.",
      int(0, 32_768), NO, Target::Glob(&["/sys/block/md*/md/preread_bypass_threshold"])),
    t("raid.skip_copy", "Storage", "RAID 5/6: write without copying",
      "Writes full pages straight from the program's cache. Only for Linux software RAID 4, 5 and 6.",
      Kind::Bool, NO, Target::Glob(&["/sys/block/md*/md/skip_copy"])),
    t("raid.sync_min_kbps", "Storage", "RAID rebuild: least speed",
      "KB/s per disk a rebuild keeps even while programs use the array. Only for Linux software RAID.",
      int(0, 10_000_000), NO, Target::File("/proc/sys/dev/raid/speed_limit_min")),
    t("raid.sync_max_kbps", "Storage", "RAID rebuild: most speed",
      "KB/s per disk a rebuild may reach while the array is idle. Only for Linux software RAID.",
      int(1000, 100_000_000), NO, Target::File("/proc/sys/dev/raid/speed_limit_max")),
    t("crypt.max_read", "Storage", "Encryption: largest read",
      "Bytes above which an encrypted read is split over the CPUs; 0 means 128 KB. Only for disks encrypted with dm-crypt (LUKS).",
      int(0, 1_048_576), NO, Target::File("/sys/module/dm_crypt/parameters/max_read_size")),
    t("crypt.max_write", "Storage", "Encryption: largest write",
      "Bytes above which an encrypted write is split over the CPUs; 0 means 128 KB. Only for disks encrypted with dm-crypt (LUKS).",
      int(0, 1_048_576), NO, Target::File("/sys/module/dm_crypt/parameters/max_write_size")),
    t("fs.ext4_inode_readahead", "Storage", "ext4: file records read ahead",
      "Blocks of file records read together with the one asked for. ext4 volumes only.",
      Kind::Choice, Options::Fixed(&["0", "8", "16", "32", "64", "128", "256"]), Target::Glob(&["/sys/fs/ext4/*/inode_readahead_blks"])),
    t("fs.ext4_stream_req", "Storage", "ext4: small file limit",
      "Files below this many blocks are packed close together. ext4 volumes only.",
      int(0, 65_536), NO, Target::Glob(&["/sys/fs/ext4/*/mb_stream_req"])),
    t("fs.ext4_group_prealloc", "Storage", "ext4: space set aside for small files",
      "Blocks reserved per CPU for small files. ext4 volumes only.",
      int(1, 32_768), NO, Target::Glob(&["/sys/fs/ext4/*/mb_group_prealloc"])),
    t("fs.ext4_max_to_scan", "Storage", "ext4: longest search for space",
      "Free areas looked at before ext4 takes the best one. ext4 volumes only.",
      int(1, 10_000), NO, Target::Glob(&["/sys/fs/ext4/*/mb_max_to_scan"])),
    t("fs.ext4_min_to_scan", "Storage", "ext4: shortest search for space",
      "Free areas ext4 looks at even after it found a fitting one. ext4 volumes only.",
      int(1, 10_000), NO, Target::Glob(&["/sys/fs/ext4/*/mb_min_to_scan"])),
    t("fs.ext4_linear_groups", "Storage", "ext4: groups searched in order",
      "Block groups tried one after another before ext4 jumps to the best one. ext4 volumes only. Only matters for hard disks with moving heads.",
      int(0, 4096), NO, Target::Glob(&["/sys/fs/ext4/*/mb_max_linear_groups"])),
    t("fs.ext4_prefetch", "Storage", "ext4: free space maps read ahead",
      "Block groups whose maps are read in advance while searching for space. ext4 volumes only.",
      int(0, 4096), NO, Target::Glob(&["/sys/fs/ext4/*/mb_prefetch"])),
    t("fs.ext4_zeroout_kb", "Storage", "ext4: fill gaps with zeros",
      "Gaps up to this size are written as zeros instead of splitting the file's map. ext4 volumes only.",
      int(0, 4096), NO, Target::Glob(&["/sys/fs/ext4/*/extent_max_zeroout_kb"])),
    t("fs.ext4_sb_update_s", "Storage", "ext4: statistics write interval",
      "Seconds between writes of the volume statistics. ext4 volumes only. Needs a recent kernel.",
      int(0, 86_400), NO, Target::Glob(&["/sys/fs/ext4/*/sb_update_sec"])),
    t("fs.xfs_syncd_cs", "Storage", "XFS: metadata write interval",
      "Hundredths of a second between background writes of file records. XFS volumes only.",
      int(100, 720_000), NO, Target::File("/proc/sys/fs/xfs/xfssyncd_centisecs")),
    t("fs.xfs_prealloc_s", "Storage", "XFS: keep spare space",
      "Seconds space set aside behind growing files is kept. XFS volumes only.",
      int(1, 86_400), NO, Target::File("/proc/sys/fs/xfs/speculative_prealloc_lifetime")),
    t("fs.btrfs_reclaim_pct", "Storage", "btrfs: tidy half-empty areas",
      "Percent of use below which a data area is moved together in the background. btrfs volumes only. The kernel refuses a value while \"tidy only when needed\" is on.",
      int(0, 100), NO, Target::Glob(&["/sys/fs/btrfs/*/allocation/data/bg_reclaim_threshold"])),
    t("fs.btrfs_dynamic_reclaim", "Storage", "btrfs: tidy only when needed",
      "btrfs picks the limit itself and tidies only when free space runs short. btrfs volumes only. Needs Linux 6.11 or newer.",
      Kind::Bool, NO, Target::Glob(&["/sys/fs/btrfs/*/allocation/data/dynamic_reclaim"])),
    t("fs.btrfs_periodic_reclaim", "Storage", "btrfs: tidy on a schedule",
      "Tidies during regular background work instead of when files are deleted. btrfs volumes only. Needs Linux 6.11 or newer.",
      Kind::Bool, NO, Target::Glob(&["/sys/fs/btrfs/*/allocation/data/periodic_reclaim"])),
    t("fs.btrfs_read_policy", "Storage", "btrfs: which copy is read",
      "How reads spread over the disks of a mirrored volume. btrfs volumes only. More than \"pid\" is offered only by kernels with experimental btrfs features.",
      Kind::Choice, BR, Target::Glob(&["/sys/fs/btrfs/*/read_policy"])),
    t("fs.btrfs_scrub_max", "Storage", "btrfs: check speed limit",
      "Bytes per second a scrub may read from each disk. btrfs volumes only. Only matters while a scrub runs.",
      int(0, 10_737_418_240), NO, Target::Glob(&["/sys/fs/btrfs/*/devinfo/*/scrub_speed_max"])),
    t("fs.f2fs_ram_thresh", "Storage", "F2FS: memory for records",
      "Share of memory F2FS may use for file and block records. F2FS volumes only.",
      int(1, 100), NO, Target::F2fsAll("ram_thresh")),
    t("fs.f2fs_dirty_nats", "Storage", "F2FS: unsaved block records",
      "Percent of changed block records that starts a write. F2FS volumes only.",
      int(1, 100), NO, Target::F2fsAll("dirty_nats_ratio")),
    t("fs.f2fs_min_fsync", "Storage", "F2FS: small saves in place",
      "A save with at most this many blocks overwrites them where they are. F2FS volumes only. Only while the volume writes in place on fsync, which is the stock mode.",
      int(0, 512), NO, Target::F2fsAll("min_fsync_blocks")),
    t("fs.f2fs_victim_search", "Storage", "F2FS: search before cleaning",
      "Areas compared before one is chosen to be cleaned. F2FS volumes only.",
      int(1, 65_536), NO, Target::F2fsAll("max_victim_search")),
    t("fs.f2fs_idle_s", "Storage", "F2FS: idle after",
      "Quiet seconds before F2FS starts housekeeping. F2FS volumes only.",
      int(1, 3600), NO, Target::F2fsAll("idle_interval")),
    t("fs.f2fs_no_gc_sleep_ms", "Storage", "F2FS: rest when clean",
      "Milliseconds the cleaner sleeps when there is nothing to clean. F2FS volumes only.",
      int(1000, 3_600_000), NO, Target::F2fsAll("gc_no_gc_sleep_time")),
    t("fs.f2fs_discard_batch", "Storage", "F2FS: discards per round",
      "Discard commands sent in one round. F2FS volumes only. Only when the volume is mounted with discard.",
      int(1, 1024), NO, Target::F2fsAll("max_discard_request")),
    t("fs.f2fs_discard_gran", "Storage", "F2FS: smallest discard",
      "Free areas below this many 4 KB blocks are not reported to the drive. F2FS volumes only. Only when the volume is mounted with discard.",
      int(1, 512), NO, Target::F2fsAll("discard_granularity")),
    t("fs.f2fs_discard_io_aware", "Storage", "F2FS: discard only when quiet",
      "Holds discards back while programs read or write. F2FS volumes only. Only when the volume is mounted with discard.",
      Kind::Bool, NO, Target::F2fsAll("discard_io_aware")),
    t("fs.f2fs_discard_min_ms", "Storage", "F2FS: shortest discard pause",
      "Milliseconds between rounds while discards wait. F2FS volumes only. Only when the volume is mounted with discard.",
      int(1, 60_000), NO, Target::F2fsAll("min_discard_issue_time")),
    t("fs.f2fs_discard_mid_ms", "Storage", "F2FS: pause while busy",
      "Milliseconds until the next try when the disk was busy. F2FS volumes only. Only when the volume is mounted with discard.",
      int(1, 600_000), NO, Target::F2fsAll("mid_discard_issue_time")),
    t("fs.f2fs_discard_max_ms", "Storage", "F2FS: longest discard pause",
      "Milliseconds between looks when nothing waits. F2FS volumes only. Only when the volume is mounted with discard.",
      int(1000, 3_600_000), NO, Target::F2fsAll("max_discard_issue_time")),
    t("fs.f2fs_discard_urgent", "Storage", "F2FS: hurry when full",
      "Percent of use above which discards go out without waiting. F2FS volumes only. Only when the volume is mounted with discard.",
      int(1, 100), NO, Target::F2fsAll("discard_urgent_util")),
    t("fs.f2fs_umount_discard_s", "Storage", "F2FS: discards at shutdown",
      "Seconds shutdown may wait for remaining discards. F2FS volumes only. Only when the volume is mounted with discard.",
      int(0, 60), NO, Target::F2fsAll("umount_discard_timeout")),
    t("fs.f2fs_seq_ra", "Storage", "F2FS: read-ahead for streams",
      "Read-ahead is multiplied by this for files a program reads from start to end. F2FS volumes only. Only for programs that announce sequential reading.",
      int(2, 256), NO, Target::F2fsAll("seq_file_ra_mul")),
    t("fs.f2fs_wb_dirty", "Storage", "F2FS: metadata write limit",
      "Changed metadata pages that start a background write. F2FS volumes only. Needs Linux 7.4 or newer.",
      int(0, 1_048_576), NO, Target::F2fsAll("cache_wb_dirty_threshold")),
    t("fuse.max_bgreq", "Storage", "FUSE: background requests",
      "Requests a FUSE file system such as sshfs or ntfs-3g may have under way. Only for file systems that run as a program (FUSE). Counts for shares and file systems mounted after the change.",
      int(12, 65_535), NO, Target::File("/sys/module/fuse/parameters/max_user_bgreq")),
    t("fuse.congestion", "Storage", "FUSE: slow down from",
      "Background requests at which the kernel holds back new writes. Only for file systems that run as a program (FUSE). Counts for shares and file systems mounted after the change.",
      int(9, 65_535), NO, Target::File("/sys/module/fuse/parameters/max_user_congthresh")),
    t("fuse.uring", "Storage", "FUSE: io_uring link",
      "Lets FUSE programs that support it talk to the kernel over io_uring. Only for file systems that run as a program (FUSE). Counts for shares and file systems mounted after the change. Needs Linux 6.14 or newer.",
      Kind::Bool, NO, Target::File("/sys/module/fuse/parameters/enable_uring")),
    t("smb.dir_cache_s", "Storage", "SMB: folder list cache",
      "Seconds a folder of a network share is kept in memory. Only for Windows or Samba shares.",
      int(0, 65_000), NO, Target::File("/sys/module/cifs/parameters/dir_cache_timeout")),
    t("smb.oplocks", "Storage", "SMB: cache open files",
      "Lets this computer keep files of a share in memory while nobody else changes them. Only for Windows or Samba shares. Counts for shares and file systems mounted after the change.",
      Kind::Bool, NO, Target::File("/sys/module/cifs/parameters/enable_oplocks")),
    t("nfs.congestion_kb", "Storage", "NFS: data on the way",
      "KB of writes that may be under way before NFS holds programs back. Only for NFS shares.",
      int(1024, 1_048_576), NO, Target::File("/proc/sys/fs/nfs/nfs_congestion_kb")),
    t("nfs.max_slots", "Storage", "NFS 4: requests at once",
      "Requests one NFS 4.1 connection may have under way. Only for NFS shares. Counts for shares and file systems mounted after the change.",
      int(1, 1024), NO, Target::File("/sys/module/nfs/parameters/max_session_slots")),
    t("nfs.delegations", "Storage", "NFS 4: files kept locally",
      "Files the server may leave in this computer's care. Only for NFS shares.",
      int(16, 1_000_000), NO, Target::File("/sys/module/nfsv4/parameters/delegation_watermark")),
    t("sunrpc.tcp_max_slots", "Storage", "NFS 3: requests at once",
      "Requests one NFS connection may have under way at most. Only for NFS shares. Counts for shares and file systems mounted after the change.",
      int(2, 65_536), NO, Target::File("/proc/sys/sunrpc/tcp_max_slot_table_entries")),
    // ── Network ───────────────────────────────────────────────────────────
    t("net.tcp_congestion", "Network", "TCP congestion control",
      "Algorithm that decides how fast TCP sends. cubic (default) backs off on packet loss, so a lossy Wi-Fi link or a busy uplink makes it swing between too fast and too slow - visible as latency spikes in online games and uneven downloads. bbr models the path's bandwidth and round-trip time instead and keeps queues short: steadier latency and better throughput on Wi-Fi and long routes. bbr is loaded on demand (tcp_bbr module). Only affects new connections.",
      Kind::Choice, Options::Special, Target::File("/proc/sys/net/ipv4/tcp_congestion_control")),
    t("net.default_qdisc", "Network", "Default queueing discipline",
      "Packet scheduler attached to network interfaces when they come up. fq = fair queueing with pacing, the pairing BBR was designed for; fq_codel = common distro default, good against bufferbloat; cake = most thorough bufferbloat control, a little more CPU. Applies to interfaces (re)initialised afterwards - reconnect Wi-Fi or the link to pick it up.",
      Kind::Choice, Options::Special, Target::File("/proc/sys/net/core/default_qdisc")),
    t("net.wifi_power_save", "Network", "Wi-Fi power save",
      "802.11 power save lets the Wi-Fi radio doze between beacons. On (the usual default) saves real power on battery but adds tens of milliseconds of latency and jitter whenever the radio has to wake - the classic cause of ping spikes in online games. Off = radio always awake: steady latency, more drain. Set per interface through iw; NetworkManager may turn it back on when it reconnects (set wifi.powersave there to make it stick).",
      Kind::Bool, NO, Target::WifiPowerSave),
    t("net.tcp_slow_start_after_idle", "Network", "TCP slow start after idle",
      "1 (stock) = a TCP connection that has been idle for about one RTO restarts from a small congestion window. 0 = it keeps the window it had, so a long-lived connection that goes quiet and bursts again (a game server link, SSH, a download resuming after a pause) gets its full speed back at once. Cheap and safe for a desktop; affects new sends on existing connections immediately.",
      Kind::Bool, NO, Target::File("/proc/sys/net/ipv4/tcp_slow_start_after_idle")),
    t("net.tcp_mtu_probing", "Network", "TCP MTU probing",
      "0 = off, 1 = packetization-layer path-MTU discovery switches on when an ICMP 'black hole' is detected (a router that drops the 'too big' messages, common on VPNs and some mobile networks: connections hang after the handshake), 2 = always probe. 1 costs nothing until it is needed and rescues the connections that would otherwise stall.",
      int(0, 2), NO, Target::File("/proc/sys/net/ipv4/tcp_mtu_probing")),
    t("net.netdev_max_backlog", "Network", "Receive backlog (packets)",
      "Per-CPU queue of received packets waiting for the network stack when the NIC delivers faster than the CPU processes them (stock 1000; CachyOS ships 4096). A larger queue absorbs bursts on a fast link (2.5 GbE, Wi-Fi 7) instead of dropping packets, at the price of a little more buffering delay while it is full. Only matters under bursty receive load.",
      int(100, 1_000_000), NO, Target::File("/proc/sys/net/core/netdev_max_backlog")),
    t("net.tcp_notsent_lowat", "Network", "TCP not-sent low watermark (bytes)",
      "How much not-yet-sent data a TCP socket may queue before the application is told to wait (stock: unlimited, 4294967295). 131072 (with BBR + fq) or 16384 keeps the queue in the socket short, so a new small message (a game input packet on a connection that also streams) is not stuck behind megabytes of buffered data. Sender side only; bulk uploads are unaffected in practice.",
      int(1, 4_294_967_295), NO, Target::File("/proc/sys/net/ipv4/tcp_notsent_lowat")),
    t("net.tcp_fastopen", "Network", "TCP Fast Open",
      "Bitmask: 1 = client (stock), 2 = server, 3 = both. Fast Open sends data in the first handshake packet to a server it has talked to before, saving one round trip on reconnects. 0 = off (some middleboxes drop such packets).",
      int(0, 3), NO, Target::File("/proc/sys/net/ipv4/tcp_fastopen")),
    t("net.gro_flush_timeout", "Network", "GRO flush timeout (ns)",
      "Per network interface: how long received packets may be held to be merged (GRO) before the stack sees them (default 0 = flush at the end of every poll). With interrupt deferral below, a timeout of ~20000-200000 ns batches packets: fewer interrupts and wake-ups (power, less CPU on a busy 2.5 GbE link), each packet a little later.",
      int(0, 10_000_000), NO, Target::NetIf("gro_flush_timeout")),
    t("net.napi_defer_hard_irqs", "Network", "NAPI deferred interrupts",
      "Per network interface: how many empty polls NAPI keeps polling on the GRO timer above before it re-enables the device interrupt (default 0). Only acts together with a non-zero GRO flush timeout. More = fewer interrupts under steady traffic, at a little latency.",
      int(0, 1000), NO, Target::NetIf("napi_defer_hard_irqs")),
    t("net.busy_poll", "Network", "Socket busy poll (µs)",
      "poll()/select()/epoll on a socket spins on the device queue this long instead of sleeping (default 0 = off). Lowest receive latency (a few µs), but the CPU stays busy and out of idle states while it waits: high power cost, and over the internet the gain is tiny next to the round trip.",
      int(0, 10_000), NO, Target::File("/proc/sys/net/core/busy_poll")),
    t("net.busy_read", "Network", "Socket busy read (µs)",
      "Same busy polling for blocking reads on a socket (default 0 = off). Same trade: µs-level latency for a CPU that never idles while a game waits for packets.",
      int(0, 10_000), NO, Target::File("/proc/sys/net/core/busy_read")),
    t("net.napi_threaded", "Network", "Threaded NAPI",
      "Per network interface: receive processing (NAPI) runs in its own napi/<if>-<n> kernel threads instead of as softirq on whatever CPU took the interrupt (default 0). Threads are scheduled like any other task: the game CPU partition (soft park) moves them off the game's CCD by itself, so network work stops stealing time from game threads there. Interfaces whose driver cannot do it refuse the write.",
      Kind::Bool, NO, Target::NetIf("threaded")),
    // Hand-set rows with estimated effects (effects.rs)
    t("net.rmem_default", "Network", "Default receive buffer",
      "Receive buffer a UDP or raw socket gets when the program sets none. Counts for sockets opened after the change.",
      int(4096, 16_777_216), NO, Target::File("/proc/sys/net/core/rmem_default")),
    t("net.wmem_default", "Network", "Default send buffer",
      "Send buffer a UDP or raw socket gets when the program sets none. Counts for sockets opened after the change.",
      int(4608, 16_777_216), NO, Target::File("/proc/sys/net/core/wmem_default")),
    t("net.optmem_max", "Network", "Socket option memory",
      "Memory per socket for options and zero-copy bookkeeping. Only programs that send without copying use much of it.",
      int(20_480, 4_194_304), NO, Target::File("/proc/sys/net/core/optmem_max")),
    t("net.high_order_alloc_disable", "Network", "Small network pages only",
      "Builds packets from single pages instead of 32 KB blocks.",
      Kind::Bool, NO, Target::File("/proc/sys/net/core/high_order_alloc_disable")),
    t("net.mem_pcpu_rsv", "Network", "Per-CPU network memory reserve",
      "Pages each CPU may charge for sockets before touching the shared counter. Matters most on processors with many cores.",
      int(256, 16_384), NO, Target::File("/proc/sys/net/core/mem_pcpu_rsv")),
    t("net.netdev_tstamp_prequeue", "Network", "Stamp packets on arrival",
      "Takes the receive time before the packet is spread to another CPU. Only matters while RPS spreads packets over CPUs.",
      Kind::Bool, NO, Target::File("/proc/sys/net/core/netdev_tstamp_prequeue")),
    t("net.txrehash", "Network", "New path after a timeout",
      "TCP picks a new flow hash when a connection stalls, which can route around a bad path. Only helps where the network has several paths.",
      Kind::Bool, NO, Target::File("/proc/sys/net/core/txrehash")),
    t("net.txq_reselection_ms", "Network", "Send queue change interval",
      "How often a busy connection may move to the send queue of the CPU it runs on now. Only matters with a network card that has several send queues.",
      int(0, 60_000), NO, Target::File("/proc/sys/net/core/txq_reselection_ms")),
    t("net.qdisc_max_burst", "Network", "Packets waiting for the queue",
      "Packets that may wait in front of the queue discipline before they are dropped. Only matters when many CPUs send through one card at once.",
      int(64, 65_536), NO, Target::File("/proc/sys/net/core/qdisc_max_burst")),
    t("net.udp_rmem_min", "Network", "Guaranteed UDP receive buffer",
      "Receive memory every UDP socket keeps even when memory is short. Only matters while network memory is short.",
      int(4096, 1_048_576), NO, Target::File("/proc/sys/net/ipv4/udp_rmem_min")),
    t("net.unix_max_dgram_qlen", "Network", "Local message queue",
      "Messages a local datagram socket holds before the sender waits. Counts for sockets opened after the change.",
      int(1, 4096), NO, Target::File("/proc/sys/net/unix/max_dgram_qlen")),
    t("net.bql_limit_max", "Network", "Bytes queued in the network card",
      "Upper limit for the data the kernel hands to the card at once. Wired cards only; most Wi-Fi drivers do not use it. Lower it only on a slow link: on a fast one it costs speed.",
      int(3000, 1_879_048_192), NO, Target::NetQueueAttr("byte_queue_limits/limit_max")),
    t("net.bridge_nf_iptables", "Network", "Firewall on bridged traffic",
      "Sends packets that only cross a bridge through iptables too. Shown only while the br_netfilter module is loaded, usually by Docker or Kubernetes.",
      Kind::Bool, NO, Target::File("/proc/sys/net/bridge/bridge-nf-call-iptables")),
    t("net.somaxconn", "Network", "Accept queue limit",
      "Finished connections that may wait until a server program accepts them. Only for a computer that others connect to. Counts for sockets opened after the change.",
      int(128, 65_535), NO, Target::File("/proc/sys/net/core/somaxconn")),
    t("net.tcp_max_syn_backlog", "Network", "Half-open connection queue",
      "Connections a server keeps while the handshake is not finished. Only for a computer that others connect to. Counts for sockets opened after the change. The kernel picks the stock value from the amount of memory.",
      int(128, 65_536), NO, Target::File("/proc/sys/net/ipv4/tcp_max_syn_backlog")),
    t("net.tcp_synack_retries", "Network", "Answers to a new connection",
      "How often a server repeats its answer to a client that went silent. Only for a computer that others connect to.",
      int(0, 10), NO, Target::File("/proc/sys/net/ipv4/tcp_synack_retries")),
    t("net.tcp_timestamps", "Network", "TCP timestamps",
      "Lets TCP measure delay exactly and recognise old packets; 2 leaves out the random offset. Counts for connections opened after the change.",
      Kind::Choice, Options::Fixed(&["0", "1", "2"]), Target::File("/proc/sys/net/ipv4/tcp_timestamps")),
    t("net.tcp_sack", "Network", "Selective acknowledgements",
      "Tells the sender which packets are missing, so only those are sent again. Counts for connections opened after the change.",
      Kind::Bool, NO, Target::File("/proc/sys/net/ipv4/tcp_sack")),
    t("net.tcp_dsack", "Network", "Duplicate reports",
      "Tells the sender about packets that arrived twice, so it can undo a needless slow-down. Shows on lines that lose packets, such as Wi-Fi and mobile.",
      Kind::Bool, NO, Target::File("/proc/sys/net/ipv4/tcp_dsack")),
    t("net.tcp_early_retrans", "Network", "Early repeat of the last packet",
      "Sends the end of a transfer again soon instead of waiting for the long timeout. Shows on lines that lose packets, such as Wi-Fi and mobile.",
      Kind::Choice, Options::Fixed(&["0", "3"]), Target::File("/proc/sys/net/ipv4/tcp_early_retrans")),
    t("net.tcp_recovery", "Network", "Loss detection mode",
      "How TCP tells lost packets from reordered ones; 3 keeps the reordering window fixed, 5 ignores duplicate acknowledgements. Shows on lines that lose packets, such as Wi-Fi and mobile.",
      Kind::Choice, Options::Fixed(&["1", "3", "5", "7"]), Target::File("/proc/sys/net/ipv4/tcp_recovery")),
    t("net.tcp_frto", "Network", "False timeout detection",
      "Notices when a timeout came from a short delay and not from a loss. Shows on lines that lose packets, such as Wi-Fi and mobile.",
      Kind::Choice, Options::Fixed(&["0", "2"]), Target::File("/proc/sys/net/ipv4/tcp_frto")),
    t("net.tcp_thin_linear_timeouts", "Network", "Quick repeats for small streams",
      "Connections with little traffic, such as games and SSH, repeat a lost packet at a steady pace six times. Shows on lines that lose packets, such as Wi-Fi and mobile.",
      Kind::Bool, NO, Target::File("/proc/sys/net/ipv4/tcp_thin_linear_timeouts")),
    t("net.tcp_syn_linear_timeouts", "Network", "Quick connection attempts",
      "First attempts of a new connection that come one second apart before the wait doubles. Shows on lines that lose packets, such as Wi-Fi and mobile.",
      int(0, 127), NO, Target::File("/proc/sys/net/ipv4/tcp_syn_linear_timeouts")),
    t("net.tcp_syn_retries", "Network", "Connection attempts",
      "How often a new connection is tried before the program gets an error.",
      int(1, 127), NO, Target::File("/proc/sys/net/ipv4/tcp_syn_retries")),
    t("net.tcp_retries2", "Network", "Patience with a dead connection",
      "How often data is repeated before an open connection is given up, about 15 minutes with 15.",
      int(3, 100), NO, Target::File("/proc/sys/net/ipv4/tcp_retries2")),
    t("net.tcp_rto_max_ms", "Network", "Longest wait between repeats",
      "Limits how long TCP waits before the next attempt while the link is down. Counts for connections opened after the change. Needs Linux 6.15 or newer. A shorter wait also means the attempts run out sooner; the connection is still kept as long as the patience setting says.",
      int(1000, 120_000), NO, Target::File("/proc/sys/net/ipv4/tcp_rto_max_ms")),
    t("net.tcp_reordering", "Network", "Allowed reordering at start",
      "Packets that may arrive out of order before TCP assumes a loss. Only matters where packets arrive out of order.",
      int(3, 127), NO, Target::File("/proc/sys/net/ipv4/tcp_reordering")),
    t("net.tcp_max_reordering", "Network", "Allowed reordering at most",
      "How far TCP may raise the reordering limit by itself. Only matters where packets arrive out of order.",
      int(3, 10_000), NO, Target::File("/proc/sys/net/ipv4/tcp_max_reordering")),
    t("net.tcp_min_rtt_wlen", "Network", "Memory of the lowest delay",
      "Seconds the lowest delay of a connection counts as its base value. Matters mostly when the same computer moves between networks.",
      int(0, 86_400), NO, Target::File("/proc/sys/net/ipv4/tcp_min_rtt_wlen")),
    t("net.tcp_shrink_window", "Network", "Allow window to shrink",
      "Takes back receive space already promised when memory runs short. Only matters while network memory is short.",
      Kind::Bool, NO, Target::File("/proc/sys/net/ipv4/tcp_shrink_window")),
    t("net.tcp_no_metrics_save", "Network", "Forget old connection speed",
      "Starts every connection fresh instead of using what the last one to that address learned. Matters mostly when the same computer moves between networks.",
      Kind::Bool, NO, Target::File("/proc/sys/net/ipv4/tcp_no_metrics_save")),
    t("net.tcp_no_ssthresh_metrics_save", "Network", "Forget the old speed limit",
      "Does not carry the slow-start limit of an old connection over to a new one.",
      Kind::Bool, NO, Target::File("/proc/sys/net/ipv4/tcp_no_ssthresh_metrics_save")),
    t("net.tcp_tw_reuse", "Network", "Reuse closed ports",
      "Lets a new outgoing connection take a port that is still waiting after closing; 2 only inside this computer. Only matters with thousands of short connections.",
      Kind::Choice, Options::Fixed(&["0", "1", "2"]), Target::File("/proc/sys/net/ipv4/tcp_tw_reuse")),
    t("net.tcp_retrans_collapse", "Network", "Merge repeated packets",
      "Joins small packets when they have to be sent again. Shows on lines that lose packets, such as Wi-Fi and mobile.",
      Kind::Bool, NO, Target::File("/proc/sys/net/ipv4/tcp_retrans_collapse")),
    t("net.tcp_fastopen_blackhole_s", "Network", "Fast Open pause after trouble",
      "Seconds Fast Open stays off after a network seems to swallow its packets. Only matters while TCP Fast Open is on.",
      int(0, 86_400), NO, Target::File("/proc/sys/net/ipv4/tcp_fastopen_blackhole_timeout_sec")),
    t("net.tcp_ecn_fallback", "Network", "Retry without ECN",
      "Tries again without ECN when a network drops the first packets. Only matters while ECN is requested (tcp_ecn is 1, 3 or 4).",
      Kind::Bool, NO, Target::File("/proc/sys/net/ipv4/tcp_ecn_fallback")),
    t("net.tcp_ecn_option", "Network", "AccECN counters in the TCP header",
      "How often Accurate ECN adds its byte counters as a TCP option: 0 = never, 1 = only where the standard asks for it, 2 = with nearly every acknowledgement (stock). Only matters while TCP ECN is 3, 4 or 5. Lower it if a network drops packets with this option.",
      int(0, 2), NO, Target::File("/proc/sys/net/ipv4/tcp_ecn_option")),
    t("net.tcp_base_mss", "Network", "First probe size",
      "Packet size path probing starts from. Only matters while path probing (net.tcp_mtu_probing) is on.",
      int(512, 65_535), NO, Target::File("/proc/sys/net/ipv4/tcp_base_mss")),
    t("net.tcp_probe_interval", "Network", "Time between size probes",
      "Seconds until path probing tries a larger packet again. Only matters while path probing (net.tcp_mtu_probing) is on.",
      int(10, 86_400), NO, Target::File("/proc/sys/net/ipv4/tcp_probe_interval")),
    t("net.ip_early_demux", "Network", "Early socket lookup",
      "Finds the socket of an incoming packet before the route, which saves one lookup. Switching it off only pays on a router.",
      Kind::Bool, NO, Target::File("/proc/sys/net/ipv4/ip_early_demux")),
    t("net.tcp_early_demux", "Network", "Early socket lookup · TCP",
      "The early lookup for TCP only. Switching it off only pays on a router.",
      Kind::Bool, NO, Target::File("/proc/sys/net/ipv4/tcp_early_demux")),
    t("net.udp_early_demux", "Network", "Early socket lookup · UDP",
      "The early lookup for UDP only. Switching it off only pays on a router.",
      Kind::Bool, NO, Target::File("/proc/sys/net/ipv4/udp_early_demux")),
    t("net.cubic_hystart", "Network", "CUBIC: careful start",
      "Leaves the fast start phase before the first loss when delay rises. Only for connections that use CUBIC congestion control.",
      Kind::Bool, NO, Target::File("/sys/module/tcp_cubic/parameters/hystart")),
    t("net.cubic_fast_convergence", "Network", "CUBIC: give way to others",
      "A connection that loses packets again backs off further, so new ones get their share sooner. Only for connections that use CUBIC congestion control.",
      Kind::Bool, NO, Target::File("/sys/module/tcp_cubic/parameters/fast_convergence")),
    t("net.cubic_tcp_friendliness", "Network", "CUBIC: at least classic speed",
      "Never grows slower than classic TCP on short lines. Only for connections that use CUBIC congestion control.",
      Kind::Bool, NO, Target::File("/sys/module/tcp_cubic/parameters/tcp_friendliness")),
    t("conntrack.acct", "Network", "Count bytes per connection",
      "Keeps packet and byte counters for every tracked connection. Shown only while connection tracking is loaded, for example by a firewall. Counts for connections opened after the change.",
      Kind::Bool, NO, Target::File("/proc/sys/net/netfilter/nf_conntrack_acct")),
    t("conntrack.timestamp", "Network", "Note connection times",
      "Stores when each tracked connection began and ended. Shown only while connection tracking is loaded, for example by a firewall. Counts for connections opened after the change.",
      Kind::Bool, NO, Target::File("/proc/sys/net/netfilter/nf_conntrack_timestamp")),
    t("conntrack.events", "Network", "Connection events",
      "Reports new and closed connections to programs that listen; 2 only while one listens. Shown only while connection tracking is loaded, for example by a firewall. Counts for connections opened after the change.",
      Kind::Choice, Options::Fixed(&["0", "1", "2"]), Target::File("/proc/sys/net/netfilter/nf_conntrack_events")),
    t("conntrack.checksum", "Network", "Check packets before tracking",
      "Verifies the checksum so that damaged packets do not change a connection's state. Shown only while connection tracking is loaded, for example by a firewall.",
      Kind::Bool, NO, Target::File("/proc/sys/net/netfilter/nf_conntrack_checksum")),
    t("conntrack.tcp_established_s", "Network", "Quiet TCP connection timeout",
      "Seconds a quiet open connection stays in the table. Shown only while connection tracking is loaded, for example by a firewall.",
      int(300, 1_209_600), NO, Target::File("/proc/sys/net/netfilter/nf_conntrack_tcp_timeout_established")),
    t("conntrack.udp_s", "Network", "UDP entry timeout",
      "Seconds a UDP exchange with one answer stays in the table. Shown only while connection tracking is loaded, for example by a firewall.",
      int(5, 3600), NO, Target::File("/proc/sys/net/netfilter/nf_conntrack_udp_timeout")),
    t("conntrack.udp_stream_s", "Network", "UDP stream timeout",
      "Seconds a steady UDP stream such as a game or a call may pause before it is forgotten. Shown only while connection tracking is loaded, for example by a firewall.",
      int(10, 7200), NO, Target::File("/proc/sys/net/netfilter/nf_conntrack_udp_timeout_stream")),
    t("conntrack.max", "Network", "Most tracked connections",
      "New connections are dropped when the table is full. Shown only while connection tracking is loaded, for example by a firewall. The kernel picks the stock value from the amount of memory.",
      int(4096, 4_194_304), NO, Target::File("/proc/sys/net/netfilter/nf_conntrack_max")),
    t("net.mac80211_beacon_loss", "Network", "Missed beacons allowed",
      "Access point signals that may be missed in a row before the link is checked. Used only by Wi-Fi cards whose driver leaves this check to the kernel; many Intel and MediaTek cards do it themselves.",
      int(3, 100), NO, Target::File("/sys/module/mac80211/parameters/beacon_loss_count")),
    t("net.mac80211_probe_wait_ms", "Network", "Wait for the access point",
      "How long an answer to a link check may take. Used only by Wi-Fi cards whose driver leaves this check to the kernel; many Intel and MediaTek cards do it themselves.",
      int(100, 5000), NO, Target::File("/sys/module/mac80211/parameters/probe_wait_ms")),
    t("net.mac80211_probe_tries", "Network", "Link checks before giving up",
      "Unanswered checks before Wi-Fi disconnects and looks for another access point. Used only by Wi-Fi cards whose driver leaves this check to the kernel; many Intel and MediaTek cards do it themselves.",
      int(1, 20), NO, Target::File("/sys/module/mac80211/parameters/max_probe_tries")),
    t("net.rtw88_no_deep_sleep", "Network", "Realtek: no deep sleep (rtw88)",
      "Keeps Realtek Wi-Fi 5 cards out of their deepest sleep. Realtek rtw88 cards only. The driver reads it when it starts the interface, so switch Wi-Fi off and on afterwards.",
      Kind::Bool, NO, Target::File("/sys/module/rtw88_core/parameters/disable_lps_deep")),
    t("net.rtw89_no_sleep", "Network", "Realtek: no low power (rtw89)",
      "Keeps Realtek Wi-Fi 6 and 7 cards out of low power mode. Realtek rtw89 cards only. The driver reads it when it takes over the card, so it counts from the next start of the driver.",
      Kind::Bool, NO, Target::File("/sys/module/rtw89_core/parameters/disable_ps_mode")),
    t("net.iwlwifi_uapsd", "Network", "Intel: U-APSD power saving off",
      "Which kinds of links may not use U-APSD: 1 access point, 2 direct link, 3 both. Intel Wi-Fi cards only. Counts from the next Wi-Fi connection on.",
      Kind::Choice, Options::Fixed(&["0", "1", "2", "3"]), Target::File("/sys/module/iwlwifi/parameters/uapsd_disable")),
    t("net.mwifiex_no_amsdu", "Network", "Marvell: do not join packets",
      "Sends packets one by one on Marvell cards. Marvell mwifiex cards only.",
      Kind::Bool, NO, Target::File("/sys/module/mwifiex/parameters/disable_tx_amsdu")),
    // ── Devices ───────────────────────────────────────────────────────────
    t("pci.aspm", "Devices", "PCIe ASPM policy",
      "PCIe Active State Power Management policy. 'performance' keeps every PCIe link at full power, no link-state transitions: removes the wake-up latency that shows as GPU or NVMe micro-jitter when a link drops to a power-saving state between traffic bursts - right for a plugged-in gaming session. 'powersave'/'powersupersave' let links drop to save power (better battery life, small idle power win) but on some hardware combinations actively cause dropouts on NVMe or Wi-Fi rather than just adding latency - if you see random Wi-Fi disconnects or NVMe timeouts, try 'performance' or 'default' here even outside gaming. 'default' defers to what the BIOS/ACPI tables request per device.",
      Kind::Choice, BR, Target::File("/sys/module/pcie_aspm/parameters/policy")),
    t("pci.aspm_links", "Devices", "PCIe ASPM per link",
      "Overrides ASPM on each PCIe link where a driver or the firmware turned it off - the global policy above cannot re-enable those. l1 = allow L1 on every link; l1ss = also L1.1/L1.2 substates, the ones that matter for idle power (a Wi-Fi card or NVMe drive stuck without L1.2 can cost ~0.5-1 W at idle). Some devices disable ASPM on purpose because it breaks them (MediaTek Wi-Fi drops the connection on some firmware, older NVMe controllers stall): try it, and restore originals if a device misbehaves. Links that refuse are skipped.",
      Kind::Choice, Options::Fixed(&["l1", "l1ss"]), Target::PciAspm),
    t("pci.aspm_nvme1", "Devices", "NVMe 1 · PCIe ASPM",
      "Sleep of this drive's PCIe link, whatever the policy above and the driver say. l1 = the link may sleep; l1ss = also the deeper L1.1/L1.2 states, which save the most; off = the link never sleeps. Use off for a drive that stalls, drops out or reports link errors while the others may keep sleeping. Under the 'performance' policy no link sleeps. A drive keeps its number until another one is added or removed (order of the serial numbers).",
      Kind::Choice, Options::Special, Target::PciAspmNvme(0)),
    t("pci.aspm_nvme2", "Devices", "NVMe 2 · PCIe ASPM",
      "Sleep of this drive's PCIe link, whatever the policy above and the driver say. l1 = the link may sleep; l1ss = also the deeper L1.1/L1.2 states, which save the most; off = the link never sleeps. Use off for a drive that stalls, drops out or reports link errors while the others may keep sleeping. Under the 'performance' policy no link sleeps. A drive keeps its number until another one is added or removed (order of the serial numbers).",
      Kind::Choice, Options::Special, Target::PciAspmNvme(1)),
    t("pci.aspm_network", "Devices", "Network · PCIe ASPM",
      "Sleep of the PCIe links of the Wi-Fi and Ethernet adapters, whatever the policy above and the driver say. l1 = the link may sleep; l1ss = also the deeper L1.1/L1.2 states, which save the most; off = the link never sleeps. Use off when the connection drops or the ping jumps while idle. Under the 'performance' policy no link sleeps. The Wi-Fi/Bluetooth power management lock decides over this setting.",
      Kind::Choice, Options::Special, Target::PciAspmNetwork),
    t("pci.link_cap1", "Devices", "PCIe link speed cap · device 1",
      "Caps the highest PCIe link speed of the port this device sits behind (kernel 6.13+ PCIe bandwidth controller, the port's PCIe_Port_Link_Speed cooling device). 0 = no cap; every step lowers the allowed speed by one PCIe generation (for a Gen5 port: 1 = Gen4, 2 = Gen3, ...). The link retrains right away, so a drive can pause for a moment. Useful to cut heat and idle power of a Gen4/Gen5 NVMe whose speed you do not need, or to test whether a link speed is behind errors. Only NVMe drives and network adapters are offered: the GPU's own link is left alone on purpose (retraining it under the driver is what causes GPU resets). Slots follow the port addresses, so check the device named in the row before saving a preset. Restore always writes 0 (no cap).",
      int(0, 8), NO, Target::PcieLinkCap(0)),
    t("pci.link_cap2", "Devices", "PCIe link speed cap · device 2",
      "Caps the highest PCIe link speed of the port this device sits behind (kernel 6.13+ PCIe bandwidth controller, the port's PCIe_Port_Link_Speed cooling device). 0 = no cap; every step lowers the allowed speed by one PCIe generation (for a Gen5 port: 1 = Gen4, 2 = Gen3, ...). The link retrains right away, so a drive can pause for a moment. Useful to cut heat and idle power of a Gen4/Gen5 NVMe whose speed you do not need, or to test whether a link speed is behind errors. Only NVMe drives and network adapters are offered: the GPU's own link is left alone on purpose (retraining it under the driver is what causes GPU resets). Slots follow the port addresses, so check the device named in the row before saving a preset. Restore always writes 0 (no cap).",
      int(0, 8), NO, Target::PcieLinkCap(1)),
    t("pci.link_cap3", "Devices", "PCIe link speed cap · device 3",
      "Caps the highest PCIe link speed of the port this device sits behind (kernel 6.13+ PCIe bandwidth controller, the port's PCIe_Port_Link_Speed cooling device). 0 = no cap; every step lowers the allowed speed by one PCIe generation (for a Gen5 port: 1 = Gen4, 2 = Gen3, ...). The link retrains right away, so a drive can pause for a moment. Useful to cut heat and idle power of a Gen4/Gen5 NVMe whose speed you do not need, or to test whether a link speed is behind errors. Only NVMe drives and network adapters are offered: the GPU's own link is left alone on purpose (retraining it under the driver is what causes GPU resets). Slots follow the port addresses, so check the device named in the row before saving a preset. Restore always writes 0 (no cap).",
      int(0, 8), NO, Target::PcieLinkCap(2)),
    t("pci.link_cap4", "Devices", "PCIe link speed cap · device 4",
      "Caps the highest PCIe link speed of the port this device sits behind (kernel 6.13+ PCIe bandwidth controller, the port's PCIe_Port_Link_Speed cooling device). 0 = no cap; every step lowers the allowed speed by one PCIe generation (for a Gen5 port: 1 = Gen4, 2 = Gen3, ...). The link retrains right away, so a drive can pause for a moment. Useful to cut heat and idle power of a Gen4/Gen5 NVMe whose speed you do not need, or to test whether a link speed is behind errors. Only NVMe drives and network adapters are offered: the GPU's own link is left alone on purpose (retraining it under the driver is what causes GPU resets). Slots follow the port addresses, so check the device named in the row before saving a preset. Restore always writes 0 (no cap).",
      int(0, 8), NO, Target::PcieLinkCap(3)),
    t("pm.mem_sleep", "Devices", "Suspend mode (mem_sleep)",
      "What 'suspend' means. s2idle = modern standby: fast resume, firmware-managed, but the SoC and some devices stay partly powered, so overnight drain is higher and a laptop in a bag can warm up if something keeps waking it. deep = classic S3: everything but RAM powered off, lowest drain, slightly slower resume; only offered when the firmware advertises it. Put it in the boot preset to make it stick.",
      Kind::Choice, BR, Target::File("/sys/power/mem_sleep")),
    t("pm.ec_no_wakeup", "Devices", "No EC wake-ups in s2idle",
      "Stops the embedded controller (EC) from waking the laptop out of s2idle (modern standby). The EC reports battery level steps, AC changes, thermal and fan events; on many laptops these wake the CPU again and again through the night and drain the battery while it is 'asleep'. 1 = the EC may not wake the system (the power button still does). On some machines the lid switch or the AC adapter also go through the EC: then opening the lid or plugging in no longer wakes it, press the power button instead. Only matters with mem_sleep = s2idle; takes effect from the next suspend.",
      Kind::Bool, NO, Target::File("/sys/module/acpi/parameters/ec_no_wakeup")),
    t("pm.freeze_filesystems", "Devices", "Freeze file systems before suspend",
      "1 = before suspend or hibernation the kernel freezes every mounted file system, so no write is in flight when the devices power down. Helps when suspend fails or hangs because a task is stuck in a file system (FUSE, network shares); costs a little time on every suspend. Stock 0. Present only on kernels that have /sys/power/freeze_filesystems.",
      Kind::Bool, NO, Target::File("/sys/power/freeze_filesystems")),
    t("pm.sync_on_suspend", "Devices", "Write out files before suspend",
      "1 (stock) = the kernel writes unsaved file data to disk before every suspend. 0 = skips that step, so suspend starts sooner after heavy writing; if the battery runs out or the laptop does not wake up again, data that was not written yet is lost.",
      Kind::Bool, NO, Target::File("/sys/power/sync_on_suspend")),
    t("pm.async", "Devices", "Suspend devices in parallel",
      "1 (stock) = devices suspend and resume in parallel where their drivers allow it. 0 = one after the other: slower, but a useful test when suspend or resume hangs.",
      Kind::Bool, NO, Target::File("/sys/power/pm_async")),
    t("pm.image_size", "Devices", "Hibernation image target (bytes)",
      "Size the kernel tries to stay under for the hibernation image (stock: about 2/5 of RAM). 0 = as small as possible: least swap needed, but caches are dropped and the desktop is slow right after waking. Larger keeps more caches. Hibernation only.",
      int(0, 1_099_511_627_776), NO, Target::File("/sys/power/image_size")),
    t("pm.hibernate_threads", "Devices", "Hibernation compression threads",
      "Threads that compress and decompress the hibernation image (stock 3). More can shorten hibernation on a fast SSD, at the cost of more memory and power during it. Hibernation only; present on recent kernels.",
      int(1, 64), NO, Target::File("/sys/power/hibernate_compression_threads")),
    t("pm.disk_events_poll_ms", "Devices", "Removable-disk polling interval (ms)",
      "How often (ms) the kernel polls removable disks that cannot report a media change by themselves (USB card readers, optical drives) to see whether a card or disc was inserted; systemd sets 2000 at boot. Every poll wakes the reader, which keeps it (and its USB port) out of autosuspend: 0 stops the polling and saves that idle power. With 0, a card put into such a reader may not show up until something opens the device or it is replugged. Applies at once to every disk that uses the default interval.",
      int(0, 60_000), NO, Target::File("/sys/module/block/parameters/events_dfl_poll_msecs")),
    t("pci.latency_timer", "Devices", "PCI latency timers",
      "Sets the legacy PCI latency-timer register (config offset 0x0D) on every PCI function: 0x00 on the host bridge, 0x80 on PCI-to-PCI bridges, 0x20 on everything else - the same values lutris-game-tune's setpci calls used, written with a direct single-byte pwrite instead of shelling out. In practice this has close to zero effect on a modern system: PCIe functions hardwire this register to 0 and ignore writes, so a 'stock' vs 'tuned' difference on an all-PCIe laptop is expected and not a sign anything is wrong. Kept for completeness and the rare legacy-PCI device where it does matter.",
      Kind::Choice, Options::Special, Target::PciLatency),
    t("snd.acp_pdm_gain", "Devices", "Built-in microphone gain (AMD ACP)",
      "Hardware gain of the built-in digital microphones on AMD laptops, 0 to 3 (stock 3 = loudest). Lower it if the recording clips or hisses. Takes effect the next time a program starts recording.",
      int(0, 3), NO, Target::File("/sys/module/snd_acp6x_pdm_dma/parameters/pdm_gain")),
    t("nvme.temp_warn_c", "Devices", "NVMe temperature warning (°C)",
      "Temperature at which every NVMe drive reports a warning to the system (hwmon temp1_max). It only moves the alarm: the drive's own thermal throttling and shutdown limits do not change. Drives round to a whole kelvin and forget it when powered off.",
      int(40, 95), NO, Target::NvmeTempWarn),
    t("nvme1.temp_warn_c", "Devices", "NVMe 1 · Temperature warning (°C)",
      "Temperature at which this drive reports a warning to the system (hwmon temp1_max); drives often leave the factory with different limits. It only moves the alarm: the drive's own thermal throttling and shutdown limits do not change. Drives round to a whole kelvin and forget it when powered off.",
      int(40, 95), NO, Target::NvmeTempWarnOf(0)),
    t("nvme2.temp_warn_c", "Devices", "NVMe 2 · Temperature warning (°C)",
      "Temperature at which this drive reports a warning to the system (hwmon temp1_max); drives often leave the factory with different limits. It only moves the alarm: the drive's own thermal throttling and shutdown limits do not change. Drives round to a whole kelvin and forget it when powered off.",
      int(40, 95), NO, Target::NvmeTempWarnOf(1)),
    t("snd.hda_power_save", "Devices", "HDA power_save (s)",
      "Idle timeout (s) before the HDA audio codec may power down. 0 = never power it down: removes both the power-up pop some codecs make and the wake latency before the next sound plays. Worth 0 whenever audio glitches/pops are a complaint; a positive number is the idle delay in seconds.",
      int(0, 3600), NO, Target::File("/sys/module/snd_hda_intel/parameters/power_save")),
    t("snd.hda_power_save_controller", "Devices", "HDA power_save_controller",
      "Companion to power_save above, but for the HDA controller chip rather than the codec. Disable (0) alongside power_save=0 if pops/clicks persist with only the codec setting changed - some hardware needs both to fully stop the power-down cycle.",
      Kind::Bool, NO, Target::File("/sys/module/snd_hda_intel/parameters/power_save_controller")),
    t("usb.autosuspend", "Devices", "USB autosuspend delay (s)",
      "Default autosuspend delay (seconds) applied to USB devices as they are plugged in or the driver binds. -1 disables autosuspend entirely for newly-bound devices: no risk of a mouse/controller/USB DAC needing a moment to wake up right when you move it - the recommended value for gaming peripherals. This only affects devices that bind after the change; anything already plugged in keeps whatever delay it already had (replug it, or reboot with this in the boot preset, to apply retroactively). A positive number is the idle seconds before autosuspend for devices without their own override.",
      int(-1, 3600), NO, Target::File("/sys/module/usbcore/parameters/autosuspend")),
    t("usb.autosuspend_ms", "Devices", "USB autosuspend delay · connected (ms)",
      "Idle time in milliseconds before a USB device that is plugged in RIGHT NOW may autosuspend (power/autosuspend_delay_ms). The 'USB autosuspend delay' row above only reaches devices that bind later; this one reaches the ones already connected, so together they cover both. Only matters where runtime PM is 'auto' (see 'USB runtime PM'): 2000 is the kernel default, -1 = never suspend, small values save more power but wake the device more often. HID (mouse, keyboard, controller) and USB audio devices are skipped, like in the runtime PM row.",
      int(-1, 3_600_000), NO, Target::UsbAutosuspendMs),
    t("net.wol", "Devices", "Wake-on-LAN (Ethernet)",
      "Wake-on-LAN keeps the Ethernet PHY/MAC partly powered so a magic packet can wake the machine. 0 = off (TLP's WOL_DISABLE default): the NIC can power down fully in suspend and the laptop cannot be woken by network chatter in a bag; 1 = magic-packet wake (ethtool wol g), only offered when the port supports it. Set through ethtool; restoring a port that had another wake mode (e.g. 'pg') writes magic-packet wake back. n/a without ethtool or without a wired port that supports WoL.",
      Kind::Bool, NO, Target::EthWol),
    t("net.eee", "Devices", "Energy-Efficient Ethernet (EEE)",
      "EEE lets the Ethernet PHY drop into a low-power idle state between packets (LPI) and wake on demand. 1 = on: a small idle saving on the PHY; 0 = off: no wake-up delay (tens of microseconds) on the first packet after a quiet moment, and it avoids the link flapping some switch/NIC combinations show with EEE. Set through ethtool --set-eee; only offered for a wired port whose driver reports EEE settings.",
      Kind::Bool, NO, Target::EthEee),
    t("rf.bluetooth", "Devices", "Bluetooth radio",
      "Soft-blocks / unblocks every Bluetooth adapter through rfkill (1 = radio on, 0 = off). An idle but enabled adapter keeps its USB/PCIe link and firmware awake (a few hundred mW); TLP switches it off on battery when you list it in DEVICES_TO_DISABLE. Turning it off disconnects every Bluetooth device, so leave it on if a BT mouse or headset is in use.",
      Kind::Bool, NO, Target::Rfkill("bluetooth")),
    t("rf.wlan", "Devices", "Wi-Fi radio",
      "Soft-blocks / unblocks every Wi-Fi adapter through rfkill (1 = radio on, 0 = off). Off drops the connection completely - only for a wired-only or offline profile. Do not put it in a boot preset unless you are sure a wired link is available.",
      Kind::Bool, NO, Target::Rfkill("wlan")),
    t("rf.wwan", "Devices", "WWAN (mobile broadband) radio",
      "Soft-blocks / unblocks every WWAN modem through rfkill (1 = radio on, 0 = off). Only present on laptops with a cellular modem; a powered modem searching for a network is a large idle drain.",
      Kind::Bool, NO, Target::Rfkill("wwan")),
    t("gpu.amdgpu_abm", "Devices", "Panel power savings (amdgpu ABM)",
      "Adaptive backlight modulation of the internal display (amdgpu 'panel_power_savings', kernel 6.8+): the driver lowers the backlight and boosts pixel values to compensate. 0 = off (accurate colour and contrast), 1-4 = increasingly aggressive; TLP's AMDGPU_ABM_LEVEL_ON_SAV is 3 on battery and 0 otherwise. Saves a few hundred mW to over a watt on bright content but visibly changes contrast in dark scenes - keep 0 for gaming and colour work. power-profiles-daemon may override the level when it changes profile. n/a without an amdgpu-driven eDP panel or on older kernels.",
      int(0, 4), NO, Target::AmdgpuAbm),
    t("disk.apm_0", "Devices", "Disk APM level · disk 1",
      "ATA Advanced Power Management level of this disk (hdparm -B), TLP's DISK_APM_LEVEL. 1-127 = aggressive saving and the drive may spin down, 128-253 = saving without spin-down (128 is TLP's battery default), 254 = maximum performance (TLP's AC default), 255 = APM off. Only drives that report APM support are listed (mostly spinning disks; most SATA SSDs ignore it); USB and NVMe disks are never touched. Each disk has its own row, tied to the drive's serial number, so a value follows the drive even if sdX names change. Reading the live value needs root or membership of the 'disk' group; the row then shows the value Centurion last applied.",
      int(1, 255), NO, Target::DiskApm(0)),
    t("disk.apm_1", "Devices", "Disk APM level · disk 2",
      "Same as 'Disk APM level · disk 1', for the second APM-capable ATA disk.",
      int(1, 255), NO, Target::DiskApm(1)),
    t("disk.apm_2", "Devices", "Disk APM level · disk 3",
      "Same as 'Disk APM level · disk 1', for the third APM-capable ATA disk.",
      int(1, 255), NO, Target::DiskApm(2)),
    t("disk.apm_3", "Devices", "Disk APM level · disk 4",
      "Same as 'Disk APM level · disk 1', for the fourth APM-capable ATA disk.",
      int(1, 255), NO, Target::DiskApm(3)),
    t("pm.ahci_runtime_timeout", "Devices", "AHCI disk runtime PM timeout (ms)",
      "Idle time in milliseconds before an ATA/SATA disk whose runtime PM is 'auto' is suspended (device/power/autosuspend_delay_ms of the disk; TLP's AHCI_RUNTIME_PM_TIMEOUT, default 15 s = 15000). Applied before the runtime PM rows below, like TLP, so the disk never runs with a stale short timeout. Only useful together with 'AHCI disk runtime PM' = auto.",
      int(0, 3_600_000), NO, Target::AhciDisk("power/autosuspend_delay_ms")),
    t("pm.ahci_disk_runtime", "Devices", "AHCI disk runtime PM",
      "Runtime power management of every ATA/SATA disk (device/power/control; TLP's AHCI_RUNTIME_PM_ON_* for disks): auto = an idle disk is suspended after the timeout above and woken on the next access, on = never suspended (TLP's AC setting). A suspended spinning disk pays a spin-up delay on the next read. NVMe and USB disks are not affected.",
      Kind::Choice, Options::Fixed(&["auto", "on"]), Target::AhciDisk("power/control")),
    t("pm.ahci_port_runtime", "Devices", "AHCI port runtime PM",
      "Runtime power management of every AHCI port (ata* under the SATA controller; TLP's AHCI_RUNTIME_PM_ON_* for ports): auto lets an idle port (nothing attached, or its disk suspended) power down, on keeps it powered. Complements 'SATA link power (ALPM)' in the Power group, which controls the link state itself. n/a on machines without an AHCI controller.",
      Kind::Choice, Options::Fixed(&["auto", "on"]), Target::AhciPortRuntime),
    // ── Power (runtime PM of devices) ─────────────────────────────────────
    t("pm.pci_runtime", "Power", "PCI runtime PM",
      "Runtime power management of every PCI function (power/control): auto = an idle device (Wi-Fi, card reader, USB/Thunderbolt controller, audio, SATA) may drop to D3 and is woken on demand - TLP's battery setting, often worth 1-3 W idle on a laptop; on = always powered (no resume delay, TLP's AC setting). GPUs are left alone, together with their audio/USB-C sibling functions and every bridge above them: the NVIDIA dGPU reaches D3cold through its own driver and its root port, and forcing 'on' there would keep it awake. Drivers that manage this themselves (nvidia, nouveau, amdgpu, radeon, i915, xe, mei_me) are skipped too.",
      Kind::Choice, Options::Fixed(&["auto", "on"]), Target::PciRuntimePm),
    t("pm.usb_runtime", "Power", "USB runtime PM (connected devices)",
      "Runtime autosuspend of the USB devices plugged in right now (power/control) - the 'USB autosuspend delay' row only affects devices that bind later. auto = idle devices (webcam, fingerprint reader, Bluetooth, hubs) suspend; on = never. HID (mouse, keyboard, controller) and USB audio devices are always skipped: suspended input devices lose the first movement, suspended DACs pop.",
      Kind::Choice, Options::Fixed(&["auto", "on"]), Target::UsbRuntimePm),
    t("pm.sata_alpm", "Power", "SATA link power (ALPM)",
      "AHCI link power management of every SATA port. med_power_with_dipm = the modern default (TLP recommends it for AC and battery): link and device may enter partial/slumber states when idle, a large idle saving with a tiny resume delay. min_power_with_partial = the same with the deepest states allowed, but never straight from active into them. min_power = deepest states, most saving, occasionally causes errors on older drives. max_performance = link always active, lowest latency. n/a on machines with only NVMe drives.",
      Kind::Choice, Options::Fixed(&["max_performance", "medium_power", "med_power_with_dipm", "min_power_with_partial", "min_power"]), Target::ScsiHost("link_power_management_policy")),
    t("pm.nvme1_latency_us", "Power", "NVMe 1 · APST latency (µs)",
      "Controller-specific NVMe APST latency ceiling; overrides the global APST row on this SSD. 0 disables non-operational power states and costs idle power.",
      int(0, 1_000_000), NO, Target::NvmeControllerLatency(0)),
    t("pm.nvme2_latency_us", "Power", "NVMe 2 · APST latency (µs)",
      "Controller-specific NVMe APST latency ceiling; overrides the global APST row on this SSD. 0 disables non-operational power states and costs idle power.",
      int(0, 1_000_000), NO, Target::NvmeControllerLatency(1)),
    t("pm.nvme_latency_us", "Power", "NVMe APST latency tolerance (µs)",
      "Ceiling on the entry+exit latency of the NVMe power states that Autonomous Power State Transition may use, per controller (power/pm_qos_latency_tolerance_us). The driver reprograms APST immediately. 0 = APST off: the drive never enters a non-operational state - no wake-up hitch when a game streams from an idle drive, but ~0.5-1 W more at idle and a warmer drive. 100000 (the usual default) = every state the drive offers. A middle value keeps the shallow states only. n/a when the drive has no APST.",
      int(0, 1_000_000), NO, Target::NvmeLatency),
    // Hand-set rows with estimated effects (effects.rs)
    t("nvme.apst_primary_ms", "Power", "NVMe light sleep after",
      "Idle milliseconds before the drive enters its first sleep state. Only for drives with automatic sleep (APST). Used when the sleep table is rebuilt: after a wake from suspend, a controller reset or a change of the NVMe latency row.",
      int(0, 60_000), NO, Target::File("/sys/module/nvme_core/parameters/apst_primary_timeout_ms")),
    t("nvme.apst_primary_tol_us", "Power", "NVMe light sleep: wake-up limit",
      "Slowest wake-up in microseconds allowed for the first sleep state. Only for drives with automatic sleep (APST). Used when the sleep table is rebuilt: after a wake from suspend, a controller reset or a change of the NVMe latency row.",
      int(0, 1_000_000), NO, Target::File("/sys/module/nvme_core/parameters/apst_primary_latency_tol_us")),
    t("nvme.apst_secondary_ms", "Power", "NVMe deep sleep after",
      "Idle milliseconds before the drive enters its deepest sleep state. Only for drives with automatic sleep (APST). Used when the sleep table is rebuilt: after a wake from suspend, a controller reset or a change of the NVMe latency row.",
      int(0, 600_000), NO, Target::File("/sys/module/nvme_core/parameters/apst_secondary_timeout_ms")),
    t("nvme.apst_secondary_tol_us", "Power", "NVMe deep sleep: wake-up limit",
      "Slowest wake-up in microseconds allowed for the deepest sleep state. Only for drives with automatic sleep (APST). Used when the sleep table is rebuilt: after a wake from suspend, a controller reset or a change of the NVMe latency row.",
      int(0, 1_000_000), NO, Target::File("/sys/module/nvme_core/parameters/apst_secondary_latency_tol_us")),
    amd(t("gpu.amdgpu_dpm", "Devices", "iGPU DPM level (amdgpu)",
      "Forces the integrated Radeon GPU's power state. 'low' pins the iGPU to its lowest performance level, freeing shared SoC power/thermal budget for the CPU cores - worth trying specifically when gaming on the discrete GPU, since the iGPU is doing nothing but display output/compositing anyway. 'auto' (default) lets the driver manage it dynamically. 'high' forces maximum iGPU performance, only useful running GPU work on the iGPU itself (rare on a laptop with a discrete GPU) - not something a gaming preset should set.",
      Kind::Choice, Options::Fixed(&["auto", "low", "high"]), Target::AmdgpuDpm)),
    amd(t("npu.power_mode", "Devices", "NPU power mode (amdxdna)",
      "Asks the firmware of an AMD Ryzen AI NPU (amdxdna driver) for one of its power modes. 'default' lets the firmware pick the clock from the load. 'low' and 'medium' save power, 'high' and 'turbo' hold higher clocks for local AI work and cost power and heat, shared with the CPU cores. Games do not use the NPU. The driver offers no clock or voltage control. The row is hidden on CPUs without this NPU. Hover the live value for the NPU's firmware, size, clocks and power.",
      Kind::Choice, Options::Fixed(crate::npu::MODES), Target::NpuMode)),
    intel(t("gpu.intel_max_mhz", "Devices", "iGPU max frequency (Intel, MHz)",
      "Ceiling of the Intel integrated GPU (i915 rps_max_freq_mhz / xe max_freq). Same idea as the amdgpu 'low' level on AMD: while the game renders on the NVIDIA dGPU the iGPU only composites the desktop, so capping it hands the shared package power budget to the CPU cores. The kernel refuses values outside RPn…RP0 and a max below the current min.",
      int(100, 4000), NO, Target::IntelGt { i915: "rps_max_freq_mhz", xe: "max_freq" })),
    intel(t("gpu.intel_min_mhz", "Devices", "iGPU min frequency (Intel, MHz)",
      "Floor of the Intel iGPU clock. Only worth raising when the iGPU itself renders (hybrid mode, video playback stutter); otherwise leave it at the hardware minimum (RPn).",
      int(100, 4000), NO, Target::IntelGt { i915: "rps_min_freq_mhz", xe: "min_freq" })),
    intel(t("gpu.intel_slpc_profile", "Devices", "iGPU SLPC power profile (i915)",
      "GuC SLPC power profile of the Intel iGPU: base = stock frequency management, power_saving = the GuC keeps the iGPU clock lower and ramps more slowly. power_saving is a free battery win when the dGPU does the rendering.",
      Kind::Choice, BR, Target::IntelGt { i915: "slpc_power_profile", xe: "" })),
    // Hand-set rows with estimated effects (effects.rs)
    t("usb.lpm_u1_u2", "Devices", "USB 3 link sleep",
      "Which sleep states an idle USB 3 link may use. USB 3 devices only. A device that is plugged in later starts with the stock value.",
      Kind::Choice, Options::Fixed(&["0", "u1", "u2", "u1_u2"]), Target::Glob(&["/sys/bus/usb/devices/*/*-port*/usb3_lpm_permit"])),
    t("usb.mouse_poll_ms", "Devices", "Mouse polling interval",
      "How often the mouse is asked for movement; 0 follows the mouse, 1 is 1000 times a second. Counts from the next time the device is plugged in or the computer starts. Few devices gain from polling faster than they ask for.",
      Kind::Choice, Options::Fixed(&["0", "1", "2", "4", "8"]), Target::File("/sys/module/usbhid/parameters/mousepoll")),
    t("usb.joystick_poll_ms", "Devices", "Controller polling interval",
      "How often USB game controllers are asked; 0 follows the controller. Counts from the next time the device is plugged in or the computer starts. Few devices gain from polling faster than they ask for. Xbox-style controllers use another driver and are not affected.",
      Kind::Choice, Options::Fixed(&["0", "1", "2", "4", "8"]), Target::File("/sys/module/usbhid/parameters/jspoll")),
    t("usb.keyboard_poll_ms", "Devices", "Keyboard polling interval",
      "How often USB keyboards are asked; 0 follows the keyboard. Counts from the next time the device is plugged in or the computer starts. Few devices gain from polling faster than they ask for.",
      Kind::Choice, Options::Fixed(&["0", "1", "2", "4", "8"]), Target::File("/sys/module/usbhid/parameters/kbpoll")),
    t("usb.usbfs_memory_mb", "Devices", "Memory for USB programs",
      "MB for programs that talk to USB devices directly, such as camera and radio software.",
      int(0, 4096), NO, Target::File("/sys/module/usbcore/parameters/usbfs_memory_mb")),
    t("usb.storage_delay_s", "Devices", "USB disk settling time",
      "Seconds to wait after a USB disk is plugged in. USB disks without UAS only.",
      int(0, 30), NO, Target::File("/sys/module/usb_storage/parameters/delay_use")),
    t("pci.clkpm", "Devices", "PCIe clock sleep",
      "Lets idle links switch their clock off. Only for links that support clock power management.",
      Kind::Bool, NO, Target::PciLinkClkpm),
    root(t("gpu.vblank_off_ms", "Devices", "Screen interrupt timeout",
      "Milliseconds the screen refresh interrupt stays on after its last use. Many current drivers switch the interrupt off at once and ignore this. Read when the screen mode is set.",
      int(0, 60_000), NO, Target::File("/sys/module/drm/parameters/vblankoffdelay"))),
    root(t("gpu.output_poll", "Devices", "Look for screens every 10 s",
      "Checks outputs that cannot report a plugged-in screen themselves. Only for outputs without plug detection, such as VGA.",
      Kind::Bool, NO, Target::File("/sys/module/drm_kms_helper/parameters/poll"))),
    t("gpu.i915_heartbeat_ms", "Devices", "Intel graphics: health check",
      "Milliseconds between checks whether the GPU still answers. Intel graphics with the i915 driver only.",
      int(0, 60_000), NO, Target::Glob(&["/sys/class/drm/card*/engine/*/heartbeat_interval_ms"])),
    t("gpu.i915_preempt_ms", "Devices", "Intel graphics: time to give way",
      "Milliseconds a job has to make room for a more important one before it is reset. Intel graphics with the i915 driver only. Raise it for long compute jobs only.",
      int(0, 60_000), NO, Target::Glob(&["/sys/class/drm/card*/engine/*/preempt_timeout_ms"])),
    t("gpu.i915_timeslice_ms", "Devices", "Intel graphics: turn length",
      "Milliseconds each program gets on the GPU when several want it. Intel graphics with the i915 driver only.",
      int(0, 1000), NO, Target::Glob(&["/sys/class/drm/card*/engine/*/timeslice_duration_ms"])),
    t("gpu.i915_busywait_ns", "Devices", "Intel graphics: wait awake",
      "Nanoseconds the CPU watches for the GPU before it sleeps. Intel graphics with the i915 driver only.",
      int(0, 1_000_000), NO, Target::Glob(&["/sys/class/drm/card*/engine/*/max_busywait_duration_ns"])),
    t("gpu.i915_ignore_eff", "Devices", "Intel graphics: below best efficiency",
      "Lets the GPU clock drop below its most efficient point. Intel graphics with the i915 driver only.",
      Kind::Bool, NO, Target::Glob(&["/sys/class/drm/card*/gt/gt*/slpc_ignore_eff_freq"])),
    t("gpu.i915_boost_mhz", "Devices", "Intel graphics: boost clock",
      "Clock used when a program is waiting for a frame. Intel graphics with the i915 driver only. The stock value is the highest clock of the chip.",
      int(100, 5000), NO, Target::Glob(&["/sys/class/drm/card*/gt/gt*/rps_boost_freq_mhz"])),
    t("gpu.xe_timeslice_us", "Devices", "Intel graphics (xe): turn length",
      "Microseconds each program gets on the GPU when several want it. Intel graphics with the xe driver only.",
      int(1, 10_000_000), NO, Target::Glob(&["/sys/class/drm/card*/device/tile*/gt*/engines/*/timeslice_duration_us"])),
    t("gpu.xe_preempt_us", "Devices", "Intel graphics (xe): time to give way",
      "Microseconds a job has to make room before it is stopped. Intel graphics with the xe driver only. Raise it for long compute jobs only.",
      int(1, 10_000_000), NO, Target::Glob(&["/sys/class/drm/card*/device/tile*/gt*/engines/*/preempt_timeout_us"])),
    t("gpu.xe_d3cold_mb", "Devices", "Intel graphics card: full power-off",
      "The idle card is switched off fully when it uses less memory than this, in MB. Intel Arc graphics cards only.",
      int(0, 300), NO, Target::Glob(&["/sys/class/drm/card*/device/vram_d3cold_threshold"])),
    t("gpu.amd_smartshift", "Devices", "AMD SmartShift: who gets the power",
      "Shifts the shared power budget: positive to the graphics card, negative to the processor. Laptops with an AMD processor and an AMD graphics card with SmartShift only.",
      int(-100, 100), NO, Target::Glob(&["/sys/class/drm/card*/device/smartshift_bias"])),
    root(t("gpu.amdgpu_moverate", "Devices", "AMD graphics: memory move limit",
      "MB/s of buffers that may move into graphics memory at each submission; -1 picks 8. Only matters when graphics memory is nearly full.",
      int(-1, 65_536), NO, Target::File("/sys/module/amdgpu/parameters/moverate"))),
    t("bat.cache_ms", "Devices", "Battery reading kept for",
      "Milliseconds a battery reading is reused before the firmware is asked again. Computers with a battery only.",
      int(0, 600_000), NO, Target::File("/sys/module/battery/parameters/cache_time")),
    t("amd.pmf_metrics_ms", "Devices", "AMD platform: sample interval",
      "Milliseconds between looks at power and temperature for automatic power modes. AMD laptops whose maker uses the AMD platform framework only.",
      int(100, 60_000), NO, Target::File("/sys/module/amd_pmf/parameters/metrics_table_loop_ms")),
    t("amd.pmf_actions_ms", "Devices", "AMD Smart PC: decision interval",
      "Milliseconds between decisions of the Smart PC power policy. AMD laptops whose maker uses the AMD platform framework only.",
      int(100, 60_000), NO, Target::File("/sys/module/amd_pmf/parameters/pb_actions_ms")),
    t("snd.acp_power_gating", "Devices", "AMD microphone: power off when idle",
      "Switches the audio helper chip off between recordings. AMD Renoir laptops only. Read when the audio driver starts.",
      Kind::Bool, NO, Target::File("/sys/module/snd_rn_pci_acp3x/parameters/acp_power_gating")),
    // ── Stability ─────────────────────────────────────────────────────────
    t("mce.check_interval", "Stability", "MCE poll interval (s)",
      "Polling interval (seconds) for correctable machine-check errors (early-warning signs of a marginal core/memory, short of a full crash). Stock is 300s. 10s (what the CO validation preset uses) catches a marginal Curve Optimizer offset within seconds of it starting to misbehave instead of up to 5 minutes later - pair with `dmesg -w` or rasdaemon open in a terminal while stress-testing a new offset. Set it back to the stock 300 s for normal use. 0 (no polling) is not offered: correctable errors - the early warning of failing RAM or a marginal core - would then go unnoticed until something crashes.",
      int(1, 3600), NO, Target::Mce),
    // ── Hot-plug (must stay last, see HOTPLUG_KEYS) ───────────────────────
    t("cpu.smt", "CPU", "SMT",
      "Turns SMT (the second logical thread per physical core) on or off system-wide. Most games are unaffected or slightly faster with SMT on (more threads available); a minority of titles - especially ones sensitive to cache contention between sibling threads, or with poor thread-count scaling - show better 1% lows with it off, since every physical core is then dedicated to one thread with no sibling contention. This is genuinely game-specific: test SMT on vs off on the specific title if chasing 1% lows. Hot-plugs half the CPUs off/online, which is why this row is always applied last and restored first - every other per-CPU setting needs the CPU online first to accept the write.",
      Kind::Choice, Options::Fixed(&["on", "off"]), Target::File("/sys/devices/system/cpu/smt/control")),
    t("cpu.ccd_park", "CPU", "Park a CCD / E-cores (offline)",
      "On a hybrid Intel CPU this parks the E-cores instead (the P-cores hold cpu0 and can never be parked): the game then only ever shares the ring with P-cores - a test tool for titles with bad hybrid scheduling, not a daily setting. Takes an entire CCD fully offline (every CPU in it): no scheduling, no IRQs, no cross-CCD cache-coherency traffic can reach it at all. The most deterministic possible setup for an X3D chip - the game gets sole, uncontested use of one die's cache and cores with zero interference from the other die under any circumstance - at the obvious cost of losing that die's cores entirely until restored. The Competitive preset parks the frequency CCD as its most aggressive step; only reach for this if affinity plus workqueue/IRQ steering (which achieve most of the isolation benefit without losing any cores) is not enough for what you are chasing. cpu0's CCD can never be parked (the kernel needs cpu0 online), so on a 2-CCD chip you can only ever park 'the other one'. While any CPU is offline (park or SMT off) nvidia-powerd is stopped and restarted afterwards: it cannot handle hot-unplugged CPUs and on Blackwell laptops that ends in a GSP hang (Xid 79/119 -> 154, reboot needed). Dynamic Boost (+25 W GPU) is therefore off while parked. Game mode (centurion-gamemode PRE/RUN/WRAP) never takes the CCD offline: Wine/Proton count only online CPUs and map them 1:1 to CPU numbers, so the hole a parked CCD leaves (0-7,16-23) breaks thread pinning and some games do not start. There the CCD is emptied instead - the game gets the other CCD as a cgroup v2 cpuset partition (everything else is moved off it; needs the unified cgroup hierarchy, OpenRC rc_cgroup_mode=\"unified\", otherwise the game is only pinned), IRQs and unbound kernel work are moved onto the parked CCD, and WINE_CPU_TOPOLOGY maps the game's CPUs - which isolates the game just as well.",
      Kind::Choice, Options::Special, Target::CcdPark),
];

/// Rows that were removed from the table; saved presets may still carry them and must not error.
pub const RETIRED_KEYS: &[&str] = &[
    "wq.power_efficient",
    // Legacy slots included features/ and could now point at a different filesystem.
    "f2fs.fs1.gc_idle",
    "f2fs.fs1.iostat_enable",
    "f2fs.fs1.min_gc_sleep_time",
    "f2fs.fs2.gc_idle",
    "f2fs.fs2.iostat_enable",
    "f2fs.fs2.min_gc_sleep_time",
];

pub fn find(key: &str) -> Option<&'static Tunable> {
    static BY_KEY: std::sync::OnceLock<HashMap<&'static str, &'static Tunable>> = std::sync::OnceLock::new();
    BY_KEY.get_or_init(|| TUNABLES.iter().map(|t| (t.key, t)).collect()).get(key).copied()
}

pub fn is_hotplug(key: &str) -> bool { HOTPLUG_KEYS.contains(&key) }

// ── a stretch of reads ─────────────────────────────────────────────────────

/// Where things are, as found during one stretch of reads: paths and device lists only, never a value.
#[derive(Default)]
struct Resolved {
    files: HashMap<&'static str, Vec<PathBuf>>,
    /// Directory -> its real path.
    dirs: HashMap<PathBuf, Option<PathBuf>>,
    pci: Option<Vec<PathBuf>>,
    gpu_tree: Option<Vec<PathBuf>>,
    nvme: Option<Vec<(String, PathBuf)>>,
}
thread_local! { static RESOLVED: RefCell<Option<Resolved>> = const { RefCell::new(None) }; }

/// While it lives, this thread looks up each row's files and the devices behind them once. For stretches that only read
/// (a describe, the check of a request). A write ends it: what is checked right before and after one is looked up afresh.
#[must_use]
pub struct ReadPass { outer: bool }

pub fn read_pass() -> ReadPass {
    RESOLVED.with(|r| {
        let mut r = r.borrow_mut();
        let outer = r.is_none();
        if outer { *r = Some(Resolved::default()); }
        ReadPass { outer }
    })
}

impl Drop for ReadPass {
    fn drop(&mut self) { if self.outer { end_read_pass(); } }
}

fn end_read_pass() { RESOLVED.with(|r| *r.borrow_mut() = None); }

/// What the running stretch of reads knows, or `find`. Without one, always `find`.
fn resolved<T: Clone>(known: impl Fn(&Resolved) -> Option<T>, keep: impl FnOnce(&mut Resolved, T), find: impl FnOnce() -> T) -> T {
    if let Some(v) = RESOLVED.with(|r| r.borrow().as_ref().and_then(&known)) { return v; }
    // Not borrowed here: `find` asks for other things itself.
    let v = find();
    RESOLVED.with(|r| if let Some(r) = r.borrow_mut().as_mut() { keep(r, v.clone()); });
    v
}

/// `crate::canonical_in_sysfs`. During a stretch of reads the many files of one directory cost one walk along its links.
fn canonical_in_sysfs(path: &Path) -> Option<PathBuf> {
    let reading = RESOLVED.with(|r| r.borrow().is_some());
    let (Some(dir), Some(name), true) = (path.parent(), path.file_name(), reading) else { return crate::canonical_in_sysfs(path) };
    let real = resolved(|r| r.dirs.get(dir).cloned(), |r, v| { r.dirs.insert(dir.to_owned(), v); }, || std::fs::canonicalize(dir).ok())?.join(name);
    if std::fs::symlink_metadata(&real).ok()?.is_symlink() { return crate::canonical_in_sysfs(&real); }
    (real.starts_with("/sys") && real != Path::new("/sys")).then_some(real)
}

// ── low-level reads ────────────────────────────────────────────────────────

fn read(p: &Path) -> Option<String> { read_trimmed(p).ok() }

/// Hardware top clock of one CPU in kHz, independent of the live boost state: amd-pstate lowers
/// cpuinfo_max_freq to the nominal clock while boost is off (a power-saving scene), which made
/// roles and caps derived from it scene-dependent. amd_pstate_max_freq stays at the highest-perf clock.
pub fn cpu_max_khz(c: usize) -> u64 {
    let d = Path::new(CPU_DIR).join(format!("cpu{c}/cpufreq"));
    ["amd_pstate_max_freq", "cpuinfo_max_freq"].iter()
        .find_map(|f| read(&d.join(f)).and_then(|s| s.parse::<u64>().ok()).filter(|v| *v > 0))
        .unwrap_or(0)
}

/// The highest clock a `scaling_max_freq` file can take, where it is known: with turbo off and without amd-pstate's
/// own number `cpuinfo_max_freq` is only the base clock.
fn top_clock(f: &Path) -> Option<u64> {
    let khz = |name: &str| read(&f.with_file_name(name)).and_then(|s| s.parse::<u64>().ok()).filter(|v| *v > 0);
    khz("amd_pstate_max_freq").or_else(|| {
        let is = |p: &str, v: &str| read(&Path::new(CPU_DIR).join(p)).as_deref() == Some(v);
        if is("intel_pstate/no_turbo", "1") || is("cpufreq/boost", "0") { None } else { khz("cpuinfo_max_freq") }
    })
}

fn is_clock_cap(t: &Tunable) -> bool {
    matches!(t.target, Target::PerCcdPolicy("scaling_max_freq", _) | Target::PerCoreType("scaling_max_freq", _))
}

/// A clock cap above what the CPU can do means "no cap": it becomes the CPU's highest clock.
fn capped_clock(f: &Path, value: &str) -> String {
    match (value.parse::<u64>(), top_clock(f)) { (Ok(want), Some(top)) if want > top => top.to_string(), _ => value.to_owned() }
}

/// "always [madvise] never" -> ("madvise", [always, madvise, never]).
/// Also accepts sched/preempt's "none voluntary (full) lazy".
pub fn parse_bracketed(s: &str) -> (Option<String>, Vec<String>) {
    let mut sel = None;
    let mut opts = Vec::new();
    for w in s.split_whitespace() {
        let inner = w.strip_prefix('[').and_then(|w| w.strip_suffix(']'))
            .or_else(|| w.strip_prefix('(').and_then(|w| w.strip_suffix(')')));
        match inner {
            Some(i) => { sel = Some(i.to_owned()); opts.push(i.to_owned()); }
            None => opts.push(w.to_owned()),
        }
    }
    (sel, opts)
}

fn num_suffix(name: &str, prefix: &str) -> Option<u32> {
    name.strip_prefix(prefix).filter(|n| !n.is_empty() && n.bytes().all(|b| b.is_ascii_digit()))?.parse().ok()
}

/// Sorted numbered children "prefixN" of `dir`.
fn numbered(dir: &Path, prefix: &str) -> Vec<(u32, PathBuf)> {
    let mut v: Vec<_> = std::fs::read_dir(dir).into_iter().flatten().flatten()
        .filter_map(|e| num_suffix(&e.file_name().to_string_lossy(), prefix).map(|n| (n, e.path())))
        .collect();
    v.sort_by_key(|x| x.0);
    v
}

/// Active policies only: a policy whose CPUs are all offline (parked CCD)
/// keeps its files, but every read and write on them returns EBUSY.
///
/// Cached like [`ccx_groups`] (same TTL, dropped by the same hot-plug writes): one
/// `describe` asks a dozen times, each a directory walk plus one read per policy.
pub fn policies() -> Vec<PathBuf> {
    if let Some(v) = POLICIES.with(|t| t.borrow().as_ref().filter(|(at, _)| at.elapsed() < TOPO_TTL).map(|(_, v)| v.clone())) {
        return v;
    }
    let v: Vec<PathBuf> = numbered(&Path::new(CPU_DIR).join("cpufreq"), "policy").into_iter().map(|x| x.1)
        .filter(|p| read(&p.join("affected_cpus")).is_some_and(|s| !s.trim().is_empty()))
        .collect();
    POLICIES.with(|t| *t.borrow_mut() = Some((std::time::Instant::now(), v.clone())));
    v
}

pub fn cpus() -> Vec<(u32, PathBuf)> { numbered(Path::new(CPU_DIR), "cpu") }

/// cpufreq policies whose CPUs all belong to L3 domain `ccd` (none on single-CCD parts).
fn ccd_policies(ccd: usize) -> Vec<PathBuf> {
    let groups = ccx_groups();
    if groups.len() < 2 { return vec![]; }
    let Some(g) = groups.get(ccd) else { return vec![] };
    policies_within(&g.cpus)
}

/// cpufreq policies whose CPUs all belong to `set`.
fn policies_within(set: &[usize]) -> Vec<PathBuf> {
    if set.is_empty() { return vec![]; }
    policy_cpus().into_iter().filter(|(_, cpus)| !cpus.is_empty() && cpus.iter().all(|c| set.contains(c))).map(|(p, _)| p).collect()
}

/// Each cpufreq policy with its `related_cpus`. Cached like [`policies`]: every per-CCD /
/// per-core-type row of one `describe` would otherwise re-read every policy's file.
fn policy_cpus() -> Vec<(PathBuf, Vec<usize>)> {
    if let Some(v) = POLICY_CPUS.with(|t| t.borrow().as_ref().filter(|(at, _)| at.elapsed() < TOPO_TTL).map(|(_, v)| v.clone())) {
        return v;
    }
    let v: Vec<(PathBuf, Vec<usize>)> = policies().into_iter().map(|p| {
        let cpus = read(&p.join("related_cpus")).map(|s| s.split_whitespace().filter_map(|c| c.parse().ok()).collect::<Vec<usize>>())
            .unwrap_or_default();
        (p, cpus)
    }).collect();
    POLICY_CPUS.with(|t| *t.borrow_mut() = Some((std::time::Instant::now(), v.clone())));
    v
}

/// Intel hybrid core classes from the perf PMU nodes (cpu_core / cpu_atom).
/// Lists are as the kernel reports them (all present CPUs of that class).
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Hybrid { pub pcores: Vec<usize>, pub ecores: Vec<usize> }

pub fn hybrid() -> Option<Hybrid> {
    let list = |n: &str| read(&Path::new("/sys/devices").join(n).join("cpus")).map(|s| cpu_list(&s)).unwrap_or_default();
    let (p, e) = (list("cpu_core"), list("cpu_atom"));
    (!p.is_empty() && !e.is_empty()).then_some(Hybrid { pcores: p, ecores: e })
}

fn core_type_cpus(ct: CoreType) -> Vec<usize> {
    hybrid().map(|h| match ct { CoreType::P => h.pcores, CoreType::E => h.ecores }).unwrap_or_default()
}

/// A hybrid core class as a Ccx-shaped CPU group (online CPUs only), for the
/// same affinity / workqueue / IRQ / park role machinery the CCDs use.
fn hybrid_group(ct: CoreType) -> Option<Ccx> {
    let online = online_cpus();
    let cpus: Vec<usize> = core_type_cpus(ct).into_iter().filter(|c| online.is_empty() || online.contains(c)).collect();
    if cpus.is_empty() { return None; }
    let max_khz = cpus.iter().map(|&c| cpu_max_khz(c)).max().unwrap_or(0);
    let l3_kib = cpus.first().and_then(|c| read(&Path::new(CPU_DIR).join(format!("cpu{c}/cache/index3/size")))).map_or(0, |s| size_kib(&s));
    Some(Ccx { index: if ct == CoreType::P { 0 } else { 1 }, cpus, l3_kib, max_khz })
}

/// More than one steerable CPU domain: 2+ CCDs, or a hybrid P/E split.
fn has_domains() -> bool { ccx_groups().len() > 1 || hybrid().is_some() }

pub fn x3d_mode_path() -> Option<PathBuf> {
    std::fs::read_dir(X3D_DRIVER_DIR).ok()?.flatten()
        .map(|e| e.path().join("amd_x3d_mode"))
        .find(|p| p.is_file())
        .and_then(|p| canonical_in_sysfs(&p))
}

pub fn cstate_names() -> Vec<String> {
    numbered(&Path::new(CPU_DIR).join("cpu0/cpuidle"), "state").into_iter()
        .map(|(i, p)| read(&p.join("name")).unwrap_or_else(|| format!("state{i}")))
        .collect()
}

/// `cpu.cstate_max` = `value` leaves only the POLL pseudo-state (no real idle state: every idle CPU
/// spins). Calibration and autotune never test or pick it; it stays selectable by hand.
pub fn poll_only_cstate<S: AsRef<str>>(names: &[S], value: &str) -> bool {
    value.trim().parse::<usize>().is_ok_and(|i| i < names.len() && names[..=i].iter().all(|n| n.as_ref().eq_ignore_ascii_case("POLL")))
}

pub fn debugfs_mounted() -> bool {
    std::fs::read_to_string("/proc/self/mounts")
        .map(|m| m.lines().any(|l| l.split_whitespace().nth(1) == Some(DEBUGFS)))
        .unwrap_or(false)
}

/// World-readable copy of the live values that only root can read (debugfs, 0600 module parameters), written by root
/// (tune-helper) after every privileged operation. debugfs itself stays 0700:
/// unprivileged callers read this file instead, so nothing is opened up.
pub const DEBUGFS_SNAPSHOT: &str = "/run/centurion/debugfs.json";

/// Where root's copy keeps the option list of a row whose file only root can read.
fn options_key(t: &Tunable) -> String { format!("{}#options", t.key) }

/// Root only. Atomic (temp + rename), mode 0644, in a root-owned 0755 directory.
fn save_debugfs_snapshot() -> Result<(), String> {
    if unsafe { libc::geteuid() } != 0 { return Err("debugfs snapshot requires root".into()); }
    let mut m = Map::new();
    let mounted = debugfs_mounted();
    for t in TUNABLES.iter().filter(|t| (t.root_only || (t.debugfs && mounted)) && vendor_ok(t)) {
        let fs = files(t);
        // A present but unreadable field is not an absent kernel capability.
        if !fs.is_empty() { m.insert(t.key.to_owned(), current_with(t,&fs).map(Value::String).unwrap_or(Value::Null)); }
        if let (Options::BracketedOr(_), Some(raw)) = (t.options, fs.first().and_then(|f| read(f))) {
            m.insert(options_key(t), json!(parse_bracketed(&raw).1.join(" ")));
        }
    }
    if find("cpu.boost").is_some_and(|t| turbo_off_in_firmware(&files(t))) { m.insert(TURBO_OFF.into(), json!(true)); }
    crate::secure_dir("/run/centurion")?;
    crate::write_root_file(DEBUGFS_SNAPSHOT, Value::Object(m).to_string().as_bytes())
}
pub fn write_debugfs_snapshot() -> Result<(), String> {
    if unsafe { libc::geteuid() } != 0 { return Ok(()); }
    ensure_debugfs();
    save_debugfs_snapshot()
}

/// Read-only refresh does not mount debugfs; atomically replaces stale values if unmounted.
pub fn refresh_debugfs_snapshot() -> Value {
    let mounted = debugfs_mounted();
    match save_debugfs_snapshot() {
        Ok(()) => json!({"ok":true,"mounted":mounted}),
        Err(e) => json!({"ok":false,"mounted":mounted,"error":e}),
    }
}

/// Read the root-owned snapshot once per describe, rather than once per row.
fn root_snapshot() -> Option<Map<String, Value>> {
    use std::os::unix::fs::MetadataExt;
    let md = std::fs::symlink_metadata(DEBUGFS_SNAPSHOT).ok()?;
    if !md.is_file() || md.uid() != 0 || md.mode() & 0o022 != 0 || md.len() > 1 << 20 { return None; }
    serde_json::from_str(&std::fs::read_to_string(DEBUGFS_SNAPSHOT).ok()?).ok()
}

/// The snapshot for debugfs rows: worth nothing once debugfs is gone.
fn debugfs_snapshot() -> Option<Map<String, Value>> { if debugfs_mounted() { root_snapshot() } else { None } }

/// Mounts debugfs if needed (root only). Never fails the request.
pub fn ensure_debugfs() -> bool {
    if debugfs_mounted() { return true; }
    let src = std::ffi::CString::new("debugfs").unwrap();
    let dst = std::ffi::CString::new(DEBUGFS).unwrap();
    unsafe { libc::mount(src.as_ptr(), dst.as_ptr(), src.as_ptr(), 0, std::ptr::null()) == 0 }
}

// ── CPU topology (shared with centurion-gamemode) ──────────────────────────────

/// "0-3,8-11" -> [0,1,2,3,8,9,10,11] (sorted, deduplicated).
pub fn cpu_list(s: &str) -> Vec<usize> {
    let mut v: Vec<usize> = s.split(',').flat_map(|part| {
        let mut it = part.trim().splitn(2, '-');
        let lo: Option<usize> = it.next().and_then(|x| x.parse().ok());
        let hi: Option<usize> = it.next().map_or(lo, |x| x.parse().ok());
        match (lo, hi) { (Some(a), Some(b)) if b >= a && b - a < 4096 => (a..=b).collect(), _ => vec![] }
    }).collect();
    v.sort_unstable();
    v.dedup();
    v
}

/// [0,1,2,3,8] -> "0-3,8"
pub fn fmt_cpu_list(cpus: &[usize]) -> String {
    let mut v = cpus.to_vec();
    v.sort_unstable();
    v.dedup();
    let mut out: Vec<String> = Vec::new();
    let mut i = 0;
    while i < v.len() {
        let mut j = i;
        while j + 1 < v.len() && v[j + 1] == v[j] + 1 { j += 1; }
        out.push(if i == j { v[i].to_string() } else { format!("{}-{}", v[i], v[j]) });
        i = j + 1;
    }
    out.join(",")
}

/// Kernel bitmap text: 32-bit hex words, most significant first, comma separated.
pub fn cpumask_hex(cpus: &[usize]) -> String {
    let n = cpus.iter().copied().max().map_or(1, |m| m / 32 + 1);
    let mut words = vec![0u32; n];
    for &c in cpus { words[c / 32] |= 1 << (c % 32); }
    words.iter().rev().enumerate()
        .map(|(i, w)| if i == 0 { format!("{w:x}") } else { format!("{w:08x}") })
        .collect::<Vec<_>>().join(",")
}

pub fn parse_cpumask(s: &str) -> Vec<usize> {
    let hex: String = s.trim().chars().filter(|c| *c != ',').collect();
    let mut out = Vec::new();
    for (i, ch) in hex.chars().rev().enumerate() {
        let Some(d) = ch.to_digit(16) else { return vec![] };
        for b in 0..4 { if d & (1 << b) != 0 { out.push(i * 4 + b as usize); } }
    }
    out.sort_unstable();
    out
}

pub fn size_kib(s: &str) -> u64 {
    let (n, mul) = match s.chars().last() { Some('K') => (&s[..s.len() - 1], 1), Some('M') => (&s[..s.len() - 1], 1024), _ => (s, 1) };
    n.parse::<u64>().unwrap_or(0).saturating_mul(mul)
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Ccx { pub index: usize, pub cpus: Vec<usize>, pub l3_kib: u64, pub max_khz: u64 }

/// Short-lived cache of [`ccx_groups`]. One `describe` asks for the topology
/// dozens of times (files/options/current of every per-CCD, affinity, IRQ
/// and park row), each a walk over ~5 sysfs files per CPU. The cache lives
/// for a fraction of a second and is dropped by every CPU hot-plug write, so
/// long-running callers (centurion-gamemode polling for SMT/CCD parking to settle)
/// still see the live topology.
const TOPO_TTL: std::time::Duration = std::time::Duration::from_millis(250);
type PolicyCpuCache = (std::time::Instant, Vec<(PathBuf, Vec<usize>)>);
thread_local! {
    static TOPO: std::cell::RefCell<Option<(std::time::Instant, Vec<Ccx>)>> = const { std::cell::RefCell::new(None) };
    static POLICIES: std::cell::RefCell<Option<(std::time::Instant, Vec<PathBuf>)>> = const { std::cell::RefCell::new(None) };
    static POLICY_CPUS: std::cell::RefCell<Option<PolicyCpuCache>> = const { std::cell::RefCell::new(None) };
}

/// Forget the cached topology (after writing cpu*/online or smt/control).
pub fn invalidate_topology() {
    TOPO.with(|t| *t.borrow_mut() = None);
    POLICIES.with(|t| *t.borrow_mut() = None);
    POLICY_CPUS.with(|t| *t.borrow_mut() = None);
}

/// L3 domains of the online CPUs, sorted by first CPU. A parked CCD has no
/// online CPU and does not appear.
pub fn ccx_groups() -> Vec<Ccx> {
    if let Some(g) = TOPO.with(|t| t.borrow().as_ref().filter(|(at, _)| at.elapsed() < TOPO_TTL).map(|(_, g)| g.clone())) {
        return g;
    }
    let g = ccx_groups_uncached();
    TOPO.with(|t| *t.borrow_mut() = Some((std::time::Instant::now(), g.clone())));
    g
}

fn ccx_groups_uncached() -> Vec<Ccx> {
    // Built from online CPUs only, and groups whose L3 lists overlap are merged.
    // Deduplicating by the raw shared_cpu_list string is not enough: while SMT
    // or CCD parking hot-plugs CPUs, one CPU can still report "0-7,16-23" and
    // the next "0-7" for the same L3 — two "CCDs" with the same cache size, so
    // resolve_ccd("cache") saw a tie and the game ran unpinned on every CPU.
    let online = online_cpus();
    let is_online = |c: &usize| online.is_empty() || online.contains(c);
    let mut l3 = Vec::new();
    for (n, d) in cpus() {
        if !is_online(&(n as usize)) { continue; }
        let idx = d.join("cache/index3");
        if read(&idx.join("level")).as_deref() != Some("3") { continue; }
        let Some(list) = read(&idx.join("shared_cpu_list")) else { continue };
        l3.push((n as usize, cpu_list(&list), read(&idx.join("size")).map_or(0, |s| size_kib(&s))));
    }
    let mut out = group_l3(l3, &online);
    for g in &mut out {
        g.max_khz = g.cpus.iter().map(|&c| cpu_max_khz(c)).max().unwrap_or(0);
    }
    // CCD order = L3 cache id (the die order the SMU's Curve Optimizer slots follow), the rule the
    // Ryzen tab uses. First-CPU order only when an id is unreadable. The two used to be separate
    // rules -- GUI by id, here by first CPU -- so "CCD0" could mean different dies on a machine
    // where the orders differ.
    let l3_id = |g: &Ccx| g.cpus.iter()
        .find_map(|c| read(&Path::new(CPU_DIR).join(format!("cpu{c}/cache/index3/id"))).and_then(|s| s.parse::<u64>().ok()));
    let ids: Vec<Option<u64>> = out.iter().map(l3_id).collect();
    if ids.iter().all(Option::is_some) && ids.iter().collect::<std::collections::BTreeSet<_>>().len() == ids.len() {
        let mut keyed: Vec<(u64, Ccx)> = ids.into_iter().flatten().zip(out).collect();
        keyed.sort_by_key(|(id, _)| *id);
        out = keyed.into_iter().map(|(_, g)| g).collect();
    } else {
        out.sort_by_key(|g| g.cpus.first().copied().unwrap_or(0));
    }
    for (i, g) in out.iter_mut().enumerate() { g.index = i; }
    out
}

/// Number of CCDs the SMU addresses: the online L3 domains plus a CCD parked by CCD parking (it has
/// no online CPU, so [`ccx_groups`] does not list it). Same count as the Ryzen tab's grid.
pub fn ccd_count() -> usize {
    ccx_groups().len() + usize::from(parked_record().is_some())
}
/// (cpu, its L3 shared_cpu_list, L3 KiB) per online CPU -> merged L3 domains.
fn group_l3(entries: Vec<(usize, Vec<usize>, u64)>, online: &[usize]) -> Vec<Ccx> {
    let mut out: Vec<Ccx> = Vec::new();
    for (n, list, l3_kib) in entries {
        let mut cpus: Vec<usize> = list.into_iter().filter(|c| online.is_empty() || online.contains(c)).collect();
        if !cpus.contains(&n) { cpus.push(n); }
        // A CPU list can bridge two existing groups only transiently; absorb all it touches.
        let (hit, mut rest): (Vec<Ccx>, Vec<Ccx>) = out.into_iter().partition(|g| g.cpus.iter().any(|c| cpus.contains(c)));
        let mut merged = Ccx { index: 0, cpus, l3_kib, max_khz: 0 };
        for g in hit { merged.cpus.extend(g.cpus); merged.l3_kib = merged.l3_kib.max(g.l3_kib); }
        merged.cpus.sort_unstable();
        merged.cpus.dedup();
        rest.push(merged);
        out = rest;
    }
    out
}

pub fn resolve_ccd(groups: &[Ccx], role: &str) -> Option<Ccx> {
    match role {
        "pcore" => return hybrid_group(CoreType::P),
        "ecore" => return hybrid_group(CoreType::E),
        _ => {}
    }
    if groups.len() < 2 { return None; }
    let pick = match role {
        "cache" => {
            let best = groups.iter().max_by_key(|c| c.l3_kib)?;
            if groups.iter().filter(|c| c.l3_kib == best.l3_kib).count() > 1 { return None; }
            best
        }
        "frequency" => {
            let best = groups.iter().max_by_key(|c| c.max_khz)?;
            let tied: Vec<&Ccx> = groups.iter().filter(|c| c.max_khz == best.max_khz).collect();
            if tied.len() == 1 { best } else {
                // Same advertised max: the non-V-Cache die clocks higher in practice.
                let small = *tied.iter().min_by_key(|c| c.l3_kib)?;
                if tied.iter().filter(|c| c.l3_kib == small.l3_kib).count() > 1 { return None; }
                small
            }
        }
        m => groups.get(m.strip_prefix("ccd")?.parse::<usize>().ok()?)?,
    };
    Some(pick.clone())
}

fn role_options(groups: &[Ccx], park: bool) -> Vec<(String, String)> {
    let usable = |g: &Ccx| !park || !g.cpus.contains(&0);
    // One entry per CCD, named by its role. The old separate "cache" /
    // "frequency" entries duplicated these and re-resolved the role at every
    // apply / read-back; the CCD index is stable, so it is the value now
    // ("cache"/"frequency" are still accepted and mapped, see canonical_ccd).
    let mut v = Vec::new();
    if groups.len() >= 2 {
        let (cache, freq) = (resolve_ccd(groups, "cache").map(|g| g.index), resolve_ccd(groups, "frequency").map(|g| g.index));
        for g in groups.iter().filter(|g| usable(g)) {
            let role = if Some(g.index) == cache { " V-Cache" } else if Some(g.index) == freq { " frequency" } else { "" };
            v.push((format!("ccd{}", g.index), format!("CCD{}{role} ({}, {} MB L3)", g.index, fmt_cpu_list(&g.cpus), g.l3_kib / 1024)));
        }
    }
    for (role, what, ct) in [("pcore", "P-cores", CoreType::P), ("ecore", "E-cores", CoreType::E)] {
        if let Some(g) = hybrid_group(ct).filter(usable) {
            v.push((role.to_owned(), format!("{what} ({})", fmt_cpu_list(&g.cpus))));
        }
    }
    v
}

// ── CCD park record ──────────────────────────────────────────────────────
// Offline CPUs lose their cache/topology directories, so while a CCD is
// parked it cannot be recognised from sysfs any more: the option list shrank
// to "none", the current value read "offline 16-31", and a preset saved or
// loaded in that state silently lost the setting. tune-helper records which
// role it parked; the record counts only while exactly those CPUs are offline.

pub const CCD_PARK_RECORD: &str = "/run/centurion/tune/ccd-park.json";

pub fn offline_cpus() -> Vec<usize> {
    let online = online_cpus();
    present_cpus().into_iter().filter(|c| !online.contains(c)).collect()
}

/// (role, option label) of the parked CCD, if the record matches reality.
fn parked_record() -> Option<(String, String, Vec<usize>)> {
    let v: serde_json::Value = serde_json::from_str(&crate::read_root_file(CCD_PARK_RECORD, 4096)?).ok()?;
    match_park_record(&v, &offline_cpus())
}

/// The record describes the current state only if exactly its CPUs are offline.
fn match_park_record(v: &serde_json::Value, offline: &[usize]) -> Option<(String, String, Vec<usize>)> {
    let cpus: Vec<usize> = v["cpus"].as_array()?.iter().filter_map(|x| x.as_u64().map(|n| n as usize)).collect();
    // Valid while every parked CPU is still offline (SMT may add more offline CPUs).
    if cpus.is_empty() || !cpus.iter().all(|c| offline.contains(c)) { return None; }
    let role = v["role"].as_str()?.to_owned();
    let label = v["label"].as_str().map(str::to_owned).unwrap_or_else(|| format!("park {role}"));
    Some((role, label, cpus))
}

/// Whether a CCD is parked now.
pub fn ccd_parked() -> bool { parked_record().is_some() }

/// Called by tune-helper (root) after a successful park.
pub fn record_ccd_park(role: &str, label: Option<&str>, cpus: &[usize]) -> Result<(), String> {
    if role == "none" {
        let _ = std::fs::remove_file(CCD_PARK_RECORD);
        return Ok(());
    }
    // Only the CPUs this park took offline: with SMT off, offline_cpus() also
    // holds the other CCD's sibling threads, which "none" must not bring back.
    let cpus: Vec<usize> = if cpus.is_empty() { offline_cpus() } else { cpus.to_vec() };
    let body = serde_json::json!({"role": role, "label": label, "cpus": cpus});
    crate::write_root_file(CCD_PARK_RECORD, body.to_string().as_bytes())
}

pub fn possible_cpus() -> Vec<usize> { read(&Path::new(CPU_DIR).join("possible")).map(|s| cpu_list(&s)).unwrap_or_default() }
pub fn present_cpus() -> Vec<usize> { read(&Path::new(CPU_DIR).join("present")).map(|s| cpu_list(&s)).unwrap_or_default() }
pub fn online_cpus() -> Vec<usize> { read(&Path::new(CPU_DIR).join("online")).map(|s| cpu_list(&s)).unwrap_or_default() }

// ── nvidia-powerd guard ──────────────────────────────────────────────────
// nvidia-powerd (Dynamic Boost) walks every CPU's cpuid/cpufreq data and does
// not survive hot-unplugged CPUs ("malformed CPU data" / cpuid_error, NVIDIA
// bug 4782702). Its PMGR control on Blackwell laptops then hangs the GSP as
// soon as a game loads the GPU: Xid 79/119 -> Xid 154 "reboot required".
// So it is stopped before any CPU goes offline and started again once the
// offline set is back to what it was before (SMT/park both count).

pub const POWERD_MARK: &str = "/run/centurion/tune/powerd-paused.json";

fn powerd_pids() -> Vec<i32> {
    std::fs::read_dir("/proc").into_iter().flatten().flatten()
        .filter_map(|e| e.file_name().to_str()?.parse::<i32>().ok())
        .filter(|pid| read(Path::new(&format!("/proc/{pid}/comm"))).as_deref() == Some("nvidia-powerd"))
        .collect()
}

fn powerd_wait(running: bool, ms: u64) -> bool {
    let end = std::time::Instant::now() + std::time::Duration::from_millis(ms);
    loop {
        if powerd_pids().is_empty() != running { return true; }
        if std::time::Instant::now() >= end { return false; }
        std::thread::sleep(std::time::Duration::from_millis(50));
    }
}

/// `systemctl <action> nvidia-powerd` / `rc-service nvidia-powerd <action>`.
fn powerd_service(action: &str) -> bool {
    let bin = |c: &[&str]| c.iter().map(PathBuf::from).find(|p| crate::trusted_path(p));
    let (bin, args) = if Path::new("/run/systemd/system").is_dir() {
        (bin(&["/usr/bin/systemctl", "/bin/systemctl"]), [action, "nvidia-powerd.service"])
    } else if Path::new("/run/openrc").is_dir() {
        (bin(&["/sbin/rc-service", "/usr/sbin/rc-service", "/bin/rc-service", "/usr/bin/rc-service"]), ["nvidia-powerd", action])
    } else { return false };
    bin.and_then(|b| run_tool(&b, &args, std::time::Duration::from_secs(15))).is_some_and(|(ok, _)| ok)
}

// ── irqbalance ─────────────────────────────────────────────────────────────
// A running irqbalance daemon rewrites smp_affinity_list every few seconds and quietly undoes
// irq.affinity. Applying an affinity stops it (marked first, like nvidia-powerd); restoring
// irq.affinity starts it again, but only when we were the ones who stopped it.

pub const IRQBALANCE_MARK: &str = "/run/centurion/tune/irqbalance-paused.json";

/// Pids whose comm is "irqbalance" under a /proc-like `root`.
pub fn irqbalance_pids_in(root: &Path) -> Vec<i32> {
    std::fs::read_dir(root).into_iter().flatten().flatten()
        .filter_map(|e| e.file_name().to_str()?.parse::<i32>().ok())
        .filter(|pid| read(&root.join(pid.to_string()).join("comm")).as_deref() == Some("irqbalance"))
        .collect()
}
pub fn irqbalance_running() -> bool { !irqbalance_pids_in(Path::new("/proc")).is_empty() }

fn irqbalance_wait(running: bool, ms: u64) -> bool {
    let end = std::time::Instant::now() + std::time::Duration::from_millis(ms);
    loop {
        if irqbalance_running() == running { return true; }
        if std::time::Instant::now() >= end { return false; }
        std::thread::sleep(std::time::Duration::from_millis(50));
    }
}

/// Before an IRQ affinity write. Ok(true): it ran and is stopped now (marked); Ok(false): it was not
/// running (no mark: restore will not start it). Err: still running.
pub fn irqbalance_pause() -> Result<bool, String> {
    if !irqbalance_running() { return Ok(false); }
    crate::write_root_file(IRQBALANCE_MARK, json!({"via": "service"}).to_string().as_bytes())?;
    if service_ctl("irqbalance", "stop") && irqbalance_wait(false, 3000) { return Ok(true); }
    let _ = std::fs::remove_file(IRQBALANCE_MARK);
    Err("irqbalance is running and could not be stopped: it will undo the IRQ affinity within seconds".into())
}

/// After irq.affinity is restored (or set back to "all"). Ok(true) = restarted.
pub fn irqbalance_resume() -> Result<bool, String> {
    let marked = crate::read_root_file(IRQBALANCE_MARK, 4096).is_some();
    if !marked || system_stopping() { return Ok(false); }
    resume_marked(irqbalance_running,
        || if service_ctl("irqbalance", "start") && irqbalance_wait(true, 3000) { Ok(()) } else { Err("irqbalance service did not start again".into()) },
        || { let _ = std::fs::remove_file(IRQBALANCE_MARK); })
}

/// Restart of a daemon we stopped (its mark present). The mark goes only once the daemon is seen running,
/// either already (started by someone else, or a late start of ours: never a second copy) or after `start`
/// succeeded. A failed start keeps the mark, so the next restore retries.
fn resume_marked(running: impl Fn() -> bool, start: impl FnOnce() -> Result<(), String>, clear: impl FnOnce()) -> Result<bool, String> {
    if running() { clear(); return Ok(false); }
    start()?;
    clear();
    Ok(true)
}

/// `systemctl <action> <name>.service` / `rc-service <name> <action>` (name must be a plain daemon name).
// ── per-task EEVDF slice ────────────────────────────────────────────────
// Since 6.12 sched_setattr()'s sched_runtime is a slice request for a normal (fair) task, clamped by the
// kernel to 100 µs..100 ms; 0 = back to the default slice. Inherited by new threads, fork and exec.
#[repr(C)]
#[derive(Default)]
struct SchedAttr { size: u32, policy: u32, flags: u64, nice: i32, priority: u32, runtime: u64, deadline: u64, period: u64, util_min: u32, util_max: u32 }

/// Slice of the calling thread in ns (the kernel reports the default slice when none was requested).
pub fn thread_slice_ns() -> std::io::Result<u64> {
    let mut a = SchedAttr::default();
    let r = unsafe { libc::syscall(libc::SYS_sched_getattr, 0, &mut a as *mut SchedAttr, std::mem::size_of::<SchedAttr>() as u32, 0u32) };
    if r != 0 { return Err(std::io::Error::last_os_error()); }
    Ok(a.runtime)
}

/// Requests a `us` µs slice for the calling thread (0 = default), keeping its policy and nice.
/// Only for SCHED_OTHER / SCHED_BATCH: a real-time thread is left alone.
pub fn set_thread_slice_us(us: u64) -> std::io::Result<()> {
    let mut a = SchedAttr::default();
    let size = std::mem::size_of::<SchedAttr>() as u32;
    if unsafe { libc::syscall(libc::SYS_sched_getattr, 0, &mut a as *mut SchedAttr, size, 0u32) } != 0 { return Err(std::io::Error::last_os_error()); }
    if a.policy != libc::SCHED_OTHER as u32 && a.policy != libc::SCHED_BATCH as u32 {
        return Err(std::io::Error::new(std::io::ErrorKind::Unsupported, "not a fair-class thread"));
    }
    a.size = size;
    a.flags = 0;
    a.runtime = us.saturating_mul(1000);
    if unsafe { libc::syscall(libc::SYS_sched_setattr, 0, &a as *const SchedAttr, 0u32) } != 0 { return Err(std::io::Error::last_os_error()); }
    Ok(())
}

/// The slice request means something: EEVDF (6.12+) is the scheduler, not sched_ext or Project C.
pub fn slice_supported() -> bool {
    kernel_version() >= (6, 12) && !Path::new("/proc/sys/kernel/yield_type").exists()
        && !crate::scx::active()
}

/// (major, minor) of the running kernel.
pub fn kernel_version() -> (u32, u32) {
    let rel = read(Path::new("/proc/sys/kernel/osrelease")).unwrap_or_default();
    let mut it = rel.split(|c: char| !c.is_ascii_digit()).filter_map(|x| x.parse::<u32>().ok());
    (it.next().unwrap_or(0), it.next().unwrap_or(0))
}

// ── zram recompression ──────────────────────────────────────────────────
// The secondary algorithm (recomp_algorithm) can only be set before a zram device is initialised (the
// kernel answers EBUSY afterwards): that is boot configuration (zram-generator / zram-init), not a knob.
// What can run live is marking every stored page idle and later recompressing the pages still idle.

/// Pages recompressed per device and game (64 MiB of 4 KiB pages): bounds the CPU time spent.
pub const ZRAM_RECOMPRESS_MAX_PAGES: u64 = 16_384;

/// zram devices in use (disksize > 0) with a recompression algorithm configured, under a /sys/block-like `root`.
pub fn zram_recomp_devs(root: &Path) -> Vec<PathBuf> {
    let mut v: Vec<PathBuf> = std::fs::read_dir(root).into_iter().flatten().flatten()
        .filter(|e| e.file_name().to_string_lossy().starts_with("zram"))
        .map(|e| e.path())
        .filter(|d| read(&d.join("disksize")).is_some_and(|s| s != "0"))
        .filter(|d| read(&d.join("recomp_algorithm")).is_some_and(|s| !s.is_empty()))
        .collect();
    v.sort();
    v
}

/// "mark_idle": every stored page becomes idle; "recompress": the pages nobody touched since then are
/// recompressed with the secondary algorithm (bounded). Returns how many devices took the write.
pub fn zram_action(action: &str) -> Result<usize, String> {
    let (file, data) = match action {
        "mark_idle" => ("idle", "all".to_owned()),
        "recompress" => ("recompress", format!("type=idle max_pages={ZRAM_RECOMPRESS_MAX_PAGES}")),
        _ => return Err("action must be mark_idle or recompress".into()),
    };
    let devs = zram_recomp_devs(Path::new("/sys/block"));
    if devs.is_empty() { return Err("no zram device with a recompression algorithm (set one in the boot zram configuration)".into()); }
    let errs: Vec<String> = devs.iter().filter_map(|d| write_checked(&d.join(file), &data).err()).collect();
    if errs.len() == devs.len() { Err(errs.join("; ")) } else { Ok(devs.len() - errs.len()) }
}

pub fn service_ctl(name: &str, action: &str) -> bool {
    if !name.bytes().all(|b| b.is_ascii_alphanumeric() || b == b'-') || !matches!(action, "start" | "stop") { return false; }
    let bin = |c: &[&str]| c.iter().map(PathBuf::from).find(|p| crate::trusted_path(p));
    let unit = format!("{name}.service");
    let t = std::time::Duration::from_secs(15);
    if Path::new("/run/systemd/system").is_dir() {
        bin(&["/usr/bin/systemctl", "/bin/systemctl"]).and_then(|b| run_tool(&b, &[action, &unit], t)).is_some_and(|(ok, _)| ok)
    } else if Path::new("/run/openrc").is_dir() {
        bin(&["/sbin/rc-service", "/usr/sbin/rc-service", "/bin/rc-service", "/usr/bin/rc-service"]).and_then(|b| run_tool(&b, &[name, action], t)).is_some_and(|(ok, _)| ok)
    } else { false }
}

/// Adds / removes a service from the boot (`rc-update add|del <name> default` /
/// `systemctl enable|disable <name>.service`). Already in the wanted state counts as success.
pub fn service_boot(name: &str, on: bool) -> bool {
    if !name.bytes().all(|b| b.is_ascii_alphanumeric() || b == b'-') { return false; }
    let bin = |c: &[&str]| c.iter().map(PathBuf::from).find(|p| crate::trusted_path(p));
    let unit = format!("{name}.service");
    let t = std::time::Duration::from_secs(15);
    if Path::new("/run/systemd/system").is_dir() {
        bin(&["/usr/bin/systemctl", "/bin/systemctl"]).and_then(|b| run_tool(&b, &[if on { "enable" } else { "disable" }, &unit], t)).is_some_and(|(ok, _)| ok)
    } else if Path::new("/run/openrc").is_dir() {
        let linked = Path::new("/etc/runlevels/default").join(name).exists();
        if linked == on { return true; }
        bin(&["/sbin/rc-update", "/usr/sbin/rc-update", "/bin/rc-update", "/usr/bin/rc-update"])
            .and_then(|b| run_tool(&b, &[if on { "add" } else { "del" }, name, "default"], t)).is_some_and(|(ok, _)| ok)
    } else { false }
}

/// True for a hot-plug write that takes CPUs offline (park "0", SMT "off").
pub fn offlines_cpus(key: &str, data: &str) -> bool {
    is_hotplug(key) && matches!(data, "0" | "off" | "forceoff")
}

/// Shutdown/reboot in progress: never (re)start a daemon then.
fn system_stopping() -> bool {
    if let Some(l) = read(Path::new("/run/openrc/softlevel")) { return l == "shutdown" || l == "reboot"; }
    if Path::new("/run/systemd/system").is_dir() {
        let bin = ["/usr/bin/systemctl", "/bin/systemctl"].iter().map(PathBuf::from).find(|p| crate::trusted_path(p));
        return bin.and_then(|b| run_tool(&b, &["is-system-running"], std::time::Duration::from_secs(5)))
            .is_some_and(|(_, out)| out.trim() == "stopping");
    }
    false
}

fn powerd_mark(exe: &str, via: &str, offline: &[usize]) -> Result<(), String> {
    crate::write_root_file(POWERD_MARK, json!({"exe": exe, "via": via, "offline": offline}).to_string().as_bytes())
}

/// Call before writes that take CPUs offline. Ok(true): it was running and is
/// stopped now. Err: still running, the caller must not offline anything.
pub fn powerd_pause() -> Result<bool, String> {
    let pids = powerd_pids();
    if pids.is_empty() { return Ok(false); }
    let exe = std::fs::read_link(format!("/proc/{}/exe", pids[0])).map(|p| p.display().to_string()).unwrap_or_default();
    let offline = offline_cpus();
    // Marked before it is touched: a powerd stopped without a mark would never come back.
    powerd_mark(&exe, "exe", &offline)?;
    // Service first, so a supervisor does not respawn it; plain signals otherwise.
    if powerd_service("stop") && powerd_wait(false, 3000) {
        powerd_mark(&exe, "service", &offline)?;
        return Ok(true);
    }
    for pid in powerd_pids() { unsafe { libc::kill(pid, libc::SIGTERM); } }
    if powerd_wait(false, 3000) { return Ok(true); }
    for pid in powerd_pids() { unsafe { libc::kill(pid, libc::SIGKILL); } }
    if powerd_wait(false, 2000) { return Ok(true); }
    let _ = std::fs::remove_file(POWERD_MARK);
    Err("nvidia-powerd could not be stopped".into())
}

/// Call after hot-plug writes. Restarts nvidia-powerd once no CPU beyond the
/// ones already offline at pause time is offline. Ok(true) = restarted.
pub fn powerd_resume() -> Result<bool, String> {
    let Some(v) = crate::read_root_file(POWERD_MARK, 4096).and_then(|s| serde_json::from_str::<Value>(&s).ok()) else { return Ok(false) };
    let before: Vec<usize> = v["offline"].as_array().map(|a| a.iter().filter_map(|x| x.as_u64().map(|n| n as usize)).collect()).unwrap_or_default();
    if !offline_cpus().iter().all(|c| before.contains(c)) || system_stopping() { return Ok(false); }
    let clear = || { let _ = std::fs::remove_file(POWERD_MARK); };
    if v["via"] == "service" {
        return resume_marked(|| !powerd_pids().is_empty(),
            || if powerd_service("start") && powerd_wait(true, 3000) { Ok(()) } else { Err("nvidia-powerd service did not start again".into()) },
            clear);
    }
    // Not started by a service manager we know: relaunch the same binary, detached.
    let exe = PathBuf::from(v["exe"].as_str().unwrap_or(""));
    if powerd_pids().is_empty() && (!exe.is_absolute() || !crate::trusted_path(&exe)) {
        // No retry can succeed: drop the mark with the error.
        clear();
        return Err("nvidia-powerd could not be restarted (untrusted or unknown binary)".into());
    }
    resume_marked(|| !powerd_pids().is_empty(), || {
        use std::os::unix::process::CommandExt;
        let mut cmd = std::process::Command::new(&exe);
        cmd.env_clear().env("PATH", "/usr/sbin:/usr/bin:/sbin:/bin").current_dir("/")
            .stdin(std::process::Stdio::null()).stdout(std::process::Stdio::null()).stderr(std::process::Stdio::null());
        unsafe { cmd.pre_exec(|| { libc::setsid(); Ok(()) }); }
        cmd.spawn().map_err(|e| format!("nvidia-powerd: {e}"))?;
        if powerd_wait(true, 3000) { Ok(()) } else { Err("nvidia-powerd was started but is not running yet".into()) }
    }, clear)
}

/// Legacy role names ("cache"/"frequency", older presets and park records)
/// mapped onto the CCD index they resolve to here; anything else unchanged.
pub fn canonical_ccd(v: &str) -> String {
    if v == "cache" || v == "frequency" {
        if let Some(g) = resolve_ccd(&ccx_groups(), v) { return format!("ccd{}", g.index); }
    }
    v.to_owned()
}

/// Which role option describes this CPU set, if any.
fn role_matching(groups: &[Ccx], set: &[usize]) -> Option<String> {
    if groups.len() >= 2 {
        if let Some(g) = groups.iter().find(|g| g.cpus == set) { return Some(format!("ccd{}", g.index)); }
    }
    for role in ["pcore", "ecore"] {
        if resolve_ccd(groups, role).is_some_and(|g| g.cpus == set) { return Some(role.into()); }
    }
    groups.iter().find(|g| g.cpus == set).map(|g| format!("ccd{}", g.index))
}

// ── PCI latency timer ────────────────────────────────────────────────────

const PCI_DEVICES: &str = "/sys/bus/pci/devices";
const PCI_LATENCY_OFFSET: u64 = 0x0D;

/// The real directory of every PCI function.
fn pci_devices() -> Vec<PathBuf> {
    resolved(|r| r.pci.clone(), |r, v| r.pci = Some(v), || std::fs::read_dir(PCI_DEVICES).into_iter().flatten().flatten()
        .filter_map(|e| std::fs::canonicalize(e.path()).ok())
        .filter(|p| p.starts_with("/sys/devices"))
        .collect())
}

/// PCI devices whose config space / ASPM / power state must not be written by a
/// tuning knob: every display controller, the other functions of its slot (HDA,
/// USB-C) and every bridge above them. On a laptop whose dGPU is cut off (iGPU
/// only, firmware-disabled) or runtime-suspended, a config write resumes the
/// device through ACPI and the writing process can sit in D state for good.
fn gpu_tree() -> Vec<PathBuf> { resolved(|r| r.gpu_tree.clone(), |r, v| r.gpu_tree = Some(v), find_gpu_tree) }

fn find_gpu_tree() -> Vec<PathBuf> {
    let devs = pci_devices();
    let display: Vec<&PathBuf> = devs.iter().filter(|d| read(&d.join("class")).is_some_and(|c| c.starts_with("0x03"))).collect();
    let slot = |d: &Path| d.file_name().map(|n| n.to_string_lossy().rsplit_once('.').map_or(String::new(), |x| x.0.to_owned()));
    let slots: Vec<Option<String>> = display.iter().map(|d| slot(d)).collect();
    devs.iter()
        .filter(|d| slots.contains(&slot(d)) || display.iter().any(|g| g.starts_with(d.as_path())))
        .cloned().collect()
}

/// True if a write to a file inside `dev` may wake a sleeping device: the device
/// (or, for a bridge attribute, the device itself) is not fully active.
fn pci_unsafe_to_touch(file: &Path, tree: &[PathBuf], need_active: bool) -> bool {
    let Some(mut dev) = file.parent() else { return true };
    // <dev>/link/l1_aspm and <dev>/power/control belong to <dev>; <dev>/config is <dev>'s own.
    if dev.file_name().is_some_and(|n| n == "link" || n == "power") { dev = dev.parent().unwrap_or(dev); }
    if tree.iter().any(|t| t == dev) { return true; }
    need_active && read(&dev.join("power/runtime_status")).as_deref() != Some("active")
}

fn pci_config_files() -> Vec<PathBuf> {
    let mut v: Vec<PathBuf> = std::fs::read_dir(PCI_DEVICES).into_iter().flatten().flatten()
        .filter_map(|e| canonical_in_sysfs(&e.path().join("config")))
        .filter(|p| is_pci_config(p))
        .collect();
    v.sort();
    v
}

/// Config files a *write* may touch (see gpu_tree).
fn pci_config_files_writable() -> Vec<PathBuf> {
    let tree = gpu_tree();
    pci_config_files().into_iter().filter(|p| !pci_unsafe_to_touch(p, &tree, true)).collect()
}

fn is_pci_config(p: &Path) -> bool {
    p.file_name().is_some_and(|n| n == "config") && p.starts_with("/sys/devices")
        && p.parent().is_some_and(|d| d.join("vendor").is_file() && d.join("class").is_file())
}

/// A runtime-suspended function (D3hot/D3cold: the dGPU, its audio function,
/// an idle NVMe/Wi-Fi) must not be read for the status display: sysfs config
/// reads go through pci_config_pm_runtime_get(), which resumes a D3cold device
/// and its parent bridge — the 4 s describe poll kept the RTX dGPU from ever
/// staying asleep while the Optimizations tab was open.
fn pci_latency_read(cfg: &Path) -> Option<u8> {
    use std::os::unix::fs::FileExt;
    let f = std::fs::File::open(cfg).ok()?;
    let mut b = [0u8; 1];
    (f.read_at(&mut b, PCI_LATENCY_OFFSET).ok()? == 1).then_some(b[0])
}

fn pci_latency_target(cfg: &Path) -> u8 {
    let class = cfg.parent().and_then(|d| read(&d.join("class"))).unwrap_or_default();
    if class.starts_with("0x0600") { 0x00 } else if class.starts_with("0x0604") { 0x80 } else { 0x20 }
}

// ── discovery for the other targets ──────────────────────────────────────

pub fn block_devs() -> Vec<PathBuf> {
    let mut v: Vec<PathBuf> = std::fs::read_dir("/sys/block").into_iter().flatten().flatten()
        .filter(|e| {
            let n = e.file_name().to_string_lossy().into_owned();
            ["nvme", "sd", "mmcblk", "vd"].iter().any(|p| n.starts_with(p))
        })
        .map(|e| e.path())
        .collect();
    v.sort();
    v
}

fn amdgpu_dpm_files() -> Vec<PathBuf> {
    let mut v: Vec<PathBuf> = numbered(Path::new("/sys/class/drm"), "card").into_iter()
        .map(|(_, p)| p.join("device"))
        .filter(|d| read(&d.join("vendor")).as_deref() == Some("0x1002"))
        .map(|d| d.join("power_dpm_force_performance_level"))
        .filter(|p| p.is_file())
        .filter_map(|p| canonical_in_sysfs(&p))
        .collect();
    v.sort();
    v.dedup();
    v
}

fn uncore_files(f: &str) -> Vec<PathBuf> {
    let mut v: Vec<PathBuf> = std::fs::read_dir(Path::new(CPU_DIR).join("intel_uncore_frequency")).into_iter().flatten().flatten()
        .map(|e| e.path().join(f))
        .filter(|p| p.is_file())
        .collect();
    v.sort();
    v
}

const WATCHDOG_CPUMASK: &str = "/proc/sys/kernel/watchdog_cpumask";
const POWERCAP: &str = "/sys/class/powercap";

/// Package-domain constraint_N_power_limit_uw files whose constraint_N_name is `name`.
fn rapl_files(name: &str) -> Vec<PathBuf> {
    let mut v = Vec::new();
    for e in std::fs::read_dir(POWERCAP).into_iter().flatten().flatten() {
        let n = e.file_name().to_string_lossy().into_owned();
        let top = (n.starts_with("intel-rapl:") || n.starts_with("intel-rapl-mmio:")) && n.matches(':').count() == 1;
        if !top || !read(&e.path().join("name")).is_some_and(|x| x.starts_with("package")) { continue; }
        for i in 0..8 {
            if read(&e.path().join(format!("constraint_{i}_name"))).as_deref() == Some(name) {
                let f = e.path().join(format!("constraint_{i}_power_limit_uw"));
                if f.is_file() { if let Some(c) = canonical_in_sysfs(&f) { v.push(c); } }
            }
        }
    }
    v.sort();
    v.dedup();
    v
}

fn tcc_files() -> Vec<PathBuf> {
    numbered(Path::new("/sys/class/thermal"), "cooling_device").into_iter()
        .filter(|(_, d)| read(&d.join("type")).as_deref() == Some("TCC Offset"))
        .map(|(_, d)| d.join("cur_state"))
        .filter(|p| p.is_file())
        .filter_map(|p| canonical_in_sysfs(&p))
        .collect()
}

fn intel_gt_files(i915: &str, xe: &str) -> Vec<PathBuf> {
    let mut v = Vec::new();
    for (_, card) in numbered(Path::new("/sys/class/drm"), "card") {
        if read(&card.join("device/vendor")).as_deref() != Some("0x8086") { continue; }
        for (_, gt) in numbered(&card.join("gt"), "gt") { v.push(gt.join(i915)); }
        if !xe.is_empty() {
            for (_, tile) in numbered(&card.join("device"), "tile") {
                for (_, gt) in numbered(&tile, "gt") { v.push(gt.join("freq0").join(xe)); }
            }
        }
    }
    let mut v: Vec<PathBuf> = v.into_iter().filter(|p| p.is_file()).filter_map(|p| canonical_in_sysfs(&p)).collect();
    v.sort();
    v.dedup();
    v
}

/// A kernel module is usable: loaded, built in, or present as a loadable
/// module for the running kernel (writing the sysctl autoloads it).
pub fn kmod_available(module: &str, subdir: &str) -> bool {
    if Path::new("/sys/module").join(module).exists() { return true; }
    let mut u: libc::utsname = unsafe { std::mem::zeroed() };
    if unsafe { libc::uname(&mut u) } != 0 { return false; }
    let rel = unsafe { std::ffi::CStr::from_ptr(u.release.as_ptr()) }.to_string_lossy().into_owned();
    let base = Path::new("/lib/modules").join(rel);
    let ko = format!("{module}.ko");
    if std::fs::read_to_string(base.join("modules.builtin")).is_ok_and(|b| b.lines().any(|l| l.ends_with(&format!("/{ko}")))) {
        return true;
    }
    std::fs::read_dir(base.join("kernel").join(subdir)).into_iter().flatten().flatten()
        .any(|e| e.file_name().to_string_lossy().starts_with(&ko))  // .ko, .ko.xz, .ko.zst
}

/// intel_pstate/no_turbo is the inverse of "boost".
/// no_turbo speaks the opposite of "boost", rfkill `soft` the opposite of "radio on".
fn inverted(f: &Path) -> bool { f.file_name().is_some_and(|n| n == "no_turbo" || n == "soft") }

fn irq_files() -> Vec<PathBuf> {
    numbered(Path::new("/proc/irq"), "").into_iter()
        .map(|(_, p)| p.join("smp_affinity_list"))
        .filter(|p| p.is_file())
        .collect()
}

/// IRQs the kernel refused to move since boot, each with its handlers' names (a number can be given to another device).
const IRQ_HELD: &str = "/run/centurion/tune/irq-held.json";

/// The handlers of an IRQ: /proc/irq/<n>/<name>/.
fn irq_handlers(dir: &Path) -> String {
    let mut names: Vec<String> = std::fs::read_dir(dir).into_iter().flatten().flatten()
        .filter(|e| e.file_type().is_ok_and(|t| t.is_dir()))
        .map(|e| e.file_name().to_string_lossy().into_owned()).collect();
    names.sort();
    names.join(",")
}

/// Every handler is an I/O queue of an NVMe drive ("nvme0q5"; q0 is the control queue).
fn nvme_queue_irq(handlers: &str) -> bool {
    !handlers.is_empty() && handlers.split(',').all(|h| h.strip_prefix("nvme").and_then(|r| r.split_once('q'))
        .is_some_and(|(c, q)| !c.is_empty() && c.bytes().all(|b| b.is_ascii_digit()) && q.parse::<u32>().is_ok_and(|q| q > 0)))
}

/// The IRQs that can be moved, and how many the kernel places itself (managed queue interrupts, per-CPU ones). Those keep
/// reading "all CPUs" or their own core whatever is written: counted in, a row could never show the value it was given.
/// Recent kernels leave the write permission off their files. On older ones the disk queues go by name and the others
/// by what they answered to the first write.
fn movable_irqs(all: Vec<PathBuf>, held: &Value) -> (Vec<PathBuf>, usize) {
    use std::os::unix::fs::PermissionsExt;
    let n = all.len();
    let free: Vec<PathBuf> = all.into_iter().filter(|p| {
        if !std::fs::metadata(p).is_ok_and(|m| m.permissions().mode() & 0o200 != 0) { return false; }
        let Some(dir) = p.parent() else { return false };
        let handlers = irq_handlers(dir);
        !nvme_queue_irq(&handlers) && held[dir.file_name().and_then(|n| n.to_str()).unwrap_or("")].as_str() != Some(handlers.as_str())
    }).collect();
    let kept = n - free.len();
    (free, kept)
}

/// movable_irqs of an IRQ row.
fn irq_split(t: &Tunable) -> (Vec<PathBuf>, usize) {
    if !has_domains() { return (vec![], 0); }
    let all = match t.target {
        Target::Irq => irq_files(),
        Target::DeviceIrq(class) => device_irq_files(class),
        Target::NvmeIrq(slot) => nvme_pci(slot).map(|d| msi_irq_files(&d)).unwrap_or_default(),
        _ => vec![],
    };
    let held = crate::read_root_file(IRQ_HELD, 64 * 1024).and_then(|s| serde_json::from_str(&s).ok()).unwrap_or(Value::Null);
    movable_irqs(all, &held)
}

/// The answer to moving an IRQ that the kernel places itself: EPERM, before Linux 6.13 or so EIO.
pub fn irq_held(file: &Path, err: &str) -> bool {
    is_irq_file(file) && (err.contains("os error 1)") || err.contains("os error 5)"))
}

/// Leaves them out from now on (until the next boot).
pub fn remember_held_irqs(files: &[PathBuf]) {
    let mut held: Map<String, Value> = crate::read_root_file(IRQ_HELD, 64 * 1024)
        .and_then(|s| serde_json::from_str(&s).ok()).unwrap_or_default();
    for dir in files.iter().filter_map(|f| f.parent()) {
        if let Some(n) = dir.file_name().and_then(|n| n.to_str()) { held.insert(n.to_owned(), json!(irq_handlers(dir))); }
    }
    let _ = crate::write_root_file(IRQ_HELD, Value::Object(held).to_string().as_bytes());
}

fn is_irq_file(p: &Path) -> bool {
    p.to_str().and_then(|s| s.strip_prefix("/proc/irq/")).and_then(|r| r.strip_suffix("/smp_affinity_list"))
        .is_some_and(|n| !n.is_empty() && n.len() < 8 && n.bytes().all(|b| b.is_ascii_digit()))
}

/// Per-file refusals do not fail the knob: kernel-managed IRQs return EIO,
/// and some PCI functions (or a locked-down kernel) refuse config writes —
/// lutris-game-tune ran setpci with `|| true` for the same reason.
/// The kernel refuses pcie_aspm's policy with EPERM when ASPM control was
/// not granted to the OS (FADT "ASPM not supported" or _OSC denied).
pub fn firmware_owned(t: &Tunable, err: &str) -> bool {
    matches!(t.target, Target::File(p) if p.ends_with("pcie_aspm/parameters/policy")) && err.contains("os error 1)")
}

/// Radio on/off switches (rfkill). Their early-boot state is not a default: the kernel brings Wi-Fi /
/// Bluetooth up soft-blocked or unblocked depending on driver load order, and the real state is
/// restored later by systemd-rfkill / the rfkill service / NetworkManager (and changed by the user with
/// the airplane-mode key). A boot snapshot taken before that holds "radio off", and a preset filled
/// from it switched Wi-Fi off at every scene change. They are never part of the boot defaults: a
/// preset sets them only when the user checks the row on purpose, otherwise they are left as they are.
pub fn user_switch(t: &Tunable) -> bool { matches!(t.target, Target::Rfkill(_)) }

/// Rows that neither calibration nor autotune touch (docs/KNOBS.md, Autotune "—") and no built-in
/// preset sets, and the hand-set rows without an effect on speed or power: the Optimizations tab leaves them out and the Health → System tools pages show them
/// (network, storage and kernel tuning). Same keys, same presets, same apply/restore - only the page differs.
pub const HOME_NETWORK: &[&str] = &[
    "net.tcp_rmem_max", "net.tcp_wmem_max", "net.tcp_rto_min_us", "net.tcp_comp_sack_delay_ns",
    "net.tcp_comp_sack_slack_ns", "net.tcp_comp_sack_nr", "net.tcp_comp_sack_rtt_percent", "net.tcp_fin_timeout",
    "net.tcp_keepalive_time", "net.tcp_keepalive_intvl", "net.tcp_keepalive_probes", "net.skb_defer_max",
    "net.rfs_flow_entries", "net.rfs_flow_cnt",
    "net.tx_queue_len",
    "net.dev_weight_rx_bias",
    "net.dev_weight_tx_bias",
    "net.tcp_tso_rtt_log",
    "net.tcp_rcvbuf_low_rtt",
    "net.tcp_pingpong_thresh",
    "net.tcp_backlog_ack_defer",
    "net.tcp_moderate_rcvbuf",
    "net.tcp_min_tso_segs",
    "net.tcp_tso_win_divisor",
    "net.tcp_slow_start_after_idle", "net.tcp_mtu_probing", "net.netdev_max_backlog", "net.tcp_notsent_lowat",
    "net.tcp_fastopen", "net.gro_flush_timeout", "net.napi_defer_hard_irqs", "net.busy_poll", "net.busy_read",
    "net.napi_threaded", "net.wifi_aql_enable", "net.wifi_aql_threshold", "net.wifi_napi_threaded",
    "bt.conn_min_interval",
    "bt.conn_max_interval", "net.netdev_budget", "net.netdev_budget_usecs", "net.dev_weight",
    "net.gro_normal_batch", "net.tcp_limit_output_bytes", "net.tcp_autocorking", "net.tcp_pacing_ss_ratio",
    "net.tcp_pacing_ca_ratio", "net.tcp_ecn", "net.rmem_max", "net.wmem_max",
    // Hand-set rows without an effect on speed or power, and the parts of a switch that is on this page
    "net.txrehash", "net.udp_rmem_min", "net.somaxconn", "net.tcp_max_syn_backlog", "net.tcp_synack_retries",
    "net.tcp_shrink_window", "net.tcp_tw_reuse", "net.tcp_ecn_fallback", "net.tcp_ecn_option", "conntrack.tcp_established_s", "conntrack.udp_s",
    "conntrack.udp_stream_s", "conntrack.max",
];
pub const HOME_STORAGE: &[&str] = &[
    "blk.async_depth", "blk.io_timeout_ms", "blk.discard_max_bytes", "blk.write_cache",
    "f2fs.fs1.gc_max_sleep_time",
    "f2fs.fs2.gc_max_sleep_time",
    "f2fs.fs1.readdir_ra",
    "f2fs.fs1.gc_idle_interval",
    "f2fs.fs1.discard_idle_interval",
    "f2fs.fs2.readdir_ra",
    "f2fs.fs2.gc_idle_interval",
    "f2fs.fs2.discard_idle_interval",
    "blk.kyber_read_lat_ns", "blk.kyber_write_lat_ns", "blk.dl_read_expire_ms", "blk.dl_write_expire_ms",
    "blk.dl_fifo_batch", "blk.dl_writes_starved", "blk.bfq_low_latency", "blk.bfq_slice_idle_ms",
    "btrfs.discard_iops_limit", "btrfs.discard_kbps_limit", "btrfs.discard_max_size",
    // Hand-set rows without an effect on speed or power, and the parts of a switch that is on this page
    "fs.btrfs_reclaim_pct", "fs.btrfs_dynamic_reclaim", "fs.btrfs_periodic_reclaim",
];
pub const HOME_KERNEL: &[&str] = &[
    "vm.overcommit_memory", "vm.overcommit_ratio", "vm.admin_reserve_kbytes", "vm.user_reserve_kbytes",
    "vm.lowmem_reserve_ratio_dma32", "vm.nr_hugepages", "fs.fuse_max_pages_limit", "kernel.watchdog_thresh",
    "kernel.watchdog_cpumask", "sched.tunable_scaling",
    "vm.numa_stat",
    "vm.min_slab_ratio",
    "vm.min_unmapped_ratio",
    "fs.inotify.max_queued_events",
    "fs.aio_max_nr",
    "thp.khp_alloc_sleep_ms", "mm.ksm_advisor", "mm.ksm_use_zero_pages", "mm.ksm_smart_scan",
    "mm.ksm_pages_to_scan", "mm.ksm_sleep_ms", "mm.damon_reclaim",
    "vm.dirtytime_expire_seconds", "vm.oom_kill_allocating_task", "kernel.numa_promote_rate_limit",
    "fs.inotify.max_user_instances", "fs.inotify.max_user_watches",
    "kernel.sched_rt_runtime_us",
    "sched.feat_hrtick_dl",
    "sched.numa_scan_size_mb", "sched.numa_scan_period_min_ms", "sched.numa_scan_period_max_ms",
    "sched.numa_scan_delay_ms", "sched.numa_hot_threshold_ms",
    // Hand-set rows without an effect on speed or power, and the parts of a switch that is on this page
    "kernel.hung_task_timeout_s", "kernel.hung_task_check_s", "mm.ksm_max_page_sharing", "mm.ksm_merge_across_nodes",
    "mm.ksm_chain_prune_ms", "mm.ksm_advisor_max_cpu", "mm.ksm_advisor_target_s", "mm.ksm_advisor_min_pages",
    "mm.ksm_advisor_max_pages", "damon.reclaim_min_age_us", "damon.reclaim_quota_bytes", "damon.reclaim_quota_ms",
    "damon.reclaim_skip_anon", "damon.reclaim_start_free", "mm.damon_lru_sort", "damon.lru_hot_permille",
    "damon.lru_cold_age_us", "damon.lru_quota_ms", "zram.writeback_limit_on",
];

/// Takes the System tools rows (HOME_*) out of `values` and returns their keys. Autotune never sets
/// them; an "Auto …" preset stored by an older version may still hold some, and they must not be applied.
pub fn strip_home(values: &mut Map<String, Value>) -> Vec<String> {
    let keys: Vec<String> = values.keys().filter(|k| !home(k).is_empty()).cloned().collect();
    for k in &keys { values.remove(k); }
    keys
}

/// Which System tools page shows this row instead of the Optimizations tab ("" = Optimizations).
pub fn home(key: &str) -> &'static str {
    if HOME_NETWORK.contains(&key) { "network" }
    else if HOME_STORAGE.contains(&key) { "storage" }
    else if HOME_KERNEL.contains(&key) { "kernel" }
    else { "" }
}

fn is_irq(t: &Tunable) -> bool { matches!(t.target, Target::Irq | Target::DeviceIrq(_) | Target::NvmeIrq(_)) }
fn is_aspm(t: &Tunable) -> bool { matches!(t.target, Target::PciAspm | Target::PciAspmNvme(_) | Target::PciAspmNetwork) }

pub fn best_effort(t: &Tunable) -> bool {
    is_irq(t) || is_aspm(t) || matches!(t.target, Target::NetQueueMask(_) | Target::PciLatency | Target::PciLinkClkpm | Target::PcieLinkCap(_) | Target::PciRuntimePm | Target::UsbRuntimePm | Target::UsbAutosuspendMs | Target::AhciPortRuntime | Target::AhciDisk(_))
}

// ── command-backed targets (Wi-Fi power save, sched_ext) ─────────────────

/// Runs a root-trusted binary with a clean environment and a hard timeout.
pub(crate) fn run_tool(bin: &Path, args: &[&str], timeout: std::time::Duration) -> Option<(bool, String)> {
    let out = crate::child_output::run(bin, args, timeout, 64 * 1024).ok()?;
    Some((out.code == Some(0), out.stdout))
}

fn iw() -> Option<PathBuf> {
    ["/usr/sbin/iw", "/sbin/iw", "/usr/bin/iw", "/bin/iw"].iter().map(PathBuf::from)
        .find(|p| crate::trusted_path(p))
}

/// Interface name from a "/sys/class/net/<if>" target path (IFNAMSIZ, no path tricks).
fn wifi_ifname(f: &Path) -> Option<String> {
    let n = f.to_str()?.strip_prefix("/sys/class/net/")?;
    (!n.is_empty() && n.len() <= 15 && n != "." && n != ".."
        && n.bytes().all(|b| b.is_ascii_alphanumeric() || b"_-.".contains(&b))).then(|| n.to_owned())
}

fn wifi_ifaces() -> Vec<PathBuf> {
    if iw().is_none() { return vec![]; }
    let mut v: Vec<PathBuf> = std::fs::read_dir("/sys/class/net").into_iter().flatten().flatten()
        .map(|e| e.path())
        .filter(|p| p.join("wireless").is_dir() || p.join("phy80211").exists())
        .filter(|p| wifi_ifname(p).is_some())
        .collect();
    v.sort();
    v
}

/// "1"/"0" as iw reports it ("Power save: on").
fn wifi_get(f: &Path) -> Option<String> {
    let dev = wifi_ifname(f)?;
    let (ok, out) = run_tool(&iw()?, &["dev", &dev, "get", "power_save"], std::time::Duration::from_secs(3))?;
    if !ok { return None; }
    let v = out.split(':').nth(1)?.trim().to_ascii_lowercase();
    match v.as_str() { "on" => Some("1".into()), "off" => Some("0".into()), _ => None }
}

fn wifi_set(f: &Path, data: &str) -> Result<(), String> {
    let dev = wifi_ifname(f).ok_or_else(|| format!("{}: not a network interface path", f.display()))?;
    let v = match data { "1" => "on", "0" => "off", _ => return Err(format!("power save takes 0/1, got '{data}'")) };
    let bin = iw().ok_or("iw not found (install net-wireless/iw)")?;
    match run_tool(&bin, &["dev", &dev, "set", "power_save", v], std::time::Duration::from_secs(3)) {
        Some((true, _)) => Ok(()),
        Some((false, _)) => Err(format!("{dev}: iw refused power_save {v} (interface down?)")),
        None => Err(format!("{dev}: iw timed out")),
    }
}

/// Master switch: while this root-owned marker exists, Wi-Fi and Bluetooth power
/// management stays off, whatever a scene, preset or autotune asks for.
pub const WIRELESS_PM_LOCK: &str = "/etc/centurion/wireless-pm-lock";

pub fn wireless_pm_locked() -> bool { crate::read_root_file(WIRELESS_PM_LOCK, 64).is_some() }

/// Whether the master switch, when on, keeps this row from taking `value`: Wi-Fi power save altogether (the switch
/// holds it off), the mt76, rtw88 and rtw89 sleep switches only when they would let the adapter sleep.
fn wireless_pm_holds(key: &str, value: &str) -> bool {
    match key {
        "net.wifi_power_save" => true,
        "net.mt76_runtime_pm" | "net.mt76_deep_sleep" => bool_norm(value) == Some("1"),
        // These say "no sleep": 0 is the value that lets the adapter sleep.
        "net.rtw88_no_deep_sleep" | "net.rtw89_no_sleep" => bool_norm(value) == Some("0"),
        _ => false,
    }
}

/// `wireless_pm_holds` for the switch as it is now.
pub fn wireless_pm_blocks(key: &str, value: &str) -> bool { wireless_pm_holds(key, value) && wireless_pm_locked() }

/// The PCI function or USB device behind every Wi-Fi interface and Bluetooth controller.
fn wireless_devs() -> Vec<PathBuf> {
    let mut links: Vec<PathBuf> = Vec::new();
    for (dir, wifi) in [("/sys/class/net", true), ("/sys/class/bluetooth", false)] {
        for e in std::fs::read_dir(dir).into_iter().flatten().flatten() {
            let p = e.path();
            if !wifi || p.join("wireless").is_dir() || p.join("phy80211").exists() { links.push(p); }
        }
    }
    let mut v: Vec<PathBuf> = Vec::new();
    for l in links {
        let Some(mut d) = canonical_in_sysfs(&l) else { continue };
        while d.starts_with("/sys/devices") && d != Path::new("/sys/devices") {
            if d.join("idVendor").is_file() || (d.join("vendor").is_file() && d.join("class").is_file()) { v.push(d); break; }
            d.pop();
        }
    }
    v.sort();
    v.dedup();
    v
}

/// Those devices while the master switch is on, None while it is off.
pub fn wireless_lock() -> Option<Vec<PathBuf>> { wireless_pm_locked().then(wireless_devs) }

/// Under the master switch the wireless devices are not the runtime-PM rows' business.
fn without_wireless(v: Vec<PathBuf>) -> Vec<PathBuf> {
    let Some(w) = wireless_lock() else { return v };
    v.into_iter().filter(|f| !f.parent().and_then(|p| p.parent()).is_some_and(|d| w.iter().any(|x| x == d))).collect()
}

/// Forces Wi-Fi and Bluetooth power management off while the master switch is on:
/// 802.11 power save, runtime PM and PCIe ASPM (L1 and its substates) of the radios'
/// PCI/USB devices, and btusb autosuspend for adapters that appear later.
/// Returns what could not be written.
pub fn enforce_wireless_pm() -> Vec<String> {
    let Some(devs) = wireless_lock() else { return vec![] };
    let mut errs = Vec::new();
    for f in wifi_ifaces() {
        if wifi_get(&f).as_deref() == Some("1") {
            if let Err(e) = wifi_set(&f, "0") { errs.push(e); }
        }
    }
    for d in &devs {
        let c = d.join("power/control");
        if read(&c).as_deref() == Some("auto") {
            if let Err(e) = write_checked(&c, "on") { errs.push(e); }
        }
        // l1_aspm=0 sets the link's aspm_disable bit (L1 + L1.1/L1.2), which the global
        // policy (TLP, pcie_aspm.policy) cannot re-enable. Only the endpoint has link/.
        let link = d.join("link");
        if ASPM_FILES.iter().any(|n| read(&link.join(n)).as_deref() == Some("1")) {
            if let Err(e) = write_checked(&link.join("l1_aspm"), "0") { errs.push(e); }
        }
    }
    let p = Path::new("/sys/module/btusb/parameters/enable_autosuspend");
    if read(p).as_deref() == Some("Y") {
        if let Err(e) = write_checked(p, "N") { errs.push(e); }
    }
    errs
}

fn ethtool() -> Option<PathBuf> {
    ["/usr/sbin/ethtool", "/sbin/ethtool", "/usr/bin/ethtool", "/bin/ethtool"].iter().map(PathBuf::from)
        .find(|p| crate::trusted_path(p))
}

/// Physical wired interfaces (a `device` link, ARPHRD_ETHER, not wireless, not virtual).
fn eth_ifaces() -> Vec<PathBuf> {
    if ethtool().is_none() { return vec![]; }
    let mut v: Vec<PathBuf> = std::fs::read_dir("/sys/class/net").into_iter().flatten().flatten()
        .map(|e| e.path())
        .filter(|p| p.join("device").exists() && !p.join("wireless").is_dir() && !p.join("phy80211").exists())
        .filter(|p| read(&p.join("type")).as_deref() == Some("1"))
        .filter(|p| wifi_ifname(p).is_some())
        .filter(|p| std::fs::canonicalize(p).is_ok_and(|c| !c.starts_with("/sys/devices/virtual")))
        .collect();
    v.sort();
    v
}

/// `<if>/<attr>` of every physical interface (has a device link, not under /sys/devices/virtual).
fn net_if_files(root: &Path, attr: &str) -> Vec<PathBuf> {
    let mut v: Vec<PathBuf> = std::fs::read_dir(root).into_iter().flatten().flatten()
        .map(|e| e.path())
        .filter(|p| p.join("device").exists())
        .filter(|p| std::fs::canonicalize(p).is_ok_and(|c| !c.starts_with("/sys/devices/virtual")))
        .map(|p| p.join(attr))
        .filter(|f| f.is_file())
        .collect();
    v.sort();
    v
}

/// `<uuid>/discard/<attr>` of every btrfs file system the kernel lists (only mounted ones appear).
fn btrfs_discard_files(root: &Path, attr: &str) -> Vec<PathBuf> {
    let mut v: Vec<PathBuf> = std::fs::read_dir(root).into_iter().flatten().flatten()
        .map(|e| e.path().join("discard").join(attr))
        .filter(|f| f.is_file())
        .collect();
    v.sort();
    v
}

/// `<root>/cpuN/domainM/<attr>` for every domain whose `name` is `level` (domain numbers differ per topology).
fn sched_domain_files(root: &Path, level: &str, attr: &str) -> Vec<PathBuf> {
    numbered(root, "cpu").into_iter()
        .flat_map(|(_, c)| numbered(&c, "domain"))
        .filter(|(_, d)| read(&d.join("name")).as_deref() == Some(level))
        .map(|(_, d)| d.join(attr))
        .filter(|f| f.is_file())
        .collect()
}

/// ("Supports Wake-on" letters, current "Wake-on" letters) as ethtool reports them.
fn eth_wol(f: &Path) -> Option<(String, String)> {
    let dev = wifi_ifname(f)?;
    let (ok, out) = run_tool(&ethtool()?, &[&dev], std::time::Duration::from_secs(3))?;
    if !ok { return None; }
    let (mut sup, mut cur) = (None, None);
    for l in out.lines() {
        let l = l.trim();
        if let Some(v) = l.strip_prefix("Supports Wake-on:") { sup = Some(v.trim().to_owned()); }
        else if let Some(v) = l.strip_prefix("Wake-on:") { cur = Some(v.trim().to_owned()); }
    }
    Some((sup?, cur?))
}

/// "1" = any wake mode enabled, "0" = off; None when the port has no WoL at all.
fn wol_get(f: &Path) -> Option<String> {
    let (sup, cur) = eth_wol(f)?;
    if sup.chars().all(|c| c == 'd') { return None; }
    Some(if cur == "d" { "0".into() } else { "1".into() })
}

fn wol_set(f: &Path, data: &str) -> Result<(), String> {
    let dev = wifi_ifname(f).ok_or_else(|| format!("{}: not a network interface path", f.display()))?;
    let bin = ethtool().ok_or("ethtool not found (install sys-apps/ethtool)")?;
    let (sup, _) = eth_wol(f).ok_or_else(|| format!("{dev}: ethtool could not read the port"))?;
    let mode = match data {
        "0" => "d",
        "1" if sup.contains('g') => "g",
        "1" => return Err(format!("{dev}: port has no magic-packet wake")),
        _ => return Err(format!("wake-on-lan takes 0/1, got '{data}'")),
    };
    match run_tool(&bin, &["-s", &dev, "wol", mode], std::time::Duration::from_secs(3)) {
        Some((true, _)) => Ok(()),
        Some((false, _)) => Err(format!("{dev}: ethtool refused wol {mode}")),
        None => Err(format!("{dev}: ethtool timed out")),
    }
}

/// "1" = EEE enabled, "0" = disabled; None when the port/driver reports no EEE settings.
fn eee_get(f: &Path) -> Option<String> {
    let dev = wifi_ifname(f)?;
    let (ok, out) = run_tool(&ethtool()?, &["--show-eee", &dev], std::time::Duration::from_secs(3))?;
    if !ok { return None; }
    for l in out.lines() {
        if let Some(v) = l.trim().strip_prefix("EEE status:") {
            let v = v.trim();
            if v.starts_with("not supported") { return None; }
            return Some(if v.starts_with("disabled") { "0".into() } else { "1".into() });
        }
    }
    None
}

fn npu_get(f: &Path) -> Option<String> { crate::npu::mode(f).ok().map(str::to_owned) }

fn eee_set(f: &Path, data: &str) -> Result<(), String> {
    let dev = wifi_ifname(f).ok_or_else(|| format!("{}: not a network interface path", f.display()))?;
    let bin = ethtool().ok_or("ethtool not found (install sys-apps/ethtool)")?;
    let arg = match data {
        "0" => "off",
        "1" => "on",
        _ => return Err(format!("EEE takes 0/1, got '{data}'")),
    };
    if eee_get(f).is_none() { return Err(format!("{dev}: port reports no EEE settings")); }
    match run_tool(&bin, &["--set-eee", &dev, "eee", arg], std::time::Duration::from_secs(3)) {
        Some((true, _)) => Ok(()),
        Some((false, _)) => Err(format!("{dev}: ethtool refused eee {arg}")),
        None => Err(format!("{dev}: ethtool timed out")),
    }
}

// ── ATA disk discovery, APM (hdparm), AHCI runtime PM ───────────────────

fn hdparm() -> Option<PathBuf> {
    ["/usr/sbin/hdparm", "/sbin/hdparm", "/usr/bin/hdparm", "/bin/hdparm"].iter().map(PathBuf::from)
        .find(|p| crate::trusted_path(p))
}

/// "sda".."sdzz": the only disk names any ATA target accepts.
fn ata_disk_name_ok(n: &str) -> bool {
    n.strip_prefix("sd").is_some_and(|r| (1..=3).contains(&r.len()) && r.bytes().all(|b| b.is_ascii_lowercase()))
}

/// The udev database entry of a block device (`E:KEY=value` lines), if readable.
fn udev_props(disk: &Path) -> Option<String> {
    let devno = read(&disk.join("dev"))?;
    std::fs::read_to_string(format!("/run/udev/data/b{devno}")).ok()
}

/// Whole ATA disks (sdX behind an ata* port; never USB, NVMe or virtio), as (name, sysfs disk dir).
fn ata_disks() -> Vec<(String, PathBuf)> {
    let mut v: Vec<(String, PathBuf)> = std::fs::read_dir("/sys/block").into_iter().flatten().flatten()
        .filter_map(|e| {
            let n = e.file_name().to_string_lossy().into_owned();
            if !ata_disk_name_ok(&n) { return None; }
            let real = canonical_in_sysfs(&e.path())?;
            let behind_ata = real.components().any(|c| {
                let c = c.as_os_str().to_string_lossy();
                c.strip_prefix("ata").is_some_and(|d| !d.is_empty() && d.bytes().all(|b| b.is_ascii_digit()))
            });
            behind_ata.then_some((n, real))
        })
        .collect();
    v.sort();
    v
}

fn ata_disk_serial(name: &str, dir: &Path) -> String {
    udev_props(dir).and_then(|p| p.lines().find_map(|l| l.strip_prefix("E:ID_SERIAL=").map(str::to_owned)))
        .unwrap_or_else(|| name.to_owned())
}

/// APM-capable ATA disks in stable order (serial, then name).
fn apm_disks() -> Vec<(String, PathBuf)> {
    let mut v: Vec<(String, String, PathBuf)> = ata_disks().into_iter()
        .filter(|(_, d)| udev_props(d).map_or(true, |p| p.lines().any(|l| l == "E:ID_ATA_FEATURE_SET_APM=1")))
        .map(|(n, d)| (ata_disk_serial(&n, &d), n, d)).collect();
    v.sort();
    v.into_iter().map(|(_, n, d)| (n, d)).collect()
}

fn disk_apm_files(slot: usize) -> Vec<PathBuf> {
    if hdparm().is_none() { return vec![]; }
    apm_disks().into_iter().nth(slot).map(|(_, d)| d.join("dev")).filter(|p| p.is_file()).into_iter().collect()
}

/// Disk name behind a ".../block/sdX/dev" path (validated; nothing else reaches hdparm).
fn apm_dev(f: &Path) -> Option<String> {
    if f.file_name()? != "dev" || !f.starts_with("/sys/devices") { return None; }
    let n = f.parent()?.file_name()?.to_str()?;
    (ata_disk_name_ok(n) && f.parent()?.parent()?.file_name()? == "block").then(|| n.to_owned())
}

/// Live APM level (255 = off); None if unreadable (not root/disk group) or unsupported.
fn apm_get(f: &Path) -> Option<String> {
    let dev = apm_dev(f)?;
    let (ok, out) = run_tool(&hdparm()?, &["-B", &format!("/dev/{dev}")], std::time::Duration::from_secs(3))?;
    if !ok { return None; }
    let v = out.split('=').nth(1)?.trim().to_ascii_lowercase();
    if v.starts_with("off") { return Some("255".into()); }
    v.split_whitespace().next()?.parse::<u16>().ok().filter(|n| (1..=255).contains(n)).map(|n| n.to_string())
}

fn apm_set(f: &Path, data: &str) -> Result<(), String> {
    let dev = apm_dev(f).ok_or_else(|| format!("{}: not an ATA disk path", f.display()))?;
    let n: u16 = data.parse().ok().filter(|n| (1..=255).contains(n)).ok_or_else(|| format!("APM level takes 1-255, got '{data}'"))?;
    let bin = hdparm().ok_or("hdparm not found (install sys-apps/hdparm)")?;
    match run_tool(&bin, &["-B", &n.to_string(), &format!("/dev/{dev}")], std::time::Duration::from_secs(5)) {
        Some((true, _)) => Ok(()),
        Some((false, _)) => Err(format!("{dev}: hdparm refused APM level {n}")),
        None => Err(format!("{dev}: hdparm timed out")),
    }
}

fn ahci_port_files() -> Vec<PathBuf> {
    let mut v = Vec::new();
    for e in std::fs::read_dir(PCI_DEVICES).into_iter().flatten().flatten() {
        let Ok(dev) = std::fs::canonicalize(e.path()) else { continue };
        if !dev.starts_with("/sys/devices") { continue; }
        for p in std::fs::read_dir(&dev).into_iter().flatten().flatten() {
            let n = p.file_name().to_string_lossy().into_owned();
            if !n.strip_prefix("ata").is_some_and(|d| !d.is_empty() && d.bytes().all(|b| b.is_ascii_digit())) { continue; }
            if let Some(c) = canonical_in_sysfs(&p.path().join("power/control")) { if c.is_file() { v.push(c); } }
        }
    }
    v.sort();
    v.dedup();
    v
}

/// device/power/<attr> of every ATA disk that exposes an autosuspend delay (TLP's runpm==0 rule).
fn ahci_disk_files(attr: &str) -> Vec<PathBuf> {
    let mut v: Vec<PathBuf> = ata_disks().into_iter()
        .filter(|(_, d)| d.join("device/power/autosuspend_delay_ms").is_file())
        .filter_map(|(_, d)| canonical_in_sysfs(&d.join("device").join(attr)))
        .filter(|p| p.is_file())
        .collect();
    v.sort();
    v
}

/// Row label for the GUI: the per-disk APM rows name their drive.
pub fn row_label(t: &Tunable) -> String {
    if let Target::NvmeQueue(_, slot) | Target::NvmeControllerLatency(slot) | Target::NvmeIrq(slot) | Target::PciAspmNvme(slot)
        | Target::NvmeTempWarnOf(slot) = t.target {
        if let Some((_, path)) = nvme_namespaces().get(slot) {
            let model = read(&path.join("device/model"))
                .or_else(|| path.file_name().and_then(|n| n.to_str())
                    .and_then(|n| n.rsplit_once('n').map(|x| x.0.to_owned()))
                    .and_then(|ctl| read(&Path::new("/sys/class/nvme").join(ctl).join("model"))))
                .unwrap_or_default();
            return format!("{} · {} ({})", t.label, model.trim(), path.file_name().unwrap_or_default().to_string_lossy());
        }
    }
    if let Target::F2fs(_, slot) = t.target {
        if let Some(name) = f2fs_instances(Path::new("/sys/fs/f2fs")).get(slot).and_then(|p| p.file_name()) {
            return format!("{} · {}", t.label, name.to_string_lossy());
        }
    }
    if let Target::PcieLinkCap(slot) = t.target {
        if let Some(name) = pcie_cap_name(slot) { return format!("PCIe link speed cap · {name}"); }
    }
    if let Target::DiskApm(i) = t.target {
        if let Some((n, d)) = apm_disks().into_iter().nth(i) {
            let model = read(&d.join("device/model")).unwrap_or_default();
            return format!("Disk APM level · {n}{}", if model.is_empty() { String::new() } else { format!(" ({model})") });
        }
    }
    t.label.to_owned()
}

/// Game mode's "soft" CCD park: a preset's `cpu.ccd_park` becomes IRQ / workqueue routing onto that CCD
/// (nothing is hot-unplugged). Returns the CCD role. Shared by centurion-gamemode and tune-profile-helper, so the
/// helper can do it on the values it takes from the approved store.
pub fn soft_park_values(vals: &mut Map<String, Value>) -> Option<String> {
    let role = vals.get("cpu.ccd_park")?.as_str().filter(|r| *r != "none")?.to_owned();
    resolve_ccd(&ccx_groups(), &role)?;
    vals.remove("cpu.ccd_park");
    for k in ["irq.affinity", "wq.cpumask"] { vals.entry(k).or_insert_with(|| json!(role)); }
    Some(role)
}

// ── PCIe per-link ASPM ───────────────────────────────────────────────────

/// What the links of a narrower ASPM row do: "off", "l1" or "l1ss", "mixed" when its devices differ.
fn aspm_state(files: impl Iterator<Item = (PathBuf, Option<String>)>) -> Option<&'static str> {
    let mut links: std::collections::BTreeMap<PathBuf, (bool, bool)> = std::collections::BTreeMap::new();
    for (f, v) in files {
        let on = v? == "1";
        let link = links.entry(aspm_device(&f)?.to_owned()).or_default();
        if f.ends_with("l1_aspm") { link.0 = on; } else { link.1 |= on; }
    }
    let mut states = links.values().map(|&(l1, deeper)| if deeper { "l1ss" } else if l1 { "l1" } else { "off" });
    let first = states.next()?;
    Some(if states.all(|s| s == first) { first } else { "mixed" })
}

const ASPM_FILES: &[&str] = &["l1_aspm", "l1_1_aspm", "l1_2_aspm"];
const CLKPM_FILES: &[&str] = &["clkpm"];

/// <device>/link/<file> → <device>
fn aspm_device(file: &Path) -> Option<&Path> { file.parent()?.parent() }

fn pci_aspm_files() -> Vec<PathBuf> { pci_link_files(ASPM_FILES) }

/// link/<one of `names`> of every PCIe device outside the GPU tree that is awake.
fn pci_link_files(names: &[&str]) -> Vec<PathBuf> {
    let mut v: Vec<PathBuf> = Vec::new();
    let tree = gpu_tree();
    for dev in pci_devices() {
        if pci_unsafe_to_touch(&dev.join("link").join("l1_aspm"), &tree, true) { continue; }
        for f in names {
            if let Some(c) = canonical_in_sysfs(&dev.join("link").join(f)) {
                if c.starts_with("/sys/devices") && c.is_file() { v.push(c); }
            }
        }
    }
    v.sort();
    v.dedup();
    // Under the master switch the radios' links are enforce_wireless_pm()'s, not this row's.
    without_wireless(v)
}

// ── runtime PM / SATA / NVMe discovery ────────────────────────────────────

/// Drivers that run their own runtime-PM policy (GPU drivers, the ME).
const RPM_DRIVER_DENY: &[&str] = &["nvidia", "nouveau", "amdgpu", "radeon", "i915", "xe", "mei_me"];

fn driver_name(dev: &Path) -> Option<String> {
    std::fs::read_link(dev.join("driver")).ok()?.file_name().map(|n| n.to_string_lossy().into_owned())
}

/// PCI power/control files the runtime-PM row may touch. Display devices,
/// the other functions of their slot (HDA / USB-C on the dGPU) and every
/// bridge above them are excluded: their D3cold is the GPU driver's business.
fn pci_runtime_files() -> Vec<PathBuf> {
    let devs = pci_devices();
    let class = |d: &Path| read(&d.join("class")).unwrap_or_default();
    let display: Vec<&PathBuf> = devs.iter().filter(|d| class(d).starts_with("0x03")).collect();
    let slot = |d: &Path| d.file_name().map(|n| n.to_string_lossy().rsplit_once('.').map_or(String::new(), |x| x.0.to_owned()));
    let display_slots: Vec<Option<String>> = display.iter().map(|d| slot(d)).collect();
    let mut v: Vec<PathBuf> = devs.iter()
        .filter(|d| !class(d).starts_with("0x03"))
        .filter(|d| !display_slots.contains(&slot(d)))
        .filter(|d| !display.iter().any(|g| g.starts_with(d.as_path())))
        .filter(|d| driver_name(d).map_or(true, |n| !RPM_DRIVER_DENY.contains(&n.as_str())))
        .map(|d| d.join("power/control"))
        .filter(|p| p.is_file())
        .collect();
    v.sort();
    v.dedup();
    without_wireless(v)
}

/// USB devices (not interfaces) without a HID (03) or audio (01) interface.
fn usb_runtime_files() -> Vec<PathBuf> { usb_pm_files("power/control") }

fn usb_pm_files(rel: &str) -> Vec<PathBuf> {
    let base = Path::new("/sys/bus/usb/devices");
    let mut v = Vec::new();
    for e in std::fs::read_dir(base).into_iter().flatten().flatten() {
        let name = e.file_name().to_string_lossy().into_owned();
        if name.contains(':') { continue; }
        let Some(dev) = canonical_in_sysfs(&e.path()) else { continue };
        let skip = std::fs::read_dir(&dev).into_iter().flatten().flatten()
            .filter(|i| i.file_name().to_string_lossy().starts_with(&format!("{name}:")))
            .any(|i| matches!(read(&i.path().join("bInterfaceClass")).as_deref(), Some("03") | Some("01")));
        let f = dev.join(rel);
        if !skip && f.is_file() { v.push(f); }
    }
    v.sort();
    without_wireless(v)
}

/// Samsung OLED laptop panels ("ATNA...") have no backlight for ABM to modulate;
/// the knob answers EBUSY on every write, so such connectors are not offered.
fn edid_is_oled(edid: &Path) -> bool {
    let Ok(b) = std::fs::read(edid) else { return false };
    if b.len() < 128 { return false; }
    [54usize, 72, 90, 108].iter().any(|&o| {
        b[o..o + 3] == [0, 0, 0] && b[o + 3] == 0xFC
            && String::from_utf8_lossy(&b[o + 5..o + 18]).trim_start().starts_with("ATNA")
    })
}

fn amdgpu_abm_files() -> Vec<PathBuf> {
    let mut v: Vec<PathBuf> = std::fs::read_dir("/sys/class/drm").into_iter().flatten().flatten()
        .filter(|e| { let n = e.file_name().to_string_lossy().into_owned(); n.starts_with("card") && n.contains("-eDP-") })
        .filter(|e| read(&e.path().join("enabled")).as_deref() == Some("enabled"))
        .filter(|e| !edid_is_oled(&e.path().join("edid")))
        .map(|e| e.path().join("amdgpu/panel_power_savings"))
        .filter(|p| p.is_file())
        .filter_map(|p| canonical_in_sysfs(&p))
        .collect();
    v.sort();
    v.dedup();
    v
}

fn rfkill_files(kind: &str) -> Vec<PathBuf> {
    let mut v: Vec<PathBuf> = std::fs::read_dir("/sys/class/rfkill").into_iter().flatten().flatten()
        .map(|e| e.path())
        .filter(|p| read(&p.join("type")).as_deref() == Some(kind))
        .map(|p| p.join("soft"))
        .filter(|p| p.is_file())
        .filter_map(|p| canonical_in_sysfs(&p))
        .collect();
    v.sort();
    v.dedup();
    v
}

fn scsi_host_files(attr: &str) -> Vec<PathBuf> {
    let mut v: Vec<PathBuf> = std::fs::read_dir("/sys/class/scsi_host").into_iter().flatten().flatten()
        .map(|e| e.path().join(attr))
        .filter(|p| p.is_file())
        .filter_map(|p| canonical_in_sysfs(&p))
        .collect();
    v.sort();
    v
}

/// NVMe namespaces sorted by controller serial then namespace ID, not transient nvmeX order.
/// A missing serial excludes the device: slot-based preset must never silently follow a renamed drive.
fn nvme_namespaces_at(root: &Path) -> Vec<(String, PathBuf)> {
    let mut out = Vec::new();
    for e in std::fs::read_dir(root).into_iter().flatten().flatten() {
        let name = e.file_name().to_string_lossy().to_string();
        let Some((ctl, ns)) = name.rsplit_once('n') else { continue };
        if !ctl.starts_with("nvme") || !ctl[4..].bytes().all(|c| c.is_ascii_digit()) || ctl.len() <= 4 || ns.is_empty() || !ns.bytes().all(|c| c.is_ascii_digit()) { continue; }
        let dev = e.path();
        let serial = read(&dev.join("device/serial"))
            .or_else(|| read(&Path::new("/sys/class/nvme").join(ctl).join("serial")));
        if let Some(serial) = serial.filter(|s| !s.is_empty()) {
            out.push((format!("{serial}:{ns}"), dev));
        }
    }
    out.sort_by(|a,b| a.0.cmp(&b.0));
    out
}
fn nvme_namespaces() -> Vec<(String, PathBuf)> {
    resolved(|r| r.nvme.clone(), |r, v| r.nvme = Some(v), || nvme_namespaces_at(Path::new("/sys/block")))
}
/// The namespaces (nvme0n1) in the order of the numbered rows.
pub fn nvme_slots() -> Vec<String> {
    nvme_namespaces().into_iter().filter_map(|(_, d)| Some(d.file_name()?.to_str()?.to_owned())).collect()
}
/// The controller (/sys/class/nvme/nvmeN) behind a slot. By serial: with multipath the N of a namespace is that of its
/// subsystem. None for a second namespace of a drive that already has a slot.
fn nvme_controller_at(blocks: &Path, class: &Path, slot: usize) -> Option<PathBuf> {
    let drives = nvme_namespaces_at(blocks);
    let serial = |k: &str| k.rsplit_once(':').map_or(k.to_owned(), |x| x.0.to_owned());
    let mine = serial(&drives.get(slot)?.0);
    if drives[..slot].iter().any(|(k, _)| serial(k) == mine) { return None; }
    numbered(class, "nvme").into_iter().map(|(_, c)| c).find(|c| read(&c.join("serial")).as_deref() == Some(mine.as_str()))
}
fn nvme_controller(slot: usize) -> Option<PathBuf> { nvme_controller_at(Path::new("/sys/block"), Path::new("/sys/class/nvme"), slot) }
/// Its PCI function, as a real path under /sys/devices.
fn nvme_pci(slot: usize) -> Option<PathBuf> {
    std::fs::canonicalize(nvme_controller(slot)?.join("device")).ok().filter(|d| d.starts_with("/sys/devices"))
}
fn nvme_slot_path(slot: usize, subfile: &str) -> Vec<PathBuf> {
    nvme_namespaces().get(slot).map(|(_, d)| d.join(subfile)).filter(|p| p.is_file())
        .and_then(|p| canonical_in_sysfs(&p)).into_iter().collect()
}
/// One PCIe port whose bandwidth-controller cooling device may cap its link: the port, the
/// function behind it and the file to write.
struct PcieCapPort { port: String, child: String, class: u32, state: PathBuf }

/// Ports (sorted by address) with a `PCIe_Port_Link_Speed_<port>` cooling device whose downstream
/// function is an NVMe drive or a network adapter and is awake. Display devices are never offered:
/// retraining a GPU link under its driver is not something to do from a tuning row.
fn pcie_cap_ports_in(thermal: &Path, pci: &Path) -> Vec<PcieCapPort> {
    let bdf_ok = |b: &str| b.len() <= 16 && b.contains(':') && b.bytes().all(|c| c.is_ascii_hexdigit() || c == b':' || c == b'.');
    let mut out = Vec::new();
    for e in std::fs::read_dir(thermal).into_iter().flatten().flatten() {
        let dir = e.path();
        let Some(port) = read(&dir.join("type")).and_then(|t| t.strip_prefix("PCIe_Port_Link_Speed_").map(str::to_owned)) else { continue };
        let state = dir.join("cur_state");
        if !bdf_ok(&port) || !state.is_file() || !dir.join("max_state").is_file() { continue; }
        for c in std::fs::read_dir(pci.join(&port)).into_iter().flatten().flatten() {
            let child = c.file_name().to_string_lossy().to_string();
            if !bdf_ok(&child) { continue; }
            let class = read(&c.path().join("class")).and_then(|v| u32::from_str_radix(v.trim_start_matches("0x"), 16).ok()).unwrap_or(0);
            let wanted = class >> 8 == 0x0108 || class >> 16 == 0x02;
            if !wanted || read(&c.path().join("power/runtime_status")).as_deref() == Some("suspended") { continue; }
            out.push(PcieCapPort { port: port.clone(), child, class, state: state.clone() });
            break;
        }
    }
    out.sort_by(|a, b| a.port.cmp(&b.port));
    out
}
fn pcie_cap_ports() -> Vec<PcieCapPort> { pcie_cap_ports_in(Path::new("/sys/class/thermal"), Path::new(PCI_DEVICES)) }

/// "16.0 GT/s PCIe" -> 4.
fn pcie_generation(speed: &str) -> Option<i64> {
    ["2.5", "5.0", "8.0", "16.0", "32.0", "64.0"].iter().position(|s| speed.split_whitespace().next() == Some(s)).map(|i| i as i64 + 1)
}

/// How many generations the fastest function behind the port stays below the port by itself. None: not to be told.
fn link_cap_offset(state: &Path, pci: &Path) -> Option<i64> {
    let port = read(&state.with_file_name("type"))?.strip_prefix("PCIe_Port_Link_Speed_")?.to_owned();
    let top = parse_int(&read(&state.with_file_name("max_state"))?)? + 1;
    let device = std::fs::read_dir(pci.join(port)).ok()?.flatten()
        .filter(|e| e.file_name().to_string_lossy().contains(':') && e.path().join("class").is_file())
        .filter_map(|e| pcie_generation(&read(&e.path().join("max_link_speed"))?)).max()?;
    Some((top - device).max(0))
}

/// Steps the link runs below what port and device can both do. cur_state alone counts from the port's own highest
/// speed, so a slower device in a fast port reads like a cap that nobody set.
fn link_cap(state: &Path, pci: &Path) -> Option<i64> {
    let own = link_cap_offset(state, pci)?;
    parse_int(&read(state)?).map(|now| if now <= own { 0 } else { now })
}
fn pcie_cap_files(slot: usize) -> Vec<PathBuf> {
    pcie_cap_ports().get(slot).and_then(|p| canonical_in_sysfs(&p.state)).into_iter().collect()
}
/// "NVMe SAMSUNG … (0000:02:00.0)" for the row of one capped port.
fn pcie_cap_name(slot: usize) -> Option<String> {
    let p = pcie_cap_ports().into_iter().nth(slot)?;
    let dev = Path::new("/sys/bus/pci/devices").join(&p.child);
    let what = if p.class >> 8 == 0x0108 {
        let model = std::fs::read_dir(dev.join("nvme")).ok().and_then(|d| d.flatten().find_map(|e| read(&e.path().join("model")))).unwrap_or_default();
        format!("NVMe {}", model.trim()).trim().to_owned()
    } else { "network".to_owned() };
    Some(format!("{what} ({})", p.child))
}
// Resolve the same slots for every attribute, including when an optional file is absent.
// Global features/ and tuning/ are not mounted filesystems.
fn f2fs_instances(root: &Path) -> Vec<PathBuf> {
    let mut dirs: Vec<_> = std::fs::read_dir(root).into_iter().flatten().flatten()
        .filter(|e| e.file_type().is_ok_and(|t| t.is_dir()))
        .map(|e| e.path()).filter(|p| p.join("free_segments").is_file()).collect();
    dirs.sort();
    dirs
}
/// `<volume>/<attr>` of every mounted F2FS volume whose kernel has the attribute.
fn f2fs_all_files(root: &Path, attr: &str) -> Vec<PathBuf> {
    f2fs_instances(root).into_iter().map(|d| d.join(attr)).filter(|p| p.is_file()).collect()
}
fn f2fs_slot_path(slot: usize, attr: &str) -> Vec<PathBuf> {
    let dirs = f2fs_instances(Path::new("/sys/fs/f2fs"));
    dirs.get(slot).map(|d| d.join(attr)).filter(|p| p.is_file())
        .and_then(|p| canonical_in_sysfs(&p)).into_iter().collect()
}
fn zram_slot_path(slot: usize) -> Vec<PathBuf> {
    let mut devs: Vec<_> = numbered(Path::new("/sys/block"), "zram").into_iter()
        .map(|(_, d)| d).filter(|d| read(&d.join("disksize")).is_some_and(|s| s != "0"))
        .collect();
    devs.sort();
    devs.get(slot).map(|d| d.join("mem_limit")).filter(|p| p.is_file())
        .and_then(|p| canonical_in_sysfs(&p)).into_iter().collect()
}
/// `mem_limit` can only be written; the limit in force is the fourth number of `mm_stat`.
fn zram_limit(f: &Path) -> Option<String> {
    read(&f.with_file_name("mm_stat"))?.split_whitespace().nth(3).filter(|n| n.parse::<u64>().is_ok()).map(str::to_owned)
}
/// More files than this no row writes.
const GLOB_MAX: usize = 1024;

/// Whether `name` fits one component of a pattern. A name that starts with a dot fits only a pattern that does
/// (i915 keeps its defaults in `.defaults` next to the live values).
fn component_fits(pattern: &str, name: &str) -> bool {
    if name.starts_with('.') && !pattern.starts_with('.') { return false; }
    let mut parts = pattern.split('*');
    let Some(mut rest) = name.strip_prefix(parts.next().unwrap_or("")) else { return false };
    let mut parts: Vec<&str> = parts.collect();
    let Some(last) = parts.pop() else { return rest.is_empty() };
    for part in parts {
        let Some(at) = rest.find(part) else { return false };
        rest = &rest[at + part.len()..];
    }
    rest.ends_with(last)
}

/// The files `patterns` name under `root` ("/" outside tests). The patterns come from the table, never from a request;
/// links may be followed, and the caller drops what they lead to outside /sys.
fn glob_files(root: &Path, patterns: &[&str]) -> Vec<PathBuf> {
    let mut out = Vec::new();
    for pattern in patterns {
        let mut at = vec![root.to_path_buf()];
        for part in pattern.split('/').filter(|p| !p.is_empty()) {
            at = if part.contains('*') {
                at.iter().flat_map(|d| std::fs::read_dir(d).into_iter().flatten().flatten())
                    .filter(|e| e.file_name().to_str().is_some_and(|n| component_fits(part, n))).map(|e| e.path()).collect()
            } else {
                at.into_iter().map(|d| d.join(part)).filter(|p| p.exists()).collect()
            };
        }
        out.extend(at.into_iter().filter(|p| p.is_file()));
    }
    out.sort();
    out.dedup();
    out
}

/// Class-based PCI MSI IRQs; no arbitrary IRQ number can be requested by a user.
fn device_irq_files(class: &str) -> Vec<PathBuf> {
    let mut out = Vec::new();
    for ent in std::fs::read_dir("/sys/bus/pci/devices").into_iter().flatten().flatten() {
        let d = ent.path();
        let cls = read(&d.join("class")).unwrap_or_default();
        let want = match class {
            "nvme" => cls.starts_with("0x0108"),
            "network" => cls.starts_with("0x02"),
            "nvidia" => cls.starts_with("0x03") && read(&d.join("vendor")).as_deref() == Some("0x10de"),
            _ => false,
        };
        if want { out.extend(msi_irq_files(&d)); }
    }
    out.sort(); out.dedup(); out
}
/// The MSI interrupts of one PCI function.
fn msi_irq_files(dev: &Path) -> Vec<PathBuf> {
    numbered(&dev.join("msi_irqs"), "").into_iter()
        .map(|(n, _)| PathBuf::from(format!("/proc/irq/{n}/smp_affinity_list"))).filter(|p| p.is_file()).collect()
}
fn nic_queue_files(attr: &str) -> Vec<PathBuf> {
    let mut out: Vec<PathBuf> = nic_queue_attrs(Path::new("/sys/class/net"), attr).iter().filter_map(|p| canonical_in_sysfs(p)).collect();
    out.sort(); out.dedup(); out
}

/// `attr` of every queue of every physical NIC under `net`. XPS only on a NIC with more than one
/// TX queue: on a single-queue one (every mac80211 Wi-Fi, many Ethernet chips) the kernel answers
/// ENOENT to every read and write of xps_cpus, although the file exists.
fn nic_queue_attrs(net: &Path, attr: &str) -> Vec<PathBuf> {
    let mut out = Vec::new();
    let expected = if attr.starts_with("rps_") { "rx-" } else { "tx-" };
    for e in std::fs::read_dir(net).into_iter().flatten().flatten() {
        let n = e.path();
        if !n.join("device").exists() { continue; }  // skip lo, veth, tun, bridges
        let queues: Vec<PathBuf> = std::fs::read_dir(n.join("queues")).into_iter().flatten().flatten()
            .filter(|q| q.file_name().to_str().and_then(|s| s.strip_prefix(expected)).is_some_and(|i| !i.is_empty() && i.bytes().all(|b| b.is_ascii_digit())))
            .map(|q| q.path()).collect();
        if attr == "xps_cpus" && queues.len() < 2 { continue; }
        out.extend(queues.into_iter().map(|q| q.join(attr)).filter(|p| p.is_file()));
    }
    out
}

/// hwmon temp1_max of every NVMe controller; read-only on drives whose threshold must not be changed.
fn nvme_temp_warn_files(class: &Path) -> Vec<PathBuf> {
    nvme_temp_warn_of(numbered(class, "nvme").into_iter().map(|(_, c)| c))
}
fn nvme_temp_warn_of(controllers: impl IntoIterator<Item = PathBuf>) -> Vec<PathBuf> {
    use std::os::unix::fs::PermissionsExt;
    let mut v: Vec<PathBuf> = controllers.into_iter()
        .flat_map(|c| numbered(&c, "hwmon"))
        .map(|(_, h)| h.join("temp1_max"))
        .filter(|p| std::fs::metadata(p).is_ok_and(|m| m.is_file() && m.permissions().mode() & 0o222 != 0))
        .collect();
    v.sort();
    v
}

/// `raw` with its `col`th number replaced.
fn with_column(raw: &str, col: usize, value: &str) -> Option<String> {
    let mut v: Vec<&str> = raw.split_whitespace().collect();
    *v.get_mut(col)? = value;
    Some(v.join(" "))
}

fn has_discard(file: &Path) -> bool { read(&file.with_file_name("discard_max_hw_bytes")).map_or(true, |v| v != "0") }

/// A discard size the block layer takes as is: it rejects a size off the granularity and clamps one above the hardware's.
fn check_discard(file: &Path, bytes: i64) -> Result<(), String> {
    let attr = |a: &str| read(&file.with_file_name(a)).and_then(|s| s.parse::<i64>().ok());
    let hw = attr("discard_max_hw_bytes").ok_or("discard limit unreadable")?;
    let step = attr("discard_granularity").unwrap_or(0).max(1);
    if bytes > hw { return Err(format!("{bytes} is above this drive's discard limit of {hw} bytes")); }
    if bytes % step != 0 { return Err(format!("{bytes} is not a multiple of this drive's discard granularity ({step} bytes)")); }
    Ok(())
}

fn nvme_latency_files() -> Vec<PathBuf> {
    let mut v: Vec<PathBuf> = numbered(Path::new("/sys/class/nvme"), "nvme").into_iter()
        .map(|(_, p)| p.join("power/pm_qos_latency_tolerance_us"))
        .filter(|p| p.is_file())
        .filter_map(|p| canonical_in_sysfs(&p))
        .collect();
    v.sort();
    v
}

/// Compressors zswap can use: loaded ones from /proc/crypto plus the usual
/// algorithms present as modules (setting the parameter autoloads them).
fn zswap_compressors() -> Vec<String> {
    let mut v: Vec<String> = Vec::new();
    let crypto = std::fs::read_to_string("/proc/crypto").unwrap_or_default();
    let mut name = String::new();
    for l in crypto.lines() {
        let Some((k, val)) = l.split_once(':') else { continue };
        match k.trim() {
            "name" => name = val.trim().to_owned(),
            "type" if matches!(val.trim(), "scomp" | "acomp" | "compression") && !name.is_empty() && !v.contains(&name) => { v.push(name.clone()); }
            _ => {}
        }
    }
    for a in ["lz4", "lz4hc", "zstd", "lzo", "lzo-rle", "842", "deflate"] {
        if !v.iter().any(|x| x == a) && kmod_available(a, "crypto") { v.push(a.into()); }
    }
    v.retain(|x| x.len() <= 32 && x.bytes().all(|b| b.is_ascii_alphanumeric() || b"_-".contains(&b)));
    v
}

/// Infinity scheduler rewrite (infinity-sched-new, CachyOS tuned-eevdf 7.2.6+): its fair class is a
/// bounded-LIFO queue with a frozen base quantum and exposes no knob, only these debugfs stats.
/// debugfs, like the rows it hides: unprivileged callers cannot tell, root re-checks at write time.
const INFINITY_NEW_STATS: &str = "/sys/kernel/debug/infinity_fair";
fn infinity_new() -> bool { Path::new(INFINITY_NEW_STATS).exists() }

/// EEVDF features whose sched_feat() checks the Infinity rewrite removed from fair.c: still listed
/// in sched/features and writable, but flipping them changes nothing.
const INFINITY_NEW_DEAD_FEATS: &[&str] = &["RUN_TO_PARITY", "PREEMPT_SHORT", "NEXT_BUDDY"];

/// Target::File rows that exist but must not be offered in some states.
fn file_usable(p: &str) -> bool {
    match p {
        // The Infinity rewrite never reads sysctl_sched_base_slice (both files feed it): writes do nothing.
        "/sys/kernel/debug/sched/base_slice_ns" | "/sys/kernel/debug/sched/min_base_slice_ns"
            | "/sys/kernel/debug/sched/tunable_scaling" if infinity_new() => false,
        // Ratio rows only while the system is in ratio mode (the bytes twin reads 0):
        // restoring a ratio of 0 over a bytes configuration would zero both.
        "/proc/sys/vm/dirty_ratio" => read(Path::new("/proc/sys/vm/dirty_bytes")).as_deref() == Some("0"),
        "/proc/sys/vm/dirty_background_ratio" => read(Path::new("/proc/sys/vm/dirty_background_bytes")).as_deref() == Some("0"),
        "/proc/sys/vm/overcommit_ratio" => read(Path::new("/proc/sys/vm/overcommit_kbytes")).as_deref() == Some("0"),
        // Present but empty (and not writable) where EAS cannot run.
        "/proc/sys/kernel/sched_energy_aware" => read(Path::new(p)).is_some_and(|v| !v.is_empty()),
        // BORE kernels (CachyOS) export base_slice_ns read-only and derive it from min_base_slice_ns:
        // a row that can only fail must not be offered.
        "/sys/kernel/debug/sched/base_slice_ns" => {
            use std::os::unix::fs::PermissionsExt;
            std::fs::metadata(p).map_or(true, |m| m.permissions().mode() & 0o222 != 0)
        }
        _ => true,
    }
}

/// Nominal (base) frequency in kHz of the CPU a cpufreq policy belongs to, from acpi_cppc (MHz).
fn cppc_nominal_khz(policy: &Path) -> Option<String> {
    let n = num_suffix(&policy.file_name()?.to_string_lossy(), "policy")?;
    let mhz: u64 = read(&Path::new(CPU_DIR).join(format!("cpu{n}/acpi_cppc/nominal_freq")))?.parse().ok().filter(|m| *m > 0)?;
    Some((mhz * 1000).to_string())
}

/// "1"/"0" for feature `name` in the text of debugfs sched/features (NAME or NO_NAME).
fn sched_feature_state(raw: &str, name: &str) -> Option<&'static str> {
    raw.split_whitespace().find_map(|w| if w == name { Some("1") } else if w.strip_prefix("NO_") == Some(name) { Some("0") } else { None })
}

/// These targets are plain sysfs attributes whose names can be reused after
/// device removal. Do not generalize to command-backed or CPU-policy targets.
pub fn scoped_storage(t: &Tunable) -> bool {
    matches!(t.target, Target::NvmeQueue(..) | Target::NvmeControllerLatency(..) | Target::F2fs(..) | Target::ZramMemLimit(..) | Target::PerBlock(..))
}

/// These numbered slots may point at a different device after a topology change.
pub fn bound_storage(t: &Tunable) -> bool {
    matches!(t.target, Target::NvmeQueue(..) | Target::NvmeControllerLatency(..) | Target::F2fs(..))
}

/// Label the actual attribute selected in this describe, never resolve a
/// second slot just for its display name.
fn storage_label_at(t: &Tunable, path: &Path) -> Option<String> {
    let device = match t.target {
        Target::F2fs(..) => path.parent()?,
        Target::NvmeQueue(..) | Target::NvmeControllerLatency(..) => path.parent()?.parent()?,
        _ => return None,
    };
    let name = device.file_name()?.to_str()?;
    let model = match t.target {
        Target::NvmeQueue(..) => read(&device.join("device/model")),
        Target::NvmeControllerLatency(..) => read(&device.join("model")),
        _ => None,
    };
    Some(match model {
        Some(model) => format!("{} · {} ({name})", t.label, model.trim()),
        None => format!("{} · {name}", t.label),
    })
}


fn storage_token(scope: &str, evidence: &Value) -> String {
    let digest: String = crate::bootlogo::sha256(evidence.to_string().as_bytes())
        .iter().map(|byte| format!("{byte:02x}")).collect();
    format!("{scope}-v1:{digest}")
}

/// Resolve a trusted udev identifier to the same block object as sysfs. Never
/// open the block device. If udev is absent or the link is ambiguous, callers
/// can use the filesystem's current mount incarnation instead.
fn block_id(dir: &Path, block: &Path) -> Option<String> {
    use std::os::unix::fs::{FileTypeExt, MetadataExt};
    let owner = dir.symlink_metadata().ok()?;
    if !owner.is_dir() || owner.uid() != 0 || owner.mode() & 0o022 != 0 { return None; }
    let dev = read(&block.join("dev"))?;
    let (major, minor) = dev.split_once(':')?;
    let expected = libc::makedev(major.parse().ok()?, minor.parse().ok()?);
    let mut found = None;
    for entry in dir.read_dir().ok()?.flatten() {
        let Ok(name) = entry.file_name().into_string() else { continue };
        if !valid_draft_wwid(&format!("uuid.{name}")) { continue; }
        let Ok(link) = entry.path().symlink_metadata() else { continue };
        if !link.is_symlink() || link.uid() != 0 { continue; }
        let Ok(target) = entry.path().metadata() else { continue };
        if !target.file_type().is_block_device() || target.rdev() != expected { continue; }
        if found.replace(name).is_some() { return None; }
    }
    found
}

fn persistent_storage_evidence(t: &Tunable, path: &Path) -> Option<Value> {
    match t.target {
        Target::NvmeQueue(_, slot) | Target::NvmeControllerLatency(slot) => {
            let devices = nvme_namespaces();
            let (serial_ns, namespace) = devices.get(slot)?;
            let wwid = read(&namespace.join("wwid")).filter(|w| valid_draft_wwid(w))?;
            if devices.iter().filter(|(s, _)| s == serial_ns).count() != 1 ||
                devices.iter().filter(|(_, d)| read(&d.join("wwid")).as_deref() == Some(wwid.as_str())).count() != 1 {
                return None;
            }
            Some(json!(["nvme", serial_ns, wwid]))
        }
        Target::F2fs(..) => {
            let name = path.parent()?.file_name()?;
            let block = canonical_in_sysfs(&Path::new("/sys/class/block").join(name))?;
            if !block.join("partition").is_file() { return None; }
            let parent = block.parent()?;
            let wwid = read(&parent.join("wwid")).filter(|w| valid_draft_wwid(w))?;
            if nvme_namespaces().iter().filter(|(_, d)| read(&d.join("wwid")).as_deref() == Some(wwid.as_str())).count() != 1 {
                return None;
            }
            let partition = block_id(Path::new("/dev/disk/by-partuuid"), &block)?;
            let filesystem = block_id(Path::new("/dev/disk/by-uuid"), &block)?;
            Some(json!(["f2fs-nvme-partition", wwid, partition, filesystem]))
        }
        _ => None,
    }
}

/// An opaque profile identity and an opaque identity for the current boot and
/// sysfs inode. Raw identifiers stay inside the helper. The returned stamp is
/// also used for the actual descriptor check immediately before the write.
pub fn storage_binding(t: &Tunable, path: &Path) -> Option<(String, String, Value)> {
    if !bound_storage(t) { return None; }
    let boot = crate::bootguard::boot_id();
    if boot.is_empty() { return None; }
    let stamp = storage_stamp(t, path)?;
    let persistent = persistent_storage_evidence(t, path);
    if !matches!(t.target, Target::F2fs(..)) && persistent.is_none() { return None; }
    if storage_stamp(t, path).as_ref() != Some(&stamp) { return None; }
    let instance = storage_token("session", &json!([boot, t.key, stamp, persistent]));
    let target = persistent.map_or_else(|| instance.clone(), |evidence| {
        storage_token("device", &json!([path.file_name().and_then(|n| n.to_str()), evidence]))
    });
    Some((target, instance, stamp))
}

/// Boot-local incarnation evidence. For NVMe queues also require a non-placeholder
/// namespace WWID. The inode is not a durable physical identifier across boots.
/// Capture is passive; no block-device or PCI configuration file is opened.
pub fn storage_stamp(t: &Tunable, path: &Path) -> Option<Value> {
    if !scoped_storage(t) || !files(t).iter().any(|p| p == path) { return None; }
    let mut stamp = storage_stamp_at(Path::new("/sys"), path, matches!(t.target, Target::NvmeQueue(..)))?;
    if matches!(t.target, Target::NvmeControllerLatency(..)) {
        stamp["controller_identity"] = json!(storage_token("device", &persistent_storage_evidence(t, path)?));
    }
    Some(stamp)
}

fn storage_stamp_at(root: &Path, path: &Path, nvme: bool) -> Option<Value> {
    use std::os::unix::fs::MetadataExt;
    let real = path.canonicalize().ok()?;
    if !real.starts_with(root) || real == root { return None; }
    let parent = real.parent()?;
    let first = std::fs::metadata(&real).ok()?;
    let dir = std::fs::metadata(parent).ok()?;
    if !first.is_file() || !dir.is_dir() { return None; }
    let wwid = if nvme {
        if parent.file_name()?.to_str()? != "queue" { return None; }
        Some(read(&parent.parent()?.join("wwid")).filter(|w| valid_draft_wwid(w))?)
    } else { None };
    let second = std::fs::metadata(&real).ok()?;
    let dir2 = std::fs::metadata(parent).ok()?;
    if path.canonicalize().ok()? != real || (first.dev(), first.ino()) != (second.dev(), second.ino())
        || (dir.dev(), dir.ino()) != (dir2.dev(), dir2.ino()) { return None; }
    Some(json!({"path":real,"dev":first.dev(),"ino":first.ino(),"parent_dev":dir.dev(),"parent_ino":dir.ino(),"wwid":wwid}))
}

pub fn gc_peer(path: &Path, attr: &str) -> Result<u64, String> {
    read_trimmed(&path.with_file_name(attr)).ok().and_then(|s| s.parse().ok())
        .ok_or_else(|| format!("cannot verify F2FS {attr}"))
}

// A failed first write or an external edit must not invert the live pair.
pub fn check_gc_write(t: &Tunable, path: &Path, value: &str) -> Result<(), String> {
    let millis = || value.parse::<u64>().map_err(|_| "invalid F2FS sleep time");
    let valid = match t.target {
        Target::F2fs("gc_min_sleep_time", _) => millis()? <= gc_peer(path, "gc_max_sleep_time")?,
        Target::F2fs("gc_max_sleep_time", _) => millis()? >= gc_peer(path, "gc_min_sleep_time")?,
        _ => true,
    };
    if valid { Ok(()) } else { Err("F2FS GC sleep bounds changed before write".into()) }
}

/// An original that means nothing any more. The async depth is a limit of the disk scheduler: with "none" the
/// kernel refuses every write to it (EINVAL) and has put its own default back when the scheduler went away.
/// A device, an interrupt or a mounted file system that went away took its own value with it.
pub fn restore_moot(t: &Tunable, path: &Path) -> bool {
    target_gone(path) || matches!(t.target, Target::PerBlock("async_depth")) && no_disk_scheduler(path)
}

/// The file went away for good, and the value written to it as well: whatever comes back in its place starts with the
/// kernel's own. True for a device on a real bus, a virtual block device, an interrupt, a mounted file system, and the
/// settings of a disk scheduler or CPU governor that is no longer the chosen one. Not for what returns with its old value
/// or cannot be told: the files of a CPU that is offline, debugfs, firmware limits, a network interface with a new name.
pub fn target_gone(path: &Path) -> bool {
    if !not_there(path) { return false; }
    if let Some(owner) = choice_dir(path) { return owner != "schedutil"; }  // schedutil keeps its values for the next time
    let Some(dir) = path.parent() else { return false };
    let under = |roots: &[&str]| roots.iter().any(|r| dir.starts_with(r));
    if under(&["/proc/irq", "/sys/fs/ext4", "/sys/fs/btrfs", "/sys/fs/f2fs",
               "/sys/devices/virtual/bdi", "/sys/devices/virtual/block", "/sys/devices/virtual/nvme-subsystem"]) { return not_there(dir); }
    if !dir.strip_prefix("/sys/devices").is_ok_and(|p| p.to_str().is_some_and(|p| p.starts_with("pci"))) { return false; }
    // A renamed interface leaves the `net` directory of its device where it was.
    if let Some(net) = dir.ancestors().find(|a| a.file_name().is_some_and(|n| n == "net")) { return not_there(net); }
    // Attribute groups come and go on a device that stays.
    let device = if dir.file_name().is_some_and(|n| n == "power" || n == "link") { dir.parent().unwrap_or(dir) } else { dir };
    not_there(device)
}

/// The file belonged to a disk scheduler or CPU governor and went away with it.
pub fn left_with_choice(path: &Path) -> bool { choice_dir(path).is_some() && not_there(path) }

/// Not there. An error that says anything else is no proof of that.
fn not_there(p: &Path) -> bool { std::fs::symlink_metadata(p).is_err_and(|e| e.kind() == std::io::ErrorKind::NotFound) }

/// The directory that only exists while its disk scheduler (`iosched`) or CPU governor is the chosen one.
fn choice_dir(path: &Path) -> Option<&str> {
    let dir = path.parent()?;
    let name = dir.file_name()?.to_str()?;
    let governor = ["ondemand", "conservative", "schedutil"].contains(&name) && dir.starts_with(Path::new(CPU_DIR).join("cpufreq"));
    (governor || name == "iosched" && dir.starts_with("/sys/devices")).then_some(name)
}

/// Keys that share one file, each with a part of its own (the scheduler's feature bits): an original per key.
/// Any other two keys on one file are names of the same value.
pub fn part_of_file(t: &Tunable) -> bool { matches!(t.target, Target::SchedFeature(_)) }

/// Use the actual opened attribute descriptor for the write. Checking a path
/// and then calling the normal writer would reopen it after a hotplug race.
/// No truncate on open: the identity is checked before the first write.
pub fn write_scoped_storage(t: &Tunable, path: &Path, data: &str, expected: &Value) -> Result<(), String> {
    Ok(try_write_scoped_storage(t, path, data, expected)?)
}

/// `write_scoped_storage` with the reason as a code.
pub fn try_write_scoped_storage(t: &Tunable, path: &Path, data: &str, expected: &Value) -> Result<(), Refusal> {
    use std::io::Write;
    use std::os::unix::fs::{MetadataExt, OpenOptionsExt};
    end_read_pass();
    if storage_stamp(t, path).as_ref() != Some(expected) { return Err("storage target identity changed".into()); }
    let real = Path::new(expected["path"].as_str().ok_or("storage stamp path missing")?);
    let mut fd = std::fs::OpenOptions::new().write(true).custom_flags(libc::O_NOFOLLOW | libc::O_CLOEXEC)
        .open(real).map_err(|e| WriteError::plain(&e))?;
    let meta = fd.metadata().map_err(|e| WriteError::plain(&e))?;
    if !meta.is_file() || expected["dev"].as_u64() != Some(meta.dev()) || expected["ino"].as_u64() != Some(meta.ino())
        || storage_stamp(t, path).as_ref() != Some(expected) {
        return Err("storage descriptor no longer matches the planned target".into());
    }
    check_gc_write(t, path, data)?;
    check_device_limit(t, path, data)?;
    let n = retry_busy(busy_errno(t), || fd.write(data.as_bytes()).map_err(|e| WriteError::plain(&e)))?;
    if n != data.len() { return Err("short sysfs write".into()); }
    if storage_stamp(t, path).as_ref() != Some(expected) { return Err("storage target changed during write; result unknown".into()); }
    Ok(())
}

/// A failed write: the kernel's error number, where it gave one, and the text for people.
struct WriteError { errno: Option<i32>, text: String }

impl WriteError {
    fn refused(text: String) -> Self { WriteError { errno: None, text } }
    fn plain(e: &std::io::Error) -> Self { WriteError { errno: e.raw_os_error(), text: e.to_string() } }
    fn io(path: &str, e: &std::io::Error) -> Self { WriteError { errno: e.raw_os_error(), text: format!("{path}: {e}") } }
}
impl From<WriteError> for String { fn from(e: WriteError) -> String { e.text } }
impl From<WriteError> for Refusal {
    // Without an error number it was a check of ours that said no.
    fn from(e: WriteError) -> Refusal { match e.errno { Some(n) => Refusal::os(n, e.text), None => Refusal::new(Code::Refused, e.text).by("centurion") } }
}

/// The error that only means "not now": F2FS while the volume works, a disk while its scheduler or queues are being changed.
fn busy_errno(t: &Tunable) -> Option<i32> {
    match t.target {
        Target::F2fs(..) | Target::F2fsAll(_) => Some(libc::EAGAIN),
        Target::PerBlock("scheduler" | "nr_requests") | Target::NvmeQueue("scheduler" | "nr_requests", _) => Some(libc::EBUSY),
        _ => None,
    }
}

/// Up to three tries, 50 ms apart, while the write fails with `busy`. Any other error is final.
fn retry_busy<T>(busy: Option<i32>, mut write: impl FnMut() -> Result<T, WriteError>) -> Result<T, WriteError> {
    for _ in 0..2 {
        match write() { Err(e) if busy.is_some() && e.errno == busy => std::thread::sleep(std::time::Duration::from_millis(50)), r => return r }
    }
    write()
}

/// The most one file of the row takes, where the device says so. None: no such limit, or it cannot be read.
pub fn file_ceiling(t: &Tunable, f: &Path) -> Option<i64> {
    match t.target {
        Target::PerBlock("max_sectors_kb") => nvme_request_limits(f).map(|(_, max)| max),
        Target::Glob(_) if t.key == "disk.sata_queue_depth" => {
            let device = f.parent()?.canonicalize().ok()?;
            let host = device.ancestors().find(|d| d.file_name().and_then(|n| n.to_str()).is_some_and(|n| num_suffix(n, "host").is_some()))?;
            parse_int(&read(&host.join("scsi_host").join(host.file_name()?).join("can_queue"))?).filter(|n| *n > 0)
        }
        Target::File(_) if matches!(t.key, "nvme.poll_queues" | "nvme.write_queues") => i64::try_from(possible_cpus().len()).ok().filter(|n| *n > 0),
        _ => None,
    }
}

/// The most any device of the row takes. A smaller one refuses for itself when it is written.
pub fn row_ceiling(t: &Tunable, fs: &[PathBuf]) -> Option<i64> {
    fs.iter().map(|f| file_ceiling(t, f)).collect::<Option<Vec<_>>>()?.into_iter().max()
}

/// Root's copy of whether the firmware holds turbo off, for callers that may not read the register.
const TURBO_OFF: &str = "firmware#turbo_off";

/// intel_pstate only: the firmware switched turbo off itself (IA32_MISC_ENABLE bit 38). no_turbo reads 0 all the same.
fn turbo_off_in_firmware(fs: &[PathBuf]) -> bool {
    if !fs.iter().any(|f| f.ends_with("intel_pstate/no_turbo")) { return false; }
    if unsafe { libc::geteuid() } == 0 { return crate::intel_uv::turbo_off_in_firmware() == Some(true); }
    root_snapshot().is_some_and(|m| m.get(TURBO_OFF) == Some(&Value::Bool(true)))
}

/// Why the row cannot take `value` whatever is written: something below Linux decides over it. Asking intel_pstate for
/// turbo while the firmware holds it off fails and sets no_turbo to 1 on top.
pub fn held_by_firmware(t: &Tunable, value: &str, fs: &[PathBuf]) -> Option<Refusal> {
    (matches!(t.target, Target::Boost) && value == "1" && turbo_off_in_firmware(fs))
        .then(|| Refusal::new(Code::HeldBySystem, "the firmware has switched turbo off (MSR 0x1A0 bit 38); Linux cannot switch it on").tried(value).by("firmware"))
}

/// The device's own limit, read right before the write: an earlier row can have changed the scheduler.
fn check_device_limit(t: &Tunable, f: &Path, data: &str) -> Result<(), Refusal> {
    let Ok(want) = data.parse::<i64>() else { return Ok(()) };
    let above = |max: i64, by: &str, text: String| Refusal::new(Code::OutOfRange, format!("{}: {text}", f.display())).tried(data).limit(None, Some(max)).by(by);
    if let Some(max) = file_ceiling(t, f).filter(|max| want > *max) { return Err(above(max, "driver", format!("{want} is above this device's limit of {max}"))); }
    if matches!(t.target, Target::PerBlock("nr_requests") | Target::NvmeQueue("nr_requests", _)) && no_disk_scheduler(f) {
        if let Some(max) = drive_queue(f).filter(|max| want > *max) {
            return Err(above(max, scheduler_key(t), format!("{want} is above the drive's own queue of {max}; more needs an I/O scheduler")));
        }
    }
    Ok(())
}

/// The row that sets the scheduler of the disks `t` writes to.
fn scheduler_key(t: &Tunable) -> &'static str {
    match t.target { Target::NvmeQueue(_, 0) => "blk.nvme1.scheduler", Target::NvmeQueue(..) => "blk.nvme2.scheduler", _ => "blk.scheduler" }
}

/// Requests the drive's own queue holds: the limit of nr_requests while no scheduler is set. `f`: a file of the disk's queue/.
pub fn drive_queue(f: &Path) -> Option<i64> {
    parse_int(&read(&f.parent()?.parent()?.join("mq/0/nr_tags"))?).filter(|n| *n > 0)
}

/// Whether the disk of this queue file runs without a scheduler. False when that cannot be read.
fn no_disk_scheduler(f: &Path) -> bool {
    read(&f.with_file_name("scheduler")).is_some_and(|s| s.trim() == "none" || s.contains("[none]"))
}

/// Writes one tunable value to one concrete target, dispatching the targets
/// that are not plain files. Everything else goes through write_checked.
pub fn write_value(t: &Tunable, f: &Path, data: &str) -> Result<(), String> { Ok(try_write_value(t, f, data)?) }

/// `write_value` with the reason as a code.
pub fn try_write_value(t: &Tunable, f: &Path, data: &str) -> Result<(), Refusal> {
    end_read_pass();
    let by_tool = |r: Result<(), String>| r.map_err(Refusal::from);
    match t.target {
        Target::WifiPowerSave => by_tool(wifi_set(f, data)),
        Target::EthWol => by_tool(wol_set(f, data)),
        Target::EthEee => by_tool(eee_set(f, data)),
        Target::NpuMode => by_tool(crate::npu::set_mode(f, data)),
        Target::DiskApm(_) => by_tool(apm_set(f, data)),
        Target::SchedExt | Target::SchedExtMode if f == Path::new(crate::scx::STATE) => by_tool(crate::scx::write(data)),
        Target::SchedExt | Target::SchedExtMode => Err("invalid scheduler transaction target".into()),
        Target::SchedFeature(n) => {
            if data != n && data.strip_prefix("NO_") != Some(n) { return Err(format!("{data}: not a state of {n}").into()); }
            Ok(try_write_checked(f, data)?)
        }
        Target::DirtyBytes { ratio, .. } if data.starts_with("ratio:") => Ok(try_write_checked(Path::new(ratio), &data[6..])?),
        _ if f.file_name().is_some_and(|name| name == "energy_performance_preference") => Ok(try_write_checked(f, epp_mode(data))?),
        _ => {
            if data == "0" && f.ends_with("intel_pstate/no_turbo") {
                if let Some(why) = held_by_firmware(t, "1", &[f.to_owned()]) { return Err(why); }
            }
            check_device_limit(t, f, data)?;
            Ok(retry_busy(busy_errno(t), || try_write_checked(f, data))?)
        }
    }
}

// ── concrete files per tunable ────────────────────────────────────────────

/// Every concrete file the tunable writes. Empty = not available here.
pub fn files(t: &Tunable) -> Vec<PathBuf> {
    resolved(|r| r.files.get(t.key).cloned(), |r, v| { r.files.insert(t.key, v); }, || find_files(t))
}

fn find_files(t: &Tunable) -> Vec<PathBuf> {
    if !vendor_ok(t) { return vec![]; }
    let existing = |p: PathBuf| if p.is_file() { vec![p] } else { vec![] };
    match t.target {
        // smt/control also reports notsupported / forceoff / notimplemented: not writable then.
        Target::File(p) if p.ends_with("/smt/control") =>
            if matches!(read(Path::new(p)).as_deref(), Some("on") | Some("off")) { vec![PathBuf::from(p)] } else { vec![] },
        Target::File(p) if !file_usable(p) => vec![],
        Target::File(p) => existing(PathBuf::from(p)),
        Target::Column(p, _) => existing(PathBuf::from(p)),
        Target::NvmeTempWarn => nvme_temp_warn_files(Path::new("/sys/class/nvme")),
        Target::NvmeTempWarnOf(slot) => nvme_temp_warn_of(nvme_controller(slot)),
        Target::NetQueueAttr(attr) => nic_queue_files(attr),
        Target::AnyFile(list) => list.iter().map(PathBuf::from).find(|p| p.is_file()).into_iter().collect(),
        Target::PciRuntimePm => pci_runtime_files(),
        Target::UsbRuntimePm => usb_runtime_files(),
        Target::UsbAutosuspendMs => usb_pm_files("power/autosuspend_delay_ms"),
        Target::AhciPortRuntime => ahci_port_files(),
        Target::AhciDisk(a) => ahci_disk_files(a),
        Target::DiskApm(i) => disk_apm_files(i),
        Target::AmdgpuAbm => amdgpu_abm_files(),
        Target::Rfkill(k) => rfkill_files(k),
        Target::ScsiHost(a) => scsi_host_files(a),
        Target::NvmeLatency => nvme_latency_files(),
        Target::NvmeControllerLatency(slot) => nvme_namespaces().get(slot).map(|(_, d)| {
            let n = d.file_name().and_then(|n| n.to_str()).unwrap_or("");
            let ctl = n.rsplit_once('n').map(|(c, _)| c).unwrap_or("");
            Path::new("/sys/class/nvme").join(ctl).join("power/pm_qos_latency_tolerance_us")
        }).filter(|p| p.is_file()).and_then(|p| canonical_in_sysfs(&p)).into_iter().collect(),
        Target::NvmeQueue(f, slot) => nvme_slot_path(slot, &format!("queue/{f}")),
        Target::F2fs(f, slot) => f2fs_slot_path(slot, f),
        Target::ZramMemLimit(slot) => zram_slot_path(slot),
        Target::NetQueueMask(attr) => if has_domains() { nic_queue_files(attr) } else { vec![] },
        Target::DirtyBytes { bytes, .. } => existing(PathBuf::from(bytes)),
        // scaling_governor / energy_performance_preference: on a 2+ CCD chip the
        // per-CCD override rows below cover the same file set (and always run
        // after this row, so leaving both visible just invites setting one and
        // wondering why the other value stuck). Hide the global row there and
        // point people at Governor/EPP · CCDn instead; a single-CCD chip has no
        // such rows, so the global one is the only way to set this and stays.
        Target::PerPolicy(f) if ccx_groups().len() > 1 => { let _ = f; vec![] }
        Target::PerPolicy(f) => policies().into_iter().map(|p| p.join(f)).filter(|p| p.is_file()).collect(),
        Target::MinFreq => policies().into_iter().map(|p| p.join("scaling_min_freq")).filter(|p| p.is_file()).collect(),
        Target::FloorFreq => policies().into_iter().map(|p| p.join("amd_pstate_floor_freq")).filter(|p| p.is_file()).collect(),
        Target::SchedFeature(name) => {
            let f = PathBuf::from("/sys/kernel/debug/sched/features");
            // Unreadable (unprivileged) = cannot tell; root re-checks at write time.
            match read(&f) {
                _ if INFINITY_NEW_DEAD_FEATS.contains(&name) && infinity_new() => vec![],
                Some(raw) if sched_feature_state(&raw, name).is_none() => vec![],
                _ => existing(f),
            }
        }
        Target::PerCcdCpu(f, ccd) => ccx_groups().into_iter().find(|g| g.index == ccd)
            .into_iter().flat_map(|g| g.cpus.into_iter())
            .map(|c| Path::new(CPU_DIR).join(format!("cpu{c}/{f}"))).filter(|p| p.is_file()).collect(),
        Target::PerCcdPolicy(f, ccd) => ccd_policies(ccd).into_iter().map(|p| p.join(f)).filter(|p| p.is_file()).collect(),
        Target::Boost => {
            let per: Vec<_> = policies().into_iter().map(|p| p.join("boost")).filter(|p| p.is_file()).collect();
            if !per.is_empty() { return per; }
            let global = existing(Path::new(CPU_DIR).join("cpufreq/boost"));
            if !global.is_empty() { return global; }
            existing(Path::new(CPU_DIR).join("intel_pstate/no_turbo"))
        }
        Target::PerCoreType(f, ct) => policies_within(&core_type_cpus(ct)).into_iter().map(|p| p.join(f)).filter(|p| p.is_file()).collect(),
        Target::PerCpu(f) => cpus().into_iter().map(|(_, c)| c.join(f)).filter(|p| p.is_file()).collect(),
        Target::Uncore(f) => uncore_files(f),
        Target::RaplWatts(n) => rapl_files(n),
        Target::TccOffset => tcc_files(),
        Target::IntelGt { i915, xe } => intel_gt_files(i915, xe),
        Target::X3d => x3d_mode_path().into_iter().collect(),
        Target::CState => cpus().into_iter()
            .flat_map(|(_, c)| numbered(&c.join("cpuidle"), "state"))
            .map(|(_, s)| s.join("disable"))
            .filter(|p| p.is_file())
            .collect(),
        // A drive without TRIM (discard_max_hw_bytes 0) takes no discard size: it is not part of the row.
        Target::PerBlock(f) => block_devs().into_iter().map(|d| d.join("queue").join(f)).filter(|p| p.is_file())
            .filter(|p| f != "discard_max_bytes" || has_discard(p))
            .filter_map(|p| canonical_in_sysfs(&p)).collect(),
        Target::Mce => numbered(Path::new("/sys/devices/system/machinecheck"), "machinecheck").into_iter()
            .map(|(_, p)| p.join("check_interval")).filter(|p| p.is_file()).collect(),
        Target::AmdgpuDpm => amdgpu_dpm_files(),
        Target::PciLatency => pci_config_files_writable(),
        Target::WqCpumask => if has_domains() {
            existing(PathBuf::from("/sys/devices/virtual/workqueue/cpumask"))
        } else { vec![] },
        Target::WatchdogCpumask => if has_domains() { existing(PathBuf::from(WATCHDOG_CPUMASK)) } else { vec![] },
        Target::Irq | Target::DeviceIrq(_) | Target::NvmeIrq(_) => irq_split(t).0,
        Target::WifiPowerSave => wifi_ifaces(),
        Target::EthWol => eth_ifaces(),
        Target::NetIf(a) => net_if_files(Path::new("/sys/class/net"), a),
        Target::BtrfsDiscard(a) => btrfs_discard_files(Path::new("/sys/fs/btrfs"), a),
        Target::F2fsAll(a) => f2fs_all_files(Path::new("/sys/fs/f2fs"), a).iter().filter_map(|p| canonical_in_sysfs(p)).collect(),
        Target::SchedDomain(level, a) => sched_domain_files(Path::new("/sys/kernel/debug/sched/domains"), level, a),
        // An NPU whose driver has no power modes is left out; one this user may not open stays (root can).
        Target::NpuMode => crate::npu::devices().into_iter()
            .filter(|d| !crate::npu::mode(d).is_err_and(|e| e.kind() != std::io::ErrorKind::PermissionDenied)).collect(),
        Target::EthEee => eth_ifaces().into_iter().filter(|p| eee_get(p).is_some()).collect(),
        Target::PciAspm => pci_aspm_files(),
        Target::PciAspmNvme(slot) => nvme_pci(slot).map(|dev| pci_aspm_files().into_iter().filter(|f| aspm_device(f) == Some(&dev)).collect()).unwrap_or_default(),
        Target::PciAspmNetwork => pci_aspm_files().into_iter()
            .filter(|f| aspm_device(f).and_then(|d| read(&d.join("class"))).is_some_and(|c| c.starts_with("0x02"))).collect(),
        Target::PciLinkClkpm => pci_link_files(CLKPM_FILES),
        Target::Glob(patterns) => glob_files(Path::new("/"), patterns).iter().filter_map(|p| canonical_in_sysfs(p)).collect::<BTreeSet<_>>().into_iter().take(GLOB_MAX).collect(),
        Target::PcieLinkCap(slot) => pcie_cap_files(slot),
        Target::SchedExt | Target::SchedExtMode => if crate::scx::available().is_empty() && !crate::scx::active() { vec![] } else { vec![PathBuf::from(crate::scx::STATE)] },
        Target::CcdPark => {
            // Stays available while a CCD is parked, so "none" can bring it back.
            let parked = online_cpus().len() < present_cpus().len();
            if !has_domains() && !parked { return vec![]; }
            cpus().into_iter().map(|(_, c)| c.join("online")).filter(|p| p.is_file()).collect()
        }
    }
}

fn epp_options(targets: &[PathBuf]) -> Vec<String> {
    let mut choices = common_list(targets, "energy_performance_available_preferences");
    choices.retain(|o| o != "custom");
    choices
}

/// The words every target's neighbour `file` lists; none when one of them cannot be read.
fn common_list(targets: &[PathBuf], file: &str) -> Vec<String> {
    let mut lists = targets.iter().map(|p| read(&p.with_file_name(file)));
    let Some(Some(first)) = lists.next() else { return vec![] };
    let mut choices: Vec<_> = first.split_whitespace().map(str::to_owned).collect();
    for other in lists {
        let Some(other) = other else { return vec![] };
        choices.retain(|o| other.split_whitespace().any(|v| v == o));
    }
    choices
}

/// Workqueue affinity scopes, narrowest first.
fn affinity_scopes(sharded: bool) -> Vec<String> {
    ["cpu", "smt", "cache", "cache_shard", "numa", "system"].into_iter().filter(|v| sharded || *v != "cache_shard").map(str::to_owned).collect()
}

/// The steps between the named EPP values: (named value they follow, value, label).
const EPP_STEPS: &[(&str, &str, &str)] = &[
    ("performance", "64", "64 (close to performance)"),
    ("performance", "96", "96 (close to balance_performance)"),
    ("balance_performance", "160", "160 (between balance_performance and balance_power)"),
];

/// Whether every policy takes a number from 0 to 255 as EPP. amd-pstate (7.1+) says so with "custom" in its list
/// (the word itself cannot be written); intel_pstate needs a CPU with HWP EPP. A list without balance_performance
/// is that of a policy whose governor pins EPP: anything above 0 is refused there.
fn raw_epp(targets: &[PathBuf]) -> bool {
    let hwp_epp = || crate::cpuinfo_head().lines().any(|l| l.starts_with("flags") && l.split_whitespace().any(|f| f == "hwp_epp"));
    !targets.is_empty() && targets.iter().all(|p| {
        let list = read(&p.with_file_name("energy_performance_available_preferences")).unwrap_or_default();
        let has = |w: &str| list.split_whitespace().any(|o| o == w);
        has("balance_performance")
            && (has("custom") || (read(&p.with_file_name("scaling_driver")).as_deref() == Some("intel_pstate") && hwp_epp()))
    })
}

/// (value, label) of an EPP row: the names every policy takes and, where numbers are taken, the steps in between.
fn epp_choices(targets: &[PathBuf]) -> Vec<(String, String)> {
    let raw = raw_epp(targets);
    let mut out = Vec::new();
    for name in epp_options(targets) {
        let steps = EPP_STEPS.iter().filter(|(after, _, _)| raw && *after == name).map(|(_, v, l)| ((*v).to_owned(), (*l).to_owned()));
        let steps: Vec<_> = steps.collect();
        out.push((name.clone(), name));
        out.extend(steps);
    }
    out
}

/// The name the driver gives an EPP number, else the number itself; None for anything that is no number up to 255.
/// Written as a number a named value would read back as its name.
fn epp_number(s: &str, intel: bool) -> Option<String> {
    let n: u8 = s.parse().ok()?;
    Some(match n {
        0 => "performance".into(),
        128 => "balance_performance".into(),
        191 if !intel => "balance_power".into(),
        192 if intel => "balance_power".into(),
        255 => "power".into(),
        n => n.to_string(),
    })
}

/// A value for these EPP files that is no listed option: a number, where the driver takes numbers.
fn epp_raw_value(targets: &[PathBuf], s: &str, intel: bool) -> Option<String> {
    let v = epp_number(s, intel).filter(|_| raw_epp(targets))?;
    (v.parse::<u8>().is_ok() || epp_options(targets).contains(&v)).then_some(v)
}

/// The words of a bracketed list, or `fallback` where there is none to read.
fn listed_or(raw: Option<&str>, fallback: &[&str]) -> Vec<String> {
    let live = raw.map(|s| parse_bracketed(s).1).unwrap_or_default();
    if live.is_empty() { fallback.iter().map(|s| (*s).to_owned()).collect() } else { live }
}

/// Live option list (value, label).
pub fn options(t: &Tunable) -> Vec<(String, String)> {
    let same = |v: Vec<String>| v.into_iter().map(|s| (s.clone(), s)).collect();
    match (t.options, t.target) {
        // Older kernels do not know the name.
        (Options::Fixed(o), Target::ScsiHost("link_power_management_policy")) if kernel_version() < (5, 0) =>
            same(o.iter().filter(|s| **s != "min_power_with_partial").map(|s| (*s).to_owned()).collect()),
        (Options::Fixed(o), _) => o.iter().map(|s| ((*s).to_string(), (*s).to_string())).collect(),
        (Options::ListFile("energy_performance_available_preferences"), _) => {
            // Governors can differ between CCDs and even across policies in one CCD.
            // Offer only values accepted by every policy this row will change.
            epp_choices(&files(t))
        }
        (Options::ListFile(f), _) => same(common_list(&files(t), f)),
        (Options::ListAt(f), _) => same(read(Path::new(f)).map(|s| s.split_whitespace().map(str::to_owned).collect()).unwrap_or_default()),
        (Options::Special, Target::SchedExt) => {
            let mut v = vec![("none".to_string(), "none (kernel fair scheduler)".to_string())];
            v.extend(crate::scx::available().into_iter().map(|n| (n.to_string(), format!("scx_{n}"))));
            v
        }
        (Options::Special, Target::PerBlock("write_cache")) =>
            vec![("back".into(), "back (send flushes)".into()), ("through".into(), "through (no flushes)".into())],
        (Options::Special, Target::File(p)) if p.ends_with("default_qdisc") => {
            // pfifo_fast is part of the core; the others are sch_* modules.
            let mut v = vec!["pfifo_fast".to_string()];
            for q in ["fq", "fq_codel", "cake"] {
                if kmod_available(&format!("sch_{q}"), "net/sched") { v.push(q.into()); }
            }
            // Keep whatever is set now selectable even if we could not see its module.
            if let Some(cur) = read(Path::new(p)) { if !v.contains(&cur) { v.push(cur); } }
            same(v)
        }
        (Options::Special, Target::File(p)) if p.ends_with("zswap/parameters/compressor") => {
            let mut v = zswap_compressors();
            if let Some(cur) = read(Path::new(p)) { if !cur.is_empty() && !v.contains(&cur) { v.push(cur); } }
            same(v)
        }
        (Options::Special, Target::File(p)) if p.ends_with("default_affinity_scope") => {
            // An older kernel refuses cache_shard (EINVAL).
            let sharded = Path::new(p).with_file_name("cache_shard_size").is_file() || read(Path::new(p)).as_deref() == Some("cache_shard");
            same(affinity_scopes(sharded))
        }
        (Options::Special, Target::File(p)) if p.ends_with("tcp_congestion_control") => {
            // Loaded algorithms, plus bbr when its module exists (writing it autoloads it).
            let mut v: Vec<String> = read(Path::new("/proc/sys/net/ipv4/tcp_available_congestion_control"))
                .map(|s| s.split_whitespace().map(str::to_owned).collect()).unwrap_or_default();
            if !v.iter().any(|x| x == "bbr") && kmod_available("tcp_bbr", "net/ipv4") { v.push("bbr".into()); }
            same(v)
        }
        (Options::BracketedOr(fallback), _) => {
            let raw = files(t).first().and_then(|f| read(f));
            let copy = || copied(&debugfs_snapshot()?, &options_key(t));
            same(listed_or(raw.or_else(copy).as_deref(), fallback))
        }
        (Options::Bracketed, Target::File(p)) => same(read(Path::new(p)).map(|s| parse_bracketed(&s).1).unwrap_or_default()),
        (Options::Bracketed, Target::IntelGt { .. }) =>
            same(files(t).first().and_then(|f| read(f)).map(|s| parse_bracketed(&s).1).unwrap_or_default()),
        (Options::Bracketed, Target::NvmeQueue(_, _)) =>
            same(files(t).first().and_then(|f| read(f)).map(|s| parse_bracketed(&s).1).unwrap_or_default()),
        (Options::Bracketed, Target::PerBlock(_) | Target::Glob(_)) => {
            // Options every disk supports (a preset must be writable everywhere).
            let mut common: Option<Vec<String>> = None;
            for f in files(t) {
                let o: Vec<String> = read(&f).map(|s| parse_bracketed(&s).1).unwrap_or_default().iter().map(|o| policy_name(o).to_owned()).collect();
                common = Some(match common { None => o, Some(c) => c.into_iter().filter(|x| o.contains(x)).collect() });
            }
            same(common.unwrap_or_default())
        }
        (Options::Special, Target::MinFreq) | (Options::Special, Target::FloorFreq) => {
            let mut v = Vec::new();
            // amd-pstate only; intel_pstate has no such file.
            if policies().first().is_some_and(|p| p.join("amd_pstate_lowest_nonlinear_freq").is_file()) {
                v.push(("lowest_nonlinear".into(), "lowest_nonlinear (efficient floor)".into()));
            }
            v.push(("cpuinfo_min".into(), "cpuinfo_min (hardware minimum)".into()));
            if matches!(t.target, Target::FloorFreq) && policies().first().and_then(|p| cppc_nominal_khz(p)).is_some() {
                v.insert(0, ("nominal".into(), "nominal (kernel default)".into()));
            }
            v
        }
        (Options::Special, Target::CState) => {
            let names = cstate_names();
            let mut v = vec![("all".to_string(), "all enabled".to_string())];
            for i in (0..names.len().saturating_sub(1)).rev() {
                v.push((i.to_string(), format!("≤ {} (disable deeper)", names[i])));
            }
            v
        }
        (Options::Special, Target::PciLatency) => vec![("tuned".into(), "tuned (00 / 80 / 20)".into())],
        (Options::Special, Target::NetQueueMask(_)) => {
            let mut v = vec![("off".to_string(), "off (0, kernel handles queue)".to_string()),
                             ("all".to_string(), "all CPUs".to_string())];
            v.extend(role_options(&ccx_groups(), false));
            v
        }
        (Options::Special, Target::PciAspmNvme(_) | Target::PciAspmNetwork) => {
            let deeper = files(t).iter().any(|f| !f.ends_with("l1_aspm"));
            let mut v = vec![("off".to_string(), "off".to_string()), ("l1".to_string(), "l1".to_string())];
            if deeper { v.push(("l1ss".to_string(), "l1ss".to_string())); }
            v
        }
        (Options::Special, Target::WqCpumask | Target::WatchdogCpumask | Target::Irq | Target::DeviceIrq(_) | Target::NvmeIrq(_)) => {
            let mut v = vec![("all".to_string(), "all CPUs (stock)".to_string())];
            v.extend(role_options(&ccx_groups(), false));
            v
        }
        (Options::Special, Target::CcdPark) => {
            let mut v = vec![("none".to_string(), "none (all CPUs online)".to_string())];
            v.extend(role_options(&ccx_groups(), true).into_iter().map(|(k, l)| (k, format!("park {l}"))));
            // The parked CCD is invisible to ccx_groups(): keep its option.
            if let Some((role, label, _)) = parked_record() {
                let role = canonical_ccd(&role);
                if !v.iter().any(|(k, _)| *k == role) { v.push((role, label)); }
            }
            v
        }
        _ => vec![],
    }
}

fn bool_norm(raw: &str) -> Option<&'static str> {
    match raw.trim() {
        "1" | "Y" | "y" | "on" | "true" => Some("1"),
        "0" | "N" | "n" | "off" | "false" => Some("0"),
        _ => None,
    }
}

/// Raw file content -> the value that writes it back unchanged.
fn restorable(raw: &str) -> String {
    if raw.contains('[') || raw.contains('(') { parse_bracketed(raw).0.unwrap_or_else(|| raw.to_owned()) } else { raw.to_owned() }
}

/// CPPC reports both the selected mode and its effective bias in one string.
fn epp_mode(raw: &str) -> &str {
    if raw.strip_prefix("dynamic(profile:").and_then(|s| s.strip_suffix(')')).is_some() {
        "dynamic"
    } else {
        raw
    }
}

fn restorable_at(path: &Path, raw: &str) -> String {
    if !path.file_name().is_some_and(|name| name == "energy_performance_preference") {
        return restorable(raw);
    }
    // If the effective bias isn't one of the named values, amd-pstate prints
    // a number even in dynamic mode. Only a dynamic policy has this child.
    if raw.parse::<u8>().is_ok() {
        let profile = (|| {
            let policy = path.parent()?;
            let cpu = policy.file_name()?.to_str()?.strip_prefix("policy")?;
            let profiles = policy.parent()?.parent()?.join(format!("cpu{cpu}/platform-profile"));
            Some((profiles, format!("amd-pstate-epp-cpu{cpu}")))
        })();
        if let Some((profiles, name)) = profile {
            if std::fs::read_dir(profiles).into_iter().flatten().flatten()
                .any(|entry| read(&entry.path().join("name")).as_deref() == Some(name.as_str())) {
                return "dynamic".into();
            }
        }
    }
    epp_mode(raw).to_owned()
}

fn parse_int(raw: &str) -> Option<i64> {
    let s = raw.trim();
    match s.strip_prefix("0x") { Some(h) => i64::from_str_radix(h, 16).ok(), None => s.parse().ok() }
}

/// Current value in preset terms; "mixed" if per-file values differ; None if unreadable. Without root a row only
/// root may read comes from root's copy (DEBUGFS_SNAPSHOT), so a plan made as a user knows the same rows as the run made as root.
pub fn current(t: &Tunable) -> Option<String> {
    current_with(t, &files(t)).or_else(|| {
        if !needs_root(t) || unsafe { libc::geteuid() } == 0 { return None; }
        copied(&if t.debugfs { debugfs_snapshot() } else { root_snapshot() }?, t.key)
    })
}

/// Whether a user learns this row's value only from root's copy.
pub fn needs_root(t: &Tunable) -> bool { t.debugfs || t.root_only }

/// A row's value in root's copy; None for one that is not there or that root could not read either.
fn copied(copy: &Map<String, Value>, key: &str) -> Option<String> { copy.get(key)?.as_str().map(str::to_owned) }

/// This machine or kernel does not have the knob. A debugfs row counts as missing only when root looked: debugfs is
/// closed to users, and where nobody could tell the row stays.
pub fn missing(t: &Tunable) -> bool {
    if !files(t).is_empty() { return false; }
    if !t.debugfs || !vendor_ok(t) { return true; }
    if unsafe { libc::geteuid() } == 0 { debugfs_mounted() } else { debugfs_snapshot().is_some_and(|m| !m.contains_key(t.key)) }
}

/// `current` for the history record of a write: None for rows that take long to read (their old value is not worth
/// holding the tune lock for).
pub fn reading(t: &Tunable) -> Option<String> { if slow_to_read(t) { None } else { current(t) } }

/// Where a row writes, for people: one file, and for several what they have in common ("*" for the part that differs).
fn sample_paths(fs: &[PathBuf]) -> Vec<String> {
    let Some(first) = fs.first().map(|p| p.display().to_string()) else { return Vec::new() };
    if fs.len() == 1 { return vec![first]; }
    let all: Vec<String> = fs.iter().map(|p| p.display().to_string()).collect();
    let common = |a: &str, b: &str, rev: bool| -> usize {
        let same = |(x, y): &(char, char)| x == y;
        if rev { a.chars().rev().zip(b.chars().rev()).take_while(same).map(|(c, _)| c.len_utf8()).sum() }
        else { a.chars().zip(b.chars()).take_while(same).map(|(c, _)| c.len_utf8()).sum() }
    };
    let head = all.iter().map(|p| common(&first, p, false)).min().unwrap_or(0);
    let shortest = all.iter().map(String::len).min().unwrap_or(0);
    let tail = all.iter().map(|p| common(&first, p, true)).min().unwrap_or(0).min(shortest.saturating_sub(head));
    vec![first.clone(), format!("{}*{}", &first[..head], &first[first.len() - tail..])]
}

/// A switch file's content in preset terms (1 = on, also where the file says the opposite).
fn bool_shown(f: &Path, raw: &str) -> String {
    match bool_norm(raw) {
        Some(v) if inverted(f) => if v == "1" { "0" } else { "1" }.to_owned(),
        Some(v) => v.to_owned(),
        None => raw.to_owned(),
    }
}

/// `disable` of every idle state of cpu0, shallowest first.
fn cstates_disabled() -> Vec<bool> {
    (0..cstate_names().len())
        .map(|i| read(&Path::new(CPU_DIR).join(format!("cpu0/cpuidle/state{i}/disable"))).as_deref() == Some("1"))
        .collect()
}

/// `cpu.cstate_max` for these `disable` flags. "mixed" where a state deeper than a disabled one is enabled (a driver
/// can leave a single state off): no limit describes that, and writing one would switch the deeper states off.
fn cstate_value(disabled: &[bool]) -> String {
    match disabled.iter().position(|d| *d) {
        None => "all".into(),
        Some(first) if disabled[first..].contains(&false) => "mixed".into(),
        Some(first) => first.saturating_sub(1).to_string(),
    }
}

/// The value before the first change, in preset terms, from the raw contents saved per file; None where the files
/// differ or hold what the row cannot take. Only files that changed are saved.
pub fn original(t: &Tunable, saved: &[(&Path, &str)]) -> Option<String> {
    let live = if matches!(t.target, Target::CState) { cstates_disabled() } else { Vec::new() };
    original_with(t, saved, live).filter(|v| validate(t, &Value::String(v.clone())).is_ok())
}

/// `cstates`: the live flags of cpu0, for the idle states that were not changed.
fn original_with(t: &Tunable, saved: &[(&Path, &str)], mut cstates: Vec<bool>) -> Option<String> {
    if saved.is_empty() { return None; }
    if matches!(t.target, Target::CState) {
        for (i, disabled) in cstates.iter_mut().enumerate() {
            let file = Path::new(CPU_DIR).join(format!("cpu0/cpuidle/state{i}/disable"));
            if let Some((_, raw)) = saved.iter().find(|(f, _)| *f == file) { *disabled = *raw == "1"; }
        }
        return (!cstates.is_empty()).then(|| cstate_value(&cstates));
    }
    let mut vals = saved.iter().map(|(f, raw)| if t.kind == Kind::Bool { bool_shown(f, raw) } else { (*raw).to_owned() });
    let first = vals.next()?;
    vals.all(|v| v == first).then_some(first)
}

/// `current` for a caller that already resolved `files(t)` (describe: the
/// file walk — PCI config, IRQs, Wi-Fi via iw — then runs once per tunable).
fn current_with(t: &Tunable, fs: &[PathBuf]) -> Option<String> {
    if fs.is_empty() { return None; }
    match t.target {
        Target::CState => {
            return Some(cstate_value(&cstates_disabled()));
        }
        Target::SchedFeature(n) => return sched_feature_state(&read(fs.first()?)?, n).map(str::to_owned),
        Target::MinFreq => return min_policy_state(fs).map(|s| s.0),
        Target::ZramMemLimit(_) => return zram_limit(fs.first()?),
        Target::FloorFreq => {
            let pol = policies().into_iter().next()?;
            let cur = read(&pol.join("amd_pstate_floor_freq"))?;
            if cppc_nominal_khz(&pol).as_deref() == Some(cur.as_str()) { return Some("nominal".into()); }
            if read(&pol.join("amd_pstate_lowest_nonlinear_freq")).as_deref() == Some(cur.as_str()) { return Some("lowest_nonlinear".into()); }
            if read(&pol.join("cpuinfo_min_freq")).as_deref() == Some(cur.as_str()) { return Some("cpuinfo_min".into()); }
            return Some(format!("{cur} kHz"));
        }
        Target::PciLatency => {
            // Hardwired-zero (PCIe) functions ignore the write; they don't make it "stock".
            // Suspended functions are skipped (not woken): the byte is restored with
            // the rest of config space on resume, so the awake ones tell the state.
            let tree = gpu_tree();
            let mut tuned = true;
            let mut count = 0;
            for f in fs.iter().filter(|f| !pci_unsafe_to_touch(f, &tree, true)) {
                let b = pci_latency_read(f)?; count += 1;
                tuned &= b == pci_latency_target(f) || b == 0;
            }
            if count == 0 { return None; }
            return Some(if tuned { "tuned".into() } else { "stock".into() });
        }
        Target::WqCpumask | Target::WatchdogCpumask => {
            let raw = read(&fs[0])?;
            let set = if matches!(t.target, Target::WqCpumask) { parse_cpumask(&raw) } else { cpu_list(&raw) };
            if possible_cpus().iter().all(|c| set.contains(c)) || online_cpus().iter().all(|c| set.contains(c)) {
                return Some("all".into());
            }
            return Some(role_matching(&ccx_groups(), &set).unwrap_or_else(|| fmt_cpu_list(&set)));
        }
        Target::NetQueueMask(_) => {
            let mut vals = fs.iter().filter_map(|p| read(p)).map(|x| parse_cpumask(&x));
            let first = vals.next()?;
            if vals.any(|s| s != first) { return Some("mixed".into()); }
            if first.is_empty() { return Some("off".into()); }
            if online_cpus().iter().all(|c| first.contains(c)) { return Some("all".into()); }
            return Some(role_matching(&ccx_groups(), &first).unwrap_or_else(|| "custom".into()));
        }
        Target::Irq | Target::DeviceIrq(_) | Target::NvmeIrq(_) => {
            let (groups, online) = (ccx_groups(), online_cpus());
            let mut seen: Option<String> = None;
            for f in fs {
                let Some(raw) = read(f) else { continue };
                let set = cpu_list(&raw);
                // Single-CPU IRQs (per-CPU timers, managed queues) say nothing about the policy.
                if set.len() <= 1 { continue; }
                let v = if online.iter().all(|c| set.contains(c)) { "all".to_string() }
                        else { role_matching(&groups, &set).unwrap_or_else(|| "custom".into()) };
                match &seen { None => seen = Some(v), Some(s) if *s == v => {}, Some(_) => return Some("mixed".into()) }
            }
            return Some(seen.unwrap_or_else(|| "all".into()));
        }
        Target::CcdPark => {
            if let Some((role, _, _)) = parked_record() { return Some(canonical_ccd(&role)); }
            let online = online_cpus();
            let off: Vec<usize> = present_cpus().into_iter().filter(|c| !online.contains(c)).collect();
            if !off.is_empty() && hybrid().is_some_and(|h| h.ecores == off) { return Some("ecore".into()); }
            return Some(if off.is_empty() { "none".into() } else { format!("offline {}", fmt_cpu_list(&off)) });
        }
        Target::SchedExt => return crate::scx::current(),
        Target::SchedExtMode => return crate::scx::current_mode(),
        Target::DiskApm(_) => return fs.first().and_then(|f| apm_get(f)),
        Target::WifiPowerSave | Target::EthWol | Target::EthEee | Target::NpuMode => {
            let get = |f: &PathBuf| match t.target { Target::EthWol => wol_get(f), Target::EthEee => eee_get(f), Target::NpuMode => npu_get(f), _ => wifi_get(f) };
            let mut vals = fs.iter().filter_map(get);
            let first = vals.next()?;
            return Some(if vals.all(|v| v == first) { first } else { "mixed".into() });
        }
        Target::PciAspm => {
            let on = |name: &str| fs.iter().filter(|f| f.file_name().is_some_and(|n| n == name))
                .all(|f| read(f).as_deref() == Some("1"));
            return Some(if on("l1_aspm") && on("l1_1_aspm") && on("l1_2_aspm") { "l1ss".into() }
                        else if on("l1_aspm") { "l1".into() } else { "stock (per driver)".into() });
        }
        Target::PciAspmNvme(_) | Target::PciAspmNetwork => return aspm_state(fs.iter().map(|f| (f.clone(), read(f)))).map(str::to_owned),
        Target::Column(_, col) => return read(fs.first()?)?.split_whitespace().nth(col).map(str::to_owned),
        Target::NvmeTempWarn | Target::NvmeTempWarnOf(_) => {
            let mut c = fs.iter().filter_map(|p| read(p)).filter_map(|r| parse_int(&r)).map(|mc| ((mc + 500) / 1000).to_string());
            let first = c.next()?;
            return Some(if c.all(|v| v == first) { first } else { "mixed".into() });
        }
        Target::PerBlock("write_cache") => {
            let mut c = fs.iter().filter_map(|p| read(p)).map(|r| r.trim_start_matches("write ").to_owned());
            let first = c.next()?;
            return Some(if c.all(|v| v == first) { first } else { "mixed".into() });
        }
        Target::RaplWatts(_) => return rapl_effective(&rapl_sources(fs)),
        // no_turbo says what Linux asked for; the firmware's own switch stands above it.
        Target::Boost if turbo_off_in_firmware(fs) => return Some("0".into()),
        Target::PcieLinkCap(_) => return link_cap(fs.first()?, Path::new(PCI_DEVICES)).map(|n| n.to_string()),
        _ => {}
    }
    let mut vals = fs.iter().filter_map(|p| read(p).map(|r| (p, r))).map(|(p, raw)| match t.kind {
        Kind::Bool => bool_shown(p, &raw),
        Kind::Int { .. } => parse_int(&raw).map(|n| n.to_string()).unwrap_or(raw),
        Kind::Choice => policy_name(&restorable_at(p, &raw)).to_owned(),
    });
    let first = vals.next()?;
    Some(if vals.all(|v| v == first) { first } else { "mixed".into() })
}

// ── writes ────────────────────────────────────────────────────────────────

/// The shortest receive time budget the kernel takes: two timer ticks.
pub fn netdev_budget_min_us(hz: u32) -> i64 { 2_000_000 / i64::from(hz) }

/// Limits of the kernel that no fixed range can say.
fn check_kernel_range(key: &str, n: i64, max: i64, hz: Option<u32>) -> Result<(), Refusal> {
    let out = |text: String| Refusal::new(Code::OutOfRange, text).tried(n.to_string()).by("kernel");
    match (key, hz) {
        ("vm.percpu_pagelist_high_fraction", _) if (1..8).contains(&n) => Err(out(format!("{n}: the kernel takes 0 (automatic) or 8 and above")).near(vec!["0".into(), "8".into()])),
        ("net.netdev_budget_usecs", Some(hz)) if n < netdev_budget_min_us(hz) =>
            Err(out(format!("{n} outside [{}, {max}]: this kernel takes nothing shorter than two timer ticks", netdev_budget_min_us(hz))).limit(Some(netdev_budget_min_us(hz)), Some(max))),
        _ => Ok(()),
    }
}

/// Validated value, still in preset terms.
pub fn validate(t: &Tunable, v: &Value) -> Result<String, String> { Ok(accept(t, v)?) }

/// `validate` with the reason as a code. The value has to be written the way the kernel takes it; `check` is for what a
/// person typed.
pub fn accept(t: &Tunable, v: &Value) -> Result<String, Refusal> {
    let s = match v {
        Value::String(s) => s.trim().to_owned(),
        Value::Number(n) => n.to_string(),
        Value::Bool(b) => if *b { "1".into() } else { "0".into() },
        _ => return Err(Refusal::new(Code::Malformed, "value must be a string or number")),
    };
    let malformed = |text: String| Refusal::new(Code::Malformed, text).tried(s.as_str());
    if s.is_empty() || s.len() > 64 || !s.bytes().all(|b| b.is_ascii_alphanumeric() || b"_+-.".contains(&b)) {
        return Err(malformed(format!("'{s}' has an unexpected shape")));
    }
    if matches!(t.target, Target::SchedExt) {
        let not_offered = |text: String| Refusal::new(Code::NotOffered, text).tried(s.as_str()).offers(options(t).into_iter().map(|(v, _)| v).collect());
        let (name, _) = crate::scx::request(&s).map_err(not_offered)?;
        return if name == "none" || crate::scx::binary(name).is_some() { Ok(s) } else { Err(not_offered("scheduler binary unavailable".into())) };
    }
    match t.kind {
        Kind::Int { min, max } => {
            let n: i64 = s.parse().map_err(|_| malformed(format!("'{s}' is not an integer")))?;
            if !(min..=max).contains(&n) {
                return Err(Refusal::new(Code::OutOfRange, format!("{n} outside [{min}, {max}]")).tried(s).limit(Some(min), Some(max)).by("centurion"));
            }
            check_kernel_range(t.key, n, max, kernel_hz())?;
            Ok(n.to_string())
        }
        Kind::Bool => bool_norm(&s).map(str::to_owned).ok_or_else(|| malformed(format!("'{s}' is not 0/1"))),
        Kind::Choice => {
            let s = if matches!(t.target, Target::WqCpumask | Target::WatchdogCpumask | Target::Irq | Target::CcdPark | Target::DeviceIrq(_) | Target::NvmeIrq(_) | Target::NetQueueMask(_)) { canonical_ccd(&s) } else { s };
            let opts = options(t);
            let raw = || if matches!(t.options, Options::ListFile("energy_performance_available_preferences")) {
                epp_raw_value(&files(t), &s, cpu_vendor() == Vendor::Intel)
            } else { None };
            if opts.iter().any(|(v, _)| *v == s) { Ok(s) } else if let Some(v) = raw() { Ok(v) } else {
                let options: Vec<String> = opts.into_iter().map(|(v, _)| v).collect();
                Err(Refusal::new(Code::NotOffered, format!("'{s}' is not offered here ({})", options.join(", "))).tried(s).by("kernel").offers(options))
            }
        }
    }
}

/// What a person typed as the value to write, with everything known before a write checked: spelling and unit (put right
/// for harmless rows only), kind, list, range and the limits of the devices. `fs`: the resolved `files(t)`. What other
/// rows have to say (`tunerisk::pair_conflicts`, `unmet`) and the safety audit are not part of it.
pub fn check(t: &Tunable, v: &Value, fs: &[PathBuf]) -> Result<tunerisk::Normal, Refusal> {
    let options: Vec<String> = if t.kind == Kind::Choice { options(t).into_iter().map(|(v, _)| v).collect() } else { Vec::new() };
    let hz = kernel_hz();
    let shape = tunerisk::Shape { kind: t.kind, risk: tunerisk::risk(t.key), unit: tunerisk::unit(t.key), options: &options, rounds: &|n| rounds_to(t, n, hz) };
    let mut normal = tunerisk::normalize(&shape, v)?;
    let asked = |mut r: Refusal| { if let Some(a) = &normal.asked { r.tried = Some(a.clone()); } r };
    let value = accept(t, &Value::String(normal.value.clone())).map_err(asked)?;
    if let (Ok(n), Some(l)) = (value.parse::<i64>(), limits(t, fs)) {
        // A limit another row sets can be lifted by the same request: the write itself decides.
        if !(l.min..=l.max).contains(&n) && find(l.by).is_none() {
            return Err(asked(Refusal::new(Code::OutOfRange, format!("{n} outside [{}, {}]", l.min, l.max)).tried(value).limit(Some(l.min), Some(l.max)).by(l.by)));
        }
    }
    normal.value = value;
    Ok(normal)
}

/// What becomes of `n` when it is written: the kernel's rounding, or ours before the write (whole pages of read-ahead).
fn rounds_to(t: &Tunable, n: i64, hz: Option<u32>) -> i64 {
    match step(t, &[]) {
        Some(step) if matches!(t.target, Target::PerBlock("read_ahead_kb") | Target::NvmeQueue("read_ahead_kb", _)) => n / step * step,
        _ => kernel_rounds_to(t.key, n, hz).unwrap_or(n),
    }
}

/// The distance of the numbers the kernel keeps, where they are evenly spaced and further apart than 1.
fn step(t: &Tunable, fs: &[PathBuf]) -> Option<i64> {
    let ticks = || kernel_hz().map(i64::from).filter(|hz| 1000 % hz == 0).map(|hz| 1000 / hz);
    match t.target {
        Target::PerBlock("read_ahead_kb") | Target::NvmeQueue("read_ahead_kb", _) => Some(unsafe { libc::sysconf(libc::_SC_PAGESIZE) } / 1024),
        Target::NvmeQueue("max_sectors_kb", _) => nvme_request_limits(fs.first()?).map(|(step, _)| step),
        Target::Uncore(_) => Some(100_000),
        _ if t.key == MGLRU_MIN_TTL => Some(mglru_ttl_step_ms()),
        _ if in_ticks(t.key) || matches!(t.key, "blk.io_timeout_ms" | "blk.dl_read_expire_ms" | "blk.dl_write_expire_ms" | "disk.sata_ramp_up_ms") => ticks(),
        _ => None,
    }.filter(|n| *n > 1)
}

/// The range a number row takes on this computer right now.
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct Limits {
    pub min: i64,
    pub max: i64,
    /// Whose limit is the narrow one: "kernel", "driver", "centurion" (the fixed range of the table), or the key of the
    /// row that sets it.
    pub by: &'static str,
}

/// Whether this kernel knows Accurate ECN: net.tcp_ecn takes 3 to 5 only then.
fn accecn() -> bool { Path::new("/proc/sys/net/ipv4/tcp_ecn_option").is_file() }

/// None for rows that are no number.
pub fn limits(t: &Tunable, fs: &[PathBuf]) -> Option<Limits> {
    let Kind::Int { min, max } = t.kind else { return None };
    let mut l = Limits { min, max, by: "centurion" };
    let mut below = |top: i64, by| if top < l.max { l.max = top; l.by = by; };
    if let Some(top) = row_ceiling(t, fs) { below(top, "driver"); }
    match t.target {
        Target::NvmeQueue("max_sectors_kb", _) => if let Some((step, top)) = fs.first().and_then(|f| nvme_request_limits(f)) {
            below(top, "driver");
            l.min = l.min.max(step);
        },
        Target::PerBlock("nr_requests") | Target::NvmeQueue("nr_requests", _) =>
            // The deepest queue; a disk with a scheduler has no such limit.
            if let Some(top) = fs.iter().map(|f| drive_queue(f).filter(|_| no_disk_scheduler(f))).collect::<Option<Vec<_>>>().and_then(|v| v.into_iter().max()) {
                below(top, scheduler_key(t));
            },
        Target::PcieLinkCap(_) => if let Some(top) = fs.first().and_then(|f| read(&f.with_file_name("max_state"))).and_then(|r| parse_int(&r)) { below(top, "driver"); },
        // Without a file there is nothing to compare with; the write itself decides.
        Target::RaplWatts(name) => if !fs.is_empty() {
            let (top, by) = rapl_top(Path::new(FIRMWARE_ATTRIBUTES), name, fs, rapl_boot_watts(t.key)).unwrap_or((min, "centurion"));
            below(top, by);
        },
        _ if is_clock_cap(t) => if let Some(top) = fs.iter().filter_map(|f| top_clock(f)).max().and_then(|n| i64::try_from(n).ok()) { l.max = top; l.by = "driver"; },
        _ if t.key == "net.tcp_ecn" && !accecn() => below(2, "kernel"),
        _ if t.key == "net.netdev_budget_usecs" => if let Some(hz) = kernel_hz() { l.min = l.min.max(netdev_budget_min_us(hz)); l.by = "kernel"; },
        _ => {}
    }
    Some(l)
}

const FIRMWARE_ATTRIBUTES: &str = "/sys/class/firmware-attributes";

/// The most watts this row takes, and whose limit that is. Where the firmware names no range, the kernel would take any
/// wattage: the rated power (TDP) or the value the computer started with is the most then, whichever is higher.
/// None: neither is known, so there is nothing to judge a value by.
fn rapl_top(base: &Path, constraint: &str, fs: &[PathBuf], boot: Option<i64>) -> Option<(i64, &'static str)> {
    if let Some(top) = rapl_ceiling(base, constraint) { return Some((top, "firmware")); }
    let tdp = rapl_sources(fs).into_iter().filter_map(|s| s.tdp).min();
    Some((tdp.max(boot)?, "centurion"))
}

/// The limit before anything was tuned. A snapshot taken after a tool had written here says nothing about that.
fn rapl_boot_watts(key: &str) -> Option<i64> {
    let d = crate::defaults::load().filter(|d| d.untouched(key))?;
    parse_int(d.values.get(key)?).filter(|w| *w > 0)
}

/// The most watts the laptop's firmware takes for this limit, where it names a range. Not the constraint's own
/// max_power_uw: that is the CPU's rated power (TDP), and the kernel takes limits above it.
fn rapl_ceiling(base: &Path, constraint: &str) -> Option<i64> {
    let attr = match constraint { "long_term" => "ppt_pl1_spl", "short_term" => "ppt_pl2_sppt", _ => return None };
    let top = |d: PathBuf| parse_int(&read(&d.join("attributes").join(attr).join("max_value"))?).filter(|w| *w > 0);
    std::fs::read_dir(base).ok()?.flatten().filter_map(|e| top(e.path())).min()
}

/// One RAPL interface's say on a package limit.
struct RaplSource { name: &'static str, package: String, watts: i64, enabled: bool, tdp: Option<i64> }

fn rapl_sources(fs: &[PathBuf]) -> Vec<RaplSource> {
    fs.iter().filter_map(|f| {
        let zone = f.parent()?;
        let (kind, package) = zone.file_name()?.to_str()?.split_once(':')?;
        let constraint = f.file_name()?.to_str()?.strip_suffix("_power_limit_uw")?;
        let watts = |f: &Path| Some(parse_int(&read(f)?)? / 1_000_000);
        Some(RaplSource {
            name: if kind.ends_with("mmio") { "MMIO" } else { "MSR" }, package: package.to_owned(), watts: watts(f)?,
            enabled: read(&zone.join("enabled")).as_deref() != Some("0"),
            tdp: watts(&f.with_file_name(format!("{constraint}_max_power_uw"))).filter(|w| *w > 0),
        })
    }).collect()
}

/// The CPU follows the lower of its two interfaces, so that is the row's value; the higher one is no disagreement.
fn rapl_effective(sources: &[RaplSource]) -> Option<String> {
    let mut packages = std::collections::BTreeMap::<&str, i64>::new();
    let active = sources.iter().any(|s| s.enabled);
    for s in sources.iter().filter(|s| s.enabled || !active) {
        packages.entry(&s.package).and_modify(|w| *w = s.watts.min(*w)).or_insert(s.watts);
    }
    let mut each = packages.into_values();
    let first = each.next()?;
    Some(if each.all(|w| w == first) { first.to_string() } else { "mixed".into() })
}

/// What to say about a file that was written with `asked` and reads `live`; None where it reads as asked. Both are what
/// the file holds, which for a few rows (watts, degrees) is not what the row shows.
pub fn outcome(t: &Tunable, asked: &str, live: &str) -> Option<Refusal> {
    let numbers = parse_int(asked).zip(parse_int(live));
    let say = |code, text: String| Some(Refusal::new(code, text).tried(asked).now(Some(live.to_owned())));
    if same_value(t, live, asked) {
        // A drive's warning temperature is kept in kelvins: the same whole degree is no change.
        let degrees = matches!(t.target, Target::NvmeTempWarn | Target::NvmeTempWarnOf(_));
        let rounded = !degrees && matches!((t.kind, numbers), (Kind::Int { .. }, Some((a, b))) if a != b);
        return if rounded { say(Code::Rounded, format!("the kernel made {live} of {asked}")) } else { None };
    }
    if matches!(t.key, "vm.nr_hugepages" | "vm.nr_hugepages_1g") && matches!(numbers, Some((a, b)) if b < a) {
        return say(Code::AllocatedLess, format!("{live} of {asked} huge pages could be reserved"));
    }
    say(Code::NotKept, format!("wrote {asked}, reads {live}"))
}

/// Choices of the row's own list that this kernel does not take.
fn options_off(t: &Tunable, offered: &[(String, String)]) -> Vec<&'static str> {
    match t.options {
        Options::Fixed(all) | Options::BracketedOr(all) => all.iter().copied().filter(|o| !offered.iter().any(|(v, _)| v == o)).collect(),
        _ => Vec::new(),
    }
}

/// The row to open for a need: the general one, or where this computer has only narrower ones, the first of them.
pub fn need_row(need: &tunerisk::Need) -> &'static str {
    let here = |key: &&'static str| find(key).is_some_and(|t| !files(t).is_empty());
    std::iter::once(need.on).chain(narrower(need.on)).find(here).unwrap_or(need.on)
}

// The block layer can silently clamp a large request or round it down to
// a logical block. Check the actual queue again when planning a saved preset.
fn nvme_request_limits(file: &Path) -> Option<(i64, i64)> {
    let positive = |attr: &str| read(&file.with_file_name(attr))?.parse::<i64>().ok().filter(|n| *n > 0);
    let hw = positive("max_hw_sectors_kb")?;
    let bytes = positive("logical_block_size")?;
    if bytes < 512 || !(bytes as u64).is_power_of_two() { return None; }
    let step = (bytes / 1024).max(1);
    let ceiling = hw.min(1_048_576) / step * step;
    (ceiling >= step.max(4)).then_some((step, ceiling))
}

/// The (file, bytes) writes for a validated value, computed against live sysfs.
pub fn plan(t: &Tunable, value: &str) -> Result<Vec<(PathBuf, String)>, String> { plan_with(t, value, files(t)) }

/// `plan` for a caller that already resolved `files(t)` (apply_values).
pub fn plan_with(t: &Tunable, value: &str, fs: Vec<PathBuf>) -> Result<Vec<(PathBuf, String)>, String> {
    if fs.is_empty() { return Err("not available on this kernel/hardware".into()); }
    if let Some(max) = row_ceiling(t, &fs).filter(|max| value.parse::<i64>().is_ok_and(|n| n > *max)) {
        return Err(format!("{value} is above this device's limit of {max}"));
    }
    let role = |v: &str| resolve_ccd(&ccx_groups(), v).ok_or_else(|| format!("'{v}' does not resolve to a CCD here"));
    let out = match t.target {
        Target::PerBlock("read_ahead_kb") | Target::NvmeQueue("read_ahead_kb", _) => {
            // Linux queue_ra_store converts KiB to whole pages (round down).
            let page = unsafe { libc::sysconf(libc::_SC_PAGESIZE) } / 1024;
            if page <= 0 { return Err("cannot determine page size".into()); }
            let kib = value.parse::<u64>().map_err(|_| "invalid read-ahead")?;
            let effective = (kib / page as u64 * page as u64).to_string();
            fs.into_iter().map(|f| (f, effective.clone())).collect()
        }
        Target::NvmeQueue("max_sectors_kb", _) => {
            let (step, ceiling) = nvme_request_limits(&fs[0]).ok_or("cannot verify NVMe queue limits")?;
            let kib: i64 = value.parse().map_err(|_| "expected a request size in KiB")?;
            if kib < 4 || kib > ceiling || kib % step != 0 {
                return Err(format!("NVMe request must be a multiple of {step} KiB in {}..={ceiling} KiB", step.max(4)));
            }
            vec![(fs[0].clone(), kib.to_string())]
        }
        Target::Column(p, col) => {
            let raw = read(&fs[0]).ok_or_else(|| format!("{p}: unreadable"))?;
            // tcp_rmem / tcp_wmem: a ceiling below the default would shrink every new connection.
            if p.contains("/tcp_") && raw.split_whitespace().nth(1).and_then(|d| d.parse::<i64>().ok()) > value.parse().ok() {
                return Err(format!("{value} is below the default buffer size (second value of {p})"));
            }
            vec![(fs[0].clone(), with_column(&raw, col, value).ok_or_else(|| format!("{p}: unexpected format"))?)]
        }
        Target::NvmeTempWarn | Target::NvmeTempWarnOf(_) => fs.into_iter().map(|f| (f, format!("{value}000"))).collect(),
        Target::PerBlock("write_cache") => fs.into_iter().map(|f| (f, format!("write {value}"))).collect(),
        Target::PerBlock("discard_max_bytes") => {
            let n = value.parse().map_err(|_| "expected a size in bytes")?;
            for f in &fs { check_discard(f, n)?; }
            fs.into_iter().map(|f| (f, value.to_owned())).collect()
        }
        Target::SchedFeature(n) => vec![(fs[0].clone(), if value == "1" { n.to_owned() } else { format!("NO_{n}") })],
        Target::MinFreq | Target::FloorFreq => fs.iter().map(|f| {
            let dir = f.parent().unwrap();
            if value == "nominal" {
                return cppc_nominal_khz(dir).map(|v| (f.clone(), v)).ok_or_else(|| format!("{}: nominal frequency unreadable", dir.display()));
            }
            let src = if value == "lowest_nonlinear" { "amd_pstate_lowest_nonlinear_freq" } else { "cpuinfo_min_freq" };
            read(&dir.join(src)).filter(|v| !v.is_empty() && v.bytes().all(|b| b.is_ascii_digit()))
                .map(|v| (f.clone(), v)).ok_or_else(|| format!("{} unreadable", dir.join(src).display()))
        }).collect::<Result<Vec<_>, _>>()?,
        Target::CState => {
            let keep: Option<u32> = if value == "all" { None } else { value.parse().ok() };
            fs.into_iter().map(|f| {
                let idx = f.parent().and_then(|d| d.file_name())
                    .and_then(|n| num_suffix(&n.to_string_lossy(), "state")).unwrap_or(0);
                (f, if matches!(keep, Some(k) if idx > k) { "1" } else { "0" }.to_owned())
            }).collect()
        }
        Target::PciLatency => fs.into_iter().map(|f| { let v = format!("{:02x}", pci_latency_target(&f)); (f, v) }).collect(),
        Target::WqCpumask => {
            let cpus = if value == "all" { possible_cpus() } else { role(value)?.cpus };
            vec![(fs[0].clone(), cpumask_hex(&cpus))]
        }
        Target::WatchdogCpumask => vec![(fs[0].clone(), fmt_cpu_list(&if value == "all" { possible_cpus() } else { role(value)?.cpus }))],
        Target::Irq | Target::DeviceIrq(_) | Target::NvmeIrq(_) => {
            let list = fmt_cpu_list(&if value == "all" { online_cpus() } else { role(value)?.cpus });
            fs.into_iter().map(|f| (f, list.clone())).collect()
        }
        Target::NetQueueMask(_) => {
            let cpus = if value == "off" { Vec::new() }
                else if value == "all" { online_cpus() } else { role(value)?.cpus };
            let mask = cpumask_hex(&cpus);
            fs.into_iter().map(|f| (f, mask.clone())).collect()
        }
        Target::CcdPark => {
            if value == "none" {
                // Bring back what the park took; onlining SMT-offline siblings fails with EPERM.
                if let Some((_, _, cpus)) = parked_record() {
                    return Ok(cpus.iter().map(|c| (Path::new(CPU_DIR).join(format!("cpu{c}/online")), "1".to_owned())).collect());
                }
                return Ok(fs.into_iter().map(|f| (f, "1".to_owned())).collect());
            }
            // Already parked with this role (its CPUs are no longer resolvable): same writes, all no-ops.
            if let Some((_, _, cpus)) = parked_record().filter(|(r, _, _)| r == value) {
                return Ok(cpus.iter().map(|c| (Path::new(CPU_DIR).join(format!("cpu{c}/online")), "0".to_owned())).collect());
            }
            let g = role(value)?;
            if g.cpus.contains(&0) { return Err("the CCD holding cpu0 cannot be parked".into()); }
            g.cpus.iter().map(|c| Path::new(CPU_DIR).join(format!("cpu{c}/online")))
                .map(|p| if p.is_file() { Ok((p, "0".to_owned())) } else { Err(format!("{} missing", p.display())) })
                .collect::<Result<Vec<_>, _>>()?
        }
        Target::PciAspm => {
            // l1: only the L1 switch; l1ss: L1 plus both substates. Enabling a
            // substate implies L1 in the kernel, so the order is only cosmetic.
            let want: &[&str] = if value == "l1ss" { ASPM_FILES } else { &["l1_aspm"] };
            fs.into_iter().filter(|f| f.file_name().and_then(|n| n.to_str()).is_some_and(|n| want.contains(&n)))
                .map(|f| (f, "1".to_owned())).collect()
        }
        // Every file, in this order (the substates sort first): the kernel switches L1 on with a substate and the
        // substates off with L1, and all originals have to be recorded for the way back.
        Target::PciAspmNvme(_) | Target::PciAspmNetwork => fs.into_iter().map(|f| {
            let on = if f.ends_with("l1_aspm") { value != "off" } else { value == "l1ss" };
            (f, if on { "1" } else { "0" }.to_owned())
        }).collect(),
        Target::PcieLinkCap(_) => {
            let n: i64 = value.parse().map_err(|_| format!("'{value}' is not a step count"))?;
            let max = read(&fs[0].with_file_name("max_state")).and_then(|r| parse_int(&r)).unwrap_or(0);
            if n > max { return Err(format!("{n} is above this port's {max} steps below its highest speed")); }
            if let Some(own) = link_cap_offset(&fs[0], Path::new(PCI_DEVICES)).filter(|own| (1..=*own).contains(&n)) {
                return Err(format!("{n} changes nothing: the device itself is {own} steps slower than this port"));
            }
            vec![(fs[0].clone(), n.to_string())]
        }
        Target::SchedExt => vec![(fs[0].clone(), crate::scx::plan(value)?)],
        Target::SchedExtMode => {
            let name=crate::scx::current().filter(|n|n!="none").ok_or("active scheduler required")?;
            vec![(fs[0].clone(), crate::scx::plan(&format!("{name}.{value}"))?)]
        },
        Target::WifiPowerSave | Target::EthWol | Target::EthEee => fs.into_iter().map(|f| (f, value.to_owned())).collect(),
        Target::RaplWatts(name) => {
            let w: i64 = value.parse().map_err(|_| format!("'{value}' is not a wattage"))?;
            // The kernel takes any wattage: refuse what the firmware itself would not take.
            match rapl_top(Path::new(FIRMWARE_ATTRIBUTES), name, &fs, rapl_boot_watts(t.key)) {
                Some((max, "firmware")) if w > max => return Err(format!("{w} W is above the {max} W this laptop's firmware allows")),
                Some((max, _)) if w > max => return Err(format!("{w} W is above {max} W: the firmware names no range here, so the CPU's rated power or the value at startup is the most")),
                Some(_) => {}
                None => return Err("neither the firmware's range, the CPU's rated power nor the value at startup is known, so no limit can be judged safe".into()),
            }
            let uw = (w * 1_000_000).to_string();
            fs.into_iter().map(|f| (f, uw.clone())).collect()
        }
        _ if is_clock_cap(t) => fs.into_iter().map(|f| { let v = capped_clock(&f, value); (f, v) }).collect(),
        _ if t.kind == Kind::Bool => fs.into_iter().map(|f| {
            // no_turbo speaks the opposite of "boost".
            let value = if inverted(&f) { if value == "1" { "0" } else { "1" } } else { value };
            // Match the file's own vocabulary (module params report Y/N, some mm files true/false).
            let raw = read(&f);
            let yn = raw.as_deref().is_some_and(|r| r == "Y" || r == "N");
            let tf = raw.as_deref().is_some_and(|r| r == "true" || r == "false");
            let w = match (yn, tf, value) { (true, _, "1") => "Y", (true, _, _) => "N", (_, true, "1") => "true", (_, true, _) => "false", (_, _, v) => v };
            (f, w.to_owned())
        }).collect(),
        _ => fs.into_iter().map(|f| (f, value.to_owned())).collect(),
    };
    Ok(out)
}

/// Value to save in the baseline for one concrete file.
pub fn baseline_value(t: &Tunable, f: &Path) -> Option<String> {
    match t.target {
        Target::PciLatency => {
            let real = canonical_in_sysfs(f)?;
            if !is_pci_config(&real) || pci_unsafe_to_touch(&real, &gpu_tree(), true) { return None; }
            return pci_latency_read(&real).map(|b| format!("{b:02x}"));
        },
        Target::WifiPowerSave => return wifi_get(f),
        Target::EthWol => return wol_get(f),
        Target::EthEee => return eee_get(f),
        Target::NpuMode => return npu_get(f),
        Target::DiskApm(_) => return apm_get(f),
        Target::ZramMemLimit(_) => return zram_limit(f),
        Target::SchedExt | Target::SchedExtMode => return crate::scx::baseline(),
        Target::PcieLinkCap(_) => return link_cap(f, Path::new(PCI_DEVICES)).map(|n| n.to_string()).or_else(|| read(f)),
        Target::SchedFeature(n) => return read(f).and_then(|raw| sched_feature_state(&raw, n)).map(|v| if v == "1" { n.to_owned() } else { format!("NO_{n}") }),
        Target::DirtyBytes { ratio, .. } if read(f).as_deref() == Some("0") => return read(Path::new(ratio)).map(|r| format!("ratio:{r}")),
        _ => {}
    }
    let raw = read(f)?;
    Some(match t.kind {
        Kind::Int { .. } => parse_int(&raw).map(|n| n.to_string()).unwrap_or(raw),
        _ => restorable_at(f, &raw),
    })
}

/// Value to put on record before the first write. cpufreq shows a limit as it is in effect, not as it was asked for:
/// with boost off the maximum reads as the nominal clock, and a minimum cannot read above the maximum. Written back
/// later as it reads, it would stay a cap that nobody set. `baseline_value` stays what the file holds now.
pub fn original_value(t: &Tunable, f: &Path) -> Option<String> {
    // cur_state follows the link's live speed, so the "original" would be a cap at whatever speed it ran at then:
    // going back means no cap.
    if matches!(t.target, Target::PcieLinkCap(_)) { return Some("0".into()); }
    let live = baseline_value(t, f)?;
    Some(uncapped_request(f, &live).unwrap_or(live))
}

/// The limit behind a cpufreq limit that something else holds down; None where it reads as it was set.
fn uncapped_request(f: &Path, live: &str) -> Option<String> {
    match f.file_name()?.to_str()? {
        "scaling_max_freq" => {
            if read(&f.with_file_name("cpuinfo_max_freq")).as_deref() != Some(live) { return None; }
            let top = read(&f.with_file_name("amd_pstate_max_freq"))?;
            (top.parse::<u64>().ok()? > live.parse::<u64>().ok()?).then_some(top)
        }
        "scaling_min_freq" => read(&f.with_file_name("amd_pstate_lowest_nonlinear_freq")).filter(|want| nonlinear_capped(f, want, live)),
        _ => None,
    }
}

/// A maximum clock that was accepted and reads lower only because boost is off.
pub fn boost_capped(f: &Path, requested: &str, live: &str) -> bool {
    uncapped_request(f, live).is_some_and(|top| f.ends_with("scaling_max_freq")
        && matches!((requested.parse::<u64>(), live.parse::<u64>(), top.parse::<u64>()), (Ok(want), Ok(got), Ok(top)) if got < want && want <= top))
}

/// `current` for the boot record: a maximum clock as it was asked for, also when the computer starts with boost off.
pub fn boot_value(t: &Tunable) -> Option<String> {
    if !matches!(t.target, Target::PerCcdPolicy("scaling_max_freq", _)) { return current(t); }
    let mut vals = files(t).into_iter().map(|f| original_value(t, &f));
    let first = vals.next()??;
    Some(if vals.all(|v| v.as_ref() == Some(&first)) { first } else { "mixed".into() })
}

/// cpufreq keeps the requested minimum in QoS, but exports the effective
/// minimum after applying the policy ceiling. Never use this to skip a write:
/// when the ceiling goes up the original nonlinear request must still apply.
pub fn nonlinear_capped(path: &Path, requested: &str, live: &str) -> bool {
    if path.file_name().and_then(|s| s.to_str()) != Some("scaling_min_freq") { return false; }
    let (Ok(want), Ok(got)) = (requested.parse::<u64>(), live.parse::<u64>()) else { return false };
    got > 0 && got < want
        && read(&path.with_file_name("amd_pstate_lowest_nonlinear_freq")).as_deref() == Some(requested)
        && read(&path.with_file_name("scaling_max_freq")).as_deref() == Some(live)
        && read(&path.with_file_name("cpuinfo_min_freq")).and_then(|s| s.parse::<u64>().ok()).is_some_and(|min| min <= got)
}

fn min_policy_state(files: &[PathBuf]) -> Option<(String, usize)> {
    if files.is_empty() { return None; }
    let (mut low, mut hw, mut capped) = (true, true, 0);
    for path in files {
        let live = read(path)?;
        hw &= read(&path.with_file_name("cpuinfo_min_freq")).as_deref() == Some(&live);
        let target = read(&path.with_file_name("amd_pstate_lowest_nonlinear_freq"));
        let limited = target.as_ref().is_some_and(|v| nonlinear_capped(path, v, &live));
        capped += usize::from(limited);
        low &= limited || target.as_ref() == Some(&live);
    }
    let value = if hw { "cpuinfo_min".into() } else if low { "lowest_nonlinear".into() }
        else if files.len() == 1 { format!("{} kHz", read(&files[0])?) } else { "mixed".into() };
    Some((value, capped))
}

/// btrfs shows a read policy with its parameter ("round-robin:262144") and takes it without one.
fn policy_name(shown: &str) -> &str { shown.split_once(':').map_or(shown, |(name, _)| name) }

/// Millisecond rows the kernel stores in jiffies.
fn in_ticks(key: &str) -> bool {
    key == "net.txq_reselection_ms" || key == "disk.dl_prio_aging_ms" || (key.starts_with("disk.bfq_") && key.ends_with("_ms"))
}

/// What a millisecond value reads as after the kernel kept it in timer ticks: rounded up both ways.
fn ms_in_ticks(ms: i64, hz: i64) -> i64 {
    let up = |a: i64, b: i64| (a + b - 1) / b;
    up(up(ms * hz, 1000) * 1000, hz)
}

/// The value the kernel keeps when it is asked for `want`, for the rows it rounds or caps without an error. None: it
/// keeps `want`, or what it makes of it is not certain from the number alone (see `held_by_neighbour`).
pub fn kernel_rounds_to(key: &str, want: i64, hz: Option<u32>) -> Option<i64> {
    let bytes = || u64::try_from(want).ok().map(|n| n.max(u64::try_from(unsafe { libc::sysconf(libc::_SC_PAGESIZE) }).unwrap_or(4096)));
    let kept = match key {
        "fs.pipe_max_size" => i64::try_from(bytes()?.checked_next_power_of_two()?).ok()?,
        "mm.fault_around_bytes" => 1i64.checked_shl(bytes()?.ilog2())?,
        "blk.io_timeout_ms" | "blk.dl_read_expire_ms" | "blk.dl_write_expire_ms" | "disk.sata_ramp_up_ms" => ms_in_ticks(want, i64::from(hz?)),
        "kernel.rcu_first_fqs" | "kernel.rcu_next_fqs" => want.min(i64::from(hz?)),
        "cpu.uncore_max_khz" | "cpu.uncore_min_khz" => want / 100_000 * 100_000,
        _ => return None,
    };
    (kept != want).then_some(kept)
}

/// Whether the row reads `live` instead of `want` because another setting holds it there: the other end of the range,
/// or the queue it is a part of.
fn held_by_neighbour(t: &Tunable, live: i64, want: i64) -> bool {
    let is_live = |p: &Path| read(p).and_then(|s| parse_int(&s)) == Some(live);
    let held_at = |name: &str| files(t).iter().any(|f| is_live(f) && is_live(&f.with_file_name(name)));
    match t.key {
        "cpu.max_perf_pct" => want < live && held_at("min_perf_pct"),
        "cpu.min_perf_pct" => want > live && held_at("max_perf_pct"),
        "blk.async_depth" => want > live && held_at("nr_requests"),
        _ => false,
    }
}

/// True if writing `data` over a file whose saved value is `orig` changes nothing.
pub fn same_value(t: &Tunable, orig: &str, data: &str) -> bool {
    if orig == data { return true; }
    // The kernel keeps these in its own ticks and rounds.
    if in_ticks(t.key) { return matches!((parse_int(orig), parse_int(data)), (Some(a), Some(b)) if (a - b).abs() < mglru_ttl_step_ms().clamp(1, 10) && (a == 0) == (b == 0)); }
    if let (Kind::Int { .. }, Some(live), Some(want)) = (t.kind, parse_int(orig), parse_int(data)) {
        if kernel_rounds_to(t.key, want, kernel_hz()) == Some(live) || held_by_neighbour(t, live, want) { return true; }
    }
    if t.key == "fs.btrfs_read_policy" && !data.contains(':') { return policy_name(orig) == data; }
    if matches!(t.options, Options::ListFile("energy_performance_available_preferences")) {
        return epp_mode(orig) == epp_mode(data);
    }
    match t.target {
        Target::SchedExt | Target::SchedExtMode => crate::scx::same(orig, data),
        Target::WqCpumask => parse_cpumask(orig) == parse_cpumask(data),
        Target::Irq | Target::DeviceIrq(_) | Target::NvmeIrq(_) | Target::WatchdogCpumask => cpu_list(orig) == cpu_list(data),
        Target::Column(..) => orig.split_whitespace().eq(data.split_whitespace()),
        // The kernel rounds the limit up to whole pages.
        Target::ZramMemLimit(_) => matches!((parse_int(orig), parse_int(data)), (Some(a), Some(b)) if a >= b && a - b < 4096 && (a == 0) == (b == 0)),
        // The drive stores whole kelvins: 80000 reads back as 79850.
        Target::NvmeTempWarn | Target::NvmeTempWarnOf(_) => matches!((parse_int(orig), parse_int(data)), (Some(a), Some(b)) if (a - b).abs() <= 500),
        Target::NetQueueMask(_) => parse_cpumask(orig) == parse_cpumask(data),
        _ => t.kind == Kind::Bool && bool_norm(orig).is_some() && bool_norm(orig) == bool_norm(data),
    }
}

/// Final guard before a root write. Allowed: anything resolving inside /sys
/// (PCI config only as the single latency byte), fixed /proc/sys files from
/// the table, and /proc/irq/<n>/smp_affinity_list.
fn is_hotplug_file(f: &Path) -> bool {
    let name = f.file_name().and_then(|n| n.to_str()).unwrap_or("");
    let parent = f.parent().and_then(|p| p.file_name()).and_then(|n| n.to_str()).unwrap_or("");
    match name {
        "online" => parent.strip_prefix("cpu").is_some_and(|n| !n.is_empty() && n.bytes().all(|b| b.is_ascii_digit())),
        "control" => parent == "smt",
        _ => false,
    }
}

pub fn write_checked(f: &Path, data: &str) -> Result<(), String> { Ok(try_write_checked(f, data)?) }

fn try_write_checked(f: &Path, data: &str) -> Result<(), WriteError> {
    end_read_pass();
    // CPU hot-plug changes the L3 grouping: never serve a stale topology after it.
    // Only cpuN/online and smt/control are hot-plug writes: every power/control (PCI, USB, AHCI
    // runtime PM -- dozens of files per apply) used to pay the settle sleep and drop the cache too.
    let hotplug = is_hotplug_file(f);
    if hotplug { invalidate_topology(); }
    let r = write_checked_inner(f, data);
    if hotplug {
        // Let the kernel finish the hot-plug (cache/, cpufreq policy) before the next read.
        std::thread::sleep(HOTPLUG_SETTLE_WRITE);
        invalidate_topology();
    }
    r
}

fn write_checked_inner(f: &Path, data: &str) -> Result<(), WriteError> {
    let s = f.to_string_lossy();
    if s.starts_with("/proc/") {
        let ok = is_irq_file(f)
            || (s.starts_with("/proc/sys/") && TUNABLES.iter().any(|t| match t.target {
                Target::File(p) | Target::Column(p, _) => p == s,
                Target::AnyFile(list) => list.contains(&s.as_ref()),
                Target::DirtyBytes { bytes, ratio } => bytes == s || ratio == s,
                Target::WatchdogCpumask => s == WATCHDOG_CPUMASK,
                _ => false,
            }));
        if !ok { return Err(WriteError::refused(format!("{s}: refused (outside the allowlist)"))); }
        return sysfs_write(f, data.as_bytes()).map_err(|e| WriteError::io(&s, &e));
    }
    let Some(real) = canonical_in_sysfs(f) else { return Err(WriteError::refused(format!("{s}: refused (outside the allowlist)"))) };
    if real.file_name().is_some_and(|n| n == "config") {
        if !is_pci_config(&real) { return Err(WriteError::refused(format!("{s}: refused (not a PCI config file)"))); }
        // Never write config space of a GPU, its slot siblings or the bridges above it,
        // nor of a sleeping device: the write would wake it through ACPI (D state on a
        // firmware-disabled dGPU).
        let tree = gpu_tree();
        if pci_unsafe_to_touch(&real, &tree, true) { return Err(WriteError::refused(format!("{s}: skipped (GPU tree or suspended device)"))); }
        return pci_latency_write_timeout(&real, data).map_err(|e| WriteError::io(&s, &e));
    }
    if is_pci_link_or_power(&real) {
        // power/control 'on' is meant to wake a device: only the GPU tree is off limits there.
        let is_link = real.parent().and_then(|p| p.file_name()).is_some_and(|n| n == "link");
        if pci_unsafe_to_touch(&real, &gpu_tree(), is_link) { return Err(WriteError::refused(format!("{s}: skipped (GPU tree or suspended device)"))); }
        return write_with_timeout(real, data.to_owned()).map_err(|e| WriteError::io(&s, &e));
    }
    if real.file_name().is_some_and(|n| n == "amd_x3d_mode") {
        return write_with_timeout(real, data.to_owned()).map_err(|e| WriteError::io(&s, &e));
    }
    sysfs_write(&real, data.as_bytes()).map_err(|e| WriteError::io(&s, &e))
}

/// `.../link/l1*_aspm`, `.../link/clkpm` and PCI `power/control` files: writes that can resume a device.
fn is_pci_link_or_power(real: &Path) -> bool {
    let name = real.file_name().and_then(|n| n.to_str()).unwrap_or("");
    let parent = real.parent().and_then(|p| p.file_name()).and_then(|n| n.to_str()).unwrap_or("");
    let in_pci = real.starts_with("/sys/devices") && real.to_string_lossy().contains("/0000:");
    in_pci && ((parent == "link" && (ASPM_FILES.contains(&name) || CLKPM_FILES.contains(&name))) || (parent == "power" && name == "control" && !real.to_string_lossy().contains("/usb")))
}

/// One independent OFD/flock held by BOTH parent and child. After a timeout
/// the parent can return, but a stalled kernel writer retains the lock until
/// its syscall finishes and the child exits. Any later hazardous write first
/// acquires the same lock (or fails without racing an unresolved write).
const FIRMWARE_WRITE_LOCK: &str = "/run/centurion/tune/firmware-write.lock";

fn firmware_write_lock() -> std::io::Result<std::fs::File> {
    crate::secure_dir("/run/centurion").map_err(std::io::Error::other)?;
    crate::secure_dir("/run/centurion/tune").map_err(std::io::Error::other)?;
    lock_firmware_writer(Path::new(FIRMWARE_WRITE_LOCK))
}

fn lock_firmware_writer(path: &Path) -> std::io::Result<std::fs::File> {
    use std::os::unix::fs::OpenOptionsExt;
    use std::os::unix::io::AsRawFd;
    let file = std::fs::OpenOptions::new().read(true).write(true).create(true).mode(0o600)
        .custom_flags(libc::O_NOFOLLOW | libc::O_CLOEXEC).open(path)?;
    let deadline = std::time::Instant::now() + std::time::Duration::from_secs(3);
    loop {
        if unsafe { libc::flock(file.as_raw_fd(), libc::LOCK_EX | libc::LOCK_NB) } == 0 {
            return Ok(file);
        }
        let err = std::io::Error::last_os_error();
        if !matches!(err.raw_os_error(), Some(libc::EAGAIN | libc::EINTR)) { return Err(err); }
        if std::time::Instant::now() >= deadline {
            return Err(std::io::Error::new(std::io::ErrorKind::TimedOut,
                "previous firmware/sysfs writer is unresolved; no new write started"));
        }
        std::thread::sleep(std::time::Duration::from_millis(20));
    }
}

/// Exactly one byte at 0x0D, with the same timeout and lock as firmware writes.
fn pci_latency_write_timeout(cfg: &Path, hex: &str) -> std::io::Result<()> {
    let value = u8::from_str_radix(hex.trim(), 16)
        .map_err(|_| std::io::Error::new(std::io::ErrorKind::InvalidInput, "bad latency byte"))?;
    let guard = firmware_write_lock()?;
    forked_firmware_write(cfg, &[value], Some(PCI_LATENCY_OFFSET as libc::off_t), &guard)
}

/// amd_x3d_mode can stall in a synchronous ACPI _DSM. The helper can return
/// after the deadline while the child retains the firmware lock until it exits.
fn write_with_timeout(p: PathBuf, data: String) -> std::io::Result<()> {
    let guard = firmware_write_lock().map_err(|e| std::io::Error::new(e.kind(), format!("firmware write lock: {e}")))?;
    forked_firmware_write(&p, data.as_bytes(), None, &guard)
}

#[cfg(test)]
thread_local! { static TEST_FAIL_ISOLATION: std::cell::Cell<bool> = const { std::cell::Cell::new(false) }; }

fn forked_firmware_write(
    path: &Path,
    bytes: &[u8],
    offset: Option<libc::off_t>,
    guard: &std::fs::File,
) -> std::io::Result<()> {
    use std::io::{Error, ErrorKind};
    use std::os::unix::ffi::OsStrExt;
    use std::os::unix::io::AsRawFd;

    let path = std::ffi::CString::new(path.as_os_str().as_bytes())
        .map_err(|_| Error::new(ErrorKind::InvalidInput, "bad path"))?;
    let lock_fd = guard.as_raw_fd();
    #[cfg(test)]
    let force_isolation_failure = TEST_FAIL_ISOLATION.with(|f| f.get());
    #[cfg(not(test))]
    let force_isolation_failure = false;
    // The child can start in a multithreaded process. Prepare data before
    // forking and use only async-signal-safe operations in the child.
    let pid = unsafe { libc::fork() };
    if pid < 0 {
        return Err(Error::last_os_error());
    }
    if pid == 0 {
        unsafe {
            // Keep only the firmware lock so the child cannot hold the
            // helper's reply pipe or its other locks open if the device stalls.
            // Fail closed if complete descriptor isolation is unavailable.
            // A bounded close loop cannot cover inherited descriptors above
            // a lowered RLIMIT_NOFILE. Preserve only the firmware lock.
            if force_isolation_failure
                || (lock_fd > 0
                && libc::syscall(libc::SYS_close_range, 0u32, (lock_fd - 1) as u32, 0u32) != 0)
                || libc::syscall(libc::SYS_close_range, lock_fd as u32 + 1, u32::MAX, 0u32) != 0
            {
                libc::_exit(libc::EIO);
            }
            let fd = libc::open(path.as_ptr(), libc::O_WRONLY | libc::O_NOFOLLOW | libc::O_CLOEXEC);
            if fd < 0 {
                libc::_exit(*libc::__errno_location() & 0xFF);
            }
            let data = bytes.as_ptr().cast::<libc::c_void>();
            let written = match offset {
                Some(offset) => libc::pwrite(fd, data, bytes.len(), offset),
                None => libc::write(fd, data, bytes.len()),
            };
            if written < 0 {
                libc::_exit(*libc::__errno_location() & 0xFF);
            }
            libc::_exit(if written as usize == bytes.len() { 0 } else { 255 });
        }
    }

    let end = std::time::Instant::now() + std::time::Duration::from_secs(3);
    loop {
        let mut status = 0;
        let result = unsafe { libc::waitpid(pid, &mut status, libc::WNOHANG) };
        if result == pid {
            return if libc::WIFEXITED(status) {
                match libc::WEXITSTATUS(status) {
                    0 => Ok(()),
                    255 => Err(Error::new(ErrorKind::WriteZero, "short write")),
                    errno => Err(Error::from_raw_os_error(errno)),
                }
            } else {
                Err(Error::other("writer terminated abnormally"))
            };
        }
        if result < 0 {
            let error = Error::last_os_error();
            if error.kind() != ErrorKind::Interrupted {
                return Err(error);
            }
        }
        if std::time::Instant::now() >= end {
            // A kernel-stalled child can outlive SIGKILL. It keeps the lock
            // until the kernel write ends and the child actually exits.
            unsafe {
                libc::kill(pid, libc::SIGKILL);
                libc::waitpid(pid, &mut status, libc::WNOHANG);
            }
            return Err(Error::new(ErrorKind::TimedOut,
                "write timed out after 3 s; hardware state unknown, later firmware writes serialized"));
        }
        std::thread::sleep(std::time::Duration::from_millis(20));
    }
}

/// CCD topology for the GUI and centurion-gamemode STATUS.
pub fn describe_topology() -> Value {
    let g = ccx_groups();
    let role = |r: &str| resolve_ccd(&g, r).map(|c| c.index);
    json!({
        "ccds": g.iter().map(|c| json!({"index": c.index, "cpus": fmt_cpu_list(&c.cpus),
                                          "l3_kib": c.l3_kib, "max_khz": c.max_khz})).collect::<Vec<_>>(),
        "cache_ccd": role("cache"), "frequency_ccd": role("frequency"),
        "online": fmt_cpu_list(&online_cpus()), "present": fmt_cpu_list(&present_cpus()),
        "vendor": cpu_vendor().as_str(),
        "hybrid": hybrid().map(|h| {
            let max = |set: &[usize]| set.iter().map(|&c| cpu_max_khz(c)).max().unwrap_or(0);
            json!({"pcores": fmt_cpu_list(&h.pcores), "ecores": fmt_cpu_list(&h.ecores),
                   "pcore_max_khz": max(&h.pcores), "ecore_max_khz": max(&h.ecores)})
        }),
    })
}

/// Entries the kernel offers that the table does not know: `sched_burst_*` sysctls under `sysctl_dir`
/// and feature bits in the text of debugfs sched/features. (name, value) - shown, never written.
pub fn discover_in(sysctl_dir: &Path, features: Option<&str>) -> Vec<(String, String)> {
    let known_files: Vec<&str> = TUNABLES.iter().filter_map(|t| match t.target { Target::File(p) => p.strip_prefix("/proc/sys/kernel/"), _ => None }).collect();
    let known_feats: Vec<&str> = TUNABLES.iter().filter_map(|t| match t.target { Target::SchedFeature(n) => Some(n), _ => None }).collect();
    let mut out: Vec<(String, String)> = std::fs::read_dir(sysctl_dir).into_iter().flatten().flatten().filter_map(|e| {
        let name = e.file_name().to_str()?.to_owned();
        if !name.starts_with("sched_burst_") { return None; }
        if known_files.contains(&name.as_str()) { return None; }
        Some((format!("kernel.{name}"), read(&e.path())?))
    }).collect();
    out.sort();
    for w in features.unwrap_or("").split_whitespace() {
        let (name, on) = match w.strip_prefix("NO_") { Some(n) => (n, "0"), None => (w, "1") };
        if !known_feats.contains(&name) { out.push((format!("sched feature {name}"), on.to_owned())); }
    }
    out
}

/// `discover_in` on the live system (sched/features only when readable: debugfs is root-only).
pub fn discovered() -> Vec<Value> {
    let feats = read(Path::new("/sys/kernel/debug/sched/features"));
    discover_in(Path::new("/proc/sys/kernel"), feats.as_deref()).into_iter().map(|(k, v)| json!({"name": k, "value": v})).collect()
}

/// Rows whose state costs a child process (iw, ethtool, hdparm), PCI config-space reads or waking the NPU.
fn slow_to_read(t: &Tunable) -> bool {
    matches!(t.target, Target::WifiPowerSave | Target::EthWol | Target::EthEee | Target::DiskApm(_) | Target::PciLatency | Target::NpuMode)
}

/// Read-only hardware policy contradictions; no firmware or GPU wake-up writes.
pub fn optimization_conflicts() -> Vec<Value> {
    let mut out = Vec::new();
    let mut add = |kind: &str, msg: String| out.push(json!({"kind":kind,"message":msg}));
    let profile = read(Path::new("/sys/firmware/acpi/platform_profile")).unwrap_or_default();
    let epps: Vec<_> = policies().into_iter()
        .filter_map(|p| read(&p.join("energy_performance_preference"))).collect();
    if (profile == "low-power" || profile == "quiet") && epps.iter().any(|x| x == "performance") {
        add("power", format!("Platform profile '{profile}' and performance EPP disagree; firmware power limits can override EPP."));
    }
    let mut capped = Vec::new();
    for p in policies() {
        let max = read(&p.join("scaling_max_freq")).and_then(|v| v.parse::<u64>().ok());
        let hw = read(&p.join("cpuinfo_max_freq")).and_then(|v| v.parse::<u64>().ok());
        if let (Some(max), Some(hw)) = (max, hw) {
            if hw > 0 && max < hw.saturating_mul(75)/100 { capped.push(p.file_name().and_then(|n| n.to_str()).unwrap_or("policy").to_owned()); }
        }
    }
    if !capped.is_empty() { add("cpu", format!("CPU max frequency is below 75% of hardware ceiling on {} policies (check power scene / thermal limits).", capped.len())); }
    if let Some(mode) = x3d_mode_path().and_then(|p| read(&p)) {
        if mode == "frequency" && ccx_groups().len() > 1 {
            add("x3d", "X3D scheduler currently favors frequency CCD; cache-heavy games may benefit from cache preference/launch affinity.".into());
        }
    }
    if irqbalance_running() { add("irq", "irqbalance may overwrite per-device IRQ affinity changes.".into()); }
    let fw = |name: &str| -> Option<i64> {
        let path = Path::new("/sys/class/firmware-attributes/lenovo-wmi-other-0/attributes")
            .join(name).join("current_value");
        read(&path)?.parse().ok()
    };
    if let (Some(pl1),Some(pl2),Some(pl3)) = (fw("ppt_pl1_spl"),fw("ppt_pl2_sppt"),fw("ppt_pl3_fppt")) {
        if pl1 > pl2 || pl2 > pl3 {
            add("firmware",format!("Lenovo CPU PL limits are not ordered: SPL {pl1} W / SPPT {pl2} W / FPPT {pl3} W; check platform profile and firmware readback."));
        }
    }
    if let (Some(cl),Some(pl1)) = (fw("ppt_cpu_cl"),fw("ppt_pl1_spl")) {
        if cl > pl1 { add("firmware",format!("CPU cross-loading limit {cl} W exceeds sustained PL1 {pl1} W; firmware may clamp it.")); }
    }

    let tiers = swap_tiers_from(&std::fs::read_to_string("/proc/swaps").unwrap_or_default());
    let z = tiers.iter().filter(|v| v["zram"] == true).filter_map(|v| v["priority"].as_i64()).max();
    let disk = tiers.iter().filter(|v| v["zram"] == false).filter_map(|v| v["priority"].as_i64()).max();
    if matches!((z,disk), (Some(z),Some(d)) if d >= z) {
        add("swap", "Disk swap priority is at least as high as zram priority; under pressure disk I/O may occur before compression.".into());
    }
    out
}
/// Snapshot of the current swap tier order; no swapoff on running systems.
pub fn swap_tiers_from(raw: &str) -> Vec<Value> {
    raw.lines().skip(1).filter_map(|l| {
        let mut f = l.split_whitespace();
        let (name, kind, size, used, priority) = (f.next()?,f.next()?,f.next()?.parse::<u64>().ok()?,f.next()?.parse::<u64>().ok()?,f.next()?.parse::<i64>().ok()?);
        Some(json!({"device":name,"kind":kind,"size_kib":size,"used_kib":used,"priority":priority,"zram":name.starts_with("/dev/zram")}))
    }).collect()
}

/// Draft metadata is advisory: it never authorizes a write. Fixed system-wide
/// targets can survive a restart; device slots need a unique physical identity.
/// Network namespaces, transient zram/F2FS and arbitrary device groups are excluded.
fn draft_identity(t: &Tunable, fs: &[PathBuf]) -> Option<String> {
    let fixed = |p: &str| p.starts_with("/proc/sys/vm/") || p.starts_with("/proc/sys/kernel/")
        || p.starts_with("/sys/kernel/mm/") || p.starts_with("/sys/kernel/debug/sched/")
        || p.starts_with("/sys/module/") || p == "/sys/power/mem_sleep";
    match t.target {
        Target::File(p) if fixed(p) => Some(format!("fixed:{p}")),
        Target::DirtyBytes { bytes, ratio } => Some(format!("dirty:{bytes}:{ratio}")),
        Target::SchedFeature(name) => Some(format!("sched-feature:{name}")),
        Target::SchedDomain(level, attr) => Some(format!("sched-domain:{level}:{attr}")),
        Target::AnyFile(paths) if paths.iter().all(|p| fixed(p)) => Some(format!("fixed-alternatives:{}", paths.join("|"))),
        Target::NvmeQueue(attr, slot) => {
            if fs.len() != 1 { return None; }
            let devices = nvme_namespaces();
            let (serial_ns, dev) = devices.get(slot)?;
            let wwid = read(&dev.join("wwid"))?;
            if !valid_draft_wwid(&wwid) || serial_ns.len() > 512 ||
                devices.iter().filter(|(s, _)| s == serial_ns).count() != 1 ||
                std::fs::read_dir("/sys/block").ok()?.filter_map(Result::ok).filter(|e| read(&e.path().join("wwid")).as_deref() == Some(wwid.as_str())).count() != 1 {
                return None;
            }
            // Bind the identity to the actual queue file used by this describe.
            if canonical_in_sysfs(&dev.join("queue").join(attr)).as_ref() != fs.first() || files(t).as_slice() != fs { return None; }
            Some(storage_token("draft", &json!(["nvme-queue", serial_ns, wwid, attr])))
        }
        _ => None,
    }
}

fn valid_draft_wwid(s: &str) -> bool {
    // Kernel WWIDs use eui., uuid. or nvme. formats. Reject placeholders and
    // control characters. Serial/namespace uniqueness is checked separately.
    if s.len() > 512 || !s.bytes().all(|c| c.is_ascii_graphic()) { return false; }
    let hex = |x: &str| !x.is_empty() && x.bytes().all(|c| c.is_ascii_hexdigit());
    let nonzero = |x: &str| x.bytes().any(|c| c.is_ascii_hexdigit() && c != b'0');
    if let Some(x) = s.strip_prefix("eui.") { return matches!(x.len(), 16 | 32) && hex(x) && nonzero(x); }
    if let Some(x) = s.strip_prefix("uuid.") {
        return x.len()==36 && x.bytes().enumerate().all(|(i,c)| if [8,13,18,23].contains(&i) { c==b'-' } else { c.is_ascii_hexdigit() }) && nonzero(x);
    }
    if let Some(x) = s.strip_prefix("nvme.") {
        let parts: Vec<_> = x.split('-').collect();
        return parts.len()==4 && parts[0].len()==4 && parts[3].len()==8 && parts.iter().all(|p| hex(p)) && nonzero(parts[1]) && nonzero(parts[3]);
    }
    false
}

// Only report readable counters. A missing discard thread is not zero pending work.
fn f2fs_gc_context(path: &Path) -> Value {
    let mut counters = Map::new();
    for attr in ["free_segments", "dirty_segments", "pending_discard", "gc_min_sleep_time"] {
        if let Some(n) = read(&path.with_file_name(attr)).and_then(|s| s.parse::<u64>().ok()) {
            counters.insert(attr.to_owned(), json!(n));
        }
    }
    Value::Object(counters)
}

/// Leaves out the estimates for values the running kernel does not offer.
fn keep_offered_moves(row: &mut Value) {
    let offered: Vec<Value> = row["options"].as_array().into_iter().flatten().map(|o| o["value"].clone()).collect();
    if let Some(moves) = row["effects"]["moves"].as_array_mut() { moves.retain(|m| offered.contains(&m["to"])); }
}

/// Tunable list for the GUI.
pub fn describe() -> Value { describe_with(false) }

/// `light` (the GUI's 4 s poll): rows that are slow to read come back as {"key", "cached": true} —
/// no tool is spawned and no config space is read; the GUI keeps what the last full describe said.
/// Nothing but an apply changes those rows, and the GUI asks for a full describe after one.
/// A light reply also leaves out "help": the texts never change and were about two thirds of every
/// poll's reply (built here, piped, parsed there, then ignored — the GUI only reads them when it
/// builds its rows, which it does from a full describe).
pub fn describe_with(light: bool) -> Value {
    let _pass = read_pass();
    let copy = root_snapshot();
    let debugfs = copy.as_ref().filter(|_| debugfs_mounted());
    // One /proc walk per describe, not one per IRQ row (the light poll runs every 4 s).
    let irqbalance = irqbalance_running();
    let reclaim_off = read(Path::new("/proc/sys/vm/zone_reclaim_mode")).as_deref() == Some("0");
    let known = if light { tunerisk::Known::default() } else { tunerisk::Known::load() };
    // A few rows decide over many: each is read once.
    let seen = std::cell::RefCell::new(std::collections::HashMap::<String, Option<String>>::new());
    let live = |key: &str| seen.borrow_mut().entry(key.to_owned()).or_insert_with(|| find(key).and_then(current)).clone();
    let rows: Vec<Value> = TUNABLES.iter().filter(|t| vendor_ok(t)).map(|t| {
        if light && slow_to_read(t) { return json!({"key": t.key, "cached": true}); }
        let (fs, kept) = if is_irq(t) { irq_split(t) } else { (files(t), 0) };
        let draft = draft_identity(t, &fs);
        let limits = limits(t, &fs);
        // A limit that another row sets is not the field's: a draft may change both.
        let own = limits.filter(|l| find(l.by).is_none()).or(match t.kind { Kind::Int { min, max } => Some(Limits { min, max, by: "centurion" }), _ => None });
        let offered = options(t);
        let off = if light { Vec::new() } else { options_off(t, &offered) };
        let opts: Vec<Value> = offered.into_iter().map(|(v, l)| json!({"value": v, "label": l})).collect();
        let floor = matches!(t.target, Target::MinFreq).then(|| min_policy_state(&fs));
        let current = match &floor {
            Some(state) => state.as_ref().map(|(name, _)| name.clone()),
            None => current_with(t, &fs),
        };
        let mut row = json!({
            "key": t.key, "group": t.group, "label": row_label(t),
            "kind": match t.kind { Kind::Choice => "choice", Kind::Int { .. } => "int", Kind::Bool => "bool" },
            "options": opts, "min": own.map(|l| l.min), "max": own.map(|l| l.max),
            // debugfs is root-only (0700): unprivileged callers cannot tell; root checks at write time.
            "available": !fs.is_empty() || (t.debugfs && debugfs.map(|m| m.contains_key(t.key)).unwrap_or(true)),
            "debugfs": t.debugfs, "root_only": t.root_only, "caution": t.risky(), "hotplug": is_hotplug(t.key), "user_switch": user_switch(t), "home": home(t.key),
            "files": fs.len(), "slow": slow_to_read(t), "draft_identity": draft,
            "current": current.or_else(|| if t.debugfs { debugfs } else if t.root_only { copy.as_ref() } else { None }.and_then(|m| copied(m, t.key))),
        });
        if is_irq(t) { row["irqs"] = json!({"movable": fs.len(), "kept": kept}); }
        if matches!(t.target, Target::NvmeQueue(..) | Target::F2fs(..) | Target::NvmeControllerLatency(..) | Target::NvmeIrq(_)
            | Target::PciAspmNvme(_) | Target::NvmeTempWarnOf(_)) {
            row["base_label"] = json!(t.label);
        }
        if matches!(t.key, "vm.min_slab_ratio" | "vm.min_unmapped_ratio") && reclaim_off {
            row["zone_reclaim_off"] = json!(true);
        }
        if t.key == "vm.vfs_cache_pressure" {
            if let Some(n) = read(Path::new("/proc/sys/vm/vfs_cache_pressure_denom")).and_then(|s| s.parse::<u32>().ok()).filter(|&n| n > 0) {
                row["pressure_denom"] = json!(n);
            }
        }
        if bound_storage(t) {
            row["storage_bound"] = json!(true);
            let binding = fs.first().and_then(|p| storage_binding(t, p));
            if let Some((target, instance, stamp)) = binding {
                let path = &fs[0];
                row["label"] = json!(storage_label_at(t, path).unwrap_or_else(|| t.label.to_owned()));
                if matches!(t.target, Target::F2fs("gc_max_sleep_time", _)) {
                    row["gc_context"] = f2fs_gc_context(path);
                }
                if storage_stamp(t, path).as_ref() == Some(&stamp) {
                    row["storage_target"] = json!(target);
                    row["storage_instance"] = json!(instance);
                } else {
                    row["draft_identity"] = Value::Null;
                    row["available"] = json!(false);
                }
            } else {
                row["draft_identity"] = Value::Null;
                row["available"] = json!(false);
            }
        }
        if let (Target::NpuMode, Some(dev)) = (t.target, fs.first()) { row["npu"] = crate::npu::describe(dev); }
        if matches!(t.target, Target::NvmeQueue("max_sectors_kb", _)) && fs.first().and_then(|p| nvme_request_limits(p)).is_none() {
            row["available"] = json!(false);
        }
        if matches!(t.target, Target::MinFreq) && row["current"] == "lowest_nonlinear" {
            if let Some((_, n)) = floor.flatten().filter(|(_, n)| *n > 0) {
                row["conflict"] = json!(format!("Lowest nonlinear is limited by scaling_max_freq on {n} policies. Raise the CCD ceiling only if you want a higher floor."));
            }
        }
        if !light {
            if let Some(e) = crate::effects::of(t.key) {
                row["effects"] = e.to_json();
                if matches!(t.options, Options::BracketedOr(_)) { keep_offered_moves(&mut row); }
            }
            row["help"] = json!(t.help); row["paths"] = json!(sample_paths(&fs));
            describe_rules(t, &fs, limits, &off, &live, &mut row);
            known.describe(t.key, &mut row);
        }
        if let Target::RaplWatts(_) = t.target {
            let sources = rapl_sources(&fs);
            row["rapl"] = json!({"tdp": sources.iter().find_map(|s| s.tdp),
                "sources": sources.iter().map(|s| json!({"name": s.name, "package": s.package, "watts": s.watts, "enabled": s.enabled})).collect::<Vec<_>>()});
        }
        if matches!(t.target, Target::Boost) && turbo_off_in_firmware(&fs) {
            row["conflict"] = json!("The firmware has switched turbo off, so the CPU stays at its base clock. Linux cannot switch it back on; another power profile or the BIOS setup may.");
        }
        if is_irq(t) && irqbalance {
            row["conflict"] = json!("irqbalance is running: it would undo this setting within seconds. Applying a CCD stops it; restoring starts it again.");
        }
        row
    }).collect();
    let mut m = Map::new();
    m.insert("ok".into(), json!(true));
    m.insert("sched_ext_health".into(), crate::scx::health());
    m.insert("tunables".into(), Value::Array(rows));
    m.insert("topology".into(), describe_topology());
    m.insert("vendor".into(), json!(cpu_vendor().as_str()));
    m.insert("conflicts".into(), Value::Array(optimization_conflicts()));
    m.insert("swap_tiers".into(), Value::Array(swap_tiers_from(&std::fs::read_to_string("/proc/swaps").unwrap_or_default())));
    let mut firmware = Map::new();
    for key in ["ppt_pl1_spl", "ppt_pl2_sppt", "ppt_pl3_fppt", "ppt_cpu_cl", "gpu_nv_ctgp", "cpu_temp", "gpu_temp"] {
        let p = Path::new("/sys/class/firmware-attributes/lenovo-wmi-other-0/attributes").join(key).join("current_value");
        if let Some(v) = read(&p).and_then(|s| s.parse::<i64>().ok()) { firmware.insert(key.into(), json!(v)); }
    }
    m.insert("firmware_limits".into(), Value::Object(firmware));
    if !light {
        m.insert("discovered".into(), Value::Array(discovered()));
        m.insert("shadows".into(), SHADOWS.iter().map(|(g, w, k)| json!({"global": g, "when": w, "keys": k})).collect());
        m.insert("refines".into(), REFINES.iter().map(|(g, k)| json!({"global": g, "keys": k})).collect());
    }
    Value::Object(m)
}

/// What a full describe says about a row besides its value: risk, unit, range, partners, and why it cannot be set now.
/// The names are the contract with the GUI (docs/TECHNICAL.md).
fn describe_rules(t: &Tunable, fs: &[PathBuf], limits: Option<Limits>, off: &[&str], live: tunerisk::Words, row: &mut Value) {
    let now = row["current"].as_str().map(str::to_owned);
    tunerisk::describe_risk(t.key, now.as_deref(), row);
    let unit = tunerisk::unit(t.key);
    if !unit.is_empty() { row["unit"] = json!(unit); }
    if let Some(l) = limits { row["limits"] = json!({"min": l.min, "max": l.max, "by": l.by}); }
    if matches!(t.key, "fs.pipe_max_size" | "mm.fault_around_bytes") { row["step"] = json!("pow2"); }
    else if let Some(n) = step(t, fs) { row["step"] = json!(n); }
    let pairs: Vec<Value> = tunerisk::partners(t.key).map(|(key, rel)| json!({"key": key, "rel": rel})).collect();
    if !pairs.is_empty() { row["pairs"] = json!(pairs); }
    if !off.is_empty() { row["options_off"] = json!(off); }
    if let Some(need) = tunerisk::unmet(t.key, &|_| None, live) {
        row["unavailable"] = json!({"code": Code::NeedsFirst.as_str(), "needs": needs_json(need_row(need), need.value)});
    } else if row["available"] == false {
        row["unavailable"] = json!({"code": Code::NotHere.as_str()});
    }
}

/// Compare the exact key set using declared types. No live device reads or writes. Summaries are no values: a preset
/// that says "mixed" equals its approved copy, which leaves that row out.
pub fn same_preset_values(a: &Map<String, Value>, b: &Map<String, Value>) -> bool {
    let (a, b) = (without_summaries(a), without_summaries(b));
    fn normalized(k: &str, v: &Value) -> Option<String> {
        let t = find(k)?;
        let s = match v {
            Value::String(s) => s.trim().to_owned(),
            Value::Number(n) => n.to_string(),
            Value::Bool(b) if t.kind == Kind::Bool => if *b { "1".into() } else { "0".into() },
            _ => return None,
        };
        match t.kind {
            Kind::Int { min, max } => s.parse::<i64>().ok().filter(|n| (min..=max).contains(n)).map(|n| n.to_string()),
            Kind::Bool => bool_norm(&s).map(str::to_owned),
            Kind::Choice => v.as_str().map(|_| s),
        }
    }
    a.len() == b.len() && a.iter().all(|(k, v)| b.get(k).is_some_and(|w| {
        normalized(k, v).zip(normalized(k, w)).is_some_and(|(x, y)| x == y)
    }))
}

/// Known keys with values that validate against *this* machine; knobs this machine lacks are not stored.
#[allow(clippy::type_complexity)]
pub fn clean_values(values: &Map<String, Value>) -> Result<(Map<String, Value>, Vec<Value>), Vec<Value>> {
    let (clean, rejected, dropped) = sort_values(values);
    if rejected.is_empty() { Ok((clean, dropped)) } else { Err(rejected) }
}

/// The same for a preset the user approves in spite of refused values: these are left out and listed. What the safety
/// audit refuses stays out here as well. Err: nothing is left to approve.
#[allow(clippy::type_complexity)]
pub fn clean_values_forced(values: &Map<String, Value>) -> Result<(Map<String, Value>, Vec<Value>), Vec<Value>> {
    let (clean, rejected, mut dropped) = sort_values(values);
    if clean.is_empty() && !rejected.is_empty() { return Err(rejected); }
    dropped.extend(rejected);
    Ok((clean, dropped))
}

/// (what can be stored, refused values, values left out without a refusal)
fn sort_values(values: &Map<String, Value>) -> (Map<String, Value>, Vec<Value>, Vec<Value>) {
    let _pass = read_pass();
    let mut clean = Map::new();
    let mut rejected = Vec::new();
    let mut dropped = Vec::new();
    for (k, v) in values {
        // "mixed" and the like: the narrower rows of the preset carry the values. Said only where there is none.
        if let (true, Some(t)) = (is_summary(v), find(k)) {
            if !narrower(k).any(|n| values.get(n).is_some_and(|v| !is_summary(v))) {
                dropped.push(json!({"key": k, "error": format!("'{}' describes several devices and is not a value; left as it is", v.as_str().unwrap_or("").trim()), "summary": true, "label": t.label}));
            }
            continue;
        }
        match find(k) {
            // Not present right now (a CCD parked, SMT off, another pstate mode, a device asleep): kept, so the
            // stored preset stays whole -- apply_values skips it while it is absent. Dropping it made a scene's
            // "replace" treat the key as left over and put it back to its original. A choice is checked against
            // live options, which an absent row has none of: kept as given if it has a value's shape.
            Some(t) if files(t).is_empty() && !t.debugfs => match validate(t, v) {
                Ok(s) => { clean.insert(k.clone(), json!(s)); }
                Err(_) if t.kind == Kind::Choice && options(t).is_empty()
                    && v.as_str().map(str::trim).is_some_and(|s| !s.is_empty() && s.len() <= 64
                        && s.bytes().all(|b| b.is_ascii_alphanumeric() || b"_+-.".contains(&b))) => {
                    clean.insert(k.clone(), json!(v.as_str().unwrap().trim()));
                }
                // As before for an absent row: left out, not fatal; now reported.
                Err(e) => dropped.push(json!({"key": k, "error": format!("not available here and not storable: {e}")})),
            },
            Some(t) => match accept(t, v) {
                Ok(s) => { clean.insert(k.clone(), json!(s)); }
                Err(e) => rejected.push(e.to_row(k)),
            },
            None if RETIRED_KEYS.contains(&k.as_str()) => {}
            None => rejected.push(Refusal::new(Code::UnknownKey, "unknown key").to_row(k)),
        }
    }
    // Values the safety audit refuses are never stored (reported, not fatal:
    // one bad legacy key must not block a whole batch of scene presets).
    for i in crate::autotune::audit(&clean, &crate::autotune::AuditCtx::live()).into_iter().filter(|i| i.reject) {
        clean.remove(&i.key);
        dropped.push(Refusal::new(Code::SafetyLimit, format!("refused by the safety audit: {}", i.msg)).by("centurion").to_row(&i.key));
    }
    (clean, rejected, dropped)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn original_of_the_idle_limit_is_a_limit_and_not_a_flag() {
        let t = find("cpu.cstate_max").unwrap();
        let file = |cpu: usize, state: usize| PathBuf::from(format!("{CPU_DIR}/cpu{cpu}/cpuidle/state{state}/disable"));
        let (a, b, c1) = (file(0, 3), file(1, 3), file(0, 2));
        let all: &[(&Path, &str)] = &[(&a, "0"), (&b, "0")];
        // POLL, C1, C2, C3 with C3 switched off by us: everything was on before.
        assert_eq!(original_with(t, all, vec![false, false, false, true]).as_deref(), Some("all"));
        // C3 was off already, we took C2 as well.
        assert_eq!(original_with(t, &[(&c1, "0")], vec![false, false, true, true]).as_deref(), Some("2"));
        // We switched C3 on.
        assert_eq!(original_with(t, &[(&a, "1")], vec![false; 4]).as_deref(), Some("2"));
        assert_eq!(original_with(t, all, vec![]), None);
    }

    #[test]
    fn idle_limit_of_the_disable_flags() {
        for (flags, want) in [(&[false, false, false][..], "all"), (&[false, false, true], "1"), (&[false, true, true], "0"),
                              (&[true, true, true], "0"), (&[false, true, false], "mixed")] {
            assert_eq!(cstate_value(flags), want, "{flags:?}");
        }
    }
    #[test]
    fn a_summary_of_several_devices_is_no_value() {
        for word in ["mixed", " mixed ", "custom", "stock (per driver)", "offline 8-15", "4000000 kHz"] { assert!(is_summary(&json!(word)), "{word}"); }
        for word in [json!("ccd0"), json!("all"), json!("offline"), json!(" kHz"), json!("fast kHz"), json!(0), json!(true), json!("")] { assert!(!is_summary(&word), "{word}"); }
        let m = |v: Value| v.as_object().unwrap().clone();
        // Every global row whose files can disagree, with its narrower rows: the global one must not cover them.
        for &(global, _, keys) in SHADOWS.iter().filter(|s| s.1.is_none()) {
            let mut values = m(json!({global: "mixed"}));
            // One of them can be a global row itself (irq.nvme): left to its own narrower rows here.
            for k in keys { values.insert((*k).into(), json!(if SHADOWS.iter().any(|s| s.0 == *k) { "mixed" } else { "1" })); }
            assert!(shadowed(&values).is_empty(), "{global}");
            values.insert(global.into(), json!("1"));
            assert_eq!(shadowed(&values).len(), keys.len(), "{global}");
        }
        for (global, keys) in REFINES {
            assert!(find(global).is_some() && keys.iter().all(|k| find(k).is_some()), "{global}");
            assert!(narrower(global).eq(keys.iter().copied().chain(SHADOWS.iter().filter(|s| s.0 == *global).flat_map(|s| s.2.iter().copied()))));
        }
        // The three rows a preset of the four-view page could hold, and nothing of them is refused or stored.
        let auto = m(json!({"cpu.boost": "mixed", "irq.affinity": "mixed", "pci.aspm_links": "stock (per driver)", "vm.swappiness": 60, "cpu.boost_ccd1": "0"}));
        let (clean, dropped) = clean_values(&auto).unwrap();
        assert!(["cpu.boost", "irq.affinity", "pci.aspm_links"].iter().all(|k| !clean.contains_key(*k)));
        assert_eq!(clean["vm.swappiness"], "60");
        let said: Vec<&str> = dropped.iter().filter(|d| d["summary"] == true).filter_map(|d| d["key"].as_str()).collect();
        assert_eq!(said, ["irq.affinity", "pci.aspm_links"], "the boost of a CCD stands in the preset, so nothing is lost there");
        assert!(same_preset_values(&auto, &m(json!({"vm.swappiness": "60", "cpu.boost_ccd1": 0}))));
        // Approved in spite of a refused value: the value is left out and named, the rest is stored.
        let bad = m(json!({"vm.swappiness": 60, "thp.enabled": "sometimes", "vm.page_cluster": "many"}));
        assert_eq!(clean_values(&bad).unwrap_err().len(), 2);
        let (clean, dropped) = clean_values_forced(&bad).unwrap();
        assert_eq!((clean.len(), dropped.len(), &clean["vm.swappiness"]), (1, 2, &json!("60")));
        assert!(clean_values_forced(&m(json!({"thp.enabled": "sometimes"}))).is_err(), "nothing is left to approve");
        // An unknown key is still refused, whatever it says.
        assert!(clean_values(&m(json!({"no.such.key": "mixed"}))).is_err());
    }
    #[test]
    fn same_preset_values_matches_integer_json_and_string() {
        let m = |v: Value| v.as_object().unwrap().clone();
        let saved = m(json!({"vm.min_free_kbytes": 262144, "kernel.sched_schedstats": true, "thp.enabled": "madvise"}));
        // Integer JSON and the approved string are the same value, for Int and Bool.
        assert!(same_preset_values(&saved, &m(json!({"vm.min_free_kbytes": "262144", "kernel.sched_schedstats": "1", "thp.enabled": "madvise"}))));
        assert!(same_preset_values(&saved, &m(json!({"vm.min_free_kbytes": " 262144 ", "kernel.sched_schedstats": 1, "thp.enabled": " madvise"}))));
        // A different value, a missing key, an extra key: no match.
        assert!(!same_preset_values(&saved, &m(json!({"vm.min_free_kbytes": "262145", "kernel.sched_schedstats": "1", "thp.enabled": "madvise"}))));
        assert!(!same_preset_values(&saved, &m(json!({"vm.min_free_kbytes": 262144, "thp.enabled": "madvise"}))));
        assert!(!same_preset_values(&saved, &m(json!({"vm.min_free_kbytes": 262144, "kernel.sched_schedstats": true, "thp.enabled": "madvise", "mm.ksm_run": "0"}))));
        assert!(!same_preset_values(&saved, &m(json!({"vm.min_free_kbytes": 262144, "kernel.sched_schedstats": false, "thp.enabled": "madvise"}))));
        assert!(!same_preset_values(&saved, &m(json!({"vm.min_free_kbytes": 262144, "kernel.sched_schedstats": true, "thp.enabled": "always"}))));
        // Invalid types, out-of-range and unknown keys never match, not even themselves.
        for bad in [json!({"vm.min_free_kbytes": [262144]}), json!({"vm.min_free_kbytes": 262144.5}), json!({"vm.min_free_kbytes": "x"}),
                    json!({"vm.min_free_kbytes": 1}), json!({"vm.min_free_kbytes": true}), json!({"thp.enabled": 1}), json!({"no.such.key": "1"})] {
            assert!(!same_preset_values(&m(bad.clone()), &m(bad.clone())), "{bad}");
        }
        assert!(same_preset_values(&Map::new(), &Map::new()));
    }
    #[test]
    fn storage_stamp_detects_replaced_attribute() {
        let root = std::env::temp_dir().join(format!("centurion-stamp-{}", std::process::id()));
        let dir = root.join("nvme0n1/queue");
        std::fs::create_dir_all(&dir).unwrap();
        std::fs::write(root.join("nvme0n1/wwid"), "eui.0011223344556677").unwrap();
        let file = dir.join("nr_requests");
        std::fs::write(&file, "64").unwrap();
        let old = storage_stamp_at(&root, &file, true).unwrap();
        std::fs::rename(&file, dir.join("old")).unwrap();
        std::fs::write(&file, "64").unwrap();
        assert_ne!(storage_stamp_at(&root, &file, true), Some(old));
        std::fs::write(root.join("nvme0n1/wwid"), "unknown").unwrap();
        assert!(storage_stamp_at(&root, &file, true).is_none());
        std::fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn persistent_draft_identity_is_not_a_slot_number() {
        assert!(valid_draft_wwid("eui.0011223344556677"));
        for s in ["", "eui.000000", "uuid.0000-0000", "eui.12\n34", "unknown"] { assert!(!valid_draft_wwid(s)); }
        assert!(draft_identity(find("thp.enabled").unwrap(), &[]).is_some());
        for t in TUNABLES.iter().filter(|t| matches!(t.target, Target::NvmeQueue(..) | Target::F2fs(..) | Target::ZramMemLimit(..) | Target::DiskApm(..))) {
            assert!(draft_identity(t, &[]).is_none());
        }
    }
    fn two_ccd() -> Vec<Ccx> {
        vec![
            Ccx { index: 0, cpus: (0..8).chain(16..24).collect(), l3_kib: 98304, max_khz: 5_200_000 },
            Ccx { index: 1, cpus: (8..16).chain(24..32).collect(), l3_kib: 32768, max_khz: 5_400_000 },
        ]
    }
    #[test]
    fn f2fs_slots_ignore_global_directories_and_keep_missing_attributes_in_place() {
        let root = std::env::temp_dir().join(format!("centurion-f2fs-{}", std::process::id()));
        for name in ["features", "tuning", "nvme1n1p4", "nvme1n1p3"] {
            std::fs::create_dir_all(root.join(name)).unwrap();
        }
        for name in ["nvme1n1p4", "nvme1n1p3"] {
            std::fs::write(root.join(name).join("free_segments"), "100").unwrap();
        }
        std::fs::write(root.join("nvme1n1p4/readdir_ra"), "1").unwrap();
        let dirs = f2fs_instances(&root);
        assert_eq!(dirs, [root.join("nvme1n1p3"), root.join("nvme1n1p4")]);
        let max_path = dirs[0].join("gc_max_sleep_time");
        std::fs::write(dirs[0].join("dirty_segments"), "unavailable").unwrap();
        assert_eq!(f2fs_gc_context(&max_path), json!({"free_segments": 100}));
        std::fs::write(dirs[0].join("pending_discard"), "0").unwrap();
        assert_eq!(f2fs_gc_context(&max_path)["pending_discard"], 0);
        assert!(!dirs[0].join("readdir_ra").exists());
        assert!(dirs[1].join("readdir_ra").is_file());
        assert!(find("f2fs.fs2.gc_idle").is_none());
        assert!(RETIRED_KEYS.contains(&"f2fs.fs2.gc_idle"));
        assert!(matches!(find("f2fs.fs2.live.gc_min_sleep_time").unwrap().target, Target::F2fs("gc_min_sleep_time", 1)));
        std::fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn nvme_request_size_checks_the_live_queue_before_planning() {
        let dir = std::env::temp_dir().join(format!("centurion-request-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let t = find("blk.nvme1.max_sectors_kb").unwrap();
        let file = dir.join("max_sectors_kb");
        let plan = |v| plan_with(t, v, vec![file.clone()]);
        assert!(plan("128").is_err());
        std::fs::write(dir.join("max_hw_sectors_kb"), "1024").unwrap();
        std::fs::write(dir.join("logical_block_size"), "4096").unwrap();
        assert_eq!(plan("1024").unwrap(), [(file.clone(), "1024".to_owned())]);
        for bad in ["0", "5", "1028"] { assert!(plan(bad).is_err()); }
        std::fs::write(dir.join("max_hw_sectors_kb"), "128").unwrap();
        assert!(plan("1024").is_err());
        std::fs::write(dir.join("logical_block_size"), "512").unwrap();
        assert!(plan("125").is_ok());
        std::fs::write(dir.join("logical_block_size"), "0").unwrap();
        assert!(plan("128").is_err());
        std::fs::remove_dir_all(dir).unwrap();
    }

    #[test]
    fn manual_rows_have_validated_limits_and_owners() {
        for (key, page, min, max) in [
            ("fs.inotify.max_queued_events", "kernel", 1024, 262144),
            ("fs.aio_max_nr", "kernel", 65536, 1048576),
            ("vm.numa_stat", "kernel", 0, 1),
            ("vm.min_slab_ratio", "kernel", 0, 100),
            ("vm.min_unmapped_ratio", "kernel", 0, 100),
            ("net.tx_queue_len", "network", 16, 16384),
            ("net.dev_weight_rx_bias", "network", 1, 8),
            ("net.dev_weight_tx_bias", "network", 1, 8),
            ("net.tcp_tso_rtt_log", "network", 0, 31),
            ("net.tcp_rcvbuf_low_rtt", "network", 0, 100000),
            ("net.tcp_pingpong_thresh", "network", 1, 255),
            ("net.tcp_backlog_ack_defer", "network", 0, 1),
            ("f2fs.fs1.gc_max_sleep_time", "storage", 1, 600000),
            ("f2fs.fs2.gc_max_sleep_time", "storage", 1, 600000),
            ("net.tcp_moderate_rcvbuf", "network", 0, 1),
            ("net.tcp_min_tso_segs", "network", 1, 64),
            ("net.tcp_tso_win_divisor", "network", 1, 64),
            ("net.tcp_rmem_max", "network", 131_072, 1_073_741_824),
            ("net.tcp_wmem_max", "network", 65_536, 1_073_741_824),
            ("vm.lowmem_reserve_ratio_dma32", "kernel", 16, 1024),
            ("nvme.temp_warn_c", "", 40, 95),
            ("fs.f2fs_cp_interval_s", "", 10, 600),
            ("fs.f2fs_wb_interval_ms", "", 100, 30_000),
        ] {
            let t = find(key).unwrap();
            assert_eq!(home(key), page);
            for n in [min - 1, min, max, max + 1] {
                assert_eq!(validate(t, &json!(n)).is_ok(), (min..=max).contains(&n), "{key} {n}");
            }
        }
        for slot in 0..2 {
            for attr in ["nomerges", "wbt_lat_usec", "max_sectors_kb", "iostats"] {
                let key = format!("blk.nvme{}.{attr}", slot + 1);
                assert_eq!(home(&key), "");
                assert!(matches!(find(&key).unwrap().target, Target::NvmeQueue(a, i) if a == attr && i == slot));
                let global = format!("blk.{attr}");
                let mut values = Map::new();
                values.insert(key.clone(), json!(1));
                assert!(shadowed(&values).is_empty());
                values.insert(global.clone(), json!(0));
                assert_eq!(shadowed(&values), [(key.as_str(), global.as_str())]);
            }
            for attr in ["gc_idle_interval", "discard_idle_interval", "readdir_ra", "gc_max_sleep_time"] {
                let key = format!("f2fs.fs{}.{attr}", slot + 1);
                assert_eq!(home(&key), "storage");
                assert!(matches!(find(&key).unwrap().target, Target::F2fs(a, i) if a == attr && i == slot));
            }
        }
    }
    #[test]
    fn shadows_cover_every_per_device_row() {
        for &(g, _, keys) in SHADOWS {
            assert!(find(g).is_some(), "{g}");
            for k in keys {
                assert!(find(k).is_some(), "{k}");
                // The GUI greys in a single pass: what a shadowed row covers stands in the list above it too.
                for below in SHADOWS.iter().filter(|s| s.0 == *k).flat_map(|s| s.2) {
                    assert!(keys.contains(below), "{below} is covered by {k} and missing from {g}");
                }
            }
        }
        // Every row tune-helper's overlap guard would refuse next to its global row has an entry.
        let per_device = ["blk.nvme", "pm.nvme1", "pm.nvme2", "cpu.wake_latency_ccd", "irq.nvme", "irq.network", "irq.nvidia",
                          "pci.aspm_n", "nvme1.", "nvme2."];
        for t in TUNABLES.iter().filter(|t| per_device.iter().any(|p| t.key.starts_with(p))) {
            assert!(SHADOWS.iter().any(|s| s.2.contains(&t.key)), "{} has no global row in SHADOWS", t.key);
        }
    }
    #[test]
    fn pcie_link_cap_offers_only_nvme_and_network_ports() {
        let root = std::env::temp_dir().join(format!("centurion-pcie-{}", std::process::id()));
        let (thermal, pci) = (root.join("thermal"), root.join("pci"));
        let mk = |n: usize, port: &str, child: &str, class: &str| {
            let cd = thermal.join(format!("cooling_device{n}"));
            std::fs::create_dir_all(&cd).unwrap();
            std::fs::write(cd.join("type"), format!("PCIe_Port_Link_Speed_{port}\n")).unwrap();
            std::fs::write(cd.join("cur_state"), "0\n").unwrap();
            std::fs::write(cd.join("max_state"), "4\n").unwrap();
            let c = pci.join(port).join(child);
            std::fs::create_dir_all(&c).unwrap();
            std::fs::write(c.join("class"), format!("{class}\n")).unwrap();
        };
        mk(0, "0000:00:01.1", "0000:01:00.0", "0x030000");  // GPU: never offered
        mk(1, "0000:00:02.1", "0000:03:00.0", "0x010802");  // NVMe
        mk(2, "0000:00:01.2", "0000:02:00.0", "0x010802");  // NVMe, lower address
        mk(3, "0000:00:02.2", "0000:04:00.0", "0x028000");  // network
        mk(4, "0000:00:08.1", "0000:08:00.0", "0x060400");  // bridge: not offered
        std::fs::create_dir_all(thermal.join("cooling_device9")).unwrap();
        std::fs::write(thermal.join("cooling_device9/type"), "Processor\n").unwrap();
        let ports: Vec<String> = pcie_cap_ports_in(&thermal, &pci).into_iter().map(|p| p.port).collect();
        assert_eq!(ports, ["0000:00:01.2", "0000:00:02.1", "0000:00:02.2"]);
        std::fs::write(pci.join("0000:00:02.2/0000:04:00.0/class"), "0x028000\n").unwrap();
        std::fs::create_dir_all(pci.join("0000:00:02.2/0000:04:00.0/power")).unwrap();
        std::fs::write(pci.join("0000:00:02.2/0000:04:00.0/power/runtime_status"), "suspended\n").unwrap();
        assert_eq!(pcie_cap_ports_in(&thermal, &pci).len(), 2, "a sleeping device is not woken by a link change");
        std::fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn pcie_link_cap_steps_are_bounded_by_the_port() {
        let root = std::env::temp_dir().join(format!("centurion-pcie-plan-{}", std::process::id()));
        std::fs::create_dir_all(&root).unwrap();
        std::fs::write(root.join("cur_state"), "1").unwrap();
        std::fs::write(root.join("max_state"), "4").unwrap();
        let t = find("pci.link_cap1").unwrap();
        assert_eq!(plan_with(t, "2", vec![root.join("cur_state")]).unwrap(), vec![(root.join("cur_state"), "2".to_owned())]);
        assert!(plan_with(t, "5", vec![root.join("cur_state")]).is_err());
        // The raw state, so that undoing it writes back what was there; the original is no cap at all.
        assert_eq!(baseline_value(t, &root.join("cur_state")).as_deref(), Some("1"));
        assert!(validate(t, &json!("9")).is_err());
        std::fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn xps_needs_a_multi_queue_nic() {
        let root = std::env::temp_dir().join(format!("centurion-nic-{}", std::process::id()));
        let mk = |nic: &str, q: &str, f: &str| {
            let d = root.join(nic).join("queues").join(q);
            std::fs::create_dir_all(&d).unwrap();
            std::fs::write(d.join(f), "0").unwrap();
            std::fs::create_dir_all(root.join(nic).join("device")).unwrap();
        };
        mk("wlp4s0", "tx-0", "xps_cpus");
        mk("wlp4s0", "rx-0", "rps_cpus");
        mk("enp5s0", "tx-0", "xps_cpus");
        mk("enp5s0", "tx-1", "xps_cpus");
        let names = |attr: &str| {
            let mut v: Vec<String> = nic_queue_attrs(&root, attr).iter()
                .map(|p| p.strip_prefix(&root).unwrap().display().to_string()).collect();
            v.sort();
            v
        };
        assert_eq!(names("xps_cpus"), vec!["enp5s0/queues/tx-0/xps_cpus", "enp5s0/queues/tx-1/xps_cpus"]);
        assert_eq!(names("rps_cpus"), vec!["wlp4s0/queues/rx-0/rps_cpus"]);  // RPS works on a single queue
        std::fs::remove_dir_all(&root).unwrap();
    }
    #[test]
    fn shadowed_keys() {
        let m = |v: Value| v.as_object().unwrap().clone();
        let v = m(json!({"irq.affinity": "all", "irq.nvme": "ccd1", "irq.network": "all", "blk.nvme1.scheduler": "none"}));
        let mut s = shadowed(&v);
        s.sort();
        assert_eq!(s, vec![("irq.network", "irq.affinity"), ("irq.nvme", "irq.affinity")]);
        // Without the global row the per-device rows stand.
        assert!(shadowed(&m(json!({"irq.nvme": "ccd1", "blk.nvme1.scheduler": "none"}))).is_empty());
        // A drive's row stands under two globals and is named once, under the one that decides.
        assert_eq!(shadowed(&m(json!({"irq.affinity": "all", "irq.nvme": "ccd1", "irq.nvme2": "ccd0"}))), [("irq.nvme", "irq.affinity"), ("irq.nvme2", "irq.affinity")]);
        assert_eq!(shadowed(&m(json!({"irq.affinity": "mixed", "irq.nvme": "ccd1", "irq.nvme2": "ccd0"}))), [("irq.nvme2", "irq.nvme")]);
        assert!(shadowed(&m(json!({"irq.affinity": "mixed", "irq.nvme": "mixed", "irq.nvme1": "ccd1", "irq.nvme2": "ccd0"}))).is_empty());
        // `when`: only dynamic EPP "enabled" owns the EPP rows.
        assert_eq!(shadowed(&m(json!({"cpu.dynamic_epp": "enabled", "cpu.epp": "performance"}))), vec![("cpu.epp", "cpu.dynamic_epp")]);
        assert!(shadowed(&m(json!({"cpu.dynamic_epp": "disabled", "cpu.epp": "performance"}))).is_empty());
        // Layered on purpose: per-CCD EPP refines the global EPP row.
        assert!(shadowed(&m(json!({"cpu.epp": "performance", "cpu.epp_ccd1": "balance_power"}))).is_empty());
    }
    #[test]
    fn interrupts_the_kernel_places_are_left_out() {
        let root = std::env::temp_dir().join(format!("centurion-irq-{}", std::process::id()));
        let mk = |n: u32, mode: u32, handlers: &[&str]| {
            let d = root.join(n.to_string());
            for h in handlers { std::fs::create_dir_all(d.join(h)).unwrap(); }
            let f = d.join("smp_affinity_list");
            std::fs::write(&f, "0-31").unwrap();
            std::fs::set_permissions(&f, std::os::unix::fs::PermissionsExt::from_mode(mode)).unwrap();
            f
        };
        let control = mk(40, 0o644, &["nvme0q0"]);
        let managed = mk(41, 0o444, &["nvme0q1"]);          // a recent kernel says so itself
        let queue = mk(42, 0o644, &["nvme1q12"]);           // an older one does not
        let shared = mk(43, 0o644, &["nvme2q0", "nvme2q1"]);  // one vector for the whole drive: movable
        let wifi = mk(44, 0o644, &["mt7925e"]);
        let gpio = mk(45, 0o644, &["ACPI:Event"]);
        let all = vec![control.clone(), managed, queue, shared.clone(), wifi.clone(), gpio.clone()];
        assert_eq!(movable_irqs(all.clone(), &Value::Null), (vec![control.clone(), shared.clone(), wifi.clone(), gpio.clone()], 2));
        // Refused once: left out until the number belongs to something else.
        assert_eq!(movable_irqs(all.clone(), &json!({"45": "ACPI:Event"})), (vec![control.clone(), shared.clone(), wifi.clone()], 3));
        assert_eq!(movable_irqs(all, &json!({"45": "xhci_hcd"})).1, 2);
        std::fs::remove_dir_all(&root).unwrap();

        let f = Path::new("/proc/irq/41/smp_affinity_list");
        assert!(irq_held(f, "/proc/irq/41/smp_affinity_list: Operation not permitted (os error 1)"));
        assert!(irq_held(f, "x: Input/output error (os error 5)") && !irq_held(f, "x: No space left on device (os error 28)"));
        assert!(!irq_held(Path::new("/proc/sys/vm/swappiness"), "x: (os error 1)"));
    }
    #[test]
    fn nvme_rows_follow_the_drive_behind_their_slot() {
        let root = std::env::temp_dir().join(format!("centurion-nvmeslot-{}", std::process::id()));
        let (blocks, class) = (root.join("block"), root.join("class"));
        let ns = |name: &str, serial: &str| {
            std::fs::create_dir_all(blocks.join(name).join("device")).unwrap();
            std::fs::write(blocks.join(name).join("device/serial"), serial).unwrap();
        };
        let ctl = |name: &str, serial: &str| {
            std::fs::create_dir_all(class.join(name)).unwrap();
            std::fs::write(class.join(name).join("serial"), serial).unwrap();
        };
        // With multipath nvme0n1 is a namespace of subsystem 0, here behind controller 1.
        ns("nvme0n1", "B"); ns("nvme0n2", "B"); ns("nvme1n1", "A");
        ctl("nvme0", "A"); ctl("nvme1", "B");
        let at = |slot| nvme_controller_at(&blocks, &class, slot);
        assert_eq!((at(0), at(1)), (Some(class.join("nvme0")), Some(class.join("nvme1"))));
        assert_eq!((at(2), at(3)), (None, None), "a second namespace is no second drive");
        std::fs::remove_dir_all(&root).unwrap();
    }
    #[test]
    fn aspm_of_one_device() {
        let dev = |d: &str, v: [&str; 3]| ASPM_FILES.iter().zip(v).filter(|(_, v)| !v.is_empty())
            .map(|(f, v)| (PathBuf::from(format!("/sys/devices/{d}/link/{f}")), Some(v.to_owned()))).collect::<Vec<_>>();
        let state = |v: Vec<(PathBuf, Option<String>)>| aspm_state(v.into_iter());
        assert_eq!(state(dev("a", ["1", "1", "1"])), Some("l1ss"));
        assert_eq!(state(dev("a", ["1", "0", "0"])), Some("l1"));
        assert_eq!(state(dev("a", ["1", "", ""])), Some("l1"));
        assert_eq!(state(dev("a", ["0", "0", "0"])), Some("off"));
        assert_eq!(state([dev("a", ["0", "", ""]), dev("b", ["1", "", ""])].concat()), Some("mixed"));
        assert_eq!(state(vec![]), None);
        let t = find("pci.aspm_nvme1").unwrap();
        let mut files: Vec<PathBuf> = dev("a", ["1", "1", "1"]).into_iter().map(|x| x.0).collect();
        files.sort();
        let data = |v: &str| plan_with(t, v, files.clone()).unwrap().into_iter().map(|x| x.1).collect::<Vec<_>>();
        assert!(files[2].ends_with("l1_aspm"));
        assert_eq!((data("off"), data("l1"), data("l1ss")), (vec!["0".into(), "0".into(), "0".into()], vec!["0".into(), "0".into(), "1".into()], vec!["1".into(), "1".into(), "1".to_owned()]));
        assert!(best_effort(t) && best_effort(find("irq.nvme1").unwrap()) && best_effort(find("irq.affinity").unwrap()));
    }
    #[test]
    fn park_record_matching() {
        let rec = serde_json::json!({"role": "frequency", "label": "park frequency CCD (CCD1: 8-15,24-31)",
                                     "cpus": [8, 9, 10, 11, 12, 13, 14, 15, 24, 25, 26, 27, 28, 29, 30, 31]});
        let off: Vec<usize> = (8..16).chain(24..32).collect();
        let (role, label, _) = match_park_record(&rec, &off).unwrap();
        assert_eq!(role, "frequency");
        assert!(label.contains("CCD1"));
        assert!(match_park_record(&rec, &[]).is_none());                 // everything back online: stale
        assert!(match_park_record(&rec, &off[..8]).is_none());           // partially online: not this state
        assert!(match_park_record(&serde_json::json!({"role": "x", "cpus": []}), &[]).is_none());
    }
    #[test]
    fn discovery_lists_only_what_the_table_does_not_know() {
        let root = std::env::temp_dir().join(format!("centurion-sysctl-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&root);
        std::fs::create_dir_all(&root).unwrap();
        for (f, v) in [("sched_burst_inherit_type", "2"), ("sched_burst_fork_atavistic", "1"), ("sched_bore", "1"), ("sched_burst_exclude_kthreads", "0")] {
            std::fs::write(root.join(f), format!("{v}\n")).unwrap();
        }
        let d = discover_in(&root, Some("PLACE_LAG NO_HRTICK NEXT_BUDDY NO_SOME_NEW_BIT LATENCY_WARN"));
        let names: Vec<&str> = d.iter().map(|x| x.0.as_str()).collect();
        assert_eq!(names, ["kernel.sched_burst_exclude_kthreads", "kernel.sched_burst_fork_atavistic", "sched feature SOME_NEW_BIT", "sched feature LATENCY_WARN"]);
        assert_eq!(d[2].1, "0");
        let _ = std::fs::remove_dir_all(&root);
    }
    #[test]
    fn irqbalance_is_found_and_only_restarted_when_we_stopped_it() {
        let root = std::env::temp_dir().join(format!("centurion-proc-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&root);
        for (pid, comm) in [("1", "init"), ("812", "irqbalance"), ("900", "irqbalance-ui"), ("self", "x")] {
            std::fs::create_dir_all(root.join(pid)).unwrap();
            std::fs::write(root.join(pid).join("comm"), format!("{comm}\n")).unwrap();
        }
        assert_eq!(irqbalance_pids_in(&root), vec![812]);
        let _ = std::fs::remove_dir_all(root.join("812"));
        assert!(irqbalance_pids_in(&root).is_empty());
        let _ = std::fs::remove_dir_all(&root);
    }
    #[test]
    fn a_failed_daemon_restart_keeps_its_mark_for_the_next_restore() {
        use std::cell::Cell;
        let (running, starts, marked) = (Cell::new(false), Cell::new(0), Cell::new(true));
        let attempt = |works: bool| resume_marked(|| running.get(),
            || { starts.set(starts.get() + 1); if works { running.set(true); Ok(()) } else { Err("did not start".into()) } },
            || marked.set(false));
        // The first start fails: the mark stays, so the restart is not lost.
        assert!(attempt(false).is_err());
        assert!(marked.get());
        // The next restore retries and only then drops the mark.
        assert_eq!(attempt(true), Ok(true));
        assert!(!marked.get());
        assert_eq!(starts.get(), 2);
        // A late start (already running at the retry) drops the mark without a second copy.
        let (starts, marked) = (Cell::new(0), Cell::new(true));
        assert_eq!(resume_marked(|| true, || { starts.set(1); Ok(()) }, || marked.set(false)), Ok(false));
        assert_eq!((starts.get(), marked.get()), (0, false));
    }
    #[test]
    fn slice_request_reads_back_and_is_inherited() {
        if !slice_supported() { return; }  // kernel without the EEVDF slice request: the row stays hidden
        std::thread::spawn(|| {
            if set_thread_slice_us(1500).is_err() { return; }  // sandbox refusing sched_setattr
            assert_eq!(thread_slice_ns().unwrap(), 1_500_000);
            assert_eq!(std::thread::spawn(|| thread_slice_ns().unwrap()).join().unwrap(), 1_500_000, "new threads inherit it");
            set_thread_slice_us(0).unwrap();
            assert_ne!(thread_slice_ns().unwrap(), 1_500_000, "0 = back to the default slice");
        }).join().unwrap();
    }
    #[test]
    fn net_if_and_btrfs_discard_files() {
        let root = std::env::temp_dir().join(format!("centurion-netbtrfs-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&root);
        let net = root.join("net");
        // eth0: physical, has the attribute; lo: no device link; wlan0: physical, no attribute.
        for (dev, attr) in [("eth0", true), ("lo", true), ("wlan0", false)] {
            std::fs::create_dir_all(net.join(dev)).unwrap();
            if dev != "lo" { std::fs::create_dir_all(net.join(dev).join("device")).unwrap(); }
            if attr { std::fs::write(net.join(dev).join("threaded"), "0\n").unwrap(); }
        }
        assert_eq!(net_if_files(&net, "threaded"), vec![net.join("eth0/threaded")]);
        let fs = root.join("btrfs");
        std::fs::create_dir_all(fs.join("aaaa-1/discard")).unwrap();
        std::fs::write(fs.join("aaaa-1/discard/kbps_limit"), "0\n").unwrap();
        std::fs::create_dir_all(fs.join("features")).unwrap();
        assert_eq!(btrfs_discard_files(&fs, "kbps_limit"), vec![fs.join("aaaa-1/discard/kbps_limit")]);
        assert!(btrfs_discard_files(&fs, "iops_limit").is_empty());
        // zram0: in use with a secondary algorithm; zram1: none configured; zram2: not initialised.
        let blk = root.join("block");
        for (d, size, recomp) in [("zram0", "8589934592", "#1: lzo lz4 [zstd]"), ("zram1", "8589934592", ""), ("zram2", "0", "#1: [zstd]")] {
            std::fs::create_dir_all(blk.join(d)).unwrap();
            std::fs::write(blk.join(d).join("disksize"), size).unwrap();
            std::fs::write(blk.join(d).join("recomp_algorithm"), recomp).unwrap();
        }
        assert_eq!(zram_recomp_devs(&blk), vec![blk.join("zram0")]);
        assert!(zram_action("reset").is_err());
        let _ = std::fs::remove_dir_all(&root);
        for k in ["blk.kyber_read_lat_ns", "blk.dl_fifo_batch", "blk.bfq_slice_idle_ms", "btrfs.discard_kbps_limit", "kernel.yield_type",
                  "net.tcp_notsent_lowat", "net.gro_flush_timeout", "net.busy_poll", "net.napi_threaded", "mm.ksm_advisor",
                  "thp.khp_max_ptes_shared", "thp.use_zero_page", "vm.compact_unevictable_allowed", "vm.dirtytime_expire_seconds"] {
            assert!(find(k).is_some(), "{k}");
        }
        // Elevator tunables come after the elevator in the table: apply writes them once it is active.
        let pos = |k: &str| TUNABLES.iter().position(|t| t.key == k).unwrap();
        assert!(pos("blk.scheduler") < pos("blk.kyber_read_lat_ns") && pos("blk.scheduler") < pos("blk.bfq_low_latency"));
    }
    #[test]
    fn new_targets() {
        assert_eq!(wifi_ifname(Path::new("/sys/class/net/wlan0")).as_deref(), Some("wlan0"));
        assert_eq!(wifi_ifname(Path::new("/sys/class/net/wlp4s0")).as_deref(), Some("wlp4s0"));
        assert!(wifi_ifname(Path::new("/sys/class/net/../../etc")).is_none());
        assert!(wifi_ifname(Path::new("/sys/class/net/a/b")).is_none());
        assert!(wifi_ifname(Path::new("/sys/class/net/averyveryverylongname")).is_none());
        assert!(wifi_ifname(Path::new("/etc/passwd")).is_none());
        assert!(crate::scx::binary("sh").is_none());           // not an allowlisted scheduler
        assert!(crate::scx::binary("../../bin/sh").is_none());
        assert!(wifi_set(Path::new("/sys/class/net/wlan0"), "2").is_err());
        assert!(ata_disk_name_ok("sda") && ata_disk_name_ok("sdaa") && !ata_disk_name_ok("sda1") && !ata_disk_name_ok("nvme0n1"));
        assert_eq!(apm_dev(Path::new("/sys/devices/pci0000:00/0000:00:17.0/ata1/host0/target0:0:0/0:0:0:0/block/sda/dev")).as_deref(), Some("sda"));
        assert!(apm_dev(Path::new("/etc/passwd")).is_none());
        assert!(apm_set(Path::new("/sys/devices/x/block/sda/dev"), "0").is_err());
        for k in ["cpu.idle_governor", "thp.mthp_64k", "thp.khp_max_ptes_none", "net.tcp_congestion",
                  "net.default_qdisc", "net.wifi_power_save", "pci.aspm_links", "sched.ext",
                  "disk.apm_0", "pm.ahci_runtime_timeout", "pm.ahci_disk_runtime", "pm.ahci_port_runtime",
                  "net.wol", "rf.bluetooth", "rf.wlan", "rf.wwan", "gpu.amdgpu_abm", "usb.autosuspend_ms",
                  "vm.defrag_mode", "kernel.sched_bore", "kernel.infinity_smt_divisor", "sched.feat_preempt_short", "blk.rq_affinity", "net.eee"] {
            assert!(find(k).is_some(), "{k}");
        }
        assert!(best_effort(find("pci.aspm_links").unwrap()));
        for k in ["rf.wlan", "rf.bluetooth", "rf.wwan"] { assert!(user_switch(find(k).unwrap()), "{k}"); }
        assert!(!user_switch(find("net.wifi_power_save").unwrap()));
    }
    #[test]
    fn nvme_serial_slots() {
        let root = std::env::temp_dir().join(format!("centurion-nvme-sort-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&root);
        for (n, serial) in [("nvme3n1", "Z"), ("nvme2n1", "A"), ("nvme1n1p3", "BAD")] {
            let d = root.join(n).join("device");
            std::fs::create_dir_all(&d).unwrap();
            std::fs::write(d.join("serial"), serial).unwrap();
        }
        let out = nvme_namespaces_at(&root);
        assert_eq!(out.len(), 2);
        assert_eq!(out[0].0, "A:1");
        assert_eq!(out[1].0, "Z:1");
        let _ = std::fs::remove_dir_all(&root);
    }
    #[test]
    fn swap_tier_parser() {
        let v = swap_tiers_from("Filename Type Size Used Priority\n/dev/zram0 partition 10000 200 100\n/dev/nvme0n1p3 partition 20000 0 -2\n");
        assert_eq!(v.len(), 2);
        assert_eq!(v[0]["priority"], 100);
        assert_eq!(v[0]["zram"], true);
        assert_eq!(v[1]["zram"], false);
    }
    #[test]
    fn bracketed() {
        let (s, o) = parse_bracketed("always [madvise] never");
        assert_eq!(s.as_deref(), Some("madvise"));
        assert_eq!(o, vec!["always", "madvise", "never"]);
        assert_eq!(parse_bracketed("none voluntary (full) lazy").0.as_deref(), Some("full"));
        assert_eq!(restorable("[none] mq-deadline kyber"), "none");
        assert_eq!(restorable("2000"), "2000");
    }
    #[test]
    fn l3_groups_during_smt_offline() {
        // Mid-hot-plug snapshot: cpu0 still lists its (now offline) siblings, cpu1 does not.
        let online: Vec<usize> = (0..16).collect();
        let mut e = vec![(0, cpu_list("0-7,16-23"), 98304), (1, cpu_list("0-7"), 98304)];
        for c in 2..8 { e.push((c, cpu_list("0-7"), 98304)); }
        for c in 8..16 { e.push((c, cpu_list("8-15,24-31"), 32768)); }
        let mut g = group_l3(e, &online);
        g.sort_by_key(|g| g.cpus[0]);
        for (i, x) in g.iter_mut().enumerate() { x.index = i; }
        assert_eq!(g.len(), 2);
        assert_eq!(g[0].cpus, (0..8).collect::<Vec<_>>());
        assert_eq!(g[1].cpus, (8..16).collect::<Vec<_>>());
        assert_eq!(resolve_ccd(&g, "cache").unwrap().index, 0);
    }
    #[test]
    fn table_invariants() {
        for (i, a) in TUNABLES.iter().enumerate() {
            assert!(TUNABLES[i + 1..].iter().all(|b| b.key != a.key), "duplicate {}", a.key);
            assert!(a.key.len() <= 64 && a.key.bytes().all(|b| b.is_ascii_alphanumeric() || b"._".contains(&b)));
        }
        // Hot-plug rows last, pstate mode first.
        let n = TUNABLES.len();
        let pos: Vec<usize> = HOTPLUG_KEYS.iter().map(|k| TUNABLES.iter().position(|t| t.key == *k).unwrap()).collect();
        assert_eq!(pos, vec![n - 2, n - 1]);
        assert_eq!(TUNABLES[0].key, "cpu.pstate_status");
        // Per-CCD overrides must be applied after the global rows they override.
        let pos = |k: &str| TUNABLES.iter().position(|t| t.key == k).unwrap();
        for (global, per) in [("cpu.governor", "cpu.governor_ccd0"), ("cpu.epp", "cpu.epp_ccd0"),
                              ("cpu.boost", "cpu.boost_ccd0"), ("cpu.min_freq", "cpu.max_freq_ccd0")] {
            assert!(pos(global) < pos(per), "{per} must follow {global}");
        }
    }
    #[test]
    fn validation() {
        let sw = find("vm.swappiness").unwrap();
        assert_eq!(validate(sw, &json!(10)).unwrap(), "10");
        assert!(validate(sw, &json!(999)).is_err());
        assert!(validate(sw, &json!("1; rm")).is_err());
        assert!(validate(sw, &json!("../x")).is_err());
        let b = find("kernel.sched_schedstats").unwrap();
        assert_eq!(validate(b, &json!("Y")).unwrap(), "1");
        assert_eq!(validate(b, &json!("true")).unwrap(), "1");
        assert_eq!(validate(b, &json!("false")).unwrap(), "0");
        assert_eq!(parse_int("0x0007"), Some(7));
        assert_eq!(validate(find("usb.autosuspend").unwrap(), &json!(-1)).unwrap(), "-1");
    }
    #[test]
    fn vendors() {
        assert_eq!(vendor_from_cpuinfo("processor\t: 0\nvendor_id\t: GenuineIntel\n"), Vendor::Intel);
        assert_eq!(vendor_from_cpuinfo("vendor_id : AuthenticAMD"), Vendor::Amd);
        assert_eq!(vendor_from_cpuinfo("model name : x"), Vendor::Any);
        // Vendor-specific rows are tagged; shared rows stay portable.
        assert_eq!(find("cpu.x3d_mode").unwrap().vendor, Vendor::Amd);
        assert_eq!(find("cpu.intel_pstate_status").unwrap().vendor, Vendor::Intel);
        assert_eq!(find("cpu.epp").unwrap().vendor, Vendor::Any);
        let pos = |k: &str| TUNABLES.iter().position(|t| t.key == k).unwrap();
        assert!(pos("cpu.intel_pstate_status") < pos("cpu.governor"));
        assert!(pos("cpu.epp") < pos("cpu.epp_pcore") && pos("cpu.max_perf_pct") < pos("cpu.min_perf_pct"));
        assert!(pos("cpu.uncore_max_khz") < pos("cpu.uncore_min_khz"));
        assert!(inverted(Path::new("/sys/devices/system/cpu/intel_pstate/no_turbo")));
    }
    #[test]
    fn mglru_ttl_uses_exact_kernel_ticks() {
        for (hz, step) in [(Some(100), 10), (Some(250), 4), (Some(300), 10), (Some(1000), 1), (Some(1024), 125), (None, 1000)] {
            assert_eq!(mglru_ttl_step_for_hz(hz), step);
            for value in ["0", "1000", "60000"] { assert!(mglru_ttl_supported(value, step)); }
            for value in ["-1", "60001"] { assert!(!mglru_ttl_supported(value, step)); }
        }
        assert!(!mglru_ttl_supported("337", 4));
        assert!(mglru_ttl_supported("340", 4));
        assert!(mglru_ttl_supported("337", 1));
    }
    #[test]
    fn cpu_formats() {
        assert_eq!(cpu_list("0-3,8-11"), vec![0, 1, 2, 3, 8, 9, 10, 11]);
        assert_eq!(fmt_cpu_list(&[17, 0, 1, 2, 3, 8, 16]), "0-3,8,16-17");
        let ccd1: Vec<usize> = (8..16).chain(24..32).collect();
        assert_eq!(cpumask_hex(&ccd1), "ff00ff00");
        assert_eq!(parse_cpumask("ff00ff00"), ccd1);
        assert_eq!(cpumask_hex(&[0, 40]), "100,00000001");
        assert_eq!(parse_cpumask("100,00000001"), vec![0, 40]);
        assert_eq!(parse_cpumask("zz"), Vec::<usize>::new());
        assert_eq!(size_kib("96M"), 98304);
    }
    #[test]
    fn roles() {
        let g = two_ccd();
        assert_eq!(resolve_ccd(&g, "cache").unwrap().index, 0);
        assert_eq!(resolve_ccd(&g, "frequency").unwrap().index, 1);
        assert_eq!(resolve_ccd(&g, "ccd1").unwrap().index, 1);
        assert!(resolve_ccd(&g, "ccd7").is_none());
        assert!(resolve_ccd(&g[..1], "cache").is_none());
        // Same advertised max clock: frequency = the smaller-cache die.
        let mut tied = two_ccd();
        tied[1].max_khz = tied[0].max_khz;
        assert_eq!(resolve_ccd(&tied, "frequency").unwrap().index, 1);
        // Symmetric part: neither role resolves, only ccdN.
        let mut sym = tied.clone();
        sym[1].l3_kib = sym[0].l3_kib;
        assert!(resolve_ccd(&sym, "cache").is_none() && resolve_ccd(&sym, "frequency").is_none());
        // Parking never offers cpu0's CCD.
        assert!(role_options(&g, true).iter().all(|(k, _)| k != "ccd0"));
        assert_eq!(role_matching(&g, &(8..16).chain(24..32).collect::<Vec<_>>()).as_deref(), Some("ccd1"));
        assert_eq!(role_matching(&g, &[0, 1]), None);
    }
    #[test]
    fn homes_name_real_uncalibrated_rows() {
        let all: Vec<&str> = [HOME_NETWORK, HOME_STORAGE, HOME_KERNEL].concat();
        let mut seen = std::collections::HashSet::new();
        for k in &all {
            assert!(seen.insert(*k), "{k} listed twice");
            let t = find(k).unwrap_or_else(|| panic!("{k} is not a tunable"));
            assert_ne!(t.group, "CPU", "{k}: CPU rows stay on the Optimizations tab");
            assert!(!t.key.starts_with("cpu."), "{k}");
            assert_ne!(home(k), "");
        }
        assert_eq!(home("vm.swappiness"), "");
        assert_eq!(home("net.tcp_congestion"), "");
    }
    #[test]
    fn sched_domain_levels() {
        let root = std::env::temp_dir().join(format!("centurion-sd-{}", std::process::id()));
        for (cpu, levels) in [(0, ["SMT", "MC", "PKG"]), (1, ["SMT", "MC", "PKG"])] {
            for (i, l) in levels.iter().enumerate() {
                let d = root.join(format!("cpu{cpu}/domain{i}"));
                std::fs::create_dir_all(&d).unwrap();
                std::fs::write(d.join("name"), format!("{l}\n")).unwrap();
                std::fs::write(d.join("imbalance_pct"), "117\n").unwrap();
            }
        }
        std::fs::remove_file(root.join("cpu1/domain2/imbalance_pct")).unwrap();
        let mc = sched_domain_files(&root, "MC", "imbalance_pct");
        assert_eq!(mc, vec![root.join("cpu0/domain1/imbalance_pct"), root.join("cpu1/domain1/imbalance_pct")]);
        assert_eq!(sched_domain_files(&root, "PKG", "imbalance_pct"), vec![root.join("cpu0/domain2/imbalance_pct")]);
        assert!(sched_domain_files(&root, "NUMA", "imbalance_pct").is_empty());
        assert!(sched_domain_files(&root, "MC", "busy_factor").is_empty());
        std::fs::remove_dir_all(&root).unwrap();
    }
    #[test]
    fn read_ahead_uses_whole_kernel_pages() {
        let kib = unsafe { libc::sysconf(libc::_SC_PAGESIZE) } / 1024;
        for key in ["blk.read_ahead_kb", "blk.nvme1.read_ahead_kb"] {
            let result = plan_with(find(key).unwrap(), "73", vec![PathBuf::from("/fixture")]).unwrap();
            assert_eq!(result[0].1, (73 / kib * kib).to_string());
        }
    }

    #[test]
    fn nonlinear_floor_tracks_each_policy_ceiling() {
        let root = std::env::temp_dir().join(format!("centurion-min-test-{}", std::process::id()));
        std::fs::create_dir(&root).unwrap();
        let mut files = Vec::new();
        for (id, max, live) in [("policy0", "4000000", "1506850"), ("policy8", "1250000", "1250000")] {
            let p = root.join(id);
            std::fs::create_dir(&p).unwrap();
            for (name, val) in [("scaling_min_freq", live), ("cpuinfo_min_freq", "1232877"),
                ("scaling_max_freq", max), ("amd_pstate_lowest_nonlinear_freq", "1506850")] {
                std::fs::write(p.join(name), val).unwrap();
            }
            files.push(p.join("scaling_min_freq"));
        }
        assert_eq!(min_policy_state(&files), Some(("lowest_nonlinear".into(), 1)));
        assert!(!nonlinear_capped(&files[0], "1506850", "1250000"));
        assert!(!nonlinear_capped(&files[1], "1600000", "1250000"));
        assert!(!nonlinear_capped(&files[1], "1506850", "1232877"));
        std::fs::write(files[1].with_file_name("scaling_max_freq"), "4000000").unwrap();
        assert_eq!(min_policy_state(&files).unwrap().0, "mixed");
        std::fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn a_zram_limit_is_read_from_the_statistics() {
        let root = std::env::temp_dir().join(format!("centurion-zram-test-{}", std::process::id()));
        std::fs::create_dir(&root).unwrap();
        let (t, f) = (find("zram.1_mem_limit_bytes").unwrap(), root.join("mem_limit"));
        let stat = |limit: &str| std::fs::write(root.join("mm_stat"), format!("    4096       74    12288 {limit:>8}    12288        0        0        0        0\n")).unwrap();
        for limit in ["0", "4294967296"] {
            stat(limit);
            assert_eq!(baseline_value(t, &f).as_deref(), Some(limit));
            assert_eq!(current_with(t, std::slice::from_ref(&f)).as_deref(), Some(limit));
        }
        assert!(same_value(t, "8192", "5000") && !same_value(t, "8192", "0") && !same_value(t, "0", "4096"));
        std::fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn a_clock_limit_goes_on_record_as_it_was_asked_for() {
        let root = std::env::temp_dir().join(format!("centurion-max-test-{}", std::process::id()));
        std::fs::create_dir(&root).unwrap();
        let set = |name: &str, v: &str| std::fs::write(root.join(name), v).unwrap();
        let (max, min) = (root.join("scaling_max_freq"), root.join("scaling_min_freq"));
        let (tmax, tmin) = (find("cpu.max_freq_ccd1").unwrap(), find("cpu.min_freq").unwrap());
        for (name, v) in [("amd_pstate_max_freq", "5684932"), ("cpuinfo_max_freq", "2500000"), ("scaling_max_freq", "2500000"),
                          ("cpuinfo_min_freq", "1232877"), ("amd_pstate_lowest_nonlinear_freq", "1506850"), ("scaling_min_freq", "1506850")] { set(name, v); }
        // Boost off: the nominal clock is nobody's limit.
        assert_eq!(original_value(tmax, &max).as_deref(), Some("5684932"));
        assert_eq!(baseline_value(tmax, &max).as_deref(), Some("2500000"));
        assert!(boost_capped(&max, "5684932", "2500000"));
        // More than the CPU can do is its highest clock, also while boost is off.
        let plan = |v: &str| plan_with(tmax, v, vec![max.clone()]).unwrap()[0].1.clone();
        assert_eq!([plan("6000000"), plan("5684932"), plan("4000000")], ["5684932", "5684932", "4000000"]);
        assert!(!boost_capped(&max, "2000000", "2500000"));
        // A limit below it was set by somebody.
        set("scaling_max_freq", "1250000");
        assert_eq!(original_value(tmax, &max).as_deref(), Some("1250000"));
        assert!(!boost_capped(&max, "5684932", "1250000"));
        // ... and holds the minimum down.
        set("scaling_min_freq", "1250000");
        assert_eq!(original_value(tmin, &min).as_deref(), Some("1506850"));
        // Boost on: 2.5 GHz is a real limit, the top clock is the top clock.
        set("cpuinfo_max_freq", "5684932");
        set("scaling_max_freq", "2500000");
        assert_eq!(original_value(tmax, &max).as_deref(), Some("2500000"));
        assert!(!boost_capped(&max, "5684932", "2500000"));
        set("scaling_max_freq", "5684932");
        assert_eq!(original_value(tmax, &max).as_deref(), Some("5684932"));
        std::fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn dynamic_epp_readback_and_policy_choices() {
        let epp = find("cpu.epp_ccd1").unwrap();
        assert!(same_value(epp, "dynamic(profile:performance)", "dynamic"));
        assert!(same_value(epp, "dynamic", "dynamic(profile:balance_power)"));
        assert!(!same_value(epp, "balance_power", "dynamic"));
        let dir = std::env::temp_dir().join(format!("centurion-epp-{}", std::process::id()));
        let paths: Vec<_> = (0..2).map(|i| dir.join(format!("cpufreq/policy{i}/energy_performance_preference"))).collect();
        for path in &paths {
            std::fs::create_dir_all(path.parent().unwrap()).unwrap();
            std::fs::write(path.with_file_name("energy_performance_available_preferences"),
                "default performance balance_power custom dynamic\n").unwrap();
            std::fs::write(path, "dynamic(profile:balance_power)\n").unwrap();
        }
        assert_eq!(baseline_value(epp, &paths[1]).as_deref(), Some("dynamic"));
        assert_eq!(current_with(epp, &paths).as_deref(), Some("dynamic"));
        assert_eq!(epp_options(&paths), ["default", "performance", "balance_power", "dynamic"]);
        std::fs::write(paths[0].with_file_name("energy_performance_available_preferences"), "performance\n").unwrap();
        assert_eq!(epp_options(&paths[1..]), ["default", "performance", "balance_power", "dynamic"]);
        assert_eq!(epp_options(&paths), ["performance"]);
        std::fs::write(&paths[1], "137\n").unwrap();
        assert_eq!(baseline_value(epp, &paths[1]).as_deref(), Some("137"));
        let handler = dir.join("cpu1/platform-profile/platform-profile-7");
        std::fs::create_dir_all(&handler).unwrap();
        std::fs::write(handler.join("name"), "amd-pstate-epp-cpu1\n").unwrap();
        assert_eq!(baseline_value(epp, &paths[1]).as_deref(), Some("dynamic"));
        std::fs::remove_dir_all(dir).unwrap();
    }
    #[test]
    fn patterns_find_every_card_and_skip_hidden_directories() {
        let dir = std::env::temp_dir().join(format!("centurion-glob-{}", std::process::id()));
        let file = |p: &str| { let f = dir.join(p); std::fs::create_dir_all(f.parent().unwrap()).unwrap(); std::fs::write(f, "1").unwrap(); };
        for card in ["card0", "card1"] { for e in ["rcs0", "vcs0", "vcs0/.defaults", ".defaults"] { file(&format!("class/{card}/engine/{e}/ms")); } }
        file("class/card0-eDP-1/other");
        std::os::unix::fs::symlink(dir.join("class/card1"), dir.join("class/card2")).unwrap();
        let found = |p: &[&str]| glob_files(&dir, p).iter().map(|f| f.strip_prefix(&dir).unwrap().display().to_string()).collect::<Vec<_>>();
        assert_eq!(found(&["/class/card*/engine/*/ms"]), ["class/card0/engine/rcs0/ms", "class/card0/engine/vcs0/ms", "class/card1/engine/rcs0/ms",
            "class/card1/engine/vcs0/ms", "class/card2/engine/rcs0/ms", "class/card2/engine/vcs0/ms"]);
        assert_eq!(found(&["/class/card0/engine/rcs*/ms", "/class/card*/engine/rcs0/ms", "/none/*/ms"]).len(), 3);  // merged, no file twice
        assert!(found(&["/class/card*/engine"]).is_empty());  // a directory is no value
        for (p, n, fits) in [("policy*", "policy12", true), ("policy*", "xpolicy1", false), ("*-port*", "usb1-port3", true), ("*-port*", "usb1", false),
                             ("a*a", "a", false), ("*", ".defaults", false), ("md*", "md127", true)] { assert_eq!(component_fits(p, n), fits, "{p} {n}"); }
        // A link that leaves /sys is dropped before anything is read or written.
        assert!(canonical_in_sysfs(&dir.join("class/card2/engine/rcs0/ms")).is_none());
        std::fs::remove_dir_all(dir).unwrap();
        for t in TUNABLES { if let Target::Glob(p) = t.target { assert!(!p.is_empty() && p.iter().all(|p| p.starts_with("/sys/") && !p.contains("..") && p.contains('*') || p.contains("/cpufreq/")), "{}", t.key); } }
    }
    #[test]
    fn values_the_kernel_shows_differently() {
        let policy = find("fs.btrfs_read_policy").unwrap();
        assert!(same_value(policy, "round-robin:262144", "round-robin") && !same_value(policy, "pid", "round-robin"));
        assert!(!same_value(policy, "round-robin:262144", "round-robin:4096"));  // a saved original keeps its parameter
        let ticks = find("disk.bfq_fifo_sync_ms").unwrap();
        assert!(same_value(ticks, "60", "60") && !same_value(ticks, "60", "125") && !same_value(ticks, "0", "1"));
        assert!(!in_ticks("fs.f2fs_discard_min_ms") && !in_ticks("disk.sata_ramp_up_ms"));
    }
    #[test]
    fn the_new_conflicts_and_guards() {
        let of = |v: Value| shadowed(v.as_object().unwrap()).into_iter().map(|x| x.0).collect::<Vec<_>>();
        assert_eq!(of(json!({"mm.damon_reclaim": "1", "mm.damon_lru_sort": "1"})), ["mm.damon_lru_sort"]);
        assert!(of(json!({"mm.damon_reclaim": "0", "mm.damon_lru_sort": "1"})).is_empty());
        assert_eq!(of(json!({"net.ip_early_demux": "0", "net.tcp_early_demux": "1", "net.udp_early_demux": "1"})).len(), 2);
        assert_eq!(of(json!({"fs.btrfs_dynamic_reclaim": "1", "fs.btrfs_reclaim_pct": 30})), ["fs.btrfs_reclaim_pct"]);
        // 1 = no sleep, so the lock refuses 0.
        assert!(wireless_pm_holds("net.rtw89_no_sleep", "0") && !wireless_pm_holds("net.rtw89_no_sleep", "1") && wireless_pm_holds("net.rtw88_no_deep_sleep", "N"));
        assert!(is_pci_link_or_power(Path::new("/sys/devices/pci0000:00/0000:00:01.1/link/clkpm")));
        assert!(!is_pci_link_or_power(Path::new("/sys/devices/pci0000:00/0000:00:01.1/link/other")));
        // DAMON reads its limits when it is switched on, a scheduler brings its own files: the order of the table is the order of the writes.
        let at = |k: &str| TUNABLES.iter().position(|t| t.key == k).unwrap();
        assert!(at("damon.reclaim_quota_ms") < at("mm.damon_reclaim") && at("damon.lru_quota_ms") < at("mm.damon_lru_sort") && at("blk.scheduler") < at("disk.bfq_strict"));
        assert_eq!(TUNABLES[0].key, "cpu.pstate_status");
        assert_eq!(TUNABLES[TUNABLES.len() - 2..].iter().map(|t| t.key).collect::<Vec<_>>(), HOTPLUG_KEYS);
    }
    #[test]
    fn epp_steps_only_where_the_driver_takes_numbers() {
        let dir = std::env::temp_dir().join(format!("centurion-rawepp-{}", std::process::id()));
        let paths: Vec<_> = (0..2).map(|i| dir.join(format!("policy{i}/energy_performance_preference"))).collect();
        let list = |i: usize, names: &str| std::fs::write(paths[i].with_file_name("energy_performance_available_preferences"), names).unwrap();
        for p in &paths { std::fs::create_dir_all(p.parent().unwrap()).unwrap(); }
        let named = "default performance balance_performance balance_power power";
        for i in 0..2 { list(i, &format!("{named} custom dynamic\n")); }
        let values = |fs: &[PathBuf]| epp_choices(fs).into_iter().map(|(v, _)| v).collect::<Vec<_>>();
        assert!(raw_epp(&paths));
        assert_eq!(values(&paths), ["default", "performance", "64", "96", "balance_performance", "160", "balance_power", "power", "dynamic"]);
        assert_eq!(epp_choices(&paths)[2].1, "64 (close to performance)");
        let raw = |s: &str| epp_raw_value(&paths, s, false);
        assert_eq!(raw("77").as_deref(), Some("77"));
        assert_eq!(raw("0").as_deref(), Some("performance"));
        assert_eq!(raw("128").as_deref(), Some("balance_performance"));
        assert_eq!((raw("191").as_deref(), raw("192").as_deref()), (Some("balance_power"), Some("192")));
        assert_eq!((epp_number("191", true).as_deref(), epp_number("192", true).as_deref()), (Some("191"), Some("balance_power")));
        assert_eq!(raw("255").as_deref(), Some("power"));
        for bad in ["256", "-1", "custom", "performance"] { assert_eq!(raw(bad), None, "{bad}"); }
        // One policy that takes names only, or whose governor pins EPP: names only for the row.
        for other in [named, "performance custom"] {
            list(1, other);
            assert!(!raw_epp(&paths), "{other}");
            assert!(values(&paths).iter().all(|v| v.parse::<u8>().is_err()), "{other}");
            assert_eq!(epp_raw_value(&paths, "77", false), None);
        }
        assert!(!raw_epp(&[]));
        std::fs::remove_dir_all(dir).unwrap();
    }
    #[test]
    fn affinity_scope_offers_shards_only_where_the_kernel_has_them() {
        assert_eq!(affinity_scopes(true), ["cpu", "smt", "cache", "cache_shard", "numa", "system"]);
        assert_eq!(affinity_scopes(false), ["cpu", "smt", "cache", "numa", "system"]);
    }
    #[test]
    fn wireless_switch_holds_adapter_sleep_only_when_turned_on() {
        for v in ["0", "1", "off"] { assert!(wireless_pm_holds("net.wifi_power_save", v)); }
        for k in ["net.mt76_runtime_pm", "net.mt76_deep_sleep"] {
            assert!(wireless_pm_holds(k, "1") && wireless_pm_holds(k, "true") && !wireless_pm_holds(k, "0"), "{k}");
        }
        assert!(!wireless_pm_holds("net.mt76_idle_timeout", "1") && !wireless_pm_holds("vm.swappiness", "1"));
    }
    #[test]
    fn f2fs_rows_cover_every_volume_that_has_the_attribute() {
        let root = std::env::temp_dir().join(format!("centurion-f2fsall-{}", std::process::id()));
        for (vol, files) in [("dm-0", &["free_segments", "cp_interval", "cache_wb_interval"][..]), ("nvme0n1p3", &["free_segments", "cp_interval"]),
                             ("features", &["cp_interval"])] {
            std::fs::create_dir_all(root.join(vol)).unwrap();
            for f in files { std::fs::write(root.join(vol).join(f), "60\n").unwrap(); }
        }
        assert_eq!(f2fs_all_files(&root, "cp_interval"), [root.join("dm-0/cp_interval"), root.join("nvme0n1p3/cp_interval")]);
        assert_eq!(f2fs_all_files(&root, "cache_wb_interval"), [root.join("dm-0/cache_wb_interval")]);
        assert!(f2fs_all_files(&root, "nothing").is_empty());
        std::fs::remove_dir_all(&root).unwrap();
        let t = find("fs.f2fs_cp_interval_s").unwrap();
        assert!(!scoped_storage(t) && !bound_storage(t));
    }
    #[test]
    fn a_busy_volume_is_tried_three_times() {
        let tries = |key: &str, errno: i32, ok_at: usize| {
            let mut n = 0;
            let r = retry_busy(busy_errno(find(key).unwrap()), || {
                n += 1;
                if n == ok_at { Ok(()) } else { Err(WriteError::io("/sys/x", &std::io::Error::from_raw_os_error(errno))) }
            });
            (n, r.is_ok())
        };
        for key in ["fs.f2fs_cp_interval_s", "f2fs.fs1.live.gc_idle"] {
            assert_eq!(tries(key, libc::EAGAIN, 3), (3, true), "{key}");
            assert_eq!(tries(key, libc::EAGAIN, 9), (3, false), "{key}");
            assert_eq!(tries(key, libc::EINVAL, 2), (1, false), "{key}");
        }
        for key in ["blk.scheduler", "blk.nr_requests", "blk.nvme1.scheduler", "blk.nvme2.nr_requests"] {
            assert_eq!(tries(key, libc::EBUSY, 3), (3, true), "{key}");
            assert_eq!(tries(key, libc::EINVAL, 2), (1, false), "{key}");
        }
        // Elsewhere "busy" is an answer (another owner), not a moment to wait for.
        assert_eq!(tries("cpu.dynamic_epp", libc::EBUSY, 2), (1, false));
        assert_eq!(String::from(WriteError::io("/sys/x", &std::io::Error::from_raw_os_error(libc::EBUSY))), "/sys/x: Device or resource busy (os error 16)");
    }

    /// A directory of its own for one test; removed when the test is over.
    struct Fixture(PathBuf);
    impl Fixture {
        fn new(name: &str) -> Self {
            let dir = std::env::temp_dir().join(format!("centurion-{name}-{}", std::process::id()));
            let _ = std::fs::remove_dir_all(&dir);
            std::fs::create_dir_all(&dir).unwrap();
            Fixture(dir)
        }
        fn put(&self, name: &str, text: &str) -> PathBuf {
            let file = self.0.join(name);
            std::fs::create_dir_all(file.parent().unwrap()).unwrap();
            std::fs::write(&file, text).unwrap();
            file
        }
    }
    impl Drop for Fixture { fn drop(&mut self) { let _ = std::fs::remove_dir_all(&self.0); } }

    #[test]
    fn a_refused_value_says_why_in_a_code() {
        let code = |key: &str, v: Value| accept(find(key).unwrap(), &v).unwrap_err();
        let far = code("vm.swappiness", json!(999));
        assert_eq!((far.code, far.tried.as_deref(), far.limit), (Code::OutOfRange, Some("999"), Some((Some(0), Some(200)))));
        assert_eq!(code("vm.swappiness", json!("many")).code, Code::Malformed);
        assert_eq!(code("vm.swappiness", json!([1])).code, Code::Malformed);
        assert_eq!(code("kernel.watchdog", json!("2")).code, Code::Malformed);
        assert_eq!(code("vm.percpu_pagelist_high_fraction", json!(3)).near, ["0", "8"]);
        let word = code("pm.usb_runtime", json!("never"));
        assert_eq!((word.code, word.options.clone()), (Code::NotOffered, vec!["auto".to_owned(), "on".to_owned()]));
        // The text for the log and for older readers is the one `validate` gives.
        assert_eq!(validate(find("vm.swappiness").unwrap(), &json!(999)).unwrap_err(), "999 outside [0, 200]");
    }
    #[test]
    fn a_typed_value_is_put_right_only_where_it_can_do_no_harm() {
        let of = |key: &str, v: &str| check(find(key).unwrap(), &json!(v), &[]);
        assert_eq!(of("fs.pipe_max_size", "100000").unwrap(), tunerisk::Normal { value: "131072".into(), asked: Some("100000".into()) });
        assert_eq!(of("vm.dirty_bytes", "256 MiB").unwrap().value, "268435456");
        assert_eq!(of("pm.usb_runtime", "AUTO").unwrap().value, "auto");
        let far = of("fs.pipe_max_size", "1 GiB").unwrap_err();
        assert_eq!((far.code, far.tried.as_deref()), (Code::OutOfRange, Some("1 GiB")), "never cut to the limit");
        let risky = of("vm.min_free_kbytes", "128 MiB").unwrap_err();
        assert_eq!((risky.code, risky.near.clone()), (Code::Malformed, vec!["131072".to_owned()]));
        assert_eq!(of("vm.min_free_kbytes", "131072").unwrap().asked, None);
    }
    #[test]
    fn the_firmware_names_the_ceiling_of_a_power_limit() {
        let dir = Fixture::new("rapl-ceiling");
        assert_eq!(rapl_ceiling(&dir.0, "long_term"), None);
        dir.put("lenovo-wmi-other-0/attributes/ppt_pl1_spl/max_value", "130");
        dir.put("lenovo-wmi-other-0/attributes/ppt_pl2_sppt/max_value", "0");
        assert_eq!(rapl_ceiling(&dir.0, "long_term"), Some(130));
        assert_eq!(rapl_ceiling(&dir.0, "short_term"), None, "0 is no range");
        assert_eq!(rapl_ceiling(&dir.0, "peak_power"), None);
    }
    #[test]
    fn without_a_firmware_range_a_power_limit_stays_at_the_rated_or_the_startup_power() {
        let dir = Fixture::new("rapl-top");
        let none = dir.0.join("no-firmware");
        let pl1 = dir.put("intel-rapl:0/constraint_0_power_limit_uw", "45000000");
        dir.put("intel-rapl:0/constraint_0_max_power_uw", "55000000");
        let fs = std::slice::from_ref(&pl1);
        assert_eq!(rapl_top(&none, "long_term", fs, None), Some((55, "centurion")));
        assert_eq!(rapl_top(&none, "long_term", fs, Some(80)), Some((80, "centurion")), "a laptop that starts above its TDP can go back there");
        assert_eq!(rapl_top(&none, "long_term", fs, Some(45)), Some((55, "centurion")));
        // Many CPUs report no rated power for the short-term limit.
        let pl2 = dir.put("intel-rapl:0/constraint_1_power_limit_uw", "157000000");
        dir.put("intel-rapl:0/constraint_1_max_power_uw", "0");
        assert_eq!(rapl_top(&none, "short_term", std::slice::from_ref(&pl2), Some(157)), Some((157, "centurion")));
        assert_eq!(rapl_top(&none, "short_term", &[pl2], None), None);
        // A range of the firmware decides alone.
        dir.put("fw/lenovo-wmi-other-0/attributes/ppt_pl1_spl/max_value", "130");
        assert_eq!(rapl_top(&dir.0.join("fw"), "long_term", fs, Some(200)), Some((130, "firmware")));
    }
    #[test]
    fn a_wattage_no_one_vouches_for_is_not_written() {
        // Only a computer without a range of its firmware and without a snapshot shows the fallback here.
        if rapl_ceiling(Path::new(FIRMWARE_ATTRIBUTES), "long_term").is_some() || rapl_boot_watts("cpu.rapl_pl1").is_some() { return; }
        let dir = Fixture::new("rapl-plan");
        let t = find("cpu.rapl_pl1").unwrap();
        let file = dir.put("intel-rapl:0/constraint_0_power_limit_uw", "45000000");
        assert!(plan_with(t, "45", vec![file.clone()]).is_err(), "nothing to judge by");
        dir.put("intel-rapl:0/constraint_0_max_power_uw", "55000000");
        assert!(plan_with(t, "250", vec![file.clone()]).unwrap_err().contains("above 55 W"));
        assert_eq!(plan_with(t, "55", vec![file.clone()]).unwrap(), [(file.clone(), "55000000".to_owned())]);
        assert_eq!(limits(t, &[file]).map(|l| (l.max, l.by)), Some((55, "centurion")));
    }
    #[test]
    fn a_power_limit_reads_as_the_lower_of_its_two_interfaces() {
        let dir = Fixture::new("rapl-sources");
        let zone = |kind: &str, n: u8, uw: &str, enabled: &str| {
            let at = format!("{kind}:{n}");
            dir.put(&format!("{at}/constraint_0_max_power_uw"), "55000000");
            dir.put(&format!("{at}/enabled"), enabled);
            dir.put(&format!("{at}/constraint_0_power_limit_uw"), uw)
        };
        let (msr, mmio) = (zone("intel-rapl", 0, "200000000", "1"), zone("intel-rapl-mmio", 0, "55000000", "1"));
        let both = [msr.clone(), mmio];
        let s = rapl_sources(&both);
        assert_eq!(s.iter().map(|s| (s.name, s.watts, s.enabled, s.tdp)).collect::<Vec<_>>(), [("MSR", 200, true, Some(55)), ("MMIO", 55, true, Some(55))]);
        assert_eq!(rapl_effective(&s).as_deref(), Some("55"));
        // A limit that is switched off holds nothing back.
        let both = [msr.clone(), zone("intel-rapl-mmio", 0, "55000000", "0")];
        assert_eq!(rapl_effective(&rapl_sources(&both)).as_deref(), Some("200"));
        // Two packages of their own do disagree.
        assert_eq!(rapl_effective(&rapl_sources(&[msr, zone("intel-rapl", 1, "90000000", "1")])).as_deref(), Some("mixed"));
        assert_eq!(rapl_effective(&[]), None);
    }
    #[test]
    fn a_slow_device_in_a_fast_port_is_no_cap() {
        let dir = Fixture::new("link-cap");
        let state = dir.put("cool/cur_state", "1");
        dir.put("cool/max_state", "4");
        dir.put("cool/type", "PCIe_Port_Link_Speed_0000:00:06.0");
        let pci = dir.0.join("pci");
        assert_eq!(link_cap(&state, &pci), None, "no device to compare with");
        dir.put("pci/0000:00:06.0/0000:02:00.0/class", "0x010802");
        dir.put("pci/0000:00:06.0/0000:02:00.0/max_link_speed", "16.0 GT/s PCIe");
        // A Gen5 port with a Gen4 drive at full speed.
        assert_eq!((link_cap_offset(&state, &pci), link_cap(&state, &pci)), (Some(1), Some(0)));
        dir.put("cool/cur_state", "2");
        assert_eq!(link_cap(&state, &pci), Some(2));
        dir.put("pci/0000:00:06.0/0000:02:00.0/max_link_speed", "Unknown");
        assert_eq!(link_cap_offset(&state, &pci), None);
    }
    #[test]
    fn accurate_ecn_values_need_a_kernel_that_knows_them() {
        let t = find("net.tcp_ecn").unwrap();
        assert_eq!(limits(t, &[]).map(|l| (l.max, l.by)), Some(if accecn() { (5, "centurion") } else { (2, "kernel") }));
        assert!(validate(t, &json!("5")).is_ok() && validate(t, &json!("6")).is_err());
        assert_eq!((home("net.tcp_ecn_option"), home("kernel.watchdog_cpumask")), ("network", "kernel"));
    }
    #[test]
    fn a_device_narrows_the_range_and_is_named() {
        let dir = Fixture::new("limits");
        let cap = dir.put("cooling/cur_state", "0");
        dir.put("cooling/max_state", "4");
        assert_eq!(limits(find("pci.link_cap1").unwrap(), std::slice::from_ref(&cap)).map(|l| (l.max, l.by)), Some((4, "driver")));
        assert_eq!(check(find("pci.link_cap1").unwrap(), &json!("5"), &[cap]).unwrap_err().limit, Some((Some(0), Some(4))));
        // Without a scheduler the drive's queue is the limit; the same request may set one, so it is not held against the value.
        let queue = dir.put("nvme0n1/queue/nr_requests", "1023");
        dir.put("nvme0n1/mq/0/nr_tags", "1023");
        dir.put("nvme0n1/queue/scheduler", "[none] mq-deadline");
        let t = find("blk.nr_requests").unwrap();
        assert_eq!(limits(t, std::slice::from_ref(&queue)).map(|l| (l.max, l.by)), Some((1023, "blk.scheduler")));
        assert!(check(t, &json!("2048"), std::slice::from_ref(&queue)).is_ok());
        let late = check_device_limit(t, &queue, "2048").unwrap_err();
        assert_eq!((late.code, late.by.as_deref()), (Code::OutOfRange, Some("blk.scheduler")));
        dir.put("nvme0n1/queue/scheduler", "none [mq-deadline]");
        assert_eq!(limits(t, &[queue]).map(|l| l.by), Some("centurion"));
        assert_eq!(limits(find("cpu.smt").unwrap(), &[]), None);
        assert_eq!(limits(find("vm.swappiness").unwrap(), &[]), Some(Limits { min: 0, max: 200, by: "centurion" }));
    }
    #[test]
    fn reading_back_tells_rounding_from_a_lost_value() {
        let of = |key: &str, asked: &str, live: &str| outcome(find(key).unwrap(), asked, live).map(|r| r.code);
        assert_eq!(of("vm.swappiness", "33", "33"), None);
        assert_eq!(of("vm.swappiness", "33", "60"), Some(Code::NotKept));
        assert_eq!(of("fs.pipe_max_size", "100000", "131072"), Some(Code::Rounded));
        assert_eq!(of("fs.pipe_max_size", "100000", "262144"), Some(Code::NotKept));
        assert_eq!(of("vm.nr_hugepages", "512", "300"), Some(Code::AllocatedLess));
        assert_eq!(of("vm.nr_hugepages", "512", "600"), Some(Code::NotKept));
        assert_eq!(of("nvme.temp_warn_c", "80000", "79850"), None);
    }
    #[test]
    fn a_full_describe_carries_the_rules_and_the_light_one_does_not() {
        let rows = |light: bool| describe_with(light)["tunables"].as_array().unwrap().clone();
        let full = rows(false);
        for row in &full {
            let key = row["key"].as_str().unwrap();
            let t = find(key).unwrap();
            assert_eq!(row["risk"], tunerisk::risk(key) as u8, "{key}");
            assert_eq!(row["caution"], row["risk"].as_u64().unwrap() >= 2, "{key}");
            assert_eq!(row.get("risk_why").is_some(), row["caution"] == true, "{key}");
            assert_eq!(row.get("limits").is_some(), matches!(t.kind, Kind::Int { .. }), "{key}");
            assert!(row["available"] == true || row["unavailable"]["code"].is_string(), "{key}");
        }
        let of = |key: &str| full.iter().find(|r| r["key"] == key).unwrap();
        assert_eq!(of("fs.pipe_max_size")["step"], "pow2");
        assert_eq!(of("kernel.sched_rt_runtime_us")["pairs"], json!([{"key": "kernel.sched_rt_period_us", "rel": "<="}]));
        assert_eq!((&of("vm.dirty_bytes")["unit"], &of("vm.dirty_bytes")["pairs"][0]["rel"]), (&json!("B"), &json!(">")));
        for row in rows(true) {
            for name in ["risk", "risk_why", "risk_when", "unit", "step", "limits", "pairs", "options_off", "unavailable", "confirmed", "suspect"] {
                assert!(row.get(name).is_none(), "{} {name}", row["key"]);
            }
        }
    }
    #[test]
    fn a_stretch_of_reads_finds_the_same_files() {
        // The interrupts and what sleeps or wakes come and go on a running machine.
        for t in TUNABLES.iter().filter(|t| !is_irq(t) && !slow_to_read(t)) {
            let alone = files(t);
            let _pass = read_pass();
            assert_eq!((files(t), files(t)), (alone.clone(), alone), "{}", t.key);
        }
        for link in ["/sys/class/net/lo", "/sys/class/net/lo/mtu", "/sys/class/net/lo/no-such-file", "/sys/class/../../etc/hostname", "/etc/hostname", "/sys", "/"] {
            let alone = canonical_in_sysfs(Path::new(link));
            let _pass = read_pass();
            assert_eq!(canonical_in_sysfs(Path::new(link)), alone, "{link}");
        }
    }

    #[test]
    fn a_write_ends_the_stretch_of_reads() {
        let known = || RESOLVED.with(|r| r.borrow().as_ref().map(|r| r.files.len()));
        let swappiness = find("vm.swappiness").unwrap();
        let outer = read_pass();
        files(swappiness);
        { let _inner = read_pass(); assert_eq!(known(), Some(1), "an inner one shares what is known"); }
        assert_eq!(known(), Some(1), "and leaves it");
        assert!(write_checked(Path::new("/etc/hostname"), "x").is_err());
        assert_eq!(known(), None);
        files(swappiness);
        assert_eq!(known(), None, "nothing is kept after it");
        { let _next = read_pass(); assert_eq!(known(), Some(0)); }
        drop(outer);
        let _pass = read_pass();
        files(swappiness);
        assert!(try_write_scoped_storage(find("blk.scheduler").unwrap(), Path::new("/etc/hostname"), "none", &json!({})).is_err());
        assert_eq!(known(), None, "the identity of a drive is never taken from it");
    }

    #[test]
    fn choices_the_kernel_does_not_take_are_named() {
        let offered = |v: &[&str]| v.iter().map(|s| ((*s).to_owned(), (*s).to_owned())).collect::<Vec<_>>();
        assert_eq!(options_off(find("sched.preempt").unwrap(), &offered(&["full", "lazy"])), ["none", "voluntary"]);
        assert!(options_off(find("cpu.governor").unwrap(), &offered(&["performance"])).is_empty());
    }

    #[test]
    fn the_tick_rate_comes_from_the_coarse_clock() {
        for (ns, hz) in [(10_000_000, Some(100)), (4_000_000, Some(250)), (3_333_333, Some(300)), (1_000_000, Some(1000)), (1, None), (0, None)] {
            assert_eq!(hz_from_tick_ns(ns), hz);
        }
    }
    #[test]
    fn values_below_the_kernels_own_limits_are_refused_before_writing() {
        for (key, low, first) in [("net.mem_pcpu_rsv", 255, 256), ("net.wmem_max", 4607, 4608)] {
            let t = find(key).unwrap();
            assert!(validate(t, &json!(low)).is_err() && validate(t, &json!(first)).is_ok(), "{key}");
        }
        let lists = find("vm.percpu_pagelist_high_fraction").unwrap();
        for n in 1..8 { assert!(validate(lists, &json!(n)).is_err(), "{n}"); }
        for n in [0, 8, 1000] { assert!(validate(lists, &json!(n)).is_ok(), "{n}"); }
        let budget = |n: i64, hz: Option<u32>| check_kernel_range("net.netdev_budget_usecs", n, 100_000, hz).is_ok();
        for (hz, min) in [(250, 8000), (300, 6666), (1000, 2000)] {
            assert!(budget(min, Some(hz)) && !budget(min - 1, Some(hz)), "{hz}");
        }
        assert!(budget(100, None));  // unknown tick rate: the kernel decides
    }
    #[test]
    fn the_kernels_own_rounding_is_no_failure_and_a_step_further_is() {
        let kept = |key: &str, want: i64, hz: u32| kernel_rounds_to(key, want, Some(hz)).unwrap_or(want);
        assert_eq!((kept("fs.pipe_max_size", 100_000, 250), kept("fs.pipe_max_size", 131_072, 250), kept("fs.pipe_max_size", 131_073, 250)), (131_072, 131_072, 262_144));
        assert_eq!((kept("mm.fault_around_bytes", 100_000, 250), kept("mm.fault_around_bytes", 65_536, 250)), (65_536, 65_536));
        for key in ["blk.io_timeout_ms", "blk.dl_read_expire_ms", "blk.dl_write_expire_ms", "disk.sata_ramp_up_ms"] {
            assert_eq!([(501, 100), (501, 250), (500, 300), (501, 300), (501, 1000)].map(|(ms, hz)| kept(key, ms, hz)), [510, 504, 500, 504, 501], "{key}");
        }
        for key in ["kernel.rcu_first_fqs", "kernel.rcu_next_fqs"] { assert_eq!((kept(key, 900, 300), kept(key, 299, 300)), (300, 299)); }
        assert_eq!((kept("cpu.uncore_max_khz", 4_250_000, 250), kept("cpu.uncore_min_khz", 800_000, 250)), (4_200_000, 800_000));
        // No rule for a row, no difference allowed; a shortage of memory is no rounding.
        for key in ["vm.swappiness", "vm.nr_hugepages", "vm.nr_hugepages_1g"] { assert_eq!(kernel_rounds_to(key, 101, Some(250)), None); }
        let same = |key: &str, live: i64, want: i64| same_value(find(key).unwrap(), &live.to_string(), &want.to_string());
        assert!(same("fs.pipe_max_size", 131_072, 100_000));
        assert!(!same("fs.pipe_max_size", 262_144, 100_000) && !same("fs.pipe_max_size", 65_536, 100_000));
        assert!(same("mm.fault_around_bytes", 65_536, 100_000));
        assert!(!same("mm.fault_around_bytes", 131_072, 100_000) && !same("mm.fault_around_bytes", 32_768, 100_000));
        assert!(same("cpu.uncore_max_khz", 4_200_000, 4_250_000));
        assert!(!same("cpu.uncore_max_khz", 4_300_000, 4_250_000) && !same("cpu.uncore_max_khz", 4_100_000, 4_250_000));
        assert!(!same("vm.nr_hugepages", 100, 101));
        if let Some(hz) = kernel_hz() {
            let shown = ms_in_ticks(501, i64::from(hz));
            let step = 1000 / i64::from(hz) + 1;
            assert!(same("blk.io_timeout_ms", shown, 501) && !same("blk.io_timeout_ms", shown + step, 501) && !same("blk.io_timeout_ms", shown - step, 501));
            assert!(same("kernel.rcu_first_fqs", i64::from(hz), i64::from(hz) + 1) && !same("kernel.rcu_first_fqs", i64::from(hz) - 1, i64::from(hz) + 1));
        }
    }
    #[test]
    fn a_disk_says_what_it_can_take_before_it_is_written() {
        let dir = Fixture::new("limits");
        let queue = |disk: &str, hw: &str| {
            dir.put(&format!("{disk}/queue/max_hw_sectors_kb"), hw);
            dir.put(&format!("{disk}/queue/logical_block_size"), "512");
            dir.put(&format!("{disk}/queue/max_sectors_kb"), "128")
        };
        let (stick, drive) = (queue("sda", "120"), queue("sdb", "4096"));
        let size = find("blk.max_sectors_kb").unwrap();
        let both = vec![stick.clone(), drive.clone()];
        assert_eq!(row_ceiling(size, &both), Some(4096));
        // Too much for every disk: nothing is planned. For one disk: only that one refuses.
        assert!(plan_with(size, "4097", both.clone()).is_err());
        assert_eq!(plan_with(size, "512", both).unwrap().len(), 2);
        assert!(check_device_limit(size, &stick, "512").is_err() && check_device_limit(size, &drive, "512").is_ok());

        dir.put("sda/mq/0/nr_tags", "32");
        dir.put("sda/queue/scheduler", "[none] mq-deadline bfq");
        let depth_file = dir.put("sda/queue/nr_requests", "32");
        for key in ["blk.nr_requests", "blk.nvme1.nr_requests"] {
            let depth = find(key).unwrap();
            dir.put("sda/queue/scheduler", "[none] mq-deadline bfq");
            assert!(check_device_limit(depth, &depth_file, "32").is_ok() && check_device_limit(depth, &depth_file, "33").is_err());
            // A scheduler has a queue of its own; another row can set it in the same preset, so the plan never refuses.
            dir.put("sda/queue/scheduler", "none [mq-deadline] bfq");
            assert!(check_device_limit(depth, &depth_file, "256").is_ok());
        }
        assert!(plan_with(find("blk.nr_requests").unwrap(), "256", vec![depth_file]).is_ok());

        dir.put("host3/scsi_host/host3/can_queue", "31");
        let sata = dir.put("host3/target3:0:0/3:0:0:0/queue_depth", "31");
        let depth = find("disk.sata_queue_depth").unwrap();
        assert_eq!(row_ceiling(depth, std::slice::from_ref(&sata)), Some(31));
        assert!(plan_with(depth, "32", vec![sata.clone()]).is_err() && plan_with(depth, "31", vec![sata]).is_ok());

        let cpus = i64::try_from(possible_cpus().len()).unwrap();
        for key in ["nvme.poll_queues", "nvme.write_queues"] {
            let t = find(key).unwrap();
            let file = vec![PathBuf::from("/fixture")];
            assert!(plan_with(t, &cpus.to_string(), file.clone()).is_ok());
            if cpus > 0 { assert!(plan_with(t, &(cpus + 1).to_string(), file).is_err(), "{key}"); }
        }
    }
    #[test]
    fn a_choice_is_offered_only_where_every_policy_takes_it() {
        let dir = Fixture::new("governors");
        let policy = |n: usize, list: &str| {
            dir.put(&format!("policy{n}/scaling_available_governors"), list);
            dir.put(&format!("policy{n}/scaling_governor"), "powersave")
        };
        let (a, b) = (policy(0, "performance powersave"), policy(1, "ondemand powersave"));
        assert_eq!(common_list(&[a.clone(), b.clone()], "scaling_available_governors"), ["powersave"]);
        assert_eq!(common_list(std::slice::from_ref(&a), "scaling_available_governors"), ["performance", "powersave"]);
        std::fs::remove_file(b.with_file_name("scaling_available_governors")).unwrap();
        assert!(common_list(&[a, b], "scaling_available_governors").is_empty());
    }
    #[test]
    fn preemption_offers_what_the_kernel_lists() {
        let Options::BracketedOr(known) = find("sched.preempt").unwrap().options else { panic!() };
        assert_eq!(listed_or(Some("(full) lazy"), known), ["full", "lazy"]);
        assert_eq!(listed_or(Some("none voluntary (full)"), known), ["none", "voluntary", "full"]);
        assert_eq!(listed_or(None, known), known);
        assert_eq!(listed_or(Some(""), known), known);
        let mut row = json!({"options": [{"value": "full"}, {"value": "lazy"}], "effects": crate::effects::of("sched.preempt").unwrap().to_json()});
        assert!(row["effects"]["moves"].as_array().unwrap().iter().any(|m| m["to"] == "voluntary"));
        keep_offered_moves(&mut row);
        assert_eq!(row["effects"]["moves"].as_array().unwrap().iter().map(|m| m["to"].as_str().unwrap()).collect::<Vec<_>>(), ["full"]);
    }
    #[test]
    fn switches_keep_their_saved_zero_and_one() {
        for key in ["thp.khugepaged_defrag", "kernel.split_lock_mitigate", "kernel.watchdog", "kernel.nmi_watchdog", "kernel.timer_migration",
                    "kernel.sched_autogroup", "kernel.sched_bore", "net.tcp_slow_start_after_idle", "net.napi_threaded"] {
            let t = find(key).unwrap();
            assert_eq!(t.kind, Kind::Bool, "{key}");
            for v in ["0", "1"] {
                assert_eq!(validate(t, &json!(v)).as_deref(), Ok(v));
                assert_eq!(validate(t, &json!(v.parse::<i64>().unwrap())).as_deref(), Ok(v));
            }
            assert!(validate(t, &json!(2)).is_err());
        }
    }
    include!("../tests/common/optimizetab.rs");

    /// The built-in presets are written by hand in the GUI: every value has to be one the row takes.
    #[test]
    fn built_in_presets_hold_only_values_their_rows_take() {
        let gui = optimizetab_source();
        let table = gui.split_once("static const Builtin BUILTINS[] = {").unwrap().1.split_once("\n};").unwrap().0;
        let presets: Vec<Value> = table.split("R\"(").skip(1).map(|p| serde_json::from_str(p.split_once(")\"").unwrap().0).unwrap()).collect();
        assert!(presets.len() >= 11, "{}", presets.len());
        for (key, v) in presets.iter().flat_map(|p| p["values"].as_object().unwrap()) {
            let t = find(key).unwrap_or_else(|| panic!("{key}: no such row"));
            match (t.kind, t.options) {
                // Linux 7 on x86.
                (_, Options::BracketedOr(known)) => assert!(listed_or(Some("(full) lazy"), known).iter().any(|o| v == o), "{key} {v}"),
                // The other lists are read from the running kernel or need the hardware.
                (Kind::Choice, o) if !matches!(o, Options::Fixed(_)) => {}
                _ => assert!(validate(t, v).is_ok(), "{key} {v}: {:?}", validate(t, v)),
            }
        }
    }
    #[test]
    fn normal_rcu_waits_shadow_expedited_ones() {
        let m = |v: Value| v.as_object().unwrap().clone();
        assert_eq!(shadowed(&m(json!({"kernel.rcu_normal": "1", "kernel.rcu_expedited": "1"}))), [("kernel.rcu_expedited", "kernel.rcu_normal")]);
        assert!(shadowed(&m(json!({"kernel.rcu_normal": "0", "kernel.rcu_expedited": "1"}))).is_empty());
        assert_eq!(TUNABLES.len(), 594);
    }
    #[test]
    fn column_and_nvme_rows_change_only_their_number() {
        assert_eq!(with_column("4096\t131072\t6291456", 2, "16777216").unwrap(), "4096 131072 16777216");
        assert_eq!(with_column("256 256 32 0 0", 1, "64").unwrap(), "256 64 32 0 0");
        assert!(with_column("4096", 2, "1").is_none());
        let col = find("net.tcp_rmem_max").unwrap();
        assert!(same_value(col, "4096\t131072\t6291456", "4096 131072 6291456"));
        assert!(!same_value(col, "4096\t131072\t6291456", "4096 131072 6291457"));
        let warn = find("nvme.temp_warn_c").unwrap();
        assert!(same_value(warn, "79850", "80000") && !same_value(warn, "79850", "81000"));

        let root = std::env::temp_dir().join(format!("centurion-newrows-{}", std::process::id()));
        let write = |rel: &str, v: &str| {
            let f = root.join(rel);
            std::fs::create_dir_all(f.parent().unwrap()).unwrap();
            std::fs::write(&f, v).unwrap();
            f
        };
        let rw = write("nvme/nvme0/hwmon3/temp1_max", "79850");
        let ro = write("nvme/nvme1/hwmon4/temp1_max", "79850");
        write("nvme/nvme-subsys0/hwmon5/temp1_max", "79850");
        std::fs::set_permissions(&ro, std::os::unix::fs::PermissionsExt::from_mode(0o444)).unwrap();
        assert_eq!(nvme_temp_warn_files(&root.join("nvme")), [rw]);

        let q = write("queue/discard_max_bytes", "2199023255040");
        assert!(check_discard(&q, 0).is_err(), "no hardware limit to compare with");
        write("queue/discard_max_hw_bytes", "134217728");
        write("queue/discard_granularity", "4096");
        for (bytes, ok) in [(0, true), (67_108_864, true), (134_217_728, true), (134_221_824, false), (67_108_865, false)] {
            assert_eq!(check_discard(&q, bytes).is_ok(), ok, "{bytes}");
        }

        for f in ["net/wlan0/device/x", "net/wlan0/queues/rx-0/rps_flow_cnt", "net/wlan0/queues/tx-0/rps_flow_cnt", "net/lo/queues/rx-0/rps_flow_cnt"] { write(f, "0"); }
        assert_eq!(nic_queue_attrs(&root.join("net"), "rps_flow_cnt"), [root.join("net/wlan0/queues/rx-0/rps_flow_cnt")]);
        std::fs::remove_dir_all(&root).unwrap();
    }
    #[test]
    fn same_values() {
        let wq = find("wq.cpumask").unwrap();
        assert!(same_value(wq, "0000ff00", "ff00"));
        let irq = find("irq.affinity").unwrap();
        assert!(same_value(irq, "0-3", "0,1,2,3"));
        let b = find("kernel.sched_schedstats").unwrap();
        assert!(same_value(b, "Y", "1") && !same_value(b, "Y", "N"));
        assert!(same_value(b, "true", "1") && !same_value(b, "true", "false"));
    }
    #[test]
    fn forked_writer() {
        let dir = std::env::temp_dir().join(format!("centurion-x3d-{}", std::process::id()));
        std::fs::create_dir(&dir).unwrap();
        let path = dir.join("attribute");
        let lock = lock_firmware_writer(&dir.join("lock")).unwrap();
        std::fs::write(&path, b"").unwrap();
        forked_firmware_write(&path, b"cache", None, &lock).unwrap();
        assert_eq!(std::fs::read(&path).unwrap(), b"cache");
        std::fs::remove_file(&path).unwrap();
        assert_eq!(forked_firmware_write(&path, b"x", None, &lock).unwrap_err().kind(),
            std::io::ErrorKind::NotFound);

        let mut expected = [0x34; 32];
        std::fs::write(&path, expected).unwrap();
        forked_firmware_write(&path, &[0x20], Some(PCI_LATENCY_OFFSET as libc::off_t), &lock).unwrap();
        expected[PCI_LATENCY_OFFSET as usize] = 0x20;
        assert_eq!(std::fs::read(&path).unwrap(), expected);
        std::fs::remove_dir_all(dir).unwrap();
    }
    #[test]
    fn write_guard() {
        assert!(write_checked(Path::new("/proc/sys/kernel/core_pattern"), "x").is_err());
        assert!(write_checked(Path::new("/etc/passwd"), "x").is_err());
        assert!(write_checked(Path::new("/proc/irq/../sys/kernel/core_pattern"), "x").is_err());
        assert!(is_irq_file(Path::new("/proc/irq/42/smp_affinity_list")));
        assert!(!is_irq_file(Path::new("/proc/irq/default_smp_affinity")));
        assert!(!is_irq_file(Path::new("/proc/irq/1/../2/smp_affinity_list")));
    }

    #[test]
    fn command_result_does_not_wait_for_a_descendants_pipe() {
        let started = std::time::Instant::now();
        let output = run_tool(Path::new("/bin/sh"), &["-c", "sleep 5 & printf ready"], std::time::Duration::from_secs(2));
        assert_eq!(output, Some((true, "ready".to_owned())));
        assert!(started.elapsed() < std::time::Duration::from_secs(4));
    }

    #[test]
    fn stalled_writer_keeps_no_high_descriptor() {
        // Isolate descriptor allocation and fork inheritance from parallel tests.
        const CHILD: &str = "CENTURION_FD_ISOLATED_TEST";
        if std::env::var_os(CHILD).is_none() {
            let status = std::process::Command::new(std::env::current_exe().unwrap())
                .args(["--exact", "tune::tests::stalled_writer_keeps_no_high_descriptor", "--nocapture"])
                .env(CHILD, "1")
                .status().unwrap();
            assert!(status.success());
            return;
        }
        use std::os::fd::{AsRawFd, FromRawFd, OwnedFd};
        // This process is private: raise the soft descriptor limit as far as the hard limit allows.
        // Below 5001 even the hard limit cannot hold a descriptor above the old 4096 close loop,
        // so the property cannot be exercised here; say so instead of failing on the environment.
        let mut lim = libc::rlimit { rlim_cur: 0, rlim_max: 0 };
        assert_eq!(unsafe { libc::getrlimit(libc::RLIMIT_NOFILE, &mut lim) }, 0);
        if lim.rlim_max < 5001 {
            eprintln!("SKIPPED: RLIMIT_NOFILE hard limit {} < 5001; high-descriptor case not testable", lim.rlim_max);
            return;
        }
        lim.rlim_cur = lim.rlim_cur.max(5100.min(lim.rlim_max));
        assert_eq!(unsafe { libc::setrlimit(libc::RLIMIT_NOFILE, &lim) }, 0);
        let dir = std::env::temp_dir().join(format!("centurion-fd-{}", std::process::id()));
        std::fs::create_dir(&dir).unwrap();
        let fifo = dir.join("config");
        let c = std::ffi::CString::new(fifo.to_str().unwrap()).unwrap();
        assert_eq!(unsafe { libc::mkfifo(c.as_ptr(), 0o600) }, 0);
        let mut p = [0i32; 2];
        assert_eq!(unsafe { libc::pipe2(p.as_mut_ptr(), libc::O_CLOEXEC | libc::O_NONBLOCK) }, 0);
        let reader = unsafe { OwnedFd::from_raw_fd(p[0]) };
        let writer_end = unsafe { OwnedFd::from_raw_fd(p[1]) };
        let high = unsafe { libc::fcntl(writer_end.as_raw_fd(), libc::F_DUPFD_CLOEXEC, 5000) };
        assert!(high >= 5000, "test requires RLIMIT_NOFILE above 5000");
        let high = unsafe { OwnedFd::from_raw_fd(high) };
        drop(writer_end);
        let guard = lock_firmware_writer(&dir.join("lock")).unwrap();
        // A private subprocess has no competing forks. Observe the actual
        // firmware child via procfs before releasing the parent's pipe end.
        let (tx, rx) = std::sync::mpsc::channel();
        let writer = std::thread::spawn(move || {
            tx.send(unsafe { libc::syscall(libc::SYS_gettid) }).unwrap();
            forked_firmware_write(&fifo, b"x", None, &guard).err().map(|e| e.kind())
        });
        let tid = rx.recv().unwrap();
        let task = format!("/proc/self/task/{tid}/children");
        let deadline = std::time::Instant::now() + std::time::Duration::from_secs(2);
        loop {
            // /proc/<pid>/task/<tid>/children needs CONFIG_PROC_CHILDREN; without it, give the fork time instead.
            let Ok(children) = std::fs::read_to_string(&task) else {
                std::thread::sleep(std::time::Duration::from_millis(300));
                break;
            };
            if children.split_whitespace().next().is_some() { break; }
            assert!(std::time::Instant::now() < deadline, "firmware child did not start");
            std::thread::yield_now();
        }
        drop(high);
        let mut b = [0u8; 1];
        loop {
            let n = unsafe { libc::read(reader.as_raw_fd(), b.as_mut_ptr().cast(), 1) };
            if n == 0 { break; }
            assert_eq!(n, -1);
            assert_eq!(std::io::Error::last_os_error().kind(), std::io::ErrorKind::WouldBlock);
            assert!(std::time::Instant::now() < deadline, "stalled child retained the pipe");
            std::thread::sleep(std::time::Duration::from_millis(5));
        }
        assert_eq!(writer.join().unwrap(), Some(std::io::ErrorKind::TimedOut));
        std::fs::remove_dir_all(dir).unwrap();
    }

    #[test]
    fn failed_descriptor_isolation_writes_nothing() {
        let dir = std::env::temp_dir().join(format!("centurion-iso-{}", std::process::id()));
        std::fs::create_dir(&dir).unwrap();
        let target = dir.join("attr");
        std::fs::write(&target, b"old").unwrap();
        let guard = lock_firmware_writer(&dir.join("lock")).unwrap();
        TEST_FAIL_ISOLATION.with(|f| f.set(true));
        let err = forked_firmware_write(&target, b"new", None, &guard).unwrap_err();
        TEST_FAIL_ISOLATION.with(|f| f.set(false));
        assert_eq!(err.raw_os_error(), Some(libc::EIO));
        assert_eq!(std::fs::read(&target).unwrap(), b"old", "write happened despite failed isolation");
        // Control: without the injected failure the same call succeeds (lock fd may be any number, incl. 0).
        forked_firmware_write(&target, b"new", None, &guard).unwrap();
        std::fs::remove_dir_all(dir).unwrap();
    }

    #[test]
    fn the_async_depth_is_moot_only_without_a_disk_scheduler() {
        let dir = std::env::temp_dir().join(format!("centurion-moot-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let (depth, other) = (find("blk.async_depth").unwrap(), find("blk.nr_requests").unwrap());
        for (scheduler, moot) in [("[none] mq-deadline kyber bfq", true), ("none", true), ("none [mq-deadline] kyber", false)] {
            std::fs::write(dir.join("scheduler"), scheduler).unwrap();
            assert_eq!(restore_moot(depth, &dir.join("async_depth")), moot, "{scheduler}");
            assert!(!restore_moot(other, &dir.join("nr_requests")));
        }
        std::fs::remove_dir_all(&dir).unwrap();
        assert!(!restore_moot(depth, &dir.join("async_depth")));  // unknown is not moot
        assert!(["blk.async_depth", "blk.write_cache", "blk.io_timeout_ms"].iter().all(|k| crate::calib::excluded(k)));
    }

    #[test]
    fn a_target_is_gone_only_if_its_value_cannot_come_back() {
        let gone = |p: &str| target_gone(Path::new(p));
        for p in ["/proc/irq/9999999/smp_affinity_list", "/sys/fs/ext4/zz9/mb_stream_req", "/sys/fs/f2fs/zz9/cp_interval",
                  "/sys/fs/btrfs/zz9/allocation/data/bg_reclaim_threshold", "/sys/devices/virtual/bdi/999:9/max_ratio",
                  "/sys/devices/pci9999:00/zz9/host8/block/sdz/queue/nr_requests", "/sys/devices/pci9999:00/zz9/usb9/9-1/power/control",
                  "/sys/devices/pci9999:00/zz9/net/eth9/queues/rx-0/rps_cpus", "/sys/devices/virtual/block/zram99/mem_limit",
                  "/sys/devices/virtual/block/zz9/queue/iosched/read_expire", "/sys/devices/system/cpu/cpufreq/ondemand/zz9",
                  "/sys/devices/system/cpu/cpufreq/policy9999/conservative/zz9"] { assert!(gone(p), "{p}"); }
        for p in ["/sys/devices/system/cpu/cpu9999/cpuidle/state1/disable", "/sys/devices/system/cpu/cpufreq/policy9999/scaling_max_freq",
                  "/sys/devices/system/cpu/cpufreq/schedutil/zz9", "/sys/kernel/debug/zz9/features", "/sys/class/net/zz9/tx_queue_len",
                  "/sys/devices/virtual/thermal/cooling_device9999/cur_state", "/sys/devices/virtual/powercap/zz9/constraint_0_power_limit_uw",
                  "/sys/module/zz9/parameters/x", "/proc/irq/default_smp_affinity", "/proc/irq/zz9"] { assert!(!gone(p), "{p}"); }
        assert!(left_with_choice(Path::new("/sys/devices/system/cpu/cpufreq/schedutil/zz9")));
        assert!(!left_with_choice(Path::new("/sys/devices/virtual/block/zz9/queue/nr_requests")));
    }

    #[test]
    fn timed_out_pci_writer_releases_lock_on_exit() {
        let dir = std::env::temp_dir().join(format!("centurion-pci-lock-{}", std::process::id()));
        std::fs::create_dir(&dir).unwrap();
        let (lock, fifo) = (dir.join("lock"), dir.join("config"));
        let path = std::ffi::CString::new(fifo.to_str().unwrap()).unwrap();
        assert_eq!(unsafe { libc::mkfifo(path.as_ptr(), 0o600) }, 0);

        let guard = lock_firmware_writer(&lock).unwrap();
        // With no reader, open blocks in the child until the deadline.
        let result = forked_firmware_write(&fifo, &[0x20], Some(PCI_LATENCY_OFFSET as libc::off_t), &guard);
        assert_eq!(result.unwrap_err().kind(), std::io::ErrorKind::TimedOut);
        drop(guard);
        assert!(lock_firmware_writer(&lock).is_ok(), "exited child still holds the lock");
        std::fs::remove_dir_all(dir).unwrap();
    }

    #[test]
    fn root_only_rows_are_read_from_roots_copy() {
        for k in ["mm.damon_reclaim", "mm.damon_lru_sort", "gpu.vblank_off_ms"] {
            let t = find(k).unwrap();
            assert!(t.root_only && !t.debugfs && needs_root(t), "{k}");
        }
        assert_eq!(TUNABLES.iter().filter(|t| t.root_only).count(), 13);
        let copy = json!({"sched.llc_epoch_period": "3", "sched.feat_ni_random": "1", "sched.preempt": null});
        let copy = copy.as_object().unwrap();
        assert_eq!(copied(copy, "sched.llc_epoch_period").as_deref(), Some("3"));
        assert_eq!(copied(copy, "sched.feat_ni_random").as_deref(), Some("1"));
        assert_eq!(copied(copy, "sched.preempt"), None);        // there, but root could not read it
        assert_eq!(copied(copy, "sched.base_slice_ns"), None);  // not on that kernel
    }

}
