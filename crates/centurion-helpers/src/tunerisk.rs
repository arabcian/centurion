//! What the settings of [`crate::tune`] can do to the computer and to each other: the risk level of every
//! row, its unit, which rows have to agree, which one works only after another, and how far a typed value may be
//! corrected before it is written. Everything here is a table or a pure function; reading the machine is up to `tune`.

use crate::tune::{self, Kind, Tunable};
use crate::tunerefusal::{Code, Refusal};
use serde_json::{json, Value};

// ── risk ──────────────────────────────────────────────────────────────────

/// By the worst realistic outcome. High and critical values are written only as a trial or when confirmed on this computer.
#[derive(Clone, Copy, PartialEq, Eq, PartialOrd, Ord, Debug)]
pub enum Risk {
    /// Only speed or battery; gone after a restart.
    Low = 0,
    /// A noticeable hang, a short loss of the network, a slower device; can be undone.
    Medium = 1,
    /// A freeze, loss of picture, input or connection, memory running out, heat, no way back from sleep.
    High = 2,
    /// Data loss, or a disk or graphics card dropping out. A trial may not show it.
    Critical = 3,
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum Why { Freeze, Heat, Memory, Data, Device, Link, Sleep }

impl Why {
    pub fn as_str(self) -> &'static str {
        match self {
            Why::Freeze => "freeze", Why::Heat => "heat", Why::Memory => "memory", Why::Data => "data",
            Why::Device => "device", Why::Link => "link", Why::Sleep => "sleep",
        }
    }
}

/// Every high and critical row. A row that is in none of the two tables is low.
const RISKY: &[(Risk, Why, &[&str])] = &[
    (Risk::Critical, Why::Data, &["blk.write_cache", "blk.io_timeout_ms"]),
    (Risk::Critical, Why::Device, &[
        "disk.scsi_eh_timeout_s", "pci.aspm_links", "pci.aspm_nvme1", "pci.aspm_nvme2",
        "pci.link_cap1", "pci.link_cap2", "pci.link_cap3", "pci.link_cap4",
    ]),
    (Risk::High, Why::Freeze, &[
        "clock.source", "sched.ext", "sched.ext_mode", "sched.feat_wakeup_preemption", "sched.feat_rt_runtime_share",
        "kernel.sched_rt_runtime_us", "kernel.sched_rt_period_us", "kernel.soft_watchdog", "cpu.smt", "cpu.ccd_park",
        "cpu.max_freq_ccd0", "cpu.max_freq_ccd1", "cpu.max_freq_pcore", "cpu.max_freq_ecore", "net.busy_poll", "net.busy_read",
    ]),
    (Risk::High, Why::Heat, &["cpu.rapl_pl1", "cpu.rapl_pl2", "cpu.cstate_max"]),
    (Risk::High, Why::Memory, &[
        "vm.min_free_kbytes", "vm.overcommit_memory", "vm.lowmem_reserve_ratio_dma32", "vm.nr_hugepages", "vm.nr_hugepages_1g",
        "vm.numa_stat",
    ]),
    (Risk::High, Why::Data, &["disk.bdi_strict_limit", "fs.btrfs_reclaim_pct"]),
    (Risk::High, Why::Device, &[
        "pm.sata_alpm", "pm.nvme_latency_us", "pm.nvme1_latency_us", "pm.nvme2_latency_us", "irq.nvidia", "gpu.i915_heartbeat_ms",
        "pci.aspm", "pci.clkpm", "pm.pci_runtime",
    ]),
    (Risk::High, Why::Link, &["rf.wlan", "net.bridge_nf_iptables", "pci.aspm_network"]),
    (Risk::High, Why::Sleep, &["pm.mem_sleep", "pm.ec_no_wakeup", "pm.freeze_filesystems", "pm.sync_on_suspend"]),
];

const MEDIUM: &[&str] = &[
    "cpu.pstate_status", "cpu.intel_pstate_status", "cpu.tcc_offset", "cpu.x3d_mode", "cpu.idle_governor",
    "thp.enabled", "thp.shmem_enabled", "mm.lru_gen_min_ttl", "vm.watermark_boost_factor",
    "vm.watermark_scale_factor", "vm.zone_reclaim_mode", "vm.dirty_background_ratio", "vm.dirty_ratio",
    "vm.dirty_background_bytes", "vm.dirty_bytes", "vm.dirty_writeback_centisecs", "vm.dirty_expire_centisecs",
    "zswap.enabled", "zram.1_mem_limit_bytes", "fs.f2fs_cp_interval_s", "zram.2_mem_limit_bytes", "kernel.watchdog",
    "kernel.nmi_watchdog", "kernel.watchdog_thresh", "kernel.rcu_expedited", "kernel.rcu_normal",
    "kernel.numa_balancing", "sched.preempt", "sched.feat_next_buddy", "sched.feat_run_to_parity",
    "sched.feat_preempt_short", "sched.feat_delay_dequeue", "sched.feat_hrtick", "sched.feat_sis_util",
    "sched.feat_ttwu_queue", "sched.feat_cache_hot_buddy", "sched.feat_place_lag",
    "sched.feat_place_deadline_initial", "sched.feat_place_rel_deadline", "sched.feat_pick_buddy",
    "sched.feat_delay_zero", "sched.feat_wa_idle", "sched.feat_wa_weight", "sched.feat_wa_bias",
    "sched.feat_util_est", "sched.feat_attach_age_load", "sched.feat_nontask_capacity", "sched.feat_lb_min",
    "sched.feat_ni_random", "sched.feat_ni_rate", "sched.feat_hrtick_dl", "sched.feat_paranoid_avg",
    "vm.min_slab_ratio", "vm.min_unmapped_ratio", "vm.oom_kill_allocating_task", "vm.overcommit_ratio",
    "vm.admin_reserve_kbytes", "vm.user_reserve_kbytes", "mm.damon_reclaim", "kernel.numa_promote_rate_limit",
    "net.wifi_aql_enable", "net.wifi_aql_threshold", "net.wifi_napi_threaded", "net.mt76_runtime_pm",
    "net.mt76_idle_timeout", "net.mt76_deep_sleep", "bt.conn_min_interval", "bt.conn_max_interval",
    "vm.oom_dump_tasks", "thp.shmem_16k", "thp.shmem_32k", "thp.shmem_128k", "thp.shmem_256k", "thp.shmem_512k",
    "thp.shmem_1m", "mm.damon_lru_sort", "wq.cpumask", "irq.affinity", "irq.nvme", "irq.nvme1", "irq.nvme2",
    "irq.network", "kernel.hung_task_timeout_s", "kernel.hung_task_check_s", "kernel.rcu_first_fqs",
    "kernel.rcu_next_fqs", "kernel.rcu_wake_from_gp", "sched.feat_rt_push_ipi", "blk.scheduler", "blk.wbt_lat_usec",
    "blk.nr_requests", "blk.discard_max_bytes", "blk.max_sectors_kb", "blk.nvme1.scheduler",
    "blk.nvme1.nr_requests", "blk.nvme1.max_sectors_kb", "blk.nvme1.wbt_lat_usec", "blk.nvme2.scheduler",
    "blk.nvme2.nr_requests", "blk.nvme2.max_sectors_kb", "blk.nvme2.wbt_lat_usec", "disk.bdi_max_ratio",
    "disk.sata_queue_depth", "disk.sata_ramp_up_ms", "disk.sata_ncq_prio", "disk.sata_devslp_ms",
    "nvme.poll_queues", "nvme.write_queues", "nvme.sgl_threshold", "nvme.iopolicy", "raid.stripe_cache",
    "raid.group_threads", "raid.preread_bypass", "raid.skip_copy", "raid.sync_min_kbps", "raid.sync_max_kbps",
    "fs.f2fs_umount_discard_s", "smb.dir_cache_s", "smb.oplocks", "net.tcp_congestion", "net.default_qdisc",
    "net.wifi_power_save", "net.gro_flush_timeout", "net.napi_defer_hard_irqs", "net.napi_threaded",
    "conntrack.acct", "conntrack.timestamp", "conntrack.events", "conntrack.checksum",
    "conntrack.tcp_established_s", "conntrack.udp_s", "conntrack.udp_stream_s", "conntrack.max",
    "net.mac80211_beacon_loss", "net.mac80211_probe_wait_ms", "net.mac80211_probe_tries", "net.rtw88_no_deep_sleep",
    "net.rtw89_no_sleep", "net.iwlwifi_uapsd", "net.mwifiex_no_amsdu", "pm.hibernate_threads", "pci.latency_timer",
    "nvme.temp_warn_c", "nvme1.temp_warn_c", "nvme2.temp_warn_c", "usb.autosuspend", "usb.autosuspend_ms",
    "net.wol", "net.eee", "rf.bluetooth", "rf.wwan", "gpu.amdgpu_abm", "disk.apm_0", "disk.apm_1", "disk.apm_2",
    "disk.apm_3", "pm.ahci_runtime_timeout", "pm.ahci_disk_runtime", "pm.ahci_port_runtime", "pm.usb_runtime",
    "nvme.apst_primary_ms", "nvme.apst_primary_tol_us", "nvme.apst_secondary_ms", "nvme.apst_secondary_tol_us",
    "gpu.amdgpu_dpm", "gpu.intel_max_mhz", "gpu.intel_min_mhz", "gpu.intel_slpc_profile", "gpu.vblank_off_ms",
    "gpu.output_poll", "gpu.i915_preempt_ms", "gpu.i915_timeslice_ms", "gpu.i915_busywait_ns",
    "gpu.i915_ignore_eff", "gpu.i915_boost_mhz", "gpu.xe_timeslice_us", "gpu.xe_preempt_us", "gpu.xe_d3cold_mb",
    "gpu.amd_smartshift", "gpu.amdgpu_moverate",
];

/// The highest level any value of the row has.
pub fn risk(key: &str) -> Risk { risk_why(key).0 }

/// `risk` and what may happen; None for low and medium.
pub fn risk_why(key: &str) -> (Risk, Option<Why>) {
    match RISKY.iter().find(|(_, _, keys)| keys.contains(&key)) {
        Some((risk, why, _)) => (*risk, Some(*why)),
        None if MEDIUM.contains(&key) => (Risk::Medium, None),
        None => (Risk::Low, None),
    }
}

/// Which values of a risky row carry its level; the others are medium.
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum When { Always, Values(&'static [&'static str]), AboveNow }

pub fn risk_when(key: &str) -> When {
    match key {
        // Both reach the power state that old disks answer with errors.
        "pm.sata_alpm" => When::Values(&["min_power", "min_power_with_partial"]),
        "vm.min_free_kbytes" => When::AboveNow,
        _ => When::Always,
    }
}

/// The level of writing `value` where `now` stands. An unknown live value counts as the worst case.
pub fn risk_of(key: &str, value: &str, now: Option<&str>) -> Risk {
    let level = risk(key);
    let dangerous = match risk_when(key) {
        When::Always => true,
        When::Values(v) => v.contains(&value),
        When::AboveNow => match (value.parse::<i64>(), now.and_then(|n| n.parse::<i64>().ok())) { (Ok(v), Some(n)) => v > n, _ => true },
    };
    if dangerous { level } else { level.min(Risk::Medium) }
}

/// The risk fields of a full describe.
pub fn describe_risk(key: &str, now: Option<&str>, row: &mut Value) {
    let (risk, why) = risk_why(key);
    row["risk"] = json!(risk as u8);
    if let Some(why) = why { row["risk_why"] = json!(why.as_str()); }
    match risk_when(key) {
        When::Always => {}
        When::Values(v) => row["risk_when"] = json!({"values": v}),
        When::AboveNow => if let Some(n) = now.and_then(|n| n.parse::<i64>().ok()) { row["risk_when"] = json!({"above": n}); },
    }
}

// ── units ─────────────────────────────────────────────────────────────────

const UNITS: &[(&str, &[&str])] = &[
    ("kHz", &[
        "cpu.max_freq_ccd0", "cpu.max_freq_ccd1", "cpu.max_freq_pcore", "cpu.max_freq_ecore", "cpu.uncore_max_khz",
        "cpu.uncore_min_khz",
    ]),
    ("%", &[
        "cpu.max_perf_pct", "cpu.min_perf_pct", "vm.dirty_background_ratio", "vm.dirty_ratio", "zswap.max_pool_percent",
        "zswap.accept_threshold", "sched.llc_imb_pct", "sched.llc_overload_pct", "vm.min_slab_ratio",
        "vm.min_unmapped_ratio", "vm.overcommit_ratio", "net.tcp_pacing_ss_ratio", "net.tcp_pacing_ca_ratio",
        "net.tcp_comp_sack_rtt_percent", "sched.mc_imbalance_pct", "sched.pkg_imbalance_pct", "disk.bdi_max_ratio",
        "fs.btrfs_reclaim_pct",
    ]),
    ("W", &[
        "cpu.rapl_pl1", "cpu.rapl_pl2",
    ]),
    ("us", &[
        "cpu.wake_latency_us", "cpu.wake_latency_ccd0", "cpu.wake_latency_ccd1", "cpu.schedutil_rate_limit_us",
        "cpu.ondemand_sampling_us", "kernel.cfs_bandwidth_slice_us", "kernel.sched_rt_runtime_us",
        "damon.reclaim_min_age_us", "damon.lru_cold_age_us", "net.netdev_budget_usecs", "net.tcp_rcvbuf_low_rtt",
        "net.tcp_rto_min_us", "kernel.sched_rt_period_us", "wq.cpu_intensive_us", "blk.wbt_lat_usec",
        "blk.nvme1.wbt_lat_usec", "blk.nvme2.wbt_lat_usec", "net.busy_poll", "net.busy_read", "pm.nvme1_latency_us",
        "pm.nvme2_latency_us", "pm.nvme_latency_us", "nvme.apst_primary_tol_us", "nvme.apst_secondary_tol_us",
        "gpu.xe_timeslice_us", "gpu.xe_preempt_us",
    ]),
    ("ns", &[
        "kvm.halt_poll_ns", "kvm.guest_halt_poll_ns", "sched.base_slice_ns", "sched.min_base_slice_ns",
        "sched.migration_cost_ns", "kernel.sched_burst_cache_lifetime", "sched.rseq_slice_ext_nsec",
        "net.tcp_comp_sack_delay_ns", "net.tcp_comp_sack_slack_ns", "blk.kyber_read_lat_ns", "blk.kyber_write_lat_ns",
        "net.gro_flush_timeout", "gpu.i915_busywait_ns",
    ]),
    ("ms", &[
        "thp.khp_scan_sleep_ms", "thp.khp_alloc_sleep_ms", "f2fs.fs1.live.gc_min_sleep_time",
        "f2fs.fs1.gc_max_sleep_time", "f2fs.fs2.live.gc_min_sleep_time", "f2fs.fs2.gc_max_sleep_time",
        "fs.f2fs_wb_interval_ms", "sched.numa_scan_period_min_ms", "sched.numa_scan_period_max_ms",
        "sched.numa_scan_delay_ms", "sched.numa_hot_threshold_ms", "kernel.sched_rr_timeslice_ms", "mm.ksm_sleep_ms",
        "damon.reclaim_quota_ms", "mm.ksm_chain_prune_ms", "damon.lru_quota_ms", "sched.mc_min_interval",
        "sched.mc_max_interval", "sched.pkg_min_interval", "sched.pkg_max_interval", "blk.io_timeout_ms",
        "blk.dl_read_expire_ms", "blk.dl_write_expire_ms", "blk.bfq_slice_idle_ms", "disk.dl_prio_aging_ms",
        "disk.bfq_fifo_sync_ms", "disk.bfq_fifo_async_ms", "disk.bfq_timeout_sync_ms", "disk.sata_ramp_up_ms",
        "disk.sata_devslp_ms", "fs.f2fs_no_gc_sleep_ms", "fs.f2fs_discard_min_ms", "fs.f2fs_discard_mid_ms",
        "fs.f2fs_discard_max_ms", "net.txq_reselection_ms", "net.tcp_rto_max_ms", "net.mac80211_probe_wait_ms",
        "pm.disk_events_poll_ms", "usb.autosuspend_ms", "pm.ahci_runtime_timeout", "nvme.apst_primary_ms",
        "nvme.apst_secondary_ms", "usb.mouse_poll_ms", "usb.joystick_poll_ms", "usb.keyboard_poll_ms",
        "gpu.vblank_off_ms", "gpu.i915_heartbeat_ms", "gpu.i915_preempt_ms", "gpu.i915_timeslice_ms", "bat.cache_ms",
        "amd.pmf_metrics_ms", "amd.pmf_actions_ms",
    ]),
    ("s", &[
        "vm.dirtytime_expire_seconds", "f2fs.fs1.gc_idle_interval", "f2fs.fs1.discard_idle_interval",
        "f2fs.fs2.gc_idle_interval", "f2fs.fs2.discard_idle_interval", "fs.f2fs_cp_interval_s",
        "kernel.watchdog_thresh", "mm.ksm_advisor_target_s", "net.tcp_fin_timeout", "net.tcp_keepalive_time",
        "net.tcp_keepalive_intvl", "kernel.hung_task_timeout_s", "kernel.hung_task_check_s", "disk.scsi_eh_timeout_s",
        "fs.ext4_sb_update_s", "fs.xfs_prealloc_s", "fs.f2fs_idle_s", "fs.f2fs_umount_discard_s", "smb.dir_cache_s",
        "net.tcp_fastopen_blackhole_s", "conntrack.tcp_established_s", "conntrack.udp_s", "conntrack.udp_stream_s",
        "snd.hda_power_save", "usb.autosuspend", "usb.storage_delay_s", "mce.check_interval",
    ]),
    ("KiB", &[
        "vm.min_free_kbytes", "vm.admin_reserve_kbytes", "vm.user_reserve_kbytes", "blk.read_ahead_kb",
        "blk.max_sectors_kb", "blk.nvme1.read_ahead_kb", "blk.nvme1.max_sectors_kb", "blk.nvme2.read_ahead_kb",
        "blk.nvme2.max_sectors_kb", "fs.ext4_zeroout_kb", "nfs.congestion_kb",
    ]),
    ("B", &[
        "vm.dirty_background_bytes", "vm.dirty_bytes", "zram.1_mem_limit_bytes", "zram.2_mem_limit_bytes",
        "mm.fault_around_bytes", "damon.reclaim_quota_bytes", "net.tcp_limit_output_bytes", "net.tcp_rmem_max",
        "net.tcp_wmem_max", "net.rmem_max", "net.wmem_max", "blk.discard_max_bytes", "btrfs.discard_max_size",
        "net.tcp_notsent_lowat", "pm.image_size", "fs.pipe_max_size", "net.rmem_default", "net.wmem_default",
    ]),
    ("cs", &[
        "vm.dirty_writeback_centisecs", "vm.dirty_expire_centisecs", "fs.xfs_syncd_cs",
    ]),
    ("MiB", &[
        "sched.numa_scan_size_mb", "usb.usbfs_memory_mb", "gpu.xe_d3cold_mb",
    ]),
    ("permille", &[
        "damon.lru_hot_permille",
    ]),
    ("jiffies", &[
        "kernel.rcu_first_fqs", "kernel.rcu_next_fqs",
    ]),
    ("KiB/s", &[
        "raid.sync_min_kbps", "raid.sync_max_kbps",
    ]),
    ("°C", &[
        "nvme.temp_warn_c", "nvme1.temp_warn_c", "nvme2.temp_warn_c",
    ]),
    ("MHz", &[
        "gpu.intel_max_mhz", "gpu.intel_min_mhz", "gpu.i915_boost_mhz",
    ]),
];

/// The unit a number of this row is in; empty for a plain number.
pub fn unit(key: &str) -> &'static str { UNITS.iter().find(|(_, keys)| keys.contains(&key)).map_or("", |(u, _)| u) }

/// Units that convert into each other, as multiples of the smallest. "MB" is in none: it may mean 10^6 or 2^20 bytes.
const FAMILIES: &[&[(&str, i64)]] = &[
    &[("B", 1), ("KiB", 1 << 10), ("MiB", 1 << 20), ("GiB", 1 << 30)],
    &[("KiB/s", 1), ("MiB/s", 1 << 10), ("GiB/s", 1 << 20)],
    &[("ns", 1), ("us", 1_000), ("µs", 1_000), ("μs", 1_000), ("ms", 1_000_000), ("cs", 10_000_000), ("s", 1_000_000_000)],
    &[("kHz", 1), ("MHz", 1_000), ("GHz", 1_000_000)],
    &[("W", 1)],
    &[("%", 1)],
    &[("°C", 1)],
];

/// `n` of `from` in `to`; None unless it comes out as a whole number.
fn convert(n: i64, from: &str, to: &str) -> Option<i64> {
    FAMILIES.iter().find_map(|f| {
        let size = |u: &str| f.iter().find(|(name, _)| name.to_lowercase() == u.to_lowercase()).map(|(_, s)| *s);
        let (a, b) = (size(from)?, size(to)?);
        let total = n.checked_mul(a)?;
        (total % b == 0).then_some(total / b)
    })
}

// ── rows that belong together ─────────────────────────────────────────────

/// `lo` has to stay at or below `hi` (below it if `strict`), at every moment of a change.
pub struct Pair { pub lo: &'static str, pub hi: &'static str, pub strict: bool }
const fn le(lo: &'static str, hi: &'static str) -> Pair { Pair { lo, hi, strict: false } }
const fn lt(lo: &'static str, hi: &'static str) -> Pair { Pair { lo, hi, strict: true } }

pub const PAIRS: &[Pair] = &[
    le("cpu.min_perf_pct", "cpu.max_perf_pct"),
    le("cpu.uncore_min_khz", "cpu.uncore_max_khz"),
    lt("cpu.conservative_down_threshold", "cpu.conservative_up_threshold"),
    lt("vm.dirty_background_ratio", "vm.dirty_ratio"),
    lt("vm.dirty_background_bytes", "vm.dirty_bytes"),
    le("f2fs.fs1.live.gc_min_sleep_time", "f2fs.fs1.gc_max_sleep_time"),
    le("f2fs.fs2.live.gc_min_sleep_time", "f2fs.fs2.gc_max_sleep_time"),
    le("sched.numa_scan_period_min_ms", "sched.numa_scan_period_max_ms"),
    le("kernel.sched_rt_runtime_us", "kernel.sched_rt_period_us"),
    le("bt.conn_min_interval", "bt.conn_max_interval"),
    le("mm.ksm_advisor_min_pages", "mm.ksm_advisor_max_pages"),
    le("sched.mc_min_interval", "sched.mc_max_interval"),
    le("sched.pkg_min_interval", "sched.pkg_max_interval"),
    le("raid.preread_bypass", "raid.stripe_cache"),
    le("raid.sync_min_kbps", "raid.sync_max_kbps"),
    le("fs.ext4_min_to_scan", "fs.ext4_max_to_scan"),
    le("fs.f2fs_discard_min_ms", "fs.f2fs_discard_mid_ms"),
    le("fs.f2fs_discard_mid_ms", "fs.f2fs_discard_max_ms"),
    le("net.tcp_reordering", "net.tcp_max_reordering"),
    le("gpu.intel_min_mhz", "gpu.intel_max_mhz"),
];

/// A row's value as a number, from the request or from the machine; None where it has none.
pub type Lookup<'a> = &'a dyn Fn(&str) -> Option<i64>;

impl Pair {
    fn fits(&self, lo: i64, hi: i64) -> bool { if self.strict { lo < hi } else { lo <= hi } }
}

/// A byte or percent limit of the dirty pages reads 0 while the other form is in use: no value to compare with.
fn value(look: Lookup, key: &str) -> Option<i64> { look(key).filter(|v| *v != 0 || !key.starts_with("vm.dirty_")) }

/// The partners of a row, and what the row has to be compared with them.
pub fn partners(key: &str) -> impl Iterator<Item = (&'static str, &'static str)> + '_ {
    PAIRS.iter().filter_map(move |p| match (p.lo == key, p.hi == key) {
        (true, _) => Some((p.hi, if p.strict { "<" } else { "<=" })),
        (_, true) => Some((p.lo, if p.strict { ">" } else { ">=" })),
        _ => None,
    })
}

/// Every pair the change would leave the wrong way round. `want` answers for what the request writes, `live` for the
/// machine. Each requested row of such a pair is refused, with the other one named.
pub fn pair_conflicts(want: Lookup, live: Lookup) -> Vec<(&'static str, Refusal)> {
    let mut out: Vec<(&'static str, Refusal)> = Vec::new();
    for p in PAIRS {
        let (new_lo, new_hi) = (value(want, p.lo), value(want, p.hi));
        if new_lo.is_none() && new_hi.is_none() { continue; }
        let (Some(lo), Some(hi)) = (new_lo.or_else(|| value(live, p.lo)), new_hi.or_else(|| value(live, p.hi))) else { continue };
        if p.fits(lo, hi) { continue; }
        let gap = i64::from(p.strict);
        let mut refuse = |key: &'static str, tried: i64, other: &'static str, text: String, min, max| if !out.iter().any(|(k, _)| *k == key) {
            out.push((key, Refusal::new(Code::Conflict, text).tried(tried.to_string()).by(other).limit(min, max)));
        };
        if new_lo.is_some() { refuse(p.lo, lo, p.hi, format!("{lo} is above {} ({hi})", p.hi), None, Some(hi - gap)); }
        if new_hi.is_some() { refuse(p.hi, hi, p.lo, format!("{hi} is below {} ({lo})", p.lo), Some(lo + gap), None); }
    }
    out
}

/// The rows of `among` that are undone together with `key`, itself included.
pub fn group(key: &'static str, among: &dyn Fn(&str) -> bool) -> Vec<&'static str> {
    let mut out = vec![key];
    let mut i = 0;
    while i < out.len() {
        for (other, _) in partners(out[i]) { if among(other) && !out.contains(&other) { out.push(other); } }
        i += 1;
    }
    out
}

/// `key` works only while `on` has `value` (None: anything but "none").
pub struct Need { pub on: &'static str, pub value: Option<&'static str>, pub keys: &'static [&'static str] }

pub const DEPENDS: &[Need] = &[
    Need { on: "cpu.governor", value: Some("schedutil"), keys: &["cpu.schedutil_rate_limit_us"] },
    Need { on: "cpu.governor", value: Some("ondemand"), keys: &[
        "cpu.ondemand_up_threshold", "cpu.ondemand_sampling_us", "cpu.ondemand_down_factor", "cpu.ondemand_io_busy",
        "cpu.ondemand_powersave_bias",
    ] },
    Need { on: "cpu.governor", value: Some("conservative"), keys: &[
        "cpu.conservative_up_threshold", "cpu.conservative_down_threshold", "cpu.conservative_freq_step",
    ] },
    Need { on: "sched.ext", value: None, keys: &["sched.ext_mode"] },
    Need { on: "blk.scheduler", value: None, keys: &["blk.async_depth"] },
    Need { on: "blk.scheduler", value: Some("kyber"), keys: &["blk.kyber_read_lat_ns", "blk.kyber_write_lat_ns"] },
    Need { on: "blk.scheduler", value: Some("mq-deadline"), keys: &[
        "blk.dl_read_expire_ms", "blk.dl_write_expire_ms", "blk.dl_fifo_batch", "blk.dl_writes_starved",
        "disk.dl_front_merges", "disk.dl_prio_aging_ms",
    ] },
    Need { on: "blk.scheduler", value: Some("bfq"), keys: &[
        "blk.bfq_low_latency", "blk.bfq_slice_idle_ms", "disk.bfq_back_seek_max", "disk.bfq_back_seek_penalty",
        "disk.bfq_fifo_sync_ms", "disk.bfq_fifo_async_ms", "disk.bfq_timeout_sync_ms", "disk.bfq_max_budget", "disk.bfq_strict",
    ] },
];

pub fn need(key: &str) -> Option<&'static Need> { DEPENDS.iter().find(|n| n.keys.contains(&key)) }

pub type Words<'a> = &'a dyn Fn(&str) -> Option<String>;

/// The need of `key` that neither the request nor the machine meets. The narrower rows of the first setting (one CCD,
/// one drive) meet it as well. What nobody can tell counts as met: the write itself will show.
pub fn unmet(key: &str, want: Words, live: Words) -> Option<&'static Need> {
    let need = need(key)?;
    let narrow: Vec<_> = tune::narrower(need.on).collect();
    let values: Vec<String> = match want(need.on) {
        // Written to every device; only narrower rows of the same request come after it.
        Some(all) => std::iter::once(all).chain(narrow.iter().filter_map(|k| want(k))).collect(),
        None => {
            let each: Vec<_> = narrow.iter().filter_map(|k| want(k).or_else(|| live(k))).collect();
            // A drive that no narrower row stands for is seen in the global one only.
            each.into_iter().chain(live(need.on)).collect()
        }
    };
    let met = |v: &String| tune::summary_word(v) || match need.value { Some(x) => v == x, None => v != "none" };
    (!values.is_empty() && !values.iter().any(met)).then_some(need)
}

pub fn need_refusal(need: &Need, now: Option<String>) -> Refusal {
    let text = match need.value { Some(v) => format!("works only with {} = {v}", need.on), None => format!("works only while {} is not none", need.on) };
    Refusal { needs: Some((need.on.into(), need.value.map(str::to_owned))), ..Refusal::new(Code::NeedsFirst, text) }.now(now)
}

/// Puts `rows` into an order in which no pair is the wrong way round at any moment, and a row comes after the one it
/// needs (before it when `restoring`: its file goes away with the other's old value). The rest keeps its place.
/// `want` is what will be written, `live` what stands now.
pub fn write_order(rows: &mut Vec<&'static Tunable>, want: Lookup, live: Lookup, restoring: bool) {
    let mut edges: Vec<(&str, &str)> = Vec::new();
    for p in PAIRS {
        let Some(new_lo) = value(want, p.lo) else { continue };
        // Up: make room first. Down, or nothing known: the lower one first.
        let up = value(live, p.hi).is_some_and(|hi| !p.fits(new_lo, hi));
        edges.push(if up { (p.hi, p.lo) } else { (p.lo, p.hi) });
    }
    for need in DEPENDS {
        for on in std::iter::once(need.on).chain(tune::narrower(need.on)) {
            for key in need.keys { edges.push(if restoring { (key, on) } else { (on, key) }); }
        }
    }
    let at = |rows: &[&Tunable], key: &str| rows.iter().position(|t| t.key == key);
    edges.retain(|(a, b)| at(rows, a).is_some() && at(rows, b).is_some());
    // The edges form no circle, so this ends; the bound is for a table that is wrong.
    for _ in 0..=edges.len() {
        let mut moved = false;
        for (first, then) in &edges {
            let (Some(a), Some(b)) = (at(rows, first), at(rows, then)) else { continue };
            if a > b { let row = rows.remove(a); rows.insert(b, row); moved = true; }
        }
        if !moved { return; }
    }
}

// ── typed values ──────────────────────────────────────────────────────────

/// Which numbers between the limits the kernel keeps, and what it makes of the others.
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum Step { Down(i64), Up(i64), Pow2Down, Pow2Up }

impl Step {
    pub fn to_json(self) -> Value { match self { Step::Down(n) | Step::Up(n) => json!(n), Step::Pow2Down | Step::Pow2Up => json!("pow2") } }

    /// The nearest kept values at or below and at or above `n`.
    pub fn around(self, n: i64) -> (i64, i64) {
        match self {
            Step::Down(s) | Step::Up(s) => {
                let below = n.div_euclid(s) * s;
                (below, if below == n { n } else { below.saturating_add(s) })
            }
            Step::Pow2Down | Step::Pow2Up if n < 1 => (n, n),
            Step::Pow2Down | Step::Pow2Up => {
                let below = 1i64 << (63 - n.leading_zeros());
                (below, if below == n { n } else { below.saturating_mul(2) })
            }
        }
    }

    pub fn apply(self, n: i64) -> i64 {
        let (below, above) = self.around(n);
        if matches!(self, Step::Down(_) | Step::Pow2Down) { below } else { above }
    }
}

/// What `normalize` has to know about a row.
pub struct Shape<'a> {
    pub kind: Kind,
    /// Of the row, whatever the value: the spelling of a risky row is never touched.
    pub risk: Risk,
    pub unit: &'a str,
    pub options: &'a [String],
    pub step: Option<Step>,
}

#[derive(Clone, PartialEq, Eq, Debug)]
pub struct Normal {
    pub value: String,
    /// What was asked for, where `value` is not the same.
    pub asked: Option<String>,
}

fn on_off(s: &str) -> Option<&'static str> {
    match s.to_ascii_lowercase().as_str() {
        "1" | "y" | "yes" | "on" | "true" | "enabled" => Some("1"),
        "0" | "n" | "no" | "off" | "false" | "disabled" => Some("0"),
        _ => None,
    }
}

/// Digits in groups of three, "8 192" or "8_192". A point or a comma may be a decimal sign and stays.
fn ungroup(s: &str) -> Option<String> {
    let mut groups = s.split([' ', '\u{a0}', '\u{202f}', '\u{2009}', '_']);
    let first = groups.next()?;
    let (sign, head) = first.strip_prefix('-').map_or(("", first), |h| ("-", h));
    let digits = |g: &str| !g.is_empty() && g.bytes().all(|b| b.is_ascii_digit());
    let rest: Vec<_> = groups.collect();
    let whole = digits(head) && (rest.is_empty() || head.len() <= 3) && rest.iter().all(|g| g.len() == 3 && digits(g));
    whole.then(|| format!("{sign}{head}{}", rest.concat()))
}

/// A number as typed: grouped digits, with a unit that converts into `unit` without a remainder.
fn number(s: &str, unit: &str) -> Option<i64> {
    let split = s.char_indices().rev().find(|(_, c)| c.is_ascii_digit()).map(|(i, _)| i + 1)?;
    let (n, typed) = (ungroup(s[..split].trim_end())?.parse::<i64>().ok()?, s[split..].trim());
    if typed.is_empty() || typed == unit { Some(n) } else { convert(n, typed, unit) }
}

/// The value as the kernel takes it. Low and medium rows: spelling, unit and step are put right. High and critical rows:
/// only the blanks around the value go, everything else is refused with the right spelling next to it. A number outside
/// the limits and a word that is not in the list come back as they are; the check after this one refuses them.
pub fn normalize(shape: &Shape, v: &Value) -> Result<Normal, Refusal> {
    let raw = match v {
        Value::String(s) => s.trim().to_owned(),
        Value::Number(n) => n.to_string(),
        Value::Bool(b) => if *b { "1".into() } else { "0".into() },
        _ => return Err(Refusal::new(Code::Malformed, "value must be a string or number")),
    };
    let malformed = |error: String, near: Option<String>| Refusal { near: near.into_iter().collect(), ..Refusal::new(Code::Malformed, error).tried(raw.as_str()) };
    let strict = shape.risk >= Risk::High;
    let (value, step) = match shape.kind {
        Kind::Int { .. } => {
            let n = number(&raw, shape.unit).ok_or_else(|| malformed(format!("'{raw}' is not an integer"), None))?;
            (n.to_string(), shape.step.filter(|s| s.apply(n) != n).map(|s| (s, n)))
        }
        Kind::Bool => (on_off(&raw).ok_or_else(|| malformed(format!("'{raw}' is not 0/1"), None))?.to_owned(), None),
        Kind::Choice => {
            let mut same = shape.options.iter().filter(|o| o.eq_ignore_ascii_case(&raw));
            let one = if shape.options.contains(&raw) { None } else { same.next().filter(|_| same.next().is_none()) };
            (one.unwrap_or(&raw).clone(), None)
        }
    };
    if strict {
        if value != raw { return Err(malformed(format!("'{raw}' has to be written as '{value}'"), Some(value))); }
        if let Some((step, n)) = step {
            let (below, above) = step.around(n);
            return Err(Refusal { near: vec![below.to_string(), above.to_string()], ..Refusal::new(Code::OffStep, format!("{n} is between {below} and {above}")).tried(raw) });
        }
        return Ok(Normal { value, asked: None });
    }
    let value = step.map_or(value, |(s, n)| s.apply(n).to_string());
    let asked = (value != raw).then_some(raw);
    Ok(Normal { value, asked })
}

// ── values confirmed or suspected on this computer ────────────────────────

/// Written by the helper around a risky trial; the shape is in docs/TECHNICAL.md.
pub const RECORD: &str = "/var/lib/centurion/tune-risk.json";

/// The computer a record belongs to.
pub fn machine_model() -> String {
    let dmi = |f: &str| crate::read_trimmed(std::path::Path::new("/sys/class/dmi/id").join(f).as_path()).unwrap_or_default();
    format!("{} {}", dmi("product_name"), dmi("product_version")).trim().to_owned()
}

/// (key, value) lists of a record.
#[derive(Default, Debug, PartialEq)]
pub struct Known { pub confirmed: Vec<(String, String)>, pub suspect: Vec<(String, String)> }

impl Known {
    /// Nothing from a record that is damaged or belongs to another computer.
    pub fn parse(text: &str, model: &str) -> Known {
        let Ok(v) = serde_json::from_str::<Value>(text) else { return Known::default() };
        if v["v"] != 1 || v["model"].as_str() != Some(model) { return Known::default(); }
        let list = |name: &str| v[name].as_array().into_iter().flatten()
            .filter_map(|e| Some((e.get(0)?.as_str()?.to_owned(), e.get(1)?.as_str()?.to_owned()))).collect();
        Known { confirmed: list("confirmed"), suspect: list("suspect") }
    }

    pub fn load() -> Known { crate::read_root_file(RECORD, 64 * 1024).map_or_else(Known::default, |s| Known::parse(&s, &machine_model())) }

    fn of<'a>(list: &'a [(String, String)], key: &str) -> Vec<&'a str> { list.iter().filter(|(k, _)| k == key).map(|(_, v)| v.as_str()).collect() }

    pub fn describe(&self, key: &str, row: &mut Value) {
        for (name, list) in [("confirmed", &self.confirmed), ("suspect", &self.suspect)] {
            let values = Known::of(list, key);
            if !values.is_empty() { row[name] = json!(values); }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use proptest::prelude::*;
    use std::collections::{BTreeSet, HashMap};

    const CRITICAL: &[&str] = &[
        "blk.write_cache", "blk.io_timeout_ms", "disk.scsi_eh_timeout_s", "pci.aspm_links", "pci.aspm_nvme1", "pci.aspm_nvme2",
        "pci.link_cap1", "pci.link_cap2", "pci.link_cap3", "pci.link_cap4",
    ];
    const HIGH: &[&str] = &[
        "clock.source", "sched.ext", "sched.ext_mode", "sched.feat_wakeup_preemption", "sched.feat_rt_runtime_share",
        "kernel.sched_rt_runtime_us", "kernel.sched_rt_period_us", "kernel.soft_watchdog", "cpu.smt", "cpu.ccd_park",
        "cpu.max_freq_ccd0", "cpu.max_freq_ccd1", "cpu.max_freq_pcore", "cpu.max_freq_ecore", "net.busy_poll", "net.busy_read",
        "cpu.rapl_pl1", "cpu.rapl_pl2", "cpu.cstate_max", "vm.min_free_kbytes", "vm.overcommit_memory",
        "vm.lowmem_reserve_ratio_dma32", "vm.nr_hugepages", "vm.nr_hugepages_1g", "vm.numa_stat", "disk.bdi_strict_limit",
        "fs.btrfs_reclaim_pct", "pm.sata_alpm", "pm.nvme_latency_us", "pm.nvme1_latency_us", "pm.nvme2_latency_us", "irq.nvidia",
        "gpu.i915_heartbeat_ms", "rf.wlan", "net.bridge_nf_iptables", "pci.aspm", "pci.aspm_network", "pci.clkpm",
        "pm.pci_runtime", "pm.mem_sleep", "pm.ec_no_wakeup", "pm.freeze_filesystems", "pm.sync_on_suspend",
    ];
    /// The rows that carried the `caution` mark before there were levels.
    const FORMER_CAUTION: &[&str] = &[
        "cpu.rapl_pl1", "cpu.rapl_pl2", "cpu.cstate_max", "sched.ext", "sched.ext_mode", "sched.feat_wakeup_preemption",
        "kernel.sched_rt_runtime_us", "vm.numa_stat", "vm.overcommit_memory", "vm.lowmem_reserve_ratio_dma32", "vm.nr_hugepages",
        "vm.nr_hugepages_1g", "irq.nvidia", "kernel.soft_watchdog", "kernel.sched_rt_period_us", "sched.feat_rt_runtime_share",
        "blk.io_timeout_ms", "blk.write_cache", "disk.scsi_eh_timeout_s", "fs.btrfs_reclaim_pct", "net.busy_poll", "net.busy_read",
        "net.bridge_nf_iptables", "pci.aspm_links", "pci.aspm_nvme1", "pci.aspm_nvme2", "pci.aspm_network", "pci.link_cap1",
        "pci.link_cap2", "pci.link_cap3", "pci.link_cap4", "pm.ec_no_wakeup", "rf.wlan", "gpu.i915_heartbeat_ms", "cpu.smt",
        "cpu.ccd_park",
    ];

    #[test]
    fn every_row_has_the_level_that_was_decided_for_it() {
        let of = |r: Risk| tune::TUNABLES.iter().map(|t| t.key).filter(|k| risk(k) == r).collect::<BTreeSet<_>>();
        assert_eq!(of(Risk::Critical), CRITICAL.iter().copied().collect());
        assert_eq!(of(Risk::High), HIGH.iter().copied().collect());
        assert_eq!(of(Risk::Medium).len(), 180);
        // A new row is low unless somebody thinks about it: put it in a table if it is more, then raise the number.
        assert_eq!(of(Risk::Low).len(), 359, "decide the risk level of the new row (tunerisk.rs)");
        for key in FORMER_CAUTION { assert!(risk(key) >= Risk::High, "{key}"); }
    }

    #[test]
    fn the_tables_name_each_existing_row_once() {
        let mut seen = BTreeSet::new();
        for key in RISKY.iter().flat_map(|(_, _, k)| k.iter()).chain(MEDIUM) {
            assert!(tune::find(key).is_some(), "{key}");
            assert!(seen.insert(*key), "{key} twice");
        }
        let mut seen = BTreeSet::new();
        for (unit, keys) in UNITS { for key in *keys {
            // The polling intervals of USB are a list of numbers.
            assert!(tune::find(key).is_some_and(|t| t.kind != Kind::Bool), "{key} ({unit}) is no number");
            assert!(seen.insert(*key), "{key} twice");
        } }
        for p in PAIRS { for key in [p.lo, p.hi] { assert!(matches!(tune::find(key).map(|t| t.kind), Some(Kind::Int { .. })), "{key}"); } }
        let mut seen = BTreeSet::new();
        for need in DEPENDS {
            assert!(tune::find(need.on).is_some());
            for key in need.keys { assert!(tune::find(key).is_some(), "{key}"); assert!(seen.insert(*key), "{key} twice"); }
        }
    }

    #[test]
    fn only_the_dangerous_value_of_two_rows_is_high() {
        assert_eq!(risk_of("pm.sata_alpm", "min_power", None), Risk::High);
        assert_eq!(risk_of("pm.sata_alpm", "med_power_with_dipm", None), Risk::Medium);
        assert_eq!(risk_of("vm.min_free_kbytes", "70000", Some("67584")), Risk::High);
        assert_eq!(risk_of("vm.min_free_kbytes", "60000", Some("67584")), Risk::Medium);
        assert_eq!(risk_of("vm.min_free_kbytes", "60000", None), Risk::High);
        assert_eq!(risk_of("cpu.smt", "on", Some("off")), Risk::High);
        assert_eq!(risk_of("vm.swappiness", "10", None), Risk::Low);
    }

    #[test]
    fn describe_says_which_values_are_risky() {
        let of = |key: &str, now: Option<&str>| { let mut row = json!({}); describe_risk(key, now, &mut row); row };
        assert_eq!(of("vm.swappiness", Some("60")), json!({"risk": 0}));
        assert_eq!(of("blk.write_cache", None), json!({"risk": 3, "risk_why": "data"}));
        assert_eq!(of("vm.min_free_kbytes", Some("67584")), json!({"risk": 2, "risk_why": "memory", "risk_when": {"above": 67584}}));
        assert_eq!(of("vm.min_free_kbytes", None), json!({"risk": 2, "risk_why": "memory"}));
    }

    fn norm(kind: Kind, risk: Risk, unit: &str, options: &[&str], step: Option<Step>, v: impl Into<Value>) -> Result<Normal, Refusal> {
        let options: Vec<String> = options.iter().map(|o| (*o).to_owned()).collect();
        normalize(&Shape { kind, risk, unit, options: &options, step }, &v.into())
    }
    const INT: Kind = Kind::Int { min: 0, max: 1 << 40 };

    #[test]
    fn a_harmless_row_takes_what_people_type() {
        let int = |unit: &str, v: &str| norm(INT, Risk::Medium, unit, &[], None, v).map(|n| n.value).map_err(|e| e.code);
        for (unit, typed, want) in [
            ("KiB", "8 MiB", "8192"), ("KiB", "8mib", "8192"), ("B", "1 GiB", "1073741824"), ("KiB", "8 192", "8192"), ("KiB", "8\u{a0}192 KiB", "8192"),
            ("us", "2 ms", "2000"), ("us", "50 µs", "50"), ("cs", "5 s", "500"), ("kHz", "5.2", "x"), ("kHz", "5 GHz", "5000000"), ("%", "10 %", "10"),
            ("°C", "80 °C", "80"), ("", " 42 ", "42"), ("", "-1", "-1"), ("KiB/s", "2 MiB/s", "2048"), ("", "1_000", "1000"),
            // Two readings or none: left to the user.
            ("KiB", "8 MB", "x"), ("KiB", "1,5", "x"), ("KiB", "1.500", "x"), ("KiB", "8,192", "x"), ("KiB", "81 92", "x"), ("KiB", "100 B", "x"),
            ("ms", "5 us", "x"), ("ms", "5 KiB", "x"), ("", "5 ms", "x"), ("", "", "x"), ("", "1000 1", "x"), ("KiB", "9999999999 GiB", "x"),
        ] {
            assert_eq!(int(unit, typed), if want == "x" { Err(Code::Malformed) } else { Ok(want.to_owned()) }, "{typed:?} in {unit:?}");
        }
        let word = |v: &str| norm(Kind::Choice, Risk::Low, "", &["performance", "powersave", "None", "none"], None, v).unwrap().value;
        assert_eq!(word(" Performance "), "performance");
        assert_eq!(word("none"), "none");
        assert_eq!(word("NONE"), "NONE", "two options fit");
        assert_eq!(word("turbo"), "turbo");
        assert_eq!(norm(Kind::Bool, Risk::Low, "", &[], None, "On").unwrap(), Normal { value: "1".into(), asked: Some("On".into()) });
        assert_eq!(norm(Kind::Bool, Risk::Low, "", &[], None, true).unwrap(), Normal { value: "1".into(), asked: None });
        assert!(norm(Kind::Bool, Risk::Low, "", &[], None, json!([1])).is_err());
    }

    #[test]
    fn a_number_goes_to_the_step_the_kernel_takes() {
        let n = |step, v: i64| norm(INT, Risk::Low, "", &[], Some(step), v).unwrap();
        assert_eq!(n(Step::Pow2Up, 100_000), Normal { value: "131072".into(), asked: Some("100000".into()) });
        assert_eq!(n(Step::Pow2Down, 100_000).value, "65536");
        assert_eq!(n(Step::Pow2Up, 65_536), Normal { value: "65536".into(), asked: None });
        assert_eq!((n(Step::Down(4), 131).value.as_str(), n(Step::Up(4), 129).value.as_str()), ("128", "132"));
        assert_eq!((Step::Pow2Up.around(i64::MAX), Step::Pow2Up.apply(0)), ((1 << 62, i64::MAX), 0));
        let e = norm(INT, Risk::Critical, "ms", &[], Some(Step::Up(4)), 30_001).unwrap_err();
        assert_eq!((e.code, e.near), (Code::OffStep, vec!["30000".to_owned(), "30004".to_owned()]));
    }

    #[test]
    fn a_risky_row_names_the_right_spelling_and_does_not_use_it() {
        let e = norm(INT, Risk::High, "KiB", &[], None, "128 MiB").unwrap_err();
        assert_eq!((e.code, e.near, e.tried), (Code::Malformed, vec!["131072".to_owned()], Some("128 MiB".into())));
        assert_eq!(norm(Kind::Bool, Risk::High, "", &[], None, "on").unwrap_err().near, ["1"]);
        assert_eq!(norm(Kind::Choice, Risk::High, "", &["deep", "s2idle"], None, "Deep").unwrap_err().near, ["deep"]);
        assert_eq!(norm(Kind::Choice, Risk::High, "", &["deep"], None, " deep ").unwrap().value, "deep");
    }

    proptest! {
        #[test]
        fn a_risky_value_is_never_changed(
            typed in prop_oneof!["[ ]?[-+]?[0-9 _.,]{0,9}[ ]?(MiB|KiB|ms|GHz|%)?", "[ ]?(on|Off|YES|true|deep|Deep|DEEP|none)[ ]?", ".{0,12}"],
            kind in prop_oneof![Just(INT), Just(Kind::Bool), Just(Kind::Choice)],
            risk in prop_oneof![Just(Risk::High), Just(Risk::Critical)],
            unit in prop_oneof![Just("KiB"), Just("ms"), Just("kHz"), Just("")],
            step in prop_oneof![Just(None), Just(Some(Step::Up(4))), Just(Some(Step::Pow2Down))],
        ) {
            if let Ok(n) = norm(kind, risk, unit, &["deep", "none"], step, typed.as_str()) {
                prop_assert_eq!(n, Normal { value: typed.trim().to_owned(), asked: None });
            }
        }

        #[test]
        fn a_corrected_value_stands_as_it_is(n in 0i64..1 << 30, unit in prop_oneof![Just("KiB"), Just("us"), Just("")],
                                             step in prop_oneof![Just(Step::Up(4)), Just(Step::Down(100)), Just(Step::Pow2Down), Just(Step::Pow2Up)]) {
            let once = norm(INT, Risk::Low, unit, &[], Some(step), n).unwrap();
            let twice = norm(INT, Risk::Low, unit, &[], Some(step), once.value.as_str()).unwrap();
            prop_assert_eq!(twice, Normal { value: once.value, asked: None });
        }
    }

    /// Writes the wanted values in the order found and looks at every pair after every write.
    fn walk(from: &HashMap<&str, i64>, to: &HashMap<&'static str, i64>, reversed: bool, restoring: bool) {
        let mut rows: Vec<&'static Tunable> = tune::TUNABLES.iter().filter(|t| to.contains_key(t.key)).collect();
        if reversed { rows.reverse(); }
        write_order(&mut rows, &|k| to.get(k).copied(), &|k| from.get(k).copied(), restoring);
        assert_eq!(rows.len(), to.len());
        let mut now = from.clone();
        for t in rows {
            now.insert(t.key, to[t.key]);
            for p in PAIRS {
                if let (Some(lo), Some(hi)) = (now.get(p.lo), now.get(p.hi)) { assert!(p.fits(*lo, *hi), "{} {lo} / {} {hi}: {from:?} to {to:?}", p.lo, p.hi); }
            }
        }
    }

    #[test]
    fn a_pair_is_never_the_wrong_way_round_on_the_way() {
        for p in PAIRS {
            let valid: Vec<(i64, i64)> = (1..=4).flat_map(|a| (1..=4).map(move |b| (a, b))).filter(|(a, b)| p.fits(*a, *b)).collect();
            for &(a, b) in &valid { for &(c, d) in &valid { for reversed in [false, true] { for restoring in [false, true] {
                walk(&HashMap::from([(p.lo, a), (p.hi, b)]), &HashMap::from([(p.lo, c), (p.hi, d)]), reversed, restoring);
            } } } }
        }
        // Three in a row.
        let keys = ["fs.f2fs_discard_min_ms", "fs.f2fs_discard_mid_ms", "fs.f2fs_discard_max_ms"];
        let sets: Vec<HashMap<&'static str, i64>> = (0..64).map(|i| [i % 4, i / 4 % 4, i / 16]).filter(|v| v[0] <= v[1] && v[1] <= v[2])
            .map(|v| keys.into_iter().zip(v).collect()).collect();
        for from in &sets { for to in &sets { for reversed in [false, true] { walk(from, to, reversed, false); } } }
    }

    #[test]
    fn rows_without_a_partner_keep_their_place() {
        let rows: Vec<&'static Tunable> = tune::TUNABLES.iter().filter(|t| ["vm.swappiness", "vm.dirty_ratio", "vm.dirty_background_ratio", "net.tcp_ecn"].contains(&t.key)).collect();
        let mut ordered = rows.clone();
        write_order(&mut ordered, &|_| Some(10), &|_| Some(20), false);
        assert_eq!(rows.iter().map(|t| t.key).collect::<Vec<_>>(), ordered.iter().map(|t| t.key).collect::<Vec<_>>());
    }

    #[test]
    fn a_dependent_row_comes_after_the_one_it_needs_and_goes_back_before_it() {
        let find = |k| tune::find(k).unwrap();
        for (restoring, want) in [(false, ["blk.nvme1.scheduler", "blk.dl_fifo_batch"]), (true, ["blk.dl_fifo_batch", "blk.nvme1.scheduler"])] {
            for rows in [["blk.nvme1.scheduler", "blk.dl_fifo_batch"], ["blk.dl_fifo_batch", "blk.nvme1.scheduler"]] {
                let mut rows: Vec<_> = rows.into_iter().map(find).collect();
                write_order(&mut rows, &|_| None, &|_| None, restoring);
                assert_eq!(rows.iter().map(|t| t.key).collect::<Vec<_>>(), want);
            }
        }
    }

    #[test]
    fn a_contradiction_names_both_sides() {
        let conflicts = |want: &[(&str, i64)], live: &[(&str, i64)]| {
            let look = |list: &[(&str, i64)], k: &str| list.iter().find(|(x, _)| *x == k).map(|(_, v)| *v);
            pair_conflicts(&|k| look(want, k), &|k| look(live, k))
        };
        let (lo, hi) = ("bt.conn_min_interval", "bt.conn_max_interval");
        let found = conflicts(&[(lo, 40)], &[(lo, 24), (hi, 30)]);
        assert_eq!(found.len(), 1);
        assert_eq!((found[0].0, found[0].1.code, found[0].1.by.as_deref(), found[0].1.limit), (lo, Code::Conflict, Some(hi), Some((None, Some(30)))));
        assert_eq!(conflicts(&[(lo, 40), (hi, 50)], &[(lo, 24), (hi, 30)]), []);
        assert_eq!(conflicts(&[(lo, 40), (hi, 39)], &[]).len(), 2);
        assert_eq!(conflicts(&[(lo, 40)], &[]), [], "nothing known about the other one");
        assert_eq!(conflicts(&[("cpu.conservative_down_threshold", 80)], &[("cpu.conservative_up_threshold", 80)])[0].1.limit, Some((None, Some(79))));
        // The other form is in use: no limit.
        assert_eq!(conflicts(&[("vm.dirty_background_bytes", 1 << 20)], &[("vm.dirty_bytes", 0)]), []);
    }

    #[test]
    fn a_group_reaches_over_a_shared_partner() {
        let all = group("fs.f2fs_discard_min_ms", &|_| true);
        assert_eq!(all, ["fs.f2fs_discard_min_ms", "fs.f2fs_discard_mid_ms", "fs.f2fs_discard_max_ms"]);
        assert_eq!(group("fs.f2fs_discard_min_ms", &|k| k != "fs.f2fs_discard_mid_ms"), ["fs.f2fs_discard_min_ms"]);
        assert_eq!(group("vm.swappiness", &|_| true), ["vm.swappiness"]);
    }

    #[test]
    fn a_need_is_met_by_the_request_the_machine_or_one_drive() {
        let unmet = |key: &str, want: &[(&str, &str)], live: &[(&str, &str)]| {
            let look = |list: &[(&str, &str)], k: &str| list.iter().find(|(x, _)| *x == k).map(|(_, v)| (*v).to_owned());
            super::unmet(key, &|k| look(want, k), &|k| look(live, k)).is_some()
        };
        let (dl, s, s1) = ("blk.dl_fifo_batch", "blk.scheduler", "blk.nvme1.scheduler");
        assert!(unmet(dl, &[], &[(s, "bfq")]));
        assert!(!unmet(dl, &[], &[(s, "mq-deadline")]));
        assert!(!unmet(dl, &[(s, "mq-deadline")], &[(s, "bfq")]));
        assert!(!unmet(dl, &[(s1, "mq-deadline")], &[(s, "bfq"), (s1, "none")]));
        assert!(!unmet(dl, &[], &[(s, "mixed"), (s1, "none")]), "another disk may have it");
        assert!(unmet(dl, &[(s, "none")], &[(s, "mq-deadline"), (s1, "mq-deadline")]), "the request takes it away");
        assert!(!unmet(dl, &[], &[]));
        assert!(unmet("blk.async_depth", &[], &[(s, "none")]));
        assert!(!unmet("blk.async_depth", &[], &[(s, "kyber")]));
        assert!(!unmet("vm.swappiness", &[], &[]));
        let row = need_refusal(need(dl).unwrap(), None).to_row(dl);
        assert_eq!((&row["code"], &row["needs"]), (&json!("needs_first"), &json!({"key": s, "value": "mq-deadline"})));
    }

    #[test]
    fn a_record_counts_only_on_its_own_computer() {
        let text = r#"{"v":1,"model":"83RU Legion","trying":null,"confirmed":[["cpu.smt","off"],["cpu.smt","on","b"]],"suspect":[["clock.source","hpet",7],["broken"]]}"#;
        let known = Known::parse(text, "83RU Legion");
        let mut row = json!({});
        known.describe("cpu.smt", &mut row);
        assert_eq!(row, json!({"confirmed": ["off", "on"]}));
        assert_eq!(known.suspect, [("clock.source".to_owned(), "hpet".to_owned())]);
        for (text, model) in [(text, "other"), ("{", "83RU Legion"), (r#"{"v":2,"model":"83RU Legion"}"#, "83RU Legion")] {
            assert_eq!(Known::parse(text, model), Known::default());
        }
    }
}
