//! Expected effect of the rows that calibration and autotune can handle, and of those that only show in the weight graph.
//! Researched in kernel and vendor documentation or published tests; nothing here was measured on this machine, and a
//! real measurement always goes first. The size is a judgement, the source backs the direction. A row whose direction no
//! trustworthy source supports has no record: its effect is unknown, and the test below names it.

use crate::effects::{mv, Basis, Dir, Effect, Move};
use crate::tune::Vendor;
use Dir::{Down, Off, On, To, Up};

/// One estimate and the rows it holds for: the same setting for all cores, one CCD or one drive.
pub struct Tuned { pub keys: &'static [&'static str], pub effect: Effect }

pub fn of(key: &str) -> Option<&'static Effect> { for_vendor(key, crate::tune::cpu_vendor()) }

fn for_vendor(key: &str, vendor: Vendor) -> Option<&'static Effect> {
    // The estimate starts from amd-pstate's default. Intel offers one value only, and that is its default.
    if key == "cpu.min_freq" && vendor == Vendor::Intel { return None; }
    TUNED.iter().find(|t| t.keys.contains(&key)).map(|t| &t.effect)
}

const fn row(basis: Basis, source: &'static str, keys: &'static [&'static str], stock: Option<&'static str>, moves: &'static [Move]) -> Tuned {
    Tuned { keys, effect: Effect { key: keys[0], stock, moves, off: None, advise: false, evidence: Some((basis, source)) } }
}
const fn docs(source: &'static str, keys: &'static [&'static str], stock: Option<&'static str>, moves: &'static [Move]) -> Tuned {
    row(Basis::Docs, source, keys, stock, moves)
}
const fn published(source: &'static str, keys: &'static [&'static str], stock: Option<&'static str>, moves: &'static [Move]) -> Tuned {
    row(Basis::Published, source, keys, stock, moves)
}

// Sources, each named once.
const CPUFREQ: &str = "https://docs.kernel.org/admin-guide/pm/cpufreq.html";
const AMD_PSTATE: &str = "https://docs.kernel.org/admin-guide/pm/amd-pstate.html";
const INTEL_PSTATE: &str = "https://docs.kernel.org/admin-guide/pm/intel_pstate.html";
const EPB: &str = "https://docs.kernel.org/admin-guide/pm/intel_epb.html";
const UNCORE: &str = "https://docs.kernel.org/admin-guide/pm/intel_uncore_frequency_scaling.html";
const CPUIDLE: &str = "https://docs.kernel.org/admin-guide/pm/cpuidle.html";
const SLEEP: &str = "https://docs.kernel.org/admin-guide/pm/sleep-states.html";
const RAPL: &str = "https://arxiv.org/html/2506.16046v1";
const DPTF: &str = "https://docs.kernel.org/driver-api/thermal/intel_dptf.html";
const RUNTIME_PM: &str = "https://docs.kernel.org/power/runtime_pm.html";
const THP: &str = "https://docs.kernel.org/admin-guide/mm/transhuge.html";
const LRU_GEN: &str = "https://docs.kernel.org/admin-guide/mm/multigen_lru.html";
const KSM: &str = "https://docs.kernel.org/admin-guide/mm/ksm.html";
const ZSWAP: &str = "https://docs.kernel.org/admin-guide/mm/zswap.html";
const ZRAM: &str = "https://docs.kernel.org/admin-guide/blockdev/zram.html";
const VM: &str = "https://docs.kernel.org/admin-guide/sysctl/vm.html";
const KERNEL: &str = "https://docs.kernel.org/admin-guide/sysctl/kernel.html";
const PARAMS: &str = "https://docs.kernel.org/admin-guide/kernel-parameters.html";
const BANDWIDTH: &str = "https://docs.kernel.org/scheduler/sched-bwc.html";
const UCLAMP: &str = "https://docs.kernel.org/scheduler/sched-util-clamp.html";
const ENERGY: &str = "https://docs.kernel.org/scheduler/sched-energy.html";
const CFS: &str = "https://docs.kernel.org/scheduler/sched-design-CFS.html";
const SCHEDUTIL: &str = "https://docs.kernel.org/scheduler/schedutil.html";
const RSEQ: &str = "https://docs.kernel.org/userspace-api/rseq.html";
const WORKQUEUE: &str = "https://docs.kernel.org/core-api/workqueue.html";
const SCALING: &str = "https://docs.kernel.org/networking/scaling.html";
const BFQ: &str = "https://docs.kernel.org/block/bfq-iosched.html";
const ABI_STABLE: &str = "https://docs.kernel.org/admin-guide/abi-stable.html";
const ABI_TESTING: &str = "https://docs.kernel.org/admin-guide/abi-testing.html";
const HDA: &str = "https://docs.kernel.org/sound/designs/powersave.html";
const USB: &str = "https://docs.kernel.org/driver-api/usb/power-management.html";
const LAPTOP: &str = "https://www.kernel.org/doc/html/v6.6/admin-guide/laptops/laptop-mode.html";
const PREEMPT: &str = "https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/Kconfig.preempt";
const INIT: &str = "https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/init/Kconfig";
const TCP: &str = "https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/net/ipv4/Kconfig";
const SCHED_CORE: &str = "https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/core.c";
const FEATURES: &str = "https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/features.h";
const MEMORY: &str = "https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/mm/memory.c";
const EC: &str = "https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/drivers/acpi/ec.c";
const BWCTRL: &str = "https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/drivers/pci/pcie/bwctrl.c";
const NPU: &str = "https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/drivers/accel/amdxdna/aie2_pm.c";
const SUSE: &str = "https://documentation.suse.com/sles/15-SP6/html/SLES-all/cha-tuning-memory.html";
const SCX: &str = "https://wiki.cachyos.org/configuration/sched-ext/";
const BORE: &str = "https://data.gpo.zugaina.org/CachyOS-kernels/sys-kernel/cachyos-kernel/files/7.1.5/sched-dev/0001-bore.patch";
const ASPM: &str = "https://docs.redhat.com/en/documentation/red_hat_enterprise_linux/7/html/power_management_guide/aspm";
const TLP_RUNTIME: &str = "https://linrunner.de/tlp/settings/runtimepm.html";
const TLP_GPU: &str = "https://linrunner.de/tlp/settings/graphics.html";
const TLP_DISKS: &str = "https://linrunner.de/tlp/settings/disks.html";
const FQ_CODEL: &str = "https://man7.org/linux/man-pages/man8/tc-fq_codel.8.html";
const EPP_BOOST: &str = "https://lkml.iu.edu/2607.3/07278.html";
const MIN_FREQ: &str = "https://patchew.org/linux/20241017053927.25285-1-Dhananjay.Ugwekar@amd.com";
const LZ4: &str = "https://lwn.net/Articles/751795/";
const LLC: &str = "https://www.phoronix.com/review/cache-aware-scheduling-amd-turin/4";
const LLC_PATCH: &str = "https://lkml.iu.edu/2512.3/05189.html";
const WIFI: &str = "https://www.ctrl.blog/entry/linux-wifi-dpm-latency";
const EEE: &str = "https://cse.usf.edu/~kchriste/energy/ieeeCommLetter11_1.pdf";
const RADIO: &str = "https://fedoraproject.org/wiki/SIGs/PowerManagement/WifiPowerConsumption";
const APST: &str = "https://lkml.iu.edu/hypermail/linux/kernel/1609.2/00007.html";
const SMT: &str = "https://www.tomshardware.com/pc-components/cpus/zen-4-smt-focused-testing-suggests-intel-made-a-mistake-ditching-hyper-threading-on-lunar-lake";

// fx: latency, throughput, power, footprint, stability, storage; plus is better, as in EFFECTS.
pub const TUNED: &[Tuned] = &[
    // CPU
    docs(CPUFREQ, &["cpu.governor", "cpu.governor_ccd0", "cpu.governor_ccd1"], None,
      &[mv(To, "performance", [1, 1, -2, 0, 0, 0])]),
    docs(AMD_PSTATE, &["cpu.epp", "cpu.epp_ccd0", "cpu.epp_ccd1"], None,
      &[mv(To, "performance", [1, 1, -2, 0, 0, 0]), mv(To, "balance_power", [-1, -1, 1, 0, 0, 0]), mv(To, "power", [-2, -2, 2, 0, 0, 0])]),
    docs(INTEL_PSTATE, &["cpu.epp_pcore", "cpu.epp_ecore"], None,
      &[mv(To, "performance", [1, 1, -2, 0, 0, 0]), mv(To, "balance_power", [-1, -1, 1, 0, 0, 0]), mv(To, "power", [-2, -2, 2, 0, 0, 0])]),
    published(EPP_BOOST, &["cpu.epp_boost"], Some("0"),
      &[mv(On, "1", [2, 0, -1, 0, 0, 0])]),
    docs(CPUFREQ, &["cpu.boost", "cpu.boost_ccd0", "cpu.boost_ccd1"], Some("1"),
      &[mv(Off, "0", [-1, -2, 2, 0, 0, 0])]),
    published(MIN_FREQ, &["cpu.min_freq"], Some("lowest_nonlinear"),
      &[mv(To, "cpuinfo_min", [0, -1, 0, 0, 0, 0])]),
    docs(CPUFREQ, &["cpu.max_freq_ccd0", "cpu.max_freq_ccd1", "cpu.max_freq_pcore", "cpu.max_freq_ecore"], None,
      &[mv(Down, "3000000", [-1, -2, 2, 0, 0, 0])]),
    docs(INTEL_PSTATE, &["cpu.hwp_dynamic_boost"], Some("0"),
      &[mv(On, "1", [1, 0, -1, 0, 0, 0])]),
    docs(INTEL_PSTATE, &["cpu.max_perf_pct"], Some("100"),
      &[mv(Down, "80", [-1, -2, 2, 0, 0, 0])]),
    docs(INTEL_PSTATE, &["cpu.min_perf_pct"], None,
      &[mv(Up, "50", [1, 0, -2, 0, 0, 0])]),
    docs(EPB, &["cpu.epb"], Some("6"),
      &[mv(Down, "0", [1, 1, -2, 0, 0, 0]), mv(Up, "15", [-1, -2, 2, 0, 0, 0])]),
    docs(UNCORE, &["cpu.uncore_max_khz"], None,
      &[mv(Down, "2000000", [-1, -1, 1, 0, 0, 0])]),
    docs(UNCORE, &["cpu.uncore_min_khz"], None,
      &[mv(Up, "2000000", [1, 0, -1, 0, 0, 0])]),
    published(RAPL, &["cpu.rapl_pl1"], None,
      &[mv(Down, "35", [0, -1, 2, 0, 0, 0]), mv(Up, "120", [0, 1, -2, 0, 0, 0])]),
    published(RAPL, &["cpu.rapl_pl2"], None,
      &[mv(Down, "65", [0, -1, 1, 0, 0, 0]), mv(Up, "160", [0, 1, -1, 0, 0, 0])]),
    docs(DPTF, &["cpu.tcc_offset"], None,
      &[mv(Up, "10", [0, -1, 1, 0, 0, 0])]),
    docs(CPUIDLE, &["cpu.cstate_max"], Some("all"),
      &[mv(To, "1", [2, 0, -2, 0, 0, 0]), mv(To, "2", [1, 0, -1, 0, 0, 0])]),
    docs(CPUIDLE, &["cpu.wake_latency_us", "cpu.wake_latency_ccd0", "cpu.wake_latency_ccd1"], Some("0"),
      &[mv(To, "20", [1, 0, -2, 0, 0, 0])]),
    docs(CPUFREQ, &["cpu.schedutil_rate_limit_us"], None,
      &[mv(Up, "10000", [-1, 1, 0, 0, 0, 0]), mv(Down, "500", [1, -1, 0, 0, 0, 0])]),
    published(SMT, &["cpu.smt"], Some("on"),
      &[mv(To, "off", [0, -2, 0, 0, 0, 0])]),
    // Memory
    docs(THP, &["thp.enabled"], Some("always"),
      &[mv(To, "madvise", [0, -1, 0, 2, 0, 0]), mv(To, "never", [0, -2, 0, 2, 0, 0])]),
    docs(THP, &["thp.shmem_enabled"], Some("never"),
      &[mv(To, "advise", [0, 1, 0, 0, 0, 0]), mv(To, "within_size", [0, 1, 0, -1, 0, 0]), mv(To, "always", [0, 1, 0, -2, 0, 0])]),
    docs(THP, &["thp.defrag"], Some("madvise"),
      &[mv(To, "always", [-2, 1, 0, 0, 0, 0]), mv(To, "defer", [1, -1, 0, 0, 0, 0]), mv(To, "defer+madvise", [0, 1, 0, 0, 0, 0]), mv(To, "never", [1, -1, 0, 0, 0, 0])]),
    docs(THP, &["thp.khugepaged_defrag"], Some("1"),
      &[mv(Off, "0", [1, -1, 0, 0, 0, 0])]),
    docs(THP, &["thp.mthp_16k", "thp.mthp_32k", "thp.mthp_64k", "thp.mthp_128k", "thp.mthp_256k"], Some("never"),
      &[mv(To, "madvise", [0, 1, 0, 0, 0, 0]), mv(To, "always", [0, 1, 0, -1, 0, 0])]),
    docs(THP, &["thp.mthp_512k", "thp.mthp_1m"], Some("never"),
      &[mv(To, "madvise", [0, 1, 0, 0, 0, 0]), mv(To, "always", [0, 1, 0, -2, 0, 0])]),
    docs(THP, &["thp.mthp_shmem_64k"], Some("never"),
      &[mv(To, "advise", [0, 1, 0, 0, 0, 0]), mv(To, "within_size", [0, 1, 0, -1, 0, 0]), mv(To, "always", [0, 1, 0, -2, 0, 0])]),
    docs(THP, &["thp.khp_max_ptes_none"], Some("511"),
      &[mv(Down, "64", [0, -1, 0, 2, 0, 0])]),
    docs(THP, &["thp.khp_pages_to_scan"], Some("4096"),
      &[mv(Up, "16384", [0, 1, -1, 0, 0, 0]), mv(Down, "1024", [0, -1, 1, 0, 0, 0])]),
    docs(THP, &["thp.khp_scan_sleep_ms"], Some("10000"),
      &[mv(Up, "60000", [0, -1, 1, 0, 0, 0]), mv(Down, "1000", [0, 1, -1, 0, 0, 0])]),
    docs(THP, &["thp.khp_max_ptes_swap"], Some("64"),
      &[mv(Down, "0", [0, -1, 0, 1, 0, 1]), mv(Up, "256", [0, 1, 0, -1, 0, -1])]),
    docs(THP, &["thp.use_zero_page", "thp.shrink_underused"], Some("1"),
      &[mv(Off, "0", [0, 0, 0, -1, 0, 0])]),
    docs(LRU_GEN, &["mm.lru_gen"], Some("7"),
      &[mv(Off, "0", [0, -1, 0, 0, 0, 0])]),
    docs(LRU_GEN, &["mm.lru_gen_min_ttl"], Some("0"),
      &[mv(Up, "1000", [2, 0, 0, 0, -1, 0])]),
    docs(KSM, &["mm.ksm_run"], Some("0"),
      &[mv(To, "1", [0, -1, -1, 2, 0, 0])]),
    docs(VM, &["vm.compact_unevictable_allowed"], Some("1"),
      &[mv(Off, "0", [1, -1, 0, 0, 0, 0])]),
    docs(VM, &["vm.max_map_count"], Some("65530"),
      &[mv(Up, "1048576", [0, 0, 0, 0, 1, 0])]),
    docs(VM, &["vm.compaction_proactiveness"], Some("20"),
      &[mv(Off, "0", [1, -1, 1, 0, 0, 0]), mv(Up, "60", [-1, 1, -1, 0, 0, 0])]),
    docs(VM, &["vm.watermark_boost_factor"], Some("15000"),
      &[mv(Off, "0", [0, -1, 0, 0, 0, 0])]),
    docs(VM, &["vm.watermark_scale_factor"], Some("10"),
      &[mv(Up, "125", [1, 0, 0, -1, 0, 0])]),
    docs(VM, &["vm.min_free_kbytes"], None,
      &[mv(Up, "262144", [0, 0, 0, -1, 1, 0]), mv(Down, "16384", [0, 0, 0, 1, -1, 0])]),
    docs(VM, &["vm.page_cluster"], Some("3"),
      &[mv(Down, "0", [1, -1, 0, 0, 0, 0]), mv(Up, "5", [-1, 1, 0, 0, 0, 0])]),
    docs(SUSE, &["vm.dirty_background_ratio"], Some("10"),
      &[mv(Down, "5", [1, -1, 0, 0, 0, 0]), mv(Up, "20", [-1, 1, 0, 0, 0, 0])]),
    docs(SUSE, &["vm.dirty_ratio"], Some("20"),
      &[mv(Down, "10", [1, -1, 0, 0, 0, 0]), mv(Up, "40", [-1, 1, 0, 0, 0, 0])]),
    docs(SUSE, &["vm.dirty_background_bytes"], None,
      &[mv(Down, "67108864", [1, -1, 0, 0, 0, 0]), mv(Up, "1073741824", [-1, 1, 0, 0, 0, 0])]),
    docs(SUSE, &["vm.dirty_bytes"], None,
      &[mv(Down, "268435456", [1, -1, 0, 0, 0, 0]), mv(Up, "4294967296", [-1, 1, 0, 0, 0, 0])]),
    docs(VM, &["vm.dirty_writeback_centisecs"], Some("500"),
      &[mv(Up, "1500", [0, 0, 1, 0, -1, 0]), mv(Down, "100", [0, 0, -1, 0, 1, 0])]),
    docs(SUSE, &["vm.dirty_expire_centisecs"], Some("3000"),
      &[mv(Up, "6000", [-1, 1, 0, 0, -1, 0]), mv(Down, "1000", [1, -1, 0, 0, 1, 0])]),
    docs(VM, &["vm.vfs_cache_pressure"], Some("100"),
      &[mv(Down, "50", [1, 0, 0, -1, 0, 0]), mv(Up, "200", [-1, -1, 0, 1, 0, 0])]),
    docs(VM, &["vm.defrag_mode"], Some("0"),
      &[mv(On, "1", [0, 1, 0, 0, 0, 0])]),
    docs(ZSWAP, &["zswap.enabled"], Some("0"),
      &[mv(On, "1", [1, 0, -1, 0, 0, 1])]),
    published(LZ4, &["zswap.compressor"], Some("lzo"),
      &[mv(To, "lz4", [1, 0, 0, 0, 0, 0]), mv(To, "zstd", [-1, 0, 0, 1, 0, 0])]),
    docs(ZSWAP, &["zswap.max_pool_percent"], Some("20"),
      &[mv(Up, "40", [0, 0, 0, -1, 0, 1]), mv(Down, "10", [0, 0, 0, 1, 0, -1])]),
    docs(ZSWAP, &["zswap.shrinker_enabled"], Some("0"),
      &[mv(On, "1", [0, 0, 0, 1, 0, -1])]),
    docs(ZSWAP, &["zswap.accept_threshold"], Some("90"),
      &[mv(Up, "100", [0, -1, 0, 0, 0, 0])]),
    docs(ZRAM, &["zram.1_mem_limit_bytes", "zram.2_mem_limit_bytes"], Some("0"),
      &[mv(To, "4294967296", [0, 0, 0, 1, -1, 0])]),
    docs(MEMORY, &["mm.fault_around_bytes"], Some("65536"),
      &[mv(Down, "4096", [0, -1, 0, 0, 0, 0])]),
    docs(LAPTOP, &["vm.laptop_mode"], Some("0"),
      &[mv(Up, "5", [0, 0, 1, 0, -1, 0])]),
    // Scheduler
    docs(SCX, &["sched.ext_mode"], Some("auto"),
      &[mv(To, "gaming", [1, -1, 0, 0, 0, 0]), mv(To, "lowlatency", [1, -1, 0, 0, 0, 0]), mv(To, "powersave", [-1, -1, 1, 0, 0, 0]), mv(To, "server", [-1, 1, 0, 0, 0, 0])]),
    docs(KERNEL, &["kernel.split_lock_mitigate"], Some("1"),
      &[mv(Off, "0", [1, 1, 0, 0, -1, 0])]),
    docs(KERNEL, &["kernel.watchdog"], Some("1"),
      &[mv(Off, "0", [1, 0, 1, 0, -2, 0])]),
    docs(KERNEL, &["kernel.nmi_watchdog"], Some("1"),
      &[mv(Off, "0", [0, 0, 1, 0, -1, 0])]),
    docs(PARAMS, &["kernel.rcu_expedited"], Some("0"),
      &[mv(On, "1", [-1, 0, -1, 0, 0, 0])]),
    docs(PARAMS, &["kernel.rcu_normal"], Some("0"),
      &[mv(On, "1", [1, 0, 1, 0, 0, 0])]),
    docs(KERNEL, &["kernel.timer_migration"], Some("1"),
      &[mv(Off, "0", [0, 0, -1, 0, 0, 0])]),
    docs(INIT, &["kernel.sched_autogroup"], None,
      &[mv(Up, "1", [1, 0, 0, 0, 0, 0]), mv(Off, "0", [-1, 0, 0, 0, 0, 0])]),
    docs(BANDWIDTH, &["kernel.cfs_bandwidth_slice_us"], Some("5000"),
      &[mv(Up, "10000", [-1, 1, 0, 0, 0, 0]), mv(Down, "1000", [1, -1, 0, 0, 0, 0])]),
    docs(UCLAMP, &["kernel.sched_util_clamp_min_rt_default"], Some("1024"),
      &[mv(Down, "256", [-1, 0, 1, 0, 0, 0])]),
    docs(ENERGY, &["kernel.sched_energy_aware"], Some("1"),
      &[mv(Off, "0", [0, 0, -1, 0, 0, 0])]),
    docs(KERNEL, &["kernel.sched_schedstats"], Some("0"),
      &[mv(On, "1", [0, -1, 0, 0, 0, 0])]),
    docs(AMD_PSTATE, &["sched.itmt"], Some("1"),
      &[mv(Off, "0", [0, -1, 0, 0, 0, 0])]),
    docs(PREEMPT, &["sched.preempt"], Some("lazy"),
      &[mv(To, "none", [-2, 1, 0, 0, 0, 0]), mv(To, "voluntary", [-1, 1, 0, 0, 0, 0]), mv(To, "full", [1, -1, 0, 0, 0, 0])]),
    docs(CFS, &["sched.base_slice_ns"], None,
      &[mv(Down, "1000000", [1, -1, 0, 0, 0, 0]), mv(Up, "6000000", [-1, 1, 0, 0, 0, 0])]),
    docs(CFS, &["sched.min_base_slice_ns"], Some("2000000"),
      &[mv(Down, "1000000", [1, -1, 0, 0, 0, 0]), mv(Up, "4000000", [-1, 1, 0, 0, 0, 0])]),
    docs(SCHED_CORE, &["sched.nr_migrate"], Some("32"),
      &[mv(Up, "128", [-1, 1, 0, 0, 0, 0]), mv(Down, "8", [1, -1, 0, 0, 0, 0])]),
    published(LLC, &["sched.llc_balance"], Some("1"),
      &[mv(Off, "0", [0, -1, 0, 0, 0, 0])]),
    docs(LLC_PATCH, &["sched.llc_aggr_tolerance"], Some("1"),
      &[mv(Off, "0", [0, -1, 0, 0, 0, 0])]),
    docs(FEATURES, &["sched.feat_next_buddy"], Some("0"),
      &[mv(On, "1", [0, 1, 0, 0, 0, 0])]),
    docs(FEATURES, &["sched.feat_run_to_parity"], Some("1"),
      &[mv(Off, "0", [1, -1, 0, 0, 0, 0])]),
    docs(FEATURES, &["sched.feat_preempt_short", "sched.feat_wa_idle", "sched.feat_wa_weight"], Some("1"),
      &[mv(Off, "0", [-1, 0, 0, 0, 0, 0])]),
    docs(FEATURES, &["sched.feat_sis_util", "sched.feat_ttwu_queue", "sched.feat_cache_hot_buddy", "sched.feat_pick_buddy"], Some("1"),
      &[mv(Off, "0", [0, -1, 0, 0, 0, 0])]),
    docs(FEATURES, &["sched.feat_hrtick"], None,
      &[mv(On, "1", [1, 0, 0, 0, 0, 0]), mv(Off, "0", [-1, 0, 0, 0, 0, 0])]),
    docs(CFS, &["sched.feat_wakeup_preemption"], Some("1"),
      &[mv(Off, "0", [-2, 1, 0, 0, 0, 0])]),
    docs(SCHEDUTIL, &["sched.feat_util_est"], Some("1"),
      &[mv(Off, "0", [-1, 0, 0, 0, 0, 0])]),
    docs(BORE, &["kernel.sched_bore"], Some("1"),
      &[mv(Off, "0", [-1, 0, 0, 0, 0, 0])]),
    docs(RSEQ, &["sched.rseq_slice_ext_nsec"], Some("5000"),
      &[mv(Up, "50000", [-1, 0, 0, 0, 0, 0])]),
    published(WORKQUEUE, &["wq.affinity_scope"], Some("cache_shard"),
      &[mv(To, "system", [0, 1, -1, 0, 0, 0])]),
    // Storage
    docs(BFQ, &["blk.scheduler"], None,
      &[mv(To, "bfq", [1, -2, 0, 0, 0, 0]), mv(To, "mq-deadline", [1, -1, 0, 0, 0, 0])]),
    docs(BFQ, &["blk.nvme1.scheduler", "blk.nvme2.scheduler"], Some("none"),
      &[mv(To, "bfq", [1, -2, 0, 0, 0, 0]), mv(To, "mq-deadline", [1, -1, 0, 0, 0, 0])]),
    docs(ABI_STABLE, &["blk.wbt_lat_usec", "blk.nvme1.wbt_lat_usec", "blk.nvme2.wbt_lat_usec"], None,
      &[mv(Off, "0", [-1, 1, 0, 0, 0, 0])]),
    docs(ABI_STABLE, &["blk.rq_affinity", "blk.nvme1.rq_affinity", "blk.nvme2.rq_affinity"], Some("1"),
      &[mv(Off, "0", [0, -1, 0, 0, 0, 0])]),
    docs(SUSE, &["blk.read_ahead_kb", "blk.nvme1.read_ahead_kb", "blk.nvme2.read_ahead_kb"], Some("128"),
      &[mv(Up, "512", [0, 1, 0, -1, 0, 0]), mv(Down, "32", [0, -1, 0, 1, 0, 0])]),
    // Network
    docs(TCP, &["net.tcp_congestion"], Some("cubic"),
      &[mv(To, "bbr", [1, 1, 0, 0, 0, 0])]),
    docs(FQ_CODEL, &["net.default_qdisc"], Some("pfifo_fast"),
      &[mv(To, "fq_codel", [2, 0, 0, 0, 0, 0]), mv(To, "cake", [2, -1, 0, 0, 0, 0]), mv(To, "fq", [1, 0, 0, 0, 0, 0])]),
    docs(SCALING, &["net.rps_cpus"], Some("off"),
      &[mv(To, "all", [0, 1, 0, 0, 0, 0])]),
    published(WIFI, &["net.wifi_power_save"], None,
      &[mv(On, "1", [-2, 0, 1, 0, 0, 0]), mv(Off, "0", [2, 0, -1, 0, 0, 0])]),
    published(EEE, &["net.eee"], None,
      &[mv(On, "1", [-1, 0, 1, 0, 0, 0]), mv(Off, "0", [1, 0, -1, 0, 0, 0])]),
    published(RADIO, &["rf.wlan"], Some("1"),
      &[mv(Off, "0", [0, 0, 1, 0, 0, 0])]),
    // Devices and power
    docs(ASPM, &["pci.aspm"], Some("default"),
      &[mv(To, "performance", [1, 0, -2, 0, 0, 0]), mv(To, "powersave", [-1, 0, 1, 0, 0, 0]), mv(To, "powersupersave", [-1, 0, 2, 0, 0, 0])]),
    docs(ASPM, &["pci.aspm_links"], None,
      &[mv(To, "l1", [-1, 0, 1, 0, -1, 0]), mv(To, "l1ss", [-1, 0, 2, 0, -1, 0])]),
    docs(ASPM, &["pci.aspm_nvme1", "pci.aspm_nvme2", "pci.aspm_network"], None,
      &[mv(To, "off", [1, 0, -1, 0, 0, 0]), mv(To, "l1", [-1, 0, 1, 0, 0, 0]), mv(To, "l1ss", [-1, 0, 2, 0, 0, 0])]),
    docs(BWCTRL, &["pci.link_cap1", "pci.link_cap2", "pci.link_cap3", "pci.link_cap4"], Some("0"),
      &[mv(Up, "1", [0, -1, 1, 0, 0, 0]), mv(Up, "2", [0, -2, 1, 0, 0, 0])]),
    docs(SLEEP, &["pm.mem_sleep"], None,
      &[mv(To, "deep", [0, 0, 1, 0, 0, 0]), mv(To, "s2idle", [0, 0, -1, 0, 0, 0])]),
    docs(EC, &["pm.ec_no_wakeup"], Some("0"),
      &[mv(On, "1", [0, 0, 1, 0, 0, 0])]),
    docs(ABI_TESTING, &["pm.sync_on_suspend"], Some("1"),
      &[mv(Off, "0", [0, 0, 0, 0, -1, 0])]),
    docs(HDA, &["snd.hda_power_save"], None,
      &[mv(Off, "0", [1, 0, -1, 0, 0, 0]), mv(Up, "10", [-1, 0, 1, 0, 0, 0])]),
    docs(HDA, &["snd.hda_power_save_controller"], None,
      &[mv(On, "1", [-1, 0, 1, 0, 0, 0]), mv(Off, "0", [1, 0, -1, 0, 0, 0])]),
    docs(USB, &["usb.autosuspend"], Some("2"),
      &[mv(Off, "-1", [1, 0, -1, 0, 0, 0])]),
    docs(USB, &["usb.autosuspend_ms"], Some("2000"),
      &[mv(Off, "-1", [1, 0, -1, 0, 0, 0])]),
    docs(TLP_GPU, &["gpu.amdgpu_abm"], Some("0"),
      &[mv(Up, "3", [0, 0, 1, 0, 0, 0])]),
    docs(TLP_GPU, &["gpu.amdgpu_dpm"], Some("auto"),
      &[mv(To, "low", [-1, -1, 1, 0, 0, 0]), mv(To, "high", [1, 1, -2, 0, 0, 0])]),
    docs(TLP_DISKS, &["disk.apm_0", "disk.apm_1", "disk.apm_2", "disk.apm_3"], None,
      &[mv(Down, "128", [-1, 0, 1, 0, 0, 0]), mv(To, "1", [-2, 0, 2, 0, -1, 0]), mv(Up, "254", [1, 0, -1, 0, 0, 0])]),
    docs(RUNTIME_PM, &["pm.ahci_runtime_timeout"], None,
      &[mv(Down, "5000", [-1, 0, 1, 0, 0, 0]), mv(Up, "60000", [1, 0, -1, 0, 0, 0])]),
    docs(TLP_RUNTIME, &["pm.ahci_disk_runtime", "pm.ahci_port_runtime", "pm.pci_runtime", "pm.usb_runtime"], Some("on"),
      &[mv(To, "auto", [-1, 0, 1, 0, 0, 0])]),
    docs(TLP_DISKS, &["pm.sata_alpm"], None,
      &[mv(To, "max_performance", [1, 0, -1, 0, 0, 0]), mv(To, "medium_power", [-1, 0, 1, 0, 0, 0]), mv(To, "med_power_with_dipm", [-1, 0, 1, 0, 0, 0]), mv(To, "min_power", [-1, 0, 2, 0, -1, 0])]),
    published(APST, &["pm.nvme_latency_us", "pm.nvme1_latency_us", "pm.nvme2_latency_us"], Some("100000"),
      &[mv(Off, "0", [1, 0, -2, 0, 0, 0]), mv(Down, "25000", [1, 0, -1, 0, 0, 0])]),
    docs(NPU, &["npu.power_mode"], Some("default"),
      &[mv(To, "low", [0, -1, 1, 0, 0, 0]), mv(To, "high", [0, 1, -1, 0, 0, 0]), mv(To, "turbo", [0, 1, -2, 0, 0, 0])]),
    docs(ABI_TESTING, &["mce.check_interval"], Some("300"),
      &[mv(Down, "10", [0, 0, 0, 0, 1, 0])]),
];

#[cfg(test)]
mod tests {
    use super::*;
    use crate::tune::{self, Kind, Options};
    use serde_json::json;

    /// Rows without an estimate: no trustworthy source says which way they go, or it depends on the machine or the
    /// workload. A new row on the Optimize page needs a record in TUNED or a place here.
    const UNKNOWN: &[&str] = &[
        "cpu.pstate_status", "cpu.intel_pstate_status", "cpu.dynamic_epp", "cpu.floor_freq", "cpu.x3d_mode",
        "cpu.idle_governor", "cpu.ccd_park", "clock.source",
        "vm.swappiness", "vm.zone_reclaim_mode", "vm.page_lock_unfairness", "vm.stat_interval",
        "vm.percpu_pagelist_high_fraction", "vm.extfrag_threshold", "mm.tlb_single_page_flush_ceiling", "mm.swap_vma_readahead",
        "f2fs.fs1.live.iostat_enable", "f2fs.fs1.live.gc_idle", "f2fs.fs1.live.gc_min_sleep_time",
        "f2fs.fs2.live.iostat_enable", "f2fs.fs2.live.gc_idle", "f2fs.fs2.live.gc_min_sleep_time",
        "fs.f2fs_cp_interval_s", "fs.f2fs_wb_interval_ms",
        "sched.ext", "kernel.numa_balancing", "sched.migration_cost_ns", "sched.cgroup_mode", "sched.llc_imb_pct",
        "sched.llc_overload_pct", "sched.llc_epoch_period", "sched.llc_epoch_affinity_timeout",
        "kernel.sched_burst_inherit_type", "kernel.sched_burst_smoothness", "kernel.sched_burst_cache_lifetime",
        "kernel.sched_burst_penalty_offset", "kernel.sched_burst_penalty_scale", "kernel.infinity_smt_divisor",
        "sched.feat_delay_dequeue", "sched.feat_delay_zero", "sched.feat_place_lag", "sched.feat_place_deadline_initial",
        "sched.feat_place_rel_deadline", "sched.feat_wa_bias", "sched.feat_ni_random", "kernel.sched_rr_timeslice_ms",
        "sched.mc_imbalance_pct", "sched.mc_min_interval", "sched.mc_max_interval", "sched.mc_busy_factor",
        "sched.pkg_imbalance_pct", "sched.pkg_min_interval", "sched.pkg_max_interval", "sched.pkg_busy_factor",
        "wq.cpumask", "irq.affinity", "irq.nvme", "irq.nvme1", "irq.nvme2", "irq.network", "irq.nvidia",
        "net.xps_cpus", "net.mt76_runtime_pm", "net.mt76_idle_timeout", "net.mt76_deep_sleep", "net.wol",
        "blk.nomerges", "blk.iostats", "blk.add_random", "blk.nr_requests", "blk.max_sectors_kb",
        "blk.nvme1.nomerges", "blk.nvme1.iostats", "blk.nvme1.nr_requests", "blk.nvme1.max_sectors_kb",
        "blk.nvme2.nomerges", "blk.nvme2.iostats", "blk.nvme2.nr_requests", "blk.nvme2.max_sectors_kb",
        "pm.freeze_filesystems", "pm.async", "pm.image_size", "pm.hibernate_threads", "pm.disk_events_poll_ms",
        "pci.latency_timer", "snd.acp_pdm_gain", "nvme.temp_warn_c", "nvme1.temp_warn_c", "nvme2.temp_warn_c",
        "rf.bluetooth", "rf.wwan", "gpu.intel_max_mhz", "gpu.intel_min_mhz", "gpu.intel_slpc_profile",
    ];

    fn known() -> Vec<&'static str> { TUNED.iter().flat_map(|t| t.keys.iter().copied()).collect() }

    #[test]
    fn every_optimize_row_has_an_estimate_or_is_listed_as_unknown() {
        let listed: Vec<&str> = known().into_iter().chain(UNKNOWN.iter().copied()).collect();
        let missing: Vec<&str> = tune::TUNABLES.iter().map(|t| t.key)
            .filter(|k| tune::home(k).is_empty() && !crate::effects::hand_only(k) && !listed.contains(k)).collect();
        assert!(missing.is_empty(), "neither in TUNED nor in UNKNOWN: {missing:?}");
        let mut once = listed.clone();
        once.sort_unstable();
        once.dedup();
        assert_eq!(once.len(), listed.len(), "a row is listed twice");
        for k in listed {
            assert!(tune::find(k).is_some(), "{k}: no such row");
            assert!(!crate::effects::hand_only(k), "{k}: the hand-set table has it already, and calibration would skip it");
        }
    }

    #[test]
    fn every_tuned_estimate_has_a_source_and_its_values_fit() {
        for (t, key) in TUNED.iter().flat_map(|t| t.keys.iter().map(move |k| (t, *k))) {
            let e = &t.effect;
            let row = tune::find(key).unwrap();
            assert!(e.evidence.is_some_and(|(_, url)| url.starts_with("https://")), "{key}: an estimate needs a source");
            assert!(!e.moves.is_empty() && e.off.is_none() && !e.advise, "{key}");
            // The other lists are read from the running kernel or need the hardware.
            let fixed = row.kind != Kind::Choice || matches!(row.options, Options::Fixed(_));
            for v in e.moves.iter().map(|m| m.to).chain(e.stock).filter(|_| fixed) {
                assert_eq!(tune::validate(row, &json!(v)).as_deref(), Ok(v), "{key} {v}");
            }
            for (i, m) in e.moves.iter().enumerate() {
                assert!(m.fx.iter().any(|n| *n != 0) && m.fx.iter().all(|n| (-3..=3).contains(n)), "{key} {}", m.to);
                assert_ne!(Some(m.to), e.stock, "{key}: a move to the default");
                assert!(e.moves[..i].iter().all(|n| n.to != m.to), "{key} {}: two moves to one value", m.to);
                match row.kind {
                    Kind::Bool => assert!((m.dir, m.to) == (On, "1") || (m.dir, m.to) == (Off, "0"), "{key} {}", m.to),
                    Kind::Choice => assert_eq!(m.dir, To, "{key} {}", m.to),
                    Kind::Int { .. } => if let (Some(stock), Up | Down) = (e.stock, m.dir) {
                        let (to, stock): (i64, i64) = (m.to.parse().unwrap(), stock.parse().unwrap());
                        assert_eq!(m.dir == Up, to > stock, "{key} {to}");
                    },
                }
            }
        }
    }

    #[test]
    fn tuned_rows_stay_measurable_and_name_their_source() {
        assert!(!crate::effects::hand_only("sched.preempt"));
        assert!(!crate::calib::excluded("sched.preempt"));
        let v = crate::effects::of("sched.preempt").expect("a tuned row is found too").to_json();
        assert_eq!((&v["basis"], &v["off"]), (&json!("docs"), &json!(null)));
        assert!(v["source"].as_str().unwrap().starts_with("https://"));
        // The hand-set rows keep the shape the GUI already reads.
        let old = crate::effects::of("net.txrehash").unwrap().to_json();
        assert!(old.get("basis").is_none() && old.get("source").is_none());
    }

    #[test]
    fn the_minimum_frequency_estimate_is_for_amd() {
        assert!(for_vendor("cpu.min_freq", tune::Vendor::Amd).is_some());
        assert!(for_vendor("cpu.min_freq", tune::Vendor::Intel).is_none());
    }
}
