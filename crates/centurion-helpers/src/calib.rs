//! Machine signature: measured effects of every CPU, scheduler and memory
//! knob on THIS machine, accumulated across calibration runs.
//!
//! centurion-calibrate tests one knob at a time, every candidate interleaved with
//! the knob's reference (its live = boot value), and stores per run
//!   effect = median(cand) / median(ref) - 1   (+ = better, per metric)
//! zeroed within 2x the run-to-run noise (MAD, >= 2 %), folded into four
//! objectives (latency, throughput, power, memory). Records accumulate in
//! /var/lib/centurion/signature.json, tied to a hardware
//! fingerprint; an estimate is the recency- and kernel-weighted mean of the
//! last records (half-life 180 days; other kernel versions count 0.9) and
//! carries its evidence weight `n`, so autotune can trust it more the more
//! often it was seen. Numeric knobs get a dose-response curve (see `curve`).
//!
//! Since format 4 the signature also holds the *experiment log* of centurion-calibrate's
//! multi-knob designs (`rows`), which the joint model (model.rs) turns into
//! stand-alone effects, pair and triple interactions and posteriors; the
//! one-at-a-time records stay valid and are folded in as (down-weighted)
//! single-knob rows. Rows carry the benchmark version that measured them: rows of
//! an older bench set (other metrics per objective) count 60 %. The fitted prior
//! scales per phase and objective are kept (`hyp`), so autotune reuses them
//! instead of searching again.
//!
//! Three phases: IDLE (quiet machine), LOAD (ballast holding memory near a
//! safe headroom, churning allocations, half the CPUs busy) and IO (the storage
//! suite on a local disk, for the Storage rows and the dirty window). Each knob
//! belongs to the phases whose benchmarks can see it, and the I/O knobs only to IO:
//! storage metrics no longer dilute the CPU/memory objectives (nor their noise the
//! CPU/memory knobs), and the I/O objectives are weighed per goal by its storage
//! weight. Stability risk is never taken from a benchmark; a candidate that caused
//! an OOM kill is unsafe.

use crate::model::{self, Cfg, Factor, Fit, Hyper, Joint, Model, PhaseSet};
use serde_json::{json, Map, Value};
use std::cell::RefCell;
use std::collections::{BTreeMap, BTreeSet};
use std::sync::Arc;

pub const FILE: &str = "/var/lib/centurion/signature.json";
/// The signature as it was before this process first wrote it (one step of undo; read back
/// automatically when the main file is damaged).
pub const BACKUP: &str = "/var/lib/centurion/signature.json.bak";
/// Earlier single-run format (still read once, then superseded).
pub const OLD_FILE: &str = "/var/lib/centurion/calibration.json";
/// Largest signature file that is read back; `save` keeps the file well under it.
pub const MAX_FILE: u64 = 8 << 20;
/// Brake events kept (`Calibration::note_brake`).
const KEEP_BRAKES: usize = 40;
/// Unsafe combinations kept (see `Calibration::cap_unsafe_sets`).
const MAX_UNSAFE: usize = 50;
/// Sessions' quality records kept (newest last).
const KEEP_QUALITY: usize = 64;
/// Days of storage-suite write totals kept.
const KEEP_IO_DAYS: u64 = 14;
/// Baseline records kept: one per session and phase, about the last 64 sessions.
const KEEP_BASELINES: usize = 256;
/// How many MADs a session's reference level may stray from its history before it is flagged.
pub const BASELINE_Z: f64 = 4.0;
const KEEP: usize = 10;
pub const HALF_LIFE_DAYS: f64 = 180.0;
/// What a measurement from another kernel series (major.minor) counts. Flat: two series back count as much
/// as one. A series lasts about ten weeks, so this and the half-life meet in every signature: with 0.5 and
/// 90 days, hours of calibration were down to 29 % one series later; now they keep about 60 %.
pub const OTHER_KERNEL: f64 = 0.9;
/// What a measurement from another BIOS or microcode counts (microcode comes with ordinary system updates).
pub const OTHER_FIRMWARE: f64 = 0.85;
/// Rows age in steps of this many seconds, counted from the phase's newest row (`age_ref`). A row's
/// weight halves in 180 days, so a one-day step moves every weight by under 0.4 % (all of them
/// alike: the uncertainty still widens as the signature ages, a day at a time); without it the model
/// input changed every second and no fitted model could be kept between two autotune runs
/// (`FitStore`). Counted from the newest row, the first day after a calibration reads exactly the
/// input that calibration fitted (`keep_system_fits`), whatever the time of day.
const AGE_STEP: u64 = 24 * 3600;
/// Fits the calibration made, kept for autotune (root-written, world-readable; see `FitStore`).
pub const SYS_FIT_STORE: &str = "/var/lib/centurion/fit-store.json";
/// The storage suite's daily write ledger (IoLedger), kept apart from the signature so every run can
/// reserve its writes on disk before it starts.
pub const IO_LEDGER: &str = "/var/lib/centurion/io-ledger.json";
const MAX_FIT_STORE: u64 = 16 * 1024 * 1024;
/// Fitted models kept between autotune runs (`FitStore`), newest first.
const KEEP_FITS: usize = 8;
/// 2 = screening hyperparameters per objective ("screen" holds four entries).
const FIT_STORE_VERSION: u64 = 2;
/// Objective scale of the cached fit scales (`fit-scales.json`): 1 = metric families (BENCH_VERSION 6).
const HYP_CACHE_VERSION: u64 = 2;

/// One frame at 60 Hz (µs): what a rare wait is measured against (`Metric::eps`, `--wifi-probe`).
pub const FRAME_US: f64 = 16_667.0;
/// An action answered within this time (ms) feels immediate: what a wait inside one is measured against.
pub const ACTION_MS: f64 = 100.0;
/// A load from memory (ns), rounded: what a page walk comes on top of.
pub const MEMORY_NS: f64 = 100.0;

/// One benchmark metric and its direction.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub enum Metric {
    WakeP99Us,      // timer wake-up overshoot p99 (latency, lower better)
    FaultP99Us,     // page-fault time p99 per 2 MiB of a fresh heap (latency, lower better)
    FsyncP99Ms,     // fsync() p99 while a writer streams (latency, lower better)
    RandReadP99Us,  // 4 KiB O_DIRECT random read p99 (latency, lower better)
    PingPongP99Us,  // thread-to-thread wake-up round trip p99 (latency, lower better)
    StallsPerSec,   // allocation stalls (direct reclaim) per second (latency, lower better)
    MemBwGbs,       // memcpy bandwidth (throughput, higher better)
    AllocMs,        // time to fault in a fresh heap (throughput, lower better)
    WriteMbs,       // buffered write incl. final fsync (throughput, higher better)
    ReadMbs,        // cold sequential read (throughput, higher better)
    ThpPct,         // share of the dense probe heap backed by huge pages (throughput, higher better)
    CpuSingle,      // single-thread integer work per second (throughput, higher better)
    CpuMulti,       // all-thread integer work per second (throughput, higher better)
    IdleW,          // idle power (power, lower better)
    PkgW,           // CPU package power during a loaded run (power, lower better)
    CpuEff,         // all-thread work per joule (power, higher better)
    ProbeRssMib,    // RSS of the disposable sparse-heap probe (footprint, lower better)
    TlbRandNs,      // dependent random loads over a plain (not madvised) heap: TLB reach of THP=always (throughput, lower better)
    TlbHugeNs,      // the same over a MADV_HUGEPAGE heap: what THP gives programs that opt in (throughput, lower better)
    ShmRandNs,      // the same over shared memory (memfd): THP shmem_enabled (throughput, lower better)
    FaultHugeP99Us, // fault time p99 per 2 MiB of a MADV_HUGEPAGE heap: defrag/compaction stalls (latency, lower better)
    FrameP99Us,     // 240 Hz frame loop: deadline -> fixed work done, tail (latency: wake-up + clock ramp, lower better)
    MixedReadP99Us, // 4 KiB direct random read tail while another writer streams and commits (latency, lower better)
    MmapFaultP99Us, // first-touch fault tail on a cold mmap of a file (latency, lower better)
    IopsK,          // 4 KiB direct random reads per second from several threads, thousands (throughput, higher better)
    IoCpuUs,        // busy CPU time (irq included) per random read (power, lower better)
    RaFootprintMib, // page cache brought in by sparse mmap touches: read-around waste (footprint, lower better)
    FrameMedUs,     // 240 Hz frame loop: typical deadline -> work done (latency: the clock a mostly idle core gets, lower better)
    GameFrameMs,    // game loop (60 % busy main thread + 3 job threads, 125 Hz): typical frame time (throughput = fps, lower better)
    GameTailMs,     // game loop: frame-time tail, the 1 % lows (latency, lower better)
    BusyFrameP99Us, // 240 Hz frame loop while every CPU is taken: preemption / wake-up placement tail (latency, lower better)
    JobsPerSec,     // short processes per second: exec, fresh-heap faults, 2 ms of work, exit (throughput, higher better)
    CacheFrameMs,   // cache-bound game loop (4 threads over a shared set half the largest L3): typical frame time (throughput, lower better)
    CacheTailMs,    // cache-bound game loop: frame-time tail - a thread on the wrong L3, a migration (latency, lower better)
    GameJitterUs,   // game loop: mean frame-to-frame change of the frame time, every frame counts (latency: pacing, lower better)
    GameW,          // CPU package power while the game loop delivers its fixed frames (power, lower better)
    DevWakeUs,      // first 4 KiB read of an NVMe drive left alone for 2.5 s: what waking it costs (latency, lower better)
    BurstJobTailMs, // short processes started while every CPU is taken: start-to-exit tail - what BORE's penalty and its inheritance decide (latency, lower better)
    RcuWaitMs,      // mean wait for an RCU grace period next to one busy thread (latency, lower better)
    FileScanMs,     // cold listing of 8192 files: names and records (throughput, lower better)
    SmallFilesMs,   // 256 new files of 4 to 128 KiB, some fsynced, all on the disk (throughput, lower better)
    CollapseMib,    // memory a 72 MiB heap and its fork hold after khugepaged's visit (footprint, lower better)
    CollapseNs,     // dependent random loads over that heap (throughput, lower better)
    GpuWaitUs,      // what a program waits for the GPU beyond its work: submission, interrupt, wake-up (latency, lower better)
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Objective { Lat, Thr, Pwr, Mem }

/// IDLE, LOAD, IO as before; DEV = device power states (runtime PM, codec power-down, link power,
/// panel ABM, ...), measured on battery only: their effect is whole-machine power that the CPU
/// package counter (RAPL) never sees, so on AC they cannot be calibrated at all. A session with the
/// NVMe sleep limit also reads what waking the drive costs (`DevWakeUs`).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Default)]
pub enum Phase { #[default] Idle, Load, Io, Dev }

impl Phase {
    pub const ALL: [Phase; 4] = [Phase::Idle, Phase::Load, Phase::Io, Phase::Dev];
    pub fn idx(self) -> usize { match self { Phase::Idle => 0, Phase::Load => 1, Phase::Io => 2, Phase::Dev => 3 } }
    pub fn from_idx(i: u64) -> Phase { match i { 0 => Phase::Idle, 2 => Phase::Io, 3 => Phase::Dev, _ => Phase::Load } }
    pub fn name(self) -> &'static str { match self { Phase::Idle => "idle", Phase::Load => "load", Phase::Io => "io", Phase::Dev => "dev" } }
}

/// Keys measured by the storage suite (IO phase only).
pub fn io_key(key: &str) -> bool {
    key.starts_with("blk.") || file_key(key) || matches!(key, "vm.dirty" | "disk.bdi_strict_limit" | "disk.bdi_max_ratio" | "nvme.sgl_threshold" | "wq.writeback_nice" | "wq.writeback_strict")
        || NVME_IRQ_KEYS.contains(&key)
}

/// Where the drives' interrupts go: all drives, then the numbered ones.
pub const NVME_IRQ_KEYS: [&str; 3] = ["irq.nvme", "irq.nvme1", "irq.nvme2"];

/// Wi-Fi sleep switches the drivers read only when they start or connect: no row of a session, each has its own
/// probe (`centurion-calibrate --wifi-probe --only KEY`).
pub const WIFI_KEYS: [&str; 3] = ["net.rtw88_no_deep_sleep", "net.rtw89_no_sleep", "net.iwlwifi_uapsd"];

/// Rows whose effect only the small-file benchmarks see (`Benches::files`).
pub const FILE_KEYS: &[&str] = &["fs.ext4_inode_readahead", "fs.ext4_stream_req", "fs.ext4_group_prealloc", "fs.f2fs_ram_thresh",
    "f2fs.fs1.live.iostat_enable", "f2fs.fs2.live.iostat_enable", "f2fs.fs1.readdir_ra", "f2fs.fs2.readdir_ra"];
pub fn file_key(key: &str) -> bool { FILE_KEYS.contains(&key) }

/// Rows whose effect only the grace-period wait sees (`Benches::rcu`).
pub const RCU_KEYS: &[&str] = &["kernel.rcu_expedited", "kernel.rcu_normal", "kernel.rcu_first_fqs", "kernel.rcu_next_fqs", "kernel.rcu_wake_from_gp"];
pub fn rcu_key(key: &str) -> bool { RCU_KEYS.contains(&key) }

/// Which ranges khugepaged may turn into huge pages: only the collapse probe sees them (`Benches::collapse`).
pub const COLLAPSE_KEYS: &[&str] = &["thp.khp_max_ptes_none", "thp.khp_max_ptes_shared", "thp.khp_max_ptes_swap"];
pub fn collapse_key(key: &str) -> bool { COLLAPSE_KEYS.contains(&key) }

/// The row whose effect only the wait for the GPU sees (`Benches::gpu`).
pub fn gpu_key(key: &str) -> bool { key == "irq.nvidia" }

/// Switches that replace what other rows act on: the scheduler, the clock driver, half of the CPUs. A run changes one
/// of them and nothing else, so no other setting is ever measured under them, and what they reset is put back.
/// The results are for the report: autotune leaves the choice to the user (`Rules::goal_role`).
pub const SWITCH_KEYS: &[&str] = &["sched.ext", "cpu.smt", "cpu.pstate_status", "cpu.intel_pstate_status"];
pub fn switch_key(key: &str) -> bool { SWITCH_KEYS.contains(&key) }

/// Device power-state rows the DEV phase measures (battery only, whole-machine idle power). Left out
/// on purpose: PCIe ASPM policy and per-link ASPM (they reach the NVIDIA dGPU's links - a D3cold
/// wake failure is a hard hang, never something to provoke unattended), radios (a choice of what to
/// use, not a dose), the iGPU DPM level (forced levels are unstable on some amdgpu parts), suspend
/// mode and Wake-on-LAN (no idle effect), USB autosuspend for future devices (reaches nothing now).
pub const DEV_KEYS: &[&str] = &["snd.hda_power_save", "snd.hda_power_save_controller", "usb.autosuspend_ms", "pm.usb_runtime",
    "pm.pci_runtime", "pm.nvme_latency_us", "pm.sata_alpm", "gpu.amdgpu_abm", "net.eee", "pm.ahci_runtime_timeout",
    "pm.ahci_disk_runtime", "pm.ahci_port_runtime", "disk.apm_0", "disk.apm_1", "disk.apm_2", "disk.apm_3"];
pub fn dev_key(key: &str) -> bool { DEV_KEYS.contains(&key) }

/// A number that picks from a few states instead of setting a dose: the NVMe limit only decides which sleep
/// states of the drive are allowed. The distance between two limits says nothing about their effects, and no
/// effect lies between two measured ones (no trust region, no interpolated or refined values). A khugepaged
/// limit accepts or refuses a range: between two tested limits the probe's heap has no range that would tell.
pub fn stepped(key: &str) -> bool { matches!(key, "pm.nvme_latency_us" | "kernel.sched_rt_runtime_us") || collapse_key(key) }

/// The phase family a knob belongs to: IO knobs only in IO, device knobs only in DEV, all others in
/// IDLE/LOAD. Context pseudo-knobs (`ctx.*`) belong everywhere.
fn same_family(phase: Phase, key: &str) -> bool {
    if crate::model::is_ctx(key) { return true; }
    match phase { Phase::Io => io_key(key), Phase::Dev => dev_key(key), _ => !io_key(key) && !dev_key(key) }
}

/// What a row's power objective was read from. RAPL = the CPU package on AC; battery = the whole
/// machine (discharge power). The two are different quantities: a 10 % package saving is maybe 3 %
/// of the machine, so their log-ratios never share one power model.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Default)]
pub enum PowerSrc { #[default] Rapl, Battery }

impl PowerSrc {
    pub fn name(self) -> &'static str { match self { PowerSrc::Rapl => "rapl", PowerSrc::Battery => "battery" } }
    pub fn parse(s: &str) -> Option<PowerSrc> { match s { "rapl" => Some(PowerSrc::Rapl), "battery" | "bat" => Some(PowerSrc::Battery), _ => None } }
    pub fn label(self) -> &'static str { match self { PowerSrc::Rapl => "CPU package (RAPL, on AC)", PowerSrc::Battery => "whole machine (battery)" } }
}

/// Whether metric `m` may enter the power objective of a row read from `src`. On battery the power
/// objective is the whole machine's discharge: only `IdleW` is that (it is read from the battery
/// when the session runs on it). Package power, the game loop's power and work per joule are RAPL
/// readings of the CPU package whatever the source: on battery they used to join the same power
/// objective, and a package saving was recorded as the machine's. `IoCpuUs` is no power reading.
pub fn power_metric_ok(m: Metric, src: PowerSrc) -> bool {
    m.objective() != Objective::Pwr || src == PowerSrc::Rapl || matches!(m, Metric::IdleW | Metric::IoCpuUs)
}

/// Power rows of the preferred source needed before the other source's rows are left out of a
/// phase's power model instead of standing in for it.
const MIN_PWR_ROWS: usize = 12;

impl Metric {
    pub const ALL: [Metric; 44] = [Metric::WakeP99Us, Metric::FaultP99Us, Metric::FsyncP99Ms, Metric::RandReadP99Us,
        Metric::PingPongP99Us, Metric::StallsPerSec, Metric::MemBwGbs, Metric::AllocMs, Metric::WriteMbs, Metric::ReadMbs,
        Metric::ThpPct, Metric::CpuSingle, Metric::CpuMulti, Metric::IdleW, Metric::PkgW, Metric::CpuEff, Metric::ProbeRssMib,
        Metric::TlbRandNs, Metric::TlbHugeNs, Metric::ShmRandNs, Metric::FaultHugeP99Us, Metric::FrameP99Us, Metric::MixedReadP99Us,
        Metric::MmapFaultP99Us, Metric::IopsK, Metric::IoCpuUs, Metric::RaFootprintMib, Metric::FrameMedUs, Metric::GameFrameMs,
        Metric::GameTailMs, Metric::BusyFrameP99Us, Metric::JobsPerSec, Metric::CacheFrameMs, Metric::CacheTailMs, Metric::GameJitterUs,
        Metric::GameW, Metric::BurstJobTailMs, Metric::DevWakeUs, Metric::RcuWaitMs, Metric::FileScanMs, Metric::SmallFilesMs,
        Metric::CollapseMib, Metric::CollapseNs, Metric::GpuWaitUs];
    pub fn objective(self) -> Objective {
        use Metric::*;
        match self {
            WakeP99Us | FaultP99Us | FsyncP99Ms | RandReadP99Us | PingPongP99Us | StallsPerSec | FaultHugeP99Us | FrameP99Us
            | MixedReadP99Us | MmapFaultP99Us | FrameMedUs | GameTailMs | BusyFrameP99Us | CacheTailMs | GameJitterUs | BurstJobTailMs | DevWakeUs | RcuWaitMs | GpuWaitUs => Objective::Lat,
            MemBwGbs | AllocMs | WriteMbs | ReadMbs | ThpPct | CpuSingle | CpuMulti | TlbRandNs | TlbHugeNs | ShmRandNs | IopsK
            | GameFrameMs | JobsPerSec | CacheFrameMs | FileScanMs | SmallFilesMs | CollapseNs => Objective::Thr,
            IdleW | PkgW | CpuEff | IoCpuUs | GameW => Objective::Pwr,
            ProbeRssMib | RaFootprintMib | CollapseMib => Objective::Mem,
        }
    }
    /// The scenario a metric stands for inside its objective (see `objective_gain`). Metrics of one
    /// family read the same mechanism: a clock or C-state change moves every frame, wake-up and
    /// ping-pong tail together, so counting them one by one made a latency objective of eleven
    /// metrics 5.5x the size of the same change while power (three metrics) was 1.5x.
    pub fn family(self) -> &'static str {
        use Metric::*;
        match self {
            WakeP99Us | PingPongP99Us | FrameP99Us | FrameMedUs => "lat.interactive",
            GameTailMs | GameJitterUs | CacheTailMs => "lat.game",
            BusyFrameP99Us | BurstJobTailMs => "lat.contended",
            FaultP99Us | FaultHugeP99Us | StallsPerSec => "lat.memory",
            FsyncP99Ms | MixedReadP99Us => "lat.io_write",
            RandReadP99Us | MmapFaultP99Us => "lat.io_read",
            DevWakeUs => "lat.device",
            RcuWaitMs => "lat.kernel_wait",
            GpuWaitUs => "lat.gpu",
            CpuSingle | CpuMulti => "thr.compute",
            GameFrameMs | CacheFrameMs => "thr.game",
            JobsPerSec | AllocMs => "thr.process",
            TlbRandNs | TlbHugeNs | ShmRandNs | ThpPct | MemBwGbs => "thr.memory",
            WriteMbs => "thr.io_write",
            ReadMbs | IopsK => "thr.io_read",
            FileScanMs => "thr.files_read",
            SmallFilesMs => "thr.files_write",
            CollapseNs => "thr.collapse",
            IdleW => "pwr.idle",
            PkgW | GameW | CpuEff => "pwr.loaded",
            IoCpuUs => "pwr.io",
            ProbeRssMib => "mem.heap",
            RaFootprintMib => "mem.cache",
            CollapseMib => "mem.collapse",
        }
    }
    /// Smallest relative change that counts as real in the one-at-a-time path. p99 tails
    /// jitter far more than means and counters.
    pub fn noise_floor(self) -> f64 {
        use Metric::*;
        match self { WakeP99Us | FaultP99Us | FsyncP99Ms | RandReadP99Us | PingPongP99Us | FaultHugeP99Us | FrameP99Us | MixedReadP99Us
                     | MmapFaultP99Us | GameTailMs | BusyFrameP99Us | CacheTailMs | BurstJobTailMs | DevWakeUs | FileScanMs | SmallFilesMs => 0.05, _ => 0.02 }
    }
    /// Offset inside the log-ratio: keeps counters that can be zero finite, and sets the scale below which a
    /// change does not matter. A drive's wake-up spans 0.1 to 25 ms, but it is one wait now and then: it is
    /// read against a frame, so 8 ms instead of 0.1 is "half a frame later", not eighty times worse. A grace period
    /// is waited for once in an action (a module loads, a container starts), so it is read against `ACTION_MS`. The heap khugepaged visited
    /// is read from the cache, so its loads show the page walk almost alone; a program that walks also waits for memory.
    /// A frame waits for the GPU a few times, so that wait is read against a tenth of a frame.
    pub fn eps(self) -> f64 { match self { Metric::StallsPerSec | Metric::ThpPct => 1.0, Metric::DevWakeUs => FRAME_US, Metric::RcuWaitMs => ACTION_MS, Metric::CollapseNs => MEMORY_NS, Metric::GpuWaitUs => FRAME_US / 10.0, _ => 0.0 } }
    pub fn higher_better(self) -> bool {
        use Metric::*;
        matches!(self, MemBwGbs | WriteMbs | ReadMbs | ThpPct | CpuSingle | CpuMulti | CpuEff | IopsK | JobsPerSec)
    }
    pub fn name(self) -> &'static str {
        use Metric::*;
        match self {
            WakeP99Us => "wake p99", FaultP99Us => "fault p99", FsyncP99Ms => "fsync p99", RandReadP99Us => "rand read p99",
            PingPongP99Us => "ping-pong p99", StallsPerSec => "alloc stalls", MemBwGbs => "mem bandwidth", AllocMs => "heap fault-in",
            WriteMbs => "write", ReadMbs => "read", ThpPct => "THP coverage", CpuSingle => "1-thread work", CpuMulti => "all-thread work",
            IdleW => "idle power", PkgW => "package power", CpuEff => "work/joule", ProbeRssMib => "sparse RSS",
            TlbRandNs => "TLB random (plain)", TlbHugeNs => "TLB random (madvise)", ShmRandNs => "TLB random (shmem)",
            FaultHugeP99Us => "huge fault p99", FrameP99Us => "frame tail", MixedReadP99Us => "read tail under writes",
            MmapFaultP99Us => "mmap fault tail", IopsK => "random-read IOPS", IoCpuUs => "CPU per I/O", RaFootprintMib => "read-around cache",
            FrameMedUs => "frame typical", GameFrameMs => "game frame time", GameTailMs => "game frame tail",
            BusyFrameP99Us => "frame tail, CPUs taken", JobsPerSec => "short jobs",
            CacheFrameMs => "cache-bound frame time", CacheTailMs => "cache-bound frame tail", GameJitterUs => "game frame pacing",
            GameW => "game-loop power", DevWakeUs => "drive wake-up", BurstJobTailMs => "short-job tail, CPUs taken",
            RcuWaitMs => "RCU wait", FileScanMs => "cold file listing", SmallFilesMs => "small files written",
            CollapseMib => "heap after khugepaged", CollapseNs => "TLB random (after khugepaged)",
            GpuWaitUs => "GPU wait",
        }
    }
}

/// Version of the benchmark set: rows measured by another set count less (their
/// objectives average other metrics). 2 = THP probes (TLB reach, madvised faults,
/// shmem) and a fragmented load phase. 3 = tails as expected shortfall (worst 1 %,
/// at least 5 samples), the frame-loop probe, metrics weighted by their measured
/// noise inside an objective, and the storage suite in its own IO phase (idle/load
/// objectives without I/O metrics). 4 = workloads the knobs act on: the game loop (busy,
/// unsaturated cores), the frame loop with every CPU taken (scheduler knobs), short jobs
/// (exec / fault / placement path), the frame loop's median; an objective is the gain summed
/// over its metrics (see `objective_gain`) instead of their mean. Idle/load rows of older
/// sets are not kept: they were blind to most CPU and scheduler knobs and would vote "no
/// effect" against the new measurements. 5 = the cache-bound game loop (a working set of half
/// the largest L3 shared by four threads: which L3 a thread lands on, what a migration costs -
/// every earlier probe fitted in L2 and could not tell a V-Cache die from a frequency die),
/// frame pacing of the game loop (every frame counts, not the worst five) and the package
/// power it draws. Rows of set 4 stay and count 60 % (same probes, fewer metrics). 6 = the
/// same probes, objectives summed over metric families instead of metrics (`objective_gain`);
/// older idle/load rows are brought to the new scale when read (`rescale_families`) and count 60 %.
pub const BENCH_VERSION: u8 = 6;
/// Format of the signature file. 11 = a row's power objective holds only readings of its own power
/// source (`power_metric_ok`); older battery idle/load power objectives are masked when read.
pub const SIGNATURE_VERSION: u64 = 11;
/// Benchmark set of the storage suite (IO rows only; idle/load rows stay at BENCH_VERSION).
/// 6 = the write is timed in 32 MiB parts, each committed with fdatasync: WriteMbs is the
/// drive's own speed (not the page cache's up to the dirty limit) and FsyncP99Ms is read
/// against a writer that commits; a drop between parts flags an exhausted SLC cache.
/// 7 = objectives over metric families (as BENCH_VERSION 6).
pub const IO_BENCH_VERSION: u8 = 7;

/// The current benchmark set of a phase's rows.
/// Scoped-cache IO is a different benchmark, never mixed with global-cache measurements.
/// The previous semantics remain the default and are still readable in the signature.
pub fn scoped_io_enabled() -> bool {
    matches!(std::env::var("CENTURION_IO_SCOPED_CACHE").as_deref(), Ok("1" | "true" | "yes"))
}
pub fn bench_version(phase: Phase) -> u8 {
    protocol_version(phase, crate::bench::adaptive_probes_enabled(), scoped_io_enabled(),
        std::env::var_os("CENTURION_COLD_CACHE").as_deref() == Some(std::ffi::OsStr::new("1")))
}

// Separate the idle cold-cache request from both adaptive and fixed wake
// window protocols. A request is not proof that the kernel honored it.
const COLD_IDLE_OFFSET: u8 = 16;

fn standard_bv(phase: Phase) -> u8 { if phase == Phase::Io { IO_BENCH_VERSION } else { BENCH_VERSION } }

fn protocol_version(phase: Phase, adaptive: bool, scoped: bool, cold: bool) -> u8 {
    standard_bv(phase) + u8::from(match phase {
        Phase::Idle | Phase::Load => adaptive, Phase::Io => scoped, Phase::Dev => false,
    }) + if phase == Phase::Idle && cold { COLD_IDLE_OFFSET } else { 0 }
}

fn known_protocol(phase: Phase, bv: u8) -> bool {
    let base = standard_bv(phase);
    bv == base || (phase != Phase::Dev && bv == base + 1)
        || (phase == Phase::Idle && (bv == base + COLD_IDLE_OFFSET || bv == base + COLD_IDLE_OFFSET + 1))
}

/// Different benchmark protocols never share designed evidence. Older
/// migrated rows retain their existing downweight only in the standard set.
/// Field evidence keeps its existing, separate source rules.
pub fn protocol_compatible(phase: Phase, bv: u8, field: bool, active: u8) -> bool {
    field || (known_protocol(phase, active) && (bv == active || (active == standard_bv(phase) && bv < active)))
}

/// Scale of an objective that averages `k` metric families (`Metric::family`). A knob moves the
/// one or two scenarios it acts on and leaves the rest alone, so the plain mean shrank with every
/// benchmark added: a 10 % better frame time among eight latency metrics came out as 1.3 %, below
/// any margin autotune can use. The objective is therefore the gain summed over its families,
/// counted as if two of them carried it: mean x k/2 (never below the mean). Families, not metrics:
/// summed per metric, a change that moves every metric (EPP, boost, C-states) grew with the
/// number of probes an objective has, and power (few probes) weighed a third of latency.
pub fn objective_gain(k: usize) -> f64 { (k as f64 / 2.0).max(1.0) }

/// Families per objective (lat, thr, pwr, mem) among `ms`.
pub fn family_counts(ms: impl IntoIterator<Item = Metric>) -> [usize; 4] {
    let mut f: [Vec<&str>; 4] = Default::default();
    for m in ms {
        let o = m.objective() as usize;
        if !f[o].contains(&m.family()) { f[o].push(m.family()); }
    }
    f.map(|v| v.len())
}

/// Factor that brings a row of benchmark set <= 5 (objective = noise-weighted metric mean x
/// k_metrics/2) to set 6 (family mean x k_families/2), for a session that measured `ms`. Exact
/// for a change that moves its objective's metrics alike (the clock, EPP, C-state knobs the old
/// scale overstated); a change of a single metric comes out somewhat smaller than set 6 would
/// measure it, which the 60 % weight of older rows covers.
pub fn rescale_families(ms: &[Metric]) -> [f64; 4] {
    let mut k = [0usize; 4];
    for m in ms { k[m.objective() as usize] += 1; }
    let f = family_counts(ms.iter().copied());
    std::array::from_fn(|o| if k[o] == 0 { 1.0 } else { objective_gain(f[o]) / objective_gain(k[o]) })
}

/// The metrics a phase's design run measured in benchmark set 5 (old rows without a baseline record).
const SET5_METRICS: [&[Metric]; 3] = {
    use Metric::*;
    [&[WakeP99Us, PingPongP99Us, FrameP99Us, FrameMedUs, GameTailMs, GameJitterUs, CacheTailMs, BusyFrameP99Us, BurstJobTailMs,
       FaultP99Us, FaultHugeP99Us, GameFrameMs, CacheFrameMs, CpuSingle, CpuMulti, JobsPerSec, AllocMs, MemBwGbs, ThpPct, TlbRandNs,
       TlbHugeNs, ShmRandNs, IdleW, GameW, CpuEff, ProbeRssMib],
     &[WakeP99Us, PingPongP99Us, FrameP99Us, FrameMedUs, GameTailMs, GameJitterUs, CacheTailMs, BusyFrameP99Us, BurstJobTailMs,
       FaultP99Us, FaultHugeP99Us, StallsPerSec, GameFrameMs, CacheFrameMs, CpuSingle, CpuMulti, JobsPerSec, AllocMs, MemBwGbs, ThpPct,
       TlbRandNs, TlbHugeNs, ShmRandNs, PkgW, ProbeRssMib],
     &[FsyncP99Ms, MixedReadP99Us, RandReadP99Us, MmapFaultP99Us, WriteMbs, ReadMbs, IopsK, IoCpuUs, RaFootprintMib]]
};

/// Gains of the storage suite's objectives (4 latency, 3 throughput, 1 power, 1 footprint
/// metric): IO rows logged before version 4 hold plain means of the same metrics.
const IO_GAIN_V3: [f64; 4] = [2.0, 1.5, 1.0, 1.0];

/// Which benchmark groups a knob can influence.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Default)]
pub struct Benches { pub cpu_mem: bool, pub io: bool, pub idle: bool, pub cpu: bool,
                     /// The grace-period wait, the small-file benchmarks, the collapse probe and the wait for the GPU: they run only in a
                     /// session that measures a row of theirs. An objective is the sum over its families (`objective_gain`), so
                     /// the other rows keep their scale with or without them, and `BENCH_VERSION` stays.
                     pub rcu: bool, pub files: bool, pub collapse: bool, pub gpu: bool,
                     /// The idle run settles (page cache, compaction) as a run with the heap or I/O probes
                     /// does, though it leaves them out: a fast-scan run measures its idle power after the same
                     /// settling as the full runs it is compared with.
                     pub settle: bool }

/// Weight of the load phase when autotune blends both, per goal key.
pub fn load_share(goal: &str) -> f64 {
    match goal { "throughput" => 0.7, "gaming" => 0.6, "desktop" => 0.4, _ => 0.2 }
}

/// Weights of the DEV phase's objectives: the machine's power, and the drive's wake-up as a storage latency.
pub fn dev_weights(wts: [f64; 4], io: f64) -> [f64; 4] { [wts[0] * io, 0.0, wts[2], 0.0] }

/// How a goal combines the phases: `load` = weight of the load phase against the idle one,
/// `io` = weight of the IO phase's objectives (the storage weight; the I/O knobs are only
/// measured there, so it scales their effects instead of blending).
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Blend { pub load: f64, pub io: f64 }

impl Blend {
    pub fn new(goal: &str, storage: f64) -> Blend { Blend { load: load_share(goal), io: storage } }
}

pub type Sample = BTreeMap<Metric, f64>;

pub fn median(v: &mut [f64]) -> Option<f64> {
    if v.is_empty() { return None; }
    v.sort_by(|a, b| a.total_cmp(b));
    let n = v.len();
    Some(if n % 2 == 1 { v[n / 2] } else { (v[n / 2 - 1] + v[n / 2]) / 2.0 })
}

/// Median absolute deviation relative to the median (noise level, 0..).
pub fn rel_mad(v: &[f64]) -> f64 {
    let mut a = v.to_vec();
    let Some(m) = median(&mut a) else { return 0.0 };
    if m == 0.0 { return 0.0; }
    let mut d: Vec<f64> = v.iter().map(|x| (x - m).abs()).collect();
    median(&mut d).unwrap_or(0.0) / m.abs()
}

/// Relative change per metric (+ = better), None where unmeasured,
/// 0 where the difference is within the reference's noise.
pub fn metric_effects(refs: &[Sample], cands: &[Sample]) -> BTreeMap<Metric, f64> {
    let mut out = BTreeMap::new();
    for m in Metric::ALL {
        let r: Vec<f64> = refs.iter().filter_map(|s| s.get(&m).copied()).collect();
        let c: Vec<f64> = cands.iter().filter_map(|s| s.get(&m).copied()).collect();
        let (Some(mr), Some(mc)) = (median(&mut r.clone()), median(&mut c.clone())) else { continue };
        if mr <= 0.0 || !mr.is_finite() || !mc.is_finite() { continue; }
        // On the scale of `Metric::eps`, like the design's log-ratios.
        let scale = mr / (mr + m.eps());
        let raw = (mc / mr - 1.0) * scale;
        let delta = if m.higher_better() { raw } else { -raw };
        let noise = (2.0 * scale * rel_mad(&r).max(rel_mad(&c))).max(m.noise_floor());
        out.insert(m, if delta.abs() <= noise { 0.0 } else { delta.clamp(-1.0, 1.0) });
    }
    out
}

/// Metric effects folded into the four measurable objectives (mean per objective).
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct Measured { pub lat: Option<f64>, pub thr: Option<f64>, pub pwr: Option<f64>, pub mem: Option<f64>,
                      /// Evidence weight behind these numbers (recency- and kernel-weighted run count):
                      /// the weakest objective's, for reports. A decision reads `ns` or `evidence`.
                      pub n: f64,
                      /// The same per objective (latency, throughput, power, memory).
                      pub ns: [f64; 4] }

/// Runs a structural estimate is worth next to measurements (`autotune::overlay`).
pub const ESTIMATE_RUNS: f64 = 1.0;

pub fn fold(effects: &BTreeMap<Metric, f64>) -> Measured {
    let mean = |o: Objective| {
        let mut fam: BTreeMap<&str, (f64, f64)> = BTreeMap::new();
        for (m, e) in effects.iter().filter(|(m, _)| m.objective() == o) { let a = fam.entry(m.family()).or_default(); a.0 += e; a.1 += 1.0; }
        (!fam.is_empty()).then(|| fam.values().map(|(s, n)| s / n).sum::<f64>() / fam.len() as f64 * objective_gain(fam.len()))
    };
    Measured { lat: mean(Objective::Lat), thr: mean(Objective::Thr), pwr: mean(Objective::Pwr), mem: mean(Objective::Mem), n: 1.0, ns: [1.0; 4] }
}

type StoredModelInput = (Vec<Factor>, Vec<model::Row>, Vec<Option<Hyper>>, String);
impl Measured {
    /// The reference itself: no effect, known.
    pub fn zero() -> Measured { Measured { lat: Some(0.0), thr: Some(0.0), pwr: Some(0.0), mem: Some(0.0), n: 99.0, ns: [99.0; 4] } }
    pub fn objectives(&self) -> [Option<f64>; 4] { [self.lat, self.thr, self.pwr, self.mem] }
    /// From per-objective effects with their evidence; an objective without an effect has none.
    fn of(y: [Option<f64>; 4], ns: [f64; 4]) -> Measured {
        let ns: [f64; 4] = std::array::from_fn(|i| if y[i].is_some() { ns[i] } else { 0.0 });
        let n = (0..4).filter(|&i| y[i].is_some()).map(|i| ns[i]).fold(f64::INFINITY, f64::min);
        Measured { lat: y[0], thr: y[1], pwr: y[2], mem: y[3], n: if n.is_finite() { n } else { 0.0 }, ns }
    }
    /// Evidence for a goal: the least of the objectives it weighs (`w`: latency, throughput, power,
    /// memory). An objective nobody asks for does not hold back the others.
    pub fn evidence(&self, w: [f64; 4]) -> f64 {
        let n = self.objectives().iter().enumerate().filter(|(i, y)| y.is_some() && w[*i] > 0.0).map(|(i, _)| self.ns[i]).fold(f64::INFINITY, f64::min);
        if n.is_finite() { n } else { 0.0 }
    }
    fn from_json(v: &Value) -> Measured {
        let n = v["n"].as_f64().unwrap_or(1.0);
        Measured { lat: v["lat"].as_f64(), thr: v["thr"].as_f64(), pwr: v["pwr"].as_f64(), mem: v["mem"].as_f64(), n, ns: [n; 4] }
    }
}

// ── groups ──────────────────────────────────────────────────────────────────

/// What a calibration can be limited to (`--groups`): every tested knob belongs to exactly one.
pub const GROUPS: [&str; 9] = ["cpu", "idle", "sched", "balance", "bore", "memory", "thp", "storage", "devices"];

/// The group of a knob, by what it acts on; `table` is the knob's group in the tunable table.
pub fn group_of(key: &str, table: &str) -> &'static str {
    if io_key(key) { return "storage"; }
    if dev_key(key) { return "devices"; }
    if key.starts_with("kernel.sched_burst_") || matches!(key, "kernel.sched_bore" | "kernel.infinity_smt_divisor") { return "bore"; }
    // What puts a CPU to sleep, and what wakes it without work.
    if key.starts_with("cpu.wake_latency") || matches!(key, "cpu.idle_governor" | "cpu.cstate_max" | "kernel.nmi_watchdog" | "kernel.watchdog_thresh" | "kernel.watchdog_cpumask" | "kernel.timer_migration" | "vm.stat_interval") { return "idle"; }
    // Where a task runs, as opposed to when.
    if ["sched.llc_", "sched.mc_", "sched.pkg_", "sched.feat_wa_"].iter().any(|p| key.starts_with(p))
        || matches!(key, "sched.migration_cost_ns" | "sched.nr_migrate" | "sched.cgroup_mode" | "sched.feat_sis_util" | "sched.feat_ni_random" | "sched.feat_ttwu_queue"
                       | "sched.feat_util_est" | "kernel.numa_balancing" | "kernel.sched_energy_aware" | "wq.affinity_scope") { return "balance"; }
    if key == "thp" || key.starts_with("thp.") || matches!(key, "vm.compaction_proactiveness" | "vm.compact_unevictable_allowed" | "vm.defrag_mode" | "vm.extfrag_threshold") { return "thp"; }
    match table { "CPU" => "cpu", "Scheduler" => "sched", "Storage" => "storage", "Devices" | "Power" => "devices", _ => "memory" }
}

// ── test plan ───────────────────────────────────────────────────────────────

/// Keys never tested, with the reason (kept in `--show`).
pub const EXCLUDED: &[(&str, &str)] = &[
    ("cpu.ccd_park", "takes CPUs offline"), ("cpu.rapl_pl1", "firmware power limit"), ("cpu.rapl_pl2", "firmware power limit"),
    ("cpu.tcc_offset", "thermal limit"),
    ("cpu.governor_ccd0", "CCD role (structural)"), ("cpu.governor_ccd1", "CCD role (structural)"),
    ("cpu.epp_ccd0", "CCD role (structural)"), ("cpu.epp_ccd1", "CCD role (structural)"),
    ("cpu.max_freq_pcore", "core-type role (structural)"), ("cpu.max_freq_ecore", "core-type role (structural)"),
    ("thp.enabled", "tested as the thp group"), ("thp.mthp_16k", "thp group"), ("thp.mthp_32k", "thp group"), ("thp.mthp_64k", "thp group"),
    ("thp.khugepaged_defrag", "acts only when no free 2 MB block is left: a run cannot bring that about safely"),
    ("thp.khp_pages_to_scan", "khugepaged's pace: huge pages build up over minutes, longer than a run"),
    ("thp.khp_scan_sleep_ms", "khugepaged's pace: huge pages build up over minutes, longer than a run"),
    ("thp.khp_alloc_sleep_ms", "the pause after a failed allocation: a minute, longer than a run"),
    ("mm.ksm_run", "no effect without mergeable memory"),
    ("vm.max_map_count", "a limit, not a cost"), ("vm.dirty_ratio", "tested as vm.dirty"), ("vm.dirty_background_ratio", "vm.dirty"),
    ("vm.dirty_bytes", "vm.dirty"), ("vm.dirty_background_bytes", "vm.dirty"),
    ("sched.ext_mode", "measured with its scheduler: the sched.ext values such as lavd.gaming"), ("kernel.watchdog", "never disabled"),
    ("kernel.cfs_bandwidth_slice_us", "only with CPU quotas"), ("kernel.sched_util_clamp_min_rt_default", "RT tasks only"),
    ("vm.dirty_writeback_centisecs", "periodic flush every 5-15 s: longer than a run, unmeasurable"),
    ("vm.dirty_expire_centisecs", "30-60 s data age: longer than a run, unmeasurable"),
    // Flipping it rewrites every policy's EPP behind the journal's back (the kernel owns EPP while it is
    // on and leaves its own default when it goes off): the run measured an EPP change, and every later
    // run of the session started from another EPP than the reference.
    ("cpu.dynamic_epp", "hands EPP to the kernel: rewrites every EPP row (structural)"),
    ("clock.source", "repair only (structural)"),
    // Nothing the benchmarks do depends on these; strict overcommit (2) can also stop a game, a browser or Wine
    // from starting while memory is free, which an unattended run must never try.
    ("vm.overcommit_memory", "strict mode can refuse memory to running programs: never tried unattended"),
    ("vm.overcommit_ratio", "acts only with vm.overcommit_memory = 2"), ("vm.user_reserve_kbytes", "acts only with vm.overcommit_memory = 2"),
    ("vm.admin_reserve_kbytes", "an emergency reserve, not a cost"), ("vm.lowmem_reserve_ratio_dma32", "an emergency reserve, not a cost"),
    ("kernel.sched_rr_timeslice_ms", "SCHED_RR programs only: none in the benchmarks"),
    ("kernel.watchdog_thresh", "when a lockup is reported: behaviour, not performance"),
    ("kernel.watchdog_cpumask", "which CPUs are watched for lockups: behaviour, not performance"),
    ("net.tcp_ecn_option", "acts on Accurate ECN connections only: no network benchmark"),
    ("kernel.split_lock_mitigate", "no split locks in the benchmarks: unmeasurable"),
    ("fs.fuse_max_pages_limit", "FUSE file systems mounted afterwards only"),
    // ITMT hands the preferred cores to whatever runs all the time: under load that is the ballast's
    // spinners, so the probes got the lower-ranked cores and "on" measured worse than it is.
    ("sched.itmt", "preferred cores go to the load phase's ballast, not to the probes (structural)"),
    // A feature bit with no effect a run-length benchmark can resolve: deadline-class only.
    // Scheduler/memory knobs added from a full /sys dump: the rest are measured with the generic doses.
    ("sched.numa_scan_size_mb", "single NUMA node: no effect"), ("sched.numa_scan_period_min_ms", "single NUMA node: no effect"), ("sched.numa_scan_period_max_ms", "single NUMA node: no effect"), ("sched.numa_scan_delay_ms", "single NUMA node: no effect"), ("sched.numa_hot_threshold_ms", "memory tiering only"), ("kernel.numa_promote_rate_limit", "memory tiering only"), ("vm.oom_kill_allocating_task", "behaviour, not performance"), ("mm.ksm_use_zero_pages", "no effect without mergeable memory"), ("mm.ksm_smart_scan", "no effect without mergeable memory"),
    ("sched.feat_hrtick_dl", "SCHED_DEADLINE entities only"),
    ("blk.async_depth", "a limit of the disk scheduler: refused without one, reset when it changes"),
    ("blk.io_timeout_ms", "error handling: a healthy drive never meets it"), ("blk.discard_max_bytes", "the storage suite never waits for a discard"),
    // "write through" tells the kernel to stop flushing: on a drive with a volatile cache that risks data at a power cut.
    ("blk.write_cache", "a statement about data safety, not a dose"),
    ("blk.kyber_read_lat_ns", "elevator tunable: manual only"), ("blk.kyber_write_lat_ns", "elevator tunable: manual only"),
    ("blk.dl_read_expire_ms", "elevator tunable: manual only"), ("blk.dl_write_expire_ms", "elevator tunable: manual only"),
    ("blk.dl_fifo_batch", "elevator tunable: manual only"), ("blk.dl_writes_starved", "elevator tunable: manual only"),
    ("blk.bfq_low_latency", "elevator tunable: manual only"), ("blk.bfq_slice_idle_ms", "elevator tunable: manual only"),
    ("btrfs.discard_iops_limit", "background TRIM pacing: the storage suite never waits for it"),
    ("btrfs.discard_kbps_limit", "background TRIM pacing: the storage suite never waits for it"),
    ("btrfs.discard_max_size", "background TRIM pacing: the storage suite never waits for it"),
    ("fs.inotify.max_queued_events", "new inotify instances only"), ("fs.aio_max_nr", "system-wide AIO limit"),
    ("fs.inotify.max_user_instances", "a limit, not a cost"), ("fs.inotify.max_user_watches", "a limit, not a cost"),
    ("mm.ksm_advisor", "no effect without mergeable memory"),
    ("vm.numa_stat", "disabling clears NUMA counters"),
    ("vm.min_slab_ratio", "manual NUMA reclaim threshold"),
    ("vm.min_unmapped_ratio", "manual NUMA reclaim threshold"),
    ("vm.dirtytime_expire_seconds", "12 h timestamp age: longer than a run, unmeasurable"),
    ("mm.ksm_pages_to_scan", "no effect without mergeable memory"), ("mm.ksm_sleep_ms", "no effect without mergeable memory"),
    ("fs.f2fs_cp_interval_s", "periodic checkpoint every 60 s: longer than a run, unmeasurable"),
    ("fs.f2fs_wb_interval_ms", "periodic metadata writeback: too rare for a run to resolve"),
    ("mm.damon_reclaim", "reclaims pages idle for 2 min: longer than a run, unmeasurable"),
];

/// A key the calibration never tests (see `EXCLUDED`). Measurements of such a key that an older
/// version logged are context for the model, never a decision.
pub fn excluded(key: &str) -> bool { why_excluded(key).is_some() }

/// Why: the reason in `EXCLUDED`, or that the row is one of the hand-set ones (effects.rs).
pub fn why_excluded(key: &str) -> Option<&'static str> {
    EXCLUDED.iter().find(|(k, _)| *k == key).map(|(_, why)| *why)
        .or_else(|| crate::effects::hand_only(key).then_some("no benchmark sees its effect: autotune weighs a researched estimate instead"))
}

/// Candidate values per key where the generic rule (Choice: its options;
/// Bool: flip; Int: live/2 and live*2) is wrong or unsafe. Values the kernel
/// or the safety audit rejects are dropped by centurion-calibrate when writing.
pub fn override_values(key: &str, live: &str, ram_kb: u64) -> Option<Vec<String>> {
    let v = |a: &[i64]| Some(a.iter().map(|x| x.to_string()).collect());
    let r: i64 = live.trim().parse().unwrap_or(0);
    match key {
        "vm.swappiness" => v(&[60, 100, 133, 150, 180]),
        "vm.page_cluster" => v(&[0, 1, 3]),
        "vm.vfs_cache_pressure" => v(&[50, 100, 200]),
        "vm.watermark_boost_factor" => v(&[0, 5000, 15000]),
        "vm.compaction_proactiveness" => v(&[0, 10, 20, 40]),
        "vm.watermark_scale_factor" => Some(vec!["@wsf".into()]),
        // Upper bound never below the lower one (clamp panics otherwise: RAM under 1.6 GB).
        "vm.min_free_kbytes" => v(&[r / 2, r * 2].map(|x| x.clamp(16_384, ((ram_kb / 100) as i64).max(16_384)))),
        "mm.lru_gen_min_ttl" => v(&[0, 1000]),
        // MGLRU off against every feature on: intermediate masks are not doses.
        "mm.lru_gen" => v(&[0, 7]),
        // Storage (IO phase). Doses stay inside autotune's 2x (+1 doubling with evidence) trust
        // region around the boot value: a level it could never pick is a wasted run.
        "blk.read_ahead_kb" if r > 0 => v(&[r / 4, r / 2, r * 2, r * 4].map(|x| x.clamp(4, 16_384))),
        // 0 switches throttling off (a mode, not a dose); the others bracket the target.
        "blk.wbt_lat_usec" => if r > 0 { v(&[0, r / 2, r * 2, r * 4].map(|x| x.min(1_000_000))) } else { v(&[1000, 2000, 5000]) },
        // The device's tag depth is the ceiling (writes above it fail): only shorter queues.
        "blk.nr_requests" if r > 0 => v(&[(r / 4).max(16), (r / 2).max(16)]),
        "blk.nomerges" => v(&[0, 1, 2]),
        "blk.rq_affinity" => v(&[0, 1, 2]),
        // deny/force are the kernel's emergency/testing switches, not settings.
        "thp.shmem_enabled" => Some(["always", "within_size", "advise", "never"].iter().filter(|x| **x != live).map(|x| x.to_string()).collect()),
        // Wasted memory is nothing this measurement sees, so "always" is left out.
        k if k == "thp.mthp_shmem_64k" || k.starts_with("thp.shmem_") => Some(["within_size", "never"].iter().filter(|x| **x != live).map(|x| x.to_string()).collect()),
        // Four doses across the range (64 only where the driver takes numbers); "default" and "dynamic" are no doses.
        "cpu.epp" | crate::autotune::EPP_DIES_KEY => Some(["performance", "64", "balance_performance", "balance_power", "power"].iter()
            .filter(|x| **x != live).take(4).map(|x| x.to_string()).collect()),
        "wq.affinity_scope" => Some(["smt", "cache_shard", "cache", "numa"].iter().filter(|x| **x != live).map(|x| x.to_string()).collect()),
        "vm.stat_interval" => v(&[1, 10]),
        "vm.page_lock_unfairness" => v(&[1, 5, 10]),
        // The kernel takes 5 to 50 us.
        "sched.rseq_slice_ext_nsec" => v(&[5000, 20_000, 50_000]),
        "zswap.max_pool_percent" => v(&[10, 20, 30]),
        // 0/1/2 are the whole range: the generic halve/double rule would only offer 1.
        "kernel.sched_burst_inherit_type" => v(&[0, 1, 2]),
        // Halving 117 would clamp to 100 (balance on any difference); bracket the stock value instead.
        "sched.mc_imbalance_pct" | "sched.pkg_imbalance_pct" => v(&[105, 135]),
        // Launch-block slice request (µs), measured on the game and cache loops' own threads; 0 = default slice.
        "launch.slice_us" => v(&[1000, 2000, 3000]),
        // BORE doses: halving/doubling would test penalty_offset 48 (= no burst is ever penalised, the
        // same as sched_bore 0) and a smoothness of 2 only; these bracket the stock value on both sides.
        "kernel.sched_burst_smoothness" => v(&[0, 2, 3]),
        "kernel.sched_burst_penalty_offset" => v(&[r - 4, r + 4].map(|x| x.clamp(0, 40))),
        "kernel.sched_burst_penalty_scale" => v(&[r / 2, r * 2].map(|x| x.clamp(1, 4095))),
        "kernel.sched_burst_cache_lifetime" => v(&[r / 4, r * 4].map(|x| x.clamp(1_000_000, 4_294_967_295))),
        // Infinity SMT slice divisor (1-16, stock 2): 1 = no halving is a mode, 4/8 bracket the
        // shorter-slice side, 2 brings a changed boot value back to stock; halve/double would never try 8.
        "kernel.infinity_smt_divisor" => v(&[1, 2, 4, 8].into_iter().filter(|x| *x != r).collect::<Vec<_>>()),
        "sched.migration_cost_ns" => v(&[r / 2, r * 2, 5_000_000]),
        "sched.nr_migrate" => v(&[8, 32, 128]),
        // up/tasks are test modes with wrong weight distribution, not candidates.
        "sched.cgroup_mode" => Some(["smp", "concur", "max"].iter().filter(|x| **x != live).map(|x| x.to_string()).collect()),
        "cpu.wake_latency_us" => v(&[0, 20, 200]),
        "cpu.wake_latency_ccd1" => v(&[20, 200]),
        // One step up from the hardware's floor: half of it is below what the hardware takes.
        "cpu.min_perf_pct" => v(&[(r * 2).clamp(1, 60)]),
        // The cap that takes the least efficient turbo steps away.
        "cpu.max_perf_pct" => v(&[70]),
        "cpu.epp_pcore" | "cpu.epp_ecore" => Some(["performance", "balance_performance", "balance_power"].iter()
            .filter(|x| **x != live).take(2).map(|x| x.to_string()).collect()),
        "kernel.yield_type" => v(&[0, 1, 2].into_iter().filter(|x| *x != r).collect::<Vec<_>>()),
        // Its estimate names 10, more than autotune's trust region around the stock 1 allows.
        "cpu.ondemand_down_factor" => v(&[5]),
        // 0 = the kernel sizes the per-CPU free lists itself (between a low-watermark share and 1/8 of
        // the zone); a fraction pins them: 8 is the largest the kernel accepts, 1..7 are refused.
        "vm.percpu_pagelist_high_fraction" => v(&[8, 32, 128]),
        // Fragmentation index (0..1000) below which a failed high-order allocation reclaims instead of compacting.
        "vm.extfrag_threshold" => v(&[250, 750]),
        // The hardware limit is the ceiling (writes above it fail): only smaller requests.
        "blk.max_sectors_kb" if r > 0 => v(&[(r / 4).max(64), (r / 2).max(64)]),
        // Devices (DEV phase, battery): the levels that matter, not halving/doubling.
        "snd.hda_power_save" => v(&[0, 1, 10].into_iter().filter(|x| *x != r).collect::<Vec<_>>()),
        "usb.autosuspend_ms" => v(&[-1, 500, 2000, 10_000].into_iter().filter(|x| *x != r).collect::<Vec<_>>()),
        // 0 = APST off (a mode); a tenth of the live tolerance keeps the shallow states only. Never deeper than
        // the live limit: a lower one may be there because this drive fails to wake from the deeper states.
        "pm.nvme_latency_us" => v(&[0, (r / 10).max(1000)].into_iter().filter(|x| *x < r).collect::<Vec<_>>()),
        "gpu.amdgpu_abm" => v(&[0, 1, 3].into_iter().filter(|x| *x != r).collect::<Vec<_>>()),
        "disk.apm_0" | "disk.apm_1" | "disk.apm_2" | "disk.apm_3" => v(&[128, 192, 254].into_iter().filter(|x| *x != r).collect::<Vec<_>>()),
        "pm.ahci_runtime_timeout" => v(&[5000, 15_000, 60_000].into_iter().filter(|x| *x != r).collect::<Vec<_>>()),
        // min_power occasionally errors on older drives: never tried unattended.
        "pm.sata_alpm" => Some(["max_performance", "med_power_with_dipm"].iter().filter(|x| **x != live).map(|x| x.to_string()).collect()),
        // The limits the collapse probe's heap can tell apart; with a multi-size huge page on the kernel honours 0 and 511 only.
        "thp.khp_max_ptes_none" => v(&[0, 64, 511].into_iter().filter(|x| *x != r).take(2).collect::<Vec<_>>()),
        "thp.khp_max_ptes_shared" => v(&[if r < 192 { 256 } else { 0 }]),
        "thp.khp_max_ptes_swap" => v(&[if r < 32 { 64 } else { 0 }]),
        // The stock limit against none: a smaller share would cut into real-time audio and input threads.
        "kernel.sched_rt_runtime_us" => v(match r { 950_000 => &[-1], -1 | 1_000_000 => &[950_000], _ => &[] }),
        // The other modes of the clock driver. SMT is only ever switched off for a run, never on.
        "cpu.smt" => Some(if live == "on" { vec!["off".into()] } else { Vec::new() }),
        // Stock depends on the tick rate; 0 is a check at once, not a dose.
        "kernel.rcu_first_fqs" | "kernel.rcu_next_fqs" => v(&[r / 2, r.max(1) * 2].into_iter().filter(|x| *x > 0 && *x != r).collect::<Vec<_>>()),
        // The rows with an estimate: the values it speaks about.
        k if crate::effects::MEASURED.contains(&k) => crate::effects::of(k)
            .map(|e| e.moves.iter().map(|m| m.to).filter(|x| *x != live).take(2).map(str::to_owned).collect()),
        _ => None,
    }
}

/// Generic candidates for a key without an override.
pub fn generic_values(kind: &crate::tune::Kind, live: &str, options: &[String]) -> Vec<String> {
    match kind {
        crate::tune::Kind::Choice => options.iter().filter(|o| *o != live).take(4).cloned().collect(),
        crate::tune::Kind::Bool => vec![if live == "1" || live.eq_ignore_ascii_case("y") { "0".into() } else { "1".into() }],
        crate::tune::Kind::Int { min, max } => {
            let Ok(r) = live.trim().parse::<i64>() else { return Vec::new() };
            if r <= 0 { return Vec::new(); }
            [r / 2, r.saturating_mul(2)].iter().map(|x| (*x).clamp(*min, *max)).filter(|x| *x != r).map(|x| x.to_string()).collect()
        }
    }
}

/// Phases and benchmarks for a key, by what it can influence.
pub fn phases_for(key: &str, group: &str) -> Vec<(Phase, Benches)> {
    let b = |cpu_mem, io, idle, cpu| Benches { cpu_mem, io, idle, cpu, ..Default::default() };
    if io_key(key) { return vec![(Phase::Io, Benches { files: file_key(key), ..b(false, true, false, false) })]; }
    // Idle power is the other side of these rows: more checks and direct wake-ups cost CPU time. Under load the
    // wait flips between two lengths with where the threads happen to sit.
    if rcu_key(key) { return vec![(Phase::Idle, Benches { rcu: true, ..b(false, false, true, false) })]; }
    if gpu_key(key) { return vec![(Phase::Idle, Benches { gpu: true, ..b(false, false, true, false) })]; }
    // Quiet machine only: under load khugepaged would spend its visits on the ballast.
    if collapse_key(key) { return vec![(Phase::Idle, Benches { collapse: true, ..b(false, false, false, false) })]; }
    // `io`: the wake-up reads, which only the drive's own limit is worth the time of.
    if dev_key(key) { return vec![(Phase::Dev, b(false, key == "pm.nvme_latency_us", true, false))]; }
    match key {
        // THP modes change TLB reach (idle and loaded) and fault/compaction cost (loaded, fragmented).
        k if k == "thp" || k.starts_with("thp.shmem_") || k.starts_with("thp.mthp_") =>
            vec![(Phase::Idle, b(true, false, false, false)), (Phase::Load, b(true, false, false, false))],
        "vm.stat_interval" => vec![(Phase::Idle, b(false, false, true, true))],
        // The floor only holds while a core has little to do: under load the governor is far above it.
        "cpu.min_freq" | "cpu.min_perf_pct" => vec![(Phase::Idle, b(false, false, true, true))],
        // What firmware throttles to first: nothing to see until every core works and the package is at its limit.
        "cpu.floor_freq" => vec![(Phase::Load, b(false, false, false, true))],
        // Which die new threads go to first. Under load the ballast's spinners take that die, so the probes
        // would measure the other one (as with sched.itmt).
        // One die's boost, clock cap or sleep limit: the spinners fill both dies and hide which of them the probes got.
        "cpu.x3d_mode" | "cpu.boost_ccd0" | "cpu.boost_ccd1" | "cpu.max_freq_ccd0" | "cpu.max_freq_ccd1" | "cpu.wake_latency_ccd1" => vec![(Phase::Idle, b(false, false, true, true))],
        // Its power-saving schedulers and modes: idle power as well.
        "sched.ext" => vec![(Phase::Idle, b(false, false, true, true)), (Phase::Load, b(true, false, false, true))],
        // Only the game and cache loops' own threads request the slice: the CPU suite, quiet and contended.
        "launch.slice_us" => vec![(Phase::Idle, b(false, false, false, true)), (Phase::Load, b(false, false, false, true))],
        // The hard-lockup detector costs a performance counter and its NMIs: idle power, nothing under load.
        "kernel.nmi_watchdog" => vec![(Phase::Idle, b(false, false, true, true))],
        // Per-CPU free lists are the page allocator's fast path: fault cost on a quiet machine, and how
        // much memory sits parked in them when it is short.
        "vm.percpu_pagelist_high_fraction" => vec![(Phase::Idle, b(true, false, false, false)), (Phase::Load, b(true, false, false, false))],
        // The page reclaim algorithm: what the CPU suite and the memory probe pay on a quiet machine
        // and under the load phase's memory pressure (the ballast), where reclaim actually runs.
        "mm.lru_gen" => vec![(Phase::Idle, b(true, false, false, true)), (Phase::Load, b(true, false, false, true))],
        _ => match group {
            "CPU" => vec![(Phase::Idle, b(false, false, true, true)), (Phase::Load, b(false, false, false, true))],
            "Scheduler" => vec![(Phase::Idle, b(false, false, false, true)), (Phase::Load, b(true, false, false, true))],
            "Memory" => vec![(Phase::Load, b(true, false, false, false))],
            "Storage" => vec![(Phase::Io, b(false, true, false, false))],
            _ => Vec::new(),
        },
    }
}

// ── signature store ─────────────────────────────────────────────────────────

#[derive(Clone, Debug, Default, PartialEq)]
pub struct Fingerprint { pub product: String, pub cpu: String, pub ram_mib: u64, pub bios: String }

impl Fingerprint {
    pub fn current() -> Fingerprint {
        let rd = |p: &str| std::fs::read_to_string(p).map(|s| s.trim().to_owned()).unwrap_or_default();
        // First processor block only (the model name is the same for every CPU; see cpuinfo_head).
        let cpu = crate::cpuinfo_head().lines().find_map(|l| l.strip_prefix("model name")?.split_once(':').map(|(_, v)| v.trim().to_owned())).unwrap_or_default();
        let ram_mib = rd("/proc/meminfo").lines().find_map(|l| l.strip_prefix("MemTotal:")?.trim().trim_end_matches("kB").trim().parse::<u64>().ok()).unwrap_or(0) / 1024;
        Fingerprint { product: format!("{} {}", rd("/sys/class/dmi/id/product_name"), rd("/sys/class/dmi/id/product_version")).trim().to_owned(),
                      cpu, ram_mib, bios: rd("/sys/class/dmi/id/bios_version") }
    }
    /// Same machine for the purpose of the signature (BIOS updates are kept, noted by records' dates).
    pub fn matches(&self, o: &Fingerprint) -> bool {
        // Calibration signatures can come from a JSON file: a huge RAM value
        // must not wrap through `as i64`, or panic on i64::MIN.abs() in debug.
        // Compare the absolute difference using unsigned arithmetic instead.
        self.product == o.product && self.cpu == o.cpu &&
            u128::from(self.ram_mib.abs_diff(o.ram_mib)) * 50 <= u128::from(self.ram_mib.max(1))
    }
    fn to_json(&self) -> Value { json!({"product": self.product, "cpu": self.cpu, "ram_mib": self.ram_mib, "bios": self.bios}) }
    fn from_json(v: &Value) -> Fingerprint {
        Fingerprint { product: v["product"].as_str().unwrap_or("").into(), cpu: v["cpu"].as_str().unwrap_or("").into(),
                      ram_mib: v["ram_mib"].as_u64().unwrap_or(0), bios: v["bios"].as_str().unwrap_or("").into() }
    }
}

#[derive(Clone, Debug, PartialEq)]
pub struct Rec { pub m: Measured, pub t: u64, pub kernel: String, pub bv: Option<u8> }

#[derive(Clone, Debug, Default, PartialEq)]
pub struct Slot { pub idle: Vec<Rec>, pub load: Vec<Rec>, pub unsafe_: bool }

#[derive(Clone, Debug, Default, PartialEq)]
pub struct Group { pub reference: String, pub values: BTreeMap<String, Slot> }

/// One measured run of a multi-knob design: which knobs were changed (all others at
/// their reference), and the effect per objective (log-ratio to the session's
/// reference runs, + = better; NaN = not measured). `t` = when the run ended,
/// `w` = its weight (disturbed runs count less), `bv` = benchmark version.
/// `src` = what the power objective was read from, `cx` = id of the measurement context
/// (power profile, firmware limits, fan, curve offsets: `Calibration::contexts`), `tc` = start
/// temperature minus the session's typical start in the same heat state (°C, NaN unknown),
/// `field` = a game session's frame times (FLM / MangoHud), not a benchmark run.
/// A pre-heated run carries the pseudo-knob ("ctx.heat", "hot") in its configuration.
#[derive(Clone, Debug, PartialEq, Default)]
pub struct Row { pub phase: Phase, pub sess: u64, pub pos: f64, pub t: u64, pub kernel: String, pub cfg: Cfg, pub y: [f64; 4], pub w: f64, pub bv: u8,
                 pub src: PowerSrc, pub cx: String, pub tc: f64, pub budget: Option<f64>, pub field: bool }

/// One phase's model: its space and rows, and one fit per objective (latency, throughput, power, memory).
pub struct PhaseFit { pub set: PhaseSet, pub fits: [Option<Arc<Fit>>; 4] }

/// Fits derived from the rows, per phase (built on first use, dropped when that phase's rows change).
#[derive(Default)]
pub struct ModelCache([RefCell<Option<Option<Arc<PhaseFit>>>>; 4]);
impl Clone for ModelCache { fn clone(&self) -> Self { ModelCache::default() } }
impl PartialEq for ModelCache { fn eq(&self, _: &Self) -> bool { true } }
impl std::fmt::Debug for ModelCache { fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result { f.write_str("ModelCache") } }

/// Design rows kept per phase (idle, load, io, dev), oldest dropped first. One shared cap used to
/// let a few long idle/load sessions push out every IO and DEV row - the storage suite and the
/// battery-only device runs are the rarest measurements in the log and the hardest to redo.
/// Field rows (game sessions) are bounded by their own record and never trimmed here.
/// Prediction checks kept (`Calibration::predcheck`).
const KEEP_PREDCHECK: usize = 200;
const PHASE_ROWS: [usize; 4] = [1100, 1100, 600, 300];

fn pidx(phase: Phase) -> usize { phase.idx() }

/// The rows `Calibration::trim_rows(cap)` keeps, as indices into `rows` in the order it leaves them
/// (oldest first, stable); None when it would change nothing (the rows stay in their order).
fn trimmed_rows(rows: &[Row], cap: [usize; 4]) -> Option<Vec<usize>> {
    let mut over = [0usize; 4];
    for r in rows.iter().filter(|r| !r.field) { over[pidx(r.phase)] += 1; }
    for (o, c) in over.iter_mut().zip(cap) { *o = o.saturating_sub(c); }
    if over.iter().all(|o| *o == 0) { return None; }
    let mut order: Vec<usize> = (0..rows.len()).collect();
    order.sort_by_key(|&i| rows[i].t);
    order.retain(|&i| {
        let r = &rows[i];
        let p = pidx(r.phase);
        if r.field || over[p] == 0 { return true; }
        over[p] -= 1;
        false
    });
    Some(order)
}

/// The signature for the file, borrowed: `meta` (every other field) with `keys` and `rows` written in
/// their sorted places, so the text equals serde_json's output for `Calibration::to_json`.
struct SignatureView<'a> { meta: &'a Map<String, Value>, cal: &'a Calibration, rows: Option<&'a [usize]> }
struct KeysView<'a>(&'a BTreeMap<String, Vec<Group>>);
struct GroupView<'a>(&'a Group);
struct SlotView<'a>(&'a Slot);
struct RecView<'a>(&'a Rec);
struct RowsView<'a> { rows: &'a [Row], pick: Option<&'a [usize]> }
struct RowView<'a>(&'a Row);
struct CfgView<'a>(&'a [(String, String)]);

impl serde::Serialize for SignatureView<'_> {
    fn serialize<S: serde::Serializer>(&self, s: S) -> Result<S::Ok, S::Error> {
        use serde::ser::SerializeMap;
        let mut m = s.serialize_map(Some(self.meta.len() + 2))?;
        let mut keys = false;
        let mut rows = false;
        for (k, v) in self.meta {
            if !keys && k.as_str() > "keys" { m.serialize_entry("keys", &KeysView(&self.cal.keys))?; keys = true; }
            if !rows && k.as_str() > "rows" { m.serialize_entry("rows", &RowsView { rows: &self.cal.rows, pick: self.rows })?; rows = true; }
            m.serialize_entry(k, v)?;
        }
        if !keys { m.serialize_entry("keys", &KeysView(&self.cal.keys))?; }
        if !rows { m.serialize_entry("rows", &RowsView { rows: &self.cal.rows, pick: self.rows })?; }
        m.end()
    }
}
impl serde::Serialize for KeysView<'_> {
    fn serialize<S: serde::Serializer>(&self, s: S) -> Result<S::Ok, S::Error> {
        s.collect_map(self.0.iter().map(|(key, groups)| (key, groups.iter().map(GroupView).collect::<Vec<_>>())))
    }
}
impl serde::Serialize for GroupView<'_> {
    fn serialize<S: serde::Serializer>(&self, s: S) -> Result<S::Ok, S::Error> {
        use serde::ser::SerializeMap;
        let mut m = s.serialize_map(Some(2))?;
        m.serialize_entry("reference", &self.0.reference)?;
        m.serialize_entry("values", &map_of(self.0.values.iter().map(|(v, slot)| (v, SlotView(slot)))))?;
        m.end()
    }
}
impl serde::Serialize for SlotView<'_> {
    fn serialize<S: serde::Serializer>(&self, s: S) -> Result<S::Ok, S::Error> {
        use serde::ser::SerializeMap;
        let mut m = s.serialize_map(Some(3))?;
        m.serialize_entry("idle", &self.0.idle.iter().map(RecView).collect::<Vec<_>>())?;
        m.serialize_entry("load", &self.0.load.iter().map(RecView).collect::<Vec<_>>())?;
        m.serialize_entry("unsafe", &self.0.unsafe_)?;
        m.end()
    }
}
impl serde::Serialize for RecView<'_> {
    fn serialize<S: serde::Serializer>(&self, s: S) -> Result<S::Ok, S::Error> {
        use serde::ser::SerializeMap;
        let r = self.0;
        let mut m = s.serialize_map(Some(7))?;
        m.serialize_entry("bv", &r.bv)?;
        m.serialize_entry("k", &r.kernel)?;
        m.serialize_entry("lat", &r.m.lat)?;
        m.serialize_entry("mem", &r.m.mem)?;
        m.serialize_entry("pwr", &r.m.pwr)?;
        m.serialize_entry("t", &r.t)?;
        m.serialize_entry("thr", &r.m.thr)?;
        m.end()
    }
}
impl serde::Serialize for RowsView<'_> {
    fn serialize<S: serde::Serializer>(&self, s: S) -> Result<S::Ok, S::Error> {
        match self.pick {
            Some(pick) => s.collect_seq(pick.iter().map(|&i| RowView(&self.rows[i]))),
            None => s.collect_seq(self.rows.iter().map(RowView)),
        }
    }
}
impl serde::Serialize for RowView<'_> {
    fn serialize<S: serde::Serializer>(&self, s: S) -> Result<S::Ok, S::Error> {
        use serde::ser::SerializeMap;
        let r = self.0;
        let tc = r.tc.is_finite() && r.tc != 0.0;
        let mut m = s.serialize_map(None)?;
        if let Some(b)=r.budget.filter(|b|b.is_finite()){m.serialize_entry("budget",&b)?;}
        m.serialize_entry("bv", &r.bv)?;
        m.serialize_entry("c", &CfgView(&r.cfg))?;
        if !r.cx.is_empty() { m.serialize_entry("cx", &r.cx)?; }
        if r.field { m.serialize_entry("fd", &true)?; }
        m.serialize_entry("k", &r.kernel)?;
        m.serialize_entry("p", &r.pos)?;
        m.serialize_entry("ph", &r.phase.idx())?;
        m.serialize_entry("ps", r.src.name())?;
        m.serialize_entry("s", &r.sess)?;
        m.serialize_entry("t", &r.t)?;
        if tc { m.serialize_entry("tc", &((r.tc * 10.0).round() / 10.0))?; }
        m.serialize_entry("w", &r.w)?;
        m.serialize_entry("y", &r.y)?;  // serde_json writes a non-finite f64 as null, like `num`
        m.end()
    }
}
impl serde::Serialize for CfgView<'_> {
    fn serialize<S: serde::Serializer>(&self, s: S) -> Result<S::Ok, S::Error> {
        s.collect_seq(self.0.iter().map(|(k, v)| [k, v]))
    }
}
/// A map from an iterator of entries (in its order).
fn map_of<K: serde::Serialize, V: serde::Serialize, I: Iterator<Item = (K, V)> + Clone>(it: I) -> impl serde::Serialize {
    struct M<I>(I);
    impl<K: serde::Serialize, V: serde::Serialize, I: Iterator<Item = (K, V)> + Clone> serde::Serialize for M<I> {
        fn serialize<S: serde::Serializer>(&self, s: S) -> Result<S::Ok, S::Error> { s.collect_map(self.0.clone()) }
    }
    M(it)
}

/// Fitted models kept between autotune runs. Every autotune run is its own process and the models
/// it reads depend on the rows only, never on the objective weights: before, each run - a goal, a
/// changed weight, a scene - refitted every phase from scratch (hyperparameter search, screening
/// fit, outlier reweighting: up to five factorisations and three leave-one-out sweeps per
/// objective), seconds per phase on a large signature. A kept build holds what that work found
/// (screening heredity, interaction order, per objective the hyperparameters, final weights and
/// leave-one-out statistics), bound to the exact model input by `model::input_hash`; a run with the
/// same input rebuilds each fit with one factorisation and gets the same fit. Any change of the
/// rows, references, kernel, power source or kept scales changes the input: the build is redone.
/// Per user (`~/.cache/centurion/fit-store.json`), bound to the machine fingerprint.
#[derive(Default)]
struct FitStore(RefCell<FitStoreState>);
#[derive(Default, Clone)]
struct FitStoreState {
    on: bool,
    file: Option<Vec<Value>>,
    /// Builds of this process to keep (phase index -> entry).
    fresh: BTreeMap<usize, Value>,
    /// Per phase: kept or built, and the time it took.
    log: BTreeMap<usize, (bool, f64)>,
}
impl Clone for FitStore { fn clone(&self) -> Self { FitStore(RefCell::new(self.0.borrow().clone())) } }
impl PartialEq for FitStore { fn eq(&self, _: &Self) -> bool { true } }
impl std::fmt::Debug for FitStore { fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result { f.write_str("FitStore") } }

/// A kept build of one phase (see `FitStore`).
fn store_entry(key: &str, phase: Phase, pf: &PhaseFit) -> Value {
    let fits: Vec<Value> = pf.fits.iter().map(|f| f.as_ref().map_or(Value::Null, |f| {
        let m = f.meta();
        json!({"h": bits(&m.hyper.to_vec()), "w": bits(&m.w), "p": bits(&m.wide), "s": bits(&[m.loo_rmse, m.loo_r2, m.cover90, m.var_scale, m.loso_r2, m.loso_cover]), "y": bits(&m.y)})
    })).collect();
    json!({"key": key, "phase": phase.name(), "order": pf.set.space.order, "heredity": bits(&pf.set.space.heredity),
           "screen": pf.set.screen.iter().map(|h| h.map_or(Value::Null, |h| bits(&h.to_vec()))).collect::<Vec<_>>(), "fits": fits})
}
fn cfg_json(cfg: &[(String, String)]) -> Value {
    Value::Array(cfg.iter().map(|(key, value)| json!([key, value])).collect())
}
fn cfgs_json(configs: &[Cfg]) -> Value {
    Value::Array(configs.iter().map(|cfg| cfg_json(cfg)).collect())
}
fn bits(v: &[f64]) -> Value { Value::Array(v.iter().map(|x| json!(x.to_bits())).collect()) }
fn unbits(v: &Value) -> Option<Vec<f64>> { v.as_array()?.iter().map(|x| x.as_u64().map(f64::from_bits)).collect() }
fn fit_store_path() -> Option<std::path::PathBuf> {
    let base = std::env::var_os("XDG_CACHE_HOME").map(std::path::PathBuf::from).filter(|p| p.is_absolute())
        .or_else(|| std::env::var_os("HOME").map(|h| std::path::PathBuf::from(h).join(".cache")))?;
    Some(base.join("centurion").join("fit-store.json"))
}
/// Key of the kept prior scales of one phase and objective. The power objective's noise depends on
/// what it was read from (the battery's slow, coarse reading scatters several times more than RAPL),
/// so a power model fitted on battery rows keeps its own scales ("idle2b"); RAPL keeps the old key.
fn hyp_key(phase: Phase, o: usize, src: Option<PowerSrc>) -> String {
    if o == 2 && src == Some(PowerSrc::Battery) && matches!(phase, Phase::Idle | Phase::Load) { format!("{}{o}b", phase.name()) } else { format!("{}{o}", phase.name()) }
}

/// The machine signature.
#[derive(Clone, Debug, Default, PartialEq)]
pub struct Calibration {
    pub fingerprint: Fingerprint,
    pub keys: BTreeMap<String, Vec<Group>>,
    /// Experiment log of the multi-knob designs, the reference each knob had, and
    /// combinations that caused an OOM kill.
    pub rows: Vec<Row>,
    pub refs: BTreeMap<String, String>,
    /// Reference of every knob per measurement context (context id -> key -> value): a session's rows
    /// mean "the knobs not listed were at this context's reference". `refs` holds the newest
    /// session's references and stands in for a context that has none recorded (older signatures).
    pub refs_cx: BTreeMap<String, BTreeMap<String, String>>,
    /// The context decisions are made for (autotune: the target context's id). The models are coded
    /// against its references (`model_ref`); None = `refs`.
    pub target_cx: RefCell<Option<String>>,
    pub unsafe_sets: Vec<Cfg>,
    /// Unsafe sets that are never dropped by the cap (`add_unsafe_set`): the machine froze or crashed
    /// while they ran (`stability::on_boot`). Each is also in `unsafe_sets`.
    pub unsafe_pinned: Vec<Cfg>,
    /// Configurations of the loaded runs the memory brake stopped (newest last, `KEEP_BRAKES`).
    pub brakes: Vec<Cfg>,
    /// Soft-unsafe combinations: the brake stopped the ballast twice under them (`note_brake`). Left
    /// out of the calibration's designs; autotune charges them a stability cost instead of forbidding them.
    pub soft_unsafe: Vec<Cfg>,
    /// Fitted prior scales per phase and objective ("idle0" .. "load3").
    pub hyp: BTreeMap<String, Vec<f64>>,
    /// Strategy of every design session per phase ("idle"/"load" -> "lean/base", "deep", ...),
    /// oldest first: progressive lean sessions pick what has not been done yet.
    pub strategies: BTreeMap<String, Vec<String>>,
    cache: ModelCache,
    /// Fitted models kept between processes (autotune only; see `FitStore`).
    fits: FitStore,
    /// The last session ran on battery (display only: every row carries its own power source).
    pub on_battery: bool,
    /// Legacy battery power objectives discarded during migration, until an idle battery refresh.
    pub masked_battery_power_rows: u64,
    /// Measurement contexts by id (power profile, AC/battery, firmware limits, fan, CPU curve, scene).
    pub contexts: BTreeMap<String, Value>,
    /// Reference value of every context dimension per phase ("load" -> "ctx.profile" -> "performance"),
    /// fixed when the phase first saw the dimension take a second value (`pin_ctx_refs`).
    pub ctx_ref: BTreeMap<String, BTreeMap<String, String>>,
    /// Preferred power source for the idle/load power models (autotune sets it per goal).
    pub pwr_pref: std::cell::Cell<Option<PowerSrc>>,
    /// Context mixture decisions are read in (autotune sets it: the goal's context, heat share).
    pub target: RefCell<Vec<(f64, Cfg)>>,
    /// Measured CPU-to-GPU power coupling (`centurion-calibrate --gpu-coupling`).
    pub coupling: Option<Value>,
    /// What Wi-Fi power save does to the way to the gateway (`centurion-calibrate --wifi-probe`).
    pub wifi: Option<Value>,
    /// The same for the adapter's own sleep switches (`WIFI_KEYS`), by key.
    pub wifi_rows: Map<String, Value>,
    /// Reference levels of the last sessions (watts of the reference runs: "game_w", "pkg_w", "idle_w").
    pub ref_w: BTreeMap<String, f64>,
    /// Whole-preset A/B checks (`centurion-calibrate --verify`), newest last.
    pub verify: Vec<Value>,
    /// Imported game sessions (`centurion-calibrate --field`): {game, start, cfg, med, tail, pacing, n}.
    pub field_sessions: Vec<Value>,
    /// Quality record of every design session (phase, runs, reference-run noise per objective,
    /// disturbed runs, unwritable values, interruptions), newest last.
    pub quality: Vec<Value>,
    /// Reference-run level of every design session, newest last (`note_baseline`):
    /// {"t", "sess", "phase", "cx", "src", "m": {metric: [median, robust sd or null]}}. The effects are
    /// relative to each session's own reference, so a drift of the machine itself shows only here.
    pub baselines: Vec<Value>,
    /// Predicted vs observed of every confirmation and verify check, newest last (`note_predcheck`):
    /// {"t", "src": "confirm"|"verify", "phase", "goal", "mu", "sd", "obs"}; `sd` is the whole
    /// tolerance scale (prediction sd and measurement noise combined).
    pub predcheck: Vec<Value>,
    /// The file held idle/load data of an older benchmark set, which was dropped on reading.
    pub migrated: bool,
    /// Environments the sessions ran in (`env_current`): hash -> {bios, microcode, kernel_release, cmdline, ram_speed}.
    pub envs: BTreeMap<String, Value>,
    /// Bytes the storage suite wrote per day (UTC day number), the last `KEEP_IO_DAYS` days: the
    /// daily write budget (`centurion-calibrate --io-budget`) protects the drive's endurance.
    pub io_days: BTreeMap<u64, u64>,
    /// Session -> environment hash (an environment is fixed for a session; rows find theirs by `sess`).
    pub sess_env: BTreeMap<u64, String>,
    /// Why a design row counts less than a full run: (session, row time) -> each cause and the factor it
    /// took ("busy", "irq", "display", ...). The row holds only their product. A weakened row without an
    /// entry is from before the causes were kept: unknown. What a cause counts is judged when a row is read
    /// (`Calibration::run_weight`), so a rule that proves wrong costs no measurement.
    pub row_why: BTreeMap<(u64, u64), BTreeMap<String, f64>>,
    /// Segment of a design row inside its session: (session, row time) -> 1, 2, ... (no entry = 0, the first).
    /// The internal panel went off or on between two segments; the model gives each its own offset.
    pub row_seg: BTreeMap<(u64, u64), u32>,
    /// Settings that new sessions leave out, with why (`calibrate/park.rs`): `{"by": "data"|"user", "t",
    /// "kernel", ..}`; a record by data also holds the benchmark set of each phase it was judged on (`bv`).
    /// Their rows stay, and autotune goes on using them.
    pub parked: BTreeMap<String, Value>,
    /// Settings the user took back, and when: only sessions after that can leave them out by data again.
    pub unparked: BTreeMap<String, u64>,
    /// Current kernel (major.minor) and time used to weight records.
    pub kernel: String,
    pub now: u64,
    /// Current environment hash (set on loading, like `kernel`; empty = unknown, weight 1).
    pub env: String,
}

/// Boot parameters that change what a knob does (security mitigations, CPU frequency driver, preemption).
const ENV_CMDLINE: [&str; 4] = ["mitigations=", "amd_pstate=", "intel_pstate=", "preempt="];

/// The machine's environment beyond the kernel version: BIOS, CPU microcode, kernel release, the
/// boot parameters of `ENV_CMDLINE`, RAM speed (empty where no source exists). Returns (hash, record).
pub fn env_current() -> (String, Value) {
    let rd = |p: &str| std::fs::read_to_string(p).map(|s| s.trim().to_owned()).unwrap_or_default();
    let microcode = crate::cpuinfo_head().lines().find_map(|l| l.strip_prefix("microcode")?.split_once(':').map(|(_, v)| v.trim().to_owned())).unwrap_or_default();
    let raw = rd("/proc/cmdline");
    let cmdline: Vec<&str> = raw.split_whitespace().filter(|t| ENV_CMDLINE.iter().any(|p| t.starts_with(p))).collect();
    env_record(&rd("/sys/class/dmi/id/bios_version"), &microcode, &rd("/proc/sys/kernel/osrelease"), &cmdline.join(" "), "")
}

fn env_record(bios: &str, microcode: &str, kernel_release: &str, cmdline: &str, ram_speed: &str) -> (String, Value) {
    let v = json!({"bios": bios, "microcode": microcode, "kernel_release": kernel_release, "cmdline": cmdline, "ram_speed": ram_speed});
    // FNV-1a over the record: short, stable across runs and builds.
    let h = v.to_string().bytes().fold(0xcbf2_9ce4_8422_2325u64, |h, b| (h ^ b as u64).wrapping_mul(0x100_0000_01b3));
    (format!("{:08x}", h >> 32), v)
}

/// How much a row from environment `row` counts in environment `cur`: another BIOS or microcode x0.85
/// (`OTHER_FIRMWARE`),
/// another `mitigations=` or `preempt=` x0.5 (on top of the kernel rule). Unknown on either side: 1.
pub fn env_weight(cur: &Value, row: &Value) -> f64 {
    if !cur.is_object() || !row.is_object() { return 1.0; }
    let param = |v: &Value, p: &str| v["cmdline"].as_str().unwrap_or("").split_whitespace().find(|t| t.starts_with(p)).map(str::to_owned);
    let mut w = 1.0;
    if cur["bios"] != row["bios"] || cur["microcode"] != row["microcode"] { w *= OTHER_FIRMWARE; }
    if param(cur, "mitigations=") != param(row, "mitigations=") || param(cur, "preempt=") != param(row, "preempt=") { w *= 0.5; }
    w
}

fn neg(m: Measured) -> Measured {
    let n = |x: Option<f64>| x.map(|v| -v);
    Measured { lat: n(m.lat), thr: n(m.thr), pwr: n(m.pwr), mem: n(m.mem), ..m }
}

/// Objective names in row order (`Row::y`).
pub const OBJECTIVES: [&str; 4] = ["latency", "throughput", "power", "memory"];

/// Objectives whose fit predicts a left-out session no better than that session's average would.
pub fn unpredicted(fits: &[Option<Arc<Fit>>; 4]) -> Vec<&'static str> {
    OBJECTIVES.into_iter().zip(fits).filter(|(_, f)| f.as_ref().is_some_and(|f| f.loso_r2 <= 0.0)).map(|(n, _)| n).collect()
}

fn major_minor(k: &str) -> String { k.split(['.', '-']).take(2).collect::<Vec<_>>().join(".") }

/// Recency- and kernel-weighted mean of the last records.
pub fn aggregate(recs: &[Rec], now: u64, kernel: &str) -> Option<Measured> {
    let recs = &recs[recs.len().saturating_sub(KEEP)..];
    let mm = major_minor(kernel);
    let w: Vec<f64> = recs.iter().map(|r| {
        let age = now.saturating_sub(r.t) as f64 / 86_400.0;
        0.5f64.powf(age / HALF_LIFE_DAYS) * if kernel.is_empty() || major_minor(&r.kernel) == mm { 1.0 } else { OTHER_KERNEL }
    }).collect();
    let field = |i: usize| {
        let (mut s, mut ws) = (0.0, 0.0);
        for (r, wt) in recs.iter().zip(&w) { if let Some(x) = r.m.objectives()[i] { s += x * wt; ws += wt; } }
        ((ws > 0.0).then_some(s / ws), ws)
    };
    let f: [(Option<f64>, f64); 4] = std::array::from_fn(field);
    (w.iter().sum::<f64>() > 0.0).then(|| Measured { n: w.iter().sum(), ..Measured::of(f.map(|x| x.0), f.map(|x| x.1)) })
}

/// One objective's idle and load measurements as one (effect, evidence), each phase with its own
/// evidence. Mixed into an estimate (weight n / (n + `ESTIMATE_RUNS`)) the pair gives what mixing each
/// phase first and blending by `load` afterwards gives: a phase measured once does not take the say
/// of one measured thirty times. Without evidence in either phase: the plain blend.
fn blend_phases(idle: (f64, f64), load_m: (f64, f64), load: f64) -> (Option<f64>, f64) {
    const K: f64 = ESTIMATE_RUNS;
    let say = |share: f64, n: f64| share * n.max(0.0) / (n.max(0.0) + K);
    let (a, b) = (say(1.0 - load, idle.1), say(load, load_m.1));
    let s = a + b;
    if s <= 0.0 { return (Some((1.0 - load) * idle.0 + load * load_m.0), 0.0); }
    (Some((a * idle.0 + b * load_m.0) / s), K * s / (1.0 - s))
}

impl Calibration {
    fn group(&self, key: &str, reference: &str) -> Option<&Group> {
        let gs = self.keys.get(key)?;
        gs.iter().find(|g| g.reference == reference)
            .or_else(|| gs.iter().max_by_key(|g| g.values.values().map(|s| s.idle.len() + s.load.len()).sum::<usize>()))
    }
    fn agg(&self, s: &Slot, phase: Phase) -> Option<Measured> {
        let recs = match phase { Phase::Idle => &s.idle, Phase::Load => &s.load, Phase::Io | Phase::Dev => return None };
        let active = self.active_bv(phase);
        // Legacy OAT has no protocol tag. Retain its existing standard-only
        // fallback; never use it as evidence for an experimental protocol.
        let compatible: Vec<_> = recs.iter().filter(|r| r.bv.map_or(active == standard_bv(phase),
            |bv| protocol_compatible(phase, bv, false, active))).cloned().collect();
        aggregate(&compatible, self.age_ref(phase), &self.kernel)
    }
    /// Effects of `value` relative to `reference` in one phase (re-based through the stored reference).
    pub fn get_phase(&self, key: &str, reference: &str, value: &str, phase: Phase) -> Option<Measured> {
        if value == reference { return None; }
        if let Some(m) = self.model_effect(key, reference, value, phase) { return Some(m); }
        let g = self.group(key, reference)?;
        let at = |v: &str| g.values.get(v).and_then(|s| self.agg(s, phase));
        if g.reference == reference { return at(value); }
        let b = at(reference)?;
        if value == g.reference { return Some(neg(b)); }
        let a = at(value)?;
        let (x, y) = (a.objectives(), b.objectives());
        Some(Measured { n: a.n.min(b.n), ..Measured::of(std::array::from_fn(|i| Some(x[i]? - y[i]?)), std::array::from_fn(|i| a.ns[i].min(b.ns[i]))) })
    }
    /// The phases blended for a goal: idle and load by `b.load` (a phase without data leaves
    /// the other in full); a knob of the IO phase is measured there only and its effects are
    /// scaled by the storage weight `b.io`, as the joint model weighs that phase's objectives.
    pub fn get(&self, key: &str, reference: &str, value: &str, b: Blend) -> Option<Measured> {
        if dev_key(key) {
            return self.get_phase(key, reference, value, Phase::Dev).map(|m| Measured { lat: m.lat.map(|v| v * b.io), ..m });
        }
        if io_key(key) {
            if let Some(m) = self.get_phase(key, reference, value, Phase::Io) {
                let sc = |x: Option<f64>| x.map(|v| v * b.io);
                return Some(Measured { lat: sc(m.lat), thr: sc(m.thr), pwr: sc(m.pwr), mem: sc(m.mem), ..m });
            }
        }
        let load = b.load;
        let (i, l) = (self.get_phase(key, reference, value, Phase::Idle), self.get_phase(key, reference, value, Phase::Load));
        match (i, l) {
            (None, None) => None,
            (Some(a), None) => Some(a),
            (None, Some(b)) => Some(b),
            (Some(a), Some(b)) => {
                let (x, y) = (a.objectives(), b.objectives());
                let c: [(Option<f64>, f64); 4] = std::array::from_fn(|o| match (x[o], y[o]) {
                    (Some(p), Some(q)) => blend_phases((p, a.ns[o]), (q, b.ns[o]), load),
                    (p, None) => (p, a.ns[o]),
                    (None, q) => (q, b.ns[o]),
                });
                Some(Measured::of(c.map(|v| v.0), c.map(|v| v.1)))
            }
        }
    }
    pub fn new(fingerprint: Fingerprint) -> Calibration { Calibration { fingerprint, ..Default::default() } }
    // ── experiment log and joint model ──
    fn ref_of(&self, key: &str) -> Option<String> {
        self.refs.get(key).cloned().or_else(|| self.group(key, "").map(|g| g.reference.clone()))
    }
    /// A knob's reference in one measurement context: what the rows of that context's sessions mean by
    /// "left alone". A context without a record of its own has the signature-wide one (`refs`).
    pub fn ref_for(&self, key: &str, cx: &str) -> Option<String> {
        self.refs_cx.get(cx).and_then(|m| m.get(key)).cloned().or_else(|| self.ref_of(key))
    }
    /// The reference the models code a knob against: the target context's (`target_cx`), else `refs`.
    /// Effects are asked for and decided relative to it.
    pub fn model_ref(&self, key: &str) -> Option<String> {
        match self.target_cx.borrow().as_deref() { Some(cx) => self.ref_for(key, cx), None => self.ref_of(key) }
    }
    /// Sets the context decisions are made for (drops the fits when it changes: the coding follows it).
    pub fn set_target_cx(&self, cx: Option<String>) {
        if *self.target_cx.borrow() == cx { return; }
        *self.target_cx.borrow_mut() = cx;
        for c in &self.cache.0 { *c.borrow_mut() = None; }
    }
    /// Id of a context description (as `add_context` stores it).
    pub fn context_id(desc: &Value) -> String { format!("c{:08x}", model::fnv(desc.to_string().as_bytes()) & 0xFFFF_FFFF) }
    /// A session in context `cx` measured `key` against `r`. Within the same context a moved reference
    /// (another kernel default) re-codes that context's rows (`rebase_key`); another context simply has
    /// its own reference - its rows keep theirs and are read against it (`pre_rows`). Before the first
    /// per-context record, every context the rows know is given the signature-wide reference they were
    /// coded against. Returns the context's previous reference when it moved.
    pub fn set_reference(&mut self, key: &str, cx: &str, r: &str) -> Option<String> {
        if let Some(old) = self.refs.get(key).cloned() {
            let ids: BTreeSet<String> = self.rows.iter().filter(|x| !x.field).map(|x| x.cx.clone()).collect();
            for id in ids { self.refs_cx.entry(id).or_default().entry(key.to_owned()).or_insert_with(|| old.clone()); }
        }
        let own = self.refs_cx.get(cx).and_then(|m| m.get(key)).cloned();
        let moved = own.filter(|o| o != r);
        if let Some(o) = &moved { self.rebase_key(key, cx, o, r); }
        self.refs_cx.entry(cx.to_owned()).or_default().insert(key.to_owned(), r.to_owned());
        self.refs.insert(key.to_owned(), r.to_owned());
        self.invalidate();
        moved
    }
    /// Context dimensions a context description contributes as pseudo-knobs.
    pub fn ctx_dims(desc: &Value) -> Vec<(String, String)> {
        let mut out = Vec::new();
        if let Some(p) = desc["profile"].as_str().filter(|p| !p.is_empty()) { out.push(("ctx.profile".to_owned(), p.to_owned())); }
        if let Some(p) = desc["power"].as_str().filter(|p| !p.is_empty()) { out.push(("ctx.power".to_owned(), p.to_owned())); }
        // Firmware limits, fan mode and CPU curve together: they move the same thing (how much power
        // and heat the CPU may turn into clock), and a separate pseudo-knob each would spread a few
        // sessions over many interaction terms.
        // GPU limits (cTGP, Dynamic Boost) do not change what a CPU knob does, and they are only readable
        // while the dGPU is on: they stay out of the id (the budget credit reads them from the description).
        // ppt_cpu_cl was recorded later: kept out of the id (earlier sessions keep theirs) and given its
        // own dimension; a session without it is unknown there, i.e. counts as the reference.
        let cpu_lim: Map<String, Value> = desc["limits"].as_object().map(|m| m.iter().filter(|(k, _)| !k.starts_with("gpu_nv_") && *k != "ppt_cpu_cl").map(|(k, v)| (k.clone(), v.clone())).collect()).unwrap_or_default();
        let mut lim = json!({"limits": cpu_lim, "fan": desc["fan"], "co": desc["co"]});
        // A USB-C charger caps the CPU like a lower limit does (only present then: the barrel adapter's
        // contexts keep the ids earlier sessions were recorded under).
        if let Some(a) = desc["adapter"].as_str() { lim["adapter"] = json!(a); }
        if !(desc["limits"].is_null() && desc["fan"].is_null() && desc["co"].is_null() && desc["adapter"].is_null()) {
            out.push(("ctx.limits".to_owned(), format!("L{:06x}", crate::model::fnv(lim.to_string().as_bytes()) & 0xFF_FFFF)));
        }
        if let Some(cl) = desc["limits"]["ppt_cpu_cl"].as_i64() { out.push(("ctx.cl".to_owned(), cl.to_string())); }
        out
    }
    /// Per context dimension of one phase: the reference value when the phase's rows saw more than one
    /// value. Rows of an unknown context count as the reference. The reference is the one fixed for the
    /// phase (`ctx_ref`) while any row still has it; else (first time, or its rows are gone) the value
    /// with the most rows. It used to be the most rows every time: a session in another context could
    /// move it, and with it the coding of every row of the phase.
    fn ctx_refs(&self, phase: Phase) -> BTreeMap<String, String> {
        let mut cnt: BTreeMap<String, BTreeMap<String, usize>> = BTreeMap::new();
        let active = self.active_bv(phase);
        for r in self.rows.iter().filter(|r| r.phase == phase && protocol_compatible(phase, r.bv, r.field, active)) {
            let Some(d) = self.contexts.get(&r.cx) else { continue };
            for (k, v) in Self::ctx_dims(d) { *cnt.entry(k).or_default().entry(v).or_default() += 1; }
        }
        let kept = self.ctx_ref.get(phase.name());
        cnt.into_iter().filter(|(_, m)| m.len() >= 2).filter_map(|(k, m)| {
            if let Some(v) = kept.and_then(|x| x.get(&k)).filter(|v| m.get(*v).is_some_and(|n| *n > 0)) { return Some((k, v.clone())); }
            m.into_iter().max_by(|a, b| a.1.cmp(&b.1).then(b.0.cmp(&a.0))).map(|(v, _)| (k, v))
        }).collect()
    }
    /// Fixes the context references the phases use now (`ctx_refs`), so later sessions do not move them.
    fn pin_ctx_refs(&mut self) {
        for ph in Phase::ALL {
            let r = self.ctx_refs(ph);
            if r.is_empty() { continue; }
            self.ctx_ref.entry(ph.name().to_owned()).or_default().extend(r);
        }
    }
    /// The context pseudo-knobs of one row (dimensions at their reference are left out).
    fn row_ctx(&self, r: &Row, refs: &BTreeMap<String, String>) -> Cfg {
        let Some(d) = self.contexts.get(&r.cx) else { return Vec::new() };
        Self::ctx_dims(d).into_iter().filter(|(k, v)| refs.get(k).is_some_and(|rv| rv != v)).collect()
    }
    /// The power source the phase's power model uses: the preferred one when it has enough rows,
    /// else the one that has rows. Never both (see `PowerSrc`). None = no power rows / not a
    /// source-dependent phase.
    pub fn pwr_source(&self, phase: Phase) -> Option<PowerSrc> {
        if !matches!(phase, Phase::Idle | Phase::Load) { return None; }
        let active = self.active_bv(phase);
        let n = |s: PowerSrc| self.rows.iter().filter(|r| r.phase == phase && r.src == s && !r.y[2].is_nan()
            && protocol_compatible(phase, r.bv, r.field, active)).count();
        let pref = self.pwr_pref.get().unwrap_or(PowerSrc::Rapl);
        let other = if pref == PowerSrc::Rapl { PowerSrc::Battery } else { PowerSrc::Rapl };
        let (np, no) = (n(pref), n(other));
        if np >= MIN_PWR_ROWS || (np > 0 && no == 0) { Some(pref) } else if no > 0 { Some(other) } else if np > 0 { Some(pref) } else { None }
    }
    /// A context's pseudo-knobs in one phase (dimensions at the phase's reference left out): the
    /// context a decision is read in.
    pub fn ctx_cfg(&self, phase: Phase, cx: &str) -> Cfg {
        let refs = self.ctx_refs(phase);
        let Some(d) = self.contexts.get(cx) else { return Vec::new() };
        Self::ctx_dims(d).into_iter().filter(|(k, v)| refs.get(k).is_some_and(|rv| rv != v)).collect()
    }
    /// The same for a context description that may never have been measured: only dimension
    /// values some phase's rows were measured in are kept (an unmeasured value says nothing).
    pub fn ctx_cfg_for(&self, phase: Phase, desc: &Value) -> Cfg {
        let refs = self.ctx_refs(phase);
        let active = self.active_bv(phase);
        let seen = |k: &str, v: &str| self.rows.iter().filter(|r| r.phase == phase && protocol_compatible(phase, r.bv, r.field, active))
            .any(|r| self.contexts.get(&r.cx).is_some_and(|d| Self::ctx_dims(d).iter().any(|(a, b)| a == k && b == v)));
        Self::ctx_dims(desc).into_iter().filter(|(k, v)| refs.get(k).is_some_and(|rv| rv != v) && seen(k, v)).collect()
    }
    /// Sets the preferred power source (drops the cached fits it changes).
    pub fn set_power_pref(&self, src: PowerSrc) {
        if self.pwr_pref.get() == Some(src) { return; }
        let before: Vec<Option<PowerSrc>> = [Phase::Idle, Phase::Load].iter().map(|p| self.pwr_source(*p)).collect();
        self.pwr_pref.set(Some(src));
        for (i, p) in [Phase::Idle, Phase::Load].iter().enumerate() {
            if self.pwr_source(*p) != before[i] { *self.cache.0[pidx(*p)].borrow_mut() = None; }
        }
    }
    /// Reference value of a knob or context pseudo-knob in one phase.
    fn ref_in(&self, key: &str, ctx: &BTreeMap<String, String>) -> Option<String> {
        if key == "ctx.heat" { return Some("cool".into()); }
        if crate::model::is_ctx(key) { return ctx.get(key).cloned(); }
        self.model_ref(key)
    }
    /// Rows of one phase as model input: weights carry recency and kernel age; the one-at-a-time
    /// records join as single-knob rows worth half their evidence.
    /// Every knob belongs to one phase family (IO, DEV, IDLE/LOAD): a row that changed a knob of
    /// another family is left out, so no two models share a knob. The power objective comes from
    /// one power source only (`pwr_source`). Context pseudo-knobs are added where the phase's rows
    /// were measured in more than one context. Field rows (game sessions) keep only the knobs the
    /// phase's designed runs know, their weight scaled by the share they keep.
    /// The benchmark set a phase's model is built for. Taken from the rows (the newest designed
    /// session), never from this process's environment: the calibration runs as root without the
    /// user's variables, autotune runs in the GUI's, and an experimental flag set in only one of
    /// them must not drop or down-weight every row of the other. Anything other than the
    /// experimental variant keeps the established set.
    fn active_bv(&self, phase: Phase) -> u8 {
        let cur = standard_bv(phase);
        let newest = self.rows.iter().filter(|r| r.phase == phase && !r.field
            && (known_protocol(phase, r.bv) || r.bv < cur)).max_by_key(|r| (r.sess, r.t)).map(|r| r.bv);
        if let Some(bv) = newest { return if known_protocol(phase, bv) { bv } else { cur }; }
        // A signature that only has versioned OAT records still has a
        // recorded protocol, independent of the reader's environment.
        if matches!(phase, Phase::Idle | Phase::Load) {
            return self.keys.values().flatten().flat_map(|g| g.values.values())
                .flat_map(|s| if phase == Phase::Idle { &s.idle } else { &s.load })
                .filter_map(|r| r.bv.filter(|bv| known_protocol(phase, *bv)).map(|bv| (r.t, bv)))
                .max_by_key(|(t, _)| *t).map_or(cur, |(_, bv)| bv);
        }
        cur
    }

    /// The model consumer uses recorded evidence, not the GUI's environment.
    pub fn model_bench_version(&self, phase: Phase) -> u8 { self.active_bv(phase) }

    fn protocol_key(&self, phase: Phase, key: String) -> String {
        let bv = self.active_bv(phase);
        // Preserve existing standard-only signatures. Mixed histories get
        // protocol-local scales rather than sharing an older mixed fit prior.
        if bv != standard_bv(phase) || self.rows.iter().any(|r| r.phase == phase && !r.field && r.bv > standard_bv(phase))
            || self.hyp.keys().any(|k| k.starts_with(phase.name()) && k.contains("@bv")) {
            format!("{key}@bv{bv}")
        } else { key }
    }
    fn pre_rows(&self, phase: Phase) -> Vec<model::Row> {
        let active = self.active_bv(phase);
        let ctx = self.ctx_refs(phase);
        let src = self.pwr_source(phase);
        let age_ref = self.age_ref(phase);
        let designed: BTreeSet<&str> = self.rows.iter().filter(|r| r.phase == phase && !r.field && protocol_compatible(r.phase, r.bv, r.field, active))
            .flat_map(|r| r.cfg.iter().map(|(k, _)| k.as_str())).collect();
        // Per-context references: a row of a context whose reference of a knob is not the model's had
        // that knob at its own reference, a level of its own here; a row that set it to the model's
        // reference left it alone in the model's coding (`rebase_key`, read-only and per context).
        let mrefs: Vec<(&str, String)> = designed.iter().filter(|k| !crate::model::is_ctx(k) && same_family(phase, k))
            .filter_map(|k| Some((*k, self.model_ref(k)?))).collect();
        let mut out: Vec<model::Row> = Vec::new();
        for r in self.rows.iter().filter(|r| r.phase == phase && protocol_compatible(r.phase, r.bv, r.field, active)) {
            if r.cfg.iter().any(|(k, _)| !same_family(phase, k)) { continue; }
            let age = age_ref.saturating_sub(r.t) as f64 / 86_400.0;
            let k = self.kernel_say(&r.kernel) * self.row_env_weight(r.sess);
            let b = if r.bv == active || r.field { 1.0 } else { 0.6 };
            let mut cfg = r.cfg.clone();
            if !r.field {
                for (key, mr) in &mrefs {
                    let Some(own) = self.ref_for(key, &r.cx).filter(|o| o != mr) else { continue };
                    match cfg.iter().position(|(k, _)| k == key) {
                        Some(i) => if cfg[i].1 == *mr { cfg.remove(i); },
                        None => cfg.push((key.to_string(), own)),
                    }
                }
            }
            let mut w = self.run_weight(r) * 0.5f64.powf(age / HALF_LIFE_DAYS) * k * b;
            if r.field {
                let n = cfg.len().max(1);
                cfg.retain(|(k, _)| designed.contains(k.as_str()));
                if cfg.is_empty() && n > 0 && !r.cfg.is_empty() { continue; }
                w *= cfg.len().max(1) as f64 / n as f64;
            }
            cfg.extend(self.row_ctx(r, &ctx));
            let mut y = r.y;
            if let Some(s) = src { if r.src != s { y[2] = f64::NAN; } }
            if y.iter().all(|v| v.is_nan()) { continue; }
            out.push(model::Row { cfg, y, w, sess: model::segment_id(r.sess, self.segment_of(r)), pos: r.pos, t: r.t as f64, tc: if r.tc.is_finite() { r.tc } else { 0.0 }, budget: r.budget.unwrap_or(0.0) });
        }
        for (key, gs) in &self.keys {
            if matches!(phase, Phase::Io | Phase::Dev) || io_key(key) || dev_key(key) { continue; }
            let Some(reference) = self.ref_of(key) else { continue };
            let Some(g) = gs.iter().find(|g| g.reference == reference) else { continue };
            for (value, slot) in &g.values {
                if slot.unsafe_ { continue; }
                let Some(m) = self.agg(slot, phase) else { continue };
                let nan = |x: Option<f64>| x.unwrap_or(f64::NAN);
                out.push(model::Row { cfg: vec![(key.clone(), value.clone())], y: [nan(m.lat), nan(m.thr), nan(m.pwr), nan(m.mem)],
                                      w: (m.n * 0.5).clamp(0.05, 3.0), sess: 0, pos: 0.5, t: 0.0, tc: 0.0, budget: 0.0 });
            }
        }
        out
    }
    /// Key of the kept screening hyperparameters of one objective ("idleh0" .. "loadh3"; the power
    /// objective's own on battery, like `hyp_key`).
    fn screen_key(&self, phase: Phase, o: usize) -> String {
        let b = o == 2 && self.pwr_source(phase) == Some(PowerSrc::Battery) && matches!(phase, Phase::Idle | Phase::Load);
        self.protocol_key(phase, format!("{}h{o}{}", phase.name(), if b { "b" } else { "" }))
    }
    /// The single screening key of signatures written before the screening went per objective (it
    /// fitted the sum of the objectives): only a starting point for each objective's own search.
    fn legacy_screen_key(&self, phase: Phase) -> String {
        self.protocol_key(phase, format!("{}h{}", phase.name(), if self.pwr_source(phase) == Some(PowerSrc::Battery) && matches!(phase, Phase::Idle | Phase::Load) { "b" } else { "" }))
    }
    /// Starting screening hyperparameters per objective and their search passes: an objective's own
    /// kept ones are used as they are (`passes` None) or searched `passes` times; the legacy summed
    /// ones only start a search (at least one pass); none at all: one pass from the default start.
    /// The third value tells which objectives started from the legacy key.
    fn screen_inits(&self, phase: Phase, passes: Option<usize>) -> (model::Screen, [usize; 4], [bool; 4]) {
        let legacy = self.hyp.get(&self.legacy_screen_key(phase)).and_then(|v| Hyper::from_slice(v));
        let (mut init, mut ps, mut old) = ([None; 4], [1usize; 4], [false; 4]);
        for o in 0..4 {
            match self.hyp.get(&self.screen_key(phase, o)).and_then(|v| Hyper::from_slice(v)) {
                Some(h) => { init[o] = Some(h); ps[o] = passes.unwrap_or(0); }
                None => { init[o] = legacy; old[o] = legacy.is_some(); ps[o] = passes.unwrap_or(1).max(1); }
            }
        }
        (init, ps, old)
    }
    fn build_set(&self, phase: Phase) -> Option<PhaseSet> { self.build_set_with(phase, None) }
    /// `passes`: None = kept screening hyperparameters as they are (a search only where none are kept).
    fn build_set_with(&self, phase: Phase, passes: Option<usize>) -> Option<PhaseSet> {
        let (factors, rows) = self.set_input(phase)?;
        let (init, ps, _) = self.screen_inits(phase, passes);
        PhaseSet::build_screened(factors, rows, None, init, ps)
    }
    /// The phase model's input: its factors and the rows that change only them.
    fn set_input(&self, phase: Phase) -> Option<(Vec<Factor>, Vec<model::Row>)> {
        let rows = self.pre_rows(phase);
        let ctx = self.ctx_refs(phase);
        let mut vals: BTreeMap<String, BTreeSet<String>> = BTreeMap::new();
        for r in &rows { for (k, v) in &r.cfg { vals.entry(k.clone()).or_default().insert(v.clone()); } }
        let factors: Vec<Factor> = vals.into_iter().filter_map(|(key, vs)| {
            let reference = self.ref_in(&key, &ctx)?;
            let values: Vec<String> = vs.into_iter().filter(|v| *v != reference).collect();
            (!values.is_empty()).then_some(Factor { key, reference, values })
        }).collect();
        let keep: BTreeSet<&str> = factors.iter().map(|f| f.key.as_str()).collect();
        let rows: Vec<model::Row> = rows.into_iter().filter(|r| r.cfg.iter().all(|(k, _)| keep.contains(k.as_str()))).collect();
        Some((factors, rows))
    }
    /// Kept prior scales of one phase/objective.
    /// Kept prior scales of one phase/objective, for the power source the phase's power model uses now
    /// (they were shared by both sources: a battery-fitted power model ran on RAPL's noise level).
    pub fn hyper(&self, phase: Phase, o: usize) -> Option<Hyper> { self.hyp.get(&self.protocol_key(phase, hyp_key(phase, o, self.pwr_source(phase)))).and_then(|v| Hyper::from_slice(v)) }
    /// `passes`: None = kept hyperparameters as they are (a search only where none are kept).
    fn build_phase(&self, phase: Phase, passes: Option<usize>) -> Option<PhaseFit> {
        let set = self.build_set_with(phase, passes)?;
        let fits = std::array::from_fn(|o| {
            let init = self.hyper(phase, o);
            set.fit_obj(o, init, passes.unwrap_or(if init.is_some() { 0 } else { 1 }))
        });
        Some(PhaseFit { set, fits })
    }
    /// The phase's model (cached until its rows change).
    pub fn phase_fit(&self, phase: Phase) -> Option<Arc<PhaseFit>> {
        let cell = &self.cache.0[pidx(phase)];
        if let Some(v) = cell.borrow().as_ref() { return v.clone(); }
        let v = if self.fits.0.borrow().on { self.stored_phase(phase) } else { self.build_phase(phase, None) }.map(Arc::new);
        *cell.borrow_mut() = Some(v.clone());
        v
    }
    /// Turns the kept fitted models on for this process (autotune: it reads the models and never
    /// changes the rows; a calibration changes them after every batch and does not use the store).
    pub fn use_fit_store(&self) { self.fits.0.borrow_mut().on = true; }
    /// The phase's model from a kept build of the same input, else built and kept.
    fn stored_phase(&self, phase: Phase) -> Option<PhaseFit> {
        let t0 = std::time::Instant::now();
        let (factors, rows, inits, key) = self.store_input(phase)?;
        let (screen_init, screen_passes, _) = self.screen_inits(phase, None);
        let entry = {
            let mut st = self.fits.0.borrow_mut();
            if st.file.is_none() { st.file = Some(self.read_fit_store()); }
            st.file.as_ref().and_then(|f| f.iter().find(|e| e["key"] == key.as_str()).cloned())
        };
        let kept = entry.as_ref().and_then(|e| {
            let sc = e["screen"].as_array().filter(|a| a.len() == 4)?;
            let screen: model::Screen = std::array::from_fn(|o| unbits(&sc[o]).and_then(|v| Hyper::from_slice(&v)));
            let set = PhaseSet::build_kept(factors.clone(), rows.clone(), unbits(&e["heredity"])?, e["order"].as_u64()? as u8, screen)?;
            let fits = e["fits"].as_array().filter(|a| a.len() == 4)?;
            let mut out: [Option<Arc<Fit>>; 4] = Default::default();
            for (o, f) in fits.iter().enumerate() {
                if f.is_null() { continue; }
                let s = unbits(&f["s"]).filter(|s| s.len() == 6)?;
                let h = unbits(&f["h"]).filter(|h| h.len() == 6)?;
                let meta = model::FitMeta { hyper: Hyper { sigma: h[0], main: h[1], pin: h[2], px: h[3], tri: h[4], ou: h[5] }, w: unbits(&f["w"])?, wide: unbits(&f["p"])?,
                                            loo_rmse: s[0], loo_r2: s[1], cover90: s[2], var_scale: s[3], loso_r2: s[4], loso_cover: s[5], y: unbits(&f["y"]).unwrap_or_default() };
                out[o] = Some(set.refit_obj(o, &meta)?);
            }
            Some(PhaseFit { set, fits: out })
        });
        let hit = kept.is_some();
        let pf = match kept {
            Some(pf) => Some(pf),
            None => {
                let set = PhaseSet::build_screened(factors, rows, None, screen_init, screen_passes)?;
                let fits = std::array::from_fn(|o| { let init = inits[o + 4]; set.fit_obj(o, init, if init.is_some() { 0 } else { 1 }) });
                Some(PhaseFit { set, fits })
            }
        };
        let mut st = self.fits.0.borrow_mut();
        st.log.insert(pidx(phase), (hit, t0.elapsed().as_secs_f64()));
        if let (false, Some(pf)) = (hit, pf.as_ref()) { st.fresh.insert(pidx(phase), store_entry(&key, phase, pf)); }
        pf
    }
    /// The phase model's input as the store keys it: factors, rows, starting hyperparameters
    /// (screening per objective, then one fit per objective) and their fingerprint. A screening that
    /// starts from the legacy summed key is searched, not used as it is: it is keyed apart.
    fn store_input(&self, phase: Phase) -> Option<StoredModelInput> {
        let (factors, rows) = self.set_input(phase)?;
        let (screen, _, legacy) = self.screen_inits(phase, None);
        let inits: Vec<Option<Hyper>> = screen.into_iter().chain((0..4).map(|o| self.hyper(phase, o))).collect();
        let mut keyed = inits.clone();
        if legacy.iter().any(|x| *x) { keyed.extend(legacy.iter().map(|l| l.then_some(Hyper::START))); }
        let key = format!("bv{}-{:016x}", self.active_bv(phase), model::input_hash(&factors, &rows, &keyed));
        Some((factors, rows, inits, key))
    }
    /// Kept builds: the user's own (`fit_store_path`), then those the calibration left (`SYS_FIT_STORE`).
    fn read_fit_store(&self) -> Vec<Value> {
        let mut out = fit_store_path().and_then(|p| std::fs::read_to_string(p).ok()).map_or_else(Vec::new, |t| self.store_entries(&t));
        if let Some(t) = crate::read_root_file(SYS_FIT_STORE, MAX_FIT_STORE) {
            for e in self.store_entries(&t) { if !out.iter().any(|x| x["key"] == e["key"]) { out.push(e); } }
        }
        out
    }
    fn store_entries(&self, text: &str) -> Vec<Value> {
        let Ok(v) = serde_json::from_str::<Value>(text) else { return Vec::new() };
        if v["v"].as_u64() != Some(FIT_STORE_VERSION) || v["fingerprint"] != self.fingerprint.to_json() { return Vec::new(); }
        v["entries"].as_array().cloned().unwrap_or_default()
    }
    /// Keeps the phase models this calibration holds right now (its retunes) for autotune: an entry
    /// is bound to the exact input the model was fitted on (`store_input`), which is the input
    /// autotune reads until the rows, kept scales, kernel or power source change or a day passes
    /// (`age_ref`). The first autotune after a calibration then rebuilds each fit with one
    /// factorisation instead of fitting every phase again. Root only; failures are silent (the
    /// store is a shortcut, never needed).
    pub fn keep_system_fits(&self) {
        if unsafe { libc::geteuid() } != 0 { return; }
        let mut entries: Vec<Value> = Vec::new();
        for ph in [Phase::Idle, Phase::Load, Phase::Io, Phase::Dev] {
            let Some(Some(pf)) = self.cache.0[pidx(ph)].borrow().clone() else { continue };
            let Some((.., key)) = self.store_input(ph) else { continue };
            entries.push(store_entry(&key, ph, &pf));
        }
        if entries.is_empty() { return; }
        if let Some(t) = crate::read_root_file(SYS_FIT_STORE, MAX_FIT_STORE) {
            for e in self.store_entries(&t) {
                if entries.len() >= KEEP_FITS { break; }
                if !entries.iter().any(|x| x["key"] == e["key"]) { entries.push(e); }
            }
        }
        let out = json!({"v": FIT_STORE_VERSION, "fingerprint": self.fingerprint.to_json(), "entries": entries});
        let _ = crate::write_root_file(SYS_FIT_STORE, out.to_string().as_bytes());
    }
    /// Writes the builds of this process to the store (newest first, `KEEP_FITS` in all).
    pub fn save_fit_store(&self) {
        let st = self.fits.0.borrow();
        if !st.on || st.fresh.is_empty() { return; }
        let Some(p) = fit_store_path() else { return };
        let mut entries: Vec<Value> = st.fresh.values().cloned().collect();
        for e in self.read_fit_store() {
            if entries.len() >= KEEP_FITS { break; }
            if !entries.iter().any(|x| x["key"] == e["key"]) { entries.push(e); }
        }
        let out = json!({"v": FIT_STORE_VERSION, "fingerprint": self.fingerprint.to_json(), "entries": entries});
        if let Some(d) = p.parent() { let _ = std::fs::create_dir_all(d); }
        let tmp = p.with_extension(format!("tmp{}", std::process::id()));
        if std::fs::write(&tmp, out.to_string()).is_ok() && std::fs::rename(&tmp, &p).is_err() { let _ = std::fs::remove_file(&tmp); }
    }
    /// One line on how the models of this run were made (kept or built, and how long it took).
    pub fn fit_store_line(&self) -> Option<String> {
        let st = self.fits.0.borrow();
        if st.log.is_empty() { return None; }
        let ph = [Phase::Idle, Phase::Load, Phase::Io, Phase::Dev];
        let parts: Vec<String> = st.log.iter().map(|(i, (hit, s))| format!("{} {} {:.1} s", ph[*i].name(), if *hit { "kept" } else { "fitted" }, s)).collect();
        let total: f64 = st.log.values().map(|x| x.1).sum();
        Some(format!("models {} (total {total:.1} s; a fit is kept until the signature's rows change)", parts.join(", ")))
    }
    /// Rows of one phase age from this time: the phase's newest row plus whole `AGE_STEP`s up to now
    /// (no rows: now in whole steps). Other phases' new rows leave it alone, so a phase's kept fit
    /// stays valid while the calibration measures the others.
    fn age_ref(&self, phase: Phase) -> u64 {
        let active = self.active_bv(phase);
        let newest = self.rows.iter().filter(|r| r.phase == phase && protocol_compatible(phase, r.bv, r.field, active)).map(|r| r.t).max().unwrap_or(0);
        if newest == 0 { return self.now - self.now % AGE_STEP; }
        newest + self.now.saturating_sub(newest) / AGE_STEP * AGE_STEP
    }
    /// Refits one phase with a hyperparameter search warm-started from the kept values, and keeps the result.
    pub fn retune(&mut self, phase: Phase, passes: usize) -> Option<Arc<PhaseFit>> {
        let v = self.build_phase(phase, Some(passes)).map(Arc::new);
        if let Some(pf) = &v {
            let src = self.pwr_source(phase);
            for (o, f) in pf.fits.iter().enumerate() { if let Some(f) = f { self.hyp.insert(self.protocol_key(phase, hyp_key(phase, o, src)), f.start.to_vec()); } }
            for (o, h) in pf.set.screen.iter().enumerate() { if let Some(h) = h { self.hyp.insert(self.screen_key(phase, o), h.to_vec()); } }
        }
        // The power model of the other source keeps its own scales (`hyp_key`): without them every
        // power-saving autotune (battery source) ran a full hyperparameter search on idle and load.
        if matches!(phase, Phase::Idle | Phase::Load) {
            let (pref, cur) = (self.pwr_pref.get(), self.pwr_source(phase));
            let newest_sess = self.rows.iter().filter(|r| r.phase == phase).map(|r| r.sess).max();
            for alt in [PowerSrc::Rapl, PowerSrc::Battery] {
                if Some(alt) == cur { continue; }
                // An alternate source with kept scales and no newly measured rows
                // cannot benefit from another hyperparameter search this batch.
                let alt_has_new_evidence = self.rows.iter().any(|r| r.phase == phase && Some(r.sess) == newest_sess && r.src == alt);
                if !alt_has_new_evidence && self.hyp.contains_key(&self.protocol_key(phase, hyp_key(phase, 2, Some(alt)))) { continue; }
                self.pwr_pref.set(Some(alt));
                if self.pwr_source(phase) != Some(alt) { continue; }
                let init = self.hyper(phase, 2);
                if let Some(f) = self.build_set(phase).and_then(|s| s.fit_obj(2, init, passes)) {
                    self.hyp.insert(self.protocol_key(phase, hyp_key(phase, 2, Some(alt))), f.start.to_vec());
                }
            }
            self.pwr_pref.set(pref);
        }
        *self.cache.0[pidx(phase)].borrow_mut() = Some(v.clone());
        v
    }
    /// Stand-alone effect of one value from the joint model (posterior mean per objective;
    /// `n` = how much the data narrowed the prior: prior variance / posterior variance - 1). A
    /// `reference` other than the model's own is answered as a difference when it was measured too
    /// (the machine boots with another value than it was calibrated from).
    fn model_effect(&self, key: &str, reference: &str, value: &str, phase: Phase) -> Option<Measured> {
        if self.rows.is_empty() { return None; }
        let own = self.model_ref(key)?;
        let pf = self.phase_fit(phase)?;
        let space = &pf.set.space;
        let mut f = model::ctx_func(space, &[(key.to_owned(), value.to_owned())], &self.target.borrow())?;
        if own != reference {
            let i = space.fidx(key)?;
            if !space.factors[i].values.iter().any(|v| v == reference) { return None; }
            f = model::sub(&f, &model::ctx_func(space, &[(key.to_owned(), reference.to_owned())], &self.target.borrow())?);
        }
        let c: [Option<(f64, f64)>; 4] = std::array::from_fn(|o| {
            let fit = pf.fits[o].as_ref()?;
            Some((fit.mean(&f), (fit.prior(&f, &f) / fit.var(&f).max(1e-12) - 1.0).clamp(0.0, 30.0)))
        });
        c.iter().any(Option::is_some).then(|| Measured::of(c.map(|x| x.map(|v| v.0)), c.map(|x| x.map_or(0.0, |v| v.1))))
    }
    /// Utility model of one phase for objective weights (latency, throughput, power, footprint).
    pub fn phase_model(&self, phase: Phase, wts: [f64; 4]) -> Option<Model> {
        let pf = self.phase_fit(phase)?;
        Model::new(pf.set.space.clone(), pf.fits.clone(), wts)
    }
    /// Joint utility model for objective weights and a goal's phase blend, read in the target
    /// context mixture (`target`). The devices model measures whole-machine power and what waking the
    /// drive costs: it adds with `dev_weights`.
    pub fn joint(&self, wts: [f64; 4], b: Blend) -> Option<Joint> {
        if self.rows.is_empty() { return None; }
        let (idle, load) = (self.phase_model(Phase::Idle, wts), self.phase_model(Phase::Load, wts));
        let io = if b.io > 0.0 { self.phase_model(Phase::Io, wts.map(|w| w * b.io)) } else { None };
        let dw = dev_weights(wts, b.io);
        let dev = if dw.iter().any(|w| *w > 0.0) { self.phase_model(Phase::Dev, dw) } else { None };
        (idle.is_some() || load.is_some() || io.is_some() || dev.is_some())
            .then(|| Joint { idle, load, io, dev, share: b.load, ctxs: self.target.borrow().clone() })
    }
    /// Sets the context mixture decisions are read in (cached fits stay valid).
    pub fn set_target(&self, t: Vec<(f64, Cfg)>) { *self.target.borrow_mut() = t.into_iter().filter(|(w, _)| *w > 0.0).collect(); }
    /// The measured context most like a power profile + power source (the newest such session's):
    /// its firmware limits stand in for "this profile's limits" when the caller cannot read them.
    /// Sessions on the barrel adapter come first: a USB-C charger's capped context is not where a
    /// preset for AC is meant to run.
    pub fn context_like(&self, profile: Option<&str>, power: &str) -> Option<Value> {
        let mut best: Option<((bool, u64), &Value)> = None;
        for r in &self.rows {
            let Some(d) = self.contexts.get(&r.cx) else { continue };
            if d["power"].as_str() != Some(power) || (profile.is_some() && d["profile"].as_str() != profile) { continue; }
            let k = (d["adapter"].is_null(), r.t);
            if best.map_or(true, |b| k > b.0) { best = Some((k, d)); }
        }
        best.map(|b| b.1.clone())
    }
    /// Registers a measurement context, returns its id.
    pub fn add_context(&mut self, desc: Value) -> String {
        let id = Calibration::context_id(&desc);
        self.contexts.insert(id.clone(), desc);
        id
    }
    /// Reimports replace the same launch rather than adding another reference.
    pub fn add_field_sessions(&mut self, records: Vec<Value>) {
        for record in records {
            self.field_sessions.retain(|old| match (old["id"].as_str(), record["id"].as_str()) {
                (Some(left), Some(right)) => left != right,
                (None, _) => old["game"] != record["game"] || old["start"] != record["start"],
                _ => true,
            });
            self.field_sessions.push(record);
        }
        let drop = self.field_sessions.len().saturating_sub(400);
        self.field_sessions.drain(..drop);
    }
    /// Contexts no row refers to any more are dropped (`keep`: the running session's).
    pub fn prune_contexts(&mut self, keep: &str) {
        let used: BTreeSet<&str> = self.rows.iter().map(|r| r.cx.as_str()).collect();
        self.contexts.retain(|k, _| k == keep || used.contains(k.as_str()));
    }
    /// Phase sets (for reports and the calibration loop).
    pub fn phase_set(&self, phase: Phase) -> Option<PhaseSet> { self.phase_fit(phase).map(|p| p.set.clone()) }
    /// Every knob the signature knows (one-at-a-time records or experiment log).
    pub fn key_names(&self) -> Vec<String> {
        let mut k: BTreeSet<String> = self.keys.keys().cloned().collect();
        for r in &self.rows { for (key, _) in &r.cfg { k.insert(key.clone()); } }
        k.into_iter().collect()
    }
    pub fn has_key(&self, key: &str) -> bool { self.keys.contains_key(key) || self.rows.iter().any(|r| r.cfg.iter().any(|(k, _)| k == key)) }
    /// A copy that shares the fitted models built so far (a plain clone starts with none): parallel
    /// decisions each get one, so the fits are made once and read by all of them.
    pub fn share_fits(&self) -> Calibration {
        let c = self.clone();
        c.copy_fits_from(self);
        c
    }
    /// Populate the fit cache of a freshly cloned calibration.
    pub(crate) fn copy_fits_from(&self, source: &Calibration) {
        for (dst, src) in self.cache.0.iter().zip(&source.cache.0) {
            *dst.borrow_mut() = src.borrow().clone();
        }
    }
    /// Per-user cache of fitted prior scales the signature does not hold yet (autotune runs without
    /// write access to the signature: before this, a signature without kept scales - one older than
    /// the screening key, or a power source no session retuned - paid the full hyperparameter search
    /// on every autotune run). The signature's own scales always win; centurion-calibrate's retune
    /// replaces them. Bound to the machine fingerprint.
    fn hyp_cache_path() -> Option<std::path::PathBuf> {
        let base = std::env::var_os("XDG_CACHE_HOME").map(std::path::PathBuf::from).filter(|p| p.is_absolute())
            .or_else(|| std::env::var_os("HOME").map(|h| std::path::PathBuf::from(h).join(".cache")))?;
        Some(base.join("centurion").join("fit-scales.json"))
    }
    /// Takes the cached scales for the keys the signature lacks.
    pub fn merge_hyp_cache(&mut self) {
        let Some(p) = Calibration::hyp_cache_path() else { return };
        let Ok(t) = std::fs::read_to_string(&p) else { return };
        let Ok(v) = serde_json::from_str::<Value>(&t) else { return };
        if v["fingerprint"] != self.fingerprint.to_json() || v["v"].as_u64() != Some(HYP_CACHE_VERSION) { return; }
        for (k, h) in v["hyp"].as_object().into_iter().flatten() {
            if self.hyp.contains_key(k) { continue; }
            let h: Vec<f64> = h.as_array().into_iter().flatten().filter_map(Value::as_f64).collect();
            if Hyper::from_slice(&h).is_some() { self.hyp.insert(k.clone(), h); }
        }
    }
    /// Writes the scales of the models fitted in this process that the signature lacks.
    pub fn save_hyp_cache(&self) {
        let mut add: BTreeMap<String, Vec<f64>> = BTreeMap::new();
        for ph in [Phase::Idle, Phase::Load, Phase::Io, Phase::Dev] {
            let Some(Some(pf)) = self.cache.0[pidx(ph)].borrow().clone() else { continue };
            let src = self.pwr_source(ph);
            for (o, h) in pf.set.screen.iter().enumerate() { if let Some(h) = h { add.insert(self.screen_key(ph, o), h.to_vec()); } }
            for (o, f) in pf.fits.iter().enumerate() { if let Some(f) = f { add.insert(self.protocol_key(ph, hyp_key(ph, o, src)), f.start.to_vec()); } }
        }
        add.retain(|k, _| !self.hyp.contains_key(k));
        if add.is_empty() { return; }
        let Some(p) = Calibration::hyp_cache_path() else { return };
        let mut m = Map::new();
        if let Some(v) = std::fs::read_to_string(&p).ok().and_then(|t| serde_json::from_str::<Value>(&t).ok()) {
            if v["fingerprint"] == self.fingerprint.to_json() && v["v"].as_u64() == Some(HYP_CACHE_VERSION) { if let Some(o) = v["hyp"].as_object() { m = o.clone(); } }
        }
        for (k, h) in add { m.insert(k, json!(h)); }
        let out = json!({"v": HYP_CACHE_VERSION, "fingerprint": self.fingerprint.to_json(), "hyp": m});
        if let Some(d) = p.parent() { let _ = std::fs::create_dir_all(d); }
        let tmp = p.with_extension(format!("tmp{}", std::process::id()));
        if std::fs::write(&tmp, out.to_string()).is_ok() && std::fs::rename(&tmp, &p).is_err() { let _ = std::fs::remove_file(&tmp); }
    }
    /// Builds every phase model the rows support now (decisions then only read them).
    pub fn prefit(&self) { for ph in [Phase::Idle, Phase::Load, Phase::Io, Phase::Dev] { let _ = self.phase_fit(ph); } }
    pub fn invalidate(&mut self) { for c in &self.cache.0 { *c.borrow_mut() = None; } }
    /// Replaces the rows of one session/phase (a design in progress is re-derived after every batch).
    pub fn put_session(&mut self, phase: Phase, sess: u64, rows: Vec<Row>) {
        self.rows.retain(|r| !(r.phase == phase && r.sess == sess));
        self.rows.extend(rows);
        if self.trim_rows(PHASE_ROWS) { self.invalidate(); } else { *self.cache.0[pidx(phase)].borrow_mut() = None; }
        self.pin_ctx_refs();
    }
    /// Keeps at most `cap[phase]` design rows per phase (the newest); field rows are left alone.
    /// Returns whether anything was dropped.
    fn trim_rows(&mut self, cap: [usize; 4]) -> bool {
        let Some(kept) = trimmed_rows(&self.rows, cap) else { return false };
        let mut rows: Vec<Option<Row>> = std::mem::take(&mut self.rows).into_iter().map(Some).collect();
        self.rows = kept.into_iter().filter_map(|i| rows[i].take()).collect();
        true
    }
    /// A knob's reference changed: rows that changed it were measured against another baseline.
    pub fn forget_key(&mut self, key: &str) { self.rows.retain(|r| !r.cfg.iter().any(|(k, _)| k == key)); self.invalidate(); }
    /// A knob's reference moved from `old` to `new` (another kernel default, another power context): the
    /// design rows keep their meaning when they are re-coded against the new reference. Every run of the
    /// earlier sessions that left the knob alone ran it at `old`, which becomes a level of its own; a run
    /// that set it to `new` now leaves it at the reference. Only the phases whose rows changed the knob are
    /// touched (adding a knob of another family would take a row out of its phase); field rows carry
    /// their own configuration against the boot defaults and are left alone.
    ///
    /// Only the rows of context `cx`: since references are kept per context (`refs_cx`), a different
    /// reference in another context is not a move - those rows are read against their own (`pre_rows`).
    pub fn rebase_key(&mut self, key: &str, cx: &str, old: &str, new: &str) {
        let phases: BTreeSet<usize> = self.rows.iter().filter(|r| !r.field && r.cx == cx && r.cfg.iter().any(|(k, _)| k == key)).map(|r| pidx(r.phase)).collect();
        for r in self.rows.iter_mut().filter(|r| !r.field && r.cx == cx && phases.contains(&pidx(r.phase))) {
            match r.cfg.iter().position(|(k, _)| k == key) {
                Some(i) => if r.cfg[i].1 == new { r.cfg.remove(i); },
                None => r.cfg.push((key.to_owned(), old.to_owned())),
            }
        }
        self.refs.insert(key.to_owned(), new.to_owned());
        if let Some(m) = self.refs_cx.get_mut(cx) { if m.contains_key(key) { m.insert(key.to_owned(), new.to_owned()); } }
        self.invalidate();
    }
    pub fn unsafe_cfg(&self, cfg: &[(String, String)]) -> bool { self.unsafe_sets.iter().any(|u| u.iter().all(|kv| cfg.contains(kv))) }
    /// An OOM-kill culprit (or any other unsafe combination): never picked again. A set already
    /// covered by a smaller one is not added; sets it covers go.
    pub fn add_unsafe_set(&mut self, set: Cfg) { self.add_unsafe(set, false) }
    /// A combination the machine froze or crashed under (`stability::on_boot`): unsafe, and never
    /// dropped by the cap.
    pub fn add_freeze_set(&mut self, set: Cfg) { self.add_unsafe(set, true) }
    fn add_unsafe(&mut self, mut set: Cfg, pinned: bool) {
        set.sort();
        if let Some(u) = self.unsafe_sets.iter().find(|u| u.iter().all(|kv| set.contains(kv))).cloned() {
            // Already covered; a freeze still pins the covering set.
            if pinned && !self.unsafe_pinned.contains(&u) { self.unsafe_pinned.push(u); }
            return;
        }
        let covered = |u: &Cfg| set.iter().all(|kv| u.contains(kv));
        let pin = pinned || self.unsafe_pinned.iter().any(&covered);
        self.unsafe_sets.retain(|u| !covered(u));
        self.unsafe_pinned.retain(|u| !covered(u));
        if pin { self.unsafe_pinned.push(set.clone()); }
        self.unsafe_sets.push(set);
        self.cap_unsafe_sets();
    }
    /// At most `MAX_UNSAFE` sets. Single values and freeze sets always stay; over the cap the largest
    /// sets go first (they forbid the least: only configurations holding all of their values), the
    /// oldest of equal size first, and each one dropped is reported. It used to drop the oldest set
    /// silently, whatever it was - a single OOM value or a combination that froze the machine.
    fn cap_unsafe_sets(&mut self) {
        while self.unsafe_sets.len() > MAX_UNSAFE {
            let Some(i) = self.unsafe_sets.iter().enumerate()
                .filter(|(_, u)| u.len() > 1 && !self.unsafe_pinned.contains(u))
                .max_by(|a, b| a.1.len().cmp(&b.1.len()).then(b.0.cmp(&a.0))).map(|x| x.0) else { break };
            let u = self.unsafe_sets.remove(i);
            eprintln!("unsafe combinations: more than {MAX_UNSAFE} kept; dropped the least restrictive ({} values: {})", u.len(),
                      u.iter().map(|(k, v)| format!("{k}={v}")).collect::<Vec<_>>().join(" "));
        }
    }
    /// The memory brake stopped the load ballast while `cfg` ran (the run was thrown away). The event is
    /// kept; when an earlier event's configuration and this one contain each other, the smaller of the
    /// two set off the brake twice: it becomes soft-unsafe (returned when newly marked). Context
    /// pseudo-knobs are conditions, not causes; a reference run (no knobs) proves nothing about a knob.
    pub fn note_brake(&mut self, cfg: &[(String, String)]) -> Option<Cfg> {
        let mut c: Cfg = cfg.iter().filter(|(k, _)| !crate::model::is_ctx(k)).cloned().collect();
        c.sort();
        if c.is_empty() { return None; }
        let within = |a: &Cfg, b: &Cfg| a.iter().all(|kv| b.contains(kv));
        let twice = self.brakes.iter().filter_map(|b| if within(b, &c) { Some(b.clone()) } else if within(&c, b) { Some(c.clone()) } else { None })
            .min_by_key(|x| x.len());
        self.brakes.push(c);
        let drop = self.brakes.len().saturating_sub(KEEP_BRAKES);
        self.brakes.drain(..drop);
        let s = twice?;
        if self.soft_unsafe.iter().any(|u| within(u, &s)) || self.unsafe_cfg(&s) { return None; }
        self.soft_unsafe.retain(|u| !within(&s, u));
        self.soft_unsafe.push(s.clone());
        Some(s)
    }
    /// Whether `key` is part of an unsafe combination. Its interpolated doses are then not offered:
    /// they were never run, and nothing says that one next to the unsafe value is safe.
    pub fn in_unsafe_set(&self, key: &str) -> bool { self.unsafe_sets.iter().flatten().any(|(k, _)| k == key) }
    pub fn soft_unsafe_cfg(&self, cfg: &[(String, String)]) -> bool { self.soft_unsafe.iter().any(|u| u.iter().all(|kv| cfg.contains(kv))) }
    /// What a calibration design leaves out: unsafe and soft-unsafe combinations.
    pub fn avoid_cfg(&self, cfg: &[(String, String)]) -> bool { self.unsafe_cfg(cfg) || self.soft_unsafe_cfg(cfg) }
    pub fn is_unsafe(&self, key: &str, value: &str) -> bool {
        self.keys.get(key).is_some_and(|gs| gs.iter().any(|g| g.values.get(value).is_some_and(|s| s.unsafe_)))
    }
    /// Every value measured for `key` (any phase), with the group's reference.
    pub fn values(&self, key: &str, reference: &str) -> Option<(String, Vec<String>)> {
        let mut vals: BTreeSet<String> = BTreeSet::new();
        let mut stored = None;
        if let Some(g) = self.group(key, reference) { stored = Some(g.reference.clone()); vals.extend(g.values.keys().cloned()); }
        for r in &self.rows { for (k, v) in &r.cfg { if k == key { vals.insert(v.clone()); } } }
        let mr = self.model_ref(key);
        let stored = stored.or_else(|| mr.clone())?;
        if let Some(r) = &mr { vals.remove(r); }
        // Other contexts' references are levels of the knob too (`pre_rows`).
        for m in self.refs_cx.values() { if let Some(v) = m.get(key) { if Some(v) != mr.as_ref() { vals.insert(v.clone()); } } }
        Some((stored, vals.into_iter().collect()))
    }
    /// Adds one run's result.
    pub fn add(&mut self, key: &str, reference: &str, value: &str, phase: Phase, m: Option<Measured>, meta: (bool, u64, &str)) {
        let (unsafe_, t, kernel) = meta;
        let gs = self.keys.entry(key.to_owned()).or_default();
        let g = match gs.iter().position(|g| g.reference == reference) {
            Some(i) => &mut gs[i],
            None => { gs.push(Group { reference: reference.to_owned(), values: BTreeMap::new() }); gs.last_mut().unwrap() }
        };
        let s = g.values.entry(value.to_owned()).or_default();
        if unsafe_ { s.unsafe_ = true; }
        if let (Some(m), true) = (m, matches!(phase, Phase::Idle | Phase::Load)) {
            let v = if phase == Phase::Idle { &mut s.idle } else { &mut s.load };
            v.push(Rec { m, t, kernel: kernel.to_owned(), bv: Some(bench_version(phase)) });
            let drop = v.len().saturating_sub(KEEP);
            v.drain(..drop);
        }
    }
    /// How much a design row says about this machine as it is now: its run weight, less on another
    /// kernel (`OTHER_KERNEL`) and less in another environment, as the model weighs it. Age is left out: a value does not
    /// become unmeasured from one day to the next.
    pub fn row_say(&self, r: &Row) -> f64 {
        self.run_weight(r) * self.kernel_say(&r.kernel) * self.row_env_weight(r.sess)
    }
    /// The factor an earlier version took for the display from a row measured on AC, where the package power
    /// is read: 28 Dec 2026, 80 % against 10 % brightness moved it by 0.05 W of 22 W. None = no such factor.
    /// A row from before the causes were kept is known by its weight: no other rule ever gave exactly 0.2.
    fn display_penalty(&self, r: &Row) -> Option<f64> {
        if r.field || r.src != PowerSrc::Rapl { return None; }
        match self.row_why.get(&(r.sess, r.t)) {
            Some(why) => why.get("display").copied().filter(|f| *f > 0.0 && *f < 1.0),
            None => ((r.w - 0.2).abs() < 1e-9).then_some(0.2),
        }
    }
    /// The factor an earlier version took for a full power budget. The model corrects for the budget kept
    /// with the row, so the penalty counted the same effect twice.
    fn budget_penalty(&self, r: &Row) -> Option<f64> {
        r.budget?;
        self.row_why.get(&(r.sess, r.t))?.get("power-budget").copied().filter(|f| *f > 0.0 && *f < 1.0)
    }
    /// What the run itself counts (1 = undisturbed): the weight it was stored with, without the factors that
    /// measurements have shown to be wrong since. The file keeps the stored one.
    pub fn run_weight(&self, r: &Row) -> f64 {
        (r.w / self.display_penalty(r).unwrap_or(1.0) / self.budget_penalty(r).unwrap_or(1.0)).min(1.0)
    }
    /// The row's segment in its session (`row_seg`). A row the earlier display rule weakened stands in one of
    /// its own: it does not say whether the brightness changed or the panel went off, which does move the power.
    fn segment_of(&self, r: &Row) -> u32 {
        self.row_seg.get(&(r.sess, r.t)).copied().unwrap_or_else(|| u32::from(self.display_penalty(r).is_some()))
    }
    /// Design rows of `phase` that count more than the weight they were stored with (`run_weight`).
    pub fn recovered(&self, phase: Phase) -> usize {
        self.rows.iter().filter(|r| r.phase == phase && !r.field && self.run_weight(r) > r.w + 1e-9).count()
    }
    /// Whether new sessions leave `key` out. What the data showed holds for the benchmarks that showed it: a
    /// phase with another set may see the setting, so it is measured again. The user's word always holds.
    pub fn is_parked(&self, key: &str) -> bool { self.is_parked_at(key, crate::autotune::JOINT_MARGIN) }
    /// A smaller winning margin asks for more precision. Data-parked keys
    /// must be eligible again if the old evidence used a larger margin;
    /// a key explicitly parked by the user is never silently taken back.
    pub fn is_parked_at(&self, key: &str, margin: f64) -> bool {
        self.parked.get(key).is_some_and(|p| p["by"] == "user" ||
            p["margin"].as_f64().is_some_and(|old| crate::autotune::valid_margin(old) && old <= margin) &&
            p["bv"].as_object().is_some_and(|m|
                Phase::ALL.iter().all(|ph| m.get(ph.name()).map_or(true, |bv| *bv == json!(bench_version(*ph))))))
    }
    /// `is_parked_at` for a session on this power source, with `reference` as the setting's current one. What the
    /// data showed on another source, or around another reference, says nothing here.
    pub fn parked_here(&self, key: &str, margin: f64, battery: bool, reference: Option<&str>) -> bool {
        self.is_parked_at(key, margin) && self.parked.get(key).is_some_and(|p| p["by"] == "user" || (
            p["sources"].as_array().map_or(true, |s| s.iter().any(|x| x == if battery { "battery" } else { "rapl" })) &&
            reference.map_or(true, |r| p["reference"].as_str().map_or(true, |old| old == r))))
    }
    /// Takes a setting back into calibration; false when it was not parked.
    pub fn unpark(&mut self, key: &str, now: u64) -> bool {
        let was = self.parked.remove(key).is_some();
        if was { self.unparked.insert(key.to_owned(), now); }
        was
    }
    /// Designed sessions and runs that set `key` to `value` in `phase` after the user last took the key back,
    /// on the benchmark set the phase's model is built for.
    pub fn sessions_with(&self, key: &str, value: &str, phase: Phase) -> (usize, usize) {
        let (bv, since) = (self.active_bv(phase), self.unparked.get(key).copied().unwrap_or(0));
        let (mut sess, mut runs) = (BTreeSet::new(), 0);
        for r in self.rows.iter().filter(|r| r.phase == phase && !r.field && r.bv == bv && r.w > 0.0 && r.t > since
            && r.cfg.iter().any(|(k, v)| k == key && v == value)) { sess.insert(r.sess); runs += 1; }
        (sess.len(), runs)
    }
    /// Whether `kernel` is the running one (major.minor); an unknown current kernel tells nothing apart.
    pub fn this_kernel(&self, kernel: &str) -> bool { self.kernel.is_empty() || major_minor(kernel) == major_minor(&self.kernel) }
    /// What a measurement made on `kernel` counts on the running one.
    fn kernel_say(&self, kernel: &str) -> f64 { if self.this_kernel(kernel) { 1.0 } else { OTHER_KERNEL } }
    /// Causes of the weakened design rows of `phase`: (cause, rows, mean factor), "unknown" for rows
    /// from before the causes were kept; the most frequent first. Factors no longer taken are left out.
    pub fn weight_causes(&self, phase: Phase) -> Vec<(String, usize, f64)> {
        let mut by: BTreeMap<&str, (usize, f64)> = BTreeMap::new();
        for r in self.rows.iter().filter(|r| r.phase == phase && !r.field && self.run_weight(r) < 0.999) {
            let mut note = |k, w| { let e = by.entry(k).or_default(); e.0 += 1; e.1 += w; };
            match self.row_why.get(&(r.sess, r.t)) {
                Some(why) => for (k, w) in why {
                    let undone = match k.as_str() { "display" => self.display_penalty(r), "power-budget" => self.budget_penalty(r), _ => None };
                    if undone.is_none() { note(k.as_str(), *w); }
                },
                None => note("unknown", r.w),
            }
        }
        let mut out: Vec<_> = by.into_iter().map(|(k, (n, w))| (k.to_owned(), n, w / n as f64)).collect();
        out.sort_by_key(|c| std::cmp::Reverse(c.1));
        out
    }
    /// What the log holds on `key` in `phase` (all values), in full runs on this kernel: drives "least
    /// covered first". A hundred disturbed runs of an old kernel are not a hundred measurements.
    pub fn coverage(&self, key: &str, phase: Phase) -> f64 {
        self.coverage_for(key, phase, self.active_bv(phase))
    }
    pub fn coverage_for(&self, key: &str, phase: Phase, bv: u8) -> f64 {
        self.rows.iter().filter(|r| r.phase == phase && protocol_compatible(phase, r.bv, r.field, bv) && r.cfg.iter().any(|(k, _)| k == key)).map(|r| self.row_say(r)).sum::<f64>() +
        self.keys.get(key).map_or(0.0, |gs| gs.iter().flat_map(|g| g.values.values())
            .map(|s| match phase {
                Phase::Idle | Phase::Load => (if phase == Phase::Idle { &s.idle } else { &s.load }).iter()
                    .filter(|r| r.bv.map_or(bv == standard_bv(phase), |v| protocol_compatible(phase, v, false, bv)))
                    .map(|r| self.kernel_say(&r.kernel)).sum::<f64>(),
                Phase::Io | Phase::Dev => 0.0,
            }).sum::<f64>())
    }

    pub fn to_json(&self) -> Value {
        let rec = |r: &Rec| json!({"lat": r.m.lat, "thr": r.m.thr, "pwr": r.m.pwr, "mem": r.m.mem, "t": r.t, "k": r.kernel, "bv": r.bv});
        let keys = self.keys.iter().map(|(key, groups)| {
            let groups = groups.iter().map(|g| {
                let values = g.values.iter().map(|(value, slot)| {
                    let record = Value::Object(Map::from_iter([
                        ("idle".into(), Value::Array(slot.idle.iter().map(rec).collect())),
                        ("load".into(), Value::Array(slot.load.iter().map(rec).collect())),
                        ("unsafe".into(), Value::Bool(slot.unsafe_)),
                    ]));
                    (value.clone(), record)
                }).collect();
                let mut group = json!({"reference": g.reference});
                group["values"] = Value::Object(values);
                group
            }).collect();
            (key.clone(), Value::Array(groups))
        }).collect();
        let num = |x: f64| if x.is_finite() { json!(x) } else { Value::Null };
        let rows = self.rows.iter().map(|r| {
            let mut o = json!({
                "ph": r.phase.idx(), "s": r.sess, "p": r.pos, "t": r.t, "k": r.kernel, "w": r.w, "bv": r.bv, "ps": r.src.name()});
            o["c"] = cfg_json(&r.cfg);
            o["y"] = Value::Array(r.y.iter().map(|&v| num(v)).collect());
            if !r.cx.is_empty() { o["cx"] = json!(r.cx); }
            if r.tc.is_finite() && r.tc != 0.0 { o["tc"] = json!((r.tc * 10.0).round() / 10.0); }
            if let Some(b)=r.budget.filter(|b|b.is_finite()){o["budget"]=json!(b);}
            if r.field { o["fd"] = json!(true); }
            o
        }).collect();
        let mut signature = Value::Object(self.meta_json());
        // Move the owned collections into the result. Interpolating them with json!
        // serializes each collection into a second Value tree.
        signature["keys"] = Value::Object(keys);
        signature["rows"] = Value::Array(rows);
        signature
    }
    /// Every field of the signature but the two large ones, `keys` and `rows`.
    fn meta_json(&self) -> Map<String, Value> {
        let mut signature = json!({"version": SIGNATURE_VERSION, "fingerprint": self.fingerprint.to_json(), "on_battery": self.on_battery,
               "refs": self.refs, "refs_cx": self.refs_cx, "hyp": self.hyp, "hyp_model": model::MODEL_VERSION, "strategies": self.strategies, "contexts": self.contexts, "ctx_ref": self.ctx_ref, "coupling": self.coupling, "wifi": self.wifi, "wifi_rows": self.wifi_rows,
               "ref_w": self.ref_w, "verify": self.verify, "fs": self.field_sessions, "quality": self.quality, "baselines": self.baselines, "envs": self.envs, "sess_env": self.sess_env, "io_days": self.io_days, "predcheck": self.predcheck});
        if self.masked_battery_power_rows > 0 {
            signature["masked_battery_power_rows"] = json!(self.masked_battery_power_rows);
        }
        if !self.parked.is_empty() { signature["parked"] = json!(self.parked); }
        if !self.unparked.is_empty() { signature["unparked"] = json!(self.unparked); }
        if !self.row_why.is_empty() {
            signature["row_why"] = self.row_why.iter().map(|((s, t), w)| (format!("{s}.{t}"), json!(w))).collect::<Map<_, _>>().into();
        }
        if !self.row_seg.is_empty() {
            signature["row_seg"] = self.row_seg.iter().map(|((s, t), n)| (format!("{s}.{t}"), json!(n))).collect::<Map<_, _>>().into();
        }
        signature["field_comparisons"] = Value::Array(crate::field::comparisons(&self.field_sessions));
        signature["field_summary"] = Value::Array(crate::field::summary(&self.field_sessions));
        signature["unsafe_sets"] = cfgs_json(&self.unsafe_sets);
        signature["brakes"] = cfgs_json(&self.brakes);
        signature["soft_unsafe"] = cfgs_json(&self.soft_unsafe);
        signature["unsafe_pinned"] = cfgs_json(&self.unsafe_pinned);
        let Value::Object(meta) = signature else { unreachable!("json! object literal") };
        meta
    }
    /// The signature file's bytes: the same text as `serde_json::to_vec(&self.to_json())` with only the
    /// rows `rows` lists (in that order; None: all), as `trim_rows` would leave them. `keys` and `rows`
    /// are written from the calibration itself, not through a Value tree.
    fn write_body(&self, meta: &Map<String, Value>, rows: Option<&[usize]>, out: &mut Vec<u8>) -> Result<(), String> {
        out.clear();
        serde_json::to_writer(out, &SignatureView { meta, cal: self, rows }).map_err(|e| e.to_string())
    }
    pub fn from_json(v: &Value) -> Calibration {
        let mut c = Calibration { fingerprint: Fingerprint::from_json(&v["fingerprint"]), on_battery: v["on_battery"].as_bool().unwrap_or(false), ..Default::default() };
        let version = v["version"].as_u64().unwrap_or(1);
        if version >= 11 {
            c.masked_battery_power_rows = v["masked_battery_power_rows"].as_u64().unwrap_or(0);
        }
        let rec = |x: &Value| Rec { m: Measured::from_json(x), t: x["t"].as_u64().unwrap_or(0), kernel: x["k"].as_str().unwrap_or("").into(), bv: x.get("bv").filter(|v| !v.is_null()).map(|v| v.as_u64().and_then(|n| u8::try_from(n).ok()).unwrap_or(u8::MAX)) };
        for (k, x) in v["keys"].as_object().into_iter().flatten() {
            let groups: Vec<&Value> = if version >= 3 { x.as_array().map(|a| a.iter().collect()).unwrap_or_default() } else { vec![x] };
            for g in groups {
                let Some(r) = g["reference"].as_str() else { continue };
                let mut grp = Group { reference: r.into(), values: BTreeMap::new() };
                for (val, e) in g["values"].as_object().into_iter().flatten() {
                    let slot = match version {
                        1 => Slot { idle: vec![Rec { m: Measured::from_json(e), t: 0, kernel: String::new(), bv: None }], ..Default::default() },
                        2 => Slot { idle: e.get("idle").filter(|x| x.is_object()).map(|x| vec![rec(x)]).unwrap_or_default(),
                                    load: e.get("load").filter(|x| x.is_object()).map(|x| vec![rec(x)]).unwrap_or_default(),
                                    unsafe_: e["unsafe"].as_bool().unwrap_or(false) },
                        _ => Slot { idle: e["idle"].as_array().into_iter().flatten().map(rec).collect(),
                                    load: e["load"].as_array().into_iter().flatten().map(rec).collect(),
                                    unsafe_: e["unsafe"].as_bool().unwrap_or(false) },
                    };
                    grp.values.insert(val.clone(), slot);
                }
                c.keys.entry(k.clone()).or_default().push(grp);
            }
        }
        let pair = |x: &Value| Some((x[0].as_str()?.to_owned(), x[1].as_str()?.to_owned()));
        // Rows of format <= 6 carry no power source: the file's last-session flag is the best
        // guess (calibrations used to be either all on AC or all on battery).
        let legacy_src = if c.on_battery { PowerSrc::Battery } else { PowerSrc::Rapl };
        for r in v["rows"].as_array().into_iter().flatten() {
            // Older versions inferred load-model evidence from a game name alone.
            if r["fd"] == true { continue; }
            let mut y = [f64::NAN; 4];
            for (i, e) in r["y"].as_array().into_iter().flatten().take(4).enumerate() { y[i] = e.as_f64().unwrap_or(f64::NAN); }
            c.rows.push(Row { phase: Phase::from_idx(r["ph"].as_u64().unwrap_or(1)), sess: r["s"].as_u64().unwrap_or(0),
                              pos: r["p"].as_f64().unwrap_or(0.5), t: r["t"].as_u64().unwrap_or(0), kernel: r["k"].as_str().unwrap_or("").into(),
                              cfg: r["c"].as_array().into_iter().flatten().filter_map(pair).collect(), y, w: r["w"].as_f64().unwrap_or(1.0),
                              bv: r.get("bv").map_or(1, |v| v.as_u64().and_then(|n| u8::try_from(n).ok()).unwrap_or(u8::MAX)),
                              src: r["ps"].as_str().and_then(PowerSrc::parse).unwrap_or(legacy_src),
                              cx: r["cx"].as_str().unwrap_or("").into(), tc: r["tc"].as_f64().unwrap_or(f64::NAN),
                              budget: r["budget"].as_f64().filter(|v|v.is_finite()), field: r["fd"].as_bool().unwrap_or(false) });
        }
        for (k, x) in v["contexts"].as_object().into_iter().flatten() { if x.is_object() { c.contexts.insert(k.clone(), x.clone()); } }
        for (ph, m) in v["ctx_ref"].as_object().into_iter().flatten() {
            let m: BTreeMap<String, String> = m.as_object().into_iter().flatten().filter_map(|(k, x)| Some((k.clone(), x.as_str()?.to_owned()))).collect();
            if !m.is_empty() { c.ctx_ref.insert(ph.clone(), m); }
        }
        if v["coupling"].is_object() { c.coupling = Some(v["coupling"].clone()); }
        if v["wifi"].is_object() { c.wifi = Some(v["wifi"].clone()); }
        for (k, x) in v["wifi_rows"].as_object().into_iter().flatten() { if x.is_object() && WIFI_KEYS.contains(&k.as_str()) { c.wifi_rows.insert(k.clone(), x.clone()); } }
        for (k, x) in v["ref_w"].as_object().into_iter().flatten() { if let Some(f) = x.as_f64() { c.ref_w.insert(k.clone(), f); } }
        c.verify = v["verify"].as_array().cloned().unwrap_or_default();
        c.field_sessions = v["fs"].as_array().cloned().unwrap_or_default();
        c.quality = v["quality"].as_array().cloned().unwrap_or_default();
        c.baselines = v["baselines"].as_array().cloned().unwrap_or_default();
        // Materialize inferred protocol metadata before normal retention can
        // remove the rows needed to establish it. Do not guess orphan tags.
        let baseline_versions: Vec<_> = c.baselines.iter().map(|b| c.record_bench_version(b)).collect();
        for (b, bv) in c.baselines.iter_mut().zip(baseline_versions) {
            if b.get("bv").is_none() { if let Some(bv) = bv { b["bv"] = json!(bv); } }
        }
        let quality_versions: Vec<_> = c.quality.iter().map(|q| c.record_bench_version(q)).collect();
        for (q, bv) in c.quality.iter_mut().zip(quality_versions) {
            if q.get("bv").is_none() { if let Some(bv) = bv { q["bv"] = json!(bv); } }
        }
        for (h, e) in v["envs"].as_object().into_iter().flatten() { c.envs.insert(h.clone(), e.clone()); }
        for (d, b) in v["io_days"].as_object().into_iter().flatten() {
            if let (Ok(d), Some(b)) = (d.parse::<u64>(), b.as_u64()) { c.io_days.insert(d, b); }
        }
        for (s, h) in v["sess_env"].as_object().into_iter().flatten() {
            if let (Ok(s), Some(h)) = (s.parse::<u64>(), h.as_str()) { c.sess_env.insert(s, h.to_owned()); }
        }
        c.predcheck = v["predcheck"].as_array().cloned().unwrap_or_default();
        for (k, p) in v["parked"].as_object().into_iter().flatten() { if p.is_object() { c.parked.insert(k.clone(), p.clone()); } }
        for (k, t) in v["unparked"].as_object().into_iter().flatten() { if let Some(t) = t.as_u64() { c.unparked.insert(k.clone(), t); } }
        // Only for rows still in the log (the oldest are dropped from it).
        let rows: BTreeSet<(u64, u64)> = c.rows.iter().map(|r| (r.sess, r.t)).collect();
        let row_id = |id: &str| id.split_once('.').and_then(|(s, t)| Some((s.parse().ok()?, t.parse().ok()?))).filter(|id| rows.contains(id));
        for (id, n) in v["row_seg"].as_object().into_iter().flatten() {
            if let (Some(id), Some(n)) = (row_id(id), n.as_u64().and_then(|n| u32::try_from(n).ok()).filter(|n| *n > 0)) { c.row_seg.insert(id, n); }
        }
        for (id, w) in v["row_why"].as_object().into_iter().flatten() {
            let Some(id) = row_id(id) else { continue };
            c.row_why.insert(id, w.as_object().into_iter().flatten().filter_map(|(k, x)| Some((k.clone(), x.as_f64()?))).collect());
        }
        // Format <= 7: IO rows carried the CPU's start temperature; since 8 they carry the drive's.
        if version < 8 { for r in c.rows.iter_mut().filter(|r| r.phase == Phase::Io) { r.tc = f64::NAN; } }
        // Format 4 logged vm.dirty design rows against the live limits while labelling them window "1".
        if version < 5 { c.rows.retain(|r| !r.cfg.iter().any(|(k, _)| k == "vm.dirty")); }
        // Format 6 = benchmark set 4. The storage suite is the same, so its rows are kept and
        // brought to the new objective scale; idle/load rows and one-at-a-time records of the
        // older sets go (what was found unsafe stays unsafe), with their fitted prior scales
        // and the progress of the lean sessions - those phases start over.
        let old = version < 6;
        if old {
            c.migrated = c.rows.iter().any(|r| r.phase != Phase::Io)
                || c.keys.values().flatten().flat_map(|g| g.values.values()).any(|s| !s.idle.is_empty() || !s.load.is_empty());
            c.rows.retain(|r| r.phase == Phase::Io);
            for r in c.rows.iter_mut().filter(|r| r.bv < 4) {
                for (y, g) in r.y.iter_mut().zip(IO_GAIN_V3) { *y *= g; }
                r.bv = BENCH_VERSION;
            }
            for gs in c.keys.values_mut() {
                for g in gs.iter_mut() { g.values.retain(|_, s| { s.idle.clear(); s.load.clear(); s.unsafe_ }); }
                gs.retain(|g| !g.values.is_empty());
            }
            c.keys.retain(|_, gs| !gs.is_empty());
        }
        // Format <= 9 summed objectives per metric (benchmark set 5, IO set 6): rows and one-at-a-time
        // records are brought to the family scale (`rescale_families`) with the metrics the session's
        // baseline recorded, else the set's own list. Device rows (one metric) are unchanged and stay
        // current; the fitted scales of the old rows are dropped below.
        if version < 10 {
            for r in c.rows.iter_mut().filter(|r| !r.field) {
                if r.phase == Phase::Dev { if r.bv == 5 { r.bv = BENCH_VERSION; } continue; }
                let rec = c.baselines.iter().find(|b| b["sess"] == json!(r.sess) && b["phase"] == r.phase.name()).and_then(|b| b["m"].as_object());
                let ms: Vec<Metric> = match rec {
                    Some(m) => Metric::ALL.into_iter().filter(|x| m.contains_key(x.name())).collect(),
                    None => SET5_METRICS[r.phase.idx()].to_vec(),
                };
                for (y, f) in r.y.iter_mut().zip(rescale_families(&ms)) { *y *= f; }
            }
            for (i, f) in [rescale_families(SET5_METRICS[0]), rescale_families(SET5_METRICS[1])].into_iter().enumerate() {
                for s in c.keys.values_mut().flatten().flat_map(|g| g.values.values_mut()) {
                    for rec in if i == 0 { &mut s.idle } else { &mut s.load } {
                        for (x, f) in [&mut rec.m.lat, &mut rec.m.thr, &mut rec.m.pwr, &mut rec.m.mem].into_iter().zip(f) { if let Some(x) = x { *x *= f; } }
                    }
                }
            }
        }
        // Format <= 10: an idle or load row measured on battery summed the battery's idle power with the
        // CPU package's RAPL readings (package power, game-loop power, work per joule) in one power
        // objective, which cannot be taken apart again: that objective goes, the row's others stay. A
        // loaded row whose only objective is power came from a fast-scan run (a shorter workload in the
        // power window, `CENTURION_FAST_SCAN`): not comparable with the full runs' power, it goes too.
        // The battery power models' kept scales go with them.
        if version < 11 {
            for r in c.rows.iter_mut().filter(|r| !r.field && matches!(r.phase, Phase::Idle | Phase::Load)) {
                let fast_load = r.phase == Phase::Load && [0, 1, 3].iter().all(|&o| r.y[o].is_nan());
                if r.src == PowerSrc::Battery && r.y[2].is_finite() {
                    c.masked_battery_power_rows += 1;
                }
                if r.src == PowerSrc::Battery || fast_load { r.y[2] = f64::NAN; }
            }
            c.rows.retain(|r| r.field || r.y.iter().any(|y| !y.is_nan()));
        }
        for (k, x) in v["refs"].as_object().into_iter().flatten() { if let Some(x) = x.as_str() { c.refs.insert(k.clone(), x.to_owned()); } }
        // Format <= 8: one reference per knob (`refs`), which every context then shares.
        for (cx, m) in v["refs_cx"].as_object().into_iter().flatten() {
            let m: BTreeMap<String, String> = m.as_object().into_iter().flatten().filter_map(|(k, x)| Some((k.clone(), x.as_str()?.to_owned()))).collect();
            if !m.is_empty() { c.refs_cx.insert(cx.clone(), m); }
        }
        for u in v["unsafe_sets"].as_array().into_iter().flatten() { c.unsafe_sets.push(u.as_array().into_iter().flatten().filter_map(pair).collect()); }
        let cfgs = |x: &Value| -> Vec<Cfg> { x.as_array().into_iter().flatten().map(|u| u.as_array().into_iter().flatten().filter_map(pair).collect()).collect() };
        c.brakes = cfgs(&v["brakes"]);
        c.soft_unsafe = cfgs(&v["soft_unsafe"]);
        for u in v["unsafe_pinned"].as_array().into_iter().flatten() {
            let u: Cfg = u.as_array().into_iter().flatten().filter_map(pair).collect();
            if c.unsafe_sets.contains(&u) && !c.unsafe_pinned.contains(&u) { c.unsafe_pinned.push(u); }
        }
        // Scales another version of the model found are not this one's: a kept scale is used as it is, so
        // they are left out and searched for again.
        let same_model = v["hyp_model"].as_u64() == Some(model::MODEL_VERSION as u64);
        for (k, x) in v["hyp"].as_object().filter(|_| same_model).into_iter().flatten().filter(|(k, _)| !old && version >= 10 && (version >= 11 || !k.ends_with("2b"))) {
            let h: Vec<f64> = x.as_array().into_iter().flatten().filter_map(Value::as_f64).collect();
            if Hyper::from_slice(&h).is_some() { c.hyp.insert(k.clone(), h); }
        }
        for (k, x) in v["strategies"].as_object().into_iter().flatten().filter(|(k, _)| !old || k.as_str() == "io") {
            c.strategies.insert(k.clone(), x.as_array().into_iter().flatten().filter_map(|s| s.as_str().map(str::to_owned)).collect());
        }
        c
    }
    /// Clear the migration notice once an idle battery session measured both a reference and a change.
    pub fn refresh_battery_power_warning(&mut self, session: u64) {
        if self.masked_battery_power_rows == 0 { return; }
        let (mut reference, mut candidate) = (false, false);
        for r in self.rows.iter().filter(|r| r.sess == session && r.phase == Phase::Idle
            && !r.field && r.src == PowerSrc::Battery && r.y[2].is_finite()) {
            if r.cfg.is_empty() { reference = true; } else { candidate = true; }
            if reference && candidate {
                self.masked_battery_power_rows = 0;
                return;
            }
        }
    }
    /// Notes a finished design session's strategy for a phase (the last 64 are kept).
    pub fn note_strategy(&mut self, phase: Phase, name: &str) {
        let v = self.strategies.entry(Self::strategy_key(phase, bench_version(phase))).or_default();
        v.push(name.to_owned());
        if v.len() > 64 { v.remove(0); }
    }
    fn strategy_key(phase: Phase, bv: u8) -> String {
        if bv == standard_bv(phase) { phase.name().into() } else { format!("{}@bv{bv}", phase.name()) }
    }
    pub fn strategies_of(&self, phase: Phase) -> &[String] {
        self.strategies_for(phase, self.active_bv(phase))
    }
    pub fn strategies_for(&self, phase: Phase, bv: u8) -> &[String] {
        self.strategies.get(&Self::strategy_key(phase, bv)).map_or(&[], |v| v.as_slice())
    }
    /// The signature of this machine (older single-run results are migrated;
    /// a signature of other hardware is ignored). A damaged file falls back to the backup.
    pub fn load() -> Option<Calibration> {
        match Calibration::load_checked() {
            Loaded::Ok(c) | Loaded::FromBackup(c, _) => Some(c),
            _ => None,
        }
    }
    /// What is on disk: this machine's signature, nothing, another machine's, or a file that cannot
    /// be read (then the backup, when it is this machine's). Callers that rename a file away must
    /// tell these apart: a damaged file used to be set aside as "other hardware" and the
    /// calibration started from nothing.
    pub fn load_checked() -> Loaded { Calibration::load_checked_at(FILE, OLD_FILE, BACKUP, &Fingerprint::current()) }
    fn load_checked_at(file: &str, old_file: &str, backup: &str, fp: &Fingerprint) -> Loaded {
        let parse = |p: &str, max: u64| -> Result<Option<Calibration>, String> {
            let meta = match std::fs::symlink_metadata(p) {
                Ok(m) => m,
                Err(e) if e.kind() == std::io::ErrorKind::NotFound => return Ok(None),
                Err(e) => return Err(format!("{p}: {e}")),
            };
            if meta.len() > max { return Err(format!("{p}: {} bytes, larger than {max}", meta.len())); }
            let text = crate::read_root_file(p, max).ok_or_else(|| format!("{p}: unreadable (owner/mode/type)"))?;
            let v: Value = serde_json::from_str(&text).map_err(|e| format!("{p}: {e}"))?;
            if !v.is_object() { return Err(format!("{p}: not a signature")); }
            Ok(Some(Calibration::from_json(&v)))
        };
        let finish = |mut c: Calibration| -> Option<Calibration> {
            if !c.fingerprint.product.is_empty() && !c.fingerprint.matches(fp) { return None; }
            c.fingerprint = fp.clone();
            c.kernel = std::fs::read_to_string("/proc/sys/kernel/osrelease").unwrap_or_default().trim().to_owned();
            let (h, e) = env_current();
            c.envs.entry(h.clone()).or_insert(e);
            c.env = h;
            c.now = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map(|d| d.as_secs()).unwrap_or(0);
            Some(c)
        };
        let main = match parse(file, MAX_FILE) {
            Ok(None) => parse(old_file, 512 * 1024),
            r => r,
        };
        match main {
            Ok(None) => Loaded::Missing,
            Ok(Some(c)) => match finish(c) { Some(c) => Loaded::Ok(c), None => Loaded::OtherHardware },
            Err(why) => match parse(backup, MAX_FILE) {
                Ok(Some(b)) => match finish(b) { Some(b) => Loaded::FromBackup(b, why), None => Loaded::Damaged(why) },
                _ => Loaded::Damaged(why),
            },
        }
    }
    /// Writes the signature (atomic). The first write of a process keeps the file it replaces as
    /// `BACKUP` (when that one still parses), so a bad session or a bug can be undone by hand and a
    /// file damaged later is recovered by `load`. A signature that would come near `MAX_FILE` drops
    /// its oldest design rows first (the reader refuses anything larger, which would read as "no
    /// signature" and start the calibration over).
    pub fn save(&self) -> Result<(), String> {
        static BACKED_UP: std::sync::atomic::AtomicBool = std::sync::atomic::AtomicBool::new(false);
        crate::secure_dir(crate::defaults::DIR)?;
        if !BACKED_UP.load(std::sync::atomic::Ordering::SeqCst) {
            if let Some(old) = crate::read_root_file(FILE, MAX_FILE).filter(|t| serde_json::from_str::<Value>(t).is_ok_and(|v| v.is_object())) {
                crate::write_root_file(BACKUP, old.as_bytes())?;
            }
            BACKED_UP.store(true, std::sync::atomic::Ordering::SeqCst);
        }
        let body = self.file_body()?;
        crate::write_root_file(FILE, &body)
    }
    /// The bytes `save` writes. Over 3/4 of `MAX_FILE`, the oldest design rows per phase go first (caps
    /// down by a fifth per step, not below 50); still over `MAX_FILE`: refused.
    fn file_body(&self) -> Result<Vec<u8>, String> {
        let meta = self.meta_json();
        let mut body = Vec::new();
        self.write_body(&meta, None, &mut body)?;
        if body.len() as u64 > MAX_FILE * 3 / 4 {
            // The rows trim_rows would keep at each smaller cap, without cloning the calibration.
            let mut cap = PHASE_ROWS;
            while body.len() as u64 > MAX_FILE * 3 / 4 && cap.iter().any(|x| *x > 50) {
                cap = cap.map(|x| (x * 4 / 5).max(50));
                let kept = trimmed_rows(&self.rows, cap);
                self.write_body(&meta, kept.as_deref(), &mut body)?;
            }
        }
        if body.len() as u64 > MAX_FILE { return Err("signature exceeds readable size limit; previous file preserved".into()); }
        Ok(body)
    }
    /// One prediction checked against a measurement (confirmation or `--verify`); the last 200 are kept.
    pub fn note_predcheck(&mut self, src: &str, phase: &str, goal: &str, mu: f64, sd: f64, obs: f64) {
        self.note_predcheck_in(self.now, src, phase, goal, mu, sd, obs);
    }
    /// [`Calibration::note_predcheck`] for the checks of session `sess`: the id is what
    /// `predcheck_optimism` groups by. `self.now` is the time the signature was loaded, the same for
    /// every session of one process: with `--sessions N` (and every boot calibration) all N sessions'
    /// checks of a phase fell into one group, so a night of eight sessions counted as one piece of
    /// evidence and the optimism warning (6 groups) could not come from it.
    #[allow(clippy::too_many_arguments)]
    pub fn note_predcheck_in(&mut self, sess: u64, src: &str, phase: &str, goal: &str, mu: f64, sd: f64, obs: f64) {
        if !(mu.is_finite() && sd.is_finite() && sd > 0.0 && obs.is_finite()) { return; }
        let r = |x: f64| (x * 10_000.0).round() / 10_000.0;
        self.predcheck.push(json!({"t": self.now, "sess": sess, "src": src, "phase": phase, "goal": goal, "mu": r(mu), "sd": r(sd), "obs": r(obs)}));
        let drop = self.predcheck.len().saturating_sub(KEEP_PREDCHECK);
        self.predcheck.drain(..drop);
    }
    /// Of the last `last` checks: how many, the share inside ±2 sd (the tolerance the checks use,
    /// ~95 % when the intervals are honest) and a PIT histogram (Φ(z) in five bins; flat = calibrated,
    /// U = intervals too narrow, hump = too wide). None without checks.
    pub fn predcheck_summary(&self, last: usize) -> Option<(usize, f64, [usize; 5])> {
        let zs: Vec<f64> = self.predcheck.iter().rev().take(last).filter_map(|c| {
            let (mu, sd, obs) = (c["mu"].as_f64()?, c["sd"].as_f64()?, c["obs"].as_f64()?);
            (sd > 0.0).then_some((obs - mu) / sd)
        }).collect();
        if zs.is_empty() { return None; }
        let mut pit = [0usize; 5];
        for z in &zs { pit[((model::norm_cdf(*z) * 5.0) as usize).min(4)] += 1; }
        let inside = zs.iter().filter(|z| z.abs() <= 2.0).count();
        Some((zs.len(), inside as f64 / zs.len() as f64, pit))
    }
    /// Whether the predictions of the last `last` checks ran optimistic: (mean z, groups), z =
    /// (measured - predicted) / sd, when at least 6 groups average below -0.5 and more than two
    /// standard errors under 0. A group is one calibration run's checks of one phase: its goals
    /// share their runs, so their checks are one piece of evidence, not four. The configuration
    /// checked is the one predicted best, so its prediction is biased upwards by selection (winner's
    /// curse); `predcheck_summary`'s share inside ±2 sd does not show a bias of half an sd.
    pub fn predcheck_optimism(&self, last: usize) -> Option<(f64, usize)> {
        let mut by: BTreeMap<(u64, &str), (f64, f64)> = BTreeMap::new();
        for c in self.predcheck.iter().rev().take(last) {
            let (Some(mu), Some(sd), Some(obs)) = (c["mu"].as_f64(), c["sd"].as_f64(), c["obs"].as_f64()) else { continue };
            if sd <= 0.0 { continue; }
            // Records written before `sess` existed carry the load time only.
            let group = c["sess"].as_u64().or_else(|| c["t"].as_u64()).unwrap_or(0);
            let e = by.entry((group, c["phase"].as_str().unwrap_or(""))).or_default();
            e.0 += (obs - mu) / sd;
            e.1 += 1.0;
        }
        let z: Vec<f64> = by.values().map(|(s, n)| s / n).collect();
        if z.len() < 6 { return None; }
        let n = z.len() as f64;
        let mean = z.iter().sum::<f64>() / n;
        let se = (z.iter().map(|x| (x - mean).powi(2)).sum::<f64>() / (n - 1.0) / n).sqrt();
        (mean < -0.5 && mean + 2.0 * se < 0.0).then_some((mean, z.len()))
    }
    /// Additional risk for a matching goal/phase/context, not a correction to the
    /// stored measurements. Use only independent design confirmations: verify may
    /// use custom weights/presets. Legacy checks without a session or surviving
    /// context rows are diagnostic only, not actionable.
    pub fn predcheck_penalty(&self, phase: Phase, goal: &str) -> Option<(f64, usize)> {
        let target = self.target_cx.borrow();
        let cx = target.as_deref()?;
        let mut by = BTreeMap::<u64, f64>::new();
        let active = self.active_bv(phase);
        let kernel = major_minor(&self.kernel);
        for c in self.predcheck.iter().rev() {
            if c["src"].as_str() != Some("confirm") || c["phase"].as_str() != Some(phase.name()) || c["goal"].as_str() != Some(goal) { continue; }
            let (Some(sess), Some(mu), Some(sd), Some(obs)) = (c["sess"].as_u64(), c["mu"].as_f64(), c["sd"].as_f64(), c["obs"].as_f64()) else { continue; };
            if by.contains_key(&sess) || sd <= 0.0 { continue; }
            if !self.env.is_empty() && self.sess_env.get(&sess).map(String::as_str) != Some(self.env.as_str()) { continue; }
            let z = (mu - obs) / sd;
            if !z.is_finite() { continue; }
            let mut rows = self.rows.iter().filter(|r| r.sess == sess && r.phase == phase && !r.field);
            // Do not borrow evidence from a different power/firmware context.
            let matches = |r: &Row| r.cx == cx && r.bv == active && (kernel.is_empty() || major_minor(&r.kernel) == kernel);
            if !rows.next().is_some_and(matches) || !rows.all(matches) { continue; }
            by.insert(sess, z);
            if by.len() == 20 { break; }
        }
        let z: Vec<f64> = by.values().copied().collect();
        model::optimism_penalty(&z).map(|p| (p, z.len()))
    }
    /// Notes the quality record of a finished design session (the last `KEEP_QUALITY` are kept).
    pub fn note_quality(&mut self, q: Value) {
        self.quality.push(q);
        let drop = self.quality.len().saturating_sub(KEEP_QUALITY);
        self.quality.drain(..drop);
    }
    /// Bytes the storage suite wrote on `day` (UTC day number), as recorded in the signature by older versions.
    pub fn io_written(&self, day: u64) -> u64 { self.io_days.get(&day).copied().unwrap_or(0) }
    /// Adds `bytes` written by the storage suite on `day`; days older than `KEEP_IO_DAYS` are dropped.
    pub fn note_io(&mut self, day: u64, bytes: u64) {
        *self.io_days.entry(day).or_default() += bytes;
        self.io_days.retain(|d, _| *d + KEEP_IO_DAYS > day);
    }
    /// Records the environment session `sess` runs in.
    pub fn note_env(&mut self, sess: u64, hash: &str, env: Value) {
        self.envs.insert(hash.to_owned(), env);
        self.sess_env.insert(sess, hash.to_owned());
        // Environments no kept session refers to any more.
        let used: BTreeSet<String> = self.sess_env.values().cloned().collect();
        self.envs.retain(|h, _| used.contains(h));
    }
    /// `env_weight` of session `sess`'s environment against the current one.
    pub fn row_env_weight(&self, sess: u64) -> f64 {
        match (self.envs.get(&self.env), self.sess_env.get(&sess).and_then(|h| self.envs.get(h))) {
            (Some(c), Some(r)) => env_weight(c, r),
            _ => 1.0,
        }
    }
    /// Design rows per environment weight below 1: [(weight, rows)], for the reports.
    pub fn env_spread(&self) -> Vec<(f64, usize)> {
        let mut m: BTreeMap<u64, usize> = BTreeMap::new();
        for r in self.rows.iter().filter(|r| !r.field) {
            let w = self.row_env_weight(r.sess);
            if w < 1.0 { *m.entry((w * 100.0).round() as u64).or_default() += 1; }
        }
        m.into_iter().map(|(w, n)| (w as f64 / 100.0, n)).collect()
    }
    /// Protocol provenance for historical baseline/quality records: prefer
    /// their explicit tag; otherwise infer only from a unanimous surviving
    /// session/phase. An orphan or mixed legacy record is not comparable.
    pub fn record_bench_version(&self, record: &Value) -> Option<u8> {
        let phase = Phase::ALL.into_iter().find(|p| record["phase"] == p.name())?;
        if let Some(v) = record.get("bv") {
            let bv = u8::try_from(v.as_u64()?).ok()?;
            return known_protocol(phase, bv).then_some(bv);
        }
        let sess = record["sess"].as_u64()?;
        let mut rows = self.rows.iter().filter(|r| r.phase == phase && r.sess == sess && !r.field);
        let bv = rows.next()?.bv;
        (known_protocol(phase, bv) && rows.all(|r| r.bv == bv)).then_some(bv)
    }

    /// Reference-run scatter per metric on this machine (relative robust sd, i.e. the sd of the log
    /// value): the median over the recorded sessions of `phase` read from `src`. What a session with
    /// few reference runs of its own weighs its metrics by.
    pub fn ref_log_sd(&self, phase: Phase, src: PowerSrc) -> BTreeMap<Metric, f64> {
        self.ref_log_sd_for(phase, src, bench_version(phase))
    }

    fn ref_log_sd_for(&self, phase: Phase, src: PowerSrc, bv: u8) -> BTreeMap<Metric, f64> {
        let past: Vec<&Map<String, Value>> = self.baselines.iter()
            .filter(|b| b["phase"] == phase.name() && b["src"] == src.name() && self.record_bench_version(b) == Some(bv))
            .filter_map(|b| b["m"].as_object()).collect();
        Metric::ALL.into_iter().filter_map(|m| {
            let mut v: Vec<f64> = past.iter().filter_map(|x| {
                let a = x.get(m.name())?.as_array()?;
                let (med, sd) = (a.first()?.as_f64()? + m.eps(), a.get(1)?.as_f64()?);
                (med > 0.0 && sd.is_finite()).then_some(sd / med)
            }).collect();
            median(&mut v).map(|s| (m, s))
        }).collect()
    }
    /// Notes a session's reference level (replacing that session and phase's earlier record; the
    /// last `KEEP_BASELINES` are kept).
    pub fn note_baseline(&mut self, b: Value) {
        self.baselines.retain(|x| !(x["sess"] == b["sess"] && x["phase"] == b["phase"]));
        self.baselines.push(b);
        let drop = self.baselines.len().saturating_sub(KEEP_BASELINES);
        self.baselines.drain(..drop);
    }
    /// Metrics of `b` whose reference level left the history of earlier sessions in the same phase,
    /// context and power source: |level - median| > BASELINE_Z x MAD (at least 1 % of the level),
    /// with >= 3 earlier sessions. Returns (metric, relative deviation).
    pub fn baseline_shift(&self, b: &Value) -> Vec<(String, f64)> {
        let Some(bv) = self.record_bench_version(b) else { return Vec::new() };
        let past: Vec<&Value> = self.baselines.iter().filter(|x| x["sess"] != b["sess"] && x["phase"] == b["phase"]
            && x["cx"] == b["cx"] && x["src"] == b["src"] && self.record_bench_version(x) == Some(bv)).collect();
        let mut out = Vec::new();
        for (m, cur) in b["m"].as_object().into_iter().flatten() {
            let Some(cur) = cur[0].as_f64() else { continue };
            let mut h: Vec<f64> = past.iter().filter_map(|x| x["m"][m][0].as_f64()).collect();
            if h.len() < 3 { continue; }
            let Some(med) = median(&mut h) else { continue };
            let mut d: Vec<f64> = h.iter().map(|x| (x - med).abs()).collect();
            let mad = (1.4826 * median(&mut d).unwrap_or(0.0)).max(0.01 * med.abs());
            if med != 0.0 && (cur - med).abs() > BASELINE_Z * mad { out.push((m.clone(), (cur - med) / med)); }
        }
        out
    }
    /// The newest session's baseline shift, as a note (None when it is in line with its history).
    pub fn baseline_note(&self) -> Option<String> {
        let b = self.baselines.last()?;
        let sh = self.baseline_shift(b);
        if sh.is_empty() { return None; }
        let list: Vec<String> = sh.iter().map(|(m, r)| format!("{m} {:+.1} %", r * 100.0)).collect();
        Some(format!("Baseline: in the last {} session the reference runs left their history ({}): the machine may not be in its usual state (thermal paste, firmware, a new background service, power mode).",
                     b["phase"].as_str().unwrap_or("?"), list.join(", ")))
    }
    /// One line per phase about what the model rests on: runs and sessions, fit quality, how much
    /// its intervals had to be widened to stay honest, and how old the newest measurement is.
    /// Empty without design rows.
    pub fn evidence_lines(&self) -> Vec<String> {
        let mut out = Vec::new();
        let mm = major_minor(&self.kernel);
        for ph in Phase::ALL {
            let active = self.active_bv(ph);
            let total = self.rows.iter().filter(|r| r.phase == ph && !r.field).count();
            let rows: Vec<&Row> = self.rows.iter().filter(|r| r.phase == ph && !r.field && protocol_compatible(ph, r.bv, false, active)).collect();
            if total == 0 { continue; }
            if rows.is_empty() { out.push(format!("{}: no compatible design rows (benchmark {active}; {total} excluded)", ph.name())); continue; }
            let sess: BTreeSet<u64> = rows.iter().map(|r| r.sess).collect();
            let newest = rows.iter().map(|r| r.t).max().unwrap_or(0);
            let age_d = self.now.saturating_sub(newest) as f64 / 86_400.0;
            let other_k = rows.iter().filter(|r| !self.kernel.is_empty() && major_minor(&r.kernel) != mm).count();
            let mut s = format!("{}: {} run(s) in {} session(s), newest {}", ph.name(), rows.len(), sess.len(),
                                if self.now == 0 || newest == 0 { "?".to_owned() } else if age_d < 1.0 { "today".to_owned() } else { format!("{age_d:.0} day(s) old") });
            if let Some(pf) = self.phase_fit(ph) {
                // Per objective: an average hid an objective the model cannot predict at all behind good ones.
                let fits: Vec<(&str, &Arc<Fit>)> = OBJECTIVES.iter().zip(&pf.fits).filter_map(|(n, f)| Some((*n, f.as_ref()?))).collect();
                if !fits.is_empty() {
                    let list = |f: fn(&Fit) -> f64, pct: bool| fits.iter().filter(|(_, x)| f(x).is_finite())
                        .map(|(n, x)| if pct { format!("{n} {:.0} %", f(x) * 100.0) } else { format!("{n} {:.2}", f(x)) }).collect::<Vec<_>>().join(", ");
                    s.push_str(&format!(", model R² {}, 90 % intervals hold {}", list(|f| f.loo_r2, false), list(|f| f.cover90, true)));
                    let out = list(|f| f.loso_r2, false);
                    if out.is_empty() { s.push_str("; not checked against a left-out session (needs more sessions)"); }
                    else { s.push_str(&format!("; in a left-out session R² {out}, intervals hold {}", list(|f| f.loso_cover, true))); }
                    let poor = unpredicted(&pf.fits);
                    if !poor.is_empty() {
                        s.push_str(&format!("; {}: another session is predicted no better than by its average - too few or too noisy runs, measure this phase again", poor.join(", ")));
                    }
                    let infl = fits.iter().map(|(_, f)| f.var_scale).fold(1.0f64, f64::max);
                    if infl > 1.05 { s.push_str(&format!(", uncertainty widened x{:.2} (the model is less sure than its fit claims)", infl.sqrt())); }
                }
            }
            let causes = self.weight_causes(ph);
            if !causes.is_empty() {
                s.push_str(&format!("; runs that count less: {}", causes.iter().map(|(k, n, w)| format!("{n} {k} (x{w:.2})")).collect::<Vec<_>>().join(", ")));
            }
            let back = self.recovered(ph);
            if back > 0 { s.push_str(&format!("; {back} earlier run(s) count in full again (brightness on AC, full power budget)")); }
            s.push_str(&format!("; benchmark {active}, {} incompatible rows excluded", total - rows.len()));
            if other_k > 0 { s.push_str(&format!("; {other_k} run(s) on another kernel count x{OTHER_KERNEL:.2}")); }
            if age_d > 120.0 { s.push_str("; old - a fresh calibration session is due"); }
            out.push(s);
        }
        for (w, n) in self.env_spread() { out.push(format!("Environment: {n} run(s) from another BIOS/microcode/boot parameters count x{w:.2}.")); }
        if let Some(n) = self.baseline_note() { out.push(n); }
        out
    }
}

/// Result of reading the signature file (see `Calibration::load_checked`).
pub enum Loaded {
    Ok(Calibration),
    /// No signature yet.
    Missing,
    /// A signature of other hardware (product, CPU or RAM differ).
    OtherHardware,
    /// The file cannot be used (reason); the backup was this machine's and is returned instead.
    FromBackup(Calibration, String),
    /// The file cannot be used and there is no usable backup.
    Damaged(String),
}

/// Dose-response curve of a numeric knob: measured points (value, effects)
/// in log2(value + 1) space, linearly interpolated between neighbours.
/// Returns interpolated candidates at the geometric midpoints between
/// measured values; their evidence weight is half the weaker neighbour's.
pub fn curve(points: &[(i64, Measured)]) -> Vec<(i64, Measured)> {
    // 0 switches a feature off: no dose lies between it and the next level.
    let mut p: Vec<&(i64, Measured)> = points.iter().filter(|(v, _)| *v >= 0).collect();
    p.sort_by_key(|(v, _)| *v);
    let mut out = Vec::new();
    for w in p.windows(2) {
        let ((a, ma), (b, mb)) = (w[0], w[1]);
        if *a <= 0 || b - a < 2 { continue; }
        let mid = (((*a as f64 + 1.0) * (*b as f64 + 1.0)).sqrt() - 1.0).round() as i64;
        if mid <= *a || mid >= *b { continue; }
        let t = ((mid as f64 + 1.0).log2() - (*a as f64 + 1.0).log2()) / ((*b as f64 + 1.0).log2() - (*a as f64 + 1.0).log2());
        let lerp = |x: Option<f64>, y: Option<f64>| Some(x? + (y? - x?) * t);
        let (x, y) = (ma.objectives(), mb.objectives());
        out.push((mid, Measured { n: ma.n.min(mb.n) * 0.5, ..Measured::of(std::array::from_fn(|i| lerp(x[i], y[i])), std::array::from_fn(|i| ma.ns[i].min(mb.ns[i]) * 0.5)) }));
    }
    out
}

/// Bytes the storage suite wrote per UTC day, with the runs still open. A run reserves its estimate
/// (day it started, unique id) and saves the ledger before it writes; once it ends its reservation is
/// settled once with the measured bytes. A run that never ended (crash, power loss, a failed restore)
/// keeps its estimate charged to its day. A new day starts from that day's own total.
#[derive(Clone, Debug, Default, PartialEq)]
pub struct IoLedger { pub days: BTreeMap<u64, u64>, pub open: BTreeMap<String, (u64, u64)> }

impl IoLedger {
    pub fn from_json(v: &Value) -> IoLedger {
        let mut l = IoLedger::default();
        for (d, b) in v["days"].as_object().into_iter().flatten() {
            if let (Ok(d), Some(b)) = (d.parse::<u64>(), b.as_u64()) { l.days.insert(d, b); }
        }
        for (id, r) in v["open"].as_object().into_iter().flatten() {
            if let (Some(d), Some(b)) = (r[0].as_u64(), r[1].as_u64()) { l.open.insert(id.clone(), (d, b)); }
        }
        l
    }
    pub fn to_json(&self) -> Value {
        json!({"days": self.days.iter().map(|(d, b)| (d.to_string(), json!(b))).collect::<Map<_, _>>(),
               "open": self.open.iter().map(|(id, (d, b))| (id.clone(), json!([d, b]))).collect::<Map<_, _>>()})
    }
    /// No file is an empty ledger. A file that cannot be read may hold today's writes: an error on the day it
    /// was last written (the storage suite then stays off), an empty ledger from the next day on.
    pub fn load(path: &str) -> Result<IoLedger, String> {
        let meta = match std::fs::symlink_metadata(path) {
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => return Ok(IoLedger::default()),
            other => other,
        };
        if let Some(v) = crate::read_root_file(path, 1 << 20).and_then(|t| serde_json::from_str::<Value>(&t).ok()).filter(|v| v["days"].is_object()) {
            return Ok(Self::from_json(&v));
        }
        let day = |t: std::time::SystemTime| t.duration_since(std::time::UNIX_EPOCH).map_or(0, |d| d.as_secs() / 86_400);
        match meta.and_then(|m| m.modified()) {
            Ok(t) if day(t) < day(std::time::SystemTime::now()) => Ok(IoLedger::default()),
            _ => Err(format!("{path}: today's write record cannot be read")),
        }
    }
    pub fn save(&self, path: &str) -> Result<(), String> {
        crate::secure_dir("/var/lib/centurion")?;
        crate::write_root_file(path, self.to_json().to_string().as_bytes())
    }
    /// Settled bytes of `day` plus the reservations of runs started that day and not settled.
    pub fn written(&self, day: u64) -> u64 {
        self.days.get(&day).copied().unwrap_or(0) + self.open.values().filter(|(d, _)| *d == day).map(|(_, b)| b).sum::<u64>()
    }
    pub fn reserve(&mut self, id: &str, day: u64, bytes: u64) {
        self.open.insert(id.to_owned(), (day, bytes));
        self.days.retain(|d, _| *d + KEEP_IO_DAYS > day);
        self.open.retain(|_, (d, _)| *d + KEEP_IO_DAYS > day);
    }
    /// Replaces run `id`'s reservation by the bytes it measured, charged to the day it started.
    /// False (and nothing counted) when it was settled already.
    pub fn settle(&mut self, id: &str, bytes: u64) -> bool {
        let Some((day, _)) = self.open.remove(id) else { return false };
        *self.days.entry(day).or_default() += bytes;
        true
    }
}

#[cfg(test)]
mod tests {
    #[test]
    fn a_damaged_write_ledger_is_not_an_empty_one() {
        use super::*;
        let path = std::env::temp_dir().join(format!("centurion-ledger-{}", std::process::id()));
        let p = path.to_str().unwrap();
        assert_eq!(IoLedger::load(p), Ok(IoLedger::default()), "no file");
        std::fs::write(&path, "{not json").unwrap();
        assert!(IoLedger::load(p).is_err(), "written today");
        let old = std::time::SystemTime::now() - std::time::Duration::from_secs(3 * 86_400);
        std::fs::File::options().write(true).open(&path).unwrap().set_modified(old).unwrap();
        assert_eq!(IoLedger::load(p), Ok(IoLedger::default()), "from an earlier day");
        std::fs::remove_file(path).unwrap();
    }

    #[test]
    fn a_verdict_from_data_holds_only_where_it_was_reached() {
        use super::*;
        let mut c = Calibration::default();
        c.parked.insert("vm.x".into(), json!({"by": "data", "margin": crate::autotune::JOINT_MARGIN, "bv": {}, "sources": ["rapl"], "reference": "60"}));
        let m = crate::autotune::JOINT_MARGIN;
        assert!(c.parked_here("vm.x", m, false, Some("60")));
        assert!(!c.parked_here("vm.x", m, true, Some("60")), "not measured on battery");
        assert!(!c.parked_here("vm.x", m, false, Some("10")), "another reference");
        c.parked.insert("vm.y".into(), json!({"by": "user"}));
        assert!(c.parked_here("vm.y", m, true, Some("1")));
    }

    #[test]
    fn format_10_battery_power_scores_are_masked_when_read() {
        use super::*;
        let row = |phase: Phase, src: PowerSrc, y: [f64; 4]| Row { phase, sess: 1, pos: 0.5, t: 10, kernel: "7.2".into(), cfg: vec![("vm.a".into(), "1".into())], y, w: 1.0,
                                                               bv: BENCH_VERSION, src, cx: String::new(), tc: f64::NAN, budget: None, field: false };
        let mut c = Calibration { rows: vec![row(Phase::Idle, PowerSrc::Battery, [0.1, 0.2, 0.3, f64::NAN]), row(Phase::Idle, PowerSrc::Rapl, [0.1, 0.2, 0.3, f64::NAN]),
                      row(Phase::Load, PowerSrc::Battery, [f64::NAN, f64::NAN, 0.22, f64::NAN]), row(Phase::Load, PowerSrc::Rapl, [f64::NAN, f64::NAN, 0.22, f64::NAN]),
                      row(Phase::Dev, PowerSrc::Battery, [f64::NAN, f64::NAN, 0.05, f64::NAN]), row(Phase::Load, PowerSrc::Rapl, [0.1, 0.1, 0.22, 0.0])], ..Default::default() };
        c.hyp.insert("idle2b".into(), vec![0.0; 8]);
        let mut v = c.to_json();
        assert_eq!(v["version"], json!(SIGNATURE_VERSION));
        // Read back as written: nothing masked.
        let now = Calibration::from_json(&v);
        assert_eq!(now.rows.len(), 6);
        assert_eq!(now.masked_battery_power_rows, 0);
        assert!((now.rows[0].y[2] - 0.3).abs() < 1e-12);
        // The same file as format 10: the battery idle power score goes, the row's others stay; the
        // battery and fast-scan load rows (power only) go; DEV, AC and full rows are untouched.
        v["version"] = json!(10);
        for h in v["hyp"].as_object_mut().unwrap().values_mut() { *h = json!([0.1, 0.1, 0.1, 0.1, 0.1, 0.1, 0.1, 0.1]); }
        let old = Calibration::from_json(&v);
        assert_eq!(old.masked_battery_power_rows, 2);
        let mut migrated = Calibration::from_json(&old.to_json());
        assert_eq!(migrated.masked_battery_power_rows, 2, "an unrelated signature save preserves the warning");
        migrated.refresh_battery_power_warning(1);
        assert_eq!(migrated.masked_battery_power_rows, 2, "legacy or AC evidence cannot clear the warning");
        let mut candidate = row(Phase::Idle, PowerSrc::Battery, [0.0, 0.0, 0.1, f64::NAN]);
        candidate.sess = 2;
        migrated.rows.push(candidate.clone());
        migrated.refresh_battery_power_warning(2);
        assert_eq!(migrated.masked_battery_power_rows, 2, "a candidate alone cannot clear the warning");
        candidate.cfg.clear();
        migrated.rows.push(candidate);
        migrated.refresh_battery_power_warning(2);
        assert_eq!(migrated.masked_battery_power_rows, 0);
        assert_eq!(old.rows.len(), 4, "{:?}", old.rows.iter().map(|r| (r.phase, r.src, r.y)).collect::<Vec<_>>());
        assert!(old.rows[0].y[2].is_nan() && (old.rows[0].y[0] - 0.1).abs() < 1e-12);
        assert!((old.rows[1].y[2] - 0.3).abs() < 1e-12, "AC idle power stays");
        assert!(old.rows.iter().any(|r| r.phase == Phase::Dev && (r.y[2] - 0.05).abs() < 1e-12), "DEV stays");
        assert!(old.rows.iter().any(|r| r.phase == Phase::Load && (r.y[2] - 0.22).abs() < 1e-12 && r.y[0] == 0.1), "full load row stays");
        assert!(!old.hyp.contains_key("idle2b"), "the battery power model's kept scales go with its rows");
    }
    #[test]
    fn io_reservations_survive_an_interrupted_session() {
        const MIB: u64 = 1 << 20;
        let (budget, est, day) = (1024 * MIB, 384 * MIB, 20_000);
        let mut l = IoLedger::default();
        // Two runs reserved and saved; the process dies before either settles.
        l.reserve("a", day, est);
        l.reserve("b", day, est);
        let l = IoLedger::from_json(&l.to_json());
        // The restart sees both: a third 384 MiB run would pass the 1 GiB budget.
        assert!(l.written(day) + est > budget);
        // Settled once only, with the measured bytes, on the day the run started.
        let mut l = l;
        assert!(l.settle("a", 300 * MIB));
        assert!(!l.settle("a", 300 * MIB));
        assert_eq!(l.written(day), 300 * MIB + est);
        // After midnight the new day starts from its own total; the open run stays on its day.
        assert_eq!(l.written(day + 1), 0);
        assert!(l.settle("b", 10 * MIB));
        assert_eq!((l.written(day), l.written(day + 1)), (310 * MIB, 0));
    }
    use super::*;
    fn s(pairs: &[(Metric, f64)]) -> Sample { pairs.iter().copied().collect() }
    fn m(lat: f64, thr: f64) -> Measured { Measured { lat: Some(lat), thr: Some(thr), pwr: None, mem: None, n: 1.0, ns: [1.0; 4] } }

    /// Every EEVDF/scheduler feature bit in the table is either measured by the calibration or named in
    /// EXCLUDED with a reason: a new bit cannot silently fall out of (or into) the plan.
    #[test]
    fn every_sched_feature_bit_is_measured_or_excluded() {
        use crate::tune::{Target, TUNABLES};
        let mut measured = 0;
        for t in TUNABLES.iter().filter(|t| matches!(t.target, Target::SchedFeature(_))) {
            assert!(t.key.starts_with("sched.feat_") && t.debugfs && t.group == "Scheduler", "{}", t.key);
            if !excluded(t.key) {
                assert!(!phases_for(t.key, t.group).is_empty(), "{} is neither measured nor excluded", t.key);
                measured += 1;
            }
        }
        // 12 bits were measured before; PICK_BUDDY, DELAY_ZERO, WA_IDLE, WA_WEIGHT, WA_BIAS, UTIL_EST, NI_RANDOM joined them,
        // then ATTACH_AGE_LOAD, NONTASK_CAPACITY, LB_MIN, NI_RATE, and PARANOID_AVG.
        assert_eq!(measured, 12 + 7 + 4 + 1);
        assert!(excluded("sched.feat_hrtick_dl"));
    }

    #[test]
    fn fingerprint_ram_tolerance_has_no_signed_overflow() {
        let mk = |ram_mib| Fingerprint { product: "Legion".into(), cpu: "Ryzen".into(), ram_mib, bios: String::new() };
        assert!(mk(32768).matches(&mk(33000)));
        assert!(!mk(32768).matches(&mk(35000)));
        assert!(!mk(u64::MAX).matches(&mk(0)));
        assert!(mk(u64::MAX).matches(&mk(u64::MAX)));
        assert!(!mk(0).matches(&mk(u64::MAX)));
    }

    #[test]
    fn effects_sign_noise_and_fold() {
        let refs = vec![s(&[(Metric::MemBwGbs, 50.0), (Metric::WakeP99Us, 100.0)]), s(&[(Metric::MemBwGbs, 51.0), (Metric::WakeP99Us, 102.0)]),
                        s(&[(Metric::MemBwGbs, 49.0), (Metric::WakeP99Us, 98.0)])];
        let cands = vec![s(&[(Metric::MemBwGbs, 60.0), (Metric::WakeP99Us, 101.0)]), s(&[(Metric::MemBwGbs, 61.0), (Metric::WakeP99Us, 99.0)]),
                         s(&[(Metric::MemBwGbs, 59.0), (Metric::WakeP99Us, 100.0)])];
        let e = metric_effects(&refs, &cands);
        assert!((e[&Metric::MemBwGbs] - 0.2).abs() < 1e-9);
        assert_eq!(e[&Metric::WakeP99Us], 0.0);
        let f = fold(&e);
        assert!((f.thr.unwrap() - 0.2).abs() < 1e-9 && f.lat == Some(0.0) && f.pwr.is_none());
        let e2 = metric_effects(&[s(&[(Metric::CpuEff, 10.0)])], &[s(&[(Metric::CpuEff, 12.0)])]);
        assert!((e2[&Metric::CpuEff] - 0.2).abs() < 1e-9, "work per joule: higher is better");
    }

    #[test]
    fn a_barely_measured_phase_does_not_take_the_say_of_a_well_measured_one() {
        let (v, n) = blend_phases((0.2, 30.0), (-0.2, 0.5), 0.5);
        assert!(v.unwrap() > 0.09 && n > 1.0, "{v:?} {n}");
        // The same evidence in both: the plain blend. None in either: the plain blend, worth nothing.
        let (v, n) = blend_phases((0.2, 4.0), (-0.1, 4.0), 0.25);
        assert!((v.unwrap() - 0.125).abs() < 1e-12 && (n - 4.0).abs() < 1e-9);
        let (v, n) = blend_phases((0.2, 0.0), (-0.1, 0.0), 0.25);
        assert!((v.unwrap() - 0.125).abs() < 1e-12 && n == 0.0);
        // Evidence for a goal is that of the objectives it weighs.
        let m = Measured::of([None, Some(0.1), None, Some(0.0)], [9.0, 8.0, 7.0, 0.1]);
        assert_eq!((m.evidence([1.0, 1.0, 1.0, 0.0]), m.evidence([1.0, 1.0, 1.0, 1.0]), m.n), (8.0, 0.1, 0.1));
        assert_eq!(m.evidence([1.0, 0.0, 1.0, 0.0]), 0.0, "nothing measured that the goal weighs");
    }

    #[test]
    fn signature_accumulates_weights_and_migrates() {
        let now = 400 * 86_400;
        let mut c = Calibration { kernel: "7.2.8".into(), now, ..Default::default() };
        c.add("k", "128", "1024", Phase::Idle, Some(m(0.0, 0.10)), ( false, now, "7.2.8"));
        c.add("k", "128", "1024", Phase::Idle, Some(m(0.0, 0.30)), ( false, now - HALF_LIFE_DAYS as u64 * 86_400, "7.2.1"));
        c.add("k", "128", "1024", Phase::Load, Some(m(-0.2, 0.0)), ( false, now, "7.2.8"));
        c.add("k", "128", "256", Phase::Idle, Some(m(0.0, 0.04)), ( false, now, "7.2.8"));
        c.add("k", "128", "4096", Phase::Load, None, ( true, now, "7.2.8"));
        // Newest weighs 1, the one a half-life old 0.5 -> (0.10 + 0.15) / 1.5.
        let i = c.get_phase("k", "128", "1024", Phase::Idle).unwrap();
        assert!((i.thr.unwrap() - 0.25 / 1.5).abs() < 1e-9 && (i.n - 1.5).abs() < 1e-9);
        // Another kernel counts `OTHER_KERNEL`.
        let mut c2 = c.clone();
        c2.kernel = "7.3.0".into();
        assert!((c2.get_phase("k", "128", "256", Phase::Idle).unwrap().n - OTHER_KERNEL).abs() < 1e-9);
        // Blend + rebase + unsafe + roundtrip.
        let b = c.get("k", "128", "1024", Blend { load: 0.6, io: 1.0 }).unwrap();
        // Mixed into any estimate, the blend gives what the phases give mixed in one by one, each by its
        // own evidence (idle 1.5 runs, load 1).
        for est in [0.0, 0.3, -1.0] {
            let mix = |n: f64, v: f64| (n * v + est) / (n + 1.0);
            assert!((mix(b.ns[0], b.lat.unwrap()) - (0.4 * mix(1.5, 0.0) + 0.6 * mix(1.0, -0.2))).abs() < 1e-9);
        }
        assert!((c.get_phase("k", "256", "1024", Phase::Idle).unwrap().thr.unwrap() - (0.25 / 1.5 - 0.04)).abs() < 1e-9);
        assert!(c.is_unsafe("k", "4096"));
        let mut back = Calibration::from_json(&c.to_json());
        back.kernel = c.kernel.clone(); back.now = now;
        assert_eq!(back.keys, c.keys);
        assert_eq!(c.coverage("k", Phase::Idle), 3.0);
        // Records beyond KEEP drop the oldest.
        for _ in 0..15 { c.add("k", "128", "256", Phase::Idle, Some(m(0.0, 0.0)), ( false, now, "7.2.8")); }
        assert_eq!(c.keys["k"][0].values["256"].idle.len(), KEEP);
        // Files of an older benchmark set load, but their idle/load records are not kept (the
        // old benchmarks were blind to most CPU and scheduler knobs); unsafe values stay unsafe.
        let v2 = json!({"version": 2, "keys": {"k": {"reference": "a", "values": {"b": {"idle": {"lat": 0.1}, "load": null, "unsafe": false},
                                                                                     "c": {"idle": null, "load": null, "unsafe": true}}}}});
        let c3 = Calibration::from_json(&v2);
        assert!(c3.migrated && c3.get_phase("k", "a", "b", Phase::Idle).is_none() && c3.is_unsafe("k", "c") && !c3.is_unsafe("k", "b"));
        // Version 5: idle/load rows go, IO rows are brought to the summed objective scale; the next write is format 6.
        let row = |ph: u64| json!({"ph": ph, "s": 1, "p": 0.5, "t": 1, "k": "7.2", "w": 1.0, "bv": 3, "c": [["blk.scheduler", "none"]], "y": [0.1, 0.1, 0.1, null]});
        let v5 = json!({"version": 5, "rows": [row(0), row(1), row(2)], "hyp": {"io0": [0.03, 0.03, 0.012, 0.004, 0.004, 0.01]},
                        "strategies": {"idle": ["lean/base"], "io": ["lean/base"]}});
        let c5 = Calibration::from_json(&v5);
        assert_eq!(c5.rows.len(), 1);
        assert!(c5.migrated && c5.rows[0].phase == Phase::Io && c5.rows[0].bv == BENCH_VERSION && c5.hyp.is_empty());
        // x (2, 1.5, 1) to the summed scale, then x (1/2, 2/3, 1) to the family scale (4 latency metrics in 2 families, 3 throughput in 2).
        assert!((c5.rows[0].y[0] - 0.1).abs() < 1e-12 && (c5.rows[0].y[1] - 0.1).abs() < 1e-12 && (c5.rows[0].y[2] - 0.1).abs() < 1e-12);
        assert!(c5.strategies_of(Phase::Idle).is_empty() && c5.strategies_of(Phase::Io).len() == 1);
        let again = Calibration::from_json(&c5.to_json());
        assert!(!again.migrated && again.rows.len() == 1 && again.rows[0].y[0] == c5.rows[0].y[0]);
        assert_eq!((objective_gain(1), objective_gain(2), objective_gain(8)), (1.0, 1.0, 4.0));
    }

    #[test]
    fn curve_and_plan_values() {
        let pts = vec![(10, m(0.0, 0.0)), (40, m(0.2, 0.0)), (160, m(0.1, 0.0))];
        let c = curve(&pts);
        assert_eq!(c.len(), 2);
        let (mid, e) = c[0];
        assert!(mid > 10 && mid < 40 && e.lat.unwrap() > 0.0 && e.lat.unwrap() < 0.2 && (e.n - 0.5).abs() < 1e-9);
        use crate::tune::Kind;
        assert_eq!(generic_values(&Kind::Int { min: 0, max: 100 }, "40", &[]), vec!["20", "80"]);
        assert_eq!(generic_values(&Kind::Int { min: 0, max: 50 }, "40", &[]), vec!["20", "50"]);
        assert!(generic_values(&Kind::Int { min: 0, max: 50 }, "0", &[]).is_empty());
        assert_eq!(generic_values(&Kind::Bool, "1", &[]), vec!["0"]);
        assert_eq!(generic_values(&Kind::Choice, "b", &["a".into(), "b".into(), "c".into()]), vec!["a", "c"]);
        assert!(excluded("cpu.dynamic_epp") && !excluded("cpu.boost"));
        assert_eq!(override_values("vm.percpu_pagelist_high_fraction", "0", 0).unwrap(), vec!["8", "32", "128"]);
        assert_eq!(override_values("blk.max_sectors_kb", "1280", 0).unwrap(), vec!["320", "640"]);
        assert_eq!(phases_for("kernel.nmi_watchdog", "Scheduler"), vec![(Phase::Idle, Benches { idle: true, cpu: true, ..Default::default() })]);
        assert_eq!(phases_for("vm.percpu_pagelist_high_fraction", "Memory").len(), 2);
        assert_eq!(Metric::ALL.iter().filter(|m| m.objective() == Objective::Pwr).count(), 5);
        let mf = override_values("vm.min_free_kbytes", "67584", 32_000_000).unwrap();
        assert!(mf.iter().all(|x| x.parse::<u64>().unwrap() <= 320_000));
        assert!(EXCLUDED.iter().any(|(k, _)| *k == "kernel.watchdog"));
        assert_eq!(phases_for("vm.swappiness", "Memory").len(), 1);
        assert_eq!(phases_for("vm.dirty", "Memory"), vec![(Phase::Io, Benches { io: true, ..Default::default() })]);
        assert_eq!(phases_for("blk.read_ahead_kb", "Storage")[0].0, Phase::Io);
        assert!(phases_for("vm.dirty_writeback_centisecs", "Memory").iter().all(|p| p.0 == Phase::Load), "excluded from the plan, not an IO knob");
        assert_eq!(override_values("blk.read_ahead_kb", "128", 0).unwrap(), vec!["32", "64", "256", "512"]);
        assert_eq!(override_values("blk.nr_requests", "1023", 0).unwrap(), vec!["255", "511"]);
        assert!(override_values("blk.wbt_lat_usec", "2000", 0).unwrap().contains(&"0".to_string()));
        assert_eq!(phases_for("sched.preempt", "Scheduler").len(), 2);
    }

    /// Synthetic design log: `a` (dose ladder) helps a lot, `b` helps nothing; rows carry NaN for unmeasured objectives.
    fn synthetic(c: &mut Calibration) {
        let mut rng = crate::model::Rng::new(5);
        let mut rows = Vec::new();
        for i in 0..60usize {
            let cfg: Cfg = match i % 6 { 0 => vec![], 1 => vec![("vm.a".into(), "16".into())], 2 => vec![("vm.a".into(), "64".into())],
                                           3 => vec![("vm.b".into(), "1".into())], 4 => vec![("vm.a".into(), "64".into()), ("vm.b".into(), "1".into())], _ => vec![("vm.a".into(), "16".into()), ("vm.b".into(), "1".into())] };
            let a = cfg.iter().find(|(k, _)| k == "vm.a").map_or(0.0, |(_, v)| if v == "64" { 0.10 } else { 0.05 });
            let noise = ((rng.unit() + rng.unit()) - 1.0) * 0.03;
            rows.push(Row { phase: Phase::Load, sess: 9, pos: i as f64 / 60.0, t: i as u64 * 5, kernel: String::new(), cfg, y: [a + noise, f64::NAN, f64::NAN, 0.0], w: 1.0, bv: BENCH_VERSION, ..Default::default() });
        }
        c.put_session(Phase::Load, 9, rows);
        c.refs.insert("vm.a".into(), "8".into());
        c.refs.insert("vm.b".into(), "0".into());
    }

    #[test]
    fn imported_launches_roundtrip_by_stable_id() {
        let mut cal = Calibration::default();
        let record = |id: &str, med: f64| json!({"id": id, "game": "game", "start": 100, "med": med});
        cal.add_field_sessions(vec![record("a", 10.0), record("b", 11.0), record("a", 12.0)]);
        let mut saved = cal.to_json();
        saved["rows"] = json!([{"fd": true, "y": [1, 2]}]);
        let loaded = Calibration::from_json(&saved);
        assert_eq!(loaded.field_sessions, vec![record("b", 11.0), record("a", 12.0)]);
        assert!(loaded.rows.is_empty());
    }

    #[test]
    fn rows_roundtrip_and_feed_standalone_effects() {
        let mut c = Calibration::default();
        synthetic(&mut c);
        c.add_unsafe_set(vec![("vm.a".into(), "64".into()), ("vm.b".into(), "1".into())]);
        c.note_strategy(Phase::Load, "lean/base");
        c.note_strategy(Phase::Load, "lean/crowd");
        let back = Calibration::from_json(&c.to_json());
        assert_eq!(back.strategies_of(Phase::Load), ["lean/base", "lean/crowd"]);
        assert!(back.strategies_of(Phase::Idle).is_empty());
        assert_eq!(back.rows.len(), 60);
        assert_eq!(back.rows[1].cfg, c.rows[1].cfg);
        assert!(back.rows[1].y[1].is_nan() && (back.rows[1].y[0] - c.rows[1].y[0]).abs() < 1e-12);
        assert_eq!(back.refs, c.refs);
        assert!(back.unsafe_cfg(&[("vm.a".into(), "64".into()), ("vm.b".into(), "1".into()), ("x".into(), "1".into())]) && !back.unsafe_cfg(&[("vm.a".into(), "64".into())]));
        // Stand-alone effects come from the joint model: the dose ladder is monotone, the inert knob ~0, the untouched objective absent.
        let e64 = back.get("vm.a", "8", "64", Blend { load: 1.0, io: 1.0 }).unwrap();
        let e16 = back.get("vm.a", "8", "16", Blend { load: 1.0, io: 1.0 }).unwrap();
        let eb = back.get("vm.b", "0", "1", Blend { load: 1.0, io: 1.0 }).unwrap();
        assert!(e64.lat.unwrap() > e16.lat.unwrap() && e16.lat.unwrap() > 0.02, "dose-response {e16:?} {e64:?}");
        assert!(e64.lat.unwrap() > 0.07 && eb.lat.unwrap().abs() < 0.03, "{e64:?} {eb:?}");
        assert!(e64.thr.is_none() && e64.n > 1.0);
        assert!(back.has_key("vm.a") && back.key_names().contains(&"vm.b".to_string()) && back.values("vm.a", "8").unwrap().1.len() == 2);
        assert!(back.get("vm.a", "999", "64", Blend { load: 1.0, io: 1.0 }).is_none(), "another reference: not comparable");
        // A changed reference invalidates the rows that used it.
        let mut c2 = back.clone();
        c2.forget_key("vm.a");
        assert!(c2.rows.iter().all(|r| !r.cfg.iter().any(|(k, _)| k == "vm.a")));
    }

    #[test]
    fn io_phase_is_separate_and_scaled_by_storage_weight() {
        let mut c = Calibration::default();
        let mut rng = crate::model::Rng::new(9);
        let mut rows = Vec::new();
        for i in 0..40usize {
            let cfg: Cfg = match i % 4 { 0 => vec![], 1 | 2 => vec![("blk.read_ahead_kb".into(), "512".into())], _ => vec![("blk.nomerges".into(), "2".into())] };
            let ra = cfg.iter().any(|(k, _)| k == "blk.read_ahead_kb");
            let noise = ((rng.unit() + rng.unit()) - 1.0) * 0.02;
            rows.push(Row { phase: Phase::Io, sess: 3, pos: i as f64 / 40.0, t: i as u64, kernel: String::new(), cfg,
                            y: [0.0 + noise, if ra { 0.2 } else { 0.0 } + noise, 0.0, if ra { -0.1 } else { 0.0 }], w: 1.0, bv: BENCH_VERSION, ..Default::default() });
        }
        c.put_session(Phase::Io, 3, rows);
        c.refs.insert("blk.read_ahead_kb".into(), "128".into());
        c.refs.insert("blk.nomerges".into(), "0".into());
        // An old idle row that changed an I/O knob stays out of the idle model.
        c.rows.push(Row { phase: Phase::Idle, sess: 1, pos: 0.0, t: 0, kernel: String::new(), cfg: vec![("blk.nomerges".into(), "2".into())],
                          y: [0.5, 0.5, 0.5, 0.5], w: 1.0, bv: 2, ..Default::default() });
        assert!(c.phase_fit(Phase::Idle).is_none());
        let full = c.get("blk.read_ahead_kb", "128", "512", Blend { load: 0.5, io: 1.0 }).unwrap();
        let half = c.get("blk.read_ahead_kb", "128", "512", Blend { load: 0.5, io: 0.5 }).unwrap();
        assert!(full.thr.unwrap() > 0.12 && (half.thr.unwrap() - full.thr.unwrap() * 0.5).abs() < 1e-9, "{full:?} {half:?}");
        let j = c.joint([0.0, 1.0, 0.0, 0.0], Blend { load: 0.5, io: 0.5 }).unwrap();
        assert!(j.io.is_some() && j.idle.is_none());
        let (mu, _) = j.eval(&[("blk.read_ahead_kb".into(), "512".into())]);
        assert!((mu - half.thr.unwrap()).abs() < 0.03, "joint io term weighs like the per-knob effect: {mu}");
        assert!(c.joint([1.0; 4], Blend { load: 0.5, io: 0.0 }).is_none(), "storage weight 0: no IO model");
        let back = Calibration::from_json(&c.to_json());
        assert_eq!(back.rows.iter().filter(|r| r.phase == Phase::Io).count(), 40);
    }

    #[test]
    fn calibration_fits_serve_autotune_for_a_day() {
        // A calibration's retune, later read by an autotune process: same input key while the day
        // after the phase's newest row lasts (whatever the clock said when each process started),
        // and the kept build is the same model as a fresh fit.
        let mut c = Calibration::default();
        synthetic(&mut c);
        c.now = 100; // the calibration process started before its rows were written
        c.retune(Phase::Load, 1);
        let pf = c.cache.0[pidx(Phase::Load)].borrow().clone().flatten().unwrap();
        let key = c.store_input(Phase::Load).unwrap().3;
        let entry = store_entry(&key, Phase::Load, &pf);
        let mut a = Calibration::from_json(&c.to_json());
        a.invalidate();
        a.now = 295 + 20 * 3600;
        assert_eq!(a.store_input(Phase::Load).unwrap().3, key, "same day: the calibration's input");
        a.fits.0.borrow_mut().on = true;
        a.fits.0.borrow_mut().file = Some(vec![entry]);
        let kept = a.phase_fit(Phase::Load).unwrap();
        assert_eq!(a.fits.0.borrow().log.get(&pidx(Phase::Load)).map(|x| x.0), Some(true), "taken from the store");
        let mut f = Calibration::from_json(&c.to_json());
        f.invalidate();
        f.now = a.now;
        let fresh = f.phase_fit(Phase::Load).unwrap();
        for o in 0..4 {
            assert_eq!(kept.fits[o].as_ref().map(|x| x.meta()), fresh.fits[o].as_ref().map(|x| x.meta()));
        }
        // Scales kept by another version of the model are searched for again, not used as they are.
        let mut older = c.to_json();
        assert!(!Calibration::from_json(&older).hyp.is_empty());
        older["hyp_model"] = json!(model::MODEL_VERSION - 1);
        assert!(Calibration::from_json(&older).hyp.is_empty());
        a.now = 295 + 30 * 3600;
        assert_ne!(a.store_input(Phase::Load).unwrap().3, key, "a day later the rows have aged");
    }
    /// Over the cap of 50 the largest (least restrictive) combinations go, oldest first among equals;
    /// single values and freeze sets stay whatever their age. The cap used to drop the oldest set.
    #[test]
    fn the_unsafe_cap_keeps_single_values_and_freezes() {
        let mut c = Calibration::default();
        let kv = |k: String, v: &str| (k, v.to_string());
        c.add_unsafe_set(vec![kv("vm.single".into(), "1")]);
        c.add_freeze_set(vec![kv("pm.x".into(), "1"), kv("pm.y".into(), "2"), kv("pm.z".into(), "3"), kv("pm.w".into(), "4")]);
        for i in 0..60 { c.add_unsafe_set((0..2 + i % 3).map(|j| kv(format!("vm.k{i}_{j}"), "1")).collect()); }
        assert_eq!(c.unsafe_sets.len(), 50);
        assert!(c.unsafe_cfg(&[kv("vm.single".into(), "1")]), "the oldest set, a single value, stays");
        assert!(c.unsafe_sets.iter().any(|u| u.len() == 4), "the freeze set stays (and it is the largest)");
        // 62 sets: 12 go, all of them 4-value ones (20 such), the oldest first.
        assert_eq!(c.unsafe_sets.iter().filter(|u| u.len() == 4).count(), 1 + 20 - 12, "the largest went first");
        assert!(c.unsafe_sets.iter().filter(|u| u.len() == 2).count() == 20 && c.unsafe_sets.iter().filter(|u| u.len() == 3).count() == 20);
        assert!(!c.unsafe_cfg(&(0..4).map(|j| kv(format!("vm.k2_{j}"), "1")).collect::<Vec<_>>()), "the oldest 4-value set went");
        assert!(c.unsafe_cfg(&(0..4).map(|j| kv(format!("vm.k59_{j}"), "1")).collect::<Vec<_>>()), "the newest stays");
        // A freeze covered by a smaller set later keeps its pin through it; the pin survives a round trip.
        c.add_unsafe_set(vec![kv("pm.x".into(), "1")]);
        assert!(c.unsafe_pinned == vec![vec![kv("pm.x".into(), "1")]]);
        let back = Calibration::from_json(&c.to_json());
        assert_eq!((back.unsafe_sets.len(), back.unsafe_pinned.len()), (c.unsafe_sets.len(), 1));
    }
    /// The brake stopping a configuration once is noted; the same configuration (or one that contains
    /// it / is contained by it) a second time makes the smaller one soft-unsafe; reference runs and
    /// heat do not count; both lists round-trip.
    #[test]
    fn two_brakes_make_a_combination_soft_unsafe() {
        let kv = |k: &str, v: &str| (k.to_string(), v.to_string());
        let mut c = Calibration::default();
        assert_eq!(c.note_brake(&[kv("ctx.heat", "hot")]), None);
        assert_eq!(c.note_brake(&[kv("vm.a", "1"), kv("vm.b", "2"), kv("vm.c", "1")]), None);
        assert_eq!(c.note_brake(&[kv("vm.x", "1")]), None, "an unrelated run");
        let s = c.note_brake(&[kv("vm.b", "2"), kv("vm.a", "1"), kv("ctx.heat", "hot")]).expect("a and b were there both times");
        assert_eq!(s, vec![kv("vm.a", "1"), kv("vm.b", "2")]);
        assert!(c.soft_unsafe_cfg(&[kv("vm.a", "1"), kv("vm.b", "2"), kv("cpu.z", "0")]) && !c.soft_unsafe_cfg(&[kv("vm.a", "1")]));
        assert!(c.avoid_cfg(&[kv("vm.a", "1"), kv("vm.b", "2")]) && !c.unsafe_cfg(&[kv("vm.a", "1"), kv("vm.b", "2")]), "soft, not hard");
        assert_eq!(c.note_brake(&[kv("vm.a", "1"), kv("vm.b", "2")]), None, "already marked");
        let back = Calibration::from_json(&c.to_json());
        assert_eq!((back.brakes.len(), back.soft_unsafe), (4, c.soft_unsafe.clone()));
    }
    /// The screening's scales are kept per objective ("loadh0".."loadh3"); the single summed key of an
    /// older signature only starts each objective's search, and such a build is keyed apart in the store.
    #[test]
    fn screening_scales_are_kept_per_objective() {
        let mut c = Calibration::default();
        synthetic(&mut c);
        c.hyp.insert("loadh".into(), Hyper::START.to_vec());
        let (init, passes, legacy) = c.screen_inits(Phase::Load, None);
        assert!(init.iter().all(|h| *h == Some(Hyper::START)) && passes == [1; 4] && legacy == [true; 4]);
        let k_legacy = c.store_input(Phase::Load).unwrap().3;
        c.retune(Phase::Load, 1);
        assert!(c.hyp.contains_key("loadh0") && c.hyp.contains_key("loadh3") && !c.hyp.contains_key("loadh1"), "objectives with rows: lat, mem");
        let (_, passes, legacy) = c.screen_inits(Phase::Load, None);
        assert_eq!((passes[0], legacy[0], passes[1], legacy[1]), (0, false, 1, true));
        let mut fresh = c.clone();
        fresh.hyp.remove("loadh");
        assert_ne!(fresh.store_input(Phase::Load).unwrap().3, k_legacy);
        let entry = store_entry("k", Phase::Load, &c.phase_fit(Phase::Load).unwrap());
        assert_eq!(entry["screen"].as_array().map(|a| a.len()), Some(4));
    }
    #[test]
    fn joint_blends_phases_by_share() {
        let mut c = Calibration::default();
        synthetic(&mut c);
        let j = c.joint([1.0, 0.0, 0.0, 0.0], Blend { load: 0.5, io: 1.0 }).unwrap();
        assert!(j.idle.is_none() && j.load.is_some());
        let with_a = vec![("vm.a".to_string(), "64".to_string())];
        let (mu, var) = j.eval(&with_a);
        assert!(mu > 0.07 && var > 0.0 && var.sqrt() < 0.05, "{mu} {var}");
        assert!(!c.unsafe_cfg(&[]));
    }

    /// `save`'s body as it was made before `file_body`: Value trees of a trimmed clone.
    fn file_body_by_clone(c: &Calibration) -> Result<Vec<u8>, String> {
        let mut body = serde_json::to_vec(&c.to_json()).unwrap();
        if body.len() as u64 > MAX_FILE * 3 / 4 {
            let mut c = c.clone();
            let mut cap = PHASE_ROWS;
            while body.len() as u64 > MAX_FILE * 3 / 4 && cap.iter().any(|x| *x > 50) {
                cap = cap.map(|x| (x * 4 / 5).max(50));
                c.trim_rows(cap);
                body.clear();
                serde_json::to_writer(&mut body, &c.to_json()).unwrap();
            }
        }
        if body.len() as u64 > MAX_FILE { return Err("too large".into()); }
        Ok(body)
    }

    /// A signature with every kind of field the file holds; `pad` makes each row's configuration longer.
    fn varied_calibration(rows: usize, pad: usize) -> Calibration {
        let mut c = Calibration::default();
        c.refs.insert("vm.a".into(), "0".into());
        let cx = c.add_context(json!({"profile": "performance", "power": "ac", "limits": {"ppt_pl1_spl": 120}}));
        c.add("vm.a", "0", "1", Phase::Idle, Some(Measured { lat: Some(0.1), thr: None, pwr: Some(f64::NAN), mem: Some(-0.0), n: 1.0, ns: [1.0; 4] }), (false, 5, "6.18 çekirdek"));
        c.add("vm.a", "0", "2", Phase::Load, Some(Measured { lat: None, thr: Some(1e-300), pwr: Some(3.0), mem: None, n: 2.0, ns: [2.0; 4] }), (true, 7, ""));
        c.add("blk.\"q\"", "mq-deadline", "none", Phase::Io, None, (true, 9, "k"));
        c.unsafe_sets.push(vec![("vm.a".into(), "9".into())]);
        let long = "x".repeat(pad);
        let phases = [Phase::Idle, Phase::Load, Phase::Io, Phase::Dev];
        for i in 0..rows {
            c.rows.push(Row { phase: phases[i % 4], sess: (i / 50) as u64, pos: i as f64 / 7.0, t: (i as u64 * 37) % 1000, kernel: if i % 3 == 0 { "6.18".into() } else { String::new() },
                cfg: vec![("vm.a".into(), format!("{}{long}", i % 5))], y: [0.01 * i as f64, f64::NAN, f64::INFINITY, -0.5],
                w: 1.0 / (1 + i % 3) as f64, bv: BENCH_VERSION, src: if i % 2 == 0 { PowerSrc::Rapl } else { PowerSrc::Battery },
                cx: if i % 4 == 1 { cx.clone() } else { String::new() }, tc: [f64::NAN, 0.0, 41.27, 63.0][i % 4], budget: (i % 3 == 0).then_some(0.2), field: i % 11 == 0 });
        }
        c
    }

    #[test]
    fn signature_bytes_match_the_value_tree() {
        for c in [Calibration::default(), varied_calibration(0, 0), varied_calibration(97, 3)] {
            let mut body = Vec::new();
            c.write_body(&c.meta_json(), None, &mut body).unwrap();
            assert_eq!(String::from_utf8(body.clone()).unwrap(), String::from_utf8(serde_json::to_vec(&c.to_json()).unwrap()).unwrap());
            assert_eq!(c.file_body().unwrap(), body);
        }
    }

    #[test]
    fn optional_budget_round_trips_and_legacy_remains_missing() {
        let mut c=Calibration::default();
        c.rows.push(Row{budget:Some(-0.237), ..Default::default()});
        c.rows.push(Row{..Default::default()});
        let v=c.to_json();
        assert_eq!(Calibration::from_json(&v).rows[0].budget,Some(-0.237));
        assert_eq!(Calibration::from_json(&v).rows[1].budget,None);
        assert!(v["rows"][1].get("budget").is_none());
    }

    #[test]
    fn trimming_drops_the_oldest_design_rows_of_a_full_phase() {
        let row = |phase, t, field| Row { phase, t, field, ..Default::default() };
        let rows = vec![row(Phase::Idle, 5, false), row(Phase::Load, 1, false), row(Phase::Idle, 2, false), row(Phase::Idle, 1, true), row(Phase::Idle, 3, false)];
        let mut c = Calibration { rows, ..Default::default() };
        assert!(!c.trim_rows([3; 4]));
        assert_eq!(c.rows.iter().map(|r| r.t).collect::<Vec<_>>(), [5, 1, 2, 1, 3], "nothing over: the order stays");
        assert!(c.trim_rows([2; 4]));
        assert_eq!(c.rows.iter().map(|r| (r.phase, r.t, r.field)).collect::<Vec<_>>(),
            [(Phase::Load, 1, false), (Phase::Idle, 1, true), (Phase::Idle, 3, false), (Phase::Idle, 5, false)]);
    }

    #[test]
    fn trimmed_rows_match_trim_rows() {
        let c = varied_calibration(3000, 0);
        for cap in [PHASE_ROWS, [700, 700, 700, 700], [700, 800, 600, 900], [100, 50, 50, 60], [50; 4], [0; 4]] {
            let mut trimmed = c.clone();
            let changed = trimmed.trim_rows(cap);
            let kept = trimmed_rows(&c.rows, cap);
            assert_eq!(kept.is_some(), changed);
            let mut body = Vec::new();
            c.write_body(&c.meta_json(), kept.as_deref(), &mut body).unwrap();
            assert_eq!(body, serde_json::to_vec(&trimmed.to_json()).unwrap(), "cap {cap:?}");
        }
    }

    #[test]
    fn large_signatures_are_cut_like_before() {
        // Under 6 MiB, just over it, well over it, and so large that cutting rows cannot save it.
        let mut huge = varied_calibration(400, 100);
        for i in 0..3000 { huge.add(&format!("key{i}"), "0", &"v".repeat(3000), Phase::Idle, None, (false, 1, "")); }
        for c in [varied_calibration(2000, 1000), varied_calibration(2400, 2300), varied_calibration(4400, 2400), huge.clone()] {
            let rows = c.rows.len();
            let size = serde_json::to_vec(&c.to_json()).unwrap().len() as u64;
            let new = c.file_body();
            assert_eq!(new, file_body_by_clone(&c).map_err(|_| "signature exceeds readable size limit; previous file preserved".to_string()), "{rows} rows, {size} bytes");
            match &new {
                Ok(body) if size <= MAX_FILE * 3 / 4 => assert_eq!(body.len() as u64, size),
                Ok(body) => assert!((body.len() as u64) < size && body.len() as u64 <= MAX_FILE, "{rows} rows, {size} bytes"),
                Err(_) => assert!(size > MAX_FILE),
            }
        }
        assert!(huge.file_body().is_err());
    }

    /// Rows of one phase: `f(i, cfg) -> y` with a fresh session per `per` rows.
    fn mk_rows(phase: Phase, n: usize, per: usize, cfgs: &[Cfg], mut f: impl FnMut(usize, &Cfg) -> ([f64; 4], PowerSrc, String, f64)) -> Vec<Row> {
        (0..n).map(|i| {
            let cfg = cfgs[i % cfgs.len()].clone();
            let (y, src, cx, tc) = f(i, &cfg);
            Row { phase, sess: 100 + (i / per) as u64, pos: (i % per) as f64 / per as f64, t: i as u64 * 7, kernel: String::new(), cfg, y, w: 1.0,
                  bv: BENCH_VERSION, src, cx, tc, budget: None, field: false }
        }).collect()
    }
    fn kv(k: &str, v: &str) -> (String, String) { (k.into(), v.into()) }
    fn noise(rng: &mut crate::model::Rng, sd: f64) -> f64 { ((rng.unit() + rng.unit() + rng.unit()) - 1.5) * sd * 2.0 }

    #[test]
    fn power_models_never_mix_sources() {
        let mut c = Calibration::default();
        c.refs.insert("vm.a".into(), "0".into());
        let cfgs = vec![vec![], vec![kv("vm.a", "1")]];
        let mut rng = crate::model::Rng::new(3);
        let mut rows = mk_rows(Phase::Idle, 40, 20, &cfgs, |_, cf| { let a = !cf.is_empty(); ([0.0, 0.0, if a { 0.10 } else { 0.0 }, f64::NAN], PowerSrc::Rapl, String::new(), f64::NAN) });
        for r in rows.iter_mut() { r.y[2] += noise(&mut rng, 0.004); }
        let bat = mk_rows(Phase::Idle, 30, 15, &cfgs, |_, cf| { let a = !cf.is_empty(); ([0.0, 0.0, if a { 0.03 } else { 0.0 }, f64::NAN], PowerSrc::Battery, String::new(), f64::NAN) });
        for (i, mut r) in bat.into_iter().enumerate() { r.sess += 50; r.y[2] += noise(&mut rng, 0.004); r.t += 10_000 + i as u64; rows.push(r); }
        c.rows = rows;
        let b = Blend { load: 0.0, io: 1.0 };
        c.set_power_pref(PowerSrc::Rapl);
        assert_eq!(c.pwr_source(Phase::Idle), Some(PowerSrc::Rapl));
        let rapl = c.get("vm.a", "0", "1", b).unwrap().pwr.unwrap();
        c.set_power_pref(PowerSrc::Battery);
        assert_eq!(c.pwr_source(Phase::Idle), Some(PowerSrc::Battery));
        let batt = c.get("vm.a", "0", "1", b).unwrap().pwr.unwrap();
        assert!((rapl - 0.10).abs() < 0.02 && (batt - 0.03).abs() < 0.015, "rapl {rapl} battery {batt}");
        // Too few battery rows: the RAPL rows stand in, never a mixture.
        c.rows.retain(|r| r.src == PowerSrc::Rapl || r.t < 10_005);
        c.invalidate();
        assert_eq!(c.pwr_source(Phase::Idle), Some(PowerSrc::Rapl));
        let back = Calibration::from_json(&c.to_json());
        assert!(back.rows.iter().any(|r| r.src == PowerSrc::Battery) && back.rows.iter().any(|r| r.src == PowerSrc::Rapl));
    }

    #[test]
    fn effects_are_read_in_their_context_and_heat_mixture() {
        let mut c = Calibration::default();
        c.refs.insert("cpu.k".into(), "0".into());
        let perf = c.add_context(json!({"profile": "performance", "power": "ac", "limits": {"ppt_pl1_spl": 120}}));
        let quiet = c.add_context(json!({"profile": "quiet", "power": "ac", "limits": {"ppt_pl1_spl": 45}}));
        let cfgs = vec![vec![], vec![kv("cpu.k", "1")], vec![kv("ctx.heat", "hot")], vec![kv("cpu.k", "1"), kv("ctx.heat", "hot")]];
        let mut rng = crate::model::Rng::new(11);
        // Under Performance cpu.k gains 10 % cool and loses 4 % heat-soaked; under Quiet it does nothing.
        let mut rows = Vec::new();
        for (cx, gain, sess0) in [(&perf, true, 0u64), (&quiet, false, 10)] {
            let mut rs = mk_rows(Phase::Load, 96, 24, &cfgs, |_, cf| {
                let k = cf.iter().any(|(a, _)| a == "cpu.k");
                let hot = cf.iter().any(|(a, _)| a == "ctx.heat");
                let y = if gain && k { if hot { -0.04 } else { 0.10 } } else { 0.0 } + if hot { -0.05 } else { 0.0 };
                ([f64::NAN, y, f64::NAN, f64::NAN], PowerSrc::Rapl, cx.clone(), f64::NAN)
            });
            for r in rs.iter_mut() { r.sess += sess0; r.y[1] += noise(&mut rng, 0.006); }
            rows.extend(rs);
        }
        c.rows = rows;
        let b = Blend { load: 1.0, io: 1.0 };
        let eff = |c: &Calibration| c.get("cpu.k", "0", "1", b).unwrap().thr.unwrap();
        let dims = |id: &str| Calibration::ctx_dims(&c.contexts[id]);
        c.set_target(vec![(1.0, dims(&perf))]);
        let p_cool = eff(&c);
        c.set_target(vec![(1.0, dims(&quiet))]);
        let q_cool = eff(&c);
        let mut hot = dims(&perf);
        hot.push(kv("ctx.heat", "hot"));
        c.set_target(vec![(0.5, dims(&perf)), (0.5, hot)]);
        let p_mix = eff(&c);
        assert!((p_cool - 0.10).abs() < 0.025, "performance, cool: {p_cool}");
        assert!(q_cool.abs() < 0.025, "quiet: {q_cool}");
        assert!((p_mix - 0.03).abs() < 0.03, "half heat-soaked: {p_mix}");
        // The joint model agrees and never offers a context pseudo-knob as a decision.
        let j = c.joint([0.0, 1.0, 0.0, 0.0], b).unwrap();
        assert!(j.keys().iter().all(|k| !crate::model::is_ctx(k)) && j.keys().contains(&"cpu.k".to_string()));
        assert!((j.eval(&[kv("cpu.k", "1")]).0 - p_mix).abs() < 0.01);
        assert_eq!(c.ctx_cfg(Phase::Load, &quiet).len() + c.ctx_cfg(Phase::Load, &perf).len(), 2, "one context is the reference (profile + limits differ)");
        let back = Calibration::from_json(&c.to_json());
        assert_eq!(back.contexts.len(), 2);
        assert_eq!(back.rows.iter().filter(|r| r.cx == perf).count(), 96);
    }

    /// The reference context of a phase stays where it was first fixed: more sessions in another
    /// profile do not move it (they did: the most rows won, and every row's coding changed with it);
    /// it moves only when its own rows are gone. Files without the record compute it as before.
    #[test]
    fn context_reference_is_stable() {
        let mut c = Calibration::default();
        let perf = c.add_context(json!({"profile": "performance", "power": "ac"}));
        let quiet = c.add_context(json!({"profile": "quiet", "power": "ac"}));
        let rows = |cx: &str, sess: u64, n: usize| -> Vec<Row> { (0..n).map(|i| Row { phase: Phase::Load, sess, t: sess * 1000 + i as u64, cx: cx.into(), y: [0.0; 4], w: 1.0,
                                                                                   bv: BENCH_VERSION, ..Default::default() }).collect() };
        c.put_session(Phase::Load, 1, rows(&perf, 1, 60));
        assert!(c.ctx_cfg(Phase::Load, &quiet).is_empty() && c.ctx_ref.is_empty(), "one context: nothing to fix yet");
        c.put_session(Phase::Load, 2, rows(&quiet, 2, 30));
        assert_eq!(c.ctx_refs(Phase::Load).get("ctx.profile").map(String::as_str), Some("performance"));
        for s in 3..8 { c.put_session(Phase::Load, s, rows(&quiet, s, 40)); }
        assert_eq!(c.ctx_refs(Phase::Load).get("ctx.profile").map(String::as_str), Some("performance"), "230 quiet rows against 60 do not move it");
        assert_eq!(c.ctx_cfg(Phase::Load, &quiet), vec![("ctx.profile".to_string(), "quiet".to_string())]);
        let back = Calibration::from_json(&c.to_json());
        assert_eq!(back.ctx_refs(Phase::Load), c.ctx_refs(Phase::Load));
        let mut old = c.clone();
        old.ctx_ref.clear();
        assert_eq!(old.ctx_refs(Phase::Load).get("ctx.profile").map(String::as_str), Some("quiet"), "without the record: most rows (the old rule)");
        // Its rows gone: chosen again.
        let mut gone = c.clone();
        gone.rows.retain(|r| r.cx != perf);
        gone.put_session(Phase::Load, 9, rows(&perf, 9, 0));
        let third = gone.add_context(json!({"profile": "balanced", "power": "ac"}));
        gone.put_session(Phase::Load, 10, rows(&third, 10, 5));
        assert_eq!(gone.ctx_refs(Phase::Load).get("ctx.profile").map(String::as_str), Some("quiet"));
    }
    #[test]
    fn a_usb_c_charger_is_its_own_context_and_the_barrel_one_comes_first() {
        let barrel = json!({"profile": "performance", "power": "ac", "limits": {"ppt_pl1_spl": 115}, "fan": "full", "co": "reset"});
        let mut usb = barrel.clone();
        usb["adapter"] = json!("usb-c 140 W");
        let lim = |d: &Value| Calibration::ctx_dims(d).into_iter().find(|(k, _)| k == "ctx.limits").map(|x| x.1);
        assert_ne!(lim(&barrel), lim(&usb));
        // Barrel contexts keep the id they had before the adapter was recorded.
        assert_eq!(lim(&barrel).unwrap(), format!("L{:06x}", crate::model::fnv(json!({"limits": {"ppt_pl1_spl": 115}, "fan": "full", "co": "reset"}).to_string().as_bytes()) & 0xFF_FFFF));
        let mut c = Calibration::default();
        let (a, b) = (c.add_context(barrel.clone()), c.add_context(usb.clone()));
        c.rows.push(Row { cx: a, t: 10, ..Default::default() });
        c.rows.push(Row { cx: b, t: 20, ..Default::default() });
        assert_eq!(c.context_like(Some("performance"), "ac"), Some(barrel), "the newer USB-C session does not stand for AC");
    }

    #[test]
    fn start_temperature_is_a_nuisance_not_a_knob_effect() {
        let mut c = Calibration::default();
        c.refs.insert("cpu.a".into(), "0".into());
        let cfgs = vec![vec![], vec![kv("cpu.a", "1")]];
        let mut rng = crate::model::Rng::new(5);
        // cpu.a does nothing, but its runs start 6 °C warmer: leakage reads as -0.012 per °C.
        let mut rows = mk_rows(Phase::Idle, 80, 20, &cfgs, |_, _| ([f64::NAN, f64::NAN, 0.0, f64::NAN], PowerSrc::Rapl, String::new(), 0.0));
        for r in rows.iter_mut() {
            let tc = noise(&mut rng, 3.0) + if r.cfg.is_empty() { -3.0 } else { 3.0 };
            r.tc = tc;
            r.y[2] = -0.012 * tc + noise(&mut rng, 0.004);
        }
        c.rows = rows.clone();
        let with = c.get("cpu.a", "0", "1", Blend { load: 0.0, io: 1.0 }).unwrap().pwr.unwrap();
        for r in rows.iter_mut() { r.tc = f64::NAN; }
        c.rows = rows;
        c.invalidate();
        let without = c.get("cpu.a", "0", "1", Blend { load: 0.0, io: 1.0 }).unwrap().pwr.unwrap();
        assert!(with.abs() < 0.03 && without < -0.05, "with the temperature term {with}, without {without}");
    }

    #[test]
    fn io_written_per_day_round_trips_and_ages_out() {
        let mut c = Calibration::default();
        c.note_io(100, 5 << 30);
        c.note_io(100, 1 << 30);
        assert_eq!(c.io_written(100), 6 << 30);
        c.note_io(113, 1);
        assert_eq!(c.io_days.len(), 2);
        c.note_io(114, 1);
        assert_eq!(c.io_written(100), 0, "older than 14 days");
        assert_eq!(Calibration::from_json(&c.to_json()).io_days, c.io_days);
        assert_eq!(crate::bench::parse_block_stat_written("  100 0 2000 10 50 0 4000 20 0 30 30"), Some(4000 * 512));
    }

    /// One kernel series later a calibration still says more than half of what it said.
    #[test]
    fn a_kernel_series_later_most_of_a_calibration_still_counts() {
        let day = 86_400;
        let row = |t: u64, kernel: &str| Row { phase: Phase::Load, sess: t, t, kernel: kernel.into(), cfg: vec![("vm.a".into(), "1".into())],
                                               y: [0.1, 0.1, f64::NAN, f64::NAN], w: 1.0, bv: BENCH_VERSION, ..Default::default() };
        let mut c = Calibration { kernel: "7.3.0".into(), now: 1070 * day, ..Default::default() };
        c.rows = vec![row(1000 * day, "7.2.8"), row(1070 * day, "7.3.0")];
        let w: Vec<f64> = c.pre_rows(Phase::Load).iter().map(|r| r.w).collect();
        assert!(w.len() == 2 && w[0] > 0.55 && w[0] < 0.7 && w[1] == 1.0, "{w:?}");
        // The kernel's share does not add up over the series: only the age goes on.
        c.kernel = "7.4.0".into();
        assert_eq!(c.pre_rows(Phase::Load)[0].w, w[0]);
        assert_eq!((c.row_say(&c.rows[0]), c.coverage("vm.a", Phase::Load)), (OTHER_KERNEL, 2.0 * OTHER_KERNEL));
    }

    /// Rows weakened by rules that were wrong count in full again when they are read; the file stays as it is.
    #[test]
    fn rows_weakened_by_earlier_rules_are_recovered() {
        let row = |t: u64, w: f64, src: PowerSrc, budget: Option<f64>| Row { phase: Phase::Load, sess: 7, t, w, src, budget, cfg: vec![("vm.a".into(), "1".into())],
                                                                           y: [0.1; 4], bv: BENCH_VERSION, ..Default::default() };
        let (ac, bat) = (PowerSrc::Rapl, PowerSrc::Battery);
        // (row, its causes, what it counts now, its segment)
        type Case<'a> = (Row, &'a [(&'a str, f64)], f64, u32);
        let cases: Vec<Case> = vec![
            (row(1, 1.0, ac, None), &[], 1.0, 0),
            (row(2, 0.2, ac, None), &[("display", 0.2)], 1.0, 1),
            (row(3, 0.1, ac, None), &[("display", 0.2), ("irq", 0.5)], 0.5, 1),
            (row(4, 0.2, ac, None), &[], 1.0, 1),                                 // from before the causes were kept
            (row(5, 0.25, ac, None), &[], 0.25, 0),                               // some other cause
            (row(6, 0.2, bat, None), &[("display", 0.2)], 0.2, 0),                // the whole machine was read
            (row(7, 0.2, bat, None), &[], 0.2, 0),
            (row(8, 0.5, ac, Some(0.1)), &[("power-budget", 0.5)], 1.0, 0),
            (row(9, 0.5, ac, None), &[("power-budget", 0.5)], 0.5, 0),            // no budget for the model to correct with
            (row(10, 0.5, ac, Some(0.1)), &[("power-or-thermal-limit", 0.5)], 0.5, 0),
            (Row { field: true, ..row(11, 0.2, ac, None) }, &[], 0.2, 0),
        ];
        let mut c = Calibration { rows: cases.iter().map(|x| x.0.clone()).collect(), ..Default::default() };
        for (r, why, ..) in &cases { if !why.is_empty() { c.row_why.insert((7, r.t), why.iter().map(|(k, w)| (k.to_string(), *w)).collect()); } }
        for (r, _, w, seg) in &cases {
            assert!((c.run_weight(r) - w).abs() < 1e-12 && (c.row_say(r) - w).abs() < 1e-12 && c.segment_of(r) == *seg, "row {}: {} {}", r.t, c.run_weight(r), c.segment_of(r));
        }
        assert_eq!(c.recovered(Phase::Load), 4);
        let mut causes = c.weight_causes(Phase::Load);
        causes.sort_by(|a, b| a.0.cmp(&b.0));
        let n = |k: &str, n: usize| (k.to_owned(), n);
        assert_eq!(causes.into_iter().map(|(k, n, _)| (k, n)).collect::<Vec<_>>(), [n("display", 1), n("irq", 1), n("power-budget", 1), n("power-or-thermal-limit", 1), n("unknown", 2)]);
        // One session for every count, and the stored weights are untouched.
        assert_eq!(c.sessions_with("vm.a", "1", Phase::Load).0, 1);
        let saved: serde_json::Value = serde_json::from_str(&c.to_json().to_string()).unwrap();
        let rows = saved["rows"].as_array().unwrap();
        assert_eq!(rows.len(), cases.len());
        for (stored, (r, ..)) in rows.iter().zip(&cases) {
            assert_eq!(stored["t"], r.t);
            assert_eq!(stored["w"].as_f64(), Some(r.w));
        }
        // The loader deliberately excludes legacy field rows from benchmark evidence.
        let back = Calibration::from_json(&saved);
        assert_eq!(back.rows.iter().map(|r| (r.t, r.w)).collect::<Vec<_>>(),
                   cases.iter().filter(|(r, ..)| !r.field).map(|(r, ..)| (r.t, r.w)).collect::<Vec<_>>());
        // An older run's segment, where the file holds one, stands.
        c.row_seg.insert((7, 2), 3);
        assert_eq!(c.segment_of(&c.rows[1]), 3);
    }

    /// A session whose panel went off holds two segments: two offsets for the model, one session for every count.
    #[test]
    fn segments_of_a_session_reach_the_model_and_the_file() {
        let row = |t: u64| Row { phase: Phase::Load, sess: 1_798_341_510, t, cfg: vec![("vm.a".into(), "1".into())], y: [0.1, 0.1, f64::NAN, f64::NAN], w: 1.0,
                                 bv: BENCH_VERSION, ..Default::default() };
        let mut c = Calibration { rows: vec![row(10), row(20)], ..Default::default() };
        assert!(c.to_json().get("row_seg").is_none(), "nothing is written while there is one segment");
        c.row_seg.insert((1_798_341_510, 20), 1);
        let back = Calibration::from_json(&serde_json::from_str(&c.to_json().to_string()).unwrap());
        assert_eq!(back.row_seg, c.row_seg);
        let ids: Vec<u64> = back.pre_rows(Phase::Load).iter().map(|r| r.sess).collect();
        assert!(ids[0] == 1_798_341_510 && ids[1] != ids[0] && ids.iter().all(|i| model::session_of(*i) == ids[0]), "{ids:?}");
        assert_eq!(back.sessions_with("vm.a", "1", Phase::Load), (1, 2));
        let mut v = c.to_json();
        v["rows"] = json!([]);
        assert!(Calibration::from_json(&v).row_seg.is_empty(), "a row that left the log takes its segment with it");
    }

    #[test]
    fn environments_weigh_rows_and_round_trip() {
        let (h1, e1) = env_record("N0CN30WW", "0xa20120a", "7.2.8", "mitigations=auto", "");
        let (h2, e2) = env_record("N0CN32WW", "0xa20120a", "7.2.8", "mitigations=auto", "");
        let (_, e3) = env_record("N0CN30WW", "0xa20120a", "7.2.8", "mitigations=off preempt=full", "");
        assert_ne!(h1, h2);
        assert_eq!(env_record("N0CN30WW", "0xa20120a", "7.2.8", "mitigations=auto", "").0, h1, "stable hash");
        assert_eq!(env_weight(&e1, &e1), 1.0);
        assert_eq!(env_weight(&e1, &e2), OTHER_FIRMWARE);
        assert_eq!(env_weight(&e1, &e3), 0.5);
        let (_, e4) = env_record("N0CN32WW", "0xa20120a", "7.2.8", "mitigations=off", "");
        assert!((env_weight(&e1, &e4) - OTHER_FIRMWARE * 0.5).abs() < 1e-12, "multiplicative");
        assert_eq!(env_weight(&Value::Null, &e2), 1.0, "unknown environment");
        let mut c = Calibration::default();
        c.note_env(1, &h1, e1.clone());
        c.note_env(2, &h2, e2);
        c.env = h1.clone();
        assert_eq!(c.row_env_weight(1), 1.0);
        assert_eq!(c.row_env_weight(2), OTHER_FIRMWARE);
        assert_eq!(c.row_env_weight(3), 1.0, "a session from before environments");
        let back = Calibration::from_json(&c.to_json());
        assert_eq!((back.envs.clone(), back.sess_env.clone()), (c.envs.clone(), c.sess_env.clone()));
        c.note_env(2, &h1, e1);
        assert_eq!(c.envs.len(), 1, "unreferenced environments are dropped");
    }

    #[test]
    fn baseline_shift_is_flagged_against_history() {
        let mut c = Calibration::default();
        let b = |sess: u64, single: f64| json!({"sess": sess, "phase": "idle", "cx": "", "src": "rapl", "bv": BENCH_VERSION, "m": {"cpu_single": [single, 1.0], "idle_w": [5.0, null]}});
        assert!(c.baseline_shift(&b(1, 100.0)).is_empty(), "no history: nothing to compare");
        for (i, v) in [100.0, 101.0, 99.5, 100.5].into_iter().enumerate() { c.note_baseline(b(i as u64, v)); }
        assert!(c.baseline_shift(&b(9, 100.8)).is_empty(), "an ordinary session");
        let sh = c.baseline_shift(&b(9, 93.0));
        assert_eq!(sh.len(), 1);
        assert_eq!(sh[0].0, "cpu_single");
        assert!((sh[0].1 + 0.07).abs() < 0.005);
        assert!(c.baseline_note().is_none());
        c.note_baseline(b(9, 93.0));
        c.note_baseline(b(9, 93.0));
        assert_eq!(c.baselines.len(), 5, "rewritten per session and phase");
        assert!(c.baseline_note().unwrap().contains("cpu_single -7.2 %"));
        let other = json!({"sess": 9, "phase": "load", "cx": "", "src": "rapl", "bv": BENCH_VERSION, "m": {"cpu_single": [50.0, null]}});
        assert!(c.baseline_shift(&other).is_empty(), "another phase has its own history");
        let back = Calibration::from_json(&c.to_json());
        assert_eq!(back.baselines, c.baselines);
        let mut v = c.to_json();
        v.as_object_mut().unwrap().remove("baselines");
        assert!(Calibration::from_json(&v).baselines.is_empty(), "older files without baselines");
    }

    #[test]
    fn rare_phases_survive_long_idle_logs_and_quality_round_trips() {
        let mut c = Calibration::default();
        let row = |phase: Phase, t: u64| Row { phase, sess: t / 100, t, y: [0.0; 4], w: 1.0, bv: BENCH_VERSION, ..Default::default() };
        c.put_session(Phase::Io, 1, (0..50).map(|i| row(Phase::Io, i)).collect());
        c.put_session(Phase::Dev, 2, (0..20).map(|i| row(Phase::Dev, 100 + i)).collect());
        for s in 0..30u64 { c.put_session(Phase::Idle, 10 + s, (0..80).map(|i| row(Phase::Idle, 1000 + s * 100 + i)).collect()); }
        let n = |p: Phase| c.rows.iter().filter(|r| r.phase == p).count();
        assert_eq!((n(Phase::Io), n(Phase::Dev), n(Phase::Idle)), (50, 20, PHASE_ROWS[0]), "one shared cap used to push the storage and device runs out");
        // 2400 idle rows, 1300 too many: sessions 0..15 (1280 rows) and the first 20 of session 16 went.
        assert_eq!(c.rows.iter().filter(|r| r.phase == Phase::Idle).map(|r| r.t).min(), Some(1000 + 16 * 100 + 20), "the oldest idle rows went");
        c.note_quality(json!({"sess": 1, "phase": "io", "runs": 50}));
        for i in 0..80 { c.note_quality(json!({"sess": 100 + i})); }
        let back = Calibration::from_json(&c.to_json());
        assert_eq!(back.quality.len(), KEEP_QUALITY);
        assert_eq!(back.quality.last().unwrap()["sess"], json!(179));
    }

    /// Damaged file -> backup; other hardware -> set aside; nothing -> missing. (Root only: the reader
    /// accepts root-owned files alone.)
    #[test]
    fn load_tells_damage_from_other_hardware() {
        if unsafe { libc::geteuid() } != 0 { return; }
        let d = std::env::temp_dir().join(format!("centurion-sig-{}", std::process::id()));
        let _ = std::fs::create_dir_all(&d);
        let (f, o, b) = (d.join("s.json"), d.join("old.json"), d.join("s.json.bak"));
        let ps = |p: &std::path::Path| p.to_string_lossy().into_owned();
        let me = Fingerprint { product: "Legion".into(), cpu: "X3D".into(), ram_mib: 32000, bios: String::new() };
        let load = || Calibration::load_checked_at(&ps(&f), &ps(&o), &ps(&b), &me);
        assert!(matches!(load(), Loaded::Missing));
        let mut c = Calibration::new(me.clone());
        c.refs.insert("vm.a".into(), "1".into());
        std::fs::write(&b, c.to_json().to_string()).unwrap();
        std::fs::write(&f, "{\"version\": 8, \"rows\": [").unwrap();
        match load() { Loaded::FromBackup(x, why) => assert!(x.refs.contains_key("vm.a") && why.contains("s.json"), "{why}"), _ => panic!("damaged file must fall back to the backup") }
        let _ = std::fs::remove_file(&b);
        assert!(matches!(load(), Loaded::Damaged(_)));
        let other = Calibration::new(Fingerprint { product: "ThinkPad".into(), ..me.clone() });
        std::fs::write(&f, other.to_json().to_string()).unwrap();
        assert!(matches!(load(), Loaded::OtherHardware));
        std::fs::write(&f, c.to_json().to_string()).unwrap();
        assert!(matches!(load(), Loaded::Ok(_)));
        let _ = std::fs::remove_dir_all(&d);
    }

    /// WK-IO: every way the signature can be unreadable, each on its own. Each one falls back to a
    /// usable backup, and reads as Damaged (never Missing, which would start a new signature) when
    /// the backup is absent, damaged or of other hardware. A missing file reads as Missing (or as
    /// the old file), and a valid empty object is accepted. (Root only, as above.)
    #[test]
    fn load_handles_each_unreadable_case_on_its_own() {
        use std::os::unix::fs::{symlink, PermissionsExt};
        if unsafe { libc::geteuid() } != 0 { return; }
        let d = std::env::temp_dir().join(format!("centurion-sig-io-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&d);
        std::fs::create_dir_all(&d).unwrap();
        let ps = |p: &std::path::Path| p.to_string_lossy().into_owned();
        let me = Fingerprint { product: "Legion".into(), cpu: "X3D".into(), ram_mib: 32000, bios: String::new() };
        let mut good = Calibration::new(me.clone());
        good.refs.insert("vm.a".into(), "1".into());
        let (o, b, other) = (d.join("old.json"), d.join("s.json.bak"), d.join("other.json"));
        std::fs::write(&other, good.to_json().to_string()).unwrap();

        // ENOENT: nothing, then only the old file name.
        let missing = d.join("none.json");
        assert!(matches!(Calibration::load_checked_at(&ps(&missing), &ps(&o), &ps(&b), &me), Loaded::Missing));
        std::fs::write(&o, good.to_json().to_string()).unwrap();
        assert!(matches!(Calibration::load_checked_at(&ps(&missing), &ps(&o), &ps(&b), &me), Loaded::Ok(x) if x.refs.contains_key("vm.a")));
        std::fs::remove_file(&o).unwrap();
        // A valid empty object is a signature, not damage.
        let empty = d.join("empty.json");
        std::fs::write(&empty, "{}").unwrap();
        assert!(matches!(Calibration::load_checked_at(&ps(&empty), &ps(&o), &ps(&b), &me), Loaded::Ok(_)));

        let notdir = d.join("plain");
        std::fs::write(&notdir, "x").unwrap();
        type Make = Box<dyn Fn(&std::path::Path)>;
        let cases: Vec<(&str, Make)> = vec![
            ("one byte", Box::new(|p| std::fs::write(p, "{").unwrap())),
            ("two bytes", Box::new(|p| std::fs::write(p, "{\"").unwrap())),
            ("empty file", Box::new(|p| std::fs::write(p, "").unwrap())),
            ("not an object", Box::new(|p| std::fs::write(p, "[1, 2]").unwrap())),
            ("not utf-8", Box::new(|p| std::fs::write(p, b"{\"a\": \"\xff\xfe\"}").unwrap())),
            ("oversize", Box::new(|p| { let f = std::fs::File::create(p).unwrap(); f.set_len(MAX_FILE + 1).unwrap(); })),
            ("not root's", Box::new(|p| { std::fs::write(p, "{}").unwrap(); std::os::unix::fs::chown(p, Some(1000), None).unwrap(); })),
            ("world writable", Box::new(|p| { std::fs::write(p, "{}").unwrap(); std::fs::set_permissions(p, std::fs::Permissions::from_mode(0o666)).unwrap(); })),
            ("symlink", Box::new({ let other = other.clone(); move |p| symlink(&other, p).unwrap() })),
            ("fifo", Box::new(|p| { let c = std::ffi::CString::new(p.to_string_lossy().into_owned()).unwrap(); assert_eq!(unsafe { libc::mkfifo(c.as_ptr(), 0o644) }, 0); })),
        ];
        let mut n = 0;
        for (name, make) in &cases {
            n += 1;
            let f = d.join(format!("case{n}.json"));
            make(&f);
            let load = || Calibration::load_checked_at(&ps(&f), &ps(&o), &ps(&b), &me);
            std::fs::write(&b, good.to_json().to_string()).unwrap();
            match load() {
                Loaded::FromBackup(x, why) => assert!(x.refs.contains_key("vm.a") && why.contains(&format!("case{n}.json")), "{name}: {why}"),
                _ => panic!("{name}: an unreadable file must fall back to the backup"),
            }
            std::fs::remove_file(&b).unwrap();
            assert!(matches!(load(), Loaded::Damaged(_)), "{name}: no backup");
            std::fs::write(&b, "{").unwrap();
            assert!(matches!(load(), Loaded::Damaged(_)), "{name}: damaged backup");
            std::fs::write(&b, Calibration::new(Fingerprint { product: "ThinkPad".into(), ..me.clone() }).to_json().to_string()).unwrap();
            assert!(matches!(load(), Loaded::Damaged(_)), "{name}: other hardware's backup");
            std::fs::remove_file(&b).unwrap();
        }
        // A lookup error other than ENOENT (ENOTDIR here; EACCES takes the same branch, but root
        // cannot be refused): damage, not a missing signature.
        let below = notdir.join("s.json");
        std::fs::write(&b, good.to_json().to_string()).unwrap();
        assert!(matches!(Calibration::load_checked_at(&ps(&below), &ps(&o), &ps(&b), &me), Loaded::FromBackup(..)));
        std::fs::remove_file(&b).unwrap();
        assert!(matches!(Calibration::load_checked_at(&ps(&below), &ps(&o), &ps(&b), &me), Loaded::Damaged(_)));
        let _ = std::fs::remove_dir_all(&d);
    }

    #[test]
    fn a_moved_reference_recodes_rows_instead_of_dropping_them() {
        let mut c = Calibration::default();
        synthetic(&mut c);
        let n0 = c.rows.len();
        let before = c.get("vm.a", "8", "64", Blend { load: 1.0, io: 1.0 }).unwrap().lat.unwrap();
        let before16 = c.get("vm.a", "8", "16", Blend { load: 1.0, io: 1.0 }).unwrap().lat.unwrap();
        // The live value moved to 16 (another context): nothing is lost, 8 becomes a level.
        c.rebase_key("vm.a", "", "8", "16");
        assert_eq!(c.rows.len(), n0);
        assert!(c.rows.iter().filter(|r| r.phase == Phase::Load).all(|r| r.cfg.iter().all(|(k, v)| k != "vm.a" || v != "16")));
        assert!(c.rows.iter().any(|r| r.cfg.contains(&("vm.a".to_string(), "8".to_string()))));
        let after = c.get("vm.a", "16", "64", Blend { load: 1.0, io: 1.0 }).unwrap().lat.unwrap();
        let back = c.get("vm.a", "16", "8", Blend { load: 1.0, io: 1.0 }).unwrap().lat.unwrap();
        assert!((after - (before - before16)).abs() < 0.02 && (back + before16).abs() < 0.02, "{before} {before16} -> {after} {back}");
    }
    /// A knob whose reference follows the context (EPP: "balance" under one profile, "performance"
    /// under another): each context's rows are read against their own reference, nothing is re-coded
    /// when a session runs in the other context, effects are asked for against the target context's
    /// reference, and only a move inside one context re-codes that context's rows.
    #[test]
    fn references_are_kept_per_context() {
        let mut c = Calibration::default();
        let a = c.add_context(json!({"profile": "balanced", "power": "ac"}));
        let b = c.add_context(json!({"profile": "performance", "power": "ac"}));
        let lvl = |v: &str| match v { "performance" => 0.10, "power" => -0.05, _ => 0.0 };
        let mut rng = crate::model::Rng::new(4);
        let mut rows_of = |cx: &str, own: &str, vals: &[&str], sess: u64| -> Vec<Row> {
            (0..48).map(|i| {
                let v = vals[i % vals.len()];
                let cfg: Cfg = if v == own { Vec::new() } else { vec![kv("cpu.epp", v)] };
                Row { phase: Phase::Load, sess, pos: i as f64 / 48.0, t: sess * 1000 + i as u64, cx: cx.into(), cfg,
                      y: [lvl(v) + noise(&mut rng, 0.005), f64::NAN, f64::NAN, f64::NAN], w: 1.0, bv: BENCH_VERSION, ..Default::default() }
            }).collect()
        };
        assert_eq!(c.set_reference("cpu.epp", &a, "balance"), None);
        c.put_session(Phase::Load, 1, rows_of(&a, "balance", &["balance", "power", "performance"], 1));
        let before: Vec<Cfg> = c.rows.iter().map(|r| r.cfg.clone()).collect();
        assert_eq!(c.set_reference("cpu.epp", &b, "performance"), None, "another context: not a move");
        assert_eq!(c.rows.iter().map(|r| r.cfg.clone()).collect::<Vec<_>>(), before, "context A's rows keep their coding");
        c.put_session(Phase::Load, 2, rows_of(&b, "performance", &["performance", "balance"], 2));
        let bl = Blend { load: 1.0, io: 1.0 };
        let eff = |c: &Calibration, r: &str, v: &str| c.get("cpu.epp", r, v, bl).and_then(|m| m.lat);
        // Newest reference (B's) when no target context is set.
        assert!((eff(&c, "performance", "balance").unwrap() + 0.10).abs() < 0.02);
        assert!((eff(&c, "performance", "power").unwrap() + 0.15).abs() < 0.02, "A's rows say what power does");
        c.set_target_cx(Some(a.clone()));
        assert_eq!(c.model_ref("cpu.epp").as_deref(), Some("balance"));
        assert!((eff(&c, "balance", "performance").unwrap() - 0.10).abs() < 0.02, "{:?}", eff(&c, "balance", "performance"));
        // Asked against another reference than the target's: the difference, when that value was measured.
        assert!((eff(&c, "performance", "balance").unwrap() + 0.10).abs() < 0.02);
        assert!(eff(&c, "balance_power", "balance").is_none(), "asked against a value that was never measured");
        let vals = c.values("cpu.epp", "balance").unwrap().1;
        assert!(vals.contains(&"performance".to_string()) && !vals.contains(&"balance".to_string()), "{vals:?}");
        // A move inside A (a new kernel default) re-codes A's rows only.
        c.set_target_cx(None);
        assert_eq!(c.set_reference("cpu.epp", &a, "power").as_deref(), Some("balance"));
        assert!(c.rows.iter().filter(|r| r.cx == a).all(|r| !r.cfg.contains(&kv("cpu.epp", "power"))));
        assert!(c.rows.iter().filter(|r| r.cx == b).all(|r| !r.cfg.contains(&kv("cpu.epp", "power"))));
        let back = Calibration::from_json(&c.to_json());
        assert_eq!(back.refs_cx, c.refs_cx);
        assert_eq!(back.ref_for("cpu.epp", &b).as_deref(), Some("performance"));
        // An older file (one reference) reads as before: every context shares it.
        let mut v = c.to_json();
        v.as_object_mut().unwrap().remove("refs_cx");
        let old = Calibration::from_json(&v);
        assert!(old.refs_cx.is_empty() && old.ref_for("cpu.epp", &a) == old.refs.get("cpu.epp").cloned());
    }
    #[test]
    fn prediction_checks_are_logged_capped_and_summarised() {
        let mut c = Calibration::default();
        assert!(c.predcheck_summary(50).is_none());
        // Honest: |z| ≤ 2 except one; one bad input is ignored.
        for i in 0..20 { c.note_predcheck("confirm", "idle", "gaming", 0.05, 0.01, 0.05 + 0.01 * (i % 5) as f64 * 0.4); }
        c.note_predcheck("verify", "idle", "gaming", 0.05, 0.01, 0.10);
        c.note_predcheck("verify", "idle", "gaming", 0.05, 0.0, 0.10);
        let (n, cov, pit) = c.predcheck_summary(50).unwrap();
        assert_eq!(n, 21);
        assert!((cov - 20.0 / 21.0).abs() < 1e-9);
        assert_eq!(pit.iter().sum::<usize>(), 21);
        let back = Calibration::from_json(&c.to_json());
        assert_eq!(back.predcheck, c.predcheck);
        for _ in 0..300 { c.note_predcheck("confirm", "load", "desktop", 0.0, 0.01, 0.05); }
        assert_eq!(c.predcheck.len(), KEEP_PREDCHECK);
        assert!(c.predcheck_summary(50).unwrap().1 < 0.7);
    }
    #[test]
    fn optimistic_predictions_are_told_from_honest_scatter() {
        // Honest: the measurements scatter around the predictions.
        let mut c = Calibration::default();
        for i in 0..8u64 { c.now = i; c.note_predcheck("confirm", "idle", "gaming", 0.05, 0.01, if i % 2 == 0 { 0.058 } else { 0.042 }); }
        assert!(c.predcheck_optimism(50).is_none());
        // Every session most of an sd short: inside ±2 sd every time, biased all the same.
        let mut c = Calibration::default();
        for i in 0..8u64 { c.now = i; c.note_predcheck("confirm", "idle", "gaming", 0.05, 0.01, 0.04 + 0.002 * (i % 3) as f64); }
        assert_eq!(c.predcheck_summary(50).unwrap().1, 1.0);
        let (z, n) = c.predcheck_optimism(50).unwrap();
        assert!(n == 8 && (-1.0..-0.6).contains(&z), "{z} {n}");
        // The goals of one calibration run and phase share their runs: one piece of evidence, not eight.
        let mut c = Calibration::default();
        for _ in 0..8 { c.note_predcheck("confirm", "idle", "gaming", 0.05, 0.01, 0.03); }
        assert!(c.predcheck_optimism(50).is_none());
        // Sessions run back to back in one process (`--sessions N`) share the load time, not the group.
        let mut c = Calibration::default();
        for sess in 0..8u64 { for g in ["gaming", "desktop"] { c.note_predcheck_in(100 + sess, "confirm", "idle", g, 0.05, 0.01, 0.04); } }
        assert_eq!(c.predcheck_optimism(50).map(|x| x.1), Some(8));
        // The session id survives the file.
        assert_eq!(Calibration::from_json(&c.to_json()).predcheck_optimism(50).map(|x| x.1), Some(8));
    }
    #[test]
    fn optimism_guard_uses_only_matching_distinct_confirmation_sessions() {
        let mut c = Calibration { kernel: "7.2".into(), env: "current".into(), ..Default::default() };
        for sess in 1..=10 { c.sess_env.insert(sess, c.env.clone()); }
        c.set_target_cx(Some("ac".into()));
        let row = |sess, cx: &str, kernel: &str| Row { phase: Phase::Load, sess, cx: cx.into(), kernel: kernel.into(), bv: BENCH_VERSION, ..Default::default() };
        for sess in 1..=5 {
            c.rows.push(row(sess, "ac", "7.2"));
            // Duplicate goal checks must count once.
            for _ in 0..4 { c.note_predcheck_in(sess, "confirm", "load", "gaming", 0.05, 0.01, 0.03); }
        }
        c.rows.push(row(6, "battery", "7.2"));
        c.note_predcheck_in(6, "confirm", "load", "gaming", 0.05, 0.01, 0.03);
        c.rows.push(row(7, "ac", "7.1"));
        c.note_predcheck_in(7, "confirm", "load", "gaming", 0.05, 0.01, 0.03);
        c.rows.push(row(8, "ac", "7.2"));
        c.note_predcheck_in(8, "verify", "load", "gaming", 0.05, 0.01, 0.03);
        c.note_predcheck_in(8, "confirm", "load", "desktop", 0.05, 0.01, 0.03);
        c.note_predcheck_in(9, "confirm", "load", "gaming", 0.05, 0.01, 0.03); // no matching rows
        assert!(c.predcheck_penalty(Phase::Load, "gaming").is_none());
        c.rows.push(row(10, "ac", "7.2"));
        c.note_predcheck_in(10, "confirm", "load", "gaming", 0.05, 0.01, 0.03);
        c.sess_env.insert(10, "other".into());
        assert!(c.predcheck_penalty(Phase::Load, "gaming").is_none());
        c.sess_env.insert(10, c.env.clone());
        assert_eq!(c.predcheck_penalty(Phase::Load, "gaming"), Some((0.50, 6)));
        assert!(c.predcheck_penalty(Phase::Idle, "gaming").is_none());
        assert!(c.predcheck_penalty(Phase::Load, "desktop").is_none());
        c.set_target_cx(Some("battery".into()));
        assert!(c.predcheck_penalty(Phase::Load, "gaming").is_none());
    }

    #[test]
    fn device_phase_adds_whole_machine_power() {
        let mut c = Calibration::default();
        c.refs.insert("snd.hda_power_save".into(), "0".into());
        let cfgs = vec![vec![], vec![kv("snd.hda_power_save", "1")]];
        let mut rng = crate::model::Rng::new(8);
        let mut rows = mk_rows(Phase::Dev, 24, 12, &cfgs, |_, cf| ([f64::NAN, f64::NAN, if cf.is_empty() { 0.0 } else { 0.06 }, f64::NAN], PowerSrc::Battery, String::new(), f64::NAN));
        for r in rows.iter_mut() { r.y[2] += noise(&mut rng, 0.004); }
        c.rows = rows;
        assert!(dev_key("snd.hda_power_save") && !dev_key("pci.aspm") && !dev_key("rf.bluetooth"));
        assert_eq!(phases_for("pm.pci_runtime", "Power")[0].0, Phase::Dev);
        let m = c.get("snd.hda_power_save", "0", "1", Blend { load: 0.5, io: 1.0 }).unwrap();
        assert!((m.pwr.unwrap() - 0.06).abs() < 0.015);
        let j = c.joint([1.0, 1.0, 0.7, 0.5], Blend { load: 0.5, io: 1.0 }).unwrap();
        assert!(j.dev.is_some() && j.idle.is_none());
        assert!((j.eval(&[kv("snd.hda_power_save", "1")]).0 - 0.7 * 0.06).abs() < 0.015);
        assert!(c.joint([1.0, 1.0, 0.0, 0.5], Blend { load: 0.5, io: 1.0 }).is_none(), "power weight 0: devices do not count");
    }

    #[test]
    fn objectives_count_scenarios_not_probes() {
        // Every idle metric 2 % better: each objective counts its scenarios (families), not its probes.
        let ms = SET5_METRICS[0];
        assert_eq!(family_counts(ms.iter().copied()), [4, 4, 2, 1]);
        let fx: BTreeMap<Metric, f64> = ms.iter().map(|m| (*m, 0.02)).collect();
        let f = fold(&fx);
        assert!((f.lat.unwrap() - 0.04).abs() < 1e-12 && (f.thr.unwrap() - 0.04).abs() < 1e-12 && (f.pwr.unwrap() - 0.02).abs() < 1e-12, "{f:?}");
        // One metric of a family alone still counts whole when it is that family's only probe.
        let one: BTreeMap<Metric, f64> = ms.iter().map(|m| (*m, if *m == Metric::BurstJobTailMs { 0.1 } else { 0.0 })).collect();
        assert!((fold(&one).lat.unwrap() - 0.1 / 2.0 / 4.0 * 2.0).abs() < 1e-12);
        // Set-5 rows (sum over 11 latency and 3 power metrics) come back to that scale.
        let r = rescale_families(ms);
        assert!((r[0] - 2.0 / 5.5).abs() < 1e-12 && (r[2] - 1.0 / 1.5).abs() < 1e-12 && r[3] == 1.0);
        assert!((5.5 * 0.02 * r[0] - 0.04).abs() < 1e-12 && (1.5 * 0.02 * r[2] - 0.02).abs() < 1e-12);
    }

    #[test]
    fn format_9_rows_are_rescaled_and_their_scales_dropped() {
        let row = |ph: u64, s: u64, bv: u64| json!({"ph": ph, "s": s, "p": 0.5, "t": 1, "k": "7.2", "w": 1.0, "bv": bv, "c": [["cpu.epp", "performance"]], "y": [0.11, 0.11, 0.03, 0.01]});
        // Session 2 recorded a baseline without the memory probe: its own metric list decides.
        let b2 = json!({"sess": 2, "phase": "idle", "src": "rapl", "m": {"wake p99": [50.0, 2.0], "frame tail": [400.0, 8.0], "idle power": [3.0, 0.1]}});
        let v9 = json!({"version": 9, "rows": [row(0, 1, 5), row(0, 2, 5), row(3, 1, 5)], "baselines": [b2],
                        "hyp": {"idle0": [0.03, 0.03, 0.012, 0.004, 0.004, 0.01]}});
        let c = Calibration::from_json(&v9);
        assert_eq!(c.rows.len(), 3);
        assert!((c.rows[0].y[0] - 0.11 * 2.0 / 5.5).abs() < 1e-12 && (c.rows[0].y[2] - 0.03 / 1.5).abs() < 1e-12, "{:?}", c.rows[0].y);
        // 2 latency metrics of one family: gain 1 both ways; power: 1 metric, 1 family.
        assert!((c.rows[1].y[0] - 0.11).abs() < 1e-12 && (c.rows[1].y[2] - 0.03).abs() < 1e-12, "{:?}", c.rows[1].y);
        assert_eq!((c.rows[0].bv, c.rows[2].bv), (5, BENCH_VERSION), "idle rows count as an older set, device rows (one metric) stay current");
        assert!(c.rows[2].y == [0.11, 0.11, 0.03, 0.01] && c.hyp.is_empty());
        // Written again as format 10: read back unchanged.
        let back = Calibration::from_json(&c.to_json());
        assert_eq!(back.rows.iter().map(|r| r.y).collect::<Vec<_>>(), c.rows.iter().map(|r| r.y).collect::<Vec<_>>());
    }

    #[test]
    fn incompatible_io_cache_protocols_do_not_share_a_fit() {
        let (active, alternate) = (IO_BENCH_VERSION, IO_BENCH_VERSION + 1);
        assert!(protocol_compatible(Phase::Io, active, false, active));
        assert!(!protocol_compatible(Phase::Io, alternate, false, active));
        assert!(!protocol_compatible(Phase::Idle, BENCH_VERSION + 1, false, BENCH_VERSION));
        assert!(protocol_compatible(Phase::Io, alternate, true, active), "field rows use their own source metadata");
        assert!(!protocol_compatible(Phase::Io, 5, false, alternate), "legacy global rows cannot enter scoped fits");
        assert!(protocol_compatible(Phase::Io, 5, false, active), "pre-7 rows keep their standard-set migration");
    }

    #[test]
    fn feature_protocol_rows_and_power_sources_are_isolated_on_rollback() {
        let mut c = Calibration::default();
        let row = |sess, bv, src| Row { phase: Phase::Idle, sess, t: sess, bv, src, y: [0.1, 0.2, 0.3, 0.4], w: 1.0, ..Default::default() };
        c.rows = vec![row(1, BENCH_VERSION, PowerSrc::Rapl), row(2, BENCH_VERSION + 1, PowerSrc::Battery)];
        assert_eq!(c.active_bv(Phase::Idle), BENCH_VERSION + 1);
        assert_eq!(c.pre_rows(Phase::Idle).len(), 1);
        assert_eq!(c.pwr_source(Phase::Idle), Some(PowerSrc::Battery));
        let alt_key = c.protocol_key(Phase::Idle, "idle0".into());
        c.put_session(Phase::Idle, 3, vec![row(3, BENCH_VERSION, PowerSrc::Rapl)]);
        assert_eq!(c.active_bv(Phase::Idle), BENCH_VERSION);
        assert_eq!(c.pre_rows(Phase::Idle).len(), 2);
        assert_eq!(c.pwr_source(Phase::Idle), Some(PowerSrc::Rapl));
        assert_ne!(alt_key, c.protocol_key(Phase::Idle, "idle0".into()));
        c.rows.push(row(4, 255, PowerSrc::Battery));
        assert_eq!(c.active_bv(Phase::Idle), BENCH_VERSION);
        assert_eq!(c.pre_rows(Phase::Idle).len(), 2);
        assert_eq!(Calibration::from_json(&c.to_json()).rows.len(), 4);
    }

    #[test]
    fn feature_protocol_versions_and_baseline_provenance() {
        let base = BENCH_VERSION;
        assert_eq!(protocol_version(Phase::Idle, false, false, false), base);
        assert_eq!(protocol_version(Phase::Idle, true, false, false), base + 1);
        assert_eq!(protocol_version(Phase::Idle, false, false, true), base + COLD_IDLE_OFFSET);
        assert_eq!(protocol_version(Phase::Idle, true, false, true), base + COLD_IDLE_OFFSET + 1);
        assert_eq!(protocol_version(Phase::Load, false, true, true), base);
        assert_eq!(protocol_version(Phase::Io, true, true, true), IO_BENCH_VERSION + 1);
        assert_eq!(protocol_version(Phase::Dev, true, true, true), base);
        let mut c = Calibration::default();
        let b = |sess, bv, v| json!({"sess": sess, "phase": "idle", "cx": "", "src": "rapl", "bv": bv, "m": {"wake p99": [v, 2.0]}});
        for sess in 1..=3 { c.note_baseline(b(sess, base + 1, 200.0)); }
        assert!(c.baseline_shift(&b(4, base, 100.0)).is_empty());
        assert!(c.ref_log_sd_for(Phase::Idle, PowerSrc::Rapl, base).is_empty());
        for sess in 5..=7 { c.note_baseline(b(sess, base, 100.0)); }
        assert_eq!(c.baseline_shift(&b(8, base, 200.0)).len(), 1);
        assert_eq!(c.ref_log_sd_for(Phase::Idle, PowerSrc::Rapl, base)[&Metric::WakeP99Us], 0.02);
        let old = json!({"sess": 9, "phase": "idle", "src": "rapl"});
        assert_eq!(c.record_bench_version(&old), None);
        c.rows.push(Row { phase: Phase::Idle, sess: 9, bv: base + 1, ..Default::default() });
        assert_eq!(c.record_bench_version(&old), Some(base + 1));
        c.rows.push(Row { phase: Phase::Idle, sess: 9, bv: base, ..Default::default() });
        assert_eq!(c.record_bench_version(&old), None);
    }

    #[test]
    fn active_benchmark_set_comes_from_the_rows_not_the_environment() {
        let row = |phase: Phase, sess: u64, bv: u8| Row { phase, sess, t: sess, y: [0.0; 4], w: 1.0, bv, ..Default::default() };
        let mut c = Calibration::default();
        assert_eq!(c.active_bv(Phase::Io), IO_BENCH_VERSION, "no rows: the established set");
        c.rows = vec![row(Phase::Io, 1, IO_BENCH_VERSION), row(Phase::Io, 2, IO_BENCH_VERSION + 1)];
        assert_eq!(c.active_bv(Phase::Io), IO_BENCH_VERSION + 1, "newest session measured the scoped protocol");
        c.rows.push(row(Phase::Io, 3, IO_BENCH_VERSION));
        assert_eq!(c.active_bv(Phase::Io), IO_BENCH_VERSION, "flag turned off again: back to the global protocol");
        c.rows = vec![row(Phase::Idle, 1, 5)];
        assert_eq!(c.active_bv(Phase::Idle), BENCH_VERSION, "an older set never becomes the active one");
        c.rows.push(row(Phase::Idle, 2, BENCH_VERSION + 1));
        assert_eq!(c.active_bv(Phase::Idle), BENCH_VERSION + 1);
    }

    /// Settings no benchmark here can judge, one of which (strict overcommit) can stop programs from starting.
    #[test]
    fn settings_the_benchmarks_cannot_judge_are_never_tested() {
        for k in ["vm.overcommit_memory", "vm.overcommit_ratio", "vm.user_reserve_kbytes", "vm.admin_reserve_kbytes", "vm.lowmem_reserve_ratio_dma32",
                  "kernel.sched_rr_timeslice_ms", "kernel.watchdog_thresh", "kernel.watchdog_cpumask", "net.tcp_ecn_option", "kernel.split_lock_mitigate", "fs.fuse_max_pages_limit"] {
            assert!(crate::tune::find(k).is_some(), "{k}");
            assert!(why_excluded(k).is_some_and(|w| !w.is_empty()), "{k}");
        }
    }

    #[test]
    fn nvme_interrupts_are_a_storage_row_and_the_throttle_floor_a_load_row() {
        for k in NVME_IRQ_KEYS {
            let ph = phases_for(k, "Scheduler");
            assert!(ph.len() == 1 && ph[0].0 == Phase::Io && ph[0].1.io && !ph[0].1.files, "{k}");
            assert_eq!((why_excluded(k), group_of(k, "Scheduler")), (None, "storage"), "{k}");
        }
        let ph = phases_for("cpu.floor_freq", "CPU");
        assert!(ph.len() == 1 && ph[0].0 == Phase::Load && ph[0].1.cpu);
        assert_eq!(why_excluded("cpu.floor_freq"), None);
    }

    #[test]
    fn the_frequency_floor_is_measured_on_a_quiet_machine_only() {
        assert_eq!(why_excluded("cpu.min_freq"), None);
        let ph = phases_for("cpu.min_freq", "CPU");
        assert_eq!(ph.len(), 1);
        assert!(ph[0].0 == Phase::Idle && ph[0].1.idle && ph[0].1.cpu, "idle power, frame time and game-loop power");
    }

    /// Rows the existing benchmarks see: at most two values each, none of them the live one, in a phase that fits.
    #[test]
    fn newly_measured_rows_have_few_values_and_a_phase() {
        let vals = |k: &str, live: &str| override_values(k, live, 32 << 20).unwrap_or_else(|| {
            let t = crate::tune::find(k).unwrap();
            generic_values(&t.kind, live, &[])
        });
        let more = ["cpu.wake_latency_ccd1", "cpu.min_perf_pct", "cpu.max_perf_pct", "cpu.epp_pcore", "cpu.epp_ecore", "kernel.yield_type",
                    "kernel.sched_schedstats", "sched.feat_attach_age_load", "sched.feat_nontask_capacity", "sched.feat_lb_min", "sched.feat_ni_rate", "sched.feat_paranoid_avg"];
        for k in crate::effects::MEASURED.iter().chain(&more) {
            let t = crate::tune::find(k).unwrap();
            assert_eq!(why_excluded(k), None, "{k}");
            assert_eq!(crate::tune::home(k), "", "{k}: autotune drops the rows of the System tools pages");
            let live = crate::effects::of(k).and_then(|e| e.stock).unwrap_or("1");
            let v = vals(k, live);
            assert!(!v.is_empty() && v.len() <= 2 && !v.iter().any(|x| x == live), "{k}: {v:?}");
            assert!(!phases_for(k, t.group).is_empty(), "{k}");
            assert_eq!(phases_for(k, t.group)[0].0 == Phase::Io, io_key(k), "{k}");
        }
        assert_eq!(vals("thp.shmem_16k", "never"), ["within_size"], "always wastes memory this measurement does not see");
        for k in ["cpu.max_freq_ccd0", "cpu.max_freq_ccd1", "cpu.wake_latency_ccd1", "cpu.min_perf_pct"] {
            let ph = phases_for(k, "CPU");
            assert!(ph.len() == 1 && ph[0].0 == Phase::Idle, "{k}");
        }
        for k in ["wq.cpumask", "irq.affinity", "cpu.uncore_max_khz", "cpu.uncore_min_khz"] { assert_eq!(why_excluded(k), None, "{k}"); }
    }

    /// The grace-period wait and the small-file benchmarks join a session only for the rows that need them.
    #[test]
    fn rcu_and_small_file_rows_bring_their_own_benchmark() {
        for k in RCU_KEYS.iter().chain(FILE_KEYS) {
            let t = crate::tune::find(k).unwrap();
            assert_eq!(why_excluded(k), None, "{k}");
            let ph = phases_for(k, t.group);
            assert_eq!(ph.len(), 1, "{k}");
            let (phase, b) = ph[0];
            assert_eq!((phase, b.rcu, b.files, b.io), if rcu_key(k) { (Phase::Idle, true, false, false) } else { (Phase::Io, false, true, true) }, "{k}");
        }
        assert!(TUNABLES_WITHOUT_THEM.iter().all(|k| phases_for(k, "Storage").iter().all(|(_, b)| !b.rcu && !b.files)));
        assert_eq!(override_values("kernel.rcu_first_fqs", "3", 0).unwrap(), ["1", "6"]);
        assert_eq!(override_values("kernel.rcu_first_fqs", "0", 0).unwrap(), ["2"]);
        assert_eq!(override_values("kernel.rcu_next_fqs", "1", 0).unwrap(), ["2"], "0 is refused by the row");
        assert_eq!(override_values("fs.ext4_inode_readahead", "32", 0).unwrap(), ["128", "8"]);
    }
    /// The probe's heap has 64 or 448 empty, 192 shared and 32 swapped pages of 512 in a range: every tested value
    /// decides at least one part differently from the live one.
    #[test]
    fn khugepaged_limits_are_measured_by_the_collapse_probe() {
        for k in COLLAPSE_KEYS {
            assert_eq!(why_excluded(k), None, "{k}");
            assert!(stepped(k), "{k}");
            let ph = phases_for(k, crate::tune::find(k).unwrap().group);
            assert_eq!((ph.len(), ph[0].0, ph[0].1.collapse), (1, Phase::Idle, true), "{k}");
        }
        for k in ["thp.khugepaged_defrag", "thp.khp_pages_to_scan", "thp.khp_scan_sleep_ms", "thp.khp_alloc_sleep_ms", "mm.ksm_run"] { assert!(excluded(k), "{k}"); }
        let v = |k: &str, live: &str| override_values(k, live, 0).unwrap();
        assert_eq!(v("thp.khp_max_ptes_none", "511"), ["0", "64"]);
        assert_eq!(v("thp.khp_max_ptes_none", "0"), ["64", "511"]);
        assert_eq!((v("thp.khp_max_ptes_shared", "256"), v("thp.khp_max_ptes_shared", "0")), (vec!["0".to_owned()], vec!["256".to_owned()]));
        assert_eq!((v("thp.khp_max_ptes_swap", "64"), v("thp.khp_max_ptes_swap", "0")), (vec!["0".to_owned()], vec!["64".to_owned()]));
    }
    /// The whole-machine switches, the real-time limit and the NVIDIA interrupts: few values, none of them risky.
    #[test]
    fn switches_and_the_real_time_limit_have_safe_values() {
        for k in SWITCH_KEYS.iter().chain(&["kernel.sched_rt_runtime_us", "irq.nvidia"]) {
            assert_eq!(why_excluded(k), None, "{k}");
            assert!(!phases_for(k, crate::tune::find(k).unwrap().group).is_empty(), "{k}");
        }
        assert!(excluded("sched.ext_mode") && excluded("cpu.ccd_park"));
        let v = |k: &str, live: &str| override_values(k, live, 0).unwrap();
        assert_eq!(v("kernel.sched_rt_runtime_us", "950000"), ["-1"]);
        assert_eq!((v("kernel.sched_rt_runtime_us", "-1"), v("kernel.sched_rt_runtime_us", "1000000")), (vec!["950000".to_owned()], vec!["950000".to_owned()]));
        assert!(v("kernel.sched_rt_runtime_us", "500000").is_empty(), "a limit of the user's own");
        assert_eq!(v("cpu.smt", "on"), ["off"]);
        assert!(v("cpu.smt", "off").is_empty(), "never switched on");
        let ph = phases_for("irq.nvidia", "Scheduler");
        assert_eq!((ph.len(), ph[0].0, ph[0].1.gpu), (1, Phase::Idle, true));
        assert!(stepped("kernel.sched_rt_runtime_us"), "no value between the limit and none");
    }
    const TUNABLES_WITHOUT_THEM: &[&str] = &["vm.dirty", "blk.scheduler", "disk.bdi_max_ratio", "vm.swappiness"];

    /// 8 ms less in an action is a small gain, not a thousandfold one; and a session with these benchmarks puts
    /// every other row on the same scale as one without.
    #[test]
    fn new_families_do_not_move_the_scale_of_other_rows() {
        let wait = |ms| s(&[(Metric::RcuWaitMs, ms)]);
        let e = metric_effects(&[wait(8.0), wait(8.1), wait(7.9)], &[wait(0.02), wait(0.03)])[&Metric::RcuWaitMs];
        assert!((0.06..0.09).contains(&e), "{e}");
        let load = |ns| s(&[(Metric::CollapseNs, ns)]);
        let e = metric_effects(&[load(10.0), load(10.1), load(9.9)], &[load(6.4), load(6.5)])[&Metric::CollapseNs];
        assert!((0.02..0.05).contains(&e), "a shorter page walk is a few percent of a load from memory: {e}");
        let mut fx: BTreeMap<Metric, f64> = [(Metric::WakeP99Us, 0.1), (Metric::GameTailMs, 0.0), (Metric::ReadMbs, 0.1), (Metric::WriteMbs, 0.0)].into();
        let before = fold(&fx);
        fx.extend([(Metric::RcuWaitMs, 0.0), (Metric::FileScanMs, 0.0), (Metric::SmallFilesMs, 0.0), (Metric::CollapseNs, 0.0)]);
        let after = fold(&fx);
        for (a, b) in [(before.lat, after.lat), (before.thr, after.thr)] { assert!((a.unwrap() - b.unwrap()).abs() < 1e-12, "{a:?} {b:?}"); }
    }

    /// Under load the ballast's spinners take the preferred die, so the probes would measure the other one.
    #[test]
    fn the_v_cache_preference_is_measured_on_a_quiet_machine_only() {
        assert_eq!(why_excluded("cpu.x3d_mode"), None);
        let ph = phases_for("cpu.x3d_mode", "CPU");
        assert_eq!(ph.len(), 1);
        assert!(ph[0].0 == Phase::Idle && ph[0].1.idle && ph[0].1.cpu, "power, game loop and cache loop");
        assert!(why_excluded("sched.itmt").is_some());
        for k in ["cpu.boost_ccd0", "cpu.boost_ccd1"] {
            assert_eq!(why_excluded(k), None);
            assert_eq!(phases_for(k, "CPU"), ph, "one die's boost: the spinners would fill both dies");
        }
    }

    /// Device rows with a power and a drive wake-up effect per value of the NVMe sleep limit.
    fn nvme_rows(lat: f64) -> Vec<Row> {
        let cfgs: Vec<Cfg> = vec![vec![], vec![kv("pm.nvme_latency_us", "0")]];
        mk_rows(Phase::Dev, 24, 12, &cfgs, |_, cf| (if cf.is_empty() { [0.0, f64::NAN, 0.0, f64::NAN] } else { [lat, f64::NAN, -0.06, f64::NAN] }, PowerSrc::Battery, String::new(), f64::NAN))
    }

    #[test]
    fn a_drives_wake_up_counts_next_to_its_power_by_the_storage_weight() {
        let mut c = Calibration { rows: nvme_rows(0.4), ..Default::default() };
        c.refs.insert("pm.nvme_latency_us".into(), "100000".into());
        let gain = |c: &Calibration, w: [f64; 4], io: f64| c.joint(w, Blend { load: 0.5, io })
            .map(|j| j.eval_diff(&[kv("pm.nvme_latency_us", "0")], &[kv("pm.nvme_latency_us", "100000")]).0);
        assert!(gain(&c, [1.0, 0.0, 1.0, 0.0], 1.0).unwrap() > 0.2, "a faster first read outweighs the watts");
        assert!(gain(&c, [1.0, 0.0, 1.0, 0.0], 0.0).unwrap() < 0.0, "storage does not matter: only the watts are left");
        assert!(gain(&c, [1.0, 0.0, 0.0, 0.0], 1.0).unwrap() > 0.2, "also for weights without power");
        let m = |io| c.get("pm.nvme_latency_us", "100000", "0", Blend { load: 0.5, io }).unwrap();
        assert!((m(0.5).lat.unwrap() - 0.5 * m(1.0).lat.unwrap()).abs() < 1e-9 && m(1.0).lat.unwrap() > 0.2);
        assert_eq!(m(0.5).pwr, m(1.0).pwr);
        // Rows of a version without the reading still give their power.
        c.rows.iter_mut().for_each(|r| r.y[0] = f64::NAN);
        c.invalidate();
        assert!(gain(&c, [1.0, 0.0, 1.0, 0.0], 1.0).unwrap() < 0.0);
    }

    #[test]
    fn unattended_nvme_doses_never_let_a_drive_sleep_deeper_than_it_booted() {
        let v = |live: &str| override_values("pm.nvme_latency_us", live, 16 << 20).unwrap();
        assert_eq!(v("100000"), ["0", "10000"]);
        assert_eq!(v("500"), ["0"]);
        assert!(v("0").is_empty(), "sleep switched off at boot may be a workaround for a drive that fails to wake");
        assert!(v("mixed").is_empty() && v("any").is_empty());
    }

    #[test]
    fn a_wifi_probe_is_kept_and_old_signatures_read_without_one() {
        let old = json!({"version": 11, "coupling": {"c": 0.5}, "rows": [], "keys": {}});
        let c = Calibration::from_json(&old);
        assert!(c.wifi.is_none() && c.coupling.is_some());
        let mut c = c;
        c.wifi = Some(json!({"adapter": "mt7925e", "lat": 0.4}));
        c.wifi_rows.insert("net.iwlwifi_uapsd".into(), json!({"adapter": "iwlwifi", "lat": 0.1}));
        assert_eq!(Calibration::from_json(&c.to_json()).wifi_rows, c.wifi_rows);
        assert_eq!(Calibration::from_json(&c.to_json()).wifi, c.wifi);
        assert_eq!(serde_json::from_slice::<Value>(&c.file_body().unwrap()).unwrap()["wifi"]["lat"], json!(0.4), "the file too");
    }

    #[test]
    fn every_tunable_has_one_of_the_groups() {
        let mut seen = std::collections::BTreeSet::new();
        for t in crate::tune::TUNABLES { let g = group_of(t.key, t.group); assert!(GROUPS.contains(&g), "{}: {g}", t.key); seen.insert(g); }
        assert_eq!(seen.len(), GROUPS.len(), "a group no setting belongs to: {seen:?}");
        for (key, table, g) in [("kernel.sched_bore", "Scheduler", "bore"), ("cpu.idle_governor", "CPU", "idle"), ("vm.swappiness", "Memory", "memory"),
                                ("sched.migration_cost_ns", "Scheduler", "balance"), ("thp", "Memory", "thp"), ("cpu.boost", "CPU", "cpu")] { assert_eq!(group_of(key, table), g, "{key}"); }
    }
    #[test]
    fn reference_scatter_pools_earlier_sessions_of_the_same_phase_and_source() {
        let mut c = Calibration::default();
        for (s, sd) in [(1, 2.0), (2, 4.0), (3, 6.0)] {
            c.note_baseline(json!({"sess": s, "phase": "idle", "src": "rapl", "bv": BENCH_VERSION, "m": {"wake p99": [100.0, sd], "alloc stalls": [0.0, 0.5]}}));
        }
        c.note_baseline(json!({"sess": 4, "phase": "idle", "src": "battery", "bv": BENCH_VERSION, "m": {"wake p99": [100.0, 50.0]}}));
        c.note_baseline(json!({"sess": 5, "phase": "load", "src": "rapl", "bv": BENCH_VERSION, "m": {"wake p99": [100.0, 50.0]}}));
        let sd = c.ref_log_sd_for(Phase::Idle, PowerSrc::Rapl, BENCH_VERSION);
        assert!((sd[&Metric::WakeP99Us] - 0.04).abs() < 1e-12, "median of the three rapl idle sessions: {sd:?}");
        assert!((sd[&Metric::StallsPerSec] - 0.5).abs() < 1e-12, "a counter at 0 is read against its offset");
        assert!(c.ref_log_sd_for(Phase::Io, PowerSrc::Rapl, IO_BENCH_VERSION).is_empty());
    }
}
