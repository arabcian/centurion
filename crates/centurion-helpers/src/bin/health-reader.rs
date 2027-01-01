//! health-reader — root-only, read-only kernel-log scan for the Health tab.
//!
//! With kernel.dmesg_restrict=1 the GUI cannot read /dev/kmsg itself. It used
//! to go through tune-profile-helper for that, which asks for the password at
//! security levels 2/3 — at start-up and every five minutes, with the window
//! hidden in the tray. This helper can do exactly one thing: return the
//! *classified* hardware events (NVIDIA Xid, MCE, AER, lockups…) newer than a
//! sequence number, plus the AER counters. The scan never returns raw log lines
//! and writes nothing, so its polkit action is silent for a wheel/sudo admin at the machine
//! session at every level (like the sensor streams).
//!
//! stdin:  {"since": N}          (optional; default 0)
//! stdout: one JSON line, see centurion_helpers::health::scan.
//!
//! stdin:  {"op": "boots"}       Health → Boot history: every boot with how it ended, its events and
//!                               curve states, plus the pstore records of past crashes (root-only
//!                               files; their text is clipped and kernel addresses are scrubbed, the
//!                               same `health::scrub` the Kernel log page applies). Also read-only.
//!                               See centurion_helpers::boothist::build.
//!                               With "summary_only": true, return only the previous boot's status.
//!
//! stdin:  {"op": "sleep_diag"}  Health → Sleep → "Why doesn't the hardware sleep?": fixed sysfs and
//!                               debugfs paths (the PMC counters need root), findings as codes. Read-only.
//!                               See centurion_helpers::sleepdiag::run.
//!
//! stdin:  {"op": "battery_info"} Health → Battery: maker, hardware id and manufacture date from the
//!                               firmware's WMI data block (one query per field through acpi_call; no
//!                               module is loaded from here). See centurion_helpers::legion_wmi::battery_info.
//!
//! stdin:  {"op": "ksnap", "roots": ["/sys/kernel/debug/sched", ..]?, "max_entries": N?}
//!                               Every readable text file below the roots (default: all of /sys, debugfs
//!                               limited to its allowlisted subtrees) as {"p","v","w"} entries: the values
//!                               the GUI cannot read itself because debugfs is root-only. Read-only.
//!                               Requires an unlocked Centurion window when invoked via pkexec.
//!                               See centurion_helpers::ksnap for what is never read.
//!
//! stdin:  {"op": "debugfs_snapshot"}  Optimizations tab: refresh the world-readable copy of the debugfs tunable
//!                               values (/run/centurion/debugfs.json) that the unprivileged describe reads.
//!                               Writes only that root-owned copy; does not mount debugfs.
//!
//! stdin:  {"op": "boot_logo"}   Home → Boot logo: the firmware's logo variables (LBLDESP / LBLDVC) and
//!                               the files in the ESP's EFI/Lenovo/Logo. Read-only.
//!                               See centurion_helpers::bootlogo::status.
//!
//! stdin:  {"op": "pm_limits"}   Drift detector: the SMU's present power, current and temperature limits from
//!                               ryzen_smu's PM table. Read-only. See centurion_helpers::pmtable::sample.
//!
//! stdin:  {"op": "testing_knobs", "section": "pcie" | "nvme" | "limits"}
//!                               Health → Advanced → Testing: discover the current values and
//!                               ranges of the supported editors. Applies no settings.
//!
//! stdin:  {"op": "limit_sources"}
//!                               Health → Advanced → Testing: each firmware power limit as sysfs reports it
//!                               and, where supported, as the firmware method answers. Read-only.
//!
//! stdin:  {"op": "disk_latency", "target": "0000:01:00.0/l1_aspm"?}
//!                               Health → Advanced → Testing: the time of single 4 KiB reads after idle gaps, for every
//!                               NVMe drive or those behind a Testing row. Returns times, never data. At most ~30 s.
//!                               See centurion_helpers::testing_latency.
//!
//! stdin:  {"op": "nvme_load", "controller": "nvme0"}\n, then kept open
//!                               Health → Advanced → Testing: three minutes of reads from one drive; one JSON line per second
//!                               with its temperature, speed and throttling. Closing stdin ends it. Needs the unlocked session.
//!                               See centurion_helpers::testing_nvme_load.
//!
//! stdin:  {"op": "hotkeys"}\n, then kept open
//!                               Health → Advanced → Testing: keys and switches of hotkey devices, one JSON line each, never of
//!                               a device that can type or point. Closing stdin ends it. Needs the unlocked session.
//!                               See centurion_helpers::testing_hotkeys.

use centurion_helpers::{boothist, bootlogo, finish, health, health_diagnostics, health_nvme, ksnap, legion_wmi, pmtable, sleepdiag,
                        testing_hotkeys, testing_knobs, testing_latency, testing_nvme_load, tools, tune, unlock, watchdog};
use serde_json::{json, Value};

fn main() {
    centurion_helpers::init();
    let req = centurion_helpers::stream::read_request_line(4096).unwrap_or(Value::Null);
    std::process::exit(finish(run(&req)));
}

/// One reply per operation. `watchdog`: kills the helper after that many seconds, for reads that may never return.
fn run(req: &Value) -> Value {
    match req["op"].as_str() {
        Some("ksnap") => kernel_snapshot(req),
        Some("debugfs_snapshot") => tune::refresh_debugfs_snapshot(),
        Some("pcie_targets") => { watchdog(15); tools::pcie_targets() }
        Some("pm_limits") => json!({"ok": true, "pm": pmtable::sample()}),
        Some("testing_knobs") => { watchdog(50); testing_knobs::describe(req["section"].as_str().unwrap_or("")) }
        Some("disk_latency") => { watchdog(45); testing_latency::run(req) }
        Some("nvme_load") => { watchdog(225); testing_nvme_load::run(req) }
        Some("hotkeys") => { watchdog(30); testing_hotkeys::run() }
        Some("limit_sources") => { watchdog(25); testing_knobs::describe_limit_sources() }
        Some("nvme_thermal") => { watchdog(105); health_nvme::thermal_report() }
        Some("nvme_deep") => health_nvme::report(),
        Some("diagnostics") => health_diagnostics::report(),
        Some("boots") if req["summary_only"].as_bool() == Some(true) => boothist::load_summary(),
        Some("boots") => boothist::load(),
        Some("sleep_diag") => sleepdiag::run(std::path::Path::new("/")),
        Some("battery_info") => legion_wmi::battery_info(),
        Some("boot_logo") => bootlogo::status(),
        _ => health::scan(req["since"].as_u64().unwrap_or(0)),
    }
}

fn kernel_snapshot(req: &Value) -> Value {
    // Only the interactive grant applies to kernel snapshots.
    let interactive = Value::Null;
    if let Some(reply) = unlock::refuse(&interactive) { return reply; }
    // A walk can end in a sysfs read that never returns (a device that stopped answering): kill the helper then.
    watchdog(30);
    let reply = ksnap::scan(req);
    unlock::refuse(&interactive).unwrap_or(reply)
}
