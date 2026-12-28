//! Where the estimates of the hand-set Optimize rows come from, and how far they carry. The calibration cannot measure
//! these rows, so autotune weighs the estimate itself: `utility x reach x confidence` (see `Research::weight`), against
//! the same margin as every other estimate. docs/AUTOTUNE_ESTIMATES.md is written from this table (`document`).

use crate::effects::{self, Basis};
use crate::tune;
use Basis::{Docs, Published};
use Reach::{Always, Rare, Sometimes};

/// How often the effect shows on a machine that has the row. An estimate says what happens when it does.
#[derive(Clone, Copy, Debug, PartialEq)]
pub enum Reach {
    /// In everyday use.
    Always,
    /// Under some load, on some links or with some devices.
    Sometimes,
    /// In a special set-up, or when something goes wrong.
    Rare,
}

impl Reach {
    pub fn key(self) -> &'static str { match self { Always => "always", Sometimes => "sometimes", Rare => "rare" } }
    pub fn share(self) -> f64 { match self { Always => 1.0, Sometimes => 0.5, Rare => 0.25 } }
}

/// `by_hand`: why autotune never chooses the row, however well it scores.
#[derive(Clone, Copy, Debug)]
pub struct Research {
    pub key: &'static str, pub basis: Basis, pub source: &'static str, pub reach: Reach, pub by_hand: Option<&'static str>,
    /// What the source says, for the document.
    pub note: &'static str,
}

impl Research {
    /// What an estimate counts for: how often it shows, and less where no one published a measurement.
    pub fn weight(&self) -> f64 { self.reach.share() * match self.basis { Published => 1.0, Docs => 0.75 } }
}

pub fn of(key: &str) -> Option<&'static Research> { RESEARCH.iter().find(|r| r.key == key) }

/// Rows whose effects are the same effect twice: autotune takes the best one of a family.
pub fn family(key: &str) -> &str {
    ["nvme.apst_", "amd.pmf_", "fs.f2fs_discard_", "disk.bfq_", "raid.sync_", "net.mac80211_", "vm.dirty_"].into_iter().find(|f| key.starts_with(f)).unwrap_or(key)
}

const fn row(key: &'static str, basis: Basis, source: &'static str, reach: Reach, note: &'static str) -> Research {
    Research { key, basis, source, reach, by_hand: None, note }
}
const fn hand(key: &'static str, basis: Basis, source: &'static str, reach: Reach, by_hand: &'static str, note: &'static str) -> Research {
    Research { key, basis, source, reach, by_hand: Some(by_hand), note }
}

// Why a row stays the user's. The page shows these.
const READINGS: &str = "Centurion and the calibration read the battery through the same cache, so their readings would lag.";
const RESTART: &str = "It counts only after the device or its driver starts again, so a plan could not show what it did.";
const DEVICE: &str = "The device asks for the rate it was built for; another one can make it misbehave.";
const LIMIT: &str = "A limit of the firmware or the cooling: how far to go is your decision.";
const ROLE: &str = "Which cores should run slower depends on what you run.";

const IP: &str = "https://docs.kernel.org/networking/ip-sysctl.html";
const NET: &str = "https://docs.kernel.org/admin-guide/sysctl/net.html";
const CONNTRACK: &str = "https://docs.kernel.org/networking/nf_conntrack-sysctl.html";
const THIN: &str = "https://link.springer.com/content/pdf/10.1007/s11042-009-0286-8.pdf";
const TLP: &str = "https://raghavan.usc.edu//papers/latency-sigcomm13.pdf";
const DEMUX: &str = "https://lists.openwall.net/netdev/2012/06/23/3";
const HYSTART: &str = "https://blog.cloudflare.com/cubic-and-hystart-support-in-quiche/";
const CUBIC: &str = "https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/net/ipv4/tcp_cubic.c";
const MLME: &str = "https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/net/mac80211/mlme.c";
const RTW: &str = "https://lore.kernel.org/all/CACJOGMOBaQ+vc37dnpS8JYEnE4v4bufSkw+_Or5FEzkTiKXfBQ@mail.gmail.com/T/";
const IWL: &str = "https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/drivers/net/wireless/intel/iwlwifi/iwl-drv.c";
const MWIFIEX: &str = "https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/drivers/net/wireless/marvell/mwifiex/main.c";
const KERNEL: &str = "https://docs.kernel.org/admin-guide/sysctl/kernel.html";
const VM: &str = "https://docs.kernel.org/admin-guide/sysctl/vm.html";
const FS: &str = "https://docs.kernel.org/admin-guide/sysctl/fs.html";
const PARAMS: &str = "https://docs.kernel.org/admin-guide/kernel-parameters.html";
const WORKQUEUE: &str = "https://docs.kernel.org/core-api/workqueue.html";
const FEATURES: &str = "https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/features.h";
const RT_GROUP: &str = "https://docs.kernel.org/scheduler/sched-rt-group.html";
const BANDWIDTH: &str = "https://docs.kernel.org/scheduler/sched-bwc.html";
const CPUFREQ: &str = "https://docs.kernel.org/admin-guide/pm/cpufreq.html";
const PSTATE: &str = "https://docs.kernel.org/admin-guide/pm/intel_pstate.html";
const INTEL_IDLE: &str = "https://docs.kernel.org/admin-guide/pm/intel_idle.html";
const ACPI_IDLE: &str = "https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/drivers/acpi/processor_idle.c";
const HALT_POLL: &str = "https://docs.kernel.org/virt/kvm/halt-polling.html";
const GUEST_POLL: &str = "https://docs.kernel.org/virt/guest-halt-polling.html";
const HUGETLB: &str = "https://docs.kernel.org/admin-guide/mm/hugetlbpage.html";
const THP: &str = "https://docs.kernel.org/admin-guide/mm/transhuge.html";
const ZRAM: &str = "https://docs.kernel.org/admin-guide/blockdev/zram.html";
const ABI_STABLE: &str = "https://docs.kernel.org/admin-guide/abi-stable.html";
const ABI_TESTING: &str = "https://docs.kernel.org/admin-guide/abi-testing.html";
const BFQ: &str = "https://docs.kernel.org/block/bfq-iosched.html";
const DEADLINE: &str = "https://docs.kernel.org/block/deadline-iosched.html";
const LIBATA: &str = "https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/drivers/ata/libata-sata.c";
const LIBAHCI: &str = "https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/drivers/ata/libahci.c";
const SCSI_ERROR: &str = "https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/drivers/scsi/scsi_error.c";
const NVME_POLL: &str = "https://arxiv.org/pdf/1912.06998";
const NVME_PCI: &str = "https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/drivers/nvme/host/pci.c";
const NVME_PATH: &str = "https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/drivers/nvme/host/multipath.c";
const APST: &str = "https://lists.infradead.org/pipermail/linux-nvme/2021-April/024729.html";
const MD: &str = "https://docs.kernel.org/admin-guide/md.html";
const RAID5: &str = "https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/drivers/md/raid5.c";
const RAID_THREADS: &str = "https://spinics.net/lists/raid/msg55352.html";
const CRYPT: &str = "https://lab.nexedi.cn/kirr/linux/-/commit/0d815e3400e631d227a3a95968b8c8e7e0c0ef9e";
const EXT4: &str = "https://docs.kernel.org/admin-guide/ext4.html";
const MBALLOC: &str = "https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/fs/ext4/mballoc.c";
const XFS: &str = "https://docs.kernel.org/admin-guide/xfs.html";
const BTRFS: &str = "https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/fs/btrfs/sysfs.c";
const F2FS: &str = "https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/Documentation/ABI/testing/sysfs-fs-f2fs";
const FUSE: &str = "https://docs.kernel.org/filesystems/fuse/fuse.html";
const FUSE_URING: &str = "https://lwn.net/Articles/976031/";
const CIFS: &str = "https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/fs/smb/client/cifsfs.c";
const NFS_WRITE: &str = "https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/fs/nfs/write.c";
const NFS_DELEGATION: &str = "https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/fs/nfs/delegation.c";
const SUNRPC: &str = "https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/net/sunrpc/xprtsock.c";
const USB_PM: &str = "https://docs.kernel.org/driver-api/usb/power-management.html";
const VBLANK: &str = "https://lore.kernel.org/all/20120504183155.GA23314@srcf.ucam.org/T/";
const DRM_PROBE: &str = "https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/drivers/gpu/drm/drm_probe_helper.c";
const I915: &str = "https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/drivers/gpu/drm/i915/Kconfig.profile";
const I915_PM: &str = "https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/drivers/gpu/drm/i915/gt/intel_gt_sysfs_pm.c";
const XE: &str = "https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/drivers/gpu/drm/xe/xe_device_sysfs.c";
const XE_ENGINE: &str = "https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/drivers/gpu/drm/xe/Kconfig.profile";
const AMDGPU: &str = "https://docs.kernel.org/gpu/amdgpu/module-parameters.html";
const AMDGPU_PM: &str = "https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/drivers/gpu/drm/amd/pm/amdgpu_pm.c";
const BATTERY: &str = "https://lkml.indiana.edu/2605.3/04053.html";
const PMF: &str = "https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/drivers/platform/x86/amd/pmf/core.c";
const ACP: &str = "https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/sound/soc/amd/renoir/rn-pci-acp3x.c";
const DPTF: &str = "https://docs.kernel.org/driver-api/thermal/intel_dptf.html";
const RAPL: &str = "https://arxiv.org/html/2506.16046v1";
const SUSE: &str = "https://documentation.suse.com/sles/15-SP6/html/SLES-all/cha-tuning-memory.html";

/// In the order of the Optimize page's groups. The rows of `effects::MEASURED` stand here for their source only: the
/// calibration decides them.
pub const RESEARCH: &[Research] = &[
    // CPU
    row("cpu.umwait_c02", Docs, ABI_TESTING, Sometimes, "C0.2 saves more power than C0.1 and takes longer to leave; only programs that wait with UMWAIT reach it."),
    row("cpu.umwait_max_time", Docs, ABI_TESTING, Sometimes, "The longest time a program may stay in C0.1 or C0.2 at once; 0 removes the limit."),
    row("cpu.intel_ee", Docs, PSTATE, Always, "Energy efficiency lets the processor lower turbo clocks it expects little from; the driver offers it on a few desktop models only."),
    row("cpu.intel_c1_demotion", Docs, INTEL_IDLE, Always, "The firmware may replace a deeper idle request by C1: quicker wake-ups for more power."),
    hand("cpu.acpi_latency_factor", Docs, ACPI_IDLE, Sometimes, RESTART, "The target residency of an ACPI idle state is its latency times this factor, so a larger one delays deep sleep."),
    row("cpu.ondemand_up_threshold", Docs, CPUFREQ, Always, "Above this load the governor goes to the highest clock allowed."),
    row("cpu.ondemand_sampling_us", Docs, CPUFREQ, Always, "A shorter interval reacts sooner and costs more CPU time."),
    row("cpu.ondemand_down_factor", Docs, CPUFREQ, Always, "Multiplies the interval at the highest clock, so a burst keeps its clock and the look costs less."),
    row("cpu.ondemand_io_busy", Docs, CPUFREQ, Always, "Time spent waiting for a disk counts as load."),
    row("cpu.ondemand_powersave_bias", Docs, CPUFREQ, Always, "Lowers the chosen clock by a share of itself; the documentation offers it for less energy at some cost in speed."),
    row("cpu.conservative_up_threshold", Docs, CPUFREQ, Always, "The load above which the clock climbs one step."),
    row("cpu.conservative_down_threshold", Docs, CPUFREQ, Always, "The load below which the clock drops one step."),
    row("cpu.conservative_freq_step", Docs, CPUFREQ, Always, "The size of one step, in percent of the highest clock."),
    row("kvm.halt_poll_ns", Docs, HALT_POLL, Rare, "The host looks for work before it sleeps: quicker wake-ups for a busy CPU. Only while virtual machines run."),
    row("kvm.halt_poll_grow_start", Docs, HALT_POLL, Rare, "The first polling time when it starts to grow from zero."),
    row("kvm.halt_poll_shrink", Docs, HALT_POLL, Rare, "Divides the polling time after a wait that was too long; 0 resets it."),
    row("kvm.guest_halt_poll_ns", Docs, GUEST_POLL, Rare, "The guest polls before it halts, which spares the exit to the host. Only inside a virtual machine."),
    hand("cpu.max_freq_pcore", Docs, CPUFREQ, Always, ROLE, "A cap on the clock of the performance cores."),
    hand("cpu.max_freq_ecore", Docs, CPUFREQ, Always, ROLE, "A cap on the clock of the efficiency cores."),
    hand("cpu.rapl_pl1", Published, RAPL, Always, LIMIT, "The long-term package power limit: measured curves show less power for less speed under sustained load."),
    hand("cpu.rapl_pl2", Published, RAPL, Always, LIMIT, "The short-term package power limit, which shapes bursts."),
    hand("cpu.tcc_offset", Docs, DPTF, Sometimes, LIMIT, "The processor throttles this many degrees below its limit."),
    // Memory
    row("vm.oom_dump_tasks", Docs, VM, Rare, "Writes one log line per task when memory runs out; with thousands of tasks that is slow. Nothing happens before."),
    row("vm.vfs_cache_pressure_denom", Docs, VM, Rare, "The divisor of vfs_cache_pressure; it changes how finely that row can be set."),
    row("vm.nr_overcommit_hugepages", Docs, HUGETLB, Rare, "Lets programs take huge pages beyond the reserved ones; only hugetlb programs ask."),
    row("vm.nr_hugepages_1g", Docs, HUGETLB, Rare, "Reserves whole gigabytes that nothing else can use."),
    row("vm.hugetlb_optimize_vmemmap", Docs, VM, Rare, "Frees the records of reserved huge pages; allocating and freeing them gets slower."),
    row("fs.dentry_negative", Docs, FS, Rare, "Drops the cached name of a deleted file; names that are looked up again miss the cache."),
    row("fs.pipe_user_pages_soft", Docs, FS, Rare, "Above this many pages new pipes of the user get only two pages. Few desktops reach it."),
    row("fs.pipe_max_size", Docs, FS, Rare, "The largest pipe a program without privileges may ask for."),
    row("mm.numa_demotion", Docs, ABI_TESTING, Rare, "Cold pages move to slower memory before anything is swapped; only with memory of two speeds."),
    row("mm.weighted_interleave_auto", Docs, ABI_TESTING, Rare, "The weights follow the bandwidth of the nodes; only with several memory nodes and that policy."),
    row("thp.shmem_16k", Docs, THP, Sometimes, "Larger pages mean fewer page faults for shared memory, and some memory that is never used."),
    row("thp.shmem_32k", Docs, THP, Sometimes, "As the 16 KB row, with pages of 32 KB."),
    row("thp.shmem_128k", Docs, THP, Sometimes, "As the 16 KB row, with pages of 128 KB."),
    row("thp.shmem_256k", Docs, THP, Sometimes, "As the 16 KB row, with pages of 256 KB."),
    row("thp.shmem_512k", Docs, THP, Sometimes, "As the 16 KB row, with pages of 512 KB."),
    row("thp.shmem_1m", Docs, THP, Sometimes, "As the 16 KB row, with pages of 1 MB."),
    row("thp.khugepaged_defrag", Docs, THP, Sometimes, "khugepaged may compact memory to build a huge page; without it, it only uses free blocks."),
    row("vm.dirty_writeback_centisecs", Docs, VM, Always, "The flusher threads wake up at this interval. A longer one lets disk and CPU rest, and a power cut loses more."),
    row("vm.dirty_expire_centisecs", Docs, SUSE, Always, "Data older than this is written at the next wake-up; more of it is lost at a power cut when it is longer."),
    row("zram.writeback_batch", Docs, ZRAM, Rare, "Pages written to the backing disk in parallel; only with a backing disk."),
    // Scheduler
    row("kernel.soft_watchdog", Docs, KERNEL, Always, "Reports a CPU that runs kernel code too long. Its cost is one timer per CPU every few seconds."),
    row("kernel.task_delayacct", Docs, KERNEL, Always, "Records the waits of every task; the documentation names a small cost for the scheduler."),
    row("kernel.bpf_stats", Docs, KERNEL, Sometimes, "Counts and times every BPF program run; meant for debugging because it costs time."),
    row("kernel.sched_rt_period_us", Docs, RT_GROUP, Rare, "The period of the real-time share. Only programs with real-time priority notice it."),
    row("kernel.rcu_first_fqs", Docs, PARAMS, Sometimes, "Ticks before the first check of idle CPUs in a grace period: a shorter wait costs wake-ups."),
    row("kernel.rcu_next_fqs", Docs, PARAMS, Sometimes, "Ticks between the later checks."),
    row("kernel.rcu_wake_from_gp", Docs, PARAMS, Sometimes, "Waiters are woken by the grace period thread itself, which shortens synchronize_rcu(). On by default since 6.18."),
    row("wq.cpu_intensive_us", Docs, PARAMS, Sometimes, "A work item that runs longer no longer blocks the others of its CPU."),
    row("wq.writeback_nice", Docs, WORKQUEUE, Sometimes, "The nice value of the unbound writeback workers."),
    row("wq.writeback_strict", Docs, WORKQUEUE, Sometimes, "Strict workers stay in the scope of the task that queued the work; otherwise the scheduler may move them."),
    row("sched.feat_rt_push_ipi", Docs, FEATURES, Rare, "Asks a busy CPU to push a real-time task by interrupt, which avoids a stampede for its lock."),
    row("sched.feat_rt_runtime_share", Docs, FEATURES, Rare, "CPUs may lend each other unused real-time share; a runaway task can then take a CPU in full."),
    row("kernel.cfs_bandwidth_slice_us", Docs, BANDWIDTH, Rare, "The piece of a CPU quota taken at once: larger ones cost less, smaller ones are fairer. Only with CPU quotas."),
    // Storage
    row("disk.bdi_strict_limit", Docs, ABI_TESTING, Rare, "Applies the limits of the disk even below the global one. With the stock ratios it changes nothing."),
    row("disk.bdi_max_ratio", Docs, ABI_TESTING, Rare, "The most of the write cache one disk may fill."),
    row("disk.dl_front_merges", Docs, DEADLINE, Always, "Requests that join in front of another are rare; switching the check off saves its time."),
    row("disk.dl_prio_aging_ms", Docs, DEADLINE, Rare, "How long a low priority request can be held back by higher ones; only with I/O priorities."),
    row("disk.bfq_back_seek_max", Docs, BFQ, Rare, "The longest way back the head may take; only on hard disks."),
    row("disk.bfq_back_seek_penalty", Docs, BFQ, Rare, "What a way back costs compared with a way forward; only on hard disks."),
    row("disk.bfq_fifo_sync_ms", Docs, BFQ, Sometimes, "The deadline of a synchronous request, which matters while the disk is loaded."),
    row("disk.bfq_fifo_async_ms", Docs, BFQ, Sometimes, "The deadline of an asynchronous request, which matters while the disk is loaded."),
    row("disk.bfq_timeout_sync_ms", Docs, BFQ, Sometimes, "The longest turn of one queue: longer turns raise throughput and the wait of the others."),
    row("disk.bfq_max_budget", Docs, BFQ, Sometimes, "The most sectors per turn; 0 lets BFQ find the value from the speed of the disk."),
    row("disk.bfq_strict", Docs, BFQ, Sometimes, "Guarantees shares by waiting for each queue in turn, at a high cost in throughput."),
    row("disk.iostats_passthrough", Docs, ABI_STABLE, Rare, "Counts commands that programs send to the drive directly."),
    row("disk.sata_queue_depth", Docs, LIBATA, Sometimes, "The commands a drive may reorder; a queue of 1 switches NCQ off."),
    row("disk.sata_ramp_up_ms", Docs, SCSI_ERROR, Rare, "The time before the queue grows again after the drive reported it full."),
    row("disk.scsi_eh_timeout_s", Docs, SCSI_ERROR, Rare, "The limit for one recovery command, which only a drive that failed sees."),
    row("disk.sata_ncq_prio", Docs, ABI_TESTING, Rare, "Requests of the real-time I/O class get the high priority bit; few drives and programs use it."),
    row("disk.sata_devslp_ms", Docs, LIBAHCI, Sometimes, "The idle time before a link enters device sleep; it wakes slowly from there."),
    hand("nvme.poll_queues", Published, NVME_POLL, Rare, RESTART, "Measured on ordinary NVMe drives: at most 2 % less read and 11 % less write latency, with a CPU 96 % busy polling."),
    hand("nvme.write_queues", Docs, NVME_PCI, Rare, RESTART, "Gives writes their own queues, which leaves fewer for reads."),
    row("nvme.sgl_threshold", Docs, NVME_PCI, Sometimes, "From this average segment size on the driver uses scatter lists instead of page lists."),
    row("nvme.iopolicy", Docs, NVME_PATH, Always, "round-robin and queue-depth use every path at once; numa only the nearest one. Exists with several paths only."),
    row("raid.stripe_cache", Published, RAID_THREADS, Sometimes, "Measured on RAID 5 over SSDs: about 14 % more write speed from a larger cache."),
    row("raid.group_threads", Published, RAID_THREADS, Sometimes, "Measured on RAID 5 over SSDs: 1260 MB/s stock, 2150 with one thread and 4100 with several."),
    row("raid.preread_bypass", Docs, MD, Rare, "How many full stripes may pass one that needs a read first."),
    row("raid.skip_copy", Docs, RAID5, Sometimes, "Full pages go to the disks without a copy; a page that changes meanwhile leaves the parity wrong."),
    row("raid.sync_min_kbps", Docs, MD, Rare, "The speed a rebuild keeps next to other work."),
    row("raid.sync_max_kbps", Docs, MD, Rare, "The most a rebuild may take."),
    row("crypt.max_read", Published, CRYPT, Always, "Measured: reads fall from 2399 to 1790 MiB/s when pieces grow from 128 KB to 1 MB, because fewer CPUs share the work."),
    row("crypt.max_write", Published, CRYPT, Always, "Measured: writes fall from 1712 to 1332 MiB/s when pieces grow from 128 KB to 1 MB."),
    row("fs.ext4_inode_readahead", Docs, EXT4, Sometimes, "The most inode table blocks read ahead together."),
    row("fs.ext4_stream_req", Docs, EXT4, Sometimes, "Files with fewer blocks use the shared area of their CPU, which packs them closely."),
    row("fs.ext4_group_prealloc", Docs, EXT4, Sometimes, "Blocks set aside for small files, rounded up to the stripe width."),
    row("fs.ext4_max_to_scan", Docs, EXT4, Sometimes, "The most free extents looked at for the best one: a longer search finds better places."),
    row("fs.ext4_min_to_scan", Docs, EXT4, Sometimes, "The fewest free extents looked at, also after a fitting one was found."),
    row("fs.ext4_linear_groups", Docs, MBALLOC, Rare, "Groups searched in order first; only a disk with a moving head gains."),
    row("fs.ext4_prefetch", Docs, MBALLOC, Rare, "Free space maps read in advance; they are read once per mount."),
    row("fs.ext4_zeroout_kb", Docs, ABI_TESTING, Rare, "Gaps up to this size are written with zeros, which keeps the map small and makes the time of a write vary."),
    row("fs.ext4_sb_update_s", Docs, ABI_TESTING, Rare, "One superblock write per interval, an hour by default."),
    row("fs.xfs_syncd_cs", Docs, XFS, Sometimes, "The interval at which changed metadata is written and logs are cleaned."),
    row("fs.xfs_prealloc_s", Docs, XFS, Sometimes, "How long unused space after the end of a file is kept for it."),
    row("fs.btrfs_read_policy", Docs, BTRFS, Sometimes, "pid reads from one copy per process, round-robin from all. Only on mirrored volumes."),
    row("fs.btrfs_scrub_max", Docs, BTRFS, Rare, "A speed limit per disk that only a scrub feels."),
    row("fs.f2fs_ram_thresh", Docs, F2FS, Sometimes, "The memory for cached node and block addresses."),
    row("fs.f2fs_dirty_nats", Docs, F2FS, Rare, "The share of changed address records that starts a checkpoint."),
    row("fs.f2fs_min_fsync", Docs, F2FS, Sometimes, "An fsync of at most this many blocks overwrites them in place."),
    row("fs.f2fs_victim_search", Docs, F2FS, Sometimes, "Segments compared before one is cleaned: a longer search moves less data."),
    row("fs.f2fs_idle_s", Docs, F2FS, Sometimes, "The quiet time before background work starts."),
    row("fs.f2fs_no_gc_sleep_ms", Docs, F2FS, Sometimes, "The sleep of the cleaner when nothing needs cleaning."),
    row("fs.f2fs_discard_batch", Docs, F2FS, Sometimes, "More discards per round finish sooner at the cost of latency."),
    row("fs.f2fs_discard_gran", Docs, F2FS, Sometimes, "Smaller free areas are not reported to the drive."),
    row("fs.f2fs_discard_io_aware", Docs, F2FS, Sometimes, "Holds discards back while the volume is in use."),
    row("fs.f2fs_discard_min_ms", Docs, F2FS, Sometimes, "The pause between rounds while discards wait."),
    row("fs.f2fs_discard_mid_ms", Docs, F2FS, Sometimes, "The pause after the volume was found busy."),
    row("fs.f2fs_discard_max_ms", Docs, F2FS, Sometimes, "The pause while nothing waits."),
    row("fs.f2fs_discard_urgent", Docs, F2FS, Rare, "Above this use of the volume discards no longer wait."),
    row("fs.f2fs_umount_discard_s", Docs, F2FS, Rare, "How long an unmount waits for the remaining discards."),
    row("fs.f2fs_seq_ra", Docs, F2FS, Rare, "Multiplies the read-ahead of files a program announced as sequential."),
    row("fs.f2fs_wb_dirty", Docs, F2FS, Sometimes, "The changed metadata pages that start a background write."),
    row("fuse.max_bgreq", Docs, FUSE, Sometimes, "Background requests a FUSE file system may have under way."),
    row("fuse.congestion", Docs, FUSE, Sometimes, "Background requests above which the kernel treats the file system as congested."),
    row("fuse.uring", Published, FUSE_URING, Rare, "Measured: 1.5 to 3.6 times the speed of /dev/fuse, with servers that support it."),
    row("smb.dir_cache_s", Docs, CIFS, Sometimes, "How long a folder listing is served from memory."),
    row("smb.oplocks", Docs, CIFS, Always, "Without oplocks every read and write goes to the server."),
    row("nfs.congestion_kb", Docs, NFS_WRITE, Sometimes, "Writes under way above which programs wait."),
    row("nfs.max_slots", Docs, PARAMS, Sometimes, "Session slots the client asks an NFS 4.1 server for."),
    row("nfs.delegations", Docs, NFS_DELEGATION, Rare, "Delegations kept before unused ones are returned."),
    row("sunrpc.tcp_max_slots", Docs, SUNRPC, Rare, "The most requests per connection; the number grows only as needed."),
    // Network
    row("net.rmem_default", Docs, NET, Rare, "The receive buffer of UDP and raw sockets; TCP has its own row and most programs set theirs."),
    row("net.wmem_default", Docs, NET, Rare, "The send buffer of UDP and raw sockets; TCP has its own row."),
    row("net.optmem_max", Docs, NET, Rare, "Memory for socket options; zero-copy senders need more of it."),
    row("net.high_order_alloc_disable", Docs, NET, Always, "The documentation calls this switch mostly historical: large blocks cost less work per packet."),
    row("net.mem_pcpu_rsv", Docs, NET, Rare, "Pages a CPU reserves before it touches the shared counter; matters with many busy sockets and cores."),
    row("net.netdev_tstamp_prequeue", Docs, NET, Rare, "Stamps packets before they are queued to another CPU, which includes the time in that queue."),
    row("net.txq_reselection_ms", Docs, IP, Rare, "How often a busy flow may move to another send queue."),
    row("net.qdisc_max_burst", Docs, NET, Rare, "Packets waiting for the lock of the queue discipline before new ones are dropped."),
    row("net.unix_max_dgram_qlen", Docs, IP, Rare, "Messages waiting in a local datagram socket. Desktops with systemd start with 512 already."),
    row("net.bql_limit_max", Docs, ABI_TESTING, Rare, "The most bytes queued in the card. The kernel finds the right number itself below this limit."),
    row("net.bridge_nf_iptables", Docs, IP, Rare, "Sends bridged packets through iptables; containers rely on it."),
    row("net.tcp_timestamps", Docs, IP, Always, "Needed for exact round-trip times and protection against old packets on fast links."),
    row("net.tcp_sack", Docs, IP, Always, "Without selective acknowledgements more than the lost packet is sent again."),
    row("net.tcp_dsack", Docs, IP, Sometimes, "Lets the sender undo a slow-down that was not needed."),
    row("net.tcp_early_retrans", Published, TLP, Sometimes, "Measured on web servers: the probe lowers mean response times by 3 to 6 % and the slowest percent by 5 to 10 %."),
    row("net.tcp_recovery", Docs, IP, Sometimes, "RACK judges losses by time; the other bits fix its window or ignore duplicate acknowledgements."),
    row("net.tcp_frto", Docs, IP, Sometimes, "Detects timeouts without a loss, which mostly happen on radio links."),
    row("net.tcp_thin_linear_timeouts", Published, THIN, Rare, "Measured with small streams on lossy lines: the average stays the same, the worst delay falls from 3.5 to 1.7 s, and 7 % of the repeats are needless."),
    row("net.tcp_syn_linear_timeouts", Docs, IP, Rare, "SYN repeats one second apart before the wait doubles; only when the first ones are lost."),
    row("net.tcp_syn_retries", Docs, IP, Rare, "Fewer attempts report a dead server sooner and give a slow one up too early."),
    row("net.tcp_retries2", Docs, IP, Rare, "Fewer repeats notice a dead connection sooner; the standard asks for at least 100 s."),
    row("net.tcp_rto_max_ms", Docs, IP, Rare, "Caps the wait between repeats. It shows after several timeouts in a row, so after a longer break of the link."),
    row("net.tcp_reordering", Docs, IP, Rare, "The first guess for reordering; the kernel adapts it per connection."),
    row("net.tcp_max_reordering", Docs, IP, Rare, "The limit of that adaptation; only paths that spread packets reach it."),
    row("net.tcp_min_rtt_wlen", Docs, IP, Rare, "A shorter window follows a changed path sooner and can take a queue for the base delay."),
    row("net.tcp_no_metrics_save", Docs, IP, Sometimes, "Without saved values a new connection to the same address starts from the defaults."),
    row("net.tcp_no_ssthresh_metrics_save", Docs, IP, Sometimes, "A saved slow-start limit from a bad moment slows later connections."),
    row("net.tcp_retrans_collapse", Docs, IP, Rare, "A workaround for old printers and stacks that repeats small packets as one."),
    row("net.tcp_fastopen_blackhole_s", Docs, IP, Rare, "Pauses Fast Open after a network dropped its packets."),
    row("net.tcp_base_mss", Docs, IP, Rare, "Where path probing starts; only while it is on."),
    row("net.tcp_probe_interval", Docs, IP, Rare, "How soon path probing looks for a larger size again."),
    row("net.ip_early_demux", Published, DEMUX, Always, "Measured: saves a route lookup per local packet and costs up to 5 % on a machine that only routes."),
    row("net.tcp_early_demux", Published, DEMUX, Always, "The same for TCP alone."),
    row("net.udp_early_demux", Published, DEMUX, Always, "The same for UDP alone; unconnected sockets gain nothing."),
    row("net.cubic_hystart", Published, HYSTART, Sometimes, "Measured: without it more packets are lost at the start and the overall speed stays the same."),
    row("net.cubic_fast_convergence", Docs, CUBIC, Rare, "A connection that lost packets twice gives up more of its share."),
    row("net.cubic_tcp_friendliness", Docs, CUBIC, Sometimes, "Keeps CUBIC at least as fast as classic TCP on short paths."),
    row("conntrack.acct", Docs, CONNTRACK, Always, "Counts packets and bytes per connection."),
    row("conntrack.timestamp", Docs, CONNTRACK, Sometimes, "Notes when each connection started."),
    row("conntrack.events", Docs, CONNTRACK, Rare, "2 reports events only while a program listens, so there is little left to save."),
    row("conntrack.checksum", Docs, CONNTRACK, Rare, "Checks incoming packets; network cards usually did it already."),
    row("net.mac80211_beacon_loss", Docs, MLME, Rare, "Missed beacons before the link is probed; they are missed at the edge of the range."),
    row("net.mac80211_probe_wait_ms", Docs, MLME, Rare, "The wait for an answer to a probe before the link counts as lost."),
    row("net.mac80211_probe_tries", Docs, MLME, Rare, "The probes sent before the link counts as lost."),
    row("net.rtw88_no_deep_sleep", Docs, RTW, Sometimes, "Owners report delay spikes and lost links that end when power saving is off."),
    hand("net.rtw89_no_sleep", Docs, RTW, Sometimes, RESTART, "Owners report delay spikes and freezes that end when power saving is off."),
    row("net.iwlwifi_uapsd", Docs, IWL, Rare, "The driver keeps U-APSD off by default because some access points handle it badly."),
    row("net.mwifiex_no_amsdu", Docs, MWIFIEX, Rare, "Sends each packet in a frame of its own."),
    // Power and devices
    row("nvme.apst_primary_ms", Published, APST, Always, "The idle time before the first sleep state. The new table saved up to 62 % idle power on one drive and raised its average read latency."),
    row("nvme.apst_primary_tol_us", Published, APST, Always, "States that wake up slower are not used as the first one. 0 brings the older table back, which waits 50 times the wake-up time."),
    row("nvme.apst_secondary_ms", Published, APST, Always, "The idle time before the deepest sleep state."),
    row("nvme.apst_secondary_tol_us", Published, APST, Always, "States that wake up slower are not used as the deepest one."),
    row("usb.lpm_u1_u2", Docs, USB_PM, Rare, "Links leave U1 and U2 within microseconds; switching them off mostly helps devices that handle them badly."),
    hand("usb.mouse_poll_ms", Docs, PARAMS, Rare, DEVICE, "Overrides the interval the mouse asks for. Gaming mice already ask for 1 ms or less."),
    hand("usb.joystick_poll_ms", Docs, PARAMS, Rare, DEVICE, "Overrides the interval the controller asks for."),
    hand("usb.keyboard_poll_ms", Docs, PARAMS, Rare, DEVICE, "Overrides the interval the keyboard asks for."),
    row("usb.usbfs_memory_mb", Docs, PARAMS, Rare, "Memory for programs that drive USB devices themselves; cameras for machine vision need more."),
    row("usb.storage_delay_s", Docs, PARAMS, Rare, "The wait after a disk is plugged in."),
    row("pci.clkpm", Docs, ABI_TESTING, Rare, "A sleeping clock saves power on idle links; the wake-up takes microseconds."),
    row("gpu.vblank_off_ms", Published, VBLANK, Rare, "Measured in 2012: about 1 W less at idle and nothing under load. Most current drivers switch it off at once."),
    row("gpu.output_poll", Docs, DRM_PROBE, Rare, "Asks every 10 s on outputs that cannot report a screen, such as VGA."),
    row("gpu.i915_heartbeat_ms", Docs, I915, Rare, "The pulse that finds a hung engine."),
    row("gpu.i915_preempt_ms", Docs, I915, Rare, "How long a job may take to give way before the engine is reset."),
    row("gpu.i915_timeslice_ms", Docs, I915, Sometimes, "The turn of a program while others of the same priority wait."),
    row("gpu.i915_busywait_ns", Docs, I915, Sometimes, "The CPU looks for the end of a job before it sleeps, which spares an interrupt for short ones."),
    row("gpu.i915_ignore_eff", Docs, I915_PM, Sometimes, "Lets the firmware go below the most efficient clock, where a frame takes longer and saves little."),
    row("gpu.i915_boost_mhz", Docs, I915_PM, Sometimes, "The clock used while a program waits for a frame."),
    row("gpu.xe_timeslice_us", Docs, XE_ENGINE, Sometimes, "The turn of a program while others wait."),
    row("gpu.xe_preempt_us", Docs, XE_ENGINE, Rare, "How long a job may take to give way before the engine is reset."),
    row("gpu.xe_d3cold_mb", Docs, XE, Sometimes, "Below this much used memory the idle card is switched off fully and has to copy it back on waking."),
    row("gpu.amd_smartshift", Docs, AMDGPU_PM, Sometimes, "Moves the shared power budget between processor and graphics card."),
    row("gpu.amdgpu_moverate", Docs, AMDGPU, Rare, "Buffers moved per submission; matters only while graphics memory is full."),
    hand("bat.cache_ms", Published, BATTERY, Sometimes, READINGS, "Every fresh reading asks the firmware, and on some laptops that holds other firmware calls up."),
    row("amd.pmf_metrics_ms", Docs, PMF, Sometimes, "The interval at which the driver reads power and temperature in its automatic modes."),
    row("amd.pmf_actions_ms", Docs, PMF, Sometimes, "The interval of the Smart PC policy."),
    hand("snd.acp_power_gating", Docs, ACP, Always, RESTART, "Switches the audio coprocessor off while nothing records."),
];

/// docs/AUTOTUNE_ESTIMATES.md, written from the tables. `CENTURION_WRITE_DOCS=1 cargo test estimates_document` stores it.
pub fn document() -> String {
    let mut out = String::from("# What autotune estimates\n\n\
<!-- Written from crates/centurion-helpers/src/effects_research.rs. Do not edit: run CENTURION_WRITE_DOCS=1 cargo test -p centurion-helpers estimates_document -->\n\n\
The calibration measures what a benchmark can see. The settings below are the ones on the Optimize page that it cannot measure, or that it measures and that still\n\
need a source for the estimate shown before the first run. Autotune weighs the estimate of a setting it cannot measure like this:\n\n\
    score = (sum over the weights of weight x size) x reach x confidence\n\n\
- **size**: 1, 2 or 3 steps are worth 0.03, 0.08 and 0.15. Plus is better on every weight, so power +1 means less power.\n\
- **reach**: how often the effect shows on a machine that has the setting. always = 1, sometimes = 0.5, rare = 0.25.\n\
- **confidence**: 1 where someone published a measurement, 0.75 where the direction comes from documentation or source code.\n\n\
A setting enters the plan when its score reaches the margin for estimates (0.016 unless you change it), the change costs no stability, the setting still has its\n\
stock value and nothing below keeps it for you. Of several settings with the same effect only the best one is taken.\n\
A setting that the workloads of the goal do not notice stays out whatever its score is, and one they touch only on the side needs twice the margin\n\
(see \"What a goal is for\" in AUTOTUNE.md).\n\
Nothing here was measured on your machine. The size of an effect is a judgement; the source backs its direction.\n");
    let mut group = "";
    for r in RESEARCH {
        let (Some(t), Some(e)) = (tune::find(r.key), effects::of(r.key)) else { continue };
        if t.group != group {
            group = t.group;
            out += &format!("\n## {group}\n\n| Setting | Change | Effect | Reach | Decided by | What the source says |\n| --- | --- | --- | --- | --- | --- |\n");
        }
        let moves: Vec<String> = e.moves.iter().map(|m| format!("`{}`", m.to)).collect();
        let effects: Vec<String> = e.moves.iter().map(|m| effects::WEIGHTS.iter().zip(m.fx).filter(|(_, n)| *n != 0).map(|(w, n)| format!("{w} {n:+}")).collect::<Vec<_>>().join(", ")).collect();
        let who = match r.by_hand {
            Some(why) => format!("you: {why}"),
            None if effects::MEASURED.contains(&r.key) => "calibration".into(),
            None if t.risky() => "you: marked as risky".into(),
            None => "autotune, by estimate".into(),
        };
        out += &format!("| {}<br>`{}` | {} | {} | {} | {who} | {} [{}]({}) |\n", t.label, r.key, moves.join("<br>"), effects.join("<br>"), r.reach.key(), r.note,
            match r.basis { Published => "measured by others", Docs => "documentation" }, r.source);
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn every_unmeasured_optimize_estimate_names_its_source() {
        // Unmeasured rows that a rule of autotune decides from the state of the machine, or that another row stands for
        // (the byte limits for the shares of memory, the scheduler for its mode).
        const RULED: &[&str] = &["cpu.governor_ccd0", "cpu.governor_ccd1", "cpu.epp_ccd0", "cpu.epp_ccd1", "thp.enabled", "thp.mthp_16k", "thp.mthp_32k", "thp.mthp_64k",
            "thp.khp_pages_to_scan", "thp.khp_scan_sleep_ms", "mm.ksm_run", "vm.max_map_count", "vm.dirty_bytes", "vm.dirty_background_bytes",
            "vm.dirty_ratio", "vm.dirty_background_ratio", "sched.ext_mode",
            "kernel.split_lock_mitigate", "kernel.watchdog", "kernel.sched_util_clamp_min_rt_default", "sched.itmt"];
        for t in tune::TUNABLES.iter().filter(|t| tune::home(t.key).is_empty()) {
            let table = effects::EFFECTS.iter().any(|e| e.key == t.key);
            let tuned = crate::calib::excluded(t.key) && crate::effects_tuned::of(t.key).is_some();
            assert_eq!(of(t.key).is_some(), table || (tuned && !RULED.contains(&t.key)), "{}", t.key);
        }
        for r in RESEARCH {
            assert_eq!(RESEARCH.iter().filter(|x| x.key == r.key).count(), 1, "{}", r.key);
            assert!(tune::home(r.key).is_empty() && r.source.starts_with("https://") && r.note.ends_with('.'), "{}", r.key);
            assert!(r.by_hand.is_none() || !effects::MEASURED.contains(&r.key), "{}: the calibration decides it", r.key);
        }
    }

    #[test]
    fn a_rare_or_unmeasured_effect_counts_less() {
        assert_eq!(of("net.ip_early_demux").unwrap().weight(), 1.0);
        assert_eq!(of("net.tcp_sack").unwrap().weight(), 0.75);
        assert_eq!(of("net.tcp_rto_max_ms").unwrap().weight(), 0.1875);
        assert_eq!(family("nvme.apst_primary_ms"), family("nvme.apst_secondary_ms"));
        assert_ne!(family("net.tcp_sack"), family("net.tcp_dsack"));
    }

    #[test]
    fn estimates_document_is_up_to_date() {
        let path = concat!(env!("CARGO_MANIFEST_DIR"), "/../../docs/AUTOTUNE_ESTIMATES.md");
        if std::env::var_os("CENTURION_WRITE_DOCS").is_some() { std::fs::write(path, document()).unwrap(); }
        // A source package may leave the documents out.
        if let Ok(text) = std::fs::read_to_string(path) { assert_eq!(text, document(), "run CENTURION_WRITE_DOCS=1 cargo test -p centurion-helpers estimates_document"); }
    }
}
