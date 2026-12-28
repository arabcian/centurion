//! What each goal is used for, and which of it a setting touches. Autotune leaves out what the chosen goal's workloads do
//! not notice (`autotune::scope_pass`), and asks more of a setting that touches them only on the side.
//!
//! The table says where a setting can show, not how much it brings: that stays with the measurements and the estimates.
//! It is a judgement from what the kernel documents each setting to do, not a measurement.

use crate::autotune::Goal;
use serde_json::{json, Value};

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum Work { Game, Desktop, Compute, Storage, Network, Idle }
use Work::{Compute, Desktop, Game, Idle, Network, Storage};

/// How much a goal has to do with a workload, or with a setting through its workloads.
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum Relation { Direct, Indirect, Irrelevant, Uncertain }

impl Relation {
    pub fn key(self) -> &'static str {
        match self { Relation::Direct => "direct", Relation::Indirect => "indirect", Relation::Irrelevant => "irrelevant", Relation::Uncertain => "uncertain" }
    }
}

impl Work {
    pub const ALL: [Work; 6] = [Game, Desktop, Compute, Storage, Network, Idle];
    pub fn key(self) -> &'static str {
        match self { Game => "game", Desktop => "desktop", Compute => "compute", Storage => "storage", Network => "network", Idle => "idle" }
    }
    pub fn label(self) -> &'static str {
        match self {
            Game => "Games", Desktop => "Everyday desktop use", Compute => "Builds and long computations",
            Storage => "File transfers", Network => "Network traffic", Idle => "Battery and idle time",
        }
    }
    /// What the goal has to do with this workload.
    pub fn relation(self, goal: Goal) -> Relation {
        use Relation::*;
        match (goal, self) {
            (Goal::Gaming, Game) => Direct,
            // Launchers and voice chat run beside a game, it streams its data from the drive and talks to a server.
            (Goal::Gaming, Desktop | Storage | Network) => Indirect,
            (Goal::Throughput, Compute | Storage) => Direct,
            (Goal::Throughput, Network) => Indirect,
            // A desktop waits for its user most of the time, so idle power, heat and fan noise are part of it.
            (Goal::Desktop, Desktop | Network | Idle) => Direct,
            (Goal::Desktop, Storage) => Indirect,
            (Goal::PowerSave, Idle) => Direct,
            (Goal::PowerSave, Desktop) => Indirect,
            _ => Irrelevant,
        }
    }
}

/// `pattern`: a key, or the start of one before a `*`; the longest that fits counts. No workload: which one notices the
/// setting depends on something Autotune cannot see, and `note` says what.
pub struct Scope { pub pattern: &'static str, pub work: &'static [Work], pub note: &'static str }

const fn s(pattern: &'static str, work: &'static [Work], note: &'static str) -> Scope { Scope { pattern, work, note } }

const RUNNING: &[Work] = &[Game, Desktop, Compute];
const EVERY: &[Work] = &[Game, Desktop, Compute, Idle];

const PRESSURE: &str = "Memory management shows in programs that use a lot of memory.";
const HUGETLB: &str = "Only programs that ask for reserved huge pages notice it, such as databases and simulations.";
const RADIO: &str = "The sleep of the Wi-Fi adapter costs delay in online games and saves power while little is sent.";
const DRIVE_SLEEP: &str = "How a drive sleeps shows while it is idle and on the first access after that.";
const LINK_SLEEP: &str = "How a PCIe link sleeps shows while its device is idle and when it wakes.";

pub const SCOPES: &[Scope] = &[
    // CPU
    s("cpu.*", EVERY, "Clocks and sleep states of the processor carry whatever runs, and idle time."),
    s("cpu.x3d_mode", RUNNING, "It picks the cores that new threads start on."),
    s("cpu.smt", &[Game, Compute], "It matters when many threads run at once."),
    s("clock.source", EVERY, "Every program and the kernel read the clock."),
    s("kvm.*", &[], "Only virtual machines notice it, and Autotune cannot see whether you use any."),
    // Memory
    s("thp*", EVERY, "Huge pages speed up programs with a lot of memory, and the kernel builds them in the background."),
    s("thp.shmem_*", RUNNING, "It concerns memory that programs share."),
    s("mm.*", RUNNING, PRESSURE),
    s("mm.numa_demotion", &[Compute], "Only machines with memory of two speeds notice it."),
    s("mm.weighted_interleave_auto", &[Compute], "Only machines with several memory nodes notice it."),
    s("vm.*", RUNNING, PRESSURE),
    s("vm.dirty*", &[Game, Desktop, Compute, Storage, Idle], "Written data waits in memory: a long queue stalls programs, a short one keeps the drive awake."),
    s("vm.dirty_expire_centisecs", &[Storage, Idle], "It sets how often the drive is woken to write."),
    s("vm.dirty_writeback_centisecs", &[Storage, Idle], "It sets how often the drive is woken to write."),
    s("vm.laptop_mode", &[Storage, Idle], "It sets how often the drive is woken to write."),
    s("vm.max_map_count", &[Game], "Some Windows games need more memory mappings than the old limit."),
    s("vm.vfs_cache_pressure*", &[Desktop, Compute, Storage], "Cached file names speed up work with many files."),
    s("vm.nr_hugepages_1g", &[Compute], HUGETLB),
    s("vm.nr_overcommit_hugepages", &[Compute], HUGETLB),
    s("vm.hugetlb_optimize_vmemmap", &[Compute], HUGETLB),
    s("vm.compaction_proactiveness", EVERY, "Memory is tidied in the background, also while nothing runs."),
    s("vm.stat_interval", EVERY, "It is a regular wake-up of every processor core."),
    s("zswap.*", RUNNING, PRESSURE),
    s("zram.*", RUNNING, PRESSURE),
    s("fs.dentry_negative", &[Desktop, Compute], "Cached file names speed up work with many files."),
    s("fs.pipe_*", &[Desktop, Compute], "It concerns programs that pass data to each other."),
    // Scheduler
    s("sched.*", RUNNING, "The scheduler shows when programs compete for the processor."),
    s("sched.feat_rt_*", &[Game, Desktop], "Only threads with real-time priority notice it, such as sound."),
    s("kernel.*", RUNNING, "The scheduler shows when programs compete for the processor."),
    s("kernel.sched_autogroup", &[Game, Desktop], "It keeps background work from slowing the program in front."),
    s("kernel.sched_energy_aware", EVERY, "It decides whether threads are spread or packed on few cores."),
    s("kernel.sched_util_clamp_min_rt_default", &[Game, Desktop, Idle], "Only threads with real-time priority notice it, such as sound."),
    s("kernel.sched_rt_period_us", &[Game, Desktop], "Only threads with real-time priority notice it, such as sound."),
    s("kernel.sched_rr_timeslice_ms", &[Game, Desktop], "Only threads with real-time priority notice it, such as sound."),
    s("kernel.cfs_bandwidth_slice_us", &[Compute], "Only programs with a processor quota notice it, such as containers."),
    s("kernel.split_lock_mitigate", &[Game], "Some Windows games and emulators are slowed down by this protection."),
    s("kernel.watchdog", &[Idle], "The lockup detector is a regular wake-up of the processor."),
    s("kernel.nmi_watchdog", &[Idle], "The lockup detector is a regular wake-up of the processor."),
    s("kernel.soft_watchdog", &[Idle], "The lockup detector is a regular wake-up of the processor."),
    s("kernel.timer_migration", &[Game, Idle], "It decides whether idle cores are woken for timers."),
    s("kernel.rcu_*", &[Game, Desktop, Idle], "It decides how often the kernel interrupts the cores for its own upkeep."),
    s("mce.check_interval", &[Idle], "It is a regular wake-up of the processor."),
    s("wq.*", &[Game, Desktop, Compute, Storage], "It places the kernel's own background work."),
    s("wq.writeback_*", &[Desktop, Storage], "It concerns the kernel threads that write to the drives."),
    s("irq.affinity", &[Game, Compute], "It keeps device interrupts away from busy cores."),
    s("irq.nvme*", &[Game, Storage], "It places the interrupts of the drives."),
    s("irq.network", &[Game, Network], "It places the interrupts of the network card."),
    s("irq.nvidia", &[Game], "It places the interrupts of the graphics card."),
    s("launch.slice_us", &[Game], "It is requested for the game's own threads."),
    // Storage
    s("blk.*", &[Storage], "It shows while a drive is busy."),
    s("blk.scheduler", &[Game, Desktop, Storage], "It decides which program a busy drive serves first."),
    s("blk.read_ahead_kb", &[Game, Storage], "Files that are read from start to end gain, such as game data."),
    s("blk.wbt_lat_usec", &[Desktop, Storage], "It keeps reads quick while something writes."),
    s("disk.*", &[Storage], "It shows while a drive is busy."),
    s("disk.bfq_*", &[Desktop, Storage], "It decides which program a busy drive serves first."),
    s("disk.apm_*", &[Storage, Idle], DRIVE_SLEEP),
    s("disk.sata_devslp_ms", &[Storage, Idle], DRIVE_SLEEP),
    s("nvme*", &[Storage], "It shows while a drive is busy."),
    s("nvme.apst_*", &[Storage, Idle], DRIVE_SLEEP),
    s("raid.*", &[Storage], "Only RAID volumes notice it."),
    s("crypt.*", &[Storage], "Only encrypted volumes notice it."),
    s("fs.*", &[Storage], "It concerns how the file system writes and reads."),
    s("fs.f2fs_*", &[Storage, Idle], "The file system writes and cleans up in the background."),
    s("f2fs.*", &[Storage, Idle], "The file system writes and cleans up in the background."),
    s("fuse.*", &[Storage], "Only file systems that run as a program notice it."),
    s("smb.*", &[Storage, Network], "Only network drives notice it."),
    s("nfs.*", &[Storage, Network], "Only network drives notice it."),
    s("sunrpc.*", &[Storage, Network], "Only network drives notice it."),
    // Network
    s("net.*", &[Network], "It concerns network connections."),
    s("net.wifi_power_save", &[Game, Network, Idle], RADIO),
    s("net.mt76_*", &[Game, Network, Idle], RADIO),
    s("net.rtw8*", &[Game, Network, Idle], RADIO),
    s("net.iwlwifi_uapsd", &[Game, Network, Idle], RADIO),
    s("net.mac80211_*", &[Game, Network], "It decides how soon a weak Wi-Fi link is given up."),
    s("net.tcp_thin_linear_timeouts", &[Game, Network], "It concerns connections that send little at a time, such as online games."),
    s("net.eee", &[Network, Idle], "The network cable's link sleeps between packets."),
    s("net.wol", &[Idle], "It decides what the network card does while the computer sleeps."),
    s("net.unix_max_dgram_qlen", &[Desktop], "Programs on this computer send each other messages this way."),
    s("conntrack.*", &[Network], "It concerns network connections."),
    s("rf.*", &[Network, Idle], "A radio that is off saves power."),
    // Power and devices
    s("pm.*", &[Idle], "It concerns suspend, hibernation and devices at rest."),
    s("pm.usb_runtime", &[Desktop, Idle], "USB devices sleep when they are not used."),
    s("pm.nvme*", &[Storage, Idle], DRIVE_SLEEP),
    s("pm.sata_alpm", &[Storage, Idle], DRIVE_SLEEP),
    s("pm.ahci_*", &[Storage, Idle], DRIVE_SLEEP),
    s("pci.*", &[Game, Idle], LINK_SLEEP),
    s("pci.aspm_nvme*", &[Storage, Idle], LINK_SLEEP),
    s("pci.aspm_network", &[Network, Idle], LINK_SLEEP),
    s("pci.link_cap*", &[Game, Storage, Idle], "It limits the speed of a PCIe link."),
    s("pci.latency_timer", &[], "Only old PCI devices notice it, and Autotune cannot see whether one of them matters to you."),
    s("usb.*", &[Game, Desktop], "It concerns mice, keyboards, controllers and other USB devices."),
    s("usb.autosuspend*", &[Desktop, Idle], "USB devices sleep when they are not used."),
    s("usb.lpm_u1_u2", &[Storage, Idle], "USB devices sleep when they are not used."),
    s("usb.storage_delay_s", &[Storage], "It is the wait after a USB drive is plugged in."),
    s("snd.*", &[Desktop, Idle], "The sound chip sleeps between sounds."),
    s("gpu.*", &[Game, Desktop], "It concerns what the graphics chip draws."),
    s("gpu.amdgpu_dpm", EVERY, "The graphics chip shares its power with the processor."),
    s("gpu.amdgpu_abm", &[Game, Desktop, Idle], "It dims the screen and changes the colours to save power."),
    s("gpu.intel_*", &[Game, Desktop, Idle], "It sets the clock of the graphics chip."),
    s("gpu.vblank_off_ms", &[Idle], "It concerns a screen that shows a still picture."),
    s("gpu.output_poll", &[Idle], "It is a regular wake-up of the graphics chip."),
    s("gpu.xe_d3cold_mb", &[Game, Idle], "It decides when an idle graphics card is switched off."),
    s("npu.power_mode", &[Compute, Idle], "It sets the clock of the AI processor."),
    s("bat.cache_ms", &[Idle], "It concerns how often the battery is read."),
    s("amd.pmf_*", EVERY, "It sets how often the power limits follow the load."),
];

/// Rows whose rule only undoes what a tool left behind and no goal wants. They are kept whatever the goal is.
pub const REPAIRS: &[&str] = &["clock.source", "cpu.ccd_park", "kernel.rcu_expedited", "kernel.sched_schedstats", "mm.lru_gen", "mm.ksm_run", "wq.affinity_scope"];

/// Rows one rule writes together: they stay or go together.
pub const TOGETHER: &[&[&str]] = &[
    &["net.tcp_congestion", "net.default_qdisc"],
    &["snd.hda_power_save", "snd.hda_power_save_controller"],
    &["vm.swappiness", "vm.page_cluster", "zswap.enabled", "zswap.shrinker_enabled", "zswap.compressor"],
];

/// The table's row for a setting (or a model name such as "thp", "vm.dirty").
pub fn of(key: &str) -> Option<&'static Scope> {
    let fits = |p: &str| p == key || p.strip_suffix('*').is_some_and(|start| key.starts_with(start));
    SCOPES.iter().filter(|s| fits(s.pattern)).max_by_key(|s| s.pattern.len())
}

/// What `goal` has to do with a setting: the closest of its workloads. A setting the table does not know is uncertain.
pub fn relation(goal: Goal, key: &str) -> Relation {
    let work = of(key).map_or(&[][..], |s| s.work);
    let has = |r: Relation| work.iter().any(|w| w.relation(goal) == r);
    if work.is_empty() { Relation::Uncertain }
        else if has(Relation::Direct) { Relation::Direct }
        else if has(Relation::Indirect) { Relation::Indirect }
        else { Relation::Irrelevant }
}

/// The rows that stay or go with `key`, itself included.
pub fn together(key: &str) -> Vec<&str> {
    TOGETHER.iter().find(|g| g.contains(&key)).map_or_else(|| vec![key], |g| g.to_vec())
}

/// The workloads of a goal, the ones it is about first.
pub fn goal_json(goal: Goal) -> Value {
    let of = |r: Relation| Work::ALL.into_iter().filter(move |w| w.relation(goal) == r);
    of(Relation::Direct).chain(of(Relation::Indirect)).map(|w| json!({"key": w.key(), "label": w.label(), "relation": w.relation(goal).key()})).collect()
}

/// The workloads a setting shows in: those of `goal` where it has any, else all of them.
pub fn keys(goal: Goal, key: &str) -> Vec<&'static str> {
    let all = of(key).map_or(&[][..], |s| s.work);
    let ours: Vec<&'static str> = all.iter().filter(|w| w.relation(goal) != Relation::Irrelevant).map(|w| w.key()).collect();
    if ours.is_empty() { all.iter().map(|w| w.key()).collect() } else { ours }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::tune;

    /// A row without an entry would count as uncertain and never be chosen: a new row needs its workloads here.
    #[test]
    fn every_row_autotune_can_decide_has_its_workloads() {
        let rows = || tune::TUNABLES.iter().map(|t| t.key).filter(|k| tune::home(k).is_empty())
            .chain(["thp", "vm.dirty", crate::autotune::EPP_DIES_KEY, crate::autotune::SLICE_KEY]);
        let missing: Vec<&str> = rows().filter(|k| of(k).is_none()).collect();
        assert!(missing.is_empty(), "{missing:?}");
        for s in SCOPES {
            assert!(rows().any(|k| of(k).is_some_and(|x| x.pattern == s.pattern)), "{}: no row uses it", s.pattern);
            assert_eq!(SCOPES.iter().filter(|x| x.pattern == s.pattern).count(), 1, "{}", s.pattern);
            assert!(s.note.ends_with('.'), "{}", s.pattern);
        }
        for k in REPAIRS.iter().chain(TOGETHER.iter().copied().flatten()) { assert!(tune::find(k).is_some(), "{k}"); }
    }

    #[test]
    fn a_setting_relates_to_a_goal_through_its_closest_workload() {
        use Relation::*;
        for (key, want) in [
            // power saving, gaming, throughput, desktop
            ("cpu.boost", [Direct; 4]),
            ("vm.max_map_count", [Irrelevant, Direct, Irrelevant, Irrelevant]),
            ("pm.mem_sleep", [Direct, Irrelevant, Irrelevant, Direct]),
            ("raid.group_threads", [Irrelevant, Indirect, Direct, Indirect]),
            ("net.tcp_congestion", [Irrelevant, Indirect, Indirect, Direct]),
            ("nvme.apst_primary_ms", [Direct, Indirect, Direct, Direct]),
            ("kvm.halt_poll_ns", [Uncertain; 4]),
            ("no.such_row", [Uncertain; 4]),
        ] {
            assert_eq!(Goal::ALL.map(|g| relation(g, key)), want, "{key}");
        }
        for g in Goal::ALL { assert!(goal_json(g)[0]["relation"] == "direct", "{g:?}"); }
    }
}
