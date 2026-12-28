//! What the hand-set rows are expected to do to the autotune weights. These are estimates from documentation, source code
//! and published tests, not measurements: the calibration tests only the rows in `MEASURED`. For the others on the
//! Optimize page autotune weighs the estimate itself, with its source and reach from effects_research.rs. The rest is
//! shown next to the setting and proposed as something to try by hand.

use serde_json::{json, Map, Value};

#[derive(Clone, Copy, Debug, PartialEq)]
pub enum Dir { Up, Down, Off, On, To }

impl Dir {
    pub fn key(self) -> &'static str {
        match self { Dir::Up => "up", Dir::Down => "down", Dir::Off => "off", Dir::On => "on", Dir::To => "to" }
    }
}

/// The weights an effect speaks about, in the order of `Move::fx`.
pub const WEIGHTS: [&str; 6] = ["latency", "throughput", "power", "footprint", "stability", "storage"];

/// One change away from the kernel's default. `fx`: -3..=3 per weight; plus is always better (power +1 = less power).
#[derive(Clone, Copy, Debug)]
pub struct Move { pub dir: Dir, pub to: &'static str, pub fx: [i8; 6] }

/// `stock`: the kernel's default, None where it depends on the machine. `off`: the value that switches the feature off
/// and what is true then; None where there is no such value. `advise`: worth proposing on an ordinary desktop or laptop.
#[derive(Clone, Copy, Debug)]
pub struct Effect {
    pub key: &'static str, pub stock: Option<&'static str>, pub moves: &'static [Move],
    pub off: Option<(&'static str, &'static str)>, pub advise: bool,
    /// Where a tuned row's estimate comes from: the kind of source and its address. The hand-set rows have theirs in
    /// effects_research.rs.
    pub evidence: Option<(Basis, &'static str)>,
}

/// `Docs`: the direction comes from documentation or source code. `Published`: someone published a measurement.
#[derive(Clone, Copy, Debug, PartialEq)]
pub enum Basis { Docs, Published }

impl Basis {
    pub fn key(self) -> &'static str { match self { Basis::Docs => "docs", Basis::Published => "published" } }
}

impl Move {
    pub fn effects_json(&self) -> Value {
        Value::Object(WEIGHTS.iter().zip(self.fx).filter(|(_, n)| *n != 0).map(|(k, n)| ((*k).to_owned(), json!(n))).collect::<Map<_, _>>())
    }
    /// How much the move is worth under `weights` (same order as WEIGHTS), in the unit of autotune's scores.
    pub fn utility(&self, weights: [f64; 6]) -> f64 {
        let size = |n: i8| [0.0, 0.03, 0.08, 0.15][usize::from(n.unsigned_abs()).min(3)] * f64::from(n.signum());
        self.fx.iter().zip(weights).map(|(n, w)| w * size(*n)).sum()
    }
}

impl Effect {
    pub fn to_json(&self) -> Value {
        let mut v = json!({
            "stock": self.stock,
            "moves": self.moves.iter().map(|m| json!({"dir": m.dir.key(), "to": m.to, "effects": m.effects_json()})).collect::<Vec<_>>(),
            "off": self.off.map(|(value, text)| json!({"value": value, "text": text})),
        });
        let research = crate::effects_research::of(self.key);
        if let Some((basis, source)) = self.evidence.or_else(|| research.map(|r| (r.basis, r.source))) {
            v["basis"] = json!(basis.key());
            v["source"] = json!(source);
        }
        // What the calibration decides is not weighed as an estimate.
        if let Some(r) = research.filter(|_| !MEASURED.contains(&self.key)) {
            v["reach"] = json!(r.reach.key());
            v["counts"] = json!(r.weight());
            v["by_hand"] = json!(r.by_hand);
        }
        v
    }
}

/// The estimate for a row, hand-set or tuned (effects_tuned.rs).
pub fn of(key: &str) -> Option<&'static Effect> {
    EFFECTS.iter().find(|e| e.key == key).or_else(|| crate::effects_tuned::of(key))
}

/// Rows of `EFFECTS` that the calibration measures all the same: the benchmarks see what they do, and autotune
/// follows the result. The values tried are the moves of the row (`calib::override_values`).
pub const MEASURED: &[&str] = &[
    "wq.cpu_intensive_us", "wq.writeback_nice", "wq.writeback_strict", "kernel.task_delayacct",
    "thp.shmem_16k", "thp.shmem_32k", "thp.shmem_128k", "thp.shmem_256k", "thp.shmem_512k", "thp.shmem_1m",
    "disk.bdi_strict_limit", "disk.bdi_max_ratio", "nvme.sgl_threshold",
    "cpu.umwait_c02", "cpu.umwait_max_time", "cpu.intel_c1_demotion",
    "cpu.ondemand_up_threshold", "cpu.ondemand_sampling_us", "cpu.ondemand_down_factor", "cpu.ondemand_io_busy",
    "cpu.conservative_up_threshold", "cpu.conservative_down_threshold", "cpu.conservative_freq_step",
    "kernel.rcu_first_fqs", "kernel.rcu_next_fqs", "kernel.rcu_wake_from_gp",
    "fs.ext4_inode_readahead", "fs.ext4_stream_req", "fs.ext4_group_prealloc", "fs.f2fs_ram_thresh",
];

/// Rows the calibration never tests: autotune has only the estimate for them.
pub fn hand_only(key: &str) -> bool { !MEASURED.contains(&key) && EFFECTS.iter().any(|e| e.key == key) }

pub(crate) const fn mv(dir: Dir, to: &'static str, fx: [i8; 6]) -> Move { Move { dir, to, fx } }
const fn e(key: &'static str, stock: Option<&'static str>, moves: &'static [Move], off: Option<(&'static str, &'static str)>, advise: bool) -> Effect {
    Effect { key, stock, moves, off, advise, evidence: None }
}

use Dir::{Down, Off, On, To, Up};

//                                                       latency, throughput, power, footprint, stability, storage
pub const EFFECTS: &[Effect] = &[
    e("net.rmem_default", Some("212992"), &[mv(Up, "1048576", [0, 1, 0, -1, 1, 0]), mv(Down, "65536", [0, -1, 0, 1, -1, 0])],
      None, true),
    e("net.wmem_default", Some("212992"), &[mv(Up, "1048576", [0, 1, 0, -1, 0, 0]), mv(Down, "65536", [0, -1, 0, 1, 0, 0])],
      None, true),
    e("net.optmem_max", Some("131072"), &[mv(Up, "524288", [0, 1, 0, -1, 0, 0]), mv(Down, "20480", [0, -1, 0, 1, 0, 0])],
      None, false),
    e("net.high_order_alloc_disable", Some("0"), &[mv(On, "1", [0, -1, 0, 1, 0, 0])],
      Some(("0", "Packets use 32 KB blocks again: less work per byte, but large free blocks are needed.")), true),
    e("net.mem_pcpu_rsv", Some("256"), &[mv(Up, "1024", [0, 1, 0, -1, 0, 0]), mv(Down, "64", [0, -1, 0, 1, 0, 0])],
      None, true),
    e("net.netdev_tstamp_prequeue", Some("1"), &[mv(Off, "0", [-1, 1, 0, 0, 0, 0])],
      Some(("0", "Time is taken after spreading: a busy receiving CPU gets relief, time stamps get later.")), false),
    e("net.txrehash", Some("1"), &[mv(Off, "0", [0, 0, 0, 0, -1, 0])],
      Some(("0", "A stalled connection stays on the same network path.")), false),
    e("net.txq_reselection_ms", Some("1000"), &[mv(Up, "5000", [0, -1, 0, 0, 1, 0]), mv(Down, "100", [0, 1, 0, 0, -1, 0]), mv(Off, "0", [0, -1, 0, 0, 0, 0])],
      Some(("0", "A busy flow does not change its queue again.")), false),
    e("net.qdisc_max_burst", Some("1000"), &[mv(Up, "4000", [-1, 1, 0, -1, 0, 0]), mv(Down, "250", [1, -1, 0, 0, 0, 0])],
      None, false),
    e("net.udp_rmem_min", Some("4096"), &[mv(Up, "16384", [0, 0, 0, -1, 1, 0])],
      None, false),
    e("net.unix_max_dgram_qlen", Some("10"), &[mv(Up, "512", [1, 1, 0, -1, 0, 0]), mv(Down, "5", [-1, -1, 0, 0, 0, 0])],
      None, true),
    e("net.bql_limit_max", Some("1879048192"), &[mv(Down, "100000", [1, -1, 0, 0, 0, 0])],
      None, false),
    e("net.bridge_nf_iptables", Some("1"), &[mv(Off, "0", [0, 1, 1, 0, -2, 0])],
      Some(("0", "Bridged packets skip the firewall. Faster, but Docker and Kubernetes network rules can stop working.")), false),
    e("net.somaxconn", Some("4096"), &[mv(Up, "16384", [0, 0, 0, -1, 1, 0]), mv(Down, "1024", [0, 0, 0, 1, -1, 0])],
      None, false),
    e("net.tcp_max_syn_backlog", None, &[mv(Up, "8192", [0, 0, 0, -1, 1, 0]), mv(Down, "256", [0, 0, 0, 1, -1, 0])],
      None, false),
    e("net.tcp_synack_retries", Some("5"), &[mv(Down, "2", [0, 0, 0, 1, -1, 0]), mv(Up, "7", [0, 0, 0, -1, 1, 0])],
      None, false),
    e("net.tcp_timestamps", Some("1"), &[mv(Off, "0", [-1, 0, 0, 0, -2, 0])],
      Some(("0", "12 bytes per packet are saved, but delay is measured poorly and very fast links can mix up old packets.")), true),
    e("net.tcp_sack", Some("1"), &[mv(Off, "0", [-2, -2, 0, 0, 0, 0])],
      Some(("0", "After a loss much more is sent again; Wi-Fi and mobile links suffer most.")), true),
    e("net.tcp_dsack", Some("1"), &[mv(Off, "0", [0, -1, 0, 0, 0, 0])],
      Some(("0", "The sender no longer notices needless repeats and stays slower after them.")), true),
    e("net.tcp_early_retrans", Some("3"), &[mv(Off, "0", [-2, 0, 0, 0, 0, 0])],
      Some(("0", "A lost last packet costs a full timeout, 200 ms or more.")), true),
    e("net.tcp_recovery", Some("1"), &[mv(To, "3", [1, -1, 0, 0, 0, 0]), mv(To, "5", [-1, 1, 0, 0, 0, 0])],
      None, true),
    e("net.tcp_frto", Some("2"), &[mv(Off, "0", [0, -1, 0, 0, 0, 0])],
      Some(("0", "Speed drops after every timeout, also when nothing was lost; Wi-Fi feels it most.")), true),
    e("net.tcp_thin_linear_timeouts", Some("0"), &[mv(On, "1", [1, 0, 0, 0, 0, 0])],
      Some(("0", "Every further attempt waits twice as long, also for small streams.")), true),
    e("net.tcp_syn_linear_timeouts", Some("4"), &[mv(Up, "6", [1, 0, 0, 0, 0, 0]), mv(Down, "2", [-1, 0, 0, 0, 0, 0]), mv(Off, "0", [-1, 0, 0, 0, 0, 0])],
      Some(("0", "The wait doubles from the first attempt on.")), true),
    e("net.tcp_syn_retries", Some("6"), &[mv(Down, "3", [1, 0, 0, 0, -1, 0]), mv(Up, "8", [-1, 0, 0, 0, 1, 0])],
      None, true),
    e("net.tcp_retries2", Some("15"), &[mv(Down, "8", [1, 0, 0, 0, -1, 0]), mv(Up, "20", [-1, 0, 0, 0, 1, 0])],
      None, true),
    e("net.tcp_rto_max_ms", Some("120000"), &[mv(Down, "10000", [1, 0, -1, 0, 0, 0])],
      None, true),
    e("net.tcp_reordering", Some("3"), &[mv(Up, "10", [-1, 1, 0, 0, 0, 0])],
      None, false),
    e("net.tcp_max_reordering", Some("300"), &[mv(Up, "1000", [-1, 1, 0, 0, 0, 0]), mv(Down, "100", [1, -1, 0, 0, 0, 0])],
      None, false),
    e("net.tcp_min_rtt_wlen", Some("300"), &[mv(Down, "60", [1, -1, 0, 0, 0, 0]), mv(Up, "600", [-1, 1, 0, 0, 0, 0]), mv(Off, "0", [0, -1, 0, 0, -1, 0])],
      Some(("0", "Every sample counts as the lowest one, so loss detection becomes jumpy.")), false),
    e("net.tcp_shrink_window", Some("0"), &[mv(On, "1", [0, 0, 0, 1, -1, 0])],
      Some(("0", "Promised space is kept, as the standard asks.")), false),
    e("net.tcp_no_metrics_save", Some("0"), &[mv(On, "1", [0, -1, 0, 0, 1, 0])],
      Some(("0", "New connections start with the delay and limits remembered from the last one.")), false),
    e("net.tcp_no_ssthresh_metrics_save", Some("1"), &[mv(Off, "0", [0, -1, 0, 0, 0, 0])],
      Some(("0", "One bad connection can make the next ones to that address start slowly.")), true),
    e("net.tcp_tw_reuse", Some("2"), &[mv(To, "1", [0, 0, 0, 1, -1, 0]), mv(Off, "0", [0, 0, 0, -1, 1, 0])],
      Some(("0", "A closed port always waits a minute; programs with very many short connections can run out of ports.")), false),
    e("net.tcp_retrans_collapse", Some("1"), &[mv(Off, "0", [0, -1, 0, 0, 0, 0])],
      Some(("0", "Small packets are repeated one by one.")), true),
    e("net.tcp_fastopen_blackhole_s", Some("0"), &[mv(Up, "3600", [-1, 0, 0, 0, 1, 0])],
      Some(("0", "Fast Open is not paused; on a network that blocks it each connection start is slow.")), false),
    e("net.tcp_ecn_fallback", Some("1"), &[mv(Off, "0", [0, 0, 0, 0, -2, 0])],
      Some(("0", "On a network that blocks ECN connections fail instead of falling back.")), false),
    e("net.tcp_base_mss", Some("1024"), &[mv(Up, "1220", [0, 1, 0, 0, -1, 0]), mv(Down, "512", [0, -1, 0, 0, 1, 0])],
      None, false),
    e("net.tcp_probe_interval", Some("600"), &[mv(Down, "120", [0, 1, 0, 0, -1, 0]), mv(Up, "3600", [0, -1, 0, 0, 1, 0])],
      None, false),
    e("net.ip_early_demux", Some("1"), &[mv(Off, "0", [-1, -1, -1, 0, 0, 0])],
      Some(("0", "Every packet needs a route lookup. Only a machine that mostly forwards packets gains.")), false),
    e("net.tcp_early_demux", Some("1"), &[mv(Off, "0", [0, -1, -1, 0, 0, 0])],
      Some(("0", "TCP packets need a route lookup each.")), false),
    e("net.udp_early_demux", Some("1"), &[mv(Off, "0", [-1, 0, -1, 0, 0, 0])],
      Some(("0", "UDP packets of connected sockets, such as games and QUIC, need a route lookup each.")), false),
    e("net.cubic_hystart", Some("1"), &[mv(Off, "0", [-2, 0, 0, 0, 0, 0])],
      Some(("0", "The start runs until packets are lost: more queueing for everyone, hardly more speed.")), true),
    e("net.cubic_fast_convergence", Some("1"), &[mv(Off, "0", [-1, 1, 0, 0, 0, 0])],
      Some(("0", "One long download holds its share longer, others wait.")), true),
    e("net.cubic_tcp_friendliness", Some("1"), &[mv(Off, "0", [0, -1, 0, 0, 0, 0])],
      Some(("0", "On short lines a transfer recovers more slowly after a loss.")), true),
    e("conntrack.acct", Some("0"), &[mv(On, "1", [0, -1, 0, -1, 0, 0])],
      Some(("0", "No counters; tools that show traffic per connection stay empty.")), true),
    e("conntrack.timestamp", Some("0"), &[mv(On, "1", [0, -1, 0, -1, 0, 0])],
      Some(("0", "Start and end times are not stored.")), true),
    e("conntrack.events", Some("2"), &[mv(Off, "0", [0, 1, 0, 0, -1, 0]), mv(To, "1", [0, -1, 0, -1, 0, 0])],
      Some(("0", "Programs that follow connections, such as conntrackd, see nothing.")), true),
    e("conntrack.checksum", Some("1"), &[mv(Off, "0", [0, 1, 0, 0, -1, 0])],
      Some(("0", "Damaged packets can enter the table. Little is saved when the card checks them anyway.")), true),
    e("conntrack.tcp_established_s", Some("432000"), &[mv(Down, "86400", [0, 0, 0, 1, -1, 0]), mv(Up, "864000", [0, 0, 0, -1, 1, 0])],
      None, true),
    e("conntrack.udp_s", Some("30"), &[mv(Up, "60", [0, 0, 0, -1, 1, 0]), mv(Down, "15", [0, 0, 0, 1, -1, 0])],
      None, true),
    e("conntrack.udp_stream_s", Some("120"), &[mv(Up, "300", [0, 0, 0, -1, 1, 0]), mv(Down, "60", [0, 0, 0, 1, -1, 0])],
      None, true),
    e("conntrack.max", None, &[mv(Up, "524288", [0, 0, 0, -1, 1, 0]), mv(Down, "65536", [0, 0, 0, 1, -1, 0])],
      None, true),
    e("net.mac80211_beacon_loss", Some("7"), &[mv(Up, "15", [-1, 0, 0, 0, 1, 0]), mv(Down, "5", [1, 0, 0, 0, -1, 0])],
      None, false),
    e("net.mac80211_probe_wait_ms", Some("500"), &[mv(Up, "1000", [-1, 0, 0, 0, 1, 0]), mv(Down, "250", [1, 0, 0, 0, -1, 0])],
      None, false),
    e("net.mac80211_probe_tries", Some("5"), &[mv(Up, "8", [-1, 0, 0, 0, 1, 0]), mv(Down, "3", [1, 0, 0, 0, -1, 0])],
      None, false),
    e("net.rtw88_no_deep_sleep", Some("0"), &[mv(On, "1", [1, 0, -1, 0, 1, 0])],
      Some(("0", "The card may use its deepest sleep: longer battery life, some units lose the link.")), true),
    e("net.rtw89_no_sleep", Some("0"), &[mv(On, "1", [1, 0, -1, 0, 1, 0])],
      Some(("0", "The card may use low power mode between packets.")), true),
    e("net.iwlwifi_uapsd", Some("3"), &[mv(Off, "0", [-1, 0, 1, 0, -1, 0])],
      Some(("0", "Intel cards may sleep between voice packets; some access points handle it badly.")), true),
    e("net.mwifiex_no_amsdu", Some("0"), &[mv(On, "1", [1, -1, 0, 0, 0, 0])],
      Some(("0", "Small packets are joined into larger frames again.")), true),
    e("kernel.hung_task_timeout_s", Some("120"), &[mv(Up, "300", [0, 0, 1, 0, -1, 0]), mv(Down, "60", [0, 0, -1, 0, 1, 0]), mv(Off, "0", [0, 0, 1, 0, -2, 0])],
      Some(("0", "Stuck tasks are not reported; the Health page loses these findings.")), true),
    e("kernel.hung_task_check_s", Some("0"), &[mv(Up, "60", [0, 0, -1, 0, 1, 0])],
      Some(("0", "The report time is used as the interval.")), true),
    e("kernel.soft_watchdog", Some("1"), &[mv(Off, "0", [1, 0, 1, 0, -2, 0])],
      Some(("0", "A blocked CPU is no longer reported, so the cause of a freeze is harder to find.")), false),
    e("kernel.task_delayacct", Some("0"), &[mv(On, "1", [-1, -1, 0, 0, 0, 0])],
      Some(("0", "Tools such as iotop cannot show the share of time spent waiting.")), true),
    e("kernel.bpf_stats", Some("0"), &[mv(On, "1", [-1, -1, 0, 0, 0, 0])],
      Some(("0", "No counters; bpftool shows no run time.")), true),
    e("kernel.sched_rt_period_us", Some("1000000"), &[mv(Up, "2000000", [-1, 1, 0, 0, -1, 0])],
      None, false),
    e("kernel.rcu_first_fqs", None, &[mv(Up, "10", [-1, 0, 1, -1, 0, 0]), mv(Down, "1", [1, 0, -1, 1, 0, 0])],
      None, true),
    e("kernel.rcu_next_fqs", None, &[mv(Up, "10", [-1, 0, 1, -1, 0, 0]), mv(Down, "1", [1, 0, -1, 1, 0, 0])],
      None, true),
    e("kernel.rcu_wake_from_gp", None, &[mv(On, "1", [1, 0, 0, 0, 0, 0]), mv(Off, "0", [-1, 0, 0, 0, 0, 0])],
      Some(("0", "Waiting tasks are woken one by one through callbacks, which is slower.")), true),
    e("wq.cpu_intensive_us", Some("10000"), &[mv(Down, "5000", [1, -1, 0, 0, 0, 0]), mv(Up, "30000", [-1, 1, 0, 0, 0, 0]), mv(Off, "0", [-1, 0, 0, 0, -1, 0])],
      Some(("0", "A long kernel job blocks the jobs behind it, and is not reported.")), true),
    e("wq.writeback_nice", Some("0"), &[mv(Up, "5", [1, -1, 0, -1, 0, 0]), mv(Down, "-5", [-1, 1, 0, 1, 0, 0])],
      None, true),
    e("wq.writeback_strict", Some("0"), &[mv(On, "1", [0, -1, 1, 0, 0, 0])],
      Some(("0", "The scheduler may move writeback to a free core elsewhere.")), true),
    e("sched.feat_rt_push_ipi", None, &[mv(On, "1", [1, 0, -1, 0, 0, 0]), mv(Off, "0", [-1, 0, 1, 0, 0, 0])],
      Some(("0", "The free CPU takes the busy one's run queue lock itself.")), false),
    e("sched.feat_rt_runtime_share", Some("0"), &[mv(On, "1", [1, 0, 0, 0, -2, 0])],
      Some(("0", "Each CPU keeps its own share, so a runaway real-time task cannot take all of one.")), false),
    e("cpu.umwait_c02", Some("1"), &[mv(Off, "0", [1, 0, -1, 0, 0, 0])],
      Some(("0", "Waiting programs use only the lighter C0.1 state and wake a little sooner.")), true),
    e("cpu.umwait_max_time", Some("100000"), &[mv(Up, "200000", [-1, 0, 1, 0, 0, 0]), mv(Down, "50000", [1, 0, -1, 0, 0, 0]), mv(Off, "0", [0, 0, 1, 0, -1, 0])],
      Some(("0", "0 removes the limit: a program may stay in light sleep until something wakes it.")), true),
    e("cpu.intel_ee", None, &[mv(On, "1", [-1, -1, 1, 0, 0, 0]), mv(Off, "0", [1, 1, -2, 0, 0, 0])],
      Some(("0", "Turbo is used in full whenever temperature and power allow.")), true),
    e("cpu.intel_c1_demotion", None, &[mv(On, "1", [1, 0, -1, 0, 0, 0]), mv(Off, "0", [-1, 0, 1, 0, 0, 0])],
      Some(("0", "The CPU goes into the state the kernel asked for: less power, slower wake-up under many interrupts.")), true),
    e("cpu.acpi_latency_factor", Some("2"), &[mv(Up, "4", [1, 0, -1, 0, 0, 0]), mv(Down, "1", [-1, 0, 1, 0, 0, 0])],
      None, false),
    e("cpu.ondemand_up_threshold", None, &[mv(Down, "60", [1, 1, -2, 0, 0, 0]), mv(Up, "98", [-1, -1, 1, 0, 0, 0])],
      None, true),
    e("cpu.ondemand_sampling_us", None, &[mv(Down, "4000", [1, 0, -1, 0, 0, 0]), mv(Up, "40000", [-1, 0, 1, 0, 0, 0])],
      None, true),
    e("cpu.ondemand_down_factor", Some("1"), &[mv(Up, "10", [1, 1, -1, 0, 0, 0])],
      None, true),
    e("cpu.ondemand_io_busy", None, &[mv(On, "1", [1, 1, -1, 0, 0, 0]), mv(Off, "0", [0, -1, 1, 0, 0, 0])],
      Some(("0", "Waiting for the disk counts as idle, so the clock drops during file work.")), true),
    e("cpu.ondemand_powersave_bias", Some("0"), &[mv(Up, "100", [-1, -1, 1, 0, 0, 0])],
      Some(("0", "The governor uses the clock it calculated.")), true),
    e("cpu.conservative_up_threshold", Some("80"), &[mv(Down, "60", [1, 1, -1, 0, 0, 0]), mv(Up, "95", [-1, -1, 1, 0, 0, 0])],
      None, true),
    e("cpu.conservative_down_threshold", Some("20"), &[mv(Up, "40", [-1, 0, 1, 0, 0, 0]), mv(Down, "10", [1, 0, -1, 0, 0, 0])],
      None, true),
    e("cpu.conservative_freq_step", Some("5"), &[mv(Up, "20", [1, 1, -1, 0, 0, 0]), mv(Down, "3", [-1, 0, 1, 0, 0, 0])],
      None, true),
    e("kvm.halt_poll_ns", Some("200000"), &[mv(Up, "400000", [1, 0, -1, 0, 0, 0]), mv(Down, "50000", [-1, 0, 1, 0, 0, 0]), mv(Off, "0", [-1, -1, 2, 0, 0, 0])],
      Some(("0", "The CPU sleeps at once when a virtual machine is idle: less power, slower answers.")), false),
    e("kvm.halt_poll_grow_start", Some("10000"), &[mv(Up, "50000", [1, 0, -1, 0, 0, 0]), mv(Down, "5000", [-1, 0, 1, 0, 0, 0])],
      None, false),
    e("kvm.halt_poll_shrink", Some("2"), &[mv(Up, "4", [-1, 0, 1, 0, 0, 0]), mv(Off, "0", [-1, 0, 1, 0, 0, 0])],
      Some(("0", "A wait that did not pay off falls back to zero at once.")), false),
    e("kvm.guest_halt_poll_ns", Some("200000"), &[mv(Up, "400000", [1, 0, -1, 0, 0, 0]), mv(Down, "50000", [-1, 0, 1, 0, 0, 0]), mv(Off, "0", [-1, 0, 1, 0, 0, 0])],
      Some(("0", "The virtual machine gives the CPU back at once.")), false),
    e("vm.oom_dump_tasks", Some("1"), &[mv(Off, "0", [1, 0, 0, 0, -1, 0])],
      Some(("0", "The log no longer says what filled the memory; recovery is a little quicker with thousands of tasks.")), true),
    e("vm.vfs_cache_pressure_denom", Some("100"), &[mv(Up, "1000", [1, 0, 0, -2, 0, 0])],
      None, false),
    e("vm.nr_overcommit_hugepages", Some("0"), &[mv(Up, "1024", [0, 1, 0, -1, 0, 0])],
      Some(("0", "Only reserved huge pages can be used.")), false),
    e("vm.nr_hugepages_1g", Some("0"), &[mv(Up, "4", [0, 1, 0, -3, 0, 0])],
      Some(("0", "No memory is set aside.")), false),
    e("vm.hugetlb_optimize_vmemmap", Some("0"), &[mv(On, "1", [0, -1, 0, 1, 0, 0])],
      Some(("0", "Bookkeeping stays in full; reserving and returning huge pages is quicker.")), false),
    e("fs.dentry_negative", Some("0"), &[mv(On, "1", [0, -1, 0, 1, 0, 0])],
      Some(("0", "Deleted names stay cached, which makes asking for them again quick.")), true),
    e("fs.pipe_user_pages_soft", Some("16384"), &[mv(Up, "65536", [0, 1, 0, -1, 0, 0]), mv(Down, "4096", [0, -1, 0, 1, 0, 0]), mv(Off, "0", [0, 1, 0, 0, -1, 0])],
      Some(("0", "0 removes the limit: any program can fill memory with pipes.")), true),
    e("fs.pipe_max_size", Some("1048576"), &[mv(Up, "4194304", [0, 1, 0, -1, 0, 0])],
      None, false),
    e("mm.numa_demotion", Some("0"), &[mv(On, "1", [-1, 1, 0, 1, 0, 0])],
      Some(("0", "Cold pages are swapped out or dropped although slower memory is free.")), true),
    e("mm.weighted_interleave_auto", Some("1"), &[mv(Off, "0", [0, -1, 0, 0, 0, 0])],
      Some(("0", "The weights stay as they are and no longer follow the measured speed.")), false),
    e("thp.shmem_16k", Some("never"), &[mv(To, "within_size", [0, 1, 0, -1, 0, 0]), mv(To, "advise", [0, 1, 0, 0, 0, 0])],
      Some(("never", "Shared memory uses 4 KB pages at this size.")), true),
    e("thp.shmem_32k", Some("never"), &[mv(To, "within_size", [0, 1, 0, -1, 0, 0]), mv(To, "advise", [0, 1, 0, 0, 0, 0])],
      Some(("never", "Shared memory uses smaller pages.")), true),
    e("thp.shmem_128k", Some("never"), &[mv(To, "within_size", [0, 1, 0, -1, 0, 0]), mv(To, "advise", [0, 1, 0, 0, 0, 0])],
      Some(("never", "Shared memory uses smaller pages.")), true),
    e("thp.shmem_256k", Some("never"), &[mv(To, "within_size", [0, 1, 0, -1, 0, 0]), mv(To, "advise", [0, 1, 0, 0, 0, 0])],
      Some(("never", "Shared memory uses smaller pages.")), true),
    e("thp.shmem_512k", Some("never"), &[mv(To, "within_size", [0, 1, 0, -2, 0, 0]), mv(To, "advise", [0, 1, 0, -1, 0, 0])],
      Some(("never", "Shared memory uses smaller pages.")), true),
    e("thp.shmem_1m", Some("never"), &[mv(To, "within_size", [0, 1, 0, -2, 0, 0]), mv(To, "advise", [0, 1, 0, -1, 0, 0])],
      Some(("never", "Shared memory uses smaller pages.")), true),
    e("mm.ksm_max_page_sharing", Some("256"), &[mv(Up, "1024", [-1, 0, 0, 1, 0, 0]), mv(Down, "64", [1, 0, 0, -1, 0, 0])],
      None, false),
    e("mm.ksm_merge_across_nodes", Some("1"), &[mv(Off, "0", [0, 1, 0, -1, 0, 0])],
      Some(("0", "Pages stay on the node of their program: quicker access, less memory saved.")), false),
    e("mm.ksm_chain_prune_ms", Some("2000"), &[mv(Up, "10000", [0, 0, 1, -1, 0, 0]), mv(Down, "500", [0, 0, -1, 1, 0, 0])],
      None, false),
    e("mm.ksm_advisor_max_cpu", Some("70"), &[mv(Down, "20", [1, 0, 1, -1, 0, 0]), mv(Up, "90", [0, 0, -1, 1, 0, 0])],
      None, false),
    e("mm.ksm_advisor_target_s", Some("200"), &[mv(Up, "600", [0, 0, 1, -1, 0, 0]), mv(Down, "60", [0, 0, -2, 1, 0, 0])],
      None, false),
    e("mm.ksm_advisor_min_pages", Some("500"), &[mv(Up, "2000", [0, 0, -1, 1, 0, 0]), mv(Down, "100", [0, 0, 1, -1, 0, 0])],
      None, false),
    e("mm.ksm_advisor_max_pages", Some("30000"), &[mv(Up, "60000", [0, 0, -1, 1, 0, 0]), mv(Down, "5000", [1, 0, 1, -1, 0, 0])],
      None, false),
    e("damon.reclaim_min_age_us", Some("120000000"), &[mv(Up, "600000000", [1, 0, 0, -1, 0, 0]), mv(Down, "30000000", [-1, 0, 0, 1, 0, 0])],
      None, false),
    e("damon.reclaim_quota_bytes", Some("134217728"), &[mv(Up, "536870912", [-1, 0, 0, 1, 0, 0]), mv(Down, "33554432", [1, 0, 0, -1, 0, 0]), mv(Off, "0", [-2, 0, 0, 1, 0, 0])],
      Some(("0", "0 removes the size limit; only the time limit remains.")), false),
    e("damon.reclaim_quota_ms", Some("10"), &[mv(Up, "50", [-1, 0, -1, 1, 0, 0]), mv(Down, "5", [0, 0, 1, -1, 0, 0]), mv(Off, "0", [-1, 0, -2, 1, 0, 0])],
      Some(("0", "0 removes the time limit; only the size limit remains.")), false),
    e("damon.reclaim_skip_anon", Some("0"), &[mv(On, "1", [1, 0, 0, -1, 0, 0])],
      Some(("0", "Cold program memory is swapped out too.")), false),
    e("damon.reclaim_start_free", Some("400"), &[mv(Up, "500", [-1, 0, -1, 1, 0, 0]), mv(Down, "250", [1, 0, 1, -1, 0, 0])],
      None, false),
    e("mm.damon_lru_sort", Some("0"), &[mv(On, "1", [1, 1, -1, 0, 0, 0])],
      Some(("0", "The kernel sorts pages only when memory is already short.")), false),
    e("damon.lru_hot_permille", Some("500"), &[mv(Up, "700", [-1, 0, 0, 1, 0, 0]), mv(Down, "200", [1, 0, 0, -1, 0, 0])],
      None, true),
    e("damon.lru_cold_age_us", Some("120000000"), &[mv(Up, "600000000", [1, 0, 0, -1, 0, 0]), mv(Down, "30000000", [-1, 0, 0, 1, 0, 0])],
      None, true),
    e("damon.lru_quota_ms", Some("10"), &[mv(Up, "50", [0, 1, -1, 0, 0, 0]), mv(Down, "5", [0, -1, 1, 0, 0, 0]), mv(Off, "0", [-1, 0, -2, 0, 0, 0])],
      Some(("0", "0 removes the time limit.")), true),
    e("zram.writeback_batch", Some("32"), &[mv(Up, "128", [0, 1, 0, -1, 0, 0]), mv(Down, "8", [0, -1, 0, 1, 0, 0])],
      None, false),
    e("zram.writeback_limit_on", Some("0"), &[mv(On, "1", [0, 0, 0, -1, 0, 2])],
      Some(("0", "Nothing limits how much zram writes to the disk.")), false),
    e("disk.bdi_strict_limit", Some("0"), &[mv(On, "1", [1, -1, 0, 1, 0, 0])],
      Some(("0", "A slow disk may use the whole allowance and make other programs wait.")), true),
    e("disk.bdi_max_ratio", Some("100"), &[mv(Down, "25", [1, -1, 0, 1, 0, 0])],
      None, false),
    e("disk.dl_front_merges", Some("1"), &[mv(Off, "0", [1, -1, 0, 0, 0, 0])],
      Some(("0", "The check is skipped; only patterns that write backwards lose.")), true),
    e("disk.dl_prio_aging_ms", Some("10000"), &[mv(Down, "2000", [-1, 0, 0, 0, 1, 0]), mv(Up, "30000", [1, 0, 0, 0, -1, 0])],
      None, true),
    e("disk.bfq_back_seek_max", Some("16384"), &[mv(Up, "65536", [-1, 1, 0, 0, 0, 0]), mv(Off, "0", [1, -1, 0, 0, 0, 0])],
      Some(("0", "The head only moves forward.")), false),
    e("disk.bfq_back_seek_penalty", Some("2"), &[mv(Down, "1", [-1, 1, 0, 0, 0, 0]), mv(Up, "4", [1, -1, 0, 0, 0, 0])],
      None, false),
    e("disk.bfq_fifo_sync_ms", Some("125"), &[mv(Down, "60", [1, -1, 0, 0, 0, 0]), mv(Up, "250", [-1, 1, 0, 0, 0, 0])],
      None, true),
    e("disk.bfq_fifo_async_ms", Some("250"), &[mv(Up, "1000", [1, 0, 0, -1, 0, 0]), mv(Down, "125", [-1, 0, 0, 1, 0, 0])],
      None, true),
    e("disk.bfq_timeout_sync_ms", None, &[mv(Down, "60", [1, -1, 0, 0, 0, 0]), mv(Up, "250", [-1, 1, 0, 0, 0, 0])],
      None, true),
    e("disk.bfq_max_budget", Some("0"), &[mv(To, "32768", [-1, 1, 0, 0, 0, 0]), mv(To, "4096", [1, -1, 0, 0, 0, 0])],
      Some(("0", "BFQ picks the size from the speed of the disk.")), true),
    e("disk.bfq_strict", Some("0"), &[mv(On, "1", [1, -3, 0, 0, 0, 0])],
      Some(("0", "BFQ relaxes its rules when that brings more speed.")), true),
    e("disk.iostats_passthrough", Some("0"), &[mv(On, "1", [0, -1, 0, 0, 0, 0])],
      Some(("0", "Direct commands do not show up in iostat.")), true),
    e("disk.sata_queue_depth", None, &[mv(Down, "8", [1, -1, 0, 0, 0, 0]), mv(Off, "1", [-1, -2, 0, 0, 1, 0])],
      Some(("1", "1 switches command queuing (NCQ) off. It works around drives with faulty firmware.")), false),
    e("disk.sata_ramp_up_ms", Some("120000"), &[mv(Down, "30000", [0, 1, 0, 0, -1, 0]), mv(Up, "300000", [0, -1, 0, 0, 1, 0])],
      None, false),
    e("disk.scsi_eh_timeout_s", Some("10"), &[mv(Down, "5", [1, 0, 0, 0, -1, 0]), mv(Up, "30", [-1, 0, 0, 0, 1, 0])],
      None, false),
    e("disk.sata_ncq_prio", Some("0"), &[mv(On, "1", [1, -1, 0, 0, 0, 0])],
      Some(("0", "The drive treats all requests alike.")), false),
    e("disk.sata_devslp_ms", Some("1000"), &[mv(Down, "200", [-1, 0, 1, 0, 0, 0]), mv(Up, "5000", [1, 0, -1, 0, 0, 0])],
      None, false),
    e("nvme.apst_primary_ms", Some("100"), &[mv(Down, "50", [-1, 0, 1, 0, 0, 0]), mv(Up, "500", [1, 0, -1, 0, 0, 0])],
      None, true),
    e("nvme.apst_primary_tol_us", Some("15000"), &[mv(Down, "5000", [1, 0, -1, 0, 0, 0]), mv(Up, "30000", [-1, 0, 1, 0, 0, 0]), mv(Off, "0", [1, 0, -1, 0, 0, 0])],
      Some(("0", "The older sleep table is used: the drive waits 50 times the wake-up time of a state before it enters it.")), true),
    e("nvme.apst_secondary_ms", Some("2000"), &[mv(Down, "500", [-1, 0, 1, 0, 0, 0]), mv(Up, "10000", [1, 0, -1, 0, 0, 0])],
      None, true),
    e("nvme.apst_secondary_tol_us", Some("100000"), &[mv(Down, "25000", [1, 0, -1, 0, 0, 0]), mv(Off, "0", [1, 0, -2, 0, 0, 0])],
      Some(("0", "The deepest sleep state is not used. It works around drives that vanish after idling.")), true),
    e("nvme.poll_queues", Some("0"), &[mv(Up, "2", [1, 0, -2, 0, 0, 0])],
      Some(("0", "All queues use interrupts; polled requests are handled like normal ones.")), false),
    e("nvme.write_queues", Some("0"), &[mv(Up, "4", [1, -1, 0, 0, 0, 0])],
      Some(("0", "Reads and writes share the queues.")), false),
    e("nvme.sgl_threshold", Some("32768"), &[mv(Down, "8192", [0, 1, 0, 0, -1, 0]), mv(Off, "0", [0, -1, 0, 0, 1, 0])],
      Some(("0", "Requests are always described page by page, which every drive supports.")), false),
    e("nvme.iopolicy", Some("numa"), &[mv(To, "round-robin", [-1, 1, 0, 0, 0, 0]), mv(To, "queue-depth", [1, 1, 0, 0, 0, 0])],
      None, false),
    e("raid.stripe_cache", Some("256"), &[mv(Up, "4096", [0, 1, 0, -1, 0, 0]), mv(Down, "128", [0, -1, 0, 1, 0, 0])],
      None, false),
    e("raid.group_threads", Some("0"), &[mv(Up, "4", [0, 2, -1, 0, 0, 0])],
      Some(("0", "One thread does all the work, which limits fast SSD arrays.")), false),
    e("raid.preread_bypass", Some("1"), &[mv(Up, "8", [-1, 1, 0, 0, 0, 0]), mv(Off, "0", [-1, 1, 0, 0, 0, 0])],
      Some(("0", "0 lets full stripes always go first.")), false),
    e("raid.skip_copy", Some("0"), &[mv(On, "1", [0, 1, 1, 0, -1, 0])],
      Some(("0", "Each page is copied first, so changes during the write cannot hurt.")), false),
    e("raid.sync_min_kbps", Some("1000"), &[mv(Up, "50000", [-1, -1, 0, 0, 1, 0])],
      None, false),
    e("raid.sync_max_kbps", Some("200000"), &[mv(Up, "1000000", [-1, 0, 0, 0, 1, 0]), mv(Down, "50000", [1, 0, 0, 0, -1, 0])],
      None, false),
    e("crypt.max_read", Some("0"), &[mv(Up, "1048576", [-1, -2, 0, 0, 0, 0]), mv(To, "65536", [1, -1, 0, 0, 0, 0])],
      Some(("0", "The built-in limit of 128 KB is used.")), false),
    e("crypt.max_write", Some("0"), &[mv(Up, "1048576", [-1, -2, 0, 0, 0, 0]), mv(To, "65536", [1, -1, 0, 0, 0, 0])],
      Some(("0", "The built-in limit of 128 KB is used.")), false),
    e("fs.ext4_inode_readahead", Some("32"), &[mv(Up, "128", [0, 1, 0, -1, 0, 0]), mv(Down, "8", [0, -1, 0, 1, 0, 0]), mv(Off, "0", [0, -2, 0, 1, 0, 0])],
      Some(("0", "Only the block asked for is read; listing big folders gets slow, most of all on a hard disk.")), true),
    e("fs.ext4_stream_req", Some("16"), &[mv(Up, "64", [0, 1, 0, 0, 0, -1]), mv(Down, "4", [0, -1, 0, 0, 0, 1])],
      None, true),
    e("fs.ext4_group_prealloc", Some("512"), &[mv(Up, "2048", [0, 1, 0, 0, 0, -1]), mv(Down, "128", [0, -1, 0, 0, 0, 1])],
      None, true),
    e("fs.ext4_max_to_scan", Some("200"), &[mv(Down, "50", [1, -1, 0, 0, 0, 0]), mv(Up, "1000", [-1, 1, 0, 0, 0, 0])],
      None, true),
    e("fs.ext4_min_to_scan", Some("10"), &[mv(Up, "50", [-1, 1, 0, 0, 0, 0]), mv(Down, "2", [1, -1, 0, 0, 0, 0])],
      None, true),
    e("fs.ext4_linear_groups", Some("4"), &[mv(Up, "16", [-1, 1, 0, 0, 0, 0]), mv(Off, "0", [1, -1, 0, 0, 0, 0])],
      Some(("0", "ext4 jumps to the best group at once, which costs long head movements on a hard disk.")), false),
    e("fs.ext4_prefetch", None, &[mv(Up, "128", [1, 0, 0, -1, 0, 0]), mv(Off, "0", [-1, 0, 0, 0, 0, 0])],
      Some(("0", "The first large writes after mounting wait for each map.")), true),
    e("fs.ext4_zeroout_kb", Some("32"), &[mv(Up, "128", [-1, 1, 0, 0, 0, -1]), mv(Off, "0", [0, -1, 0, 0, 0, 1])],
      Some(("0", "Gaps are never filled; files written at random places get longer maps.")), true),
    e("fs.ext4_sb_update_s", Some("3600"), &[mv(Up, "86400", [0, 0, 1, 0, 0, 1])],
      None, true),
    e("fs.xfs_syncd_cs", Some("3000"), &[mv(Up, "12000", [0, 0, 1, 0, -1, 1]), mv(Down, "1000", [0, 0, -1, 0, 1, 0])],
      None, true),
    e("fs.xfs_prealloc_s", Some("300"), &[mv(Up, "1800", [0, 1, 0, 0, 0, 0]), mv(Down, "60", [0, -1, 0, 0, 0, 0])],
      None, true),
    e("fs.btrfs_reclaim_pct", Some("0"), &[mv(Up, "30", [0, 0, -1, 0, 1, -2])],
      Some(("0", "Half-empty areas stay until a manual balance.")), false),
    e("fs.btrfs_dynamic_reclaim", Some("0"), &[mv(On, "1", [0, 0, 0, 0, 2, -1])],
      Some(("0", "btrfs does not tidy by itself; a volume can report full too early.")), true),
    e("fs.btrfs_periodic_reclaim", Some("0"), &[mv(On, "1", [1, 0, 0, 0, 0, -1])],
      Some(("0", "Tidying starts only when enough data is deleted.")), true),
    e("fs.btrfs_read_policy", Some("pid"), &[mv(To, "round-robin", [-1, 1, 0, 0, 0, 0])],
      None, false),
    e("fs.btrfs_scrub_max", Some("0"), &[mv(To, "209715200", [1, 0, 0, 0, -1, 0])],
      Some(("0", "A scrub reads as fast as it can.")), false),
    e("fs.f2fs_ram_thresh", Some("1"), &[mv(Up, "4", [1, 1, 0, -1, 0, 0])],
      None, true),
    e("fs.f2fs_dirty_nats", Some("10"), &[mv(Up, "20", [0, 1, 0, 0, -1, 1]), mv(Down, "5", [0, 0, 0, 0, 1, -1])],
      None, true),
    e("fs.f2fs_min_fsync", Some("8"), &[mv(Up, "32", [1, -1, 0, 0, 0, 0]), mv(Down, "2", [-1, 1, 0, 0, 0, 0])],
      None, true),
    e("fs.f2fs_victim_search", Some("4096"), &[mv(Up, "16384", [-1, 0, 0, 0, 0, 1]), mv(Down, "1024", [1, 0, 0, 0, 0, -1])],
      None, true),
    e("fs.f2fs_idle_s", Some("5"), &[mv(Up, "15", [1, 0, 0, 0, -1, 0]), mv(Down, "2", [-1, 0, 0, 0, 1, 0])],
      None, true),
    e("fs.f2fs_no_gc_sleep_ms", Some("300000"), &[mv(Up, "900000", [0, 0, 1, 0, -1, 0]), mv(Down, "60000", [0, 0, -1, 0, 1, 0])],
      None, true),
    e("fs.f2fs_discard_batch", Some("8"), &[mv(Up, "32", [-1, 1, 0, 0, 0, 0]), mv(Down, "4", [1, -1, 0, 0, 0, 0])],
      None, true),
    e("fs.f2fs_discard_gran", Some("16"), &[mv(Up, "64", [1, 0, 0, 0, 0, -1]), mv(Down, "1", [-1, 0, 0, 0, 0, 1])],
      None, true),
    e("fs.f2fs_discard_io_aware", Some("1"), &[mv(Off, "0", [-1, 0, 0, 0, 0, 1])],
      Some(("0", "Discards go out also while programs use the disk.")), true),
    e("fs.f2fs_discard_min_ms", Some("50"), &[mv(Up, "200", [1, 0, 0, 0, 0, -1]), mv(Down, "20", [-1, 0, 0, 0, 0, 1])],
      None, true),
    e("fs.f2fs_discard_mid_ms", Some("500"), &[mv(Up, "2000", [1, 0, 1, 0, 0, -1]), mv(Down, "200", [-1, 0, 0, 0, 0, 1])],
      None, true),
    e("fs.f2fs_discard_max_ms", Some("60000"), &[mv(Up, "300000", [0, 0, 1, 0, 0, -1]), mv(Down, "20000", [0, 0, -1, 0, 0, 1])],
      None, true),
    e("fs.f2fs_discard_urgent", Some("80"), &[mv(Up, "90", [1, 0, 0, 0, 0, -1]), mv(Down, "60", [-1, 0, 0, 0, 0, 1])],
      None, true),
    e("fs.f2fs_umount_discard_s", Some("5"), &[mv(Down, "1", [1, 0, 0, 0, 0, -1]), mv(Up, "15", [-1, 0, 0, 0, 0, 1])],
      None, true),
    e("fs.f2fs_seq_ra", Some("2"), &[mv(Up, "8", [0, 1, 0, -1, 0, 0])],
      None, false),
    e("fs.f2fs_wb_dirty", Some("8192"), &[mv(Up, "32768", [0, 1, 0, -1, -1, 0]), mv(Down, "2048", [0, -1, 0, 1, 1, 0]), mv(Off, "0", [0, 0, 0, -1, -1, 0])],
      Some(("0", "The number of pages no longer starts a write, only the interval does.")), true),
    e("fuse.max_bgreq", None, &[mv(Up, "4096", [0, 1, 0, -1, 0, 0]), mv(Down, "64", [0, -1, 0, 1, 0, 0])],
      None, false),
    e("fuse.congestion", None, &[mv(Up, "3072", [0, 1, 0, -1, 0, 0]), mv(Down, "48", [1, -1, 0, 1, 0, 0])],
      None, false),
    e("fuse.uring", Some("0"), &[mv(On, "1", [1, 1, 0, 0, -1, 0])],
      Some(("0", "FUSE programs use the older /dev/fuse way.")), false),
    e("smb.dir_cache_s", Some("30"), &[mv(Up, "120", [1, 0, 0, -1, 0, 0]), mv(Down, "10", [-1, 0, 0, 1, 0, 0]), mv(Off, "0", [-2, 0, 0, 1, 0, 0])],
      Some(("0", "Every folder listing asks the server again.")), false),
    e("smb.oplocks", Some("1"), &[mv(Off, "0", [-2, -2, 0, 0, 1, 0])],
      Some(("0", "Every read and write goes to the server; helps programs that several people write to at once.")), false),
    e("nfs.congestion_kb", None, &[mv(Up, "262144", [-1, 1, 0, -1, 0, 0]), mv(Down, "32768", [1, -1, 0, 0, 0, 0])],
      None, false),
    e("nfs.max_slots", Some("64"), &[mv(Up, "180", [0, 1, 0, -1, 0, 0]), mv(Down, "16", [0, -1, 0, 1, 0, 0])],
      None, false),
    e("nfs.delegations", Some("5000"), &[mv(Up, "20000", [1, 1, 0, -1, 0, 0]), mv(Down, "1000", [-1, 0, 0, 1, 0, 0])],
      None, false),
    e("sunrpc.tcp_max_slots", Some("65536"), &[mv(Down, "128", [1, -1, 0, 0, 1, 0])],
      None, false),
    e("usb.lpm_u1_u2", Some("u1_u2"), &[mv(To, "u1", [1, 0, -1, 0, 0, 0]), mv(Off, "0", [1, 0, -1, 0, 1, 0])],
      Some(("0", "USB 3 links stay awake. It works around disks and docks that drop out.")), true),
    e("usb.mouse_poll_ms", Some("0"), &[mv(To, "1", [1, 0, -1, 0, 0, 0]), mv(To, "8", [-1, 0, 1, 0, 0, 0])],
      Some(("0", "The interval the mouse itself asks for is used.")), true),
    e("usb.joystick_poll_ms", Some("0"), &[mv(To, "1", [1, 0, -1, 0, 0, 0]), mv(To, "8", [-1, 0, 1, 0, 0, 0])],
      Some(("0", "The interval the controller itself asks for is used.")), true),
    e("usb.keyboard_poll_ms", Some("0"), &[mv(To, "1", [1, 0, -1, 0, 0, 0]), mv(To, "8", [-1, 0, 1, 0, 0, 0])],
      Some(("0", "The interval the keyboard itself asks for is used.")), true),
    e("usb.usbfs_memory_mb", Some("16"), &[mv(Up, "256", [0, 1, 0, -1, 1, 0]), mv(Off, "0", [0, 1, 0, 0, -1, 0])],
      Some(("0", "0 removes the limit.")), true),
    e("usb.storage_delay_s", Some("1"), &[mv(Up, "5", [-1, 0, 0, 0, 1, 0]), mv(Off, "0", [1, 0, 0, 0, -1, 0])],
      Some(("0", "The disk is used at once; old or slow ones may not answer yet.")), true),
    e("pci.clkpm", None, &[mv(Off, "0", [1, 0, -1, 0, 1, 0])],
      Some(("0", "The clock always runs. It works around cards that drop out after idling.")), true),
    e("gpu.vblank_off_ms", Some("5000"), &[mv(Down, "1000", [0, 0, 1, 0, 0, 0]), mv(Off, "0", [1, 0, -1, 0, 0, 0])],
      Some(("0", "0 keeps the interrupt on all the time.")), false),
    e("gpu.output_poll", Some("1"), &[mv(Off, "0", [1, 0, 1, 0, -1, 0])],
      Some(("0", "Screens on such outputs are found only when you ask. It cures regular short hitches.")), false),
    e("gpu.i915_heartbeat_ms", Some("2500"), &[mv(Up, "10000", [0, 1, 0, 0, -1, 0]), mv(Off, "0", [0, 1, 0, 0, -2, 0])],
      Some(("0", "A hung GPU is found late or never; the screen can freeze.")), false),
    e("gpu.i915_preempt_ms", Some("640"), &[mv(Up, "7500", [-1, 0, 0, 0, 1, 0]), mv(Down, "200", [1, 0, 0, 0, -1, 0]), mv(Off, "0", [-2, 0, 0, 0, 0, 0])],
      Some(("0", "A long job is never pushed aside; the desktop waits for it.")), false),
    e("gpu.i915_timeslice_ms", Some("1"), &[mv(Up, "5", [-1, 1, 0, 0, 0, 0]), mv(Off, "0", [-2, 1, 0, 0, 0, 0])],
      Some(("0", "Programs run one after the other without turns.")), true),
    e("gpu.i915_busywait_ns", Some("8000"), &[mv(Up, "50000", [1, 0, -1, 0, 0, 0]), mv(Off, "0", [-1, 0, 1, 0, 0, 0])],
      Some(("0", "The CPU sleeps at once and is woken by an interrupt.")), true),
    e("gpu.i915_ignore_eff", Some("0"), &[mv(On, "1", [-1, -1, 1, 0, 0, 0])],
      Some(("0", "The clock stays at or above the most efficient point.")), true),
    e("gpu.i915_boost_mhz", None, &[mv(Down, "800", [-2, 0, 1, 0, 0, 0])],
      None, true),
    e("gpu.xe_timeslice_us", Some("1000"), &[mv(Up, "5000", [-1, 1, 0, 0, 0, 0]), mv(Down, "500", [1, -1, 0, 0, 0, 0])],
      None, true),
    e("gpu.xe_preempt_us", Some("640000"), &[mv(Up, "5000000", [-1, 0, 0, 0, 1, 0]), mv(Down, "200000", [1, 0, 0, 0, -1, 0])],
      None, false),
    e("gpu.xe_d3cold_mb", Some("300"), &[mv(Down, "100", [1, 0, -1, 0, 0, 0]), mv(Off, "0", [1, 0, -2, 0, 0, 0])],
      Some(("0", "The card never switches off fully and wakes sooner.")), true),
    e("gpu.amd_smartshift", Some("0"), &[mv(Up, "50", [-1, 1, 0, 0, 0, 0]), mv(Down, "-50", [1, -1, 0, 0, 0, 0])],
      Some(("0", "0 lets the firmware divide the power.")), false),
    e("gpu.amdgpu_moverate", Some("-1"), &[mv(To, "64", [-1, 1, 0, 0, 0, 0])],
      None, false),
    e("bat.cache_ms", Some("1000"), &[mv(Up, "10000", [1, 0, 1, 0, 0, 0]), mv(Off, "0", [-1, 0, -1, 0, 0, 0])],
      Some(("0", "Every program that looks at the battery asks the firmware, which can cause short hitches.")), true),
    e("amd.pmf_metrics_ms", Some("1000"), &[mv(Up, "5000", [-1, 0, 1, 0, 0, 0]), mv(Down, "500", [1, 0, -1, 0, 0, 0])],
      None, true),
    e("amd.pmf_actions_ms", Some("1000"), &[mv(Up, "5000", [-1, 0, 1, 0, 0, 0]), mv(Down, "500", [1, 0, -1, 0, 0, 0])],
      None, true),
    e("snd.acp_power_gating", Some("0"), &[mv(On, "1", [-1, 0, 1, 0, 0, 0])],
      Some(("0", "The chip stays on.")), false),
];

#[cfg(test)]
mod tests {
    use super::*;
    use crate::tune::{self, Kind, Options};

    #[test]
    fn every_effect_belongs_to_a_row_and_its_values_fit() {
        let mut keys: Vec<&str> = EFFECTS.iter().map(|e| e.key).collect();
        keys.sort_unstable();
        keys.dedup();
        assert_eq!(keys.len(), EFFECTS.len());
        for e in EFFECTS {
            let t = tune::find(e.key).unwrap_or_else(|| panic!("{}: no such row", e.key));
            assert!(!e.moves.is_empty(), "{}", e.key);
            let mut values: Vec<&str> = e.moves.iter().map(|m| m.to).chain(e.stock).chain(e.off.map(|o| o.0)).collect();
            values.dedup();
            for v in values {
                // A bracketed list exists only in the running kernel.
                if matches!(t.options, Options::Bracketed) { continue; }
                assert_eq!(tune::validate(t, &json!(v)).as_deref(), Ok(v), "{} {v}", e.key);
            }
            for m in e.moves {
                assert!(m.fx.iter().any(|n| *n != 0) && m.fx.iter().all(|n| (-3..=3).contains(n)), "{} {}", e.key, m.to);
                assert_ne!(Some(m.to), e.stock, "{}: a move to the default", e.key);
                assert!(m.dir != Off || e.off.is_some_and(|o| o.0 == m.to), "{}", e.key);
                if let (Kind::Int { .. }, Some(stock), Up | Down) = (t.kind, e.stock, m.dir) {
                    let (to, stock): (i64, i64) = (m.to.parse().unwrap(), stock.parse().unwrap());
                    assert_eq!(m.dir == Up, to > stock, "{} {to}", e.key);
                }
            }
            if t.kind == Kind::Bool { assert!(e.off.is_some(), "{}: what happens when it is off?", e.key); }
        }
    }

    #[test]
    fn hand_set_rows_are_never_measured() {
        assert_eq!(EFFECTS.len(), 223);
        for k in MEASURED { assert!(EFFECTS.iter().any(|e| e.key == *k), "{k}: no estimate"); }
        assert!(EFFECTS.iter().all(|e| crate::calib::excluded(e.key) != MEASURED.contains(&e.key)));
        // What changes neither speed nor power is on a System tools page, not on Optimize.
        for e in EFFECTS.iter().filter(|e| tune::home(e.key).is_empty()) {
            assert!(e.moves.iter().any(|m| m.fx[..3].iter().any(|n| *n != 0)), "{}", e.key);
        }
        assert!(!hand_only("vm.swappiness"));
    }

    #[test]
    fn plus_is_better_whatever_the_weight() {
        let m = Move { dir: Up, to: "2", fx: [1, 0, -2, 0, 0, 3] };
        assert!((m.utility([1.0, 1.0, 0.5, 1.0, 1.0, 0.2]) - (0.03 - 0.04 + 0.03)).abs() < 1e-9);
        assert_eq!(m.effects_json(), json!({"latency": 1, "power": -2, "storage": 3}));
    }
}
