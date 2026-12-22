//! Health monitor: hardware/driver faults from the kernel log (/dev/kmsg)
//! plus the PCIe AER counters in sysfs.
//!
//! Reported: NVIDIA Xid (with what the code means; Xid 154 is only the
//! recovery action for the Xid before it), GSP timeouts, machine checks,
//! PCIe AER errors, soft/hard lockups and RCU stalls, amdgpu ring timeouts,
//! NVMe timeouts, file system errors, Intel iGPU hangs, Wi-Fi firmware
//! crashes, critical temperatures, OOM kills and kernel oops/BUG/WARNING.

use serde_json::{json, Value};
use std::io::Read;
use std::os::unix::fs::OpenOptionsExt;

const MAX_EVENTS: usize = 300;
const MAX_KLOG: usize = 4000;

/// (code, level, meaning). level: critical = the GPU needs a reset/reboot.
const XIDS: &[(u32, &str, &str)] = &[
    (8, "error", "GPU stopped processing (channel timeout)"),
    (13, "error", "Graphics engine exception (usually the application or an unstable clock)"),
    (31, "error", "GPU memory page fault (application, driver or unstable clock)"),
    (32, "error", "Invalid or corrupted push buffer stream"),
    (38, "error", "Driver firmware error"),
    (43, "warn", "GPU stopped processing a channel (application fault)"),
    (45, "warn", "Channel killed by the driver (follows another error or process exit)"),
    (48, "critical", "Double-bit ECC error"),
    (56, "error", "Display engine error"),
    (57, "error", "Error programming video memory interface"),
    (61, "critical", "Internal micro-controller breakpoint/warning (PMU)"),
    (62, "critical", "Internal micro-controller halt (PMU/GSP)"),
    (63, "critical", "ECC page retirement / row remapping event"),
    (64, "critical", "ECC page retirement / row remapper failure"),
    (68, "error", "Video processor exception"),
    (69, "error", "Graphics engine class error"),
    (74, "critical", "NVLink error"),
    (79, "critical", "GPU has fallen off the bus (power, PCIe link or firmware hang)"),
    (92, "critical", "High single-bit ECC error rate"),
    (94, "critical", "Contained ECC error"),
    (95, "critical", "Uncontained ECC error"),
    (109, "error", "Context switch timeout"),
    (119, "critical", "GSP RPC timeout (GPU firmware stopped answering)"),
    (120, "critical", "GSP firmware error"),
    (121, "critical", "C2C link error"),
    (140, "critical", "Unrecovered ECC error"),
    (143, "critical", "GPU initialization failure"),
    (154, "critical", "Recovery action required — the cause is the Xid logged just before"),
    (175, "critical", "GSP RPC timeout (extended)"),
];

pub fn xid_info(code: u32) -> (&'static str, &'static str) {
    XIDS.iter().find(|x| x.0 == code).map(|x| (x.1, x.2)).unwrap_or(("error", "NVIDIA driver error (see NVIDIA's Xid catalog)"))
}

/// Kernel virtual addresses (0xffff… / ffff… + 12 hex digits) replaced by "<addr>": this text goes to callers who
/// may not read the kernel log themselves (kernel.dmesg_restrict exists to keep exactly these away from them).
/// MCx_STATUS / MISC values (not in the kernel's address range) stay readable.
pub fn scrub(s: &str) -> String {
    let b = s.as_bytes();
    let (mut out, mut i) = (String::with_capacity(s.len()), 0);
    while i < b.len() {
        let st = if b[i..].starts_with(b"0x") { i + 2 } else { i };
        let boundary = i == 0 || !b[i - 1].is_ascii_hexdigit();
        // Only count a hex run when it can actually be a kernel address.
        // Long ordinary values (e.g. CPU masks) used to rescan the same run
        // for every character, making a broad sysfs capture quadratic.
        let hex = if boundary && b.get(st..st+4).is_some_and(|p| p.eq_ignore_ascii_case(b"ffff")) {
            b[st..].iter().take_while(|c| c.is_ascii_hexdigit()).count()
        } else { 0 };
        if hex >= 16 {
            out.push_str("<addr>");
            i = st + hex;
        } else {
            let ch = s[i..].chars().next().unwrap();
            out.push(ch);
            i += ch.len_utf8();
        }
    }
    out
}

/// Classifies one kernel log message; None = not interesting.
pub fn classify(msg: &str) -> Option<Value> {
    let clip = |s: &str| scrub(&s.chars().take(300).collect::<String>());
    if let Some(i) = msg.find("NVRM: Xid (") {
        let rest = &msg[i..];
        let after = rest.find("): ").map(|j| &rest[j + 3..])?;
        let code: u32 = after.split(|c: char| !c.is_ascii_digit()).next()?.parse().ok()?;
        let (level, meaning) = xid_info(code);
        let mut title = format!("Xid {code}: {meaning}");
        if code == 154 {
            if let Some(k) = after.find(" to ") { title = format!("Xid 154: recovery action → {}", clip(&after[k + 4..])); }
        }
        let pci = rest.split("(PCI:").nth(1).and_then(|part| part.split(')').next()).unwrap_or("");
        return Some(json!({"kind": "xid", "code": code, "pci": pci, "level": level, "title": title, "text": clip(msg)}));
    }
    let has = |s: &str| msg.contains(s);
    let ev = |kind: &str, level: &str, title: &str| Some(json!({"kind": kind, "level": level, "title": title, "text": clip(msg)}));
    // Kernel prints this error form only for SCX error exits; normal detach
    // says "unregistered" and does not count as an instability event.
    if msg.starts_with("sched_ext: BPF scheduler \"") && msg.contains("\" disabled (") {
        return ev("sched_ext", "error", "sched_ext scheduler disabled by kernel");
    }
    if has("NVRM") && (has("heartbeat timed out") || has("GSP Timeout") || has("_kgspIsHeartbeatTimedOut")) {
        return ev("gsp", "critical", "NVIDIA GSP firmware timeout");
    }
    if has("[Hardware Error]") || has("Machine check events logged") || has("Machine Check Exception") {
        // One machine check is printed as several records: the decoder's verdict line ("Corrected
        // error, …" / "Uncorrected, …"), the MCx_STATUS line (CE / UE flag) and detail lines (address,
        // IPID, syndrome, cache level, ext. error code; the kernel's own print adds TSC / PROCESSOR /
        // RIP). Only the verdict and status lines say what happened: every detail line of a corrected
        // error used to count as a critical machine check of its own (tray alerts, field stability).
        const DETAIL: &[&str] = &["Error Addr", "IPID:", "Syndrome:", "cache level", "Ext. Error Code", "TSC ", "PROCESSOR ", "RIP", "PPIN "];
        if !has("Machine Check") && !has("STATUS") && DETAIL.iter().any(|d| has(d)) { return None; }
        let corrected = has("Corrected") || has("events logged") || has("|CE|") || mce_status_corrected(msg);
        let level = if corrected && !has("Exception") { "warn" } else { "critical" };
        // Preserve only identifiers directly present in the record. A printed CPU is a
        // Linux logical CPU, not necessarily a physical core or a Curve Optimizer index.
        let cpu = decimal_after(msg, "CPU:").or_else(|| decimal_after(msg, "CPU "));
        let bank = decimal_after(msg, " Bank ").or_else(|| decimal_after(msg, " MC"));
        let apic = decimal_after(msg, "APIC ID:");
        return Some(json!({"kind": "mce", "level": level,
            "title": "CPU machine check (cause not established)", "text": clip(msg),
            "cpu": cpu, "bank": bank, "apic_id": apic}));
    }
    if has("AER:") || has("PCIe Bus Error") {
        if has("Corrected error") || has("severity=Correct") { return ev("aer", "warn", "PCIe corrected error"); }
        if has("Uncorrect") || has("Fatal") || has("severity=") { return ev("aer", "critical", "PCIe uncorrectable error"); }
        return None;
    }
    if has("soft lockup") || has("hard LOCKUP") || has("rcu_preempt detected stalls") || has("rcu_sched detected stalls")
        || has("self-detected stall") {
        return ev("lockup", "critical", "CPU lockup / RCU stall");
    }
    // The NVIDIA dGPU did not come back from D3cold (a hard hang follows on most machines).
    if has("Unable to change power state from D3cold to D0") {
        return ev("d3cold", "critical", "Device did not wake from D3cold (inaccessible)");
    }
    if has("amdgpu") && ((has("ring") && has("timeout")) || has("GPU reset begin")) {
        return ev("amdgpu", "error", "AMD iGPU hang / reset");
    }
    // Storage: NVMe controller trouble ("nvme nvme0: I/O 12 QID 3 timeout, aborting").
    if msg.starts_with("nvme nvme") {
        if has("controller is down") { return ev("nvme", "critical", "NVMe controller is down"); }
        if (has("I/O") && has("timeout")) || has("resetting controller") { return ev("nvme", "error", "NVMe I/O timeout / controller reset"); }
        return None;
    }
    // F2FS: only explicit integrity, checkpoint, or I/O failures. Routine GC,
    // mount, checkpoint completion and normal recovery chatter are not faults.
    let lower = msg.to_ascii_lowercase();
    if (lower.contains("f2fs-fs") || lower.starts_with("f2fs:")) &&
        ["error:", " error ", "i/o error", "i/o failure", "corrupt", "checkpoint failed",
         "checkpoint error", "cp_error = 1", "cp_error=1", "invalid node", "invalid blkaddr",
         "metadata error", "failed to write checkpoint", "failed to update checkpoint",
         "filesystem has been shutdown"].iter().any(|token| lower.contains(token)) {
        return ev("f2fs", "critical", "F2FS integrity / checkpoint / I/O failure");
    }
    // File systems: only the kernel's own error reports, not warnings or mount chatter.
    if is_fs_error(msg, &lower) {
        return ev("fs", "critical", "File system error (possible disk or data corruption)");
    }
    // Intel iGPU: i915 hang, xe job timeout / engine reset.
    if (has("i915") && has("GPU HANG")) || (msg.starts_with("xe ") && (has("Timedout job") || has("trying reset"))) {
        return ev("igpu", "error", "Intel iGPU hang / reset");
    }
    // Radio diagnostic ledger: these patterns indicate failures, not ordinary
    // association, a manual disconnection, or an expected firmware load.
    let wifi = ["iwlwifi", "mt79", "mt792", "ath9k", "ath10k", "ath11k", "ath12k", "rtw89", "brcmfmac"]
        .iter().any(|driver| lower.contains(driver));
    if wifi && (lower.contains("firmware failed") || lower.contains("failed to load firmware") ||
                lower.contains("firmware crashed") || lower.contains("microcode sw error") ||
                (lower.contains("message") && lower.contains("timeout")) ||
                lower.contains("firmware timeout") || lower.contains("firmware assert") ||
                lower.contains("firmware reset failed")) {
        let reason = if lower.contains("failed to load") || lower.contains("firmware failed") {
            "Wi-Fi firmware load failure"
        } else if lower.contains("timeout") { "Wi-Fi firmware timeout" }
        else { "Wi-Fi firmware crash/reset" };
        return ev("wifi", "warn", reason);
    }
    let bluetooth = lower.contains("bluetooth:") || lower.contains("btusb") || lower.contains("btmtk");
    if bluetooth && (lower.contains("firmware file") && lower.contains("not found") ||
                     lower.contains("failed to load firmware") ||
                     lower.contains("failed to load") && lower.contains("firmware") ||
                     lower.contains("hci command") && lower.contains("timeout") ||
                     lower.contains("command tx timeout") ||
                     lower.contains("hardware error") ||
                     lower.contains("controller reset failed")) {
        return ev("bluetooth", "warn", "Bluetooth controller / firmware failure");
    }
    if has("critical temperature reached") { return ev("thermal", "critical", "Critical temperature reached (emergency shutdown)"); }
    if has("Package temperature above threshold") { return ev("thermal", "warn", "CPU package temperature above threshold (throttling)"); }
    if has("Out of memory:") && has("Kill") { return ev("oom", "warn", "Out of memory: a process was killed"); }
    // Kernel faults. Anchored at the start of the message: that is how the kernel prints them, and
    // "BUG:" / "Oops:" inside other text (driver messages) must not count.
    if msg.starts_with("Oops:") || msg.starts_with("BUG:") || msg.starts_with("WARNING: CPU:") {
        let what = if msg.starts_with("WARNING") { "Kernel warning" } else { "Kernel oops / bug" };
        let title = match module_tag(msg) { Some(m) => format!("{what} in {m}"), None => what.to_string() };
        return ev("oops", "error", &title);
    }
    None
}

/// A file system's own error report (F2FS is classified on its own, before this). Each driver prints
/// its errors with its own prefix; mount, info and routine warning lines never match.
fn is_fs_error(msg: &str, lower: &str) -> bool {
    let has = |s: &str| msg.contains(s);
    let starts = |s: &str| msg.starts_with(s);
    // ext2/3/4 (and jbd2, ext3/4's journal)
    has("EXT4-fs error") || starts("EXT2-fs error") || starts("EXT3-fs error")
        || (starts("EXT4-fs") && has("Remounting filesystem read-only"))
        || starts("Aborting journal on device") || (starts("JBD2:") && has("IO error"))
        // btrfs
        || starts("BTRFS error") || starts("BTRFS critical") || starts("BTRFS: error")
        || (starts("BTRFS warning") && has("csum failed"))
        // xfs
        || (starts("XFS") && (has("Corruption") || has("corruption detected") || has("has been shut down")
            || has("metadata I/O error") || has("log I/O error")))
        // FAT, exFAT, UDF, NILFS2, UBIFS, squashfs: "<NAME>-fs (dev): error, …" / "<NAME> error …"
        || (starts("FAT-fs") && has("error")) || (starts("exFAT-fs") && has("error"))
        || (starts("UDF-fs") && has("error")) || starts("NILFS error") || starts("UBIFS error")
        || starts("SQUASHFS error")
        // ntfs3 and bcachefs print errors without a fixed prefix word
        || (lower.starts_with("ntfs3") && (lower.contains("corrupt") || lower.contains("i/o error") || lower.contains("failed to read")))
        || (lower.starts_with("bcachefs") && (lower.contains(" error") || lower.contains("inconsistenc")
            || lower.contains("emergency read only") || lower.contains("emergency read-only")))
}

/// Read a decimal token after an exact delimiter, without inferring missing IDs.
fn decimal_after(text: &str, key: &str) -> Option<u32> {
    let tail = text.split_once(key)?.1.trim_start();
    let digits: String = tail.chars().take_while(char::is_ascii_digit).collect();
    if digits.is_empty() { None } else { digits.parse().ok() }
}

/// The trailing "[module]" of a kernel message ("... foo+0x1/0x2 [amdgpu]"); "[#1]" and the like do not qualify.
fn module_tag(msg: &str) -> Option<&str> {
    let m = msg.trim_end().strip_suffix(']')?;
    let inner = &m[m.rfind('[')? + 1..];
    (!inner.is_empty() && inner.bytes().all(|c| c.is_ascii_alphanumeric() || c == b'_' || c == b'-')).then_some(inner)
}

/// The kernel's generic MCE line ("CPU 0: Machine Check: 0 Bank 5: be00000000800400"): status
/// valid (bit 63) and not uncorrected (UC, bit 61).
fn mce_status_corrected(msg: &str) -> bool {
    let Some(i) = msg.find(" Bank ") else { return false };
    let Some(j) = msg[i..].find(": ") else { return false };
    let hex = msg[i + j + 2..].split_whitespace().next().unwrap_or("");
    u64::from_str_radix(hex.trim_start_matches("0x"), 16).is_ok_and(|s| s >> 63 & 1 == 1 && s >> 61 & 1 == 0)
}

/// The shared unit an IPID names: the hardware ID (bits 43:32) of the MCA bank that logged the error, as in
/// the kernel's smca_hwid_mcatypes. Core and L3 banks (0x0B0) and IDs not listed here give None: the bank
/// number keeps deciding there. The CPU printed next to such an error is only the one that read the bank.
fn ipid_source(msg: &str) -> Option<&'static str> {
    if !msg.contains("[Hardware Error]") { return None; }
    let tail = msg.split_once("IPID")?.1.trim_start_matches([':', ' ']);
    let tail = tail.strip_prefix("0x").unwrap_or(tail);
    let hex: String = tail.chars().take_while(char::is_ascii_hexdigit).collect();
    match (u64::from_str_radix(&hex, 16).ok()? >> 32) & 0xFFF {
        0x096 => Some("umc"),
        0x02E => Some("fabric"),
        0x001 => Some("smu"),
        _ => None,
    }
}

/// Adds "source" to the machine check each IPID line belongs to: the last one printed just before it.
fn attach_sources(events: &mut [Value], sources: &[(u64, &'static str)]) {
    for &(seq, source) in sources {
        if let Some(e) = events.iter_mut().rev().find(|e| e["seq"].as_u64().is_some_and(|s| s < seq)) {
            if e["kind"] == "mce" && e["bank"].is_u64() && e["seq"].as_u64().is_some_and(|s| seq - s <= 4) { e["source"] = json!(source); }
        }
    }
}

/// What one pass over /dev/kmsg covered. `more`: the page filled up before the end of the buffer, so
/// the cursor stops at the last record handed back and the caller asks again at once. `lost`: records
/// the kernel overwrote before they were read (gaps in the sequence numbers after the cursor).
/// `overrun`: the kernel reported EPIPE (a record was overwritten while it was being read).
#[derive(Debug, Default, PartialEq)]
struct Coverage { more: bool, lost: u64, overrun: bool }

/// One parsed /dev/kmsg record: priority, sequence number, timestamp and body.
struct KRecord<'a> { pri: u32, seq: u64, ts: u64, body: &'a str }

fn open_kmsg() -> Result<std::fs::File, String> {
    std::fs::OpenOptions::new().read(true).custom_flags(libc::O_NONBLOCK | libc::O_CLOEXEC)
        .open("/dev/kmsg").map_err(|e| if e.raw_os_error() == Some(libc::EPERM) || e.raw_os_error() == Some(libc::EACCES) { "EPERM".to_string() } else { format!("/dev/kmsg: {e}") })
}

/// Reads records with seq > since and keeps what `keep` maps to a value, at most `cap` of them. The
/// returned cursor covers exactly the records that were examined: when the page fills, it stops before
/// the record that did not fit, so a later call with that cursor continues there and nothing is dropped.
fn read_kmsg<R: Read>(f: &mut R, since: u64, cap: usize, mut keep: impl FnMut(&KRecord) -> Option<Value>)
    -> Result<(Vec<Value>, u64, Coverage), String> {
    let (mut out, mut last, mut cov) = (Vec::new(), since, Coverage::default());
    // The first record not yet seen: seq 0 on a first pass, else the one after the cursor.
    let mut expected = if since == 0 { 0 } else { since.saturating_add(1) };
    let mut buf = vec![0u8; 8192];
    loop {
        match f.read(&mut buf) {
            Ok(0) => break,
            Ok(n) => {
                let rec = String::from_utf8_lossy(&buf[..n]);
                let Some((head, body)) = rec.split_once(';') else { continue };
                let mut h = head.split(',');
                let Some(pri) = h.next().and_then(|s| s.parse::<u32>().ok()) else { continue };
                let Some(seq) = h.next().and_then(|s| s.parse::<u64>().ok()) else { continue };
                let ts: u64 = h.next().and_then(|s| s.parse().ok()).unwrap_or(0);
                if seq < expected { last = last.max(seq); continue; }
                if seq > expected { cov.lost = cov.lost.saturating_add(seq - expected); }
                expected = seq.saturating_add(1);
                if seq <= since { last = last.max(seq); continue; }
                if let Some(v) = keep(&KRecord { pri, seq, ts, body }) {
                    if out.len() >= cap {
                        // Not consumed: the next page starts with this record.
                        cov.more = true;
                        last = seq - 1;
                        break;
                    }
                    out.push(v);
                }
                last = last.max(seq);
            }
            Err(e) if e.raw_os_error() == Some(libc::EPIPE) => { cov.overrun = true; continue }  // record overwritten meanwhile
            Err(e) if e.kind() == std::io::ErrorKind::WouldBlock => break,
            Err(e) if e.kind() == std::io::ErrorKind::Interrupted => continue,
            Err(e) => return Err(format!("/dev/kmsg: {e}")),
        }
    }
    Ok((out, last, cov))
}

/// Reads /dev/kmsg records with seq > since, classified events only, one page of at most MAX_EVENTS.
/// Err("EPERM") when the caller may not read the kernel log (kernel.dmesg_restrict).
fn kmsg_events(since: u64) -> Result<(Vec<Value>, u64, Coverage), String> {
    events_from(&mut open_kmsg()?, since)
}

fn events_from<R: Read>(f: &mut R, since: u64) -> Result<(Vec<Value>, u64, Coverage), String> {
    let mut sources = Vec::new();
    let mut page = read_kmsg(f, since, MAX_EVENTS, |r| {
        let msg = r.body.lines().next().unwrap_or("");
        if let Some(source) = ipid_source(msg) { sources.push((r.seq, source)); }
        let mut e = classify(msg)?;
        e["seq"] = json!(r.seq);
        e["ts_us"] = json!(r.ts);
        Some(e)
    })?;
    attach_sources(&mut page.0, &sources);
    Ok(page)
}

/// How long one phase of a suspend took, from "PM: noirq resume of devices complete after 12.345 msecs" (logged only with
/// /sys/power/pm_debug_messages): (is it part of the resume, ms).
fn pm_phase(msg: &str) -> Option<(bool, f64)> {
    let (phase, time) = msg.strip_prefix("PM: ")?.split_once(" of devices complete after ")?;
    let ms = time.strip_suffix(" msecs")?.parse().ok()?;
    match phase.split(' ').next_back()? { "suspend" => Some((false, ms)), "resume" => Some((true, ms)), _ => None }
}

/// After `since`: the classified events, the time devices took to (suspend, resume) in ms, and the next cursor.
pub fn sleep_log(since: u64) -> (Vec<Value>, Option<f64>, Option<f64>, u64) {
    let mut took = [None, None];
    let read = open_kmsg().and_then(|mut f| read_kmsg(&mut f, since, usize::MAX, |r| {
        let msg = r.body.lines().next().unwrap_or("");
        if let Some((resume, ms)) = pm_phase(msg) { *took[usize::from(resume)].get_or_insert(0.0) += ms; }
        classify(msg)
    }));
    let (mut events, last) = read.map(|(events, last, _)| (events, last)).unwrap_or((Vec::new(), since));
    events.truncate(50);
    (events, took[0], took[1], last)
}

/// Whether the Kernel log keeps a record: every record of level warning or worse (level <= 4), and
/// below that only what `classify` recognises as a hardware/driver fault. The NVIDIA driver prints
/// "NVRM: Xid" below warning level, so a level filter alone dropped Xids that the Events list showed.
fn klog_keeps(level: u32, first_line: &str) -> bool {
    level <= 4 || classify(first_line).is_some()
}

/// Every kernel log record of level warning or worse (pri & 7 <= 4) with seq > since, plus the
/// lower-level records `klog_keeps` lets through (reported as level 4: the saved format ends at
/// WARN), continuation lines (leading space) folded into their record. One page of at most MAX_KLOG
/// records. Err("EPERM") when the kernel log is restricted.
fn klog_records(since: u64) -> Result<(Vec<Value>, u64, Coverage), String> {
    let mut f = open_kmsg()?;
    read_kmsg(&mut f, since, MAX_KLOG, |r| {
        if !klog_keeps(r.pri & 7, r.body.lines().next().unwrap_or("")) { return None; }
        // Body: the message (may span several lines), then " KEY=value" dictionary
        // lines (leading space) that dmesg does not print either.
        let msg: String = r.body.lines().take_while(|l| !l.starts_with(' ')).collect::<Vec<_>>().join(" ⏎ ")
            .chars().take(1000).collect();
        Some(json!({"seq": r.seq, "ts_us": r.ts, "level": (r.pri & 7).min(4), "msg": scrub(&msg)}))
    })
}

/// {"ok", "records", "last_seq", "boot_id", "more", "lost", "overrun"} or {"ok": false, "needs_root": true}.
pub fn klog(since: u64) -> Value {
    let boot_id = std::fs::read_to_string("/proc/sys/kernel/random/boot_id").unwrap_or_default().trim().to_owned();
    match klog_records(since) {
        Ok((records, last, cov)) => json!({"ok": true, "records": records, "last_seq": last, "boot_id": boot_id,
            "more": cov.more, "lost": cov.lost, "overrun": cov.overrun}),
        Err(e) if e == "EPERM" => json!({"ok": false, "needs_root": true, "error": "the kernel log is restricted (kernel.dmesg_restrict=1)"}),
        Err(e) => json!({"ok": false, "error": e}),
    }
}

/// Parse Linux AER sysfs lines such as "TOTAL_ERR_COR: 14" exactly.
/// Missing, malformed, or overflowing values are UNKNOWN, never silently zero.
/// The kernel prints "TOTAL_ERR_COR 14" (drivers/pci/pcie/aer.c: "TOTAL_%s %llu"); a colon is accepted too.
fn aer_total(text: &str, key: &str) -> Option<u64> {
    text.lines().find_map(|line| {
        let rest = line.trim().strip_prefix(key)?;
        if !rest.starts_with([' ', ':', '\t']) { return None; }
        rest.trim_start_matches([' ', ':', '\t']).trim().parse::<u64>().ok()
    })
}

/// PCIe AER totals, including zero values needed for meaningful deltas.
fn aer_counters() -> Vec<Value> {
    let total = |p: std::path::PathBuf, key: &str| -> Option<u64> {
        std::fs::read_to_string(p).ok().and_then(|s| aer_total(&s, key))
    };
    let mut v = Vec::new();
    for e in std::fs::read_dir("/sys/bus/pci/devices").into_iter().flatten().flatten() {
        let d = e.path();
        if !d.join("aer_dev_correctable").is_file() { continue; }
        let cor = total(d.join("aer_dev_correctable"), "TOTAL_ERR_COR");
        let nonfatal = total(d.join("aer_dev_nonfatal"), "TOTAL_ERR_NONFATAL");
        let fatal = total(d.join("aer_dev_fatal"), "TOTAL_ERR_FATAL");
        // Zero totals are also needed by the delta tracker to detect resets and
        // transitions back to zero, not just devices that have ever reported an AER.
        let class = std::fs::read_to_string(d.join("class")).unwrap_or_default();
        let vendor = std::fs::read_to_string(d.join("vendor")).unwrap_or_default();
        let device = std::fs::read_to_string(d.join("device")).unwrap_or_default();
        let what = match (vendor.trim(), class.trim().get(..6)) {
            ("0x10de", Some("0x0300")) | ("0x10de", Some("0x0302")) => "NVIDIA GPU",
            (_, Some("0x0604")) => "PCIe port",
            (_, Some("0x0108")) => "NVMe",
            (_, Some("0x0280")) => "Wi-Fi",
            _ => "device",
        };
        // BDF may be reused on hotplug. Persist the device identity with counters
        // so the UI never subtracts readings from unrelated endpoints.
        v.push(json!({"dev": e.file_name().to_string_lossy(), "vendor": vendor.trim(),
            "device": device.trim(), "what": what, "cor": cor, "nonfatal": nonfatal, "fatal": fatal}));
    }
    v
}

/// {"ok", "events", "last_seq", "boot_id", "aer", "more", "lost", "overrun"} or {"ok": false, "needs_root": true}.
pub fn scan(since: u64) -> Value {
    let boot_id = std::fs::read_to_string("/proc/sys/kernel/random/boot_id").unwrap_or_default().trim().to_owned();
    match kmsg_events(since) {
        Ok((events, last, cov)) => json!({"ok": true, "events": events, "last_seq": last, "boot_id": boot_id, "aer": aer_counters(),
            "more": cov.more, "lost": cov.lost, "overrun": cov.overrun}),
        Err(e) if e == "EPERM" => json!({"ok": false, "needs_root": true, "error": "the kernel log is restricted (kernel.dmesg_restrict=1)"}),
        Err(e) => json!({"ok": false, "error": e}),
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn sched_ext_error_not_normal_detach() {
        let e=classify("sched_ext: BPF scheduler \"lavd_1.0\" disabled (runnable task stall)").unwrap();
        assert_eq!(e["kind"],"sched_ext");
        assert_eq!(e["level"],"error");
        assert!(classify("sched_ext: BPF scheduler \"lavd_1.0\" unregistered").is_none());
    }
    #[test]
    fn suspend_phases_are_timed() {
        assert_eq!(pm_phase("PM: suspend of devices complete after 812.345 msecs"), Some((false, 812.345)));
        assert_eq!(pm_phase("PM: noirq resume of devices complete after 1.5 msecs"), Some((true, 1.5)));
        assert_eq!(pm_phase("PM: suspend of devices aborted after 812.345 msecs"), None);
        assert_eq!(pm_phase("PM: suspend entry (s2idle)"), None);
    }
    #[test]
    fn aer_sysfs_format_and_unknowns() {
        // As the kernel prints it: "%s %llu" per error, then "TOTAL_%s %llu".
        let real = "RxErr 0\nBadTLP 3\nBadDLLP 0\nRollover 0\nTimeout 0\nNonFatalErr 0\nCorrIntErr 0\nHeaderOF 0\nTOTAL_ERR_COR 3\n";
        assert_eq!(aer_total(real, "TOTAL_ERR_COR"), Some(3));
        assert_eq!(aer_total("TOTAL_ERR_CORX 5\n", "TOTAL_ERR_COR"), None);
        let cor = "Receiver Error 2\nBad TLP 1\nTOTAL_ERR_COR: 14\n";
        assert_eq!(aer_total(cor, "TOTAL_ERR_COR"), Some(14));
        assert_eq!(aer_total("TOTAL_ERR_FATAL: 0\n", "TOTAL_ERR_FATAL"), Some(0));
        assert_eq!(aer_total(cor, "TOTAL_ERR_FATAL"), None);
        assert_eq!(aer_total("TOTAL_ERR_COR: unreadable\n", "TOTAL_ERR_COR"), None);
        assert_eq!(aer_total("TOTAL_ERR_COR: 18446744073709551616", "TOTAL_ERR_COR"), None);
    }
    /// /dev/kmsg as a sequence of reads: one record per read, or an error.
    struct FakeKmsg(std::collections::VecDeque<Result<String, i32>>);
    impl Read for FakeKmsg {
        fn read(&mut self, buf: &mut [u8]) -> std::io::Result<usize> {
            match self.0.pop_front() {
                None => Err(std::io::Error::from(std::io::ErrorKind::WouldBlock)),
                Some(Err(code)) => Err(std::io::Error::from_raw_os_error(code)),
                Some(Ok(s)) => { buf[..s.len()].copy_from_slice(s.as_bytes()); Ok(s.len()) }
            }
        }
    }
    fn fake(seqs: &[u64]) -> FakeKmsg {
        FakeKmsg(seqs.iter().map(|s| Ok(format!("3,{s},{},-;NVRM: Xid (PCI:0000:01:00): 79, pid=1, GPU has fallen off the bus.\n", s * 10))).collect())
    }
    fn all(r: &KRecord) -> Option<Value> { Some(json!(r.seq)) }
    #[test]
    fn kmsg_pages_without_dropping_records() {
        // Five records, pages of two: every record arrives exactly once across the pages.
        let mut got = Vec::new();
        let mut since = 0;
        loop {
            let (page, last, cov) = read_kmsg(&mut fake(&[1, 2, 3, 4, 5]), since, 2, all).unwrap();
            got.extend(page.iter().map(|v| v.as_u64().unwrap()));
            assert_eq!(cov.lost, if since == 0 { 1 } else { 0 }, "seq 0 was never seen on the first pass");
            since = last;
            if !cov.more { break; }
        }
        assert_eq!(got, vec![1, 2, 3, 4, 5]);
        assert_eq!(since, 5);
    }
    #[test]
    fn kmsg_reports_overwritten_records() {
        let mut k = fake(&[11, 12]);
        k.0.push_front(Err(libc::EPIPE));
        k.0.extend(fake(&[15]).0);
        let (page, last, cov) = read_kmsg(&mut k, 10, 300, all).unwrap();
        assert_eq!(page.len(), 3);
        assert_eq!(last, 15);
        assert_eq!(cov, Coverage { more: false, lost: 2, overrun: true });
        // Records at or below the cursor are skipped and are not counted as lost.
        let (page, _, cov) = read_kmsg(&mut fake(&[9, 10, 11]), 10, 300, all).unwrap();
        assert_eq!(page.len(), 1);
        assert_eq!(cov.lost, 0);
    }
    #[test]
    fn scrub_kernel_addresses() {
        assert_eq!(scrub("RIP: 0010:foo+0x1/0x2 ffff8881234567ab and 0xffffffffc0123456 ok"), "RIP: 0010:foo+0x1/0x2 <addr> and <addr> ok");
        assert_eq!(scrub("Bank 5: be00000000800400 IPID 0x000000000000abcd"), "Bank 5: be00000000800400 IPID 0x000000000000abcd");
        assert_eq!(scrub("ünïcode ffff"), "ünïcode ffff");
        let mask = "a".repeat(4096);
        assert_eq!(scrub(&mask), mask);
        assert_eq!(scrub("x ffffABCD12345678 0xFFFF123456789ABC bffff123456789abc"), "x <addr> <addr> bffff123456789abc");
    }
    #[test]
    fn klog_keeps_low_level_hardware_faults_only() {
        let xid = "NVRM: Xid (PCI:0000:01:00): 69, pid=4242, name=game.exe, Class Error: ChId 0010";
        for level in [0, 3, 4, 5, 6] { assert!(klog_keeps(level, xid), "Xid at level {level}"); }
        assert!(klog_keeps(6, "NVRM: GPU0 _kgspIsHeartbeatTimedOut: heartbeat timed out"));
        // Routine chatter below warning stays out; warning and worse is kept whatever it says.
        assert!(!klog_keeps(6, "NVRM: loading NVIDIA UNIX Open Kernel Module"));
        assert!(!klog_keeps(5, "usb 1-1: new high-speed USB device number 2"));
        assert!(klog_keeps(4, "usb 1-1: new high-speed USB device number 2"));
    }
    #[test]
    fn xid_lines() {
        let e = classify("NVRM: Xid (PCI:0000:01:00): 79, pid='<unknown>', name=<unknown>, GPU has fallen off the bus.").unwrap();
        assert_eq!(e["code"], 79);
        assert_eq!(e["level"], "critical");
        let e = classify("NVRM: Xid (PCI:0000:01:00): 154, GPU recovery action changed from 0x0 (None) to 0x2 (Node Reboot Required)").unwrap();
        assert_eq!(e["code"], 154);
        assert!(e["title"].as_str().unwrap().contains("Node Reboot Required"));
        assert!(classify("NVRM: loading NVIDIA UNIX Open Kernel Module").is_none());
        assert_eq!(classify("pcieport 0000:00:01.1: AER: Corrected error message received from 0000:01:00.0").unwrap()["kind"], "aer");
        assert_eq!(classify("mce: [Hardware Error]: Machine check events logged").unwrap()["level"], "warn");
        // One corrected error, decoded over several records: one warning, no critical detail lines.
        assert_eq!(classify("[Hardware Error]: Corrected error, no action required.").unwrap()["level"], "warn");
        assert_eq!(classify("[Hardware Error]: CPU:2 (1a:44:0) MC1_STATUS[-|CE|MiscV|AddrV|-|-|SyndV|-|-|-]: 0x9c2040000000011b").unwrap()["level"], "warn");
        assert!(classify("[Hardware Error]: Error Addr: 0x00000000a1b2c3c0").is_none());
        assert!(classify("[Hardware Error]: IPID: 0x0001000100000000, Syndrome: 0x000000005a020001").is_none());
        assert!(classify("[Hardware Error]: Instruction Fetch Unit Ext. Error Code: 0, Microtag probe port parity error.").is_none());
        assert!(classify("[Hardware Error]: cache level: L1, tx: INSN").is_none());
        assert_eq!(classify("[Hardware Error]: Uncorrected, software restartable error.").unwrap()["level"], "critical");
        assert_eq!(classify("[Hardware Error]: CPU:0 (1a:44:0) MC5_STATUS[Over|UE|MiscV|AddrV|PCC|-|SyndV|-|-|-]: 0xfe20000000000135").unwrap()["level"], "critical");
        assert_eq!(classify("mce: [Hardware Error]: CPU 0: Machine Check: 0 Bank 7: 8c00004000010090").unwrap()["level"], "warn");
        assert_eq!(classify("mce: [Hardware Error]: CPU 0: Machine Check: 0 Bank 7: be00000000800400").unwrap()["level"], "critical");
        assert_eq!(classify("mce: [Hardware Error]: CPU 3: Machine Check Exception: 5 Bank 0: 8c00004000010090").unwrap()["level"], "critical");
        assert!(classify("mce: [Hardware Error]: TSC 0 ADDR 1ffffffe0 MISC d012000101000000 SYND 4d000000 IPID 1000b000000000").is_none());
        assert_eq!(classify("watchdog: BUG: soft lockup - CPU#3 stuck for 22s!").unwrap()["kind"], "lockup");
        assert_eq!(classify("nvidia 0000:01:00.0: Unable to change power state from D3cold to D0, device inaccessible").unwrap()["kind"], "d3cold");
    }
    fn kl(msg: &str) -> (String, String) {
        let e = classify(msg).unwrap_or_else(|| panic!("not classified: {msg}"));
        (e["kind"].as_str().unwrap().into(), e["level"].as_str().unwrap().into())
    }
    fn is(msg: &str, kind: &str, level: &str) { assert_eq!(kl(msg), (kind.to_string(), level.to_string()), "{msg}"); }
    #[test]
    fn nvme_lines() {
        is("nvme nvme0: I/O 123 (I/O Cmd) QID 5 timeout, aborting", "nvme", "error");
        is("nvme nvme0: I/O tag 12 (c00c) opcode 0x2 (I/O Cmd) QID 1 timeout, reset controller", "nvme", "error");
        is("nvme nvme0: resetting controller", "nvme", "error");
        is("nvme nvme0: controller is down; will reset: CSTS=0xffffffff, PCI_STATUS=0xffff", "nvme", "critical");
        assert!(classify("nvme nvme0: pci function 0000:01:00.0").is_none());
        assert!(classify("nvme nvme0: 8/0/0 default/read/poll queues").is_none());
        assert!(classify("nvme 0000:01:00.0: platform quirk: setting simple suspend").is_none());
        assert!(classify("nvme_core: module loaded, I/O timeout=30").is_none());
    }
    #[test]
    fn fs_lines() {
        is("EXT4-fs error (device nvme0n1p2): ext4_lookup:1855: inode #131073: comm ls: iget: bad extra_isize", "fs", "critical");
        is("BTRFS error (device nvme0n1p2): bdev /dev/nvme0n1p2 errs: wr 0, rd 0, flush 0, corrupt 3, gen 0", "fs", "critical");
        is("BTRFS warning (device dm-0): csum failed root 5 ino 257 off 0 csum 0x8941f998 expected csum 0x1d4c2f0b mirror 1", "fs", "critical");
        is("XFS (sda1): Corruption detected. Unmount and run xfs_repair", "fs", "critical");
        is("XFS (dm-0): Metadata corruption detected at xfs_buf_ioend+0x8f/0x180 [xfs], xfs_inode block 0x40", "fs", "critical");
        assert!(classify("EXT4-fs (sda1): mounted filesystem with ordered data mode. Quota mode: none.").is_none());
        assert!(classify("EXT4-fs warning (device sda1): ext4_dx_add_entry:2402: Directory index full!").is_none());
        assert!(classify("BTRFS info (device nvme0n1p2): using crc32c checksum algorithm").is_none());
        assert!(classify("BTRFS warning (device nvme0n1p2): space cache v1 is being deprecated").is_none());
        assert!(classify("XFS (sda1): Mounting V5 Filesystem").is_none());
        // Every disk file system the kernel prints errors for, not just ext4 / btrfs / xfs.
        is("EXT4-fs (sda1): Remounting filesystem read-only", "fs", "critical");
        is("Aborting journal on device sda1-8.", "fs", "critical");
        is("JBD2: Detected IO errors while flushing file data on sda1-8", "fs", "critical");
        is("EXT2-fs error (device sdb1): ext2_check_page: bad entry in directory #2", "fs", "critical");
        is("BTRFS critical (device dm-0): corrupt leaf: root=5 block=29425664 slot=4", "fs", "critical");
        is("BTRFS: error (device sda1: state EA) in __btrfs_free_extent:3072: errno=-5 IO failure", "fs", "critical");
        is("XFS (sda1): Filesystem has been shut down due to log error (0x2).", "fs", "critical");
        is("XFS (dm-0): metadata I/O error in \"xfs_trans_read_buf_map\" at daddr 0x2 len 1 error 5", "fs", "critical");
        is("FAT-fs (sdb1): error, fat_get_cluster: invalid cluster chain (i_pos 0)", "fs", "critical");
        is("exFAT-fs (sdc1): error, invalid access to FAT (entry 0x0000a3c9)", "fs", "critical");
        is("UDF-fs: error (device sr0): udf_read_tagged: tag checksum failed", "fs", "critical");
        is("ntfs3(sdb2): ino=5, Looks like your dir is corrupt", "fs", "critical");
        is("bcachefs (nvme0n1p3): btree node read error at btree extents level 0/1", "fs", "critical");
        is("SQUASHFS error: Unable to read fragment cache entry [1a2b3c]", "fs", "critical");
        is("NILFS error (device sda3): nilfs_check_page: bad entry in directory", "fs", "critical");
        assert!(classify("FAT-fs (sdb1): Volume was not properly unmounted. Some data may be corrupt. Please run fsck.").is_none());
        assert!(classify("exFAT-fs (sdc1): Volume was not properly unmounted. Some data may be corrupt. Please run fsck.").is_none());
        assert!(classify("ntfs3(sdb2): Mark volume as dirty due to NTFS errors").is_none());
        assert!(classify("bcachefs (nvme0n1p3): starting version 1.7: mi_btree_bitmap").is_none());
        assert!(classify("EXT4-fs (sda1): re-mounted 1234-5678 ro. Quota mode: none.").is_none());
        is("F2FS-fs (nvme0n1p3): checkpoint failed, I/O error", "f2fs", "critical");
        is("F2FS-fs (dm-0): invalid blkaddr: 1234, type: 0", "f2fs", "critical");
        is("F2FS-fs (nvme0n1p3): corruption detected in node", "f2fs", "critical");
        assert!(classify("F2FS-fs (nvme0n1p3): mounted with checkpoint version = 4").is_none());
        assert!(classify("F2FS-fs (nvme0n1p3): background GC started").is_none());
        assert!(classify("F2FS-fs (nvme0n1p3): error_policy=remount-ro").is_none());
    }
    #[test]
    fn igpu_wifi_lines() {
        is("i915 0000:00:02.0: [drm] GPU HANG: ecode 9:1:85dffffb, in firefox [2345]", "igpu", "error");
        is("xe 0000:00:02.0: [drm] GT0: Timedout job: seqno=4294967169, lrc_seqno=4294967169, guc_id=12, flags=0x0 in glxgears [1234]", "igpu", "error");
        is("xe 0000:00:02.0: [drm] GT0: trying reset from guc_exec_queue_timedout_job", "igpu", "error");
        assert!(classify("i915 0000:00:02.0: [drm] Finished loading DMC firmware i915/adlp_dmc.bin (v2.20)").is_none());
        assert!(classify("xe 0000:00:02.0: [drm] GT0: reset done").is_none());
        is("iwlwifi 0000:02:00.0: Microcode SW error detected. Restarting 0x0.", "wifi", "warn");
        is("mt7921e 0000:03:00.0: Message 00020007 (seq 3) timeout", "wifi", "warn");
        is("ath11k_pci 0000:03:00.0: firmware crashed: MHI_CB_EE_RDDM", "wifi", "warn");
        assert!(classify("iwlwifi 0000:02:00.0: loaded firmware version 77.2df0e0e8.0 ty-a0-gf-a0-77.ucode").is_none());
        assert!(classify("mt7921e 0000:03:00.0: ASIC revision: 79220010").is_none());
        is("mt7925e 0000:03:00.0: firmware timeout", "wifi", "warn");
        is("Bluetooth: hci0: Failed to load firmware /lib/firmware/mediatek/BT_RAM_CODE_MT6639.bin", "bluetooth", "warn");
        is("Bluetooth: hci0: command tx timeout", "bluetooth", "warn");
        assert!(classify("Bluetooth: hci0: Device setup in 421 ms").is_none());
        assert!(classify("iwlwifi 0000:02:00.0: associated with 00:11:22:33:44:55").is_none());
    }
    #[test]
    fn ipid_names_the_shared_unit_of_its_own_record() {
        assert_eq!(ipid_source("[Hardware Error]: IPID: 0x0000009600150f00, Syndrome: 0x0"), Some("umc"));
        assert_eq!(ipid_source("mce: [Hardware Error]: TSC 0 ADDR 1 SYND 4d000000 IPID 2e00000000"), Some("fabric"));
        assert_eq!(ipid_source("[Hardware Error]: IPID: 0x0000000103b30400"), Some("smu"));
        assert_eq!(ipid_source("mce: [Hardware Error]: TSC 0 ADDR 1ffffffe0 SYND 4d000000 IPID 1000b000000000"), None);  // core
        assert_eq!(ipid_source("usb: IPID 0x0000009600150f00"), None);
        // Two decoded errors: the memory controller's IPID goes to the second one only.
        let mut f = FakeKmsg((1u64..).zip([
            "[Hardware Error]: CPU:0 (1a:44:0) MC1_STATUS[-|CE|MiscV]: 0x9c2040000000011b",
            "[Hardware Error]: Error Addr: 0x1",
            "[Hardware Error]: IPID: 0x000100b000000000, Syndrome: 0x0",
            "[Hardware Error]: CPU:0 (1a:44:0) MC17_STATUS[-|CE|MiscV]: 0x9c2040000000011b",
            "[Hardware Error]: Error Addr: 0x1",
            "[Hardware Error]: IPID: 0x0000009600150f00, Syndrome: 0x0",
        ]).map(|(seq, m)| Ok(format!("4,{seq},1,-;{m}\n"))).collect());
        let (events, ..) = events_from(&mut f, 0).unwrap();
        assert_eq!(events.len(), 2);
        assert!(events[0].get("source").is_none());
        assert_eq!(events[1]["source"], "umc");
    }
    #[test]
    fn mce_metadata_is_evidence_not_guesswork() {
        let e = classify("[Hardware Error]: CPU:9 (1a:44:0) MC5_STATUS[Over|UE]: 0xfe20000000000135").unwrap();
        assert_eq!(e["cpu"], 9);
        assert_eq!(e["bank"], 5);
        assert_eq!(e["apic_id"], Value::Null);
        let e = classify("mce: [Hardware Error]: CPU 3: Machine Check Exception: 5 Bank 7: be00000000800400").unwrap();
        assert_eq!(e["cpu"], 3);
        assert_eq!(e["bank"], 7);
    }
    #[test]
    fn thermal_oom_oops_lines() {
        is("thermal thermal_zone0: critical temperature reached, shutting down", "thermal", "critical");
        is("CPU0: Package temperature above threshold, cpu clock throttled (total events = 1)", "thermal", "warn");
        assert!(classify("CPU0: Package temperature/speed normal").is_none());
        is("Out of memory: Killed process 4242 (firefox) total-vm:8123456kB, anon-rss:4012345kB, file-rss:0kB, shmem-rss:0kB, UID:1000 pgtables:9000kB oom_score_adj:0", "oom", "warn");
        assert!(classify("oom_reaper: reaped process 4242 (firefox), now anon-rss:0kB, file-rss:0kB, shmem-rss:0kB").is_none());
        is("Oops: 0000 [#1] PREEMPT SMP NOPTI", "oops", "error");
        is("BUG: kernel NULL pointer dereference, address: 0000000000000008", "oops", "error");
        let e = classify("WARNING: CPU: 3 PID: 1234 at drivers/gpu/drm/amd/amdgpu/amdgpu_dm.c:123 dm_update+0x1/0x2 [amdgpu]").unwrap();
        assert_eq!(e["kind"], "oops");
        assert_eq!(e["title"], "Kernel warning in amdgpu");
        assert_eq!(classify("Oops: 0000 [#1] PREEMPT SMP NOPTI").unwrap()["title"], "Kernel oops / bug");
        // Existing kinds win: a soft lockup is still a lockup, not a bug report.
        is("watchdog: BUG: soft lockup - CPU#3 stuck for 22s!", "lockup", "critical");
        assert!(classify("mydriver: BUG: not a kernel report").is_none());
        assert!(classify("usb 1-1: new high-speed USB device number 2 using xhci_hcd").is_none());
    }
    /// The GUI reads /dev/kmsg itself and asks for a scan only when a record contains one of its KEYS
    /// (gui/src/healthtab.cpp, drainKmsg). A kind classify() knows but KEYS misses is never reported live:
    /// the D3cold wake failure was one.
    #[test]
    fn gui_wakes_for_every_classified_line() {
        const GUI: &str = include_str!("../../../gui/src/kmsgwake.h");
        let list = &GUI[GUI.find("KEYS[] = {").expect("KEYS in kmsgwake.h")..];
        let list = &list[..list.find("};").unwrap()];
        let keys: Vec<&str> = list.split('"').skip(1).step_by(2).collect();
        assert!(keys.len() > 20, "{keys:?}");
        for msg in [
            "NVRM: Xid (PCI:0000:01:00): 79, pid='<unknown>', name=<unknown>, GPU has fallen off the bus.",
            "NVRM: GPU0 _kgspIsHeartbeatTimedOut: heartbeat timed out",
            "mce: [Hardware Error]: Machine check events logged",
            "mce: [Hardware Error]: CPU 3: Machine Check Exception: 5 Bank 0: 8c00004000010090",
            "pcieport 0000:00:01.1: AER: Corrected error message received from 0000:01:00.0",
            "nvme 0000:04:00.0: PCIe Bus Error: severity=Uncorrectable (Fatal), type=Transaction Layer",
            "watchdog: BUG: soft lockup - CPU#3 stuck for 22s!",
            "NMI watchdog: Watchdog detected hard LOCKUP on cpu 2",
            "rcu: INFO: rcu_preempt detected stalls on CPUs/tasks:",
            "nvidia 0000:01:00.0: Unable to change power state from D3cold to D0, device inaccessible",
            "amdgpu 0000:65:00.0: [drm] *ERROR* ring gfx_0.0.0 timeout, signaled seq=2, emitted seq=4",
            "nvme nvme0: I/O 123 (I/O Cmd) QID 5 timeout, aborting",
            "nvme nvme0: controller is down; will reset: CSTS=0xffffffff, PCI_STATUS=0xffff",
            "EXT4-fs error (device nvme0n1p2): ext4_lookup:1855: inode #131073: comm ls: iget: bad extra_isize",
            "BTRFS error (device nvme0n1p2): bdev /dev/nvme0n1p2 errs: wr 0, rd 0, flush 0, corrupt 3, gen 0",
            "BTRFS warning (device dm-0): csum failed root 5 ino 257 off 0 csum 0x8941f998 expected csum 0x1d4c2f0b mirror 1",
            "XFS (sda1): Corruption detected. Unmount and run xfs_repair",
            "EXT4-fs (sda1): Remounting filesystem read-only",
            "Aborting journal on device sda1-8.",
            "BTRFS critical (device dm-0): corrupt leaf: root=5 block=29425664 slot=4",
            "FAT-fs (sdb1): error, fat_get_cluster: invalid cluster chain (i_pos 0)",
            "exFAT-fs (sdc1): error, invalid access to FAT (entry 0x0000a3c9)",
            "ntfs3(sdb2): ino=5, Looks like your dir is corrupt",
            "bcachefs (nvme0n1p3): btree node read error at btree extents level 0/1",
            "SQUASHFS error: Unable to read fragment cache entry [1a2b3c]",
            "i915 0000:00:02.0: [drm] GPU HANG: ecode 9:1:85dffffb, in firefox [2345]",
            "xe 0000:00:02.0: [drm] GT0: trying reset from guc_exec_queue_timedout_job",
            "iwlwifi 0000:02:00.0: Microcode SW error detected. Restarting 0x0.",
            "mt7921e 0000:03:00.0: Message 00020007 (seq 3) timeout",
            "ath11k_pci 0000:03:00.0: firmware crashed: MHI_CB_EE_RDDM",
            "thermal thermal_zone0: critical temperature reached, shutting down",
            "CPU0: Package temperature above threshold, cpu clock throttled (total events = 1)",
            "Out of memory: Killed process 4242 (firefox) total-vm:8123456kB, anon-rss:4012345kB",
            "Oops: 0000 [#1] PREEMPT SMP NOPTI",
            "BUG: kernel NULL pointer dereference, address: 0000000000000008",
            "WARNING: CPU: 3 PID: 1234 at drivers/gpu/drm/amd/amdgpu/amdgpu_dm.c:123 dm_update+0x1/0x2 [amdgpu]",
        ] {
            assert!(classify(msg).is_some(), "sample is not classified: {msg}");
            let record = format!("4,1234,5678901,-;{msg}\n SUBSYSTEM=pci\n");
            assert!(keys.iter().any(|k| record.contains(k)), "kmsgwake.h KEYS never wakes the scan for: {msg}");
        }
    }

    #[test]
    fn module_tags() {
        assert_eq!(module_tag("foo+0x1/0x2 [nvidia_drm]"), Some("nvidia_drm"));
        assert_eq!(module_tag("Oops: 0000 [#1] PREEMPT SMP"), None);
        assert_eq!(module_tag("trailing [#1]"), None);
        assert_eq!(module_tag("[]"), None);
        assert_eq!(module_tag("no brackets"), None);
    }
}
