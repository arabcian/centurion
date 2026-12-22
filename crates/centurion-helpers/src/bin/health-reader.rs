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
//! stdin:  {"op": "testing_knobs", "section": "pcie" | "nvme" | "nvidia" | "limits"}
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

use serde_json::json;

fn main() {
    centurion_helpers::init();
    let req = centurion_helpers::stream::read_request_line(4096).unwrap_or(serde_json::Value::Null);
    if req["op"].as_str() == Some("ksnap") {
        // Only the interactive grant applies to kernel snapshots.
        let interactive = serde_json::Value::Null;
        if let Some(reply) = centurion_helpers::unlock::refuse(&interactive) {
            std::process::exit(centurion_helpers::finish(reply));
        }
        // A walk can end in a sysfs read that never returns (a device that stopped answering): kill the helper then.
        centurion_helpers::watchdog(30);
        let reply = centurion_helpers::ksnap::scan(&req);
        let reply = centurion_helpers::unlock::refuse(&interactive).unwrap_or(reply);
        std::process::exit(centurion_helpers::finish(reply));
    }
    if req["op"].as_str() == Some("debugfs_snapshot") {
        std::process::exit(centurion_helpers::finish(centurion_helpers::tune::refresh_debugfs_snapshot()));
    }
    if req["op"].as_str() == Some("pcie_targets") {
        centurion_helpers::watchdog(15);
        std::process::exit(centurion_helpers::finish(centurion_helpers::tools::pcie_targets()));
    }
    if req["op"].as_str() == Some("pm_limits") {
        std::process::exit(centurion_helpers::finish(json!({"ok": true, "pm": centurion_helpers::pmtable::sample()})));
    }
    if req["op"].as_str() == Some("testing_knobs") {
        centurion_helpers::watchdog(50);
        let section = req["section"].as_str().unwrap_or("");
        std::process::exit(centurion_helpers::finish(centurion_helpers::testing_knobs::describe(section)));
    }
    if req["op"].as_str() == Some("disk_latency") {
        centurion_helpers::watchdog(45);
        std::process::exit(centurion_helpers::finish(centurion_helpers::testing_latency::run(&req)));
    }
    if req["op"].as_str() == Some("nvme_load") {
        centurion_helpers::watchdog(225);
        std::process::exit(centurion_helpers::finish(centurion_helpers::testing_nvme_load::run(&req)));
    }
    if req["op"].as_str() == Some("hotkeys") {
        centurion_helpers::watchdog(30);
        std::process::exit(centurion_helpers::finish(centurion_helpers::testing_hotkeys::run()));
    }
    if req["op"].as_str() == Some("limit_sources") {
        centurion_helpers::watchdog(25);
        std::process::exit(centurion_helpers::finish(centurion_helpers::testing_knobs::describe_limit_sources()));
    }
    if req["op"].as_str() == Some("nvme_thermal") {
        centurion_helpers::watchdog(105);
        std::process::exit(centurion_helpers::finish(centurion_helpers::health_nvme::thermal_report()));
    }
    if req["op"].as_str() == Some("nvme_deep") {
        std::process::exit(centurion_helpers::finish(centurion_helpers::health_nvme::report()));
    }
    if req["op"].as_str() == Some("diagnostics") {
        std::process::exit(centurion_helpers::finish(centurion_helpers::health_diagnostics::report()));
    }
    if req["op"].as_str() == Some("boots") {
        let reply = if req["summary_only"].as_bool() == Some(true) {
            centurion_helpers::boothist::load_summary()
        } else {
            centurion_helpers::boothist::load()
        };
        std::process::exit(centurion_helpers::finish(reply));
    }
    if req["op"].as_str() == Some("sleep_diag") {
        std::process::exit(centurion_helpers::finish(centurion_helpers::sleepdiag::run(std::path::Path::new("/"))));
    }
    if req["op"].as_str() == Some("battery_info") {
        std::process::exit(centurion_helpers::finish(centurion_helpers::legion_wmi::battery_info()));
    }
    if req["op"].as_str() == Some("boot_logo") {
        std::process::exit(centurion_helpers::finish(centurion_helpers::bootlogo::status()));
    }
    let since = req["since"].as_u64().unwrap_or(0);
    std::process::exit(centurion_helpers::finish(centurion_helpers::health::scan(since)));
}
