#pragma once
// The settings in plain words: a short name, one sentence, the words people search by and the part of the list a
// setting stands in. A setting that is missing here keeps its technical label and the first sentence of its help.
#include <algorithm>
#include <QCoreApplication>
#include <QHash>
#include <QString>
#include <QStringList>

namespace knobcatalog {

/// `level` 1: shown under "Essential"; 2: only under "All". `words`: both languages, for the search.
struct Entry { const char *key; int level; const char *section, *title, *brief, *words; };

inline constexpr Entry ENTRIES[] = {
    {"cpu.pstate_status", 2, "cpu.speed", QT_TRANSLATE_NOOP("Knobs", "CPU driver mode"), QT_TRANSLATE_NOOP("Knobs", "Who picks the clock: the CPU itself or the kernel"),
     "driver sürücü amd-pstate"},
    {"cpu.intel_pstate_status", 2, "cpu.speed", QT_TRANSLATE_NOOP("Knobs", "CPU driver mode"), QT_TRANSLATE_NOOP("Knobs", "Who picks the clock: the CPU itself or the kernel"),
     "driver sürücü intel_pstate"},
    {"cpu.dynamic_epp", 1, "cpu.speed", QT_TRANSLATE_NOOP("Knobs", "Kernel-managed EPP"), QT_TRANSLATE_NOOP("Knobs", "The kernel changes EPP with the power source and overrides the rows below"),
     "epp battery pil adapter adaptör"},
    {"cpu.governor", 1, "cpu.speed", QT_TRANSLATE_NOOP("Knobs", "Frequency governor"), QT_TRANSLATE_NOOP("Knobs", "With amd-pstate or intel_pstate, powersave still reaches full clock"),
     "speed hız fps performance performans"},
    {"cpu.epp", 1, "cpu.speed", QT_TRANSLATE_NOOP("Knobs", "Speed or power (EPP)"), QT_TRANSLATE_NOOP("Knobs", "How eagerly the cores raise their clock"),
     "speed hız fps heat ısı battery pil noise fan gürültü latency gecikme 64 96 160 ara değer"},
    {"cpu.epp_boost", 2, "cpu.speed", QT_TRANSLATE_NOOP("Knobs", "EPP boost for busy cores"), QT_TRANSLATE_NOOP("Knobs", "A busy core leans to speed for a moment (patched kernels only)"),
     "speed hız latency gecikme"},
    {"cpu.boost", 1, "cpu.speed", QT_TRANSLATE_NOOP("Knobs", "Turbo boost"), QT_TRANSLATE_NOOP("Knobs", "Lets cores go above their base clock; more speed, more heat"),
     "turbo speed hız heat ısı noise fan gürültü battery pil"},
    {"cpu.hwp_dynamic_boost", 2, "cpu.speed", QT_TRANSLATE_NOOP("Knobs", "Boost after disk waits"), QT_TRANSLATE_NOOP("Knobs", "A thread that waited for the disk gets a short clock boost"),
     "intel speed hız"},
    {"cpu.epb", 2, "cpu.speed", QT_TRANSLATE_NOOP("Knobs", "Energy bias (EPB)"), QT_TRANSLATE_NOOP("Knobs", "Older speed-or-power hint, next to EPP"),
     "intel battery pil heat ısı"},
    {"cpu.min_freq", 1, "cpu.speed", QT_TRANSLATE_NOOP("Knobs", "Lowest clock"), QT_TRANSLATE_NOOP("Knobs", "A higher floor answers faster and uses a little more power at idle"),
     "latency gecikme idle boşta battery pil stutter takılma"},
    {"cpu.floor_freq", 2, "cpu.speed", QT_TRANSLATE_NOOP("Knobs", "Floor under a power limit"), QT_TRANSLATE_NOOP("Knobs", "How low a core may drop when the power limit is reached"),
     "throttle kısılma heat ısı"},
    {"cpu.governor_ccd0", 2, "cpu.speed", QT_TRANSLATE_NOOP("Knobs", "Governor · CCD0"), QT_TRANSLATE_NOOP("Knobs", "The governor for the first group of cores only"),
     "ccd"},
    {"cpu.governor_ccd1", 2, "cpu.speed", QT_TRANSLATE_NOOP("Knobs", "Governor · CCD1"), QT_TRANSLATE_NOOP("Knobs", "The governor for the second group of cores only"),
     "ccd"},
    {"cpu.epp_ccd0", 1, "cpu.speed", QT_TRANSLATE_NOOP("Knobs", "EPP · CCD0"), QT_TRANSLATE_NOOP("Knobs", "Speed or power for the first group of cores only"),
     "ccd x3d speed hız heat ısı 64 96 160 ara değer"},
    {"cpu.epp_ccd1", 1, "cpu.speed", QT_TRANSLATE_NOOP("Knobs", "EPP · CCD1"), QT_TRANSLATE_NOOP("Knobs", "Speed or power for the second group of cores only"),
     "ccd x3d speed hız heat ısı 64 96 160 ara değer"},
    {"cpu.epp_pcore", 1, "cpu.speed", QT_TRANSLATE_NOOP("Knobs", "EPP · P-cores"), QT_TRANSLATE_NOOP("Knobs", "Speed or power for the fast cores only"),
     "intel speed hız 64 96 160 ara değer"},
    {"cpu.epp_ecore", 1, "cpu.speed", QT_TRANSLATE_NOOP("Knobs", "EPP · E-cores"), QT_TRANSLATE_NOOP("Knobs", "Speed or power for the efficient cores only"),
     "intel battery pil 64 96 160 ara değer"},
    {"cpu.boost_ccd0", 2, "cpu.speed", QT_TRANSLATE_NOOP("Knobs", "Turbo · CCD0"), QT_TRANSLATE_NOOP("Knobs", "Turbo for the first group of cores only"),
     "ccd heat ısı"},
    {"cpu.boost_ccd1", 2, "cpu.speed", QT_TRANSLATE_NOOP("Knobs", "Turbo · CCD1"), QT_TRANSLATE_NOOP("Knobs", "Turbo for the second group of cores only"),
     "ccd heat ısı"},
    {"cpu.max_freq_ccd0", 2, "cpu.speed", QT_TRANSLATE_NOOP("Knobs", "Highest clock · CCD0"), QT_TRANSLATE_NOOP("Knobs", "Caps the first group of cores; lower is cooler"),
     "ccd heat ısı noise fan gürültü"},
    {"cpu.max_freq_ccd1", 2, "cpu.speed", QT_TRANSLATE_NOOP("Knobs", "Highest clock · CCD1"), QT_TRANSLATE_NOOP("Knobs", "Caps the second group of cores; lower is cooler"),
     "ccd heat ısı noise fan gürültü"},
    {"cpu.uncore_min_khz", 2, "cpu.speed", QT_TRANSLATE_NOOP("Knobs", "Lowest uncore clock"), QT_TRANSLATE_NOOP("Knobs", "A higher floor lowers memory latency and raises idle power"),
     "intel latency gecikme"},
    {"cpu.uncore_max_khz", 2, "cpu.speed", QT_TRANSLATE_NOOP("Knobs", "Highest uncore clock"), QT_TRANSLATE_NOOP("Knobs", "Caps the shared part of the chip; leaves power to the cores"),
     "intel heat ısı"},
    {"cpu.x3d_mode", 1, "cpu.idle", QT_TRANSLATE_NOOP("Knobs", "X3D: which cores first"), QT_TRANSLATE_NOOP("Knobs", "New work goes to the V-Cache cores or to the fast-clock cores first"),
     "x3d vcache v-cache game oyun fps ccd"},
    {"cpu.idle_governor", 2, "cpu.idle", QT_TRANSLATE_NOOP("Knobs", "Idle state chooser"), QT_TRANSLATE_NOOP("Knobs", "How the kernel guesses the depth of a core's next sleep"),
     "idle boşta battery pil teo menu"},
    {"cpu.cstate_max", 1, "cpu.idle", QT_TRANSLATE_NOOP("Knobs", "Deepest CPU sleep"), QT_TRANSLATE_NOOP("Knobs", "Shallower wakes faster but costs power and heat at idle"),
     "c-state latency gecikme jitter battery pil heat ısı freeze donma"},
    {"cpu.wake_latency_us", 2, "cpu.idle", QT_TRANSLATE_NOOP("Knobs", "Longest wake-up allowed"), QT_TRANSLATE_NOOP("Knobs", "Skips sleep states that take longer than this to leave (µs)"),
     "latency gecikme jitter"},
    {"cpu.smt", 1, "cpu.idle", QT_TRANSLATE_NOOP("Knobs", "SMT threads"), QT_TRANSLATE_NOOP("Knobs", "Two threads per core. Off frees each core's cache but halves the threads"),
     "hyperthreading threads"},
    {"cpu.ccd_park", 1, "cpu.idle", QT_TRANSLATE_NOOP("Knobs", "Park a group of cores"), QT_TRANSLATE_NOOP("Knobs", "Takes half of the cores offline; a test tool, not a daily setting"),
     "ccd x3d game oyun e-core"},
    {"cpu.schedutil_rate_limit_us", 2, "cpu.speed", QT_TRANSLATE_NOOP("Knobs", "schedutil update pause"), QT_TRANSLATE_NOOP("Knobs", "Shortest time between two clock changes (schedutil only)"),
     ""},
    {"clock.source", 2, "cpu.idle", QT_TRANSLATE_NOOP("Knobs", "System clock source"), QT_TRANSLATE_NOOP("Knobs", "tsc is the fastest; hpet and acpi_pm slow every time query"),
     "tsc hpet stutter takılma fps"},
    {"vm.swappiness", 1, "mem.swap", QT_TRANSLATE_NOOP("Knobs", "Swap tendency"), QT_TRANSLATE_NOOP("Knobs", "How readily programs move to swap when memory gets tight"),
     "swap takas zram ram memory bellek stutter takılma"},
    {"vm.page_cluster", 1, "mem.swap", QT_TRANSLATE_NOOP("Knobs", "Swap read-ahead"), QT_TRANSLATE_NOOP("Knobs", "Pages read from swap at once (power of two); 0 suits zram and SSD"),
     "swap takas zram stutter takılma"},
    {"vm.vfs_cache_pressure", 1, "mem.swap", QT_TRANSLATE_NOOP("Knobs", "Keep the file cache"), QT_TRANSLATE_NOOP("Knobs", "Below 100 keeps folder and file lookups in memory longer"),
     "cache önbellek browse gezinme"},
    {"mm.lru_gen", 2, "mem.swap", QT_TRANSLATE_NOOP("Knobs", "Multi-generation LRU"), QT_TRANSLATE_NOOP("Knobs", "Newer, cheaper way to decide which memory to give up"),
     "mglru memory bellek stutter takılma"},
    {"mm.lru_gen_min_ttl", 1, "mem.swap", QT_TRANSLATE_NOOP("Knobs", "Protect recent memory"), QT_TRANSLATE_NOOP("Knobs", "Memory used within this time is not pushed out (ms)"),
     "mglru stutter takılma freeze donma oom"},
    {"vm.min_free_kbytes", 1, "mem.swap", QT_TRANSLATE_NOOP("Knobs", "Free memory reserve"), QT_TRANSLATE_NOOP("Knobs", "RAM the kernel always keeps ready; too much is wasted (KiB)"),
     "ram bellek stutter takılma network ağ"},
    {"vm.watermark_scale_factor", 2, "mem.swap", QT_TRANSLATE_NOOP("Knobs", "Start reclaim earlier"), QT_TRANSLATE_NOOP("Knobs", "Higher starts freeing memory in the background sooner"),
     "ram bellek stutter takılma"},
    {"vm.watermark_boost_factor", 2, "mem.swap", QT_TRANSLATE_NOOP("Knobs", "Extra reclaim on fragmentation"), QT_TRANSLATE_NOOP("Knobs", "Frees extra cache when free memory is in small pieces; 0 turns it off"),
     "fragmentation parçalanma stutter takılma"},
    {"vm.zone_reclaim_mode", 2, "mem.swap", QT_TRANSLATE_NOOP("Knobs", "Reclaim from the nearest node"), QT_TRANSLATE_NOOP("Knobs", "Only matters with several memory nodes; 0 here"),
     "numa"},
    {"zswap.enabled", 1, "mem.swap", QT_TRANSLATE_NOOP("Knobs", "zswap"), QT_TRANSLATE_NOOP("Knobs", "Compressed store in RAM in front of a disk swap; not with zram"),
     "swap takas ram bellek"},
    {"zswap.compressor", 2, "mem.swap", QT_TRANSLATE_NOOP("Knobs", "zswap compressor"), QT_TRANSLATE_NOOP("Knobs", "lz4 is quicker, zstd fits more"),
     "swap takas"},
    {"zswap.max_pool_percent", 2, "mem.swap", QT_TRANSLATE_NOOP("Knobs", "zswap size limit"), QT_TRANSLATE_NOOP("Knobs", "Largest share of RAM the compressed store may take (%)"),
     "swap takas"},
    {"zswap.shrinker_enabled", 2, "mem.swap", QT_TRANSLATE_NOOP("Knobs", "zswap writes cold pages out"), QT_TRANSLATE_NOOP("Knobs", "Sends unused compressed pages to the disk before the store is full"),
     "swap takas"},
    {"thp.enabled", 1, "mem.huge", QT_TRANSLATE_NOOP("Knobs", "Huge pages (THP)"), QT_TRANSLATE_NOOP("Knobs", "2 MB pages everywhere, only where asked for, or never"),
     "thp hugepage fps ram bellek stutter takılma"},
    {"thp.defrag", 1, "mem.huge", QT_TRANSLATE_NOOP("Knobs", "Wait for a huge page"), QT_TRANSLATE_NOOP("Knobs", "Whether a program stops until memory is tidied for a huge page"),
     "thp stutter takılma freeze donma"},
    {"thp.shmem_enabled", 2, "mem.huge", QT_TRANSLATE_NOOP("Knobs", "Huge pages in shared memory"), QT_TRANSLATE_NOOP("Knobs", "The same choice for memory shared between programs"),
     "thp"},
    {"thp.khugepaged_defrag", 2, "mem.huge", QT_TRANSLATE_NOOP("Knobs", "Background merging"), QT_TRANSLATE_NOOP("Knobs", "Builds huge pages in the background; costs a little CPU now and then"),
     "thp khugepaged stutter takılma"},
    {"thp.khp_max_ptes_none", 2, "mem.huge", QT_TRANSLATE_NOOP("Knobs", "Merge half-empty ranges"), QT_TRANSLATE_NOOP("Knobs", "How empty a range may be and still become a huge page"),
     "thp ram bellek"},
    {"thp.khp_max_ptes_swap", 2, "mem.huge", QT_TRANSLATE_NOOP("Knobs", "Merge swapped ranges"), QT_TRANSLATE_NOOP("Knobs", "How many pages may be read back from swap for one huge page"),
     "thp swap takas"},
    {"thp.khp_pages_to_scan", 2, "mem.huge", QT_TRANSLATE_NOOP("Knobs", "Pages per merge pass"), QT_TRANSLATE_NOOP("Knobs", "Lower is gentler, higher builds huge pages sooner"),
     "thp khugepaged"},
    {"thp.khp_scan_sleep_ms", 2, "mem.huge", QT_TRANSLATE_NOOP("Knobs", "Pause between merge passes"), QT_TRANSLATE_NOOP("Knobs", "Longer pauses mean less background work (ms)"),
     "thp khugepaged battery pil"},
    {"thp.mthp_16k", 2, "mem.huge", QT_TRANSLATE_NOOP("Knobs", "16 KB pages"), QT_TRANSLATE_NOOP("Knobs", "Middle size: fewer page faults, little waste"),
     "thp mthp"},
    {"thp.mthp_32k", 2, "mem.huge", QT_TRANSLATE_NOOP("Knobs", "32 KB pages"), QT_TRANSLATE_NOOP("Knobs", "Middle size: fewer page faults, little waste"),
     "thp mthp"},
    {"thp.mthp_64k", 2, "mem.huge", QT_TRANSLATE_NOOP("Knobs", "64 KB pages"), QT_TRANSLATE_NOOP("Knobs", "Middle size: faster large programs, more memory used"),
     "thp mthp"},
    {"thp.mthp_shmem_64k", 2, "mem.huge", QT_TRANSLATE_NOOP("Knobs", "64 KB pages in shared memory"), QT_TRANSLATE_NOOP("Knobs", "Medium-size pages for memory shared between programs"),
     "hugepage thp mthp shared memory paylaşılan bellek"},
    {"vm.compaction_proactiveness", 1, "mem.huge", QT_TRANSLATE_NOOP("Knobs", "Tidy memory ahead"), QT_TRANSLATE_NOOP("Knobs", "Background work that keeps large free blocks ready"),
     "thp compaction stutter takılma"},
    {"vm.extfrag_threshold", 2, "mem.huge", QT_TRANSLATE_NOOP("Knobs", "Tidy or free first"), QT_TRANSLATE_NOOP("Knobs", "Below this fragmentation the kernel frees memory instead of tidying it"),
     "thp fragmentation parçalanma"},
    {"vm.dirty_bytes", 1, "mem.write", QT_TRANSLATE_NOOP("Knobs", "Unwritten data limit"), QT_TRANSLATE_NOOP("Knobs", "Above this a writing program has to wait for the disk"),
     "copy kopyalama disk usb freeze donma stutter takılma"},
    {"vm.dirty_background_bytes", 1, "mem.write", QT_TRANSLATE_NOOP("Knobs", "Start writing in the background"), QT_TRANSLATE_NOOP("Knobs", "Unwritten data that starts the background writer"),
     "copy kopyalama disk usb freeze donma"},
    {"vm.max_map_count", 1, "mem.misc", QT_TRANSLATE_NOOP("Knobs", "Memory maps per program"), QT_TRANSLATE_NOOP("Knobs", "Some Proton games crash below 1048576"),
     "proton wine crash çökme game oyun"},
    {"mm.ksm_run", 2, "mem.misc", QT_TRANSLATE_NOOP("Knobs", "Merge identical pages (KSM)"), QT_TRANSLATE_NOOP("Knobs", "Saves RAM with virtual machines, wastes CPU without"),
     "ksm vm ram bellek"},
    {"vm.page_lock_unfairness", 2, "mem.misc", QT_TRANSLATE_NOOP("Knobs", "Page lock fairness"), QT_TRANSLATE_NOOP("Knobs", "How often a waiting thread may be overtaken; rarely matters"),
     ""},
    {"vm.stat_interval", 2, "mem.misc", QT_TRANSLATE_NOOP("Knobs", "Memory statistics interval"), QT_TRANSLATE_NOOP("Knobs", "Longer means fewer periodic wake-ups (s)"),
     "jitter battery pil wakeup uyanma"},
    {"vm.percpu_pagelist_high_fraction", 2, "mem.misc", QT_TRANSLATE_NOOP("Knobs", "Free pages kept per CPU"), QT_TRANSLATE_NOOP("Knobs", "Lower numbers keep more free pages close to each CPU; 0 lets the kernel choose"),
     ""},
    {"sched.preempt", 1, "sch.latency", QT_TRANSLATE_NOOP("Knobs", "Interrupt running kernel work"), QT_TRANSLATE_NOOP("Knobs", "full answers fastest, lazy and voluntary finish more work"),
     "latency gecikme stutter takılma compile derleme audio ses"},
    {"sched.base_slice_ns", 1, "sch.latency", QT_TRANSLATE_NOOP("Knobs", "Time slice"), QT_TRANSLATE_NOOP("Knobs", "Shorter: smoother with many programs. Longer: faster long jobs (ns)"),
     "latency gecikme stutter takılma compile derleme"},
    {"sched.min_base_slice_ns", 1, "sch.latency", QT_TRANSLATE_NOOP("Knobs", "Shortest time slice (BORE)"), QT_TRANSLATE_NOOP("Knobs", "The time slice row of BORE kernels, such as CachyOS (ns)"),
     "latency gecikme bore"},
    {"sched.ext", 1, "sch.latency", QT_TRANSLATE_NOOP("Knobs", "Replacement scheduler (sched_ext)"), QT_TRANSLATE_NOOP("Knobs", "Hands scheduling to a scx program while it runs"),
     "scx lavd bpfland game oyun stutter takılma"},
    {"kernel.sched_autogroup", 1, "sch.latency", QT_TRANSLATE_NOOP("Knobs", "Group tasks by session"), QT_TRANSLATE_NOOP("Knobs", "A build in a terminal does not slow the desktop"),
     "compile derleme desktop masaüstü stutter takılma"},
    {"kernel.split_lock_mitigate", 1, "sch.latency", QT_TRANSLATE_NOOP("Knobs", "Split-lock penalty"), QT_TRANSLATE_NOOP("Knobs", "The kernel slows programs that lock badly; some Windows games suffer"),
     "game oyun wine proton stutter takılma fps"},
    {"sched.feat_next_buddy", 2, "sch.latency", QT_TRANSLATE_NOOP("Knobs", "Run the woken task next"), QT_TRANSLATE_NOOP("Knobs", "Helps programs that hand work to each other"),
     "latency gecikme"},
    {"sched.feat_run_to_parity", 2, "sch.latency", QT_TRANSLATE_NOOP("Knobs", "Let a task use its slice"), QT_TRANSLATE_NOOP("Knobs", "On: more work done. Off: quicker reactions"),
     "latency gecikme"},
    {"kernel.sched_util_clamp_min_rt_default", 2, "sch.latency", QT_TRANSLATE_NOOP("Knobs", "Boost for audio and other real-time work"), QT_TRANSLATE_NOOP("Knobs", "Stock asks for full clock whenever real-time work runs (schedutil)"),
     "audio ses battery pil"},
    {"sched.migration_cost_ns", 1, "sch.place", QT_TRANSLATE_NOOP("Knobs", "Moving a task"), QT_TRANSLATE_NOOP("Knobs", "Lower moves waiting work to a free core sooner (ns)"),
     "latency gecikme cache önbellek"},
    {"sched.nr_migrate", 2, "sch.place", QT_TRANSLATE_NOOP("Knobs", "Tasks moved at once"), QT_TRANSLATE_NOOP("Knobs", "How many tasks one balancing pass may move"),
     ""},
    {"sched.itmt", 1, "sch.place", QT_TRANSLATE_NOOP("Knobs", "Best cores first"), QT_TRANSLATE_NOOP("Knobs", "Light work goes to the cores that clock highest"),
     "speed hız preferred core"},
    {"sched.llc_balance", 1, "sch.place", QT_TRANSLATE_NOOP("Knobs", "Keep a program on one cache"), QT_TRANSLATE_NOOP("Knobs", "Threads of one program share an L3 cache (Linux 7.2)"),
     "x3d ccd cache önbellek fps"},
    {"wq.cpumask", 1, "sch.place", QT_TRANSLATE_NOOP("Knobs", "Cores for kernel jobs"), QT_TRANSLATE_NOOP("Knobs", "Keeps kernel background jobs off the game's cores"),
     "ccd x3d game oyun jitter"},
    {"wq.affinity_scope", 2, "sch.place", QT_TRANSLATE_NOOP("Knobs", "How far kernel jobs may move"), QT_TRANSLATE_NOOP("Knobs", "cache and cache_shard keep them near the program that asked"),
     "ccd cache önbellek"},
    {"irq.affinity", 1, "sch.place", QT_TRANSLATE_NOOP("Knobs", "Cores for device interrupts"), QT_TRANSLATE_NOOP("Knobs", "Keeps device interrupts off the game's cores"),
     "irq ccd x3d game oyun jitter irqbalance"},
    {"irq.nvme", 2, "sch.place", QT_TRANSLATE_NOOP("Knobs", "Cores for NVMe interrupts"), QT_TRANSLATE_NOOP("Knobs", "Only a little can be moved: the disk queues follow the program that reads"),
     "irq ccd nvme ssd disk jitter irqbalance"},
    {"irq.network", 2, "sch.place", QT_TRANSLATE_NOOP("Knobs", "Cores for network interrupts"), QT_TRANSLATE_NOOP("Knobs", "Keeps Wi-Fi and Ethernet interrupts off the game's cores"),
     "irq ccd wifi ethernet kablosuz ping jitter irqbalance"},
    {"irq.nvidia", 2, "sch.place", QT_TRANSLATE_NOOP("Knobs", "Cores for NVIDIA interrupts"), QT_TRANSLATE_NOOP("Knobs", "Where the graphics card reports finished work"),
     "irq ccd gpu ekran kartı jitter irqbalance"},
    {"kernel.watchdog", 1, "sch.kernel", QT_TRANSLATE_NOOP("Knobs", "Lock-up detector"), QT_TRANSLATE_NOOP("Knobs", "Reports a hung CPU; off saves a small timer per core"),
     "freeze donma jitter"},
    {"kernel.nmi_watchdog", 1, "sch.kernel", QT_TRANSLATE_NOOP("Knobs", "Hard lock-up detector"), QT_TRANSLATE_NOOP("Knobs", "The same for total lock-ups; uses one performance counter"),
     "freeze donma power güç"},
    {"kernel.numa_balancing", 2, "sch.kernel", QT_TRANSLATE_NOOP("Knobs", "Move memory between nodes"), QT_TRANSLATE_NOOP("Knobs", "Useless on a laptop with one memory node"),
     "numa"},
    {"kernel.timer_migration", 2, "sch.kernel", QT_TRANSLATE_NOOP("Knobs", "Move timers to awake cores"), QT_TRANSLATE_NOOP("Knobs", "On saves battery; off is more regular for tests"),
     "battery pil idle boşta jitter"},
    {"kernel.sched_schedstats", 2, "sch.kernel", QT_TRANSLATE_NOOP("Knobs", "Scheduler statistics"), QT_TRANSLATE_NOOP("Knobs", "Only for measuring tools; keep off"),
     ""},
    {"kernel.sched_energy_aware", 2, "sch.kernel", QT_TRANSLATE_NOOP("Knobs", "Energy-aware placement"), QT_TRANSLATE_NOOP("Knobs", "Only on chips with cores of different sizes"),
     "battery pil"},
    {"kernel.cfs_bandwidth_slice_us", 2, "sch.kernel", QT_TRANSLATE_NOOP("Knobs", "CPU quota slice"), QT_TRANSLATE_NOOP("Knobs", "Only matters for containers with a CPU quota (µs)"),
     "container docker"},
    {"kernel.rcu_expedited", 2, "sch.kernel", QT_TRANSLATE_NOOP("Knobs", "Fast RCU waits"), QT_TRANSLATE_NOOP("Knobs", "Some kernel jobs finish sooner, at a power cost"),
     "rcu grace period latency gecikme"},
    {"kernel.rcu_normal", 2, "sch.kernel", QT_TRANSLATE_NOOP("Knobs", "Quiet RCU waits only"), QT_TRANSLATE_NOOP("Knobs", "Fewer interruptions, slower kernel changes"),
     "rcu grace period latency gecikme"},
    {"blk.scheduler", 1, "sto.queue", QT_TRANSLATE_NOOP("Knobs", "Disk queue order"), QT_TRANSLATE_NOOP("Knobs", "none suits NVMe; bfq and kyber favour small reads during big writes"),
     "disk nvme ssd copy kopyalama freeze donma"},
    {"blk.wbt_lat_usec", 1, "sto.queue", QT_TRANSLATE_NOOP("Knobs", "Slow background writes"), QT_TRANSLATE_NOOP("Knobs", "Holds writes back when reads take longer than this (µs); 0 is off"),
     "disk copy kopyalama freeze donma stutter takılma"},
    {"blk.read_ahead_kb", 1, "sto.queue", QT_TRANSLATE_NOOP("Knobs", "Read ahead"), QT_TRANSLATE_NOOP("Knobs", "Reads more of a file than asked; helps large files (KiB)"),
     "disk game oyun load yükleme"},
    {"blk.nr_requests", 2, "sto.queue", QT_TRANSLATE_NOOP("Knobs", "Requests in the queue"), QT_TRANSLATE_NOOP("Knobs", "Longer queues finish more, shorter ones answer sooner"),
     "disk"},
    {"blk.rq_affinity", 2, "sto.queue", QT_TRANSLATE_NOOP("Knobs", "Where a request ends"), QT_TRANSLATE_NOOP("Knobs", "2 finishes on the core that asked"),
     "disk nvme"},
    {"blk.nomerges", 2, "sto.queue", QT_TRANSLATE_NOOP("Knobs", "Merge small requests"), QT_TRANSLATE_NOOP("Knobs", "Not merging saves a little CPU on NVMe"),
     "disk nvme"},
    {"blk.max_sectors_kb", 2, "sto.queue", QT_TRANSLATE_NOOP("Knobs", "Largest request"), QT_TRANSLATE_NOOP("Knobs", "Smaller requests let reads slip in between (KiB)"),
     "disk nvme"},
    {"blk.iostats", 2, "sto.queue", QT_TRANSLATE_NOOP("Knobs", "Disk statistics"), QT_TRANSLATE_NOOP("Knobs", "Needed by monitors; off saves very little"),
     "disk monitor izleme"},
    {"blk.add_random", 2, "sto.queue", QT_TRANSLATE_NOOP("Knobs", "Disk timing as randomness"), QT_TRANSLATE_NOOP("Knobs", "Not needed on current kernels"),
     "disk"},
    {"fs.f2fs_cp_interval_s", 2, "sto.fs", QT_TRANSLATE_NOOP("Knobs", "F2FS checkpoint interval"), QT_TRANSLATE_NOOP("Knobs", "Longer saves battery but risks more unsaved work"),
     "f2fs checkpoint disk battery pil"},
    {"fs.f2fs_wb_interval_ms", 2, "sto.fs", QT_TRANSLATE_NOOP("Knobs", "F2FS metadata writeback"), QT_TRANSLATE_NOOP("Knobs", "How often cached file records are written"),
     "f2fs metadata disk battery pil"},
    {"net.tcp_congestion", 1, "net.link", QT_TRANSLATE_NOOP("Knobs", "Upload and download pacing (TCP)"), QT_TRANSLATE_NOOP("Knobs", "bbr holds speed on lossy links, cubic is the standard"),
     "ping internet wifi download indirme"},
    {"net.default_qdisc", 1, "net.link", QT_TRANSLATE_NOOP("Knobs", "Packet queue"), QT_TRANSLATE_NOOP("Knobs", "fq and fq_codel keep ping low while something downloads"),
     "ping lag internet wifi"},
    {"net.wifi_power_save", 1, "net.link", QT_TRANSLATE_NOOP("Knobs", "Wi-Fi power saving"), QT_TRANSLATE_NOOP("Knobs", "Off gives a steadier ping, on saves battery"),
     "wifi ping lag battery pil"},
    {"net.mt76_runtime_pm", 1, "net.link", QT_TRANSLATE_NOOP("Knobs", "Wi-Fi adapter sleep"), QT_TRANSLATE_NOOP("Knobs", "Off gives a steadier ping, on saves battery"),
     "wifi kablosuz ping battery pil mediatek mt76 mt7925"},
    {"net.mt76_deep_sleep", 2, "net.link", QT_TRANSLATE_NOOP("Knobs", "Wi-Fi deep sleep"), QT_TRANSLATE_NOOP("Knobs", "Lowest idle power, slower first packet"),
     "wifi kablosuz ping battery pil mediatek mt76 mt7925"},
    {"net.mt76_idle_timeout", 2, "net.link", QT_TRANSLATE_NOOP("Knobs", "Wait before Wi-Fi sleeps"), QT_TRANSLATE_NOOP("Knobs", "Only matters while adapter sleep is on"),
     "wifi kablosuz ping battery pil mediatek mt76 mt7925"},
    {"pci.aspm", 1, "dev.pcie", QT_TRANSLATE_NOOP("Knobs", "PCIe link sleep"), QT_TRANSLATE_NOOP("Knobs", "Lets idle links sleep; saves power, wakes a little later"),
     "battery pil idle boşta latency gecikme"},
    {"pci.aspm_links", 2, "dev.pcie", QT_TRANSLATE_NOOP("Knobs", "PCIe link sleep, each link"), QT_TRANSLATE_NOOP("Knobs", "Also for links a driver switched off; test your devices after"),
     "battery pil idle boşta"},
    {"pci.aspm_network", 2, "dev.pcie", QT_TRANSLATE_NOOP("Knobs", "PCIe link sleep, network adapters"), QT_TRANSLATE_NOOP("Knobs", "Switch it off if the connection drops or the ping jumps while idle"),
     "wifi ethernet kablosuz ping battery pil idle boşta"},
    {"nvme.temp_warn_c", 2, "dev.pcie", QT_TRANSLATE_NOOP("Knobs", "NVMe temperature alarm"), QT_TRANSLATE_NOOP("Knobs", "Only moves the warning, not the drive's own protection (°C)"),
     "nvme ssd disk heat ısı sıcaklık"},
    {"pci.latency_timer", 2, "dev.pcie", QT_TRANSLATE_NOOP("Knobs", "PCI latency timers"), QT_TRANSLATE_NOOP("Knobs", "A legacy register; no effect is known on PCIe devices"),
     "legacy eski"},
    {"snd.hda_power_save", 1, "dev.av", QT_TRANSLATE_NOOP("Knobs", "Sound chip sleep"), QT_TRANSLATE_NOOP("Knobs", "Seconds until it sleeps; 0 avoids pops and late sound"),
     "audio ses pop çıtırtı crackle battery pil"},
    {"snd.hda_power_save_controller", 2, "dev.av", QT_TRANSLATE_NOOP("Knobs", "Sound controller sleep"), QT_TRANSLATE_NOOP("Knobs", "Also lets the controller sleep, not only the chip"),
     "audio ses pop çıtırtı battery pil"},
    {"usb.autosuspend", 2, "dev.av", QT_TRANSLATE_NOOP("Knobs", "USB sleep for new devices"), QT_TRANSLATE_NOOP("Knobs", "Seconds until a newly connected device sleeps; -1 is never"),
     "usb mouse fare keyboard klavye headset kulaklık battery pil"},
    {"usb.autosuspend_ms", 1, "dev.av", QT_TRANSLATE_NOOP("Knobs", "USB sleep for connected devices"), QT_TRANSLATE_NOOP("Knobs", "The same for devices connected now (ms); -1 is never"),
     "usb mouse fare keyboard klavye headset kulaklık battery pil"},
    {"gpu.amdgpu_dpm", 1, "dev.gpu", QT_TRANSLATE_NOOP("Knobs", "Integrated GPU clock"), QT_TRANSLATE_NOOP("Knobs", "low leaves power to the CPU while the discrete GPU plays"),
     "igpu amdgpu game oyun heat ısı"},
    {"gpu.amdgpu_abm", 1, "dev.gpu", QT_TRANSLATE_NOOP("Knobs", "Panel power saving"), QT_TRANSLATE_NOOP("Knobs", "Dims the backlight and raises contrast; colours shift"),
     "screen ekran battery pil"},
    {"gpu.intel_slpc_profile", 1, "dev.gpu", QT_TRANSLATE_NOOP("Knobs", "Integrated GPU profile"), QT_TRANSLATE_NOOP("Knobs", "Speed or power for the Intel GPU"),
     "intel igpu battery pil"},
    {"pm.mem_sleep", 1, "dev.sleep", QT_TRANSLATE_NOOP("Knobs", "Suspend type"), QT_TRANSLATE_NOOP("Knobs", "deep uses less power where the firmware supports it"),
     "suspend uyku sleep battery pil"},
    {"net.wol", 1, "dev.sleep", QT_TRANSLATE_NOOP("Knobs", "Wake over the network"), QT_TRANSLATE_NOOP("Knobs", "Off saves power while suspended"),
     "wol suspend uyku battery pil"},
    {"pm.ahci_runtime_timeout", 2, "dev.sleep", QT_TRANSLATE_NOOP("Knobs", "SATA disk sleep after"), QT_TRANSLATE_NOOP("Knobs", "Idle time before a SATA disk sleeps (ms)"),
     "disk sata battery pil"},
    {"pm.ahci_disk_runtime", 2, "dev.sleep", QT_TRANSLATE_NOOP("Knobs", "SATA disk sleep"), QT_TRANSLATE_NOOP("Knobs", "auto lets idle SATA disks sleep"),
     "disk sata battery pil"},
    {"pm.ahci_port_runtime", 2, "dev.sleep", QT_TRANSLATE_NOOP("Knobs", "SATA port sleep"), QT_TRANSLATE_NOOP("Knobs", "auto lets idle SATA ports sleep"),
     "disk sata battery pil"},
    {"pm.pci_runtime", 1, "pow.runtime", QT_TRANSLATE_NOOP("Knobs", "Sleep for idle PCI devices"), QT_TRANSLATE_NOOP("Knobs", "auto saves power; a few devices wake badly"),
     "battery pil idle boşta heat ısı"},
    {"pm.usb_runtime", 1, "pow.runtime", QT_TRANSLATE_NOOP("Knobs", "Sleep for idle USB devices"), QT_TRANSLATE_NOOP("Knobs", "Webcam, fingerprint reader and hubs sleep; mouse and keyboard do not"),
     "usb battery pil idle boşta"},
    {"pm.sata_alpm", 2, "pow.runtime", QT_TRANSLATE_NOOP("Knobs", "SATA link saving"), QT_TRANSLATE_NOOP("Knobs", "med_power_with_dipm is the safe saving choice"),
     "disk sata battery pil"},
    {"pm.nvme_latency_us", 1, "pow.runtime", QT_TRANSLATE_NOOP("Knobs", "NVMe sleep depth"), QT_TRANSLATE_NOOP("Knobs", "0 keeps the drive awake; costs about 0.5 to 1 W at idle"),
     "nvme disk ssd battery pil latency gecikme stutter takılma"},
    {"mce.check_interval", 1, "sta.mce", QT_TRANSLATE_NOOP("Knobs", "Hardware error check"), QT_TRANSLATE_NOOP("Knobs", "Seconds between checks; short while testing an undervolt"),
     "mce crash çökme undervolt curve optimizer"},
};

struct Section { const char *id, *title; };
inline constexpr Section SECTIONS[] = {
    {"cpu.speed", QT_TRANSLATE_NOOP("Knobs", "Speed and power")}, {"cpu.idle", QT_TRANSLATE_NOOP("Knobs", "Sleep and cores")},
    {"mem.swap", QT_TRANSLATE_NOOP("Knobs", "Swap and reclaim")}, {"mem.huge", QT_TRANSLATE_NOOP("Knobs", "Huge pages")},
    {"mem.write", QT_TRANSLATE_NOOP("Knobs", "Writing to disk")}, {"mem.misc", QT_TRANSLATE_NOOP("Knobs", "Other")},
    {"sch.latency", QT_TRANSLATE_NOOP("Knobs", "Who runs, and for how long")}, {"sch.place", QT_TRANSLATE_NOOP("Knobs", "Which core")},
    {"sch.kernel", QT_TRANSLATE_NOOP("Knobs", "Kernel housekeeping")}, {"sto.queue", QT_TRANSLATE_NOOP("Knobs", "Disk queue")},
    {"sto.fs", QT_TRANSLATE_NOOP("Knobs", "File systems")}, {"net.link", QT_TRANSLATE_NOOP("Knobs", "Connection")},
    {"dev.pcie", QT_TRANSLATE_NOOP("Knobs", "PCIe")}, {"dev.av", QT_TRANSLATE_NOOP("Knobs", "Sound and USB")},
    {"dev.gpu", QT_TRANSLATE_NOOP("Knobs", "Graphics")}, {"dev.sleep", QT_TRANSLATE_NOOP("Knobs", "Suspend")},
    {"pow.runtime", QT_TRANSLATE_NOOP("Knobs", "Sleep while idle")}, {"sta.mce", QT_TRANSLATE_NOOP("Knobs", "Hardware errors")},
    {"", QT_TRANSLATE_NOOP("Knobs", "Fine tuning")},
};

/// The entry a per-drive setting shares with the one for all drives: blk.nvme1.scheduler → blk.scheduler,
/// pm.nvme1_latency_us → pm.nvme_latency_us. `device` is what the title needs to stay distinct.
inline QString baseKey(const QString &key, QString *device = nullptr) {
    if (!key.contains(QLatin1String("nvme"))) return key;
    static const struct { const char *drive, *all; } FORMS[] = {
        {"blk.nvme%.", "blk."}, {"pm.nvme%_", "pm.nvme_"}, {"irq.nvme%", "irq.nvme"}, {"pci.aspm_nvme%", "pci.aspm_links"}, {"nvme%.", "nvme."}};
    for (const auto &f : FORMS) {
        const QString form = QString::fromLatin1(f.drive);
        const qsizetype at = form.indexOf(QLatin1Char('%'));
        if (!key.startsWith(form.left(at))) continue;
        qsizetype end = at;
        while (end < key.size() && key.at(end).isDigit()) ++end;
        const QString after = form.mid(at + 1);
        if (end == at || !(after.isEmpty() ? end == key.size() : key.mid(end).startsWith(after))) continue;
        if (device) *device = QStringLiteral("NVMe ") + key.mid(at, end - at);
        return QLatin1String(f.all) + key.mid(end + after.size());
    }
    return key;
}

inline const Entry *find(const QString &key) {
    static const QHash<QString, const Entry *> index = [] {
        QHash<QString, const Entry *> all;
        for (const Entry &e : ENTRIES) all.insert(QString::fromLatin1(e.key), &e);
        return all;
    }();
    return index.value(baseKey(key));
}

inline QString tr(const char *text) { return QCoreApplication::translate("Knobs", text); }

/// Empty when the setting has no entry.
inline QString title(const QString &key) {
    const Entry *e = find(key);
    if (!e) return {};
    QString device;
    baseKey(key, &device);
    return device.isEmpty() ? tr(e->title) : tr(e->title) + QStringLiteral(" · ") + device;
}
inline QString brief(const QString &key) { const Entry *e = find(key); return e ? tr(e->brief) : QString(); }

/// The part of its group's list, as an index of SECTIONS; the last one holds what the catalogue does not know.
inline int section(const QString &key) {
    const Entry *e = find(key);
    const QString id = e ? QString::fromLatin1(e->section) : key.startsWith(QLatin1String("f2fs.")) || key.startsWith(QLatin1String("btrfs.")) ? QStringLiteral("sto.fs") : QString();
    int i = 0;
    for (const Section &s : SECTIONS) { if (id == QLatin1String(s.id)) return i; ++i; }
    return i - 1;
}

/// Lower case without the marks of Turkish letters: "takilma" finds "takılma", "DISK" finds "disk".
inline QString fold(const QString &text) {
    QString out;
    out.reserve(text.size());
    for (QChar c : text) {
        switch (c.unicode()) {
        case 0x0130: case 0x0131: case 'I': c = QLatin1Char('i'); break;
        case 0x015E: case 0x015F: c = QLatin1Char('s'); break;
        case 0x011E: case 0x011F: c = QLatin1Char('g'); break;
        case 0x00DC: case 0x00FC: c = QLatin1Char('u'); break;
        case 0x00D6: case 0x00F6: c = QLatin1Char('o'); break;
        case 0x00C7: case 0x00E7: c = QLatin1Char('c'); break;
        default: c = c.toLower();
        }
        out.append(c);
    }
    return out;
}

/// What the search knows about one setting, already folded.
struct Searchable {
    QString title, words, key, text, path;
    static Searchable of(const QString &key, const QString &title, const QString &label, const QString &brief, const QString &path) {
        const Entry *e = find(key);
        // Both languages of the title: the technical name in English is often the one people know.
        return {fold(title), fold(e ? QString::fromUtf8(e->words) + QLatin1Char(' ') + QString::fromUtf8(e->title) : QString()), fold(key), fold(brief + QLatin1Char(' ') + label), fold(path)};
    }
};

/// 0: no match. Every word must be found; a match nearer to the title ranks higher.
inline int rank(const Searchable &s, const QString &query) {
    const QStringList terms = fold(query).split(QLatin1Char(' '), Qt::SkipEmptyParts);
    if (terms.isEmpty()) return 0;
    int worst = 7;
    for (const QString &t : terms) {
        const auto wordStart = [&t](const QString &in) { return in.startsWith(t) || in.contains(QLatin1Char(' ') + t); };
        // Turkish adds its endings to the word: "çıtırtısı" finds "çıtırtı".
        const auto ending = [&t](const QString &in) {
            const auto words = QStringView(in).split(QLatin1Char(' '), Qt::SkipEmptyParts);
            return std::any_of(words.begin(), words.end(), [&t](QStringView w) { return w.size() >= 4 && t.startsWith(w); });
        };
        int r = 0;
        if (s.title.startsWith(t)) r = 6;
        else if (s.title.contains(t)) r = 5;
        else if (wordStart(s.words)) r = 4;
        else if (s.key.contains(t)) r = 3;
        else if (wordStart(s.text) || ending(s.words)) r = 2;
        else if (t.size() > 2 && s.path.contains(t)) r = 1;
        if (!r) return 0;
        worst = std::min(worst, r);
    }
    return worst;
}

}  // namespace knobcatalog
